// LoraAirtime.h: a frame's time on air, as Semtech's formula gives it (the
// figures Semtech's and The Things Network's calculators print), and how
// much RNode's old estimate fell short.
#include "../../LoraAirtime.h"
#include <cmath>
#include <cstdio>
#include <initializer_list>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}
static bool near(float a, float b, float tolerance = 0.05f) { return std::fabs(a - b) <= tolerance; }

// RNode's add_airtime() before (SX127x branch, and SX126x at SF7 and up).
static float old_ms(const lora_airtime::Radio& r, uint16_t bytes) {
    float symbols = (8.0f * bytes + 16 - 4 * r.sf + 8 + 20);
    symbols /= 4 * (r.sf - 2 * (r.low_datarate ? 1 : 0));
    symbols *= r.cr;
    symbols += r.preamble_symbols + 0.25f + 8;
    return symbols * r.symbol_time_ms;
}

int main() {
    using lora_airtime::Radio;
    const float bw = 125000.0f;
    auto tsym = [&](int sf) { return (float)(1 << sf) / bw * 1000.0f; };

    // SF7/125 kHz, CR 4/5, preamble 8, 10 bytes: 41.2 ms.
    Radio sf7 = {7, 5, 8, false, tsym(7), false};
    check(near(lora_airtime::ms(sf7, 10), 41.216f), "SF7, 10 bytes: 41.2 ms");
    check(near(lora_airtime::symbols(sf7, 10), 40.25f), "SF7, 10 bytes: 40.25 symbols");

    // SF9/125 kHz, 20 bytes: 185.3 ms.
    Radio sf9 = {9, 5, 8, false, tsym(9), false};
    check(near(lora_airtime::ms(sf9, 20), 185.344f), "SF9, 20 bytes: 185.3 ms");

    // SF12/125 kHz, low data rate optimisation, 51 bytes: 2465.8 ms.
    Radio sf12 = {12, 5, 8, true, tsym(12), false};
    check(near(lora_airtime::ms(sf12, 51), 2465.792f, 0.5f), "SF12 with LDRO, 51 bytes: 2465.8 ms");

    // The SX126x is the same from SF7 up.
    Radio sf12_126x = sf12; sf12_126x.sx126x = true;
    check(near(lora_airtime::ms(sf12_126x, 51), lora_airtime::ms(sf12, 51)), "SX126x at SF12: as SX127x");

    // SF5 on the SX126x: 6.25 preamble symbols, no 8-symbol term above the
    // header's 20 bits: 8 + ceil((80 + 16 - 20 + 20) / 20) * 5 = 33, + 14.25.
    Radio sf5 = {5, 5, 8, false, tsym(5), true};
    check(near(lora_airtime::symbols(sf5, 10), 47.25f), "SX126x SF5, 10 bytes: 47.25 symbols");

    // More bytes never take less time.
    bool monotonic = true;
    for (uint16_t n = 1; n < 255; n++) monotonic &= lora_airtime::ms(sf9, n) >= lora_airtime::ms(sf9, n - 1);
    check(monotonic, "airtime never falls as a frame grows");

    // RNode's old estimate was short: the 4 sync and start-of-frame symbols,
    // and the rounding up of the payload's symbol blocks.
    const Radio typical = {10, 5, 18, false, tsym(10), true};   // RTNode-like preamble
    for (uint16_t n : {20, 100, 255}) {
        const float now = lora_airtime::ms(typical, n), before = old_ms(typical, n);
        check(now > before, "the old estimate was short");
        check(now - before >= 4 * typical.symbol_time_ms - 0.01f, "by at least the 4 symbols");
        check(now - before < (4 + typical.cr) * typical.symbol_time_ms, "and by less than one more block");
    }
    std::printf("SF10, 255 bytes: %.1f ms on air (the old estimate: %.1f ms)\n",
                lora_airtime::ms(typical, 255), old_ms(typical, 255));

    std::printf("test_lora_airtime: %s\n", failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
