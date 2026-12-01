#!/bin/sh
# Names that stay RTNode's after the rename to rttNode (CHANGELOG.md, 2.0.0).
# A node updated from RTNode must keep what it stored, its Bluetooth address,
# and the names its collector, dashboards and alerts know it by. A rename that
# touches one of these breaks updated nodes, so this fails if any line below
# is no longer in the source exactly as written.
set -u
cd "$(dirname "$0")/.."

status=0
keep() {
    if ! grep -qF -- "$2" "$1"; then
        echo "kept_names: $1 no longer has: $2"
        status=1
    fi
}

# NVS namespace: stamps, telemetry, the advert settings, the identity's copy
keep StampStore.h   'STAMP_STORE_NVS_NS = "rtnode";'
keep Telemetry.h    'TELEMETRY_NVS_NS    = "rtnode";'
keep Advertise.h    'ADV_NVS_NS   = "rtnode";'
keep IdentityKeep.h 'prefs.begin("rtnode", true)'
keep IdentityKeep.h 'prefs.begin("rtnode", false)'
# The seed of the Bluetooth address
keep BleInterface.h 'seed.append((const uint8_t*)"rtnode-ble", 10);'
# The settings marker, "RT"
keep FirewallMode.h '#define FIREWALL_APP_MARKER0 0x52'
keep FirewallMode.h '#define FIREWALL_APP_MARKER1 0x54'
# Telemetry: the custom sensor's label, and every metric named rtnode_*
keep Metrics.h      'CUSTOM_LABEL[] = "rtnode";'
others=$(grep -E '^\s*\{ No::[A-Za-z]+, +"' Metrics.h | grep -vE '^\s*\{ No::[A-Za-z]+, +"rtnode_' || true)
if [ -n "$others" ]; then
    echo "kept_names: Metrics.h has metric names not starting rtnode_:"
    echo "$others"
    status=1
fi
count=$(grep -cE '^\s*\{ No::[A-Za-z]+, +"rtnode_' Metrics.h)
if [ "$count" -lt 20 ]; then
    echo "kept_names: Metrics.h lists $count rtnode_ metrics; its table has moved, update this check"
    status=1
fi

[ $status -eq 0 ] && echo "kept_names: all $((9 + count)) names as RTNode had them"
exit $status
