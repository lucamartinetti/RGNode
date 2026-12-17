// Host-side tests for Metrics.h: the table of what RGNode reports, and the
// Sideband telemetry a reply carries it in (RETICULUM_BEHAVIOUR.md §9).
// Run with tests/native/run.sh — no board needed.
//
// What LXMF and Sideband make of a reply is checked by them:
//
//     c++ -std=c++17 -o /tmp/test_metrics tests/native/test_metrics.cpp
//     /tmp/test_metrics --emit | python tests/native/lxmf_vectors.py check
//
// and the table against the collector's and the one in TELEMETRY.md:
//
//     /tmp/test_metrics --table | python tests/native/metrics_table.py

#include "../../Metrics.h"

#include <cstdio>
#include <cstring>
#include <set>
#include <string>

using namespace Metrics;
using LxmfLite::Head;
using LxmfLite::Kind;
using LxmfLite::Reader;

static int failures = 0;

static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

static std::string hex(const uint8_t* data, size_t length) {
    static const char* DIGITS = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < length; i++) {
        out += DIGITS[data[i] >> 4];
        out += DIGITS[data[i] & 0x0F];
    }
    return out;
}

static bool ends_with(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

// ── The table ───────────────────────────────────────────────────────────────

static void test_table() {
    std::set<int> numbers;
    std::set<std::string> series;
    for (size_t i = 0; i < TABLE_SIZE; i++) {
        const Metric& m = TABLE[i];
        const std::string name = m.name;
        check(m.number >= 1 && m.number <= 127, name + ": its number takes one byte");
        check(numbers.insert(m.number).second, name + ": its number is no other value's");
        check(series.insert(name + "{" + m.labels + "}").second, name + ": is in the table once");
        check(name.rfind("rgnode_", 0) == 0, name + ": starts with rgnode_");
        check((m.type == Type::Counter) == ends_with(name, "_total"), name + ": a counter, and only a counter, ends in _total");
        check(m.scale > 0, name + ": has a scale");
        check(m.help[0] != '\0', name + ": says what it is");
    }
    check(numbers.insert(No::State).second, "the state bits have their own number");
    check(numbers.insert(No::FirmwareVersion).second, "the firmware version has its own number");
    check(numbers.insert(No::FirmwareRelease).second, "the firmware release has its own number");

    std::set<int> bits;
    for (size_t i = 0; i < STATE_BITS_SIZE; i++) {
        const StateBit& b = STATE_BITS[i];
        check(b.bit < 31 && bits.insert(b.bit).second, std::string(b.name) + ": its bit is no other's");
        check(series.insert(std::string(b.name) + "{}").second, std::string(b.name) + ": is in the tables once");
    }
}

// ── Packing ─────────────────────────────────────────────────────────────────

// Reads telemetry back: the time, the battery if there, and the values.
struct Unpacked {
    bool ok = false;
    uint64_t utc = 0;
    bool battery = false;
    uint64_t percent = 0;
    bool charging = false;
    bool temperature = false;
    int64_t celsius = 0;
    size_t values = 0;
    uint8_t numbers[Sample::CAPACITY];
    int64_t value[Sample::CAPACITY];
};

static bool whole(Reader& r, int64_t& out) {
    Head h;
    if (!read_head(r, h)) { return false; }
    if (h.kind == Kind::Uint) { out = (int64_t)h.number; return true; }
    if (h.kind == Kind::Negative) { out = h.negative; return true; }
    return false;
}

static Unpacked unpack(const uint8_t* data, size_t length) {
    Unpacked u;
    Reader r(data, length);
    Head h;
    if (!read_head(r, h) || h.kind != Kind::Map) { return u; }
    const uint64_t sensors = h.number;
    for (uint64_t s = 0; s < sensors; s++) {
        Head sensor;
        if (!read_head(r, sensor) || sensor.kind != Kind::Uint) { return u; }
        if (sensor.number == SENSOR_TIME) {
            if (!read_head(r, h) || h.kind != Kind::Uint) { return u; }
            u.utc = h.number;
        } else if (sensor.number == SENSOR_BATTERY) {
            if (!read_head(r, h) || h.kind != Kind::Array || h.number != 3) { return u; }
            if (!read_head(r, h) || h.kind != Kind::Uint) { return u; }
            u.percent = h.number;
            if (!read_head(r, h) || h.kind != Kind::Boolean) { return u; }
            u.charging = h.number == 1;
            Reader at = r;
            if (whole(r, u.celsius)) { u.temperature = true; }
            else {
                r = at;
                if (!read_head(r, h) || h.kind != Kind::Nil) { return u; }
            }
            u.battery = true;
        } else if (sensor.number == SENSOR_CUSTOM) {
            if (!read_head(r, h) || h.kind != Kind::Array || h.number != 1) { return u; }
            if (!read_head(r, h) || h.kind != Kind::Array || h.number != 2) { return u; }
            if (!read_head(r, h) || h.kind != Kind::Str || h.number != 6 || memcmp(r.at, "rgnode", 6) != 0) { return u; }
            r.at += 6;
            if (!read_head(r, h) || h.kind != Kind::Array || h.number != 2) { return u; }
            if (!read_head(r, h) || h.kind != Kind::Map || h.number > Sample::CAPACITY) { return u; }
            u.values = (size_t)h.number;
            for (size_t i = 0; i < u.values; i++) {
                int64_t number;
                if (!whole(r, number) || !whole(r, u.value[i])) { return u; }
                u.numbers[i] = (uint8_t)number;
            }
            if (!read_head(r, h) || h.kind != Kind::Nil) { return u; }
        } else {
            return u;
        }
    }
    u.ok = r.left() == 0;
    return u;
}

// The value that takes the most bytes, of those Telemetry.h and the
// responder can send under a number: what the variable it comes from holds,
// or what the firmware puts in it. Counters and the rest are 32 bits wide.
static int64_t largest(uint8_t number) {
    switch (number) {
        case No::State: return (1LL << STATE_BITS_SIZE) - 1;
        case No::BatteryMillivolts: return 0xFFFF;                  // a battery under 65 V
        case No::LoraChannelUtilization: case No::LoraAirtime: return 10000;   // a share, in ten-thousandths
        case No::LoraNoiseFloorDbm: case No::LoraLastRssiDbm: return -291;     // above -292, which is "not measured"
        case No::LoraLastSnrQuarterDb: return -128;                 // sent as int8_t
        case No::WifiRssiDbm: return -128;                          // WiFi.RSSI() is an int8_t
        case No::LoraTxPowerDbm: return -32;                        // the radios take -9 to 22 dBm
        case No::HeapFreeKib: case No::HeapMinFreeKib: return 0xFFFF;   // internal RAM is 512 KB
        case No::Paths: case No::Links: return 0xFFFF;              // the tables hold hundreds
        case No::BluetoothPeers: return 0x7F;                       // eight slots
        case No::ResetReason: return 0x7F;                          // the ESP32's reset reasons are under 32
        case No::LoraSpreadingFactor: return 12;
        case No::LoraCodingRate: return 8;
        case No::UpdateState: return 10;                            // FwBundle::State
        case No::GuardSleeps: case No::GuardLastSleepMv: return 0xFFFF;   // the guard's 16-bit record
        case No::GuardLastSleepReason: return 3;
        case No::FirmwareRelease: return 0xFFFFFF;
        case No::ReplyRouteHops: return 0xFF;                       // a uint8_t; Reticulum takes up to 128
        case No::ReplyRouteSide: return Side::Bluetooth;
        case No::ReplyRouteAgeMinutes: return 0xFFFF;               // held to 16 bits: 45 days
        case No::UpdateBlocksStored: case No::UpdateBlocks: return 512;   // FwUpdate::BLOCKS_MAX
        case No::UpdatePiecesStored: return 16;                     // FwBundle::PIECES_PER_BLOCK
        default: return 0xFFFFFFFFLL;
    }
}

// Every value in the table at the size it can at most be sent in.
static Sample largest_sample() {
    Sample sample;
    sample.set(No::State, largest(No::State));
    for (size_t i = 0; i < TABLE_SIZE; i++) { sample.set(TABLE[i].number, largest(TABLE[i].number)); }
    sample.set(No::FirmwareRelease, largest(No::FirmwareRelease));
    sample.set(No::ReplyRouteNextHop, largest(No::ReplyRouteNextHop));
    return sample;
}

static void test_pack() {
    Sample sample;
    sample.set(No::UptimeSeconds, 86400);
    sample.set(No::BatteryMillivolts, 3987);
    sample.set(No::LoraNoiseFloorDbm, -112);
    sample.set(No::LoraLastSnrQuarterDb, -37);
    sample.set(No::LoraRxBytes, 3000000000LL);
    const Battery battery = { true, 87, true };

    uint8_t packed[LxmfLite::TELEMETRY_MAX];
    size_t length = pack_telemetry(packed, sizeof(packed), 1764268800, battery, sample);
    Unpacked u = unpack(packed, length);
    check(length > 0 && u.ok, "telemetry is packed and reads back");
    check(u.utc == 1764268800, "with the time");
    check(u.battery && u.percent == 87 && u.charging, "with the battery");
    check(u.values == 5, "with all five values");
    for (size_t i = 0; i < u.values && i < sample.count(); i++) {
        check(u.numbers[i] == sample.number(i) && u.value[i] == sample.value(i), "value " + std::to_string(sample.number(i)) + " as it was set");
    }

    const Battery none = { false, 0, false };
    size_t shorter = pack_telemetry(packed, sizeof(packed), 1764268800, none, sample);
    u = unpack(packed, shorter);
    check(u.ok && !u.battery && u.values == 5 && shorter < length, "without a battery the battery is left out");

    // The chip's temperature, in the battery sensor's slot for one: whole
    // degrees, in the fewest bytes; nil when not known.
    u = unpack(packed, pack_telemetry(packed, sizeof(packed), 1764268800, battery, sample));
    check(u.battery && !u.temperature, "with no temperature the slot is nil");
    const int16_t temperatures[] = { 0, 31, 127, 128, -1, -32, -33, -40, 150 };
    for (int16_t celsius : temperatures) {
        Battery warm = battery;
        warm.temperature_known = true;
        warm.celsius = celsius;
        const size_t with_temperature = pack_telemetry(packed, sizeof(packed), 1764268800, warm, sample);
        u = unpack(packed, with_temperature);
        const size_t extra = (celsius >= -32 && celsius <= 127) ? 0 : (celsius >= -128 && celsius <= 255) ? 1 : 2;
        check(u.ok && u.battery && u.percent == 87 && u.charging && u.temperature && u.celsius == celsius && u.values == 5
              && with_temperature == length + extra,
              "the temperature " + std::to_string(celsius) + " is in the battery sensor, in " + std::to_string(1 + extra) + " bytes");
    }

    Sample empty;
    size_t fixed = pack_telemetry(packed, sizeof(packed), 1764268800, battery, empty);
    u = unpack(packed, fixed);
    check(u.ok && u.values == 0, "with no values it is still telemetry");
}

static void test_pack_with_little_room() {
    const Sample sample = largest_sample();
    const Battery battery = { true, 100, true };
    uint8_t whole_packed[400];
    const size_t whole_length = pack_telemetry(whole_packed, sizeof(whole_packed), 0xFFFFFFFFu, battery, sample);
    Unpacked all = unpack(whole_packed, whole_length);
    check(all.ok && all.values == sample.count(), "every value, at its largest, is packed (in more room than a reply has)");
    // Whether that fits one packet depends on which values a node sends:
    // test_reply_sizes().

    Sample none;
    uint8_t packed[400];
    const size_t fixed = pack_telemetry(packed, sizeof(packed), 0xFFFFFFFFu, battery, none);
    size_t last_values = 0;
    for (size_t room = 0; room <= whole_length; room++) {
        memset(packed, 0xEE, sizeof(packed));
        const size_t length = pack_telemetry(packed, room, 0xFFFFFFFFu, battery, sample);
        check(packed[room] == 0xEE, "nothing is written past " + std::to_string(room) + " bytes");
        if (room < fixed) {
            check(length == 0, "in " + std::to_string(room) + " bytes there is no telemetry");
            continue;
        }
        Unpacked u = unpack(packed, length);
        if (!(length > 0 && length <= room && u.ok)) {
            check(false, "in " + std::to_string(room) + " bytes the telemetry is whole");
            continue;
        }
        check(u.values >= last_values, "more room never holds fewer values");
        last_values = u.values;
        // What is left out is the last that was set.
        for (size_t i = 0; i < u.values; i++) {
            if (u.numbers[i] != sample.number(i) || u.value[i] != sample.value(i)) {
                check(false, "in " + std::to_string(room) + " bytes the values kept are the first ones set");
                break;
            }
        }
    }
    check(last_values == sample.count(), "with room for all, all are there");

    // More values than a sample holds are not taken.
    Sample full;
    for (int i = 0; i < Sample::CAPACITY + 10; i++) { full.set((uint8_t)(i + 1), i); }
    check(full.count() == Sample::CAPACITY, "a sample holds no more than its capacity");
}

// ── What a reply weighs ─────────────────────────────────────────────────────
// A reply is one packet. These are the values a node sends, in the order
// the responder's way_back() (TelemetryResponder.h) and then
// telemetry_collect() (Telemetry.h) set them, each at the most bytes it can
// take; keep them in step. Bluetooth adds no value of its own (its peers are
// always counted), so the fullest node is one with WiFi, a backbone and the
// local TCP server, receiving a firmware update, after a sleep of the
// battery guard.
struct Kind_of_node {
    const char* name;
    bool wifi;
    bool backbone;
    bool lan;
    bool receiving;   // a firmware update
    // Whether a reply at its very largest may leave out the end of the
    // list, the LoRa settings: they do not change while the node runs.
    bool settings_may_go;
};

static bool is_setting(uint8_t number) {
    return number == No::LoraFrequencyHz || number == No::LoraBandwidthHz || number == No::LoraSpreadingFactor
           || number == No::LoraCodingRate || number == No::LoraTxPowerDbm;
}

static Sample reply_values(const Kind_of_node& node, Battery& battery) {
    Sample s;
    auto set = [&s](uint8_t number) { s.set(number, largest(number)); };
    // The responder's (way_back()): the way back, and what became of the answers.
    set(No::ReplyRouteHops); set(No::ReplyRouteNextHop); set(No::ReplyRouteSide); set(No::ReplyRouteAgeMinutes);
    set(No::RepliesUnacknowledged); set(No::RouteDoubts);
    // Then telemetry_collect()'s. Power and health.
    set(No::UptimeSeconds); set(No::Boots); set(No::BatteryMillivolts); set(No::State);
    set(No::ResetReason); set(No::HeapFreeKib); set(No::HeapMinFreeKib);
    set(No::GuardSleeps); set(No::GuardLastSleepReason); set(No::GuardLastSleepMv);
    // LoRa.
    set(No::LoraAirtimeMs); set(No::LoraAirtime); set(No::LoraChannelUtilization);
    set(No::LoraNoiseFloorDbm); set(No::LoraLastRssiDbm); set(No::LoraLastSnrQuarterDb);
    set(No::LoraTxDropped); set(No::TransitHeld);
    // Traffic, by side.
    set(No::LoraRxPackets); set(No::LoraTxPackets); set(No::LoraRxBytes); set(No::LoraTxBytes);
    if (node.backbone) { set(No::WanRxPackets); set(No::WanTxPackets); set(No::WanRxBytes); set(No::WanTxBytes); }
    if (node.lan) { set(No::LanRxPackets); set(No::LanTxPackets); set(No::LanRxBytes); set(No::LanTxBytes); }
    // Transport and connections.
    set(No::FirewallBlocked); set(No::AnnouncesDropped); set(No::Paths); set(No::Links);
    set(No::BackboneConnects); set(No::WifiDisconnects);
    if (node.wifi) { set(No::WifiRssiDbm); }
    set(No::BluetoothPeers); set(No::TelemetryReplies); set(No::TelemetryRejected);
    // The firmware and its update.
    set(No::FirmwareRelease); set(No::FirmwareSequence); set(No::UpdateState);
    if (node.receiving) { set(No::UpdateBlocksStored); set(No::UpdateBlocks); set(No::UpdatePiecesStored); }
    // What the node is set to, last.
    set(No::LoraFrequencyHz); set(No::LoraBandwidthHz); set(No::LoraSpreadingFactor); set(No::LoraCodingRate);
    set(No::LoraTxPowerDbm);
    battery = { true, 100, true };
    battery.temperature_known = true;
    battery.celsius = -40;
    return s;
}

static void test_reply_sizes() {
    const Kind_of_node nodes[] = {
        { "WiFi, a backbone, the LAN server, Bluetooth, an update coming in", true, true, true, true, true },
        { "WiFi, a backbone, the LAN server, Bluetooth", true, true, true, false, true },
        { "WiFi and a backbone", true, true, false, false, false },
        { "LoRa and Bluetooth, an update coming in", false, false, false, true, false },
        { "LoRa and Bluetooth", false, false, false, false, false },
    };
    for (const Kind_of_node& node : nodes) {
        Battery battery;
        const Sample sample = reply_values(node, battery);
        // As build() writes it: into a reply's room, then the message around it.
        uint8_t whole[400];
        const size_t whole_length = pack_telemetry(whole, sizeof(whole), 0xFFFFFFFFu, battery, sample);
        uint8_t telemetry[LxmfLite::TELEMETRY_MAX];
        const size_t telemetry_length = pack_telemetry(telemetry, sizeof(telemetry), 0xFFFFFFFFu, battery, sample);
        uint8_t list[LxmfLite::PACKET_CONTENT_MAX - LxmfLite::ADDRESSING_LENGTH];
        const size_t list_length = LxmfLite::write_telemetry_message(list, sizeof(list), 1.0e10, telemetry, telemetry_length);
        const size_t content = LxmfLite::ADDRESSING_LENGTH + list_length;
        const Unpacked u = unpack(telemetry, telemetry_length);

        std::string left_out;
        bool only_settings = true;
        for (size_t i = u.values; i < sample.count(); i++) {
            left_out += (left_out.empty() ? "" : ", ") + std::to_string(sample.number((uint8_t)i));
            only_settings = only_settings && is_setting(sample.number((uint8_t)i));
        }
        std::printf("test_metrics: the largest reply of a node with %s: %u values, %u bytes of telemetry"
                    " (room for %u), %u bytes in the packet (of %u)%s%s\n",
                    node.name, (unsigned)sample.count(), (unsigned)whole_length, (unsigned)LxmfLite::TELEMETRY_MAX,
                    (unsigned)(content + (whole_length - telemetry_length)), (unsigned)LxmfLite::PACKET_CONTENT_MAX,
                    left_out.empty() ? "" : "; sent without ", left_out.c_str());
        check(telemetry_length > 0 && list_length > 0 && content <= LxmfLite::PACKET_CONTENT_MAX && u.ok,
              std::string(node.name) + ": the reply is written, and is one packet");
        check(u.values == sample.count() || (node.settings_may_go && only_settings),
              std::string(node.name) + ": every value is in the reply" + (node.settings_may_go ? " but LoRa settings" : "")
              + (left_out.empty() ? "" : " (left out: " + left_out + ")"));
    }
}

// ── For LXMF and Sideband to check, and for the other tables ────────────────

static int emit() {
    Sample sample;
    sample.set(No::Boots, 12);
    sample.set(No::UptimeSeconds, 86400);
    sample.set(No::BatteryMillivolts, 3987);
    sample.set(No::State, 0x23);
    sample.set(No::LoraAirtimeMs, 4000123);
    sample.set(No::LoraNoiseFloorDbm, -112);
    sample.set(No::LoraLastRssiDbm, -97);
    sample.set(No::LoraLastSnrQuarterDb, -37);
    sample.set(No::LoraRxBytes, 3000000000LL);
    sample.set(No::HeapFreeKib, 187);
    sample.set(No::FirmwareVersion, 0x0136);
    sample.set(No::GuardSleeps, 3);
    sample.set(No::GuardLastSleepReason, 2);
    sample.set(No::GuardLastSleepMv, 3392);
    sample.set(No::ReplyRouteHops, 2);
    sample.set(No::ReplyRouteNextHop, 0x9C0FA2D1);
    sample.set(No::ReplyRouteSide, Side::Lora);
    sample.set(No::ReplyRouteAgeMinutes, 47);
    sample.set(No::RepliesUnacknowledged, 3);
    sample.set(No::RouteDoubts, 1);
    Battery battery = { true, 87, true };
    battery.temperature_known = true;
    battery.celsius = 31;
    const uint32_t utc = 1764268837;
    const double timestamp = 1764268837.5;
    const char name[] = "Roof node";

    uint8_t telemetry[LxmfLite::TELEMETRY_MAX];
    const size_t telemetry_length = pack_telemetry(telemetry, sizeof(telemetry), utc, battery, sample);
    uint8_t reply[LxmfLite::PACKET_CONTENT_MAX];
    const size_t reply_length = LxmfLite::write_telemetry_message(reply, sizeof(reply), timestamp, telemetry, telemetry_length);
    uint8_t announce[64];
    const size_t announce_length = LxmfLite::write_announce_data(announce, sizeof(announce), name, sizeof(name) - 1);
    if (telemetry_length == 0 || reply_length == 0 || announce_length == 0) { return 1; }

    std::printf("timestamp %.3f\n", timestamp);
    std::printf("utc %lu\n", (unsigned long)utc);
    std::printf("percent %u\n", battery.percent);
    std::printf("charging %d\n", battery.charging ? 1 : 0);
    std::printf("temperature %d\n", battery.celsius);
    std::printf("values");
    for (uint8_t i = 0; i < sample.count(); i++) { std::printf(" %u=%lld", sample.number(i), (long long)sample.value(i)); }
    std::printf("\n");
    std::printf("telemetry %s\n", hex(telemetry, telemetry_length).c_str());
    std::printf("reply %s\n", hex(reply, reply_length).c_str());
    std::printf("announce %s\n", hex(announce, announce_length).c_str());
    std::printf("name %s\n", name);
    return 0;
}

// One line a value: number, type, scale, name with its labels, help.
static int table() {
    for (size_t i = 0; i < TABLE_SIZE; i++) {
        const Metric& m = TABLE[i];
        std::printf("%u\t%s\t%g\t%s%s%s%s\t%s\n", m.number, m.type == Type::Counter ? "counter" : "gauge", m.scale,
                    m.name, m.labels[0] ? "{" : "", m.labels, m.labels[0] ? "}" : "", m.help);
    }
    for (size_t i = 0; i < STATE_BITS_SIZE; i++) {
        std::printf("%u.%u\tgauge\t1\t%s\t%s\n", No::State, STATE_BITS[i].bit, STATE_BITS[i].name, STATE_BITS[i].help);
    }
    std::printf("%u\tinfo\t1\trgnode_info\tThe firmware version, in the version label.\n", No::FirmwareVersion);
    std::printf("%u\tinfo\t1\trgnode_info\tThe firmware version, in the version label.\n", No::FirmwareRelease);
    std::printf("%u\tinfo\t1\t%s\t%s\n", No::ReplyRouteNextHop, NEXT_HOP_NAME, NEXT_HOP_HELP);
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--emit") == 0) { return emit(); }
    if (argc > 1 && strcmp(argv[1], "--table") == 0) { return table(); }

    test_table();
    test_pack();
    test_pack_with_little_room();
    test_reply_sizes();

    if (failures == 0) {
        std::printf("test_metrics: all passed\n");
        return 0;
    }
    std::fprintf(stderr, "test_metrics: %d failure(s)\n", failures);
    return 1;
}
