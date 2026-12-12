// The setup Wi-Fi's access on an emulated ESP32-S3 (../drive.py): the choice
// saved and read back through the node's own storage (NvsStorage.h on the
// emulated flash), what PortalAccess.h decides from it with the chip's
// random numbers, and the display PortalScreen.h draws for it, turned both
// ways. Each display goes out as a line of hex for the driver to read the
// QR code back from.
#include <Arduino.h>
#include <Adafruit_GFX.h>
#include <esp_random.h>

#include "NvsStorage.h"
#include "PortalAccess.h"
#include "PortalScreen.h"

static const char SSID[] = "RGNode-Setup";
static const uint16_t LIT = 1, UNLIT = 0;

static void send(const char* name, GFXcanvas1& words, GFXcanvas1& code, int width, int height) {
    GFXcanvas1 display(width, height);
    display.fillScreen(UNLIT);
    portal_screen::place(display, words, code, LIT, UNLIT);
    Serial.printf("OLED %s %d %d ", name, width, height);
    const uint8_t* bytes = display.getBuffer();
    const size_t count = (size_t)((width + 7) / 8) * height;
    for (size_t i = 0; i < count; i++) Serial.printf("%02x", bytes[i]);
    Serial.println();
}

// What a setup that starts now asks for, from what is stored, and its display.
static void scene(const char* name, uint8_t stored_mode, const char* stored_passphrase) {
    const portal_access::Access access = portal_access::resolve(
        stored_mode, stored_passphrase, [](uint8_t* bytes, size_t count) { esp_fill_random(bytes, count); });
    char grouped[48];
    portal_access::grouped(access.passphrase, grouped, sizeof(grouped), '-');
    Serial.printf("ACCESS %s mode=%d passphrase=%s grouped=%s\n", name, (int)access.mode,
                  access.open() ? "-" : access.passphrase, access.open() ? "-" : grouped);
    GFXcanvas1 words(portal_screen::PANE, portal_screen::PANE);
    GFXcanvas1 code(portal_screen::PANE, portal_screen::PANE);
    portal_screen::draw(words, code, SSID, access, LIT, UNLIT);
    send(name, words, code, 128, 64);
    send(name, words, code, 64, 128);
}

static portal_access::Stored stored_now() {
    portal_access::Stored stored;
    Preferences store;
    if (store.begin(portal_access::STORE, true)) {
        stored = portal_access::load(store);
        store.end();
    }
    return stored;
}

// A save of the setup page, as FirewallConfig.h does it, and the setup after.
static void save(const char* name, const char* mode, const char* typed) {
    const portal_access::Saved saved = portal_access::save_choice(mode, typed, stored_now().passphrase);
    bool kept = true;
    if (saved.what == portal_access::Save::StoreMode || saved.what == portal_access::Save::StoreBoth) {
        Preferences store;
        kept = store.begin(portal_access::STORE, false) && portal_access::save(store, saved, typed);
        store.end();
    }
    const portal_access::Stored stored = stored_now();
    Serial.printf("SAVE %s what=%d kept=%d mode=%d has=%d\n", name, (int)saved.what, kept ? 1 : 0,
                  (int)stored.mode, portal_access::valid_passphrase(stored.passphrase) ? 1 : 0);
    scene(name, stored.mode, stored.passphrase);
}

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.printf("PORTAL ACCESS qr=%d\n", PORTAL_SCREEN_HAS_QR);

    // A node on which nothing was ever stored.
    const portal_access::Stored fresh = stored_now();
    Serial.printf("SAVE fresh what=0 kept=1 mode=%d has=%d\n", (int)fresh.mode,
                  portal_access::valid_passphrase(fresh.passphrase) ? 1 : 0);
    scene("fresh", fresh.mode, fresh.passphrase);

    save("made", "1", "");
    save("made-again", "1", "");
    save("own", "2", "the-owner's-own");
    save("own-refused", "2", "short");
    save("open", "0", "");
    save("own-kept", "2", "");

    // What is stored is not always what was saved.
    scene("own-damaged", 2, "short");

    // The access point did not start with its passphrase.
    {
        GFXcanvas1 words(portal_screen::PANE, portal_screen::PANE);
        GFXcanvas1 code(portal_screen::PANE, portal_screen::PANE);
        portal_screen::failed(words, code, LIT, UNLIT);
        send("failed", words, code, 128, 64);
        send("failed", words, code, 64, 128);
    }
    Serial.println("PORTAL ACCESS DONE");
}

void loop() { delay(1000); }
