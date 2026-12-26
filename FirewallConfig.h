// Copyright (C) 2026, Firewall Mode Extension
// Based on microReticulum_Firmware by Mark Qvist
//
// FirewallConfig.h — Captive-portal web configuration for Firewall Mode,
// the only intended mode of operation in this fork.
// When triggered (first boot with no config, or button hold >5s),
// the device starts a WiFi AP with a web form for all settings:
//   WiFi STA credentials, TCP backbone params, LoRa radio params,
//   and optional AP-mode TCP server.
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.

#ifndef FIREWALL_CONFIG_H
#define FIREWALL_CONFIG_H

#ifdef FIREWALL_MODE

#include <WiFi.h>
#include <WebServer.h>
#include <DNSServer.h>
#include <esp_random.h>
#include <esp_wifi.h>
#include "NvsStorage.h"   // Preferences, on ESP-IDF's NVS
#include "MdnsService.h"
#include "CoordinateInput.h"
#include "FrequencyInput.h"
#include "PortalPolicy.h"
#include "PortalReview.h"
#include "PortalAccess.h"
#if HAS_DISPLAY
#include "PortalScreen.h"
#endif
#include "LxmfLite.h"

// ─── Node hash (cached in RTC by normal boot, read here without starting RNS) ─
#define NODE_HASH_RTC_MAGIC  0x504B4841UL
extern uint32_t rtc_node_hash_magic;
extern char     rtc_node_hash_hex[33];
extern char     rtc_probe_hash_hex[21];
extern char     rtc_telemetry_hash_hex[33];

#define RESET_REPORT_MAGIC    0x42525054UL
#define RESET_REPORT_VERSION  1

enum ResetCause : uint8_t {
    RESET_CAUSE_NONE = 0,
    RESET_CAUSE_HEAP_WATCHDOG = 1,
    RESET_CAUSE_WIFI_WATCHDOG = 2,
};

enum HeapPressureStage : uint8_t {
    HEAP_STAGE_NONE = 0,
    HEAP_STAGE_SHED = 1,
    HEAP_STAGE_TRIM = 2,
};

struct ResetReport {
    uint32_t magic;
    uint8_t version;
    uint8_t cause;
    uint8_t heap_stage;
    uint8_t observed_reset_reason;
    uint32_t uptime_ms;
    uint32_t free_heap;
    uint32_t min_free_heap;
    uint32_t max_alloc_heap;
    int32_t wifi_status;
    uint16_t path_table_maxsize;
    uint16_t path_table_maxpersist;
    uint32_t bridged_lora_to_tcp;
    uint32_t bridged_tcp_to_lora;
};

extern ResetReport reset_report;
bool reset_report_available();
void node_settings_operator_saved();   // FirmwareUpdate.h
const char* reset_cause_label(uint8_t cause);
const char* heap_stage_label(uint8_t stage);
const char* reset_reason_label(uint8_t reason);

// ─── Config Portal State ─────────────────────────────────────────────────────
static bool config_portal_active = false;
static uint32_t config_portal_used_ms = 0;   // last request, or a station on the AP
static WebServer* config_server = nullptr;
static DNSServer* config_dns    = nullptr;

static const char CONFIG_AP_SSID[] = "RGNode-Setup";
// What this setup's access point asks for (PortalAccess.h).
static portal_access::Access config_portal_access;
static const uint16_t DNS_PORT = 53;
static const uint16_t HTTP_PORT = 80;

// Forward declarations
void config_portal_start();
void config_portal_stop();
void config_portal_loop();
bool config_portal_is_active();
bool config_portal_idle(bool needs_config);
bool firewall_needs_config();

// ─── Common bandwidth values (Hz) ───────────────────────────────────────────
// These match Reticulum standard channel plans
// Stored in flash (PROGMEM) to save ~200 bytes of RAM
static const uint32_t BW_OPTIONS_HZ[] PROGMEM = {
    7800, 10400, 15600, 20800, 31250, 41700, 62500, 125000, 250000, 500000,
};
static const char BW_LABEL_0[]  PROGMEM = "7.8 kHz";
static const char BW_LABEL_1[]  PROGMEM = "10.4 kHz";
static const char BW_LABEL_2[]  PROGMEM = "15.6 kHz";
static const char BW_LABEL_3[]  PROGMEM = "20.8 kHz";
static const char BW_LABEL_4[]  PROGMEM = "31.25 kHz";
static const char BW_LABEL_5[]  PROGMEM = "41.7 kHz";
static const char BW_LABEL_6[]  PROGMEM = "62.5 kHz";
static const char BW_LABEL_7[]  PROGMEM = "125 kHz";
static const char BW_LABEL_8[]  PROGMEM = "250 kHz";
static const char BW_LABEL_9[]  PROGMEM = "500 kHz";
static const char* const BW_OPTIONS_LABELS[] PROGMEM = {
    BW_LABEL_0, BW_LABEL_1, BW_LABEL_2, BW_LABEL_3, BW_LABEL_4,
    BW_LABEL_5, BW_LABEL_6, BW_LABEL_7, BW_LABEL_8, BW_LABEL_9,
};
static const int BW_OPTIONS_COUNT = sizeof(BW_OPTIONS_HZ) / sizeof(BW_OPTIONS_HZ[0]);

static uint8_t config_default_display_rotation() {
    #if BOARD_MODEL == BOARD_LORA32_V2_1 || BOARD_MODEL == BOARD_TBEAM || BOARD_MODEL == BOARD_RAK4631
    return 0;
    #elif BOARD_MODEL == BOARD_HELTEC32_V2 || BOARD_MODEL == BOARD_HELTEC32_V3 || BOARD_MODEL == BOARD_HELTEC32_V4 || BOARD_MODEL == BOARD_HELTEC_T114 || BOARD_MODEL == BOARD_TBEAM_S_V1
    return 1;
    #else
    return 3;
    #endif
}

// ─── HTML Page Generation ────────────────────────────────────────────────────

// Bytes as hex digits for a field of the page; nothing for bytes that are
// all zero, which is how an address or a key that is not set is kept.
static String firewall_hex_or_empty(const uint8_t* bytes, size_t length) {
    bool set = false;
    for (size_t i = 0; i < length; i++) { if (bytes[i] != 0) set = true; }
    String hex;
    if (!set) return hex;
    hex.reserve(2 * length);
    for (size_t i = 0; i < length; i++) {
        char pair[3];
        snprintf(pair, sizeof(pair), "%02x", bytes[i]);
        hex += pair;
    }
    return hex;
}

// Exactly `length` bytes as hex digits, in either case, with spaces or
// colons between them if any. False, and `out` all zeros, for anything else.
static bool firewall_read_hex(const char* text, uint8_t* out, size_t length) {
    memset(out, 0, length);
    if (text == nullptr) return false;
    size_t digits = 0;
    for (const char* c = text; *c != '\0'; c++) {
        uint8_t value;
        if (*c >= '0' && *c <= '9')      value = (uint8_t)(*c - '0');
        else if (*c >= 'a' && *c <= 'f') value = (uint8_t)(*c - 'a' + 10);
        else if (*c >= 'A' && *c <= 'F') value = (uint8_t)(*c - 'A' + 10);
        else if (*c == ' ' || *c == ':') continue;
        else { memset(out, 0, length); return false; }
        if (digits >= 2 * length) { memset(out, 0, length); return false; }
        if (digits % 2 == 0) out[digits / 2] = (uint8_t)(value << 4);
        else                 out[digits / 2] |= value;
        digits++;
    }
    if (digits != 2 * length) { memset(out, 0, length); return false; }
    return true;
}

// Who may join the setup WiFi, as stored (PortalAccess.h): open, and no
// passphrase, on a node where it was never set.
static portal_access::Stored config_setup_access_stored() {
    portal_access::Stored stored;
    Preferences store;
    if (store.begin(portal_access::STORE, true)) {
        stored = portal_access::load(store);
        store.end();
    }
    return stored;
}

static void config_send_html() {
    config_portal_used_ms = millis();
    // Read current values from EEPROM/globals for pre-population
    char cur_ssid[33] = "";
    char cur_psk[33]  = "";

    for (int i = 0; i < 32; i++) {
        cur_ssid[i] = EEPROM.read(config_addr(ADDR_CONF_SSID + i));
        if (cur_ssid[i] == (char)0xFF) cur_ssid[i] = '\0';
    }
    cur_ssid[32] = '\0';

    for (int i = 0; i < 32; i++) {
        cur_psk[i] = EEPROM.read(config_addr(ADDR_CONF_PSK + i));
        if (cur_psk[i] == (char)0xFF) cur_psk[i] = '\0';
    }
    cur_psk[32] = '\0';

    // Current LoRa values (from globals, which were loaded from EEPROM)
    uint32_t cur_freq = lora_freq;
    uint32_t cur_bw   = lora_bw;
    int cur_sf        = lora_sf;
    int cur_cr        = lora_cr;
    int cur_txp       = lora_txp;
    if (cur_txp == 0xFF) cur_txp = PA_MAX_OUTPUT;  // Default to board max

    // Default frequency if not set
    if (cur_freq == 0) cur_freq = 914875000;  // 914.875 MHz default
    if (cur_bw == 0)   cur_bw   = 125000;     // 125 kHz default
    if (cur_sf == 0)   cur_sf   = 10;         // SF10 default
    if (cur_cr < 5 || cur_cr > 8) cur_cr = 5; // CR 4/5 default

    // Build the HTML page
    String html = F(
        "<!DOCTYPE html><html><head>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>RGNode Setup</title>"
        "<style>"
        "body{font-family:sans-serif;background:#1a1a2e;color:#e0e0e0;margin:0;padding:16px;}"
        "h1{color:#e94560;font-size:1.4em;margin:0 0 8px;}"
        "h2{color:#0f3460;background:#e0e0e0;padding:6px 10px;margin:18px -10px 10px;font-size:1em;border-radius:4px;}"
        "form{max-width:480px;margin:0 auto;}"
        "label{display:block;margin:8px 0 2px;font-size:0.9em;color:#aaa;}"
        "input,select{width:100%;padding:8px;margin:2px 0 6px;box-sizing:border-box;"
        "background:#16213e;border:1px solid #0f3460;color:#e0e0e0;border-radius:4px;font-size:0.95em;}"
        "input:focus,select:focus{border-color:#e94560;outline:none;}"
        ".row{display:flex;gap:10px;}.row>div{flex:1;}"
        ".note{font-size:0.8em;color:#666;margin:2px 0 8px;}"
        "button{width:100%;padding:12px;margin:20px 0;background:#e94560;color:#fff;"
        "border:none;border-radius:4px;font-size:1.1em;cursor:pointer;}"
        "button:hover{background:#c73e54;}"
        ".ok{background:#16213e;padding:20px;border-radius:8px;text-align:center;}"
        ".ok h1{color:#0f0;}"
        ".node-hash{background:#0f1a30;border:1px solid #0f3460;border-radius:6px;"
        "padding:10px 14px;margin:0 0 16px;}"
        ".node-hash .nh-label{display:block;font-size:0.75em;color:#888;margin-bottom:4px;}"
        ".node-hash code{font-family:monospace;font-size:0.95em;color:#7ecfff;"
        "word-break:break-all;letter-spacing:0.05em;}"
        ".reset-report{background:#241d12;border:1px solid #6b4f1d;border-radius:6px;"
        "padding:12px 14px;margin:0 0 16px;}"
        ".reset-report .rr-title{display:block;font-size:0.8em;color:#f4c87a;margin-bottom:8px;}"
        ".reset-report .rr-grid{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:6px 12px;}"
        ".reset-report .rr-key{font-size:0.78em;color:#b8a98b;}"
        ".reset-report .rr-val{font-family:monospace;font-size:0.9em;color:#f8e7c2;word-break:break-word;}"
        ".reset-report .rr-note{font-size:0.78em;color:#b8a98b;margin-top:10px;}"
        "</style></head><body>"
        "<h1>&#x1f4e1; RGNode</h1>"
    );

    // ── Node public hash ──
    html += F("<div class='node-hash'><span class='nh-label'>&#x1f511; Node Hash (Reticulum destination)</span><code>");
    if (rtc_node_hash_magic == NODE_HASH_RTC_MAGIC && rtc_node_hash_hex[0] != '\0') {
        html += String(rtc_node_hash_hex);
    } else {
        html += F("<span style='color:#888;font-style:italic;'>Not yet assigned &mdash; will be set on first normal boot</span>");
    }
    html += F("</code></div>");

    if (reset_report_available()) {
        html += F("<div class='reset-report'><span class='rr-title'>&#x26a0; Last automatic reset report</span><div class='rr-grid'>");

        html += F("<div><div class='rr-key'>Trigger</div><div class='rr-val'>");
        html += String(reset_cause_label(reset_report.cause));
        html += F("</div></div>");

        html += F("<div><div class='rr-key'>Observed reset</div><div class='rr-val'>");
        html += String(reset_reason_label(reset_report.observed_reset_reason));
        if (reset_report.observed_reset_reason != 0) {
            html += F(" (");
            html += String((unsigned)reset_report.observed_reset_reason);
            html += F(")");
        }
        html += F("</div></div>");

        html += F("<div><div class='rr-key'>Heap stage</div><div class='rr-val'>");
        html += String(heap_stage_label(reset_report.heap_stage));
        html += F("</div></div>");

        html += F("<div><div class='rr-key'>Uptime at reset</div><div class='rr-val'>");
        html += String(reset_report.uptime_ms / 1000UL);
        html += F(" s</div></div>");

        html += F("<div><div class='rr-key'>Free heap</div><div class='rr-val'>");
        html += String(reset_report.free_heap);
        html += F(" B</div></div>");

        html += F("<div><div class='rr-key'>Min free heap</div><div class='rr-val'>");
        html += String(reset_report.min_free_heap);
        html += F(" B</div></div>");

        html += F("<div><div class='rr-key'>Max alloc heap</div><div class='rr-val'>");
        html += String(reset_report.max_alloc_heap);
        html += F(" B</div></div>");

        html += F("<div><div class='rr-key'>WiFi status</div><div class='rr-val'>");
        html += String(reset_report.wifi_status);
        html += F("</div></div>");

        html += F("<div><div class='rr-key'>Path caps</div><div class='rr-val'>");
        html += String(reset_report.path_table_maxsize);
        html += F("/");
        html += String(reset_report.path_table_maxpersist);
        html += F("</div></div>");

        html += F("<div><div class='rr-key'>Bridge counters</div><div class='rr-val'>L-&gt;T ");
        html += String(reset_report.bridged_lora_to_tcp);
        html += F(" / T-&gt;L ");
        html += String(reset_report.bridged_tcp_to_lora);
        html += F("</div></div>");

        html += F("</div><div class='rr-note'>Captured before an automatic reboot. Clears on power cycle.</div></div>");
    }

    html += F("<form id='setup' method='POST' action='/save'>");

    // ── Node Name Section ──
    html += F(
        "<h2>&#x1f3f7; Node Name</h2>"
        "<p class='note'>A human-readable name for this node, shown in advertisements and on maps "
        "such as <a href='https://rmap.world' target='_blank' style='color:#7ecfff'>rmap.world</a>. "
        "Leave blank to auto-generate a name from the node hash.</p>"
        "<label>Name</label>"
        "<input name='node_name' maxlength='32' placeholder='e.g. My RNode' value='"
    );
    portal::append_escaped(html, firewall_state.node_name);
    html += F("'>");

    html += F("<h2>&#x1f4f6; IP Network</h2>");

#ifdef RGNODE_ETH_USB
    // Ethernet through a USB adapter (EthernetUsb.h): first in the IP Network
    // section, as it carries what WiFi carries, from the same settings. Off by
    // default.
    html += F(
        "<label>Ethernet (USB adapter, experimental)</label>"
        "<select name='eth_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.eth_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.eth_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");
    html += F("<p class='note'>A CDC-ECM adapter with a charging port, which powers the board too. "
              "USB serial is off while it's in use. Takes effect after a restart.</p>");
#endif

    html += F(
        "<label>WiFi</label>"
        "<select name='wifi_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.wifi_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.wifi_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");

    html += F(
        "<label>SSID</label>"
        "<input name='ssid' maxlength='32' placeholder='Your WiFi network' value='"
    );
    portal::append_escaped(html, cur_ssid);
    html += F(
        "'>"
        "<label>Password</label>"
    );
    // A saved password is never sent back to the browser (the access point
    // may be open): leave the field empty to keep it (PortalPolicy.h).
    if (cur_psk[0] != '\0') {
        html += F("<input name='psk' type='password' maxlength='32' placeholder='Saved; leave empty to keep it' value=''>"
                  "<label><input type='checkbox' name='psk_clear' value='1'> Remove the saved password (open network)</label>");
    } else {
        html += F("<input name='psk' type='password' maxlength='32' placeholder='WiFi password' value=''>");
    }

    // ── TCP Backbone Section ──
    html += F(
        "<h2>&#x1f310; TCP Backbones</h2>"
        "<p class='note'>Configure up to four independent TCP backbone uplinks. "
        "Each enabled slot becomes its own backbone interface. Leave host blank to disable a slot.</p>"
    );
    for (size_t slot = 0; slot < FIREWALL_BACKBONE_SLOTS; slot++) {
        html += F("<div class='card'>");
        html += F("<label>");
        html += String("Backbone ") + String((int)slot + 1);
        html += F("</label>");

        html += F("<select name='");
        html += String("bb") + String((int)slot) + F("_en'>");
        html += F("<option value='0'");
        if (!firewall_state.backbones[slot].enabled) html += F(" selected");
        html += F(">Disabled</option>");
        html += F("<option value='1'");
        if (firewall_state.backbones[slot].enabled) html += F(" selected");
        html += F(">Enabled</option></select>");

        html += F("<label>Host</label><input name='");
        html += String("bb") + String((int)slot) + F("_host' maxlength='63' placeholder='e.g. rns.example.net' value='");
        portal::append_escaped(html, firewall_state.backbones[slot].host);
        html += F("'>");

        html += F("<label>Port</label><input name='");
        html += String("bb") + String((int)slot) + F("_port' type='number' min='1' max='65535' value='");
        html += String(firewall_state.backbones[slot].port);
        html += F("'>");
        html += F("</div>");
    }

    // ── Local TCP Server Section ──
    html += F(
        "<h2>&#x1f4e1; Local TCP Server (optional)</h2>"
        "<p class='note'>Run a TCP server on the same WiFi network so local devices can connect. "
        "Uses Gateway mode (forwards announces to and from local TCP clients). "
        "Connect endpoint clients only; disable Reticulum transport mode on Meshchat or other LAN clients.</p>"
        "<label>Local TCP Server</label>"
        "<select name='ap_tcp_en'>"
    );
    html += F("<option value='0'");
    if (!firewall_state.ap_tcp_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("<option value='1'");
    if (firewall_state.ap_tcp_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("</select>");

    html += F("<label>TCP Port</label>");
    html += F("<input name='ap_tcp_port' type='number' min='1' max='65535' value='");
    html += String(firewall_state.ap_tcp_port);
    html += F("'>");

    html += F(
        "<label>Local Network Name (mDNS)</label>"
        "<p class='note'>Publishes the device on the local network so you can reach it as "
        "<code>&lt;name&gt;.local</code> from any computer in your LAN without knowing its IP. "
        "This applies to the node itself and local TCP access, even if the TCP server is disabled.</p>"
        "<select name='mdns_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.mdns_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.mdns_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");

    html += F(
        "<label>mDNS Hostname</label>"
        "<p class='note'>Leave blank for the default <code>rgnode&lt;XXXX&gt;.local</code> "
        "(last 4 hex chars of the device MAC). "
        "Allowed: lowercase letters, digits and hyphens; first/last char must be alphanumeric.</p>"
        "<input name='mdns_name' maxlength='32' placeholder='rgnode' value='"
    );
    portal::append_escaped(html, firewall_state.mdns_hostname);
    html += F("'>");

#ifdef RGNODE_BLE
    // ── Bluetooth Section ── (with the other interfaces; on by default)
    html += F(
        "<h2>&#x1f4f1; Bluetooth</h2>"
        "<p class='note'>Lets phones running Columba, and Prns nodes, connect over Bluetooth and "
        "join the local network alongside LoRa and WiFi clients, up to four at a time. "
        "On by default. Takes effect after a restart; uses about 70 KB of memory while on.</p>"
    );
    if (!firewall_ble_has_psram()) {
        html += F("<p class='note' style='color:#f0a040'>This board's PSRAM did not start, and Bluetooth "
                  "keeps its memory there, so it stays off whatever this is set to. Heltec V4 boards "
                  "with 8 MB octal PSRAM need a build of their own for it.</p>");
    }
    html += F(
        "<label>Bluetooth Peers</label>"
        "<select name='ble_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.ble_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.ble_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");
#endif

    // ── Diagnostics / rnprobe Section ──
    html += F(
        "<h2>&#x1f50d; Diagnostics (rnprobe)</h2>"
        "<p class='note'>When enabled, this node responds to <code>rnprobe</code> utility pings "
        "from other Reticulum nodes.  rnprobe measures round-trip time and packet loss over "
        "the network path.  The probe destination is identity-backed and requires no link setup.</p>"
        "<label>rnprobe Responder</label>"
        "<select name='probe_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.probe_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.probe_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");

    html += F("<div class='node-hash' style='margin-top:8px;'><span class='nh-label'>&#x1f4e8; Probe Destination</span><code>");
    if (rtc_node_hash_magic == NODE_HASH_RTC_MAGIC && rtc_probe_hash_hex[0] != '\0') {
        html += String(rtc_probe_hash_hex);
    } else {
        html += F("<span style='color:#888;font-style:italic;'>Available after first normal boot</span>");
    }
    html += F("</code></div>");
    html += F("<p class='note'>Run: <code>rnprobe rnstransport.probe &lt;hash&gt;</code> "
              "from any reachable Reticulum node.  The hash is also printed in the serial log "
              "as <code>PROBE-DST</code> at boot.</p>");

    // ── Telemetry Section ──
    html += F(
        "<h2>&#x1f4c8; Telemetry (LXMF)</h2>"
        "<p class='note'>When enabled, this node has an LXMF address of its own and answers telemetry "
        "requests sent to it: battery, uptime, airtime, traffic.  It answers only the LXMF addresses "
        "listed here, once a minute at most each, and announces its address every few hours.  "
        "<code>tools/rgnode_telemetry.py</code> in the RGNode repository asks nodes and gives the answers "
        "out for Prometheus; <code>rgnode_telemetry.py address</code> prints the address to list here.</p>"
        "<label>Telemetry</label>"
        "<select name='tlm_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.telemetry_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.telemetry_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");

    for (size_t r = 0; r < FIREWALL_TELEMETRY_REQUESTERS; r++) {
        html += F("<label>Requester ");
        html += String((unsigned)(r + 1));
        html += F(" (LXMF address)</label><input id='tlm_req");
        html += String((unsigned)r);
        html += F("' name='tlm_req");
        html += String((unsigned)r);
        html += F("' maxlength='48' autocapitalize='off' autocorrect='off' spellcheck='false' "
                  "placeholder='32 hex digits, or empty' value='");
        bool set = false;
        for (size_t i = 0; i < FIREWALL_TELEMETRY_ADDRESS_LEN; i++) {
            if (firewall_state.telemetry_requesters[r][i] != 0) set = true;
        }
        if (set) {
            char hex[2 * FIREWALL_TELEMETRY_ADDRESS_LEN + 1];
            for (size_t i = 0; i < FIREWALL_TELEMETRY_ADDRESS_LEN; i++) {
                snprintf(hex + 2 * i, 3, "%02x", firewall_state.telemetry_requesters[r][i]);
            }
            html += String(hex);
        }
        html += F("'>");
    }

    html += F("<label>Announce the telemetry address every</label><select name='tlm_hours'>");
    {
        static const uint8_t choices[] = { 1, 2, 6, 12, 24 };
        uint8_t current = firewall_state.telemetry_announce_hours ? firewall_state.telemetry_announce_hours : 2;
        bool listed = false;
        for (size_t c = 0; c < sizeof(choices); c++) {
            html += F("<option value='");
            html += String((unsigned)choices[c]);
            html += F("'");
            if (choices[c] == current) { html += F(" selected"); listed = true; }
            html += F(">");
            html += String((unsigned)choices[c]);
            html += (choices[c] == 1) ? F(" hour</option>") : F(" hours</option>");
        }
        // An interval the list does not offer, and that a save would keep
        // (1 to 24 hours), has an option of its own.
        if (!listed && current <= 24) {
            html += F("<option value='");
            html += String((unsigned)current);
            html += F("' selected>");
            html += String((unsigned)current);
            html += F(" hours</option>");
        }
    }
    html += F("</select>");

    html += F("<label>Radio neighbours</label><select name='tlm_nbr'>");
    html += F("<option value='1'");
    if (firewall_state.telemetry_neighbours) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.telemetry_neighbours) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>"
              "<p class='note'>With telemetry on, keep two tables, of the nodes heard directly over LoRa and "
              "Bluetooth, with their signal, and of those heard through a relay, and send them to a requester "
              "that asks.  They are kept in memory only and start empty.</p>");

    html += F("<div class='node-hash' style='margin-top:8px;'><span class='nh-label'>&#x1f4c8; Telemetry Address (LXMF)</span><code>");
    {
        // Thirty-two hex digits, or it is not an address a normal boot left here.
        bool valid = (rtc_node_hash_magic == NODE_HASH_RTC_MAGIC);
        for (size_t i = 0; valid && i < 32; i++) {
            char c = rtc_telemetry_hash_hex[i];
            valid = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        }
        if (valid && rtc_telemetry_hash_hex[32] == '\0') {
            html += String(rtc_telemetry_hash_hex);
        } else {
            html += F("<span style='color:#888;font-style:italic;'>Available after first normal boot</span>");
        }
    }
    html += F("</code></div>");
    html += F("<p class='note'>Give this address to the collector.  It is also printed in the serial log "
              "at boot when telemetry is enabled.</p>");
#if defined(HAS_POWER_GUARD)
    // ── Battery guard Section (PowerGuardEsp32.h) ──
    {
        const power_guard::Settings& pg = power_guard_current_settings();
        char num[16];
        html += F(
            "<h2>&#x1f50b; Battery Guard</h2>"
            "<p class='note'>For nodes on a solar panel. When the battery runs low the node sleeps "
            "instead of browning out and restarting all night, and wakes on a timer to look again: "
            "it runs once the battery is back above the second voltage. After two brownout "
            "restarts in a row it also sleeps, 5 minutes at first, up to an hour. "
            "The PRG button wakes it at any time. On by default; without a battery only the brownout pause applies.</p>"
            "<label>Battery Guard</label>"
            "<select name='pg_en'>"
        );
        html += F("<option value='1'");
        if (pg.enabled) html += F(" selected");
        html += F(">Enabled</option><option value='0'");
        if (!pg.enabled) html += F(" selected");
        html += F(">Disabled</option></select>");
        html += F("<label>Sleep below (V)</label><input name='pg_off' type='number' step='0.01' min='3.00' max='3.70' value='");
        snprintf(num, sizeof(num), "%.2f", pg.off_mv / 1000.0); html += num;
        html += F("'><label>Wake above (V)</label><input name='pg_on' type='number' step='0.01' min='3.10' max='4.10' value='");
        snprintf(num, sizeof(num), "%.2f", pg.on_mv / 1000.0); html += num;
        html += F("'><label>Look every (minutes, while asleep)</label><input name='pg_check' type='number' min='5' max='240' value='");
        html += String((int)pg.check_min);
        html += F("'>");
        uint16_t now_mv = power_guard_read_now();
        const power_guard::Retained& st = power_guard_state();
        html += F("<p class='note'>Battery now: ");
        if (power_guard::measurable(now_mv)) { snprintf(num, sizeof(num), "%.2f V", now_mv / 1000.0); html += num; }
        else html += F("no battery found");
        if (st.rests) {
            html += F(". Last sleep: ");
            html += power_guard::reason_name((power_guard::Reason)st.reason);
            snprintf(num, sizeof(num), " at %.2f V", st.rest_mv / 1000.0); html += num;
            html += F(", ");
            html += String((unsigned long)(st.slept_s / 60));
            html += F(" min. Sleeps since power-on: ");
            html += String((unsigned)st.rests);
        }
        html += F(".</p>");
    }
#endif

#if defined(RGNODE_FWUPDATE) && RGNODE_FWUPDATE
    // ── Firmware update Section ──
    html += F(
        "<h2>&#x1f4e6; Firmware updates (LXMF)</h2>"
        "<p class='note'>When enabled, this node takes new firmware sent to its LXMF address (the telemetry "
        "address above) by the updaters listed here, and only firmware signed by a release key listed here.  "
        "A new firmware runs on trial: unless the updater confirms it, the node goes back to the one before "
        "by itself.  <code>tools/rgnode_update.py address</code> in the RGNode repository prints an updater's "
        "address, <code>tools/rgnode_bundle.py pubkey</code> a release key's public key.  Without an updater "
        "and a key, nothing is taken.</p>"
        "<label>Firmware updates</label>"
        "<select name='upd_en'>"
    );
    html += F("<option value='1'");
    if (firewall_state.update_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("<option value='0'");
    if (!firewall_state.update_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("</select>");

    for (size_t u = 0; u < FIREWALL_UPDATE_UPDATERS; u++) {
        html += F("<label>Updater ");
        html += String((unsigned)(u + 1));
        html += F(" (LXMF address)</label><input id='upd_addr");
        html += String((unsigned)u);
        html += F("' name='upd_addr");
        html += String((unsigned)u);
        html += F("' maxlength='48' autocapitalize='off' autocorrect='off' spellcheck='false' "
                  "placeholder='32 hex digits, or empty' value='");
        html += firewall_hex_or_empty(firewall_state.update_updaters[u], FIREWALL_TELEMETRY_ADDRESS_LEN);
        html += F("'>");
    }
    for (size_t k = 0; k < FIREWALL_UPDATE_KEYS; k++) {
        html += F("<label>Release key ");
        html += String((unsigned)(k + 1));
        html += F(" (public key)</label><input id='upd_key");
        html += String((unsigned)k);
        html += F("' name='upd_key");
        html += String((unsigned)k);
        html += F("' maxlength='96' autocapitalize='off' autocorrect='off' spellcheck='false' "
                  "placeholder='64 hex digits, or empty' value='");
        html += firewall_hex_or_empty(firewall_state.update_keys[k], FIREWALL_UPDATE_KEY_LEN);
        html += F("'>");
    }
    html += F("<p class='note'>The second key is for a spare: a key kept elsewhere, for the day the first is "
              "lost.  Keys and updaters can only be changed here, with the board in hand.</p>");
#endif

    // ── LoRa Radio Section ──
    html += F(
        "<h2>&#x1f4fb; LoRa Radio</h2>"
    );

    // Frequency — show in MHz for human-friendliness
    char freq_str[16];
    frequency::format_mhz(cur_freq, freq_str);
    html += F("<label for='freq'>Frequency (MHz)</label>"
              "<input id='freq' name='freq' type='text' inputmode='decimal' required "
              "pattern='[ \\t\\f\\v]*[0-9]+([.,][0-9]{1,6})?[ \\t\\f\\v]*' "
              "aria-describedby='freq-help' value='");
    html += String(freq_str);
    html += F("'><p class='note' id='freq-help'>Enter 137 to 1020 MHz with a point or comma "
              "(e.g. 869.525), or whole Hz (869525000).</p>");
    html += F(R"JS(<script>
(() => {
  const field = document.getElementById('freq');
  function validateFrequency() {
    const value = field.value.trim().replace(',', '.');
    const hz = Number(value) * (value.includes('.') ? 1e6 : 1);
    const outsideRange = hz < 137000000 || hz > 1020000000;
    field.setCustomValidity(value && !field.validity.patternMismatch && outsideRange
      ? 'Enter a frequency from 137 to 1020 MHz.' : '');
  }
  field.addEventListener('input', validateFrequency);
  validateFrequency();
})();
</script>)JS");

    // Bandwidth — dropdown
    html += F("<label>Bandwidth</label><select name='bw'>");
    bool bw_listed = false;
    for (int i = 0; i < BW_OPTIONS_COUNT; i++) {
        uint32_t bw_hz = pgm_read_dword(&BW_OPTIONS_HZ[i]);
        char label_buf[16];
        strncpy_P(label_buf, (const char*)pgm_read_ptr(&BW_OPTIONS_LABELS[i]), sizeof(label_buf)-1);
        label_buf[sizeof(label_buf)-1] = '\0';
        html += F("<option value='");
        html += String(bw_hz);
        html += "'";
        if (bw_hz == cur_bw) { html += F(" selected"); bw_listed = true; }
        html += ">";
        html += label_buf;
        html += F("</option>");
    }
    // A saved bandwidth the list does not offer keeps an option of its own:
    // without one the browser sends the first, and a save changes it unasked.
    if (!bw_listed) {
        html += F("<option value='");
        html += String(cur_bw);
        html += F("' selected>");
        // In kHz as the listed ones are written: 203.125, 200, 62.5.
        String khz = String(cur_bw / 1000.0, 3);
        while (khz.endsWith("0")) khz.remove(khz.length() - 1);
        if (khz.endsWith(".")) khz.remove(khz.length() - 1);
        html += khz;
        html += F(" kHz</option>");
    }
    html += F("</select>");

    // Spreading Factor — dropdown 5-12
    html += F("<label>Spreading Factor</label><select name='sf'>");
    for (int sf = 5; sf <= 12; sf++) {
        html += F("<option value='");
        html += String(sf);
        html += "'";
        if (sf == cur_sf) html += F(" selected");
        html += ">SF";
        html += String(sf);
        html += F("</option>");
    }
    html += F("</select>");

    // Coding Rate — dropdown 5-8 (maps to 4/5 through 4/8)
    html += F("<label>Coding Rate</label><select name='cr'>");
    for (int cr = 5; cr <= 8; cr++) {
        html += F("<option value='");
        html += String(cr);
        html += "'";
        if (cr == cur_cr) html += F(" selected");
        html += ">4/";
        html += String(cr);
        html += F("</option>");
    }
    html += F("</select>");

    // TX Power
    html += F("<label>TX Power (dBm)</label>");
    html += F("<input name='txp' type='number' min='2' max='");
    #ifdef PA_MAX_OUTPUT
    html += String(PA_MAX_OUTPUT);
    #else
    html += "22";
    #endif
    html += F("' value='");
    html += String(cur_txp);
    html += F("'>");

    #ifdef PA_MAX_OUTPUT
    html += F("<p class='note'>Max output for this board: ");
    html += String(PA_MAX_OUTPUT);
    html += F(" dBm (with PA)</p>");
    #endif

    // Airtime / duty-cycle limits — pause TX when measured airtime
    // exceeds these thresholds. 0 = disabled. Range 0–25% with 0.1%
    // resolution. Common preset: EU868 = 1% on the 1hr limit.
    char st_al_str[16];
    char lt_al_str[16];
    dtostrf(firewall_state.st_airtime_limit * 100.0f, 1, 1, st_al_str);
    dtostrf(firewall_state.lt_airtime_limit * 100.0f, 1, 1, lt_al_str);
    html += F("<div class='row'>");
    html += F("<div><label>15s limit (%)</label>"
              "<input name='stal' type='number' step='0.1' min='0' max='25' value='");
    html += String(st_al_str);
    html += F("'></div>");
    html += F("<div><label>1hr limit (%)</label>"
              "<input name='ltal' type='number' step='0.1' min='0' max='25' value='");
    html += String(lt_al_str);
    html += F("'></div>");
    html += F("</div>");
    html += F("<p class='note'>Pause TX when measured LoRa airtime exceeds these limits. "
              "0 = disabled. EU868 regulations suggest 1% on the 1hr limit.</p>");

    // The airtime limit for traffic passing through (TransitCap.h).
    char tr_al_str[16];
    dtostrf(firewall_state.transit_airtime_limit * 100.0f, 1, 1, tr_al_str);
    html += F("<label>Traffic passing through, 1hr limit (%)</label>"
              "<input name='tral' type='number' step='0.1' min='0' max='25' value='");
    html += String(tr_al_str);
    html += F("'>");
    html += F("<p class='note'>Frames passed on between two nodes more than one hop away are not sent "
              "while the node's LoRa airtime over the last hour is at this or above. Its own frames, and those "
              "to or from its LoRa neighbours and its Bluetooth, LAN and backbone clients, still are. "
              "0 = off. The default is 10, what a node may transmit in the 869.4&ndash;869.65 MHz sub-band; "
              "those other frames may take it a little past, and a lower limit keeps room for them.</p>");

    // Which announces go on LoRa (FirewallMode.h, RETICULUM_BEHAVIOUR.md §17).
    html += F("<label>LoRa announces</label><select name='lora_ann'>");
    html += F("<option value='0'");
    if (firewall_state.lora_announces == LORA_ANNOUNCES_ALL) html += F(" selected");
    html += F(">All (full mode)</option>");
    html += F("<option value='1'");
    if (firewall_state.lora_announces == LORA_ANNOUNCES_LOCAL) html += F(" selected");
    html += F(">None from the backbones</option>");
    html += F("<option value='2'");
    if (firewall_state.lora_announces == LORA_ANNOUNCES_NONE) html += F(" selected");
    html += F(">None (access point mode)</option>");
    html += F("</select>");
    html += F("<p class='note'>For a gateway whose backbones would otherwise fill the channel with "
              "internet announces. <b>None from the backbones</b>: announces that reached the node over a "
              "backbone are not broadcast on LoRa; its own and those of other radios still are. "
              "<b>None</b>: Reticulum's access point mode, no announce at all on LoRa, the node's own "
              "included, and paths heard on LoRa expire after 6 hours instead of 24. Either way radios "
              "still find any destination by asking for a path, and the node still answers. Takes effect "
              "after the restart.</p>");

    // ── IFAC (Interface Access Code) Section ──
    html += F(
        "<h2>&#x1f512; Network Access (IFAC)</h2>"
        "<p class='note'>Set a network name and/or passphrase to restrict LoRa interface access. "
        "Only nodes with matching settings can communicate. Both fields are optional.</p>"
        "<label>IFAC</label>"
        "<select name='ifac_en'>"
    );
    html += F("<option value='0'");
    if (!firewall_state.ifac_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("<option value='1'");
    if (firewall_state.ifac_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("</select>");

    html += F("<label>Network Name</label>");
    html += F("<input name='ifac_name' maxlength='32' placeholder='e.g. MyNetwork' value='");
    portal::append_escaped(html, firewall_state.ifac_netname);
    html += F("'>");

    html += F("<label>Passphrase</label>");
    // Like the WiFi password: never sent back, empty keeps it.
    if (firewall_state.ifac_passphrase[0] != '\0') {
        html += F("<input name='ifac_pass' type='password' maxlength='32' placeholder='Saved; leave empty to keep it' value=''>"
                  "<label><input type='checkbox' name='ifac_pass_clear' value='1'> Remove the saved passphrase</label>");
    } else {
        html += F("<input name='ifac_pass' type='password' maxlength='32' placeholder='Shared secret' value=''>");
    }

    // ── Device Advertisement Section ──
    html += F(
        "<h2>&#x1f4cd; Device Advertisement</h2>"
        "<p class='note'>Advertise this node and its parameters on the Reticulum network. "
        "Maps such as <a href='https://rmap.world' target='_blank' style='color:#7ecfff'>rmap.world</a> "
        "use these announcements to automatically place a pin for the node. "
        "Disabled by default; enable only if you want this node to be publicly listed.</p>"
        "<label>Advertise Device</label>"
        "<select name='advert_en'>"
    );
    html += F("<option value='0'");
    if (!firewall_state.advert_enabled) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("<option value='1'");
    if (firewall_state.advert_enabled) html += F(" selected");
    html += F(">Enabled</option>");
    html += F("</select>");

    // Latitude / Longitude — pre-populate with current values, but keep
    // the inputs blank when the user has not yet set coordinates so the
    // browser placeholder hint is visible.
    char lat_str[32];
    char lon_str[32];
    lat_str[0] = '\0';
    lon_str[0] = '\0';
    if (firewall_state.advert_enabled ||
        firewall_state.advert_lat != 0.0 ||
        firewall_state.advert_lon != 0.0) {
        dtostrf(firewall_state.advert_lat, 1, 6, lat_str);
        dtostrf(firewall_state.advert_lon, 1, 6, lon_str);
    }

    // No inputmode on these two: iOS's decimal and numeric keypads have no
    // minus key, so western and southern coordinates could not be typed at
    // all (issue #38). The full keyboard has '-'.
    html += F("<div class='row'>");
    html += F("<div><label>Latitude (&deg;)</label>");
    html += F("<input id='advert_lat' name='advert_lat' type='text' "
              "placeholder='e.g. 37.774929' value='");
    html += String(lat_str);
    html += F("'></div>");
    html += F("<div><label>Longitude (&deg;)</label>");
    html += F("<input id='advert_lon' name='advert_lon' type='text' "
              "placeholder='e.g. -122.419416' value='");
    html += String(lon_str);
    html += F("'></div>");
    html += F("</div>");
    html += F("<p class='note'>Decimal degrees, signed. North/East positive, South/West negative. "
              "Leave both blank to omit coordinates.</p>");

    html += F("<label>Randomize Offset</label>"
              "<select name='advert_jitter'>");
    html += F("<option value='0'");
    if (!firewall_state.advert_jitter) html += F(" selected");
    html += F(">Disabled</option>");
    html += F("<option value='1'");
    if (firewall_state.advert_jitter) html += F(" selected");
    html += F(">Enabled (~0.5 km / 0.5 mi)</option>");
    html += F("</select>");
    html += F("<p class='note'>When enabled, the advertised coordinates are shifted by a "
              "random offset of approximately half a kilometre (about half a mile) for "
              "privacy. The exact stored coordinates are not changed.</p>");

    html += F("<label>Publish Network Access (IFAC)</label>"
              "<select name='advert_ifac'>");
    html += F("<option value='0'");
    if (!firewall_state.advert_publish_ifac) html += F(" selected");
    html += F(">No</option>");
    html += F("<option value='1'");
    if (firewall_state.advert_publish_ifac) html += F(" selected");
    html += F(">Yes: include network name and passphrase</option>");
    html += F("</select>");
    html += F("<p class='note'>Adds the IFAC network name and passphrase to the advertisement, "
              "so anyone who receives it can join the LoRa network. Leave this off unless "
              "the network is meant to be open.</p>");

    // ── Setup access Section ──
    {
        const portal_access::Stored stored = config_setup_access_stored();
        const portal_access::Mode mode = portal_access::mode_from_byte(stored.mode);
        // Of the passphrase the page says one thing: whether there is one.
        const bool has_passphrase = portal_access::valid_passphrase(stored.passphrase);
        html += F(
            "<h2>&#x1f511; Setup Access</h2>"
            "<p class='note'>Who can join this setup WiFi, and so change these settings. With a passphrase "
            "the network is protected (WPA2), which also keeps what is typed here private on the air.</p>"
            "<label>Setup WiFi (RGNode-Setup)</label>"
            "<select name='setup_mode'>"
        );
        html += F("<option value='0'");
        if (mode == portal_access::Mode::Open) html += F(" selected");
        html += F(">Open: anyone nearby can join</option>");
        html += F("<option value='1'");
        if (mode == portal_access::Mode::Random) html += F(" selected");
        html += F(">A new passphrase each time, shown on the display</option>");
        html += F("<option value='2'");
        if (mode == portal_access::Mode::Fixed) html += F(" selected");
        html += F(">A passphrase of my own</option>");
        html += F("</select>");
        html += F("<div id='setup-passphrase'>"
                  "<label for='setup-pass'>Passphrase of my own (8 to 32 characters)</label>");
        // Like the WiFi password: never sent back, empty keeps it.
        html += F("<input name='setup_pass' id='setup-pass' type='password' minlength='8' maxlength='32' ");
        html += has_passphrase ? F("data-saved='1' placeholder='Saved; leave empty to keep it")
                               : F("placeholder='Only for a passphrase of my own");
        html += F("' value=''>");
        html += F("</div>");
        html += F("<p class='note'>Takes effect the next time setup starts. A new passphrase each time is "
                  "shown with a QR code that joins the network, and written to the USB serial console "
                  "(115200 baud) for a node whose display cannot be read. Typing <b>?</b> there during "
                  "setup shows the passphrase in use, also one of your own that was forgotten: connect "
                  "the console first, then start setup.</p>");
    }

    // ── Options Section ──
    html += F(
        "<h2>&#x2699; Options</h2>"
        "<label>Display Blanking</label>"
        "<select name='disp_blank'>"
    );

    // Read current blanking timeout from EEPROM (stored as minutes, 0 = never)
    uint8_t cur_blank = 5;
    if (EEPROM.read(eeprom_addr(ADDR_CONF_BSET)) == CONF_OK_BYTE) {
        cur_blank = EEPROM.read(eeprom_addr(ADDR_CONF_DBLK));
    }

    uint8_t cur_rotation = EEPROM.read(eeprom_addr(ADDR_CONF_DROT));
    if (cur_rotation > 3) {
        cur_rotation = config_default_display_rotation();
    }

    static const uint8_t blank_vals[]   = { 0, 1, 5, 10, 30, 60 };
    static const char* blank_labels[]   = { "Never", "1 minute", "5 minutes", "10 minutes", "30 minutes", "60 minutes" };
    static const int blank_count = 6;

    bool blank_listed = false;
    for (int i = 0; i < blank_count; i++) {
        html += F("<option value='");
        html += String(blank_vals[i]);
        html += "'";
        if (blank_vals[i] == cur_blank) { html += F(" selected"); blank_listed = true; }
        html += ">";
        html += blank_labels[i];
        html += F("</option>");
    }
    // A saved timeout the list does not offer has an option of its own.
    if (!blank_listed) {
        html += F("<option value='");
        html += String(cur_blank);
        html += F("' selected>");
        html += String(cur_blank);
        html += F(" minutes</option>");
    }
    html += F("</select>");
    html += F("<p class='note'>Turn off display after inactivity to save power</p>");

    html += F("<label>Display Orientation</label><select name='disp_rot'>");
    html += F("<option value='0'");
    if (cur_rotation == 0) html += F(" selected");
    html += F(">Landscape</option>");
    html += F("<option value='1'");
    if (cur_rotation == 1) html += F(" selected");
    html += F(">Portrait</option>");
    html += F("<option value='2'");
    if (cur_rotation == 2) html += F(" selected");
    html += F(">Landscape Flipped</option>");
    html += F("<option value='3'");
    if (cur_rotation == 3) html += F(" selected");
    html += F(">Portrait Flipped</option>");
    html += F("</select>");
    html += F("<p class='note'>Choose the orientation that matches your OLED mounting. "
              "Landscape modes place the two status panes side by side; portrait modes stack them.</p>");

    // Send the static end of the form from flash, without growing the page String.
    config_server->setContentLength(html.length() + sizeof(portal_review) - 1);
    config_server->send(200, "text/html; charset=utf-8", html);
    config_server->sendContent_P(portal_review, sizeof(portal_review) - 1);
}

// ─── Handle POST /save ──────────────────────────────────────────────────────

static void config_handle_save() {
    config_portal_used_ms = millis();
    // Every refusal comes before the first thing that stores, so that a
    // refused save changes nothing (tests/test_portal_inputs.py checks it).
    uint32_t frequency_hz = lora_freq;
    if (config_server->hasArg("freq")) {
        const String input = config_server->arg("freq");
        if (!frequency::parse(input.c_str(), input.length(), frequency_hz)) {
            config_server->send(400, "text/plain",
                "Enter a frequency from 137 to 1020 MHz with a decimal separator and up to six decimal places, or enter whole Hz.");
            return;
        }
    }

    // ── Setup access: looked at before anything is stored ──
    // A passphrase of the owner's that WPA2 would not take is refused here,
    // with the rest of the form: saved, it would be a setup nobody can join.
    // It is stored at the end, with the rest.
    const String setup_typed = config_server->arg("setup_pass");
    const portal_access::Saved setup_access = portal_access::save_choice(
        config_server->arg("setup_mode").c_str(), setup_typed.c_str(), config_setup_access_stored().passphrase);
    if (setup_access.what == portal_access::Save::Refuse) {
        config_server->send(400, "text/html", F(
            "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
            "<title>Not saved</title></head><body style='font-family:sans-serif;background:#1a1a2e;color:#e0e0e0;padding:30px'>"
            "<h1>Not saved</h1>"
            "<p>A passphrase of your own for the setup WiFi has 8 to 32 characters: letters, digits, "
            "punctuation and spaces. Nothing was changed.</p>"
            "<p>Go back in your browser to keep what you typed, or <a style='color:#7ecfff' href='/'>start again</a>.</p>"
            "</body></html>"));
        return;
    }

    // ── WiFi STA credentials ──
    String ssid = config_server->arg("ssid");
    String psk  = config_server->arg("psk");

    // Write SSID to config EEPROM area
    for (int i = 0; i < 32; i++) {
        uint8_t c = (i < (int)ssid.length()) ? ssid[i] : 0x00;
        EEPROM.write(config_addr(ADDR_CONF_SSID + i), c);
    }
    EEPROM.write(config_addr(ADDR_CONF_SSID + 32), 0x00);

    // Write PSK, unless the field was left empty to keep the saved one
    // (the page never shows it: PortalPolicy.h).
    if (portal::secret_choice(psk.c_str(), config_server->arg("psk_clear") == "1") != portal::Secret::Keep) {
        if (config_server->arg("psk_clear") == "1") psk = "";
        for (int i = 0; i < 32; i++) {
            uint8_t c = (i < (int)psk.length()) ? psk[i] : 0x00;
            EEPROM.write(config_addr(ADDR_CONF_PSK + i), c);
        }
        EEPROM.write(config_addr(ADDR_CONF_PSK + 32), 0x00);
    }

    // Set WiFi mode to STA
    EEPROM.write(eeprom_addr(ADDR_CONF_WIFI), WR_WIFI_STA);

    // Firewall mode always uses DHCP on the STA interface. Clear the legacy
    // static IP and netmask slots so stale values from older firmware or tools
    // cannot force a persistent static address.
    for (int i = 0; i < 4; i++) {
        EEPROM.write(config_addr(ADDR_CONF_IP + i), 0x00);
        EEPROM.write(config_addr(ADDR_CONF_NM + i), 0x00);
    }

    // ── WiFi enable setting ──
    firewall_state.wifi_enabled = (config_server->arg("wifi_en").toInt() == 1);
    // Only where the form has the setting (the V4 builds), so a save
    // elsewhere leaves it as it was
    if (config_server->hasArg("eth_en")) {
        firewall_state.eth_enabled = (config_server->arg("eth_en").toInt() == 1);
    }

    // ── Display blanking (EEPROM stores minutes, 0 = disabled) ──
    int blank_minutes = config_server->arg("disp_blank").toInt();
    if (blank_minutes <= 0) {
        display_blanking_enabled = false;
        eeprom_update(eeprom_addr(ADDR_CONF_BSET), CONF_OK_BYTE);
        eeprom_update(eeprom_addr(ADDR_CONF_DBLK), 0);
    } else {
        uint8_t blank_val = (uint8_t)(blank_minutes > 255 ? 255 : blank_minutes);
        display_blanking_enabled = true;
        display_blanking_timeout = (uint32_t)blank_val * 60UL * 1000UL;
        eeprom_update(eeprom_addr(ADDR_CONF_BSET), CONF_OK_BYTE);
        eeprom_update(eeprom_addr(ADDR_CONF_DBLK), blank_val);
    }

    int display_rotation = config_server->arg("disp_rot").toInt();
    if (display_rotation < 0 || display_rotation > 3) {
        display_rotation = config_default_display_rotation();
    }
    eeprom_update(eeprom_addr(ADDR_CONF_DROT), (uint8_t)display_rotation);

    // ── TCP backbone settings ──
    for (size_t slot = 0; slot < FIREWALL_BACKBONE_SLOTS; slot++) {
        String en_arg = String("bb") + String((int)slot) + String("_en");
        String host_arg_name = String("bb") + String((int)slot) + String("_host");
        String port_arg_name = String("bb") + String((int)slot) + String("_port");

        firewall_state.backbones[slot].enabled = (config_server->arg(en_arg).toInt() == 1);

        String bb_host = config_server->arg(host_arg_name);
        bb_host.trim();
        memset(firewall_state.backbones[slot].host, 0, sizeof(firewall_state.backbones[slot].host));
        strncpy(firewall_state.backbones[slot].host, bb_host.c_str(), sizeof(firewall_state.backbones[slot].host) - 1);

        firewall_state.backbones[slot].port = (uint16_t)config_server->arg(port_arg_name).toInt();
        if (firewall_state.backbones[slot].port == 0) firewall_state.backbones[slot].port = 4242;

        if (firewall_state.backbones[slot].host[0] == '\0') {
            firewall_state.backbones[slot].enabled = false;
        }
    }

    // ── Local TCP server settings ──
    firewall_state.ap_tcp_enabled = (config_server->arg("ap_tcp_en").toInt() == 1);
    firewall_state.ap_tcp_port = (uint16_t)config_server->arg("ap_tcp_port").toInt();
    if (firewall_state.ap_tcp_port == 0) firewall_state.ap_tcp_port = 4242;

    // ── IFAC settings ──
    firewall_state.ifac_enabled = (config_server->arg("ifac_en").toInt() == 1);

    String ifac_name = config_server->arg("ifac_name");
    memset(firewall_state.ifac_netname, 0, sizeof(firewall_state.ifac_netname));
    strncpy(firewall_state.ifac_netname, ifac_name.c_str(), sizeof(firewall_state.ifac_netname) - 1);

    String ifac_pass = config_server->arg("ifac_pass");
    switch (portal::secret_choice(ifac_pass.c_str(), config_server->arg("ifac_pass_clear") == "1")) {
        case portal::Secret::Keep:
            break;
        case portal::Secret::Clear:
            memset(firewall_state.ifac_passphrase, 0, sizeof(firewall_state.ifac_passphrase));
            break;
        case portal::Secret::Replace:
            memset(firewall_state.ifac_passphrase, 0, sizeof(firewall_state.ifac_passphrase));
            strncpy(firewall_state.ifac_passphrase, ifac_pass.c_str(), sizeof(firewall_state.ifac_passphrase) - 1);
            break;
    }

    // If IFAC is enabled but both fields are empty, disable it
    if (firewall_state.ifac_enabled &&
        firewall_state.ifac_netname[0] == '\0' &&
        firewall_state.ifac_passphrase[0] == '\0') {
        firewall_state.ifac_enabled = false;
    }

    // ── Device advertisement settings ──
    firewall_state.advert_enabled = (config_server->arg("advert_en").toInt() == 1);

    // Empty lat/lon strings are treated as "not set" → 0.0. Text that does
    // not parse, or lies outside the valid range, is coerced to 0.0 rather
    // than rejecting the whole save.
    String lat_arg = config_server->arg("advert_lat");
    String lon_arg = config_server->arg("advert_lon");
    lat_arg.trim();
    lon_arg.trim();
    double lat_val = 0.0;
    double lon_val = 0.0;
    if (!parse_coordinate_text(lat_arg.c_str(), -90.0, 90.0, lat_val)) {
        lat_val = 0.0;
    }
    if (!parse_coordinate_text(lon_arg.c_str(), -180.0, 180.0, lon_val)) {
        lon_val = 0.0;
    }
    firewall_state.advert_lat = lat_val;
    firewall_state.advert_lon = lon_val;

    firewall_state.advert_jitter = (config_server->arg("advert_jitter").toInt() == 1);
    firewall_state.advert_publish_ifac = (config_server->arg("advert_ifac").toInt() == 1);
    // Only where the form has the setting (builds with Bluetooth), so a save
    // elsewhere leaves it as it was
    if (config_server->hasArg("ble_en")) {
        firewall_state.ble_enabled = (config_server->arg("ble_en").toInt() != 0);
    }

    // ── Node name ──
    String node_name_arg = config_server->arg("node_name");
    node_name_arg.trim();
    memset(firewall_state.node_name, 0, sizeof(firewall_state.node_name));
    strncpy(firewall_state.node_name, node_name_arg.c_str(), sizeof(firewall_state.node_name) - 1);

    // ── mDNS enable + hostname ──
    firewall_state.mdns_enabled = (config_server->arg("mdns_en").toInt() != 0);
    // Lowercase, strip whitespace, allow only [a-z0-9-]; reject leading/trailing
    // hyphens.  Empty input falls back to the auto-generated `rgnode<XXXX>` at
    // mDNS start time.
    {
        String mdns_arg = config_server->arg("mdns_name");
        mdns_arg.trim();
        mdns_arg.toLowerCase();
        char clean[33];
        size_t j = 0;
        for (size_t i = 0; i < (size_t)mdns_arg.length() && j < sizeof(clean) - 1; i++) {
            char c = mdns_arg.charAt(i);
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-') {
                clean[j++] = c;
            }
        }
        clean[j] = '\0';
        // Strip leading/trailing hyphens to keep RFC-952-ish compliance.
        while (j > 0 && clean[j - 1] == '-') clean[--j] = '\0';
        size_t start = 0;
        while (clean[start] == '-') start++;
        memset(firewall_state.mdns_hostname, 0, sizeof(firewall_state.mdns_hostname));
        if (clean[start] != '\0') {
            strncpy(firewall_state.mdns_hostname, clean + start,
                    sizeof(firewall_state.mdns_hostname) - 1);
        }
    }

    // ── rnprobe responder ──
    firewall_state.probe_enabled = (config_server->arg("probe_en").toInt() == 1);

    // ── Which announces go on LoRa ──
    // A page from before this field leaves it as it was; one it does not know, all.
    if (config_server->hasArg("lora_ann")) {
        const long value = config_server->arg("lora_ann").toInt();
        firewall_state.lora_announces = (value >= LORA_ANNOUNCES_ALL && value <= LORA_ANNOUNCES_NONE)
                                        ? (uint8_t)value : LORA_ANNOUNCES_ALL;
    }

    // ── Telemetry ──
    // A field that does not hold an address is saved as no address.
    firewall_state.telemetry_enabled = (config_server->arg("tlm_en").toInt() == 1);
    for (size_t r = 0; r < FIREWALL_TELEMETRY_REQUESTERS; r++) {
        String field = String("tlm_req") + String((unsigned)r);
        memset(firewall_state.telemetry_requesters[r], 0, FIREWALL_TELEMETRY_ADDRESS_LEN);
        LxmfLite::read_address(config_server->arg(field).c_str(), firewall_state.telemetry_requesters[r]);
    }
    {
        long hours = config_server->arg("tlm_hours").toInt();
        firewall_state.telemetry_announce_hours = (hours >= 1 && hours <= 24) ? (uint8_t)hours : 0;
    }
    // A page from before this field leaves it as it was.
    if (config_server->hasArg("tlm_nbr")) {
        firewall_state.telemetry_neighbours = (config_server->arg("tlm_nbr").toInt() == 1);
    }

#if defined(HAS_POWER_GUARD)
    // ── Battery guard (its own NVS namespace, saved at once) ──
    if (config_server->hasArg("pg_en")) {
        // Volts to mV; anything out of range becomes 0, which sanitize() replaces.
        auto to_mv = [](const String& volts) -> uint16_t {
            float v = volts.toFloat();
            return (v > 0.0f && v < 10.0f) ? (uint16_t)(v * 1000.0f + 0.5f) : 0;
        };
        long minutes = config_server->arg("pg_check").toInt();
        power_guard::Settings pg;
        pg.enabled = config_server->arg("pg_en").toInt() != 0;
        pg.off_mv = to_mv(config_server->arg("pg_off"));
        pg.on_mv = to_mv(config_server->arg("pg_on"));
        pg.check_min = (minutes > 0 && minutes < 1000) ? (uint16_t)minutes : 0;
        power_guard_settings_store(pg);
    }
#endif

#if defined(RGNODE_FWUPDATE) && RGNODE_FWUPDATE
    // ── Firmware updates ──
    // A field that does not hold an address, or a key, is saved as none.
    firewall_state.update_enabled = (config_server->arg("upd_en").toInt() == 1);
    for (size_t u = 0; u < FIREWALL_UPDATE_UPDATERS; u++) {
        String field = String("upd_addr") + String((unsigned)u);
        memset(firewall_state.update_updaters[u], 0, FIREWALL_TELEMETRY_ADDRESS_LEN);
        LxmfLite::read_address(config_server->arg(field).c_str(), firewall_state.update_updaters[u]);
    }
    for (size_t k = 0; k < FIREWALL_UPDATE_KEYS; k++) {
        String field = String("upd_key") + String((unsigned)k);
        firewall_read_hex(config_server->arg(field).c_str(), firewall_state.update_keys[k], FIREWALL_UPDATE_KEY_LEN);
    }
#endif

    // Save firewall config to EEPROM
    firewall_save_config();
    // What the operator saves here stands: a change of settings an updater
    // has on trial is not undone over it (NodeSettings.h).
    node_settings_operator_saved();

    // ── LoRa radio settings ──
    lora_freq = frequency_hz;

    String bw_str = config_server->arg("bw");
    uint32_t bw_val = (uint32_t)bw_str.toInt();
    if (bw_val > 0) lora_bw = bw_val;

    int sf_val = config_server->arg("sf").toInt();
    if (sf_val >= 5 && sf_val <= 12) lora_sf = sf_val;

    int cr_val = config_server->arg("cr").toInt();
    if (cr_val >= 5 && cr_val <= 8) lora_cr = cr_val;

    int txp_val = config_server->arg("txp").toInt();
    if (txp_val >= 2 && txp_val <= 30) lora_txp = txp_val;

    // Airtime / duty-cycle limits. Empty / out-of-range / 0 = disabled.
    // firewall_save_config() has already run above, so write the bytes
    // directly here alongside the other LoRa parameters.
    {
        String stal_arg = config_server->arg("stal");
        String ltal_arg = config_server->arg("ltal");
        stal_arg.trim();
        ltal_arg.trim();
        float st_pct = stal_arg.length() ? (float)stal_arg.toFloat() : 0.0f;
        float lt_pct = ltal_arg.length() ? (float)ltal_arg.toFloat() : 0.0f;
        if (st_pct < 0.0f || isnan(st_pct)) st_pct = 0.0f;
        if (lt_pct < 0.0f || isnan(lt_pct)) lt_pct = 0.0f;
        if (st_pct > 25.0f) st_pct = 25.0f;
        if (lt_pct > 25.0f) lt_pct = 25.0f;
        firewall_state.st_airtime_limit = st_pct / 100.0f;
        firewall_state.lt_airtime_limit = lt_pct / 100.0f;
        uint8_t st_byte = (uint8_t)(st_pct * 10.0f + 0.5f);
        uint8_t lt_byte = (uint8_t)(lt_pct * 10.0f + 0.5f);
        EEPROM.write(config_addr(ADDR_CONF_ST_AL), st_byte);
        EEPROM.write(config_addr(ADDR_CONF_LT_AL), lt_byte);
        // A page from before this field leaves the limit as it was.
        if (config_server->hasArg("tral")) {
            String tral_arg = config_server->arg("tral");
            tral_arg.trim();
            const uint8_t tr_byte = transit_cap::byte_from_percent(tral_arg.length() ? (float)tral_arg.toFloat() : 0.0f);
            firewall_state.transit_airtime_limit = transit_cap::limit_from_byte(tr_byte);
            EEPROM.write(config_addr(ADDR_CONF_TRANSIT_AL), tr_byte);
        }
    }

    // ── Setup access, as checked at the top ──
    // In NVS, not in the EEPROM image (PortalAccess.h). Should NVS not take
    // it, the EEPROM image is not committed either.
    if (setup_access.what != portal_access::Save::Keep) {
        Preferences store;
        const bool stored = store.begin(portal_access::STORE, false) &&
                            portal_access::save(store, setup_access, setup_typed.c_str());
        store.end();
        if (!stored) {
            config_server->send(500, "text/html", F(
                "<!DOCTYPE html><html><head><meta name='viewport' content='width=device-width,initial-scale=1'>"
                "<title>Not saved</title></head><body style='font-family:sans-serif;background:#1a1a2e;color:#e0e0e0;padding:30px'>"
                "<h1>Not saved</h1>"
                "<p>The node could not store the setup WiFi's settings. Go back in your browser and try again.</p>"
                "</body></html>"));
            return;
        }
    }

    // Save LoRa config to EEPROM (reuse existing eeprom_conf functions)
    // Write directly since hw_ready may not be set yet
    eeprom_update(eeprom_addr(ADDR_CONF_SF), lora_sf);
    eeprom_update(eeprom_addr(ADDR_CONF_CR), lora_cr);
    eeprom_update(eeprom_addr(ADDR_CONF_TXP), lora_txp);
    eeprom_update(eeprom_addr(ADDR_CONF_BW) + 0, lora_bw >> 24);
    eeprom_update(eeprom_addr(ADDR_CONF_BW) + 1, lora_bw >> 16);
    eeprom_update(eeprom_addr(ADDR_CONF_BW) + 2, lora_bw >> 8);
    eeprom_update(eeprom_addr(ADDR_CONF_BW) + 3, lora_bw);
    eeprom_update(eeprom_addr(ADDR_CONF_FREQ) + 0, lora_freq >> 24);
    eeprom_update(eeprom_addr(ADDR_CONF_FREQ) + 1, lora_freq >> 16);
    eeprom_update(eeprom_addr(ADDR_CONF_FREQ) + 2, lora_freq >> 8);
    eeprom_update(eeprom_addr(ADDR_CONF_FREQ) + 3, lora_freq);
    eeprom_update(eeprom_addr(ADDR_CONF_OK), CONF_OK_BYTE);

    EEPROM.commit();

    // ── Send confirmation page ──
    String ok = F(
        "<!DOCTYPE html><html><head>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Saved</title>"
        "<style>"
        "body{font-family:sans-serif;background:#1a1a2e;color:#e0e0e0;padding:40px;"
        "display:flex;align-items:center;justify-content:center;min-height:80vh;}"
        ".ok{background:#16213e;padding:30px;border-radius:12px;text-align:center;max-width:400px;}"
        "h1{color:#4caf50;margin-bottom:16px;}"
        "p{color:#aaa;}"
        "</style></head><body>"
        "<div class='ok'>"
        "<h1>&#x2705; Configuration Saved</h1>"
        "<p>Device will reboot in 3 seconds and connect to your WiFi network.</p>"
        "<p style='color:#666;font-size:0.85em;'>If the device cannot connect, hold the button for 5+ seconds to re-enter setup.</p>"
        "</div></body></html>"
    );
    config_server->send(200, "text/html", ok);

    // Give the response time to send
    delay(3000);

    // Reboot
    ESP.restart();
}

// ─── Captive Portal redirect ─────────────────────────────────────────────────
static void config_handle_redirect() {
    config_portal_used_ms = millis();
    config_server->sendHeader("Location", "http://10.0.0.1/", true);
    config_server->send(302, "text/plain", "Redirecting to setup...");
}

// ─── Check if config is needed ───────────────────────────────────────────────
bool firewall_needs_config() {
    // If the app marker is missing (FromRTNode.h has already rewritten
    // RTNode's), this node was never configured by RTNode or RGNode, or was
    // flashed from a different firmware family such as stock RNode. Force the
    // portal so RGNode can claim and rewrite its persisted settings explicitly.
    if (!firewall_app_marker_valid()) {
        return true;
    }

    // Check if WiFi SSID is configured
    char ssid[33];
    for (int i = 0; i < 32; i++) {
        ssid[i] = EEPROM.read(config_addr(ADDR_CONF_SSID + i));
        if (ssid[i] == (char)0xFF) ssid[i] = '\0';
    }
    ssid[32] = '\0';

    // Also check firewall mode enable flag
    uint8_t bmode = EEPROM.read(config_addr(ADDR_CONF_BMODE));

    // Need config if no SSID set and firewall mode not yet configured
    if (ssid[0] == '\0' && bmode != FIREWALL_ENABLE_BYTE) {
        return true;
    }
    return false;
}

// How to join this setup's WiFi, on the serial console: the wired way in,
// for a node whose display cannot be read and for a passphrase that was
// forgotten. Whoever has the USB port has the node anyway. The passphrase
// is written only when asked for, or when the node has just made it.
static void config_portal_say_access(bool with_passphrase) {
    Serial.print("[Config] Setup WiFi ");
    Serial.print(CONFIG_AP_SSID);
    if (config_portal_access.open()) {
        Serial.println(": open");
        return;
    }
    if (with_passphrase) {
        char grouped[portal_access::MAX_LENGTH + portal_access::MAX_LENGTH / 4 + 2];
        const bool made = config_portal_access.mode == portal_access::Mode::Random;
        // One the node made is read in fours; the spaces are not part of it.
        if (made) portal_access::grouped(config_portal_access.passphrase, grouped, sizeof(grouped));
        Serial.print(made ? ", passphrase (without the spaces): " : ", passphrase: ");
        Serial.println(made ? grouped : config_portal_access.passphrase);
    } else {
        Serial.println(": asks for its passphrase (type ? to see it)");
    }
}

// ─── Start Config Portal ─────────────────────────────────────────────────────
void config_portal_start() {
    if (config_portal_active) return;

    Serial.println("[Config] Starting configuration portal...");

    #if defined(RGNODE_EMULATED)
    // QEMU has no WiFi (Emulator.h): the portal is open with nobody able to
    // reach it, which is what a node on a roof has. The loop around it runs.
    config_portal_active = true;
    config_portal_used_ms = millis();
    Serial.println("[Config] Portal open (emulated: no access point)");
    return;
    #endif

    // Tear down any STA-mode mDNS before flipping the radio to AP — the
    // ESPmDNS state must not survive a WiFi mode change.
    mdns_service::stop();

    // The portal's access point settings need no copy in NVS.
    WiFi.persistent(false);
    // Stop any existing WiFi
    WiFi.softAPdisconnect(true);
    WiFi.disconnect(true, true);
    WiFi.mode(WIFI_MODE_NULL);
    delay(100);

    // Start AP: open, or with the passphrase this setup asks for
    // (PortalAccess.h). The radio is on before the node makes one, which is
    // when the chip's random numbers are true ones.
    WiFi.mode(WIFI_AP);
    {
        const portal_access::Stored stored = config_setup_access_stored();
        config_portal_access = portal_access::resolve(
            stored.mode, stored.passphrase,
            [](uint8_t* bytes, size_t count) { esp_fill_random(bytes, count); });
    }
    // With the radio on the driver already has an access point up, an open
    // one under its own name, so what starting ours returns is not taken on
    // trust: the driver is asked what it has.
    bool ap_started = false, ap_open = true;
    for (int attempt = 0; attempt < 3; attempt++) {
        ap_started = WiFi.softAP(CONFIG_AP_SSID, config_portal_access.wifi_passphrase());
        wifi_config_t ap_now = {};
        ap_open = esp_wifi_get_config(WIFI_IF_AP, &ap_now) != ESP_OK || ap_now.ap.authmode == WIFI_AUTH_OPEN;
        if (ap_started && ap_open == config_portal_access.open()) break;
        delay(200);
    }
    if (!portal_access::may_serve(config_portal_access, ap_started, ap_open)) {
        // A passphrase is asked for and the network does not ask for one:
        // no page is served. A node that is set up goes back to work; the
        // button starts setup again.
        WiFi.softAPdisconnect(true);
        WiFi.mode(WIFI_MODE_NULL);
        Serial.println("[Config] The setup WiFi did not start with its passphrase; setup is not opened without it. Restarting");
        #if HAS_DISPLAY
        if (disp_ready) {
            portal_screen::failed(stat_area, disp_area, SSD1306_WHITE, SSD1306_BLACK);
            display.clearDisplay();
            portal_screen::place(display, stat_area, disp_area, SSD1306_WHITE, SSD1306_BLACK);
            display.display();
        }
        #endif
        delay(5000);
        ESP.restart();
    }
    if (!ap_started) Serial.println("[Config] The access point did not start");
    delay(150);

    IPAddress ap_addr(10, 0, 0, 1);
    IPAddress ap_mask(255, 255, 255, 0);
    WiFi.softAPConfig(ap_addr, ap_addr, ap_mask);

    Serial.print("[Config] AP started: ");
    Serial.println(CONFIG_AP_SSID);
    Serial.print("[Config] IP: ");
    Serial.println(WiFi.softAPIP());

    // Start DNS server for captive portal (redirect all domains to us)
    config_dns = new DNSServer();
    config_dns->start(DNS_PORT, "*", ap_addr);

    // Start web server
    config_server = new WebServer(HTTP_PORT);
    config_server->on("/", HTTP_GET, config_send_html);
    config_server->on("/save", HTTP_POST, config_handle_save);
    config_server->onNotFound(config_handle_redirect);  // Captive portal catch-all
    config_server->begin();

    // Publish a stable .local name so users don't need to remember the AP IP.
    // Captive portal still works via DNSServer for clients without mDNS.
    if (firewall_state.mdns_enabled) {
        mdns_service::start_ap_config("rgnode");
    }

    config_portal_active = true;
    config_portal_used_ms = millis();

    Serial.println("[Config] Portal ready — connect to WiFi: " + String(CONFIG_AP_SSID));
    config_portal_say_access(config_portal_access.mode == portal_access::Mode::Random);

    #if HAS_DISPLAY
    if (disp_ready) {
        // How to join, in words and as a QR code (PortalScreen.h).
        portal_screen::draw(stat_area, disp_area, CONFIG_AP_SSID, config_portal_access, SSD1306_WHITE, SSD1306_BLACK);
        display.clearDisplay();
        portal_screen::place(display, stat_area, disp_area, SSD1306_WHITE, SSD1306_BLACK);
        display.display();
    }
    #endif
    // Headless: LED ramp will be driven from the WCC portal loop
    if (headless_mode) {
        Serial.println("[Config] Headless mode — LED will breathe during config portal");
    }
}

// ─── Stop Config Portal ──────────────────────────────────────────────────────
void config_portal_stop() {
    if (!config_portal_active) return;

    Serial.println("[Config] Stopping configuration portal");

    if (config_server) {
        config_server->stop();
        delete config_server;
        config_server = nullptr;
    }
    if (config_dns) {
        config_dns->stop();
        delete config_dns;
        config_dns = nullptr;
    }

    mdns_service::stop();

    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_MODE_NULL);
    config_portal_active = false;
}

// ─── Portal Loop — call from main loop() ─────────────────────────────────────
void config_portal_loop() {
    if (!config_portal_active) return;
    if (config_dns)    config_dns->processNextRequest();
    if (config_server) config_server->handleClient();
    // Nothing else reads the serial console while setup is open.
    while (Serial.available() > 0) {
        if (Serial.read() == '?') config_portal_say_access(true);
    }
    // A station on the AP counts as use even between requests.
    static uint32_t stations_checked_ms = 0;
    if (millis() - stations_checked_ms >= 1000) {
        stations_checked_ms = millis();
        #if !defined(RGNODE_EMULATED)
        if (WiFi.softAPgetStationNum() > 0) config_portal_used_ms = millis();
        #endif
    }
}

// True when the portal has gone unused for portal::IDLE_MS and the node has a
// configuration to start with (PortalPolicy.h).
bool config_portal_idle(bool needs_config) {
    return config_portal_active && portal::idle_expired(millis(), config_portal_used_ms, needs_config);
}

// ─── Is portal active? ──────────────────────────────────────────────────────
bool config_portal_is_active() {
    return config_portal_active;
}

#endif // FIREWALL_MODE
#endif // FIREWALL_CONFIG_H
