// Host-side tests for lib/microReticulum/src/AnnounceRate.h, announce rate
// limiting as RETICULUM_BEHAVIOUR.md §13 describes it.
// Run with tests/native/run.sh — no board needed.

#include "../../lib/microReticulum/src/AnnounceRate.h"

#include <cstdio>
#include <string>

using Rate = RNS::AnnounceRate<std::string>;

static int failures = 0;

static void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static const double HOUR = 3600;

// count announces of key, spacing_s apart from start; returns how many were blocked.
static int announce(Rate& rate, const std::string& key, double start, int count, double spacing_s) {
    int blocked = 0;
    for (int i = 0; i < count; i++) {
        if (rate.blocked(key, start + i * spacing_s)) { blocked++; }
    }
    return blocked;
}

static void defaults() {
    Rate rate;
    check(rate.target() == 3600 && rate.grace() == 5 && rate.penalty() == 0, "defaults: an hour, grace 5, no penalty");
    check(rate.retain() == 3600, "entries are kept at least an hour");
}

static void first_announce_passes() {
    Rate rate;
    check(!rate.blocked("a", 100), "the first announce of a destination is passed on");
    check(rate.size() == 1, "and remembered");
}

static void grace_then_block() {
    Rate rate;
    // One a minute: the first is new, the next five are too soon but within
    // the grace, the seventh is the sixth violation and is blocked.
    for (int i = 0; i < 6; i++) {
        check(!rate.blocked("a", 1000 + i * 60), "within the grace, announces are passed on");
    }
    check(rate.blocked("a", 1000 + 6 * 60), "the sixth announce too soon is blocked");
    const Rate::Entry* entry = rate.entry("a");
    // The last one passed on was at 1300: blocked until 1300 + 3600.
    check(entry && entry->blocked_until == 1300 + HOUR, "blocked until an hour after the last one passed on");
    check(rate.blocked("a", 1300 + HOUR), "still blocked at the end of the block");
}

static void one_an_hour_after_a_block() {
    Rate rate;
    // A destination announcing every minute for three hours.
    int passed = 0;
    for (int i = 0; i < 180; i++) {
        if (!rate.blocked("a", 1000 + i * 60)) { passed++; }
    }
    // 6 at the start, then one when each block runs out (at 1300 + 3600,
    // +7200 +10800 -> two more within three hours).
    check(passed == 8, "a destination announcing every minute is passed on about once an hour");
}

static void on_time_announces_are_never_blocked() {
    Rate rate;
    check(announce(rate, "a", 0, 24, HOUR) == 0, "announcing once an hour is never blocked");
    check(announce(rate, "b", 0, 24, 2 * HOUR) == 0, "nor less often");
}

static void on_time_announces_pay_back_violations() {
    Rate rate;
    announce(rate, "a", 0, 6, 60);  // 5 violations, none blocked
    check(rate.entry("a")->violations == 5, "five too soon: five violations");
    rate.blocked("a", 300 + HOUR);  // on time: one paid back
    check(rate.entry("a")->violations == 4, "an announce on time pays one back");
    check(!rate.blocked("a", 300 + HOUR + 60), "so the next too soon is within the grace again");
}

static void penalty_lengthens_the_block() {
    Rate rate(3600, 5, 600);
    announce(rate, "a", 1000, 6, 60);
    check(rate.blocked("a", 1360), "blocked after the grace");
    check(rate.entry("a")->blocked_until == 1300 + HOUR + 600, "the penalty is added to the block");
}

static void destinations_are_counted_apart() {
    Rate rate;
    announce(rate, "a", 0, 10, 60);
    check(!rate.blocked("b", 600), "one destination's rate does not block another");
}

static void quiet_entries_are_culled() {
    Rate rate;
    rate.blocked("a", 0);
    rate.blocked("b", 2000);
    check(rate.cull(HOUR) == 0, "nothing quiet for longer than an hour yet");
    check(rate.cull(HOUR + 1) == 1 && rate.size() == 1 && rate.entry("b"), "the entry quiet for over an hour goes");
}

static void blocked_entries_are_kept() {
    Rate rate(7200);  // target 2 h: retained 2 h
    announce(rate, "a", 0, 7, 60);  // blocked until 300 + 7200
    check(rate.cull(300 + 7200) == 0, "a blocked entry is not culled");
    check(rate.cull(300 + 7201) == 1, "once the block is over and it has been quiet long enough, it goes");
}

static void the_table_is_bounded() {
    Rate rate(3600, 5, 0, 3);
    rate.blocked("a", 10);
    rate.blocked("b", 20);
    rate.blocked("c", 30);
    rate.blocked("d", 40);
    check(rate.size() == 3, "the table holds no more than its capacity");
    check(!rate.entry("a") && rate.entry("d"), "the entry longest unheard goes for a new one");
}

static void blocked_entries_go_last() {
    Rate rate(3600, 5, 0, 3);
    announce(rate, "a", 0, 7, 1);  // a blocked, last passed on at 5
    rate.blocked("b", 100);
    rate.blocked("c", 200);
    rate.blocked("d", 300);
    check(rate.entry("a") && !rate.entry("b"), "a blocked entry is kept over one longest unheard that is not");
}

static void capacity_zero_blocks_nothing() {
    Rate rate(3600, 5, 0, 0);
    check(announce(rate, "a", 0, 20, 1) == 0 && rate.size() == 0, "with no room, nothing is remembered or blocked");
}

static void shrinking_capacity() {
    Rate rate;
    for (int i = 0; i < 10; i++) { rate.blocked(std::string(1, (char)('a' + i)), i); }
    rate.capacity(4);
    check(rate.size() == 4 && rate.entry("j") && !rate.entry("a"), "a smaller capacity lets the longest unheard go");
}

static void clear_forgets_all() {
    Rate rate;
    announce(rate, "a", 0, 7, 60);
    rate.clear();
    check(rate.size() == 0 && !rate.blocked("a", 500), "after clearing, a destination starts again");
}

int main() {
    defaults();
    first_announce_passes();
    grace_then_block();
    one_an_hour_after_a_block();
    on_time_announces_are_never_blocked();
    on_time_announces_pay_back_violations();
    penalty_lengthens_the_block();
    destinations_are_counted_apart();
    quiet_entries_are_culled();
    blocked_entries_are_kept();
    the_table_is_bounded();
    blocked_entries_go_last();
    capacity_zero_blocks_nothing();
    shrinking_capacity();
    clear_forgets_all();
    if (failures) {
        std::fprintf(stderr, "test_announce_rate: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_announce_rate: all passed\n");
    return 0;
}
