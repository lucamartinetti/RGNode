// ─────────────────────────────────────────────────────────────────────────────
//  RadioNeighbours.h — who is heard by radio, how well, and through whom
//
//  Two small tables, filled from the announces this node receives over LoRa
//  and Bluetooth: the nodes heard directly, with their signal; and the nodes
//  heard through a relay, with that relay, the hops, and the signal of the
//  last leg, from the relay to here. Each is sent to a telemetry requester
//  that asks for it, in LXMF messages of its own (RADIO_NEIGHBOURS.md has
//  what each value means).
//
//  The node only listens for them: it sends nothing to find its neighbours,
//  and nothing about routing uses the tables.
//
//  This file is the tables and their bytes on the wire. It knows no Reticulum
//  and no Arduino and never touches the heap: TelemetryResponder.h says what
//  goes in and answers the requests, and tests/native/test_radio_neighbours.cpp
//  runs the tables on a host.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef RADIO_NEIGHBOURS_H
#define RADIO_NEIGHBOURS_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "LxmfLite.h"

namespace RadioNeighbours {

static const size_t   ID_LENGTH      = 16;   // an identity's hash
static const uint8_t  DIRECT_PLACES  = 16;
static const uint8_t  RELAYED_PLACES = 32;
// While a node was heard directly less than this ago, copies of its announces
// that a relay passes on are not entered: every neighbour's come back so.
static const uint32_t DIRECT_COUNTS_S = 6UL * 60 * 60;

// What a node was heard over (as RNS::RadioSignal has it).
static const uint8_t LORA = 1;
static const uint8_t BLE  = 2;

// ─── The messages ───────────────────────────────────────────────────────────
// Each is the custom data of an LXMF message (LxmfLite::read_custom()) whose
// custom type is CUSTOM_TYPE. Numbers are big-endian; the first byte is the
// kind. A request may have a second byte: how many entries to pass over, for
// what did not fit the reply before.
static const char    CUSTOM_TYPE[]      = "rgnb";
static const size_t  CUSTOM_TYPE_LENGTH = 4;
static const uint8_t DIRECT_REQUEST  = 0x01;     // from the requester
static const uint8_t RELAYED_REQUEST = 0x02;
static const uint8_t DIRECT_TABLE    = 0x11;     // from the node
static const uint8_t RELAYED_TABLE   = 0x12;

// Both tables begin with: kind, entries kept, places, entries passed over,
// entries that gave their place to another (3 bytes), and how long the table
// has been kept, in seconds (4). Entries follow, those heard last first, as
// many as fit. Ages are in seconds, in 3 bytes.
//   Direct: identity (16), medium, signal (8), samples (2), ages of the last
//     and the first (3 each); with ON_DEVICE in the medium, the transport id
//     of the device the node runs on follows (16).
//   Relayed: first a count of relays and their transport ids (16 each); then
//     entries: identity (16), hops, medium << 4 | which relay, signal (8),
//     samples (2), ages of the last and the first (3 each).
// Signal: RSSI last, smoothed, lowest, highest (dBm below zero), SNR the same
// four (quarters of a dB, signed).
static const size_t   HEADER_LENGTH  = 1 + 1 + 1 + 1 + 3 + 4;
static const size_t   SIGNAL_LENGTH  = 8;
static const size_t   DIRECT_LENGTH  = ID_LENGTH + 1 + SIGNAL_LENGTH + 2 + 3 + 3;
static const size_t   RELAYED_LENGTH = ID_LENGTH + 1 + 1 + SIGNAL_LENGTH + 2 + 3 + 3;
static const uint8_t  ON_DEVICE      = 0x80;       // in a direct entry's medium: its device follows
static const uint8_t  RELAYS_MAX     = 15;         // what the relay's four bits count to
static const uint32_t AGE_MAX        = 0xFFFFFF;   // the longest age said: this long, or longer
static const uint8_t  RSSI_NONE      = 0xFF;       // no figure
static const int8_t   SNR_NONE       = -128;       // no figure: Bluetooth has no SNR

// What fits one packet beside the type.
static const size_t   REPLY_MAX = LxmfLite::custom_data_max(CUSTOM_TYPE_LENGTH);
static_assert(HEADER_LENGTH + 8 * DIRECT_LENGTH <= REPLY_MAX, "a reply has room for eight direct neighbours");

// How long after `from` is `to`, in seconds, on a clock that may wrap round
// at 32 bits. 0 when `to` is the earlier one.
static inline uint32_t since(uint32_t from, uint32_t to) { return (int32_t)(to - from) > 0 ? to - from : 0; }

static inline void put(uint8_t*& at, uint32_t value, uint8_t bytes) {
    for (int shift = 8 * (bytes - 1); shift >= 0; shift -= 8) { *at++ = (uint8_t)(value >> shift); }
}

// The signal of one entry over its samples.
class Signal {
public:
    // One reading, in dBm and dB; NAN for a figure the radio did not give.
    // `newest`: not older than those before it.
    void add(float rssi_dbm, float snr_db, bool newest) {
        if (!isnan(rssi_dbm)) { _rssi.add(clamp(-rssi_dbm, 0, RSSI_NONE - 1), newest); }
        if (!isnan(snr_db))   { _snr.add(clamp(snr_db * 4, SNR_NONE + 1, 127), newest); }
    }
    void write(uint8_t*& at) const {
        // RSSI is kept as dBm below zero: its lowest is the largest number.
        if (_rssi.known) { at[0] = (uint8_t)_rssi.last; at[1] = (uint8_t)_rssi.smoothed(); at[2] = (uint8_t)_rssi.most; at[3] = (uint8_t)_rssi.least; }
        else { memset(at, RSSI_NONE, 4); }
        if (_snr.known) { at[4] = (uint8_t)_snr.last; at[5] = (uint8_t)_snr.smoothed(); at[6] = (uint8_t)_snr.least; at[7] = (uint8_t)_snr.most; }
        else { memset(at + 4, (uint8_t)SNR_NONE, 4); }
        at += SIGNAL_LENGTH;
    }

private:
    static int16_t clamp(float value, int low, int high) {
        return (int16_t)(value <= low ? low : value >= high ? high : lroundf(value));
    }
    struct Figure {
        // A smoothed value moves an eighth of the way to each new one. It is
        // kept in 64ths, so that rounding never holds it half a unit off.
        static const int UNIT  = 64;
        static const int SHARE = 8;
        bool    known = false;
        int16_t last = 0, least = 0, most = 0, smooth = 0;
        void add(int16_t value, bool newest) {
            if (!known) { known = true; last = least = most = value; smooth = (int16_t)(value * UNIT); return; }
            if (newest) { last = value; }
            if (value < least) { least = value; }
            if (value > most)  { most = value; }
            smooth = (int16_t)(smooth + (value * UNIT - smooth) / SHARE);
        }
        int smoothed() const { return smooth >= 0 ? (smooth + UNIT / 2) / UNIT : -((-smooth + UNIT / 2) / UNIT); }
    };
    Figure _rssi, _snr;
};

// What every entry has beside who it is.
struct Heard {
    Signal   signal;
    uint16_t samples = 0;
    uint32_t first = 0, last = 0;

    // Heard at `at`, which can be before the last: an announce that ingress
    // control held comes late, with the time it arrived. True when it is the
    // newest.
    bool add(float rssi, float snr, uint32_t at) {
        const bool newest = samples == 0 || since(at, last) == 0;
        if (samples == 0) { first = last = at; }
        if (newest) { last = at; }
        else if (since(at, first) > 0) { first = at; }
        if (samples < UINT16_MAX) { samples++; }
        signal.add(rssi, snr, newest);
        return newest;
    }
    void write(uint8_t*& at, uint32_t now) const {
        signal.write(at);
        put(at, samples, 2);
        put(at, age(last, now), 3);
        put(at, age(first, now), 3);
    }
    static uint32_t age(uint32_t then, uint32_t now) { return since(then, now) < AGE_MAX ? since(then, now) : AGE_MAX; }
};

struct Direct : Heard {
    uint8_t id[ID_LENGTH] = {};
    uint8_t device[ID_LENGTH] = {};
    bool    on_device = false;       // the newest announce named one
    uint8_t medium = 0;
};

struct Relayed : Heard {
    uint8_t id[ID_LENGTH] = {};
    uint8_t relay[ID_LENGTH] = {};
    uint8_t medium = 0;
    uint8_t hops = 0;
};

// The places of one table. In a full one, the entry heard longest ago gives
// its place to a new one: a rule that works the same over any radio, and
// that no signal, however strong, gets around.
template <typename Entry, uint8_t PLACES>
class Places {
public:
    uint8_t  count() const { return _count; }
    uint32_t gave_way() const { return _gave_way; }
    const Entry& operator[](uint8_t i) const { return _entries[i]; }

    // The entry `same` says yes to, or an empty one in its place. nullptr
    // when the table is full of entries heard after `at`.
    template <typename Same>
    Entry* find_or_make(Same same, uint32_t at) {
        for (uint8_t i = 0; i < _count; i++) {
            if (same(_entries[i])) { return &_entries[i]; }
        }
        Entry* entry;
        if (_count < PLACES) { entry = &_entries[_count++]; }
        else {
            entry = &_entries[0];
            for (Entry& other : _entries) {
                if (since(other.last, entry->last) > 0) { entry = &other; }
            }
            if (since(at, entry->last) > 0) { return nullptr; }
            if (_gave_way < UINT32_MAX) { _gave_way++; }
        }
        *entry = Entry();
        return entry;
    }

    // Which entries, heard last first.
    void order(uint8_t out[PLACES]) const {
        for (uint8_t i = 0; i < _count; i++) {
            uint8_t at = i;
            for (; at > 0 && since(_entries[out[at - 1]].last, _entries[i].last) > 0; at--) { out[at] = out[at - 1]; }
            out[at] = i;
        }
    }

    void write_header(uint8_t*& at, uint8_t kind, uint8_t skip, uint32_t kept_for) const {
        *at++ = kind;
        *at++ = _count;
        *at++ = PLACES;
        *at++ = skip;
        put(at, _gave_way < 0xFFFFFF ? _gave_way : 0xFFFFFF, 3);
        put(at, kept_for, 4);
    }

private:
    Entry    _entries[PLACES];
    uint8_t  _count = 0;
    uint32_t _gave_way = 0;
};

// Both tables. Times are in seconds, on a clock that nothing sets and that
// may wrap round.
class Tables {
public:
    explicit Tables(uint32_t now) : _since(now) {}

    // An announce straight from the device it was made on. `device` is that
    // device's transport id, when the announce named it: a program's does,
    // that another Reticulum on the device sent for it. One entry for each
    // medium: their figures do not compare.
    void heard_directly(const uint8_t id[ID_LENGTH], uint8_t medium, float rssi, float snr, uint32_t at, const uint8_t* device = nullptr) {
        Direct* entry = _direct.find_or_make([&](const Direct& e) { return e.medium == medium && memcmp(e.id, id, ID_LENGTH) == 0; }, at);
        if (entry == nullptr) { return; }
        memcpy(entry->id, id, ID_LENGTH);
        entry->medium = medium;
        if (entry->add(rssi, snr, at)) {
            entry->on_device = device != nullptr;
            if (device != nullptr) { memcpy(entry->device, device, ID_LENGTH); }
        }
    }

    // An announce that a relay passed on; the signal is the relay's. One
    // entry for each relay and medium, so that a change of relay shows.
    void heard_through(const uint8_t id[ID_LENGTH], const uint8_t relay[ID_LENGTH], uint8_t hops, uint8_t medium,
                       float rssi, float snr, uint32_t at) {
        for (uint8_t i = 0; i < _direct.count(); i++) {
            if (memcmp(_direct[i].id, id, ID_LENGTH) == 0 && since(_direct[i].last, at) < DIRECT_COUNTS_S) { return; }
        }
        Relayed* entry = _relayed.find_or_make([&](const Relayed& e) {
            return e.medium == medium && memcmp(e.id, id, ID_LENGTH) == 0 && memcmp(e.relay, relay, ID_LENGTH) == 0; }, at);
        if (entry == nullptr) { return; }
        memcpy(entry->id, id, ID_LENGTH);
        memcpy(entry->relay, relay, ID_LENGTH);
        entry->medium = medium;
        if (entry->add(rssi, snr, at)) { entry->hops = hops; }
    }

    const Places<Direct, DIRECT_PLACES>&   direct() const { return _direct; }
    const Places<Relayed, RELAYED_PLACES>& relayed() const { return _relayed; }

    // The reply's custom data, of the kind asked for, without the first
    // `skip` entries. Returns its length.
    size_t write(uint8_t kind, uint8_t skip, uint8_t out[REPLY_MAX], uint32_t now) const {
        return kind == RELAYED_REQUEST ? write_relayed(skip, out, now) : write_direct(skip, out, now);
    }

private:
    size_t write_direct(uint8_t skip, uint8_t out[REPLY_MAX], uint32_t now) const {
        uint8_t order[DIRECT_PLACES];
        _direct.order(order);
        uint8_t* at = out;
        _direct.write_header(at, DIRECT_TABLE, skip, since(_since, now));
        for (uint8_t i = skip; i < _direct.count(); i++) {
            const Direct& entry = _direct[order[i]];
            if (at + DIRECT_LENGTH + (entry.on_device ? ID_LENGTH : 0) > out + REPLY_MAX) { break; }
            memcpy(at, entry.id, ID_LENGTH);
            at += ID_LENGTH;
            *at++ = (uint8_t)(entry.medium | (entry.on_device ? ON_DEVICE : 0));
            entry.write(at, now);
            if (entry.on_device) { memcpy(at, entry.device, ID_LENGTH); at += ID_LENGTH; }
        }
        return at - out;
    }

    size_t write_relayed(uint8_t skip, uint8_t out[REPLY_MAX], uint32_t now) const {
        uint8_t order[RELAYED_PLACES];
        _relayed.order(order);
        // How many entries fit, with each of their relays named once.
        const uint8_t* relays[RELAYS_MAX];
        uint8_t which[RELAYED_PLACES];
        uint8_t relay_count = 0, end = skip;
        size_t length = HEADER_LENGTH + 1;
        for (; end < _relayed.count(); end++) {
            const uint8_t* relay = _relayed[order[end]].relay;
            uint8_t r = 0;
            while (r < relay_count && memcmp(relays[r], relay, ID_LENGTH) != 0) { r++; }
            const size_t more = RELAYED_LENGTH + (r == relay_count ? ID_LENGTH : 0);
            if (length + more > REPLY_MAX || r == RELAYS_MAX) { break; }
            if (r == relay_count) { relays[relay_count++] = relay; }
            which[end] = r;
            length += more;
        }
        uint8_t* at = out;
        _relayed.write_header(at, RELAYED_TABLE, skip, since(_since, now));
        *at++ = relay_count;
        for (uint8_t r = 0; r < relay_count; r++) { memcpy(at, relays[r], ID_LENGTH); at += ID_LENGTH; }
        for (uint8_t i = skip; i < end; i++) {
            const Relayed& entry = _relayed[order[i]];
            memcpy(at, entry.id, ID_LENGTH);
            at += ID_LENGTH;
            *at++ = entry.hops;
            *at++ = (uint8_t)(entry.medium << 4 | which[i]);
            entry.write(at, now);
        }
        return at - out;
    }

    uint32_t _since;
    Places<Direct, DIRECT_PLACES>   _direct;
    Places<Relayed, RELAYED_PLACES> _relayed;
};

// Whether a message's fields ask for a table: which, and what to pass over.
inline bool read_request(const uint8_t* fields, size_t length, uint8_t& kind, uint8_t& skip) {
    const uint8_t* data = nullptr;
    size_t data_length = 0;
    if (!LxmfLite::read_custom(fields, length, CUSTOM_TYPE, CUSTOM_TYPE_LENGTH, data, data_length)) { return false; }
    if (data[0] != DIRECT_REQUEST && data[0] != RELAYED_REQUEST) { return false; }
    kind = data[0];
    skip = data_length > 1 ? data[1] : 0;
    return true;
}

} // namespace RadioNeighbours

#endif // RADIO_NEIGHBOURS_H
