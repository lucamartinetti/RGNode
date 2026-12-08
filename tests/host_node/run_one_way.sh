#!/bin/sh
# Builds the node for the host twice, as it is now and as it was in a
# release from before 2.0.4, and runs the scenarios of a node that hears a
# neighbour which does not hear it (one_way_interop.py; CONTRACT_TESTS.md,
# "A neighbour that is heard and does not hear").
#
#   run_one_way.sh [--old TAG] [one_way_interop.py options]
#
# --old is the release the old node is built from, whole and with its own
# host_node.cpp (default v2.0.2). Needs what run_update.sh needs, and a C
# compiler for the clock (clock_shift.c). Takes about twenty-five minutes.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
checkout=$(cd "$here/../.." && pwd)
nodes=$(mktemp -d)
trap 'rm -rf "$nodes"' EXIT

old=v2.0.2
if [ "${1:-}" = "--old" ]; then
    old=$2
    shift 2
fi

# A reply every 8 seconds and not every 60, and a trial that may be a minute
# long, as in the other runs.
flags="-DTELEMETRY_REPLY_INTERVAL_S=8 -DFWUPDATE_TRIAL_MINUTES_MIN=1"
# shellcheck disable=SC2086
"$here/build.sh" "$nodes/now" $flags -DNODE_SETTINGS_TRIAL_MINUTES_MIN=1

mkdir -p "$nodes/old-tree/.pio"
git -C "$checkout" archive "$old" | tar -x -C "$nodes/old-tree"
ln -s "$checkout/.pio/libdeps" "$nodes/old-tree/.pio/libdeps"
# shellcheck disable=SC2086
"$nodes/old-tree/tests/host_node/build.sh" "$nodes/old" $flags

python=python3
for argument in "$@"; do
    if [ "${previous:-}" = "--python" ]; then python=$argument; fi
    previous=$argument
done
"$python" "$here/one_way_interop.py" --old-node "$nodes/old/host_node" --node "$nodes/now/host_node" "$@"
