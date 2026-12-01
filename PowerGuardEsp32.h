// ─────────────────────────────────────────────────────────────────────────────
//  PowerGuardEsp32.h — low-battery and brownout protection on Heltec V3/V4
//
//  PowerGuard.h decides; this file measures the cell, keeps the guard's state
//  in RTC memory, reads and saves its settings, and puts the board to deep
//  sleep with a timer wake. POWER_GUARD.md describes the behaviour.
//
//  Three calls from RNode_Firmware.ino:
//    power_guard_early()  first thing in setup(): on a timer wake during a
//                         rest, look at the cell and go back to sleep at once
//                         (a fraction of a second awake), before USB serial
//                         and its 2 s wait;
//    power_guard_boot()   once the settings are readable (after
//                         EEPROM.begin()), before the display, WiFi,
//                         Bluetooth and the radio start;
//    power_guard_loop()   from loop(), on the averaged reading that
//                         measure_battery() keeps for the display.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef POWER_GUARD_ESP32_H
#define POWER_GUARD_ESP32_H

#if defined(FIREWALL_MODE) && (BOARD_MODEL == BOARD_HELTEC32_V3 || BOARD_MODEL == BOARD_HELTEC32_V4)
#define HAS_POWER_GUARD 1

#include <Arduino.h>
#include "NvsStorage.h"   // Preferences, on ESP-IDF's NVS
#include <esp_sleep.h>
#include <esp_system.h>
#include <driver/gpio.h>
#include "PowerGuard.h"

void stopRadio();

// RTC memory: survives deep sleep and restarts. power_guard::load() checks it.
RTC_NOINIT_ATTR power_guard::Retained pg_retained;

static power_guard::Cause    pg_cause = power_guard::Cause::PowerOn;
static power_guard::Settings pg_settings = power_guard::default_settings();
static power_guard::Monitor  pg_monitor = power_guard::monitor();
static bool     pg_decided_early = false;
static uint32_t pg_last_tick_ms = 0;

// ── Settings (NVS namespace "pguard") ───────────────────────────────────────
// Not in the EEPROM image: its free config bytes end at 0x2D7, where the
// firmware hash target begins (Device.h), and later branches need the rest.

static const char* PG_NVS_NS = "pguard";

inline power_guard::Settings power_guard_settings_load() {
    power_guard::Settings s = power_guard::default_settings();
    Preferences p;
    if (p.begin(PG_NVS_NS, true)) {
        s.enabled = p.getUChar("en", 1) != 0;
        s.off_mv = p.getUShort("off", s.off_mv);
        s.on_mv = p.getUShort("on", s.on_mv);
        s.check_min = p.getUShort("chk", s.check_min);
        p.end();
    }
    return power_guard::sanitize(s);
}

// Saved at once (the setup page's save calls it).
inline void power_guard_settings_store(power_guard::Settings s) {
    s = power_guard::sanitize(s);
    Preferences p;
    if (p.begin(PG_NVS_NS, false)) {
        p.putUChar("en", s.enabled ? 1 : 0);
        p.putUShort("off", s.off_mv);
        p.putUShort("on", s.on_mv);
        p.putUShort("chk", s.check_min);
        p.end();
    }
    pg_settings = s;
}

// ── Pins through deep sleep ─────────────────────────────────────────────────
// Held, as MeshCore does on the V4: the radio's chip select high (a floating
// one can wake the SX1262) and, on a V4, the front-end's power off. Both are
// RTC pads (GPIO8, GPIO7), whose hold needs nothing else powered and touches
// no other pin. Holds outlive the wake, so every start releases them, level
// set first so the pin never floats (ESP-IDF's gpio_hold_dis() note).
// Not held, set as sleep_now() sets them: on a V4 the display's power (Vext,
// active low) off and the battery divider off.

#if BOARD_MODEL == BOARD_HELTEC32_V4
static bool pg_divider_switched() {
    #if defined(HELTEC_V4_R8)
    if (heltec_v4_r8()) return false;  // GPIO37 is the R8's PSRAM
    #endif
    return true;
}
#endif

static void pg_set(int pin, int level) {
    pinMode(pin, OUTPUT);
    digitalWrite(pin, level);
}

static void pg_hold(int pin, int level) {
    pg_set(pin, level);
    gpio_hold_dis((gpio_num_t)pin);
    gpio_hold_en((gpio_num_t)pin);
}

static void pg_hold_pins() {
    pg_hold(pin_cs, HIGH);
    #if BOARD_MODEL == BOARD_HELTEC32_V4
    pg_hold(LORA_PA_PWR_EN, LOW);
    pg_set(Vext, HIGH);
    if (pg_divider_switched()) pg_set(pin_ctrl, LOW);
    #endif
}

static void pg_release_pins() {
    pg_set(pin_cs, HIGH);
    gpio_hold_dis((gpio_num_t)pin_cs);
    #if BOARD_MODEL == BOARD_HELTEC32_V4
    pg_set(LORA_PA_PWR_EN, LOW);
    gpio_hold_dis((gpio_num_t)LORA_PA_PWR_EN);
    #endif
}

// ── Measuring ───────────────────────────────────────────────────────────────

// The median of a burst of readings, in mV, with the divider on and the
// radio idle (the guard reads before the radio starts). Same scale as the
// voltage the display and telemetry show.
static uint16_t pg_read_mv() {
    #if defined(RTNODE_EMULATED)
    return 0;     // Espressif's QEMU has no ADC: analogRead() never returns there
    #endif
    init_pmu();   // switches the divider on (the V3's polarity is found once, Power.h)
    delay(10);    // let the divider's capacitor settle
    const int n = 15;
    uint16_t v[n];
    for (int i = 0; i < n; i++) {
        float volts = battery_read_volts();
        if (volts < 0) volts = 0;
        if (volts > 60) volts = 60;
        v[i] = (uint16_t)(volts * 1000.0f + 0.5f);
        delayMicroseconds(300);
    }
    for (int i = 1; i < n; i++) {
        uint16_t x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
        v[j + 1] = x;
    }
    return v[n / 2];
}

// Why the chip started. The emulator test (tests/qemu_power) supplies its own,
// as Espressif's QEMU cannot wake from deep sleep or brown out.
#ifndef POWER_GUARD_RESET_REASON
#define POWER_GUARD_RESET_REASON() esp_reset_reason()
#define POWER_GUARD_WAKEUP_CAUSE() esp_sleep_get_wakeup_cause()
#endif

static power_guard::Cause pg_classify() {
    switch (POWER_GUARD_RESET_REASON()) {
        case ESP_RST_POWERON:  return power_guard::Cause::PowerOn;
        case ESP_RST_BROWNOUT: return power_guard::Cause::Brownout;
        case ESP_RST_DEEPSLEEP: {
            esp_sleep_wakeup_cause_t w = POWER_GUARD_WAKEUP_CAUSE();
            if (w == ESP_SLEEP_WAKEUP_EXT0 || w == ESP_SLEEP_WAKEUP_EXT1) return power_guard::Cause::ButtonWake;
            return power_guard::Cause::TimerWake;
        }
        default: return power_guard::Cause::Restart;
    }
}

inline bool power_guard_brownout_start() { return pg_cause == power_guard::Cause::Brownout; }

// ── Sleeping ────────────────────────────────────────────────────────────────

// Deep sleep for `seconds`, or until the PRG button is pressed. radio_asleep:
// the SX1262 was put to sleep before and has not been touched since (a timer
// wake during a rest); otherwise it is put to sleep here.
static void pg_deep_sleep(uint32_t seconds, bool radio_asleep) {
    if (!radio_asleep) {
        if (radio_online) {
            stopRadio();
        } else {
            LoRa->setPins(pin_cs, pin_reset, pin_dio, pin_busy, pin_rxen);
            if (LoRa->preInit()) LoRa->end();
        }
    }
    pg_hold_pins();
    esp_sleep_enable_timer_wakeup((uint64_t)seconds * 1000000ULL);
    // The PRG button, as sleep_now() has it.
    esp_sleep_enable_ext0_wakeup(PIN_WAKEUP, WAKEUP_LEVEL);
    esp_deep_sleep_start();
}

static void pg_print_mv(uint16_t mv) {
    if (power_guard::measurable(mv)) Serial.printf("cell %u.%02u V", mv / 1000, (mv % 1000) / 10);
    else Serial.printf("no cell (%u mV)", mv);
}

// ── The three calls ─────────────────────────────────────────────────────────

void power_guard_early() {
    power_guard::load(pg_retained);
    pg_cause = pg_classify();
    // Pins are held only by a guard sleep, and a hold outlives only a deep
    // sleep wake (any reset clears it): release on such a wake, and leave
    // the pins alone on every other start.
    bool woke = POWER_GUARD_RESET_REASON() == ESP_RST_DEEPSLEEP;
    if (pg_cause == power_guard::Cause::TimerWake && pg_retained.resting) {
        uint16_t mv = pg_read_mv();
        power_guard::Decision d = power_guard::at_boot(pg_retained, power_guard::retained_settings(pg_retained), pg_cause, mv);
        if (d.sleep) pg_deep_sleep(d.seconds, true);   // the other pins are still held
        pg_decided_early = true;
    }
    if (woke) pg_release_pins();
}

void power_guard_boot() {
    pg_settings = power_guard_settings_load();
    const power_guard::Retained& r = pg_retained;
    if (pg_decided_early) {
        Serial.printf("[Power] Awake after a rest (%s, began with ", power_guard::reason_name((power_guard::Reason)r.reason));
        pg_print_mv(r.rest_mv);
        Serial.printf(", %u wakes, %lu min asleep): ", r.checks + 1, (unsigned long)(r.slept_s / POWER_GUARD_MINUTE_S));
        pg_print_mv(r.last_mv);
        Serial.print("\r\n");
    } else {
        uint16_t mv = pg_read_mv();
        power_guard::Decision d = power_guard::at_boot(pg_retained, pg_settings, pg_cause, mv);
        Serial.printf("[Power] Start (%s), ", power_guard::cause_name(pg_cause));
        pg_print_mv(mv);
        if (!pg_settings.enabled) Serial.print(": battery guard off\r\n");
        else if (!d.sleep) Serial.printf(": running (sleeps below %u mV, back above %u mV)\r\n", pg_settings.off_mv, pg_settings.on_mv);
        else {
            Serial.printf(": asleep for %lu min (%s", (unsigned long)(d.seconds / POWER_GUARD_MINUTE_S),
                          power_guard::reason_name(d.reason));
            if (d.reason == power_guard::Reason::Brownouts) Serial.printf(", %u in a row", r.brownouts);
            Serial.print(")\r\n");
            Serial.flush();
            pg_deep_sleep(d.seconds, false);
        }
    }
    pg_monitor = power_guard::monitor();
}

void power_guard_loop() {
    uint32_t now = millis();
    if (now - pg_last_tick_ms < 1000) return;
    pg_last_tick_ms = now;
    uint16_t mv = 0;
    if (pmu_ready && battery_ready && battery_voltage > 0 && battery_voltage < 60) {
        mv = (uint16_t)(battery_voltage * 1000.0f + 0.5f);
    }
    power_guard::Decision d = power_guard::tick(pg_retained, pg_monitor, pg_settings, now, mv);
    if (d.sleep) {
        Serial.print("[Power] ");
        pg_print_mv(mv);
        Serial.printf(" for %lu s: asleep for %lu min, back above %u mV\r\n",
                      (unsigned long)(power_guard::LOW_HOLD_MS / 1000), (unsigned long)(d.seconds / POWER_GUARD_MINUTE_S), pg_settings.on_mv);
        Serial.flush();
        pg_deep_sleep(d.seconds, false);
    }
}

// For the setup page.
inline uint16_t power_guard_read_now() { return pg_read_mv(); }
inline const power_guard::Retained& power_guard_state() { return pg_retained; }
inline const power_guard::Settings& power_guard_current_settings() { return pg_settings; }

#endif
#endif
