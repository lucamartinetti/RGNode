#!/bin/sh
# RTNode's names on a node became RGNode's in 2.0.0 (CHANGELOG.md): the NVS
# namespace, the settings marker, the seed of the Bluetooth address, the
# telemetry label and the metric names. A node updated from RTNode carries
# its settings over once (FromRTNode.h), and the collector still reads nodes
# on RTNode's firmware. This fails if a new name is not where it belongs, or
# if an old one is used anywhere else in the code.
set -u
cd "$(dirname "$0")/.."

status=0
has() {
    if ! grep -qF -- "$2" "$1"; then
        echo "old_names: $1 does not have: $2"
        status=1
    fi
}

# The NVS namespace: stamps, telemetry, the advert settings, the identity's copy
has StampStore.h   'STAMP_STORE_NVS_NS = "rgnode";'
has Telemetry.h    'TELEMETRY_NVS_NS    = "rgnode";'
has Advertise.h    'ADV_NVS_NS   = "rgnode";'
has IdentityKeep.h 'prefs.begin("rgnode", true)'
has IdentityKeep.h 'prefs.begin("rgnode", false)'
has FromRTNode.h   'NAMESPACE[]     = "rgnode";'
# The seed of the Bluetooth address
has BleInterface.h ': "rgnode-ble";'
# The settings marker, "RG", as FromRTNode.h writes it
has FirewallMode.h '#define FIREWALL_APP_MARKER0 0x52'
has FirewallMode.h '#define FIREWALL_APP_MARKER1 0x47'
has FromRTNode.h   'MARKER[2]     = {0x52, 0x47};'
# Telemetry: the custom sensor's label, and every metric named rgnode_*
has Metrics.h      'CUSTOM_LABEL[] = "rgnode";'
has tools/rgnode_telemetry.py 'CUSTOM_LABEL = "rgnode"'
others=$(grep -E '^\s*\{ No::[A-Za-z]+, +"' Metrics.h | grep -vE '^\s*\{ No::[A-Za-z]+, +"rgnode_' || true)
if [ -n "$others" ]; then
    echo "old_names: Metrics.h has metric names not starting rgnode_:"
    echo "$others"
    status=1
fi

# The old names in code: only where a node's settings are moved, where the
# collector reads RTNode's replies, and in their tests.
allowed='^(FromRTNode\.h|tools/rgnode_telemetry\.py|tests/old_names\.sh|tests/native/test_from_rtnode\.cpp|tests/qemu_upgrade/src/from_rtnode\.cpp|tests/qemu_upgrade/drive\.py|tests/collector_checks\.py):'
# Comments may say where a name came from.
found=$(git ls-files -z -- '*.h' '*.c' '*.cpp' '*.ino' '*.py' '*.sh' ':!docs/' ':!lib/CherryUSB/' \
        | xargs -0 grep -nE '"rtnode"|'"'"'rtnode'"'"'|rtnode-ble|"rtnode_|\brtnode_[a-z]+_(total|seconds|volts|bytes|ratio|dbm|db|info|up)\b|FIREWALL_APP_MARKER1 0x54' \
        | grep -vE "$allowed" | grep -vE '^[^:]+:[0-9]+:[[:space:]]*(//|#|\*)' || true)
if [ -n "$found" ]; then
    echo "old_names: RTNode's names used outside FromRTNode.h and the collector:"
    echo "$found"
    status=1
fi

[ $status -eq 0 ] && echo "old_names: RGNode's names in place; RTNode's only where a node's settings are moved"
exit $status
