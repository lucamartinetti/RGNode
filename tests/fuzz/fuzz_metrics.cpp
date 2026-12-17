// Fuzzes Metrics.h's packing of a reply: any values, any battery, any room,
// and a requester's Schedule over several replies. Each reply must fit the
// room it was given, be one whole msgpack object, and carry Group::Every
// whole before any other group, each group whole or not at all.
#include "../../Metrics.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>

static uint8_t take(const uint8_t*& data, size_t& size) {
    if (size == 0) { return 0; }
    size--;
    return *data++;
}

static int64_t take_value(const uint8_t*& data, size_t& size) {
    // A length, then that many bytes: small values as often as large ones.
    const uint8_t length = take(data, size) % 9;
    uint64_t v = 0;
    for (uint8_t i = 0; i < length; i++) { v = (v << 8) | take(data, size); }
    return (int64_t)v;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    Metrics::Battery battery = {};
    const uint8_t flags = take(data, size);
    battery.known = flags & 1;
    battery.charging = flags & 2;
    battery.temperature_known = flags & 4;
    battery.percent = take(data, size);
    battery.celsius = (int16_t)(take(data, size) - 128);
    const size_t capacity = 16 + take(data, size) % (LxmfLite::TELEMETRY_MAX - 15);
    const uint8_t replies = 1 + take(data, size) % 8;

    Metrics::Sample sample;
    const uint8_t count = take(data, size) % (Metrics::Sample::CAPACITY + 4);
    for (uint8_t i = 0; i < count; i++) {
        const uint8_t number = take(data, size);
        sample.set(number, take_value(data, size));
    }

    Metrics::Schedule schedule;
    uint8_t out[LxmfLite::TELEMETRY_MAX];
    for (uint8_t reply = 0; reply < replies; reply++) {
        const bool last_lost = take(data, size) & 1;
        const Metrics::Groups groups = schedule.plan(sample, last_lost);
        Metrics::Packed packed;
        const size_t length = Metrics::pack_telemetry(out, capacity, 1700000000u + reply, battery, sample, groups, &packed);
        if (length > capacity) { abort(); }
        if (length > 0) {
            LxmfLite::Reader r(out, length);
            if (!LxmfLite::skip(r) || r.left() != 0) { abort(); }
        }
        if (packed.values > sample.count()) { abort(); }
        // The values a reply holds are those of the groups it says it holds.
        if (packed.groups) {
            if (!(packed.groups & 1u)) { abort(); }
            uint16_t of_groups = 0;
            for (uint8_t i = 0; i < sample.count(); i++) {
                if (packed.groups & (1u << Metrics::group_of(sample.number(i)))) { of_groups++; }
            }
            if (of_groups != packed.values) { abort(); }
        }
        schedule.sent(packed.groups, Metrics::Schedule::digest(sample, Metrics::Group::Settings));
    }

    // The ungrouped packing too, all values in the order set.
    const size_t length = Metrics::pack_telemetry(out, capacity, 1700000000u, battery, sample);
    if (length > capacity) { abort(); }
    if (length > 0) {
        LxmfLite::Reader r(out, length);
        if (!LxmfLite::skip(r) || r.left() != 0) { abort(); }
    }
    return 0;
}
