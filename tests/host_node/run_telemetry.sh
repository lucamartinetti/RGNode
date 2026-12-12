#!/bin/sh
# Builds RGNode's transport and telemetry responder for the host and runs
# the telemetry scenarios against Python LXMF (telemetry_interop.py;
# CONTRACT_TESTS.md, "Telemetry over LXMF, on a host").
#
#   run_telemetry.sh [telemetry_interop.py options]
#
# Needs a Python with rns 1.6.1 and lxmf 1.3.1 or later (--python, default
# python3), and `pio run -e rgnode_heltec_v4` to have fetched the firmware's
# libraries. Takes about twenty minutes, most of it waiting for paths to go
# stale.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
nodes=$(mktemp -d)
trap 'rm -rf "$nodes"' EXIT

# A requester gets a reply every 8 seconds, not every 60, so that the run
# does not spend its time waiting for that; and a link request is answered
# every 2 seconds after the first four, not every 60. The second node takes
# no links, as firmware up to 2.0.5 (the run links-off).
"$here/build.sh" "$nodes/quick" -DTELEMETRY_REPLY_INTERVAL_S=8 -DLXMF_LINK_EVERY_S=2
"$here/build.sh" "$nodes/no-links" -DTELEMETRY_REPLY_INTERVAL_S=8 -DLXMF_LINKS=0

python=python3
for argument in "$@"; do
    if [ "${previous:-}" = "--python" ]; then python=$argument; fi
    previous=$argument
done
"$python" "$here/telemetry_interop.py" --node "$nodes/quick/host_node" --node-no-links "$nodes/no-links/host_node" "$@"
