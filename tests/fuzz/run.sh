#!/bin/sh
# Builds the fuzz targets (clang, libFuzzer, ASan and UBSan) and runs each.
#
#   run.sh [runs]          each target for this many inputs (default 200000)
#   FUZZ_SEED=n run.sh     another random seed (default 1: the same inputs
#                          every time, as CI runs it)
#
# Every input in regressions/<target>/ runs first: inputs that once crashed
# the node, kept so the bug stays fixed. A crash leaves its input in
# .crash/; copy it into regressions/ with the fix.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
"$here/../host/deps.sh"
make -s -C "$here" -j"$(nproc)" all

# Leaks at exit are the library's static state (as in tests/host).
export ASAN_OPTIONS="${ASAN_OPTIONS:-detect_leaks=0}"
runs=${1:-200000}
seed=${FUZZ_SEED:-1}
rm -rf "$here/.crash"
mkdir -p "$here/.crash"

status=0
for target in inbound link lxmf metrics pack persist; do
    corpus="$here/.corpus/$target"
    log="$here/.crash/$target.log"
    rm -rf "$corpus"
    mkdir -p "$corpus" "$here/regressions/$target"
    if FUZZ_SEEDS="$corpus" "$here/.build/fuzz_$target" -seed="$seed" -runs="$runs" -rss_limit_mb=4096 \
        -max_len=4096 -artifact_prefix="$here/.crash/$target-" -print_final_stats=1 \
        "$corpus" "$here/regressions/$target" >"$log" 2>&1; then
        echo "fuzz_$target: $(grep -o 'number_of_executed_units: *[0-9]*' "$log" | grep -o '[0-9]*$') inputs, $(grep -o 'new_units_added: *[0-9]*' "$log" | grep -o '[0-9]*$') new, no crash"
    else
        sed -n '/^==[0-9]*==ERROR\|runtime error\|Assertion\|terminate called\|deadly signal/,/^SUMMARY/p' "$log" | head -60
        echo "fuzz_$target: CRASHED; the log and the input are in $here/.crash/"
        status=1
    fi
done
exit $status
