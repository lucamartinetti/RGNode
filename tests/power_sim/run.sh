#!/bin/sh
# Builds the solar node simulator and checks the battery guard against it
# (POWER_GUARD.md). No board needed; about 40 seconds.
#   tests/power_sim/run.sh              the table and the checks
#   tests/power_sim/run.sh --sweep      the guard's thresholds swept
#   tests/power_sim/run.sh --trace S    a CSV trace of scenario S
#   tests/power_sim/run.sh --events S F starts, brownouts and sleeps of one firmware
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
c++ -std=c++17 -O2 -Wall -Wextra -Werror -o "$out/power_sim" "$here/power_sim.cpp"
if [ $# -eq 0 ]; then set -- --check; fi
"$out/power_sim" "$@"
