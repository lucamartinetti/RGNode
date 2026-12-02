// ─────────────────────────────────────────────────────────────────────────────
//  FwEsp32Board.h — a firmware update's side of an ESP32 board
//
//  What FwReceiver.h asks of a board (FwUpdate::Platform), on an ESP32 with
//  two app slots (FIRMWARE_UPDATE.md): the unused slot read, erased and
//  written through ESP-IDF's partition API; the slot to start next, the trial
//  and its end through ESP-IDF's OTA data; the few values that outlive a
//  restart in NVS.
//
//  The bootloader the Arduino core ships starts a newly chosen slot "pending
//  verification" and goes back to the other one if the image restarts before
//  it is marked valid. The core marks it valid by itself, at once, unless
//  verifyRollbackLater() says to wait; this file says so, and the receiver
//  marks it when an updater has confirmed it.
//
//  It knows nothing of RGNode's settings, radio or Reticulum, so that the
//  same class runs in the firmware and in the small program tests/qemu_update runs
//  on an emulated ESP32-S3.
// ─────────────────────────────────────────────────────────────────────────────
#ifndef FW_ESP32_BOARD_H
#define FW_ESP32_BOARD_H

#if defined(ESP32)

#include <Arduino.h>
#include "NvsStorage.h"   // Preferences, on ESP-IDF's NVS
#include <esp_image_format.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <esp_random.h>
#include <esp_timer.h>

#include "FwReceiver.h"

// The Arduino core asks this as it starts (esp32-hal-misc.c): whether a new
// image is to be confirmed later, by the firmware, and not now.
extern "C" bool verifyRollbackLater() { return true; }

class FwEsp32Board : public FwUpdate::Platform {
public:
    typedef uint16_t (*BatteryMv)();     // 0: not measured
    typedef bool (*Charging)();

    explicit FwEsp32Board(const char* board, BatteryMv battery = nullptr, Charging charging = nullptr)
        : _board(board), _battery(battery), _charging(charging) {}

    // False on a board that has no second app slot to build an image in.
    bool begin() {
        _running = esp_ota_get_running_partition();
        _unused = esp_ota_get_next_update_partition(nullptr);
        if (_running == nullptr || _unused == nullptr || _unused == _running) { return false; }
        if (_running->subtype < ESP_PARTITION_SUBTYPE_APP_OTA_MIN || _running->subtype > ESP_PARTITION_SUBTYPE_APP_OTA_MIN + 1) { return false; }
        // The image running: its length is in its own header.
        esp_image_metadata_t metadata;
        const esp_partition_pos_t place = { _running->address, _running->size };
        _running_size = esp_image_get_metadata(&place, &metadata) == ESP_OK ? metadata.image_len : 0;
        // A count of starts, so that tickets differ from one start to the
        // next even where the hardware's random numbers would not.
        Preferences store;
        if (store.begin(NAMESPACE, false)) {
            _starts = store.getUInt(STARTS_KEY, 0) + 1;
            store.putUInt(STARTS_KEY, _starts);
            store.end();
        }
        return true;
    }

    const char* board() override { return _board; }

    uint32_t slot_size() override { return _unused != nullptr ? _unused->size : 0; }
    // The end of the slot that holds a bundle: 2 MB where the slot is 6 MB or
    // more (a Heltec V4's is 6.4 MB), 1 MB in a smaller one that has it.
    uint32_t staging_size() override {
        const uint32_t size = slot_size();
        if (size >= 6UL * 1024 * 1024) { return 2UL * 1024 * 1024; }
        if (size >= 3UL * 1024 * 1024) { return 1UL * 1024 * 1024; }
        return 0;
    }
    bool slot_read(uint32_t offset, uint8_t* out, size_t length) override {
        return inside(_unused, offset, length) && esp_partition_read(_unused, offset, out, length) == ESP_OK;
    }
    bool slot_erase(uint32_t offset, size_t length) override {
        return inside(_unused, offset, length) && esp_partition_erase_range(_unused, offset, length) == ESP_OK;
    }
    bool slot_write(uint32_t offset, const uint8_t* data, size_t length) override {
        return inside(_unused, offset, length) && esp_partition_write(_unused, offset, data, length) == ESP_OK;
    }

    uint8_t running_slot() override {
        return _running != nullptr ? (uint8_t)(_running->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_MIN) : 0;
    }
    uint32_t running_size() override { return _running_size; }
    bool running_read(uint32_t offset, uint8_t* out, size_t length) override {
        return inside(_running, offset, length) && esp_partition_read(_running, offset, out, length) == ESP_OK;
    }

    bool on_trial() override {
        esp_ota_img_states_t state;
        return _running != nullptr && esp_ota_get_state_partition(_running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY;
    }
    bool confirm() override { return esp_ota_mark_app_valid_cancel_rollback() == ESP_OK; }
    // ESP-IDF checks the image's structure, checksum and hash once more
    // before it writes down that the slot starts next.
    bool start_unused_slot() override { return _unused != nullptr && esp_ota_set_boot_partition(_unused) == ESP_OK; }
    void restart() override { ESP.restart(); }
    void fall_back() override {
        // Marks the running image invalid and restarts into the other one.
        // If it comes back, a plain restart does the same: the bootloader
        // gives up an image that restarts before it was marked valid.
        esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP.restart();
    }

    bool load(FwUpdate::Saved& saved) override {
        uint8_t bytes[FwUpdate::SAVED_LENGTH];
        Preferences store;
        // Opened for writing, so that a board that has saved nothing yet gets
        // the namespace and not an error in its log.
        if (!store.begin(NAMESPACE, false)) { memset(&saved, 0, sizeof(saved)); return false; }
        const size_t length = store.getBytesLength(KEY) == sizeof(bytes) ? store.getBytes(KEY, bytes, sizeof(bytes)) : 0;
        store.end();
        return FwUpdate::unpack_saved(bytes, length, saved);
    }
    bool save(const FwUpdate::Saved& saved) override {
        uint8_t bytes[FwUpdate::SAVED_LENGTH];
        FwUpdate::pack_saved(saved, bytes);
        Preferences store;
        if (!store.begin(NAMESPACE, false)) { return false; }
        const bool ok = store.putBytes(KEY, bytes, sizeof(bytes)) == sizeof(bytes);
        store.end();
        return ok;
    }

    uint16_t battery_mv() override { return _battery != nullptr ? _battery() : 0; }
    bool charging() override { return _charging != nullptr && _charging(); }

    // ESP-IDF's random numbers are true random only while Wi-Fi or Bluetooth
    // runs (its "Random Number Generation" page); a node may run neither. So
    // they are hashed together with the count of starts, a count of draws
    // and the microseconds since start: a ticket is not one a recorder saw
    // at an earlier start.
    uint32_t random32() override {
        uint8_t mix[4 * 8 + 4 + 4 + 8];
        size_t at = 0;
        for (int i = 0; i < 8; i++) { const uint32_t r = esp_random(); memcpy(mix + at, &r, 4); at += 4; }
        memcpy(mix + at, &_starts, 4); at += 4;
        _draws++;
        memcpy(mix + at, &_draws, 4); at += 4;
        const int64_t us = esp_timer_get_time();
        memcpy(mix + at, &us, 8); at += 8;
        uint8_t hash[FwBundle::HASH_LENGTH];
        FwBundle::sha256(mix, at, hash);
        uint32_t out;
        memcpy(&out, hash, sizeof(out));
        return out;
    }

private:
    static constexpr const char* NAMESPACE = "fwupdate";
    static constexpr const char* KEY = "saved";
    static constexpr const char* STARTS_KEY = "starts";

    static bool inside(const esp_partition_t* partition, uint32_t offset, size_t length) {
        return partition != nullptr && offset <= partition->size && length <= partition->size - offset;
    }

    const char*            _board;
    BatteryMv              _battery;
    Charging               _charging;
    const esp_partition_t* _running = nullptr;
    const esp_partition_t* _unused = nullptr;
    uint32_t               _running_size = 0;
    uint32_t               _starts = 0;
    uint32_t               _draws = 0;
};

#endif // ESP32
#endif // FW_ESP32_BOARD_H
