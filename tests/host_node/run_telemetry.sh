#!/bin/sh
# Builds RGNode's transport and telemetry responder for the host and runs
# the telemetry scenarios against Python LXMF (telemetry_interop.py;
# CONTRACT_TESTS.md, "Telemetry over LXMF, on a host").
#
#   run_telemetry.sh [telemetry_interop.py options]
#
# Needs a Python with rns 1.6.1 and lxmf 1.3.1 or later (--python, default
# python3), and `pio run -e rgnode_heltec_v4` to have fetched the firmware's
# libraries. Takes about fifteen minutes, most of it waiting for paths to go
# stale.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
nodes=$(mktemp -d)
trap 'rm -rf "$nodes"' EXIT

# A requester gets a reply every 8 seconds, not every 60, so that the run
# does not spend its time waiting for that.
"$here/build.sh" "$nodes/quick" -DTELEMETRY_REPLY_INTERVAL_S=8

python=python3
for argument in "$@"; do
    if [ "${previous:-}" = "--python" ]; then python=$argument; fi
    previous=$argument
done
"$python" "$here/telemetry_interop.py" --node "$nodes/quick/host_node" "$@"
