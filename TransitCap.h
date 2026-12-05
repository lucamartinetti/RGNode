// TransitCap.h — the airtime limit for traffic passing through
// (RETICULUM_BEHAVIOUR.md §11).
//
// A frame the node sends for others between two ends more than one hop away
// (Transport::sending_far()) is not sent on LoRa while the node's own airtime
// over the last hour is at the limit or above. The node's own frames, and
// those to or from its LoRa neighbours and its Bluetooth, LAN or backbone
// clients, are never held back by it. In the 869.4–869.65 MHz sub-band a
// node may transmit 10% of the time, and the limit is that, 10%, unless set:
// those frames may take a node a little past it; a lower limit keeps room
// for them.
//
// Arduino-free; tests/native/test_transit_cap.cpp.

#pragma once

#include <stdint.h>

namespace transit_cap {

// The setting, as stored: one byte, the limit in tenths of a percent, as the
// airtime limits beside it. 0xFF, a byte never written, is the default.
static const uint8_t DEFAULT_TENTHS = 100;  // 10.0%
static const uint8_t MAX_TENTHS = 250;      // 25.0%, as the other limits

// The limit as a share of the time (0.10 for 10%); 0 is off.
inline float limit_from_byte(uint8_t stored) {
    if (stored == 0xFF) stored = DEFAULT_TENTHS;
    if (stored > MAX_TENTHS) stored = MAX_TENTHS;
    return stored / 1000.0f;
}

// What the setup page's field, in percent, is stored as.
inline uint8_t byte_from_percent(float percent) {
    if (!(percent > 0.0f)) return 0;   // also NaN
    if (percent > MAX_TENTHS / 10.0f) percent = MAX_TENTHS / 10.0f;
    return (uint8_t)(percent * 10.0f + 0.5f);
}

// Whether far frames are held back now.
inline bool shut(float limit, float last_hour_airtime) {
    return limit > 0.0f && last_hour_airtime >= limit;
}

// What the gate has done, for telemetry and the log.
struct Gate {
    uint32_t held = 0;          // far frames not sent, since the node started
    bool is_shut = false;       // as the last far frame found it
    uint32_t held_while_shut = 0;

    enum Change : uint8_t { NONE, SHUT, OPENED };

    // One far frame, as the LoRa interface is given it. Returns whether it
    // goes out, and in `change` whether the gate shut or opened with it.
    bool pass(float limit, float last_hour_airtime, Change& change) {
        const bool now_shut = shut(limit, last_hour_airtime);
        change = now_shut == is_shut ? NONE : (now_shut ? SHUT : OPENED);
        if (change == SHUT) held_while_shut = 0;
        is_shut = now_shut;
        if (!now_shut) return true;
        ++held;
        ++held_while_shut;
        return false;
    }
};

}  // namespace transit_cap
