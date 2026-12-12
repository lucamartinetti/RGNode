#pragma once

#include <ctype.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

namespace frequency {
constexpr uint32_t MIN_HZ = 137000000;
constexpr uint32_t MAX_HZ = 1020000000;

// A decimal point or comma selects MHz. Digits alone are integer Hz.
inline bool parse(const char* text, size_t length, uint32_t& hz) {
    const char* end = text + length;
    while (text < end && isspace((unsigned char)*text)) ++text;
    while (text < end && isspace((unsigned char)end[-1])) --end;
    if (text == end || *text < '0' || *text > '9') return false;

    uint64_t value = 0;
    while (text < end && *text >= '0' && *text <= '9') {
        value = value * 10 + (*text++ - '0');
        if (value > MAX_HZ) return false;
    }
    if (text < end) {
        if (*text != '.' && *text != ',') return false;
        ++text;
        const size_t digits = end - text;
        if (digits == 0 || digits > 6) return false;
        while (text < end) {
            if (*text < '0' || *text > '9') return false;
            value = value * 10 + (*text++ - '0');
        }
        for (size_t i = digits; i < 6; ++i) value *= 10;
    }
    if (value < MIN_HZ || value > MAX_HZ) return false;
    hz = (uint32_t)value;
    return true;
}

inline void format_mhz(uint32_t hz, char (&text)[16]) {
    snprintf(text, sizeof(text), "%lu.%06lu", (unsigned long)(hz / 1000000),
             (unsigned long)(hz % 1000000));
}
}  // namespace frequency
