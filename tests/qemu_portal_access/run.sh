#!/bin/sh
# The setup Wi-Fi's passphrase and the display that shows it, on an emulated
# ESP32-S3, with the QR code read back (drive.py). Needs Espressif's QEMU as
# `qemu-esp-xtensa`, PlatformIO with the espressif32 platform the firmware
# builds with (--pio, default pio) and a Python with zxing-cpp (--python,
# default python3). About a minute.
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
