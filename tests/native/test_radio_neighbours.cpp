// The tables of radio neighbours and their bytes on the wire (RadioNeighbours.h).
#include "../../RadioNeighbours.h"

#include <cstdio>
#include <string>
#include <vector>

using namespace RadioNeighbours;

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) { ++failures; std::printf("FAIL: %s\n", what.c_str()); }
}

struct Id { uint8_t bytes[ID_LENGTH]; operator const uint8_t*() const { return bytes; } };
static Id id(uint8_t n) {
    Id out;
    for (size_t i = 0; i < ID_LENGTH; i++) { out.bytes[i] = (uint8_t)(n + i); }
    return out;
}

// The replies, read back from their description in RADIO_NEIGHBOURS.md.
struct Row {
    int who, hops, medium, relay;      // identities by their first byte; relay -1 in the direct table
    int device = -1;                   // the direct table: the device it runs on, -1 when none was named
    int rssi[4], snr[4];               // last, smoothed, lowest, highest; SNR in quarters
    unsigned samples, last, first;
};
struct Reply {
    size_t length;
    unsigned kind, kept, places, skipped, gave_way, kept_for, relays;
    std::vector<Row> rows;
};
static unsigned number(const uint8_t*& at, int bytes) {
    unsigned out = 0;
    while (bytes-- > 0) { out = (out << 8) | *at++; }
    return out;
}
static Reply reply(const Tables& tables, uint8_t kind, uint32_t now, uint8_t skip = 0) {
    uint8_t data[REPLY_MAX];
    Reply out = {};
    out.length = tables.write(kind, skip, data, now);
    check(out.length <= REPLY_MAX, "a reply fits its packet");
    const uint8_t* at = data;
    const uint8_t* const end = data + out.length;
    out.kind = number(at, 1);
    out.kept = number(at, 1);
    out.places = number(at, 1);
    out.skipped = number(at, 1);
    out.gave_way = number(at, 3);
    out.kept_for = number(at, 4);
    const bool relayed = out.kind == 0x12;
    std::vector<int> relays;
    if (relayed) {
        out.relays = number(at, 1);
        for (unsigned i = 0; i < out.relays; i++) { relays.push_back(at[0]); at += 16; }
    }
    while (at < end) {
        Row row = {};
        row.who = at[0];
        at += 16;
        row.relay = -1;
        if (relayed) {
            row.hops = number(at, 1);
            const unsigned which = number(at, 1);
            row.medium = which >> 4;
            check((which & 15) < relays.size(), "the relay is one of those named");
            row.relay = relays.at(which & 15);
        }
        const bool on_device = !relayed && (*at & 0x80);
        if (!relayed) { row.medium = number(at, 1) & 0x7F; }
        for (int& value : row.rssi) { value = -(int)number(at, 1); }
        for (int& value : row.snr)  { value = (int8_t)number(at, 1); }
        row.samples = number(at, 2);
        row.last = number(at, 3);
        row.first = number(at, 3);
        if (on_device) { row.device = at[0]; at += 16; }
        out.rows.push_back(row);
    }
    check(at == end, "and ends where its last entry does");
    return out;
}
static Reply direct(const Tables& t, uint32_t now, uint8_t skip = 0)  { return reply(t, DIRECT_REQUEST, now, skip); }
static Reply relayed(const Tables& t, uint32_t now, uint8_t skip = 0) { return reply(t, RELAYED_REQUEST, now, skip); }
static bool are(const int (&values)[4], int last, int smoothed, int lowest, int highest) {
    return values[0] == last && values[1] == smoothed && values[2] == lowest && values[3] == highest;
}

static void test_direct() {
    Tables tables(100);
    Reply r = direct(tables, 160);
    check(r.kind == 0x11 && r.length == 11 && r.kept == 0 && r.places == 16 && r.kept_for == 60, "an empty table, kept for a minute");
    r = relayed(tables, 160);
    check(r.kind == 0x12 && r.length == 12 && r.kept == 0 && r.places == 32 && r.kept_for == 60, "and the other");

    tables.heard_directly(id(1), LORA, -100, 2, 1000);
    r = direct(tables, 1000);
    check(r.rows.size() == 1 && r.rows[0].who == 1 && r.rows[0].medium == 1 && r.rows[0].samples == 1, "one neighbour over LoRa");
    check(are(r.rows[0].rssi, -100, -100, -100, -100) && are(r.rows[0].snr, 8, 8, 8, 8), "its first sample is every value");

    tables.heard_directly(id(1), LORA, -108, -2, 1600);
    r = direct(tables, 2201);
    check(r.kept == 1 && are(r.rows[0].rssi, -108, -101, -108, -100), "RSSI: last, an eighth of the way, lowest, highest");
    check(are(r.rows[0].snr, -8, 6, -8, 8), "SNR the same");
    check(r.rows[0].samples == 2 && r.rows[0].last == 601 && r.rows[0].first == 1201, "heard 601 and 1201 seconds ago");
    check(relayed(tables, 2201).kept == 0, "and nothing of it in the other table");
}

static void test_bluetooth() {
    Tables tables(0);
    tables.heard_directly(id(1), BLE, -60, NAN, 10);
    tables.heard_directly(id(1), LORA, -110, -5, 20);
    tables.heard_directly(id(1), BLE, -64, NAN, 30);
    const Reply r = direct(tables, 30);
    check(r.kept == 2 && r.rows.size() == 2 && r.rows[0].medium == 2 && r.rows[1].medium == 1, "a node on two media is two entries");
    check(are(r.rows[0].rssi, -64, -61, -64, -60) && r.rows[0].samples == 2, "the Bluetooth one with Bluetooth's figures");
    check(are(r.rows[1].rssi, -110, -110, -110, -110) && are(r.rows[1].snr, -20, -20, -20, -20) && r.rows[1].samples == 1, "the LoRa one with LoRa's");
    check(are(r.rows[0].snr, -128, -128, -128, -128), "Bluetooth's SNR is none, not 0");

    // A connection whose RSSI could not be read: heard all the same.
    tables.heard_directly(id(2), BLE, NAN, NAN, 40);
    check(are(direct(tables, 40).rows[0].rssi, -255, -255, -255, -255), "no RSSI is none");
    tables.heard_directly(id(2), BLE, -70, NAN, 50);
    tables.heard_directly(id(2), BLE, NAN, NAN, 60);
    const Row row = direct(tables, 60).rows[0];
    check(are(row.rssi, -70, -70, -70, -70) && row.samples == 3 && row.last == 0, "a figure that comes later is the first, and stays when the next has none");
}

static void test_device() {
    // A program on another device: the device's own frame, which names it.
    Tables tables(0);
    tables.heard_directly(id(1), LORA, -90, 5, 10, id(100));
    tables.heard_directly(id(2), LORA, -80, 6, 20);
    Reply r = direct(tables, 20);
    check(r.length == 11 + 33 + 33 + 16 && r.rows.size() == 2 && r.rows[1].who == 1 && r.rows[1].device == 100 && r.rows[1].medium == 1, "a direct entry says which device it is on");
    check(r.rows[0].who == 2 && r.rows[0].device == -1, "and one whose announce named none says so");
    tables.heard_through(id(1), id(101), 3, LORA, -80, 9, 10 + DIRECT_COUNTS_S - 1);
    check(relayed(tables, 10 + DIRECT_COUNTS_S).kept == 0, "it was heard directly: a relay's copies are not entered for six hours");

    // The newest announce says the device; the entry stays one.
    tables.heard_directly(id(1), LORA, -90, 5, 40, id(120));
    tables.heard_directly(id(1), LORA, -90, 5, 30, id(110));
    check(direct(tables, 40).kept == 2 && direct(tables, 40).rows[0].device == 120, "moved to another device: the newest announce's, in the same entry");
    tables.heard_directly(id(1), LORA, -90, 5, 50);
    check(direct(tables, 50).rows[0].device == -1, "or to none");

    // How many fit a reply: eight with no device, seven with up to two, six
    // with up to four, five with one each. All are reached, once each.
    const unsigned fit[] = {8, 7, 7, 6, 6, 5, 5, 5, 5};
    for (uint8_t devices = 0; devices <= 8; devices++) {
        Tables full(0);
        for (uint8_t i = 0; i < 16; i++) { full.heard_directly(id(i), LORA, -90, 5, 100 - i, i < devices ? (const uint8_t*)id(200) : nullptr); }
        check(direct(full, 100).rows.size() == fit[devices], std::to_string(devices) + " with a device leave room for " + std::to_string(fit[devices]));
    }
    Tables full(0);
    for (uint8_t i = 0; i < 16; i++) { full.heard_directly(id(i), LORA, -90, 5, 100 - i, id((uint8_t)(200 + i))); }
    unsigned seen = 0, replies = 0;
    for (; seen < 16 && replies < 16; replies++) {
        for (const Row& row : direct(full, 100, (uint8_t)seen).rows) { check(row.who == (int)seen && row.device == 200 + (int)seen, "in order, each on its own"); seen++; }
    }
    check(seen == 16 && replies == 4, "a full table with a device each takes four replies");
}

static void test_smoothing_and_limits() {
    // It arrives, from above and from below, and stays there.
    for (int target : { -120, -40 }) {
        Tables tables(0);
        tables.heard_directly(id(1), LORA, -80, -7.5, 0);
        for (int i = 0; i < 100; i++) { tables.heard_directly(id(1), LORA, target, target / 16.0f, 1); }
        const Row r = direct(tables, 1).rows[0];
        check(r.rssi[1] == target && r.snr[1] == target / 4, "smoothing reaches a steady signal: " + std::to_string(target));
    }
    Tables tables(0);
    tables.heard_directly(id(1), LORA, 5, 75, 0);
    tables.heard_directly(id(1), LORA, -400, -75, 0);
    const Row r = direct(tables, 0).rows[0];
    check(r.rssi[3] == 0 && r.rssi[2] == -254 && r.snr[3] == 127 && r.snr[2] == -127, "a signal past what a byte holds stops short of `none`");
    for (int i = 0; i < 70000; i++) { tables.heard_directly(id(2), LORA, -139, -20, 1); }
    const Row many = direct(tables, 1).rows[0];
    check(many.who == 2 && many.samples == 65535 && many.rssi[0] == -139, "the samples stop at 65535; -139 dBm has room");
}

static void test_relayed() {
    Tables tables(0);
    tables.heard_through(id(1), id(100), 2, LORA, -90, 5, 10);
    Reply r = relayed(tables, 20);
    check(r.kept == 1 && r.relays == 1 && r.rows[0].who == 1 && r.rows[0].relay == 100 && r.rows[0].hops == 2, "a node, its relay, two hops");
    check(are(r.rows[0].rssi, -90, -90, -90, -90) && are(r.rows[0].snr, 20, 20, 20, 20), "with the signal of the frame it came in");
    check(direct(tables, 20).kept == 0, "neither it nor the relay is in the direct table");

    // The hops change: the entry's do. An older copy, let in late, does not.
    tables.heard_through(id(1), id(100), 4, LORA, -98, 1, 30);
    tables.heard_through(id(1), id(100), 3, LORA, -98, 1, 25);
    r = relayed(tables, 40);
    check(r.kept == 1 && r.rows[0].hops == 4 && r.rows[0].samples == 3 && r.rows[0].last == 10 && r.rows[0].first == 30, "other hops, the same entry");
    // The relay changes: another entry, and the old one keeps its time.
    tables.heard_through(id(1), id(101), 3, LORA, -70, 9, 50);
    r = relayed(tables, 60);
    check(r.kept == 2 && r.rows[0].relay == 101 && r.rows[0].last == 10 && r.rows[1].relay == 100 && r.rows[1].last == 30, "another relay, another entry");
    check(are(r.rows[0].rssi, -70, -70, -70, -70), "with its own signal");
    tables.heard_through(id(1), id(101), 3, BLE, -50, NAN, 60);
    r = relayed(tables, 60);
    check(r.kept == 3 && r.relays == 2 && r.rows[0].medium == 2 && r.rows[0].snr[0] == -128, "and another medium another");
}

static void test_in_both() {
    Tables tables(0);
    tables.heard_directly(id(1), LORA, -90, 5, 1000);
    tables.heard_through(id(1), id(100), 2, LORA, -80, 9, 1002);
    check(relayed(tables, 1002).kept == 0, "a neighbour's announce that a relay repeats is not entered");
    const uint32_t later = 1000 + DIRECT_COUNTS_S;
    tables.heard_through(id(1), id(100), 2, LORA, -80, 9, later - 1);
    check(relayed(tables, later).kept == 0, "until it was not heard directly for six hours");
    tables.heard_through(id(1), id(100), 2, LORA, -80, 9, later);
    check(relayed(tables, later).kept == 1 && direct(tables, later).kept == 1, "then it is in both, each with its times");
    check(direct(tables, later).rows[0].last == DIRECT_COUNTS_S && direct(tables, later).rows[0].samples == 1, "and the direct one is as it was");
}

static void test_places() {
    Tables tables(0);
    for (uint8_t i = 0; i < 16; i++) { tables.heard_directly(id(i), i % 2 ? LORA : BLE, -50, i % 2 ? 10 : NAN, 100 + i); }
    tables.heard_directly(id(0), BLE, -50, NAN, 200);   // the oldest, heard again
    tables.heard_directly(id(50), LORA, -139, -20, 201);
    Reply r = direct(tables, 201);
    check(r.kept == 16 && r.gave_way == 1 && r.rows.size() == 8 && r.length == 11 + 8 * 33, "full, eight to a reply");
    check(r.rows[0].who == 50 && r.rows[1].who == 0 && r.rows[2].who == 15 && r.rows[7].who == 10, "heard last first");
    r = direct(tables, 201, 8);
    check(r.skipped == 8 && r.rows.size() == 8 && r.rows[0].who == 9 && r.rows[7].who == 2, "the rest in a second one; the one heard longest ago gave way, whatever the signals");
    check(direct(tables, 201, 16).rows.empty() && direct(tables, 201, 255).rows.empty(), "past the end nothing");
    tables.heard_directly(id(60), LORA, -50, 10, 50);
    check(direct(tables, 201).gave_way == 1, "one let in late does not push out what was heard after it");

    // One relay: seven to a reply. All are reached, once each.
    Tables one(0);
    for (uint8_t i = 0; i < 40; i++) { one.heard_through(id(i), id(100), 2, LORA, -90, 0, 100 + i); }
    unsigned seen = 0, replies = 0;
    for (unsigned skip = 0; skip < 32; replies++) {
        r = relayed(one, 200, (uint8_t)skip);
        check(r.kept == 32 && r.gave_way == 8 && !r.rows.empty(), "32 places, eight gave way");
        for (const Row& row : r.rows) { check(row.who == 39 - (int)seen, "in order"); seen++; }
        skip += r.rows.size();
    }
    check(seen == 32 && replies == 5, "32 entries in five replies");
    // A relay each: five.
    Tables many(0);
    for (uint8_t i = 0; i < 32; i++) { many.heard_through(id(i), id((uint8_t)(100 + i)), 2, LORA, -90, 0, 100 + i); }
    r = relayed(many, 200);
    check(r.rows.size() == 5 && r.relays == 5, "with a relay each, five to a reply");
}

static void test_clock() {
    // Across the 32-bit wrap of the seconds.
    const uint32_t start = 0xFFFFFF00u;
    Tables tables(start);
    tables.heard_directly(id(1), LORA, -90, 5, start + 6);
    tables.heard_directly(id(2), LORA, -90, 5, start + 0x200);
    tables.heard_directly(id(1), LORA, -90, 5, start + 0x210);
    tables.heard_through(id(3), id(100), 2, LORA, -90, 5, start + 0x80);
    tables.heard_through(id(4), id(100), 2, LORA, -90, 5, start + 0x180);
    Reply r = direct(tables, start + 0x220);
    check(r.kept_for == 0x220 && r.rows[0].who == 1 && r.rows[0].last == 0x10 && r.rows[0].first == 0x21A && r.rows[1].last == 0x20, "ages and order hold across the wrap");
    r = relayed(tables, start + 0x220);
    check(r.rows[0].who == 4 && r.rows[0].last == 0xA0 && r.rows[1].last == 0x1A0, "in both tables");
    // Longer than three bytes say.
    r = direct(tables, start + 0x210 + 0x01000005u);
    check(r.rows[0].last == 0xFFFFFF && r.rows[0].first == 0xFFFFFF, "an age stops at its largest");
    // An announce held back and let in after a newer one.
    Tables late(0);
    late.heard_directly(id(1), LORA, -90, 5, 100);
    late.heard_directly(id(1), LORA, -100, 1, 70);
    const Row row = direct(late, 100).rows[0];
    check(row.last == 0 && row.first == 30 && row.samples == 2 && row.rssi[0] == -90 && row.rssi[2] == -100, "one let in late counts, and is not the last");
}

static void test_request() {
    auto read = [](const char* type, std::vector<uint8_t> data, uint8_t& kind, uint8_t& skip) {
        uint8_t list[64];
        const size_t length = LxmfLite::write_custom_message(list, sizeof(list), 1, type, strlen(type), data.data(), data.size());
        // The fields map is what follows the list header, the time, title and content.
        return read_request(list + 14, length - 14, kind, skip);
    };
    uint8_t kind = 0, skip = 0;
    check(read("rgnb", {1}, kind, skip) && kind == DIRECT_REQUEST && skip == 0, "the direct table");
    check(read("rgnb", {2, 7}, kind, skip) && kind == RELAYED_REQUEST && skip == 7, "the relayed one, without the first seven");
    check(!read("rgnb", {3}, kind, skip) && !read("rgnb", {0x11}, kind, skip) && !read("rgfw", {1}, kind, skip), "nothing else");
}

int main() {
    test_direct();
    test_bluetooth();
    test_device();
    test_smoothing_and_limits();
    test_relayed();
    test_in_both();
    test_places();
    test_clock();
    test_request();
    if (failures == 0) { std::printf("test_radio_neighbours: all passed, %u bytes for both tables\n", (unsigned)sizeof(Tables)); }
    return failures == 0 ? 0 : 1;
}
