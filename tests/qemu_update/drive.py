#!/usr/bin/env python3
"""The firmware update code on an emulated ESP32-S3, with the real bootloader.

    drive.py [--qemu QEMU] [--pio PIO] [--keep DIR]

Builds two versions of a small program (src/main.cpp: FwReceiver.h and
FwEsp32Board.h as the firmware has them, driven over the UART), puts the
first into a 16 MB flash image with the bootloader, the partition table and
the flash mode of the Heltec V4 build, starts Espressif's QEMU on it, and
updates it to the second and back, as tools/rgnode_bundle.py and an updater
would. What a host test cannot show is checked here: ESP-IDF's partition and
OTA calls, the bootloader starting a new slot on trial and going back to the
old one, the saved values in NVS, power lost at any moment (the emulator is
killed and started again on the same flash image).

Each line of the output is one thing the board should or should not have
done. Needs Espressif's QEMU (`qemu-esp-xtensa`, or --qemu), PlatformIO
(--pio) with the espressif32 platform the firmware builds with, and a Python
with `cryptography` and `detools`. Takes about five minutes.

Not shown here: timing, the radio, WiFi, memory under the firmware's load.
"""
import argparse
import hashlib
import os
import queue
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import rgnode_bundle  # noqa: E402
import rgnode_update  # noqa: E402

from rgnode_update import (ACTIVATE, BUILDING, CANCEL, CHECKING, CONFIRM, DATA, FAILED, FLAG_FELL_BACK, FLAG_SELF_TEST,  # noqa: E402
                           IDLE, OFFER, OFFERED, READY, RECEIVING, REPORT, RESTARTING, TRIAL)

FLASH_SIZE = 16 * 1024 * 1024
SLOT = [0x10000, 0x650000]          # default_16MB.csv: app0 and app1
BOARD = "qemu_s3"
PIECE = rgnode_bundle.PIECE_SIZE
BLOCK = rgnode_bundle.BLOCK_SIZE
RELEASE_SEED = bytes(range(32))     # the key src/main.cpp has the public half of


class Report:
    def __init__(self):
        self.checks = 0
        self.wrong = 0

    def check(self, name, ok, detail=""):
        self.checks += 1
        self.wrong += 0 if ok else 1
        print("  %-4s  %-24s %s" % ("ok" if ok else "FAIL", name, detail), flush=True)
        return ok


def generate(seed, length):
    out = bytearray()
    state = seed
    while len(out) < length:
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        out += struct.pack("<I", state)
    return bytes(out[:length])


class Board:
    """An emulated board: a flash image, and the emulator when it has power."""

    def __init__(self, qemu, flash_path, log_path, psram="2M"):
        self.qemu = qemu
        self.psram = psram
        self.flash_path = flash_path
        self.log = open(log_path, "a")
        self.process = None
        self.lines = queue.Queue()

    def power_on_only(self):
        self.lines = queue.Queue()
        self.process = subprocess.Popen(
            [self.qemu, "-nographic", "-machine", "esp32s3"] + (["-m", self.psram] if self.psram else []) +
            ["-drive", "file=%s,if=mtd,format=raw" % self.flash_path, "-monitor", "none", "-serial", "stdio"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        threading.Thread(target=self._read, args=(self.process, self.lines), daemon=True).start()
        self.log.write("--- power on ---\n")

    def power_on(self):
        self.power_on_only()
        return self.booted()

    @staticmethod
    def _read(process, lines):
        for raw in process.stdout:
            lines.put(raw.decode("ascii", "replace").rstrip("\r\n"))
        lines.put(None)

    def power_off(self):
        """Power gone, at whatever the board was doing."""
        if self.process:
            self.process.kill()
            self.process.wait()
            self.process = None
            self.log.write("--- power off ---\n")
            self.log.flush()

    def _line(self, deadline):
        try:
            line = self.lines.get(timeout=max(0.01, deadline - time.time()))
        except queue.Empty:
            return None
        if line is not None:
            self.log.write(line + "\n")
        return line

    def booted(self, seconds=60):
        """The line the program prints as it starts, as a dict; None if it does not come."""
        deadline = time.time() + seconds
        while time.time() < deadline:
            line = self._line(deadline)
            if line is None:
                continue
            if line.startswith("EMU boot "):
                self.log.flush()
                return {key: int(value) for key, value in (item.split("=") for item in line.split()[2:])}
        self.log.flush()
        return None

    def said(self, text, seconds, never=()):
        """Whether a line with `text` comes within `seconds`, and the first line with one of
        `never` in it that came before, if any."""
        deadline = time.time() + seconds
        while time.time() < deadline:
            line = self._line(deadline)
            if line is None:
                continue
            for bad in never:
                if bad in line:
                    self.log.flush()
                    return False, line
            if text in line:
                self.log.flush()
                return True, None
        self.log.flush()
        return False, None

    def ask(self, text, seconds=30):
        """Sends a line; returns the answer's lines, by their first letter."""
        self.process.stdin.write((text + "\n").encode())
        self.process.stdin.flush()
        deadline = time.time() + seconds
        answer = {}
        while time.time() < deadline:
            line = self._line(deadline)
            if line is None:
                continue
            if line == ".":
                return answer
            if len(line) > 2 and line[1] == " ":
                answer[line[0]] = line[2:]
        raise RuntimeError("the board did not answer %r; see the log" % text[:40])

    def status(self):
        return rgnode_update.Status(bytes.fromhex(self.ask("S")["S"]))

    def settled(self, seconds=120, while_in=(CHECKING, BUILDING)):
        """The status once the board is done checking and building."""
        deadline = time.time() + seconds
        status = self.status()
        while status.state in while_in and time.time() < deadline:
            time.sleep(0.05)
            status = self.status()
        return status

    def offer(self, bundle):
        manifest = bundle.manifest
        ticket = self.status().ticket
        for at in range(0, len(manifest), PIECE):
            data = bytes([OFFER]) + bundle.update_id + struct.pack(">HHI", len(manifest), at, ticket) + manifest[at:at + PIECE]
            self.ask("O %s" % data.hex())
        return self.settled()

    def piece(self, bundle, block, index, report=False):
        at = block * BLOCK + index * PIECE
        data = bytes([DATA | (REPORT if report else 0)]) + bundle.update_id + struct.pack(">HB", block, index) + bundle.payload[at:at + PIECE]
        return self.ask("D %s" % data.hex())

    def send(self, bundle, stop_after_pieces=None, stop_at_the_last=False):
        """Offers the bundle and sends what the board misses, as an updater does. Returns the
        status at the end; or None when it stopped after `stop_after_pieces` pieces, or, with
        `stop_at_the_last`, right after the piece that completes the payload, as the board
        begins to build the image."""
        status = self.offer(bundle)
        sent = 0
        for _ in range(10000):
            if status.state != RECEIVING or status.update_id != bundle.update_id:
                return self.settled()
            block = status.progress
            length = min(BLOCK, len(bundle.payload) - block * BLOCK)
            missing = [index for index in range((length + PIECE - 1) // PIECE)
                       if not status.pieces & (1 << index)]
            for index in missing:
                self.piece(bundle, block, index)
                sent += 1
                if stop_after_pieces is not None and sent >= stop_after_pieces:
                    return None
                if stop_at_the_last and block == bundle.blocks - 1 and index == missing[-1]:
                    return None
            status = self.status()
        return status

    def command(self, kind, bundle, extra=b""):
        ticket = struct.pack(">I", self.status().ticket)
        answer = self.ask("C %s" % (bytes([kind]) + bundle.update_id + extra + ticket).hex())
        return rgnode_update.Status(bytes.fromhex(answer["S"]))

    def slot(self, index, length):
        with open(self.flash_path, "rb") as flash:
            flash.seek(SLOT[index])
            return flash.read(length)


def with_patch(key, good, patch):
    """A properly signed bundle like `good` with another decompressed payload."""
    payload = rgnode_bundle.compress(patch)
    fields = {**good.fields, rgnode_bundle.K_PAYLOAD_SIZE: len(payload), rgnode_bundle.K_PATCH_SIZE: len(patch),
              rgnode_bundle.K_BLOCK_HASHES: rgnode_bundle.block_hashes(payload)}
    body = rgnode_bundle.pack(fields)
    manifest = rgnode_bundle.pack([body, rgnode_bundle.key_id(rgnode_bundle.public_bytes(key)), key.sign(rgnode_bundle.signed_bytes(body))])
    return rgnode_bundle.Bundle(manifest, payload)


def build(pio, keep):
    """Both versions of the program. Returns their app images and the directory of the first build."""
    with open(os.path.join(HERE, "src", "generated_extra.h"), "w") as header:
        data = generate(7, 40000)
        header.write("// Written by drive.py: what version 2 has and version 1 has not.\n")
        header.write("static const unsigned char GENERATED_EXTRA[%d] = {\n" % len(data))
        for at in range(0, len(data), 20):
            header.write("    " + ", ".join("0x%02x" % b for b in data[at:at + 20]) + ",\n")
        header.write("};\n")
    result = subprocess.run([pio, "run", "-d", HERE, "-e", "v1", "-e", "v2"], capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stdout[-3000:] + result.stderr[-3000:])
        raise RuntimeError("the program did not build")
    images = []
    for version in ("v1", "v2"):
        with open(os.path.join(HERE, ".pio", "build", version, "firmware.bin"), "rb") as f:
            images.append(f.read())
    return images, os.path.join(HERE, ".pio", "build", "v1")


def firmware_starts(qemu, pio, work, report):
    """The whole firmware, as built for the emulator (console on the UART): it has no radio,
    no settings and no network here, so it gets as far as its setup portal and no further. That
    it gets there says the update code's part in the start (the question the Arduino core asks
    about a new image, the board object) does no harm on a board that was never updated."""
    # Built with a trial of one minute, for trial_ends_in_portal(); a board that was never
    # updated is not on trial, and the length of one plays no part in its start.
    environment = dict(os.environ, PLATFORMIO_BUILD_FLAGS="-DFWUPDATE_TRIAL_MINUTES=1 -DFWUPDATE_TRIAL_MINUTES_MIN=1")
    result = subprocess.run([pio, "run", "-d", ROOT, "-e", "rgnode_heltec_v4_emu"], capture_output=True, text=True, env=environment)
    if not report.check("firmware-builds", result.returncode == 0, "rgnode_heltec_v4_emu" if result.returncode == 0 else result.stdout[-400:]):
        return
    build_dir = os.path.join(ROOT, ".pio", "build", "rgnode_heltec_v4_emu")
    with open(os.path.join(build_dir, "rgnode_heltec_v4_emu.bin"), "rb") as f:
        image = f.read()
    flash = os.path.join(work, "firmware-flash.bin")
    flash_image(flash, build_dir, image)
    board = Board(qemu, flash, os.path.join(work, "firmware.log"))
    try:
        board.power_on_only()
        reached, bad = board.said("Starting configuration portal", 90, never=("Guru Meditation", "abort() was called", "Backtrace:", "Rebooting..."))
        report.check("firmware-starts", reached, "%d bytes; it reached its setup portal" % len(image) if reached
                     else "it did not reach its setup portal%s" % (": " + bad if bad else ""))
    finally:
        board.power_off()
        board.log.close()
    trial_ends_in_portal(qemu, work, report, build_dir, image)


def trial_ends_in_portal(qemu, work, report, build_dir, image):
    """A new image that finds no configuration opens its setup portal and waits there, where
    the main loop never runs. On trial, it must still be given up when the trial's time is
    over: the firmware in both slots, the second one set to start as an activation leaves it
    (new, not yet confirmed), no settings."""
    flash = os.path.join(work, "trial-flash.bin")
    flash_image(flash, build_dir, image)
    with open(flash, "r+b") as f:
        f.seek(SLOT[1])
        f.write(image)
        # The second entry of the OTA data: sequence 2 is the second slot, state 0 is "new".
        f.seek(0xE000 + 0x1000)
        f.write(struct.pack("<I", 2) + b"\xff" * 20 + struct.pack("<II", 0, zlib.crc32(struct.pack("<I", 2), 0xFFFFFFFF)))
    board = Board(qemu, flash, os.path.join(work, "trial.log"))
    bad = ("Guru Meditation", "abort() was called", "Backtrace:")
    try:
        board.power_on_only()
        reached, _ = board.said("[Config] Portal open", 90, never=bad)
        gave_up, _ = board.said("[Update] On trial and not confirmed in time", 150, never=bad) if reached else (False, None)
        report.check("trial-ends-in-portal", reached and gave_up,
                     "on trial in its setup portal, the image was given up after its minute" if gave_up
                     else "it reached its portal and was not given up" if reached else "it did not reach its setup portal")
        if gave_up:
            # The old image: in its portal again, and not on trial, so nothing more is given up.
            again, _ = board.said("[Config] Portal open", 90, never=bad)
            quiet, said = board.said("\x00 never said", 100, never=bad + ("[Update] On trial",))
            report.check("old-image-after-portal-trial", again and said is None,
                         "the old image started, reached its portal and stayed" if again and said is None
                         else "the old image did not reach its portal" if not again else "after going back: " + said)
    finally:
        board.power_off()
        board.log.close()


def usb_flash(path, image, with_record):
    """What a flasher's update mode writes: the app into the first slot, and, as flash.py and
    the web flasher now do, the record that makes the first slot start."""
    with open(path, "r+b") as flash:
        if with_record:
            import importlib.util
            saved_argv, sys.argv = sys.argv, ["flash.py"]
            try:
                spec = importlib.util.spec_from_file_location("rgnode_flash", os.path.join(ROOT, "flash.py"))
                flasher = importlib.util.module_from_spec(spec)
                spec.loader.exec_module(flasher)
            finally:
                sys.argv = saved_argv
            flash.seek(0xE000)
            flash.write(flasher.boot_slot_record())
        flash.seek(SLOT[0])
        flash.write(b"\xff" * ((len(image) + 4095) // 4096 * 4096))
        flash.seek(SLOT[0])
        flash.write(image)


def flash_image(path, build_dir, image):
    """A flash as a flasher leaves it: bootloader, partition table, blank OTA data, the app in slot 0."""
    boot_app0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")
    flash = bytearray(b"\xff" * FLASH_SIZE)
    for offset, source in ((0x0, os.path.join(build_dir, "bootloader.bin")), (0x8000, os.path.join(build_dir, "partitions.bin")),
                           (0xE000, boot_app0)):
        with open(source, "rb") as f:
            data = f.read()
        flash[offset:offset + len(data)] = data
    flash[SLOT[0]:SLOT[0] + len(image)] = image
    with open(path, "wb") as f:
        f.write(flash)


def run(qemu, pio, work, report):
    images, build_dir = build(pio, work)
    v1, v2 = images
    key = rgnode_bundle.private_key_from_seed(RELEASE_SEED)
    # The update that goes through everything below is an address-aware one (payload format 2);
    # the way back to version 1 is a plain difference.
    to_v2 = rgnode_bundle.make_bundle(key, BOARD, 2, v2, base=v1, label="v2", payload_format=rgnode_bundle.PAYLOAD_XZ_DETOOLS_ADDRESSES)
    plain_to_v2 = rgnode_bundle.make_bundle(key, BOARD, 2, v2, base=v1, label="v2")
    # Signed, complete, and not what gives version 2: the patch of to_v2 behind a map that says nothing
    # moved, and behind a map whose moves are not in order.
    patch = rgnode_bundle.decompress(to_v2.payload)
    address_map, map_size = rgnode_bundle.AddressMap.unpack(patch, len(v1))
    wrong_map = with_patch(key, to_v2, rgnode_bundle.AddressMap(address_map.regions, address_map.ranges, []).pack() + patch[map_size:])
    unordered = address_map.pack()
    unordered = unordered[:-16] + unordered[-8:] + unordered[-16:-8]
    unordered_map = with_patch(key, to_v2, unordered + patch[map_size:])
    back_to_v1 = rgnode_bundle.make_bundle(key, BOARD, 3, v1, base=v2, label="v1 again")
    to_v2_again = rgnode_bundle.make_bundle(key, BOARD, 4, v2, base=v1, label="v2 again")
    whole_v2 = rgnode_bundle.make_bundle(key, BOARD, 5, v2, label="v2 whole")
    other_board = rgnode_bundle.make_bundle(key, "another_board", 9, v2, base=v1)
    other_key = rgnode_bundle.make_bundle(rgnode_bundle.private_key_from_seed(bytes(range(100, 132))), BOARD, 9, v2, base=v1)
    print("  version 1 is %d bytes, version 2 %d; the address-aware difference is %d bytes in %d blocks (the plain one %d bytes), "
          "the whole of version 2 %d bytes"
          % (len(v1), len(v2), len(to_v2.payload), to_v2.blocks, len(plain_to_v2.payload), len(whole_v2.payload)), flush=True)

    flash = os.path.join(work, "flash.bin")
    flash_image(flash, build_dir, v1)
    board = Board(qemu, flash, os.path.join(work, "board.log"))
    try:
        # ── As a flasher leaves it ──────────────────────────────────────────
        boot = board.power_on()
        report.check("boots", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and boot["trial"] == 0 and boot["two_slots"] == 1
                     and boot["sodium"] == 1, str(boot))
        if boot is None:
            return
        report.check("image-size", boot["size"] == len(v1), "the running image's length, from its header: %d (the file: %d)" % (boot["size"], len(v1)))
        info = None
        for _ in range(200):
            info = rgnode_update.Info(bytes.fromhex(board.ask("I")["I"]))
            if info.hash_known:
                break
            time.sleep(0.05)
        report.check("info", info.hash_known and info.image_hash == hashlib.sha256(v1).digest()[:8] and info.board == BOARD and info.slot == 0,
                     str(info))
        report.check("self-test", board.ask("T")["T"] == "1", "on the board, outside a trial")
        report.check("psram", boot["psram"] > 1900000, "%d bytes, as a V4 has" % boot["psram"])
        heap_idle = [int(value) for value in board.ask("H")["H"].split()]

        # ── Tickets: a recorder cannot reuse one from an earlier start ──────
        # The emulator has no Wi-Fi or Bluetooth running, the case in which
        # ESP-IDF's random numbers are not true random ones.
        tickets = [board.status().ticket]
        for _ in range(3):
            board.power_off()
            board.power_on()
            tickets.append(board.status().ticket)
        report.check("tickets-differ", len(set(tickets)) == len(tickets), "after each of three starts: %s" % " ".join("%08x" % t for t in tickets))
        status = board.command(CANCEL, other_board)
        stale = struct.pack(">I", tickets[-1])
        again = rgnode_update.Status(bytes.fromhex(board.ask("C %s" % (bytes([CANCEL]) + other_board.update_id + stale).hex())["S"]))
        report.check("ticket-used-up", status.reason == 13 and again.reason == 18 and again.ticket == status.ticket != tickets[-1],
                     "a command with the ticket: %s; once more: %s" % (status, again))

        # ── What the board refuses ──────────────────────────────────────────
        status = board.offer(other_board)
        report.check("another-board", status.state == FAILED and status.reason == 5, str(status))
        status = board.offer(other_key)
        report.check("another-key", status.state == FAILED and status.reason == 2, str(status))

        # ── An address map that is not the patch's, and one that is not a map ─
        # Twice each: what the first build of a start takes and keeps is not
        # counted, what a failed build would lose each time is.
        heap = [[int(value) for value in board.ask("H")["H"].split()]]
        failed_as_they_should = True
        for _ in range(2):
            status = board.send(wrong_map)
            wrong_image = board.slot(1, len(v2)) == v2
            other = board.send(unordered_map)
            failed_as_they_should = (failed_as_they_should and status.state == FAILED and status.reason == 10
                                     and other.state == FAILED and other.reason == 10 and not wrong_image)
            heap.append([int(value) for value in board.ask("H")["H"].split()])
        report.check("wrong-address-map", failed_as_they_should and board.ask("I") is not None,
                     "a map that says nothing moved: %s; moves out of order: %s; the board goes on" % (status, other))
        # (A build, good or not, leaves some 130 bytes less free on the emulated chip, with a plain
        # difference as well: not the map's or the chunk's, which are 4 KB and more.)
        report.check("memory-given-back", abs(heap[1][0] - heap[2][0]) < 1024 and abs(heap[1][3] - heap[2][3]) < 1024,
                     "free at the start, after two builds that failed and after two more: %s bytes of the internal heap, %s of PSRAM"
                     % (", ".join(str(h[0]) for h in heap), ", ".join(str(h[3]) for h in heap)))

        # ── A transfer with the power lost again and again ──────────────────
        cuts = 0
        for stop_after in (5, 23, 61, 100):
            if board.send(to_v2, stop_after_pieces=stop_after) is not None:
                break
            board.power_off()
            cuts += 1
            board.power_on()
        # Then while the image is built. How long a build takes is measured
        # first, on a copy of the flash, and the power is then cut at four
        # points of it: after the last piece, and after each new start, when
        # the board finds every block there and builds again.
        board.send(to_v2, stop_at_the_last=True)
        board.power_off()
        shutil.copy(flash, flash + ".before-build")
        board.power_on()
        started = time.time()
        board.settled()
        build_seconds = time.time() - started
        board.power_off()
        shutil.copy(flash + ".before-build", flash)
        built_cuts = 0
        states = []
        for share in (0.15, 0.35, 0.6, 0.85):
            board.power_on()
            time.sleep(build_seconds * share)
            states.append(board.status().state)
            board.power_off()
            built_cuts += 1
        board.power_on()
        status = board.settled()
        report.check("sent-through-power-cuts", status.state == READY and status.update_id == to_v2.update_id,
                     "%d cuts while receiving, %d while it was checking or building (states %s; a build takes %.1f s here): %s"
                     % (cuts, built_cuts, states, build_seconds, status))
        report.check("cut-while-building", BUILDING in states, "the power went at least once in the middle of a build")
        heap_after = [int(value) for value in board.ask("H")["H"].split()]
        report.check("memory", heap_after[1] > 0 and heap_idle[0] - heap_after[1] < 40000,
                     "since this start, checking and building took %d bytes of the internal heap at most (%d free before) and %d of PSRAM"
                     % (heap_idle[0] - heap_after[1], heap_idle[0], heap_idle[3] - heap_after[4]))
        board.power_off()
        report.check("image-built", board.slot(1, len(v2)) == v2, "the unused slot holds version 2, byte for byte")
        report.check("running-untouched", board.slot(0, len(v1)) == v1)
        boot = board.power_on()
        status = board.settled()
        report.check("ready-after-power-off", boot is not None and boot["version"] == 1 and status.state == READY, str(status))

        # ── Started on trial; the power goes before anybody confirms ───────
        status = board.command(ACTIVATE, to_v2, struct.pack(">H", 5))
        report.check("activated", status.state == RESTARTING, str(status))
        boot = board.booted(30)
        report.check("new-image-on-trial", boot is not None and boot["version"] == 2 and boot["slot"] == 1 and boot["trial"] == 1, str(boot))
        time.sleep(1.0)
        status = board.status()
        report.check("says-on-trial", status.state == TRIAL and status.flags & FLAG_SELF_TEST and status.sequence == 2
                     and status.update_id == to_v2.update_id, str(status))
        board.power_off()
        boot = board.power_on()
        report.check("back-after-power-cycle", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and boot["trial"] == 0,
                     "the bootloader, with OTA data that held nothing before: %s" % boot)
        status = board.settled()
        report.check("says-it-went-back", status.flags & FLAG_FELL_BACK and status.sequence == 0 and status.state == READY, str(status))

        # ── Started again; the new image crashes ───────────────────────────
        board.command(ACTIVATE, to_v2, struct.pack(">H", 5))
        boot = board.booted(30)
        report.check("on-trial-again", boot is not None and boot["version"] == 2 and boot["trial"] == 1, str(boot))
        board.process.stdin.write(b"X\n")
        board.process.stdin.flush()
        boot = board.booted(60)
        report.check("back-after-a-crash", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and boot["trial"] == 0, str(boot))

        # ── Started again; nobody confirms, and the trial runs out ─────────
        board.settled()
        board.command(ACTIVATE, to_v2, struct.pack(">H", 1))
        boot = board.booted(30)
        report.check("on-trial-a-third-time", boot is not None and boot["version"] == 2 and boot["trial"] == 1, str(boot))
        boot = board.booted(100)
        report.check("back-when-the-trial-ends", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and boot["trial"] == 0,
                     "after a minute without a confirmation: %s" % boot)
        status = board.settled()
        report.check("still-ready", status.state == READY and status.flags & FLAG_FELL_BACK, str(status))

        # ── Started and confirmed ───────────────────────────────────────────
        board.command(ACTIVATE, to_v2, struct.pack(">H", 5))
        boot = board.booted(30)
        time.sleep(1.0)
        status = board.command(CONFIRM, to_v2)
        report.check("confirmed", boot is not None and boot["version"] == 2 and status.state == IDLE and status.sequence == 2
                     and not status.flags & FLAG_FELL_BACK, str(status))
        board.power_off()
        boot = board.power_on()
        status = board.settled()
        report.check("stays-after-power-cycle", boot is not None and boot["version"] == 2 and boot["slot"] == 1 and boot["trial"] == 0
                     and status.sequence == 2 and status.state == IDLE, "%s; %s" % (boot, status))
        report.check("image-size-of-the-new", boot is not None and boot["size"] == len(v2), "%s" % (boot and boot["size"]))

        # ── What no longer fits ─────────────────────────────────────────────
        status = board.offer(to_v2)
        report.check("old-sequence", status.state == FAILED and status.reason == 6, str(status))
        status = board.offer(to_v2_again)
        report.check("another-base", status.state == FAILED and status.reason == 7, str(status))

        # ── Back to version 1, which the other slot still holds ────────────
        status = board.offer(back_to_v1)
        report.check("image-already-there", status.state == READY and status.update_id == back_to_v1.update_id,
                     "ready with the manifest alone: %s" % status)
        board.command(ACTIVATE, back_to_v1, struct.pack(">H", 5))
        boot = board.booted(30)
        time.sleep(1.0)
        status = board.command(CONFIRM, back_to_v1)
        report.check("went-back-on-purpose", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and status.sequence == 3, str(status))

        # ── To version 2 again, and the updater calls it off on trial ──────
        status = board.offer(to_v2_again)
        report.check("there-again", status.state == READY, str(status))
        board.command(ACTIVATE, to_v2_again, struct.pack(">H", 5))
        boot = board.booted(30)
        time.sleep(1.0)
        status = board.command(CANCEL, to_v2_again)
        boot = board.booted(30)
        report.check("called-off-on-trial", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and boot["trial"] == 0, str(boot))

        # ── A whole image, over what slot 1 holds ───────────────────────────
        status = board.send(whole_v2)
        report.check("whole-image", status is not None and status.state == READY and status.update_id == whole_v2.update_id, str(status))
        board.command(ACTIVATE, whole_v2, struct.pack(">H", 5))
        boot = board.booted(30)
        time.sleep(1.0)
        status = board.command(CONFIRM, whole_v2)
        report.check("whole-image-confirmed", boot is not None and boot["version"] == 2 and status.sequence == 5, str(status))

        # ── A flasher's update, on a board that now runs from its second slot ──
        # The app alone, written to the first slot, would never start. The
        # flashers write the boot slot record beside it (flash.py's, here).
        board.power_off()
        saved = flash + ".updated"
        shutil.copy(flash, saved)
        usb_flash(flash, v1, with_record=False)
        boot = board.power_on()
        report.check("app-alone-does-not-start", boot is not None and boot["version"] == 2 and boot["slot"] == 1,
                     "the app flashed to the first slot alone: the second slot still starts")
        board.power_off()
        shutil.copy(saved, flash)
        usb_flash(flash, v1, with_record=True)
        boot = board.power_on()
        status = board.settled()
        report.check("flashers-update-starts", boot is not None and boot["version"] == 1 and boot["slot"] == 0 and boot["trial"] == 0,
                     "with the boot slot record beside it: %s" % boot)
        report.check("sequence-kept", status.sequence == 5, "the node still knows the highest sequence number it confirmed: %s" % status)
    finally:
        board.power_off()
        board.log.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qemu", default="qemu-esp-xtensa", help="Espressif's qemu-system-xtensa (default: qemu-esp-xtensa)")
    parser.add_argument("--pio", default="pio", help="PlatformIO's command (default: pio)")
    parser.add_argument("--only", choices=("program", "firmware"), help="run one of the two parts")
    parser.add_argument("--keep", help="a directory to leave the flash image and the board's log in")
    args = parser.parse_args()
    if shutil.which(args.qemu) is None:
        print("drive.py: %s is not there; Espressif's QEMU is needed (https://github.com/espressif/qemu)" % args.qemu, file=sys.stderr)
        return 2
    work = args.keep or tempfile.mkdtemp(prefix="rgnode-qemu-")
    os.makedirs(work, exist_ok=True)
    print("the flash image and the board's log are in %s" % work, flush=True)
    report = Report()
    if args.only != "firmware":
        print("\nthe firmware update code on an emulated ESP32-S3", flush=True)
        try:
            run(args.qemu, args.pio, work, report)
        except RuntimeError as error:
            report.check("could-run", False, str(error))
    if args.only != "program":
        print("\nthe whole firmware on an emulated ESP32-S3", flush=True)
        try:
            firmware_starts(args.qemu, args.pio, work, report)
        except RuntimeError as error:
            report.check("could-run", False, str(error))
    print("\n%d checks, %d not as they should be" % (report.checks, report.wrong))
    return 1 if report.wrong or not report.checks else 0


if __name__ == "__main__":
    sys.exit(main())
