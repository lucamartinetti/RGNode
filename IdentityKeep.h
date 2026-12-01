// IdentityKeep.h: a second copy of the transport identity, outside the
// filesystem.
//
// The node's address is the hash of its transport identity, which Reticulum
// keeps in the file `transport_identity`. FileSystem::init() formats the
// partition when it cannot mount it, and when a test write fails (a full
// filesystem as well as a damaged one); Transport then makes a new identity,
// and the node comes back under a new address that no peer, path or
// collector knows. So the identity's private key (64 bytes: the X25519 key
// and the Ed25519 seed) is also kept in NVS, and put back before Reticulum
// starts when the file is gone. The copy follows the file: the file, when
// it holds a key, is the identity.
//
// NVS is no more protected than the filesystem: both are plain flash, and
// a full flash erase clears both.
#pragma once

#include <Bytes.h>
#include <Identity.h>
#include <Log.h>
#include <Reticulum.h>
#include <Transport.h>
#include <Utilities/OS.h>

#include <cstdio>

namespace identity_keep {

static const size_t KEY_SIZE = 64;

// Where the second copy lives (NVS on the board).
struct Copy {
    virtual ~Copy() {}
    virtual RNS::Bytes get() = 0;
    virtual bool put(const RNS::Bytes& key) = 0;
};

inline void path(char* out, size_t size) {
    snprintf(out, size, "%s/transport_identity", RNS::Reticulum::_storagepath);
}

// After the Reticulum instance is made (it sets the storage path) and before
// it starts: when the file holds no key and the copy does, the file gets the
// copy. True when it did.
inline bool restore(Copy& copy) {
    char file[RNS::Type::Reticulum::FILEPATH_MAXSIZE + 24];
    path(file, sizeof(file));
    RNS::Bytes held;
    if (RNS::Utilities::OS::file_exists(file)) RNS::Utilities::OS::read_file(file, held);
    if (held.size() == KEY_SIZE) return false;
    const RNS::Bytes kept = copy.get();
    if (kept.size() != KEY_SIZE) return false;
    if (RNS::Utilities::OS::write_file(file, kept) != KEY_SIZE) {
        HEAD("Transport identity: the file is gone and could not be written back from NVS", RNS::LOG_CRITICAL);
        return false;
    }
    HEAD("Transport identity: the file was gone; put back from NVS (same address)", RNS::LOG_CRITICAL);
    return true;
}

// After Reticulum started: the copy follows the identity in use. True when
// it wrote the copy.
inline bool keep(Copy& copy) {
    const RNS::Identity& identity = RNS::Transport::identity();
    if (!identity) return false;
    const RNS::Bytes key = identity.get_private_key();
    if (key.size() != KEY_SIZE) return false;
    if (copy.get() == key) return false;
    if (!copy.put(key)) {
        HEAD("Transport identity: could not keep a copy in NVS", RNS::LOG_ERROR);
        return false;
    }
    return true;
}

}  // namespace identity_keep

#if defined(ARDUINO) && defined(ESP32)
#include "NvsStorage.h"   // Preferences, on ESP-IDF's NVS

namespace identity_keep {

// Stays "rtnode" after the rename to rttNode: nodes updated from RTNode keep what they stored here (tests/kept_names.sh).
// NVS namespace "rtnode" (shared with telemetry, stamps and the advert
// stamp, under other keys).
struct NvsCopy : Copy {
    RNS::Bytes get() override {
        Preferences prefs;
        if (!prefs.begin("rtnode", true)) return RNS::Bytes();
        RNS::Bytes out;
        if (prefs.getBytesLength("transport_id") == KEY_SIZE) {
            uint8_t buf[KEY_SIZE];
            if (prefs.getBytes("transport_id", buf, KEY_SIZE) == KEY_SIZE) out.assign(buf, KEY_SIZE);
        }
        prefs.end();
        return out;
    }
    bool put(const RNS::Bytes& key) override {
        Preferences prefs;
        if (!prefs.begin("rtnode", false)) return false;
        const bool ok = prefs.putBytes("transport_id", key.data(), key.size()) == key.size();
        prefs.end();
        return ok;
    }
};

}  // namespace identity_keep
#endif
