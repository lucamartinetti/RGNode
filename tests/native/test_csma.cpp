// CsmaWait.h: when a queued LoRa frame may go out.
#include "../../CsmaWait.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

static const uint32_t DIFS = 30, SLOT = 10;

// Looks every ms from `from` until the wait says go; the time it said go.
static uint32_t run_until_ready(csma::Wait& w, uint32_t from, uint32_t slots, bool (*free_at)(uint32_t) = nullptr) {
    for (uint32_t i = 0; i < 100000; i++) {
        uint32_t t = from + i;   // wraps like millis()
        bool free = free_at ? free_at(t) : true;
        if (w.ready(t, free, DIFS, SLOT, [slots] { return slots; })) return t;
    }
    return 0;
}

int main() {
    // A frame on a free channel: DIFS, then its window (5 slots).
    csma::Wait w;
    uint32_t sent = run_until_ready(w, 1000, 5);
    check(sent >= 1000 + DIFS + 5 * SLOT, "the first frame waits DIFS and its window");
    check(sent <= 1000 + DIFS + 5 * SLOT + 2, "and not much more");

    // The next frame, a while later, waits its own window again. (The window's
    // start was never reset after a frame, so all the time since the last one
    // counted as waited and the next frame went out after DIFS alone.)
    uint32_t next_from = sent + 5000;
    uint32_t sent2 = run_until_ready(w, next_from, 5);
    check(sent2 >= next_from + DIFS + 5 * SLOT, "the next frame waits DIFS and a whole window too");

    // A busy spell starts DIFS again but keeps the window time already waited.
    csma::Wait b;
    static uint32_t busy_from, busy_to;
    busy_from = 2000 + DIFS + 20; busy_to = busy_from + 40;
    uint32_t sent3 = run_until_ready(b, 2000, 5, [](uint32_t t) { return t < busy_from || t >= busy_to; });
    check(sent3 >= busy_to + DIFS, "after a busy spell, DIFS again");
    check(sent3 <= busy_to + DIFS + 5 * SLOT - 15, "but not the whole window again");

    // Never while the channel is busy.
    csma::Wait n;
    bool went = false;
    for (uint32_t t = 0; t < 10000; t++) went |= n.ready(t, false, DIFS, SLOT, [] { return 3u; });
    check(!went, "a busy channel holds the frame");

    // Across the millis() wrap (every 49.7 days).
    csma::Wait z;
    uint32_t sent4 = run_until_ready(z, 0xFFFFFFFFu - 10, 2);
    check((uint32_t)(sent4 - (0xFFFFFFFFu - 10)) >= DIFS + 2 * SLOT && (uint32_t)(sent4 - (0xFFFFFFFFu - 10)) <= DIFS + 2 * SLOT + 2,
          "a wait across the wrap ends on time");

    // A zero window: DIFS, then go on the next look.
    csma::Wait zero;
    uint32_t sent5 = run_until_ready(zero, 500, 0);
    check(sent5 >= 500 + DIFS && sent5 <= 500 + DIFS + 2, "no window: DIFS only");

    // The busy waits (telemetry): one for each spell of busy channel a frame
    // waits through, however many looks it lasts; none for a free channel.
    csma::busy_waits() = 0;
    csma::Wait counted;
    run_until_ready(counted, 3000, 2);
    check(csma::busy_waits() == 0, "a frame on a free channel waits through no busy spell");
    static uint32_t spells_at;
    spells_at = 4000;
    // Busy at the first look for 5 ms, then twice more for 10 ms each.
    run_until_ready(counted, spells_at, 5, [](uint32_t t) {
        const uint32_t d = t - spells_at;
        return !(d < 5 || (d >= DIFS + 10 && d < DIFS + 20) || (d >= 2 * DIFS + 40 && d < 2 * DIFS + 50));
    });
    check(csma::busy_waits() == 3, "three busy spells, three busy waits");
    csma::Wait held;
    for (uint32_t t = 0; t < 1000; t++) held.ready(t, false, DIFS, SLOT, [] { return 3u; });
    check(csma::busy_waits() == 4, "a channel busy all along is one busy wait");

    std::printf("test_csma: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
