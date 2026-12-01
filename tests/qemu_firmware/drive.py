#!/usr/bin/env python3
"""The whole V4 firmware, started in Espressif's QEMU.

    drive.py [--qemu QEMU] [--pio PIO] [--keep DIR]

Builds rttnode_heltec_v4_emu (the V4 build with the console on UART0 and
RTNODE_EMULATED; Emulator.h) and starts it on blank flash with 2 MB of PSRAM,
as a V4 has. It must get through the bootloader, ESP-IDF's start, PSRAM,
setup()'s early part (the battery guard's start, the settings, the boot-loop
check) to its setup portal, which a blank node opens, without a panic.

That is as far as QEMU goes: it has no LoRa radio (so Reticulum never
starts), and WiFi does not start there on ESP-IDF 6 (the radio's PHY
calibration needs an ADC). A board is needed for the rest.
"""
import argparse, os, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
ENV = "rttnode_heltec_v4_emu"
FLASH = 16 << 20


def build(pio):
    subprocess.run([pio, "run", "-e", ENV, "-d", ROOT], check=True, stdout=subprocess.DEVNULL)
    out = os.path.join(ROOT, ".pio", "build", ENV)
    image = bytearray(b"\xff" * FLASH)
    boot_app0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")
    for offset, path in ((0x0, os.path.join(out, "bootloader.bin")), (0x8000, os.path.join(out, "partitions.bin")),
                         (0xE000, boot_app0), (0x10000, os.path.join(out, "rttnode_heltec_v4_emu.bin"))):
        data = open(path, "rb").read()
        image[offset:offset + len(data)] = data
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qemu", default=shutil.which("qemu-esp-xtensa") or "qemu-esp-xtensa")
    parser.add_argument("--pio", default="pio")
    parser.add_argument("--keep", help="keep the flash image and the log in this directory")
    args = parser.parse_args()

    image = build(args.pio)
    work = args.keep or tempfile.mkdtemp()
    os.makedirs(work, exist_ok=True)
    flash = os.path.join(work, "flash.bin")
    open(flash, "wb").write(image)
    log_path = os.path.join(work, "firmware.log")

    # stdin stays open: QEMU's stdio serial writes nothing once it is closed.
    process = subprocess.Popen([args.qemu, "-nographic", "-machine", "esp32s3", "-m", "2M", "-drive",
                                "file=%s,if=mtd,format=raw" % flash, "-monitor", "none", "-serial", "stdio"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    os.set_blocking(process.stdout.fileno(), False)
    seen, buffer, deadline = [], b"", time.time() + 90
    with open(log_path, "w") as log:
        while time.time() < deadline:
            chunk = process.stdout.read()
            if not chunk:
                time.sleep(0.05)
                continue
            buffer += chunk
            while b"\n" in buffer:
                raw, buffer = buffer.split(b"\n", 1)
                line = raw.decode("ascii", "replace").rstrip("\r")
                log.write(line + "\n")
                seen.append(line)
            if any("Starting configuration portal" in l or "Guru Meditation" in l or "abort()" in l for l in seen):
                break
    process.kill()
    process.wait()

    failed = 0
    def check(ok, what):
        nonlocal failed
        print(("  ok    " if ok else "  FAIL  ") + what)
        failed += 0 if ok else 1
    crashed = any("Guru Meditation" in l or "abort()" in l for l in seen)
    check(any(l.startswith("[Power] Start (power-on)") for l in seen), "setup() runs: the battery guard's start line")
    check(any("Starting configuration portal" in l for l in seen), "a blank node opens its setup portal")
    check(not crashed, "no panic on the way")
    print("%d checks failed; log in %s" % (failed, log_path))
    sys.exit(1 if failed else 0)


if __name__ == "__main__":
    main()
