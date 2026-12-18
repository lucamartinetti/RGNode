#!/bin/sh
# Runs generated programs through the firmware update code on a host: COUNT
# pairs of small programs shaped as ESP32-S3 app images (fw_programs.py; a
# function, a text and a variable more in the second, of random sizes, with
# the segments cut and ordered in the same way or in another, forwards and
# backwards), each as an address-aware bundle of tools/rgnode_bundle.py
# (payload format 2, whether or not it is the smaller one), built by the
# node's code (FwReceiver.h) twice: as the firmware reads the stream, and a
# few bytes at a time. Every image built is compared with the one meant.
#
#   fw_random_programs.sh [--python PYTHON] [COUNT [SEED]]     (100 pairs, seed 1)
#
# PYTHON needs the `cryptography` and `detools` packages.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
python=python3
if [ "${1:-}" = "--python" ]; then python=$2; shift 2; fi
count=${1:-100}
seed=${2:-1}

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
libs=$(sed -n 's|^// build-libs: ||p' "$test_source")
# shellcheck disable=SC2086
c++ -std=c++17 -O1 -Wall -Wextra -Werror $flags -o "$out/receiver" "$test_source" $objects $libs
# shellcheck disable=SC2086
c++ -std=c++17 -O1 -Wall -Wextra -Werror $flags -DFWUPDATE_BUILD_IN_SIZE=3 -DFWUPDATE_BUILD_OUT_SIZE=7 -o "$out/receiver_pieces" "$test_source" $objects $libs

public=$($python - "$root" "$here" "$out" "$count" "$seed" <<'PY'
import os
import random
import sys

root, here, out, count, seed = sys.argv[1], sys.argv[2], sys.argv[3], int(sys.argv[4]), int(sys.argv[5])
sys.path.insert(0, os.path.join(root, "tools"))
sys.path.insert(0, here)
import fw_programs as programs
import rgnode_bundle as bundles

rng = random.Random(seed)
key = bundles.private_key_from_seed(bytes(rng.randrange(256) for _ in range(32)))
for index in range(count):
    functions = rng.choice((12, 13, 16, 40, 40, 90, 200, 500, rng.randrange(12, 800)))       # aware_images() needs 12
    program_seed = rng.randrange(1, 1 << 20)
    data = 4 * (functions // 2)
    cuts = [0, 0] if rng.random() < 0.4 else [rng.choice((0, 4 * rng.randrange(1, max(2, data // 4)))) for _ in range(2)]
    base, _ = programs.aware_images(functions, program_seed)
    _, new = programs.aware_images(functions, program_seed, cut=cuts[1] if cuts[1] < data else 0)
    if cuts[0] and cuts[0] < data:
        base = programs.program(*programs.program_parts(functions, program_seed), cut=cuts[0])
    if rng.random() < 0.3:
        base, new = new, base
    if rng.random() < 0.05:
        new = programs.program(*programs.program_parts(rng.randrange(4, 60), rng.randrange(1, 1 << 20)))   # nothing of the base
    bundle = bundles.make_bundle(key, "heltec_v4", index + 1, new, base=base, payload_format=bundles.PAYLOAD_XZ_DETOOLS_ADDRESSES)
    for name, content in (("old", base), ("new", new), ("bundle", bundle.to_bytes())):
        with open(os.path.join(out, "%s-%d" % (name, index)), "wb") as handle:
            handle.write(content)
print(bundles.public_bytes(key).hex())
PY
)

status=0
index=0
while [ "$index" -lt "$count" ]; do
    for receiver in receiver receiver_pieces; do
        if ! result=$("$out/$receiver" "$out/bundle-$index" "$public" heltec_v4 "$out/new-$index" "$out/old-$index" 2>&1); then
            echo "pair $index (seed $seed), $receiver: $result"
            status=1
        fi
    done
    index=$((index + 1))
done
if [ $status -eq 0 ]; then echo "fw_random_programs: $count pairs built as meant, each in two ways"; fi
exit $status
