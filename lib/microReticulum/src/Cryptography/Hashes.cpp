// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#include "Hashes.h"

using namespace RNS;

// SHA-256 and SHA-512 through the PSA Crypto API (Backend.h): the S3's SHA
// unit on the board, mbedTLS on a host. Every hash in the stack ends here.
namespace {
	const Bytes psa_digest(psa_algorithm_t algorithm, size_t size, const Bytes& data) {
		Cryptography::require_backend();
		Bytes hash;
		size_t written = 0;
		if (psa_hash_compute(algorithm, Cryptography::nonnull(data.data()), data.size(), hash.writable(size), size, &written) != PSA_SUCCESS
			|| written != size) {
			throw std::runtime_error("Hash failed");
		}
		return hash;
	}
}

const Bytes RNS::Cryptography::sha256(const Bytes& data) {
	return psa_digest(PSA_ALG_SHA_256, 32, data);
}

const Bytes RNS::Cryptography::sha512(const Bytes& data) {
	return psa_digest(PSA_ALG_SHA_512, 64, data);
}

bool RNS::Cryptography::sha256_into(const uint8_t* data, size_t length, uint8_t* out) {
	require_backend();
	size_t written = 0;
	return psa_hash_compute(PSA_ALG_SHA_256, nonnull(data), length, out, 32, &written) == PSA_SUCCESS && written == 32;
}
