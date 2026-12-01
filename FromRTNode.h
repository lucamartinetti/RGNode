// FromRTNode.h: what a node updated from RTNode (or from RGNode before 2.0.0
// gave it its own names) carries over to RGNode's names, once, at start.
//
// RTNode kept three things under its name:
//   - the NVS namespace "rtnode": the found stamps, the telemetry replay
//     floor, the advert settings and the copy of the transport identity;
//   - the settings marker "RT" in the EEPROM image, which says the settings
//     are this firmware family's (without it the node opens the setup portal);
//   - the seed of the Bluetooth address, "rtnode-ble".
// RGNode's are "rgnode", "RG" and "rgnode-ble". The namespace's entries are
// copied over and the old ones erased; the marker is rewritten. The address is
// a hash of the chip's MAC and the seed, so it cannot be moved: a node set up
// under the old names is marked, and keeps the old seed and with it the
// address phones know. A node set up new gets the new seed.
//
// A power cut can stop it at any point; the next start finishes it:
//   1. the mark for the old seed, before anything that shows where the node
//      came from is changed;
//   2. the old entries not already under the new name are copied (an entry
//      written since under the new name is newer and stays);
//   3. once all are there, the old namespace is erased;
//   4. the marker is rewritten.
// tests/native/test_from_rtnode.cpp cuts it at every write; tests/qemu_upgrade
// runs it on NVS. Going back to a firmware from before 2.0.0 afterwards finds
// neither the marker nor the namespace it knows, and opens the setup portal.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace from_rtnode {

static const char OLD_NAMESPACE[] = "rtnode";
static const char NAMESPACE[]     = "rgnode";
static const char OLD_BLE_SEED[]  = "rtnode-ble";
// In NAMESPACE: this node keeps the Bluetooth address of the old seed.
static const char OLD_SEED_KEY[]  = "ble_old_seed";
static const uint8_t OLD_MARKER[2] = {0x52, 0x54};   // "RT"
static const uint8_t MARKER[2]     = {0x52, 0x47};   // "RG"

// What the steps need from storage: NVS and the EEPROM image on the board,
// maps in the native test. Every write is committed before it returns true.
struct Store {
    virtual ~Store() {}
    virtual size_t count(const char* ns) = 0;
    virtual bool has(const char* ns, const char* key) = 0;
    // Every entry of `from` whose key `to` lacks, with its type and value.
    virtual bool copy_missing(const char* from, const char* to) = 0;
    virtual bool set_flag(const char* ns, const char* key) = 0;
    virtual bool erase_all(const char* ns) = 0;
    virtual bool marker_is(const uint8_t marker[2]) = 0;
    virtual bool write_marker(const uint8_t marker[2]) = 0;
};

struct Result {
    bool   from_old = false;        // there was something under the old names
    size_t entries = 0;             // entries in the old namespace at start
    bool   marker = false;          // the marker was rewritten
    bool   ok = true;               // every step that had to run did
};

inline Result run(Store& store) {
    Result r;
    const bool old_marker = store.marker_is(OLD_MARKER);
    r.entries = store.count(OLD_NAMESPACE);
    r.from_old = old_marker || r.entries > 0;
    if (!r.from_old) return r;

    if (!store.has(NAMESPACE, OLD_SEED_KEY) && !store.set_flag(NAMESPACE, OLD_SEED_KEY)) {
        r.ok = false;
        return r;   // nothing else yet: the next start tries again with all of it
    }
    if (r.entries > 0) {
        if (store.copy_missing(OLD_NAMESPACE, NAMESPACE)) {
            if (!store.erase_all(OLD_NAMESPACE)) r.ok = false;
        } else {
            r.ok = false;
        }
    }
    if (old_marker) {
        if (store.write_marker(MARKER)) r.marker = true;
        else r.ok = false;
    }
    return r;
}

}  // namespace from_rtnode

#if defined(ARDUINO) && defined(ESP32)
#include <vector>
#include <nvs.h>
#include "NvsStorage.h"

namespace from_rtnode {

// NVS, and the marker's two bytes in the EEPROM image (begun already).
struct NvsStore : Store {
    NvsStore(int marker0, int marker1) : m0(marker0), m1(marker1) {}

    size_t count(const char* ns) override {
        nvs_storage::ensure_started();
        size_t n = 0;
        nvs_iterator_t it = nullptr;
        esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, ns, NVS_TYPE_ANY, &it);
        while (e == ESP_OK) { n++; e = nvs_entry_next(&it); }
        nvs_release_iterator(it);
        return n;
    }

    bool has(const char* ns, const char* key) override {
        Preferences p;
        if (!p.begin(ns, true)) return false;
        const bool found = p.isKey(key);
        p.end();
        return found;
    }

    bool copy_missing(const char* from, const char* to) override {
        std::vector<nvs_entry_info_t> entries;
        nvs_iterator_t it = nullptr;
        esp_err_t e = nvs_entry_find(NVS_DEFAULT_PART_NAME, from, NVS_TYPE_ANY, &it);
        while (e == ESP_OK) {
            nvs_entry_info_t info;
            if (nvs_entry_info(it, &info) == ESP_OK) entries.push_back(info);
            e = nvs_entry_next(&it);
        }
        nvs_release_iterator(it);
        if (e != ESP_ERR_NVS_NOT_FOUND) return false;

        nvs_handle_t src, dst;
        if (nvs_open(from, NVS_READONLY, &src) != ESP_OK) return false;
        if (nvs_open(to, NVS_READWRITE, &dst) != ESP_OK) { nvs_close(src); return false; }
        bool ok = true;
        for (const nvs_entry_info_t& entry : entries) {
            if (nvs_find_key(dst, entry.key, nullptr) == ESP_OK) continue;
            ok = copy_one(src, dst, entry.key, entry.type) && nvs_commit(dst) == ESP_OK && ok;
        }
        nvs_close(dst);
        nvs_close(src);
        return ok;
    }

    bool set_flag(const char* ns, const char* key) override {
        Preferences p;
        if (!p.begin(ns, false)) return false;
        const bool ok = p.putUChar(key, 1) == 1;
        p.end();
        return ok;
    }

    bool erase_all(const char* ns) override {
        nvs_handle_t h;
        if (nvs_open(ns, NVS_READWRITE, &h) != ESP_OK) return false;
        const bool ok = nvs_erase_all(h) == ESP_OK && nvs_commit(h) == ESP_OK;
        nvs_close(h);
        return ok;
    }

    bool marker_is(const uint8_t marker[2]) override {
        return EEPROM.read(m0) == marker[0] && EEPROM.read(m1) == marker[1];
    }

    bool write_marker(const uint8_t marker[2]) override {
        EEPROM.write(m0, marker[0]);
        EEPROM.write(m1, marker[1]);
        return EEPROM.commit() && marker_is(marker);
    }

private:
    static bool copy_one(nvs_handle_t src, nvs_handle_t dst, const char* key, nvs_type_t type) {
        switch (type) {
#define FROM_RTNODE_COPY(TYPE, T, GET, SET) \
        case TYPE: { T v; return GET(src, key, &v) == ESP_OK && SET(dst, key, v) == ESP_OK; }
        FROM_RTNODE_COPY(NVS_TYPE_U8,  uint8_t,  nvs_get_u8,  nvs_set_u8)
        FROM_RTNODE_COPY(NVS_TYPE_I8,  int8_t,   nvs_get_i8,  nvs_set_i8)
        FROM_RTNODE_COPY(NVS_TYPE_U16, uint16_t, nvs_get_u16, nvs_set_u16)
        FROM_RTNODE_COPY(NVS_TYPE_I16, int16_t,  nvs_get_i16, nvs_set_i16)
        FROM_RTNODE_COPY(NVS_TYPE_U32, uint32_t, nvs_get_u32, nvs_set_u32)
        FROM_RTNODE_COPY(NVS_TYPE_I32, int32_t,  nvs_get_i32, nvs_set_i32)
        FROM_RTNODE_COPY(NVS_TYPE_U64, uint64_t, nvs_get_u64, nvs_set_u64)
        FROM_RTNODE_COPY(NVS_TYPE_I64, int64_t,  nvs_get_i64, nvs_set_i64)
#undef FROM_RTNODE_COPY
        case NVS_TYPE_STR: {
            size_t length = 0;
            if (nvs_get_str(src, key, nullptr, &length) != ESP_OK) return false;
            std::vector<char> value(length);
            return nvs_get_str(src, key, value.data(), &length) == ESP_OK
                && nvs_set_str(dst, key, value.data()) == ESP_OK;
        }
        case NVS_TYPE_BLOB: {
            size_t length = 0;
            if (nvs_get_blob(src, key, nullptr, &length) != ESP_OK) return false;
            std::vector<uint8_t> value(length ? length : 1);
            return nvs_get_blob(src, key, value.data(), &length) == ESP_OK
                && nvs_set_blob(dst, key, value.data(), length) == ESP_OK;
        }
        default:
            return false;
        }
    }

    int m0, m1;
};

// For the Bluetooth address: true on a node set up under the old names.
inline bool keeps_old_ble_seed() {
    Preferences p;
    if (!p.begin(NAMESPACE, true)) return false;
    const bool old = p.isKey(OLD_SEED_KEY);
    p.end();
    return old;
}

}  // namespace from_rtnode
#endif
