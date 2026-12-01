// Token (Reticulum's modified Fernet) and PKCS7: a token with a valid HMAC
// but no ciphertext decrypted to an empty buffer whose last byte was then
// read through a null pointer, a fault no catch stops. Malformed tokens must
// throw (callers catch); good ones must still round-trip, including empty
// plaintext.
#include "harness.h"
#include <Cryptography/Token.h>
#include <Cryptography/PKCS7.h>
#include <Cryptography/HMAC.h>
#include <Cryptography/Random.h>

using RNS::Bytes;
using namespace RNS::Cryptography;

// A token with a correct HMAC around whatever ciphertext we choose.
static Bytes signed_token(const Bytes& key, const Bytes& ciphertext) {
    Bytes signing = key.left(32);
    Bytes body = random(16) + ciphertext;
    return body + Bytes(HMAC::generate(signing, body)->digest());
}

static bool decrypt_throws(Token& token, const Bytes& data) {
    try { token.decrypt(data); } catch (std::exception&) { return true; }
    return false;
}

int main() {
    Bytes key = Token::generate_key();
    Token token(key);

    CHECK(token.decrypt(token.encrypt(Bytes("hello"))) == Bytes("hello"), "round trip");
    Bytes empty_plain = token.decrypt(token.encrypt(Bytes()));
    CHECK(empty_plain.size() == 0, "empty plaintext round-trips");
    CHECK(token.encrypt(Bytes()).size() == 64, "an empty plaintext still makes one block");

    CHECK(decrypt_throws(token, signed_token(key, Bytes())), "no ciphertext: throws, no fault");
    CHECK(decrypt_throws(token, signed_token(key, random(5))), "partial block: throws");
    CHECK(decrypt_throws(token, signed_token(key, random(17))), "block and a bit: throws");
    CHECK(decrypt_throws(token, random(40)), "too short: throws");
    Bytes good = token.encrypt(Bytes("x"));
    ((uint8_t*)good.data())[20] ^= 1;
    CHECK(decrypt_throws(token, good), "tampered: throws");

    bool threw = false;
    try { PKCS7::unpad(Bytes()); } catch (std::exception&) { threw = true; }
    CHECK(threw, "PKCS7 unpad of nothing throws");
    threw = false;
    try { PKCS7::unpad(random(7)); } catch (std::exception&) { threw = true; }
    CHECK(threw, "PKCS7 unpad of a partial block throws");
    CHECK(PKCS7::unpad(PKCS7::pad(Bytes("abc"))) == Bytes("abc"), "PKCS7 round trip");

    // Through an identity, as a node decrypts a packet to its destinations.
    RNS::Identity identity;
    CHECK(identity.decrypt(identity.encrypt(Bytes("for me"))) == Bytes("for me"), "identity round trip");
    Bytes short_token = identity.get_public_key().left(32) + random(48);
    CHECK(!identity.decrypt(short_token), "identity: a short token gives nothing");

    return host::report("test_token");
}
