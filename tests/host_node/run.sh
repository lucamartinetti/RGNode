#!/bin/sh
# Builds RGNode's transport for the host, four ways, and runs the network
# stamp scenarios against Python Reticulum (stamp_interop.py; CONTRACT_TESTS.md,
# "Network stamps, on a host").
#
#   run.sh [--before <commit>] [stamp_interop.py options]
#
# --before also builds the tree as it was at <commit>, for the scenarios that
# show what a node did before the change. Needs a Python with rns 1.6.1 or
# later (--python, default python3), and `pio run -e rgnode_heltec_v4` to
# have fetched the firmware's libraries. Takes about a quarter of an hour.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
checkout=$(cd "$here/../.." && pwd)
nodes=$(mktemp -d)
trap 'rm -rf "$nodes"' EXIT

before=""
if [ "${1:-}" = "--before" ]; then
    before=$2
    shift 2
fi

"$here/build.sh" "$nodes/plain"
"$here/build.sh" "$nodes/lenient" -DRNS_REQUIRE_STAMPS=0
"$here/build.sh" "$nodes/off" -DRNS_STAMP_PATH_REQUESTS=0 -DRNS_STAMP_ANNOUNCES=0 -DRNS_REQUIRE_STAMPS=0
"$here/build.sh" "$nodes/busy" -DRNS_ANNOUNCE_STAMP_VALUE=60 -DRNS_REQUIRE_STAMPS=0
if [ -n "$before" ]; then
    mkdir "$nodes/before-tree"
    git -C "$checkout" archive "$before" lib/microReticulum | tar -x -C "$nodes/before-tree"
    "$here/build.sh" "$nodes/before" "$nodes/before-tree"
fi

python=python3
for argument in "$@"; do
    if [ "${previous:-}" = "--python" ]; then python=$argument; fi
    previous=$argument
done
"$python" "$here/stamp_interop.py" --nodes "$nodes" "$@"
