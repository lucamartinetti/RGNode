#include "../../FrequencyInput.h"

#include <cassert>
#include <cstring>

static void accepts(const char* text, uint32_t expected) {
    uint32_t hz = 0;
    assert(frequency::parse(text, strlen(text), hz) && hz == expected);
}

int main() {
    accepts("869.525 ", 869525000);
    accepts("\t869,4625\r\n", 869462500);
    accepts("869525000", 869525000);
    accepts("869.000525", 869000525);
    accepts("137.0", frequency::MIN_HZ);
    accepts("1020000000", frequency::MAX_HZ);
    const char* invalid[] = {"", " ", "869", "0", "136.999999", "1020.000001",
        "869.525 MHz", "869.525.000", "869,525.0", "869.5250001", "869e6",
        ".525", "869.", "+869.525", "-869.525", "869 525000",
        "999999999999999999999999999", "4294967297"};
    uint32_t hz = 123;
    for (const char* text : invalid) {
        assert(!frequency::parse(text, strlen(text), hz) && hz == 123);
    }
    const char embedded_null[] = "869.525\0x";
    assert(!frequency::parse(embedded_null, sizeof(embedded_null) - 1, hz) && hz == 123);
    char display[16];
    for (uint32_t value = frequency::MIN_HZ; value <= frequency::MAX_HZ; value += 7919) {
        frequency::format_mhz(value, display);
        accepts(display, value);
    }
    frequency::format_mhz(869000525, display);
    assert(strcmp(display, "869.000525") == 0);
    puts("frequency input: all passed");
}
