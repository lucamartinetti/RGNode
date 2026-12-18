// The tests of test_fw_receiver.cpp once more, with a build that reads the
// payload a byte at a time and takes the patch out of it five bytes at a
// time: the address map's head, the map and the patch's own header all
// arrive in parts, wherever the decompression stops. (detools, given its
// header in two parts, takes a good patch for a corrupt one: FwReceiver.h,
// Builder::feed.) Run with tests/native/run.sh — no board needed.
//
// build-c: lib/detools/rgnode/detools_rgnode.c lib/xz-embedded/src/xz_crc32.c lib/xz-embedded/src/xz_dec_lzma2.c lib/xz-embedded/src/xz_dec_stream.c
// build-libs: -lsodium
// build-flags: -fsanitize=address,undefined -fno-sanitize-recover=all -DXZ_DEC_PREALLOC -DFWUPDATE_BUILD_IN_SIZE=1 -DFWUPDATE_BUILD_OUT_SIZE=5

#include "test_fw_receiver.cpp"
