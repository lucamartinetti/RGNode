// The new cryptography (Cryptography/Backend.h: PSA and libsodium) gives
// what the library before it (attermann/Crypto, rweather's) gave, on random
// inputs: hashes, HMAC, HKDF, AES-CBC, Ed25519, and X25519 for the keys this
// stack generates (clamped, by Curve25519::dh1). Above all: an identity a
// node made under the old firmware keeps its address under the new one.
#include "harness.h"

#include <Cryptography/AES.h>
#include <Cryptography/Ed25519.h>
#include <Cryptography/Hashes.h>
#include <Cryptography/HKDF.h>
#include <Cryptography/HMAC.h>
#include <Cryptography/Random.h>
#include <Cryptography/X25519.h>

// The old library, from tests/host/.deps/Crypto (this test alone).
#include <SHA256.h>
#include <SHA512.h>
#include <Curve25519.h>
#include <Ed25519.h>
#include <AES.h>
#include <HKDF.h>
#include <RNG.h>

using RNS::Bytes;
namespace New = RNS::Cryptography;

static Bytes old_sha256(const Bytes& m) { SHA256 s; s.update(m.data(), m.size()); Bytes h; s.finalize(h.writable(32), 32); return h; }
static Bytes old_sha512(const Bytes& m) { SHA512 s; s.update(m.data(), m.size()); Bytes h; s.finalize(h.writable(64), 64); return h; }
static Bytes old_hmac(const Bytes& k, const Bytes& m) {
    SHA256 s; s.resetHMAC(k.data(), k.size()); s.update(m.data(), m.size());
    Bytes h; s.finalizeHMAC(k.data(), k.size(), h.writable(32), 32); return h;
}
static Bytes old_hkdf(size_t length, const Bytes& ikm, const Bytes& salt) {
    HKDF<SHA256> h;
    if (salt) h.setKey(ikm.data(), ikm.size(), salt.data(), salt.size()); else h.setKey(ikm.data(), ikm.size());
    Bytes out; h.extract(out.writable(length), length); return out;
}
// CBC over the old library's AES blocks (the CBC template was the stack's
// own, removed with it; this is the reference, in the test only).
template <typename Cipher> static Bytes old_cbc(bool encrypt, const Bytes& key, const Bytes& iv, const Bytes& in) {
    Cipher c;
    c.setKey(key.data(), key.size());
    uint8_t chain[16];
    memcpy(chain, iv.data(), 16);
    Bytes out;
    uint8_t* o = out.writable(in.size());
    for (size_t at = 0; at < in.size(); at += 16) {
        uint8_t block[16];
        if (encrypt) {
            for (int i = 0; i < 16; i++) block[i] = in.data()[at + i] ^ chain[i];
            c.encryptBlock(o + at, block);
            memcpy(chain, o + at, 16);
        } else {
            c.decryptBlock(block, in.data() + at);
            for (int i = 0; i < 16; i++) o[at + i] = block[i] ^ chain[i];
            memcpy(chain, in.data() + at, 16);
        }
    }
    return out;
}

int main() {
    RNG.begin("test_crypto_old");
    int x25519_same = 0, identities_same = 0;
    for (int round = 0; round < 200; round++) {
        const Bytes msg = New::random(New::randomnum(600));
        CHECK(New::sha256(msg) == old_sha256(msg), "SHA-256 as before");
        CHECK(New::sha512(msg) == old_sha512(msg), "SHA-512 as before");

        const Bytes key = New::random(1 + New::randomnum(100));
        CHECK(New::HMAC(key, msg).digest() == old_hmac(key, msg), "HMAC-SHA256 as before");

        const Bytes ikm = New::random(32);
        const Bytes salt = round % 3 ? New::random(16 + New::randomnum(48)) : Bytes();
        const size_t length = 1 + New::randomnum(128);
        CHECK(New::hkdf(length, ikm, salt) == old_hkdf(length, ikm, salt), "HKDF-SHA256 as before");

        const Bytes iv = New::random(16), block_data = New::random(16 * (1 + New::randomnum(20)));
        const Bytes k128 = New::random(16), k256 = New::random(32);
        CHECK(New::AES_128_CBC::encrypt(block_data, k128, iv) == old_cbc<AES128>(true, k128, iv, block_data), "AES-128-CBC as before");
        CHECK(New::AES_256_CBC::encrypt(block_data, k256, iv) == old_cbc<AES256>(true, k256, iv, block_data), "AES-256-CBC as before");
        CHECK(New::AES_256_CBC::decrypt(block_data, k256, iv) == old_cbc<AES256>(false, k256, iv, block_data), "AES-256-CBC decrypt as before");

        // X25519: a key as the old library generated it (dh1: random, clamped).
        uint8_t old_public[32], old_private[32];
        Curve25519::dh1(old_public, old_private);
        auto x = New::X25519PrivateKey::from_private_bytes(Bytes(old_private, 32));
        if (x->public_key()->public_bytes() == Bytes(old_public, 32)) x25519_same++;
        uint8_t peer_public[32], peer_private[32];
        Curve25519::dh1(peer_public, peer_private);
        uint8_t old_shared[32];
        memcpy(old_shared, peer_public, 32);
        uint8_t f[32];
        memcpy(f, old_private, 32);
        Curve25519::dh2(old_shared, f);
        CHECK(x->exchange(Bytes(peer_public, 32)) == Bytes(old_shared, 32), "X25519 shared secret as before");
        // ...and the other way: a key the new code made, under the old library.
        auto fresh = New::X25519PrivateKey::generate();
        uint8_t fresh_public[32];
        Curve25519::eval(fresh_public, fresh->private_bytes().data(), nullptr);
        CHECK(Bytes(fresh_public, 32) == fresh->public_key()->public_bytes(), "a new key is stored clamped: same under the old library");

        // Ed25519: the seed, its public key, and (deterministic) signatures.
        uint8_t seed[32], ed_public[32], ed_signature[64];
        Ed25519::generatePrivateKey(seed);
        Ed25519::derivePublicKey(ed_public, seed);
        auto e = New::Ed25519PrivateKey::from_private_bytes(Bytes(seed, 32));
        CHECK(e->public_key()->public_bytes() == Bytes(ed_public, 32), "Ed25519 public key as before");
        Ed25519::sign(ed_signature, seed, ed_public, msg.data(), msg.size());
        CHECK(e->sign(msg) == Bytes(ed_signature, 64), "Ed25519 signature as before");
        CHECK(Ed25519::verify(e->sign(msg).data(), ed_public, msg.data(), msg.size()), "the old library verifies the new signature");

        // An identity stored by the old firmware (X25519 key from dh1, then the
        // Ed25519 seed): the same address now.
        const Bytes stored = Bytes(old_private, 32) + Bytes(seed, 32);
        RNS::Identity identity(false);
        identity.load_private_key(stored);
        const Bytes old_address = RNS::Identity::truncated_hash(Bytes(old_public, 32) + Bytes(ed_public, 32));
        if (identity.hash() == old_address) identities_same++;
    }
    CHECK(x25519_same == 200, "X25519 public keys of the old library's keys: all the same");
    CHECK(identities_same == 200, "identities stored by the old firmware keep their address");
    std::printf("test_crypto_old: %d X25519 keys and %d identities compared\n", x25519_same, identities_same);
    return host::report("test_crypto_old");
}
