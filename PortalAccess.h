// ─────────────────────────────────────────────────────────────────────────────
//  PortalAccess.h — who may join the setup Wi-Fi
//
//  The setup page is plain HTTP on the node's own access point. What keeps
//  others out of it, and what keeps what is typed into it private, is the
//  access point's own WPA2: joining the network is the sign-in, so the page
//  has no sign-in, no session and no cryptography of its own.
//
//  The access point is open (as it always was), or asks for a passphrase the
//  node makes anew each time setup starts and shows on its display, or for
//  one the owner chose. FirewallConfig.h starts the access point; the rules
//  are here so that tests/native/test_portal_access.cpp can check them on a
//  host, and PortalScreen.h draws what the display shows.
//
//  The choice is kept in NVS, in a namespace of its own, as the battery
//  guard's settings are: the EEPROM image has no free bytes left before the
//  device information (PowerGuardEsp32.h).
// ─────────────────────────────────────────────────────────────────────────────
#ifndef PORTAL_ACCESS_H
#define PORTAL_ACCESS_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace portal_access {

// As stored: one byte. 0xFF (never written) and anything unknown is Open,
// which is what a node set up before this had.
enum class Mode : uint8_t { Open = 0, Random = 1, Fixed = 2 };

inline Mode mode_from_byte(uint8_t stored) {
    return stored == 1 ? Mode::Random : stored == 2 ? Mode::Fixed : Mode::Open;
}

// WPA2 takes 8 to 63 printable ASCII characters. The node keeps its Wi-Fi
// passwords in 33 bytes, this one too.
static const size_t MIN_LENGTH = 8;
static const size_t MAX_LENGTH = 32;

inline bool valid_passphrase(const char* text) {
    if (!text) return false;
    size_t length = 0;
    for (const char* c = text; *c; ++c, ++length) {
        // Unsigned, so that a byte above 0x7F is refused the same way where
        // char is signed (a host) and where it is not (the board).
        const unsigned char byte = (unsigned char)*c;
        if (byte < 0x20 || byte > 0x7E) return false;
    }
    return length >= MIN_LENGTH && length <= MAX_LENGTH;
}

// The passphrase the node makes: 12 characters of 5 bits each. 60 bits is
// far out of reach of guessing against a recorded WPA2 handshake, and short
// enough to type from the display. No 0, O, 1 or I: they are read off a
// small display and typed.
static const size_t RANDOM_LENGTH = 12;
static const char ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";

// fill_random(bytes, count) gives random bytes: the chip's generator with
// the radio on. Five bits of each byte pick a character, so every character
// is as likely as any other.
template <typename Fill>
inline void make_passphrase(char* out, Fill&& fill_random) {
    uint8_t bytes[RANDOM_LENGTH];
    fill_random(bytes, sizeof(bytes));
    for (size_t i = 0; i < RANDOM_LENGTH; ++i) out[i] = ALPHABET[bytes[i] & 31];
    out[RANDOM_LENGTH] = '\0';
    memset(bytes, 0, sizeof(bytes));
}

// What the access point of this setup asks for. An empty passphrase is an
// open network.
struct Access {
    Mode mode = Mode::Open;
    char passphrase[MAX_LENGTH + 1] = "";
    bool open() const { return passphrase[0] == '\0'; }
    // As the Wi-Fi library takes it: none for an open network.
    const char* wifi_passphrase() const { return open() ? nullptr : passphrase; }
};

// Whether the setup page may be served, given what became of the access
// point: `started` is what starting it returned, `network_open` what the
// Wi-Fi driver then says of it. Where a passphrase is asked for, the page
// is served on a network that asks for one or not at all: the driver's own
// access point, up from the moment the radio is on, is an open one. An
// open setup is served as it always was, whatever starting it returned.
inline bool may_serve(const Access& access, bool started, bool network_open) {
    if (access.open()) return true;
    return started && !network_open;
}

// From what is stored. A fixed passphrase that is not one WPA2 would take
// (never set, or the stored bytes are damaged) cannot start a network, and
// an open one in its place would let anybody in: the node makes a
// passphrase instead, which takes being at the node to read.
template <typename Fill>
inline Access resolve(uint8_t stored_mode, const char* stored_passphrase, Fill&& fill_random) {
    Access access;
    access.mode = mode_from_byte(stored_mode);
    if (access.mode == Mode::Fixed && !valid_passphrase(stored_passphrase)) access.mode = Mode::Random;
    if (access.mode == Mode::Fixed) {
        strncpy(access.passphrase, stored_passphrase, MAX_LENGTH);
        access.passphrase[MAX_LENGTH] = '\0';
    } else if (access.mode == Mode::Random) {
        make_passphrase(access.passphrase, fill_random);
    }
    return access;
}

// What a save does with the two fields of the page.
enum class Save {
    Keep,        // the form has no such field (a page from before): nothing changes
    StoreMode,   // the mode, and the passphrase already stored
    StoreBoth,   // the mode and the passphrase typed
    Refuse,      // a passphrase of the owner's is asked for, and there is none WPA2 takes
};
struct Saved {
    Save what = Save::Keep;
    Mode mode = Mode::Open;
};
inline Saved save_choice(const char* submitted_mode, const char* typed, const char* stored_passphrase) {
    Saved saved;
    if (!submitted_mode || !*submitted_mode) return saved;
    if (strcmp(submitted_mode, "0") != 0 && strcmp(submitted_mode, "1") != 0 && strcmp(submitted_mode, "2") != 0) {
        saved.what = Save::Refuse;
        return saved;
    }
    saved.mode = mode_from_byte((uint8_t)(submitted_mode[0] - '0'));
    saved.what = Save::StoreMode;
    if (saved.mode != Mode::Fixed) return saved;
    if (typed && *typed) saved.what = valid_passphrase(typed) ? Save::StoreBoth : Save::Refuse;
    else if (!valid_passphrase(stored_passphrase)) saved.what = Save::Refuse;
    return saved;
}

// Where the choice is kept: a store of named values with the calls of
// Preferences (NvsStorage.h), opened on the namespace STORE.
static const char STORE[] = "setup";
static const char STORE_MODE[] = "mode";
static const char STORE_PASSPHRASE[] = "pass";

struct Stored {
    uint8_t mode = 0;
    char passphrase[MAX_LENGTH + 1] = "";
};

// What is stored; open and no passphrase where nothing is.
template <typename Store>
inline Stored load(Store& store) {
    Stored stored;
    stored.mode = store.getUChar(STORE_MODE, 0);
    const size_t length = store.getBytesLength(STORE_PASSPHRASE);
    if (length > 0 && length <= MAX_LENGTH && store.getBytes(STORE_PASSPHRASE, stored.passphrase, length) == length) {
        stored.passphrase[length] = '\0';
    } else {
        stored.passphrase[0] = '\0';
    }
    return stored;
}

// Stores what save_choice() decided. The passphrase goes first, so that a
// choice which asks for it is never stored ahead of it. False when the
// store did not take it.
template <typename Store>
inline bool save(Store& store, const Saved& saved, const char* typed) {
    if (saved.what != Save::StoreMode && saved.what != Save::StoreBoth) return true;
    if (saved.what == Save::StoreBoth) {
        const size_t length = strlen(typed);
        if (store.putBytes(STORE_PASSPHRASE, typed, length) != length) return false;
    }
    return store.putUChar(STORE_MODE, (uint8_t)saved.mode) == 1;
}

// "ABCD EFGH JKLM": in fours, for reading it off and typing it. out takes
// the length and a quarter more, and the end.
inline void grouped(const char* passphrase, char* out, size_t size, char between = ' ') {
    size_t used = 0;
    for (size_t i = 0; passphrase[i]; ++i) {
        const bool gap = i && i % 4 == 0;
        if (used + (gap ? 2 : 1) >= size) break;
        if (gap) out[used++] = between;
        out[used++] = passphrase[i];
    }
    if (size) out[used] = '\0';
}

// The text a phone's camera takes to join a Wi-Fi network:
// WIFI:T:WPA;S:<name>;P:<passphrase>;; or WIFI:T:nopass;S:<name>;; with
// \ ; , : and " escaped by a backslash. Out is Arduino's String or a
// std::string.
template <typename Out>
inline void append_wifi_qr(Out& out, const char* ssid, const char* passphrase) {
    auto escaped = [&out](const char* text) {
        for (const char* c = text; *c; ++c) {
            if (*c == '\\' || *c == ';' || *c == ',' || *c == ':' || *c == '"') out += '\\';
            out += *c;
        }
    };
    const bool open = !passphrase || !*passphrase;
    out += open ? "WIFI:T:nopass;S:" : "WIFI:T:WPA;S:";
    escaped(ssid);
    out += ';';
    if (!open) {
        out += "P:";
        escaped(passphrase);
        out += ';';
    }
    out += ';';
}

// Draws a QR code of `modules` a side into a lit square of `side` pixels at
// (x, y): every module the same whole number of pixels, at least two, since
// a camera reads the code off a small display and modules of uneven width
// break the 1:1:3:1:1 of its corner patterns. What is left over is the lit
// margin the code needs around it. dark(column, row) says whether a module
// is dark. False, with nothing drawn, when the code does not fit so.
// Screen has fillRect(x, y, w, h, colour), as Adafruit_GFX.
template <typename Screen, typename Dark>
inline bool draw_qr(Screen& screen, int x, int y, int side, int modules, Dark&& dark,
                    uint16_t lit, uint16_t unlit) {
    // One module of margin a side at the least; the display's own dark
    // border does not count as margin.
    if (modules <= 0) return false;
    const int scale = side / (modules + 2);
    if (scale < 2) return false;
    const int margin = (side - modules * scale) / 2;
    screen.fillRect(x, y, side, side, lit);
    for (int row = 0; row < modules; ++row) {
        for (int column = 0; column < modules; ++column) {
            if (dark(column, row)) {
                screen.fillRect(x + margin + column * scale, y + margin + row * scale, scale, scale, unlit);
            }
        }
    }
    return true;
}

}  // namespace portal_access

#endif
