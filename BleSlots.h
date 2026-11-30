// ─────────────────────────────────────────────────────────────────────────────
//  BleSlots.h — when a Bluetooth peer's slot is taken back
//
//  BleInterface.h has four slots, one per connected peer. Two kinds of peer
//  held a slot until the node restarted: one that connects and never says
//  who it is, and one whose disconnect event was lost (the control queue was
//  full). No Arduino here: tests/native/test_ble_protocols.cpp checks it.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef BLE_SLOTS_H
#define BLE_SLOTS_H

#include <stdint.h>

namespace ble {
namespace slots_policy {

// Columba writes its identity on connecting, and Prns says hello: half a
// minute is plenty.
static const uint32_t IDENTIFY_WITHIN_MS = 30000;
static const uint32_t CHECK_EVERY_MS = 5000;

enum class Action { Keep, Release, Disconnect };

// connection_exists: the Bluetooth stack still has the connection.
// now_ms and connected_ms are millis() readings (wrap-safe).
inline Action check(bool connection_exists, bool identified, uint32_t now_ms, uint32_t connected_ms) {
    if (!connection_exists) return Action::Release;
    if (!identified && (uint32_t)(now_ms - connected_ms) >= IDENTIFY_WITHIN_MS) return Action::Disconnect;
    return Action::Keep;
}

}  // namespace slots_policy
}  // namespace ble

#endif
