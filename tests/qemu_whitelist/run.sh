#!/bin/sh
# The firewall's whitelist of local devices across a restart, on an emulated
# ESP32-S3 with LittleFS on flash (drive.py; RETICULUM_BEHAVIOUR.md §12).
# Needs Espressif's QEMU as `qemu-esp-xtensa` and PlatformIO (--pio, default
# pio). About a minute after the first build.
exec python3 "$(cd "$(dirname "$0")" && pwd)/drive.py" "$@"
