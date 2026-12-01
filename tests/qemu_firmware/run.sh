#!/bin/sh
# The whole V4 firmware started in Espressif's QEMU, as far as QEMU goes
# (drive.py). Needs `qemu-esp-xtensa` and PlatformIO (--pio, default pio).
exec python3 "$(cd "$(dirname "$0")" && pwd)/drive.py" "$@"
