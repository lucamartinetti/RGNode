#!/bin/sh
# Settings and files across a change of ESP32 platform, in Espressif's QEMU
# (drive.py). Needs Espressif's QEMU as `qemu-esp-xtensa` and PlatformIO
# (--pio, default pio). A few minutes the first time (two platforms).
exec python3 "$(cd "$(dirname "$0")" && pwd)/drive.py" "$@"
