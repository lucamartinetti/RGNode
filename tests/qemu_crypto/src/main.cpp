// The stack's cryptography on an ESP32-S3 (in Espressif's QEMU): the vectors
// tests/host/test_crypto_vectors.cpp checks on a host, here on ESP-IDF's PSA
// Crypto (the SHA and AES units) and libsodium. Prints "EMU crypto <passed>
// passed <failed> failed", and a line per failure.
#include <Arduino.h>

#include <Bytes.h>
#include <Identity.h>
#include <Cryptography/AES.h>
#include <Cryptography/Ed25519.h>
#include <Cryptography/Hashes.h>
#include <Cryptography/HKDF.h>
#include <Cryptography/HMAC.h>
#include <Cryptography/Token.h>
#include <Cryptography/X25519.h>

#include "crypto_vectors.h"

using RNS::Bytes;
using namespace RNS::Cryptography;

#define ROWS(table) (sizeof(table) / sizeof(table[0]))

static int passed = 0, failed = 0;

static void check(bool ok, const char* what, size_t row) {
    if (ok) {
        passed++;
    } else {
        failed++;
        Serial.printf("EMU FAIL %s (row %u)\n", what, (unsigned)row);
    }
}

static Bytes hex(const char* text) {
    Bytes b;
    b.assignHex(text);
    return b;
}

static bool same(const Bytes& a, const Bytes& b) {
    return a.size() == b.size() && (a.size() == 0 || memcmp(a.data(), b.data(), a.size()) == 0);
}

static void run() {
    check(backend_ready(), "PSA and libsodium start", 0);
    for (size_t i = 0; i < ROWS(HASH_VECTORS); i++) {
        const Bytes msg = hex(HASH_VECTORS[i][0]);
        check(sha256(msg) == hex(HASH_VECTORS[i][1]), "SHA-256", i);
        check(sha512(msg) == hex(HASH_VECTORS[i][2]), "SHA-512", i);
        Sha256 pieces;
        const size_t half = msg.size() / 2;
        pieces.update(msg.data(), half);
        Sha256 copy(pieces);
        copy.update(msg.data() + half, msg.size() - half);
        uint8_t digest[32];
        copy.finalize(digest, sizeof(digest));
        check(Bytes(digest, 32) == hex(HASH_VECTORS[i][1]), "SHA-256 from a copied state", i);
    }
    for (size_t i = 0; i < ROWS(HMAC_VECTORS); i++) {
        const Bytes key = hex(HMAC_VECTORS[i][0]), msg = hex(HMAC_VECTORS[i][1]), mac = hex(HMAC_VECTORS[i][2]);
        check(HMAC(key, msg).digest() == mac, "HMAC-SHA256", i);
        check(HMAC(key, msg).verify(mac), "HMAC verify", i);
    }
    for (size_t i = 0; i < ROWS(HKDF_VECTORS); i++) {
        check(hkdf((size_t)atoi(HKDF_VECTORS[i][0]), hex(HKDF_VECTORS[i][1]), hex(HKDF_VECTORS[i][2]), hex(HKDF_VECTORS[i][3]))
              == hex(HKDF_VECTORS[i][4]), "HKDF-SHA256", i);
    }
    for (size_t i = 0; i < ROWS(AES128_VECTORS); i++) {
        const Bytes key = hex(AES128_VECTORS[i][0]), iv = hex(AES128_VECTORS[i][1]), pt = hex(AES128_VECTORS[i][2]), ct = hex(AES128_VECTORS[i][3]);
        check(AES_128_CBC::encrypt(pt, key, iv) == ct, "AES-128-CBC encrypt", i);
        check(AES_128_CBC::decrypt(ct, key, iv) == pt, "AES-128-CBC decrypt", i);
    }
    for (size_t i = 0; i < ROWS(AES256_VECTORS); i++) {
        const Bytes key = hex(AES256_VECTORS[i][0]), iv = hex(AES256_VECTORS[i][1]), pt = hex(AES256_VECTORS[i][2]), ct = hex(AES256_VECTORS[i][3]);
        check(AES_256_CBC::encrypt(pt, key, iv) == ct, "AES-256-CBC encrypt", i);
        check(AES_256_CBC::decrypt(ct, key, iv) == pt, "AES-256-CBC decrypt", i);
    }
    for (size_t i = 0; i < ROWS(X25519_KEY_VECTORS); i++) {
        check(X25519PrivateKey::from_private_bytes(hex(X25519_KEY_VECTORS[i][0]))->public_key()->public_bytes()
              == hex(X25519_KEY_VECTORS[i][1]), "X25519 public key", i);
    }
    for (size_t i = 0; i < ROWS(X25519_SHARED_VECTORS); i++) {
        check(X25519PrivateKey::from_private_bytes(hex(X25519_SHARED_VECTORS[i][0]))->exchange(hex(X25519_SHARED_VECTORS[i][1]))
              == hex(X25519_SHARED_VECTORS[i][2]), "X25519 shared secret", i);
    }
    for (size_t i = 0; i < ROWS(ED25519_VECTORS); i++) {
        auto key = Ed25519PrivateKey::from_private_bytes(hex(ED25519_VECTORS[i][0]));
        check(key->public_key()->public_bytes() == hex(ED25519_VECTORS[i][1]), "Ed25519 public key", i);
        check(key->sign(hex(ED25519_VECTORS[i][2])) == hex(ED25519_VECTORS[i][3]), "Ed25519 signature", i);
        check(Ed25519PublicKey::from_public_bytes(hex(ED25519_VECTORS[i][1]))->verify(hex(ED25519_VECTORS[i][3]), hex(ED25519_VECTORS[i][2])),
              "Ed25519 verify", i);
    }
    for (size_t i = 0; i < ROWS(TOKEN_VECTORS); i++) {
        const Bytes key = hex(TOKEN_VECTORS[i][0]), pt = hex(TOKEN_VECTORS[i][1]);
        check(same(Token(key).decrypt(hex(TOKEN_VECTORS[i][2])), pt), "a Reticulum token decrypts", i);
        check(same(Token(key).decrypt(Token(key).encrypt(pt)), pt), "a token round trip", i);
    }
    for (size_t i = 0; i < ROWS(IDENTITY_VECTORS); i++) {
        RNS::Identity identity(false);
        check(identity.load_private_key(hex(IDENTITY_VECTORS[i][0])), "identity loads", i);
        check(identity.hash() == hex(IDENTITY_VECTORS[i][2]), "identity address", i);
        check(identity.decrypt(hex(IDENTITY_VECTORS[i][4])) == hex(IDENTITY_VECTORS[i][3]), "a message Reticulum encrypted", i);
        check(identity.validate(hex(IDENTITY_VECTORS[i][6]), hex(IDENTITY_VECTORS[i][5])), "a Reticulum signature", i);
    }
    RNS::Identity fresh;
    const Bytes message = RNS::Cryptography::random((size_t)100);
    check(fresh.validate(fresh.sign(message), message), "a new identity signs and verifies", 0);
    check(fresh.decrypt(fresh.encrypt(message)) == message, "a new identity encrypts and decrypts", 0);
}

void setup() {
    Serial.begin(115200);
    delay(100);
    Serial.println("EMU start");
    try {
        run();
    } catch (std::exception& e) {
        failed++;
        Serial.printf("EMU FAIL exception: %s\n", e.what());
    }
    Serial.printf("EMU crypto %d passed %d failed\n", passed, failed);
}

void loop() {
    delay(1000);
}
