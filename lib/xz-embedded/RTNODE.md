# XZ Embedded in RTNode

This folder holds the decoder of [XZ Embedded](https://tukaani.org/xz/embedded.html)
(https://github.com/tukaani-project/xz-embedded) at its release `v2024-12-30`
(upstream commit `ae63ae3a36ed01724674e8f3d750dc47bf125410`), which
decompresses the payload of a firmware update (`FwReceiver.h`,
`FIRMWARE_UPDATE.md` at the repository root).

XZ Embedded is under the BSD Zero Clause License, kept in [COPYING](COPYING).

## What is included

Unchanged, in `src/`: `xz.h`, `xz_private.h`, `xz_stream.h`, `xz_lzma2.h`,
`xz_crc32.c`, `xz_dec_stream.c`, `xz_dec_lzma2.c`, and `xz_config.h` from
upstream's `userspace/`. The BCJ filters, CRC64, SHA-256 and the tools are
left out: a payload is an LZMA2 stream with a CRC32, as
`tools/rtnode_bundle.py` writes it.

It is compiled with `XZ_DEC_PREALLOC`: the decoder takes its dictionary
(64 KiB) when it starts and no memory after that, and a stream that asks for
more is refused.

`library.json` is RTNode's (GNU GPL v3, `LICENSE` at the repository root).
The root `build_src_filter` in `platformio.ini` keeps the folder out of
every environment that does not list the library.
