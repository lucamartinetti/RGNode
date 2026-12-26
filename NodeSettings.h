// ─────────────────────────────────────────────────────────────────────────────
//  NodeSettings.h — a node's settings, read and changed by its updater
//
//  The updater that may send a node new firmware may also read its settings,
//  change them, and restart it, with messages of the same kind sent the same
//  way (FIRMWARE_UPDATE.md, "Settings and a restart"; the messages are
//  FwBundle.h's). This file is what those messages carry and what the node
//  does with them:
//
//    - the settings: each has a number, a type and the values it takes;
//    - a value on the wire: the setting's number, a length, the bytes;
//    - a change on trial. The node keeps the old values, stores the new ones
//      and restarts. Unless the updater confirms the change in time, the node
//      puts the old values back by itself: when the trial's time is over, and
//      at any restart during the trial. A change that cuts the node off from
//      its updater undoes itself.
//
//  The settings of firmware updates themselves (on or off, the updaters, the
//  release keys) have no number here: they are changed in the setup page
//  only, so that an updater cannot make itself, or a key, a node's master.
//
//  This file knows no Reticulum and no Arduino. The board's side is a Store
//  (where each setting lives) and a Platform (a record that outlives a
//  restart, and the restart). tests/native/test_node_settings.cpp runs it on
//  a host.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef NODE_SETTINGS_H
#define NODE_SETTINGS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "FwBundle.h"
#include "FrequencyInput.h"

namespace NodeSettings {

// ─── The settings ───────────────────────────────────────────────────────────
// A number is never given to another setting. tools/rgnode_update.py has the
// same list with names (tests/native/settings_table.py compares the two).
enum Id : uint8_t {
    NODE_NAME            = 0x01,
    WIFI_ENABLED         = 0x02,
    WIFI_SSID            = 0x03,
    WIFI_PASSWORD        = 0x04,
    ETHERNET_ENABLED     = 0x05,
    BLUETOOTH_ENABLED    = 0x06,

    // Four backbones: 0x10 + 3 × slot, then enabled, host, port.
    BACKBONE_FIRST       = 0x10,
    BACKBONE_LAST        = 0x1B,

    TCP_SERVER_ENABLED   = 0x20,
    TCP_SERVER_PORT      = 0x21,
    MDNS_ENABLED         = 0x22,
    MDNS_HOSTNAME        = 0x23,
    PROBE_ENABLED        = 0x24,

    LORA_FREQUENCY       = 0x30,   // Hz
    LORA_BANDWIDTH       = 0x31,   // Hz
    LORA_SPREADING       = 0x32,
    LORA_CODING_RATE     = 0x33,   // 5 to 8, for 4/5 to 4/8
    LORA_TX_POWER        = 0x34,   // dBm
    AIRTIME_15S          = 0x35,   // tenths of a percent; 0: no limit
    AIRTIME_1H           = 0x36,
    AIRTIME_TRANSIT      = 0x37,   // for traffic passing through; 0: no limit
    LORA_ANNOUNCES       = 0x38,   // 0: all on LoRa; 1: none from a backbone; 2: none

    IFAC_ENABLED         = 0x40,
    IFAC_NAME            = 0x41,
    IFAC_PASSPHRASE      = 0x42,

    ADVERT_ENABLED       = 0x50,
    ADVERT_LATITUDE      = 0x51,
    ADVERT_LONGITUDE     = 0x52,
    ADVERT_JITTER        = 0x53,
    ADVERT_IFAC          = 0x54,

    TELEMETRY_ENABLED    = 0x60,
    TELEMETRY_HOURS      = 0x61,   // between announces of the address; 0: the default
    TELEMETRY_REQUESTER_FIRST = 0x62,
    TELEMETRY_REQUESTER_LAST  = 0x65,
    TELEMETRY_NEIGHBOURS = 0x66,   // the tables of radio neighbours (RADIO_NEIGHBOURS.md)

    DISPLAY_BLANK_MINUTES = 0x70,  // 0: stays on
    DISPLAY_ROTATION     = 0x71,

    GUARD_ENABLED        = 0x78,   // the battery guard
    GUARD_SLEEP_MV       = 0x79,
    GUARD_WAKE_MV        = 0x7A,
    GUARD_CHECK_MINUTES  = 0x7B,
};

static const uint8_t BACKBONES = 4;
inline uint8_t backbone_enabled(uint8_t slot) { return (uint8_t)(BACKBONE_FIRST + 3 * slot); }
inline uint8_t backbone_host(uint8_t slot)    { return (uint8_t)(BACKBONE_FIRST + 3 * slot + 1); }
inline uint8_t backbone_port(uint8_t slot)    { return (uint8_t)(BACKBONE_FIRST + 3 * slot + 2); }

enum class Type : uint8_t {
    Flag     = 0,   // 1 byte: 0 or 1
    Number8  = 1,   // 1 byte, from low to high
    Number16 = 2,   // 2 bytes, big-endian, from low to high
    Number32 = 3,   // 4 bytes, big-endian, from low to high
    Text     = 4,   // up to high bytes, none of them a control character
    Secret   = 5,   // as Text. Read back as one byte: 1 when there is one, 0 when it is empty
    Address  = 6,   // an LXMF address, 16 bytes; no bytes for none
    Degrees  = 7,   // 4 bytes, big-endian, signed: millionths of a degree, within ±high
};

struct Spec {
    uint8_t  id;
    Type     type;
    uint32_t low;
    uint32_t high;
};

// The longest value: a backbone's host.
static const uint8_t VALUE_MAX = 63;
static const uint8_t ADDRESS_LENGTH = 16;

#define NODE_SETTINGS_BACKBONE(slot) \
    { (uint8_t)(0x10 + 3 * (slot)),     Type::Flag,     0, 1 }, \
    { (uint8_t)(0x10 + 3 * (slot) + 1), Type::Text,     0, VALUE_MAX }, \
    { (uint8_t)(0x10 + 3 * (slot) + 2), Type::Number16, 1, 65535 }

static const Spec SPECS[] = {
    { NODE_NAME,             Type::Text,     0, 32 },
    { WIFI_ENABLED,          Type::Flag,     0, 1 },
    { WIFI_SSID,             Type::Text,     0, 32 },
    { WIFI_PASSWORD,         Type::Secret,   0, 32 },
    { ETHERNET_ENABLED,      Type::Flag,     0, 1 },
    { BLUETOOTH_ENABLED,     Type::Flag,     0, 1 },
    NODE_SETTINGS_BACKBONE(0),
    NODE_SETTINGS_BACKBONE(1),
    NODE_SETTINGS_BACKBONE(2),
    NODE_SETTINGS_BACKBONE(3),
    { TCP_SERVER_ENABLED,    Type::Flag,     0, 1 },
    { TCP_SERVER_PORT,       Type::Number16, 1, 65535 },
    { MDNS_ENABLED,          Type::Flag,     0, 1 },
    { MDNS_HOSTNAME,         Type::Text,     0, 32 },      // and only a-z, 0-9 and hyphens inside
    { PROBE_ENABLED,         Type::Flag,     0, 1 },
    { LORA_FREQUENCY,        Type::Number32, frequency::MIN_HZ, frequency::MAX_HZ },
    { LORA_BANDWIDTH,        Type::Number32, 7800, 500000 },   // and only one the radio has
    { LORA_SPREADING,        Type::Number8,  5, 12 },
    { LORA_CODING_RATE,      Type::Number8,  5, 8 },
    { LORA_TX_POWER,         Type::Number8,  2, 30 },
    { AIRTIME_15S,           Type::Number8,  0, 250 },
    { AIRTIME_1H,            Type::Number8,  0, 250 },
    { AIRTIME_TRANSIT,       Type::Number8,  0, 250 },
    { LORA_ANNOUNCES,        Type::Number8,  0, 2 },
    { IFAC_ENABLED,          Type::Flag,     0, 1 },
    { IFAC_NAME,             Type::Text,     0, 32 },
    { IFAC_PASSPHRASE,       Type::Secret,   0, 32 },
    { ADVERT_ENABLED,        Type::Flag,     0, 1 },
    { ADVERT_LATITUDE,       Type::Degrees,  0, 90000000UL },
    { ADVERT_LONGITUDE,      Type::Degrees,  0, 180000000UL },
    { ADVERT_JITTER,         Type::Flag,     0, 1 },
    { ADVERT_IFAC,           Type::Flag,     0, 1 },
    { TELEMETRY_ENABLED,     Type::Flag,     0, 1 },
    { TELEMETRY_HOURS,       Type::Number8,  0, 24 },
    { TELEMETRY_REQUESTER_FIRST,     Type::Address, 0, 0 },
    { TELEMETRY_REQUESTER_FIRST + 1, Type::Address, 0, 0 },
    { TELEMETRY_REQUESTER_FIRST + 2, Type::Address, 0, 0 },
    { TELEMETRY_REQUESTER_LAST,      Type::Address, 0, 0 },
    { TELEMETRY_NEIGHBOURS,  Type::Flag,     0, 1 },
    { DISPLAY_BLANK_MINUTES, Type::Number8,  0, 255 },
    { DISPLAY_ROTATION,      Type::Number8,  0, 3 },
    { GUARD_ENABLED,         Type::Flag,     0, 1 },
    { GUARD_SLEEP_MV,        Type::Number16, 2500, 4500 },
    { GUARD_WAKE_MV,         Type::Number16, 2500, 4500 },
    { GUARD_CHECK_MINUTES,   Type::Number16, 1, 999 },
};
static const size_t SPEC_COUNT = sizeof(SPECS) / sizeof(SPECS[0]);

inline const Spec* spec_of(uint8_t id) {
    for (size_t i = 0; i < SPEC_COUNT; i++) {
        if (SPECS[i].id == id) { return &SPECS[i]; }
    }
    return nullptr;
}

// The bandwidths an SX126x has, in Hz.
static const uint32_t BANDWIDTHS[] = { 7800, 10400, 15600, 20800, 31250, 41700, 62500, 125000, 250000, 500000 };

namespace detail {
    inline uint32_t number(const uint8_t* value, uint8_t length) {
        uint32_t out = 0;
        for (uint8_t i = 0; i < length; i++) { out = (out << 8) | value[i]; }
        return out;
    }
    inline bool text_ok(const uint8_t* value, uint8_t length) {
        for (uint8_t i = 0; i < length; i++) {
            if (value[i] < 0x20 || value[i] == 0x7F) { return false; }
        }
        return true;
    }
}

// Whether a setting takes a value.
inline bool value_ok(const Spec& spec, const uint8_t* value, uint8_t length) {
    switch (spec.type) {
        case Type::Flag:
            return length == 1 && value[0] <= 1;
        case Type::Number8:
        case Type::Number16:
        case Type::Number32: {
            const uint8_t width = spec.type == Type::Number8 ? 1 : spec.type == Type::Number16 ? 2 : 4;
            if (length != width) { return false; }
            const uint32_t number = detail::number(value, length);
            if (number < spec.low || number > spec.high) { return false; }
            if (spec.id == LORA_BANDWIDTH) {
                for (uint32_t bandwidth : BANDWIDTHS) {
                    if (bandwidth == number) { return true; }
                }
                return false;
            }
            return true;
        }
        case Type::Text:
        case Type::Secret:
            if (length > spec.high || !detail::text_ok(value, length)) { return false; }
            if (spec.id == MDNS_HOSTNAME) {
                for (uint8_t i = 0; i < length; i++) {
                    const uint8_t c = value[i];
                    const bool inside = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
                    if (!inside || (c == '-' && (i == 0 || i == length - 1))) { return false; }
                }
            }
            return true;
        case Type::Address:
            return length == 0 || length == ADDRESS_LENGTH;
        case Type::Degrees: {
            if (length != 4) { return false; }
            const int32_t millionths = (int32_t)detail::number(value, 4);
            const int64_t limit = (int64_t)spec.high;
            return millionths >= -limit && millionths <= limit;
        }
    }
    return false;
}

// ─── Values on the wire ─────────────────────────────────────────────────────
// A value is the setting's number, a length, and that many bytes. In an
// answer the length NOT_HERE says the node has no such setting (a number it
// does not know, or a part this board or build is without).
static const uint8_t NOT_HERE = 0xFF;

struct Value {
    uint8_t        id;
    uint8_t        length;
    const uint8_t* bytes;
};

// The next value of a list, moving `at` past it. False at the list's end and
// where the list is not well formed; the caller tells the two by `at`.
inline bool next_value(const uint8_t*& at, const uint8_t* end, Value& out) {
    if (end - at < 2) { return false; }
    out.id = at[0];
    out.length = at[1];
    if (out.length > VALUE_MAX || (size_t)(end - at - 2) < out.length) { return false; }
    out.bytes = at + 2;
    at += 2 + out.length;
    return true;
}

// Whether a list of values is one a node may be asked to take: well formed,
// at least one value, each for a setting there is, each a value that setting
// takes, none twice. `bad` is the number of the setting that is not, or 0.
inline bool values_ok(const uint8_t* values, size_t length, uint8_t& bad) {
    bad = 0;
    if (values == nullptr || length == 0) { return false; }
    uint8_t seen[32] = { 0 };
    const uint8_t* at = values;
    const uint8_t* end = values + length;
    Value value;
    while (at < end) {
        if (!next_value(at, end, value)) { bad = (end - at >= 1) ? at[0] : 0; return false; }
        const Spec* spec = spec_of(value.id);
        const bool twice = (seen[value.id / 8] >> (value.id % 8)) & 1;
        if (spec == nullptr || twice || !value_ok(*spec, value.bytes, value.length)) { bad = value.id; return false; }
        seen[value.id / 8] |= (uint8_t)(1U << (value.id % 8));
    }
    return true;
}

// ─── The board ──────────────────────────────────────────────────────────────
// Where the settings live. get() gives a value as value_ok() takes it, a
// secret's too; set() is given only values value_ok() took. False from
// either: the board has no such setting. What set() changed is on the board
// for good only after commit().
class Store {
public:
    virtual ~Store() {}
    virtual bool get(uint8_t id, uint8_t out[VALUE_MAX], uint8_t& length) = 0;
    virtual bool set(uint8_t id, const uint8_t* value, uint8_t length) = 0;
    virtual bool commit() = 0;
};

// The record of a change on trial, kept where it outlives a restart, and the
// restart.
class Platform {
public:
    virtual ~Platform() {}
    virtual size_t load(uint8_t* out, size_t capacity) = 0;   // the record's bytes; 0: there is none
    virtual bool save(const uint8_t* record, size_t length) = 0;
    virtual void restart() = 0;
    // Other values are in memory than the ones the node runs with, and the
    // restart that takes them up is scheduled. A board that tells others of
    // its settings stops telling of the ones it runs with here.
    virtual void values_changed() {}
};

// The values of the settings asked for, in the order asked, as many as fit:
// the updater sees which came and asks for the rest. A secret is answered
// with whether there is one. Returns the bytes written.
inline size_t read_values(Store& store, const uint8_t* ids, size_t count, uint8_t* out, size_t capacity) {
    size_t at = 0;
    for (size_t i = 0; i < count; i++) {
        uint8_t value[VALUE_MAX];
        uint8_t length = 0;
        const Spec* spec = spec_of(ids[i]);
        if (spec == nullptr || !store.get(ids[i], value, length) || length > VALUE_MAX) {
            if (capacity - at < 2) { break; }
            out[at++] = ids[i];
            out[at++] = NOT_HERE;
            continue;
        }
        if (spec->type == Type::Secret) {
            value[0] = length > 0 ? 1 : 0;
            length = 1;
        }
        if (capacity - at < (size_t)2 + length) { break; }
        out[at++] = ids[i];
        out[at++] = length;
        memcpy(out + at, value, length);
        at += length;
    }
    return at;
}

// Stores a list of values. False when the board would not take one.
inline bool apply(Store& store, const uint8_t* values, size_t length) {
    const uint8_t* at = values;
    const uint8_t* end = values + length;
    Value value;
    while (at < end) {
        if (!next_value(at, end, value) || !store.set(value.id, value.bytes, value.length)) { return false; }
    }
    return true;
}

// ─── A change on trial ──────────────────────────────────────────────────────
// A trial lasts this long unless the change says otherwise.
#ifndef NODE_SETTINGS_TRIAL_MINUTES
#define NODE_SETTINGS_TRIAL_MINUTES 60
#endif
// The shortest trial a change can ask for. A test sets it lower.
#ifndef NODE_SETTINGS_TRIAL_MINUTES_MIN
#define NODE_SETTINGS_TRIAL_MINUTES_MIN 5
#endif
static const uint16_t TRIAL_MINUTES_DEFAULT = NODE_SETTINGS_TRIAL_MINUTES;
static const uint16_t TRIAL_MINUTES_MIN     = NODE_SETTINGS_TRIAL_MINUTES_MIN;
static const uint16_t TRIAL_MINUTES_MAX     = 24 * 60;
// Between the answer to a command and the restart, so that the answer gets
// out.
static const uint32_t RESTART_DELAY_S       = 5;

// The old values of every setting in one change: the longest of each, with
// its number and length.
static const size_t UNDO_MAX = 768;

enum class Phase : uint8_t {
    None     = 0,
    Armed    = 1,   // new values are stored; the restart that starts the trial has not happened yet
    Trial    = 2,   // running with them; any restart now puts the old ones back
    Reverted = 3,   // the last change was undone
};

// The record as a board stores it: a version, the phase, the trial's minutes,
// the change's id, the length of the old values, the old values.
static const uint8_t RECORD_VERSION = 1;
static const size_t  RECORD_HEADER  = 1 + 1 + 2 + FwBundle::CHANGE_ID_LENGTH + 2;
static const size_t  RECORD_MAX     = RECORD_HEADER + UNDO_MAX;

class Manager {
public:
    // Call once the settings are loaded. A node that finds itself on trial
    // here restarted during the trial: the old values go back and it
    // restarts once more, from loop().
    void begin(Store& store, Platform& platform, uint32_t now_s) {
        _store = &store;
        _platform = &platform;
        _now = now_s;
        const size_t length = platform.load(_record, sizeof(_record));
        if (!unpack(length)) { clear(); return; }
        if (_phase == Phase::Armed) {
            _phase = Phase::Trial;
            persist();
            _trial_until = now_s + (uint32_t)_minutes * 60UL;
        } else if (_phase == Phase::Trial) {
            revert();
            _restart_at = now_s;
            if (_restart_at == 0) { _restart_at = 1; }
        }
    }

    void loop(uint32_t now_s) {
        if (_platform == nullptr) { return; }
        _now = now_s;
        if (_restart_at != 0 && now_s >= _restart_at) {
            _restart_at = 0;
            _platform->restart();
            return;
        }
        if (_phase == Phase::Trial && now_s >= _trial_until) {
            revert();
            _platform->restart();
        }
    }

    // ── Commands. Each returns why it was not taken, or Reason::None. The
    //    caller has made sure they are an updater's and carry the ticket. ────

    // New values. They are checked first, all of them: a change is taken
    // whole or not at all.
    FwBundle::Reason set(const uint8_t* values, size_t length, uint16_t trial_minutes) {
        _reason = FwBundle::Reason::None;
        _bad = 0;
        if (_platform == nullptr) { return refuse(FwBundle::Reason::Storage); }
        if (busy()) { return refuse(FwBundle::Reason::Busy); }
        uint8_t bad = 0;
        if (!values_ok(values, length, bad)) { return refuse(FwBundle::Reason::BadSetting, bad); }

        // The old values, to go back to. A setting the board is without is
        // found here.
        uint8_t* undo = _record + RECORD_HEADER;
        size_t undo_length = 0;
        const uint8_t* at = values;
        const uint8_t* end = values + length;
        Value value;
        while (at < end && next_value(at, end, value)) {
            uint8_t old[VALUE_MAX];
            uint8_t old_length = 0;
            if (!_store->get(value.id, old, old_length) || old_length > VALUE_MAX) {
                return refuse(FwBundle::Reason::BadSetting, value.id);
            }
            if (UNDO_MAX - undo_length < (size_t)2 + old_length) { return refuse(FwBundle::Reason::TooLarge); }
            undo[undo_length++] = value.id;
            undo[undo_length++] = old_length;
            memcpy(undo + undo_length, old, old_length);
            undo_length += old_length;
        }

        uint8_t hash[FwBundle::HASH_LENGTH];
        FwBundle::sha256(values, length, hash);
        memcpy(_change_id, hash, FwBundle::CHANGE_ID_LENGTH);
        _minutes = trial_minutes == 0 ? TRIAL_MINUTES_DEFAULT : trial_minutes;
        if (_minutes < TRIAL_MINUTES_MIN) { _minutes = TRIAL_MINUTES_MIN; }
        if (_minutes > TRIAL_MINUTES_MAX) { _minutes = TRIAL_MINUTES_MAX; }
        _undo_length = (uint16_t)undo_length;
        _phase = Phase::Armed;
        // The record first: a node that restarts with the new values and
        // without it would keep them unasked.
        if (!persist()) {
            clear();
            return refuse(FwBundle::Reason::Storage);
        }
        if (!apply(*_store, values, length) || !_store->commit()) {
            apply(*_store, undo, undo_length);
            _store->commit();
            clear();
            persist();
            return refuse(FwBundle::Reason::Storage);
        }
        _restart_at = _now + RESTART_DELAY_S;
        _platform->values_changed();
        return FwBundle::Reason::None;
    }

    // Keep the values that are on trial. With nothing on trial there is
    // nothing to do: the status says what the node runs with.
    FwBundle::Reason confirm(const uint8_t change_id[FwBundle::CHANGE_ID_LENGTH]) {
        _reason = FwBundle::Reason::None;
        _bad = 0;
        if (_phase != Phase::Trial) { return FwBundle::Reason::None; }
        if (memcmp(change_id, _change_id, FwBundle::CHANGE_ID_LENGTH) != 0) { return refuse(FwBundle::Reason::UnknownUpdate); }
        clear();
        if (!persist()) { return refuse(FwBundle::Reason::Storage); }
        return FwBundle::Reason::None;
    }

    // On trial: back to the old values now, and a restart.
    FwBundle::Reason cancel(const uint8_t change_id[FwBundle::CHANGE_ID_LENGTH]) {
        _reason = FwBundle::Reason::None;
        _bad = 0;
        if (_phase != Phase::Trial) { return FwBundle::Reason::None; }
        if (memcmp(change_id, _change_id, FwBundle::CHANGE_ID_LENGTH) != 0) { return refuse(FwBundle::Reason::UnknownUpdate); }
        revert();
        _restart_at = _now + RESTART_DELAY_S;
        _platform->values_changed();
        return FwBundle::Reason::None;
    }

    // A restart, and nothing else. Not during a trial: that restart would be
    // the trial's end.
    FwBundle::Reason reboot() {
        _reason = FwBundle::Reason::None;
        _bad = 0;
        if (_platform == nullptr) { return refuse(FwBundle::Reason::Storage); }
        if (busy()) { return refuse(FwBundle::Reason::Busy); }
        _restart_at = _now + RESTART_DELAY_S;
        return FwBundle::Reason::None;
    }

    // A command that is not this file's to take: the caller says why.
    FwBundle::Reason refuse(FwBundle::Reason reason, uint8_t bad = 0) {
        _reason = reason;
        _bad = bad;
        return reason;
    }
    // The reason is of the last settings command only: any other message of
    // the updater's ends it.
    void forget_reason() { _reason = FwBundle::Reason::None; _bad = 0; }

    // The operator saved the setup page: what it says stands, and no trial
    // undoes it.
    void forget() {
        if (_platform == nullptr) { return; }
        clear();
        _restart_at = 0;
        persist();
    }

    // Restarting, or with a change that is not confirmed yet: no other
    // change, no restart, and no firmware update is started meanwhile.
    bool busy() const { return _restart_at != 0 || _phase == Phase::Armed || _phase == Phase::Trial; }
    Phase phase() const { return _phase; }
    const uint8_t* change_id() const { return _change_id; }
    uint16_t minutes_left() const {
        if (_phase != Phase::Trial || _now >= _trial_until) { return 0; }
        return (uint16_t)((_trial_until - _now + 59) / 60);
    }

    // What a status says of the settings, over what it says of updates.
    void overlay(FwBundle::Status& status) const {
        if (_reason != FwBundle::Reason::None) {
            status.reason = _reason;
            if (_reason == FwBundle::Reason::BadSetting) { status.progress = _bad; }
        }
        if (_phase == Phase::Reverted) { status.flags |= FwBundle::FLAG_SETTINGS_REVERTED; }
        if (_phase == Phase::Armed || _phase == Phase::Trial) {
            status.state = _phase == Phase::Armed ? FwBundle::State::SettingsRestarting : FwBundle::State::SettingsTrial;
            memcpy(status.update_id, _change_id, FwBundle::CHANGE_ID_LENGTH);
            status.progress = minutes_left();
            status.pieces = 0;
        } else if (_restart_at != 0) {
            status.state = FwBundle::State::Restarting;
        }
    }

private:
    void clear() {
        _phase = Phase::None;
        _minutes = 0;
        _undo_length = 0;
        memset(_change_id, 0, sizeof(_change_id));
    }

    void revert() {
        apply(*_store, _record + RECORD_HEADER, _undo_length);
        _store->commit();
        _phase = Phase::Reverted;
        _undo_length = 0;
        persist();
    }

    bool persist() {
        _record[0] = RECORD_VERSION;
        _record[1] = (uint8_t)_phase;
        _record[2] = (uint8_t)(_minutes >> 8);
        _record[3] = (uint8_t)_minutes;
        memcpy(_record + 4, _change_id, FwBundle::CHANGE_ID_LENGTH);
        _record[4 + FwBundle::CHANGE_ID_LENGTH] = (uint8_t)(_undo_length >> 8);
        _record[5 + FwBundle::CHANGE_ID_LENGTH] = (uint8_t)_undo_length;
        return _platform->save(_record, RECORD_HEADER + _undo_length);
    }

    // Reads the record in _record. False for none, and for one that is not
    // whole: then there is no trial.
    bool unpack(size_t length) {
        if (length < RECORD_HEADER || _record[0] != RECORD_VERSION || _record[1] > (uint8_t)Phase::Reverted) { return false; }
        const uint16_t undo_length = (uint16_t)((_record[4 + FwBundle::CHANGE_ID_LENGTH] << 8) | _record[5 + FwBundle::CHANGE_ID_LENGTH]);
        if (undo_length > UNDO_MAX || length != RECORD_HEADER + undo_length) { return false; }
        _phase = (Phase)_record[1];
        _minutes = (uint16_t)((_record[2] << 8) | _record[3]);
        memcpy(_change_id, _record + 4, FwBundle::CHANGE_ID_LENGTH);
        _undo_length = undo_length;
        return true;
    }

    Store*    _store = nullptr;
    Platform* _platform = nullptr;
    Phase     _phase = Phase::None;
    uint16_t  _minutes = 0;
    uint8_t   _change_id[FwBundle::CHANGE_ID_LENGTH] = { 0 };
    uint16_t  _undo_length = 0;
    uint8_t   _record[RECORD_MAX];      // the record's bytes; the old values are kept in it
    uint32_t  _now = 0;
    uint32_t  _restart_at = 0;
    uint32_t  _trial_until = 0;
    FwBundle::Reason _reason = FwBundle::Reason::None;
    uint8_t   _bad = 0;
};

} // namespace NodeSettings

#endif // NODE_SETTINGS_H
