// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RGNode (https://github.com/lucamartinetti/RGNode); the changes
// are in RGNode's git history.

#pragma once

#include "../Bytes.h"
#include "Backend.h"

#include <stdexcept>
#include <memory>

// HMAC-SHA256 and HMAC-SHA512 through the PSA Crypto API (Backend.h).

namespace RNS { namespace Cryptography {

	namespace hmac_detail {

		// A volatile PSA key for one HMAC computation, destroyed with it.
		class Key {
		public:
			Key(const Bytes& key, psa_algorithm_t hash, psa_key_usage_t usage) {
				require_backend();
				if (key.size() == 0) {
					throw std::invalid_argument("HMAC key cannot be empty");
				}
				psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
				psa_set_key_type(&attributes, PSA_KEY_TYPE_HMAC);
				psa_set_key_bits(&attributes, PSA_BYTES_TO_BITS(key.size()));
				psa_set_key_usage_flags(&attributes, usage);
				psa_set_key_algorithm(&attributes, PSA_ALG_HMAC(hash));
				if (psa_import_key(&attributes, key.data(), key.size(), &_id) != PSA_SUCCESS) {
					throw std::runtime_error("HMAC key could not be imported");
				}
			}
			~Key() { psa_destroy_key(_id); }
			Key(const Key&) = delete;
			Key& operator=(const Key&) = delete;
			psa_key_id_t id() const { return _id; }
		private:
			psa_key_id_t _id = 0;
		};

	}

	class HMAC {

	public:
		enum Digest {
			DIGEST_NONE,
			DIGEST_SHA256,
			DIGEST_SHA512,
		};

		using Ptr = std::shared_ptr<HMAC>;

	public:
		/*
		Create a new HMAC object.
		key: bytes or buffer, key for the keyed hash object.
		msg: bytes or buffer, Initial input for the hash or None.
		digest: The underlying hash algorithm to use
		*/
		HMAC(const Bytes& key, const Bytes& msg = {Bytes::NONE}, Digest digest = DIGEST_SHA256) {
			switch (digest) {
			case DIGEST_SHA256:
				_hash = PSA_ALG_SHA_256;
				_size = 32;
				break;
			case DIGEST_SHA512:
				_hash = PSA_ALG_SHA_512;
				_size = 64;
				break;
			default:
				throw std::invalid_argument("Unknown or unsupported digest");
			}
			if (!key) {
				throw std::invalid_argument("HMAC key cannot be empty");
			}
			_key = key;
			if (msg) {
				update(msg);
			}
		}

		/*
		Feed data from msg into this hashing object.
		*/
		void update(const Bytes& msg) {
			_message.append(msg);
		}

		/*
		Return the hash value of this hashing object.
		The object is not altered; you can go on updating it afterwards.
		*/
		Bytes digest() {
			hmac_detail::Key key(_key, _hash, PSA_KEY_USAGE_SIGN_MESSAGE);
			Bytes result;
			size_t written = 0;
			if (psa_mac_compute(key.id(), PSA_ALG_HMAC(_hash), nonnull(_message.data()), _message.size(),
			                    result.writable(_size), _size, &written) != PSA_SUCCESS || written != _size) {
				throw std::runtime_error("HMAC failed");
			}
			return result;
		}

		/*
		True when mac is this object's HMAC, compared in constant time.
		*/
		bool verify(const Bytes& mac) {
			if (mac.size() != _size) {
				return false;
			}
			hmac_detail::Key key(_key, _hash, PSA_KEY_USAGE_VERIFY_MESSAGE);
			return psa_mac_verify(key.id(), PSA_ALG_HMAC(_hash), nonnull(_message.data()), _message.size(),
			                      mac.data(), mac.size()) == PSA_SUCCESS;
		}

		/*
		Create a new hashing object and return it.
		*/
		static inline Ptr generate(const Bytes& key, const Bytes& msg = {Bytes::NONE}, Digest digest = DIGEST_SHA256) {
			return Ptr(new HMAC(key, msg, digest));
		}

	private:
		Bytes _key;
		Bytes _message;
		psa_algorithm_t _hash = PSA_ALG_SHA_256;
		size_t _size = 32;

	};

	/*
	HMAC of msg under key, in one call.
	*/
	inline const Bytes digest(const Bytes& key, const Bytes& msg, HMAC::Digest digest = HMAC::DIGEST_SHA256) {
		HMAC hmac(key, msg, digest);
		return hmac.digest();
	}

} }
