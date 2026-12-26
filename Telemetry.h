// ─────────────────────────────────────────────────────────────────────────────
//  Telemetry.h — the node's telemetry: what it measures, and when it runs
//
//  When the operator has turned "Telemetry" on in the captive-portal
//  configuration and listed who may ask, the node answers telemetry requests
//  sent to it by LXMF (TelemetryResponder.h, TELEMETRY.md). This file is the
//  firmware's side of that: it reads the settings, gathers the values a
//  reply carries (Metrics.h has the table), and keeps the few counts nothing
//  else in the firmware keeps.
//
//  Off, it costs one comparison per pass of loop() and sends nothing.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef TELEMETRY_H
#define TELEMETRY_H

#ifdef FIREWALL_MODE

#include <Arduino.h>
#include <Interface.h>
#include <Destination.h>
#include <Transport.h>
#include <Log.h>
#include <stdio.h>
#include <string.h>

#include "FirewallMode.h"
#include "ResourceMonitor.h"
#include "TelemetryResponder.h"
#if defined(RGNODE_FWUPDATE) && RGNODE_FWUPDATE
    #include "FirmwareUpdateResponder.h"
#endif

#if defined(ESP32)
    #include "NvsStorage.h"   // Preferences, on ESP-IDF's NVS
    #include <WiFi.h>
    #include <esp_idf_version.h>
    #include <esp_timer.h>
    #include <rom/rtc.h>
#endif

// The chip's temperature in each reply (TELEMETRY.md). Read once a reply,
// with Arduino's temperatureRead(), which on ESP-IDF 5 and later installs
// the IDF's driver once and reads through the function the radio PHY reads
// the sensor with, under the same lock. Before that, it restarted the sensor
// on every call outside that lock, and a WiFi board that read it once a
// second hung (Power.h, init_pmu(): firewall builds still never read it
// there). The new read has not run on a board with WiFi on, so by default
// only a node with WiFi off reads it:
//   TELEMETRY_CHIP_TEMPERATURE_WIFI_OFF (2, the default on IDF 5 and later):
//       with WiFi off in the settings and not running, else the slot is nil;
//   1 (-DTELEMETRY_CHIP_TEMPERATURE): in every reply, WiFi or not;
//   0: never, the slot is nil.
#define TELEMETRY_CHIP_TEMPERATURE_WIFI_OFF 2
#ifndef TELEMETRY_CHIP_TEMPERATURE
    #if defined(ESP32) && defined(ESP_IDF_VERSION_MAJOR) && ESP_IDF_VERSION_MAJOR >= 5
        #define TELEMETRY_CHIP_TEMPERATURE TELEMETRY_CHIP_TEMPERATURE_WIFI_OFF
    #else
        #define TELEMETRY_CHIP_TEMPERATURE 0
    #endif
#endif

static_assert(FIREWALL_TELEMETRY_REQUESTERS == telemetry::REQUESTERS, "the settings hold as many requesters as the responder takes");
static_assert(FIREWALL_TELEMETRY_ADDRESS_LEN == LxmfLite::HASH_LENGTH, "a requester is an LXMF address");

// Externally-defined state (see Config.h / RNode_Firmware.ino)
extern RNS::Interface lora_interface;
extern RNS::Interface tcp_rns_interfaces[FIREWALL_BACKBONE_SLOTS];
extern RNS::Interface local_tcp_rns_interface;
extern uint32_t lora_freq;
extern uint32_t lora_bw;
extern int      lora_sf;
extern int      lora_cr;
extern int      lora_txp;
extern bool     radio_online;
extern bool     airtime_lock;
extern transit_cap::Gate transit_gate;
extern float    longterm_airtime;
extern float    longterm_channel_util;
extern int      noise_floor;
extern int      last_rssi;
extern uint8_t  last_snr_raw;
extern bool     battery_ready;
extern float    battery_voltage;
extern float    battery_percent;
extern uint8_t  battery_state;

// The node's telemetry address in RTC memory, for the captive-portal page
// (see RNode_Firmware.ino, next to the node and probe hashes).
#ifndef NODE_HASH_RTC_MAGIC
#define NODE_HASH_RTC_MAGIC  0x504B4841UL
#endif
extern uint32_t rtc_node_hash_magic;
extern char     rtc_node_hash_hex[33];
extern char     rtc_telemetry_hash_hex[33];

// ─── Counts kept here ───────────────────────────────────────────────────────
static uint32_t telemetry_boots             = 0;   // kept in NVS
static uint64_t telemetry_lora_airtime_us   = 0;   // since boot
static uint32_t telemetry_backbone_connects = 0;
static uint32_t telemetry_wifi_disconnects  = 0;
static bool     telemetry_backbone_was_up[FIREWALL_BACKBONE_SLOTS] = { false, false, false, false };
static bool     telemetry_wifi_was_up       = false;

// A LoRa transmission's time on air, from add_airtime().
inline void telemetry_note_lora_airtime(float milliseconds) {
    if (milliseconds > 0) { telemetry_lora_airtime_us += (uint64_t)(milliseconds * 1000.0f); }
}

#if defined(ESP32)
// "rgnode"; a node updated from RTNode had it under "rtnode" (FromRTNode.h moves it).
static const char* TELEMETRY_NVS_NS    = "rgnode";
static const char* TELEMETRY_NVS_BOOTS = "tlm_boots";

// telemetry::Floors in NVS (TelemetryResponder.h): per slot, the requester's
// address and the time in the newest request answered from it, so that a
// recorded request is not answered again after a restart. The address is
// kept with the time: a slot whose requester changed gives nothing.
struct TelemetryFloorsNvs : telemetry::Floors {
    static void key(char* out, size_t size, uint8_t slot) { snprintf(out, size, "tlm_floor%u", (unsigned)slot); }
    bool get(const RNS::Bytes& address, double& timestamp) override {
        if (address.size() != LxmfLite::HASH_LENGTH) return false;
        Preferences prefs;
        if (!prefs.begin(TELEMETRY_NVS_NS, true)) return false;
        bool found = false;
        uint8_t blob[LxmfLite::HASH_LENGTH + sizeof(double)];
        for (uint8_t slot = 0; slot < telemetry::REQUESTERS && !found; slot++) {
            char name[16];
            key(name, sizeof(name), slot);
            if (prefs.getBytesLength(name) == sizeof(blob) && prefs.getBytes(name, blob, sizeof(blob)) == sizeof(blob)
                && memcmp(blob, address.data(), LxmfLite::HASH_LENGTH) == 0) {
                memcpy(&timestamp, blob + LxmfLite::HASH_LENGTH, sizeof(double));
                found = true;
            }
        }
        prefs.end();
        return found;
    }
    void put(uint8_t slot, const RNS::Bytes& address, double timestamp) override {
        if (address.size() != LxmfLite::HASH_LENGTH || slot >= telemetry::REQUESTERS) return;
        Preferences prefs;
        if (!prefs.begin(TELEMETRY_NVS_NS, false)) return;
        uint8_t blob[LxmfLite::HASH_LENGTH + sizeof(double)];
        memcpy(blob, address.data(), LxmfLite::HASH_LENGTH);
        memcpy(blob + LxmfLite::HASH_LENGTH, &timestamp, sizeof(double));
        char name[16];
        key(name, sizeof(name), slot);
        prefs.putBytes(name, blob, sizeof(blob));
        prefs.end();
    }
};
static TelemetryFloorsNvs telemetry_floors;

// One flash write per boot, and only with telemetry on.
static void telemetry_count_boot() {
    Preferences prefs;
    if (!prefs.begin(TELEMETRY_NVS_NS, false)) return;
    telemetry_boots = prefs.getUInt(TELEMETRY_NVS_BOOTS, 0) + 1;
    prefs.putUInt(TELEMETRY_NVS_BOOTS, telemetry_boots);
    prefs.end();
}
#endif

// ─── The values of a reply ──────────────────────────────────────────────────
// Set after the way back to the requester, which the responder sets first.
// Which of them a reply carries goes by their group (Metrics::group_of()):
// those of every reply in the order set here, then the groups due, each in
// the order set here. tests/native/test_metrics.cpp weighs a reply in this
// order; keep the two in step.
static void telemetry_collect(Metrics::Sample& sample, Metrics::Battery& battery) {
    namespace No = Metrics::No;
    namespace Bit = Metrics::Bit;

    const bool charging = (battery_state == BATTERY_STATE_CHARGING || battery_state == BATTERY_STATE_CHARGED);
    uint32_t state = 0;
    if (radio_online)                             state |= 1UL << Bit::LoraOnline;
    if (firewall_state.wifi_connected)            state |= 1UL << Bit::WifiConnected;
    if (firewall_backbone_connected_count() > 0)  state |= 1UL << Bit::BackboneConnected;
    if (firewall_state.ap_tcp_connected)          state |= 1UL << Bit::LanClientConnected;
    if (airtime_lock)                             state |= 1UL << Bit::LoraAirtimeLocked;
    if (transit_cap::shut(firewall_state.transit_airtime_limit, longterm_airtime)) state |= 1UL << Bit::TransitLimited;
    if (battery_ready && charging)                state |= 1UL << Bit::BatteryCharging;
    if (firewall_state.eth_up)                    state |= 1UL << Bit::EthernetUp;
    if (firewall_state.ble_running)               state |= 1UL << Bit::BluetoothRunning;
#if defined(HAS_POWER_GUARD)
    if (power_guard_current_settings().enabled)   state |= 1UL << Bit::BatteryGuardOn;
#endif

    // Power and health.
#if defined(ESP32)
    sample.set(No::UptimeSeconds, esp_timer_get_time() / 1000000);
#else
    sample.set(No::UptimeSeconds, millis() / 1000);
#endif
    sample.set(No::Boots, telemetry_boots);
    if (battery_ready) {
        sample.set(No::BatteryMillivolts, (int64_t)(battery_voltage * 1000.0f + 0.5f));
        float percent = battery_percent;
        if (percent < 0.0f) percent = 0.0f;
        if (percent > 100.0f) percent = 100.0f;
        battery.known = true;
        battery.percent = (uint8_t)(percent + 0.5f);
        battery.charging = charging;
#if TELEMETRY_CHIP_TEMPERATURE
        // The chip's temperature, in the battery sensor's slot for one. NAN
        // when it cannot be read, and then left out.
    #if TELEMETRY_CHIP_TEMPERATURE == TELEMETRY_CHIP_TEMPERATURE_WIFI_OFF
        if (!firewall_state.wifi_enabled && WiFi.getMode() == WIFI_MODE_NULL)
    #endif
        {
            const float celsius = temperatureRead();
            if (celsius > -100.0f && celsius < 200.0f) {
                battery.temperature_known = true;
                battery.celsius = (int16_t)(celsius + (celsius < 0 ? -0.5f : 0.5f));
            }
        }
#endif
    }
    sample.set(No::State, state);
#if defined(ESP32)
    sample.set(No::ResetReason, (int64_t)rtc_get_reset_reason(0));
    sample.set(No::HeapFreeKib, ESP.getFreeHeap() / 1024);
    sample.set(No::HeapMinFreeKib, ESP.getMinFreeHeap() / 1024);
#endif
#if defined(HAS_POWER_GUARD)
    // The battery guard (POWER_GUARD.md): its record outlives its sleeps, so
    // the first reply after one says why the node was away.
    {
        const power_guard::Retained& guard = power_guard_state();
        sample.set(No::GuardSleeps, guard.rests);
        if (guard.rests) {
            sample.set(No::GuardLastSleepReason, guard.reason);
            sample.set(No::GuardLastSleepMv, guard.rest_mv);
        }
    }
#endif

    // LoRa. A level the radio has not measured yet stays at -292.
    sample.set(No::LoraAirtimeMs, (int64_t)(telemetry_lora_airtime_us / 1000));
    sample.set(No::LoraAirtime, (int64_t)(longterm_airtime * 10000.0f + 0.5f));
    sample.set(No::LoraChannelUtilization, (int64_t)(longterm_channel_util * 10000.0f + 0.5f));
    if (noise_floor > -292) sample.set(No::LoraNoiseFloorDbm, noise_floor);
    if (last_rssi > -292) {
        sample.set(No::LoraLastRssiDbm, last_rssi);
        sample.set(No::LoraLastSnrQuarterDb, (int8_t)last_snr_raw);
    }
    sample.set(No::LoraTxDropped, res::lora_drops_total());
    sample.set(No::TransitHeld, transit_gate.held);
#if MODEM == SX1262
    sample.set(No::LoraCrcErrors, LoRa->crcErrors());
#endif
    sample.set(No::LoraBusyWaits, csma::busy_waits());

    // Traffic, by side: LoRa, the backbone connections, the local TCP server.
    if (lora_interface) {
        sample.set(No::LoraRxPackets, lora_interface.rx_packets());
        sample.set(No::LoraTxPackets, lora_interface.tx_packets());
        sample.set(No::LoraRxBytes, lora_interface.rx_bytes());
        sample.set(No::LoraTxBytes, lora_interface.tx_bytes());
    }
    if (firewall_any_backbone_enabled()) {
        uint32_t rx_packets = 0, tx_packets = 0, rx_bytes = 0, tx_bytes = 0;
        for (size_t slot = 0; slot < FIREWALL_BACKBONE_SLOTS; slot++) {
            if (!tcp_rns_interfaces[slot]) continue;
            rx_packets += tcp_rns_interfaces[slot].rx_packets();
            tx_packets += tcp_rns_interfaces[slot].tx_packets();
            rx_bytes   += tcp_rns_interfaces[slot].rx_bytes();
            tx_bytes   += tcp_rns_interfaces[slot].tx_bytes();
        }
        sample.set(No::WanRxPackets, rx_packets);
        sample.set(No::WanTxPackets, tx_packets);
        sample.set(No::WanRxBytes, rx_bytes);
        sample.set(No::WanTxBytes, tx_bytes);
    }
    if (local_tcp_rns_interface) {
        sample.set(No::LanRxPackets, local_tcp_rns_interface.rx_packets());
        sample.set(No::LanTxPackets, local_tcp_rns_interface.tx_packets());
        sample.set(No::LanRxBytes, local_tcp_rns_interface.rx_bytes());
        sample.set(No::LanTxBytes, local_tcp_rns_interface.tx_bytes());
    }

    // Transport.
    sample.set(No::FirewallBlocked, RNS::Transport::firewall_blocked_count());
    sample.set(No::AnnouncesDropped, RNS::Transport::ingress_dropped_count());
    sample.set(No::Paths, (int64_t)RNS::Transport::get_destination_table().size());
    sample.set(No::Links, (int64_t)RNS::Transport::get_link_table().size());

    // What transport did (RNS::Transport::Activity).
    {
        const RNS::Transport::Activity& did = RNS::Transport::activity();
        sample.set(No::AnnouncesReceived, did.announces_received);
        sample.set(No::AnnouncesRebroadcast, did.announces_rebroadcast);
        sample.set(No::AnnouncesKeptOffLora, did.announces_kept_off);
        sample.set(No::AnnouncesStampRejected, did.announces_stamp_rejected);
        sample.set(No::PathRequestsReceived, did.path_requests_received);
        sample.set(No::PathRequestsAnswered, did.path_requests_answered);
        sample.set(No::PathRequestsForwarded, did.path_requests_forwarded);
        sample.set(No::PathsLearned, did.paths_learned);
        sample.set(No::NextHopChanges, did.next_hop_changes);
        sample.set(No::PacketsRelayed, did.packets_relayed);
        sample.set(No::DuplicatesDropped, did.duplicates_dropped);
    }

    // Connections.
    sample.set(No::BackboneConnects, telemetry_backbone_connects);
    sample.set(No::WifiDisconnects, telemetry_wifi_disconnects);
#if defined(ESP32)
    if (firewall_state.wifi_connected) sample.set(No::WifiRssiDbm, (int64_t)WiFi.RSSI());
#endif
    sample.set(No::BluetoothPeers, firewall_state.ble_peers);

    sample.set(No::TelemetryReplies, telemetry::replies());
    sample.set(No::TelemetryRejected, telemetry::rejected());

    // The firmware, and its updates on a node that takes them.
    sample.set(No::FirmwareRelease, ((int64_t)RGNODE_VERSION_MAJOR << 16) | (RGNODE_VERSION_MINOR << 8) | RGNODE_VERSION_PATCH);
#if defined(RGNODE_FWUPDATE) && RGNODE_FWUPDATE
    if (fw_update::started()) {
        sample.set(No::FirmwareSequence, fw_update::sequence());
        sample.set(No::UpdateState, fw_update::update_state());
        if (fw_update::receiving()) {
            sample.set(No::UpdateBlocksStored, fw_update::blocks_stored());
            sample.set(No::UpdateBlocks, fw_update::blocks());
            sample.set(No::UpdatePiecesStored, fw_update::pieces_stored());
        }
    }
#endif

    // What the node is set to (Metrics::Group::Settings): not in every
    // reply, but in the first after it changes (TELEMETRY.md, "Not in every
    // reply").
    sample.set(No::LoraFrequencyHz, lora_freq);
    sample.set(No::LoraBandwidthHz, lora_bw);
    sample.set(No::LoraSpreadingFactor, (uint8_t)lora_sf);   // 5 to 12
    sample.set(No::LoraCodingRate, (uint8_t)lora_cr);        // 5 to 8
    if (lora_txp != 0xFF) sample.set(No::LoraTxPowerDbm, lora_txp);
}

// The side a reply goes out on (Metrics::Side): the firewall's sides, and
// the Bluetooth peers' slots, which BleInterface.h names BLE1 to BLE8.
static uint8_t telemetry_side_of(const RNS::Interface& interface) {
    if (!interface) return 0;
    const RNS::Bytes hash = interface.get_hash();
    if (lora_interface && lora_interface.get_hash() == hash) return Metrics::Side::Lora;
    if (interface.is_backbone()) return Metrics::Side::Wan;
    if (local_tcp_rns_interface && local_tcp_rns_interface.get_hash() == hash) return Metrics::Side::Lan;
    if (interface.name().rfind("BLE", 0) == 0) return Metrics::Side::Bluetooth;
    return 0;
}

// ─── Public API ─────────────────────────────────────────────────────────────

// The display name of the node's LXMF address: the node's name, or, as the
// interface discovery announce names a node without one, "RGNode-" and the
// start of its hash. `buffer` holds the second kind.
inline const char* lxmf_display_name(char* buffer, size_t size) {
    if (firewall_state.node_name[0] != '\0') return firewall_state.node_name;
    const char* hex = (rtc_node_hash_magic == NODE_HASH_RTC_MAGIC && rtc_node_hash_hex[0] != '\0') ? rtc_node_hash_hex : "";
    snprintf(buffer, size, "RGNode-%.8s", hex[0] ? hex : "unknown");
    return buffer;
}

// Call once after RNS has started and Transport::identity() is available.
// Notes the telemetry address for the captive-portal page whether telemetry
// is on or not, so that it can be given to a collector first.
inline void telemetry_init() {
    if (!RNS::Transport::identity()) return;

    const std::string address = RNS::Destination::hash(RNS::Transport::identity(), "lxmf", "delivery").toHex();
    snprintf(rtc_telemetry_hash_hex, sizeof(rtc_telemetry_hash_hex), "%.32s", address.c_str());

    if (!firewall_state.telemetry_enabled) {
        RNS::verbose("[Telemetry] Telemetry disabled (configure in portal to enable)");
        return;
    }

    telemetry::Settings settings = {};
    char name_buf[40];
    settings.name = lxmf_display_name(name_buf, sizeof(name_buf));
    settings.announce_interval_s = (uint32_t)firewall_state.telemetry_announce_hours * 60UL * 60UL;
    settings.requester_count = FIREWALL_TELEMETRY_REQUESTERS;
    memcpy(settings.requesters, firewall_state.telemetry_requesters, sizeof(settings.requesters));
    settings.side_of = telemetry_side_of;
    settings.neighbours = firewall_state.telemetry_neighbours;

#if defined(ESP32)
    telemetry::keep_floors(&telemetry_floors);
#endif
    if (telemetry::begin(settings, telemetry_collect)) {
#if defined(ESP32)
        telemetry_count_boot();
#endif
    }
}

// Periodic loop hook — call from the main loop().
inline void telemetry_loop() {
    if (!telemetry::started()) return;

    // The connection flags are kept up to date by loop(); a change between
    // two passes is a connection made or lost.
    for (size_t slot = 0; slot < FIREWALL_BACKBONE_SLOTS; slot++) {
        const bool up = firewall_state.backbones[slot].connected;
        if (up && !telemetry_backbone_was_up[slot]) telemetry_backbone_connects++;
        telemetry_backbone_was_up[slot] = up;
    }
    if (!firewall_state.wifi_connected && telemetry_wifi_was_up) telemetry_wifi_disconnects++;
    telemetry_wifi_was_up = firewall_state.wifi_connected;

    telemetry::loop();
}

#endif // FIREWALL_MODE
#endif // TELEMETRY_H
