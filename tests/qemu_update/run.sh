#!/bin/sh
# Runs the firmware update code on an emulated ESP32-S3 with the real
# bootloader (drive.py; FIRMWARE_UPDATE.md, "Tests"), and starts the whole
# firmware there once.
#
#   run.sh [drive.py options]
#
# Needs Espressif's QEMU as `qemu-esp-xtensa` (https://github.com/espressif/qemu;
# on Arch Linux the package qemu-esp-xtensa-git), PlatformIO with the
# espressif32 platform the firmware builds with (--pio, default pio), and a
# Python with `cryptography` and `detools` (--python, default python3). About
# five minutes.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
python=python3
skip=0
for argument in "$@"; do
    if [ "$skip" = 1 ]; then python=$argument; skip=0; shift; continue; fi
    if [ "$argument" = "--python" ]; then skip=1; shift; continue; fi
    set -- "$@" "$argument"
    shift
done
exec "$python" "$here/drive.py" "$@"
