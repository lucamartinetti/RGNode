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
            if (!read_head(r, h) || h.kind != Kind::Nil) { return u; }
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

// The largest a value can be, where what Telemetry.h sends bounds it: free
// heap in KiB (internal RAM is 512 KB), 8-bit variables, the battery guard's
// 8- and 16-bit record. 0 for the rest: they are taken as 32 bits wide.
static int64_t bounded(uint8_t number) {
    switch (number) {
        case No::HeapFreeKib: case No::HeapMinFreeKib: return 0xFFFF;
        case No::BluetoothPeers: case No::ResetReason: return 0xFF;
        case No::GuardSleeps: case No::GuardLastSleepMv: return 0xFFFF;
        case No::GuardLastSleepReason: return 0xFF;
        case No::LoraSpreadingFactor: case No::LoraCodingRate: return 0xFF;   // sent as uint8_t
        case No::LoraLastSnrQuarterDb: return -128;                           // sent as int8_t
        default: return 0;
    }
}

// Every value in the table at the size it can at most be sent in.
static Sample largest_sample() {
    Sample sample;
    sample.set(No::State, 0x7FFFFFFF);
    for (size_t i = 0; i < TABLE_SIZE; i++) {
        const std::string name = TABLE[i].name;
        // Counters and sizes are 32 bits wide on the node; signal levels are negative.
        int64_t largest = bounded(TABLE[i].number);
        if (!largest) largest = ends_with(name, "_dbm") || ends_with(name, "_db") ? -32768 : 0xFFFFFFFFLL;
        sample.set(TABLE[i].number, largest);
    }
    sample.set(No::FirmwareRelease, 0xFFFFFF);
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
    check(all.ok && all.values == sample.count(), "every value, at its largest, is packed");
    check(whole_length <= LxmfLite::TELEMETRY_MAX,
          "and that fits one packet (" + std::to_string(whole_length) + " of " + std::to_string(LxmfLite::TELEMETRY_MAX) + " bytes)");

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
    const Battery battery = { true, 87, true };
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
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "--emit") == 0) { return emit(); }
    if (argc > 1 && strcmp(argv[1], "--table") == 0) { return table(); }

    test_table();
    test_pack();
    test_pack_with_little_room();

    if (failures == 0) {
        std::printf("test_metrics: all passed\n");
        return 0;
    }
    std::fprintf(stderr, "test_metrics: %d failure(s)\n", failures);
    return 1;
}
