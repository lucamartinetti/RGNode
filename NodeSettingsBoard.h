// ─────────────────────────────────────────────────────────────────────────────
//  NodeSettingsBoard.h — where an ESP32 node keeps the settings its updater
//  may read and change (NodeSettings.h), and the record of a change on trial
//
//  The settings are the setup page's (FirewallConfig.h), kept where the page
//  keeps them: the firewall's configuration and the WiFi name and password
//  in the EEPROM's CONFIG area, the LoRa parameters and the display's in its
//  RNode area, the battery guard's and the LoRa interface's mode in their own
//  NVS namespaces. set() changes
//  what is in memory; commit() writes it, as the page's save does.
//
//  Include after FirewallConfig.h and, where there is one, PowerGuardEsp32.h.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef NODE_SETTINGS_BOARD_H
#define NODE_SETTINGS_BOARD_H

#if defined(ESP32)

#include <Arduino.h>
#include "NvsStorage.h"   // EEPROM and Preferences, on ESP-IDF's NVS
#include <math.h>
#include <string.h>

#include "FirewallMode.h"
#include "Advertise.h"
#include "NodeSettings.h"
#include "TransitCap.h"

// Externally-defined state (see Config.h / Display.h)
extern uint32_t lora_freq;
extern uint32_t lora_bw;
extern int      lora_sf;
extern int      lora_cr;
extern int      lora_txp;
extern bool     display_blanking_enabled;
extern uint32_t display_blanking_timeout;

class NodeSettingsStore : public NodeSettings::Store {
public:
    bool get(uint8_t id, uint8_t out[NodeSettings::VALUE_MAX], uint8_t& length) override {
        using namespace NodeSettings;
        if (id >= BACKBONE_FIRST && id <= BACKBONE_LAST) {
            const FirewallBackboneSlot& slot = firewall_state.backbones[(id - BACKBONE_FIRST) / 3];
            switch ((id - BACKBONE_FIRST) % 3) {
                case 0:  return flag(slot.enabled, out, length);
                case 1:  return text(slot.host, sizeof(slot.host), out, length);
                default: return number(slot.port, 2, out, length);
            }
        }
        if (id >= TELEMETRY_REQUESTER_FIRST && id <= TELEMETRY_REQUESTER_LAST) {
            const uint8_t* address = firewall_state.telemetry_requesters[id - TELEMETRY_REQUESTER_FIRST];
            bool any = false;
            for (size_t i = 0; i < ADDRESS_LENGTH; i++) { any = any || address[i] != 0; }
            length = any ? ADDRESS_LENGTH : 0;
            if (any) { memcpy(out, address, ADDRESS_LENGTH); }
            return true;
        }
        switch (id) {
            case NODE_NAME:         return text(firewall_state.node_name, sizeof(firewall_state.node_name), out, length);
            case WIFI_ENABLED:      return flag(firewall_state.wifi_enabled, out, length);
            case WIFI_SSID:         return stored_text(ADDR_CONF_SSID, out, length);
            case WIFI_PASSWORD:     return stored_text(ADDR_CONF_PSK, out, length);
#ifdef RGNODE_ETH_USB
            case ETHERNET_ENABLED:  return flag(firewall_state.eth_enabled, out, length);
#endif
#ifdef RGNODE_BLE
            case BLUETOOTH_ENABLED: return flag(firewall_state.ble_enabled, out, length);
#endif
            case TCP_SERVER_ENABLED: return flag(firewall_state.ap_tcp_enabled, out, length);
            case TCP_SERVER_PORT:   return number(firewall_state.ap_tcp_port, 2, out, length);
            case MDNS_ENABLED:      return flag(firewall_state.mdns_enabled, out, length);
            case MDNS_HOSTNAME:     return text(firewall_state.mdns_hostname, sizeof(firewall_state.mdns_hostname), out, length);
            case PROBE_ENABLED:     return flag(firewall_state.probe_enabled, out, length);
            case LORA_FREQUENCY:    return number(lora_freq, 4, out, length);
            case LORA_BANDWIDTH:    return number(lora_bw, 4, out, length);
            case LORA_SPREADING:    return number((uint32_t)lora_sf, 1, out, length);
            case LORA_CODING_RATE:  return number((uint32_t)lora_cr, 1, out, length);
            case LORA_TX_POWER:     return number((uint32_t)lora_txp, 1, out, length);
            case AIRTIME_15S:       return number(tenths(firewall_state.st_airtime_limit), 1, out, length);
            case AIRTIME_1H:        return number(tenths(firewall_state.lt_airtime_limit), 1, out, length);
            case AIRTIME_TRANSIT:   return number(tenths(firewall_state.transit_airtime_limit), 1, out, length);
            case LORA_ANNOUNCES:    return number(firewall_state.lora_announces, 1, out, length);
            case IFAC_ENABLED:      return flag(firewall_state.ifac_enabled, out, length);
            case IFAC_NAME:         return text(firewall_state.ifac_netname, sizeof(firewall_state.ifac_netname), out, length);
            case IFAC_PASSPHRASE:   return text(firewall_state.ifac_passphrase, sizeof(firewall_state.ifac_passphrase), out, length);
            case ADVERT_ENABLED:    return flag(firewall_state.advert_enabled, out, length);
            case ADVERT_LATITUDE:   return number((uint32_t)(int32_t)lround(firewall_state.advert_lat * 1e6), 4, out, length);
            case ADVERT_LONGITUDE:  return number((uint32_t)(int32_t)lround(firewall_state.advert_lon * 1e6), 4, out, length);
            case ADVERT_JITTER:     return flag(firewall_state.advert_jitter, out, length);
            case ADVERT_IFAC:       return flag(firewall_state.advert_publish_ifac, out, length);
            case TELEMETRY_ENABLED: return flag(firewall_state.telemetry_enabled, out, length);
            case TELEMETRY_HOURS:   return number(firewall_state.telemetry_announce_hours, 1, out, length);
            case TELEMETRY_NEIGHBOURS: return flag(firewall_state.telemetry_neighbours, out, length);
            case DISPLAY_BLANK_MINUTES: {
                // The stored minutes, or what the display does with none stored.
                uint32_t minutes = display_blanking_enabled ? display_blanking_timeout / 60000UL : 0;
                if (EEPROM.read(eeprom_addr(ADDR_CONF_BSET)) == CONF_OK_BYTE) { minutes = EEPROM.read(eeprom_addr(ADDR_CONF_DBLK)); }
                return number(minutes > 255 ? 255 : minutes, 1, out, length);
            }
            case DISPLAY_ROTATION: {
                // The stored one, or the board's own where none was.
                uint8_t rotation = EEPROM.read(eeprom_addr(ADDR_CONF_DROT));
                if (rotation > 3) { rotation = config_default_display_rotation(); }
                return number(rotation, 1, out, length);
            }
#if defined(HAS_POWER_GUARD)
            case GUARD_ENABLED:       return flag(guard().enabled, out, length);
            case GUARD_SLEEP_MV:      return number(guard().off_mv, 2, out, length);
            case GUARD_WAKE_MV:       return number(guard().on_mv, 2, out, length);
            case GUARD_CHECK_MINUTES: return number(guard().check_min, 2, out, length);
#endif
            default: return false;
        }
    }

    bool set(uint8_t id, const uint8_t* value, uint8_t length) override {
        using namespace NodeSettings;
        const uint32_t n = NodeSettings::detail::number(value, length > 4 ? 4 : length);
        const bool on = length == 1 && value[0] != 0;
        if (id >= BACKBONE_FIRST && id <= BACKBONE_LAST) {
            FirewallBackboneSlot& slot = firewall_state.backbones[(id - BACKBONE_FIRST) / 3];
            switch ((id - BACKBONE_FIRST) % 3) {
                case 0:  slot.enabled = on; break;
                case 1:  take(slot.host, sizeof(slot.host), value, length); break;
                default: slot.port = (uint16_t)n; break;
            }
            return true;
        }
        if (id >= TELEMETRY_REQUESTER_FIRST && id <= TELEMETRY_REQUESTER_LAST) {
            uint8_t* address = firewall_state.telemetry_requesters[id - TELEMETRY_REQUESTER_FIRST];
            memset(address, 0, ADDRESS_LENGTH);
            if (length == ADDRESS_LENGTH) { memcpy(address, value, ADDRESS_LENGTH); }
            return true;
        }
        switch (id) {
            case NODE_NAME:         take(firewall_state.node_name, sizeof(firewall_state.node_name), value, length); return true;
            case WIFI_ENABLED:      firewall_state.wifi_enabled = on; return true;
            case WIFI_SSID:         store_text(ADDR_CONF_SSID, value, length); return true;
            case WIFI_PASSWORD:     store_text(ADDR_CONF_PSK, value, length); return true;
#ifdef RGNODE_ETH_USB
            case ETHERNET_ENABLED:  firewall_state.eth_enabled = on; return true;
#endif
#ifdef RGNODE_BLE
            case BLUETOOTH_ENABLED: firewall_state.ble_enabled = on; return true;
#endif
            case TCP_SERVER_ENABLED: firewall_state.ap_tcp_enabled = on; return true;
            case TCP_SERVER_PORT:   firewall_state.ap_tcp_port = (uint16_t)n; return true;
            case MDNS_ENABLED:      firewall_state.mdns_enabled = on; return true;
            case MDNS_HOSTNAME:     take(firewall_state.mdns_hostname, sizeof(firewall_state.mdns_hostname), value, length); return true;
            case PROBE_ENABLED:     firewall_state.probe_enabled = on; return true;
            case LORA_FREQUENCY:    lora_freq = n; _lora = true; return true;
            case LORA_BANDWIDTH:    lora_bw = n; _lora = true; return true;
            case LORA_SPREADING:    lora_sf = (int)n; _lora = true; return true;
            case LORA_CODING_RATE:  lora_cr = (int)n; _lora = true; return true;
            case LORA_TX_POWER:     lora_txp = (int)n; _lora = true; return true;
            case AIRTIME_15S:       firewall_state.st_airtime_limit = n / 1000.0f; return true;
            case AIRTIME_1H:        firewall_state.lt_airtime_limit = n / 1000.0f; return true;
            case AIRTIME_TRANSIT:   firewall_state.transit_airtime_limit = n / 1000.0f; return true;
            case LORA_ANNOUNCES:    firewall_state.lora_announces = (uint8_t)n; return true;
            case IFAC_ENABLED:      firewall_state.ifac_enabled = on; return true;
            case IFAC_NAME:         take(firewall_state.ifac_netname, sizeof(firewall_state.ifac_netname), value, length); return true;
            case IFAC_PASSPHRASE:   take(firewall_state.ifac_passphrase, sizeof(firewall_state.ifac_passphrase), value, length); return true;
            case ADVERT_ENABLED:    firewall_state.advert_enabled = on; return true;
            case ADVERT_LATITUDE:   firewall_state.advert_lat = (double)(int32_t)n / 1e6; return true;
            case ADVERT_LONGITUDE:  firewall_state.advert_lon = (double)(int32_t)n / 1e6; return true;
            case ADVERT_JITTER:     firewall_state.advert_jitter = on; return true;
            case ADVERT_IFAC:       firewall_state.advert_publish_ifac = on; return true;
            case TELEMETRY_ENABLED: firewall_state.telemetry_enabled = on; return true;
            case TELEMETRY_HOURS:   firewall_state.telemetry_announce_hours = (uint8_t)n; return true;
            case TELEMETRY_NEIGHBOURS: firewall_state.telemetry_neighbours = on; return true;
            case DISPLAY_BLANK_MINUTES:
                EEPROM.write(eeprom_addr(ADDR_CONF_BSET), CONF_OK_BYTE);
                EEPROM.write(eeprom_addr(ADDR_CONF_DBLK), (uint8_t)n);
                return true;
            case DISPLAY_ROTATION:
                EEPROM.write(eeprom_addr(ADDR_CONF_DROT), (uint8_t)n);
                return true;
#if defined(HAS_POWER_GUARD)
            case GUARD_ENABLED:       guard().enabled = on; _guard_changed = true; return true;
            case GUARD_SLEEP_MV:      guard().off_mv = (uint16_t)n; _guard_changed = true; return true;
            case GUARD_WAKE_MV:       guard().on_mv = (uint16_t)n; _guard_changed = true; return true;
            case GUARD_CHECK_MINUTES: guard().check_min = (uint16_t)n; _guard_changed = true; return true;
#endif
            default: return false;
        }
    }

    bool commit() override {
        // As the setup page's save leaves them: a backbone with no host is
        // off, and so is an access code with neither name nor passphrase.
        for (size_t slot = 0; slot < FIREWALL_BACKBONE_SLOTS; slot++) {
            if (firewall_state.backbones[slot].host[0] == '\0') { firewall_state.backbones[slot].enabled = false; }
        }
        if (firewall_state.ifac_netname[0] == '\0' && firewall_state.ifac_passphrase[0] == '\0') { firewall_state.ifac_enabled = false; }
        firewall_save_config();
        if (_lora) {
            EEPROM.write(eeprom_addr(ADDR_CONF_SF), (uint8_t)lora_sf);
            EEPROM.write(eeprom_addr(ADDR_CONF_CR), (uint8_t)lora_cr);
            EEPROM.write(eeprom_addr(ADDR_CONF_TXP), (uint8_t)lora_txp);
            for (int i = 0; i < 4; i++) {
                EEPROM.write(eeprom_addr(ADDR_CONF_BW) + i, (uint8_t)(lora_bw >> (8 * (3 - i))));
                EEPROM.write(eeprom_addr(ADDR_CONF_FREQ) + i, (uint8_t)(lora_freq >> (8 * (3 - i))));
            }
            EEPROM.write(eeprom_addr(ADDR_CONF_OK), CONF_OK_BYTE);
            _lora = false;
        }
#if defined(HAS_POWER_GUARD)
        if (_guard_changed) {
            power_guard_settings_store(_guard);
            _guard_changed = false;
            _guard_loaded = false;
        }
#endif
        return EEPROM.commit();
    }

private:
    static bool flag(bool value, uint8_t* out, uint8_t& length) {
        out[0] = value ? 1 : 0;
        length = 1;
        return true;
    }
    static bool number(uint32_t value, uint8_t width, uint8_t* out, uint8_t& length) {
        for (uint8_t i = 0; i < width; i++) { out[i] = (uint8_t)(value >> (8 * (width - 1 - i))); }
        length = width;
        return true;
    }
    static bool text(const char* from, size_t size, uint8_t* out, uint8_t& length) {
        size_t n = strnlen(from, size - 1);
        if (n > NodeSettings::VALUE_MAX) { n = NodeSettings::VALUE_MAX; }
        memcpy(out, from, n);
        length = (uint8_t)n;
        return true;
    }
    static void take(char* into, size_t size, const uint8_t* value, uint8_t length) {
        memset(into, 0, size);
        memcpy(into, value, length < size - 1 ? length : size - 1);
    }
    // A limit as the EEPROM has it: tenths of a percent.
    static uint32_t tenths(float fraction) {
        if (!(fraction > 0.0f)) { return 0; }
        const uint32_t out = (uint32_t)(fraction * 1000.0f + 0.5f);
        return out > 250 ? 250 : out;
    }
    // The WiFi name and password: 32 bytes and a zero in the CONFIG area.
    static bool stored_text(int address, uint8_t* out, uint8_t& length) {
        length = 0;
        for (int i = 0; i < 32; i++) {
            const uint8_t c = EEPROM.read(config_addr(address + i));
            if (c == 0x00 || c == 0xFF) { break; }
            out[length++] = c;
        }
        return true;
    }
    static void store_text(int address, const uint8_t* value, uint8_t length) {
        for (int i = 0; i < 32; i++) { EEPROM.write(config_addr(address + i), i < length ? value[i] : 0x00); }
        EEPROM.write(config_addr(address + 32), 0x00);
    }

    bool _lora = false;
#if defined(HAS_POWER_GUARD)
    // The guard's settings, read once and kept until they are stored.
    power_guard::Settings& guard() {
        if (!_guard_loaded) { _guard = power_guard_settings_load(); _guard_loaded = true; }
        return _guard;
    }
    power_guard::Settings _guard;
    bool _guard_loaded = false;
    bool _guard_changed = false;
#endif
};

// The record of a change on trial: its own NVS namespace, as the firmware
// update's record has.
class NodeSettingsPlatform : public NodeSettings::Platform {
public:
    size_t load(uint8_t* out, size_t capacity) override {
        Preferences store;
        if (!store.begin(NAMESPACE, false)) { return 0; }
        const size_t length = store.getBytesLength(KEY);
        const size_t read = (length > 0 && length <= capacity) ? store.getBytes(KEY, out, length) : 0;
        store.end();
        return read;
    }
    bool save(const uint8_t* record, size_t length) override {
        Preferences store;
        if (!store.begin(NAMESPACE, false)) { return false; }
        const bool ok = store.putBytes(KEY, record, length) == length;
        store.end();
        return ok;
    }
    void restart() override { ESP.restart(); }
    void values_changed() override { advertise_settings_changed(); }

    // A record of one byte is none: no trial.
    static void erase() {
        const uint8_t none = 0;
        Preferences store;
        if (store.begin(NAMESPACE, false)) {
            store.putBytes(KEY, &none, 1);
            store.end();
        }
    }

private:
    static constexpr const char* NAMESPACE = "nodeset";
    static constexpr const char* KEY = "trial";
};

#endif // ESP32
#endif // NODE_SETTINGS_BOARD_H
