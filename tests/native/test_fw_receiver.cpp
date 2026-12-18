// Host-side tests for FwReceiver.h: what a node does with a firmware update
// (FIRMWARE_UPDATE.md), on a flash that is memory. Run with
// tests/native/run.sh — no board needed.
//
// The flash here behaves as NOR flash does (a write can only clear bits, so
// writing without erasing spoils the data) and can lose power in the middle
// of any write. The bundles are tools/rgnode_bundle.py's (fw_vectors.h).
//
// build-c: lib/detools/rgnode/detools_rgnode.c lib/xz-embedded/src/xz_crc32.c lib/xz-embedded/src/xz_dec_lzma2.c lib/xz-embedded/src/xz_dec_stream.c
// build-libs: -lsodium
// build-flags: -fsanitize=address,undefined -fno-sanitize-recover=all -DXZ_DEC_PREALLOC

#include "../../FwReceiver.h"
#include "fw_vectors.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using namespace FwBundle;
using FwUpdate::Receiver;
using FwUpdate::Saved;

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

static uint32_t random_state = 0x9E3779B9;
static uint32_t next_random() {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

// The images of fw_vectors.py's images().
static std::vector<uint8_t> BASE, NEW, SMALL;
static void make_images() {
    BASE = generate(1, 24000);
    NEW = BASE;
    const std::vector<uint8_t> inserted = generate(2, 100), replaced = generate(3, 2000), added = generate(4, 6000);
    NEW.insert(NEW.begin() + 1000, inserted.begin(), inserted.end());
    std::copy(replaced.begin(), replaced.end(), NEW.begin() + 6000);
    NEW.erase(NEW.begin() + 15000, NEW.begin() + 15300);
    NEW.insert(NEW.end(), added.begin(), added.end());
    SMALL = generate(5, 5000);
}

// ── A board that is memory ──────────────────────────────────────────────────
static const uint32_t SLOT_SIZE    = 128 * 1024;
static const uint32_t STAGING_SIZE = 48 * 1024;

struct Board : FwUpdate::Platform {
    uint32_t slot_bytes;
    std::vector<uint8_t> slots[2];
    uint8_t  running = 0;
    uint32_t image_size = 0;        // of the image running
    bool     trial = false;
    uint8_t  next_slot = 0;         // what starts at the next restart
    bool     next_trial = false;
    Saved    saved;
    bool     save_works = true;
    uint16_t battery = 0;
    bool     charging_now = false;
    std::string board_name = FWV_BOARD;
    uint32_t staging;

    // What happened.
    int  restarts = 0, fall_backs = 0, confirms = 0;
    long writes = 0;                // erases and writes
    long power_fails_at = -1;       // the write that loses power, counted from now
    bool dead = false;              // power is gone: nothing works until reboot()
    bool flash_broken = false;      // writes say yes and store nothing
    // What a new image has to be for the node to be allowed to start it.
    std::vector<uint8_t> expected_image;
    bool started_wrong_image = false;

    explicit Board(uint32_t slot = SLOT_SIZE, uint32_t staging_bytes = STAGING_SIZE) : slot_bytes(slot), staging(staging_bytes) {
        slots[0].assign(slot_bytes, 0xFF);
        slots[1].assign(slot_bytes, 0xFF);
        memset(&saved, 0, sizeof(saved));
    }
    std::vector<uint8_t>& unused() { return slots[running ^ 1]; }
    void install(const std::vector<uint8_t>& image) {
        std::fill(slots[running].begin(), slots[running].end(), 0xFF);
        std::copy(image.begin(), image.end(), slots[running].begin());
        image_size = (uint32_t)image.size();
    }

    const char* board() override { return board_name.c_str(); }
    uint32_t slot_size() override { return slot_bytes; }
    uint32_t staging_size() override { return staging; }
    bool slot_read(uint32_t offset, uint8_t* out, size_t length) override {
        if (dead || offset > slot_bytes || length > slot_bytes - offset) { return false; }
        memcpy(out, unused().data() + offset, length);
        return true;
    }
    bool power() {
        if (dead) { return false; }
        writes++;
        if (power_fails_at >= 0 && power_fails_at-- == 0) { dead = true; }
        return true;
    }
    bool slot_erase(uint32_t offset, size_t length) override {
        if (offset % BLOCK_SIZE != 0 || length % BLOCK_SIZE != 0 || offset > slot_bytes || length > slot_bytes - offset) {
            check(false, "an erase that is not whole sectors inside the slot");
            return false;
        }
        if (!power()) { return false; }
        if (flash_broken) { return true; }
        // Losing power in an erase leaves part of it done.
        const size_t done = dead ? length / 2 : length;
        std::fill(unused().begin() + offset, unused().begin() + offset + done, 0xFF);
        return !dead;
    }
    bool slot_write(uint32_t offset, const uint8_t* data, size_t length) override {
        if (offset > slot_bytes || length > slot_bytes - offset) {
            check(false, "a write outside the slot");
            return false;
        }
        if (!power()) { return false; }
        if (flash_broken) { return true; }
        const size_t done = dead ? length / 2 : length;
        for (size_t i = 0; i < done; i++) { unused()[offset + i] &= data[i]; }   // bits only clear
        return !dead;
    }
    uint8_t running_slot() override { return running; }
    uint32_t running_size() override { return image_size; }
    bool running_read(uint32_t offset, uint8_t* out, size_t length) override {
        if (dead || offset > slot_bytes || length > slot_bytes - offset) { return false; }
        memcpy(out, slots[running].data() + offset, length);
        return true;
    }
    bool on_trial() override { return trial; }
    bool confirm() override { if (dead) { return false; } trial = false; confirms++; return true; }
    bool start_unused_slot() override {
        if (dead) { return false; }
        // The one thing that must never happen: a slot started that does not
        // hold the image the signed manifest names.
        if (expected_image.empty() || expected_image.size() > slot_bytes ||
            memcmp(unused().data(), expected_image.data(), expected_image.size()) != 0) {
            started_wrong_image = true;
        }
        next_slot = running ^ 1;
        next_trial = true;
        return true;
    }
    void restart() override { restarts++; }
    void fall_back() override { fall_backs++; next_slot = running ^ 1; next_trial = false; }
    bool load(Saved& out) override { out = saved; return true; }
    bool save(const Saved& in) override { if (dead || !save_works) { return false; } saved = in; return true; }
    uint16_t battery_mv() override { return battery; }
    bool charging() override { return charging_now; }
    uint32_t random32() override { return next_random(); }

    // What the bootloader does at a start: the slot chosen, or, when the image
    // on trial restarts without having been confirmed, the other one.
    void reboot(uint32_t new_image_size) {
        dead = false;
        power_fails_at = -1;
        if (trial && next_slot == running && !next_trial) {
            next_slot = running ^ 1;      // not confirmed: back to the old image
        }
        if (next_slot != running) {
            running = next_slot;
            image_size = new_image_size;
        }
        trial = next_trial;
        next_trial = false;
        next_slot = running;
    }
};

static uint8_t KEYS[FwUpdate::RELEASE_KEYS][PUBLIC_KEY_LENGTH];

struct Node {
    Board& board;
    std::unique_ptr<Receiver> receiver;
    uint32_t now = 100;
    explicit Node(Board& b) : board(b) { start(); }
    void start() {
        receiver.reset(new Receiver());
        receiver->begin(board, KEYS, now);
    }
    // Calls loop() until the state is no longer `while_in`, or for `steps`.
    void run(State while_in, int steps = 20000) {
        for (int i = 0; i < steps && receiver->state() == while_in; i++) { receiver->loop(now); }
    }
    void settle() {
        run(State::Checking);
        run(State::Building);
    }
    Status status() { Status s; receiver->status(s); return s; }
    // The ticket in the node's status now: what an updater's next command carries.
    uint32_t ticket() { return status().ticket; }
    bool command(Command c) { c.ticket = ticket(); return receiver->on_command(c); }
    bool command_with(Command c, uint32_t ticket) { c.ticket = ticket; return receiver->on_command(c); }
    bool offer_part(Offer o) { o.ticket = ticket(); return receiver->on_offer(o); }
};

// An updater's side of it, as the node is to be driven.
struct Sender {
    const uint8_t* manifest;
    size_t manifest_length;
    const uint8_t* payload;
    size_t payload_length;
    uint8_t id[UPDATE_ID_LENGTH];

    Sender(const uint8_t* m, size_t ml, const uint8_t* p, size_t pl) : manifest(m), manifest_length(ml), payload(p), payload_length(pl) {
        uint8_t hash[HASH_LENGTH];
        sha256(m, ml, hash);
        memcpy(id, hash, UPDATE_ID_LENGTH);
    }
    uint32_t blocks() const { return blocks_of((uint32_t)payload_length); }

    // With `recorded`, every part carries that ticket: an offer recorded earlier, sent again.
    bool offer(Node& node, bool settle = true, const uint32_t* recorded = nullptr) {
        bool answered = false;
        const uint32_t ticket = recorded != nullptr ? *recorded : node.ticket();
        for (size_t at = 0; at < manifest_length; at += PIECE_SIZE) {
            Offer o;
            memcpy(o.update_id, id, UPDATE_ID_LENGTH);
            o.total = (uint16_t)manifest_length;
            o.offset = (uint16_t)at;
            o.bytes = manifest + at;
            o.length = std::min(PIECE_SIZE, manifest_length - at);
            o.ticket = ticket;
            answered = node.receiver->on_offer(o);
        }
        if (settle) { node.run(State::Checking); }
        return answered;
    }
    Data piece(uint32_t block, uint8_t index, bool report = false) const {
        Data d;
        memcpy(d.update_id, id, UPDATE_ID_LENGTH);
        d.block = (uint16_t)block;
        d.piece = index;
        d.report = report;
        const size_t at = (size_t)block * BLOCK_SIZE + (size_t)index * PIECE_SIZE;
        d.bytes = payload + at;
        d.length = at < payload_length ? std::min(PIECE_SIZE, payload_length - at) : 0;
        return d;
    }
    uint8_t pieces(uint32_t block) const {
        const size_t left = payload_length - (size_t)block * BLOCK_SIZE;
        const size_t length = std::min((size_t)BLOCK_SIZE, left);
        return (uint8_t)((length + PIECE_SIZE - 1) / PIECE_SIZE);
    }
    void send_block(Node& node, uint32_t block) const {
        for (uint8_t i = 0; i < pieces(block); i++) {
            const Data d = piece(block, i);
            if (node.receiver->wants(d)) { node.receiver->on_data(d); }
        }
    }
    // Every block the node misses, in order, as an updater does it.
    void send_all(Node& node) const {
        for (int round = 0; round < 1000 && node.receiver->state() == State::Receiving; round++) {
            send_block(node, node.status().progress);
        }
    }
    Command command(uint8_t kind, uint16_t trial = 0) const {
        Command c;
        memset(&c, 0, sizeof(c));
        c.kind = kind;
        memcpy(c.update_id, id, UPDATE_ID_LENGTH);
        c.trial_minutes = trial;
        return c;
    }
};

static Sender delta() { return Sender(FWV_DELTA_MANIFEST, sizeof(FWV_DELTA_MANIFEST), FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD)); }
static Sender whole() { return Sender(FWV_WHOLE_MANIFEST, sizeof(FWV_WHOLE_MANIFEST), FWV_WHOLE_PAYLOAD, sizeof(FWV_WHOLE_PAYLOAD)); }

static bool holds(const std::vector<uint8_t>& slot, const std::vector<uint8_t>& image) {
    return memcmp(slot.data(), image.data(), image.size()) == 0;
}

// ── From an offer to a confirmed image ──────────────────────────────────────

static void test_whole_update() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    check(node.receiver->state() == State::Idle && node.receiver->sequence() == 0, "a new node is idle");
    check(node.receiver->blocks() == 0 && node.receiver->blocks_stored() == 0 && node.receiver->pieces_stored() == 0,
          "with no blocks to tell of");
    Sender sender = delta();

    // The offer: parts of the manifest, the last one answered.
    Offer first;
    memcpy(first.update_id, sender.id, UPDATE_ID_LENGTH);
    first.total = (uint16_t)sender.manifest_length;
    first.offset = 0;
    first.bytes = sender.manifest;
    first.length = 100;
    check(!node.offer_part(first), "a part of an offer that is not the last is not answered");
    Status status = node.status();
    check(status.state == State::Offered && status.progress == 100 && memcmp(status.update_id, sender.id, 4) == 0, "an offer in parts: how much is held");
    check(!node.offer_part(first), "a part come again is not answered");
    Offer gap = first;
    gap.offset = 200;
    gap.bytes = sender.manifest + 200;
    gap.length = sender.manifest_length - 200;
    check(node.offer_part(gap) && node.status().progress == 100, "a part after a gap is answered and not taken");
    Offer rest = first;
    rest.offset = 100;
    rest.bytes = sender.manifest + 100;
    rest.length = sender.manifest_length - 100;
    check(node.offer_part(rest), "the last part is answered");
    check(node.status().state == State::Checking, "then the manifest is checked");
    check(node.offer_part(first) && node.status().state == State::Checking, "offered again meanwhile: still checking");
    const long writes_before = board.writes;
    node.receiver->loop(node.now);
    check(board.writes == writes_before, "nothing is written before the base image is checked");
    node.run(State::Checking);
    status = node.status();
    check(status.state == State::Receiving && status.reason == Reason::None && status.progress == 0 && status.pieces == 0, "then the node waits for blocks");
    check(node.receiver->blocks() == sender.blocks() && node.receiver->blocks_stored() == 0 && node.receiver->pieces_stored() == 0,
          "telemetry: the update's blocks, none of them stored");

    // Pieces.
    Data d = sender.piece(0, 3);
    check(node.receiver->wants(d), "a piece of a missing block is wanted");
    check(!node.receiver->on_data(d), "a piece without the report flag is not answered");
    check(!node.receiver->wants(d), "a piece held is not wanted again");
    status = node.status();
    check(status.progress == 0 && status.pieces == 0x0008, "the pieces held of the first block missing");
    check(node.receiver->pieces_stored() == 1, "telemetry: one piece of the block in hand");
    node.receiver->on_data(sender.piece(0, 7));
    node.receiver->on_data(sender.piece(0, 9));
    check(node.receiver->pieces_stored() == 3 && node.receiver->blocks_stored() == 0, "telemetry: three, and no block yet");
    Data wrong = d;
    wrong.update_id[0] ^= 1;
    check(!node.receiver->wants(wrong), "a piece of another update is not wanted");
    Data past = sender.piece(0, 4);
    past.block = (uint16_t)sender.blocks();
    check(!node.receiver->wants(past), "a piece of a block past the last is not wanted");
    Data cut = sender.piece(0, 4);
    cut.length -= 1;
    check(!node.receiver->wants(cut), "a piece of the wrong length is not wanted");
    Data last_block_extra = sender.piece(sender.blocks() - 1, sender.pieces(sender.blocks() - 1));
    last_block_extra.bytes = sender.payload;
    last_block_extra.length = PIECE_SIZE;
    check(!node.receiver->wants(last_block_extra), "a piece past the end of the last block is not wanted");
    Data report = sender.piece(0, 3, true);
    check(node.receiver->on_data(report), "a piece not wanted, with the report flag, is still answered");

    sender.send_block(node, 0);
    status = node.status();
    check(status.progress == 1 && status.pieces == 0, "a whole block is stored");
    check(node.receiver->blocks_stored() == 1 && node.receiver->pieces_stored() == 0, "telemetry: one block stored, no pieces in hand");
    check(!node.receiver->wants(sender.piece(0, 0)), "a piece of a stored block is not wanted");
    check(node.receiver->stored_share() == 10000 / 3, "a third of the payload is stored");
    sender.send_all(node);
    check(node.receiver->state() == State::Building, "with the last block the image is built");
    check(holds(board.slots[0], BASE), "the running image is untouched");
    node.run(State::Building);
    status = node.status();
    check(status.state == State::Ready && status.reason == Reason::None, "the image is ready");
    check(holds(board.unused(), NEW), "and is the new image, byte for byte");

    // Starting it.
    check(node.command(sender.command(ACTIVATE, 30)), "an activation is answered");
    check(node.status().state == State::Restarting && board.restarts == 0, "the node says it restarts, and has not yet");
    check(!board.started_wrong_image, "the slot started holds the image the manifest names");
    node.receiver->loop(node.now + 4);
    check(board.restarts == 0, "it waits for its answer to get out");
    node.receiver->loop(node.now + 5);
    check(board.restarts == 1, "then it restarts");
    check(board.saved.activated && board.saved.trial_minutes == 30 && board.saved.activated_sequence == 7, "what was started is on record");

    board.reboot((uint32_t)NEW.size());
    node.start();
    check(board.running == 1 && node.receiver->state() == State::Trial, "the new image runs on trial");
    node.receiver->loop(node.now);
    status = node.status();
    check((status.flags & FLAG_SELF_TEST) && status.sequence == 7 && memcmp(status.update_id, sender.id, 4) == 0, "its self-test passed; it says what it is");
    check(node.offer_part(Offer{{0}, 10, 0, 0, sender.manifest, 10}) && node.status().reason == Reason::Busy, "on trial it takes no offer");
    Command other = sender.command(CONFIRM);
    other.update_id[0] ^= 1;
    check(node.command(other) && board.confirms == 0, "a confirmation of another update is not one");
    check(node.command(sender.command(CONFIRM)), "a confirmation is answered");
    check(board.confirms == 1 && !board.trial, "the image is kept");
    status = node.status();
    check(status.state == State::Idle && status.sequence == 7 && !(status.flags & FLAG_FELL_BACK), "the node is idle on the new sequence number");
    check(board.saved.floor == 7 && !board.saved.activated, "and that is on record");
    node.receiver->loop(node.now + 100000);
    check(board.fall_backs == 0, "a confirmed image does not fall back when the trial's time is over");

    // The same update again is old now.
    check(sender.offer(node), "the same offer again is answered");
    status = node.status();
    check(status.state == State::Failed && status.reason == Reason::OldSequence, "and refused: its sequence number is not higher");

    // A whole image on top: sequence 8, no base.
    board.expected_image = SMALL;
    Sender second = whole();
    second.offer(node);
    check(node.status().state == State::Receiving, "a whole image is taken whatever runs");
    second.send_all(node);
    node.run(State::Building);
    check(node.status().state == State::Ready && holds(board.unused(), SMALL), "and built");
    check(node.command(second.command(ACTIVATE)) && board.saved.trial_minutes == FwUpdate::TRIAL_MINUTES_DEFAULT, "a trial of the default length");
    check(!board.started_wrong_image, "again the right image");
}

// ── Pieces lost, repeated, out of order, damaged ────────────────────────────

static void test_lossy_transfer() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    Sender sender = delta();
    sender.offer(node);

    int sent = 0;
    for (int round = 0; round < 5000 && node.receiver->state() == State::Receiving; round++) {
        Status status = node.status();
        const uint32_t block = status.progress;
        // What the node misses of the block it is at, some of it lost on the
        // way, in any order, with pieces of other blocks and repeats between.
        std::vector<uint8_t> missing;
        for (uint8_t i = 0; i < sender.pieces(block); i++) {
            if (!(status.pieces & (1U << i))) { missing.push_back(i); }
        }
        for (size_t i = missing.size(); i > 1; i--) { std::swap(missing[i - 1], missing[next_random() % i]); }
        for (uint8_t index : missing) {
            if (next_random() % 4 == 0) { continue; }                        // lost
            Data d = sender.piece(block, index);
            if (node.receiver->wants(d)) { node.receiver->on_data(d); sent++; }
            if (next_random() % 8 == 0) { check(!node.receiver->wants(d), "a repeat is not wanted"); }
            if (next_random() % 16 == 0 && node.receiver->state() == State::Receiving) {
                // A stray piece of the last block: the block in hand is dropped for it.
                Data stray = sender.piece(sender.blocks() - 1, 0);
                if (node.receiver->wants(stray)) { node.receiver->on_data(stray); }
            }
        }
    }
    check(node.receiver->state() == State::Building, "a lossy transfer ends with every block stored (" + std::to_string(sent) + " pieces taken)");
    node.run(State::Building);
    check(node.status().state == State::Ready && holds(board.unused(), NEW), "and with the new image");
}

static void test_damaged_piece() {
    Board board;
    board.install(BASE);
    Node node(board);
    Sender sender = delta();
    sender.offer(node);
    std::vector<uint8_t> bad(sender.payload + 5 * PIECE_SIZE, sender.payload + 6 * PIECE_SIZE);
    bad[17] ^= 0x40;
    for (uint8_t i = 0; i < PIECES_PER_BLOCK; i++) {
        Data d = sender.piece(0, i);
        if (i == 5) { d.bytes = bad.data(); }
        node.receiver->on_data(d);
    }
    Status status = node.status();
    check(status.state == State::Receiving && status.reason == Reason::BlockMismatch && status.progress == 0 && status.pieces == 0,
          "a block with a damaged piece is not stored, and the status says so");
    const uint32_t at = SLOT_SIZE - STAGING_SIZE + MANIFEST_AREA;
    check(board.unused()[at] == 0xFF, "nothing of it was written");
    sender.send_block(node, 0);
    status = node.status();
    check(status.progress == 1 && status.reason == Reason::None, "sent again whole, it is stored");
}

static void test_flash_that_does_not_store() {
    Board board;
    board.install(BASE);
    Node node(board);
    Sender sender = delta();
    sender.offer(node);
    board.flash_broken = true;                      // from here on, writes report success and store nothing
    sender.send_block(node, 0);
    Status status = node.status();
    check(status.state == State::Receiving && status.progress == 0 && status.reason == Reason::Storage,
          "a block the flash did not keep is not counted as stored");
    board.flash_broken = false;
    sender.send_block(node, 0);
    check(node.status().progress == 1 && node.status().reason == Reason::None, "once the flash keeps it, it is");
}

// A payload has to be exactly what its manifest says: one xz stream and
// nothing after it, holding a patch of exactly the size named.
static void test_payload_is_exact() {
    std::vector<uint8_t> trailing(FWV_DELTA_PAYLOAD, FWV_DELTA_PAYLOAD + sizeof(FWV_DELTA_PAYLOAD));
    trailing.resize(trailing.size() + 10, 0);
    struct Case { const char* what; const uint8_t* manifest; size_t manifest_length; const uint8_t* payload; size_t payload_length; };
    const Case cases[] = {
        { "bytes after the end of the payload's stream", FWV_TRAILING_MANIFEST, sizeof(FWV_TRAILING_MANIFEST), trailing.data(), trailing.size() },
        { "a patch shorter than the manifest says", FWV_PATCH_LONGER_MANIFEST, sizeof(FWV_PATCH_LONGER_MANIFEST), FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD) },
        { "a patch longer than the manifest says", FWV_PATCH_SHORTER_MANIFEST, sizeof(FWV_PATCH_SHORTER_MANIFEST), FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD) },
    };
    for (const Case& c : cases) {
        Board board;
        board.install(BASE);
        board.expected_image = NEW;
        Node node(board);
        Sender sender(c.manifest, c.manifest_length, c.payload, c.payload_length);
        sender.offer(node);
        check(node.status().state == State::Receiving, std::string(c.what) + ": the signed manifest is taken");
        sender.send_all(node);
        node.run(State::Building);
        check(node.status().state == State::Failed && node.status().reason == Reason::BuildFailed, std::string(c.what) + ": the image is not built");
        node.command(sender.command(ACTIVATE));
        check(board.restarts == 0 && !board.saved.activated, std::string(c.what) + ": and nothing is started");
    }
}

// ── An address-aware difference ─────────────────────────────────────────────

// Payload format 2: an address map, then a patch made against the base image
// as the map rewrites it. The bundle is tools/rgnode_bundle.py's, for two
// made-up programs of which the second has a function, a text and a variable
// more (fw_vectors.py).
static void test_address_aware_update() {
    const std::vector<uint8_t> base(FWV_AWARE_BASE, FWV_AWARE_BASE + sizeof(FWV_AWARE_BASE));
    const std::vector<uint8_t> image(FWV_AWARE_IMAGE, FWV_AWARE_IMAGE + sizeof(FWV_AWARE_IMAGE));
    check(sizeof(FWV_AWARE_PAYLOAD) < FWV_AWARE_PLAIN_PAYLOAD_SIZE, "the address-aware payload is the smaller one");
    {
        Board board;
        board.install(base);
        board.expected_image = image;
        Node node(board);
        Sender sender(FWV_AWARE_MANIFEST, sizeof(FWV_AWARE_MANIFEST), FWV_AWARE_PAYLOAD, sizeof(FWV_AWARE_PAYLOAD));
        sender.offer(node);
        check(node.status().state == State::Receiving, "an address-aware update is taken");
        sender.send_all(node);
        node.run(State::Building);
        check(node.status().state == State::Ready, "its image is built");
        check(holds(board.unused(), image), "and is the new image, byte for byte");
        check(holds(board.slots[0], base), "the running image is untouched");
        node.command(sender.command(ACTIVATE));
        check(board.saved.activated && !board.started_wrong_image, "and it can be started");
    }
    // The same on a node that restarts while it builds: it builds again from the start.
    {
        Board board;
        board.install(base);
        board.expected_image = image;
        Node node(board);
        Sender sender(FWV_AWARE_MANIFEST, sizeof(FWV_AWARE_MANIFEST), FWV_AWARE_PAYLOAD, sizeof(FWV_AWARE_PAYLOAD));
        sender.offer(node);
        sender.send_all(node);
        check(node.status().state == State::Building, "an address-aware update, all stored");
        node.receiver->loop(node.now);
        node.start();
        node.run(State::Checking);
        node.run(State::Building);
        check(node.status().state == State::Ready && holds(board.unused(), image), "built after a restart in the middle");
    }
    // A map or a payload that is wrong: properly signed, so the node takes it
    // and gets as far as building. It builds nothing and starts nothing.
    for (const FwvBadAddressMap& bad : FWV_BAD_ADDRESS_MAPS) {
        Board board;
        board.install(base);
        board.expected_image = image;
        Node node(board);
        Sender sender(bad.manifest, bad.manifest_length, bad.payload, bad.payload_length);
        sender.offer(node);
        check(node.status().state == State::Receiving, std::string(bad.name) + ": the signed manifest is taken");
        sender.send_all(node);
        node.run(State::Building);
        check(node.status().state == State::Failed && node.status().reason == Reason::BuildFailed, std::string(bad.name) + ": the image is not built");
        node.command(sender.command(ACTIVATE));
        check(board.restarts == 0 && !board.saved.activated, std::string(bad.name) + ": and nothing is started");
    }
}

// ── Stopping at any moment ──────────────────────────────────────────────────

static void test_restart_in_transfer() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    Sender sender = delta();
    sender.offer(node);
    sender.send_block(node, 0);
    for (uint8_t i = 0; i < 9; i++) { node.receiver->on_data(sender.piece(1, i)); }
    check(node.status().progress == 1 && node.status().pieces == 0x01FF, "one block stored, nine pieces of the next held");

    node.start();                                   // the node restarts: memory is gone
    check(node.receiver->state() == State::Checking, "after a restart the node looks at what it has");
    check(!node.receiver->wants(sender.piece(1, 9)), "and takes no pieces meanwhile");
    node.run(State::Checking);
    Status status = node.status();
    check(status.state == State::Receiving && status.progress == 1 && status.pieces == 0 && memcmp(status.update_id, sender.id, 4) == 0,
          "the stored block is there, the pieces in memory are not");
    check(sender.offer(node) && node.status().progress == 1, "the same offer again changes nothing");
    sender.send_all(node);
    node.run(State::Building);
    check(node.status().state == State::Ready && holds(board.unused(), NEW), "the transfer goes on to the new image");

    node.start();
    node.settle();
    check(node.status().state == State::Ready, "after another restart the image is still ready, without being built again");
}

// Power lost at the n-th write of an update, for every n until the update
// gets through without. After each loss the node starts again and the
// updater carries on from the node's status.
static void test_power_cuts() {
    int cuts = 0;
    for (long fail_at = 0; fail_at < 400; fail_at++) {
        Board board;
        board.install(BASE);
        board.expected_image = NEW;
        Node node(board);
        Sender sender = delta();
        board.power_fails_at = fail_at;
        bool cut = false;
        for (int attempt = 0; attempt < 3; attempt++) {
            sender.offer(node);
            if (node.receiver->state() == State::Receiving) { sender.send_all(node); }
            node.run(State::Building);
            if (!board.dead) { break; }
            cut = true;
            board.reboot((uint32_t)BASE.size());
            node.start();
            node.settle();
        }
        const std::string at = "power lost at write " + std::to_string(fail_at) + ": ";
        check(node.status().state == State::Ready, at + "the update still gets ready (state " + std::to_string((int)node.status().state) +
              ", reason " + std::to_string((int)node.status().reason) + ")");
        check(holds(board.unused(), NEW), at + "with the new image");
        check(holds(board.slots[0], BASE), at + "and the running image untouched");
        if (cut) { cuts++; } else { break; }
    }
    check(cuts > 20, "power was lost at each write of an update (" + std::to_string(cuts) + " of them)");
}

static void test_flash_decay() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    Sender sender = delta();
    sender.offer(node);
    sender.send_block(node, 0);
    sender.send_block(node, 1);
    // A stored block goes bad while the node is off.
    board.unused()[SLOT_SIZE - STAGING_SIZE + MANIFEST_AREA + 100] ^= 0x10;
    node.start();
    node.settle();
    check(node.status().state == State::Receiving && node.status().progress == 0, "a stored block that no longer matches is missing again");
    sender.send_all(node);
    node.run(State::Building);
    check(node.status().state == State::Ready, "and the update completes once it is sent again");

    // The built image goes bad: found at the next start, and built again.
    board.unused()[5000] ^= 0x01;
    node.start();
    node.settle();
    check(node.status().state == State::Ready && holds(board.unused(), NEW), "an image that no longer matches is built again from the stored blocks");

    // A payload block goes bad after it was stored and before the image is
    // built: the build fails, and a restart finds the block.
    Board second;
    second.install(BASE);
    Node other(second);
    sender.offer(other);
    sender.send_block(other, 0);
    sender.send_block(other, 1);
    second.unused()[SLOT_SIZE - STAGING_SIZE + MANIFEST_AREA + 200] ^= 0x04;
    sender.send_block(other, 2);
    other.run(State::Building);
    check(other.status().state == State::Failed && other.status().reason == Reason::BuildFailed, "a payload gone bad does not build");
    check(other.command(sender.command(ACTIVATE)) && other.status().reason == Reason::NotReady && second.restarts == 0,
          "and is not started");
    other.start();
    other.settle();
    check(other.status().state == State::Receiving && other.status().progress == 0, "after a restart the bad block is asked for again");
}

// ── The image is there already ──────────────────────────────────────────────
// The unused slot may hold the very image an update names: the firmware
// before the last update, when the update is to go back to it. Then the
// node needs the manifest and nothing else.
static void test_image_already_there() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    std::copy(NEW.begin(), NEW.end(), board.unused().begin());
    Node node(board);
    Sender sender = delta();
    sender.offer(node);
    Status status = node.status();
    check(status.state == State::Ready && status.reason == Reason::None && memcmp(status.update_id, sender.id, 4) == 0,
          "an update whose image the unused slot already holds is ready with the offer alone");
    check(node.receiver->stored_share() == 10000, "and counts as all there");
    check(!node.receiver->wants(sender.piece(0, 0)), "no piece of it is wanted");
    node.start();
    node.settle();
    check(node.status().state == State::Ready, "after a restart it is ready still");
    check(node.command(sender.command(ACTIVATE)) && node.status().state == State::Restarting && !board.started_wrong_image,
          "and it can be started");
}

// ── What a board keeps ──────────────────────────────────────────────────────
static void test_saved_record() {
    Saved saved;
    memset(&saved, 0, sizeof(saved));
    saved.floor = 0x01020304;
    saved.activated = 1;
    saved.activated_slot = 1;
    saved.activated_sequence = 0x0A0B0C0D;
    const uint8_t id[4] = { 0xAA, 0xBB, 0xCC, 0xDD };
    memcpy(saved.activated_id, id, 4);
    saved.trial_minutes = 360;
    saved.fallbacks = 3;
    saved.fell_back = 1;
    uint8_t bytes[FwUpdate::SAVED_LENGTH];
    FwUpdate::pack_saved(saved, bytes);
    const uint8_t expected[FwUpdate::SAVED_LENGTH] = {
        2, 0x01, 0x02, 0x03, 0x04, 1, 1, 0x0A, 0x0B, 0x0C, 0x0D,
        0xAA, 0xBB, 0xCC, 0xDD, 0x01, 0x68, 0x00, 0x03, 1,
    };
    check(memcmp(bytes, expected, sizeof(expected)) == 0, "the saved record, byte for byte: a later firmware reads what an earlier one wrote");
    Saved back;
    check(FwUpdate::unpack_saved(bytes, sizeof(bytes), back), "a saved record is read back");
    check(back.floor == saved.floor && back.activated == 1 && back.activated_slot == 1 &&
          back.activated_sequence == saved.activated_sequence && memcmp(back.activated_id, id, 4) == 0 &&
          back.trial_minutes == 360 && back.fallbacks == 3 && back.fell_back == 1, "with every value");
    bytes[0] = 1;
    check(!FwUpdate::unpack_saved(bytes, sizeof(bytes), back) && back.floor == 0, "a record of another version is not read");
    bytes[0] = 2;
    check(!FwUpdate::unpack_saved(bytes, sizeof(bytes) - 1, back) && !FwUpdate::unpack_saved(nullptr, 0, back), "nor one of another length, nor none");
}

// ── What a node refuses ─────────────────────────────────────────────────────

static void test_refusals() {
    Sender sender = delta();
    {
        Board board;
        board.install(BASE);
        board.board_name = "another_board";
        Node node(board);
        check(sender.offer(node) && node.status().state == State::Failed && node.status().reason == Reason::WrongBoard, "an update for another board");
        check(board.writes == 0, "writes nothing");
    }
    {
        Board board;
        board.install(BASE);
        board.saved.floor = 7;
        Node node(board);
        sender.offer(node);
        check(node.status().reason == Reason::OldSequence && board.writes == 0, "an update no newer than what was confirmed");
    }
    {
        Board board;
        board.install(SMALL);
        Node node(board);
        sender.offer(node);
        check(node.status().reason == Reason::WrongBase && board.writes == 0, "a difference from another image than the one running");
        std::vector<uint8_t> nearly = BASE;
        nearly[BASE.size() - 1] ^= 1;
        board.install(nearly);
        node.start();
        sender.offer(node);
        check(node.status().reason == Reason::WrongBase, "a difference from an image one bit off");
    }
    {
        Board board;
        board.install(BASE);
        Node node(board);
        uint8_t none[FwUpdate::RELEASE_KEYS][PUBLIC_KEY_LENGTH];
        memset(none, 0, sizeof(none));
        node.receiver.reset(new Receiver());
        node.receiver->begin(board, none, node.now);
        sender.offer(node);
        check(node.status().reason == Reason::UnknownKey && board.writes == 0, "a node without a release key takes nothing");
    }
    {
        Board board;
        board.install(BASE);
        board.staging = MANIFEST_AREA + 2 * BLOCK_SIZE;       // room for two blocks; the payload has three
        Node node(board);
        sender.offer(node);
        check(node.status().reason == Reason::TooLarge && board.writes == 0, "a payload larger than the staging area");
    }
    {
        Board board;
        board.install(BASE);
        Node node(board);
        Sender damaged(FWV_BAD_MANIFESTS[1].bytes, FWV_BAD_MANIFESTS[1].length, FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD));
        damaged.offer(node);
        check(node.status().reason == Reason::BadSignature && board.writes == 0, "a manifest with a bad signature");
        // A manifest that is not the one the offer names.
        Sender mislabelled = delta();
        mislabelled.id[0] ^= 0x80;
        mislabelled.offer(node);
        check(node.status().reason == Reason::Malformed, "a manifest whose hash is not the offer's update id");
        Offer unknown;
        memset(&unknown, 0, sizeof(unknown));
        unknown.total = 300;
        unknown.offset = 256;
        unknown.bytes = sender.manifest;
        unknown.length = 44;
        check(node.offer_part(unknown) && node.status().reason == Reason::UnknownUpdate, "the middle of an offer never begun");
    }
    {
        // A recorded offer sent again later is not taken.
        Board board;
        board.install(BASE);
        Node node(board);
        const uint32_t recorded = node.ticket();
        sender.offer(node);
        check(node.status().state == State::Receiving, "an offer");
        check(node.command(sender.command(CANCEL)) && node.status().state == State::Idle, "cancelled");
        Offer first;
        memcpy(first.update_id, sender.id, UPDATE_ID_LENGTH);
        first.total = (uint16_t)sender.manifest_length;
        first.offset = 0;
        first.ticket = recorded;
        first.bytes = sender.manifest;
        first.length = PIECE_SIZE;
        check(node.receiver->on_offer(first) && node.status().state == State::Idle && node.status().reason == Reason::OldTicket,
              "the recorded offer, played back, is not taken, and the answer says why");
        sender.offer(node, true, &recorded);
        check(node.status().state == State::Idle, "nor all of it");
        node.start();
        sender.offer(node, true, &recorded);
        check(node.status().state == State::Idle, "also after a restart");
        check(sender.offer(node) && node.status().state == State::Receiving, "a new offer of the same update is taken");
    }
    {
        // A signed manifest that names an image its payload does not give.
        Board board;
        board.install(BASE);
        board.expected_image = NEW;
        Node node(board);
        Sender lying(FWV_LYING_MANIFEST, sizeof(FWV_LYING_MANIFEST), FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD));
        lying.offer(node);
        lying.send_all(node);
        node.run(State::Building);
        check(node.status().state == State::Failed && node.status().reason == Reason::BuildFailed, "an image that is not the one the manifest names is not ready");
        node.command(lying.command(ACTIVATE));
        check(board.restarts == 0 && !board.saved.activated, "and cannot be started");
        node.start();
        node.settle();
        check(node.status().state == State::Failed, "nor after a restart");
    }
}

// An offer that is refused does not cost the update that was in hand.
static void test_refused_offer_keeps_update() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    Sender sender = delta();
    sender.offer(node);
    sender.send_block(node, 0);
    Sender damaged(FWV_BAD_MANIFESTS[0].bytes, FWV_BAD_MANIFESTS[0].length, FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD));
    damaged.offer(node);
    Status status = node.status();
    check(status.state == State::Receiving && status.reason == Reason::UnknownKey && status.progress == 1 && memcmp(status.update_id, sender.id, 4) == 0,
          "after a refused offer the node is back at the update it had, and says why the other was refused");
    sender.send_all(node);
    node.run(State::Building);
    check(node.status().state == State::Ready && holds(board.unused(), NEW), "which completes");
}

// ── Starting, trial, going back ─────────────────────────────────────────────

static Node ready_node(Board& board, Sender& sender) {
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    sender.offer(node);
    sender.send_all(node);
    node.run(State::Building);
    return node;
}

static void test_activation() {
    Sender sender = delta();
    {
        Board board;
        board.install(BASE);
        Node node(board);
        sender.offer(node);
        check(node.command(sender.command(ACTIVATE)) && node.status().reason == Reason::NotReady, "an update not yet ready is not started");
        Command other = sender.command(ACTIVATE);
        other.update_id[3] ^= 1;
        check(node.command(other) && node.status().reason == Reason::UnknownUpdate, "nor one the node does not have");
        check(board.restarts == 0 && !board.saved.activated && node.status().state == State::Receiving, "and the transfer goes on");
    }
    {
        Board board;
        Node node = ready_node(board, sender);
        board.battery = 3400;
        check(node.command(sender.command(ACTIVATE)) && node.status().reason == Reason::BatteryLow && node.status().state == State::Ready,
              "on a low battery the image is not started");
        board.charging_now = true;
        check(node.command(sender.command(ACTIVATE, 2)) && node.status().state == State::Restarting, "charging, it is");
        check(board.saved.trial_minutes == FwUpdate::TRIAL_MINUTES_MIN, "a trial is never shorter than the shortest");
        check((node.status().flags & FLAG_CHARGING) != 0, "the status says the node is charging");
        check(node.command(sender.command(ACTIVATE)) && node.status().reason == Reason::Busy, "a second activation while it restarts");
    }
    {
        Board board;
        Node node = ready_node(board, sender);
        const uint32_t recorded = node.ticket();
        Command cancel = sender.command(CANCEL);
        check(node.command(cancel) && node.status().state == State::Idle, "an update that is ready, cancelled");
        check(node.command_with(sender.command(ACTIVATE), recorded) && node.status().reason == Reason::OldTicket && node.status().state == State::Idle,
              "an activation with the ticket the cancellation used is not taken");
        node.start();
        node.settle();
        check(node.status().state == State::Idle, "a cancelled update is not back after a restart");
        check(!sender.offer(node, true) || true, "offer again");
        node.run(State::Checking);
        // The blocks are still in flash: the offer alone brings the update back.
        node.run(State::Building);
        check(node.status().state == State::Ready, "offered again, a cancelled update is ready from the blocks still stored");
        check(node.command_with(sender.command(ACTIVATE, 60000), recorded) && node.status().state == State::Ready, "the old ticket is still not taken");
        check(node.command(sender.command(ACTIVATE, 60000)) && board.saved.trial_minutes == FwUpdate::TRIAL_MINUTES_MAX,
              "a trial is never longer than the longest");
    }
    {
        Board board;
        Node node = ready_node(board, sender);
        board.save_works = false;
        check(node.command(sender.command(ACTIVATE)) && node.status().reason == Reason::Storage && node.status().state == State::Ready,
              "without a record of it, nothing is started");
        check(board.next_slot == board.running, "the boot slot is unchanged");
    }
}

static void test_trial_ends() {
    Sender sender = delta();
    // Nobody confirms: the node goes back by itself, and says so.
    {
        Board board;
        Node node = ready_node(board, sender);
        node.command(sender.command(ACTIVATE, 10));
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        node.now = 50;                                  // a new start: the node's clock begins again
        node.start();
        node.receiver->loop(node.now + 10 * 60 - 1);
        check(board.fall_backs == 0, "a second before the trial's end the node still waits");
        node.receiver->loop(node.now + 10 * 60);
        check(board.fall_backs == 1, "at the trial's end it gives the image up");
        board.reboot((uint32_t)BASE.size());
        node.start();
        check(board.running == 0 && !board.trial, "the old image runs again");
        Status status = node.status();
        check((status.flags & FLAG_FELL_BACK) && status.sequence == 0 && node.receiver->fallbacks() == 1, "the node says its last update fell back");
        node.settle();
        check(node.status().state == State::Ready, "the update is still ready: a second try needs no second transfer");
        check(node.command(sender.command(ACTIVATE)) && !board.started_wrong_image, "and can be started again");
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        node.start();
        node.receiver->loop(node.now);
        check(node.command(sender.command(CONFIRM)) && node.status().sequence == 7, "this time it is confirmed");
        check(!(node.status().flags & FLAG_FELL_BACK) && node.receiver->fallbacks() == 1, "the flag is gone, the count stays");
    }
    // The new image restarts before it is confirmed (a crash, a watchdog).
    {
        Board board;
        Node node = ready_node(board, sender);
        node.command(sender.command(ACTIVATE));
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        node.start();
        check(node.receiver->state() == State::Trial, "on trial");
        board.reboot((uint32_t)BASE.size());            // it restarts unconfirmed: the bootloader takes the old slot
        node.start();
        check(board.running == 0 && (node.status().flags & FLAG_FELL_BACK) && node.receiver->fallbacks() == 1, "an image that restarts on trial is given up");
    }
    // The updater says: go back now.
    {
        Board board;
        Node node = ready_node(board, sender);
        node.command(sender.command(ACTIVATE));
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        node.start();
        check(node.command(sender.command(CANCEL)) && board.fall_backs == 0, "a cancellation on trial is answered first");
        node.receiver->loop(node.now + 5);
        check(board.fall_backs == 1, "then the node goes back");
    }
    // Confirmed, but the record of it was lost.
    {
        Board board;
        Node node = ready_node(board, sender);
        node.command(sender.command(ACTIVATE));
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        node.start();
        node.receiver->loop(node.now);
        board.save_works = false;
        node.command(sender.command(CONFIRM));
        check(board.confirms == 1 && board.saved.activated, "confirmed, and the record not written");
        board.save_works = true;
        board.reboot((uint32_t)NEW.size());
        node.start();
        check(node.status().sequence == 7 && !(node.status().flags & FLAG_FELL_BACK) && !board.saved.activated, "at the next start the node sees it runs the new image");
    }
    // A self-test that fails keeps the image from being confirmed.
    {
        Board board;
        Node node = ready_node(board, sender);
        node.command(sender.command(ACTIVATE));
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        board.flash_broken = true;
        node.start();
        node.receiver->loop(node.now);
        check(!(node.status().flags & FLAG_SELF_TEST), "a node whose flash does not take writes fails its self-test");
        check(node.command(sender.command(CONFIRM)) && node.status().reason == Reason::SelfTest && board.confirms == 0,
              "and is not confirmed, so that it goes back");
    }
}

static void test_info_and_self_test() {
    Board board;
    board.install(NEW);
    Node node(board);
    check(node.receiver->self_test(), "the self-test passes");
    Info info;
    node.receiver->info(info);
    check(!info.hash_known && info.image_size == NEW.size() && info.slot == 0 && strcmp(info.board, FWV_BOARD) == 0, "an info before the image is hashed");
    for (int i = 0; i < 100; i++) { node.receiver->loop(node.now); }
    node.receiver->info(info);
    check(info.hash_known && memcmp(info.image_hash, FWV_DELTA_IMAGE_HASH, 8) == 0, "an info with the start of the running image's hash");

    // Status and commands on a node with nothing in hand.
    Command request;
    memset(&request, 0, sizeof(request));
    request.kind = STATUS_REQUEST;
    check(node.receiver->on_command(request), "a status request is always answered");
    Sender sender = delta();
    check(node.command(sender.command(CANCEL)) && node.status().reason == Reason::UnknownUpdate, "a cancellation of nothing");
    check(node.command(sender.command(CONFIRM)) && node.status().state == State::Idle && board.confirms == 0, "a confirmation with nothing on trial");
}

// Anything at all, in any order, with restarts and power cuts between: the
// node never starts a slot that does not hold the image a signed manifest
// names, never writes outside its slot (the board checks), and never reads
// outside its buffers (the sanitizer checks).
static void test_anything() {
    Board board;
    board.install(BASE);
    board.expected_image = NEW;
    Node node(board);
    Sender good = delta();
    Sender lying(FWV_LYING_MANIFEST, sizeof(FWV_LYING_MANIFEST), FWV_DELTA_PAYLOAD, sizeof(FWV_DELTA_PAYLOAD));
    Sender other = whole();
    int ready = 0;
    for (int round = 0; round < 60000; round++) {
        Sender& sender = next_random() % 8 == 0 ? (next_random() % 2 ? lying : other) : good;
        switch (next_random() % 12) {
            case 0: sender.offer(node, next_random() % 2 == 0); break;
            case 1: case 2: case 3: case 4: {
                Data d = sender.piece(next_random() % (sender.blocks() + 1), (uint8_t)(next_random() % PIECES_PER_BLOCK), next_random() % 2);
                std::vector<uint8_t> bytes(d.bytes, d.bytes + d.length);
                if (next_random() % 20 == 0 && !bytes.empty()) { bytes[next_random() % bytes.size()] ^= 0x01; d.bytes = bytes.data(); }
                if (d.length > 0 && node.receiver->wants(d)) { node.receiver->on_data(d); }
                break;
            }
            case 5: if (node.receiver->state() == State::Receiving) { good.send_block(node, node.status().progress); } break;
            case 6: node.command(sender.command((uint8_t)(1 + next_random() % 8), (uint16_t)next_random())); break;
            case 7: node.start(); break;
            case 8: board.power_fails_at = next_random() % 30; break;
            case 9:
                if (board.dead) { board.reboot((uint32_t)BASE.size()); node.start(); }
                break;
            default: for (int i = 0; i < 40; i++) { node.receiver->loop(node.now); } break;
        }
        if (board.restarts > 0 || board.next_slot != board.running) {
            // The node started something. It was the image the manifest names,
            // or the test has failed. Put the board back and go on.
            board.restarts = 0;
            board.next_slot = board.running;
            board.next_trial = false;
            board.saved.activated = 0;
            node.start();
        }
        if (node.receiver->state() == State::Ready) { ready++; }
    }
    check(!board.started_wrong_image, "whatever comes, no slot is started that does not hold the image a signed manifest names");
    check(holds(board.slots[0], BASE), "and the running image is untouched");
    check(ready > 0, "the update did get ready along the way");
}

// ── A bundle from files, on a board the size of a Heltec V4 ────────────────
//   test_fw_receiver BUNDLE PUBLIC_KEY_HEX BOARD NEW.bin [BASE.bin]
// (tests/native/fw_real_images.sh makes the bundles and calls this.)

static std::vector<uint8_t> read_file(const char* path) {
    std::vector<uint8_t> data;
    FILE* file = std::fopen(path, "rb");
    if (file == nullptr) { std::fprintf(stderr, "cannot read %s\n", path); std::exit(2); }
    uint8_t buffer[65536];
    size_t got;
    while ((got = std::fread(buffer, 1, sizeof(buffer), file)) > 0) { data.insert(data.end(), buffer, buffer + got); }
    std::fclose(file);
    return data;
}

static int from_files(int argc, char** argv) {
    const std::vector<uint8_t> bundle = read_file(argv[1]);
    const std::string key = argv[2];
    const std::string digits = "0123456789abcdef";
    bool key_ok = key.size() == 2 * PUBLIC_KEY_LENGTH;
    for (size_t i = 0; key_ok && i < PUBLIC_KEY_LENGTH; i++) {
        const size_t high = digits.find(key[2 * i]), low = digits.find(key[2 * i + 1]);
        key_ok = high != std::string::npos && low != std::string::npos;
        if (key_ok) { KEYS[0][i] = (uint8_t)(high << 4 | low); }
    }
    if (!key_ok) { std::fprintf(stderr, "the public key is 64 hex digits, in small letters\n"); return 2; }
    const std::vector<uint8_t> image = read_file(argv[4]);
    const std::vector<uint8_t> base = argc > 5 ? read_file(argv[5]) : std::vector<uint8_t>(1000, 0x42);
    if (bundle.size() < HEADER_LENGTH || memcmp(bundle.data(), MAGIC, sizeof(MAGIC)) != 0) { std::fprintf(stderr, "not a bundle\n"); return 2; }
    const size_t manifest_length = (size_t)((bundle[5] << 8) | bundle[6]);
    const uint8_t* manifest = bundle.data() + HEADER_LENGTH;
    const uint8_t* payload = manifest + manifest_length;
    const size_t payload_length = bundle.size() - HEADER_LENGTH - manifest_length;

    Board board(6400 * 1024, 2048 * 1024);          // a V4's app slot, and the staging area at its end
    board.board_name = argv[3];
    board.install(base);
    board.expected_image = image;
    Node node(board);
    Sender sender(manifest, manifest_length, payload, payload_length);
    sender.offer(node);
    check(node.status().state == State::Receiving, "the offer is taken (reason " + std::to_string((int)node.status().reason) + ")");
    sender.send_all(node);
    int steps = 0;
    while (node.receiver->state() == State::Building && steps < 1000000) { node.receiver->loop(node.now); steps++; }
    check(node.status().state == State::Ready, "the image is ready (state " + std::to_string((int)node.status().state) +
          ", reason " + std::to_string((int)node.status().reason) + ")");
    check(holds(board.unused(), image), "and is the new image, byte for byte");
    check(holds(board.slots[0], base), "the running image is untouched");
    node.command(sender.command(ACTIVATE));
    check(board.saved.activated && !board.started_wrong_image, "it can be started");
    if (failures == 0) {
        std::printf("ok: %zu bytes of payload in %u blocks and %zu messages; image of %zu bytes built in %d steps, %ld flash writes\n",
                    payload_length, sender.blocks(), (payload_length + PIECE_SIZE - 1) / PIECE_SIZE + (manifest_length + PIECE_SIZE - 1) / PIECE_SIZE,
                    image.size(), steps, board.writes);
    }
    return failures == 0 ? 0 : 1;
}

// ── Tickets ─────────────────────────────────────────────────────────────────
static void test_tickets() {
    Sender sender = delta();
    {
        // A command the node refused does not count later, sent again.
        Board board;
        board.install(BASE);
        board.expected_image = NEW;
        Node node(board);
        sender.offer(node);
        const uint32_t early = node.ticket();
        check(node.command_with(sender.command(ACTIVATE, 10), early) && node.status().reason == Reason::NotReady, "an activation too early is refused");
        sender.send_all(node);
        node.run(State::Building);
        check(node.status().state == State::Ready, "then the update is ready");
        check(node.command_with(sender.command(ACTIVATE, 10), early) && node.status().state == State::Ready && node.status().reason == Reason::OldTicket,
              "and the refused activation, sent again, starts nothing");
    }
    {
        // An activation's copy that comes late, after the trial fell back, starts nothing.
        Board board;
        Node node = ready_node(board, sender);
        const uint32_t ticket = node.ticket();
        check(node.command_with(sender.command(ACTIVATE, 10), ticket) && node.status().state == State::Restarting, "an activation");
        node.receiver->loop(node.now + 5);
        board.reboot((uint32_t)NEW.size());
        node.now = 50;
        node.start();
        node.receiver->loop(node.now + 10 * 60);
        board.reboot((uint32_t)BASE.size());
        node.start();
        node.settle();
        check(board.fall_backs == 1 && node.status().state == State::Ready, "the trial ran out and the update is ready again");
        check(node.command_with(sender.command(ACTIVATE, 10), ticket) && node.status().state == State::Ready, "the activation's copy, late, starts nothing");
        check(node.command(sender.command(ACTIVATE, 10)) && node.status().state == State::Restarting, "one with the ticket of now does");
    }
    {
        Board board;
        Node node = ready_node(board, sender);
        const uint32_t ticket = node.ticket();
        node.command_with(sender.command(CANCEL), ticket + 1);
        check(node.ticket() == ticket && node.status().state == State::Ready, "a wrong ticket changes nothing, the node's ticket neither");
        node.command(sender.command(STATUS_REQUEST));
        check(node.ticket() == ticket, "nor does a status request");
        node.command_with(sender.command(CONFIRM), ticket);
        check(node.ticket() != ticket && node.status().reason == Reason::None, "a command that carried it uses it up, even one with nothing to do");
        const uint32_t before_restart = node.ticket();
        node.start();
        node.settle();
        check(node.ticket() != before_restart, "a restart draws a new ticket");
    }
    {
        // A ticket is good for TICKET_LIFE_S once a status gave it out, by the node's clock.
        Board board;
        Node node = ready_node(board, sender);
        node.receiver->loop(node.now);
        const uint32_t ticket = node.ticket();
        node.receiver->loop(node.now + FwUpdate::TICKET_LIFE_S - 1);
        check(node.ticket() == ticket, "a second before the end it is still the ticket");
        node.receiver->loop(node.now + FwUpdate::TICKET_LIFE_S);
        check(node.ticket() != ticket, "then a new one is drawn");
        check(node.command_with(sender.command(ACTIVATE), ticket) && node.status().state == State::Ready && node.status().reason == Reason::OldTicket,
              "and a command held back that long is not taken");
    }
}

int main(int argc, char** argv) {
    if (sodium_init() < 0) { std::fprintf(stderr, "libsodium does not start\n"); return 1; }
    if (argc >= 5) { memset(KEYS, 0, sizeof(KEYS)); return from_files(argc, argv); }
    memset(KEYS, 0, sizeof(KEYS));
    memcpy(KEYS[0], FWV_PUBLIC_KEY, PUBLIC_KEY_LENGTH);
    make_images();
    uint8_t hash[HASH_LENGTH];
    sha256(NEW.data(), NEW.size(), hash);
    check(NEW.size() == FWV_DELTA_IMAGE_SIZE && memcmp(hash, FWV_DELTA_IMAGE_HASH, HASH_LENGTH) == 0, "the test's images are the vectors' images");

    test_whole_update();
    test_tickets();
    test_lossy_transfer();
    test_damaged_piece();
    test_flash_that_does_not_store();
    test_payload_is_exact();
    test_address_aware_update();
    test_restart_in_transfer();
    test_power_cuts();
    test_flash_decay();
    test_image_already_there();
    test_saved_record();
    test_refusals();
    test_refused_offer_keeps_update();
    test_activation();
    test_trial_ends();
    test_info_and_self_test();
    test_anything();

    if (failures == 0) { std::printf("test_fw_receiver: all passed\n"); }
    return failures == 0 ? 0 : 1;
}
