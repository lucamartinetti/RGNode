// Stamp-search hashing on the board: candidates a second for each SHA-256.
// A candidate is the stamp search's unit: a 48-byte material (as a path
// request's) and a 32-byte stamp, hashed (80 bytes, two blocks).
#include <Arduino.h>
#include <Cryptography/Hashes.h>
#include <Log.h>
#include <psa/crypto.h>
#include <sodium.h>
#include <sha/sha_core.h>
#include <SHA256.h>   // the library the firmware used before (rweather's)
#include <Ed25519.h>
#include <Curve25519.h>
#include <RNG.h>
#include <Cryptography/Ed25519.h>
#include <Cryptography/X25519.h>
#include <Cryptography/Token.h>
#include <Cryptography/HKDF.h>
#include <Cryptography/AES.h>
#include <Cryptography/HMAC.h>
#include <Cryptography/Random.h>

static uint8_t material[48], stamp[32], buffer[80], digest[32];

template <typename F> static void run(const char* name, F candidate) {
    const uint32_t start = millis();
    uint32_t n = 0;
    while (millis() - start < 3000) {
        for (int i = 0; i < 64; i++) { stamp[0] = (uint8_t)n; stamp[1] = (uint8_t)(n >> 8); candidate(); n++; }
    }
    const uint32_t ms = millis() - start;
    Serial.printf("BENCH %-28s %8lu candidates/s\n", name, (unsigned long)(n * 1000UL / ms));
    delay(10);
}

void setup() {
    Serial.begin(115200);
    delay(3000);
    RNS::Cryptography::backend_ready();
    // The library's default level (TRACE) prints the token's plaintext and
    // ciphertext over USB on every call, which would be most of what a token
    // costs here; the firmware runs at VERBOSE.
    RNS::loglevel(RNS::LOG_NOTICE);
    memset(material, 7, sizeof(material));
    Serial.println("BENCH start");

    RNS::Cryptography::Sha256 prefix;
    prefix.update(material, sizeof(material));
    run("psa clone (firmware now)", [&] {
        RNS::Cryptography::Sha256 s(prefix);
        s.update(stamp, sizeof(stamp));
        s.finalize(digest, sizeof(digest));
    });
    run("psa_hash_compute 80 B", [&] {
        memcpy(buffer, material, 48); memcpy(buffer + 48, stamp, 32);
        size_t len;
        psa_hash_compute(PSA_ALG_SHA_256, buffer, 80, digest, 32, &len);
    });
    run("esp_sha 80 B (IDF hardware)", [&] {
        memcpy(buffer, material, 48); memcpy(buffer + 48, stamp, 32);
        esp_sha(SHA2_256, buffer, 80, digest);
    });
    run("libsodium crypto_hash_sha256", [&] {
        memcpy(buffer, material, 48); memcpy(buffer + 48, stamp, 32);
        crypto_hash_sha256(digest, buffer, 80);
    });
    SHA256 old_prefix;
    old_prefix.update(material, sizeof(material));
    run("rweather copy (firmware before)", [&] {
        SHA256 s(old_prefix);
        s.update(stamp, sizeof(stamp));
        s.finalize(digest, sizeof(digest));
    });
    // An announce stamp's material: 90 bytes (122 with the stamp).
    static uint8_t long_material[90], long_buffer[122];
    memset(long_material, 9, sizeof(long_material));
    RNS::Cryptography::Sha256 long_prefix;
    long_prefix.update(long_material, sizeof(long_material));
    run("psa clone, 90 B material", [&] {
        RNS::Cryptography::Sha256 s(long_prefix);
        s.update(stamp, sizeof(stamp));
        s.finalize(digest, sizeof(digest));
    });
    run("psa_hash_compute 122 B", [&] {
        memcpy(long_buffer, long_material, 90); memcpy(long_buffer + 90, stamp, 32);
        size_t len;
        psa_hash_compute(PSA_ALG_SHA_256, long_buffer, 122, digest, 32, &len);
    });
    // The curves and the token, per operation (ms), new (libsodium, PSA)
    // and old (rweather).
    auto per_op = [](const char* name, int count, auto op) {
        const uint32_t start = micros();
        for (int i = 0; i < count; i++) op();
        Serial.printf("BENCH %-34s %8.2f ms\n", name, (micros() - start) / 1000.0 / count);
        delay(10);
    };
    RNS::Bytes message = RNS::Cryptography::random(150);
    auto ed = RNS::Cryptography::Ed25519PrivateKey::generate();
    RNS::Bytes signature = ed->sign(message);
    auto ed_pub = ed->public_key();
    per_op("new Ed25519 sign", 20, [&] { ed->sign(message); });
    per_op("new Ed25519 verify", 20, [&] { ed_pub->verify(signature, message); });
    auto x = RNS::Cryptography::X25519PrivateKey::generate();
    auto peer = RNS::Cryptography::X25519PrivateKey::generate();
    RNS::Bytes peer_pub = peer->public_key()->public_bytes();
    per_op("new X25519 exchange", 20, [&] { x->exchange(peer_pub); });
    RNS::Bytes key = RNS::Cryptography::random(64);
    RNS::Cryptography::Token token(key);
    RNS::Bytes sealed = token.encrypt(message);
    per_op("new token encrypt (150 B)", 50, [&] { token.encrypt(message); });
    per_op("new token decrypt (150 B)", 50, [&] { token.decrypt(sealed); });
    per_op("new HKDF 64 B", 50, [&] { RNS::Cryptography::hkdf(64, key, key); });
    RNS::Bytes aes_key = RNS::Cryptography::random(32), iv = RNS::Cryptography::random(16), blocks = RNS::Cryptography::random(160);
    per_op("new AES-256-CBC encrypt 160 B", 50, [&] { RNS::Cryptography::AES_256_CBC::encrypt(blocks, aes_key, iv); });
    per_op("new AES-256-CBC decrypt 160 B", 50, [&] { RNS::Cryptography::AES_256_CBC::decrypt(blocks, aes_key, iv); });
    per_op("new HMAC-SHA256 192 B", 50, [&] { RNS::Cryptography::HMAC(key.left(32), blocks).digest(); });
    per_op("new random 16 B", 50, [&] { RNS::Cryptography::random(16); });
    per_op("psa import+destroy AES key", 50, [&] {
        psa_key_attributes_t a = PSA_KEY_ATTRIBUTES_INIT;
        psa_set_key_type(&a, PSA_KEY_TYPE_AES); psa_set_key_bits(&a, 256);
        psa_set_key_usage_flags(&a, PSA_KEY_USAGE_DECRYPT); psa_set_key_algorithm(&a, PSA_ALG_CBC_NO_PADDING);
        psa_key_id_t id; psa_import_key(&a, aes_key.data(), 32, &id); psa_destroy_key(id);
    });

    RNG.begin("bench");
    uint8_t seed[32], pub[32], sig[64];
    Ed25519::generatePrivateKey(seed);
    Ed25519::derivePublicKey(pub, seed);
    Ed25519::sign(sig, seed, pub, message.data(), message.size());
    per_op("old Ed25519 sign", 10, [&] { Ed25519::sign(sig, seed, pub, message.data(), message.size()); });
    per_op("old Ed25519 verify", 10, [&] { Ed25519::verify(sig, pub, message.data(), message.size()); });
    uint8_t k[32], f[32];
    per_op("old X25519 exchange", 10, [&] { Curve25519::dh1(k, f); Curve25519::dh2(k, f); });
    Serial.println("BENCH done");
}

void loop() { delay(1000); }
