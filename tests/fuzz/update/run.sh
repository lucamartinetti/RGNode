#!/bin/sh
# Fuzzes what the firmware update code reads: messages and manifests from the
# network (fuzz_messages.cpp), a manifest's fields under a good signature
# (fuzz_manifest_body.cpp), and a payload in the image builder
# (fuzz_builder.cpp). libFuzzer, with the address and undefined-behaviour
# sanitizers. A fault ends the run with the input that caused it.
#
#   run.sh [seconds for each, default 120] [directory to keep the corpus in]
#
# Apart from ../run.sh (the stack's fuzz targets, run in CI), whose Makefile
# builds every fuzz_*.cpp beside it.
#
# Needs clang with libFuzzer, and libsodium.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
seconds=${1:-120}
work=${2:-$(mktemp -d)}
mkdir -p "$work/bin" "$work/messages" "$work/body" "$work/builder"

flags="-g -O1 -fsanitize=fuzzer,address,undefined -fno-sanitize-recover=all -DXZ_DEC_PREALLOC"
objects=""
for c_source in lib/detools/rgnode/detools_rgnode.c lib/xz-embedded/src/xz_crc32.c lib/xz-embedded/src/xz_dec_lzma2.c lib/xz-embedded/src/xz_dec_stream.c; do
    object="$work/bin/$(basename "$c_source" .c).o"
    clang -std=gnu99 -g -O1 -w -fsanitize=fuzzer-no-link,address,undefined -fno-sanitize-recover=all -DXZ_DEC_PREALLOC -c "$root/$c_source" -o "$object"
    objects="$objects $object"
done
c++ -std=c++17 -O1 -o "$work/bin/seeds" "$here/seeds.cpp"
"$work/bin/seeds" "$work"

status=0
for target in messages:fuzz_messages manifest_body:fuzz_manifest_body builder:fuzz_builder; do
    name=${target#*:}
    corpus=${target%%:*}
    [ "$corpus" = manifest_body ] && corpus=body
    extra=""
    [ "$name" = fuzz_builder ] && extra=$objects
    # shellcheck disable=SC2086
    clang++ -std=c++17 $flags -o "$work/bin/$name" "$here/$name.cpp" $extra -lsodium
    echo "== $name, $seconds s"
    if ! "$work/bin/$name" -max_total_time="$seconds" -max_len=4096 -print_final_stats=1 -artifact_prefix="$work/$name-" "$work/$corpus" \
            > "$work/$name.log" 2>&1; then
        status=1
        echo "FAULT in $name; see $work/$name.log"
        tail -30 "$work/$name.log"
    else
        grep -E "stat::number_of_executed_units|stat::new_units_added" "$work/$name.log" | tr '\n' ' '
        grep -E "cov: " "$work/$name.log" | tail -1 | sed 's/.*\(cov: [0-9]*\).*/\1/'
    fi
done
exit $status
