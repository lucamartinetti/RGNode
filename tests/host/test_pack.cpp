// Utilities/Pack.h, the MessagePack a link speaks, against the bytes
// Reticulum's umsgpack writes (RNS.vendor.umsgpack.packb), and on malformed
// input. It replaced the MsgPack library in Link.cpp.
#include "harness.h"
#include <Utilities/Pack.h>

#include <string>

using RNS::Bytes;
using RNS::Utilities::Pack::Reader;
using RNS::Utilities::Pack::Writer;
using host::hex;

static Bytes repeated(uint8_t value, size_t n) {
    Bytes b;
    for (size_t i = 0; i < n; i++) b << value;
    return b;
}

int main() {
    const Bytes rid = hex("000102030405060708090a0b0c0d0e0f");

    // What umsgpack.packb writes.
    { Writer w; w.float64(0.123456); CHECK(w.bytes() == hex("cb3fbf9acffa7eb6bf"), "an RTT: float64, as umsgpack"); }
    {
        Writer w; w.array(3); w.float64(1700000000.5); w.bin(repeated(0, 16)); w.bin_or_nil(Bytes());
        CHECK(w.bytes() == hex("93cb41d954fc40200000c41000000000000000000000000000000000c0"), "a request without data: [time, hash, None]");
    }
    {
        Writer w; w.array(3); w.float64(1.0); w.bin(repeated(0, 16)); w.bin_or_nil(Bytes("abc"));
        CHECK(w.bytes() == hex("93cb3ff0000000000000c41000000000000000000000000000000000c403616263"), "a request with data");
    }
    {
        Writer w; w.array(2); w.bin(rid); w.bin(repeated('x', 300));
        CHECK(w.bytes().size() == 322 && w.bytes().left(20) == hex("92c410000102030405060708090a0b0c0d0e0fc5"), "a response of 300 bytes (bin16)");
    }
    {
        Writer w; w.array(3); w.float64(2.5); w.bin(rid); w.bin(repeated('y', 70000));
        CHECK(w.bytes().left(20) == hex("93cb4004000000000000c4100001020304050607"), "a request of 70000 bytes (bin32)");
        Reader r(w.bytes());
        size_t n = 0; double t = 0; Bytes h, d;
        CHECK(r.array(n) && n == 3 && r.number(t) && t == 2.5 && r.bin(h) && h == rid && r.bin(d) && d.size() == 70000 && r.at_end(),
              "and it reads back");
    }

    // Numbers as other writers write them.
    struct { const char* encoded; double value; } numbers[] = {
        {"05", 5}, {"fd", -3}, {"cd012c", 300}, {"d1ff38", -200}, {"ce00011170", 70000},
        {"cf0000010000000000", 1099511627776.0}, {"ca3e800000", 0.25}, {"cb3fd0000000000000", 0.25},
    };
    for (auto& n : numbers) {
        Reader r(hex(n.encoded));
        double v = 0;
        CHECK(r.number(v) && v == n.value && r.at_end(), n.encoded);
    }

    // A response: [request id, data]; bytes as str also read.
    {
        Reader r(hex("92c410000102030405060708090a0b0c0d0e0fa3616263"));
        size_t n = 0; Bytes id, data;
        CHECK(r.array(n) && n == 2 && r.bin(id) && id == rid && r.bin(data) && data == Bytes("abc"), "a response with the data as str");
    }

    // Malformed: every truncation of a valid request fails, without reading past it.
    {
        Writer w; w.array(3); w.float64(1.0); w.bin(rid); w.bin(Bytes("payload"));
        const Bytes whole = w.bytes();
        int failed = 0;
        for (size_t cut = 0; cut < whole.size(); cut++) {
            Reader r(whole.left(cut));
            size_t n = 0; double t = 0; Bytes h, d;
            if (!(r.array(n) && r.number(t) && r.bin(h) && r.bin(d))) failed++;
        }
        CHECK(failed == (int)whole.size(), "every cut-off request fails to read");
        Reader lying(hex("c4ff0102"));   // bin8 of 255 bytes, 2 present
        Bytes d;
        CHECK(!lying.bin(d) && !lying.ok(), "a length past the end fails");
        Reader wrong(hex("c3"));          // true where a number is wanted
        double v;
        CHECK(!wrong.number(v), "a non-number is not a number");
        Reader after(hex(""));
        size_t n;
        CHECK(!after.array(n), "nothing is not an array");
    }

    return host::report("test_pack");
}
