// ─────────────────────────────────────────────────────────────────────────────
//  FwReceiver.h — what a node does with a firmware update
//
//  Takes the update messages of FwBundle.h once somebody else has established
//  who sent them, and does the node's part (FIRMWARE_UPDATE.md): keeps the
//  manifest and the payload's blocks at the end of the unused app slot, each
//  block only after it matched its hash; builds the new image at the start of
//  that slot and checks it against the manifest; starts it on trial; keeps it
//  when it is confirmed and goes back to the old one when it is not.
//
//  It keeps no record of how far it is. After a restart it reads the manifest
//  back, checks its signature again, and compares what is stored with the
//  manifest's hashes: what matches is there.
//
//  Everything that touches the board is behind Platform, so this file knows
//  nothing about Reticulum, ESP-IDF or Arduino and runs on a host
//  (tests/native/test_fw_receiver.cpp). Nothing here takes long: checking,
//  hashing and building are done a small step for each call of loop().
//
//  The payload is an xz stream (lib/xz-embedded) holding a detools patch
//  (lib/detools); in payload format 2 an address map comes before the patch,
//  and the patch reads the base image as that map rewrites it
//  (FwAddressMap.h).
// ─────────────────────────────────────────────────────────────────────────────
#ifndef FW_RECEIVER_H
#define FW_RECEIVER_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "FwAddressMap.h"
#include "FwBundle.h"
#include "FwSelfTestVectors.h"
#include "lib/detools/rgnode/detools_rgnode.h"
#include "lib/xz-embedded/src/xz.h"

namespace FwUpdate {

using FwBundle::BLOCK_SIZE;
using FwBundle::HASH_LENGTH;
using FwBundle::MANIFEST_AREA;
using FwBundle::NO_BLOCK;
using FwBundle::PUBLIC_KEY_LENGTH;
using FwBundle::Reason;
using FwBundle::State;
using FwBundle::UPDATE_ID_LENGTH;

// ─── Limits ─────────────────────────────────────────────────────────────────
static const uint8_t  RELEASE_KEYS          = 2;      // places for release keys
static const uint32_t BLOCKS_MAX            = 512;    // 2 MB of payload
// A trial lasts this long unless the activation says otherwise.
#ifndef FWUPDATE_TRIAL_MINUTES
#define FWUPDATE_TRIAL_MINUTES 360
#endif
static const uint16_t TRIAL_MINUTES_DEFAULT = FWUPDATE_TRIAL_MINUTES;
// The shortest trial an activation can ask for. A test sets it lower.
#ifndef FWUPDATE_TRIAL_MINUTES_MIN
#define FWUPDATE_TRIAL_MINUTES_MIN 5
#endif
static const uint16_t TRIAL_MINUTES_MIN     = FWUPDATE_TRIAL_MINUTES_MIN;
// How much of the payload the build reads at a time, and how much of the
// patch it takes out of it at a time. A test sets them to a few bytes, so
// that everything in the stream arrives in parts.
#ifndef FWUPDATE_BUILD_IN_SIZE
#define FWUPDATE_BUILD_IN_SIZE 512
#endif
#ifndef FWUPDATE_BUILD_OUT_SIZE
#define FWUPDATE_BUILD_OUT_SIZE 1024
#endif
static const uint16_t TRIAL_MINUTES_MAX     = 24 * 60;
// Below this, and not charging, a node does not start a new image.
#ifndef FWUPDATE_MIN_BATTERY_MV
#define FWUPDATE_MIN_BATTERY_MV 3600
#endif
static const uint16_t MIN_BATTERY_MV        = FWUPDATE_MIN_BATTERY_MV;
// Between the answer to an activation and the restart, so that the answer
// gets out.
static const uint32_t RESTART_DELAY_S       = 5;
// How long a ticket is good for once a status has given it out, by the
// node's own count of seconds: a command held back on the way for longer is
// not taken.
static const uint32_t TICKET_LIFE_S         = 10 * 60;
// What one call of loop() does at most.
static const uint32_t HASH_BYTES_PER_STEP   = 4 * BLOCK_SIZE;
static const uint32_t SCAN_BLOCKS_PER_STEP  = 4;
static const uint32_t BUILD_BYTES_PER_STEP  = BLOCK_SIZE;
// The xz decoder's dictionary: what tools/rgnode_bundle.py compresses for.
static const uint32_t XZ_DICTIONARY         = 64UL * 1024UL;

// ─── What outlives a restart ────────────────────────────────────────────────
// The firmware keeps this in non-volatile storage. All zeros to begin with.
struct Saved {
    uint32_t floor;               // the highest sequence number confirmed
    uint8_t  activated;           // an update was started and how it ended is not yet recorded
    uint8_t  activated_slot;      // the slot it was started in
    uint32_t activated_sequence;
    uint8_t  activated_id[UPDATE_ID_LENGTH];
    uint16_t trial_minutes;
    uint16_t fallbacks;           // updates given up for the old image, ever
    uint8_t  fell_back;           // the last one was
};

// How long the trial of the image running lasts, by the record of its
// activation: the default where there is none, or one that says nonsense.
inline uint16_t trial_minutes_of(const Saved& saved) {
    const uint16_t minutes = saved.activated ? saved.trial_minutes : TRIAL_MINUTES_DEFAULT;
    return (minutes < TRIAL_MINUTES_MIN || minutes > TRIAL_MINUTES_MAX) ? TRIAL_MINUTES_DEFAULT : minutes;
}

// The record as a board stores it: always these bytes, so that a firmware
// reads what the one before it wrote. A later version that needs more adds a
// version of its own and still reads this one.
// (Version 1, 28 bytes, also held the time of the newest command taken. No
// board kept one: it was replaced by tickets before any ran it.)
static const size_t  SAVED_LENGTH  = 20;
static const uint8_t SAVED_VERSION = 2;

inline void pack_saved(const Saved& saved, uint8_t out[SAVED_LENGTH]) {
    out[0] = SAVED_VERSION;
    for (int i = 0; i < 4; i++) { out[1 + i] = (uint8_t)(saved.floor >> (24 - 8 * i)); }
    out[5] = saved.activated ? 1 : 0;
    out[6] = saved.activated_slot;
    for (int i = 0; i < 4; i++) { out[7 + i] = (uint8_t)(saved.activated_sequence >> (24 - 8 * i)); }
    memcpy(out + 11, saved.activated_id, UPDATE_ID_LENGTH);
    out[15] = (uint8_t)(saved.trial_minutes >> 8);
    out[16] = (uint8_t)saved.trial_minutes;
    out[17] = (uint8_t)(saved.fallbacks >> 8);
    out[18] = (uint8_t)saved.fallbacks;
    out[19] = saved.fell_back ? 1 : 0;
}

// False, and `saved` all zeros, for anything that is not such a record.
inline bool unpack_saved(const uint8_t* in, size_t length, Saved& saved) {
    memset(&saved, 0, sizeof(saved));
    if (in == nullptr || length != SAVED_LENGTH || in[0] != SAVED_VERSION) { return false; }
    for (int i = 0; i < 4; i++) { saved.floor = (saved.floor << 8) | in[1 + i]; }
    saved.activated = in[5] ? 1 : 0;
    saved.activated_slot = in[6];
    for (int i = 0; i < 4; i++) { saved.activated_sequence = (saved.activated_sequence << 8) | in[7 + i]; }
    memcpy(saved.activated_id, in + 11, UPDATE_ID_LENGTH);
    saved.trial_minutes = (uint16_t)((in[15] << 8) | in[16]);
    saved.fallbacks = (uint16_t)((in[17] << 8) | in[18]);
    saved.fell_back = in[19] ? 1 : 0;
    return true;
}

// ─── The board ──────────────────────────────────────────────────────────────
// Offsets are from the start of the unused app slot, or of the running image.
// Erasing is in whole 4 KB sectors; writing is to erased flash.
class Platform {
public:
    virtual ~Platform() {}
    virtual const char* board() = 0;                 // as a manifest names it

    virtual uint32_t slot_size() = 0;                // the unused slot
    virtual uint32_t staging_size() = 0;             // how much of its end holds a bundle
    virtual bool slot_read(uint32_t offset, uint8_t* out, size_t length) = 0;
    virtual bool slot_erase(uint32_t offset, size_t length) = 0;
    virtual bool slot_write(uint32_t offset, const uint8_t* data, size_t length) = 0;

    virtual uint8_t  running_slot() = 0;             // 0 or 1
    virtual uint32_t running_size() = 0;             // of the image running; 0 when not known
    virtual bool running_read(uint32_t offset, uint8_t* out, size_t length) = 0;

    virtual bool on_trial() = 0;                     // the running image is waiting to be confirmed
    virtual bool confirm() = 0;                      // keep the running image
    virtual bool start_unused_slot() = 0;            // the unused slot starts next, on trial
    virtual void restart() = 0;
    virtual void fall_back() = 0;                    // give up the running image; restarts into the other

    virtual bool load(Saved& saved) = 0;
    virtual bool save(const Saved& saved) = 0;

    virtual uint16_t battery_mv() = 0;               // 0: not measured
    virtual bool charging() = 0;
    virtual uint32_t random32() = 0;                 // for tickets: from a source an onlooker cannot predict
};

// ─── Building an image from a payload ───────────────────────────────────────
// Decompresses the payload and applies the patch in it, a bounded amount for
// each step(). Where the payload and the base image come from and where the
// image goes is the caller's: the receiver gives it flash, the self-test
// memory.
//
// An address-aware payload (format 2) starts with an address map. The map is
// kept as it comes out of the stream, and from then on the patch reads the
// base image a chunk at a time, each rewritten with the map.
class Builder {
public:
    struct Io {
        void* arg;
        bool (*read_payload)(void* arg, uint32_t offset, uint8_t* out, size_t length);
        bool (*read_base)(void* arg, uint32_t offset, uint8_t* out, size_t length);
        // A sector of the image, or its shorter end. The callee erases.
        bool (*write_image)(void* arg, uint32_t offset, const uint8_t* data, size_t length);
    };
    enum class Step : uint8_t { More, Done, Failed };

    Builder() {}
    ~Builder() { stop(); }
    Builder(const Builder&) = delete;
    Builder& operator=(const Builder&) = delete;

    bool running() const { return _xz != nullptr; }
    uint32_t written() const { return _image_at; }

    // `sector` is BLOCK_SIZE bytes of the caller's, used until stop().
    bool start(const Io& io, uint32_t payload_size, uint32_t patch_size, uint32_t base_size,
               uint32_t image_size, uint8_t* sector, uint8_t payload_format = FwBundle::PAYLOAD_XZ_DETOOLS) {
        stop();
        if (payload_format != FwBundle::PAYLOAD_XZ_DETOOLS && payload_format != FwBundle::PAYLOAD_XZ_DETOOLS_ADDRESSES) { return false; }
        _addresses = payload_format == FwBundle::PAYLOAD_XZ_DETOOLS_ADDRESSES;
        if (_addresses && base_size == 0) { return false; }
        _io = io;
        _payload_size = payload_size;
        _patch_size = patch_size;
        _base_size = base_size;
        _image_size = image_size;
        _sector = sector;
        _payload_at = 0;
        _patch_fed = 0;
        _base_at = 0;
        _image_at = 0;
        _sector_fill = 0;
        _write_failed = false;
        xz_crc32_init();
        _xz = xz_dec_init(XZ_PREALLOC, XZ_DICTIONARY);
        _in = (uint8_t*)malloc(IN_SIZE);
        _out = (uint8_t*)malloc(OUT_SIZE);
        _patch = (struct detools_apply_patch_t*)malloc(sizeof(struct detools_apply_patch_t));
        if (_addresses) { _chunk = (uint8_t*)malloc(FwAddressMap::CHUNK + FwAddressMap::CHUNK / 8); }
        if (_xz == nullptr || _in == nullptr || _out == nullptr || _patch == nullptr || sector == nullptr ||
            (_addresses && _chunk == nullptr)) {
            stop();
            return false;
        }
        _buffer.in = _in;
        _buffer.in_pos = 0;
        _buffer.in_size = 0;
        _buffer.out = _out;
        _buffer.out_pos = 0;
        _buffer.out_size = OUT_SIZE;
        // With an address map the patch starts where the map ends: feed().
        if (!_addresses && detools_apply_patch_init(_patch, from_read, from_seek, patch_size, to_write, this) != 0) {
            stop();
            return false;
        }
        return true;
    }

    Step step() {
        if (!running()) { return Step::Failed; }
        const uint32_t until = _image_at + _sector_fill + BUILD_BYTES_PER_STEP;
        // Every pass uses up payload or gives out patch, so this ends; the
        // count is a second guard.
        for (uint32_t pass = 0; pass < 4 * BUILD_BYTES_PER_STEP; pass++) {
            if (_buffer.in_pos == _buffer.in_size && _payload_at < _payload_size) {
                const uint32_t left = _payload_size - _payload_at;
                const size_t take = left < IN_SIZE ? left : IN_SIZE;
                if (!_io.read_payload(_io.arg, _payload_at, _in, take)) { return fail(); }
                _payload_at += take;
                _buffer.in_pos = 0;
                _buffer.in_size = take;
            }
            const enum xz_ret result = xz_dec_run(_xz, &_buffer);
            if (_buffer.out_pos > 0) {
                _patch_fed += _buffer.out_pos;
                if (_patch_fed > _patch_size) { return fail(); }
                if (!feed(_out, _buffer.out_pos)) { return fail(); }
                _buffer.out_pos = 0;
            }
            if (result == XZ_STREAM_END) { return finish(); }
            if (result != XZ_OK) { return fail(); }
            if (_image_at + _sector_fill >= until) { return Step::More; }
        }
        return Step::More;
    }

    void stop() {
        if (_xz != nullptr) { xz_dec_end(_xz); }
        free(_in);
        free(_out);
        free(_patch);
        free(_chunk);
        free(_map_bytes);
        _xz = nullptr;
        _in = nullptr;
        _out = nullptr;
        _patch = nullptr;
        _chunk = nullptr;
        _map_bytes = nullptr;
        _map = FwAddressMap::Map();
        _map_fill = 0;
        _map_size = 0;
        _chunk_region = -1;
        _head_fill = 0;
        _head_given = false;
    }

private:
    static const size_t IN_SIZE  = FWUPDATE_BUILD_IN_SIZE;
    static const size_t OUT_SIZE = FWUPDATE_BUILD_OUT_SIZE;

    Step fail() {
        stop();
        return Step::Failed;
    }

    // What the stream gives out: the patch; for an address-aware payload its
    // map first.
    bool feed(const uint8_t* data, size_t size) {
        while (_addresses && !_map.loaded() && size > 0) {
            size_t take;
            if (_map_fill < FwAddressMap::HEAD_SIZE) {
                take = FwAddressMap::HEAD_SIZE - _map_fill;
                if (take > size) { take = size; }
                memcpy(_map_head + _map_fill, data, take);
                _map_fill += (uint32_t)take;
                if (_map_fill == FwAddressMap::HEAD_SIZE) {
                    // The patch follows the map: a payload that is all map has none.
                    _map_size = (uint32_t)FwAddressMap::size_from_head(_map_head);
                    if (_map_size == 0 || _map_size >= _patch_size) { return false; }
                    _map_bytes = (uint8_t*)malloc(_map_size);
                    if (_map_bytes == nullptr) { return false; }
                    memcpy(_map_bytes, _map_head, FwAddressMap::HEAD_SIZE);
                }
            } else {
                take = _map_size - _map_fill;
                if (take > size) { take = size; }
                memcpy(_map_bytes + _map_fill, data, take);
                _map_fill += (uint32_t)take;
            }
            data += take;
            size -= take;
            if (_map_bytes != nullptr && _map_fill == _map_size) {
                if (!_map.load(_map_bytes, _map_size, _base_size)) { return false; }
                if (detools_apply_patch_init(_patch, from_read, from_seek, _patch_size - _map_size, to_write, this) != 0) { return false; }
            }
        }
        // detools works out how much patch follows its header (the patch's
        // kind and the image's size, 6 bytes at most) from where the header
        // ends in the bytes it was just given: with a header given in two
        // parts it expects more patch than there is and calls a good patch
        // corrupt at its end. The stream is cut wherever the decompression
        // stops, so the patch's first bytes are collected and given at once.
        if (!_head_given) {
            const uint32_t patch_size = _patch_size - _map_size;
            const size_t want = patch_size < sizeof(_head) ? patch_size : sizeof(_head);
            size_t take = want - _head_fill;
            if (take > size) { take = size; }
            memcpy(_head + _head_fill, data, take);
            _head_fill += (uint8_t)take;
            data += take;
            size -= take;
            if (_head_fill < want) { return true; }
            _head_given = true;
            if (_head_fill > 0 && (detools_apply_patch_process(_patch, _head, _head_fill) != 0 || _write_failed)) { return false; }
        }
        if (size == 0) { return true; }
        return detools_apply_patch_process(_patch, data, size) == 0 && !_write_failed;
    }

    Step finish() {
        // A stream that ended inside the address map held no patch.
        if (_addresses && !_map.loaded()) { return fail(); }
        // All of the payload was the stream, all of the stream was the patch,
        // and the patch gave an image of the size the manifest names.
        const bool all_used = _payload_at == _payload_size && _buffer.in_pos == _buffer.in_size &&
                              _patch_fed == _patch_size;
        const int size = detools_apply_patch_finalize(_patch);
        bool ok = all_used && !_write_failed && size >= 0 && (uint32_t)size == _image_size &&
                  _image_at + _sector_fill == _image_size;
        if (ok && _sector_fill > 0) {
            ok = _io.write_image(_io.arg, _image_at, _sector, _sector_fill);
            _image_at += _sector_fill;
            _sector_fill = 0;
        }
        stop();
        return ok ? Step::Done : Step::Failed;
    }

    // detools reads the base image at a place it moves itself.
    static int from_read(void* arg, uint8_t* out, size_t size) {
        Builder* self = (Builder*)arg;
        if (size > self->_base_size || self->_base_at > self->_base_size - size) { return -1; }
        if (self->_map.loaded()) {
            if (!self->read_rewritten(self->_base_at, out, size)) { return -1; }
        } else if (!self->_io.read_base(self->_io.arg, self->_base_at, out, size)) {
            return -1;
        }
        self->_base_at += (uint32_t)size;
        return 0;
    }
    // The base image as the address map rewrites it. A region is rewritten a
    // chunk at a time, each chunk on its own, so any part can be read without
    // the parts before it; the last chunk is kept, as the patch mostly reads
    // on from where it was. What lies between the regions is read as it is.
    bool read_rewritten(uint32_t at, uint8_t* out, size_t size) {
        while (size > 0) {
            uint32_t next;
            const int index = _map.region_of(at, next);
            size_t take;
            if (index < 0) {
                take = next - at < size ? next - at : size;
                if (!_io.read_base(_io.arg, at, out, take)) { return false; }
            } else {
                const FwAddressMap::Region region = _map.region((uint16_t)index);
                const uint32_t in_region = at - region.offset;
                const uint32_t start = in_region - in_region % FwAddressMap::CHUNK;
                const uint32_t length = region.size - start < FwAddressMap::CHUNK ? region.size - start : FwAddressMap::CHUNK;
                if (_chunk_region != index || _chunk_start != start) {
                    _chunk_region = -1;
                    if (!_io.read_base(_io.arg, region.offset + start, _chunk, length)) { return false; }
                    _map.rewrite_chunk(_chunk, length, region.address + start, region.kind, _chunk + FwAddressMap::CHUNK);
                    _chunk_region = index;
                    _chunk_start = start;
                }
                take = start + length - in_region < size ? start + length - in_region : size;
                memcpy(out, _chunk + (in_region - start), take);
            }
            at += (uint32_t)take;
            out += take;
            size -= take;
        }
        return true;
    }
    static int from_seek(void* arg, int offset) {
        Builder* self = (Builder*)arg;
        const int64_t at = (int64_t)self->_base_at + offset;
        if (at < 0 || at > (int64_t)self->_base_size) { return -1; }
        self->_base_at = (uint32_t)at;
        return 0;
    }
    // The image comes out in order; it is written a sector at a time.
    static int to_write(void* arg, const uint8_t* data, size_t size) {
        Builder* self = (Builder*)arg;
        while (size > 0) {
            if (self->_image_at + self->_sector_fill >= self->_image_size) { self->_write_failed = true; return -1; }
            size_t take = BLOCK_SIZE - self->_sector_fill;
            if (take > size) { take = size; }
            memcpy(self->_sector + self->_sector_fill, data, take);
            self->_sector_fill += (uint32_t)take;
            data += take;
            size -= take;
            if (self->_sector_fill == BLOCK_SIZE) {
                if (!self->_io.write_image(self->_io.arg, self->_image_at, self->_sector, BLOCK_SIZE)) {
                    self->_write_failed = true;
                    return -1;
                }
                self->_image_at += BLOCK_SIZE;
                self->_sector_fill = 0;
            }
        }
        return 0;
    }

    Io        _io = { nullptr, nullptr, nullptr, nullptr };
    uint32_t  _payload_size = 0, _patch_size = 0, _base_size = 0, _image_size = 0;
    uint32_t  _payload_at = 0, _patch_fed = 0, _base_at = 0, _image_at = 0, _sector_fill = 0;
    bool      _write_failed = false;
    uint8_t*  _sector = nullptr;
    uint8_t*  _in = nullptr;
    uint8_t*  _out = nullptr;
    struct xz_dec* _xz = nullptr;
    struct xz_buf  _buffer;
    struct detools_apply_patch_t* _patch = nullptr;
    // For an address-aware payload.
    bool      _addresses = false;
    uint8_t   _map_head[FwAddressMap::HEAD_SIZE];
    uint8_t*  _map_bytes = nullptr;        // the map as the stream gave it; _map reads from it
    uint32_t  _map_fill = 0, _map_size = 0;
    FwAddressMap::Map _map;
    uint8_t*  _chunk = nullptr;            // a rewritten chunk of the base image, and the room to rewrite it in
    uint8_t   _head[8];                    // the patch's first bytes, given to detools at once
    uint8_t   _head_fill = 0;
    bool      _head_given = false;
    int       _chunk_region = -1;          // which chunk that is: none
    uint32_t  _chunk_start = 0;
};

// ─── The receiver ───────────────────────────────────────────────────────────
class Receiver {
public:
    Receiver() {}
    ~Receiver() { drop(); }
    Receiver(const Receiver&) = delete;
    Receiver& operator=(const Receiver&) = delete;

    // Once, at start. `keys` are the node's release keys; all zeros is none.
    void begin(Platform& platform, const uint8_t keys[RELEASE_KEYS][PUBLIC_KEY_LENGTH], uint32_t now_s) {
        _platform = &platform;
        memcpy(_keys, keys, sizeof(_keys));
        _now = now_s;
        new_ticket();
        memset(&_saved, 0, sizeof(_saved));
        if (!_platform->load(_saved)) { memset(&_saved, 0, sizeof(_saved)); }
        xz_crc32_init();

        if (_platform->on_trial()) {
            // The image running was started by an activation and nobody has
            // confirmed it yet.
            _trial_until = now_s + (uint32_t)trial_minutes_of(_saved) * 60;
            _state = State::Trial;
            _self_test_due = true;
            return;
        }
        if (_saved.activated) {
            if (_platform->running_slot() == _saved.activated_slot) {
                // It runs and is no longer on trial: it was confirmed, and
                // the record of that was lost.
                if (_saved.activated_sequence > _saved.floor) { _saved.floor = _saved.activated_sequence; }
                _saved.fell_back = 0;
            } else {
                // The other image runs: the node went back.
                _saved.fallbacks++;
                _saved.fell_back = 1;
            }
            _saved.activated = 0;
            _platform->save(_saved);
        }
        look_at_flash();
    }

    // Often: one small step of whatever is going on.
    void loop(uint32_t now_s) {
        if (_platform == nullptr) { return; }
        _now = now_s;
        if (ticket_expired()) { new_ticket(); }
        if (_restart_at != 0 && now_s >= _restart_at) {
            _restart_at = 0;
            if (_fall_back_on_restart) { _platform->fall_back(); } else { _platform->restart(); }
            return;
        }
        if (_state == State::Trial) {
            if (_self_test_due) {
                _self_test_due = false;
                _self_test_passed = self_test();
            }
            if (now_s >= _trial_until) { _platform->fall_back(); }
            return;
        }
        if (_state == State::Checking) { step_check(); }
        else if (_state == State::Building) { step_build(); }
        else if (_running_hash_wanted && !_running_hash_known) { step_running_hash(); }
    }

    // ── Messages. Each returns whether a status is to be sent in answer. ────
    // The caller has made sure they come from a listed updater: for a data
    // piece after wants() said the piece is of use, so that a piece that is
    // not costs no signature check.

    bool on_offer(const FwBundle::Offer& offer) {
        if (_platform == nullptr) { return false; }
        if (_state == State::Trial || _state == State::Restarting) { _reason = Reason::Busy; return true; }
        if (_have_manifest && same_id(offer.update_id, _manifest.update_id)) { return true; }   // known: say where it is
        if (_state == State::Checking && _from_offer && same_id(offer.update_id, _offered_id)) { return true; }

        const bool continues = _state == State::Offered && same_id(offer.update_id, _offered_id) &&
                               offer.total == _manifest_length;
        if (!continues) {
            if (offer.offset != 0) { _reason = Reason::UnknownUpdate; return true; }
            // A new offer is a command: it needs the ticket.
            if (!take_ticket(offer.ticket)) { return true; }
            drop();
            _manifest_bytes = (uint8_t*)malloc(offer.total);
            if (_manifest_bytes == nullptr) { _state = State::Failed; _reason = Reason::Memory; return true; }
            memcpy(_offered_id, offer.update_id, UPDATE_ID_LENGTH);
            _manifest_length = offer.total;
            _manifest_held = 0;
            _state = State::Offered;
            _reason = Reason::None;
        }
        if (offer.offset != _manifest_held) {
            // Before what is held: a part come again. After it: a part is missing.
            return offer.offset > _manifest_held;
        }
        memcpy(_manifest_bytes + _manifest_held, offer.bytes, offer.length);
        _manifest_held += (uint16_t)offer.length;
        if (_manifest_held < _manifest_length) { return false; }
        _state = State::Checking;
        _check = Check::Verify;
        _from_offer = true;
        return true;
    }

    // Whether a data piece is one the node is waiting for.
    bool wants(const FwBundle::Data& data) const {
        if (_state != State::Receiving || !same_id(data.update_id, _manifest.update_id)) { return false; }
        if (data.block >= _manifest.blocks || stored(data.block)) { return false; }
        if (data.length != FwBundle::piece_length(_manifest, data.block, data.piece)) { return false; }
        return !(data.block == _block_in_hand && (_pieces & (1U << data.piece)));
    }

    bool on_data(const FwBundle::Data& data) {
        if (_platform == nullptr) { return false; }
        if (!wants(data)) { return data.report; }
        if (data.block != _block_in_hand) {
            _block_in_hand = data.block;
            _pieces = 0;
        }
        memcpy(_block + (size_t)data.piece * FwBundle::PIECE_SIZE, data.bytes, data.length);
        _pieces |= (uint16_t)(1U << data.piece);
        const uint8_t count = FwBundle::pieces_of(_manifest, data.block);
        if (_pieces == (uint16_t)((1UL << count) - 1)) { finish_block(); }
        return data.report;
    }

    bool on_command(const FwBundle::Command& command) {
        if (_platform == nullptr) { return false; }
        switch (command.kind) {
            case FwBundle::STATUS_REQUEST:
                return true;
            case FwBundle::INFO_REQUEST:
                _running_hash_wanted = true;
                return false;                       // answered with an info, by the caller
            case FwBundle::ACTIVATE: return take_ticket(command.ticket) ? activate(command) : true;
            case FwBundle::CONFIRM:  return take_ticket(command.ticket) ? confirm(command) : true;
            case FwBundle::CANCEL:   return take_ticket(command.ticket) ? cancel(command) : true;
            default:
                return false;
        }
    }

    // ── What the node says ──────────────────────────────────────────────────

    void status(FwBundle::Status& out) const {
        memset(&out, 0, sizeof(out));
        out.state = _state;
        out.reason = _reason;
        if (_saved.fell_back) { out.flags |= FwBundle::FLAG_FELL_BACK; }
        if (_self_test_passed) { out.flags |= FwBundle::FLAG_SELF_TEST; }
        out.sequence = _saved.floor;
        out.ticket = _ticket;
        if (!_ticket_shown) { _ticket_shown = true; _ticket_shown_at = _now; }
        if (_platform != nullptr && _platform->charging()) { out.flags |= FwBundle::FLAG_CHARGING; }
        if (_state == State::Trial) {
            if (_saved.activated) {
                out.sequence = _saved.activated_sequence;
                memcpy(out.update_id, _saved.activated_id, UPDATE_ID_LENGTH);
            }
        } else if (_state == State::Offered) {
            memcpy(out.update_id, _offered_id, UPDATE_ID_LENGTH);
            out.progress = _manifest_held;
        } else if (_have_manifest || _state == State::Checking) {
            memcpy(out.update_id, _have_manifest ? _manifest.update_id : _offered_id, UPDATE_ID_LENGTH);
            if (_state == State::Receiving) {
                out.progress = (uint16_t)first_missing();
                out.pieces = _block_in_hand == out.progress ? _pieces : 0;
            } else if (_state == State::Building) {
                out.progress = (uint16_t)(_builder.written() / BLOCK_SIZE);
            } else if (_have_manifest) {
                out.progress = (uint16_t)_manifest.blocks;
            }
        }
    }

    void info(FwBundle::Info& out) {
        memset(&out, 0, sizeof(out));
        _running_hash_wanted = true;
        out.hash_known = _running_hash_known;
        if (_running_hash_known) { memcpy(out.image_hash, _running_hash, sizeof(out.image_hash)); }
        out.slot = _platform->running_slot();
        out.image_size = _platform->running_size();
        out.sequence = _state == State::Trial && _saved.activated ? _saved.activated_sequence : _saved.floor;
        strncpy(out.board, _platform->board(), FwBundle::BOARD_MAX);
    }

    State    state() const { return _state; }
    Reason   reason() const { return _reason; }

    // For the commands that are not about an update (NodeSettings.h): they
    // count with the same ticket, and the status carries why one was refused.
    bool take_command_ticket(uint32_t ticket) { return _platform != nullptr && take_ticket(ticket); }
    void note(Reason reason) { _reason = reason; }
    // Nothing in hand that a restart or a change of settings would spoil: no
    // image being built, none about to start, none on trial.
    bool at_rest() const { return _state != State::Building && _state != State::Restarting && _state != State::Trial; }
    uint32_t sequence() const { return _saved.floor; }
    uint16_t fallbacks() const { return _saved.fallbacks; }
    // The share of the payload stored, in ten-thousandths; 0 without an update.
    uint16_t stored_share() const {
        if (!_have_manifest || _manifest.blocks == 0) { return 0; }
        if (_state == State::Ready) { return 10000; }
        return (uint16_t)(blocks_stored() * 10000UL / _manifest.blocks);
    }
    // For telemetry, while an update is received: its blocks, those stored,
    // and the pieces stored of the block whose pieces are coming in.
    uint16_t blocks() const { return _have_manifest ? (uint16_t)_manifest.blocks : 0; }
    uint16_t blocks_stored() const {
        if (!_have_manifest) { return 0; }
        uint16_t count = 0;
        for (uint32_t block = 0; block < _manifest.blocks; block++) { if (stored(block)) { count++; } }
        return count;
    }
    uint8_t pieces_stored() const {
        if (_block_in_hand == NO_BLOCK) { return 0; }
        uint8_t count = 0;
        for (uint16_t pieces = _pieces; pieces != 0; pieces &= (uint16_t)(pieces - 1)) { count++; }
        return count;
    }

    // The update code checked against known answers: a signed manifest read,
    // a changed one refused, a payload built into the image it is to give,
    // and a sector of the staging area erased, written and read back. Run by
    // itself at the start of a trial; a host test calls it too.
    bool self_test();

private:
    enum class Check : uint8_t { None, Verify, BaseHash, Store, Probe, Scan, ImageHash };

    static bool same_id(const uint8_t* a, const uint8_t* b) { return memcmp(a, b, UPDATE_ID_LENGTH) == 0; }
    bool stored(uint32_t block) const { return (_stored[block / 8] >> (block % 8)) & 1; }
    void set_stored(uint32_t block) { _stored[block / 8] |= (uint8_t)(1U << (block % 8)); }
    uint32_t first_missing() const {
        for (uint32_t block = 0; block < _manifest.blocks; block++) { if (!stored(block)) { return block; } }
        return _manifest.blocks;
    }
    uint32_t staging_start() const { return _platform->slot_size() - _platform->staging_size(); }
    uint32_t block_offset(uint32_t block) const { return staging_start() + MANIFEST_AREA + block * BLOCK_SIZE; }
    // ── Tickets ─────────────────────────────────────────────────────────────
    // A command counts only with the ticket the node has now; any command
    // that carries it uses it up, taken or refused, so a recorded one sent
    // again counts for nothing, and neither does one held back until the node
    // is in another state. The ticket lives in memory: a restart draws a new
    // one, and nothing about it has to outlive a restart or trust a clock.
    void new_ticket() {
        const uint32_t old = _ticket;
        do { _ticket = _platform->random32(); } while (_ticket == old);
        _ticket_shown = false;
    }
    bool ticket_expired() const { return _ticket_shown && _now - _ticket_shown_at >= TICKET_LIFE_S; }
    bool take_ticket(uint32_t ticket) {
        if (ticket_expired()) { new_ticket(); }
        if (ticket != _ticket) { _reason = Reason::OldTicket; return false; }
        new_ticket();
        // What the status says next is this command's outcome, not an earlier one's.
        if (_reason == Reason::OldTicket) { _reason = Reason::None; }
        return true;
    }

    // Forgets the update in hand. What is in flash stays.
    void drop() {
        _builder.stop();
        free(_manifest_bytes);
        free(_block);
        _manifest_bytes = nullptr;
        _block = nullptr;
        _manifest_length = 0;
        _manifest_held = 0;
        _have_manifest = false;
        memset(&_manifest, 0, sizeof(_manifest));
        memset(_stored, 0, sizeof(_stored));
        memset(_offered_id, 0, sizeof(_offered_id));
        _block_in_hand = NO_BLOCK;
        _pieces = 0;
        _check = Check::None;
        _from_offer = false;
        _built = false;
        _state = State::Idle;
    }

    // An update that cannot be taken. If it was offered just now, the node
    // returns to what it had in flash before, and keeps the reason.
    void refuse(Reason reason) {
        const bool from_offer = _from_offer;
        drop();
        if (!from_offer) { return; }      // something old in flash: nothing to say about it
        look_at_flash();
        _reason = reason;
        if (_state == State::Idle) { _state = State::Failed; }
    }

    // Starts checking what the staging area holds, if it starts like a bundle.
    void look_at_flash() {
        drop();
        _reason = Reason::None;
        uint8_t header[FwBundle::HEADER_LENGTH];
        if (_platform->staging_size() < MANIFEST_AREA + BLOCK_SIZE || _platform->staging_size() > _platform->slot_size()) { return; }
        if (!_platform->slot_read(staging_start(), header, sizeof(header))) { return; }
        if (memcmp(header, FwBundle::MAGIC, sizeof(FwBundle::MAGIC)) != 0) { return; }
        const uint16_t length = (uint16_t)((header[5] << 8) | header[6]);
        if (length == 0 || length > FwBundle::MANIFEST_MAX) { return; }
        _manifest_bytes = (uint8_t*)malloc(length);
        if (_manifest_bytes == nullptr) { return; }
        if (!_platform->slot_read(staging_start() + FwBundle::HEADER_LENGTH, _manifest_bytes, length)) { drop(); return; }
        _manifest_length = length;
        _manifest_held = length;
        _state = State::Checking;
        _check = Check::Verify;
        _from_offer = false;
    }

    void step_check() {
        switch (_check) {
            case Check::Verify:    check_manifest(); break;
            case Check::BaseHash:  check_base(); break;
            case Check::Store:     store_manifest(); break;
            case Check::Probe:     check_image(); break;
            case Check::Scan:      scan_blocks(); break;
            case Check::ImageHash: check_image(); break;
            default:               refuse(Reason::Storage); break;
        }
    }

    void check_manifest() {
        FwBundle::Manifest manifest;
        const FwBundle::Verdict verdict = FwBundle::read_manifest(_manifest_bytes, _manifest_length, _keys, RELEASE_KEYS, manifest);
        if (verdict != FwBundle::Verdict::Good) {
            refuse(verdict == FwBundle::Verdict::UnknownKey ? Reason::UnknownKey :
                   verdict == FwBundle::Verdict::BadSignature ? Reason::BadSignature :
                   verdict == FwBundle::Verdict::UnknownFormat ? Reason::UnknownFormat : Reason::Malformed);
            return;
        }
        if (_from_offer && !same_id(manifest.update_id, _offered_id)) { refuse(Reason::Malformed); return; }
        if (strcmp(manifest.board, _platform->board()) != 0) { refuse(Reason::WrongBoard); return; }
        if (manifest.sequence <= _saved.floor) { refuse(Reason::OldSequence); return; }
        const uint32_t staging = _platform->staging_size();
        if (staging < MANIFEST_AREA + BLOCK_SIZE || staging > _platform->slot_size()) { refuse(Reason::Storage); return; }
        const uint32_t image_room = _platform->slot_size() - staging;
        if (manifest.image_size > image_room || manifest.payload_size > staging - MANIFEST_AREA ||
            manifest.blocks > BLOCKS_MAX || manifest.patch_size / 2 > manifest.image_size + BLOCK_SIZE ||
            (manifest.delta && manifest.base_size > _platform->slot_size())) {
            refuse(Reason::TooLarge);
            return;
        }
        _block = (uint8_t*)malloc(BLOCK_SIZE);
        if (_block == nullptr) { refuse(Reason::Memory); return; }
        _manifest = manifest;
        _have_manifest = true;
        _hash_at = 0;
        _scan_at = 0;
        _hasher.reset();
        if (manifest.delta) {
            // The image running may have been hashed before, for an info or
            // an earlier offer.
            if (_running_hash_known && _running_hash_size == manifest.base_size) { base_checked(_running_hash); }
            else { _check = Check::BaseHash; }
        } else {
            _check = _from_offer ? Check::Store : Check::Probe;
        }
    }

    // A difference starts from exactly the image that is running.
    void check_base() {
        uint32_t left = HASH_BYTES_PER_STEP;
        while (left > 0 && _hash_at < _manifest.base_size) {
            const uint32_t take = _manifest.base_size - _hash_at < BLOCK_SIZE ? _manifest.base_size - _hash_at : BLOCK_SIZE;
            if (!_platform->running_read(_hash_at, _block, take)) { refuse(Reason::WrongBase); return; }
            _hasher.add(_block, take);
            _hash_at += take;
            left -= take < left ? take : left;
        }
        if (_hash_at < _manifest.base_size) { return; }
        uint8_t hash[HASH_LENGTH];
        _hasher.finish(hash);
        base_checked(hash);
    }

    void base_checked(const uint8_t hash[HASH_LENGTH]) {
        if (!FwBundle::same(hash, _manifest.base_hash, HASH_LENGTH)) { refuse(Reason::WrongBase); return; }
        _check = _from_offer ? Check::Store : Check::Probe;
        _hash_at = 0;
        _hasher.reset();
    }

    // A manifest that came by offer and was found good goes into the staging
    // area, so that it is found again after a restart.
    void store_manifest() {
        uint8_t header[FwBundle::HEADER_LENGTH];
        memcpy(header, FwBundle::MAGIC, sizeof(FwBundle::MAGIC));
        header[5] = (uint8_t)(_manifest_length >> 8);
        header[6] = (uint8_t)_manifest_length;
        const uint32_t at = staging_start();
        if (!_platform->slot_erase(at, MANIFEST_AREA) ||
            !_platform->slot_write(at, header, sizeof(header)) ||
            !_platform->slot_write(at + sizeof(header), _manifest_bytes, _manifest_length)) {
            refuse(Reason::Storage);
            return;
        }
        _check = Check::Probe;
        _hash_at = 0;
        _hasher.reset();
    }

    // Which blocks are there already: those whose bytes match their hash.
    void scan_blocks() {
        for (uint32_t i = 0; i < SCAN_BLOCKS_PER_STEP && _scan_at < _manifest.blocks; i++, _scan_at++) {
            const uint32_t length = FwBundle::block_length(_manifest, _scan_at);
            if (_platform->slot_read(block_offset(_scan_at), _block, length) &&
                FwBundle::block_matches(_manifest, _scan_at, _block, length)) {
                set_stored(_scan_at);
            }
        }
        if (_scan_at < _manifest.blocks) { return; }
        _from_offer = false;
        _block_in_hand = NO_BLOCK;
        _pieces = 0;
        if (first_missing() < _manifest.blocks) {
            _check = Check::None;
            _state = State::Receiving;
            return;
        }
        // Everything is there, and the image is not (it was looked at first).
        start_build();
    }

    // The SHA-256 of what the start of the unused slot holds, against the
    // manifest's: before anything is asked for (Check::Probe), and after a
    // build (Check::ImageHash).
    void check_image() {
        uint32_t left = HASH_BYTES_PER_STEP;
        while (left > 0 && _hash_at < _manifest.image_size) {
            const uint32_t take = _manifest.image_size - _hash_at < BLOCK_SIZE ? _manifest.image_size - _hash_at : BLOCK_SIZE;
            if (!_platform->slot_read(_hash_at, _block, take)) { refuse(Reason::Storage); return; }
            _hasher.add(_block, take);
            _hash_at += take;
            left -= take < left ? take : left;
        }
        if (_hash_at < _manifest.image_size) { return; }
        uint8_t hash[HASH_LENGTH];
        _hasher.finish(hash);
        const bool probing = _check == Check::Probe;
        _check = Check::None;
        if (FwBundle::same(hash, _manifest.image_hash, HASH_LENGTH)) {
            // Just built; or built before a restart; or there all along, as
            // the image before last is: then no block of the payload is needed.
            _from_offer = false;
            _state = State::Ready;
            _reason = Reason::None;
        } else if (probing) {
            _check = Check::Scan;
            _scan_at = 0;
        } else {
            // Built from blocks that all matched, and still not the image:
            // not something another try would mend.
            _state = State::Failed;
            _reason = Reason::BuildFailed;
        }
    }

    void finish_block() {
        const uint32_t block = _block_in_hand;
        const uint32_t length = FwBundle::block_length(_manifest, block);
        _block_in_hand = NO_BLOCK;
        _pieces = 0;
        if (!FwBundle::block_matches(_manifest, block, _block, length)) { _reason = Reason::BlockMismatch; return; }
        const uint32_t at = block_offset(block);
        if (!_platform->slot_erase(at, BLOCK_SIZE) || !_platform->slot_write(at, _block, length)) {
            _reason = Reason::Storage;
            return;
        }
        // Read back: what counts is what the flash holds.
        if (!_platform->slot_read(at, _block, length) || !FwBundle::block_matches(_manifest, block, _block, length)) {
            _reason = Reason::Storage;
            return;
        }
        set_stored(block);
        _reason = Reason::None;
        if (first_missing() == _manifest.blocks) { start_build(); }
    }

    // ── Building ────────────────────────────────────────────────────────────
    static bool read_payload(void* arg, uint32_t offset, uint8_t* out, size_t length) {
        Receiver* self = (Receiver*)arg;
        return self->_platform->slot_read(self->staging_start() + MANIFEST_AREA + offset, out, length);
    }
    static bool read_base(void* arg, uint32_t offset, uint8_t* out, size_t length) {
        return ((Receiver*)arg)->_platform->running_read(offset, out, length);
    }
    static bool write_image(void* arg, uint32_t offset, const uint8_t* data, size_t length) {
        Receiver* self = (Receiver*)arg;
        return self->_platform->slot_erase(offset, BLOCK_SIZE) && self->_platform->slot_write(offset, data, length);
    }

    void start_build() {
        _state = State::Building;
        _check = Check::None;
        _reason = Reason::None;
        const Builder::Io io = { this, read_payload, read_base, write_image };
        if (!_builder.start(io, _manifest.payload_size, _manifest.patch_size,
                            _manifest.delta ? _manifest.base_size : 0, _manifest.image_size, _block,
                            _manifest.payload_format)) {
            _state = State::Failed;
            _reason = Reason::Memory;
        }
    }

    void step_build() {
        if (_check == Check::ImageHash) { check_image(); return; }
        const Builder::Step step = _builder.step();
        if (step == Builder::Step::Failed) {
            _state = State::Failed;
            _reason = Reason::BuildFailed;
        } else if (step == Builder::Step::Done) {
            // What counts is what the flash holds: the image is read back
            // and hashed before it is called ready.
            _built = true;
            _check = Check::ImageHash;
            _hash_at = 0;
            _hasher.reset();
        }
    }

    // The SHA-256 of the image running, for an info.
    void step_running_hash() {
        const uint32_t size = _platform->running_size();
        if (size == 0) { _running_hash_wanted = false; return; }
        uint8_t buffer[512];
        if (_running_hash_at == 0) { _running_hasher.reset(); }
        uint32_t left = HASH_BYTES_PER_STEP;
        while (left > 0 && _running_hash_at < size) {
            const uint32_t take = size - _running_hash_at < sizeof(buffer) ? size - _running_hash_at : (uint32_t)sizeof(buffer);
            if (!_platform->running_read(_running_hash_at, buffer, take)) { _running_hash_wanted = false; _running_hash_at = 0; return; }
            _running_hasher.add(buffer, take);
            _running_hash_at += take;
            left -= take < left ? take : left;
        }
        if (_running_hash_at < size) { return; }
        _running_hasher.finish(_running_hash);
        _running_hash_size = size;
        _running_hash_known = true;
    }

    // ── Commands ────────────────────────────────────────────────────────────
    bool activate(const FwBundle::Command& command) {
        if (_state == State::Trial || _state == State::Restarting) { _reason = Reason::Busy; return true; }
        if (!_have_manifest || !same_id(command.update_id, _manifest.update_id)) { _reason = Reason::UnknownUpdate; return true; }
        if (_state != State::Ready) { _reason = Reason::NotReady; return true; }
        const uint16_t battery = _platform->battery_mv();
        if (battery != 0 && battery < MIN_BATTERY_MV && !_platform->charging()) { _reason = Reason::BatteryLow; return true; }

        uint16_t minutes = command.trial_minutes == 0 ? TRIAL_MINUTES_DEFAULT : command.trial_minutes;
        if (minutes < TRIAL_MINUTES_MIN) { minutes = TRIAL_MINUTES_MIN; }
        if (minutes > TRIAL_MINUTES_MAX) { minutes = TRIAL_MINUTES_MAX; }
        _saved.activated = 1;
        _saved.activated_slot = (uint8_t)(_platform->running_slot() ^ 1);
        _saved.activated_sequence = _manifest.sequence;
        memcpy(_saved.activated_id, _manifest.update_id, UPDATE_ID_LENGTH);
        _saved.trial_minutes = minutes;
        // The record first: a node that restarts into the new image without
        // it would not know how long its trial is.
        if (!_platform->save(_saved) || !_platform->start_unused_slot()) {
            _saved.activated = 0;
            _platform->save(_saved);
            _reason = Reason::Storage;
            return true;
        }
        _state = State::Restarting;
        _reason = Reason::None;
        _restart_at = _now + RESTART_DELAY_S;
        _fall_back_on_restart = false;
        return true;
    }

    bool confirm(const FwBundle::Command& command) {
        if (_state != State::Trial) { return true; }      // nothing on trial: the status says what runs
        if (_saved.activated && !same_id(command.update_id, _saved.activated_id)) { _reason = Reason::UnknownUpdate; return true; }
        if (_self_test_due) { _self_test_due = false; _self_test_passed = self_test(); }
        if (!_self_test_passed) { _reason = Reason::SelfTest; return true; }
        if (!_platform->confirm()) { _reason = Reason::Storage; return true; }
        if (_saved.activated && _saved.activated_sequence > _saved.floor) { _saved.floor = _saved.activated_sequence; }
        _saved.activated = 0;
        _saved.fell_back = 0;
        _platform->save(_saved);
        _state = State::Idle;
        _reason = Reason::None;
        look_at_flash();
        return true;
    }

    bool cancel(const FwBundle::Command& command) {
        if (_state == State::Trial) {
            // On trial: go back to the old image now.
            if (_saved.activated && !same_id(command.update_id, _saved.activated_id)) { _reason = Reason::UnknownUpdate; return true; }
            _restart_at = _now + RESTART_DELAY_S;
            _fall_back_on_restart = true;
            return true;
        }
        if (_state == State::Restarting) { _reason = Reason::Busy; return true; }
        const bool ours = (_have_manifest && same_id(command.update_id, _manifest.update_id)) ||
                          (_state == State::Offered && same_id(command.update_id, _offered_id));
        if (!ours) { _reason = Reason::UnknownUpdate; return true; }
        // The manifest goes from flash too, or the update would be back at
        // the next start.
        if (_have_manifest) { _platform->slot_erase(staging_start(), MANIFEST_AREA); }
        drop();
        _reason = Reason::None;
        return true;
    }

    Platform* _platform = nullptr;
    uint8_t   _keys[RELEASE_KEYS][PUBLIC_KEY_LENGTH];
    Saved     _saved;
    uint32_t  _now = 0;
    uint32_t  _ticket = 0;
    // When a status first gave the ticket out: status() is const, and this
    // is no part of what it reports.
    mutable bool     _ticket_shown = false;
    mutable uint32_t _ticket_shown_at = 0;

    State     _state = State::Idle;
    Reason    _reason = Reason::None;

    // The update in hand.
    uint8_t*  _manifest_bytes = nullptr;
    uint16_t  _manifest_length = 0;
    uint16_t  _manifest_held = 0;
    uint8_t   _offered_id[UPDATE_ID_LENGTH] = { 0 };
    bool      _have_manifest = false;
    FwBundle::Manifest _manifest;
    uint8_t   _stored[BLOCKS_MAX / 8] = { 0 };
    uint8_t*  _block = nullptr;
    uint16_t  _block_in_hand = NO_BLOCK;
    uint16_t  _pieces = 0;

    // Checking and building, a step at a time.
    Check     _check = Check::None;
    bool      _from_offer = false;
    bool      _built = false;
    uint32_t  _hash_at = 0;
    uint32_t  _scan_at = 0;
    FwBundle::Hasher _hasher;
    Builder   _builder;

    // The image running.
    bool      _running_hash_wanted = false;
    bool      _running_hash_known = false;
    uint32_t  _running_hash_at = 0;
    uint32_t  _running_hash_size = 0;
    uint8_t   _running_hash[HASH_LENGTH] = { 0 };
    FwBundle::Hasher _running_hasher;

    // Starting and the trial.
    uint32_t  _restart_at = 0;
    bool      _fall_back_on_restart = false;
    uint32_t  _trial_until = 0;
    bool      _self_test_due = false;
    bool      _self_test_passed = false;
};

// ─── The self-test ──────────────────────────────────────────────────────────
namespace detail {
    struct SelfTestIo {
        const uint8_t* payload;
        size_t   payload_size;
        const uint8_t* base;
        size_t   base_size;
        uint8_t* image;
        size_t   image_room;
    };
    inline bool self_test_payload(void* arg, uint32_t offset, uint8_t* out, size_t length) {
        SelfTestIo* io = (SelfTestIo*)arg;
        if (offset > io->payload_size || length > io->payload_size - offset) { return false; }
        memcpy(out, io->payload + offset, length);
        return true;
    }
    inline bool self_test_base(void* arg, uint32_t offset, uint8_t* out, size_t length) {
        SelfTestIo* io = (SelfTestIo*)arg;
        if (offset > io->base_size || length > io->base_size - offset) { return false; }
        memcpy(out, io->base + offset, length);
        return true;
    }
    inline bool self_test_image(void* arg, uint32_t offset, const uint8_t* data, size_t length) {
        SelfTestIo* io = (SelfTestIo*)arg;
        if (offset > io->image_room || length > io->image_room - offset) { return false; }
        memcpy(io->image + offset, data, length);
        return true;
    }
    // A signed bundle of one block is read, and its payload gives the image
    // its manifest names. `sector` and `image` are BLOCK_SIZE bytes each.
    inline bool self_test_bundle(const uint8_t* manifest_bytes, size_t manifest_size, uint32_t sequence, uint8_t payload_format,
                                 const uint8_t* payload, size_t payload_size, const uint8_t* base, size_t base_size,
                                 uint8_t* sector, uint8_t* image) {
        uint8_t keys[1][PUBLIC_KEY_LENGTH];
        memcpy(keys[0], FwSelfTest::PUBLIC_KEY, PUBLIC_KEY_LENGTH);
        FwBundle::Manifest manifest;
        if (FwBundle::read_manifest(manifest_bytes, manifest_size, keys, 1, manifest) != FwBundle::Verdict::Good) { return false; }
        if (manifest.sequence != sequence || manifest.payload_format != payload_format || manifest.payload_size != payload_size ||
            !manifest.delta || manifest.base_size != base_size || manifest.blocks != 1 || manifest.image_size > BLOCK_SIZE) { return false; }
        if (!FwBundle::block_matches(manifest, 0, payload, payload_size)) { return false; }
        SelfTestIo memory = { payload, payload_size, base, base_size, image, BLOCK_SIZE };
        const Builder::Io io = { &memory, self_test_payload, self_test_base, self_test_image };
        Builder builder;
        if (!builder.start(io, manifest.payload_size, manifest.patch_size, manifest.base_size, manifest.image_size, sector,
                           manifest.payload_format)) { return false; }
        Builder::Step step = Builder::Step::More;
        for (int i = 0; i < 64 && step == Builder::Step::More; i++) { step = builder.step(); }
        if (step != Builder::Step::Done) { return false; }
        uint8_t hash[HASH_LENGTH];
        FwBundle::sha256(image, manifest.image_size, hash);
        return FwBundle::same(hash, manifest.image_hash, HASH_LENGTH);
    }
}

inline bool Receiver::self_test() {
    uint8_t* sector = (uint8_t*)malloc(BLOCK_SIZE);
    uint8_t* image = (uint8_t*)malloc(BLOCK_SIZE);
    bool ok = sector != nullptr && image != nullptr && sizeof(FwSelfTest::MANIFEST) <= BLOCK_SIZE;

    // A signed manifest is read, and the same manifest with a bit changed is not.
    if (ok) {
        uint8_t keys[1][PUBLIC_KEY_LENGTH];
        memcpy(keys[0], FwSelfTest::PUBLIC_KEY, PUBLIC_KEY_LENGTH);
        memcpy(sector, FwSelfTest::MANIFEST, sizeof(FwSelfTest::MANIFEST));
        sector[sizeof(FwSelfTest::MANIFEST) / 2] ^= 0x01;
        FwBundle::Manifest changed;
        ok = FwBundle::read_manifest(sector, sizeof(FwSelfTest::MANIFEST), keys, 1, changed) != FwBundle::Verdict::Good;
    }

    // A payload gives the image its manifest names: a plain difference, and
    // an address-aware one.
    ok = ok && detail::self_test_bundle(FwSelfTest::MANIFEST, sizeof(FwSelfTest::MANIFEST), FwSelfTest::SEQUENCE,
                                        FwBundle::PAYLOAD_XZ_DETOOLS, FwSelfTest::PAYLOAD, sizeof(FwSelfTest::PAYLOAD),
                                        FwSelfTest::BASE, sizeof(FwSelfTest::BASE), sector, image);
    ok = ok && detail::self_test_bundle(FwSelfTest::AWARE_MANIFEST, sizeof(FwSelfTest::AWARE_MANIFEST), FwSelfTest::AWARE_SEQUENCE,
                                        FwBundle::PAYLOAD_XZ_DETOOLS_ADDRESSES, FwSelfTest::AWARE_PAYLOAD, sizeof(FwSelfTest::AWARE_PAYLOAD),
                                        FwSelfTest::AWARE_BASE, sizeof(FwSelfTest::AWARE_BASE), sector, image);

    // The staging area's last sector takes an erase and a write and gives the
    // bytes back. Only where no update can be stored there.
    if (ok && _platform != nullptr && (_state == State::Trial || _state == State::Idle) &&
        _platform->staging_size() >= MANIFEST_AREA + BLOCK_SIZE && _platform->staging_size() <= _platform->slot_size()) {
        const uint32_t at = _platform->slot_size() - BLOCK_SIZE;
        for (uint32_t i = 0; i < BLOCK_SIZE; i++) { sector[i] = (uint8_t)(FwSelfTest::PAYLOAD[i % sizeof(FwSelfTest::PAYLOAD)] ^ i); }
        ok = _platform->slot_erase(at, BLOCK_SIZE) && _platform->slot_write(at, sector, BLOCK_SIZE) &&
             _platform->slot_read(at, image, BLOCK_SIZE) && memcmp(sector, image, BLOCK_SIZE) == 0;
        _platform->slot_erase(at, BLOCK_SIZE);
    }
    free(sector);
    free(image);
    return ok;
}

} // namespace FwUpdate

#endif // FW_RECEIVER_H
