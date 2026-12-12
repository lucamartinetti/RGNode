#!/usr/bin/env python3
"""The setup Wi-Fi's access (PortalAccess.h, PortalScreen.h) on an emulated ESP32-S3.

    drive.py [--qemu QEMU] [--pio PIO] [--keep DIR]

Builds src/, boots it in Espressif's QEMU and reads what it prints. The
program saves each choice of the setup page through the node's own storage
on the emulated flash and reads it back: nothing stored, a passphrase the
node makes (twice), the owner's own, one that is refused, open again, the
owner's kept, and a damaged one. For each it prints the access the node
decides on and the display it draws, turned both ways. Each display is then
read as a camera would: scaled up, with the dark surround a display has,
through a QR decoder (zxing-cpp).

What this does not cover: the access point itself (QEMU has no Wi-Fi), and
a real camera in front of a real display. About a minute.
"""
import argparse, importlib.util, os, shutil, subprocess, sys, tempfile

import zxingcpp

HERE = os.path.dirname(os.path.abspath(__file__))
# Board and Report are the battery guard test's (tests/qemu_power/drive.py).
_spec = importlib.util.spec_from_file_location(
    "qemu_power_drive", os.path.join(os.path.dirname(HERE), "qemu_power", "drive.py"))
power = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(power)

SSID = "RGNode-Setup"
ALPHABET = set("ABCDEFGHJKLMNPQRSTUVWXYZ23456789")


def build(pio, work):
    subprocess.run([pio, "run", "-e", "access", "-d", HERE], check=True, stdout=subprocess.DEVNULL)
    out = os.path.join(HERE, ".pio", "build", "access")
    image = bytearray(b"\xff" * (8 << 20))
    boot_app0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")
    for offset, path in ((0x0, os.path.join(out, "bootloader.bin")), (0x8000, os.path.join(out, "partitions.bin")),
                         (0xE000, boot_app0), (0x10000, os.path.join(out, "firmware.bin"))):
        data = open(path, "rb").read()
        image[offset:offset + len(data)] = data
    flash = os.path.join(work, "flash.bin")
    open(flash, "wb").write(image)
    return flash


def pixels(width, height, data):
    """Rows of 0 (dark) and 1 (lit) from a GFXcanvas1 buffer: a row is whole bytes, the first pixel the top bit."""
    stride = (width + 7) // 8
    return [[(data[y * stride + x // 8] >> (7 - x % 8)) & 1 for x in range(width)] for y in range(height)]


def as_seen(rows, scale=4, surround=24):
    """The display as a camera has it: every pixel a square, dark all round. A greyscale image."""
    width, height = len(rows[0]) * scale + 2 * surround, len(rows) * scale + 2 * surround
    image = bytearray(width * height)
    for y, row in enumerate(rows):
        line = bytearray(width)
        for x, lit in enumerate(row):
            if lit:
                line[surround + x * scale:surround + (x + 1) * scale] = b"\xff" * scale
        for repeat in range(scale):
            start = (surround + y * scale + repeat) * width
            image[start:start + width] = line
    return bytes(image), width, height


def read_code(rows):
    image, width, height = as_seen(rows)
    found = zxingcpp.read_barcodes(zxingcpp.ImageView(image, width, height, zxingcpp.ImageFormat.Lum),
                                   formats=zxingcpp.BarcodeFormat.QRCode)
    return found[0].text if found else None


def pane(rows, turned_wide, second):
    """One of the two panes of 64 x 64: beside each other on a wide display, under each other on a tall one."""
    x0, y0 = ((64, 0) if turned_wide else (0, 64)) if second else (0, 0)
    return [row[x0:x0 + 64] for row in rows[y0:y0 + 64]]


def run(board, report):
    board.power_on()
    m, lines = board.until(r"^PORTAL ACCESS DONE", 120)
    if not report.check(m is not None, "the program ran to its end"):
        print("\n".join(lines[-20:]))
        return
    report.check(any(l.strip() == "PORTAL ACCESS qr=1" for l in lines), "the framework's QR generator is there")

    access, saves, displays = {}, {}, {}
    for line in lines:
        part = line.split()
        if part[:1] == ["ACCESS"]:
            access[part[1]] = dict(field.split("=", 1) for field in part[2:])
        elif part[:1] == ["SAVE"]:
            saves[part[1]] = dict(field.split("=", 1) for field in part[2:])
        elif part[:1] == ["OLED"]:
            width, height = int(part[2]), int(part[3])
            displays[(part[1], width, height)] = pixels(width, height, bytes.fromhex(part[4]))
    report.check(len(access) == 8 and len(saves) == 7 and len(displays) == 18,
                 "eight setups and a failed start, each on a display turned both ways: %d, %d, %d"
                 % (len(access), len(saves), len(displays)))

    def shown(name):
        return [(displays[(name, w, h)], w > h, "wide" if w > h else "tall") for w, h in ((128, 64), (64, 128))]

    def is_open(name, why):
        report.check(access[name]["mode"] == "0" and access[name]["passphrase"] == "-", why)
        for rows, wide, turned in shown(name):
            text = read_code(rows)
            report.check(text == "WIFI:T:nopass;S:%s;;" % SSID, "%s display: the code joins the open network: %r" % (turned, text))

    def is_made(name, why):
        passphrase = access[name]["passphrase"]
        report.check(access[name]["mode"] == "1" and len(passphrase) == 12 and set(passphrase) <= ALPHABET,
                     "%s: %s" % (why, passphrase))
        report.check(access[name]["grouped"] == "-".join(passphrase[i:i + 4] for i in (0, 4, 8)), "read out in fours")
        for rows, wide, turned in shown(name):
            text = read_code(rows)
            report.check(text == "WIFI:T:WPA;S:%s;P:%s;;" % (SSID, passphrase),
                         "%s display: the code joins the network with it: %r" % (turned, text))
            # 29 modules of two pixels in a pane of 64: three lit pixels all round.
            code = pane(rows, wide, True)
            margin = [code[y][x] for y in range(64) for x in range(64) if min(x, y, 63 - x, 63 - y) < 3]
            report.check(all(margin), "%s display: a lit margin of three pixels all round the code" % turned)
            words = pane(rows, wide, False)
            report.check(not any(words[y][x] for y in range(61, 64) for x in range(64)) and any(words[60]),
                         "%s display: the passphrase ends clear of the pane's edge" % turned)
        return passphrase

    def is_own(name, why):
        report.check(access[name]["mode"] == "2" and access[name]["passphrase"] == "the-owner's-own", why)
        for rows, wide, turned in shown(name):
            report.check(read_code(rows) is None and not any(any(row) for row in pane(rows, wide, True)),
                         "%s display: no code, and the pane it would be in stays dark" % turned)
            report.check(any(any(row) for row in pane(rows, wide, False)), "%s display: the words are there" % turned)

    print("a node on which nothing was stored")
    report.check(saves["fresh"]["mode"] == "0" and saves["fresh"]["has"] == "0", "nothing in its storage")
    is_open("fresh", "an open setup, no passphrase")

    print("saved: a passphrase the node makes")
    report.check(saves["made"] == {"what": "1", "kept": "1", "mode": "1", "has": "0"}, "the choice is stored: %r" % saves["made"])
    made = is_made("made", "twelve characters of the alphabet")
    again = is_made("made-again", "and at the next setup")
    report.check(made != again, "a new one each time: %s, %s" % (made, again))

    print("saved: the owner's own passphrase")
    report.check(saves["own"] == {"what": "2", "kept": "1", "mode": "2", "has": "1"}, "choice and passphrase are stored: %r" % saves["own"])
    is_own("own", "read back from storage as typed")

    print("saved: a passphrase WPA2 would not take")
    report.check(saves["own-refused"] == {"what": "3", "kept": "1", "mode": "2", "has": "1"},
                 "refused, what was stored stays: %r" % saves["own-refused"])
    is_own("own-refused", "the setup after asks for the one from before")

    print("saved: open again, then the owner's with the field left empty")
    report.check(saves["open"] == {"what": "1", "kept": "1", "mode": "0", "has": "1"},
                 "open is stored, the passphrase stays in storage: %r" % saves["open"])
    is_open("open", "an open setup")
    report.check(saves["own-kept"] == {"what": "1", "kept": "1", "mode": "2", "has": "1"}, "the choice alone is stored: %r" % saves["own-kept"])
    is_own("own-kept", "the passphrase kept from before is asked for")

    print("the owner's passphrase damaged in storage")
    is_made("own-damaged", "the node makes one instead")

    print("the access point did not start with its passphrase")
    for rows, wide, turned in shown("failed"):
        report.check(any(any(row) for row in pane(rows, wide, False)) and not any(any(row) for row in pane(rows, wide, True))
                     and read_code(rows) is None, "%s display: words, and no code" % turned)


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
    work = args.keep or tempfile.mkdtemp(prefix="rgnode-qemu-portal-access-")
    os.makedirs(work, exist_ok=True)
    report = power.Report()
    board = power.Board(args.qemu, build(args.pio, work), os.path.join(work, "board.log"))
    try:
        run(board, report)
    finally:
        board.power_off()
        if not args.keep:
            shutil.rmtree(work, ignore_errors=True)
    print("\n%d checks, %d failed" % (report.passed + report.failed, report.failed))
    return 1 if report.failed or not report.passed else 0


if __name__ == "__main__":
    sys.exit(main())
