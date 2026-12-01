// LoraAirtime.h: how long a LoRa frame is on air, from Semtech's formula
// (AN1200.13, "LoRa Modem Designer's Guide"; the SX1276 and SX1261/2 data
// sheets):
//
//   preamble   (Npreamble + 4.25) symbols  (SF5 and SF6 on SX126x: + 6.25)
//   payload    8 + ceil(max(8·PL + 16·CRC − 4·SF + 28, 0) / (4·(SF − 2·DE))) · CR
//              (explicit header; SF5/6 on SX126x: 8·PL + 16·CRC − 4·SF + 20, over 4·SF)
//
// with CR the coding rate's denominator (5 to 8) and DE the low data rate
// optimisation. RNode's add_airtime() left out the 4 symbols of the sync word
// and start-of-frame (+0.25 where the formula has +4.25) and the rounding up
// of the payload symbols, so every frame was counted short: the airtime the
// node reports and the airtime limits it enforces. Arduino-free;
// tests/native/test_lora_airtime.cpp.
#pragma once

#include <math.h>
#include <stdint.h>

namespace lora_airtime {

struct Radio {
	int   sf;                 // spreading factor, 5 to 12
	int   cr;                 // coding rate denominator, 5 to 8 (4/5 to 4/8)
	long  preamble_symbols;   // as configured in the radio
	bool  low_datarate;       // low data rate optimisation (DE)
	float symbol_time_ms;     // 2^SF / bandwidth
	bool  sx126x;             // SX1262/SX1280 (SF5 and SF6 differ); else SX127x
};

// The symbols a frame of `bytes` takes on air (CRC on, explicit header).
inline float symbols(const Radio& r, uint16_t bytes) {
	const bool short_sf = r.sx126x && r.sf < 7;
	const int de = (r.low_datarate && !short_sf) ? 1 : 0;
	const float numerator = 8.0f * bytes + 16.0f - 4.0f * r.sf + (short_sf ? 20.0f : 28.0f);
	const float denominator = 4.0f * (r.sf - 2 * de);
	const float blocks = numerator > 0 ? ceilf(numerator / denominator) : 0.0f;
	const float payload = 8.0f + blocks * r.cr;
	const float preamble = (float)r.preamble_symbols + (short_sf ? 6.25f : 4.25f);
	return preamble + payload;
}

inline float ms(const Radio& r, uint16_t bytes) { return symbols(r, bytes) * r.symbol_time_ms; }

}  // namespace lora_airtime
