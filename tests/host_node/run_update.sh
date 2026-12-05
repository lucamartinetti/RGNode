#!/bin/sh
# Builds RGNode's transport and firmware update code for the host and runs
# the update scenarios against Python LXMF and tools/rgnode_update.py
# (update_interop.py; FIRMWARE_UPDATE.md, "Tests").
#
#   run_update.sh [update_interop.py options]
#
# Needs a Python with rns 1.6.1 and lxmf 1.3.1 or later, `cryptography` and
# `detools` (--python, default python3), libsodium, and
# `pio run -e rgnode_heltec_v4` to have fetched the firmware's libraries.
# Takes about ten minutes.
set -eu

here=$(cd "$(dirname "$0")" && pwd)
nodes=$(mktemp -d)
trap 'rm -rf "$nodes"' EXIT

# A trial may be a minute long, not five, so that one can run out here.
"$here/build.sh" "$nodes/quick" -DFWUPDATE_TRIAL_MINUTES_MIN=1 -DNODE_SETTINGS_TRIAL_MINUTES_MIN=1

python=python3
for argument in "$@"; do
    if [ "${previous:-}" = "--python" ]; then python=$argument; fi
    previous=$argument
done
"$python" "$here/update_interop.py" --node "$nodes/quick/host_node" "$@"
