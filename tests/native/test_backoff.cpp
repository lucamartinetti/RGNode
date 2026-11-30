// Backoff.h: a connection is tried again, however long it stays unreachable.
#include "../../Backoff.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

int main() {
    const uint32_t MIN = 30000, MAX = 600000;
    backoff::Backoff b(MIN, MAX);

    // A fresh interface's first attempt waits the minimum from boot (as before).
    check(!b.due(MIN - 1) && b.due(MIN), "first attempt after the minimum");

    // 30 s, 60, 120, 240, 480, then 600 s for good.
    const uint32_t expected[] = {60000, 120000, 240000, 480000, 600000, 600000, 600000};
    uint32_t now = MIN;
    for (uint32_t want : expected) {
        b.failed(now);
        check(b.interval_ms == want, "doubling up to the maximum");
        check(!b.due(now + want - 1), "not before the wait");
        now += want;
        check(b.due(now), "due after the wait");
    }

    // A day of failures (the old code gave up after 12, about 85 minutes).
    for (int i = 0; i < 200; i++) { b.failed(now); now += b.interval_ms; }
    check(b.due(now), "still trying after a day");
    check(b.interval_ms == MAX, "at the maximum");
    check(b.failures == 207, "failures counted");

    // Connected: back to the minimum.
    b.succeeded(now);
    check(b.failures == 0 && b.interval_ms == MIN, "a connection resets the wait");

    // No network: try again after the same wait, without counting a failure.
    b.restart_wait(now + MIN);
    check(b.failures == 0 && b.interval_ms == MIN, "a skipped attempt is not a failure");

    // millis() wraps after 49.7 days.
    backoff::Backoff w(MIN, MAX);
    w.failed(0xFFFFFFFFu - 10000);
    check(!w.due(5000) && w.due(0xFFFFFFFFu - 10000 + 60000), "wrap-safe");

    // An odd maximum is never exceeded.
    backoff::Backoff odd(1000, 3500);
    for (int i = 0; i < 10; i++) odd.failed(0);
    check(odd.interval_ms == 3500, "capped at an odd maximum");

    std::printf("test_backoff: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
