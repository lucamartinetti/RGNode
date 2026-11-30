// Host-side tests for PowerGuard.h, the low-battery and brownout decisions
// (POWER_GUARD.md). Run with tests/native/run.sh — no board needed.
// tests/power_sim/ runs the same code against a simulated cell and panel.

#include "../../PowerGuard.h"

#include <cstdio>
#include <cstring>
#include <random>

using namespace power_guard;

static int failures = 0;
static int checks = 0;

static void check(bool ok, const char* what) {
    checks++;
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static Retained fresh() {
    Retained r;
    std::memset(&r, 0xA5, sizeof(r));  // what RTC memory holds after power-on
    load(r);
    return r;
}

static Settings defaults() { return default_settings(); }

static void test_retained() {
    Retained r;
    std::memset(&r, 0xA5, sizeof(r));
    check(!valid(r), "garbage is not valid");
    load(r);
    check(valid(r), "load() leaves a valid record");
    check(r.resting == 0 && r.brownouts == 0 && r.rests == 0, "a fresh record is clear");

    r.brownouts = 3;
    seal(r);
    Retained copy = r;
    load(copy);
    check(copy.brownouts == 3, "load() keeps a valid record");

    reinterpret_cast<uint8_t*>(&copy)[9] ^= 0x01;  // one bit flipped by a sagging supply
    load(copy);
    check(copy.brownouts == 0, "a corrupted record starts clean");

    check(sizeof(Retained) == 32, "Retained has no padding (the CRC covers every byte)");
}

static void test_sanitize() {
    Settings s;
    std::memset(&s, 0xFF, sizeof(s));  // unset EEPROM
    s = sanitize(s);
    check(s.off_mv == OFF_MV_DEFAULT && s.on_mv == ON_MV_DEFAULT && s.check_min == CHECK_MIN_DEFAULT,
          "unset settings become the defaults");

    s = defaults();
    s.off_mv = 3600; s.on_mv = 3650;
    s = sanitize(s);
    check(s.on_mv >= s.off_mv + GAP_MV_MIN, "the gap between the voltages is kept");

    s = defaults();
    s.off_mv = 3700; s.on_mv = 0;
    s = sanitize(s);
    check(s.off_mv == 3700 && s.on_mv == 3800, "a high cut-off pushes the default wake voltage up");

    s = defaults();
    s.check_min = 0;
    check(sanitize(s).check_min == CHECK_MIN_DEFAULT, "zero minutes is not allowed");
    s.check_min = 241;
    check(sanitize(s).check_min == CHECK_MIN_DEFAULT, "more than 4 hours is not allowed");
}

static void test_boot_thresholds() {
    Settings s = defaults();  // 3400 / 3550 / 30 min

    Retained r = fresh();
    Decision d = at_boot(r, s, Cause::PowerOn, 3500);
    check(d.sleep && d.seconds == 30 * 60 && d.reason == Reason::LowAtBoot,
          "power-on below 'wake above' sleeps 30 min");
    check(r.resting == 1 && r.rests == 1 && r.rest_mv == 3500, "the rest is recorded");

    d = at_boot(r, s, Cause::TimerWake, 3540);
    check(d.sleep && r.checks == 1, "a timer wake still under 'wake above' sleeps again");
    check(r.slept_s == 60 * 60, "the rest counts the sleep asked for");

    d = at_boot(r, s, Cause::TimerWake, 3550);
    check(!d.sleep && r.resting == 0, "at 'wake above' it runs");
    check(r.rests == 1 && r.checks == 1, "the finished rest stays on record for the log");

    r = fresh();
    d = at_boot(r, s, Cause::Restart, 3450);
    check(!d.sleep, "an ordinary restart above 'sleep below' runs");
    d = at_boot(r, s, Cause::Restart, 3399);
    check(d.sleep && d.reason == Reason::LowAtBoot, "an ordinary restart below 'sleep below' sleeps");

    r = fresh();
    d = at_boot(r, s, Cause::Brownout, 3450);
    check(d.sleep && r.brownouts == 1, "one brownout: back only above 'wake above'");
    r = fresh();
    d = at_boot(r, s, Cause::Brownout, 3900);
    check(!d.sleep && r.brownouts == 1, "one brownout with a full cell runs");
}

static void test_absent_battery() {
    Settings s = defaults();
    const uint16_t readings[] = {0, 120, 2499, 4600, 6000, 65535};
    for (uint16_t mv : readings) {
        for (int c = 0; c <= 4; c++) {
            Retained r = fresh();
            Decision d = at_boot(r, s, (Cause)c, mv);
            if (c == (int)Cause::Brownout) continue;  // one brownout never pauses
            check(!d.sleep, "no cell, no sleep at boot");
        }
        Retained r = fresh();
        Monitor m = monitor();
        bool slept = false;
        for (uint32_t t = 0; t < 10 * 60 * 1000; t += 1000) slept |= tick(r, m, s, t, mv).sleep;
        check(!slept, "no cell, no sleep while running");

        // Brownouts in a row still pause it: the supply cannot carry the node
        // (POWER_GUARD.md), whatever the divider reads.
        Retained b = fresh();
        check(!at_boot(b, s, Cause::Brownout, mv).sleep, "no cell, one brownout runs");
        Decision d = at_boot(b, s, Cause::Brownout, mv);
        check(d.sleep && d.reason == Reason::Brownouts, "no cell, a second brownout in a row pauses");
    }
}

static void test_disabled() {
    Settings s = defaults();
    s.enabled = false;
    Retained r = fresh();
    r.resting = 1; r.brownouts = 5; seal(r);
    Decision d = at_boot(r, s, Cause::Brownout, 3000);
    check(!d.sleep && r.resting == 0 && r.brownouts == 0, "turned off: runs and forgets");
    Monitor m = monitor();
    bool slept = false;
    for (uint32_t t = 0; t < 5 * 60 * 1000; t += 1000) slept |= tick(r, m, s, t, 3000).sleep;
    check(!slept, "turned off: never sleeps while running");
}

static void test_button() {
    Settings s = defaults();
    Retained r = fresh();
    at_boot(r, s, Cause::PowerOn, 3300);
    check(r.resting == 1, "resting");
    Decision d = at_boot(r, s, Cause::ButtonWake, 3300);
    check(!d.sleep && r.resting == 0, "the button wakes it whatever the cell");
    Monitor m = monitor();
    uint32_t slept_at = 0;
    for (uint32_t t = 0; t < 5 * 60 * 1000 && !slept_at; t += 1000)
        if (tick(r, m, s, t, 3300).sleep) slept_at = t;
    check(slept_at == LOW_HOLD_MS, "and it goes back to sleep after LOW_HOLD_MS");
}

static void test_running() {
    Settings s = defaults();
    Retained r = fresh();
    Monitor m = monitor();
    Decision d;
    d = tick(r, m, s, 1000, 3399);
    check(!d.sleep && m.low, "a low reading starts the hold");
    d = tick(r, m, s, 1000 + LOW_HOLD_MS - 1, 3399);
    check(!d.sleep, "not before the hold has passed");
    d = tick(r, m, s, 1000 + LOW_HOLD_MS, 3399);
    check(d.sleep && d.reason == Reason::LowRunning && d.seconds == 30 * 60, "then sleep");
    check(r.resting == 1 && r.rest_mv == 3399, "the rest is recorded");

    // Readings that bounce around the cut-off (transmit dips) keep the hold.
    r = fresh(); m = monitor();
    bool slept = false;
    for (uint32_t t = 0; t <= LOW_HOLD_MS + 2000; t += 1000)
        slept |= tick(r, m, s, t, (t / 1000) % 2 ? 3390 : 3440).sleep;
    check(slept, "readings between cut-off and cut-off+50 do not reset the hold");

    // A spell above cut-off+50 ends it.
    r = fresh(); m = monitor();
    slept = false;
    for (uint32_t t = 0; t <= 5 * LOW_HOLD_MS; t += 1000)
        slept |= tick(r, m, s, t, ((t / 1000) % 30) < 25 ? 3390 : 3460).sleep;
    check(!slept, "a reading above cut-off+50 every 30 s keeps it awake");

    // A single dip never sleeps it.
    r = fresh(); m = monitor();
    slept = false;
    for (uint32_t t = 0; t <= 10 * LOW_HOLD_MS; t += 1000)
        slept |= tick(r, m, s, t, (t / 1000) % 45 == 0 ? 3100 : 3700).sleep;
    check(!slept, "single dips never put it to sleep");

    // millis() wraps after 49 days.
    r = fresh(); m = monitor();
    tick(r, m, s, 0xFFFFFFFFu - 10000, 3300);
    d = tick(r, m, s, 0xFFFFFFFFu - 10000 + LOW_HOLD_MS, 3300);
    check(d.sleep, "the hold works across the millis() wrap");
}

static void test_brownouts() {
    Settings s = defaults();
    Retained r = fresh();
    Decision d = at_boot(r, s, Cause::Brownout, 3900);
    check(!d.sleep, "first brownout with a full reading runs");
    d = at_boot(r, s, Cause::Brownout, 3900);
    check(d.sleep && d.reason == Reason::Brownouts && d.seconds == 5 * 60, "second in a row pauses 5 min");
    d = at_boot(r, s, Cause::TimerWake, 3900);
    check(!d.sleep && r.resting == 0, "after the pause, a good reading runs");
    d = at_boot(r, s, Cause::Brownout, 3900);
    check(d.sleep && d.seconds == 10 * 60, "third: 10 min");
    at_boot(r, s, Cause::TimerWake, 3900);
    d = at_boot(r, s, Cause::Brownout, 3900);
    check(d.seconds == 20 * 60, "fourth: 20 min");
    at_boot(r, s, Cause::TimerWake, 3900);
    d = at_boot(r, s, Cause::Brownout, 3900);
    check(d.seconds == 40 * 60, "fifth: 40 min");
    for (int i = 0; i < 300; i++) { at_boot(r, s, Cause::TimerWake, 3900); d = at_boot(r, s, Cause::Brownout, 3900); }
    check(d.seconds == BACKOFF_MAX_S && r.brownouts == 255, "then at most an hour, and the count saturates");

    // After a pause the cell must also be above "wake above".
    r = fresh();
    at_boot(r, s, Cause::Brownout, 3900);
    at_boot(r, s, Cause::Brownout, 3900);
    d = at_boot(r, s, Cause::TimerWake, 3500);
    check(d.sleep && d.seconds == 30 * 60 && d.reason == Reason::Brownouts,
          "after a pause, a low cell keeps it resting at the check interval");

    // A healthy quarter of an hour forgets them.
    r = fresh();
    at_boot(r, s, Cause::Brownout, 3900);
    Monitor m = monitor();
    tick(r, m, s, HEALTHY_MS - 1, 3900);
    check(r.brownouts == 1, "the count survives until HEALTHY_MS");
    tick(r, m, s, HEALTHY_MS, 3900);
    check(r.brownouts == 0 && valid(r), "and is forgotten then");

    // Restarts of another kind neither add nor clear.
    r = fresh();
    at_boot(r, s, Cause::Brownout, 3900);
    at_boot(r, s, Cause::Restart, 3900);
    check(r.brownouts == 1, "a software restart leaves the count");
    d = at_boot(r, s, Cause::Brownout, 3900);
    check(d.sleep, "so brownout, restart, brownout still pauses");
}

static void test_retained_settings() {
    Settings s = defaults();
    s.off_mv = 3300; s.on_mv = 3800; s.check_min = 10;
    Retained r = fresh();
    at_boot(r, s, Cause::PowerOn, 3500);
    Settings kept = retained_settings(r);
    check(kept.enabled && kept.off_mv == 3300 && kept.on_mv == 3800 && kept.check_min == 10,
          "the rest keeps the settings for the early check");
    Decision d = at_boot(r, kept, Cause::TimerWake, 3700);
    check(d.sleep && d.seconds == 10 * 60, "and the early check uses them");
}

// Random sequences of starts and readings: the invariants hold whatever happens.
static void test_random() {
    std::mt19937 rng(20261130);
    std::uniform_int_distribution<int> cause_d(0, 4), mv_d(0, 5000), kind_d(0, 9);
    std::uniform_int_distribution<int> off_d(2900, 3800), gap_d(0, 600), chk_d(0, 300), en_d(0, 9);
    int violations = 0;
    long boots = 0;
    for (int run = 0; run < 2000; run++) {
        Settings s;
        s.enabled = en_d(rng) != 0;
        s.off_mv = (uint16_t)off_d(rng);
        s.on_mv = (uint16_t)(s.off_mv + gap_d(rng));
        s.check_min = (uint16_t)chk_d(rng);
        Settings eff = sanitize(s);
        Retained r = fresh();
        for (int step = 0; step < 200; step++) {
            if (kind_d(rng) == 0) {  // RTC memory lost or scrambled
                reinterpret_cast<uint8_t*>(&r)[rng() % sizeof(r)] ^= (uint8_t)(1u << (rng() % 8));
            }
            load(r);
            bool was_resting = r.resting;
            Cause c = (Cause)cause_d(rng);
            uint16_t mv = (uint16_t)mv_d(rng);
            uint8_t before = r.brownouts;
            Decision d = at_boot(r, s, c, mv);
            boots++;
            bool ok = valid(r);
            if (d.sleep) {
                ok &= eff.enabled;
                ok &= c != Cause::ButtonWake;
                ok &= d.seconds >= 60 && d.seconds <= 4 * 3600;
                ok &= r.resting == 1;
                bool paused = c == Cause::Brownout && r.brownouts >= BROWNOUT_LIMIT;
                if (!paused) {
                    ok &= measurable(mv);
                    ok &= mv < eff.on_mv;  // never asleep at or above "wake above"
                    bool strict = was_resting || c == Cause::PowerOn || c == Cause::Brownout;
                    if (!strict) ok &= mv < eff.off_mv;
                }
            } else {
                ok &= r.resting == 0;
                if (eff.enabled && measurable(mv) && c != Cause::ButtonWake) {
                    ok &= mv >= eff.off_mv;
                    if (was_resting || c == Cause::PowerOn) ok &= mv >= eff.on_mv;
                }
            }
            if (c == Cause::Brownout && eff.enabled) ok &= r.brownouts == (before == 255 ? 255 : before + 1);
            if (!ok) {
                if (violations < 5)
                    std::fprintf(stderr, "  run %d step %d: cause %s mv %u -> sleep %d %us\n", run, step,
                                 cause_name(c), mv, d.sleep, (unsigned)d.seconds);
                violations++;
            }
        }
    }
    check(violations == 0, "random boots: every decision keeps the invariants");

    // The running check: random walks of readings, random gaps between them.
    violations = 0;
    for (int run = 0; run < 500; run++) {
        Settings s = defaults();
        Retained r = fresh();
        Monitor m = monitor();
        uint32_t t = rng();
        uint32_t below_since = 0;
        bool below = false;
        int mv = 3200 + (int)(rng() % 800);
        for (int step = 0; step < 2000; step++) {
            t += 500 + rng() % 3000;
            mv += (int)(rng() % 61) - 30;
            if (mv < 2000) mv = 2000;
            if (mv > 4300) mv = 4300;
            Decision d = tick(r, m, s, t, (uint16_t)mv);
            if (mv < s.off_mv) { if (!below) { below = true; below_since = t; } }
            else if (mv >= s.off_mv + LOW_CLEAR_MV) below = false;
            if (d.sleep) {
                // Asleep only after a whole hold under cut-off+50, ending below cut-off.
                if (!(mv < s.off_mv && below && t - below_since >= LOW_HOLD_MS)) violations++;
                below = false;
                m = monitor();
                r.resting = 0; seal(r);
            }
        }
    }
    check(violations == 0, "random walks: sleeps only after a full hold below cut-off");
    std::printf("  (%ld random boots)\n", boots);
}

int main() {
    test_retained();
    test_sanitize();
    test_boot_thresholds();
    test_absent_battery();
    test_disabled();
    test_button();
    test_running();
    test_brownouts();
    test_retained_settings();
    test_random();
    if (failures) {
        std::fprintf(stderr, "test_power_guard: %d of %d checks failed\n", failures, checks);
        return 1;
    }
    std::printf("test_power_guard: %d checks passed\n", checks);
    return 0;
}
