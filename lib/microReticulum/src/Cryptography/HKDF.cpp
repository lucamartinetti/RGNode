// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#include "HKDF.h"
#include "Backend.h"

using namespace RNS;

// HKDF-SHA256 (RFC 5869) through the PSA Crypto API, as Reticulum's
// Cryptography.hkdf: no salt means a zero-length salt (equivalent to
// HashLen zero bytes), and the context is HKDF's info.
const Bytes RNS::Cryptography::hkdf(size_t length, const Bytes& derive_from, const Bytes& salt /*= {Bytes::NONE}*/, const Bytes& context /*= {Bytes::NONE}*/) {

	if (length <= 0) {
		throw std::invalid_argument("Invalid output key length");
	}
	if (!derive_from) {
		throw std::invalid_argument("Cannot derive key from empty input material");
	}
	require_backend();

	psa_key_derivation_operation_t operation = PSA_KEY_DERIVATION_OPERATION_INIT;
	bool ok = psa_key_derivation_setup(&operation, PSA_ALG_HKDF(PSA_ALG_SHA_256)) == PSA_SUCCESS
		&& psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_SALT, nonnull(salt.data()), salt.size()) == PSA_SUCCESS
		&& psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_SECRET, derive_from.data(), derive_from.size()) == PSA_SUCCESS
		&& psa_key_derivation_input_bytes(&operation, PSA_KEY_DERIVATION_INPUT_INFO, nonnull(context.data()), context.size()) == PSA_SUCCESS;
	Bytes derived;
	if (ok) {
		ok = psa_key_derivation_output_bytes(&operation, derived.writable(length), length) == PSA_SUCCESS;
	}
	psa_key_derivation_abort(&operation);
	if (!ok) {
		throw std::runtime_error("HKDF failed");
	}
	return derived;
}
