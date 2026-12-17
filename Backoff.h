// ─────────────────────────────────────────────────────────────────────────────
//  Backoff.h — when to try a connection again
//
//  After each failed attempt the wait doubles, from min to at most max, and
//  stays at max: nothing is ever given up on. Used by the backbones
//  (TcpInterface in client mode), which used to stop after 12 failures, about
//  85 minutes, and stay down until the node restarted. No Arduino here:
//  tests/native/test_backoff.cpp checks it on a host.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef BACKOFF_H
#define BACKOFF_H

#include <stdint.h>

namespace backoff {

struct Backoff {
    uint32_t min_ms;
    uint32_t max_ms;
    uint32_t interval_ms;
    uint32_t last_ms = 0;      // millis() the current wait started
    uint32_t failures = 0;     // in a row, since the last stable connection

    Backoff(uint32_t min, uint32_t max) : min_ms(min), max_ms(max), interval_ms(min) {}

    // Time for another attempt (wrap-safe).
    bool due(uint32_t now_ms) const { return (uint32_t)(now_ms - last_ms) >= interval_ms; }

    // Start the current wait again from now, counting no failure (nothing
    // to try on yet, or an attempt has just been started).
    void restart_wait(uint32_t now_ms) { last_ms = now_ms; }

    void failed(uint32_t now_ms) {
        if (failures < UINT32_MAX) failures++;
        interval_ms = interval_ms > max_ms / 2 ? max_ms : interval_ms * 2;
        last_ms = now_ms;
    }

    void succeeded(uint32_t now_ms) {
        failures = 0;
        interval_ms = min_ms;
        last_ms = now_ms;
    }
};

}  // namespace backoff

#endif
