// Host-side tests for FwAddressMap.h: the address map of an address-aware
// firmware difference, and the rule a node rewrites its image by. Run with
// tests/native/run.sh — no board needed.
//
// The rule has to give, byte for byte, what tools/rgnode_bundle.py gives:
// the patch that follows a map was made against the tool's result. The
// chunks and what they are rewritten to are the tool's (fw_vectors.h).
//
//   fw_vectors.py chunks 20000 | test_fw_address_map --check
// has the tool make random maps and chunks, and this code rewrite every one
// of them to the same bytes.
//
// build-libs: -lsodium
// build-flags: -fsanitize=address,undefined -fno-sanitize-recover=all

#include "../../FwAddressMap.h"
#include "../../FwBundle.h"
#include "fw_vectors.h"

#include <cstdio>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace FwAddressMap;

static int failures = 0;

static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

// xorshift32, as in fw_vectors.py.
static std::vector<uint8_t> generate(uint32_t seed, size_t length) {
    std::vector<uint8_t> out;
    uint32_t state = seed;
    while (out.size() < length) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        for (int i = 0; i < 4; i++) { out.push_back((uint8_t)(state >> (8 * i))); }
    }
    out.resize(length);
    return out;
}

static void put16(std::vector<uint8_t>& bytes, size_t at, uint16_t value) {
    bytes[at] = (uint8_t)value;
    bytes[at + 1] = (uint8_t)(value >> 8);
}
static void put32(std::vector<uint8_t>& bytes, size_t at, uint32_t value) { put_le32(bytes.data() + at, value); }

// A map of 2 regions, 2 ranges and 3 moves for an image of 1000 bytes.
static std::vector<uint8_t> good_map() {
    std::vector<uint8_t> m(HEAD_SIZE + 2 * 16 + 2 * 8 + 3 * 8, 0);
    memcpy(m.data(), "RGA\x01", 4);
    put16(m, 4, 2);
    put16(m, 6, 2);
    put16(m, 8, 3);
    size_t at = HEAD_SIZE;
    const uint32_t regions[2][4] = { { 24, 400, 0x3C000020UL, KIND_WORDS }, { 432, 500, 0x42000020UL, KIND_CODE } };
    for (const auto& r : regions) { for (uint32_t v : r) { put32(m, at, v); at += 4; } }
    const uint32_t ranges[2][2] = { { 0x3C000020UL, 0x3C0001B0UL }, { 0x42000020UL, 0x42000214UL } };
    for (const auto& r : ranges) { for (uint32_t v : r) { put32(m, at, v); at += 4; } }
    const uint32_t moves[3][2] = { { 0x3C000100UL, 16 }, { 0x42000020UL, (uint32_t)-8 }, { 0x42000100UL, 0 } };
    for (const auto& r : moves) { for (uint32_t v : r) { put32(m, at, v); at += 4; } }
    return m;
}

static void test_reading_a_map() {
    const std::vector<uint8_t> good = good_map();
    Map map;
    check(!map.loaded(), "a map is not loaded before it is");
    check(size_from_head(good.data()) == good.size(), "the size of a map, from its head");
    check(map.load(good.data(), good.size(), 1000) && map.loaded() && map.regions() == 2, "a good map is taken");
    const Region second = map.region(1);
    check(second.offset == 432 && second.size == 500 && second.address == 0x42000020UL && second.kind == KIND_CODE, "a region, as written");

    // How far things moved: the last move at or before the address.
    check(map.shift(0) == 0 && map.shift(0x3C0000FFUL) == 0, "nothing moved before the first move");
    check(map.shift(0x3C000100UL) == 16 && map.shift(0x3FFFFFFFUL) == 16 && map.shift(0x4200001FUL) == 16, "a move holds until the next");
    check(map.shift(0x42000020UL) == -8 && map.shift(0x420000FFUL) == -8, "a move backwards");
    check(map.shift(0x42000100UL) == 0 && map.shift(0xFFFFFFFFUL) == 0, "the last move holds to the end");

    check(!map.is_address(0x3C00001FUL) && map.is_address(0x3C000020UL) && map.is_address(0x3C0001AFUL) && !map.is_address(0x3C0001B0UL),
          "a range takes its low end and not its high end");
    check(map.is_address(0x42000100UL) && !map.is_address(0) && !map.is_address(0xFFFFFFFFUL), "values in no range are not addresses");

    // Which region a byte of the image is in.
    uint32_t next = 0;
    check(map.region_of(0, next) == -1 && next == 24, "before the first region: where it starts");
    check(map.region_of(24, next) == 0 && map.region_of(423, next) == 0, "inside the first region");
    check(map.region_of(424, next) == -1 && next == 432, "between two regions: where the next starts");
    check(map.region_of(432, next) == 1 && map.region_of(931, next) == 1, "inside the last region");
    check(map.region_of(932, next) == -1 && next == 0xFFFFFFFFUL, "behind the last region: no next one");

    // Maps that are not in order are not taken.
    struct Change { const char* what; size_t at; uint32_t value; bool sixteen; };
    const size_t regions_at = HEAD_SIZE, ranges_at = regions_at + 32, moves_at = ranges_at + 16;
    const Change changes[] = {
        { "another magic", 0, 0x02414752UL, false },
        { "a reserved field that is not 0", 10, 1, true },
        { "more regions than its size holds", 4, 3, true },
        { "fewer moves than its size holds", 8, 2, true },
        { "a region that starts before the one in front of it ends", regions_at + 16, 423, false },
        { "an empty region", regions_at + 4, 0, false },
        { "a region that ends past the image", regions_at + 16 + 4, 569, false },
        { "a region larger than the image", regions_at + 16 + 4, 0xFFFFFFF0UL, false },
        { "a region of a kind not known", regions_at + 12, 2, false },
        { "an empty range", ranges_at + 4, 0x3C000020UL, false },
        { "a range the wrong way round", ranges_at + 8, 0x42000300UL, false },
        { "two moves at one address", moves_at + 8, 0x3C000100UL, false },
        { "moves not in order", moves_at + 16, 0x42000000UL, false },
    };
    for (const Change& change : changes) {
        std::vector<uint8_t> bad = good;
        if (change.sixteen) { put16(bad, change.at, (uint16_t)change.value); } else { put32(bad, change.at, change.value); }
        Map other;
        check(!other.load(bad.data(), bad.size(), 1000) && !other.loaded(), std::string(change.what) + ": not taken");
    }
    Map other;
    check(!other.load(good.data(), good.size() - 1, 1000), "a map cut short: not taken");
    check(!other.load(good.data(), good.size(), 931), "a map for a larger image: not taken");
    check(other.load(good.data(), good.size(), 932), "a map whose last region ends with the image is taken");
    check(!other.load(nullptr, good.size(), 1000), "no map: not taken");

    // The largest map there is, and one count more of each kind.
    std::vector<uint8_t> head(HEAD_SIZE, 0);
    memcpy(head.data(), "RGA\x01", 4);
    put16(head, 4, REGIONS_MAX);
    put16(head, 6, RANGES_MAX);
    put16(head, 8, MOVES_MAX);
    check(size_from_head(head.data()) == SIZE_MAX_ALL, "the largest map");
    for (size_t at = 4; at <= 8; at += 2) {
        std::vector<uint8_t> more = head;
        put16(more, at, (uint16_t)((more[at] | (more[at + 1] << 8)) + 1));
        check(size_from_head(more.data()) == 0, "a count over the limit: no map");
    }
    // An empty map is a map: nothing is a region, nothing an address, nothing moved.
    std::vector<uint8_t> empty(HEAD_SIZE, 0);
    memcpy(empty.data(), "RGA\x01", 4);
    check(other.load(empty.data(), empty.size(), 1000) && other.shift(0x42000000UL) == 0 && !other.is_address(0x42000000UL) &&
          other.region_of(0, next) == -1 && next == 0xFFFFFFFFUL, "an empty map");
}

// The node's rule against the tool's, on the tool's chunks.
static void test_rewriting() {
    for (const FwvChunk& chunk : FWV_CHUNKS) {
        Map map;
        // Any image size: the chunks' maps name one region from 0, of 4096 bytes.
        check(map.load(chunk.map, chunk.map_length, 4096), std::string(chunk.name) + ": the map is taken");
        std::vector<uint8_t> data = chunk.source == 0
            ? std::vector<uint8_t>(FWV_CHUNK_BYTES + chunk.offset, FWV_CHUNK_BYTES + chunk.offset + chunk.length)
            : generate(chunk.source, chunk.length);
        // The bytes lie at the end of a buffer of their own, so that a read or
        // a write past them is one the sanitizer sees.
        std::vector<uint8_t> exact(data.begin(), data.end());
        std::vector<uint8_t> taken(CHUNK / 8, 0xAA);
        map.rewrite_chunk(exact.data(), exact.size(), chunk.address, chunk.kind, taken.data());
        uint8_t hash[FwBundle::HASH_LENGTH];
        FwBundle::sha256(exact.data(), exact.size(), hash);
        check(memcmp(hash, chunk.hash, sizeof(hash)) == 0, std::string(chunk.name) + ": rewritten as the tool rewrites it");
    }
    // A chunk larger than a chunk is left alone.
    Map map;
    map.load(FWV_CHUNKS[0].map, FWV_CHUNKS[0].map_length, 4096);
    std::vector<uint8_t> large = generate(5, CHUNK + 4), before = large;
    std::vector<uint8_t> taken(CHUNK / 8, 0);
    map.rewrite_chunk(large.data(), large.size(), 0x42010000UL, KIND_CODE, taken.data());
    check(large == before, "more than a chunk is not rewritten");
}

static bool from_hex(const std::string& text, std::vector<uint8_t>& out) {
    out.clear();
    if (text == "-") { return true; }
    if (text.size() % 2 != 0) { return false; }
    for (size_t i = 0; i < text.size(); i += 2) {
        unsigned value = 0;
        if (std::sscanf(text.c_str() + i, "%2x", &value) != 1) { return false; }
        out.push_back((uint8_t)value);
    }
    return true;
}

// Lines of `map address kind chunk sha256` (fw_vectors.py chunks): every
// chunk is rewritten with its map and compared with the tool's result.
static int check_lines() {
    std::string line;
    long count = 0, rewritten = 0;
    while (std::getline(std::cin, line)) {
        std::istringstream words(line);
        std::string map_text, address_text, chunk_text, hash_text;
        int kind = 0;
        if (!(words >> map_text >> address_text >> kind >> chunk_text >> hash_text)) { continue; }
        std::vector<uint8_t> map_bytes, chunk, hash;
        if (!from_hex(map_text, map_bytes) || !from_hex(chunk_text, chunk) || !from_hex(hash_text, hash) || hash.size() != FwBundle::HASH_LENGTH) {
            check(false, "line " + std::to_string(count + 1) + " is not as fw_vectors.py writes them");
            continue;
        }
        count++;
        const uint32_t address = (uint32_t)std::stoul(address_text, nullptr, 16);
        Map map;
        if (!map.load(map_bytes.data(), map_bytes.size(), 4096)) { check(false, "chunk " + std::to_string(count) + ": its map is not taken"); continue; }
        // In a buffer of exactly its size, so that the sanitizer sees a step outside.
        std::vector<uint8_t> exact(chunk.begin(), chunk.end());
        if (exact.empty()) { exact.reserve(1); }
        std::vector<uint8_t> taken(CHUNK / 8, 0x55);
        const std::vector<uint8_t> before = exact;
        map.rewrite_chunk(exact.data(), exact.size(), address, (uint8_t)kind, taken.data());
        if (exact != before) { rewritten++; }
        uint8_t digest[FwBundle::HASH_LENGTH];
        FwBundle::sha256(exact.data(), exact.size(), digest);
        check(memcmp(digest, hash.data(), sizeof(digest)) == 0, "chunk " + std::to_string(count) + " (at " + address_text + ", " +
              std::to_string(chunk.size()) + " bytes): not rewritten as the tool rewrites it");
    }
    check(count > 0, "no chunks to check");
    if (failures == 0) { std::printf("test_fw_address_map: %ld chunks rewritten as the tool rewrites them (%ld of them changed by it)\n", count, rewritten); }
    return failures == 0 ? 0 : 1;
}

int main(int argc, char** argv) {
    if (sodium_init() < 0) { std::fprintf(stderr, "libsodium does not start\n"); return 1; }
    if (argc == 2 && std::string(argv[1]) == "--check") { return check_lines(); }
    test_reading_a_map();
    test_rewriting();
    if (failures == 0) { std::printf("test_fw_address_map: all passed\n"); }
    return failures == 0 ? 0 : 1;
}
