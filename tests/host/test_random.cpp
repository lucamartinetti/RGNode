// Cryptography::randomnum() and random(): randomnum() built its 32 bits from
// the first random byte four times, so it had 256 values, and random() (the
// jitter before an announce is rebroadcast) 256 steps.
#include "harness.h"
#include <Cryptography/Random.h>
#include <set>

int main() {
    RNG.begin("test_random");
    std::set<uint32_t> values;
    int high_differs = 0;
    for (int i = 0; i < 4096; i++) {
        uint32_t v = RNS::Cryptography::randomnum();
        values.insert(v);
        if ((v >> 24) != (v & 0xFF)) high_differs++;
    }
    CHECK(values.size() > 4000, "4096 draws give (nearly) as many values");
    CHECK(high_differs > 4000, "its bytes are not all the same");

    std::set<float> fractions;
    for (int i = 0; i < 4096; i++) {
        float f = RNS::Cryptography::random();
        CHECK(f >= 0.0f && f <= 1.0f, "random() is within 0 and 1");
        fractions.insert(f);
    }
    CHECK(fractions.size() > 2000, "random() has more than 256 steps");
    return host::report("test_random");
}
