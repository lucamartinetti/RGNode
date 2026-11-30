// Host-side tests for LxmfLite.h, the LXMF message as RETICULUM_BEHAVIOUR.md
// §9 describes it. Run with tests/native/run.sh — no board needed.
//
// lxmf_vectors.h holds messages that LXMF itself packed, and content that is
// no message (lxmf_vectors.py make). What RTNode writes is checked the other
// way, by LXMF, from test_metrics.cpp.

#include "../../LxmfLite.h"
#include "lxmf_vectors.h"

#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace LxmfLite;

static int failures = 0;

static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

// ── An address as people write it ───────────────────────────────────────────

static void test_read_address() {
    const uint8_t expected[HASH_LENGTH] = { 0x4c, 0xa1, 0x67, 0x72, 0x23, 0x75, 0x7e, 0x10, 0x36, 0xd8, 0xf8, 0x7c, 0xf1, 0x8d, 0x9a, 0xd9 };
    const char* good[] = {
        "4ca1677223757e1036d8f87cf18d9ad9",
        "4CA1677223757E1036D8F87CF18D9AD9",
        "<4ca1677223757e1036d8f87cf18d9ad9>",
        " 4ca16772 23757e10 36d8f87c f18d9ad9 ",
        "4c:a1:67:72:23:75:7e:10:36:d8:f8:7c:f1:8d:9a:d9",
    };
    for (const char* text : good) {
        uint8_t address[HASH_LENGTH] = { 0 };
        check(read_address(text, address) && memcmp(address, expected, HASH_LENGTH) == 0, std::string("an address written as ") + text);
    }
    const char* bad[] = {
        "",
        "4ca1677223757e1036d8f87cf18d9ad",        // a digit short
        "4ca1677223757e1036d8f87cf18d9ad9a",      // a digit over
        "4ca1677223757e1036d8f87cf18d9adg",       // not hex
        "4ca1677223757e1036d8f87cf18d9ad9, 00",   // something after it
        "rnstransport.probe",
    };
    for (const char* text : bad) {
        uint8_t address[HASH_LENGTH];
        memset(address, 0xEE, sizeof(address));
        bool untouched = true;
        const bool read = read_address(text, address);
        for (uint8_t b : address) { untouched = untouched && b == 0xEE; }
        check(!read && untouched, std::string("not an address: \"") + text + "\"");
    }
    uint8_t address[HASH_LENGTH];
    check(!read_address(nullptr, address), "no text is not an address");
}

// ── MessagePack: what is written is read back, in the shortest form ─────────

static void test_unsigned() {
    struct { uint64_t value; size_t length; } cases[] = {
        { 0, 1 }, { 0x7F, 1 }, { 0x80, 2 }, { 0xFF, 2 }, { 0x100, 3 }, { 0xFFFF, 3 },
        { 0x10000, 5 }, { 0xFFFFFFFFULL, 5 }, { 0x100000000ULL, 9 }, { 0xFFFFFFFFFFFFFFFFULL, 9 },
    };
    for (auto& c : cases) {
        uint8_t buffer[16];
        Writer w(buffer, sizeof(buffer));
        w.unsigned_int(c.value);
        check(w.ok() && w.size() == c.length, "unsigned " + std::to_string(c.value) + " takes " + std::to_string(c.length) + " bytes");
        Reader r(buffer, w.size());
        Head h;
        check(read_head(r, h) && h.kind == Kind::Uint && h.number == c.value && r.left() == 0,
              "unsigned " + std::to_string(c.value) + " reads back");
    }
}

static void test_signed() {
    struct { int64_t value; size_t length; } cases[] = {
        { -1, 1 }, { -32, 1 }, { -33, 2 }, { -128, 2 }, { -129, 3 }, { -32768, 3 }, { -32769, 5 },
        { -2147483648LL, 5 }, { -2147483649LL, 9 }, { std::numeric_limits<int64_t>::min(), 9 },
    };
    for (auto& c : cases) {
        uint8_t buffer[16];
        Writer w(buffer, sizeof(buffer));
        w.signed_int(c.value);
        check(w.ok() && w.size() == c.length, "signed " + std::to_string(c.value) + " takes " + std::to_string(c.length) + " bytes");
        Reader r(buffer, w.size());
        Head h;
        check(read_head(r, h) && h.kind == Kind::Negative && h.negative == c.value && r.left() == 0,
              "signed " + std::to_string(c.value) + " reads back");
    }
    // A number that is not negative is written as an unsigned one.
    uint8_t buffer[16];
    Writer w(buffer, sizeof(buffer));
    w.signed_int(300);
    Reader r(buffer, w.size());
    Head h;
    check(w.size() == 3 && read_head(r, h) && h.kind == Kind::Uint && h.number == 300, "signed 300 is written unsigned");
    // And one that was sent in a signed form reads as what it is.
    const uint8_t signed_five[] = { 0xd1, 0x00, 0x05 };
    Reader r5(signed_five, sizeof(signed_five));
    check(read_head(r5, h) && h.kind == Kind::Uint && h.number == 5, "0xd1 0x0005 reads as 5");
}

static void test_other_values() {
    uint8_t buffer[700];
    {
        Writer w(buffer, sizeof(buffer));
        w.nil(); w.flag(true); w.flag(false); w.float64(1764268800.25);
        check(w.ok() && w.size() == 12, "nil, true, false and a float take 12 bytes");
        Reader r(buffer, w.size());
        Head h;
        check(read_head(r, h) && h.kind == Kind::Nil, "nil reads back");
        check(read_head(r, h) && h.kind == Kind::Boolean && h.number == 1, "true reads back");
        check(read_head(r, h) && h.kind == Kind::Boolean && h.number == 0, "false reads back");
        check(read_head(r, h) && h.kind == Kind::Float && h.real == 1764268800.25, "a float reads back");
        check(r.left() == 0 && !read_head(r, h), "nothing is read at the end");
    }
    {
        // A 32-bit float: 0.5.
        const uint8_t half[] = { 0xca, 0x3f, 0x00, 0x00, 0x00 };
        Reader r(half, sizeof(half));
        double value = 0;
        check(read_number(r, value) && value == 0.5, "a 32-bit float reads as a number");
    }
    const uint8_t data[300] = { 0 };
    struct { size_t length; size_t bin_head; size_t str_head; } sizes[] = {
        { 0, 2, 1 }, { 31, 2, 1 }, { 32, 2, 2 }, { 255, 2, 2 }, { 256, 3, 3 },
    };
    for (auto& s : sizes) {
        Writer wb(buffer, sizeof(buffer));
        wb.bin(data, s.length);
        check(wb.ok() && wb.size() == s.bin_head + s.length, "binary of " + std::to_string(s.length) + " bytes");
        Reader rb(buffer, wb.size());
        Head h;
        check(read_head(rb, h) && h.kind == Kind::Bin && h.number == s.length && rb.left() == s.length, "binary reads back");

        Writer ws(buffer, sizeof(buffer));
        ws.str((const char*)data, s.length);
        check(ws.ok() && ws.size() == s.str_head + s.length, "text of " + std::to_string(s.length) + " bytes");
        Reader rs(buffer, ws.size());
        check(read_head(rs, h) && h.kind == Kind::Str && h.number == s.length && rs.left() == s.length, "text reads back");
    }
    struct { uint32_t count; size_t length; } counts[] = { { 0, 1 }, { 15, 1 }, { 16, 3 }, { 0xFFFF, 3 }, { 0x10000, 5 } };
    for (auto& c : counts) {
        Writer wa(buffer, sizeof(buffer));
        wa.array(c.count);
        Reader ra(buffer, wa.size());
        Head h;
        check(wa.size() == c.length && read_head(ra, h) && h.kind == Kind::Array && h.number == c.count, "a list of " + std::to_string(c.count));
        Writer wm(buffer, sizeof(buffer));
        wm.map(c.count);
        Reader rm(buffer, wm.size());
        check(wm.size() == c.length && read_head(rm, h) && h.kind == Kind::Map && h.number == c.count, "a map of " + std::to_string(c.count));
    }
}

static void test_writer_stops_when_full() {
    uint8_t buffer[8];
    memset(buffer, 0xEE, sizeof(buffer));
    Writer w(buffer, 5);
    w.unsigned_int(0x1234);                 // 3 bytes
    const size_t before = w.mark();
    w.unsigned_int(0x12345678);             // 5 bytes: does not fit
    check(!w.ok(), "a value that does not fit is noticed");
    w.unsigned_int(1);
    check(!w.ok() && buffer[5] == 0xEE && buffer[6] == 0xEE, "and nothing is written past the buffer, then or after");
    w.rewind(before);
    check(w.ok() && w.size() == 3 && w.room() == 2, "going back to before it makes the writer good again");
    w.unsigned_int(0x80);                   // 2 bytes: fits exactly
    check(w.ok() && w.size() == 5 && w.room() == 0, "what fits exactly is written");

    Writer m(buffer, sizeof(buffer));
    const size_t at = m.map16();
    m.unsigned_int(1); m.unsigned_int(2);
    m.set_map16(at, 1);
    Reader r(buffer, m.size());
    Head h;
    check(m.size() == 5 && read_head(r, h) && h.kind == Kind::Map && h.number == 1, "a map's count can be filled in afterwards");
}

static void test_skip() {
    // [1, {"a": [true, nil, -3]}, 0xc7-extension, fixext, "text"], then 7.
    // What is inside the extensions and the text is no MessagePack (0xc1),
    // so that it is skipped only if it is skipped as a whole.
    const uint8_t nested[] = {
        0x95, 0x01, 0x81, 0xa1, 'a', 0x93, 0xc3, 0xc0, 0xfd, 0xc7, 0x02, 0x05, 0xc1, 0xc1, 0xd5, 0x05, 0xc1, 0xc1,
        0xa4, 0xc1, 0xc1, 0xc1, 0xc1, 0x07,
    };
    Reader r(nested, sizeof(nested));
    Head h;
    check(skip(r) && r.left() == 1 && read_head(r, h) && h.number == 7, "skipping a value takes all of it and no more");
    for (size_t cut = 0; cut < sizeof(nested) - 1; cut++) {
        Reader shorter(nested, cut);
        check(!skip(shorter), "a value cut short at " + std::to_string(cut) + " bytes is not skipped");
    }
    // Lists inside lists, deeper than any stack would like, cost nothing.
    std::vector<uint8_t> deep(20000, 0x91);
    deep.push_back(0xc0);
    Reader d(deep.data(), deep.size());
    check(skip(d) && d.left() == 0, "20000 lists inside each other are skipped");
}

// ── Messages LXMF packed ────────────────────────────────────────────────────

static void test_good_messages() {
    for (auto& c : LXMF_GOOD_CASES) {
        const std::string name = c.name;
        Message m;
        if (!read_message(c.content, c.content_length, m)) {
            check(false, name + ": is read");
            continue;
        }
        check(memcmp(m.source, LXMF_SOURCE, HASH_LENGTH) == 0, name + ": the sender");
        check(m.signature == c.content + HASH_LENGTH, name + ": the signature");
        check(m.timestamp == LXMF_TIMESTAMP, name + ": the time");

        std::vector<uint8_t> hashed(LXMF_DESTINATION, LXMF_DESTINATION + HASH_LENGTH);
        hashed.insert(hashed.end(), m.source, m.source + HASH_LENGTH);
        hashed.insert(hashed.end(), m.list_head, m.list_head + m.list_head_length);
        hashed.insert(hashed.end(), m.elements, m.elements + m.elements_length);
        check(hashed.size() == c.hashed_length && memcmp(hashed.data(), c.hashed, c.hashed_length) == 0,
              name + ": what the id is made over is what LXMF made it over");

        check(has_telemetry_request(m.fields, m.fields_length) == c.telemetry_request,
              name + (c.telemetry_request ? ": asks for telemetry" : ": does not ask for telemetry"));

        // Any part of it is not a message.
        for (size_t cut = 0; cut < c.content_length; cut++) {
            Message part;
            if (read_message(c.content, cut, part)) {
                check(false, name + ": the first " + std::to_string(cut) + " bytes are taken for a message");
                break;
            }
        }
    }
}

static void test_bad_messages() {
    for (auto& c : LXMF_BAD_CASES) {
        Message m;
        check(!read_message(c.content, c.content_length, m), std::string(c.name) + ": is not read");
    }
    Message m;
    check(!read_message(nullptr, 0, m), "nothing at all is not read");
}

// Every byte of every message changed, several ways: whatever comes back, the
// reader ends, and what it hands out lies inside the bytes it was given.
static void test_changed_messages() {
    const uint8_t changes[] = { 0x00, 0x7F, 0x80, 0x94, 0xc1, 0xc6, 0xc9, 0xdb, 0xdd, 0xdf, 0xFF };
    size_t read = 0;
    for (auto& c : LXMF_GOOD_CASES) {
        std::vector<uint8_t> content(c.content, c.content + c.content_length);
        for (size_t at = ADDRESSING_LENGTH; at < content.size(); at++) {
            const uint8_t was = content[at];
            for (uint8_t change : changes) {
                content[at] = change;
                Message m;
                if (read_message(content.data(), content.size(), m)) {
                    read++;
                    const uint8_t* begin = content.data();
                    const uint8_t* end = begin + content.size();
                    check(m.elements >= begin && m.elements + m.elements_length <= end
                          && m.fields >= m.elements && m.fields + m.fields_length <= end
                          && m.list_head_length >= 1 && m.list_head_length <= sizeof(m.list_head),
                          std::string(c.name) + ": a changed message is read within its bytes");
                    has_telemetry_request(m.fields, m.fields_length);
                }
            }
            content[at] = was;
        }
    }
    check(read > 0, "some changed messages are still messages");
}

// ── What RTNode writes ──────────────────────────────────────────────────────

static void test_telemetry_message() {
    uint8_t telemetry[TELEMETRY_MAX];
    for (size_t i = 0; i < sizeof(telemetry); i++) { telemetry[i] = (uint8_t)i; }

    // The largest telemetry fills a packet to the byte.
    uint8_t content[PACKET_CONTENT_MAX + 1];
    memset(content, 0, sizeof(content));
    size_t length = write_telemetry_message(content + ADDRESSING_LENGTH, PACKET_CONTENT_MAX - ADDRESSING_LENGTH, 1764268800.25, telemetry, TELEMETRY_MAX);
    check(length == TELEMETRY_MAX + REPLY_OVERHEAD && ADDRESSING_LENGTH + length == PACKET_CONTENT_MAX,
          "a reply with the largest telemetry is exactly what a packet holds");
    check(write_telemetry_message(content + ADDRESSING_LENGTH, PACKET_CONTENT_MAX - ADDRESSING_LENGTH - 1, 1764268800.25, telemetry, TELEMETRY_MAX) == 0,
          "and does not fit a byte less");

    Message m;
    check(read_message(content, ADDRESSING_LENGTH + length, m), "a reply is a message");
    check(m.timestamp == 1764268800.25, "with its time");
    check(m.list_head_length == 1 && m.list_head[0] == 0x94 && m.elements_length == length - 1, "its id is made over the list as it is");
    check(!has_telemetry_request(m.fields, m.fields_length), "and is not a request");

    Reader r(m.fields, m.fields_length);
    Head h;
    check(read_head(r, h) && h.kind == Kind::Map && h.number == 1, "its fields are one field");
    check(read_head(r, h) && h.kind == Kind::Uint && h.number == FIELD_TELEMETRY, "the telemetry field");
    check(read_head(r, h) && h.kind == Kind::Bin && h.number == TELEMETRY_MAX && memcmp(r.at, telemetry, TELEMETRY_MAX) == 0,
          "holding the telemetry");

    // A short one takes a byte less around it.
    length = write_telemetry_message(content + ADDRESSING_LENGTH, PACKET_CONTENT_MAX - ADDRESSING_LENGTH, 0, telemetry, 100);
    check(length == 100 + REPLY_OVERHEAD - 1, "telemetry of up to 255 bytes has a one-byte length");
}

static void test_announce_data() {
    uint8_t data[48];
    const char name[] = "Roof node";
    size_t length = write_announce_data(data, sizeof(data), name, sizeof(name) - 1);
    const uint8_t expected[] = { 0x92, 0xc4, 0x09, 'R', 'o', 'o', 'f', ' ', 'n', 'o', 'd', 'e', 0xc0 };
    check(length == sizeof(expected) && memcmp(data, expected, length) == 0, "an announce's app data is the name and no cost");
    check(write_announce_data(data, sizeof(expected) - 1, name, sizeof(name) - 1) == 0, "and is not written where it does not fit");
}

int main() {
    test_read_address();
    test_unsigned();
    test_signed();
    test_other_values();
    test_writer_stops_when_full();
    test_skip();
    test_good_messages();
    test_bad_messages();
    test_changed_messages();
    test_telemetry_message();
    test_announce_data();

    if (failures == 0) {
        std::printf("test_lxmf_lite: all passed\n");
        return 0;
    }
    std::fprintf(stderr, "test_lxmf_lite: %d failure(s)\n", failures);
    return 1;
}
