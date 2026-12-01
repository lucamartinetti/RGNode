#!/bin/sh
# Builds host_node, RTNode's transport for a host (host_node.cpp).
#
#   build.sh <out dir> [<source tree>] [-D flags...]
#
# The source tree is this checkout unless another is given (run.sh --before
# gives an older one). The libraries the firmware build fetched are used, so
# `pio run -e rtnode_heltec_v4` has to have run once in this checkout.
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
deps=$checkout/.pio/libdeps/rtnode_heltec_v4
if [ ! -d "$deps/ArduinoJson" ]; then
    echo "build.sh: $deps/ArduinoJson is missing; run 'pio run -e rtnode_heltec_v4' once" >&2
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
flags="-std=gnu++17 -O2 -w -DHAS_RNS -DRNS_USE_FS -DMSGPACK_USE_BOOST=OFF -DFIREWALL_MODE $*"
# The telemetry responder is this checkout's; an older tree's transport does
# not have what it calls.
if [ "$tree" = "$checkout" ]; then
    flags="$flags -DHOST_NODE_TELEMETRY"
fi
includes="-include $here/arduino_shim.h -I$tree/lib/microReticulum/src $crypto_includes -I$deps/MsgPack -I$deps/ArduinoJson/src -I$deps/ArxContainer -I$deps/ArxTypeTraits -I$deps/DebugLog"

objects=""
jobs=""
for source in "$tree"/lib/microReticulum/src/*.cpp "$tree"/lib/microReticulum/src/*/*.cpp \
              "$tree"/lib/microReticulum/src/Utilities/tlsf.c $crypto_sources "$here"/host_node.cpp; do
    object=$out/obj/$(echo "$source" | sed 's#[/.]#_#g').o
    objects="$objects $object"
    case "$source" in
        *.c) cc -O2 -w -c "$source" -o "$object" & ;;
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
c++ -o "$out/host_node" $objects $crypto_libs
