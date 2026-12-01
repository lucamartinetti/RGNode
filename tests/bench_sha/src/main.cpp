// Stamp-search hashing on the board: candidates a second for each SHA-256.
// A candidate is the stamp search's unit: a 48-byte material (as a path
// request's) and a 32-byte stamp, hashed (80 bytes, two blocks).
#include <Arduino.h>
#include <Cryptography/Hashes.h>
#include <psa/crypto.h>
#include <sodium.h>
#include <sha/sha_core.h>
#include <SHA256.h>   // the library the firmware used before (rweather's)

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
    Serial.println("BENCH done");
}

void loop() { delay(1000); }
