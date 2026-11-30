#!/bin/sh
# Builds and runs the host tests of the Reticulum stack (see harness.h), with
# AddressSanitizer and UndefinedBehaviorSanitizer. Usage: run.sh [test_name...]
set -eu

here=$(cd "$(dirname "$0")" && pwd)
"$here/deps.sh"
make -s -C "$here" -j"$(nproc)" all

# Leak reports at exit are the library's static state (paths, links, and
# shared_ptr cycles it never frees); growth is tested where it matters.
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"

status=0
if [ $# -eq 0 ]; then set -- $(cd "$here/.build" && ls test_* | grep -v '\.d$'); fi
for name in "$@"; do
    "$here/.build/$name" || { echo "$name: FAILED"; status=1; }
done
exit $status
