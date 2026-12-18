// ─────────────────────────────────────────────────────────────────────────────
//  FwBundle.h — a firmware update's manifest, and the messages that carry it
//
//  The formats of firmware updates over LXMF (FIRMWARE_UPDATE.md): the signed
//  manifest of a bundle as tools/rgnode_bundle.py writes it, and the contents
//  of the LXMF messages an updater and a node exchange.
//
//  Everything read here came from the network. The reader checks every length
//  against the bytes it has, takes a manifest's fields only after its
//  signature has been found good, and never touches the heap. It knows
//  nothing about Reticulum, flash or Arduino, so it builds and runs on a host
//  (tests/native/test_fw_bundle.cpp).
//
//  Signatures (Ed25519) and hashes (SHA-256) are libsodium's, which the
//  ESP32 SDK links and a host has as a package.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef FW_BUNDLE_H
#define FW_BUNDLE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <sodium.h>

#include "LxmfLite.h"

namespace FwBundle {

// ─── Sizes (the same numbers as in tools/rgnode_bundle.py) ──────────────────
static const size_t   HASH_LENGTH        = 32;    // SHA-256
static const size_t   PUBLIC_KEY_LENGTH  = 32;    // Ed25519
static const size_t   SIGNATURE_LENGTH   = 64;
static const size_t   KEY_ID_LENGTH      = 8;     // the start of a public key's SHA-256
static const size_t   UPDATE_ID_LENGTH   = 4;     // the start of a manifest's SHA-256
static const size_t   BLOCK_HASH_LENGTH  = 16;    // the start of a block's SHA-256
static const uint32_t BLOCK_SIZE         = 4096;  // a flash sector
static const size_t   PIECE_SIZE         = 256;   // payload bytes in one LXMF message
static const uint8_t  PIECES_PER_BLOCK   = 16;
static const size_t   BOARD_MAX          = 24;
static const size_t   LABEL_MAX          = 32;
// A bundle file, and a node's staging area, start with the magic, the
// manifest's length in two bytes, and the manifest.
static const uint8_t  MAGIC[5]           = { 'R', 'T', 'F', 'W', 0x01 };
static const size_t   HEADER_LENGTH      = sizeof(MAGIC) + 2;
static const size_t   MANIFEST_AREA      = 2 * BLOCK_SIZE;
static const size_t   MANIFEST_MAX       = MANIFEST_AREA - HEADER_LENGTH;
static const uint8_t  FORMAT             = 1;
static const uint8_t  PAYLOAD_XZ_DETOOLS = 1;     // an xz stream holding a detools sequential patch
static const uint8_t  PAYLOAD_XZ_DETOOLS_ADDRESSES = 2;   // the same after an address map (FwAddressMap.h)
// A manifest's signature is made over this text, then the SHA-256 of the body.
static const char     SIGN_CONTEXT[]     = "RGNode firmware manifest 1";   // with its ending zero
static const size_t   SIGN_CONTEXT_LENGTH = sizeof(SIGN_CONTEXT);

static_assert(PIECE_SIZE * PIECES_PER_BLOCK == BLOCK_SIZE, "a block is a whole number of pieces");

// ─── Hashes and signatures ──────────────────────────────────────────────────
inline void sha256(const uint8_t* data, size_t length, uint8_t out[HASH_LENGTH]) {
    crypto_hash_sha256(out, data, length);
}

// A SHA-256 taken over data that comes in parts.
class Hasher {
public:
    Hasher() { reset(); }
    void reset() { crypto_hash_sha256_init(&_state); }
    void add(const uint8_t* data, size_t length) { crypto_hash_sha256_update(&_state, data, length); }
    void finish(uint8_t out[HASH_LENGTH]) { crypto_hash_sha256_final(&_state, out); }
private:
    crypto_hash_sha256_state _state;
};

// Bytes compared without stopping at the first difference.
inline bool same(const uint8_t* a, const uint8_t* b, size_t length) {
    return sodium_memcmp(a, b, length) == 0;
}

inline void key_id(const uint8_t public_key[PUBLIC_KEY_LENGTH], uint8_t out[KEY_ID_LENGTH]) {
    uint8_t hash[HASH_LENGTH];
    sha256(public_key, PUBLIC_KEY_LENGTH, hash);
    memcpy(out, hash, KEY_ID_LENGTH);
}

inline bool key_is_set(const uint8_t public_key[PUBLIC_KEY_LENGTH]) {
    uint8_t any = 0;
    for (size_t i = 0; i < PUBLIC_KEY_LENGTH; i++) { any |= public_key[i]; }
    return any != 0;
}

// ─── The manifest ───────────────────────────────────────────────────────────
// What a bundle's manifest says, once read_manifest() has found it good.
struct Manifest {
    uint8_t  update_id[UPDATE_ID_LENGTH];
    uint8_t  key_id[KEY_ID_LENGTH];
    uint32_t sequence;
    char     board[BOARD_MAX + 1];
    char     label[LABEL_MAX + 1];
    uint32_t image_size;
    uint8_t  image_hash[HASH_LENGTH];
    bool     delta;                    // the payload is a difference from a base image
    uint32_t base_size;
    uint8_t  base_hash[HASH_LENGTH];
    uint8_t  payload_format;           // PAYLOAD_XZ_DETOOLS or PAYLOAD_XZ_DETOOLS_ADDRESSES
    uint32_t payload_size;
    uint32_t patch_size;               // the payload decompressed
    uint32_t blocks;
    const uint8_t* block_hashes;       // BLOCK_HASH_LENGTH for each block, inside the manifest's bytes
};

enum class Verdict : uint8_t {
    Good,
    Malformed,       // not a manifest, or one that contradicts itself
    UnknownKey,      // signed by a key the node was not given
    BadSignature,
    UnknownFormat,   // a signed manifest of a format, payload or block size this code does not know
};

inline uint32_t blocks_of(uint32_t payload_size) {
    return payload_size / BLOCK_SIZE + (payload_size % BLOCK_SIZE != 0 ? 1 : 0);
}

// The length of a block: BLOCK_SIZE but for the last.
inline uint32_t block_length(const Manifest& manifest, uint32_t block) {
    if (block + 1 < manifest.blocks) { return BLOCK_SIZE; }
    const uint32_t rest = manifest.payload_size % BLOCK_SIZE;
    return rest != 0 ? rest : BLOCK_SIZE;
}

// How many pieces a block comes in, and the length of one of them.
inline uint8_t pieces_of(const Manifest& manifest, uint32_t block) {
    const uint32_t length = block_length(manifest, block);
    return (uint8_t)(length / PIECE_SIZE + (length % PIECE_SIZE != 0 ? 1 : 0));
}
inline size_t piece_length(const Manifest& manifest, uint32_t block, uint8_t piece) {
    const uint32_t length = block_length(manifest, block);
    const uint32_t start = (uint32_t)piece * PIECE_SIZE;
    if (start >= length) { return 0; }
    return length - start < PIECE_SIZE ? length - start : PIECE_SIZE;
}

namespace detail {
    using LxmfLite::Head;
    using LxmfLite::Kind;
    using LxmfLite::Reader;
    using LxmfLite::read_head;
    using LxmfLite::skip;

    inline bool read_bin(Reader& r, const uint8_t*& data, size_t& length) {
        Head h;
        if (!read_head(r, h) || h.kind != Kind::Bin) { return false; }
        data = r.at;
        length = (size_t)h.number;
        r.at += h.number;
        return true;
    }
    inline bool read_u32(Reader& r, uint32_t& out) {
        Head h;
        if (!read_head(r, h) || h.kind != Kind::Uint || h.number > 0xFFFFFFFFULL) { return false; }
        out = (uint32_t)h.number;
        return true;
    }
    // Text of 1 to `max` printable ASCII characters (`min` 0 allows none).
    inline bool read_text(Reader& r, char* out, size_t min, size_t max) {
        Head h;
        if (!read_head(r, h) || h.kind != Kind::Str || h.number < min || h.number > max) { return false; }
        for (uint64_t i = 0; i < h.number; i++) {
            if (r.at[i] < 0x20 || r.at[i] > 0x7e) { return false; }
        }
        memcpy(out, r.at, (size_t)h.number);
        out[h.number] = '\0';
        r.at += h.number;
        return true;
    }
    inline bool read_hash(Reader& r, uint8_t out[HASH_LENGTH]) {
        const uint8_t* data;
        size_t length;
        if (!read_bin(r, data, length) || length != HASH_LENGTH) { return false; }
        memcpy(out, data, HASH_LENGTH);
        return true;
    }
}

// Reads a signed manifest and checks its signature against the `key_count`
// public keys given (a key of all zeros is an empty place). `out` is filled
// in only for Verdict::Good, and its block hashes point into `bytes`, which
// must stay as long as `out` is used.
//
// The order matters: the signature is checked over the body as bytes, and
// only a body whose signature is good is read as fields.
inline Verdict read_manifest(const uint8_t* bytes, size_t length,
                             const uint8_t (*keys)[PUBLIC_KEY_LENGTH], size_t key_count,
                             Manifest& out) {
    using namespace detail;
    if (bytes == nullptr || length == 0 || length > MANIFEST_MAX) { return Verdict::Malformed; }

    // A list of three: the body, the signing key's id, the signature.
    Reader outer(bytes, length);
    Head list;
    if (!read_head(outer, list) || list.kind != Kind::Array || list.number != 3) { return Verdict::Malformed; }
    const uint8_t* body;
    const uint8_t* id;
    const uint8_t* signature;
    size_t body_length, id_length, signature_length;
    if (!read_bin(outer, body, body_length) || !read_bin(outer, id, id_length) ||
        !read_bin(outer, signature, signature_length) || outer.left() != 0) { return Verdict::Malformed; }
    if (id_length != KEY_ID_LENGTH || signature_length != SIGNATURE_LENGTH || body_length == 0) { return Verdict::Malformed; }

    // The key it names, among those the node was given.
    const uint8_t* key = nullptr;
    for (size_t i = 0; i < key_count; i++) {
        if (!key_is_set(keys[i])) { continue; }
        uint8_t candidate[KEY_ID_LENGTH];
        key_id(keys[i], candidate);
        if (same(candidate, id, KEY_ID_LENGTH)) { key = keys[i]; break; }
    }
    if (key == nullptr) { return Verdict::UnknownKey; }

    uint8_t signed_bytes[SIGN_CONTEXT_LENGTH + HASH_LENGTH];
    memcpy(signed_bytes, SIGN_CONTEXT, SIGN_CONTEXT_LENGTH);
    sha256(body, body_length, signed_bytes + SIGN_CONTEXT_LENGTH);
    if (crypto_sign_ed25519_verify_detached(signature, signed_bytes, sizeof(signed_bytes), key) != 0) {
        return Verdict::BadSignature;
    }

    // The body: a map from small numbers to values. A key met twice is a
    // fault; a key this code does not know is passed over.
    Manifest m;
    memset(&m, 0, sizeof(m));
    uint32_t format = 0, payload_format = 0, block_size = 0;
    size_t   block_hashes_length = 0;
    bool     has_base_size = false, has_base_hash = false;
    uint32_t seen = 0;
    Reader r(body, body_length);
    Head map;
    if (!read_head(r, map) || map.kind != Kind::Map) { return Verdict::Malformed; }
    for (uint64_t pair = 0; pair < map.number; pair++) {
        Head key_head;
        if (!read_head(r, key_head) || key_head.kind != Kind::Uint) { return Verdict::Malformed; }
        const uint64_t field = key_head.number;
        if (field >= 1 && field <= 13) {
            if (seen & (1UL << field)) { return Verdict::Malformed; }
            seen |= 1UL << field;
        }
        bool ok = true;
        switch (field) {
            case 1:  ok = read_u32(r, format); break;
            case 2:  ok = read_u32(r, m.sequence); break;
            case 3:  ok = read_text(r, m.board, 1, BOARD_MAX); break;
            case 4:  ok = read_text(r, m.label, 0, LABEL_MAX); break;
            case 5:  ok = read_u32(r, m.image_size); break;
            case 6:  ok = read_hash(r, m.image_hash); break;
            case 7:  ok = read_u32(r, m.base_size); has_base_size = true; break;
            case 8:  ok = read_hash(r, m.base_hash); has_base_hash = true; break;
            case 9:  ok = read_u32(r, payload_format); break;
            case 10: ok = read_u32(r, m.payload_size); break;
            case 11: ok = read_u32(r, m.patch_size); break;
            case 12: ok = read_u32(r, block_size); break;
            case 13: ok = read_bin(r, m.block_hashes, block_hashes_length); break;
            default: ok = skip(r); break;
        }
        if (!ok) { return Verdict::Malformed; }
    }
    if (r.left() != 0) { return Verdict::Malformed; }

    if (!(seen & (1UL << 1))) { return Verdict::Malformed; }
    if (format != FORMAT) { return Verdict::UnknownFormat; }
    const uint32_t required = (1UL << 2) | (1UL << 3) | (1UL << 5) | (1UL << 6) | (1UL << 9) |
                              (1UL << 10) | (1UL << 11) | (1UL << 12) | (1UL << 13);
    if ((seen & required) != required) { return Verdict::Malformed; }
    if ((payload_format != PAYLOAD_XZ_DETOOLS && payload_format != PAYLOAD_XZ_DETOOLS_ADDRESSES) ||
        block_size != BLOCK_SIZE) { return Verdict::UnknownFormat; }
    m.payload_format = (uint8_t)payload_format;
    if (m.sequence == 0 || m.image_size == 0 || m.payload_size == 0 || m.patch_size == 0) { return Verdict::Malformed; }
    if (has_base_size != has_base_hash) { return Verdict::Malformed; }
    m.delta = has_base_hash;
    if (m.delta && m.base_size == 0) { return Verdict::Malformed; }
    // An address map is for a base image: there is none in a whole image.
    if (m.payload_format == PAYLOAD_XZ_DETOOLS_ADDRESSES && !m.delta) { return Verdict::Malformed; }
    m.blocks = blocks_of(m.payload_size);
    if (block_hashes_length != (size_t)m.blocks * BLOCK_HASH_LENGTH) { return Verdict::Malformed; }

    memcpy(m.key_id, id, KEY_ID_LENGTH);
    uint8_t whole[HASH_LENGTH];
    sha256(bytes, length, whole);
    memcpy(m.update_id, whole, UPDATE_ID_LENGTH);
    out = m;
    return Verdict::Good;
}

// Whether a block of the payload is the one the manifest names.
inline bool block_matches(const Manifest& manifest, uint32_t block, const uint8_t* data, size_t length) {
    if (block >= manifest.blocks || length != block_length(manifest, block)) { return false; }
    uint8_t hash[HASH_LENGTH];
    sha256(data, length, hash);
    return same(hash, manifest.block_hashes + (size_t)block * BLOCK_HASH_LENGTH, BLOCK_HASH_LENGTH);
}

// ─── The messages ───────────────────────────────────────────────────────────
// Each travels as the custom data of an LXMF message whose custom type is
// CUSTOM_TYPE. Numbers are big-endian. The first byte is the kind.
static const uint8_t FIELD_CUSTOM_TYPE = 0xFB;   // LXMF's fields for data of an application's own
static const uint8_t FIELD_CUSTOM_DATA = 0xFC;
static const char    CUSTOM_TYPE[]     = "rgfw";
static const size_t  CUSTOM_TYPE_LENGTH = 4;
// What fits one packet next to the type (LxmfLite::PACKET_CONTENT_MAX).
static const size_t  CUSTOM_DATA_MAX   = 275;

enum Message : uint8_t {
    // From the updater.
    OFFER          = 0x01,   // a part of the signed manifest
    DATA           = 0x02,   // a piece of a block of the payload
    STATUS_REQUEST = 0x03,
    ACTIVATE       = 0x04,   // start the new image, on trial
    CONFIRM        = 0x05,   // keep the image that is on trial
    CANCEL         = 0x06,   // drop the update; on trial: go back now
    INFO_REQUEST   = 0x07,
    // Settings and a restart, from the updater (NodeSettings.h).
    SETTINGS_REQUEST = 0x08, // the numbers of the settings asked for
    SETTINGS_SET     = 0x09, // new values, to run on trial after a restart
    SETTINGS_CONFIRM = 0x0A, // keep the values that are on trial
    SETTINGS_CANCEL  = 0x0B, // on trial: back to the old values now
    REBOOT           = 0x0C, // restart the node
    // From the node.
    STATUS         = 0x10,
    INFO           = 0x11,
    SETTINGS       = 0x12,   // the values asked for
};
static const uint8_t KIND_MASK = 0x7F;
static const uint8_t REPORT    = 0x80;   // on a data message: answer with a status

// A command carries the ticket the node gave in its last status: a number it
// draws at random as it starts, again for each command that carried it, and
// again ten minutes after it first gave it out (FIRMWARE_UPDATE.md, "Which
// commands count"). A recorded command sent again carries an old one.
static const size_t  TICKET_LENGTH = 4;
static const size_t  OFFER_HEADER  = 1 + UPDATE_ID_LENGTH + 2 + 2 + TICKET_LENGTH;
static const size_t  DATA_HEADER   = 1 + UPDATE_ID_LENGTH + 2 + 1;
static const size_t  STATUS_LENGTH = 20;
static const size_t  INFO_MAX      = 20 + BOARD_MAX;
static const uint16_t NO_BLOCK     = 0xFFFF;

static_assert(OFFER_HEADER + PIECE_SIZE <= CUSTOM_DATA_MAX, "an offer's part fits one packet");
static_assert(DATA_HEADER + PIECE_SIZE <= CUSTOM_DATA_MAX, "a piece fits one packet");

struct Offer {
    uint8_t        update_id[UPDATE_ID_LENGTH];
    uint16_t       total;      // the manifest's length
    uint16_t       offset;     // where these bytes go in it
    uint32_t       ticket;     // looked at only where the offer is a new one
    const uint8_t* bytes;
    size_t         length;
};

struct Data {
    uint8_t        update_id[UPDATE_ID_LENGTH];
    uint16_t       block;
    uint8_t        piece;
    bool           report;
    const uint8_t* bytes;
    size_t         length;
};

struct Command {
    uint8_t  kind;
    uint8_t  update_id[UPDATE_ID_LENGTH];   // not in a status or info request
    uint16_t trial_minutes;                 // ACTIVATE only; 0: the node's default
    uint32_t ticket;                        // not in a status or info request
};

// A node's states and reasons, as a status carries them.
enum class State : uint8_t {
    Idle       = 0,
    Offered    = 1,   // parts of a manifest have come
    Checking   = 2,   // looking at a manifest and at what is stored
    Receiving  = 3,
    Building   = 4,   // making the new image in the unused slot
    Ready      = 5,   // the new image is there and is the one the manifest names
    Restarting = 6,
    Trial      = 7,   // running the new image, not yet confirmed
    Failed     = 8,
    // Of a change of settings (NodeSettings.h); the status then carries the
    // change's id where an update's goes.
    SettingsRestarting = 9,   // new values are stored and the node is about to restart with them
    SettingsTrial      = 10,  // running with the new values, not yet confirmed
};

enum class Reason : uint8_t {
    None          = 0,
    Malformed     = 1,
    UnknownKey    = 2,
    BadSignature  = 3,
    UnknownFormat = 4,
    WrongBoard    = 5,
    OldSequence   = 6,
    WrongBase     = 7,
    TooLarge      = 8,
    BlockMismatch = 9,    // a block did not match its hash and is wanted again
    BuildFailed   = 10,
    BatteryLow    = 11,
    NotReady      = 12,
    UnknownUpdate = 13,
    Storage       = 14,
    Busy          = 15,
    Memory        = 16,
    SelfTest      = 17,
    OldTicket     = 18,   // a command with a ticket that is not the node's now: not taken
    BadSetting    = 19,   // a setting the node does not have, or a value it does not take; the status's
                          // progress is the setting's number
};

static const uint8_t FLAG_FELL_BACK   = 0x01;   // the last update started was given up for the old image
static const uint8_t FLAG_SELF_TEST   = 0x02;   // the update code's self-test passed (on trial)
static const uint8_t FLAG_CHARGING    = 0x04;
static const uint8_t FLAG_SETTINGS_REVERTED = 0x08;   // the last change of settings was undone

struct Status {
    State    state;
    Reason   reason;
    uint8_t  flags;
    uint32_t sequence;                       // of the image running: the highest confirmed, or the one on trial
    uint8_t  update_id[UPDATE_ID_LENGTH];    // the update in hand; zeros for none
    uint16_t progress;                       // Offered: manifest bytes held. Receiving: the first block missing.
                                             // Building: sectors of the image written.
    uint16_t pieces;                         // Receiving: a bit for each piece held of the first block missing
    uint32_t ticket;                         // for the next command
};
// With the sender's address and signature, a status message is 127 bytes
// before encryption, the most that fits one LoRa frame encrypted. So the
// battery is telemetry's to tell (an activation with too little is refused
// with a reason all the same).

struct Info {
    bool     hash_known;
    uint8_t  slot;                           // the app slot running
    uint32_t image_size;                     // of the image running
    uint8_t  image_hash[8];                  // the start of its SHA-256
    uint32_t sequence;
    char     board[BOARD_MAX + 1];
};

namespace detail {
    inline uint16_t get16(const uint8_t* at) { return (uint16_t)((at[0] << 8) | at[1]); }
    inline uint32_t get32(const uint8_t* at) {
        return ((uint32_t)at[0] << 24) | ((uint32_t)at[1] << 16) | ((uint32_t)at[2] << 8) | at[3];
    }
    inline void put16(uint8_t* at, uint16_t v) { at[0] = (uint8_t)(v >> 8); at[1] = (uint8_t)v; }
    inline void put32(uint8_t* at, uint32_t v) {
        at[0] = (uint8_t)(v >> 24); at[1] = (uint8_t)(v >> 16); at[2] = (uint8_t)(v >> 8); at[3] = (uint8_t)v;
    }
}

// The kind of a message's custom data, or 0 when there is none.
inline uint8_t kind_of(const uint8_t* data, size_t length) {
    return (data != nullptr && length >= 1) ? (uint8_t)(data[0] & KIND_MASK) : 0;
}

inline bool read_offer(const uint8_t* data, size_t length, Offer& out) {
    if (kind_of(data, length) != OFFER || data[0] != OFFER) { return false; }
    if (length <= OFFER_HEADER || length - OFFER_HEADER > PIECE_SIZE) { return false; }
    memcpy(out.update_id, data + 1, UPDATE_ID_LENGTH);
    out.total  = detail::get16(data + 5);
    out.offset = detail::get16(data + 7);
    out.ticket = detail::get32(data + 9);
    out.bytes  = data + OFFER_HEADER;
    out.length = length - OFFER_HEADER;
    if (out.total == 0 || out.total > MANIFEST_MAX) { return false; }
    return (size_t)out.offset + out.length <= out.total;
}

inline bool read_data(const uint8_t* data, size_t length, Data& out) {
    if (kind_of(data, length) != DATA) { return false; }
    if (length <= DATA_HEADER || length - DATA_HEADER > PIECE_SIZE) { return false; }
    out.report = (data[0] & REPORT) != 0;
    memcpy(out.update_id, data + 1, UPDATE_ID_LENGTH);
    out.block  = detail::get16(data + 5);
    out.piece  = data[7];
    out.bytes  = data + DATA_HEADER;
    out.length = length - DATA_HEADER;
    return out.piece < PIECES_PER_BLOCK;
}

// A status request, an info request, an activation, a confirmation or a
// cancellation: each of exactly its own length.
inline bool read_command(const uint8_t* data, size_t length, Command& out) {
    if (data == nullptr || length < 1) { return false; }
    memset(&out, 0, sizeof(out));
    out.kind = data[0];
    switch (data[0]) {
        case STATUS_REQUEST:
        case INFO_REQUEST:
            return length == 1;
        case CONFIRM:
        case CANCEL:
            if (length != 1 + UPDATE_ID_LENGTH + TICKET_LENGTH) { return false; }
            memcpy(out.update_id, data + 1, UPDATE_ID_LENGTH);
            out.ticket = detail::get32(data + 5);
            return true;
        case ACTIVATE:
            if (length != 1 + UPDATE_ID_LENGTH + 2 + TICKET_LENGTH) { return false; }
            memcpy(out.update_id, data + 1, UPDATE_ID_LENGTH);
            out.trial_minutes = detail::get16(data + 5);
            out.ticket = detail::get32(data + 7);
            return true;
        default:
            return false;
    }
}

// ─── Settings and a restart ─────────────────────────────────────────────────
// What these carry is NodeSettings.h's: a setting is a number, and a value is
// a number, a length and the bytes.
static const size_t CHANGE_ID_LENGTH = 4;
// A set is its kind, the trial's minutes, the values, and the ticket last, as
// in every command.
static const size_t SETTINGS_SET_HEADER = 1 + 2;

struct SettingsCommand {
    uint8_t        kind;
    uint32_t       ticket;                       // not in a request
    uint16_t       trial_minutes;                // SETTINGS_SET only; 0: the node's default
    uint8_t        change_id[CHANGE_ID_LENGTH];  // SETTINGS_CONFIRM and SETTINGS_CANCEL
    const uint8_t* bytes;                        // a request's numbers, or a set's values
    size_t         length;
};

inline bool is_settings(uint8_t kind) { return kind >= SETTINGS_REQUEST && kind <= REBOOT; }

inline bool read_settings_command(const uint8_t* data, size_t length, SettingsCommand& out) {
    if (data == nullptr || length < 1) { return false; }
    memset(&out, 0, sizeof(out));
    out.kind = data[0];
    switch (data[0]) {
        case SETTINGS_REQUEST:
            if (length < 2) { return false; }
            out.bytes = data + 1;
            out.length = length - 1;
            return true;
        case SETTINGS_SET:
            if (length <= SETTINGS_SET_HEADER + TICKET_LENGTH) { return false; }
            out.trial_minutes = detail::get16(data + 1);
            out.bytes = data + SETTINGS_SET_HEADER;
            out.length = length - SETTINGS_SET_HEADER - TICKET_LENGTH;
            out.ticket = detail::get32(data + length - TICKET_LENGTH);
            return true;
        case SETTINGS_CONFIRM:
        case SETTINGS_CANCEL:
            if (length != 1 + CHANGE_ID_LENGTH + TICKET_LENGTH) { return false; }
            memcpy(out.change_id, data + 1, CHANGE_ID_LENGTH);
            out.ticket = detail::get32(data + 5);
            return true;
        case REBOOT:
            if (length != 1 + TICKET_LENGTH) { return false; }
            out.ticket = detail::get32(data + 1);
            return true;
        default:
            return false;
    }
}

// The answer to a request: the values, as NodeSettings.h wrote them. Returns
// its length, or 0 when it does not fit.
inline size_t write_settings(uint8_t* out, size_t capacity, const uint8_t* values, size_t length) {
    if (capacity < 1 + length || 1 + length > CUSTOM_DATA_MAX) { return 0; }
    out[0] = SETTINGS;
    if (length > 0) { memcpy(out + 1, values, length); }
    return 1 + length;
}

// A status, STATUS_LENGTH bytes.
inline void write_status(const Status& status, uint8_t out[STATUS_LENGTH]) {
    out[0] = STATUS;
    out[1] = (uint8_t)status.state;
    out[2] = (uint8_t)status.reason;
    out[3] = status.flags;
    detail::put32(out + 4, status.sequence);
    memcpy(out + 8, status.update_id, UPDATE_ID_LENGTH);
    detail::put16(out + 12, status.progress);
    detail::put16(out + 14, status.pieces);
    detail::put32(out + 16, status.ticket);
}

// An info: what the node runs. Returns its length.
inline size_t write_info(const Info& info, uint8_t out[INFO_MAX]) {
    const size_t board_length = strnlen(info.board, BOARD_MAX);
    out[0] = INFO;
    out[1] = info.hash_known ? 1 : 0;
    out[2] = info.slot;
    detail::put32(out + 3, info.image_size);
    memcpy(out + 7, info.image_hash, 8);
    detail::put32(out + 15, info.sequence);
    out[19] = (uint8_t)board_length;
    memcpy(out + 20, info.board, board_length);
    return 20 + board_length;
}

// ─── In an LXMF message ─────────────────────────────────────────────────────
// The custom data of a message whose custom type is CUSTOM_TYPE, from the
// fields map as LxmfLite::read_message() leaves it. False for any other
// message.
inline bool read_custom(const uint8_t* fields, size_t fields_length, const uint8_t*& data, size_t& length) {
    using namespace detail;
    Reader r(fields, fields_length);
    Head map;
    if (!read_head(r, map) || map.kind != Kind::Map) { return false; }
    bool typed = false, found = false;
    for (uint64_t pair = 0; pair < map.number; pair++) {
        Head key;
        if (!read_head(r, key)) { return false; }
        if (key.kind == Kind::Uint && key.number == FIELD_CUSTOM_TYPE) {
            Head type;
            if (!read_head(r, type) || (type.kind != Kind::Bin && type.kind != Kind::Str)) { return false; }
            typed = type.number == CUSTOM_TYPE_LENGTH && memcmp(r.at, CUSTOM_TYPE, CUSTOM_TYPE_LENGTH) == 0;
            r.at += type.number;
            if (!typed) { return false; }
        } else if (key.kind == Kind::Uint && key.number == FIELD_CUSTOM_DATA) {
            if (!read_bin(r, data, length)) { return false; }
            found = true;
        } else {
            // The key was a number or something else: pass over what is left of it, and its value.
            if (key.kind == Kind::Str || key.kind == Kind::Bin || key.kind == Kind::Ext) { r.at += key.number; }
            else if (key.kind == Kind::Array || key.kind == Kind::Map) { return false; }
            if (!skip(r)) { return false; }
        }
    }
    return typed && found && length >= 1 && length <= CUSTOM_DATA_MAX;
}

// The list of an LXMF message that carries custom data and nothing else: the
// time, an empty title, an empty content, and the two fields. Returns its
// length, or 0 when it does not fit.
inline size_t write_message(uint8_t* out, size_t capacity, double timestamp, const uint8_t* data, size_t length) {
    LxmfLite::Writer w(out, capacity);
    w.array(4);
    w.float64(timestamp);
    w.bin(nullptr, 0);
    w.bin(nullptr, 0);
    w.map(2);
    w.unsigned_int(FIELD_CUSTOM_TYPE);
    w.bin((const uint8_t*)CUSTOM_TYPE, CUSTOM_TYPE_LENGTH);
    w.unsigned_int(FIELD_CUSTOM_DATA);
    w.bin(data, length);
    return w.ok() ? w.size() : 0;
}

} // namespace FwBundle

#endif // FW_BUNDLE_H
