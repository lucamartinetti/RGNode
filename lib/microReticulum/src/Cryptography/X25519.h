// microReticulum, by Chad Attermann, Apache-2.0 (lib/microReticulum/LICENSE).
// Changed for RTNode (https://github.com/jrl290/RTNode-HeltecV4), then for
// RGNode (https://github.com/lucamartinetti/RGNode); the changes are in
// RGNode's git history, which includes RTNode's.

#pragma once

#include "../Bytes.h"
#include "../Log.h"
#include "Backend.h"
#include "Random.h"

#include <memory>
#include <stdexcept>
#include <stdint.h>
#include <string.h>

// X25519 (RFC 7748) through libsodium (Backend.h). libsodium clamps the
// private key inside every evaluation, as OpenSSL (and so Python Reticulum)
// does; keys this stack generates are stored clamped as well, as they were
// before, so a stored identity has the same public key under either library.

namespace RNS { namespace Cryptography {

	class X25519PublicKey {

	public:
		using Ptr = std::shared_ptr<X25519PublicKey>;

	public:
		X25519PublicKey(const Bytes& publicKey) {
			_publicKey = publicKey;
		}
		~X25519PublicKey() {}

	public:
		static inline Ptr from_public_bytes(const Bytes& publicKey) {
			return Ptr(new X25519PublicKey(publicKey));
		}

		Bytes public_bytes() {
			return _publicKey;
		}

	private:
		Bytes _publicKey;

	};

	class X25519PrivateKey {

	public:
		using Ptr = std::shared_ptr<X25519PrivateKey>;

	public:
		X25519PrivateKey(const Bytes& privateKey) {
			require_backend();
			if (privateKey) {
				if (privateKey.size() != crypto_scalarmult_curve25519_SCALARBYTES) {
					throw std::invalid_argument("X25519 private key must be 32 bytes");
				}
				_privateKey = privateKey;
				if (crypto_scalarmult_curve25519_base(_publicKey.writable(32), _privateKey.data()) != 0) {
					throw std::invalid_argument("X25519 private key is unusable");
				}
			}
			else {
				// A new key, clamped (RFC 7748) as it is stored.
				do {
					const Bytes fresh = random(32);
					uint8_t k[32];
					memcpy(k, fresh.data(), sizeof(k));
					k[0] &= 0xF8;
					k[31] = (k[31] & 0x7F) | 0x40;
					_privateKey = Bytes(k, sizeof(k));
					sodium_memzero(k, sizeof(k));
				} while (crypto_scalarmult_curve25519_base(_publicKey.writable(32), _privateKey.data()) != 0);
			}
		}
		~X25519PrivateKey() {}

	public:
		static inline Ptr generate() {
			return from_private_bytes({Bytes::NONE});
		}

		static inline Ptr from_private_bytes(const Bytes& privateKey) {
			return Ptr(new X25519PrivateKey(privateKey));
		}

		inline const Bytes& private_bytes() {
			return _privateKey;
		}

		inline X25519PublicKey::Ptr public_key() {
			return X25519PublicKey::from_public_bytes(_publicKey);
		}

		// The shared secret with a peer's public key. Throws when the peer's
		// key gives an all-zero secret (a small-order point), as OpenSSL does.
		inline const Bytes exchange(const Bytes& peer_public_key) {
			if (peer_public_key.size() != crypto_scalarmult_curve25519_BYTES) {
				throw std::invalid_argument("Peer key is invalid");
			}
			Bytes sharedKey;
			if (crypto_scalarmult_curve25519(sharedKey.writable(32), _privateKey.data(), peer_public_key.data()) != 0) {
				throw std::runtime_error("Peer key is invalid");
			}
			return sharedKey;
		}

		// True when an exchange with this peer key would succeed.
		inline bool verify(const Bytes& peer_public_key) {
			try {
				exchange(peer_public_key);
				return true;
			}
			catch (std::exception&) {
				return false;
			}
		}

	private:
		Bytes _privateKey;
		Bytes _publicKey;

	};

} }
