// ─────────────────────────────────────────────────────────────────────────────
//  PortalScreen.h — what the display shows while setup is open
//
//  Two panes of 64 x 64, side by side or one under the other as the display
//  is turned: how to join the setup Wi-Fi in words, and as the QR code a
//  phone's camera takes. A passphrase the node made is on both; one the
//  owner chose is on neither (PortalAccess.h).
//
//  The QR code is made by the framework's own generator (ESP-IDF's qrcode
//  component). tests/qemu_portal_access draws these panes on an emulated
//  ESP32-S3 and reads the code back.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef PORTAL_SCREEN_H
#define PORTAL_SCREEN_H

#include <Adafruit_GFX.h>
#include <string.h>

#include "PortalAccess.h"

#if __has_include("qrcode.h")
#include "qrcode.h"
#define PORTAL_SCREEN_HAS_QR 1
#else
#define PORTAL_SCREEN_HAS_QR 0
#endif

namespace portal_screen {

static const int PANE = 64;
// The largest code that still gets two pixels a module in a pane: 29
// modules. The network's name and a passphrase the node made fit it.
static const int QR_MAX_VERSION = 3;

inline void centred(Adafruit_GFX& pane, int y, const char* text, uint8_t size = 1) {
    pane.setTextSize(size);
    pane.setCursor((PANE - (int)strlen(text) * 6 * size) / 2 + size / 2, y);
    pane.print(text);
}

// The network's name on two lines when one is too short for it:
// "RGNode-" and "Setup".
inline int name_lines(Adafruit_GFX& pane, int y, const char* ssid) {
    const char* dash = strchr(ssid, '-');
    if (strlen(ssid) <= 10 || !dash) {
        centred(pane, y, ssid);
        return y + 8;
    }
    char first[11] = "";
    strncat(first, ssid, (size_t)(dash - ssid + 1) < sizeof(first) - 1 ? (size_t)(dash - ssid + 1) : sizeof(first) - 1);
    centred(pane, y, first);
    centred(pane, y + 8, dash + 1);
    return y + 16;
}

#if PORTAL_SCREEN_HAS_QR
struct QrTarget {
    Adafruit_GFX* pane;
    uint16_t lit, unlit;
    bool drawn;
};
inline void qr_to_pane(esp_qrcode_handle_t code, void* user_data) {
    QrTarget& target = *(QrTarget*)user_data;
    target.drawn = portal_access::draw_qr(
        *target.pane, 0, 0, PANE, esp_qrcode_get_size(code),
        [code](int column, int row) { return esp_qrcode_get_module(code, column, row); },
        target.lit, target.unlit);
}
#endif

// The code that joins the network, filling the pane. False, and the pane
// left dark, when there is no generator or the text is too long for a code
// this small.
inline bool join_code(Adafruit_GFX& pane, const char* ssid, const char* passphrase,
                      uint16_t lit, uint16_t unlit) {
    pane.fillScreen(unlit);
#if PORTAL_SCREEN_HAS_QR
    String text;
    portal_access::append_wifi_qr(text, ssid, passphrase);
    QrTarget target = {&pane, lit, unlit, false};
    esp_qrcode_config_t config = {};
    config.display_func_with_cb = qr_to_pane;
    config.max_qrcode_version = QR_MAX_VERSION;
    config.qrcode_ecc_level = ESP_QRCODE_ECC_LOW;
    config.user_data = &target;
    if (esp_qrcode_generate(&config, text.c_str()) != ESP_OK || !target.drawn) {
        pane.fillScreen(unlit);
        return false;
    }
    return true;
#else
    (void)ssid; (void)passphrase; (void)lit;
    return false;
#endif
}

// Both panes for a setup that has just started.
inline void draw(Adafruit_GFX& words, Adafruit_GFX& code, const char* ssid,
                 const portal_access::Access& access, uint16_t lit, uint16_t unlit) {
    words.fillScreen(unlit);
    words.setFont(nullptr);
    words.setTextColor(lit);
    words.setTextWrap(false);

    if (access.mode == portal_access::Mode::Random) {
        // The name small, the passphrase large, in fours: three lines of it,
        // ending clear of the pane's edge, which on a display turned upright
        // is where the code's lit margin begins.
        int y = name_lines(words, 0, ssid) + 1;
        for (size_t at = 0; at < strlen(access.passphrase) && y <= PANE - 17; at += 4, y += 15) {
            char group[5] = "";
            strncat(group, access.passphrase + at, 4);
            centred(words, y, group, 2);
        }
        words.setTextSize(1);
    } else {
        centred(words, 0, "CONFIG");
        centred(words, 8, "MODE");
        if (access.mode == portal_access::Mode::Fixed) {
            centred(words, 20, "Wifi SSID:");
            name_lines(words, 28, ssid);
            centred(words, 48, "with your");
            centred(words, 56, "passphrase");
        } else {
            centred(words, 24, "Connect to");
            centred(words, 32, "Wifi SSID:");
            name_lines(words, 40, ssid);
        }
    }

    // A passphrase of the owner's is not put on the display: whoever can
    // see the node would have it.
    if (access.mode == portal_access::Mode::Fixed) code.fillScreen(unlit);
    else join_code(code, ssid, access.passphrase, lit, unlit);
}

// The access point did not start with its passphrase, and setup is not
// opened without it (PortalAccess.h, may_serve): said in the first pane.
inline void failed(Adafruit_GFX& words, Adafruit_GFX& code, uint16_t lit, uint16_t unlit) {
    words.fillScreen(unlit);
    code.fillScreen(unlit);
    words.setFont(nullptr);
    words.setTextColor(lit);
    words.setTextWrap(false);
    centred(words, 0, "CONFIG");
    centred(words, 8, "MODE");
    centred(words, 24, "Setup WiFi");
    centred(words, 32, "did not");
    centred(words, 40, "start");
    centred(words, 56, "Restarting");
}

// The two panes on the display: the code beside the words or under them,
// as the display is turned; on a display with room for one pane, the words.
inline void place(Adafruit_GFX& display, GFXcanvas1& words, GFXcanvas1& code, uint16_t lit, uint16_t unlit) {
    display.drawBitmap(0, 0, words.getBuffer(), words.width(), words.height(), lit, unlit);
    if (display.width() >= 2 * PANE) {
        display.drawBitmap(PANE, 0, code.getBuffer(), code.width(), code.height(), lit, unlit);
    } else if (display.height() >= 2 * PANE) {
        display.drawBitmap(0, PANE, code.getBuffer(), code.width(), code.height(), lit, unlit);
    }
}

}  // namespace portal_screen

#endif
