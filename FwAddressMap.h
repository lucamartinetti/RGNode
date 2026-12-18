// ─────────────────────────────────────────────────────────────────────────────
//  FwAddressMap.h — the base image with its addresses moved (payload format 2)
//
//  New code moves what is behind it, and every call, constant load and stored
//  address that points across the move changes. Most of a plain difference
//  between two images is that (FIRMWARE_UPDATE.md, "An address-aware
//  difference"). A payload of format 2 starts with a short map: where the
//  regions of the base image are loaded, which values count as addresses,
//  and how far things moved. The node rewrites its own image with it, a
//  chunk at a time as the patch reads it, and the patch that follows was
//  made against the image rewritten so.
//
//  The rewriting is a fixed rule over bytes, the same here and in
//  tools/rgnode_bundle.py (AddressMap.rewrite_chunk). It does not have to
//  find every address, nor only addresses: what it gets wrong the patch puts
//  right, and the image that comes out is checked against the manifest's
//  hash as any other. A map can therefore do no harm beyond a build that
//  fails; it is still checked before it is used, so that nothing here reads
//  or writes outside what it was given.
//
//  Knows nothing about the board, the flash or the patch; runs on a host
//  (tests/native/test_fw_address_map.cpp).
// ─────────────────────────────────────────────────────────────────────────────
#ifndef FW_ADDRESS_MAP_H
#define FW_ADDRESS_MAP_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace FwAddressMap {

static const size_t   HEAD_SIZE    = 12;      // the magic and the three counts
static const uint32_t CHUNK        = 4096;    // a region is rewritten in pieces of this size, each on its own
static const uint16_t REGIONS_MAX  = 16;
static const uint16_t RANGES_MAX   = 16;
static const uint16_t MOVES_MAX    = 1024;
static const size_t   SIZE_MAX_ALL = HEAD_SIZE + 16 * (size_t)REGIONS_MAX + 8 * (size_t)RANGES_MAX + 8 * (size_t)MOVES_MAX;
static const uint8_t  KIND_WORDS   = 0;       // stored addresses only
static const uint8_t  KIND_CODE    = 1;       // Xtensa instructions too

inline uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline void put_le32(uint8_t* p, uint32_t value) {
    p[0] = (uint8_t)value;
    p[1] = (uint8_t)(value >> 8);
    p[2] = (uint8_t)(value >> 16);
    p[3] = (uint8_t)(value >> 24);
}

struct Region {
    uint32_t offset;     // in the image
    uint32_t size;
    uint32_t address;    // where its first byte is loaded
    uint8_t  kind;
};

// The size of the whole map, from its first HEAD_SIZE bytes; 0 when they are
// not the start of a map this code takes.
inline size_t size_from_head(const uint8_t* head) {
    if (head[0] != 'R' || head[1] != 'G' || head[2] != 'A' || head[3] != 0x01) { return 0; }
    const uint16_t regions = (uint16_t)(head[4] | (head[5] << 8));
    const uint16_t ranges  = (uint16_t)(head[6] | (head[7] << 8));
    const uint16_t moves   = (uint16_t)(head[8] | (head[9] << 8));
    if (head[10] != 0 || head[11] != 0) { return 0; }
    if (regions > REGIONS_MAX || ranges > RANGES_MAX || moves > MOVES_MAX) { return 0; }
    return HEAD_SIZE + 16 * (size_t)regions + 8 * (size_t)ranges + 8 * (size_t)moves;
}

class Map {
public:
    // `data` is the whole map, `size` what size_from_head() said; the map
    // keeps reading from it. False for a map that is not in order for an
    // image of `base_size` bytes.
    bool load(const uint8_t* data, size_t size, uint32_t base_size) {
        _data = nullptr;
        if (data == nullptr || size < HEAD_SIZE || size_from_head(data) != size) { return false; }
        _regions = (uint16_t)(data[4] | (data[5] << 8));
        _ranges  = (uint16_t)(data[6] | (data[7] << 8));
        _moves   = (uint16_t)(data[8] | (data[9] << 8));
        _region_at = data + HEAD_SIZE;
        _range_at  = _region_at + 16 * (size_t)_regions;
        _move_at   = _range_at + 8 * (size_t)_ranges;
        // Regions one after the other inside the image, none empty.
        uint32_t end = 0;
        for (uint16_t i = 0; i < _regions; i++) {
            const Region r = region(i);
            if (r.offset < end || r.size == 0 || r.size > base_size || r.offset > base_size - r.size ||
                le32(_region_at + 16 * (size_t)i + 12) > KIND_CODE) { return false; }
            end = r.offset + r.size;
        }
        for (uint16_t i = 0; i < _ranges; i++) {
            if (le32(_range_at + 8 * (size_t)i) >= le32(_range_at + 8 * (size_t)i + 4)) { return false; }
        }
        // The moves by rising address, for the search.
        for (uint16_t i = 0; i + 1 < _moves; i++) {
            if (le32(_move_at + 8 * (size_t)i) >= le32(_move_at + 8 * (size_t)(i + 1))) { return false; }
        }
        _data = data;
        return true;
    }

    bool loaded() const { return _data != nullptr; }
    uint16_t regions() const { return _regions; }

    Region region(uint16_t index) const {
        const uint8_t* p = _region_at + 16 * (size_t)index;
        Region r;
        r.offset = le32(p);
        r.size = le32(p + 4);
        r.address = le32(p + 8);
        r.kind = (uint8_t)le32(p + 12);
        return r;
    }

    // The region holding the image's byte at `offset`: its index, or -1. With
    // -1, `next` is where the first region after `offset` starts, or
    // 0xFFFFFFFF when there is none.
    int region_of(uint32_t offset, uint32_t& next) const {
        next = 0xFFFFFFFFUL;
        for (uint16_t i = 0; i < _regions; i++) {
            const Region r = region(i);
            if (offset < r.offset) { next = r.offset; return -1; }
            if (offset - r.offset < r.size) { return (int)i; }
        }
        return -1;
    }

    // How far what was at `address` moved: the shift of the last move at or
    // before it, 0 before the first.
    int32_t shift(uint32_t address) const {
        uint16_t low = 0, high = _moves;      // the answer is the move before `low`
        while (low < high) {
            const uint16_t middle = (uint16_t)(low + (high - low) / 2);
            if (le32(_move_at + 8 * (size_t)middle) <= address) { low = (uint16_t)(middle + 1); } else { high = middle; }
        }
        if (low == 0) { return 0; }
        return (int32_t)le32(_move_at + 8 * (size_t)(low - 1) + 4);
    }

    bool is_address(uint32_t value) const {
        for (uint16_t i = 0; i < _ranges; i++) {
            const uint8_t* p = _range_at + 8 * (size_t)i;
            if (value >= le32(p) && value < le32(p + 4)) { return true; }
        }
        return false;
    }

    // Rewrites a chunk of a region where it lies: `size` bytes (CHUNK at
    // most) whose first is loaded at `address`. `taken` is CHUNK / 8 bytes of
    // the caller's to work in.
    void rewrite_chunk(uint8_t* data, size_t size, uint32_t address, uint8_t kind, uint8_t* taken) const {
        if (size > CHUNK) { return; }
        memset(taken, 0, CHUNK / 8);
        // Stored addresses: every aligned word whose value is an address.
        for (size_t at = (size_t)((0 - address) & 3); at + 4 <= size; at += 4) {
            const uint32_t value = le32(data + at);
            if (!is_address(value)) { continue; }
            for (size_t i = at; i < at + 4; i++) { taken[i >> 3] |= (uint8_t)(1 << (i & 7)); }
            const int32_t moved = shift(value);
            if (moved != 0) { put_le32(data + at, value + (uint32_t)moved); }
        }
        if (kind != KIND_CODE) { return; }
        // Instructions, one after the other from the start of the chunk: the
        // calls and the constant loads, which name their target by its
        // distance. A stored address is stepped over a byte at a time. The
        // bytes read here are never ones rewritten above (they are taken) or
        // by an earlier instruction (they are behind).
        size_t at = 0;
        while (at + 3 <= size) {
            if (is_taken(taken, at)) { at++; continue; }
            const uint8_t op0 = data[at] & 15;
            if ((op0 == 5 || op0 == 1) && !is_taken(taken, at + 1) && !is_taken(taken, at + 2)) {
                const uint32_t pc = address + (uint32_t)at;
                const uint32_t new_pc = pc + (uint32_t)shift(pc);
                if (op0 == 5) {
                    // CALL0, CALL4, CALL8, CALL12: 18 bits, in words, from the next aligned word.
                    uint32_t word = (uint32_t)data[at] | ((uint32_t)data[at + 1] << 8) | ((uint32_t)data[at + 2] << 16);
                    int32_t offset = (int32_t)(word >> 6);
                    if (offset & 0x20000) { offset -= 0x40000; }
                    const uint32_t target = (pc & ~(uint32_t)3) + 4 + ((uint32_t)offset << 2);
                    if (is_address(target)) {
                        const int64_t distance = (int64_t)(uint32_t)(target + (uint32_t)shift(target)) -
                                                 ((int64_t)(new_pc & ~(uint32_t)3) + 4);
                        if ((distance & 3) == 0) {
                            const int64_t new_offset = distance / 4;
                            if (new_offset != offset && new_offset >= -0x20000 && new_offset < 0x20000) {
                                word = (word & 0x3F) | (((uint32_t)new_offset & 0x3FFFF) << 6);
                                data[at] = (uint8_t)word;
                                data[at + 1] = (uint8_t)(word >> 8);
                                data[at + 2] = (uint8_t)(word >> 16);
                            }
                        }
                    }
                } else {
                    // L32R: 16 bits, in words, always backwards.
                    const uint32_t offset = (uint32_t)data[at + 1] | ((uint32_t)data[at + 2] << 8);
                    const uint32_t target = ((pc + 3) & ~(uint32_t)3) + ((offset - 0x10000) << 2);
                    if (is_address(target)) {
                        const int64_t distance = (int64_t)(uint32_t)(target + (uint32_t)shift(target)) -
                                                 (((int64_t)new_pc + 3) & ~(int64_t)3);
                        if ((distance & 3) == 0) {
                            const int64_t new_offset = distance / 4 + 0x10000;
                            if (new_offset != (int64_t)offset && new_offset >= 0 && new_offset < 0x10000) {
                                data[at + 1] = (uint8_t)new_offset;
                                data[at + 2] = (uint8_t)(new_offset >> 8);
                            }
                        }
                    }
                }
            }
            at += op0 >= 8 ? 2 : 3;
        }
    }

private:
    static bool is_taken(const uint8_t* taken, size_t at) { return (taken[at >> 3] >> (at & 7)) & 1; }

    const uint8_t* _data = nullptr;
    const uint8_t* _region_at = nullptr;
    const uint8_t* _range_at = nullptr;
    const uint8_t* _move_at = nullptr;
    uint16_t _regions = 0, _ranges = 0, _moves = 0;
};

} // namespace FwAddressMap

#endif // FW_ADDRESS_MAP_H
