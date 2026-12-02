#!/bin/sh
# Builds host_node, RGNode's transport for a host (host_node.cpp).
#
#   build.sh <out dir> [<source tree>] [-D flags...]
#
# The source tree is this checkout unless another is given (run.sh --before
# gives an older one). The libraries the firmware build fetched are used, so
# `pio run -e rgnode_heltec_v4` has to have run once in this checkout.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
checkout=$(cd "$here/../.." && pwd)
out=$1
shift
tree=$checkout
if [ $# -gt 0 ] && [ -d "$1" ]; then
    tree=$(cd "$1" && pwd)
    shift
fi
deps=$checkout/.pio/libdeps/rgnode_heltec_v4
if [ ! -d "$deps/ArduinoJson" ]; then
    echo "build.sh: $deps/ArduinoJson is missing; run 'pio run -e rgnode_heltec_v4' once" >&2
    exit 1
fi
# The tree's cryptography: PSA and libsodium (Cryptography/Backend.h), or,
# for a tree from before them, the Crypto library it used (tests/host/deps.sh
# fetches it).
if [ -f "$tree/lib/microReticulum/src/Cryptography/Backend.h" ]; then
    crypto_includes=$(pkg-config --cflags libsodium tfpsacrypto)
    crypto_sources=""
    crypto_libs=$(pkg-config --libs libsodium tfpsacrypto)
else
    "$checkout/tests/host/deps.sh"
    crypto_includes="-I$checkout/tests/host/.deps/Crypto"
    crypto_sources=$(ls "$checkout"/tests/host/.deps/Crypto/*.cpp)
    crypto_libs=""
fi

mkdir -p "$out/obj"
# The V4 build's flags that reach the library, less the ESP32 allocator.
flags="-std=gnu++17 -O2 -w -DHAS_RNS -DRNS_USE_FS -DFIREWALL_MODE $*"
# The telemetry responder is this checkout's; an older tree's transport does
# not have what it calls.
if [ "$tree" = "$checkout" ]; then
    flags="$flags -DHOST_NODE_TELEMETRY"
fi
# Firmware updates too, with the two libraries they decode a payload with and
# libsodium for its signature.
update_sources=""
update_libs=""
if [ "$tree" = "$checkout" ] && [ -f "$tree/FirmwareUpdateResponder.h" ]; then
    flags="$flags -DHOST_NODE_UPDATE"
    update_sources="$tree/lib/detools/rgnode/detools_rgnode.c $tree/lib/xz-embedded/src/xz_crc32.c $tree/lib/xz-embedded/src/xz_dec_lzma2.c $tree/lib/xz-embedded/src/xz_dec_stream.c"
    update_libs="-lsodium"
fi
includes="-include $here/arduino_shim.h -I$tree/lib/microReticulum/src $crypto_includes -I$deps/ArduinoJson/src"

objects=""
jobs=""
for source in "$tree"/lib/microReticulum/src/*.cpp "$tree"/lib/microReticulum/src/*/*.cpp \
              "$tree"/lib/microReticulum/src/Utilities/tlsf.c $crypto_sources "$here"/host_node.cpp $update_sources; do
    object=$out/obj/$(echo "$source" | sed 's#[/.]#_#g').o
    objects="$objects $object"
    case "$source" in
        *.c) cc -O2 -w -DXZ_DEC_PREALLOC -c "$source" -o "$object" & ;;
        *)   c++ $flags $includes -c "$source" -o "$object" & ;;
    esac
    jobs="$jobs $!"
done
status=0
for job in $jobs; do wait "$job" || status=1; done
if [ $status -ne 0 ]; then
    echo "build.sh: compiling failed" >&2
    exit 1
fi
c++ -o "$out/host_node" $objects $crypto_libs $update_libs
