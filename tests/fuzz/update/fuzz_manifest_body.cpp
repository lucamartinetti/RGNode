// A manifest's body, read as fields: anything at all, under a good
// signature (the harness signs it), as a faulty tool with the release key
// might write it. Whatever is read must stay inside the manifest's bytes
// and agree with itself. (tests/fuzz/run.sh)
#include "../../../FwBundle.h"

#include <cstdlib>
#include <vector>

using namespace FwBundle;

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
    static uint8_t keys[1][PUBLIC_KEY_LENGTH];
    static uint8_t secret[crypto_sign_ed25519_SECRETKEYBYTES];
    static bool ready = false;
    if (!ready) {
        if (sodium_init() < 0) { abort(); }
        uint8_t seed[crypto_sign_ed25519_SEEDBYTES];
        for (size_t i = 0; i < sizeof(seed); i++) { seed[i] = (uint8_t)i; }
        crypto_sign_ed25519_seed_keypair(keys[0], secret, seed);
        ready = true;
    }
    if (size == 0 || size > 6000) { return 0; }

    // The list of three around the body: the body, the key's id, the signature.
    uint8_t signed_bytes[SIGN_CONTEXT_LENGTH + HASH_LENGTH];
    memcpy(signed_bytes, SIGN_CONTEXT, SIGN_CONTEXT_LENGTH);
    sha256(data, size, signed_bytes + SIGN_CONTEXT_LENGTH);
    uint8_t signature[SIGNATURE_LENGTH];
    crypto_sign_ed25519_detached(signature, nullptr, signed_bytes, sizeof(signed_bytes), secret);
    uint8_t id[KEY_ID_LENGTH];
    key_id(keys[0], id);

    std::vector<uint8_t> manifest(size + 100);
    LxmfLite::Writer w(manifest.data(), manifest.size());
    w.array(3);
    w.bin(data, size);
    w.bin(id, sizeof(id));
    w.bin(signature, sizeof(signature));
    if (!w.ok()) { abort(); }
    manifest.resize(w.size());

    Manifest m;
    if (read_manifest(manifest.data(), manifest.size(), keys, 1, m) == Verdict::Good) {
        if (m.sequence == 0 || m.image_size == 0 || m.payload_size == 0 || m.blocks != blocks_of(m.payload_size)) { abort(); }
        if (m.block_hashes < manifest.data() || m.block_hashes + (size_t)m.blocks * BLOCK_HASH_LENGTH > manifest.data() + manifest.size()) { abort(); }
        if (strnlen(m.board, BOARD_MAX + 1) > BOARD_MAX || strnlen(m.label, LABEL_MAX + 1) > LABEL_MAX || m.board[0] == '\0') { abort(); }
        if (m.delta != (m.base_size != 0)) { abort(); }
        // Every block hash can be read.
        uint8_t sum = 0;
        for (size_t i = 0; i < (size_t)m.blocks * BLOCK_HASH_LENGTH; i++) { sum ^= m.block_hashes[i]; }
        (void)sum;
    }
    return 0;
}
