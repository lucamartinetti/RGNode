#pragma once

// The libraries behind RNS::Cryptography (PLATFORM.md, "Cryptography"):
//
//   PSA Crypto API (mbedTLS 4 / TF-PSA-Crypto): SHA-256, SHA-512, HMAC,
//     HKDF, AES-CBC and random numbers. On the ESP32-S3 it runs on the SHA
//     and AES units and the hardware RNG; it is ESP-IDF 6's only crypto API.
//   libsodium: X25519 and Ed25519, which mbedTLS lacks (audited 2017).
//
// Both ship with ESP-IDF and Arduino-ESP32 4.0, and are packaged for Linux,
// where the host tests build against them. They replace attermann/Crypto, a
// one-commit copy of rweather's library, unreviewed and idle upstream.

#include <psa/crypto.h>
#include <sodium.h>

#include <stdexcept>
#include <stdint.h>

namespace RNS { namespace Cryptography {

	// Starts both libraries, once. False if either could not start; every
	// operation then throws.
	bool backend_ready();

	inline void require_backend() {
		if (!backend_ready()) {
			throw std::runtime_error("Cryptographic backend could not start");
		}
	}

	// A pointer the libraries accept for an empty buffer (Bytes::data() is
	// null when empty).
	inline const uint8_t* nonnull(const uint8_t* data) {
		static const uint8_t empty = 0;
		return data ? data : &empty;
	}

} }
