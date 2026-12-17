// The same IP can occur in more than one backbone slot.
#include "../../BackboneSessions.h"
#include <cassert>
#include <cstdio>

int main() {
    backbone::History history;
    backoff::Backoff retry(30000, 600000);
    constexpr uint32_t a = 1, b = 2;
    constexpr uint64_t hour = 3600000;

    // The TCP handshake alone must not reset the retry interval.
    assert(backbone::ended_early(retry, 0, 0));
    assert(retry.interval_ms == 60000);
    assert(history.record(a, 0) == 1);
    assert(backbone::ended_early(retry, 24999, 85000));
    assert(retry.interval_ms == 120000);
    assert(history.record(a, 85000) == 2);

    // A stable session resets only the retry interval.
    assert(!backbone::ended_early(retry, 25000, 230000));
    assert(retry.failures == 0 && !retry.due(234999) && retry.due(235000));
    assert(history.record(a, 11 * hour) == 3);
    assert(!history.paused_until(a, 13 * hour));
    assert(history.record(b, 13 * hour) == 1);
    assert(history.record(a, 13 * hour) == 4);

    // Count 12 hours from the latest short session. A check cannot extend it.
    assert(history.paused_until(a, 13 * hour) == 25 * hour);
    assert(!history.paused_until(b, 13 * hour));
    assert(history.paused_until(a, 25 * hour - 1) == 25 * hour);
    assert(!history.paused_until(a, 25 * hour));
    assert(history.record(a, 25 * hour) == 1);
    assert(history.record(b, 25 * hour) == 1);

    // Reticulum's saved clock can lag NVS on restart. Never underflow.
    for (int i = 0; i < 3; ++i) history.record(a, 26 * hour);
    assert(history.paused_until(a, 24 * hour) == 36 * hour);
    assert(!history.paused_until(a, 36 * hour));
    std::puts("test_backbone_sessions: ok");
}
