// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#pragma once

#include "../Bytes.h"
#include "Backend.h"

#include <stdint.h>

// Random bytes from the PSA Crypto API's generator (Backend.h): a DRBG
// seeded from the ESP32's hardware RNG on the board, from the OS on a host.

namespace RNS { namespace Cryptography {

	inline const Bytes random(size_t length) {
		require_backend();
		Bytes rand;
		if (length == 0) {
			return rand;
		}
		if (psa_generate_random(rand.writable(length), length) != PSA_SUCCESS) {
			throw std::runtime_error("No random numbers");
		}
		return rand;
	}

	// A uniform 32-bit random number (all four bytes).
	inline uint32_t randomnum() {
		const Bytes rand = random(4);
		return uint32_t((uint32_t)rand.data()[0] << 24 |
		                (uint32_t)rand.data()[1] << 16 |
		                (uint32_t)rand.data()[2] << 8 |
		                (uint32_t)rand.data()[3]);
	}

	inline uint32_t randomnum(uint32_t max) {
		return randomnum() % max;
	}

	// A random float from 0 to 1.
	inline float random() {
		return (float)(randomnum() / (float)0xffffffff);
	}

} }
