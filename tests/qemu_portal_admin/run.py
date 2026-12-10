"""Run the portal login test with PlatformIO and Espressif's QEMU (ESP32-S3)."""
import argparse
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import zxingcpp

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "qemu_power"))
from drive import Board


def check_displays(lines):
    expected = {(width, mode) for width in (64, 128) for mode in ("default", "fixed", "open", "maximum")}
    expected.add((64, "rotated"))
    seen = set()
    for line in lines:
        if not line.startswith("OLED "):
            print(line)
            continue
        _, width_text, mode, ssid, encoded = line.split()
        width = int(width_text)
        bitmap = bytes.fromhex(encoded)
        if len(bitmap) != 1024:
            raise ValueError(f"Incomplete OLED frame ({width}, {mode})")
        pixels = bytes(255 if byte & (128 >> bit) else 0 for byte in bitmap for bit in range(8))
        view = zxingcpp.ImageView(pixels, width, 8192 // width, zxingcpp.ImageFormat.Lum)
        result = zxingcpp.read_barcode(view)
        if result is None or result.text != f"WIFI:T:nopass;S:{ssid};;":
            raise ValueError(f"Incorrect WiFi QR on the {width}-pixel OLED ({mode})")
        seen.add((width, mode))
    if seen != expected:
        raise ValueError(f"Missing or unexpected OLED frames: {seen ^ expected}")
    print(f"PASS decoded the public network from all {len(seen)} native OLED frames")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pio", default="pio")
    parser.add_argument("--qemu", default="qemu-system-xtensa")
    args = parser.parse_args()
    subprocess.run([args.pio, "run", "-d", str(HERE), "-e", "portal_admin"], check=True)
    build = HERE / ".pio/build/portal_admin"
    core = Path(os.environ.get("PLATFORMIO_CORE_DIR", Path.home() / ".platformio"))
    boot_app = core / "packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin"

    with tempfile.TemporaryDirectory() as work:
        flash = Path(work) / "flash.bin"
        image = bytearray(b"\xff" * (8 << 20))
        for offset, path in [(0, build / "bootloader.bin"), (0x8000, build / "partitions.bin"),
                             (0xe000, boot_app), (0x10000, build / "firmware.bin")]:
            data = path.read_bytes()
            image[offset:offset + len(data)] = data
        flash.write_bytes(image)
        board = Board(args.qemu, flash, Path(work) / "board.log")
        board.power_on()
        try:
            result, lines = board.until(r"^PORTAL TEST (PASSED|FAILED)", seconds=600)
            check_displays(lines)
            return 0 if result and result[1] == "PASSED" else 1
        finally:
            board.power_off()


if __name__ == "__main__":
    sys.exit(main())
