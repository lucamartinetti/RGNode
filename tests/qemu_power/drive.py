#!/usr/bin/env python3
"""The battery guard's board code (PowerGuardEsp32.h) on an emulated ESP32-S3.

    drive.py [--qemu QEMU] [--pio PIO] [--keep DIR]

Builds src/ (the guard with a fake battery and a stand-in radio, a guard
minute lasting a second), boots it in Espressif's QEMU and talks to it over
the UART: power-on below "wake above", timer wakes that go straight back to
sleep while the panel charges the battery, the running check, brownouts in a
row and their pause, an ordinary restart, no battery, the settings in NVS
across a power cut, and the pins held through sleep and released at the next
start. POWER_GUARD.md, "Tests", says what this does not cover. About two
minutes.
"""
import argparse, os, queue, re, shutil, subprocess, sys, tempfile, threading, time

HERE = os.path.dirname(os.path.abspath(__file__))
HELD = {8, 7}   # chip select, front-end power (Heltec V4); RTC pads


class Board:
    def __init__(self, qemu, flash, log):
        self.qemu, self.flash, self.log = qemu, flash, open(log, "a")
        self.process = None

    def power_on(self):
        self.lines = queue.Queue()
        self.process = subprocess.Popen(
            [self.qemu, "-nographic", "-machine", "esp32s3", "-drive", "file=%s,if=mtd,format=raw" % self.flash,
             "-monitor", "none", "-serial", "stdio"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        threading.Thread(target=self._read, daemon=True).start()
        self.log.write("--- power on ---\n")

    def _read(self):
        for raw in self.process.stdout:
            self.lines.put(raw.decode("ascii", "replace").rstrip("\r\n"))
        self.lines.put(None)

    def power_off(self):
        if self.process:
            self.process.kill()
            self.process.wait()
            self.process = None
            self.log.write("--- power off ---\n")
            self.log.flush()

    def until(self, pattern, seconds=30):
        """Lines up to and with the first that matches; (match, lines). match is None on a timeout."""
        deadline, seen = time.time() + seconds, []
        while time.time() < deadline:
            try:
                line = self.lines.get(timeout=max(0.01, deadline - time.time()))
            except queue.Empty:
                break
            if line is None:
                break
            self.log.write(line + "\n")
            seen.append(line)
            m = re.search(pattern, line)
            if m:
                self.log.flush()
                return m, seen
        self.log.flush()
        return None, seen

    def boot_line(self, seconds=30):
        m, seen = self.until(r"^EMU boot (.*)", seconds)
        if not m:
            return None, seen
        return {k: int(v) for k, v in (kv.split("=") for kv in m.group(1).split())}, seen

    def send(self, command, ack=r"^EMU ok", seconds=10):
        time.sleep(0.3)
        self.log.write("> %s\n" % command)
        self.process.stdin.write((command + "\n").encode())
        self.process.stdin.flush()
        if ack is None:
            return None, []
        return self.until(ack, seconds)


class Report:
    def __init__(self):
        self.failed = 0
        self.passed = 0

    def check(self, ok, what):
        print(("  ok    " if ok else "  FAIL  ") + what)
        if ok:
            self.passed += 1
        else:
            self.failed += 1
        return ok


def build(pio, work):
    subprocess.run([pio, "run", "-e", "power", "-d", HERE], check=True, stdout=subprocess.DEVNULL)
    out = os.path.join(HERE, ".pio", "build", "power")
    image = bytearray(b"\xff" * (8 << 20))
    boot_app0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")
    for offset, path in ((0x0, os.path.join(out, "bootloader.bin")), (0x8000, os.path.join(out, "partitions.bin")),
                         (0xE000, boot_app0), (0x10000, os.path.join(out, "firmware.bin"))):
        data = open(path, "rb").read()
        image[offset:offset + len(data)] = data
    flash = os.path.join(work, "flash.bin")
    open(flash, "wb").write(image)
    return flash


def holds(lines):
    """Pins held and released in these lines, in order."""
    out = []
    for line in lines:
        m = re.match(r"EMU (hold|release) (\d+)$", line)
        if m:
            out.append((m.group(1), int(m.group(2))))
    return out


def run(board, report):
    board.power_on()
    b, seen = board.boot_line()
    report.check(b is not None and b["cause"] == 0 and b["rests"] == 0, "power-on: the guard sees a power-on and a clean record")
    report.check(not holds(seen), "a power-on leaves the pins alone")

    print("power-on below 'wake above', the panel charging 20 mV a look")
    m, _ = board.send("settings 1 3400 3550 5", r"^EMU ok settings (.*)")
    report.check(m and m.group(1) == "en=1 off=3400 on=3550 check=5", "settings saved and read back")
    board.send("v 3500")
    board.send("step 20")
    m, seen = board.send("boot", r"^EMU deep sleep (\d+) s")
    report.check(any("Start (power-on), cell 3.50 V: asleep for 5 min (low at start)" in l for l in seen),
                 "at 3.50 V after a power-on it sleeps (log line)")
    report.check(m and m.group(1) == "5", "asleep for the 5 'minutes' set")
    report.check(any(l == "EMU radio asleep" for l in seen), "the radio is put to sleep first")
    hs = holds(seen)
    report.check({p for a, p in hs if a == "hold"} == HELD,
                 "chip select and front-end power are held through sleep, nothing else")
    report.check(any("wake pin 0 level 0" in l for l in seen), "the PRG button (GPIO0, low) can wake it")
    b, seen = board.boot_line()
    early = [l for l in seen if l.startswith("EMU deep sleep")]
    report.check(len(early) == 2, "two timer wakes went straight back to sleep (3.52, 3.54 V): %d" % len(early))
    report.check(not any("[Power]" in l or "EMU radio" in l for l in seen),
                 "those wakes printed nothing and did not touch the radio")
    report.check({p for a, p in holds(seen) if a == "release"} == HELD and holds(seen)[-1][0] == "release",
                 "the wake that starts the node releases both held pins")
    report.check(b and b["cause"] == 2 and b["resting"] == 0 and b["early_sleeps"] == 2 and b["v"] == 3560,
                 "the third wake (3.56 V) starts the node")
    report.check(b and b["rests"] == 1 and b["checks"] == 2 and b["slept"] == 15 and b["why"] == 1,
                 "the record: one rest, two more looks, 15 s asked for, 'low at start'")
    m, seen = board.send("boot", r"^EMU ok booted")
    report.check(any("Awake after a rest (low at start, began with cell 3.50 V, 3 wakes, 15 min asleep): cell 3.56 V" in l for l in seen),
                 "the boot after the rest says what happened")

    print("the running check")
    board.send("step 0")
    board.send("v 3390")
    m, seen = board.send("run", r"^EMU deep sleep (\d+) s", seconds=15)
    report.check(any("[Power] cell 3.39 V for 1 s: asleep for 5 min, back above 3550 mV" in l for l in seen),
                 "below 'sleep below' for the hold: asleep (log line)")
    report.check(m is not None, "and it does sleep")
    # Low still: every wake goes back to sleep at once. Then charge it.
    b, seen = board.boot_line(seconds=5)
    report.check(b is None and sum(l.startswith("EMU deep sleep") for l in seen) >= 3,
                 "a battery that stays low keeps it asleep, wake after wake")
    board.power_off()

    print("power cut: RTC memory gone, settings kept")
    board.power_on()
    b, _ = board.boot_line()
    report.check(b and b["cause"] == 0 and b["rests"] == 0 and b["v"] == 0, "after a power cut the record starts clean")
    board.send("v 3600")
    m, seen = board.send("boot", r"^EMU ok booted")
    report.check(any("cell 3.60 V: running (sleeps below 3400 mV, back above 3550 mV)" in l for l in seen),
                 "3.60 V after a power-on runs, with the saved settings")

    print("brownouts")
    board.send("v 3900")
    board.send("brownout", None)
    b, _ = board.boot_line()
    report.check(b and b["cause"] == 1, "a brownout restart is seen as one")
    m, seen = board.send("boot", r"^EMU ok booted")
    report.check(any("Start (brownout), cell 3.90 V: running" in l for l in seen), "one brownout with a good cell runs")
    board.send("brownout", None)
    b, _ = board.boot_line()
    report.check(b and b["brownouts"] == 1, "the first one's count survives the restart (the gate adds this one)")
    m, seen = board.send("boot", r"^EMU deep sleep (\d+) s")
    report.check(any("asleep for 5 min (brownouts, 2 in a row)" in l for l in seen) and m and m.group(1) == "5",
                 "two in a row: a 5 'minute' pause")
    b, seen = board.boot_line()
    report.check(b and b["cause"] == 2 and b["resting"] == 0 and b["brownouts"] == 2,
                 "after the pause a good cell starts it, and the count is still 2")
    board.send("boot", r"^EMU ok booted")
    board.send("brownout", None)
    board.boot_line()
    m, seen = board.send("boot", r"^EMU deep sleep (\d+) s")
    report.check(m and m.group(1) == "10", "a third: 10")

    b, _ = board.boot_line()
    board.send("boot", r"^EMU ok booted")
    print("ordinary restarts")
    board.send("v 3450")
    board.send("restart", None)
    b, _ = board.boot_line()
    report.check(b and b["cause"] == 4, "a software restart is seen as one")
    m, seen = board.send("boot", r"^EMU ok booted")
    report.check(any("Start (restart), cell 3.45 V: running" in l for l in seen),
                 "3.45 V after a restart runs (above 'sleep below' is enough)")
    board.send("v 3380")
    board.send("restart", None)
    board.boot_line()
    m, seen = board.send("boot", r"^EMU deep sleep (\d+) s")
    report.check(m is not None and any("Start (restart), cell 3.38 V: asleep" in l for l in seen),
                 "3.38 V after a restart sleeps")
    board.power_off()

    print("no battery, and the guard turned off")
    board.power_on()
    board.boot_line()
    board.send("v 0")
    m, seen = board.send("boot", r"^EMU ok booted")
    report.check(any("Start (power-on), no cell (0 mV): running" in l for l in seen), "no battery: it runs")
    m, _ = board.send("settings 0 3400 3550 30", r"^EMU ok settings (.*)")
    report.check(m and m.group(1).startswith("en=0"), "turned off")
    board.send("v 3000")
    board.send("restart", None)
    board.boot_line()
    m, seen = board.send("boot", r"^EMU ok booted")
    report.check(any("cell 3.00 V: battery guard off" in l for l in seen), "off: 3.00 V runs")
    m, _ = board.send("settings 1 9999 0 0", r"^EMU ok settings (.*)")
    report.check(m and m.group(1) == "en=1 off=3400 on=3550 check=30", "nonsense settings come back as the defaults")
    board.power_off()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qemu", default="qemu-esp-xtensa")
    parser.add_argument("--pio", default="pio")
    parser.add_argument("--keep", help="keep the image and the log in this directory")
    args = parser.parse_args()
    if shutil.which(args.qemu) is None:
        print("drive.py: %s is not there; Espressif's QEMU is needed (https://github.com/espressif/qemu)" % args.qemu,
              file=sys.stderr)
        return 2
    work = args.keep or tempfile.mkdtemp(prefix="rgnode-qemu-power-")
    os.makedirs(work, exist_ok=True)
    report = Report()
    board = Board(args.qemu, build(args.pio, work), os.path.join(work, "board.log"))
    try:
        run(board, report)
    finally:
        board.power_off()
        if not args.keep:
            shutil.rmtree(work, ignore_errors=True)
    print("drive.py: %d passed, %d failed" % (report.passed, report.failed))
    return 1 if report.failed else 0


if __name__ == "__main__":
    sys.exit(main())
