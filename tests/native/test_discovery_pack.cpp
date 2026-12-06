// Host-side tests for DiscoveryPack.h, the interface discovery announce's
// MessagePack (RETICULUM_BEHAVIOUR.md §5).
// Run with tests/native/run.sh — no board needed.

#include "../../DiscoveryPack.h"

#include <cstdio>
#include <string>
#include <vector>

static int failures = 0;

static void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

struct Buffer {
    std::vector<uint8_t> bytes;
    void append(uint8_t b) { bytes.push_back(b); }
    void append(const uint8_t* p, size_t n) { bytes.insert(bytes.end(), p, p + n); }
    std::string hex() const {
        static const char digits[] = "0123456789abcdef";
        std::string s;
        for (uint8_t b : bytes) { s += digits[b >> 4]; s += digits[b & 15]; }
        return s;
    }
};

// What Reticulum 1.6.1's MessagePack (RNS.vendor.umsgpack.packb) makes of
// {0xFD: "RGNode", 0xFC: "2.0.2", 0xFB: 23.5, 0xFA: 15.80078125}: the four
// fields at the default costs, 23.5 and 15.8 (4045/256).
static const char* const REFERENCE =
    "84"
    "ccfd" "a6" "52474e6f6465"
    "ccfc" "a5" "322e302e32"
    "ccfb" "cb" "4037800000000000"
    "ccfa" "cb" "402f9a0000000000";

static void implementation_fields() {
    Buffer out;
    adv_mp_map_header(out, 4);
    adv_mp_implementation(out, "2.0.2", 6016, 4045);
    check(out.hex() == REFERENCE, "the implementation fields are packed as Reticulum packs them");
    if (out.hex() != REFERENCE) std::fprintf(stderr, "  got %s\n", out.hex().c_str());
}

static void field_numbers() {
    check(ADV_FIELD_TRANSPORT_IMPL == 0xFD && ADV_FIELD_TRANSPORT_VERS == 0xFC, "implementation name 0xFD, version 0xFC");
    check(ADV_FIELD_DST_COST == 0xFB && ADV_FIELD_PR_COST == 0xFA, "announce cost 0xFB, path request cost 0xFA");
    check(std::string(ADV_IMPLEMENTATION_NAME) == "RGNode", "the implementation is named RGNode");
}

static void keys_above_127_take_a_prefix() {
    Buffer low, high;
    adv_mp_key(low, 0x0C);
    adv_mp_key(high, 0xFE);
    check(low.hex() == "0c" && high.hex() == "ccfe", "keys up to 127 are one byte, larger ones uint8");
}

int main() {
    implementation_fields();
    field_numbers();
    keys_above_127_take_a_prefix();
    if (failures) {
        std::fprintf(stderr, "test_discovery_pack: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_discovery_pack: all passed\n");
    return 0;
}
