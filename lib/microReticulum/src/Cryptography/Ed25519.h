// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RTNode (https://github.com/jrl290/RTNode-HeltecV4), then for
// RGNode (https://github.com/lucamartinetti/RGNode); the changes are in
// RGNode's git history, which includes RTNode's.

#pragma once

#include "../Bytes.h"
#include "Backend.h"
#include "Random.h"

#include <memory>
#include <stdexcept>

// Ed25519 (RFC 8032) through libsodium (Backend.h). The private key is the
// 32-byte seed, as Reticulum stores it; libsodium expands it.

namespace RNS { namespace Cryptography {

	class Ed25519PublicKey {

	public:
		using Ptr = std::shared_ptr<Ed25519PublicKey>;

	public:
		Ed25519PublicKey(const Bytes& publicKey) {
			_publicKey = publicKey;
		}
		~Ed25519PublicKey() {}

	public:
		static inline Ptr from_public_bytes(const Bytes& publicKey) {
			return Ptr(new Ed25519PublicKey(publicKey));
		}

		inline const Bytes& public_bytes() {
			return _publicKey;
		}

		inline bool verify(const Bytes& signature, const Bytes& message) {
			if (signature.size() != crypto_sign_BYTES || _publicKey.size() != crypto_sign_PUBLICKEYBYTES) {
				return false;
			}
			require_backend();
			return crypto_sign_verify_detached(signature.data(), nonnull(message.data()), message.size(), _publicKey.data()) == 0;
		}

	private:
		Bytes _publicKey;

	};

	class Ed25519PrivateKey {

	public:
		using Ptr = std::shared_ptr<Ed25519PrivateKey>;

	public:
		Ed25519PrivateKey(const Bytes& privateKey) {
			require_backend();
			if (privateKey) {
				if (privateKey.size() != crypto_sign_SEEDBYTES) {
					throw std::invalid_argument("Ed25519 private key must be 32 bytes");
				}
				_privateKey = privateKey;
			}
			else {
				_privateKey = random(crypto_sign_SEEDBYTES);
			}
			if (crypto_sign_seed_keypair(_publicKey.writable(crypto_sign_PUBLICKEYBYTES), _expanded.writable(crypto_sign_SECRETKEYBYTES), _privateKey.data()) != 0) {
				throw std::runtime_error("Ed25519 key could not be made");
			}
		}
		~Ed25519PrivateKey() {}

	public:
		static inline Ptr generate() {
			return Ptr(new Ed25519PrivateKey(Bytes::NONE));
		}

		static inline Ptr from_private_bytes(const Bytes& privateKey) {
			return Ptr(new Ed25519PrivateKey(privateKey));
		}

		inline const Bytes& private_bytes() {
			return _privateKey;
		}

		inline Ed25519PublicKey::Ptr public_key() {
			return Ed25519PublicKey::from_public_bytes(_publicKey);
		}

		inline const Bytes sign(const Bytes& message) {
			Bytes signature;
			if (crypto_sign_detached(signature.writable(crypto_sign_BYTES), nullptr, nonnull(message.data()), message.size(), _expanded.data()) != 0) {
				throw std::runtime_error("Ed25519 signing failed");
			}
			return signature;
		}

	private:
		Bytes _privateKey;   // the seed
		Bytes _publicKey;
		Bytes _expanded;     // seed and public key, as libsodium signs with

	};

} }
