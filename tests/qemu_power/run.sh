#!/bin/sh
# The battery guard's board code on an emulated ESP32-S3 (drive.py; POWER_GUARD.md, "Tests").
# Needs Espressif's QEMU as `qemu-esp-xtensa` and PlatformIO with the espressif32
# platform the firmware builds with (--pio, default pio). About a minute.
exec python3 "$(cd "$(dirname "$0")" && pwd)/drive.py" "$@"
