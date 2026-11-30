// A solar node simulator for the battery guard (POWER_GUARD.md).
//
// It runs PowerGuard.h, the same decision code the firmware runs, against a
// model of a Heltec V3/V4 on a Li-ion cell and a small panel: the cell's
// open-circuit voltage and internal resistance (worse when cold and nearly
// empty), its protection IC, a linear charger, the board's current in each
// phase of boot and running, transmit bursts, the regulator dropping out
// under load (a brownout), the ADC's error and noise, and RTC memory that a
// brownout may or may not keep.
//
// Each scenario runs three firmwares on the same weather:
//   none        what the firmware did before: no guard
//   guard       PowerGuard.h with its defaults
//   cutoff-only a single cut-off at 3.10 V after 10 readings 20 s apart, deep
//               sleep for a day, no check at boot (the common approach in
//               other mesh firmware for ESP32 boards)
//
//   power_sim                 the table of all scenarios
//   power_sim --check         the same, and fail when an expectation breaks
//   power_sim --trace NAME    a CSV trace of one scenario (minutes) on stdout
//
// The numbers are a model, not a measurement: currents come from the Heltec
// V4.2 datasheet, the cell from typical NMC 18650 curves, and the brownout
// point is a parameter (swept in the "bod-*" scenarios). What the model is
// for is the shape of what happens, and checking the guard's rules against
// it over months of simulated time.

#include "../../PowerGuard.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

using namespace power_guard;

// ── Model parameters ────────────────────────────────────────────────────────

struct Params {
    std::string name;
    double days = 30;
    // Cell
    double capacity_mah = 3000;
    double r0_ohm = 0.12;          // cell + protection + wiring at 25 °C, half full
    double soc0 = 0.6;
    // Climate: day length and temperatures
    double day_hours = 12;
    double t_day_c = 15, t_night_c = 8;
    // Weather: per-day sun factor drawn from these (probabilities sum to 1)
    double p_sunny = 0.5, p_cloudy = 0.3;   // the rest is overcast
    double sunny = 1.0, cloudy = 0.3, overcast = 0.07;
    // A scripted dark spell: days [dark_from, dark_to) at dark_sun
    double dark_from = -1, dark_to = -1, dark_sun = 0.03;
    // Panel and charger
    double panel_ma = 700;          // charge current the panel could give in full sun (6 V, ~5 W)
    double charger_max_ma = 500;
    bool   usb_power = false;       // a 5 V supply, day and night
    bool   no_cell = false;         // ...and no cell at all
    // Board
    double run_ma = 110;            // WiFi station + LoRa receive + display
    double tx_ma = 650;             // extra while transmitting at 27 dBm
    double tx_per_hour = 60;
    double tx_s = 0.7;              // one frame at SF8/250 kHz
    double wifi_peak_ma = 300;      // short bursts while WiFi runs
    double sleep_ma = 0.03;
    double off_ma = 0.005;
    // Regulator and brownout: the 3.3 V rail falls when the cell node,
    // less the regulator's drop at that current, goes under 3.3 V; the chip
    // fails (flash, PSRAM) below rail_fail_v, which is where a brownout
    // happens in practice, above the detector's own 2.44 V.
    double ldo_r_ohm = 0.35;
    double ldo_drop_v = 0.08;
    double rail_fail_v = 2.85;
    double por_v = 3.0;             // the chip starts once the cell node is above this
    double rtc_keep_on_brownout = 1.0;
    // ADC: gain error, offset, noise (sigma)
    double adc_gain = 1.0, adc_offset_v = 0.0, adc_noise_v = 0.012;
    uint32_t seed = 1;
    // The guard's settings (0 = its defaults)
    uint16_t off_mv = 0, on_mv = 0;
};

// ── Cell ────────────────────────────────────────────────────────────────────

// Open-circuit voltage of an NMC cell by state of charge (0 = 3.0 V, the
// datasheet's empty). Below 0 the voltage falls fast towards the protection
// IC's 2.5 V cut.
static double ocv(double soc) {
    static const double pts[][2] = {
        {-0.03, 2.40}, {-0.015, 2.80}, {0.0, 3.00}, {0.02, 3.30}, {0.05, 3.45}, {0.10, 3.55},
        {0.20, 3.63}, {0.30, 3.68}, {0.40, 3.73}, {0.50, 3.78}, {0.60, 3.85},
        {0.70, 3.93}, {0.80, 4.01}, {0.90, 4.09}, {1.00, 4.18}};
    const int n = sizeof(pts) / sizeof(pts[0]);
    if (soc <= pts[0][0]) return pts[0][1];
    if (soc >= pts[n - 1][0]) return pts[n - 1][1];
    for (int i = 1; i < n; i++)
        if (soc <= pts[i][0]) {
            double f = (soc - pts[i - 1][0]) / (pts[i][0] - pts[i - 1][0]);
            return pts[i - 1][1] + f * (pts[i][1] - pts[i - 1][1]);
        }
    return pts[n - 1][1];
}

static double cell_r(const Params& p, double soc, double temp_c) {
    double r = p.r0_ohm * std::exp(0.035 * (25.0 - temp_c));
    if (soc < 0.1) r *= 1.0 + 2.0 * (0.1 - std::max(soc, -0.03)) / 0.1;
    return r;
}

// ── The node ────────────────────────────────────────────────────────────────

enum class Fw { None, Guard, CutoffOnly };
static const char* fw_name(Fw f) { return f == Fw::None ? "none" : f == Fw::Guard ? "guard" : "cutoff-only"; }

enum class St { Off, Sleep, Boot, Run };

// Boot phases (seconds from reset): serial wait, then the guard's gate at
// GATE_S, the display and filesystem, then WiFi and Reticulum.
static const double GATE_S = 2.6, WIFI_S = 6.0, BOOT_S = 9.0;

struct Stats {
    double run_s = 0, total_s = 0;
    long boots = 0, brownouts = 0, collapses = 0, rests = 0, protection_trips = 0;
    int max_boots_hour = 0;
    double min_ocv = 9, min_node_v = 9;
    double deep_s = 0;               // open-circuit voltage under 3.0 V
    double longest_down_s = 0;
    double down_since = -1;
    double wasted_mah = 0;           // drawn by boots that ended in a brownout
    double sleep_while_good_s = 0;   // resting for a low cell while it is 0.1 V above "wake above" and charging
    long premature_rests = 0;        // rests for a low cell begun 0.15 V above "sleep below"
};

struct Sim {
    Params p;
    Fw fw;
    std::mt19937_64 rng;
    std::normal_distribution<double> noise{0.0, 1.0};
    std::uniform_real_distribution<double> uni{0.0, 1.0};

    // Physical state
    double soc;
    bool protection_open = false;
    std::vector<double> day_sun;

    // Firmware state
    St st = St::Off;
    double t = 0;             // seconds
    double phase_t = 0;       // seconds since reset, or until wake
    double wake_at = 0;
    Cause cause = Cause::PowerOn;
    Retained rtc;
    bool rtc_valid = false;
    Monitor mon = monitor();
    bool decided_early = false;
    double adc_window[7];
    int adc_n = 0;
    double tx_left = 0;
    double boot_mah = 0;
    Cause off_cause = Cause::PowerOn;
    bool off_keep_rtc = false;
    // cutoff-only firmware
    int co_low = 0;
    double co_next = 0;

    Stats s;
    std::vector<int> boots_per_hour;
    FILE* trace = nullptr;
    FILE* events = nullptr;

    Sim(const Params& params, Fw f) : p(params), fw(f), rng(params.seed) {
        soc = p.soc0;
        std::mt19937_64 wx(p.seed * 7919 + 13);
        std::uniform_real_distribution<double> u(0, 1);
        for (int d = 0; d < (int)p.days + 2; d++) {
            double x = u(wx);
            double sun = x < p.p_sunny ? p.sunny : x < p.p_sunny + p.p_cloudy ? p.cloudy : p.overcast;
            if (d >= p.dark_from && d < p.dark_to) sun = p.dark_sun;
            day_sun.push_back(sun);
        }
        boots_per_hour.assign((size_t)(p.days * 24) + 2, 0);
        std::memset(&rtc, 0x5A, sizeof(rtc));
    }

    Settings settings() const {
        Settings g = default_settings();
        if (p.off_mv) g.off_mv = p.off_mv;
        if (p.on_mv) g.on_mv = p.on_mv;
        if (fw != Fw::Guard) g.enabled = false;
        return sanitize(g);
    }

    double temp_c() const {
        double h = std::fmod(t / 3600.0, 24.0);
        double f = 0.5 - 0.5 * std::cos((h - 3.0) / 24.0 * 2 * M_PI);  // coldest at 03:00
        return p.t_night_c + f * (p.t_day_c - p.t_night_c);
    }

    // Charge current available now (mA), before the charger's own limits.
    double sun_ma() const {
        if (p.usb_power) return p.charger_max_ma;
        double h = std::fmod(t / 3600.0, 24.0);
        double rise = 12.0 - p.day_hours / 2, set = 12.0 + p.day_hours / 2;
        if (h <= rise || h >= set) return 0;
        double x = std::sin((h - rise) / p.day_hours * M_PI);
        return p.panel_ma * day_sun[(size_t)(t / 86400.0)] * x;
    }

    // Board current now (mA), and the peak within this step. peak_ldo is the
    // part of the peak that goes through the 3.3 V regulator: the front-end's
    // power amplifier runs from the cell directly.
    double peak_ldo = 0;
    void load(double& avg, double& peak) {
        load_inner(avg, peak);
        peak_ldo = peak;
        if (st == St::Run && tx_left > 0) peak_ldo = peak - p.tx_ma;
    }
    void load_inner(double& avg, double& peak) {
        switch (st) {
            case St::Off:   avg = peak = p.off_ma; return;
            case St::Sleep: avg = peak = p.sleep_ma; return;
            case St::Boot:
                if (phase_t < GATE_S) { avg = peak = 45; return; }
                if (phase_t < WIFI_S) { avg = peak = 70; return; }
                avg = 130; peak = 130 + p.wifi_peak_ma; return;
            case St::Run:
                avg = p.run_ma;
                peak = p.run_ma + (uni(rng) < 0.05 ? p.wifi_peak_ma : 0);
                if (tx_left > 0) { avg += p.tx_ma; peak = std::max(peak, p.run_ma + p.tx_ma); }
                return;
        }
    }

    // The cell node's voltage at a board current (mA), with the charger.
    double node_v(double load_ma, double* charge_ma_out = nullptr) {
        double o = ocv(soc), r = cell_r(p, soc, temp_c());
        double avail = std::min(sun_ma(), p.charger_max_ma);
        if (p.no_cell) {
            if (charge_ma_out) *charge_ma_out = load_ma;
            return 4.2 - load_ma / 1000.0 * 0.2;
        }
        // Constant voltage at 4.2 V: the charger supplies load + what the cell takes.
        double cell_ma_max = (4.2 - o) / r * 1000.0;
        double chg = std::min(avail, std::max(0.0, cell_ma_max + load_ma));
        if (protection_open) {
            // Cut off from the board; charging closes it again.
            if (chg > 0) protection_open = false;
            else { if (charge_ma_out) *charge_ma_out = 0; return 0.0; }
        }
        double cell_ma = chg - load_ma;
        if (charge_ma_out) *charge_ma_out = chg;
        return o + cell_ma / 1000.0 * r;
    }

    double rail_v(double nv, double load_ma) const {
        return std::min(3.3, nv - p.ldo_drop_v - load_ma / 1000.0 * p.ldo_r_ohm);
    }

    uint16_t adc_mv(double nv) {
        double v = nv * p.adc_gain + p.adc_offset_v + noise(rng) * p.adc_noise_v;
        if (p.no_cell) v = 0.08 + noise(rng) * 0.02;  // the divider sees nothing
        if (v < 0) v = 0;
        return (uint16_t)(v * 1000.0 + 0.5);
    }

    // The guard's careful reading: a median at the boot current.
    uint16_t gate_mv() {
        uint16_t v[15];
        double nv = node_v(45);
        for (int i = 0; i < 15; i++) v[i] = adc_mv(nv);
        std::sort(v, v + 15);
        return v[7];
    }

    void reset(Cause c, bool keep_rtc) {
        if (!keep_rtc) rtc_valid = false;
        cause = c;
        st = St::Boot;
        phase_t = 0;
        decided_early = false;
        adc_n = 0;
        tx_left = 0;
        mon = monitor();
        boot_mah = 0;
        co_low = 0;
        s.boots++;
        boots_per_hour[(size_t)(t / 3600.0)]++;
        if (events) std::fprintf(events, "%9.0f boot %-11s ocv %.3f temp %5.1f brownouts %u resting %u\n", t,
                                 cause_name(c), ocv(soc), temp_c(), rtc_valid ? rtc.brownouts : 0, rtc_valid ? rtc.resting : 0);
    }

    Reason sleep_reason = Reason::None;
    void go_sleep(double seconds, Reason why = Reason::None) {
        sleep_reason = why;
        if (events) std::fprintf(events, "%9.0f sleep %4.0f min (%s) ocv %.3f\n", t, seconds / 60, reason_name(why), ocv(soc));
        if (why == Reason::LowAtBoot || why == Reason::LowRunning) {
            bool fresh = !(rtc.checks > 0);
            if (fresh && ocv(soc) * p.adc_gain + p.adc_offset_v > settings().off_mv / 1000.0 + 0.15) s.premature_rests++;
        }
        st = St::Sleep;
        wake_at = t + seconds;
        s.rests++;
    }

    Retained& rtc_mem() {
        if (!rtc_valid) { std::memset(&rtc, 0x5A, sizeof(rtc)); rtc_valid = true; }
        return rtc;
    }

    // One step of dt seconds.
    void step(double dt) {
        double avg = 0, peak = 0;
        load(avg, peak);
        double chg = 0;
        double nv = node_v(avg, &chg);
        double nv_peak = node_v(peak);
        double cell_ma = chg - avg;
        if (!p.no_cell && !protection_open) {
            soc += cell_ma * dt / 3600.0 / p.capacity_mah;
            if (soc > 1.0) soc = 1.0;
        }
        if (st == St::Boot) boot_mah += avg * dt / 3600.0;

        // Stats
        s.total_s += dt;
        if (st == St::Run) s.run_s += dt;
        double o = ocv(soc);
        if (!p.no_cell) {
            s.min_ocv = std::min(s.min_ocv, o);
            if (o < 3.0) s.deep_s += dt;
        }
        if (nv > 0) s.min_node_v = std::min(s.min_node_v, nv);
        bool down = st != St::Run;
        if (down && s.down_since < 0) s.down_since = t;
        if (!down && s.down_since >= 0) {
            s.longest_down_s = std::max(s.longest_down_s, t - s.down_since);
            s.down_since = -1;
        }
        // (voltages as the board's ADC would read them)
        if (st == St::Sleep && fw == Fw::Guard && sleep_reason != Reason::Brownouts && chg > avg + 20 &&
            o * p.adc_gain + p.adc_offset_v > settings().on_mv / 1000.0 + 0.1)
            s.sleep_while_good_s += dt;

        // The cell's protection IC
        if (!p.no_cell && !protection_open && nv_peak < 2.5 && chg <= 0) {
            protection_open = true;
            s.protection_trips++;
        }

        // Power and resets
        double rail = protection_open ? 0 : rail_v(nv_peak, peak_ldo);
        if (st == St::Off) {
            // Held in reset until the rail can carry a start (the brownout
            // detector's reset, or no power at all).
            double nv_start = protection_open ? 0 : node_v(45);
            if (nv_start >= p.por_v && rail_v(nv_start, 45) >= p.rail_fail_v + 0.05)
                reset(off_cause, off_cause == Cause::Brownout && off_keep_rtc);
        } else if (rail < 1.8) {
            st = St::Off;  // the supply is gone: RTC memory with it
            off_cause = Cause::PowerOn;
            rtc_valid = false;
            s.collapses++;
        } else if ((st == St::Boot || st == St::Run) && rail < p.rail_fail_v) {
            s.brownouts++;
            if (events) std::fprintf(events, "%9.0f BROWNOUT in %s at %.0f s, node %.3f V peak %.0f mA\n", t,
                                     st == St::Boot ? "boot" : "run", phase_t, nv_peak, peak);
            if (st == St::Boot) s.wasted_mah += boot_mah;
            st = St::Off;
            off_cause = Cause::Brownout;
            off_keep_rtc = uni(rng) < p.rtc_keep_on_brownout;
        } else if (st == St::Sleep) {
            if (t + dt >= wake_at) { t = wake_at; reset(Cause::TimerWake, true); return; }
        }
        t += dt;
        if (st == St::Boot) boot_logic(dt);
        else if (st == St::Run) run_logic(dt);
    }

    void boot_logic(double dt) {
        double before = phase_t;
        phase_t += dt;
        if (fw == Fw::Guard) {
            if (before == 0) {
                // power_guard_early()
                Retained& r = rtc_mem();
                power_guard::load(r);
                if (cause == Cause::TimerWake && r.resting) {
                    Decision d = at_boot(r, retained_settings(r), cause, gate_mv());
                    if (d.sleep) { s.boots--; boots_per_hour[(size_t)(t / 3600.0)]--; go_sleep(d.seconds, d.reason); return; }
                    decided_early = true;
                }
            }
            if (before < GATE_S && phase_t >= GATE_S && !decided_early) {
                // power_guard_boot()
                Decision d = at_boot(rtc_mem(), settings(), cause, gate_mv());
                if (d.sleep) { go_sleep(d.seconds, d.reason); return; }
            }
        } else if (fw == Fw::None || fw == Fw::CutoffOnly) {
            // Neither looks at the cell while starting.
        }
        if (phase_t >= BOOT_S) { st = St::Run; phase_t = 0; co_next = t + 20; }
    }

    void run_logic(double dt) {
        phase_t += dt;
        if (tx_left > 0) tx_left -= dt;
        else if (uni(rng) < p.tx_per_hour / 3600.0 * dt) tx_left = p.tx_s;

        double avg = 0, peak = 0;
        load(avg, peak);
        uint16_t one = adc_mv(node_v(avg));   // measure_battery(): one reading a second
        adc_window[adc_n % 7] = one;
        adc_n++;
        if (fw == Fw::Guard) {
            uint16_t mv = 0;
            if (adc_n >= 7) {
                double sum = 0;
                for (double x : adc_window) sum += x;
                mv = (uint16_t)(sum / 7 + 0.5);
            }
            Decision d = tick(rtc_mem(), mon, settings(), (uint32_t)(phase_t * 1000), mv);
            if (d.sleep) go_sleep(d.seconds, d.reason);
        } else if (fw == Fw::CutoffOnly && t >= co_next) {
            co_next = t + 20;
            if (one < 3100) co_low++; else co_low = 0;
            if (co_low > 10) { go_sleep(86400); }
        }
    }

    void run() {
        reset(Cause::PowerOn, false);
        s.boots = 0;
        boots_per_hour.assign(boots_per_hour.size(), 0);
        double end = p.days * 86400.0;
        double next_trace = 0;
        while (t < end) {
            double dt = 1.0;
            if (st == St::Sleep) dt = std::max(1.0, std::min(60.0, wake_at - t));
            else if (st == St::Off) dt = off_cause == Cause::Brownout ? 2.0 : 60.0;
            if (trace && t >= next_trace) {
                double avg = 0, peak = 0;
                load(avg, peak);
                double chg = 0;
                double nv = node_v(avg, &chg);
                std::fprintf(trace, "%.4f,%s,%d,%.3f,%.3f,%.4f,%.0f,%.1f,%ld\n", t / 86400.0, fw_name(fw), (int)st,
                             ocv(soc), nv, soc, chg, temp_c(), s.brownouts);
                next_trace = t + 300;
            }
            step(dt);
        }
        if (s.down_since >= 0) s.longest_down_s = std::max(s.longest_down_s, t - s.down_since);
        for (int b : boots_per_hour) s.max_boots_hour = std::max(s.max_boots_hour, b);
    }
};

// ── Scenarios ───────────────────────────────────────────────────────────────

static Params winter_like(const Params& b, const char* name, double gain) {
    Params x = b; x.name = name; x.adc_gain = gain; return x;
}

static std::vector<Params> scenarios() {
    std::vector<Params> v;
    Params base;

    Params a = base; a.name = "summer"; a.day_hours = 15; a.t_day_c = 25; a.t_night_c = 15;
    a.p_sunny = 0.7; a.days = 30; v.push_back(a);

    Params b = base; b.name = "winter"; b.day_hours = 9; b.t_day_c = 6; b.t_night_c = -2;
    b.p_sunny = 0.2; b.p_cloudy = 0.45; b.days = 60; b.soc0 = 0.5; v.push_back(b);

    Params c = base; c.name = "dark-spell"; c.day_hours = 10; c.t_day_c = 10; c.t_night_c = 3;
    c.p_sunny = 0.6; c.dark_from = 5; c.dark_to = 17; c.days = 30; v.push_back(c);

    Params d = base; d.name = "small-panel"; d.panel_ma = 300; d.day_hours = 11; d.p_sunny = 0.45;
    d.days = 45; v.push_back(d);

    Params e = base; e.name = "lora-only"; e.run_ma = 55; e.panel_ma = 200; e.day_hours = 9;
    e.t_day_c = 6; e.t_night_c = -2; e.p_sunny = 0.25; e.days = 45; v.push_back(e);

    Params f = base; f.name = "worn-cold-cell"; f.r0_ohm = 0.45; f.day_hours = 9; f.t_day_c = 2;
    f.t_night_c = -8; f.p_sunny = 0.3; f.days = 30; v.push_back(f);

    Params g = base; g.name = "busy-radio"; g.tx_per_hour = 400; g.panel_ma = 900; g.days = 20;
    g.day_hours = 15; g.p_sunny = 0.8; g.t_day_c = 25; g.t_night_c = 15; g.capacity_mah = 6000;
    v.push_back(g);

    Params h = base; h.name = "small-cell"; h.capacity_mah = 1000; h.day_hours = 10; h.p_sunny = 0.4;
    h.t_night_c = 2; h.days = 30; v.push_back(h);

    Params i = winter_like(b, "adc-reads-high", 1.04); v.push_back(i);
    Params j = winter_like(b, "adc-reads-low", 0.96); v.push_back(j);

    Params k = b; k.name = "rtc-lost-on-brownout"; k.rtc_keep_on_brownout = 0.0; v.push_back(k);

    for (double fail : {2.7, 3.0, 3.1}) {
        Params m = b;
        char n[32]; std::snprintf(n, sizeof n, "bod-%.1fV", fail);
        m.name = n; m.rail_fail_v = fail; v.push_back(m);
    }

    Params u = base; u.name = "usb-with-cell"; u.usb_power = true; u.days = 5; v.push_back(u);
    Params w = base; w.name = "usb-no-cell"; w.usb_power = true; w.no_cell = true; w.days = 5; v.push_back(w);
    return v;
}


// ── Main ────────────────────────────────────────────────────────────────────

struct Row { std::string scenario; Fw fw; Stats s; };

static int failures = 0;
static void expect(bool ok, const std::string& what) {
    if (!ok) { std::fprintf(stderr, "EXPECTATION FAILED: %s\n", what.c_str()); failures++; }
}

int main(int argc, char** argv) {
    bool check_mode = argc > 1 && std::strcmp(argv[1], "--check") == 0;
    if (argc > 2 && std::strcmp(argv[1], "--trace") == 0) {
        for (const Params& p : scenarios()) {
            if (p.name != argv[2]) continue;
            std::printf("day,firmware,state,ocv,node_v,soc,charge_ma,temp_c,brownouts\n");
            for (Fw f : {Fw::None, Fw::Guard, Fw::CutoffOnly}) {
                Sim sim(p, f);
                sim.trace = stdout;
                sim.run();
            }
            return 0;
        }
        std::fprintf(stderr, "no scenario %s\n", argv[2]);
        return 2;
    }

    if (argc > 3 && std::strcmp(argv[1], "--events") == 0) {
        for (const Params& p : scenarios()) {
            if (p.name != argv[2]) continue;
            for (Fw f : {Fw::None, Fw::Guard, Fw::CutoffOnly}) {
                if (std::strcmp(fw_name(f), argv[3]) != 0) continue;
                Sim sim(p, f);
                sim.events = stdout;
                sim.run();
                return 0;
            }
        }
        std::fprintf(stderr, "usage: power_sim --events SCENARIO none|guard|cutoff-only\n");
        return 2;
    }
    if (argc > 1 && std::strcmp(argv[1], "--sweep") == 0) {
        std::printf("%-14s %5s %5s %6s %6s %8s %6s %7s %7s\n", "scenario", "off", "on", "up%", "boots", "brownout", "max/h",
                    "minOCV", "down h");
        for (const Params& base : scenarios()) {
            if (base.name != "winter" && base.name != "dark-spell" && base.name != "small-cell" &&
                base.name != "adc-reads-high" && base.name != "lora-only") continue;
            for (uint16_t off : {3300, 3350, 3400, 3450})
                for (uint16_t on : {3500, 3550, 3600, 3650, 3700}) {
                    if (on < off + GAP_MV_MIN) continue;
                    Params p = base; p.off_mv = off; p.on_mv = on;
                    Sim sim(p, Fw::Guard);
                    sim.run();
                    const Stats& s = sim.s;
                    std::printf("%-14s %5u %5u %6.1f %6ld %8ld %6d %7.2f %7.1f\n", p.name.c_str(), off, on,
                                100.0 * s.run_s / s.total_s, s.boots, s.brownouts, s.max_boots_hour, s.min_ocv,
                                s.longest_down_s / 3600.0);
                }
        }
        return 0;
    }

    std::vector<Row> rows;
    std::printf("%-22s %-11s %6s %6s %8s %8s %7s %6s %7s %7s %7s %8s\n", "scenario", "firmware", "up%",
                "boots", "brownout", "max/hour", "rests", "trips", "minOCV", "deep h", "down h", "lost mAh");
    for (const Params& p : scenarios()) {
        for (Fw f : {Fw::None, Fw::Guard, Fw::CutoffOnly}) {
            Sim sim(p, f);
            sim.run();
            const Stats& s = sim.s;
            std::printf("%-22s %-11s %6.1f %6ld %8ld %8d %7ld %6ld %7.2f %7.1f %7.1f %8.0f\n", p.name.c_str(),
                        fw_name(f), 100.0 * s.run_s / s.total_s, s.boots, s.brownouts, s.max_boots_hour, s.rests,
                        s.protection_trips, p.no_cell ? 0.0 : s.min_ocv, s.deep_s / 3600.0,
                        s.longest_down_s / 3600.0, s.wasted_mah);
            rows.push_back({p.name, f, s});
        }
    }
    if (!check_mode) return 0;

    // ── Expectations ───────────────────────────────────────────────────────
    auto get = [&](const std::string& sc, Fw f) -> const Stats& {
        for (const Row& r : rows) if (r.scenario == sc && r.fw == f) return r.s;
        static Stats none; return none;
    };
    for (const Row& r : rows) {
        if (r.fw != Fw::Guard) continue;
        const Stats& g = r.s;
        const std::string& n = r.scenario;
        // Never a boot loop: a few starts in any hour (the first steps of the
        // brownout pauses, 5 and 10 min, are the most), and on average far fewer.
        expect(g.max_boots_hour <= 10, n + ": guard starts at most 10 times in any hour");
        double days = g.total_s / 86400.0;
        expect(g.boots / days <= 40, n + ": guard starts at most 40 times a day on average");
        if (n != "worn-cold-cell") expect(g.max_boots_hour <= 4, n + ": with a sound cell, at most 4 starts in any hour");
        // The cell never goes below its empty voltage, nor trips its protection.
        expect(g.deep_s == 0, n + ": guard keeps the cell above 3.0 V open-circuit");
        expect(g.protection_trips == 0, n + ": guard never trips the cell's protection");
        // Brownouts are rare.
        expect(g.brownouts / days <= (n == "worn-cold-cell" ? 24 : 3), n + ": guard brownouts stay few");
        // It does not sleep through good sunshine for long.
        expect(g.sleep_while_good_s <= 2 * 3600.0, n + ": guard is not asleep for long while charged and charging");
        // Never worse than no guard for uptime by much (it gives up some evening hours on purpose).
        double up_g = g.run_s / g.total_s, up_n = get(n, Fw::None).run_s / get(n, Fw::None).total_s;
        expect(up_g >= up_n - 0.12, n + ": guard uptime within 12 points of no guard");
    }
    // Where the cell never runs low, the guard never acts.
    for (const char* n : {"summer", "busy-radio", "usb-with-cell", "usb-no-cell"}) {
        expect(get(n, Fw::Guard).rests == 0, std::string(n) + ": guard never sleeps with a healthy supply");
        expect(get(n, Fw::Guard).run_s / get(n, Fw::Guard).total_s > 0.99, std::string(n) + ": guard keeps it up");
    }
    // Where no guard boot-loops, the guard does better on every count that matters.
    for (const char* n : {"winter", "dark-spell", "worn-cold-cell", "lora-only", "small-cell"}) {
        const Stats& g = get(n, Fw::Guard);
        const Stats& z = get(n, Fw::None);
        expect(z.max_boots_hour > 4 || z.deep_s > 0 || z.protection_trips > 0,
               std::string(n) + ": the scenario does stress a node without a guard");
        expect(g.brownouts < z.brownouts || z.brownouts == 0, std::string(n) + ": fewer brownouts with the guard");
        expect(g.min_ocv > z.min_ocv, std::string(n) + ": the guard keeps the cell fuller at its lowest");
    }
    // The same on other weather: ten more seeds of the stressed scenarios.
    int seeded = 0;
    for (const Params& base : scenarios()) {
        if (base.name != "winter" && base.name != "dark-spell" && base.name != "small-cell" &&
            base.name != "lora-only" && base.name != "small-panel") continue;
        for (uint32_t seed = 2; seed <= 11; seed++) {
            Params p = base; p.seed = seed;
            Sim g(p, Fw::Guard), z(p, Fw::None);
            g.run(); z.run();
            std::string n = base.name + " seed " + std::to_string(seed);
            double days = g.s.total_s / 86400.0;
            expect(g.s.max_boots_hour <= 4, n + ": at most 4 starts in any hour");
            expect(g.s.deep_s == 0 && g.s.protection_trips == 0, n + ": the cell stays above empty");
            expect(g.s.brownouts / days <= 3, n + ": brownouts stay few");
            expect(g.s.run_s >= z.s.run_s - 0.12 * g.s.total_s, n + ": uptime within 12 points of no guard");
            expect(g.s.sleep_while_good_s <= 2 * 3600.0, n + ": not asleep for long while charged and charging");
            seeded++;
        }
    }
    std::printf("power_sim: %d more runs on other weather checked\n", seeded);
    if (failures) { std::fprintf(stderr, "power_sim: %d expectations failed\n", failures); return 1; }
    std::printf("power_sim: all expectations hold\n");
    return 0;
}
