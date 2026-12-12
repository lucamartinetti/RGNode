// ─────────────────────────────────────────────────────────────────────────────
//  FirmwareUpdate.h — the node's firmware updates: its settings, and when it runs
//
//  When the operator has turned "Firmware updates" on in the captive-portal
//  configuration and listed an updater and a release key, the node takes new
//  firmware sent to its LXMF address (FirmwareUpdateResponder.h,
//  FIRMWARE_UPDATE.md). This file is the firmware's side of that: it reads
//  the settings, gives the update code the board (FwEsp32Board.h) and the
//  battery, and calls it from the main loop.
//
//  A build has it with -DRGNODE_FWUPDATE=1. Off, or without an updater and a
//  key, it costs one comparison per pass of loop() and sends nothing; but an
//  image that is on trial always has its trial ended, whatever the settings
//  say.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef FIRMWARE_UPDATE_H
#define FIRMWARE_UPDATE_H

#if defined(FIREWALL_MODE) && defined(RGNODE_FWUPDATE) && RGNODE_FWUPDATE && defined(ESP32)

#include <Arduino.h>
#include <Transport.h>
#include <Log.h>
#include <string.h>

#include "FirewallMode.h"
#include "Telemetry.h"
#include "FwEsp32Board.h"
#include "FirmwareUpdateResponder.h"
#include "NodeSettingsBoard.h"

// The board, as a bundle's manifest names it. An image is for one of these
// and no other: the V4 R8 build is not the V4 build, though a V4 runs it.
#ifndef FWUPDATE_BOARD
    #if defined(HELTEC_V4_R8) && HELTEC_V4_R8
        #define FWUPDATE_BOARD "heltec_v4_r8"
    #elif BOARD_MODEL == BOARD_HELTEC32_V4
        #define FWUPDATE_BOARD "heltec_v4"
    #else
        #error "a build with RGNODE_FWUPDATE needs a name for its board here, as a bundle's manifest carries it"
    #endif
#endif

static_assert(FIREWALL_UPDATE_UPDATERS == fw_update::UPDATERS, "the settings hold as many updaters as the responder takes");
static_assert(FIREWALL_UPDATE_KEYS == FwUpdate::RELEASE_KEYS, "the settings hold as many release keys as the receiver takes");
static_assert(FIREWALL_UPDATE_KEY_LEN == FwBundle::PUBLIC_KEY_LENGTH, "a release key is an Ed25519 public key");

// Externally-defined state (see Config.h / Power.h)
extern bool    battery_ready;
extern float   battery_voltage;
extern uint8_t battery_state;

static uint16_t fwupdate_battery_mv() {
    return battery_ready ? (uint16_t)(battery_voltage * 1000.0f + 0.5f) : 0;
}
static bool fwupdate_charging() {
    return battery_state == BATTERY_STATE_CHARGING || battery_state == BATTERY_STATE_CHARGED;
}

static FwEsp32Board fwupdate_board(FWUPDATE_BOARD, fwupdate_battery_mv, fwupdate_charging);
// Whether the image running is on trial with nobody to end its trial: the
// update code not started for it, because Reticulum did not start or nothing
// could be set up. -1: not looked at yet.
static int8_t fwupdate_trial_unattended = -1;
static uint32_t fwupdate_trial_unattended_until_s = 0;

// Gives up an image on trial that the update code is not watching, when its
// trial's time is over: the time its activation set, or the default.
inline void fwupdate_end_unattended_trial() {
    if (fwupdate_trial_unattended < 0) {
        fwupdate_trial_unattended = (fwupdate_board.begin() && fwupdate_board.on_trial()) ? 1 : 0;
        if (fwupdate_trial_unattended == 1) {
            FwUpdate::Saved saved;
            if (!fwupdate_board.load(saved)) { memset(&saved, 0, sizeof(saved)); }
            fwupdate_trial_unattended_until_s = (uint32_t)FwUpdate::trial_minutes_of(saved) * 60UL;
        }
    }
    if (fwupdate_trial_unattended == 1 && millis() / 1000UL >= fwupdate_trial_unattended_until_s) {
        Serial.println("[Update] On trial and not confirmed in time: going back to the old image");
        Serial.flush();
        fwupdate_board.fall_back();
    }
}

// ─── The node's settings, for its updaters (NodeSettings.h) ─────────────────
static NodeSettingsStore    node_settings_store;
static NodeSettingsPlatform node_settings_platform;
static NodeSettings::Manager node_settings;
static bool node_settings_begun = false;

// Call early in setup(), once the settings are loaded and before anything is
// started with them. A node that finds a change of settings on trial here
// restarted during the trial, whatever the cause, the new values among
// them: the old ones go back and it restarts at once, before the radio or
// the network is set up with the new ones.
inline void node_settings_boot() {
    if (node_settings_begun) { return; }
    node_settings_begun = true;
    node_settings.begin(node_settings_store, node_settings_platform, millis() / 1000UL);
    if (node_settings.phase() == NodeSettings::Phase::Trial) {
        Serial.printf("[Settings] A change of settings is on trial for %u minutes; the old ones come back unless it is confirmed\r\n",
                      (unsigned)node_settings.minutes_left());
    } else if (node_settings.phase() == NodeSettings::Phase::Reverted && node_settings.busy()) {
        Serial.println("[Settings] Restarted during a trial of new settings: the old ones are back; restarting with them");
        Serial.flush();
        delay(100);
        ESP.restart();
    }
}

// The operator saved the setup page: what it says stands, and no trial
// undoes it.
void node_settings_operator_saved() {
    if (node_settings_begun) { node_settings.forget(); }
    NodeSettingsPlatform::erase();
}

// Call once after RNS has started and Transport::identity() is available.
inline void fwupdate_init() {
#ifdef FWUPDATE_BUILD_NOTE
    // A word a build can carry, to tell two builds of one source apart in
    // the log (a test of an update needs two images that differ).
    RNS::notice(std::string("[Update] Build note: ") + FWUPDATE_BUILD_NOTE);
#endif
    if (!fwupdate_board.begin()) {
        RNS::verbose("[Update] No second app slot on this board: no firmware updates");
        return;
    }
    const bool on_trial = fwupdate_board.on_trial();
    if (!firewall_state.update_enabled && !on_trial) {
        RNS::verbose("[Update] Firmware updates disabled (configure in portal to enable)");
        return;
    }

    fw_update::Settings settings = {};
    char name_buf[40];
    settings.name = lxmf_display_name(name_buf, sizeof(name_buf));
    settings.announce_interval_s = (uint32_t)firewall_state.telemetry_announce_hours * 60UL * 60UL;
    if (firewall_state.update_enabled) {
        settings.updater_count = FIREWALL_UPDATE_UPDATERS;
        memcpy(settings.updaters, firewall_state.update_updaters, sizeof(settings.updaters));
        memcpy(settings.keys, firewall_state.update_keys, sizeof(settings.keys));
    }
    node_settings_boot();
    if (!fw_update::begin(settings, fwupdate_board, &node_settings, &node_settings_store) && on_trial) {
        RNS::warning("[Update] On trial, and the update code did not start: going back when the trial's time is over");
    }
}

// Periodic loop hook — call from the main loop(), whether Reticulum has
// started or not, and from any loop that keeps the node from reaching it
// (the setup portal's): an image on trial in which the update code did not
// start has nobody to confirm it, and is given up when its trial is over.
inline void fwupdate_loop() {
    // A change of settings on trial ends when its time is over, whether or
    // not anybody can still reach the node to confirm it.
    if (node_settings_begun) { node_settings.loop(millis() / 1000UL); }
    if (fw_update::started()) { fw_update::loop(); return; }
    fwupdate_end_unattended_trial();
}

#else

inline void fwupdate_init() {}
inline void fwupdate_loop() {}
inline void node_settings_boot() {}
void node_settings_operator_saved() {}

#endif
#endif // FIRMWARE_UPDATE_H
