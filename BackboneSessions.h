// Short outbound sessions count against the same backbone IP, even when
// different slots or DNS names lead to it. Only the main loop uses this table.
#pragma once

#include <stdint.h>
#include "Backoff.h"
#ifdef ESP32
#include "NvsStorage.h"
#endif

namespace backbone {

constexpr uint32_t stable_ms = 25000;
constexpr uint32_t window_ms = 12 * 60 * 60 * 1000;
constexpr uint32_t limit = 4;

// Keep the normal retry schedule until the connection has lasted 25 seconds.
// As before, measure the minimum wait from the start of a stable connection.
inline bool ended_early(backoff::Backoff& retry, uint64_t duration_ms, uint32_t now_ms) {
    if (duration_ms < stable_ms) {
        retry.failed(now_ms);
        return true;
    }
    retry.succeeded(now_ms - (duration_ms < retry.min_ms ? (uint32_t)duration_ms : retry.min_ms));
    return false;
}

struct History {
    struct Entry {
        uint64_t last_ms;
        uint32_t ip;
        uint32_t count;
    };
    // Four configured backbones, with room for changes of address.
    Entry entries[16] = {};

#ifdef ESP32
    // A single versioned NVS blob. Only a short session writes to flash.
    void load() {
        Preferences prefs;
        if (prefs.begin("rgnode", true) && prefs.getBytesLength("bb_short_v1") == sizeof(entries)) {
            prefs.getBytes("bb_short_v1", entries, sizeof(entries));
        }
    }

    bool save() const {
        Preferences prefs;
        return prefs.begin("rgnode") &&
               prefs.putBytes("bb_short_v1", entries, sizeof(entries)) == sizeof(entries);
    }
#endif

    // Reticulum restores its clock from a periodic save. After a power loss
    // it can be behind the last NVS write. In that case keep the full wait.
    void expire(uint64_t now) {
        for (auto& e : entries) {
            if (e.last_ms > now) e.last_ms = now;
            if (now - e.last_ms >= window_ms) e = {};
        }
    }

    uint64_t paused_until(uint32_t ip, uint64_t now) {
        expire(now);
        for (const auto& e : entries) {
            if (e.ip == ip && e.count >= limit) return e.last_ms + window_ms;
        }
        return 0;
    }

    uint32_t record(uint32_t ip, uint64_t now) {
        expire(now);
        Entry* oldest = &entries[0];
        for (auto& e : entries) {
            if (e.ip == ip) {
                e.last_ms = now;
                if (e.count < limit) ++e.count;
                return e.count;
            }
            if (!e.ip || e.last_ms < oldest->last_ms) oldest = &e;
        }
        *oldest = {now, ip, 1};
        return 1;
    }
};

inline History history;

} // namespace backbone
