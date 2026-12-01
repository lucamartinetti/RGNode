// The cryptography (Cryptography/Backend.h: PSA and libsodium) against
// Reticulum's own results (crypto_vectors.h, made by
// tests/native/crypto_vectors.py from Reticulum 1.6.1 on OpenSSL).
//
//     test_crypto_vectors            checks the vectors
//     test_crypto_vectors --emit     also prints tokens, keys, messages and
//                                    signatures this code made, for
//                                    `crypto_vectors.py check` (CI)
#include "harness.h"
#include "crypto_vectors.h"

#include <Cryptography/AES.h>
#include <Cryptography/Ed25519.h>
#include <Cryptography/Hashes.h>
#include <Cryptography/HKDF.h>
#include <Cryptography/HMAC.h>
#include <Cryptography/Random.h>
#include <Cryptography/Token.h>
#include <Cryptography/X25519.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

using RNS::Bytes;
using namespace RNS::Cryptography;
using host::hex;

#define ROWS(table) (sizeof(table) / sizeof(table[0]))

// "-" for an empty value.
static void emit(const char* kind, std::initializer_list<Bytes> values) {
    std::printf("%s", kind);
    for (const Bytes& v : values) std::printf(" %s", v.size() ? v.toHex().c_str() : "-");
    std::printf("\n");
}

// Equal contents (an empty Bytes and an absent one are the same here).
static bool same(const Bytes& a, const Bytes& b) {
    return a.size() == b.size() && (a.size() == 0 || std::memcmp(a.data(), b.data(), a.size()) == 0);
}

int main(int argc, char** argv) {
    const bool emitting = argc > 1 && std::strcmp(argv[1], "--emit") == 0;
    CHECK(backend_ready(), "PSA and libsodium start");

    for (size_t i = 0; i < ROWS(HASH_VECTORS); i++) {
        const Bytes msg = hex(HASH_VECTORS[i][0]);
        CHECK(sha256(msg) == hex(HASH_VECTORS[i][1]), "SHA-256");
        CHECK(sha512(msg) == hex(HASH_VECTORS[i][2]), "SHA-512");
        // The stamp searches' SHA-256: in pieces, and from a copied state.
        Sha256 pieces;
        const size_t half = msg.size() / 2;
        pieces.update(msg.data(), half);
        Sha256 copy(pieces);
        copy.update(msg.data() + half, msg.size() - half);
        uint8_t digest[32];
        copy.finalize(digest, sizeof(digest));
        CHECK(Bytes(digest, 32) == hex(HASH_VECTORS[i][1]), "SHA-256 from a copied state");
        pieces.update(msg.data() + half, msg.size() - half);
        pieces.finalize(digest, sizeof(digest));
        CHECK(Bytes(digest, 32) == hex(HASH_VECTORS[i][1]), "and the original goes on as before");
    }

    for (size_t i = 0; i < ROWS(HMAC_VECTORS); i++) {
        const Bytes key = hex(HMAC_VECTORS[i][0]), msg = hex(HMAC_VECTORS[i][1]), mac = hex(HMAC_VECTORS[i][2]);
        CHECK(HMAC(key, msg).digest() == mac, "HMAC-SHA256");
        CHECK(digest(key, msg) == mac, "Cryptography::digest() (fed the message once)");
        HMAC streamed(key);
        streamed.update(msg.left(msg.size() / 2));
        streamed.update(msg.mid(msg.size() / 2));
        CHECK(streamed.digest() == mac, "HMAC-SHA256 in pieces");
        CHECK(HMAC(key, msg).verify(mac), "HMAC verifies");
        Bytes wrong = mac;
        wrong.writable(wrong.size())[0] ^= 0x01;
        CHECK(!HMAC(key, msg).verify(wrong), "a changed HMAC does not");
    }

    for (size_t i = 0; i < ROWS(HKDF_VECTORS); i++) {
        const size_t length = (size_t)std::atoi(HKDF_VECTORS[i][0]);
        const Bytes ikm = hex(HKDF_VECTORS[i][1]), salt = hex(HKDF_VECTORS[i][2]), context = hex(HKDF_VECTORS[i][3]);
        CHECK(hkdf(length, ikm, salt, context) == hex(HKDF_VECTORS[i][4]), "HKDF-SHA256");
    }

    for (size_t i = 0; i < ROWS(AES128_VECTORS); i++) {
        const Bytes key = hex(AES128_VECTORS[i][0]), iv = hex(AES128_VECTORS[i][1]);
        const Bytes pt = hex(AES128_VECTORS[i][2]), ct = hex(AES128_VECTORS[i][3]);
        CHECK(AES_128_CBC::encrypt(pt, key, iv) == ct, "AES-128-CBC encrypt");
        CHECK(AES_128_CBC::decrypt(ct, key, iv) == pt, "AES-128-CBC decrypt");
        Bytes in_place = pt;
        AES_128_CBC::inplace_encrypt(in_place, key, iv);
        CHECK(in_place == ct, "AES-128-CBC encrypt in place");
    }
    for (size_t i = 0; i < ROWS(AES256_VECTORS); i++) {
        const Bytes key = hex(AES256_VECTORS[i][0]), iv = hex(AES256_VECTORS[i][1]);
        const Bytes pt = hex(AES256_VECTORS[i][2]), ct = hex(AES256_VECTORS[i][3]);
        CHECK(AES_256_CBC::encrypt(pt, key, iv) == ct, "AES-256-CBC encrypt");
        CHECK(AES_256_CBC::decrypt(ct, key, iv) == pt, "AES-256-CBC decrypt");
        Bytes in_place = ct;
        AES_256_CBC::inplace_decrypt(in_place, key, iv);
        CHECK(in_place == pt, "AES-256-CBC decrypt in place");
    }

    for (size_t i = 0; i < ROWS(X25519_KEY_VECTORS); i++) {
        CHECK(X25519PrivateKey::from_private_bytes(hex(X25519_KEY_VECTORS[i][0]))->public_key()->public_bytes()
              == hex(X25519_KEY_VECTORS[i][1]), "X25519 public key (stored clamped or raw)");
    }
    for (size_t i = 0; i < ROWS(X25519_SHARED_VECTORS); i++) {
        CHECK(X25519PrivateKey::from_private_bytes(hex(X25519_SHARED_VECTORS[i][0]))->exchange(hex(X25519_SHARED_VECTORS[i][1]))
              == hex(X25519_SHARED_VECTORS[i][2]), "X25519 shared secret");
    }
    {
        // A small-order peer key gives an all-zero secret: refused, as OpenSSL does.
        bool threw = false;
        uint8_t zero[32] = {0};   // the point 0, of small order
        try { X25519PrivateKey::generate()->exchange(Bytes(zero, sizeof(zero))); } catch (std::exception&) { threw = true; }
        CHECK(threw, "an all-zero shared secret is refused");
    }

    for (size_t i = 0; i < ROWS(ED25519_VECTORS); i++) {
        const Bytes seed = hex(ED25519_VECTORS[i][0]), pub = hex(ED25519_VECTORS[i][1]);
        const Bytes msg = hex(ED25519_VECTORS[i][2]), sig = hex(ED25519_VECTORS[i][3]);
        auto key = Ed25519PrivateKey::from_private_bytes(seed);
        CHECK(key->public_key()->public_bytes() == pub, "Ed25519 public key from the seed");
        CHECK(key->sign(msg) == sig, "Ed25519 signature (deterministic)");
        CHECK(Ed25519PublicKey::from_public_bytes(pub)->verify(sig, msg), "Ed25519 verifies Reticulum's signature");
        Bytes wrong = sig;
        wrong.writable(wrong.size())[10] ^= 0x01;
        CHECK(!Ed25519PublicKey::from_public_bytes(pub)->verify(wrong, msg), "and not a changed one");
    }

    for (size_t i = 0; i < ROWS(TOKEN_VECTORS); i++) {
        const Bytes key = hex(TOKEN_VECTORS[i][0]), pt = hex(TOKEN_VECTORS[i][1]), token = hex(TOKEN_VECTORS[i][2]);
        CHECK(same(Token(key).decrypt(token), pt), "a Reticulum token decrypts");
        Bytes wrong = token;
        wrong.writable(wrong.size())[20] ^= 0x01;
        bool threw = false;
        try { Token(key).decrypt(wrong); } catch (std::exception&) { threw = true; }
        CHECK(threw, "a changed token is refused (HMAC)");
        CHECK(same(Token(key).decrypt(Token(key).encrypt(pt)), pt), "a token round trip");
    }

    for (size_t i = 0; i < ROWS(IDENTITY_VECTORS); i++) {
        RNS::Identity identity(false);
        CHECK(identity.load_private_key(hex(IDENTITY_VECTORS[i][0])), "an identity loads its private key");
        CHECK(identity.get_public_key() == hex(IDENTITY_VECTORS[i][1]), "the same public key as Reticulum");
        CHECK(identity.hash() == hex(IDENTITY_VECTORS[i][2]), "the same address");
        CHECK(identity.decrypt(hex(IDENTITY_VECTORS[i][4])) == hex(IDENTITY_VECTORS[i][3]), "a message Reticulum encrypted to it");
        CHECK(identity.validate(hex(IDENTITY_VECTORS[i][6]), hex(IDENTITY_VECTORS[i][5])), "a signature Reticulum made with it");
    }

    if (emitting) {
        for (int i = 0; i < 4; i++) {
            const Bytes key = random(i % 2 ? 32 : 64), pt = random((size_t)(i * 37));
            emit("token", {key, pt, Token(key).encrypt(pt)});
        }
        for (int i = 0; i < 3; i++) {
            RNS::Identity identity;   // new keys, made here
            const Bytes pt = random(1 + i * 100), msg = random(10 + i * 50);
            emit("identity", {identity.get_private_key(), identity.hash(), pt, identity.encrypt(pt), msg, identity.sign(msg)});
        }
        for (int i = 0; i < 3; i++) {
            auto x = X25519PrivateKey::generate();
            emit("x25519", {x->private_bytes(), x->public_key()->public_bytes()});
            auto e = Ed25519PrivateKey::generate();
            const Bytes msg = random(64);
            emit("ed25519", {e->private_bytes(), e->public_key()->public_bytes(), msg, e->sign(msg)});
        }
    }

    return host::report("test_crypto_vectors");
}
