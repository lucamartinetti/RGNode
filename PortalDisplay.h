#pragma once

#include <Adafruit_GFX.h>
#include "PortalAdmin.h"
#include "PortalWifiQr.h"

namespace portal_display {

inline uint8_t line_capacity(int width) {
    return std::min<int>(portal_admin::MAX_RANDOM, width / portal_admin::CODE_CELL_WIDTH);
}

inline void draw_qr(Adafruit_GFX& screen, int x, int y, int size, uint16_t light, uint16_t dark) {
    constexpr int modules = sizeof(portal_wifi::join_qr) / sizeof(portal_wifi::join_qr[0]);
    constexpr int with_margin = modules + 8;
    const int margin = (4 * size + with_margin - 1) / with_margin;
    const int side = size - 2 * margin;
    int edge[modules + 1];
    for (int i = 0; i <= modules; ++i) edge[i] = margin + (i * side + modules / 2) / modules;

    screen.fillRect(x, y, size, size, light);
    for (int row = 0; row < modules; ++row) {
        for (int col = 0; col < modules; ++col) {
            if (portal_wifi::join_qr[row][col / 8] & (0x80 >> (col % 8)))
                screen.fillRect(x + edge[col], y + edge[row], edge[col+1] - edge[col],
                                edge[row+1] - edge[row], dark);
        }
    }
}

// The classic font uses five ink columns. Allow wider tracking for a short code.
inline void centered(Adafruit_GFX& screen, int y, const char* text, size_t limit = SIZE_MAX, int step = 6) {
    const int count = std::min(strlen(text), limit);
    const int width = (count - 1) * step + 5;
    const int x = (screen.width() - width) / 2;
    for (int i = 0; i < count; ++i) {
        screen.setCursor(x + i * step, y);
        screen.write(text[i]);
    }
}

inline void draw(Adafruit_GFX& screen, portal_admin::Mode mode, const char* code,
                 uint16_t light, uint16_t dark) {
    screen.setFont(nullptr);
    screen.setTextColor(light);
    screen.setTextWrap(false);
    screen.setTextSize(1);
    const bool random = mode == portal_admin::Mode::Random;
    const size_t length = random ? strlen(code) : 0;
    const int step = length == portal_admin::DEFAULT_RANDOM ? 8 : portal_admin::CODE_CELL_WIDTH;
    if (screen.width() < 128) {
        const uint8_t columns = line_capacity(screen.width());
        const bool wrapped = length > columns;  // A longer preference saved before rotation.
        centered(screen, 0, "Join Wi-Fi");
        constexpr size_t split = sizeof("RGNode-") - 1;
        centered(screen, 10, portal_wifi::ssid, split);
        centered(screen, 18, portal_wifi::ssid + split);
        const int qr_size = wrapped ? 60 : 64;
        draw_qr(screen, (screen.width() - qr_size) / 2, 27, qr_size, light, dark);
        if (random) {
            centered(screen, wrapped ? 88 : 93, "Admin code");
            screen.setTextSize(1, wrapped ? 1 : 2);
            int y = wrapped ? 96 : 103;
            for (size_t i = 0; i < length; i += columns) {
                centered(screen, y, code + i, columns, step);
                y += 8;
            }
            screen.setTextSize(1);
        } else if (mode == portal_admin::Mode::Fixed) {
            centered(screen, 93, "Admin");
            centered(screen, 104, "sign-in");
        }
        centered(screen, 120, "10.0.0.1");
    } else {
        draw_qr(screen, 0, 0, 54, light, dark);
        screen.setCursor(56, 2);  screen.print("Join Wi-Fi");
        screen.setCursor(56, 15); screen.print(portal_wifi::ssid);
        screen.setCursor(56, 28); screen.print("10.0.0.1");
        if (random) {
            screen.setCursor(56, 45); screen.print("Admin code");
            centered(screen, 56, code, length, step);
        } else if (mode == portal_admin::Mode::Fixed) {
            centered(screen, 56, "Admin sign-in");
        }
    }
}

} // namespace portal_display
