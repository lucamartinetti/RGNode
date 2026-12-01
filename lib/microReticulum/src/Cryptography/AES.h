// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#pragma once

#include "../Bytes.h"
#include "Backend.h"

#include <stdexcept>

// AES-128-CBC and AES-256-CBC without padding (Token.cpp pads with PKCS7.h)
// through the PSA Crypto API (Backend.h): the S3's AES unit on the board.

namespace RNS { namespace Cryptography {

	namespace aes_detail {

		// out may be in: PSA processes CBC block by block, and the length is
		// unchanged.
		inline void cbc(bool encrypt, size_t key_bytes, const Bytes& key, const Bytes& iv,
		                const uint8_t* in, uint8_t* out, size_t length) {
			require_backend();
			if (key.size() != key_bytes) {
				throw std::invalid_argument("AES key must be " + std::to_string(key_bytes * 8) + " bits");
			}
			if (iv.size() != 16) {
				throw std::invalid_argument("AES-CBC IV must be 16 bytes");
			}
			if (length % 16 != 0) {
				throw std::invalid_argument("AES-CBC data must be whole blocks");
			}
			if (length == 0) {
				return;
			}
			psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
			psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
			psa_set_key_bits(&attributes, PSA_BYTES_TO_BITS(key_bytes));
			psa_set_key_usage_flags(&attributes, encrypt ? PSA_KEY_USAGE_ENCRYPT : PSA_KEY_USAGE_DECRYPT);
			psa_set_key_algorithm(&attributes, PSA_ALG_CBC_NO_PADDING);
			psa_key_id_t id = 0;
			if (psa_import_key(&attributes, key.data(), key.size(), &id) != PSA_SUCCESS) {
				throw std::runtime_error("AES key could not be imported");
			}
			psa_cipher_operation_t operation = PSA_CIPHER_OPERATION_INIT;
			size_t written = 0, finished = 0;
			bool ok = (encrypt ? psa_cipher_encrypt_setup(&operation, id, PSA_ALG_CBC_NO_PADDING)
			                   : psa_cipher_decrypt_setup(&operation, id, PSA_ALG_CBC_NO_PADDING)) == PSA_SUCCESS
				&& psa_cipher_set_iv(&operation, iv.data(), iv.size()) == PSA_SUCCESS
				&& psa_cipher_update(&operation, in, length, out, length, &written) == PSA_SUCCESS
				&& psa_cipher_finish(&operation, out + written, length - written, &finished) == PSA_SUCCESS
				&& written + finished == length;
			psa_cipher_abort(&operation);
			psa_destroy_key(id);
			if (!ok) {
				throw std::runtime_error(encrypt ? "AES-CBC encryption failed" : "AES-CBC decryption failed");
			}
		}

		template <size_t KEY_BYTES>
		class CBC {
		public:
			static inline const Bytes encrypt(const Bytes& plaintext, const Bytes& key, const Bytes& iv) {
				Bytes ciphertext;
				uint8_t* out = plaintext.size() ? ciphertext.writable(plaintext.size()) : nullptr;
				cbc(true, KEY_BYTES, key, iv, plaintext.data(), out, plaintext.size());
				return ciphertext;
			}
			static inline const Bytes decrypt(const Bytes& ciphertext, const Bytes& key, const Bytes& iv) {
				Bytes plaintext;
				uint8_t* out = ciphertext.size() ? plaintext.writable(ciphertext.size()) : nullptr;
				cbc(false, KEY_BYTES, key, iv, ciphertext.data(), out, ciphertext.size());
				return plaintext;
			}
			static inline void inplace_encrypt(Bytes& plaintext, const Bytes& key, const Bytes& iv) {
				const Bytes in(plaintext);
				plaintext = encrypt(in, key, iv);
			}
			static inline void inplace_decrypt(Bytes& ciphertext, const Bytes& key, const Bytes& iv) {
				const Bytes in(ciphertext);
				ciphertext = decrypt(in, key, iv);
			}
		};

	}

	using AES_128_CBC = aes_detail::CBC<16>;
	using AES_256_CBC = aes_detail::CBC<32>;

} }
