// ─────────────────────────────────────────────────────────────────────────────
//  Metrics.h — what RGNode reports about itself, and how a reply packs it
//
//  One table names every value once: its number in a telemetry reply, its
//  Prometheus name and labels, whether it is a counter or a gauge, and what
//  the number sent is multiplied by to give the unit in the name. TELEMETRY.md
//  has the same table for people, and tools/rgnode_telemetry.py holds it for
//  the collector; tests/native/metrics_table.py checks the three agree.
//
//  A value keeps its number for good. A node on a roof is not reflashed when
//  the table grows, and a collector must never find something else under a
//  number it knows: new values take new numbers, old numbers are not reused.
//
//  A reply carries the values as Sideband telemetry (RETICULUM_BEHAVIOUR.md
//  §9): the time, the battery, and a custom sensor "rgnode" whose value is a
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
        FirmwareVersion        = 42,  // MAJ_VERS * 256 + MIN_VERS: sent before 2.0.2, now 48
        FirmwareSequence       = 43,
        UpdateState            = 44,
        GuardSleeps            = 45,  // since power was last cut
        GuardLastSleepReason   = 46,  // power_guard::Reason
        GuardLastSleepMv       = 47,
        FirmwareRelease        = 48,  // major * 65536 + minor * 256 + patch
        TransitHeld            = 49,
        // The way back to the requester of this reply, when the reply was
        // written (TelemetryResponder.h).
        ReplyRouteHops         = 50,
        ReplyRouteNextHop      = 51,  // the first 4 bytes of the next hop's transport id; 0: none, the requester is a neighbour
        ReplyRouteSide         = 52,  // Side
        ReplyRouteAgeMinutes   = 53,
        RepliesUnacknowledged  = 54,
        RouteDoubts            = 55,
        // While a firmware update is being received.
        UpdateBlocksStored     = 56,
        UpdateBlocks           = 57,
        UpdatePiecesStored     = 58,
        // What the node did, counted since it started (Transport, the
        // radio): their increase over an hour is a node's activity.
        AnnouncesReceived      = 59,
        AnnouncesRebroadcast   = 60,
        AnnouncesKeptOffLora   = 61,
        AnnouncesStampRejected = 62,
        PathRequestsReceived   = 63,
        PathRequestsAnswered   = 64,
        PathRequestsForwarded  = 65,
        PathsLearned           = 66,
        NextHopChanges         = 67,
        PacketsRelayed         = 68,
        DuplicatesDropped      = 69,
        LoraCrcErrors          = 70,
        LoraBusyWaits          = 71,
    };
}

// ─── Which replies a value goes in ──────────────────────────────────────────
// A reply is one packet, and every value at its largest does not fit in one.
// Most go in every reply. What the node is set to goes in some (Schedule),
// and in the first after it changes, so a collector gives out the last
// settings it had until a reply brings them again. The counters go in two
// groups, both in a reply that has room for them and in turns in one that
// has not: a counter read a reply late only spreads its increase over two
// readings (TELEMETRY.md, "Not in every reply").
namespace Group {
    enum : uint8_t {
        Every    = 0,
        Settings = 1,   // the LoRa settings
        Radio    = 2,   // counters: LoRa, and the traffic on each side
        Network  = 3,   // counters: transport, connections, telemetry
    };
    static const uint8_t COUNT = 4;
}

inline uint8_t group_of(uint8_t number) {
    switch (number) {
        case No::LoraFrequencyHz: case No::LoraBandwidthHz: case No::LoraSpreadingFactor:
        case No::LoraCodingRate: case No::LoraTxPowerDbm:
            return Group::Settings;
        case No::LoraAirtimeMs: case No::LoraTxDropped: case No::TransitHeld:
        case No::LoraRxPackets: case No::LoraTxPackets: case No::LoraRxBytes: case No::LoraTxBytes:
        case No::WanRxPackets: case No::WanTxPackets: case No::WanRxBytes: case No::WanTxBytes:
        case No::LanRxPackets: case No::LanTxPackets: case No::LanRxBytes: case No::LanTxBytes:
        case No::LoraCrcErrors: case No::LoraBusyWaits:
            return Group::Radio;
        case No::FirewallBlocked: case No::AnnouncesDropped: case No::BackboneConnects: case No::WifiDisconnects:
        case No::TelemetryReplies: case No::TelemetryRejected:
        case No::AnnouncesReceived: case No::AnnouncesRebroadcast: case No::AnnouncesKeptOffLora:
        case No::AnnouncesStampRejected: case No::PathRequestsReceived: case No::PathRequestsAnswered:
        case No::PathRequestsForwarded: case No::PathsLearned: case No::NextHopChanges:
        case No::PacketsRelayed: case No::DuplicatesDropped:
            return Group::Network;
        default:
            return Group::Every;
    }
}

// The group's name, in the tables (TELEMETRY.md's "Sent" column).
inline const char* group_name(uint8_t group) {
    switch (group) {
        case Group::Settings: return "settings";
        case Group::Radio:    return "radio counters";
        case Group::Network:  return "network counters";
        default:              return "every reply";
    }
}

// No::ReplyRouteSide: the firewall's sides, and Bluetooth.
namespace Side {
    enum : uint8_t {
        Lora      = 1,
        Wan       = 2,
        Lan       = 3,
        Bluetooth = 4,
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
    { No::Boots,                  "rgnode_boots_total",                    "",              Type::Counter, 1,      "Times the node has started." },
    { No::UptimeSeconds,          "rgnode_uptime_seconds",                 "",              Type::Gauge,   1,      "Time since the node started." },
    { No::BatteryMillivolts,      "rgnode_battery_volts",                  "",              Type::Gauge,   0.001,  "Battery voltage." },
    { No::BluetoothPeers,         "rgnode_bluetooth_peers",                "",              Type::Gauge,   1,      "Bluetooth peers connected." },
    { No::LoraAirtimeMs,          "rgnode_lora_airtime_seconds_total",     "",              Type::Counter, 0.001,  "Time the node has spent transmitting on LoRa." },
    { No::LoraChannelUtilization, "rgnode_lora_channel_utilization_ratio", "",              Type::Gauge,   0.0001, "Share of the last hour the LoRa channel was in use, by anyone." },
    { No::LoraAirtime,            "rgnode_lora_airtime_ratio",             "",              Type::Gauge,   0.0001, "Share of the last hour the node was transmitting on LoRa." },
    { No::LoraNoiseFloorDbm,      "rgnode_lora_noise_floor_dbm",           "",              Type::Gauge,   1,      "LoRa noise floor." },
    { No::LoraLastRssiDbm,        "rgnode_lora_last_rssi_dbm",             "",              Type::Gauge,   1,      "Signal strength of the last LoRa packet received." },
    { No::LoraLastSnrQuarterDb,   "rgnode_lora_last_snr_db",               "",              Type::Gauge,   0.25,   "Signal to noise ratio of the last LoRa packet received." },
    { No::LoraTxDropped,          "rgnode_lora_tx_dropped_packets_total",  "",              Type::Counter, 1,      "Packets not sent on LoRa because its queue was full." },
    { No::TransitHeld,            "rgnode_lora_transit_held_total",        "",              Type::Counter, 1,      "Frames passing through between far ends not sent on LoRa: the last hour's airtime was at the transit limit." },
    { No::LoraRxPackets,          "rgnode_interface_rx_packets_total",     "side=\"lora\"", Type::Counter, 1,      "Reticulum packets received." },
    { No::LoraTxPackets,          "rgnode_interface_tx_packets_total",     "side=\"lora\"", Type::Counter, 1,      "Reticulum packets sent." },
    { No::LoraRxBytes,            "rgnode_interface_rx_bytes_total",       "side=\"lora\"", Type::Counter, 1,      "Bytes of Reticulum packets received." },
    { No::LoraTxBytes,            "rgnode_interface_tx_bytes_total",       "side=\"lora\"", Type::Counter, 1,      "Bytes of Reticulum packets sent." },
    { No::WanRxPackets,           "rgnode_interface_rx_packets_total",     "side=\"wan\"",  Type::Counter, 1,      "Reticulum packets received." },
    { No::WanTxPackets,           "rgnode_interface_tx_packets_total",     "side=\"wan\"",  Type::Counter, 1,      "Reticulum packets sent." },
    { No::WanRxBytes,             "rgnode_interface_rx_bytes_total",       "side=\"wan\"",  Type::Counter, 1,      "Bytes of Reticulum packets received." },
    { No::WanTxBytes,             "rgnode_interface_tx_bytes_total",       "side=\"wan\"",  Type::Counter, 1,      "Bytes of Reticulum packets sent." },
    { No::LanRxPackets,           "rgnode_interface_rx_packets_total",     "side=\"lan\"",  Type::Counter, 1,      "Reticulum packets received." },
    { No::LanTxPackets,           "rgnode_interface_tx_packets_total",     "side=\"lan\"",  Type::Counter, 1,      "Reticulum packets sent." },
    { No::LanRxBytes,             "rgnode_interface_rx_bytes_total",       "side=\"lan\"",  Type::Counter, 1,      "Bytes of Reticulum packets received." },
    { No::LanTxBytes,             "rgnode_interface_tx_bytes_total",       "side=\"lan\"",  Type::Counter, 1,      "Bytes of Reticulum packets sent." },
    { No::FirewallBlocked,        "rgnode_firewall_blocked_packets_total", "",              Type::Counter, 1,      "Backbone packets the firewall dropped." },
    { No::AnnouncesDropped,       "rgnode_announces_dropped_total",        "",              Type::Counter, 1,      "Announces dropped with the held announces full." },
    { No::Paths,                  "rgnode_paths",                          "",              Type::Gauge,   1,      "Destinations in the path table." },
    { No::Links,                  "rgnode_links",                          "",              Type::Gauge,   1,      "Links the node is carrying." },
    { No::HeapFreeKib,            "rgnode_heap_free_bytes",                "",              Type::Gauge,   1024,   "Free internal heap." },
    { No::HeapMinFreeKib,         "rgnode_heap_min_free_bytes",            "",              Type::Gauge,   1024,   "Least free internal heap since the node started." },
    { No::BackboneConnects,       "rgnode_backbone_connects_total",        "",              Type::Counter, 1,      "Times a backbone connection came up." },
    { No::WifiDisconnects,        "rgnode_wifi_disconnects_total",         "",              Type::Counter, 1,      "Times WiFi was lost." },
    { No::ResetReason,            "rgnode_reset_reason",                   "",              Type::Gauge,   1,      "Why the node last started: the ESP32's reset reason code." },
    { No::WifiRssiDbm,            "rgnode_wifi_rssi_dbm",                  "",              Type::Gauge,   1,      "WiFi signal strength." },
    { No::TelemetryReplies,       "rgnode_telemetry_replies_total",        "",              Type::Counter, 1,      "Telemetry replies sent." },
    { No::TelemetryRejected,      "rgnode_telemetry_rejected_total",       "",              Type::Counter, 1,      "Messages to the telemetry address that got no reply." },
    { No::LoraFrequencyHz,        "rgnode_lora_frequency_hertz",           "",              Type::Gauge,   1,      "LoRa frequency." },
    { No::LoraBandwidthHz,        "rgnode_lora_bandwidth_hertz",           "",              Type::Gauge,   1,      "LoRa bandwidth." },
    { No::LoraSpreadingFactor,    "rgnode_lora_spreading_factor",          "",              Type::Gauge,   1,      "LoRa spreading factor." },
    { No::LoraCodingRate,         "rgnode_lora_coding_rate",               "",              Type::Gauge,   1,      "LoRa coding rate, the 5 to 8 of 4/5 to 4/8." },
    { No::LoraTxPowerDbm,         "rgnode_lora_tx_power_dbm",              "",              Type::Gauge,   1,      "LoRa transmit power, as configured." },
    { No::FirmwareSequence,       "rgnode_firmware_sequence",              "",              Type::Gauge,   1,      "Sequence number of the firmware update the node runs; 0 for a firmware flashed by hand." },
    { No::UpdateState,            "rgnode_update_state",                   "",              Type::Gauge,   1,      "Where the node is with a firmware update: 0 idle, 3 receiving, 4 building, 5 ready, 7 on trial, 8 failed." },
    { No::GuardSleeps,            "rgnode_battery_guard_sleeps_total",     "",              Type::Counter, 1,      "Times the battery guard put the node to sleep, since power was last cut." },
    { No::GuardLastSleepReason,   "rgnode_battery_guard_last_sleep_reason", "",             Type::Gauge,   1,      "Why the battery guard last put the node to sleep: 1 low at start, 2 low while running, 3 brownouts." },
    { No::GuardLastSleepMv,       "rgnode_battery_guard_last_sleep_volts", "",              Type::Gauge,   0.001,  "Battery voltage when the battery guard last put the node to sleep." },
    { No::ReplyRouteHops,         "rgnode_reply_route_hops",               "",              Type::Gauge,   1,      "Hops to the requester by the route the reply went." },
    { No::ReplyRouteSide,         "rgnode_reply_route_side",               "",              Type::Gauge,   1,      "Where the reply went out: 1 lora, 2 wan, 3 lan, 4 bluetooth." },
    { No::ReplyRouteAgeMinutes,   "rgnode_reply_route_age_seconds",        "",              Type::Gauge,   60,     "Age of the requester's announce that the reply's route came with, on the requester's clock." },
    { No::RepliesUnacknowledged,  "rgnode_replies_unacknowledged_total",   "",              Type::Counter, 1,      "Answers sent in a packet of their own that were not acknowledged: telemetry replies, and answers to an updater." },
    { No::RouteDoubts,            "rgnode_route_doubts_total",             "",              Type::Counter, 1,      "Routes to a requester or updater dropped or put in doubt after an answer to it was not acknowledged, and routes taken in doubt dropped again because the first answer along them was not." },
    { No::UpdateBlocksStored,     "rgnode_update_blocks_stored",           "",              Type::Gauge,   1,      "Blocks of the firmware update being received that are stored." },
    { No::UpdateBlocks,           "rgnode_update_blocks",                  "",              Type::Gauge,   1,      "Blocks in the firmware update being received." },
    { No::UpdatePiecesStored,     "rgnode_update_pieces_stored",           "",              Type::Gauge,   1,      "Pieces stored of the block being received, of up to 16." },
    { No::AnnouncesReceived,      "rgnode_announces_received_total",       "",              Type::Counter, 1,      "Announces that came in, on any side, copies included." },
    { No::AnnouncesRebroadcast,   "rgnode_announces_rebroadcast_total",    "",              Type::Counter, 1,      "Announces of other nodes the node sent on, each try counted; path responses not." },
    { No::AnnouncesKeptOffLora,   "rgnode_announces_kept_off_lora_total",  "",              Type::Counter, 1,      "Announces not broadcast on LoRa because of the LoRa announces setting." },
    { No::AnnouncesStampRejected, "rgnode_announces_stamp_rejected_total", "",              Type::Counter, 1,      "Announces dropped for a stamp that was missing or not good enough." },
    { No::PathRequestsReceived,   "rgnode_path_requests_received_total",   "",              Type::Counter, 1,      "Path requests taken in: well formed, stamped where required, and not a copy of one taken." },
    { No::PathRequestsAnswered,   "rgnode_path_requests_answered_total",   "",              Type::Counter, 1,      "Path requests taken in that the node answered, for itself or from its path table." },
    { No::PathRequestsForwarded,  "rgnode_path_requests_forwarded_total",  "",              Type::Counter, 1,      "Path requests taken in for a path the node did not know, passed on, or waiting on one passed on." },
    { No::PathsLearned,           "rgnode_paths_learned_total",            "",              Type::Counter, 1,      "Routes the node took to a destination it had no live route to." },
    { No::NextHopChanges,         "rgnode_next_hop_changes_total",         "",              Type::Counter, 1,      "Announces taken that changed the neighbour or the side a known destination is reached through." },
    { No::PacketsRelayed,         "rgnode_packets_relayed_total",          "",              Type::Counter, 1,      "Packets passed on as a transport node: to a next hop, on a link, or a proof on its way back." },
    { No::DuplicatesDropped,      "rgnode_duplicate_packets_dropped_total", "",             Type::Counter, 1,      "Packets dropped as copies of one the node had already taken." },
    { No::LoraCrcErrors,          "rgnode_lora_crc_errors_total",          "",              Type::Counter, 1,      "LoRa frames received with a bad CRC." },
    { No::LoraBusyWaits,          "rgnode_lora_busy_waits_total",          "",              Type::Counter, 1,      "Times a frame waiting to go out on LoRa found the channel busy." },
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
        TransitLimited     = 9,
    };
}

static const StateBit STATE_BITS[] = {
    { Bit::LoraOnline,         "rgnode_lora_online",          "The LoRa radio is on." },
    { Bit::WifiConnected,      "rgnode_wifi_connected",       "WiFi is connected." },
    { Bit::BackboneConnected,  "rgnode_backbone_connected",   "At least one backbone connection is up." },
    { Bit::LanClientConnected, "rgnode_lan_client_connected", "A device is connected to the local TCP server." },
    { Bit::LoraAirtimeLocked,  "rgnode_lora_airtime_locked",  "LoRa sending is paused by an airtime limit." },
    { Bit::BatteryCharging,    "rgnode_battery_charging",     "The battery is charging or full." },
    { Bit::EthernetUp,         "rgnode_ethernet_up",          "Wired Ethernet is up." },
    { Bit::BluetoothRunning,   "rgnode_bluetooth_running",    "Bluetooth is on." },
    { Bit::BatteryGuardOn,     "rgnode_battery_guard_on",     "The battery guard is on (POWER_GUARD.md)." },
    { Bit::TransitLimited,     "rgnode_lora_transit_limited", "Frames passing through between far ends are held back: the last hour's airtime is at the transit limit." },
};
static const size_t STATE_BITS_SIZE = sizeof(STATE_BITS) / sizeof(STATE_BITS[0]);

// No::FirmwareRelease (from a node before 2.0.2, No::FirmwareVersion)
// becomes the version label of rgnode_info, whose value is 1.
// No::ReplyRouteNextHop becomes the next_hop label of
// rgnode_reply_route_next_hop, in eight hex digits ("none" for 0), whose
// value is 1.
static const char NEXT_HOP_NAME[] = "rgnode_reply_route_next_hop";
static const char NEXT_HOP_HELP[] = "The neighbour the reply went through: the start of its transport id, in the next_hop label.";

// ─── A sample: the values of one reply ──────────────────────────────────────
// Values are packed in the order they were set: those of Group::Every first,
// then the groups the reply carries (pack_telemetry()).
class Sample {
public:
    static const uint8_t CAPACITY = 80;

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
    // The value set under `number`; false when there is none.
    bool get(uint8_t number, int64_t& value) const {
        for (uint8_t i = 0; i < _count; i++) {
            if (_numbers[i] == number) { value = _values[i]; return true; }
        }
        return false;
    }

private:
    uint8_t  _count = 0;
    uint8_t  _numbers[CAPACITY];
    int64_t  _values[CAPACITY];
};

// What Sideband's battery sensor holds. `known` false leaves the sensor out,
// and the temperature with it. The temperature is the chip's, in whole
// degrees Celsius; without one the slot is nil.
struct Battery {
    bool    known;
    uint8_t percent;
    bool    charging;
    bool    temperature_known = false;
    int16_t celsius = 0;
};

// ─── Sideband telemetry (the wire format) ───────────────────────────────────
static const uint8_t SENSOR_TIME    = 0x01;
static const uint8_t SENSOR_BATTERY = 0x04;
static const uint8_t SENSOR_CUSTOM  = 0xFF;
// RTNode's firmware labels its values "rtnode", and RGNode did before 2.0.0;
// the collector reads both (tools/rgnode_telemetry.py).
static const char    CUSTOM_LABEL[] = "rgnode";

// The groups a reply carries besides Group::Every, in the order they go in.
struct Groups {
    uint8_t order[Group::COUNT];
    uint8_t count = 0;
    void add(uint8_t group) { if (count < Group::COUNT) { order[count++] = group; } }
};

// What went in a reply: how many values, and which groups, a bit each
// (1 << group); Group::Every's only when all of its values went.
struct Packed {
    uint16_t values = 0;
    uint8_t  groups = 0;
};

namespace detail {
// One entry of the custom sensor's map, or none when it does not fit with
// the nil that ends the sensor after the map.
inline bool pack_value(LxmfLite::Writer& w, uint8_t number, int64_t value) {
    const size_t before = w.mark();
    w.unsigned_int(number);
    w.signed_int(value);
    if (!w.ok() || w.room() < 1) {
        w.rewind(before);
        return false;
    }
    return true;
}
}

namespace detail {
// pack_telemetry(), and with `by_group` false every value is taken to be
// of Group::Every.
inline size_t pack(uint8_t* out, size_t capacity, uint32_t utc, const Battery& battery, const Sample& sample,
                   const Groups& groups, Packed* packed, bool by_group) {
    LxmfLite::Writer w(out, capacity);
    w.map(battery.known ? 3 : 2);

    w.unsigned_int(SENSOR_TIME);
    w.unsigned_int(utc);

    if (battery.known) {
        // Charge in percent, whether it is charging, and a temperature or
        // nil. Sideband takes the temperature as it comes; the node sends
        // the chip's.
        w.unsigned_int(SENSOR_BATTERY);
        w.array(3);
        w.unsigned_int(battery.percent);
        w.flag(battery.charging);
        if (battery.temperature_known) { w.signed_int(battery.celsius); }
        else { w.nil(); }
    }

    // The custom sensor is a list of entries, each a label and a pair: a
    // value of any kind, and an icon for it or nil.
    w.unsigned_int(SENSOR_CUSTOM);
    w.array(1);
    w.array(2);
    w.str(CUSTOM_LABEL, sizeof(CUSTOM_LABEL) - 1);
    w.array(2);
    const size_t values_at = w.map16();
    auto group_at = [&](uint8_t i) { return by_group ? group_of(sample.number(i)) : (uint8_t)Group::Every; };

    Packed went;
    bool every = w.ok();
    for (uint8_t i = 0; i < sample.count() && every; i++) {
        if (group_at(i) != Group::Every) { continue; }
        if (pack_value(w, sample.number(i), sample.value(i))) { went.values++; }
        else { every = false; }
    }
    if (every) {
        went.groups |= 1u << Group::Every;
        for (uint8_t g = 0; g < groups.count; g++) {
            const uint8_t group = groups.order[g];
            if (group == Group::Every || group >= Group::COUNT || (went.groups & (1u << group))) { continue; }
            const size_t before = w.mark();
            uint16_t values = 0;
            bool whole = true;
            for (uint8_t i = 0; i < sample.count() && whole; i++) {
                if (group_at(i) != group) { continue; }
                if (pack_value(w, sample.number(i), sample.value(i))) { values++; }
                else { whole = false; }
            }
            if (whole) {
                went.values += values;
                went.groups |= 1u << group;
            }
            else { w.rewind(before); }
        }
    }
    w.set_map16(values_at, went.values);
    // The icon's nil comes after the map.
    w.nil();
    if (packed) { *packed = went; }
    return w.ok() ? w.size() : 0;
}
}

// Packs a sample as Sideband telemetry: a map from sensor number to the
// sensor's data. The values of Group::Every go first, in the order set, as
// many as fit; then, if all of those did, each of `groups` in turn, whole: a
// group that does not fit in the room left is left out, and the next one
// tried. Returns the length, or 0 when even the fixed part does not fit.
// `utc` is Unix seconds.
inline size_t pack_telemetry(uint8_t* out, size_t capacity, uint32_t utc, const Battery& battery, const Sample& sample,
                             const Groups& groups, Packed* packed = nullptr) {
    return detail::pack(out, capacity, utc, battery, sample, groups, packed, true);
}

// Every value in the order set, whatever its group, as many as fit: those
// set last are the ones left out.
inline size_t pack_telemetry(uint8_t* out, size_t capacity, uint32_t utc, const Battery& battery, const Sample& sample) {
    return detail::pack(out, capacity, utc, battery, sample, Groups(), nullptr, false);
}

// ─── What a requester's replies carry ───────────────────────────────────────
// The responder keeps one Schedule for each requester (TelemetryResponder.h).
// The settings go in the first reply after the node starts, the first after
// they change, the next after a reply that carried them went
// unacknowledged, and otherwise in every SETTINGS_EVERY-th. Of the two
// groups of counters, the one left out of more replies in a row goes first,
// so that when only one fits they take turns.
class Schedule {
public:
    static const uint8_t SETTINGS_EVERY = 4;

    // A check on a group's values, to see them change (not for security).
    static uint32_t digest(const Sample& sample, uint8_t group) {
        uint32_t h = 2166136261u;   // FNV-1a
        for (uint8_t i = 0; i < sample.count(); i++) {
            if (group_of(sample.number(i)) != group) { continue; }
            uint8_t bytes[9];
            bytes[0] = sample.number(i);
            const uint64_t v = (uint64_t)sample.value(i);
            for (uint8_t b = 0; b < 8; b++) { bytes[1 + b] = (uint8_t)(v >> (8 * b)); }
            for (uint8_t b = 0; b < sizeof(bytes); b++) { h = (h ^ bytes[b]) * 16777619u; }
        }
        return h;
    }

    // The groups of the next reply. last_lost: the last reply to this
    // requester went in a packet and was not acknowledged.
    Groups plan(const Sample& sample, bool last_lost) const {
        Groups groups;
        if (settings_due(digest(sample, Group::Settings), last_lost)) { groups.add(Group::Settings); }
        if (_waited[Group::Network] > _waited[Group::Radio]) { groups.add(Group::Network); groups.add(Group::Radio); }
        else { groups.add(Group::Radio); groups.add(Group::Network); }
        return groups;
    }

    // A reply went with these groups (Packed::groups); `settings` is the
    // digest of the settings it was planned with.
    void sent(uint8_t groups, uint32_t settings) {
        _last_had_settings = groups & (1u << Group::Settings);
        if (_last_had_settings) {
            _settings_sent = true;
            _settings = settings;
            _since_settings = 0;
        }
        else if (_since_settings < 255) { _since_settings++; }
        for (uint8_t group = Group::Radio; group < Group::COUNT; group++) {
            if (groups & (1u << group)) { _waited[group] = 0; }
            else if (_waited[group] < 255) { _waited[group]++; }
        }
    }

private:
    bool settings_due(uint32_t settings, bool last_lost) const {
        return !_settings_sent || settings != _settings || (last_lost && _last_had_settings)
               || _since_settings + 1 >= SETTINGS_EVERY;
    }

    bool     _settings_sent = false;
    bool     _last_had_settings = false;
    uint32_t _settings = 0;
    uint8_t  _since_settings = 0;           // replies since the last that carried them
    uint8_t  _waited[Group::COUNT] = {};    // replies in a row a group was left out of
};

} // namespace Metrics

#endif // METRICS_H
