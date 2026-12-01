#!/bin/sh
# The cryptography against Reticulum's vectors on an emulated ESP32-S3
# (drive.py). Needs Espressif's QEMU as `qemu-esp-xtensa` and PlatformIO
# (--pio, default pio).
exec python3 "$(cd "$(dirname "$0")" && pwd)/drive.py" "$@"
