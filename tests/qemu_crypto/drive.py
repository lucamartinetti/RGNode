#!/usr/bin/env python3
"""The stack's cryptography against Reticulum's vectors, on an emulated ESP32-S3.

    drive.py [--qemu QEMU] [--pio PIO] [--keep DIR]

Builds src/ (lib/microReticulum's Cryptography on the firmware's platform:
ESP-IDF 6.1's PSA Crypto on the SHA and AES units, and libsodium), boots it
in Espressif's QEMU and reads its verdict over the UART. The host tests
(tests/host/test_crypto_vectors.cpp) check the same vectors with the host's
mbedTLS; this is the board's own build of the libraries. Timings in QEMU are
not the board's.
"""
import argparse, os, shutil, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
FLASH = 16 << 20
BOOT_APP0 = os.path.expanduser("~/.platformio/packages/framework-arduinoespressif32/tools/partitions/boot_app0.bin")


def build(pio):
    subprocess.run([pio, "run", "-e", "crypto", "-d", HERE], check=True, stdout=subprocess.DEVNULL)
    out = os.path.join(HERE, ".pio", "build", "crypto")
    image = bytearray(b"\xff" * FLASH)
    for offset, path in ((0x0, os.path.join(out, "bootloader.bin")), (0x8000, os.path.join(out, "partitions.bin")),
                         (0xE000, BOOT_APP0), (0x10000, os.path.join(out, "firmware.bin"))):
        data = open(path, "rb").read()
        image[offset:offset + len(data)] = data
    return image


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--qemu", default=shutil.which("qemu-esp-xtensa") or "qemu-esp-xtensa")
    parser.add_argument("--pio", default="pio")
    parser.add_argument("--keep", help="keep the flash image and the log in this directory")
    args = parser.parse_args()

    image = build(args.pio)
    work = args.keep or tempfile.mkdtemp()
    os.makedirs(work, exist_ok=True)
    flash = os.path.join(work, "flash.bin")
    open(flash, "wb").write(image)

    # stdin stays open: QEMU's stdio serial writes nothing once it is closed.
    process = subprocess.Popen([args.qemu, "-nographic", "-machine", "esp32s3", "-drive",
                                "file=%s,if=mtd,format=raw" % flash, "-monitor", "none", "-serial", "stdio"],
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    os.set_blocking(process.stdout.fileno(), False)
    seen, buffer, deadline, verdict = [], b"", time.time() + 180, None
    with open(os.path.join(work, "crypto.log"), "w") as log:
        while time.time() < deadline and verdict is None:
            chunk = process.stdout.read()
            if not chunk:
                time.sleep(0.05)
                continue
            buffer += chunk
            while b"\n" in buffer:
                raw, buffer = buffer.split(b"\n", 1)
                line = raw.decode("ascii", "replace").rstrip("\r")
                log.write(line + "\n")
                seen.append(line)
                if line.startswith("EMU FAIL"):
                    print("  " + line)
                if line.startswith("EMU crypto ") or "Guru Meditation" in line or "abort()" in line:
                    verdict = line
    process.kill()
    process.wait()
    if not args.keep:
        shutil.rmtree(work, ignore_errors=True)

    if verdict and verdict.startswith("EMU crypto ") and verdict.endswith(" 0 failed"):
        print("qemu_crypto: %s" % verdict[len("EMU crypto "):])
        return 0
    print("qemu_crypto: FAILED (%s)" % (verdict or "no verdict in 180 s"))
    return 1


if __name__ == "__main__":
    sys.exit(main())
