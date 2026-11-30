// The battery guard's board code on an emulated ESP32-S3 (tests/qemu_power).
// PowerGuardEsp32.h is included as the firmware includes it; what it needs
// from the firmware (pins, the radio, the battery reading, the settings
// addresses) is stood in for here. The battery is a number in RTC memory
// that the test sets over the UART, so it lasts through sleeps and restarts.
//
// Every start prints one line:
//   EMU boot cause=<Cause> reason=<esp_reset_reason> wake=<wakeup cause> resting=.. brownouts=.. checks=.. rests=.. early_sleeps=..
// and then commands are taken, one a line:
//   v <mV>                the battery
//   step <mV>             what the battery gains at each timer wake
//   settings <en> <off> <on> <check>
//   boot                  power_guard_boot(), as setup() calls it
//   run                   call power_guard_loop() with the battery as the averaged reading
//   brownout              restart the way the brownout detector does
//   restart               a software restart
//   state                 print the guard's record

#define FIREWALL_MODE 1
#define BOARD_HELTEC32_V3 0x3A
#define BOARD_HELTEC32_V4 0x3F
#define BOARD_MODEL BOARD_HELTEC32_V4

#include <Arduino.h>
#include <EEPROM.h>
#include <esp_sleep.h>
#include <esp_private/system_internal.h>

// The reset reason and wake cause the guard sees: the real ones, except after
// a restart this program made to stand for a deep sleep wake or a brownout
// (Espressif's QEMU can do neither; ESP-IDF keeps no such hint across a
// software restart).
RTC_NOINIT_ATTR uint32_t emu_reason_magic;
RTC_NOINIT_ATTR uint32_t emu_reason;
static const uint32_t EMU_REASON_MAGIC = 0x7E450;
static esp_reset_reason_t emu_reset_reason() {
    if (emu_reason_magic == EMU_REASON_MAGIC && esp_reset_reason() == ESP_RST_SW) return (esp_reset_reason_t)emu_reason;
    return esp_reset_reason();
}
static esp_sleep_wakeup_cause_t emu_wakeup_cause() {
    return emu_reset_reason() == ESP_RST_DEEPSLEEP ? ESP_SLEEP_WAKEUP_TIMER : esp_sleep_get_wakeup_cause();
}
static void emu_restart_as(esp_reset_reason_t reason) {
    emu_reason = reason;
    emu_reason_magic = EMU_REASON_MAGIC;
    esp_restart_noos();
}
#define POWER_GUARD_RESET_REASON() emu_reset_reason()
#define POWER_GUARD_WAKEUP_CAUSE() emu_wakeup_cause()

// As in the firmware (Config.h, FirewallMode.h, Boards.h for the V4)
#define config_addr(a) (a)
#define FIREWALL_ENABLE_BYTE 0x73
#define ADDR_CONF_PG_EN         0x2F0
#define ADDR_CONF_PG_OFF        0x2F1
#define ADDR_CONF_PG_ON         0x2F3
#define ADDR_CONF_PG_CHECK      0x2F5
const int pin_cs = 8, pin_reset = 12, pin_dio = 14, pin_busy = 13, pin_rxen = -1;
#define LORA_PA_PWR_EN 7
#define Vext GPIO_NUM_36
#define PIN_WAKEUP GPIO_NUM_0
#define WAKEUP_LEVEL 0
const uint8_t pin_ctrl = 37;

struct StandInRadio {
    void setPins(int, int, int, int, int) {}
    bool preInit() { return true; }
    void end() { Serial.println("EMU radio asleep"); }
};
StandInRadio stand_in_radio;
StandInRadio* LoRa = &stand_in_radio;
bool radio_online = false;
bool pmu_ready = false, battery_ready = false;
float battery_voltage = 0;
void stopRadio() { Serial.println("EMU radio stopped"); radio_online = false; }

RTC_NOINIT_ATTR uint32_t fake_magic;
RTC_NOINIT_ATTR uint32_t fake_mv;
RTC_NOINIT_ATTR uint32_t early_sleeps;   // timer wakes that went straight back to sleep
RTC_NOINIT_ATTR int32_t  fake_step;      // mV the battery gains at each timer wake (the panel)
static const uint32_t FAKE_MAGIC = 0xBA77E21;

bool init_pmu() { return true; }
float battery_read_volts() {
    if (fake_magic != FAKE_MAGIC) return 0;
    return fake_mv / 1000.0f;
}

// ── Deep sleep ──────────────────────────────────────────────────────────────
// Espressif's QEMU does not wake from deep sleep, so these stand in (linked
// with --wrap, platformio.ini): they log what the guard asks for, and "wake"
// at once by restarting with the deep sleep reset reason, the way the
// brownout detector restarts with its own. The timer itself is not waited
// for. Pin holds are logged and still made.
extern "C" {
#include <esp_rom_sys.h>
esp_err_t __real_gpio_hold_en(gpio_num_t pin);
esp_err_t __real_gpio_hold_dis(gpio_num_t pin);
void __real_gpio_deep_sleep_hold_en(void);
RTC_NOINIT_ATTR uint64_t emu_timer_us;
esp_err_t __wrap_esp_sleep_enable_timer_wakeup(uint64_t us) { emu_timer_us = us; return ESP_OK; }
esp_err_t __wrap_esp_sleep_enable_ext0_wakeup(gpio_num_t pin, int level) {
    esp_rom_printf("EMU wake pin %d level %d\r\n", (int)pin, level);
    return ESP_OK;
}
esp_err_t __wrap_gpio_hold_en(gpio_num_t pin) { esp_rom_printf("EMU hold %d\r\n", (int)pin); return __real_gpio_hold_en(pin); }
esp_err_t __wrap_gpio_hold_dis(gpio_num_t pin) { esp_rom_printf("EMU release %d\r\n", (int)pin); return __real_gpio_hold_dis(pin); }
void __wrap_gpio_deep_sleep_hold_en(void) { esp_rom_printf("EMU hold in sleep\r\n"); __real_gpio_deep_sleep_hold_en(); }
void __wrap_esp_deep_sleep_start(void) {
    esp_rom_printf("EMU deep sleep %llu s\r\n", emu_timer_us / 1000000ULL);
    emu_restart_as(ESP_RST_DEEPSLEEP);
}
}

#include "PowerGuardEsp32.h"

static bool running = false;
static esp_reset_reason_t seen_reason = ESP_RST_UNKNOWN;

static void print_state(const char* head) {
    const power_guard::Retained& r = power_guard_state();
    Serial.printf("%s cause=%d reason=%d wake=%d resting=%u why=%u brownouts=%u checks=%u rests=%u slept=%lu last=%u early_sleeps=%lu v=%lu\r\n",
                  head, (int)pg_cause, (int)seen_reason, (int)(seen_reason == ESP_RST_DEEPSLEEP ? ESP_SLEEP_WAKEUP_TIMER : esp_sleep_get_wakeup_cause()), r.resting, r.reason,
                  r.brownouts, r.checks, r.rests, (unsigned long)r.slept_s, r.last_mv,
                  (unsigned long)(fake_magic == FAKE_MAGIC ? early_sleeps : 0), (unsigned long)fake_mv);
}

void setup() {
    // Count the early sleeps: power_guard_early() does not return from one,
    // so count before it and take the count back if it returns.
    bool timer_rest = emu_reset_reason() == ESP_RST_DEEPSLEEP;
    if (fake_magic != FAKE_MAGIC) { fake_magic = FAKE_MAGIC; fake_mv = 0; early_sleeps = 0; fake_step = 0; }
    if (timer_rest) { early_sleeps++; fake_mv += fake_step; }
    power_guard_early();
    if (timer_rest) early_sleeps--;
    // Read once: the next restart is a plain one unless this program says otherwise.
    seen_reason = emu_reset_reason();
    emu_reason_magic = 0;
    Serial.begin(115200);
    EEPROM.begin(1024);
    print_state("EMU boot");
}

void loop() {
    if (running) {
        pmu_ready = true;
        battery_ready = true;
        battery_voltage = fake_mv / 1000.0f;
        power_guard_loop();
    }
    if (!Serial.available()) { delay(5); return; }
    String line = Serial.readStringUntil('\n');
    line.trim();
    if (line.startsWith("v ")) {
        fake_mv = (uint32_t)line.substring(2).toInt();
        Serial.printf("EMU ok v=%lu\r\n", (unsigned long)fake_mv);
    } else if (line.startsWith("step ")) {
        fake_step = (int32_t)line.substring(5).toInt();
        Serial.printf("EMU ok step=%ld\r\n", (long)fake_step);
    } else if (line.startsWith("settings ")) {
        int en, off, on, check;
        if (sscanf(line.c_str() + 9, "%d %d %d %d", &en, &off, &on, &check) == 4) {
            power_guard::Settings s;
            s.enabled = en != 0; s.off_mv = off; s.on_mv = on; s.check_min = check;
            power_guard_settings_store(s);
            EEPROM.commit();
            power_guard::Settings back = power_guard_settings_load();
            Serial.printf("EMU ok settings en=%d off=%u on=%u check=%u\r\n", back.enabled, back.off_mv, back.on_mv, back.check_min);
        }
    } else if (line == "boot") {
        power_guard_boot();
        Serial.println("EMU ok booted");
    } else if (line == "run") {
        running = true;
        Serial.println("EMU ok running");
    } else if (line == "brownout") {
        Serial.flush();
        emu_restart_as(ESP_RST_BROWNOUT);
    } else if (line == "restart") {
        Serial.flush();
        emu_reason_magic = 0;
        ESP.restart();
    } else if (line == "state") {
        print_state("EMU state");
    }
}
