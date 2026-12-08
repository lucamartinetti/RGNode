// Bytes::mid() and the hex parsers, with lengths at their edges (upstream
// microReticulum b2dc394). mid(begin, len) cut len to what is there only when
// begin + len did not wrap: a len near SIZE_MAX came back as is, and the copy
// read far past the buffer. assignHex() and appendHex() read a last, odd hex
// digit together with the byte after the buffer.
#include "harness.h"

#include <cstdint>
#include <memory>

using RNS::Bytes;

int main() {
    const Bytes b = host::hex("00112233445566778899");

    CHECK(b.mid(3, 4) == host::hex("33445566"), "a slice inside");
    CHECK(b.mid(8, 4) == host::hex("8899"), "a slice past the end is cut to the end");
    CHECK(b.mid(4, SIZE_MAX) == host::hex("445566778899"), "a length near SIZE_MAX is cut to the end");
    CHECK(b.mid(9, SIZE_MAX - 8) == host::hex("99"), "and one that wraps begin + len to a small number");
    CHECK(!b.mid(10, 1), "nothing from the end on");

    // An odd number of hex digits, in a buffer that ends right after them
    // (AddressSanitizer stops the test on a read past it).
    std::unique_ptr<uint8_t[]> odd(new uint8_t[5]);
    memcpy(odd.get(), "a1b2c", 5);
    Bytes assigned;
    assigned.assignHex(odd.get(), 5);
    CHECK(assigned == host::hex("a1b2"), "assignHex leaves out the last odd digit");
    Bytes appended = host::hex("ff");
    appended.appendHex(odd.get(), 5);
    CHECK(appended == host::hex("ffa1b2"), "appendHex too");

    std::unique_ptr<uint8_t[]> one(new uint8_t[1]);
    one[0] = 'a';
    Bytes single = host::hex("ff");
    single.assignHex(one.get(), 1);
    CHECK(!single, "a single digit is nothing");
    single = host::hex("ff");
    single.appendHex(one.get(), 1);
    CHECK(single == host::hex("ff"), "and appends nothing");

    return host::report("test_bytes");
}
