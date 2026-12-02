// Host-side tests for FwBundle.h: a firmware update's signed manifest and the
// messages that carry an update (FIRMWARE_UPDATE.md). Run with
// tests/native/run.sh — no board needed.
//
// fw_vectors.h holds bundles that tools/rgnode_bundle.py made and signed,
// manifests that are wrong in one way each, and update messages as LXMF
// itself packs them (fw_vectors.py make). What FwBundle.h writes is checked
// the other way, by LXMF: `test_fw_bundle --emit | fw_vectors.py check`.
//
// build-libs: -lsodium
// build-flags: -fsanitize=address,undefined -fno-sanitize-recover=all

#include "../../FwBundle.h"
#include "fw_vectors.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace FwBundle;

static int failures = 0;

static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what.c_str());
        failures++;
    }
}

static const char* name_of(Verdict verdict) {
    switch (verdict) {
        case Verdict::Good:          return "Good";
        case Verdict::Malformed:     return "Malformed";
        case Verdict::UnknownKey:    return "UnknownKey";
        case Verdict::BadSignature:  return "BadSignature";
        case Verdict::UnknownFormat: return "UnknownFormat";
    }
    return "?";
}

// The node's two places for release keys: the second holds the key.
static uint8_t KEYS[2][PUBLIC_KEY_LENGTH];

static Verdict read(const uint8_t* bytes, size_t length, Manifest& manifest) {
    return read_manifest(bytes, length, KEYS, 2, manifest);
}

// xorshift32, as in fw_vectors.py.
static uint32_t random_state = 0x2545F491;
static uint32_t next_random() {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

// ── Manifests ───────────────────────────────────────────────────────────────

static void test_good_manifests() {
    Manifest m;
    check(read(FWV_DELTA_MANIFEST, sizeof(FWV_DELTA_MANIFEST), m) == Verdict::Good, "the difference's manifest is good");
    check(memcmp(m.update_id, FWV_DELTA_UPDATE_ID, UPDATE_ID_LENGTH) == 0, "its update id is the start of its SHA-256");
    check(m.sequence == FWV_DELTA_SEQUENCE, "its sequence number");
    check(strcmp(m.board, FWV_BOARD) == 0, "its board");
    check(strcmp(m.label, FWV_DELTA_LABEL) == 0, "its label");
    check(m.image_size == FWV_DELTA_IMAGE_SIZE && memcmp(m.image_hash, FWV_DELTA_IMAGE_HASH, HASH_LENGTH) == 0, "its image");
    check(m.delta && m.base_size == FWV_DELTA_BASE_SIZE && memcmp(m.base_hash, FWV_DELTA_BASE_HASH, HASH_LENGTH) == 0, "its base image");
    check(m.payload_size == sizeof(FWV_DELTA_PAYLOAD) && m.patch_size == FWV_DELTA_PATCH_SIZE, "its payload");
    check(m.blocks == FWV_DELTA_BLOCKS, "its number of blocks");
    uint8_t id[KEY_ID_LENGTH];
    key_id(FWV_PUBLIC_KEY, id);
    check(memcmp(m.key_id, id, KEY_ID_LENGTH) == 0, "the key it was signed by");

    // Every block of the payload is the one the manifest names, and no other.
    for (uint32_t block = 0; block < m.blocks; block++) {
        const uint32_t length = block_length(m, block);
        const uint8_t* data = FWV_DELTA_PAYLOAD + (size_t)block * BLOCK_SIZE;
        check(block_matches(m, block, data, length), "block " + std::to_string(block) + " matches its hash");
        check(!block_matches(m, (block + 1) % m.blocks, data, length), "block " + std::to_string(block) + " is not its neighbour");
        std::vector<uint8_t> changed(data, data + length);
        changed[length / 2] ^= 0x01;
        check(!block_matches(m, block, changed.data(), length), "block " + std::to_string(block) + " with a bit changed does not match");
        check(!block_matches(m, block, data, length - 1), "block " + std::to_string(block) + " a byte short does not match");
    }
    check(!block_matches(m, m.blocks, FWV_DELTA_PAYLOAD, BLOCK_SIZE), "a block past the last matches nothing");
    check(block_length(m, m.blocks - 1) == sizeof(FWV_DELTA_PAYLOAD) % BLOCK_SIZE, "the last block is the rest of the payload");
    const uint8_t last_pieces = pieces_of(m, m.blocks - 1);
    check(pieces_of(m, 0) == PIECES_PER_BLOCK && last_pieces < PIECES_PER_BLOCK, "a whole block is 16 pieces, the last block fewer");
    size_t total = 0;
    for (uint8_t piece = 0; piece < PIECES_PER_BLOCK; piece++) { total += piece_length(m, m.blocks - 1, piece); }
    check(total == block_length(m, m.blocks - 1), "the last block's pieces add up to it");
    check(piece_length(m, m.blocks - 1, last_pieces) == 0, "there is no piece after a block's last");

    Manifest whole;
    check(read(FWV_WHOLE_MANIFEST, sizeof(FWV_WHOLE_MANIFEST), whole) == Verdict::Good, "the whole image's manifest is good");
    check(!whole.delta && whole.base_size == 0, "a whole image has no base");
    check(whole.sequence == FWV_WHOLE_SEQUENCE && whole.image_size == FWV_WHOLE_IMAGE_SIZE && whole.label[0] == '\0', "its fields");
    check(whole.payload_size == sizeof(FWV_WHOLE_PAYLOAD), "its payload");

    Manifest later;
    check(read(FWV_UNKNOWN_FIELD_MANIFEST, sizeof(FWV_UNKNOWN_FIELD_MANIFEST), later) == Verdict::Good, "fields a later version adds are passed over");
    check(later.sequence == FWV_DELTA_SEQUENCE && later.blocks == FWV_DELTA_BLOCKS, "and the known ones are read");
    check(memcmp(later.update_id, m.update_id, UPDATE_ID_LENGTH) != 0, "a manifest with other bytes has another update id");
}

static void test_bad_manifests() {
    for (const FwvBadManifest& bad : FWV_BAD_MANIFESTS) {
        Manifest m;
        memset(&m, 0xAA, sizeof(m));
        const Verdict verdict = read(bad.bytes, bad.length, m);
        check(std::string(name_of(verdict)) == bad.verdict,
              std::string(bad.name) + ": " + name_of(verdict) + ", not " + bad.verdict);
        check(m.sequence == 0xAAAAAAAA, std::string(bad.name) + ": nothing is filled in");
    }
}

static void test_keys() {
    Manifest m;
    uint8_t none[2][PUBLIC_KEY_LENGTH];
    memset(none, 0, sizeof(none));
    check(read_manifest(FWV_DELTA_MANIFEST, sizeof(FWV_DELTA_MANIFEST), none, 2, m) == Verdict::UnknownKey, "a node with no key takes nothing");
    check(read_manifest(FWV_DELTA_MANIFEST, sizeof(FWV_DELTA_MANIFEST), none, 0, m) == Verdict::UnknownKey, "nor one with no places for keys");
    uint8_t other[1][PUBLIC_KEY_LENGTH];
    memcpy(other[0], FWV_OTHER_KEY, PUBLIC_KEY_LENGTH);
    check(read_manifest(FWV_DELTA_MANIFEST, sizeof(FWV_DELTA_MANIFEST), other, 1, m) == Verdict::UnknownKey, "a node with another key takes nothing");
    uint8_t first[1][PUBLIC_KEY_LENGTH];
    memcpy(first[0], FWV_PUBLIC_KEY, PUBLIC_KEY_LENGTH);
    check(read_manifest(FWV_DELTA_MANIFEST, sizeof(FWV_DELTA_MANIFEST), first, 1, m) == Verdict::Good, "the key may be in either place");
    check(read_manifest(nullptr, 10, KEYS, 2, m) == Verdict::Malformed, "no bytes");
    check(read_manifest(FWV_DELTA_MANIFEST, 0, KEYS, 2, m) == Verdict::Malformed, "no length");
    std::vector<uint8_t> large(MANIFEST_MAX + 1, 0x93);
    check(read_manifest(large.data(), large.size(), KEYS, 2, m) == Verdict::Malformed, "longer than a node keeps");
}

// A good manifest with anything changed or cut is not good, and reading it
// never goes outside its bytes (the address sanitizer watches).
static void test_damaged_manifests() {
    const size_t length = sizeof(FWV_DELTA_MANIFEST);
    int good = 0;
    for (size_t at = 0; at < length; at++) {
        for (int bit = 0; bit < 8; bit++) {
            std::vector<uint8_t> copy(FWV_DELTA_MANIFEST, FWV_DELTA_MANIFEST + length);
            copy[at] ^= (uint8_t)(1 << bit);
            Manifest m;
            if (read(copy.data(), copy.size(), m) == Verdict::Good) { good++; }
        }
    }
    check(good == 0, "a manifest with one bit changed is never good (" + std::to_string(good) + " were)");

    good = 0;
    for (size_t cut = 0; cut < length; cut++) {
        // On the heap at its exact size, so that a read past the end is seen.
        std::vector<uint8_t> copy(FWV_DELTA_MANIFEST, FWV_DELTA_MANIFEST + cut);
        Manifest m;
        if (read(copy.data(), copy.size(), m) == Verdict::Good) { good++; }
    }
    check(good == 0, "a manifest cut short is never good");

    good = 0;
    for (int round = 0; round < 20000; round++) {
        std::vector<uint8_t> copy(FWV_DELTA_MANIFEST, FWV_DELTA_MANIFEST + length);
        const int changes = 1 + (int)(next_random() % 4);
        for (int i = 0; i < changes; i++) { copy[next_random() % length] = (uint8_t)next_random(); }
        if (next_random() % 4 == 0) { copy.resize(next_random() % (length + 1)); }
        if (memcmp(copy.data(), FWV_DELTA_MANIFEST, copy.size() < length ? copy.size() : length) == 0 && copy.size() == length) { continue; }
        Manifest m;
        if (read(copy.data(), copy.size(), m) == Verdict::Good) { good++; }
    }
    check(good == 0, "a manifest with bytes changed at random is never good");

    // Bytes that are no manifest at all.
    for (int round = 0; round < 20000; round++) {
        std::vector<uint8_t> noise(next_random() % 600);
        for (uint8_t& b : noise) { b = (uint8_t)next_random(); }
        if (!noise.empty() && round % 2 == 0) { noise[0] = 0x93; }
        Manifest m;
        check(read(noise.data(), noise.size(), m) != Verdict::Good, "noise is not a manifest");
    }
}

// ── Messages ────────────────────────────────────────────────────────────────

static void test_offer_and_data() {
    uint8_t message[CUSTOM_DATA_MAX];
    message[0] = OFFER;
    memcpy(message + 1, FWV_DELTA_UPDATE_ID, UPDATE_ID_LENGTH);
    message[5] = 0x01; message[6] = 0x2C;       // 300 bytes in all
    message[7] = 0x01; message[8] = 0x00;       // these go at 256
    for (size_t i = 0; i < 44; i++) { message[OFFER_HEADER + i] = (uint8_t)i; }
    Offer offer;
    check(read_offer(message, OFFER_HEADER + 44, offer), "the last part of an offer");
    check(offer.total == 300 && offer.offset == 256 && offer.length == 44 && offer.bytes[43] == 43, "its fields");
    check(memcmp(offer.update_id, FWV_DELTA_UPDATE_ID, UPDATE_ID_LENGTH) == 0, "its update id");
    check(!read_offer(message, OFFER_HEADER + 45, offer), "an offer's part that would pass the manifest's end");
    check(!read_offer(message, OFFER_HEADER, offer), "an offer's part with no bytes");
    check(!read_offer(message, OFFER_HEADER - 1, offer), "an offer cut short");
    message[5] = 0x20; message[6] = 0x00;       // 8192: more than a node keeps
    check(!read_offer(message, OFFER_HEADER + 44, offer), "an offer of a manifest too long");
    message[5] = 0; message[6] = 0;
    check(!read_offer(message, OFFER_HEADER + 44, offer), "an offer of an empty manifest");
    message[0] = OFFER | REPORT;
    check(!read_offer(message, OFFER_HEADER + 44, offer), "an offer does not carry the report flag");

    Data data;
    check(read_data(FWV_LXMF_DATA_CUSTOM, sizeof(FWV_LXMF_DATA_CUSTOM), data), "a data piece");
    check(data.report && data.block == 1 && data.piece == 15 && data.length == PIECE_SIZE, "its fields");
    check(memcmp(data.bytes, FWV_DELTA_PAYLOAD + BLOCK_SIZE + 15 * PIECE_SIZE, PIECE_SIZE) == 0, "its bytes");
    std::vector<uint8_t> piece(FWV_LXMF_DATA_CUSTOM, FWV_LXMF_DATA_CUSTOM + sizeof(FWV_LXMF_DATA_CUSTOM));
    piece[0] = DATA;
    check(read_data(piece.data(), piece.size(), data) && !data.report, "a data piece without the report flag");
    piece[7] = 16;
    check(!read_data(piece.data(), piece.size(), data), "a block has no piece 16");
    piece[7] = 0;
    check(!read_data(piece.data(), DATA_HEADER, data), "a data piece with no bytes");
    piece.push_back(0);
    check(!read_data(piece.data(), piece.size(), data), "a data piece longer than a piece");
    check(read_data(piece.data(), DATA_HEADER + 1, data) && data.length == 1, "a data piece of one byte");
    check(!read_data(message, OFFER_HEADER + 44, data), "an offer is not a data piece");
    check(!read_data(nullptr, 0, data) && !read_offer(nullptr, 0, offer), "nothing is neither");
}

static void test_commands() {
    Command command;
    const uint8_t status_request[] = { STATUS_REQUEST };
    check(read_command(status_request, 1, command) && command.kind == STATUS_REQUEST, "a status request");
    const uint8_t info_request[] = { INFO_REQUEST };
    check(read_command(info_request, 1, command) && command.kind == INFO_REQUEST, "an info request");
    const uint8_t activate[] = { ACTIVATE, 1, 2, 3, 4, 0x01, 0x68, 0xDE, 0xAD, 0xBE, 0xEF };
    check(read_command(activate, sizeof(activate), command) && command.kind == ACTIVATE &&
          command.trial_minutes == 360 && command.update_id[3] == 4 && command.ticket == 0xDEADBEEF, "an activation");
    check(!read_command(activate, sizeof(activate) - 1, command), "an activation cut short");
    check(!read_command(activate, sizeof(activate) - TICKET_LENGTH, command), "an activation without a ticket");
    const uint8_t confirm[] = { CONFIRM, 1, 2, 3, 4, 0, 0, 1, 2 };
    check(read_command(confirm, sizeof(confirm), command) && command.kind == CONFIRM && command.update_id[0] == 1 && command.ticket == 0x102,
          "a confirmation");
    const uint8_t cancel[] = { CANCEL, 1, 2, 3, 4, 9, 9, 9, 9, 5 };
    check(!read_command(cancel, sizeof(cancel), command), "a cancellation a byte too long");
    check(read_command(cancel, sizeof(cancel) - 1, command) && command.kind == CANCEL, "a cancellation");
    const uint8_t long_request[] = { STATUS_REQUEST, 0 };
    check(!read_command(long_request, 2, command), "a status request with something after it");
    const uint8_t flagged[] = { STATUS_REQUEST | REPORT };
    check(!read_command(flagged, 1, command), "a command does not carry the report flag");
    const uint8_t status[] = { STATUS };
    check(!read_command(status, 1, command), "a node's own status is no command");
    check(!read_command(nullptr, 0, command), "nothing is no command");
}

static void test_status_and_info() {
    Status status;
    memset(&status, 0, sizeof(status));
    status.state = State::Receiving;
    status.reason = Reason::BlockMismatch;
    status.flags = FLAG_FELL_BACK | FLAG_CHARGING;
    status.sequence = 0x01020304;
    memcpy(status.update_id, FWV_DELTA_UPDATE_ID, UPDATE_ID_LENGTH);
    status.progress = 0x0506;
    status.pieces = 0x8001;
    status.ticket = 0x0A0B0C0D;
    uint8_t out[STATUS_LENGTH];
    write_status(status, out);
    const uint8_t expected[STATUS_LENGTH] = {
        0x10, 3, 9, 0x05, 1, 2, 3, 4,
        FWV_DELTA_UPDATE_ID[0], FWV_DELTA_UPDATE_ID[1], FWV_DELTA_UPDATE_ID[2], FWV_DELTA_UPDATE_ID[3],
        5, 6, 0x80, 0x01, 0x0A, 0x0B, 0x0C, 0x0D,
    };
    check(memcmp(out, expected, STATUS_LENGTH) == 0, "a status, byte for byte");

    Info info;
    memset(&info, 0, sizeof(info));
    info.hash_known = true;
    info.slot = 1;
    info.image_size = 1612464;
    memcpy(info.image_hash, FWV_DELTA_IMAGE_HASH, 8);
    info.sequence = 7;
    strcpy(info.board, "heltec_v4");
    uint8_t info_out[INFO_MAX];
    const size_t length = write_info(info, info_out);
    check(length == 20 + 9 && info_out[0] == INFO && info_out[1] == 1 && info_out[2] == 1, "an info's start");
    check(info_out[3] == 0x00 && info_out[4] == 0x18 && info_out[5] == 0x9A && info_out[6] == 0xB0, "its image size");
    check(memcmp(info_out + 7, FWV_DELTA_IMAGE_HASH, 8) == 0 && info_out[18] == 7, "its hash and sequence number");
    check(info_out[19] == 9 && memcmp(info_out + 20, "heltec_v4", 9) == 0, "its board");
    memset(info.board, 'b', BOARD_MAX);
    info.board[BOARD_MAX] = '\0';
    check(write_info(info, info_out) == INFO_MAX, "the longest info fits");
}

// The fields of an LXMF message, as LxmfLite reads it.
static bool custom_of(const uint8_t* content, size_t length, const uint8_t*& data, size_t& data_length) {
    LxmfLite::Message message;
    if (!LxmfLite::read_message(content, length, message)) { return false; }
    return read_custom(message.fields, message.fields_length, data, data_length);
}

static void test_in_lxmf() {
    const uint8_t* data = nullptr;
    size_t length = 0;
    check(custom_of(FWV_LXMF_STATUS_REQUEST, sizeof(FWV_LXMF_STATUS_REQUEST), data, length) &&
          length == 1 && data[0] == STATUS_REQUEST, "a status request, as LXMF packs it");
    check(custom_of(FWV_LXMF_DATA, sizeof(FWV_LXMF_DATA), data, length) &&
          length == sizeof(FWV_LXMF_DATA_CUSTOM) && memcmp(data, FWV_LXMF_DATA_CUSTOM, length) == 0, "a data piece, as LXMF packs it");
    check(sizeof(FWV_LXMF_DATA) <= LxmfLite::PACKET_CONTENT_MAX, "a data piece fits one packet");
    check(custom_of(FWV_LXMF_LARGEST, sizeof(FWV_LXMF_LARGEST), data, length) && length == CUSTOM_DATA_MAX &&
          sizeof(FWV_LXMF_LARGEST) == LxmfLite::PACKET_CONTENT_MAX, "the most custom data one packet holds");
    check(!custom_of(FWV_LXMF_OTHER_TYPE, sizeof(FWV_LXMF_OTHER_TYPE), data, length), "custom data of another type is not ours");
    check(custom_of(FWV_LXMF_WITH_OTHER_FIELDS, sizeof(FWV_LXMF_WITH_OTHER_FIELDS), data, length) &&
          length == 1 && data[0] == STATUS_REQUEST, "other fields beside ours are passed over");
    check(custom_of(FWV_LXMF_TYPE_AS_TEXT, sizeof(FWV_LXMF_TYPE_AS_TEXT), data, length) && length == 1, "the type may be text");

    // What this code writes is, byte for byte, what LXMF packs.
    uint8_t list[LxmfLite::PACKET_CONTENT_MAX];
    const uint8_t request[] = { STATUS_REQUEST };
    size_t written = write_message(list, sizeof(list), FWV_TIMESTAMP, request, 1);
    const size_t addressing = LxmfLite::ADDRESSING_LENGTH;
    check(written == sizeof(FWV_LXMF_STATUS_REQUEST) - addressing &&
          memcmp(list, FWV_LXMF_STATUS_REQUEST + addressing, written) == 0, "a status request written here is LXMF's");
    written = write_message(list, sizeof(list), FWV_TIMESTAMP, FWV_LXMF_DATA_CUSTOM, sizeof(FWV_LXMF_DATA_CUSTOM));
    check(written == sizeof(FWV_LXMF_DATA) - addressing &&
          memcmp(list, FWV_LXMF_DATA + addressing, written) == 0, "a data piece written here is LXMF's");
    uint8_t small[20];
    check(write_message(small, sizeof(small), FWV_TIMESTAMP, FWV_LXMF_DATA_CUSTOM, sizeof(FWV_LXMF_DATA_CUSTOM)) == 0, "a message that does not fit is not written");

    // A status in a message leaves room in one LoRa frame: with the sender's
    // address and signature, under 128 bytes before encryption.
    uint8_t status[STATUS_LENGTH] = { STATUS };
    written = write_message(list, sizeof(list), FWV_TIMESTAMP, status, STATUS_LENGTH);
    check(written > 0 && addressing + written <= 127, "a status message is at most 127 bytes before encryption");

    // Fields that are damaged are no message of ours, and are read within their bytes.
    LxmfLite::Message message;
    check(LxmfLite::read_message(FWV_LXMF_WITH_OTHER_FIELDS, sizeof(FWV_LXMF_WITH_OTHER_FIELDS), message), "the message with other fields");
    for (int round = 0; round < 20000; round++) {
        std::vector<uint8_t> fields(message.fields, message.fields + message.fields_length);
        const int changes = 1 + (int)(next_random() % 3);
        for (int i = 0; i < changes; i++) { fields[next_random() % fields.size()] = (uint8_t)next_random(); }
        if (next_random() % 3 == 0) { fields.resize(next_random() % (fields.size() + 1)); }
        const uint8_t* found = nullptr;
        size_t found_length = 0;
        if (read_custom(fields.data(), fields.size(), found, found_length)) {
            check(found >= fields.data() && found + found_length <= fields.data() + fields.size(), "custom data lies inside the fields");
        }
    }
}

static void emit() {
    uint8_t list[LxmfLite::PACKET_CONTENT_MAX];
    const uint8_t request[] = { STATUS_REQUEST };
    size_t written = write_message(list, sizeof(list), FWV_TIMESTAMP, request, 1);
    std::printf("status_request ");
    for (size_t i = 0; i < written; i++) { std::printf("%02x", list[i]); }
    std::printf("\n");
    uint8_t status[STATUS_LENGTH] = { STATUS, 3 };
    written = write_message(list, sizeof(list), FWV_TIMESTAMP, status, STATUS_LENGTH);
    std::printf("status ");
    for (size_t i = 0; i < written; i++) { std::printf("%02x", list[i]); }
    std::printf("\n");
}

int main(int argc, char** argv) {
    if (sodium_init() < 0) { std::fprintf(stderr, "libsodium does not start\n"); return 1; }
    if (argc == 2 && std::string(argv[1]) == "--emit") { emit(); return 0; }
    memset(KEYS, 0, sizeof(KEYS));
    memcpy(KEYS[1], FWV_PUBLIC_KEY, PUBLIC_KEY_LENGTH);

    test_good_manifests();
    test_bad_manifests();
    test_keys();
    test_damaged_manifests();
    test_offer_and_data();
    test_commands();
    test_status_and_info();
    test_in_lxmf();

    if (failures == 0) { std::printf("test_fw_bundle: all passed\n"); }
    return failures == 0 ? 0 : 1;
}
