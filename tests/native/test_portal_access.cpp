// PortalAccess.h: who may join the setup Wi-Fi, the passphrase the node makes,
// what a save does with the page's two fields, the text of the join code and
// how it is drawn.
#include "../../PortalAccess.h"
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

static int failures = 0;
static void check(bool ok, const char* what) {
    if (!ok) { std::printf("FAIL: %s\n", what); failures++; }
}

// A screen that keeps its pixels: 1 lit, 0 dark, -1 never drawn.
struct Screen {
    int width, height;
    std::vector<int> pixels;
    Screen(int w, int h) : width(w), height(h), pixels((size_t)(w * h), -1) {}
    void fillRect(int x, int y, int w, int h, uint16_t colour) {
        for (int row = y; row < y + h; ++row)
            for (int column = x; column < x + w; ++column)
                if (row >= 0 && row < height && column >= 0 && column < width) pixels[(size_t)(row * width + column)] = colour;
    }
    int at(int x, int y) const { return pixels[(size_t)(y * width + x)]; }
};

// A store of named values with the calls of Preferences (NvsStorage.h).
struct Store {
    std::map<std::string, std::string> values;
    bool refuses = false;       // as a store that cannot write
    bool refuses_bytes = false; // or one that takes a number and no more
    std::vector<std::string> written;
    size_t putUChar(const char* key, uint8_t value) {
        if (refuses) return 0;
        values[key] = std::string(1, (char)value);
        written.push_back(key);
        return 1;
    }
    size_t putBytes(const char* key, const void* value, size_t length) {
        if (refuses || refuses_bytes || !value || !length) return 0;
        values[key] = std::string((const char*)value, length);
        written.push_back(key);
        return length;
    }
    uint8_t getUChar(const char* key, uint8_t fallback = 0) {
        return values.count(key) ? (uint8_t)values[key][0] : fallback;
    }
    size_t getBytesLength(const char* key) { return values.count(key) ? values[key].size() : 0; }
    size_t getBytes(const char* key, void* buffer, size_t max_length) {
        const size_t length = getBytesLength(key);
        if (!length || !buffer || !max_length) return length;
        if (length > max_length) return 0;
        memcpy(buffer, values[key].data(), length);
        return length;
    }
};

int main() {
    using namespace portal_access;

    // ── The stored byte ──
    check(mode_from_byte(0) == Mode::Open, "0 is open");
    check(mode_from_byte(1) == Mode::Random, "1 is a passphrase the node makes");
    check(mode_from_byte(2) == Mode::Fixed, "2 is the owner's passphrase");
    check(mode_from_byte(0xFF) == Mode::Open, "never written: open, as a node set up before this");
    check(mode_from_byte(3) == Mode::Open && mode_from_byte(0x73) == Mode::Open, "anything else: open");

    // ── What WPA2 takes ──
    check(!valid_passphrase(nullptr) && !valid_passphrase(""), "none is not one");
    check(!valid_passphrase("1234567"), "seven characters are too few");
    check(valid_passphrase("12345678"), "eight are enough");
    check(valid_passphrase("a passphrase with spaces & marks"), "32 characters, spaces and punctuation");
    check(!valid_passphrase("a passphrase with spaces & marks!"), "33 are too many for where it is kept");
    check(!valid_passphrase("pass\tphrase"), "a control character is refused");
    check(!valid_passphrase("passphras\xc3\xa9"), "so is a letter outside ASCII");
    check(!valid_passphrase("passphrase\x7f"), "and DEL");
    check(!valid_passphrase("passphrase\x80") && !valid_passphrase("passphrase\xff"), "and any byte above it");
    check(valid_passphrase(" ~~~~~~ "), "the first and the last printable character are taken");

    // ── The passphrase the node makes ──
    check(strlen(ALPHABET) == 32, "the alphabet has 32 characters: five bits each");
    check(std::set<char>(ALPHABET, ALPHABET + 32).size() == 32, "all different");
    for (const char* c = "01OIabc "; *c; ++c) check(!strchr(ALPHABET, *c), "no look-alike, lower-case letter or space in it");
    {
        // Every byte value picks a character, each character from eight values.
        int picked[32] = {};
        for (int byte = 0; byte < 256; ++byte) {
            char made[RANDOM_LENGTH + 1];
            make_passphrase(made, [byte](uint8_t* bytes, size_t count) { memset(bytes, byte, count); });
            check(strlen(made) == RANDOM_LENGTH, "twelve characters");
            const char* place = strchr(ALPHABET, made[0]);
            check(place != nullptr, "from the alphabet");
            if (place) picked[place - ALPHABET]++;
            check(valid_passphrase(made), "one WPA2 takes");
        }
        bool even = true;
        for (int count : picked) even = even && count == 8;
        check(even, "every character as likely as any other");

        // Each character from a byte of its own.
        char made[RANDOM_LENGTH + 1];
        make_passphrase(made, [](uint8_t* bytes, size_t count) { for (size_t i = 0; i < count; ++i) bytes[i] = (uint8_t)i; });
        check(std::string(made) == "ABCDEFGHJKLM", "the bytes 0 to 11 give the first twelve characters");
    }

    // ── What a setup's access point asks for ──
    {
        int asked = 0;
        auto fill = [&asked](uint8_t* bytes, size_t count) { memset(bytes, ++asked, count); };

        Access open = resolve(0xFF, "", fill);
        check(open.mode == Mode::Open && open.open() && asked == 0, "open: no passphrase, none made");

        Access first = resolve(1, "", fill);
        Access second = resolve(1, "", fill);
        check(first.mode == Mode::Random && !first.open() && valid_passphrase(first.passphrase), "made by the node");
        check(strcmp(first.passphrase, second.passphrase) != 0, "a new one each time");
        Access ignores = resolve(1, "the owner's own", fill);
        check(strcmp(ignores.passphrase, "the owner's own") != 0, "the stored one is not used for it");

        asked = 0;
        Access fixed = resolve(2, "the owner's own", fill);
        check(fixed.mode == Mode::Fixed && std::string(fixed.passphrase) == "the owner's own" && asked == 0,
              "the owner's, as stored");
        Access longest = resolve(2, "a passphrase with spaces & marks", fill);
        check(std::string(longest.passphrase) == "a passphrase with spaces & marks", "all 32 characters of it");

        // An access point cannot start with these, and must not start open.
        for (const char* damaged : {"", "short", "pass\xffphrase"}) {
            Access fallback = resolve(2, damaged, fill);
            check(fallback.mode == Mode::Random && valid_passphrase(fallback.passphrase),
                  "the owner's passphrase missing or damaged: the node makes one, never an open network");
        }

        // What the Wi-Fi library is given.
        check(open.wifi_passphrase() == nullptr, "an open network: no passphrase to the library");
        check(first.wifi_passphrase() == first.passphrase && fixed.wifi_passphrase() == fixed.passphrase,
              "otherwise the passphrase of this setup");

        // Whether the page is served, by what became of the access point.
        check(may_serve(first, true, false) && may_serve(fixed, true, false), "started, and it asks for a passphrase: served");
        check(!may_serve(first, false, true) && !may_serve(fixed, false, true),
              "not started, the driver's own open network is up: not served");
        check(!may_serve(first, true, true), "said to have started, yet open: not served");
        check(!may_serve(first, false, false), "not started: not served");
        check(may_serve(open, true, true) && may_serve(open, false, true), "an open setup is served as it always was");
    }

    // ── Kept across a restart ──
    {
        auto fill = [](uint8_t* bytes, size_t count) { memset(bytes, 7, count); };
        Store store;
        Stored nothing = load(store);
        check(nothing.mode == 0 && nothing.passphrase[0] == '\0', "nothing stored: open, no passphrase");
        check(resolve(nothing.mode, nothing.passphrase, fill).open(), "which is an open setup");

        // As a save goes: the choice from the form and what is stored, then stored.
        auto submit = [&store](const char* mode, const char* typed) {
            const Saved saved = save_choice(mode, typed, load(store).passphrase);
            return saved.what != Save::Refuse && save(store, saved, typed);
        };
        check(submit("2", "a passphrase with spaces & marks"), "the owner's passphrase, the longest there is, saved");
        check(store.written == std::vector<std::string>({STORE_PASSPHRASE, STORE_MODE}),
              "the passphrase is stored before the choice that asks for it");
        Stored own = load(store);
        check(own.mode == 2 && std::string(own.passphrase) == "a passphrase with spaces & marks", "and read back whole");
        Access access = resolve(own.mode, own.passphrase, fill);
        check(access.mode == Mode::Fixed && std::string(access.passphrase) == "a passphrase with spaces & marks",
              "the next setup asks for it");

        check(submit("1", "") && load(store).mode == 1, "then a passphrase the node makes");
        check(std::string(load(store).passphrase) == "a passphrase with spaces & marks", "the owner's stays stored");
        check(submit("2", "") && load(store).mode == 2, "back to the owner's with the field left empty");
        check(std::string(load(store).passphrase) == "a passphrase with spaces & marks", "the one from before");
        check(submit("2", "another one") && std::string(load(store).passphrase) == "another one", "a new one replaces it");

        const auto before = store.values;
        check(!submit("2", "short") && store.values == before, "one WPA2 would not take: refused, nothing stored");
        check(submit("", "typed in vain") && store.values == before, "a form without the choice: nothing stored");

        store.refuses = true;
        check(!save(store, save_choice("0", "", "another one"), ""), "a store that cannot write: the save says so");
        check(!save(store, save_choice("2", "a third one", ""), "a third one"), "for the passphrase too");
        store.refuses = false;
        check(submit("1", ""), "back to a passphrase the node makes");
        store.refuses_bytes = true;
        check(!save(store, save_choice("2", "a third one", ""), "a third one") && load(store).mode == 1,
              "a passphrase that could not be stored: the save says so, and the choice that asks for it is not stored");
        store.refuses_bytes = false;

        // What is stored need not be what was saved.
        store.values[STORE_PASSPHRASE] = std::string(40, 'x');
        check(load(store).passphrase[0] == '\0', "a stored passphrase too long for its place is none");
        check(resolve(2, load(store).passphrase, fill).mode == Mode::Random, "and the node makes one");
        store.values[STORE_PASSPHRASE] = std::string("abc\0defghijk", 12);
        check(resolve(2, load(store).passphrase, fill).mode == Mode::Random, "one cut short by a zero byte likewise");
        store.values[STORE_MODE] = std::string(1, (char)0xFF);
        check(mode_from_byte(load(store).mode) == Mode::Open, "a choice that is none of the three: open");
    }

    // ── What a save does ──
    {
        auto choice = [](const char* mode, const char* typed, const char* stored) { return save_choice(mode, typed, stored); };
        check(choice("", "", "").what == Save::Keep && choice(nullptr, "typed in vain", "").what == Save::Keep,
              "a form without the field changes nothing");
        check(choice("0", "", "").what == Save::StoreMode && choice("0", "", "").mode == Mode::Open, "open");
        check(choice("1", "", "").what == Save::StoreMode && choice("1", "", "").mode == Mode::Random, "made by the node");
        check(choice("1", "short", "").what == Save::StoreMode, "a passphrase typed for another choice is not looked at");
        check(choice("2", "my own passphrase", "").what == Save::StoreBoth && choice("2", "my own passphrase", "").mode == Mode::Fixed,
              "the owner's, typed");
        check(choice("2", "", "saved before").what == Save::StoreMode, "the owner's, kept from before");
        check(choice("2", "new one here", "saved before").what == Save::StoreBoth, "a new one replaces it");
        check(choice("2", "", "").what == Save::Refuse, "the owner's asked for, none typed, none saved: refused");
        check(choice("2", "short", "saved before").what == Save::Refuse, "too short: refused, the saved one is not taken instead");
        check(choice("2", "a passphrase with spaces & marks!", "").what == Save::Refuse, "too long: refused");
        check(choice("3", "", "").what == Save::Refuse && choice("open", "", "").what == Save::Refuse && choice("22", "", "").what == Save::Refuse,
              "a choice the page does not offer: refused");
    }

    // ── For reading off and typing ──
    {
        char out[48];
        grouped("ABCDEFGHJKLM", out, sizeof(out));
        check(std::string(out) == "ABCD EFGH JKLM", "in fours");
        grouped("ABCDEFGHJK", out, sizeof(out), '-');
        check(std::string(out) == "ABCD-EFGH-JK", "a last group may be short");
        char exact[15];
        grouped("ABCDEFGHJKLM", exact, sizeof(exact));
        check(std::string(exact) == "ABCD EFGH JKLM", "a buffer of the length, a quarter more and the end is enough");
        char small[8] = "#######";
        grouped("ABCDEFGHJKLM", small, sizeof(small));
        check(std::string(small) == "ABCD EF", "a shorter one takes what fits");
        char one[1] = {'#'};
        grouped("ABCDEFGHJKLM", one, sizeof(one));
        check(one[0] == '\0', "down to nothing");
    }

    // ── The text of the join code ──
    {
        auto text = [](const char* ssid, const char* passphrase) { std::string out; append_wifi_qr(out, ssid, passphrase); return out; };
        check(text("RGNode-Setup", "") == "WIFI:T:nopass;S:RGNode-Setup;;", "an open network");
        check(text("RGNode-Setup", nullptr) == "WIFI:T:nopass;S:RGNode-Setup;;", "no passphrase given");
        check(text("RGNode-Setup", "ABCDEFGHJKLM") == "WIFI:T:WPA;S:RGNode-Setup;P:ABCDEFGHJKLM;;", "with a passphrase");
        check(text("a;b", "p:q\\r,s\"t") == "WIFI:T:WPA;S:a\\;b;P:p\\:q\\\\r\\,s\\\"t;;", "the five special characters escaped");
        // Version 3 at the lowest error correction holds 53 bytes; the code on the display is no larger.
        check(text("RGNode-Setup", "ABCDEFGHJKLM").size() <= 53, "the node's own passphrase fits the code the display has room for");
    }

    // ── Drawing a code ──
    {
        // A corner pattern in a code of 29: 7 dark, 5 light, 3 dark, nested.
        auto finder = [](int column, int row) {
            if (column > 6 || row > 6) return false;
            const bool ring = column == 0 || column == 6 || row == 0 || row == 6;
            const bool middle = column >= 2 && column <= 4 && row >= 2 && row <= 4;
            return ring || middle;
        };
        Screen screen(128, 64);
        check(draw_qr(screen, 64, 0, 64, 29, finder, 1, 0), "29 modules fit a pane of 64");
        // Two pixels a module, three of lit margin each side.
        bool margin = true, outside = true;
        for (int y = 0; y < 64; ++y) {
            for (int x = 0; x < 128; ++x) {
                if (x < 64) outside = outside && screen.at(x, y) == -1;
                else if (x < 67 || x >= 125 || y < 3 || y >= 61) margin = margin && screen.at(x, y) == 1;
            }
        }
        check(outside, "nothing drawn outside its square");
        check(margin, "a lit margin all round");
        // Along the middle of the pattern: dark, light, dark x 3, light, dark, each module two pixels.
        std::string run;
        for (int x = 67; x < 67 + 14; ++x) run += screen.at(x, 3 + 3 * 2) ? '.' : '#';
        check(run == "##..######..##", "the corner pattern keeps its 1:1:3:1:1");
        check(screen.at(67, 3) == 0 && screen.at(68, 4) == 0 && screen.at(69, 5) == 1, "a module is a square of two by two");

        Screen smaller(64, 64);
        check(draw_qr(smaller, 0, 0, 64, 25, finder, 1, 0) && smaller.at(6, 6) == 1 && smaller.at(7, 7) == 0,
              "25 modules: two pixels each, seven of margin");
        Screen untouched(64, 64);
        check(!draw_qr(untouched, 0, 0, 64, 33, finder, 1, 0), "33 modules would get one pixel each: not drawn");
        bool blank = true;
        for (int pixel : untouched.pixels) blank = blank && pixel == -1;
        check(blank, "and nothing is drawn of it");
        check(!draw_qr(untouched, 0, 0, 64, 0, finder, 1, 0), "no code, nothing drawn");
    }

    if (failures == 0) std::printf("test_portal_access: all passed\n");
    return failures == 0 ? 0 : 1;
}
