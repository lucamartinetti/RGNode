#pragma once

#include <esp_random.h>
#include <nvs.h>
#include <psa/crypto.h>
#include <sodium.h>
#include <WebServer.h>
#include <algorithm>
#include <memory>

namespace portal_admin {

enum class Mode : uint8_t { Off, Random, Fixed };
enum class Action : uint8_t { Enroll = 1, Login, Save, Touch };
constexpr size_t MIN_FIXED = 6, MAX_FIXED = 64;
constexpr uint8_t DEFAULT_RANDOM = 6;
constexpr uint8_t CODE_CELL_WIDTH = 6;  // Adafruit GFX classic 5x7 font plus spacing.
constexpr uint8_t MAX_RANDOM = 128 / CODE_CELL_WIDTH;
constexpr size_t MAX_FORM = 16384;
constexpr size_t PREFIX = crypto_box_PUBLICKEYBYTES + crypto_box_NONCEBYTES;

struct Settings {
    Mode mode = Mode::Off;
    uint8_t salt[16] = {};
    uint8_t verifier[32] = {};
    uint8_t random_length = DEFAULT_RANDOM;
};
static_assert(offsetof(Settings, random_length) == 49, "Keep the original NVS record layout");

inline bool derive(const uint8_t* password, size_t length, const uint8_t (&salt)[16], uint8_t (&hash)[32]) {
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    const bool ok = psa_crypto_init() == PSA_SUCCESS &&
        psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256)) == PSA_SUCCESS &&
        psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, 60000) == PSA_SUCCESS &&
        psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, sizeof(salt)) == PSA_SUCCESS &&
        psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD, password, length) == PSA_SUCCESS &&
        psa_key_derivation_output_bytes(&op, hash, sizeof(hash)) == PSA_SUCCESS;
    psa_key_derivation_abort(&op);
    return ok;
}

inline Settings read_settings() {
    Settings settings;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("rgnode", NVS_READONLY, &handle);
    if (err == ESP_OK) {
        size_t length = sizeof(settings);
        err = nvs_get_blob(handle, "portal_admin", &settings, &length);
        if (err == ESP_ERR_NVS_NOT_FOUND) {
            uint8_t required = 0;
            err = nvs_get_u8(handle, "portal_login", &required);
            settings.mode = required ? Mode::Random : Mode::Off;
        } else if (err == ESP_OK) {
            if (length == offsetof(Settings, random_length)) settings.random_length = DEFAULT_RANDOM;
            else if (length != sizeof(settings)) err = ESP_ERR_INVALID_STATE;
            if (settings.mode > Mode::Fixed) err = ESP_ERR_INVALID_STATE;
            if (settings.random_length < DEFAULT_RANDOM || settings.random_length > MAX_RANDOM)
                settings.random_length = DEFAULT_RANDOM;
        }
        nvs_close(handle);
    }
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return {Mode::Random};
    return settings;
}

inline bool write_settings(const Settings& settings) {
    nvs_handle_t handle;
    if (nvs_open("rgnode", NVS_READWRITE, &handle) != ESP_OK) return false;
    const bool saved = nvs_set_blob(handle, "portal_admin", &settings, sizeof(settings)) == ESP_OK &&
                       nvs_commit(handle) == ESP_OK;
    nvs_close(handle);
    return saved;
}

template <size_t N>
void random_text(char (&out)[N], size_t length = N - 1) {
    static const char alphabet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    static_assert(sizeof(alphabet) == 33, "five bits per character");
    length = std::min(length, N - 1);
    esp_fill_random(out, length);
    for (size_t i = 0; i < length; ++i) out[i] = alphabet[(uint8_t)out[i] & 31];
    out[length] = 0;
}

class Server : public WebServer {
public:
    using WebServer::WebServer;
    // Use the firmware's regular form parser for authenticated form data.
    bool read_form(const char* body) {
        _parseArguments(String(body));
        return arg("portal_complete") == "1";
    }
};

// One schedule for the whole setup session, shared by every browser.
struct LoginBackoff {
    uint8_t delay_seconds = 0;
    uint32_t last_failure_ms = 0;

    uint8_t record_failure(uint32_t now) {
        last_failure_ms = now;
        delay_seconds = delay_seconds ? std::min(2 * delay_seconds, 60) : 1;
        return delay_seconds;
    }

    uint8_t remaining_seconds(uint32_t now) const {
        const uint32_t elapsed = now - last_failure_ms;
        const uint32_t wait_ms = delay_seconds * 1000U;
        if (elapsed >= wait_ms) return 0;
        return (wait_ms - elapsed + 999U) / 1000U;
    }
};

struct Session {
    Settings settings;
    char local_code[MAX_RANDOM + 1] = {};
    uint8_t max_random_length = MAX_RANDOM;
    char recovery_code[17] = {};
    char form_token[25] = {};
    uint8_t secret[crypto_box_SECRETKEYBYTES] = {};
    char public_hex[2 * crypto_box_PUBLICKEYBYTES + 1] = {};
    LoginBackoff backoff;
    uint64_t last_touch = 0;

    bool protected_mode() const { return settings.mode != Mode::Off; }
    void start(const Settings& saved, uint8_t display_limit = MAX_RANDOM) {
        *this = {};
        settings = saved;
        max_random_length = display_limit;
        if (settings.mode == Mode::Random) random_text(local_code, saved.random_length);
        if (protected_mode()) random_text(form_token);
        uint8_t public_key[crypto_box_PUBLICKEYBYTES];
        if (sodium_init() >= 0 && crypto_box_keypair(public_key, secret) == 0)
            sodium_bin2hex(public_hex, sizeof(public_hex), public_key, sizeof(public_key));
    }

    const char* wired_code() {
        if (settings.mode == Mode::Random) return local_code;
        if (!recovery_code[0]) random_text(recovery_code);
        return recovery_code;
    }

    // Decode one typed NaCl box. The type is inside the authenticated data.
    bool open(const String& hex, Action action, size_t limit, uint8_t* peer,
              std::unique_ptr<uint8_t[]>& plain, size_t& length) const {
        const size_t overhead = PREFIX + crypto_box_MACBYTES + 1;
        if (!public_hex[0] || hex.length() % 2 || hex.length()/2 < overhead ||
            hex.length()/2 > overhead + limit) return false;
        size_t size = hex.length()/2;
        std::unique_ptr<uint8_t[]> wire(new (std::nothrow) uint8_t[size]);
        length = size - overhead;
        plain.reset(new (std::nothrow) uint8_t[length + 2]);
        if (!wire || !plain ||
            sodium_hex2bin(wire.get(), size, hex.c_str(), hex.length(), nullptr, nullptr, nullptr) != 0 ||
            crypto_box_open_easy(plain.get(), wire.get() + PREFIX, size - PREFIX,
                                 wire.get() + crypto_box_PUBLICKEYBYTES, wire.get(), secret) != 0 ||
            plain[0] != (uint8_t)action || memchr(plain.get() + 1, 0, length)) return false;
        if (peer) memcpy(peer, wire.get(), crypto_box_PUBLICKEYBYTES);
        plain[length + 1] = 0;
        return true;
    }

    bool login(Server& server, uint8_t* peer) {
        const uint8_t remaining = backoff.remaining_seconds(millis());
        if (remaining) {
            server.sendHeader("Retry-After", String(remaining));
            server.send(429, "text/plain", "Wait a moment and try again.");
            return false;
        }
        size_t length = 0;
        std::unique_ptr<uint8_t[]> plain;
        bool ok = false;
        if (open(server.arg("packet"), Action::Login, MAX_FIXED, peer, plain, length)) {
            const uint8_t* password = plain.get() + 1;
            const char* code = settings.mode == Mode::Random ? local_code : recovery_code;
            ok = length && length == strlen(code) && sodium_memcmp(password, code, length) == 0;
            if (!ok && settings.mode == Mode::Fixed && length >= MIN_FIXED) {
                uint8_t hash[32];
                ok = derive(password, length, settings.salt, hash) &&
                     sodium_memcmp(hash, settings.verifier, sizeof(hash)) == 0;
                sodium_memzero(hash, sizeof(hash));
            }
            sodium_memzero(plain.get(), length + 2);
        }
        if (ok) {
            backoff = {};
        } else {
            server.sendHeader("Retry-After", String(backoff.record_failure(millis())));
            server.send(401, "text/plain", "Incorrect password.");
        }
        return ok;
    }

    // The form contains a random save token. Return it only inside a box
    // addressed to the browser that proved knowledge of the password.
    void send_form(Server& server, const String& html, const uint8_t* peer) const {
        if (!peer) { server.send(200, "text/html", html); return; }
        size_t size = crypto_box_NONCEBYTES + crypto_box_MACBYTES + html.length();
        std::unique_ptr<uint8_t[]> response(new (std::nothrow) uint8_t[size]);
        if (response) {
            esp_fill_random(response.get(), crypto_box_NONCEBYTES);
            if (crypto_box_easy(response.get() + crypto_box_NONCEBYTES, (const uint8_t*)html.c_str(),
                                html.length(), response.get(), peer, secret) == 0) {
                server.send_P(200, "application/octet-stream", (const char*)response.get(), size);
                return;
            }
        }
        server.send(503, "text/plain", "Unable to open settings. Try again.");
    }

    bool allow_save(Server& server) const {
        if (!protected_mode()) return true;
        size_t size;
        std::unique_ptr<uint8_t[]> plain;
        if (server.args() == 1 && open(server.arg("packet"), Action::Save, MAX_FORM, nullptr, plain, size) &&
            server.read_form((const char*)plain.get()+1) && server.arg("portal_token") == form_token) return true;
        server.send(403, "text/plain", "Sign in again before saving.");
        return false;
    }

    // A signed-in browser reports that its user is still there. The packet
    // holds the form token and a number that must grow, so a copy of an
    // earlier packet taken from the open WiFi is refused.
    bool touch(const String& packet) {
        size_t length;
        std::unique_ptr<uint8_t[]> plain;
        if (!protected_mode() || !open(packet, Action::Touch, sizeof(form_token) + 20, nullptr, plain, length)) return false;
        const char* text = (const char*)plain.get() + 1;
        const size_t token = strlen(form_token);
        if (length < token + 2 || sodium_memcmp(text, form_token, token) != 0 || text[token] != ':') return false;
        uint64_t stamp = 0;
        for (const char* digit = text + token + 1; *digit; ++digit) {
            if (*digit < '0' || *digit > '9' || stamp > (UINT64_MAX - 9) / 10) return false;
            stamp = stamp * 10 + (*digit - '0');
        }
        if (stamp <= last_touch) return false;
        last_touch = stamp;
        return true;
    }

    bool save_choice(Server& server) const {
        if (!server.hasArg("portal_login")) return true;
        const String value = server.arg("portal_login");
        Settings next;
        next.random_length = settings.random_length;
        if (value == "1") next.mode = Mode::Random;
        else if (value == "2") next.mode = Mode::Fixed;
        else if (value != "0") {
            server.send(400, "text/plain", "Invalid admin login setting.");
            return false;
        }
        const String box = server.arg("portal_box");
        if (next.mode == Mode::Random && server.hasArg("portal_length")) {
            const String value = server.arg("portal_length");
            const long length = value.toInt();
            if (length < DEFAULT_RANDOM || length > MAX_RANDOM || value != String(length) ||
                (length > max_random_length && length != settings.random_length)) {
                server.send(400, "text/plain", "Invalid random password length.");
                return false;
            }
            next.random_length = static_cast<uint8_t>(length);
        }
        if (next.mode == settings.mode && next.random_length == settings.random_length && !box.length()) return true;
        if (next.mode == Mode::Fixed) {
            size_t length;
            std::unique_ptr<uint8_t[]> plain;
            if (!open(box, Action::Enroll, MAX_FIXED, nullptr, plain, length) || length < MIN_FIXED) {
                server.send(400, "text/plain", "Enter a new password of 6 to 64 printable ASCII characters.");
                return false;
            }
            for (size_t i = 1; i <= length; ++i) {
                if (plain[i] < 32 || plain[i] > 126) {
                    server.send(400, "text/plain", "Use printable ASCII characters.");
                    return false;
                }
            }
            esp_fill_random(next.salt, sizeof(next.salt));
            bool ok = derive(plain.get()+1, length, next.salt, next.verifier);
            sodium_memzero(plain.get(), length + 2);
            if (!ok) {
                server.send(503, "text/plain", "Unable to set the password. Try again.");
                return false;
            }
        }
        if (write_settings(next)) return true;
        server.send(500, "text/plain", "Could not save the admin login setting.");
        return false;
    }
};
} // namespace portal_admin
