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
//                         (about 30 ms awake), before USB serial and its 2 s
//                         wait;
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
#include <EEPROM.h>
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

// ── Settings (EEPROM, FirewallMode.h has the addresses) ────────────────────

static uint16_t pg_read_u16(int addr) {
    return (uint16_t)((EEPROM.read(config_addr(addr)) << 8) | EEPROM.read(config_addr(addr + 1)));
}

inline power_guard::Settings power_guard_settings_load() {
    power_guard::Settings s;
    s.enabled = EEPROM.read(config_addr(ADDR_CONF_PG_EN)) != 0x00;  // unset = on
    s.off_mv = pg_read_u16(ADDR_CONF_PG_OFF);
    s.on_mv = pg_read_u16(ADDR_CONF_PG_ON);
    s.check_min = EEPROM.read(config_addr(ADDR_CONF_PG_CHECK));
    return power_guard::sanitize(s);
}

// Writes without committing: the setup page's save commits.
inline void power_guard_settings_store(power_guard::Settings s) {
    s = power_guard::sanitize(s);
    EEPROM.write(config_addr(ADDR_CONF_PG_EN), s.enabled ? FIREWALL_ENABLE_BYTE : 0x00);
    EEPROM.write(config_addr(ADDR_CONF_PG_OFF), s.off_mv >> 8);
    EEPROM.write(config_addr(ADDR_CONF_PG_OFF + 1), s.off_mv & 0xFF);
    EEPROM.write(config_addr(ADDR_CONF_PG_ON), s.on_mv >> 8);
    EEPROM.write(config_addr(ADDR_CONF_PG_ON + 1), s.on_mv & 0xFF);
    EEPROM.write(config_addr(ADDR_CONF_PG_CHECK), (uint8_t)s.check_min);
    pg_settings = s;
}

// ── Pins held through deep sleep ────────────────────────────────────────────
// The radio's chip select high (a floating one can wake the SX1262), and on
// a V4 the front-end's power off, the display's power (Vext, active low) off
// and the battery divider off. Pin holds outlive the wake, so the next boot
// releases them before anything drives these pins.

#if BOARD_MODEL == BOARD_HELTEC32_V4
static bool pg_divider_switched() {
    #if defined(HELTEC_V4_R8)
    if (heltec_v4_r8()) return false;  // GPIO37 is the R8's PSRAM
    #endif
    return true;
}
#endif

static void pg_hold(int pin, int level) {
    // Level first, then let go of an old hold: the pin never floats between.
    pinMode(pin, OUTPUT);
    digitalWrite(pin, level);
    gpio_hold_dis((gpio_num_t)pin);
    gpio_hold_en((gpio_num_t)pin);
}

static void pg_hold_pins() {
    pg_hold(pin_cs, HIGH);
    #if BOARD_MODEL == BOARD_HELTEC32_V4
    pg_hold(LORA_PA_PWR_EN, LOW);
    pg_hold(Vext, HIGH);
    if (pg_divider_switched()) pg_hold(pin_ctrl, LOW);
    #endif
    gpio_deep_sleep_hold_en();
}

static void pg_release_pins() {
    gpio_deep_sleep_hold_dis();
    gpio_hold_dis((gpio_num_t)pin_cs);
    #if BOARD_MODEL == BOARD_HELTEC32_V4
    gpio_hold_dis((gpio_num_t)LORA_PA_PWR_EN);
    gpio_hold_dis((gpio_num_t)Vext);
    if (pg_divider_switched()) gpio_hold_dis((gpio_num_t)pin_ctrl);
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
    #if BOARD_MODEL == BOARD_HELTEC32_V4
    if (pg_divider_switched()) gpio_hold_dis((gpio_num_t)pin_ctrl);
    #endif
    init_pmu();   // switches the divider on (the V3's polarity is found here)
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
    if (pg_cause == power_guard::Cause::TimerWake && pg_retained.resting) {
        uint16_t mv = pg_read_mv();
        power_guard::Decision d = power_guard::at_boot(pg_retained, power_guard::retained_settings(pg_retained), pg_cause, mv);
        if (d.sleep) pg_deep_sleep(d.seconds, true);   // the other pins are still held
        pg_decided_early = true;
    }
    pg_release_pins();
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
