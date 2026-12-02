# detools in RGNode

This folder holds the C library of [detools](https://github.com/eerimoq/detools)
0.53.1 (upstream commit `a7cc5383e60959ba5d3f87da9bd7aa04aa39e3c8`), which
applies the patch in a firmware update: the difference between the image a
node runs and the new one (`FwReceiver.h`, `FIRMWARE_UPDATE.md` at the
repository root). The Python package of the same version makes the patches
(`tools/rgnode_bundle.py`).

detools is under the BSD 2-Clause License, kept in [LICENSE](LICENSE).

## What is included

Unchanged, in `src/`: `detools.c` and `detools.h`. Its heatshrink copy, its
command line and its tests are left out.

`rgnode/` is RGNode's own (GNU GPL v3, `LICENSE` at the repository root), and
so is `library.json`:

- `rgnode/detools_rgnode.h` sets what RGNode uses of the library (sequential
  patches without a compression of their own, through callbacks, no file
  access) and includes `detools.h`. The library's structures depend on these
  settings, so RGNode's code includes this header and never `detools.h`.
- `rgnode/detools_rgnode.c` is the one file compiled: `detools.c` with the
  same settings.

The root `build_src_filter` in `platformio.ini` keeps the folder out of
every environment that does not list the library.
