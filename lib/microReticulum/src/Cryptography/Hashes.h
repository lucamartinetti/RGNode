// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#pragma once

#include "../Bytes.h"
#include "Backend.h"

#include <stdint.h>
#include <string.h>

namespace RNS { namespace Cryptography {

	const Bytes sha256(const Bytes& data);
	const Bytes sha512(const Bytes& data);

	// SHA-256 of length bytes into out (32 bytes), without a Bytes: the
	// stamp searches hash a candidate this way, in one call (on a V4 faster
	// than continuing from a copied state; tests/bench_sha).
	bool sha256_into(const uint8_t* data, size_t length, uint8_t* out);

	// SHA-256 fed in pieces, for the stamp searches (NetStamp.h, Advertise.h):
	// they hash the fixed material once and finish a copy of that state for
	// each candidate. A copy clones the PSA operation (psa_hash_clone), which
	// is what makes that safe when the hash runs on the SHA unit.
	class Sha256 {
	public:
		static const size_t HASH_SIZE = 32;

		// Starts nothing: PSA is set up at the first reset() or update(), so
		// a global (Advertise.h's) does not start it during static
		// construction, before the system is up.
		Sha256() {}
		Sha256(const Sha256& other) { clone_from(other); }
		Sha256& operator=(const Sha256& other) {
			if (this != &other) {
				psa_hash_abort(&_op);
				_active = false;
				clone_from(other);
			}
			return *this;
		}
		~Sha256() { psa_hash_abort(&_op); }

		void reset() {
			require_backend();
			psa_hash_abort(&_op);
			_op = psa_hash_operation_init();
			if (psa_hash_setup(&_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
				throw std::runtime_error("SHA-256 could not start");
			}
			_active = true;
		}
		void update(const void* data, size_t length) {
			if (!_active) reset();
			if (length == 0) return;
			if (psa_hash_update(&_op, (const uint8_t*)data, length) != PSA_SUCCESS) {
				throw std::runtime_error("SHA-256 update failed");
			}
		}
		// The digest, or its first length bytes. Afterwards the object starts
		// over at the next update().
		void finalize(uint8_t* out, size_t length) {
			if (!_active) reset();
			uint8_t digest[HASH_SIZE];
			size_t written = 0;
			_active = false;
			if (psa_hash_finish(&_op, digest, sizeof(digest), &written) != PSA_SUCCESS || written != HASH_SIZE) {
				throw std::runtime_error("SHA-256 finish failed");
			}
			memcpy(out, digest, length < HASH_SIZE ? length : HASH_SIZE);
		}

	private:
		void clone_from(const Sha256& other) {
			_op = psa_hash_operation_init();
			_active = false;
			if (!other._active) return;
			if (psa_hash_clone(&other._op, &_op) != PSA_SUCCESS) {
				throw std::runtime_error("SHA-256 state could not be copied");
			}
			_active = true;
		}
		psa_hash_operation_t _op = PSA_HASH_OPERATION_INIT;
		bool _active = false;
	};

} }
