#pragma once

// The interface discovery announce's wire format: its field numbers and the
// small MessagePack encoder that writes them (RETICULUM_BEHAVIOUR.md §5).
// Arduino-free, so it also builds on a host (tests/native/test_discovery_pack.cpp).

#include <cstddef>
#include <cstdint>
#include <cstring>

// ─── Protocol constants (the wire format; every node reads these) ───────────
#define ADV_FIELD_INTERFACE_TYPE  0x00
#define ADV_FIELD_TRANSPORT       0x01
#define ADV_FIELD_REACHABLE_ON    0x02
#define ADV_FIELD_LATITUDE        0x03
#define ADV_FIELD_LONGITUDE       0x04
#define ADV_FIELD_HEIGHT          0x05
#define ADV_FIELD_PORT            0x06
#define ADV_FIELD_IFAC_NETNAME    0x07
#define ADV_FIELD_IFAC_NETKEY     0x08
#define ADV_FIELD_FREQUENCY       0x09
#define ADV_FIELD_BANDWIDTH       0x0A
#define ADV_FIELD_SPREADINGFACTOR 0x0B
#define ADV_FIELD_CODINGRATE      0x0C
#define ADV_FIELD_MODULATION      0x0D
#define ADV_FIELD_CHANNEL         0x0E
// From Reticulum 1.6.1: who made the node, and the stamp costs it asks.
#define ADV_FIELD_PR_COST         0xFA
#define ADV_FIELD_DST_COST        0xFB
#define ADV_FIELD_TRANSPORT_VERS  0xFC
#define ADV_FIELD_TRANSPORT_IMPL  0xFD
#define ADV_FIELD_TRANSPORT_ID    0xFE
#define ADV_FIELD_NAME            0xFF

// The implementation name RGNode gives in its discovery announces. Nodes
// show it, and Reticulum 1.6.1 auto-connects only to the implementations
// it knows, so a node of ours is not taken for Reticulum's own.
#define ADV_IMPLEMENTATION_NAME   "RGNode"

// ─── MessagePack encoder ────────────────────────────────────────────────────
// Minimal encoder covering the types required by the discovery info dict:
// fixmap/map16, fixstr/str8/str16, bin8/16, bool, float64, uint8/16/32, fixint.
// Output is appended to any buffer with append(uint8_t) and
// append(const uint8_t*, size_t): RNS::Bytes on the board.

template <typename Out>
static inline void adv_mp_byte(Out& out, uint8_t b) { out.append(b); }

template <typename Out>
static inline void adv_mp_bytes(Out& out, const uint8_t* p, size_t n) {
    out.append(p, n);
}

template <typename Out>
static inline void adv_mp_be16(Out& out, uint16_t v) {
    adv_mp_byte(out, (v >> 8) & 0xFF);
    adv_mp_byte(out, v & 0xFF);
}

template <typename Out>
static inline void adv_mp_be32(Out& out, uint32_t v) {
    adv_mp_byte(out, (v >> 24) & 0xFF);
    adv_mp_byte(out, (v >> 16) & 0xFF);
    adv_mp_byte(out, (v >> 8)  & 0xFF);
    adv_mp_byte(out, v & 0xFF);
}

template <typename Out>
static inline void adv_mp_map_header(Out& out, uint32_t n) {
    if (n <= 15) {
        adv_mp_byte(out, 0x80 | (uint8_t)n);
    } else if (n <= 0xFFFF) {
        adv_mp_byte(out, 0xde);
        adv_mp_be16(out, (uint16_t)n);
    } else {
        adv_mp_byte(out, 0xdf);
        adv_mp_be32(out, n);
    }
}

template <typename Out>
static inline void adv_mp_uint(Out& out, uint64_t v) {
    if (v <= 0x7F) {
        adv_mp_byte(out, (uint8_t)v);
    } else if (v <= 0xFF) {
        adv_mp_byte(out, 0xcc);
        adv_mp_byte(out, (uint8_t)v);
    } else if (v <= 0xFFFF) {
        adv_mp_byte(out, 0xcd);
        adv_mp_be16(out, (uint16_t)v);
    } else if (v <= 0xFFFFFFFFULL) {
        adv_mp_byte(out, 0xce);
        adv_mp_be32(out, (uint32_t)v);
    } else {
        adv_mp_byte(out, 0xcf);
        for (int i = 7; i >= 0; --i) adv_mp_byte(out, (uint8_t)(v >> (i * 8)));
    }
}

template <typename Out>
static inline void adv_mp_bool(Out& out, bool v) {
    adv_mp_byte(out, v ? 0xc3 : 0xc2);
}

template <typename Out>
static inline void adv_mp_str(Out& out, const char* s) {
    size_t len = (s == nullptr) ? 0 : strlen(s);
    if (len <= 31) {
        adv_mp_byte(out, 0xa0 | (uint8_t)len);
    } else if (len <= 0xFF) {
        adv_mp_byte(out, 0xd9);
        adv_mp_byte(out, (uint8_t)len);
    } else if (len <= 0xFFFF) {
        adv_mp_byte(out, 0xda);
        adv_mp_be16(out, (uint16_t)len);
    } else {
        adv_mp_byte(out, 0xdb);
        adv_mp_be32(out, (uint32_t)len);
    }
    if (len > 0) adv_mp_bytes(out, (const uint8_t*)s, len);
}

template <typename Out>
static inline void adv_mp_bin(Out& out, const uint8_t* p, size_t len) {
    if (len <= 0xFF) {
        adv_mp_byte(out, 0xc4);
        adv_mp_byte(out, (uint8_t)len);
    } else if (len <= 0xFFFF) {
        adv_mp_byte(out, 0xc5);
        adv_mp_be16(out, (uint16_t)len);
    } else {
        adv_mp_byte(out, 0xc6);
        adv_mp_be32(out, (uint32_t)len);
    }
    if (len > 0) adv_mp_bytes(out, p, len);
}

// IEEE-754 binary64, big-endian (msgpack float64, prefix 0xcb).
template <typename Out>
static inline void adv_mp_float64(Out& out, double v) {
    static_assert(sizeof(double) == 8, "msgpack float64 requires IEEE-754 binary64");
    uint8_t buf[8];
    memcpy(buf, &v, 8);
    // Detect host endianness — virtually always little-endian on ESP32.
    const uint16_t endian_test = 1;
    bool host_little = (*reinterpret_cast<const uint8_t*>(&endian_test)) == 1;
    adv_mp_byte(out, 0xcb);
    if (host_little) {
        for (int i = 7; i >= 0; --i) adv_mp_byte(out, buf[i]);
    } else {
        adv_mp_bytes(out, buf, 8);
    }
}

// Pack a small integer key (the field IDs are all <= 0xFF). Values <=127 fit
// as a positive fixint; 0xFE and 0xFF need a uint8 prefix.
template <typename Out>
static inline void adv_mp_key(Out& out, uint8_t key) {
    adv_mp_uint(out, (uint64_t)key);
}

// The four fields that say who made the node and what stamps it asks for
// (RETICULUM_BEHAVIOUR.md §5): the implementation's name, its version, and
// the costs an announce's and a path request's stamps must meet, as numbers
// of 1/256ths. Writes 4 map entries; the caller counts them in the header.
template <typename Out>
static inline void adv_mp_implementation(Out& out, const char* version,
                                         uint16_t announce_cost_256ths, uint16_t path_request_cost_256ths) {
    adv_mp_key(out, ADV_FIELD_TRANSPORT_IMPL);
    adv_mp_str(out, ADV_IMPLEMENTATION_NAME);
    adv_mp_key(out, ADV_FIELD_TRANSPORT_VERS);
    adv_mp_str(out, version);
    adv_mp_key(out, ADV_FIELD_DST_COST);
    adv_mp_float64(out, announce_cost_256ths / 256.0);
    adv_mp_key(out, ADV_FIELD_PR_COST);
    adv_mp_float64(out, path_request_cost_256ths / 256.0);
}
