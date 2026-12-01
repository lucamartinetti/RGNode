// ─────────────────────────────────────────────────────────────────────────────
//  StampStore.h — keeps this node's announce stamps across restarts
//
//  From Reticulum 1.6 an announce carries a proof-of-work stamp
//  (RETICULUM_BEHAVIOUR.md §8). A destination's stamp is the same for every
//  announce it makes, and takes minutes to find on an ESP32, so Transport
//  finds it once and hands it here to keep: in NVS, next to the interface
//  discovery stamp that Advertise.h keeps.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef STAMP_STORE_H
#define STAMP_STORE_H

#ifdef FIREWALL_MODE

#include <Arduino.h>
#include <Bytes.h>
#include <Transport.h>
#include <NetStamp.h>
#include <Log.h>
#include <stdio.h>

#if defined(ESP32)
    #include "NvsStorage.h"   // Preferences, on ESP-IDF's NVS

// Stays "rtnode" after the rename to rttNode: nodes updated from RTNode keep what they stored here (tests/kept_names.sh).
static const char* STAMP_STORE_NVS_NS = "rtnode";

// One key per destination: "ns" and the first 12 hex digits of its hash
// (an NVS key holds 15 characters).
static void stamp_store_key(const RNS::Bytes& destination_hash, char key[16]) {
    snprintf(key, 16, "ns%.12s", destination_hash.toHex().c_str());
}

// Transport checks what this returns against the destination before using it.
static bool stamp_store_load(const RNS::Bytes& destination_hash, uint8_t* stamp) {
    char key[16];
    stamp_store_key(destination_hash, key);
    Preferences prefs;
    if (!prefs.begin(STAMP_STORE_NVS_NS, true)) return false; // read-only
    bool loaded = prefs.getBytesLength(key) == RNS::NetStamp::STAMP_LENGTH &&
                  prefs.getBytes(key, stamp, RNS::NetStamp::STAMP_LENGTH) == RNS::NetStamp::STAMP_LENGTH;
    prefs.end();
    return loaded;
}

static void stamp_store_save(const RNS::Bytes& destination_hash, const uint8_t* stamp) {
    char key[16];
    stamp_store_key(destination_hash, key);
    Preferences prefs;
    if (!prefs.begin(STAMP_STORE_NVS_NS, false)) return;
    prefs.putBytes(key, stamp, RNS::NetStamp::STAMP_LENGTH);
    prefs.end();
    RNS::verbose(std::string("[StampStore] Saved announce stamp to NVS as ") + key);
}
#endif

// Call before Reticulum starts: the first announce is made as it does.
inline void stamp_store_init() {
#if defined(ESP32)
    RNS::Transport::set_stamp_store(stamp_store_load, stamp_store_save);
#endif
}

#endif // FIREWALL_MODE
#endif // STAMP_STORE_H
