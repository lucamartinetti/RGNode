// ─────────────────────────────────────────────────────────────────────────────
//  PowerGuard.h — low-battery and brownout protection, the decisions
//
//  A node on a solar panel and a Li-ion cell that runs the cell down keeps
//  trying: the regulator drops out under a transmit or WiFi burst, the chip
//  browns out and restarts, the restart draws the same burst, and the node
//  spends the night in a boot loop that empties the cell further (below the
//  point where the cell's own protection disconnects it) instead of letting
//  the panel charge it in the morning. POWER_GUARD.md has the background.
//
//  The guard puts the node to deep sleep instead, and wakes it on a timer to
//  look again:
//    - at boot, before WiFi, Bluetooth or the radio start: asleep again if
//      the cell is below the "wake above" voltage (after a power-on, a
//      brownout or a rest) or below "sleep below" (after any other restart);
//    - while running: asleep if the cell stays below "sleep below" for
//      LOW_HOLD_MS;
//    - after BROWNOUT_LIMIT brownout restarts in a row: asleep for a growing
//      pause, whatever the voltage says (a cold or worn cell can read well
//      at rest and still fail under load).
//
//  This file holds only the decisions, with no Arduino or ESP-IDF in it, so
//  the host tests (tests/native/test_power_guard.cpp) and the solar
//  simulator (tests/power_sim/) run the same code as the board.
//  PowerGuardEsp32.h measures, sleeps and keeps the state.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef POWER_GUARD_H
#define POWER_GUARD_H

#include <stdint.h>
#include <stddef.h>

namespace power_guard {

// ── Limits ──────────────────────────────────────────────────────────────────

// Seconds in a guard minute: 60, except in the emulator test (tests/qemu_power),
// which runs a minute in a second.
#ifndef POWER_GUARD_MINUTE_S
#define POWER_GUARD_MINUTE_S 60UL
#endif

// A reading outside these is not a Li-ion cell: no battery (a floating or
// grounded divider), or a divider we do not understand. The guard then
// leaves the node alone, as on a board powered by USB alone.
static const uint16_t CELL_MIN_MV = 2500;
static const uint16_t CELL_MAX_MV = 4600;

// While running, the cell must stay under "sleep below" this long before the
// node sleeps (a transmit or WiFi burst pulls single readings down), and a
// low spell only ends above "sleep below" + LOW_CLEAR_MV.
static const uint32_t LOW_HOLD_MS  = 1UL * POWER_GUARD_MINUTE_S * 1000UL;
static const uint16_t LOW_CLEAR_MV = 50;

// Brownout restarts in a row before the guard pauses the node, the first
// pause, and the longest. The count is forgotten after HEALTHY_MS up.
static const uint8_t  BROWNOUT_LIMIT    = 2;
static const uint32_t BACKOFF_FIRST_S   = 5UL * POWER_GUARD_MINUTE_S;
static const uint32_t BACKOFF_MAX_S     = 60UL * POWER_GUARD_MINUTE_S;
static const uint32_t HEALTHY_MS        = 15UL * POWER_GUARD_MINUTE_S * 1000UL;

// Settings bounds; the defaults are the ones a Heltec V3/V4 ships with.
static const uint16_t OFF_MV_MIN = 3000, OFF_MV_MAX = 3700, OFF_MV_DEFAULT = 3400;
static const uint16_t ON_MV_MAX  = 4100,                    ON_MV_DEFAULT  = 3550;
static const uint16_t GAP_MV_MIN = 100;   // "wake above" is at least this over "sleep below"
static const uint16_t CHECK_MIN_MIN = 5, CHECK_MIN_MAX = 240, CHECK_MIN_DEFAULT = 30;

// ── Types ───────────────────────────────────────────────────────────────────

struct Settings {
    bool     enabled;
    uint16_t off_mv;     // "sleep below"
    uint16_t on_mv;      // "wake above"
    uint16_t check_min;  // minutes between looks while asleep
};

inline Settings default_settings() {
    Settings s;
    s.enabled = true;
    s.off_mv = OFF_MV_DEFAULT;
    s.on_mv = ON_MV_DEFAULT;
    s.check_min = CHECK_MIN_DEFAULT;
    return s;
}

// Settings as saved may be anything (unset bytes read 0xFF): bring each into
// range, keeping the gap between the two voltages.
inline Settings sanitize(Settings s) {
    if (s.off_mv < OFF_MV_MIN || s.off_mv > OFF_MV_MAX) s.off_mv = OFF_MV_DEFAULT;
    if (s.on_mv > ON_MV_MAX || s.on_mv < s.off_mv + GAP_MV_MIN) {
        s.on_mv = ON_MV_DEFAULT;
        if (s.on_mv < s.off_mv + GAP_MV_MIN) s.on_mv = s.off_mv + GAP_MV_MIN;
    }
    if (s.check_min < CHECK_MIN_MIN || s.check_min > CHECK_MIN_MAX) s.check_min = CHECK_MIN_DEFAULT;
    return s;
}

// Why the chip started.
enum class Cause : uint8_t {
    PowerOn = 0,     // power applied, or the supply collapsed completely
    Brownout = 1,    // the brownout detector restarted it
    TimerWake = 2,   // woke from deep sleep on the timer
    ButtonWake = 3,  // woke from deep sleep on the button
    Restart = 4,     // software restart, watchdog, panic, reset pin
};

// Why the guard has the node asleep.
enum class Reason : uint8_t {
    None = 0,
    LowAtBoot = 1,    // below the threshold when it started
    LowRunning = 2,   // fell below "sleep below" while running
    Brownouts = 3,    // restarted by brownouts BROWNOUT_LIMIT times in a row
};

inline const char* reason_name(Reason r) {
    switch (r) {
        case Reason::LowAtBoot:  return "low at start";
        case Reason::LowRunning: return "low while running";
        case Reason::Brownouts:  return "brownouts";
        default:                 return "none";
    }
}

inline const char* cause_name(Cause c) {
    switch (c) {
        case Cause::PowerOn:    return "power-on";
        case Cause::Brownout:   return "brownout";
        case Cause::TimerWake:  return "timer wake";
        case Cause::ButtonWake: return "button wake";
        default:                return "restart";
    }
}

// Kept in RTC memory: it survives deep sleep and restarts, not power loss.
// A copy of the settings lets the board decide on a timer wake before it has
// read its saved settings (the early check, PowerGuardEsp32.h).
struct Retained {
    uint32_t magic;
    uint8_t  version;
    uint8_t  resting;      // 1 while the guard has the node asleep
    uint8_t  reason;       // Reason of the current (or last) rest
    uint8_t  brownouts;    // brownout restarts in a row
    uint16_t off_mv, on_mv, check_min;
    uint16_t rest_mv;      // reading when the current (or last) rest began
    uint16_t last_mv;      // latest reading the guard decided on
    uint16_t checks;       // looks in the current (or last) rest
    uint16_t rests;        // rests since the last power-on
    uint32_t slept_s;      // sleep asked for in the current (or last) rest
    uint32_t crc;
};

static const uint32_t RETAINED_MAGIC = 0x50477264;  // "PGrd"
static const uint8_t  RETAINED_VERSION = 1;

inline uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

inline uint32_t retained_crc(const Retained& r) {
    return crc32(reinterpret_cast<const uint8_t*>(&r), offsetof(Retained, crc));
}

inline void seal(Retained& r) {
    r.magic = RETAINED_MAGIC;
    r.version = RETAINED_VERSION;
    r.crc = retained_crc(r);
}

inline bool valid(const Retained& r) {
    return r.magic == RETAINED_MAGIC && r.version == RETAINED_VERSION && r.crc == retained_crc(r);
}

// RTC memory holds garbage after a power-on, and may after a brownout: start
// clean whenever it does not check out.
inline void load(Retained& r) {
    if (!valid(r)) {
        uint8_t* p = reinterpret_cast<uint8_t*>(&r);
        for (size_t i = 0; i < sizeof(r); i++) p[i] = 0;
        seal(r);
    }
}

inline Settings retained_settings(const Retained& r) {
    Settings s;
    s.enabled = true;
    s.off_mv = r.off_mv;
    s.on_mv = r.on_mv;
    s.check_min = r.check_min;
    return sanitize(s);
}

struct Decision {
    bool     sleep;
    uint32_t seconds;   // how long, when sleep
    Reason   reason;
};

inline bool measurable(uint16_t mv) { return mv >= CELL_MIN_MV && mv < CELL_MAX_MV; }

inline uint32_t backoff_seconds(uint8_t brownouts) {
    if (brownouts < BROWNOUT_LIMIT) return 0;
    uint8_t steps = brownouts - BROWNOUT_LIMIT;
    if (steps > 8) steps = 8;
    uint32_t s = BACKOFF_FIRST_S << steps;
    return s > BACKOFF_MAX_S ? BACKOFF_MAX_S : s;
}

// ── Decisions ───────────────────────────────────────────────────────────────

namespace detail {
inline Decision run() { Decision d; d.sleep = false; d.seconds = 0; d.reason = Reason::None; return d; }

inline Decision rest(Retained& r, const Settings& s, Reason why, uint16_t mv, uint32_t seconds) {
    if (!r.resting) {
        r.resting = 1;
        r.reason = (uint8_t)why;
        r.rest_mv = mv;
        r.checks = 0;
        r.slept_s = 0;
        if (r.rests < 0xFFFF) r.rests++;
    } else if (r.checks < 0xFFFF) {
        r.checks++;
    }
    r.off_mv = s.off_mv;
    r.on_mv = s.on_mv;
    r.check_min = s.check_min;
    r.slept_s += seconds;
    seal(r);
    Decision d;
    d.sleep = true;
    d.seconds = seconds;
    d.reason = (Reason)r.reason;
    return d;
}

inline Decision wake(Retained& r, const Settings& s) {
    r.resting = 0;
    r.off_mv = s.off_mv;
    r.on_mv = s.on_mv;
    r.check_min = s.check_min;
    seal(r);
    return run();
}
}  // namespace detail

// At boot, before anything that draws much current. mv is one careful reading
// (0 when there is none). Updates r; the caller sleeps when told to.
inline Decision at_boot(Retained& r, Settings s, Cause cause, uint16_t mv) {
    s = sanitize(s);
    if (cause == Cause::Brownout && r.brownouts < 0xFF) r.brownouts++;
    r.last_mv = mv;

    if (!s.enabled) {
        r.brownouts = 0;
        return detail::wake(r, s);
    }

    // Someone pressed the button: let them see the node, the running check
    // puts it back to sleep a minute later if the cell is still low.
    if (cause == Cause::ButtonWake) return detail::wake(r, s);

    // Brownouts in a row: pause, longer each time.
    if (cause == Cause::Brownout && r.brownouts >= BROWNOUT_LIMIT) {
        // A pause ends a rest that was for something else; begin a new one.
        if (r.resting && r.reason != (uint8_t)Reason::Brownouts) r.resting = 0;
        return detail::rest(r, s, Reason::Brownouts, mv, backoff_seconds(r.brownouts));
    }

    if (!measurable(mv)) return detail::wake(r, s);

    // Coming back from a rest, from nothing (power-on) or from a brownout,
    // the cell must have recovered; after an ordinary restart of a node that
    // was running a moment ago, it only has to be above the cut-off.
    bool from_low = r.resting || cause == Cause::PowerOn || cause == Cause::Brownout;
    uint16_t needed = from_low ? s.on_mv : s.off_mv;
    if (mv < needed) {
        Reason why = r.resting ? (Reason)r.reason : Reason::LowAtBoot;
        return detail::rest(r, s, why, mv, (uint32_t)s.check_min * POWER_GUARD_MINUTE_S);
    }
    return detail::wake(r, s);
}

// What the running node remembers between readings.
struct Monitor {
    bool     low;
    uint32_t low_since_ms;
    bool     cleared_brownouts;
};

inline Monitor monitor() { Monitor m; m.low = false; m.low_since_ms = 0; m.cleared_brownouts = false; return m; }

// While running, at each new averaged reading (0 when there is none).
// now_ms counts from boot.
inline Decision tick(Retained& r, Monitor& m, Settings s, uint32_t now_ms, uint16_t mv) {
    s = sanitize(s);
    if (!m.cleared_brownouts && now_ms >= HEALTHY_MS) {
        m.cleared_brownouts = true;
        if (r.brownouts) { r.brownouts = 0; seal(r); }
    }
    if (!s.enabled || !measurable(mv)) { m.low = false; return detail::run(); }

    if (mv < s.off_mv) {
        if (!m.low) {
            m.low = true;
            m.low_since_ms = now_ms;
        } else if (now_ms - m.low_since_ms >= LOW_HOLD_MS) {
            m.low = false;
            r.resting = 0;
            r.last_mv = mv;
            return detail::rest(r, s, Reason::LowRunning, mv, (uint32_t)s.check_min * POWER_GUARD_MINUTE_S);
        }
    } else if (mv >= s.off_mv + LOW_CLEAR_MV) {
        m.low = false;
    }
    return detail::run();
}

}  // namespace power_guard

#endif
