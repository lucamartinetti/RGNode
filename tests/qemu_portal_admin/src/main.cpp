// The real HTTP handlers, NVS and crypto over TCP loopback on an emulated S3.
#include <Arduino.h>
#include <vector>
#include <NetworkClient.h>
#include <WebServer.h>
#include <esp_netif.h>
#include "../../../PortalAdmin.h"
#include "../../../PortalLogin.h"
#include "../../../PortalDisplay.h"

using namespace portal_admin;
static Session session;
static portal_admin::Server server(8080);
static unsigned failures, saves;
static uint32_t last_use;
static uint8_t login_slot;
static constexpr uint32_t idle_ms = 600000;
static uint8_t client_public[32], client_secret[32], node_public[32];

static void check(bool passed, const char* message) {
    Serial.printf("%s %s\n", passed ? "PASS" : "FAIL", message);
    if (!passed) ++failures;
}

struct Reply {
    int status = 0;
    String headers;
    std::vector<uint8_t> body;
};

static Reply request(const char* method, const char* path, const String& body = "") {
    NetworkClient socket;
    Reply reply;
    if (!socket.connect(IPAddress(127,0,0,1),8080)) return reply;
    socket.printf("%s %s HTTP/1.1\r\nHost: 10.0.0.1\r\nConnection: close\r\n"
                  "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: %u\r\n\r\n",
                  method, path, (unsigned)body.length());
    socket.print(body);
    // PBKDF2 on an emulated S3 can take longer than 30s on a busy CI host.
    socket.setTimeout(120000);
    String line = socket.readStringUntil('\n');
    reply.status = line.substring(9,12).toInt();
    size_t size = 0;
    while ((line = socket.readStringUntil('\n')).length() && line != "\r") {
        reply.headers += line;
        if (line.startsWith("Content-Length:")) size = line.substring(15).toInt();
    }
    reply.body.resize(size);
    if (size && socket.readBytes(reply.body.data(),size) != size) reply.status = 0;
    return reply;
}

static void restart(uint8_t limit = MAX_RANDOM) {
    session.start(read_settings(), limit);
    sodium_hex2bin(node_public, sizeof(node_public), session.public_hex, strlen(session.public_hex),
                   nullptr, nullptr, nullptr);
}

static String box(Action action, const String& value) {
    std::vector<uint8_t> plain(value.length()+1);
    plain[0] = (uint8_t)action;
    memcpy(plain.data()+1,value.c_str(),value.length());
    std::vector<uint8_t> wire(PREFIX + crypto_box_MACBYTES + plain.size());
    memcpy(wire.data(),client_public,32);
    randombytes_buf(wire.data()+32,crypto_box_NONCEBYTES);
    if (crypto_box_easy(wire.data()+PREFIX,plain.data(),plain.size(),wire.data()+32,node_public,client_secret) != 0) return "";
    std::vector<char> hex(2*wire.size()+1);
    sodium_bin2hex(hex.data(),hex.size(),wire.data(),wire.size());
    return String(hex.data());
}

static Reply login(const String& password) {
    return request("POST","/login","packet="+box(Action::Login,password));
}

static String read_token(const Reply& r) {
    const size_t overhead = crypto_box_NONCEBYTES + crypto_box_MACBYTES;
    if (r.status != 200 || r.body.size() <= overhead) return "";
    std::vector<uint8_t> html(r.body.size()-overhead+1, 0);
    if (crypto_box_open_easy(html.data(),r.body.data()+crypto_box_NONCEBYTES,
        r.body.size()-crypto_box_NONCEBYTES,r.body.data(),node_public,client_secret) != 0) return "";
    return String((const char*)html.data());  // The fixture returns just the form token.
}

static int save(const String& token, const char* mode, const String& packed = "", const String& length = "") {
    String fields = "portal_token=" + token + "&portal_login=" + mode + "&portal_box=" + packed + "&portal_complete=1";
    if (length.length()) fields += "&portal_length=" + length;
    return request("POST","/save","packet="+box(Action::Save,fields)).status;
}

static Reply activity(const String& page, const String& ticket = "") {
    if (ticket.isEmpty()) return request("POST","/status","packet="+box(Action::Status,page));
    return request("POST","/touch","packet="+box(Action::Touch,page+":"+ticket));
}

static String ticket_from(const Reply& reply) {
    if (reply.status != 200) return "";
    const String json((const char*)reply.body.data(), reply.body.size());
    const String marker = "\"ticket\":\"";
    const int pos = json.indexOf(marker);
    return pos < 0 ? String("") : json.substring(pos + marker.length(), json.lastIndexOf('"'));
}

static void emit_screen(GFXcanvas1& screen, const char* name, Mode mode, const char* code) {
    screen.fillScreen(0);
    portal_display::draw(screen, mode, code, 1, 0);
    Serial.printf("OLED %d %s %s ", screen.width(), name, portal_wifi::ssid);
    for (size_t i = 0; i < (size_t)screen.width() * screen.height() / 8; ++i)
        Serial.printf("%02x", screen.getBuffer()[i]);
    Serial.println();
}

static void check_displays() {
    const char* sample = "K7M4X2N9R5B3Y8D4T6W2A";
    for (int width : {64, 128}) {
        GFXcanvas1 screen(width, width == 64 ? 128 : 64);
        const uint8_t columns = portal_display::line_capacity(width);
        emit_screen(screen, "default", Mode::Random, "K7M4X2");
        emit_screen(screen, "fixed", Mode::Fixed, "");
        emit_screen(screen, "open", Mode::Off, "");
        String maximum = String(sample).substring(0, columns);
        emit_screen(screen, "maximum", Mode::Random, maximum.c_str());
        if (width == 64) emit_screen(screen, "rotated", Mode::Random, sample);

        // A 21-character setting survives rotation. Check every glyph of the
        // longest code against the GFX font, including the final partial row.
        bool fits = columns == (width == 64 ? 10 : 21);
        GFXcanvas1 glyph(CODE_CELL_WIDTH, 8);
        glyph.setTextColor(1);
        glyph.setTextWrap(false);
        for (size_t i = 0; sample[i]; ++i) {
            glyph.fillScreen(0);
            glyph.setCursor(0, 0);
            glyph.write(sample[i]);
            const size_t row_start = (i / columns) * columns;
            const int count = std::min<size_t>(columns, strlen(sample + row_start));
            const int x = (width - (count * CODE_CELL_WIDTH - 1)) / 2 + (i % columns) * CODE_CELL_WIDTH;
            const int y = width == 64 ? 96 + (i / columns) * 8 : 56;
            for (int dy = 0; dy < 8; ++dy)
                for (int dx = 0; dx < CODE_CELL_WIDTH; ++dx)
                    fits &= screen.getPixel(x + dx, y + dy) == glyph.getPixel(dx, dy);
        }
        check(fits, width == 64 ? "portrait fits 10 per row and wraps a saved longer code"
                                : "landscape fits all 21 characters on one row");
    }
}

static void browser(void*) {
    check_displays();
    LoginBackoff backoff;
    uint32_t now = UINT32_MAX - 500;
    bool schedule_ok = backoff.remaining_seconds(now) == 0;
    for (uint8_t seconds : {1, 2, 4, 8, 16, 32, 60, 60}) {
        const uint32_t end = now + seconds * 1000U;
        schedule_ok &= backoff.record_failure(now) == seconds &&
                       backoff.remaining_seconds(now + 1) == seconds &&
                       backoff.remaining_seconds(end - 1) == 1 &&
                       backoff.remaining_seconds(end) == 0;
        now = end;
    }
    check(schedule_ok, "wait doubles, caps at a minute and expires across timer wrap");
    check(read_settings().mode == Mode::Off, "new node defaults to off");
    check(request("GET","/").status == 200, "open settings available");
    nvs_handle_t old;
    if (nvs_open("rgnode",NVS_READWRITE,&old) == ESP_OK) {
        nvs_set_u8(old,"portal_login",1); nvs_commit(old); nvs_close(old);
    }
    restart();
    check(session.settings.mode == Mode::Random && strlen(session.wired_code()) == 6,
          "previous opt-in still generates a six-character code");
    crypto_box_keypair(client_public,client_secret);
    Reply page = request("GET","/");
    String markup((const char*)page.body.data(),page.body.size());
    check(page.status == 200 && markup.indexOf("Admin sign-in") >= 0 &&
          page.headers.indexOf("WWW-Authenticate") < 0 && markup.indexOf(session.form_token) < 0 &&
          markup.indexOf(session.local_code) < 0 && markup.indexOf("maxlength='6'") >= 0,
          "HTML login replaces the native challenge and hides the form token");
    check(request("POST","/save","portal_login=0").status == 403 && saves == 0,
          "direct save requires login");
    Reply denied = login("Wrong password");
    check(denied.status == 401 && denied.headers.indexOf("Retry-After: 1\r") >= 0,
          "first failure starts a one-second wait");
    crypto_box_keypair(client_public,client_secret); // A second browser.
    denied = login(session.local_code);
    check(denied.status == 429 && denied.headers.indexOf("Retry-After: 1\r") >= 0,
          "a different browser with the correct password also waits");
    delay(1100);
    denied = login("Wrong password");
    check(denied.status == 401 && denied.headers.indexOf("Retry-After: 2\r") >= 0,
          "next failure doubles the wait");
    delay(1100);
    denied = login(session.local_code);
    check(denied.status == 429 && denied.headers.indexOf("Retry-After: 1\r") >= 0,
          "an early retry reports only the remaining wait");
    delay(1100);
    String token = read_token(login(session.local_code));
    check(token.length() == 24, "authenticated browser decrypts the settings");
    const String first = token + ":" + String(login_slot);
    const String first_ticket = ticket_from(activity(first));
    crypto_box_keypair(client_public,client_secret);
    check(read_token(login(session.local_code)) == token, "second browser signs in");
    const String second = token + ":" + String(login_slot);
    const uint32_t before_status = last_use;
    const String second_ticket = ticket_from(activity(second));
    check(first != second && first_ticket.length() == 16 && second_ticket.length() == 16 &&
          last_use == before_status, "each page has its own ticket and status leaves expiry unchanged");
    check(activity("incorrect:0",first_ticket).status == 403 &&
          request("POST","/touch","packet="+box(Action::Status,first)).status == 403,
          "only an authenticated renewal can extend setup");
    const String next_first = ticket_from(activity(first, first_ticket));
    const String next_second = ticket_from(activity(second, second_ticket));
    check(next_first.length() == 16 && next_second.length() == 16 && next_first != first_ticket &&
          next_second != second_ticket, "two pages renew independently without client clocks");
    const uint32_t before_duplicate = last_use;
    check(activity(first,first_ticket).status == 409 && last_use == before_duplicate &&
          ticket_from(activity(first)) == next_first && last_use == before_duplicate,
          "used ticket stays spent and the current ticket can be read without renewal");
    last_use = millis() - idle_ms;
    check(activity(first).status == 410 && activity(second,next_second).status == 410,
          "status confirms expiry and a late renewal cannot reopen setup");
    denied = login("Wrong password");
    check(denied.status == 401 && denied.headers.indexOf("Retry-After: 1\r") >= 0,
          "successful sign-in resets the progression");
    check(save(token,"1","","5") == 400 && save(token,"1","","22") == 400 &&
          save(token,"1","","8x") == 400, "reject unsupported password lengths");
    check(save(token,"1","","21") == 200, "random length can change without changing mode");
    restart(10);
    check(strlen(session.wired_code()) == 21, "rotation preserves the saved length");
    token = read_token(login(session.local_code));
    check(token.length() && save(token,"1","","21") == 200 && save(token,"1","","11") == 400 &&
          save(token,"1","","10") == 200, "portrait accepts its maximum and an existing longer setting");
    restart(10);
    token = read_token(login(session.local_code));
    check(strlen(session.wired_code()) == 10 && token.length(), "ten-character login works after restart");
    check(save("incorrect","0") == 403, "invalid form token refused");
    check(save(token,"2") == 400 && read_settings().mode == Mode::Random,
          "fixed enrollment requires a password");
    check(save(token,"2","corrupt") == 400, "invalid enrollment box refused");
    const char* fixed = "Demo Passphrase 42!";
    check(save(token,"2",box(Action::Enroll,fixed)) == 200, "fixed password enrolled");
    restart();
    check(session.settings.mode == Mode::Fixed && !session.local_code[0], "fixed mode persists");
    token = read_token(login(fixed));
    check(token.length() == 24, "fixed login works after restart");
    // The previous firmware persisted only mode, salt and verifier.
    if (nvs_open("rgnode",NVS_READWRITE,&old) == ESP_OK) {
        nvs_set_blob(old,"portal_admin",&session.settings,offsetof(Settings,random_length));
        nvs_commit(old); nvs_close(old);
    }
    restart();
    token = read_token(login(fixed));
    check(token.length() && session.settings.mode == Mode::Fixed && session.settings.random_length == 6,
          "legacy fixed password and verifier survive the format upgrade");
    check(save(token,"2") == 200, "blank fields retain fixed password");
    String recovery = session.wired_code();
    check(recovery.length() == 16 && recovery != fixed && read_token(login(recovery)) == token,
          "wired recovery uses a separate temporary code");
    check(save(token,"2",box(Action::Enroll,"abcde")) == 400, "five-character fixed password refused");
    check(save(token,"2",box(Action::Enroll,"Ab3x7K")) == 200, "six-character fixed password accepted");
    restart();
    check(login(recovery).status == 401, "wired recovery expires on restart");
    delay(1100);
    check(login(fixed).status == 401, "previous fixed password refused");
    delay(2100);
    token = read_token(login("Ab3x7K"));
    check(token.length() && save(token,"1") == 200 && read_settings().mode == Mode::Random,
          "switching back to random succeeds");
    restart();
    token = read_token(login(session.local_code));
    check(token.length() && save(token,"0") == 200 && read_settings().mode == Mode::Off, "opt-out persists");
    Serial.printf("PORTAL TEST %s\n", failures ? "FAILED" : "PASSED");
    vTaskDelete(nullptr);
}

void setup() {
    Serial.begin(115200);
    esp_netif_init();
    restart();
    server.on("/", HTTP_GET, [] {
        if (session.protected_mode()) send_admin_login(server,session);
        else session.send_form(server,"Open settings",nullptr);
    });
    server.on("/login",HTTP_POST,[] {
        uint8_t peer[32];
        if (session.protected_mode() && session.login(server,peer)) {
            login_slot = session.open_touch_slot();
            last_use = millis();
            session.send_form(server,session.form_token,peer);
        }
    });
    server.on("/save",HTTP_POST,[] {
        if (session.allow_save(server) && session.save_choice(server)) {
            ++saves;
            server.send(200,"text/plain","saved");
        }
    });
    server.on("/touch",HTTP_POST,[] {
        session.serve_activity(server,Action::Touch,last_use,idle_ms);
    });
    server.on("/status",HTTP_POST,[] {
        session.serve_activity(server,Action::Status,last_use,idle_ms);
    });
    server.begin();
    xTaskCreate(browser,"browser",12288,nullptr,1,nullptr);
}
void loop() { server.handleClient(); delay(1); }
