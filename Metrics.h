// ─────────────────────────────────────────────────────────────────────────────
//  Metrics.h — what RTNode reports about itself, and how a reply packs it
//
//  One table names every value once: its number in a telemetry reply, its
//  Prometheus name and labels, whether it is a counter or a gauge, and what
//  the number sent is multiplied by to give the unit in the name. TELEMETRY.md
//  has the same table for people, and tools/rtnode_telemetry.py holds it for
//  the collector; tests/native/metrics_table.py checks the three agree.
//
//  A value keeps its number for good. A node on a roof is not reflashed when
//  the table grows, and a collector must never find something else under a
//  number it knows: new values take new numbers, old numbers are not reused.
//
//  A reply carries the values as Sideband telemetry (RETICULUM_BEHAVIOUR.md
//  §9): the time, the battery, and a custom sensor "rtnode" whose value is a
//  map from these numbers to whole numbers.
//
//  No Arduino, no Reticulum types, no heap (tests/native/test_metrics.cpp).
// ─────────────────────────────────────────────────────────────────────────────
#ifndef METRICS_H
#define METRICS_H

#include <stddef.h>
#include <stdint.h>

#include "LxmfLite.h"

namespace Metrics {

// ─── The numbers (the wire format) ──────────────────────────────────────────
namespace No {
    enum : uint8_t {
        Boots                  = 1,
        UptimeSeconds          = 2,
        BatteryMillivolts      = 3,
        State                  = 4,   // bits: see STATE_BITS
        BluetoothPeers         = 5,
        LoraAirtimeMs          = 6,
        LoraChannelUtilization = 7,   // 1/10000ths, over the last hour
        LoraAirtime            = 8,   // 1/10000ths, over the last hour
        LoraNoiseFloorDbm      = 9,
        LoraLastRssiDbm        = 10,
        LoraLastSnrQuarterDb   = 11,
        LoraTxDropped          = 12,
        LoraRxPackets          = 13,
        LoraTxPackets          = 14,
        LoraRxBytes            = 15,
        LoraTxBytes            = 16,
        WanRxPackets           = 17,
        WanTxPackets           = 18,
        WanRxBytes             = 19,
        WanTxBytes             = 20,
        LanRxPackets           = 21,
        LanTxPackets           = 22,
        LanRxBytes             = 23,
        LanTxBytes             = 24,
        FirewallBlocked        = 25,
        AnnouncesDropped       = 26,
        Paths                  = 27,
        Links                  = 28,
        HeapFreeKib            = 29,
        HeapMinFreeKib         = 30,
        BackboneConnects       = 31,
        WifiDisconnects        = 32,
        ResetReason            = 33,
        WifiRssiDbm            = 34,
        TelemetryReplies       = 35,
        TelemetryRejected      = 36,
        LoraFrequencyHz        = 37,
        LoraBandwidthHz        = 38,
        LoraSpreadingFactor    = 39,
        LoraCodingRate         = 40,
        LoraTxPowerDbm         = 41,
        FirmwareVersion        = 42,  // major * 256 + minor
        // 43 and 44: firmware updates (FIRMWARE_UPDATE.md)
        GuardSleeps            = 45,  // since power was last cut
        GuardLastSleepReason   = 46,  // power_guard::Reason
        GuardLastSleepMv       = 47,
    };
}

enum class Type : uint8_t { Gauge, Counter };

struct Metric {
    uint8_t     number;
    const char* name;     // the Prometheus metric
    const char* labels;   // its labels, or ""
    Type        type;
    double      scale;    // the number sent, times this, is in the unit of the name
    const char* help;
};

static const Metric TABLE[] = {
    { No::Boots,                  "rtnode_boots_total",                    "",              Type::Counter, 1,      "Times the node has started." },
    { No::UptimeSeconds,          "rtnode_uptime_seconds",                 "",              Type::Gauge,   1,      "Time since the node started." },
    { No::BatteryMillivolts,      "rtnode_battery_volts",                  "",              Type::Gauge,   0.001,  "Battery voltage." },
    { No::BluetoothPeers,         "rtnode_bluetooth_peers",                "",              Type::Gauge,   1,      "Bluetooth peers connected." },
    { No::LoraAirtimeMs,          "rtnode_lora_airtime_seconds_total",     "",              Type::Counter, 0.001,  "Time the node has spent transmitting on LoRa." },
    { No::LoraChannelUtilization, "rtnode_lora_channel_utilization_ratio", "",              Type::Gauge,   0.0001, "Share of the last hour the LoRa channel was in use, by anyone." },
    { No::LoraAirtime,            "rtnode_lora_airtime_ratio",             "",              Type::Gauge,   0.0001, "Share of the last hour the node was transmitting on LoRa." },
    { No::LoraNoiseFloorDbm,      "rtnode_lora_noise_floor_dbm",           "",              Type::Gauge,   1,      "LoRa noise floor." },
    { No::LoraLastRssiDbm,        "rtnode_lora_last_rssi_dbm",             "",              Type::Gauge,   1,      "Signal strength of the last LoRa packet received." },
    { No::LoraLastSnrQuarterDb,   "rtnode_lora_last_snr_db",               "",              Type::Gauge,   0.25,   "Signal to noise ratio of the last LoRa packet received." },
    { No::LoraTxDropped,          "rtnode_lora_tx_dropped_packets_total",  "",              Type::Counter, 1,      "Packets not sent on LoRa because its queue was full." },
    { No::LoraRxPackets,          "rtnode_interface_rx_packets_total",     "side=\"lora\"", Type::Counter, 1,      "Reticulum packets received." },
    { No::LoraTxPackets,          "rtnode_interface_tx_packets_total",     "side=\"lora\"", Type::Counter, 1,      "Reticulum packets sent." },
    { No::LoraRxBytes,            "rtnode_interface_rx_bytes_total",       "side=\"lora\"", Type::Counter, 1,      "Bytes of Reticulum packets received." },
    { No::LoraTxBytes,            "rtnode_interface_tx_bytes_total",       "side=\"lora\"", Type::Counter, 1,      "Bytes of Reticulum packets sent." },
    { No::WanRxPackets,           "rtnode_interface_rx_packets_total",     "side=\"wan\"",  Type::Counter, 1,      "Reticulum packets received." },
    { No::WanTxPackets,           "rtnode_interface_tx_packets_total",     "side=\"wan\"",  Type::Counter, 1,      "Reticulum packets sent." },
    { No::WanRxBytes,             "rtnode_interface_rx_bytes_total",       "side=\"wan\"",  Type::Counter, 1,      "Bytes of Reticulum packets received." },
    { No::WanTxBytes,             "rtnode_interface_tx_bytes_total",       "side=\"wan\"",  Type::Counter, 1,      "Bytes of Reticulum packets sent." },
    { No::LanRxPackets,           "rtnode_interface_rx_packets_total",     "side=\"lan\"",  Type::Counter, 1,      "Reticulum packets received." },
    { No::LanTxPackets,           "rtnode_interface_tx_packets_total",     "side=\"lan\"",  Type::Counter, 1,      "Reticulum packets sent." },
    { No::LanRxBytes,             "rtnode_interface_rx_bytes_total",       "side=\"lan\"",  Type::Counter, 1,      "Bytes of Reticulum packets received." },
    { No::LanTxBytes,             "rtnode_interface_tx_bytes_total",       "side=\"lan\"",  Type::Counter, 1,      "Bytes of Reticulum packets sent." },
    { No::FirewallBlocked,        "rtnode_firewall_blocked_packets_total", "",              Type::Counter, 1,      "Backbone packets the firewall dropped." },
    { No::AnnouncesDropped,       "rtnode_announces_dropped_total",        "",              Type::Counter, 1,      "Announces dropped with the held announces full." },
    { No::Paths,                  "rtnode_paths",                          "",              Type::Gauge,   1,      "Destinations in the path table." },
    { No::Links,                  "rtnode_links",                          "",              Type::Gauge,   1,      "Links the node is carrying." },
    { No::HeapFreeKib,            "rtnode_heap_free_bytes",                "",              Type::Gauge,   1024,   "Free internal heap." },
    { No::HeapMinFreeKib,         "rtnode_heap_min_free_bytes",            "",              Type::Gauge,   1024,   "Least free internal heap since the node started." },
    { No::BackboneConnects,       "rtnode_backbone_connects_total",        "",              Type::Counter, 1,      "Times a backbone connection came up." },
    { No::WifiDisconnects,        "rtnode_wifi_disconnects_total",         "",              Type::Counter, 1,      "Times WiFi was lost." },
    { No::ResetReason,            "rtnode_reset_reason",                   "",              Type::Gauge,   1,      "Why the node last started: the ESP32's reset reason code." },
    { No::WifiRssiDbm,            "rtnode_wifi_rssi_dbm",                  "",              Type::Gauge,   1,      "WiFi signal strength." },
    { No::TelemetryReplies,       "rtnode_telemetry_replies_total",        "",              Type::Counter, 1,      "Telemetry replies sent." },
    { No::TelemetryRejected,      "rtnode_telemetry_rejected_total",       "",              Type::Counter, 1,      "Messages to the telemetry address that got no reply." },
    { No::LoraFrequencyHz,        "rtnode_lora_frequency_hertz",           "",              Type::Gauge,   1,      "LoRa frequency." },
    { No::LoraBandwidthHz,        "rtnode_lora_bandwidth_hertz",           "",              Type::Gauge,   1,      "LoRa bandwidth." },
    { No::LoraSpreadingFactor,    "rtnode_lora_spreading_factor",          "",              Type::Gauge,   1,      "LoRa spreading factor." },
    { No::LoraCodingRate,         "rtnode_lora_coding_rate",               "",              Type::Gauge,   1,      "LoRa coding rate, the 5 to 8 of 4/5 to 4/8." },
    { No::LoraTxPowerDbm,         "rtnode_lora_tx_power_dbm",              "",              Type::Gauge,   1,      "LoRa transmit power, as configured." },
    { No::GuardSleeps,            "rtnode_battery_guard_sleeps_total",     "",              Type::Counter, 1,      "Times the battery guard put the node to sleep, since power was last cut." },
    { No::GuardLastSleepReason,   "rtnode_battery_guard_last_sleep_reason", "",             Type::Gauge,   1,      "Why the battery guard last put the node to sleep: 1 low at start, 2 low while running, 3 brownouts." },
    { No::GuardLastSleepMv,       "rtnode_battery_guard_last_sleep_volts", "",              Type::Gauge,   0.001,  "Battery voltage when the battery guard last put the node to sleep." },
};
static const size_t TABLE_SIZE = sizeof(TABLE) / sizeof(TABLE[0]);

// No::State is a set of bits, each a gauge that is 0 or 1.
struct StateBit {
    uint8_t     bit;
    const char* name;
    const char* help;
};

namespace Bit {
    enum : uint8_t {
        LoraOnline         = 0,
        WifiConnected      = 1,
        BackboneConnected  = 2,
        LanClientConnected = 3,
        LoraAirtimeLocked  = 4,
        BatteryCharging    = 5,
        EthernetUp         = 6,
        BluetoothRunning   = 7,
        BatteryGuardOn     = 8,
    };
}

static const StateBit STATE_BITS[] = {
    { Bit::LoraOnline,         "rtnode_lora_online",          "The LoRa radio is on." },
    { Bit::WifiConnected,      "rtnode_wifi_connected",       "WiFi is connected." },
    { Bit::BackboneConnected,  "rtnode_backbone_connected",   "At least one backbone connection is up." },
    { Bit::LanClientConnected, "rtnode_lan_client_connected", "A device is connected to the local TCP server." },
    { Bit::LoraAirtimeLocked,  "rtnode_lora_airtime_locked",  "LoRa sending is paused by an airtime limit." },
    { Bit::BatteryCharging,    "rtnode_battery_charging",     "The battery is charging or full." },
    { Bit::EthernetUp,         "rtnode_ethernet_up",          "Wired Ethernet is up." },
    { Bit::BluetoothRunning,   "rtnode_bluetooth_running",    "Bluetooth is on." },
    { Bit::BatteryGuardOn,     "rtnode_battery_guard_on",     "The battery guard is on (POWER_GUARD.md)." },
};
static const size_t STATE_BITS_SIZE = sizeof(STATE_BITS) / sizeof(STATE_BITS[0]);

// No::FirmwareVersion becomes the labels of rtnode_info, whose value is 1.

// ─── A sample: the values of one reply ──────────────────────────────────────
// Values are packed in the order they were set, and when a reply has no room
// for all of them it is the last ones set that are left out.
class Sample {
public:
    static const uint8_t CAPACITY = 48;

    void set(uint8_t number, int64_t value) {
        if (_count < CAPACITY) {
            _numbers[_count] = number;
            _values[_count] = value;
            _count++;
        }
    }
    uint8_t count() const { return _count; }
    uint8_t number(uint8_t i) const { return _numbers[i]; }
    int64_t value(uint8_t i) const { return _values[i]; }

private:
    uint8_t  _count = 0;
    uint8_t  _numbers[CAPACITY];
    int64_t  _values[CAPACITY];
};

// What Sideband's battery sensor holds. `known` false leaves the sensor out.
struct Battery {
    bool    known;
    uint8_t percent;
    bool    charging;
};

// ─── Sideband telemetry (the wire format) ───────────────────────────────────
static const uint8_t SENSOR_TIME    = 0x01;
static const uint8_t SENSOR_BATTERY = 0x04;
static const uint8_t SENSOR_CUSTOM  = 0xFF;
// The label and the metric names stay "rtnode" after the rename to rttNode:
// collectors, dashboards and alerts know them by these names (tests/kept_names.sh).
static const char    CUSTOM_LABEL[] = "rtnode";

// Packs a sample as Sideband telemetry: a map from sensor number to the
// sensor's data. Returns the length, or 0 when even the fixed part does not
// fit. `utc` is Unix seconds.
inline size_t pack_telemetry(uint8_t* out, size_t capacity, uint32_t utc, const Battery& battery, const Sample& sample) {
    LxmfLite::Writer w(out, capacity);
    w.map(battery.known ? 3 : 2);

    w.unsigned_int(SENSOR_TIME);
    w.unsigned_int(utc);

    if (battery.known) {
        // Charge in percent, whether it is charging, and a temperature the
        // node does not have.
        w.unsigned_int(SENSOR_BATTERY);
        w.array(3);
        w.unsigned_int(battery.percent);
        w.flag(battery.charging);
        w.nil();
    }

    // The custom sensor is a list of entries, each a label and a pair: a
    // value of any kind, and an icon for it or nil.
    w.unsigned_int(SENSOR_CUSTOM);
    w.array(1);
    w.array(2);
    w.str(CUSTOM_LABEL, sizeof(CUSTOM_LABEL) - 1);
    w.array(2);
    const size_t values_at = w.map16();
    uint16_t packed = 0;
    for (uint8_t i = 0; i < sample.count() && w.ok(); i++) {
        const size_t before = w.mark();
        w.unsigned_int(sample.number(i));
        w.signed_int(sample.value(i));
        // The icon's nil comes after the map.
        if (!w.ok() || w.room() < 1) {
            w.rewind(before);
            break;
        }
        packed++;
    }
    w.set_map16(values_at, packed);
    w.nil();
    return w.ok() ? w.size() : 0;
}

} // namespace Metrics

#endif // METRICS_H
