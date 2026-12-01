#!/usr/bin/env python3
"""Settings and files across a change of ESP32 platform, on an emulated ESP32-S3.

    drive.py [--qemu QEMU] [--pio PIO] [--keep DIR]

Builds src/ on the platform the firmware used before (env old: espressif32
6.12.0, Arduino-ESP32 2.0.17, ESP-IDF 4.4) and on the one it uses now (env
new: espressif32 9.0.0, Arduino-ESP32 4.0, ESP-IDF 6), and boots them in
Espressif's QEMU on one 16 MB flash with the firmware's partition table:

  1. the old build on blank flash formats LittleFS and writes files, the
     EEPROM image and Preferences, as a node in the field has them;
  2. the new build, flashed over it as the web flasher does (bootloader,
     partition table, app; data partitions untouched), reads them back;
  3. the new app under the old bootloader (as an update over the air
     leaves a node) reads them back;
  4. the old build again (going back) reads what the new one ran over;
  5. the new build on blank flash, twice.
  6. RTNode's names (the old build) moved to RGNode's by FromRTNode.h.

The mount is the firmware's (LittleFS.begin on the "spiffs" partition, base
path ""), but without formatting while there is data, so a filesystem the
other platform cannot mount shows instead of being wiped. Not covered: the
real chip's flash timing, and the firmware itself (this is a stand-in for
its storage).
"""
import argparse, os, re, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
FLASH = 16 << 20
BOOT_APP0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")


def build(pio, env):
    subprocess.run([pio, "run", "-e", env, "-d", HERE], check=True, stdout=subprocess.DEVNULL)
    out = os.path.join(HERE, ".pio", "build", env)
    read = lambda name: open(os.path.join(out, name), "rb").read()
    return {"bootloader": read("bootloader.bin"), "partitions": read("partitions.bin"), "app": read("firmware.bin")}


def write(flash, offset, data):
    with open(flash, "r+b") as f:
        f.seek(offset)
        f.write(data)


def blank(path):
    with open(path, "wb") as f:
        f.write(b"\xff" * FLASH)


def flash_build(flash, build, bootloader=True):
    """As the web flasher writes a node (bootloader optional: an update over the air keeps the old one)."""
    if bootloader:
        write(flash, 0x0, build["bootloader"])
        write(flash, 0x8000, build["partitions"])
    write(flash, 0xE000, open(BOOT_APP0, "rb").read())
    write(flash, 0x10000, build["app"])


def boot(qemu, flash, log, seconds=60):
    """Boots once; the program's EMU lines, or None if it did not finish."""
    process = subprocess.Popen([qemu, "-nographic", "-machine", "esp32s3", "-drive",
                                "file=%s,if=mtd,format=raw" % flash, "-monitor", "none", "-serial", "stdio"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)   # stdin open: QEMU writes nothing to a closed one
    lines, deadline = [], time.time() + seconds
    os.set_blocking(process.stdout.fileno(), False)
    buffer = b""
    done = False
    while time.time() < deadline and not done:
        chunk = process.stdout.read()
        if chunk:
            buffer += chunk
            while b"\n" in buffer:
                raw, buffer = buffer.split(b"\n", 1)
                line = raw.decode("ascii", "replace").rstrip("\r")
                log.write(line + "\n")
                if line.startswith("EMU "):
                    lines.append(line[4:])
                if line == "EMU done" or "Guru Meditation" in line or "abort()" in line:
                    done = True
        else:
            time.sleep(0.05)
    process.kill()
    process.wait()
    log.write("--- off ---\n")
    log.flush()
    return lines if "done" in lines else None


class Report:
    def __init__(self):
        self.failed = 0

    def check(self, ok, what):
        print(("  ok    " if ok else "  FAIL  ") + what)
        self.failed += 0 if ok else 1


def kept(lines):
    """Everything written before reads back the same."""
    return (lines is not None and "fs mounted" in lines and not any("differs" in l or "written" in l for l in lines)
            and sum(1 for l in lines if l.endswith(" same")) == 5)


def wrote(lines):
    return (lines is not None and "fs formatted yes" in lines
            and sum(1 for l in lines if l.endswith(" written")) == 5)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qemu", default=shutil.which("qemu-esp-xtensa") or "qemu-esp-xtensa")
    parser.add_argument("--pio", default="pio")
    parser.add_argument("--keep", help="keep the flash images and the log in this directory")
    args = parser.parse_args()

    print("building on both platforms...")
    old, new = build(args.pio, "old"), build(args.pio, "new")
    work = args.keep or tempfile.mkdtemp()
    os.makedirs(work, exist_ok=True)
    log = open(os.path.join(work, "qemu.log"), "w")
    flash = os.path.join(work, "flash.bin")
    report = Report()

    blank(flash)
    flash_build(flash, old)
    lines = boot(args.qemu, flash, log)
    report.check(lines is not None and any(l.startswith("platform arduino 2.") for l in lines), "the old build is Arduino-ESP32 2.x")
    report.check(wrote(lines), "the old build on blank flash formats LittleFS and writes files, EEPROM and Preferences")
    report.check(kept(boot(args.qemu, flash, log)), "the old build reads them back")

    flash_build(flash, new)
    lines = boot(args.qemu, flash, log)
    report.check(lines is not None and any(l.startswith("platform arduino 4.") for l in lines), "the new build is Arduino-ESP32 4.x")
    report.check(kept(lines), "the new build, flashed over it (bootloader and app), reads them all back")
    report.check(kept(boot(args.qemu, flash, log)), "and again after a restart")

    flash_build(flash, old)
    flash_build(flash, new, bootloader=False)
    report.check(kept(boot(args.qemu, flash, log)), "the new app under the old bootloader reads them back")

    flash_build(flash, old)
    report.check(kept(boot(args.qemu, flash, log)), "going back: the old build reads what the new one ran over")

    blank(flash)
    flash_build(flash, new)
    report.check(wrote(boot(args.qemu, flash, log)), "the new build on blank flash formats and writes")
    report.check(kept(boot(args.qemu, flash, log)), "and reads them back")

    # The firmware's own storage code (NvsStorage.h, LittleFsMount.h,
    # PosixFileSystem.h), in place of Arduino's EEPROM, Preferences and
    # LittleFS: both ways with what Arduino's libraries keep.
    storage = build(args.pio, "storage")
    blank(flash)
    flash_build(flash, old)
    report.check(wrote(boot(args.qemu, flash, log)), "the old build writes a node's files and settings again")
    flash_build(flash, storage)
    lines = boot(args.qemu, flash, log)
    report.check(lines is not None and "storage rgnode" in lines, "the storage build runs the firmware's own storage code")
    report.check(kept(lines), "it reads what Arduino's libraries wrote: files, EEPROM image, Preferences")
    blank(flash)
    flash_build(flash, storage)
    report.check(wrote(boot(args.qemu, flash, log)), "on blank flash it formats and writes")
    flash_build(flash, old)
    report.check(kept(boot(args.qemu, flash, log)), "and the old build's Arduino libraries read what it wrote")
    flash_build(flash, new)
    report.check(kept(boot(args.qemu, flash, log)), "so do the new build's")

    # FromRTNode.h on NVS: what RTNode's build left under its names (the old
    # platform's Preferences and EEPROM), moved by RGNode's code at start.
    seed, migrate = build(args.pio, "seed"), build(args.pio, "migrate")
    blank(flash)
    flash_build(flash, seed)
    lines = boot(args.qemu, flash, log)
    report.check(lines is not None and "seeded" in lines, "RTNode's names written on the old platform: an NVS namespace and the marker")
    flash_build(flash, migrate)
    lines = boot(args.qemu, flash, log) or []
    report.check("run from_old=1 entries=4 marker=1 ok=1" in lines, "RGNode's first start moves the 4 entries and rewrites the marker")
    report.check("rgnode same" in lines and "rtnode entries 0" in lines, "the entries are under rgnode with their types and values, and gone from rtnode")
    report.check("pguard same" in lines and "marker RG" in lines and "old seed yes" in lines,
                 "another namespace untouched, the marker RG, and the Bluetooth address of the old seed kept")
    lines = boot(args.qemu, flash, log) or []
    report.check("run from_old=0 entries=0 marker=0 ok=1" in lines and "rgnode same" in lines and "old seed yes" in lines,
                 "the next start has nothing to do and keeps all of it")
    blank(flash)
    flash_build(flash, migrate)
    lines = boot(args.qemu, flash, log) or []
    report.check("run from_old=0 entries=0 marker=0 ok=1" in lines and "rgnode missing" in lines and "old seed no" in lines,
                 "a new node: nothing to move, and the new seed")

    log.close()
    print("%d checks failed; log in %s" % (report.failed, os.path.join(work, "qemu.log")))
    sys.exit(1 if report.failed else 0)


if __name__ == "__main__":
    main()
