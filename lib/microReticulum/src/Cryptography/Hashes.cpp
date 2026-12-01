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
