// ─────────────────────────────────────────────────────────────────────────────
//  LxmfLite.h — the LXMF message RGNode reads, and the one it writes
//
//  An LXMF message that fits one Reticulum packet, and as much MessagePack as
//  it takes to read one and to write one. Written from
//  RETICULUM_BEHAVIOUR.md §9, "LXMF messages and telemetry requests"; the
//  formats are explained there.
//
//  What arrives here came from the network, so the reader checks every length
//  against the bytes it has, never reads past them, and takes nothing it has
//  not checked. It knows nothing about Reticulum, keys or Arduino and never
//  touches the heap: everything works on byte arrays the caller owns. So it
//  also builds and runs on a host (tests/native/test_lxmf_lite.cpp).
// ─────────────────────────────────────────────────────────────────────────────
#ifndef LXMF_LITE_H
#define LXMF_LITE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace LxmfLite {

// ─── Formats (the wire format; every LXMF program reads these) ──────────────
static const size_t  HASH_LENGTH      = 16;   // a destination hash: an LXMF address
static const size_t  SIGNATURE_LENGTH = 64;
static const size_t  ADDRESSING_LENGTH = HASH_LENGTH + SIGNATURE_LENGTH;  // before the list, in a packet
static const uint8_t FIELD_TELEMETRY  = 0x02; // LXMF field: packed telemetry
static const uint8_t FIELD_COMMANDS   = 0x09; // LXMF field: a list of commands
static const uint8_t COMMAND_TELEMETRY_REQUEST = 0x01; // Sideband's command: send me your telemetry
static const uint8_t FIELD_CUSTOM_TYPE = 0xFB; // LXMF's fields for data of an application's own: what it is,
static const uint8_t FIELD_CUSTOM_DATA = 0xFC; // and the data

// What one encrypted Reticulum packet holds, and so what a message sent in
// one packet may be: the sender, the signature, then the list.
static const size_t  PACKET_CONTENT_MAX = 383;
// A reply's list around its telemetry: the list header, the time, an empty
// title, an empty content, and a one-field map with a 16-bit length.
static const size_t  REPLY_OVERHEAD = 1 + 9 + 2 + 2 + 1 + 1 + 3;
static const size_t  TELEMETRY_MAX  = PACKET_CONTENT_MAX - ADDRESSING_LENGTH - REPLY_OVERHEAD;

// ─── An address as people write it ──────────────────────────────────────────
// 32 hex digits, in either case, as LXMF programs show an address: with or
// without angle brackets around it, and with spaces or colons between the
// digits. False, and `address` untouched, for anything else.
inline bool read_address(const char* text, uint8_t address[HASH_LENGTH]) {
    if (text == nullptr) { return false; }
    uint8_t read[HASH_LENGTH];
    size_t digits = 0;
    for (const char* c = text; *c != '\0'; c++) {
        uint8_t value;
        if (*c >= '0' && *c <= '9')      { value = (uint8_t)(*c - '0'); }
        else if (*c >= 'a' && *c <= 'f') { value = (uint8_t)(*c - 'a' + 10); }
        else if (*c >= 'A' && *c <= 'F') { value = (uint8_t)(*c - 'A' + 10); }
        else if (*c == ' ' || *c == ':' || *c == '<' || *c == '>') { continue; }
        else { return false; }
        if (digits >= 2 * HASH_LENGTH) { return false; }
        if (digits % 2 == 0) { read[digits / 2] = (uint8_t)(value << 4); }
        else                 { read[digits / 2] |= value; }
        digits++;
    }
    if (digits != 2 * HASH_LENGTH) { return false; }
    memcpy(address, read, HASH_LENGTH);
    return true;
}

// ─── MessagePack, written into a buffer the caller owns ─────────────────────
// Each value in its shortest form. Once something has not fitted, ok() is
// false and nothing more is written; rewind() to a mark() taken before it
// makes the writer good again.
class Writer {
public:
    Writer(uint8_t* buffer, size_t capacity) : _buffer(buffer), _capacity(capacity) {}

    bool   ok() const   { return !_overflow; }
    size_t size() const { return _size; }
    size_t room() const { return _capacity - _size; }
    size_t mark() const { return _size; }
    void   rewind(size_t mark) { _size = mark; _overflow = false; }

    void nil()              { byte(0xc0); }
    void flag(bool v)       { byte(v ? 0xc3 : 0xc2); }

    void unsigned_int(uint64_t v) {
        if (v <= 0x7F)              { byte((uint8_t)v); }
        else if (v <= 0xFF)         { byte(0xcc); big_endian(v, 1); }
        else if (v <= 0xFFFF)       { byte(0xcd); big_endian(v, 2); }
        else if (v <= 0xFFFFFFFFULL) { byte(0xce); big_endian(v, 4); }
        else                        { byte(0xcf); big_endian(v, 8); }
    }

    void signed_int(int64_t v) {
        if (v >= 0)                 { unsigned_int((uint64_t)v); }
        else if (v >= -32)          { byte((uint8_t)v); }
        else if (v >= -128)         { byte(0xd0); big_endian((uint64_t)v, 1); }
        else if (v >= -32768)       { byte(0xd1); big_endian((uint64_t)v, 2); }
        else if (v >= -2147483648LL) { byte(0xd2); big_endian((uint64_t)v, 4); }
        else                        { byte(0xd3); big_endian((uint64_t)v, 8); }
    }

    void float64(double v) {
        static_assert(sizeof(double) == 8, "MessagePack float 64 is an IEEE-754 binary64");
        uint64_t bits;
        memcpy(&bits, &v, sizeof(bits));
        byte(0xcb);
        big_endian(bits, 8);
    }

    void bin(const uint8_t* data, size_t length) {
        if (length <= 0xFF)         { byte(0xc4); big_endian(length, 1); }
        else if (length <= 0xFFFF)  { byte(0xc5); big_endian(length, 2); }
        else                        { byte(0xc6); big_endian(length, 4); }
        raw(data, length);
    }

    void str(const char* text, size_t length) {
        if (length <= 31)           { byte(0xa0 | (uint8_t)length); }
        else if (length <= 0xFF)    { byte(0xd9); big_endian(length, 1); }
        else if (length <= 0xFFFF)  { byte(0xda); big_endian(length, 2); }
        else                        { byte(0xdb); big_endian(length, 4); }
        raw((const uint8_t*)text, length);
    }

    void array(uint32_t count) {
        if (count <= 15)            { byte(0x90 | (uint8_t)count); }
        else if (count <= 0xFFFF)   { byte(0xdc); big_endian(count, 2); }
        else                        { byte(0xdd); big_endian(count, 4); }
    }

    void map(uint32_t count) {
        if (count <= 15)            { byte(0x80 | (uint8_t)count); }
        else if (count <= 0xFFFF)   { byte(0xde); big_endian(count, 2); }
        else                        { byte(0xdf); big_endian(count, 4); }
    }

    // A map whose number of pairs is filled in afterwards, with set_map16().
    // Returns where it is.
    size_t map16() {
        size_t at = _size;
        byte(0xde);
        big_endian(0, 2);
        return at;
    }
    void set_map16(size_t at, uint16_t count) {
        if (at + 3 <= _size) {
            _buffer[at + 1] = (uint8_t)(count >> 8);
            _buffer[at + 2] = (uint8_t)count;
        }
    }

    void raw(const uint8_t* data, size_t length) {
        if (_overflow || length > _capacity - _size) { _overflow = true; return; }
        if (length > 0) { memcpy(_buffer + _size, data, length); }
        _size += length;
    }

private:
    void byte(uint8_t b) {
        if (_overflow || _size >= _capacity) { _overflow = true; return; }
        _buffer[_size++] = b;
    }
    void big_endian(uint64_t v, uint8_t bytes) {
        for (int shift = 8 * (bytes - 1); shift >= 0; shift -= 8) { byte((uint8_t)(v >> shift)); }
    }

    uint8_t* _buffer;
    size_t   _capacity;
    size_t   _size = 0;
    bool     _overflow = false;
};

// ─── MessagePack, read from bytes that came from the network ────────────────
struct Reader {
    const uint8_t* at;
    const uint8_t* end;
    Reader(const uint8_t* data, size_t length) : at(data), end(data + length) {}
    size_t left() const { return (size_t)(end - at); }
};

enum class Kind : uint8_t { Nil, Boolean, Uint, Negative, Float, Str, Bin, Ext, Array, Map };

// The next value with its header taken off.
struct Head {
    Kind     kind;
    uint64_t number;   // Uint: the value. Boolean: 0 or 1. Str, Bin, Ext: the bytes that
                       // follow, still in the reader. Array: its elements. Map: its pairs.
    int64_t  negative; // Negative: the value
    double   real;     // Float: the value
};

namespace detail {
    inline bool take(Reader& r, uint8_t bytes, uint64_t& out) {
        if (r.left() < bytes) { return false; }
        out = 0;
        for (uint8_t i = 0; i < bytes; i++) { out = (out << 8) | *r.at++; }
        return true;
    }
    inline bool sized(Reader& r, Head& h, Kind kind, uint8_t length_bytes, uint64_t extra) {
        if (!take(r, length_bytes, h.number)) { return false; }
        h.kind = kind;
        h.number += extra;
        return true;
    }
    inline bool whole(Head& h, int64_t v) {
        if (v >= 0) { h.kind = Kind::Uint; h.number = (uint64_t)v; }
        else        { h.kind = Kind::Negative; h.negative = v; }
        return true;
    }
}

// Reads the header of the next value. False at the end of the bytes, on a
// header cut short, on the byte MessagePack never uses (0xc1), and on a
// string, binary or extension said to be longer than the bytes left.
inline bool read_head(Reader& r, Head& h) {
    if (r.left() < 1) { return false; }
    const uint8_t first = *r.at++;
    h.number = 0;
    h.negative = 0;
    h.real = 0;
    uint64_t raw = 0;
    bool ok = true;

    if (first <= 0x7f)      { h.kind = Kind::Uint; h.number = first; }
    else if (first <= 0x8f) { h.kind = Kind::Map; h.number = first & 0x0f; }
    else if (first <= 0x9f) { h.kind = Kind::Array; h.number = first & 0x0f; }
    else if (first <= 0xbf) { h.kind = Kind::Str; h.number = first & 0x1f; }
    else if (first >= 0xe0) { h.kind = Kind::Negative; h.negative = (int8_t)first; }
    else switch (first) {
        case 0xc0: h.kind = Kind::Nil; break;
        case 0xc2: h.kind = Kind::Boolean; h.number = 0; break;
        case 0xc3: h.kind = Kind::Boolean; h.number = 1; break;
        case 0xc4: ok = detail::sized(r, h, Kind::Bin, 1, 0); break;
        case 0xc5: ok = detail::sized(r, h, Kind::Bin, 2, 0); break;
        case 0xc6: ok = detail::sized(r, h, Kind::Bin, 4, 0); break;
        // An extension's type byte is counted with its data.
        case 0xc7: ok = detail::sized(r, h, Kind::Ext, 1, 1); break;
        case 0xc8: ok = detail::sized(r, h, Kind::Ext, 2, 1); break;
        case 0xc9: ok = detail::sized(r, h, Kind::Ext, 4, 1); break;
        case 0xca: {
            ok = detail::take(r, 4, raw);
            static_assert(sizeof(float) == 4, "MessagePack float 32 is an IEEE-754 binary32");
            const uint32_t bits = (uint32_t)raw;
            float value;
            memcpy(&value, &bits, sizeof(value));
            h.kind = Kind::Float;
            h.real = value;
            break;
        }
        case 0xcb: {
            ok = detail::take(r, 8, raw);
            memcpy(&h.real, &raw, sizeof(h.real));
            h.kind = Kind::Float;
            break;
        }
        case 0xcc: ok = detail::sized(r, h, Kind::Uint, 1, 0); break;
        case 0xcd: ok = detail::sized(r, h, Kind::Uint, 2, 0); break;
        case 0xce: ok = detail::sized(r, h, Kind::Uint, 4, 0); break;
        case 0xcf: ok = detail::sized(r, h, Kind::Uint, 8, 0); break;
        case 0xd0: ok = detail::take(r, 1, raw) && detail::whole(h, (int8_t)raw); break;
        case 0xd1: ok = detail::take(r, 2, raw) && detail::whole(h, (int16_t)raw); break;
        case 0xd2: ok = detail::take(r, 4, raw) && detail::whole(h, (int32_t)raw); break;
        case 0xd3: ok = detail::take(r, 8, raw) && detail::whole(h, (int64_t)raw); break;
        case 0xd4: h.kind = Kind::Ext; h.number = 1 + 1; break;
        case 0xd5: h.kind = Kind::Ext; h.number = 1 + 2; break;
        case 0xd6: h.kind = Kind::Ext; h.number = 1 + 4; break;
        case 0xd7: h.kind = Kind::Ext; h.number = 1 + 8; break;
        case 0xd8: h.kind = Kind::Ext; h.number = 1 + 16; break;
        case 0xd9: ok = detail::sized(r, h, Kind::Str, 1, 0); break;
        case 0xda: ok = detail::sized(r, h, Kind::Str, 2, 0); break;
        case 0xdb: ok = detail::sized(r, h, Kind::Str, 4, 0); break;
        case 0xdc: ok = detail::sized(r, h, Kind::Array, 2, 0); break;
        case 0xdd: ok = detail::sized(r, h, Kind::Array, 4, 0); break;
        case 0xde: ok = detail::sized(r, h, Kind::Map, 2, 0); break;
        case 0xdf: ok = detail::sized(r, h, Kind::Map, 4, 0); break;
        default:   ok = false; break;   // 0xc1
    }
    if (!ok) { return false; }
    if ((h.kind == Kind::Str || h.kind == Kind::Bin || h.kind == Kind::Ext) && h.number > r.left()) { return false; }
    return true;
}

// Skips one whole value, with everything inside it. False when it is not
// all there. It counts the values still owed rather than calling itself, so
// lists inside lists cost no stack; every step uses up at least one byte.
inline bool skip(Reader& r) {
    uint64_t owed = 1;
    while (owed > 0) {
        Head h;
        if (!read_head(r, h)) { return false; }
        owed--;
        if (h.kind == Kind::Str || h.kind == Kind::Bin || h.kind == Kind::Ext) { r.at += h.number; }
        else if (h.kind == Kind::Array) { owed += h.number; }
        else if (h.kind == Kind::Map)   { owed += 2 * h.number; }
    }
    return true;
}

// A number of any kind, as a double. False, with the reader where it was,
// when the next value is not a number.
inline bool read_number(Reader& r, double& out) {
    Reader before = r;
    Head h;
    if (!read_head(r, h)) { r = before; return false; }
    if (h.kind == Kind::Uint)          { out = (double)h.number; }
    else if (h.kind == Kind::Negative) { out = (double)h.negative; }
    else if (h.kind == Kind::Float)    { out = h.real; }
    else { r = before; return false; }
    return true;
}

// ─── An LXMF message as it arrives in one packet ────────────────────────────
// The packet's content is the sender's address, the signature, then a list:
// the time, the title, the content, the fields, and for some messages a
// stamp after them (RETICULUM_BEHAVIOUR.md §9).
struct Message {
    const uint8_t* source;        // HASH_LENGTH bytes: the sender's address
    const uint8_t* signature;     // SIGNATURE_LENGTH bytes
    // What the message's id is the hash of, after the two addresses: the
    // header of a four-element list, then the first four elements as they
    // came. For a list of four that is the list as it came.
    uint8_t        list_head[5];
    size_t         list_head_length;
    const uint8_t* elements;
    size_t         elements_length;
    double         timestamp;     // the sender's clock, Unix seconds
    const uint8_t* fields;        // the fields map, whole
    size_t         fields_length;
};

// Reads the content of a packet sent to an lxmf.delivery destination. False
// unless it is exactly one well-formed message whose fields are a map.
inline bool read_message(const uint8_t* content, size_t length, Message& message) {
    if (content == nullptr || length <= ADDRESSING_LENGTH) { return false; }
    message.source = content;
    message.signature = content + HASH_LENGTH;

    Reader r(content + ADDRESSING_LENGTH, length - ADDRESSING_LENGTH);
    const uint8_t* list_start = r.at;
    Head list;
    if (!read_head(r, list) || list.kind != Kind::Array || list.number < 4) { return false; }
    const size_t head_length = (size_t)(r.at - list_start);

    message.elements = r.at;
    if (!read_number(r, message.timestamp)) { return false; }

    // The title and the content: bytes, of any length that is there.
    for (int i = 0; i < 2; i++) {
        Head text;
        if (!read_head(r, text) || (text.kind != Kind::Bin && text.kind != Kind::Str)) { return false; }
        r.at += text.number;
    }

    message.fields = r.at;
    Reader fields = r;
    Head map;
    if (!read_head(fields, map) || map.kind != Kind::Map) { return false; }
    if (!skip(r)) { return false; }
    message.fields_length = (size_t)(r.at - message.fields);
    message.elements_length = (size_t)(r.at - message.elements);

    if (list.number == 4) {
        memcpy(message.list_head, list_start, head_length);
        message.list_head_length = head_length;
    } else {
        // A stamp, or more, follows the four: the id is made over the four
        // alone, in a list of four.
        message.list_head[0] = 0x94;
        message.list_head_length = 1;
        for (uint64_t extra = 4; extra < list.number; extra++) {
            if (!skip(r)) { return false; }
        }
    }
    return r.left() == 0;
}

// Whether a message's fields hold a telemetry request: in the commands
// field, a list with a map that has the telemetry request command as a key.
// `fields` must be a whole map, as read_message() leaves it.
inline bool has_telemetry_request(const uint8_t* fields, size_t length) {
    Reader r(fields, length);
    Head map;
    if (!read_head(r, map) || map.kind != Kind::Map) { return false; }
    for (uint64_t pair = 0; pair < map.number; pair++) {
        Reader before = r;
        Head key;
        if (!read_head(r, key)) { return false; }
        if (key.kind != Kind::Uint || key.number != FIELD_COMMANDS) {
            r = before;
            if (!skip(r) || !skip(r)) { return false; }
            continue;
        }
        Head commands;
        if (!read_head(r, commands) || commands.kind != Kind::Array) { return false; }
        for (uint64_t c = 0; c < commands.number; c++) {
            Reader command_start = r;
            Head command;
            if (!read_head(r, command)) { return false; }
            if (command.kind != Kind::Map) {
                r = command_start;
                if (!skip(r)) { return false; }
                continue;
            }
            for (uint64_t entry = 0; entry < command.number; entry++) {
                Reader entry_start = r;
                Head name;
                if (!read_head(r, name)) { return false; }
                if (name.kind == Kind::Uint && name.number == COMMAND_TELEMETRY_REQUEST) { return true; }
                r = entry_start;
                if (!skip(r) || !skip(r)) { return false; }
            }
        }
        return false;
    }
    return false;
}

// The most custom data that fits one packet beside a custom type of this
// length: the list header, the time, an empty title, an empty content, a
// map of two, each field's number, the type, and the data's 16-bit length.
constexpr size_t custom_data_max(size_t type_length) {
    return PACKET_CONTENT_MAX - ADDRESSING_LENGTH - (1 + 9 + 2 + 2 + 1 + 2 + 2 + type_length + 2 + 3);
}

// The custom data of a message whose custom type is `type`, from its fields
// map as read_message() leaves it. False for any other message, and for data
// that is empty or longer than one packet holds.
inline bool read_custom(const uint8_t* fields, size_t fields_length, const char* type, size_t type_length,
                        const uint8_t*& data, size_t& length) {
    Reader r(fields, fields_length);
    Head map;
    if (!read_head(r, map) || map.kind != Kind::Map) { return false; }
    bool typed = false, found = false;
    for (uint64_t pair = 0; pair < map.number; pair++) {
        Head key;
        if (!read_head(r, key)) { return false; }
        if (key.kind == Kind::Uint && key.number == FIELD_CUSTOM_TYPE) {
            Head name;
            if (!read_head(r, name) || (name.kind != Kind::Bin && name.kind != Kind::Str)) { return false; }
            typed = name.number == type_length && memcmp(r.at, type, type_length) == 0;
            r.at += name.number;
            if (!typed) { return false; }
        } else if (key.kind == Kind::Uint && key.number == FIELD_CUSTOM_DATA) {
            Head bytes;
            if (!read_head(r, bytes) || bytes.kind != Kind::Bin) { return false; }
            data = r.at;
            length = (size_t)bytes.number;
            r.at += bytes.number;
            found = true;
        } else {
            // The key was a number or something else: pass over what is left of it, and its value.
            if (key.kind == Kind::Str || key.kind == Kind::Bin || key.kind == Kind::Ext) { r.at += key.number; }
            else if (key.kind == Kind::Array || key.kind == Kind::Map) { return false; }
            if (!skip(r)) { return false; }
        }
    }
    return typed && found && length >= 1 && length <= custom_data_max(type_length);
}

// ─── What RGNode writes ─────────────────────────────────────────────────────
// The list of a message that carries custom data and nothing else: the time,
// an empty title, an empty content, and the two fields. Returns its length,
// or 0 when it does not fit.
inline size_t write_custom_message(uint8_t* out, size_t capacity, double timestamp, const char* type, size_t type_length,
                                   const uint8_t* data, size_t length) {
    Writer w(out, capacity);
    w.array(4);
    w.float64(timestamp);
    w.bin(nullptr, 0);
    w.bin(nullptr, 0);
    w.map(2);
    w.unsigned_int(FIELD_CUSTOM_TYPE);
    w.bin((const uint8_t*)type, type_length);
    w.unsigned_int(FIELD_CUSTOM_DATA);
    w.bin(data, length);
    return w.ok() ? w.size() : 0;
}

// The list of a message that carries telemetry and nothing else: the time,
// an empty title, an empty content, and the telemetry field. Returns its
// length, or 0 when it does not fit.
inline size_t write_telemetry_message(uint8_t* out, size_t capacity, double timestamp,
                                      const uint8_t* telemetry, size_t telemetry_length) {
    Writer w(out, capacity);
    w.array(4);
    w.float64(timestamp);
    w.bin(nullptr, 0);
    w.bin(nullptr, 0);
    w.map(1);
    w.unsigned_int(FIELD_TELEMETRY);
    w.bin(telemetry, telemetry_length);
    return w.ok() ? w.size() : 0;
}

// The app data of an lxmf.delivery announce: a display name, and no cost
// asked of those who write to the address. Returns its length, or 0 when it
// does not fit.
inline size_t write_announce_data(uint8_t* out, size_t capacity, const char* name, size_t name_length) {
    Writer w(out, capacity);
    w.array(2);
    w.bin((const uint8_t*)name, name_length);
    w.nil();
    return w.ok() ? w.size() : 0;
}

} // namespace LxmfLite

#endif // LXMF_LITE_H
