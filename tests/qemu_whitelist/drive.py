#!/usr/bin/env python3
"""The firewall's whitelist of local devices across a restart, in Espressif's
QEMU (RETICULUM_BEHAVIOUR.md §12).

src/main.cpp is booted twice on one 16 MB flash with the firmware's
partition table, QEMU stopped and started in between (a power cycle): the
first boot hears a device on the LAN side and saves the Reticulum stack's
files to LittleFS; the second must reach that device from the backbone
before it announces again, and still block a destination never heard.
"""
import argparse, os, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
FLASH = 16 << 20
BOOT_APP0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")


def build(pio):
    subprocess.run([pio, "run", "-e", "whitelist", "-d", HERE], check=True, stdout=subprocess.DEVNULL)
    out = os.path.join(HERE, ".pio", "build", "whitelist")
    read = lambda name: open(os.path.join(out, name), "rb").read()
    return {"bootloader": read("bootloader.bin"), "partitions": read("partitions.bin"), "app": read("firmware.bin")}


def write(flash, offset, data):
    with open(flash, "r+b") as f:
        f.seek(offset)
        f.write(data)


def boot(qemu, flash, log, seconds=90):
    """Boots once; the program's EMU lines, or None if it did not finish."""
    process = subprocess.Popen([qemu, "-nographic", "-machine", "esp32s3", "-drive",
                                "file=%s,if=mtd,format=raw" % flash, "-monitor", "none", "-serial", "stdio"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    lines, deadline, buffer, done = [], time.time() + seconds, b"", False
    os.set_blocking(process.stdout.fileno(), False)
    while time.time() < deadline and not done:
        chunk = process.stdout.read()
        if not chunk:
            time.sleep(0.05)
            continue
        buffer += chunk
        while b"\n" in buffer:
            raw, buffer = buffer.split(b"\n", 1)
            line = raw.decode("ascii", "replace").rstrip("\r")
            log.write(line + "\n")
            if line.startswith("EMU "):
                lines.append(line[4:])
            if line == "EMU done" or "Guru Meditation" in line or "abort()" in line:
                done = True
    process.kill()
    process.wait()
    log.write("--- off ---\n")
    log.flush()
    return lines if "done" in lines else None


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--qemu", default=shutil.which("qemu-esp-xtensa") or "qemu-esp-xtensa")
    parser.add_argument("--pio", default="pio")
    parser.add_argument("--keep", help="keep the flash image and the log in this directory")
    args = parser.parse_args()

    image = build(args.pio)
    work = args.keep or tempfile.mkdtemp(prefix="rgnode-qemu-whitelist-")
    os.makedirs(work, exist_ok=True)
    flash = os.path.join(work, "flash.bin")
    with open(flash, "wb") as f:
        f.write(b"\xff" * FLASH)
    write(flash, 0x0, image["bootloader"])
    write(flash, 0x8000, image["partitions"])
    write(flash, 0xE000, open(BOOT_APP0, "rb").read())
    write(flash, 0x10000, image["app"])

    failures = 0
    def check(ok, what):
        nonlocal failures
        print(("  ok    " if ok else "  FAIL  ") + what)
        failures += 0 if ok else 1

    with open(os.path.join(work, "qemu.log"), "w") as log:
        first = boot(args.qemu, flash, log) or []
        check("boot first" in first, "first boot on blank flash")
        check("route learnt" in first, "the device's announce on the LAN side gives a route")
        check("first passed yes" in first, "a packet for it from the backbone is passed on")
        check("saved yes" in first, "the stack's files are saved to LittleFS")
        after = boot(args.qemu, flash, log) or []
        check("boot after" in after, "second boot, after a power cycle, finds the files")
        check("route restored" in after, "the route is restored from flash")
        check("after passed yes" in after, "a packet for the device from the backbone is passed on, before it announces again")
        check("unknown blocked yes" in after, "one for a destination never heard is still blocked")
    print("qemu_whitelist: %d checks, %d failed%s" % (8, failures, "" if args.keep else ""))
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
