// Host-side tests for lib/microReticulum/src/NetStamp.h, network stamps as
// RETICULUM_BEHAVIOUR.md §8 describes them.
// Run with tests/host/run.sh (it needs the Crypto library's SHA-256) — no
// board needed.
//
// tests/native/net_stamp_vectors.h holds targets, values, stamps, a path
// request and an announce that Reticulum made (net_stamp_vectors.py make). To
// check the other way, that Reticulum accepts what this code makes at the
// real costs (tests/host/deps.sh fetches the library):
//
//     D=tests/host/.deps
//     c++ -std=c++17 -O2 -Ilib/microReticulum/src -I$D/Crypto -o /tmp/test_net_stamp
//         tests/host/test_net_stamp.cpp $D/Crypto/SHA256.cpp $D/Crypto/Hash.cpp $D/Crypto/Crypto.cpp
//     (one command)
//     /tmp/test_net_stamp --emit | python tests/native/net_stamp_vectors.py check
//
// (a value-25 stamp is some 33 million hashes: a few seconds on a host).

#include <NetStamp.h>
#include "../native/net_stamp_vectors.h"

#include <cstdio>
#include <cstring>
#include <string>

using namespace RNS::NetStamp;

static int failures = 0;

static void check(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static std::string hex(const uint8_t* data, size_t length) {
    static const char* DIGITS = "0123456789abcdef";
    std::string out;
    for (size_t i = 0; i < length; i++) {
        out += DIGITS[data[i] >> 4];
        out += DIGITS[data[i] & 0x0F];
    }
    return out;
}

static std::string sha256_hex(const std::string& first, const std::string& second = "") {
    uint8_t hash[32];
    Sha256::of((const uint8_t*)first.data(), first.size(), (const uint8_t*)second.data(), second.size(), hash);
    return hex(hash, sizeof(hash));
}

static void target_bytes(Cost cost, uint8_t out[32]) {
    uint32_t words[8];
    target_for(cost, words);
    for (int i = 0; i < 8; i++) {
        out[4 * i] = (uint8_t)(words[i] >> 24);
        out[4 * i + 1] = (uint8_t)(words[i] >> 16);
        out[4 * i + 2] = (uint8_t)(words[i] >> 8);
        out[4 * i + 3] = (uint8_t)words[i];
    }
}

static const uint8_t SEED_A[STAMP_LENGTH] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14 };
static const uint8_t SEED_B[STAMP_LENGTH] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0xAA };

// The announce in the vectors: where its parts are in the packet's data.
static const uint8_t* const ANNOUNCE_PUBLIC_KEY = ANNOUNCE_DATA;
static const uint8_t* const ANNOUNCE_NAME_HASH  = ANNOUNCE_DATA + 64;
static const uint8_t* const ANNOUNCE_APP_DATA   = ANNOUNCE_DATA + 64 + 10 + 10 + 64;
static const size_t         ANNOUNCE_APP_LENGTH = sizeof(ANNOUNCE_DATA) - (64 + 10 + 10 + 64);

static void formats_are_reticulums() {
    check(STAMP_LENGTH == 14 && EXT_MARKER == 0xC1 && EXT_FLAGS_NONE == 0x00 && PR_FLAGS_UNSTAMPED == 0xFF, "stamp size, marker and flags");
    check(PR_EXT_LENGTH == 16 && ANNOUNCE_EXT_LENGTH == 18, "extension sizes");
    check(PR_LEGACY_LENGTH == 32 && PR_LENGTH == 48 && PR_STAMPED_LENGTH == 64, "path request sizes");
    check(PR_MATERIAL_LENGTH == 32 && DESTINATION_MATERIAL_LENGTH == 90 && COST_CAP == 25600, "material sizes and the highest cost");
}

static void sha256_matches_the_standard() {
    check(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "SHA-256 of nothing");
    check(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "SHA-256 of abc");
    // 56 bytes: the padding needs a block of its own.
    const std::string two_blocks = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    const char* expected = "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1";
    check(sha256_hex(two_blocks) == expected, "SHA-256 of 56 bytes");
    check(sha256_hex(two_blocks.substr(0, 9), two_blocks.substr(9)) == expected, "SHA-256 of the same in two parts");
    check(sha256_hex(std::string(64, 'a')) == "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb", "SHA-256 of one whole block");
    check(sha256_hex(std::string(100, 'a'), std::string(100, 'a')) == "c2a908d98f5df987ade41b5fce213067efbcc21ef2240212a41e54b5e7c28ae5", "SHA-256 of 200 bytes in two parts");
}

static void mantissas_are_the_ones_every_node_uses() {
    // Reticulum publishes the SHA-256 of its table written as decimal
    // numbers with commas between.
    std::string written;
    for (int i = 0; i < 256; i++) {
        if (i) { written += ","; }
        written += std::to_string((unsigned long long)mantissas()[i]);
    }
    check(sha256_hex(written) == "55ba3ce1df224895b0dfdc102eb4359fc2f5a7efefee68df0cc90c8a8ac24f48", "the mantissa table has Reticulum's digest");
    check(mantissas()[0] == (1ULL << 33), "the first mantissa is 2^33");
}

static void decimal_costs_round_to_the_nearest_256th() {
    for (const auto& vector : COSTS) {
        check(cost(vector.decimal) == vector.cost, ("cost(" + std::to_string(vector.decimal) + ")").c_str());
    }
    check(PR_VALUE == 4045 && PR_COST == 4045 && DESTINATION_VALUE == 6400 && DESTINATION_COST == 6016, "the default costs");
}

static void targets_match_reticulum() {
    for (const auto& vector : TARGETS) {
        uint8_t target[32];
        target_bytes(vector.cost, target);
        check(memcmp(target, vector.target, 32) == 0, ("target for cost " + std::to_string(vector.cost) + "/256").c_str());
    }
    uint8_t target[32], ones[32];
    memset(ones, 0xFF, sizeof(ones));
    target_bytes(0, target);
    check(memcmp(target, ones, 32) == 0, "cost 0 lets every hash pass");
    uint8_t capped[32];
    target_bytes(COST_CAP, target);
    target_bytes(COST_CAP + 5000, capped);
    check(memcmp(target, capped, 32) == 0, "a cost above the cap is the cap");
}

static void hashes_on_and_beside_a_target() {
    for (const auto& vector : HASHES) {
        check(value_of_hash(vector.hash) == vector.value, ("the value of hash " + hex(vector.hash, 8) + "...").c_str());
        check(hash_meets(vector.hash, vector.cost) == vector.meets, ("whether hash " + hex(vector.hash, 8) + "... meets " + std::to_string(vector.cost) + "/256").c_str());
        // A hash meets a cost equal to its value, and none above; but one
        // that is exactly a target is valued 1/256th below that target's cost.
        if (vector.value <= COST_CAP) {
            check(hash_meets(vector.hash, (Cost)vector.value), "a hash meets a cost equal to its value");
        }
        if (vector.value < COST_CAP) {
            uint8_t next_target[32];
            target_bytes((Cost)(vector.value + 1), next_target);
            bool on_a_target = memcmp(vector.hash, next_target, 32) == 0;
            check(hash_meets(vector.hash, (Cost)(vector.value + 1)) == on_a_target, "and one 1/256th higher only when it is exactly that cost's target");
            if (vector.value + 2 <= COST_CAP) {
                check(!hash_meets(vector.hash, (Cost)(vector.value + 2)), "and never one 2/256ths higher");
            }
        }
    }
}

static void reticulum_path_request_stamps_pass() {
    uint8_t material[PR_MATERIAL_LENGTH];
    pr_material(material, PR_DESTINATION, PR_TAG);
    check(hex(material, sizeof(material)) == hex(PR_DESTINATION, 16) + hex(PR_TAG, 16), "path request material is destination then tag");
    for (const auto& vector : PR_STAMPS) {
        uint32_t value = value_of(material, sizeof(material), vector.stamp, STAMP_LENGTH);
        check(value == vector.value, "a path request stamp has the value Reticulum gave it");
        // The value is the highest cost the stamp meets, to the 1/256th.
        check(valid(material, sizeof(material), vector.stamp, STAMP_LENGTH, (Cost)vector.value), "a stamp meets a cost equal to its value");
        check(!valid(material, sizeof(material), vector.stamp, STAMP_LENGTH, (Cost)(vector.value + 1)), "and not one 1/256th higher");
        check(valid(material, sizeof(material), vector.stamp, STAMP_LENGTH, 0), "and any stamp meets cost 0");
    }
}

static void path_requests_parse_by_length() {
    PathRequest request;
    check(parse_path_request(PR_STAMPED, PR_STAMPED_LENGTH, request), "a 64-byte path request parses");
    check(request.destination == PR_STAMPED && request.transport_id == PR_STAMPED + 16
          && request.tag == PR_STAMPED + 32 && request.ext == PR_STAMPED + 48, "into destination, transport id, tag and extension");
    check(memcmp(request.destination, PR_DESTINATION, 16) == 0 && memcmp(request.transport_id, PR_TRANSPORT_ID, 16) == 0
          && memcmp(request.tag, PR_TAG, 16) == 0, "which are the ones Reticulum put in");
    check(pr_ext_has_stamp(request.ext) && !pr_is_unstamped(request.ext), "its extension holds a stamp");
    check(pr_stamp_valid(request.destination, request.tag, request.ext, PR_COST), "that meets the default cost");
    check(!pr_stamp_valid(request.destination, request.tag, request.ext, cost(40)), "and not a cost of 40");
    check(!pr_stamp_valid(PR_TRANSPORT_ID, request.tag, request.ext, PR_COST), "nor the default cost for another destination");
    check(!pr_stamp_valid(request.destination, PR_DESTINATION, request.ext, PR_COST), "or another tag");

    check(parse_path_request(PR_STAMPED, PR_LENGTH, request), "a 48-byte path request parses");
    check(request.destination == PR_STAMPED && request.transport_id == PR_STAMPED + 16
          && request.tag == PR_STAMPED + 32 && request.ext == nullptr, "into destination, transport id and tag");
    check(!pr_ext_has_stamp(request.ext) && pr_is_unstamped(request.ext), "with no stamp");
    check(!pr_stamp_valid(request.destination, request.tag, request.ext, 0), "so none that is valid, at any cost");

    check(parse_path_request(PR_STAMPED, PR_LEGACY_LENGTH, request), "a 32-byte path request parses");
    check(request.destination == PR_STAMPED && request.transport_id == nullptr
          && request.tag == PR_STAMPED + 16 && request.ext == nullptr, "into destination and tag");

    for (size_t length : { 0, 15, 16, 17, 31, 33, 47, 49, 63, 65, 80 }) {
        check(!parse_path_request(PR_STAMPED, length, request), "no other length parses");
        check(request.destination == nullptr && request.tag == nullptr, "and nothing is left pointing into it");
    }
}

static void path_request_extensions_are_told_apart() {
    uint8_t ext[PR_EXT_LENGTH];
    write_pr_ext(ext, PR_STAMPS[2].stamp);
    check(memcmp(ext, PR_STAMPED + 48, PR_EXT_LENGTH) == 0, "an extension written around Reticulum's stamp is Reticulum's extension");

    // What a stamping node puts on a request it passes on for one that
    // doesn't stamp: the flags 0xFF and a stamp of zeros.
    uint8_t unstamped[PR_EXT_LENGTH] = { 0xC1, 0xFF };
    check(!pr_ext_has_stamp(unstamped) && pr_is_unstamped(unstamped), "an extension marked unstamped is unstamped");
    check(!pr_stamp_valid(PR_DESTINATION, PR_TAG, unstamped, PR_COST), "and its zeros are not a valid stamp");

    // Something else in the extension's place: not ours to stamp over.
    uint8_t unknown[PR_EXT_LENGTH] = { 0x92, 0x00 };
    check(!pr_ext_has_stamp(unknown) && !pr_is_unstamped(unknown), "an extension without the marker is neither stamped nor unstamped");
    check(!pr_stamp_valid(PR_DESTINATION, PR_TAG, unknown, 0), "and never valid");

    uint8_t later_flags[PR_EXT_LENGTH] = { EXT_MARKER, 0x01 };
    check(pr_ext_has_stamp(later_flags) && !pr_is_unstamped(later_flags), "other flags leave it a stamp");
}

static void reticulum_announce_reads_back() {
    const uint8_t* stamp = nullptr;
    Cost link_cost = 0;
    check(find_announce_ext(ANNOUNCE_APP_DATA, ANNOUNCE_APP_LENGTH, stamp, link_cost), "the announce's app data ends in an extension");
    check(stamp == ANNOUNCE_APP_DATA + ANNOUNCE_APP_LENGTH - ANNOUNCE_EXT_LENGTH + 2, "its stamp follows the marker and the flags");
    check(link_cost == ANNOUNCE_LINK_COST, "its link cost is the one Reticulum announced");
    check(ANNOUNCE_APP_LENGTH - ANNOUNCE_EXT_LENGTH == 6 && memcmp(ANNOUNCE_APP_DATA, "RTNode", 6) == 0, "the app's own data comes before it");

    uint8_t material[DESTINATION_MATERIAL_LENGTH];
    destination_material(material, ANNOUNCE_DESTINATION, ANNOUNCE_PUBLIC_KEY, ANNOUNCE_NAME_HASH);
    check(sizeof(material) == 90, "announce stamp material is 90 bytes");
    check(value_of(material, sizeof(material), stamp, STAMP_LENGTH) == ANNOUNCE_STAMP_VALUE, "the stamp has the value Reticulum gave it");
    check(valid(material, sizeof(material), stamp, STAMP_LENGTH, cost(12.25)), "and meets the cost it was made for");
    check(!valid(material, sizeof(material), stamp, STAMP_LENGTH, (Cost)(ANNOUNCE_STAMP_VALUE + 1)), "and none above its value");

    uint8_t ext[ANNOUNCE_EXT_LENGTH];
    write_announce_ext(ext, stamp, link_cost);
    check(memcmp(ext, ANNOUNCE_APP_DATA + ANNOUNCE_APP_LENGTH - ANNOUNCE_EXT_LENGTH, ANNOUNCE_EXT_LENGTH) == 0, "an extension written from its parts is Reticulum's, byte for byte");
}

static void announce_extensions_are_written_and_refused() {
    uint8_t ext[ANNOUNCE_EXT_LENGTH];
    write_announce_ext(ext, SEED_A, cost(12.5));
    check(ext[0] == 0xC1 && ext[1] == 0x00 && memcmp(ext + 2, SEED_A, 14) == 0, "marker, flags, stamp");
    check(ext[16] == 0x80 && ext[17] == 0x0C, "then the link cost: its 1/256ths, its whole part");
    write_announce_ext(ext, SEED_A, 0);
    check(ext[16] == 0 && ext[17] == 0, "a link cost of 0 is two zero bytes");
    write_announce_ext(ext, SEED_A, 60000);
    check(ext[16] == 0 && ext[17] == 100, "a link cost above the cap is written as the cap");

    const uint8_t* stamp = nullptr;
    Cost link_cost = 0;
    uint8_t app_data[4 + ANNOUNCE_EXT_LENGTH] = { 'a', 'p', 'p', '!' };
    write_announce_ext(app_data + 4, SEED_A, cost(3.25));
    check(find_announce_ext(app_data, sizeof(app_data), stamp, link_cost) && stamp == app_data + 6 && link_cost == 832, "an extension after app data is found");
    check(find_announce_ext(app_data + 4, ANNOUNCE_EXT_LENGTH, stamp, link_cost), "and one that is all the app data");
    check(!find_announce_ext(app_data + 5, ANNOUNCE_EXT_LENGTH - 1, stamp, link_cost), "app data shorter than an extension has none");
    check(!find_announce_ext(nullptr, 0, stamp, link_cost), "nor has no app data");
    app_data[4] = 0xC0;
    check(!find_announce_ext(app_data, sizeof(app_data), stamp, link_cost), "nor app data without the marker in place");
    app_data[4] = EXT_MARKER;
    app_data[sizeof(app_data) - 1] |= 0x80;  // the whole part is still 3
    check(!find_announce_ext(app_data, sizeof(app_data), stamp, link_cost), "a set top bit in the last byte is a format this node does not read");
    app_data[sizeof(app_data) - 1] = 100;
    app_data[sizeof(app_data) - 2] = 1;
    check(!find_announce_ext(app_data, sizeof(app_data), stamp, link_cost), "nor a link cost above the cap");
    app_data[sizeof(app_data) - 2] = 0;
    check(find_announce_ext(app_data, sizeof(app_data), stamp, link_cost) && link_cost == COST_CAP, "the cap itself is read");
}

static void announces_are_checked_whole() {
    // Reticulum made the vector's stamp for 12.25; its value is a little more.
    const Cost made_for = cost(12.25);
    check(announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, sizeof(ANNOUNCE_DATA), false, made_for), "Reticulum's announce passes at the cost its stamp was made for");
    check(announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, sizeof(ANNOUNCE_DATA), false, (Cost)ANNOUNCE_STAMP_VALUE), "and at its stamp's value");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, sizeof(ANNOUNCE_DATA), false, (Cost)(ANNOUNCE_STAMP_VALUE + 1)), "and at nothing above");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, sizeof(ANNOUNCE_DATA), false, DESTINATION_COST), "so not at the cost announces must meet by default");
    check(!announce_stamp_valid(PR_DESTINATION, ANNOUNCE_DATA, sizeof(ANNOUNCE_DATA), false, made_for), "nor under another destination hash");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, sizeof(ANNOUNCE_DATA) - ANNOUNCE_EXT_LENGTH, false, 0), "the same announce without its extension has no stamp, whatever the cost");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, 64 + 10 + 10 + 64, false, 0), "nor has one without app data");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, ANNOUNCE_DATA, 100, false, 0), "nor one cut short");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, nullptr, 0, false, 0), "nor none at all");

    uint8_t changed[sizeof(ANNOUNCE_DATA)];
    memcpy(changed, ANNOUNCE_DATA, sizeof(changed));
    changed[3] ^= 0x01;  // in the public key
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, changed, sizeof(changed), false, made_for), "a changed public key spoils the stamp");
    memcpy(changed, ANNOUNCE_DATA, sizeof(changed));
    changed[64 + 2] ^= 0x01;  // in the name hash
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, changed, sizeof(changed), false, made_for), "and so does a changed name hash");
    memcpy(changed, ANNOUNCE_DATA, sizeof(changed));
    changed[64 + 10 + 4] ^= 0x01;  // in the random hash
    changed[64 + 10 + 10 + 64 + 1] ^= 0x01;  // in the app's own data
    check(announce_stamp_valid(ANNOUNCE_DESTINATION, changed, sizeof(changed), false, made_for), "the random hash and the app's data are not what the stamp is over");

    // The same announce with a ratchet: 32 more bytes before the signature.
    uint8_t ratcheted[sizeof(ANNOUNCE_DATA) + 32];
    const size_t ratchet_at = 64 + 10 + 10;
    memcpy(ratcheted, ANNOUNCE_DATA, ratchet_at);
    memset(ratcheted + ratchet_at, 0x5A, 32);
    memcpy(ratcheted + ratchet_at + 32, ANNOUNCE_DATA + ratchet_at, sizeof(ANNOUNCE_DATA) - ratchet_at);
    check(announce_stamp_valid(ANNOUNCE_DESTINATION, ratcheted, sizeof(ratcheted), true, made_for), "an announce with a ratchet is checked the same");
    check(!announce_stamp_valid(ANNOUNCE_DESTINATION, ratcheted, 64 + 10 + 10 + 32 + 64 - 1, true, 0), "and needs its signature to be all there");

    // An extension has to lie in the app data: 18 bytes that end the packet
    // but begin in the signature are not one, with or without a ratchet.
    uint8_t short_app_data[64 + 10 + 10 + 32 + 64 + ANNOUNCE_EXT_LENGTH - 1];
    for (int ratchet = 0; ratchet <= 1; ratchet++) {
        const size_t length = sizeof(short_app_data) - (ratchet ? 0 : 32);
        memset(short_app_data, 0x11, sizeof(short_app_data));
        write_announce_ext(short_app_data + length - ANNOUNCE_EXT_LENGTH, SEED_A, 0);
        check(!announce_stamp_valid(ANNOUNCE_DESTINATION, short_app_data, length, ratchet == 1, 0), "an extension that begins in the signature is not read");
        check(announce_stamp_valid(ANNOUNCE_DESTINATION, short_app_data, length, ratchet == 0, 0) == (ratchet == 1),
              "(the same bytes without a ratchet would hold one: any stamp meets cost 0)");
    }
}

static void search_finds_valid_stamps() {
    uint8_t material[PR_MATERIAL_LENGTH];
    pr_material(material, PR_DESTINATION, PR_TAG);

    Search search;
    check(!search.running() && !search.found() && !search.run(10), "a search not begun finds nothing");
    check(search.begin(material, sizeof(material), cost(12.5), SEED_A), "a search over path request material begins");
    check(search.running() && !search.found() && search.tried() == 0, "and is running");
    uint64_t passes = 0;
    while (!search.run(64)) { passes++; }
    check(search.found() && !search.running(), "it finds a stamp, a few candidates at a time");
    check(search.tried() > passes * 64 && search.tried() <= (passes + 1) * 64, "counting every candidate it tried");
    check(valid(material, sizeof(material), search.stamp(), STAMP_LENGTH, cost(12.5)), "the stamp meets the cost");
    check(value_of(material, sizeof(material), search.stamp(), STAMP_LENGTH) >= cost(12.5), "its value is at least the cost");
    check(memcmp(search.stamp() + 8, SEED_A + 8, 6) == 0, "the search counts in the first 8 bytes and keeps the seed's last 6");
    uint8_t first[STAMP_LENGTH];
    memcpy(first, search.stamp(), STAMP_LENGTH);
    uint64_t tried = search.tried();
    check(search.run(1000) && search.tried() == tried && memcmp(first, search.stamp(), STAMP_LENGTH) == 0, "running on after it is found changes nothing");

    check(search.begin(material, sizeof(material), cost(12.5), SEED_B), "a search from another seed begins");
    while (!search.run(4096)) {}
    check(memcmp(first, search.stamp(), STAMP_LENGTH) != 0, "and finds another stamp");
    check(valid(material, sizeof(material), search.stamp(), STAMP_LENGTH, cost(12.5)), "that meets the cost too, the count having carried past 0xFF");

    // 90 bytes: one whole block hashed once, the rest with each candidate.
    uint8_t announce_material[DESTINATION_MATERIAL_LENGTH];
    destination_material(announce_material, ANNOUNCE_DESTINATION, ANNOUNCE_PUBLIC_KEY, ANNOUNCE_NAME_HASH);
    check(search.begin(announce_material, sizeof(announce_material), cost(13.75), SEED_A), "a search over announce material begins");
    while (!search.run(4096)) {}
    check(valid(announce_material, sizeof(announce_material), search.stamp(), STAMP_LENGTH, cost(13.75)), "and finds a stamp that meets the cost");

    search.begin(material, sizeof(material), cost(60), SEED_A);
    check(!search.run(1000) && search.running() && search.tried() == 1000, "a search that has not found one yet says so");
    search.stop();
    check(!search.running() && !search.found() && !search.run(1000), "and can be stopped");

    // Every material length up to the longest a search takes (an announce's,
    // with room to spare): each candidate is hashed whole, so any length up
    // to that, over one block or two, gives a valid stamp.
    uint8_t long_material[200];
    for (size_t i = 0; i < sizeof(long_material); i++) { long_material[i] = (uint8_t)(i * 7); }
    for (size_t length = 0; length <= sizeof(long_material); length++) {
        bool fits = length <= Search::MATERIAL_MAX;
        bool began = search.begin(long_material, length, cost(6), SEED_A);
        check(began == fits, "a search begins for any material up to MATERIAL_MAX");
        if (began) {
            while (!search.run(4096)) {}
            check(valid(long_material, length, search.stamp(), STAMP_LENGTH, cost(6)), "and its stamp is valid for material of that length");
        }
    }
}

// A path request and an announce extension this code stamped at the real
// values (--emit prints them again, from the same destination, tag and
// material), which rns 1.6.1 accepted (net_stamp_vectors.py check).
static const uint8_t MADE_HERE_REQUEST[PR_STAMPED_LENGTH] = {
    0x6b, 0x9f, 0x66, 0x01, 0x4d, 0x98, 0x53, 0xfa, 0xab, 0x22, 0x0f, 0xba, 0x47, 0xd0, 0x27, 0x61,
    0x45, 0x45, 0x08, 0x57, 0xab, 0x29, 0x43, 0xcf, 0x4d, 0x12, 0xf6, 0xc2, 0x06, 0x4f, 0x5a, 0xb4,
    0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6, 0x07, 0x18, 0x29, 0x3a, 0x4b, 0x5c, 0x6d, 0x7e, 0x8f, 0x90,
    0xc1, 0x00, 0xa6, 0xfc, 0x4e, 0x6f, 0x64, 0x65, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x16, 0x01,
};
static const uint8_t MADE_HERE_ANNOUNCE_MATERIAL[DESTINATION_MATERIAL_LENGTH] = {
    0x95, 0x4d, 0xd8, 0x40, 0x36, 0xd3, 0x31, 0x06, 0x42, 0xdb, 0xe2, 0xe4, 0x35, 0xb3, 0x11, 0x20,
    0xab, 0xe8, 0x13, 0x79, 0x1f, 0x20, 0x28, 0xa2, 0x4b, 0xf6, 0x1f, 0x1c, 0x25, 0x14, 0x07, 0x67,
    0xd5, 0x0c, 0x47, 0x49, 0xa8, 0x5b, 0xe6, 0x6b, 0x43, 0xec, 0x37, 0xef, 0xe2, 0x6d, 0xc9, 0x2e,
    0x6a, 0x2b, 0x6b, 0xdf, 0xb3, 0x64, 0xcb, 0x44, 0xc8, 0x07, 0x63, 0x22, 0x80, 0x8e, 0xf8, 0x71,
    0x81, 0xdc, 0xe0, 0x60, 0x5d, 0x23, 0xe2, 0x3e, 0xec, 0x1d, 0x10, 0x5a, 0x18, 0x54, 0xd6, 0x58,
    0x7e, 0x1f, 0xa2, 0x0f, 0x18, 0xd4, 0x77, 0x65, 0x99, 0xd5,
};
static const uint8_t MADE_HERE_ANNOUNCE_EXT[ANNOUNCE_EXT_LENGTH] = {
    0xc1, 0x00, 0x3e, 0xd1, 0x28, 0x70, 0x64, 0x65, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x16, 0x01,
    0x80, 0x0c,
};

// Prints a path request and an announce extension stamped here at the real
// values, for net_stamp_vectors.py check.
static void emit() {
    static const uint8_t SEED[STAMP_LENGTH] = { 0x52, 0x54, 0x4E, 0x6F, 0x64, 0x65, 0, 0, 0, 0, 0, 0, 0x16, 0x01 };
    uint8_t material[PR_MATERIAL_LENGTH];
    pr_material(material, MADE_HERE_REQUEST, MADE_HERE_REQUEST + 32);
    Search search;
    search.begin(material, sizeof(material), PR_VALUE, SEED);
    while (!search.run(1 << 16)) {}
    uint8_t request[PR_STAMPED_LENGTH];
    memcpy(request, MADE_HERE_REQUEST, PR_LENGTH);
    write_pr_ext(request + 48, search.stamp());
    uint32_t value = value_of(material, sizeof(material), search.stamp(), STAMP_LENGTH);
    std::printf("path_request %s\n", hex(request, sizeof(request)).c_str());
    std::printf("path_request_value %08x\n", (unsigned)value);
    std::fprintf(stderr, "path request stamp: value %u/256 after %llu candidates\n", (unsigned)value, (unsigned long long)search.tried());

    const uint8_t* announce_material = MADE_HERE_ANNOUNCE_MATERIAL;
    search.begin(announce_material, DESTINATION_MATERIAL_LENGTH, DESTINATION_VALUE, SEED);
    while (!search.run(1 << 16)) {}
    uint8_t ext[ANNOUNCE_EXT_LENGTH];
    const Cost link_cost = cost(12.5);
    write_announce_ext(ext, search.stamp(), link_cost);
    value = value_of(announce_material, DESTINATION_MATERIAL_LENGTH, search.stamp(), STAMP_LENGTH);
    std::printf("announce_material %s\n", hex(announce_material, DESTINATION_MATERIAL_LENGTH).c_str());
    std::printf("announce_ext %s\n", hex(ext, sizeof(ext)).c_str());
    std::printf("announce_value %08x\n", (unsigned)value);
    std::printf("announce_link_cost %04x\n", (unsigned)link_cost);
    std::fprintf(stderr, "announce stamp: value %u/256 after %llu candidates\n", (unsigned)value, (unsigned long long)search.tried());
}

static void stamps_made_here_still_pass() {
    PathRequest request;
    check(parse_path_request(MADE_HERE_REQUEST, sizeof(MADE_HERE_REQUEST), request) && pr_stamp_valid(request.destination, request.tag, request.ext, PR_COST),
          "the path request stamped here meets the default cost");

    const uint8_t* stamp = nullptr;
    Cost link_cost = 0;
    check(find_announce_ext(MADE_HERE_ANNOUNCE_EXT, sizeof(MADE_HERE_ANNOUNCE_EXT), stamp, link_cost) && link_cost == cost(12.5), "the announce extension made here reads back");
    check(valid(MADE_HERE_ANNOUNCE_MATERIAL, DESTINATION_MATERIAL_LENGTH, stamp, STAMP_LENGTH, DESTINATION_VALUE), "its stamp meets the value announces are made for");
    check(valid(MADE_HERE_ANNOUNCE_MATERIAL, DESTINATION_MATERIAL_LENGTH, stamp, STAMP_LENGTH, DESTINATION_COST), "and the cost announces must meet");
}

int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--emit") == 0) {
        emit();
        return 0;
    }
    formats_are_reticulums();
    sha256_matches_the_standard();
    mantissas_are_the_ones_every_node_uses();
    decimal_costs_round_to_the_nearest_256th();
    targets_match_reticulum();
    hashes_on_and_beside_a_target();
    reticulum_path_request_stamps_pass();
    path_requests_parse_by_length();
    path_request_extensions_are_told_apart();
    reticulum_announce_reads_back();
    announce_extensions_are_written_and_refused();
    announces_are_checked_whole();
    search_finds_valid_stamps();
    stamps_made_here_still_pass();
    if (failures == 0) { std::printf("test_net_stamp: all passed\n"); }
    return failures == 0 ? 0 : 1;
}
