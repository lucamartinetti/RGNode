#!/bin/sh
# Runs real app images through the firmware update code on a host: for each
# pair OLD.bin NEW.bin it has tools/rgnode_bundle.py make and sign a bundle
# with the difference, one with the address-aware difference (the plain one
# again where that is not smaller), and one with the whole of NEW.bin, and has the node's
# code (FwReceiver.h, on a flash that is memory, the size of a Heltec V4's)
# take each in 256-byte pieces, build the image, and compare it with NEW.bin.
#
#   fw_real_images.sh [--python PYTHON] OLD.bin NEW.bin [OLD.bin NEW.bin ...]
#
# PYTHON needs the `cryptography` and `detools` packages.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
python=python3
if [ "${1:-}" = "--python" ]; then python=$2; shift 2; fi
if [ $# -lt 2 ] || [ $(($# % 2)) -ne 0 ]; then
    sed -n '2,11p' "$0" >&2
    exit 2
fi

out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
test_source=$here/test_fw_receiver.cpp
flags=$(sed -n 's|^// build-flags: ||p' "$test_source")
objects=""
for c_source in $(sed -n 's|^// build-c: ||p' "$test_source"); do
    object="$out/$(basename "$c_source" .c).o"
    # shellcheck disable=SC2086
    cc -std=gnu99 -O2 -w $flags -c "$root/$c_source" -o "$object"
    objects="$objects $object"
done
# shellcheck disable=SC2086
c++ -std=c++17 -O1 -Wall -Wextra -Werror $flags -o "$out/receiver" "$test_source" $objects $(sed -n 's|^// build-libs: ||p' "$test_source")

bundle="$python $root/tools/rgnode_bundle.py"
$bundle keygen "$out/key" --no-passphrase > /dev/null
public=$($bundle pubkey "$out/key" | sed -n 's/^public key  *//p')

status=0
sequence=1
while [ $# -ge 2 ]; do
    old=$1; new=$2; shift 2
    echo "$(basename "$old") -> $(basename "$new")"
    $bundle make --key "$out/key" --board heltec_v4 --sequence $sequence --base "$old" --new "$new" -o "$out/delta" > /dev/null
    printf '  difference: '
    "$out/receiver" "$out/delta" "$public" heltec_v4 "$new" "$old" || status=1
    $bundle make --key "$out/key" --board heltec_v4 --sequence $sequence --base "$old" --new "$new" --address-aware -o "$out/aware" > /dev/null
    printf '  address-aware difference (%s bytes, the plain one %s): ' "$(wc -c < "$out/aware")" "$(wc -c < "$out/delta")"
    "$out/receiver" "$out/aware" "$public" heltec_v4 "$new" "$old" || status=1
    $bundle make --key "$out/key" --board heltec_v4 --sequence $sequence --new "$new" -o "$out/whole" > /dev/null
    printf '  whole:      '
    "$out/receiver" "$out/whole" "$public" heltec_v4 "$new" || status=1
    sequence=$((sequence + 1))
done
exit $status
