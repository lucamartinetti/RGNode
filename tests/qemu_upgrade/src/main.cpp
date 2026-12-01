// What a node keeps across a firmware update, written by one build and read
// by another (tests/qemu_upgrade/run.sh). The layout is the firmware's:
// LittleFS on the "spiffs" partition, mounted as FileSystem.cpp mounts it
// (but here never formatted once it holds data, so a mount the other platform
// cannot do shows), files like the Reticulum stack's, the 1 KiB EEPROM image
// in NVS, and a Preferences namespace.
// (Not in the envs seed and migrate: src/from_rtnode.cpp is their program.)
#if !defined(RGNODE_SEED_RTNODE) && !defined(RGNODE_MIGRATE)
#include <Arduino.h>
#include <esp_idf_version.h>
#if defined(RGNODE_STORAGE)
// The storage build: the firmware's own code (ESP-IDF, no Arduino libraries):
// EEPROM and Preferences of the same names, files over POSIX.
#include "../../../NvsStorage.h"
#include "../../../LittleFsMount.h"
#include "../../../PosixFileSystem.h"
static PosixFileSystem files("");
#else
#include <EEPROM.h>
#include <LittleFS.h>
#include <Preferences.h>
#endif

static const size_t EEPROM_BYTES = 1024;   // Boards.h, Heltec V3/V4

static uint8_t pattern(size_t i, uint8_t seed) { return (uint8_t)(i * 31u + seed); }

#if defined(RGNODE_STORAGE)
static void file_check(const char* path, size_t length, uint8_t seed) {
    if (files.file_exists(path)) {
        RNS::Bytes data;
        bool same = files.read_file(path, data) == length;
        for (size_t i = 0; same && i < length; i++) same = data.data()[i] == pattern(i, seed);
        Serial.printf("EMU file %s %s\n", path, same ? "same" : "differs");
    } else {
        RNS::Bytes data;
        for (size_t i = 0; i < length; i++) data << pattern(i, seed);
        files.write_file(path, data);
        Serial.printf("EMU file %s written\n", path);
    }
}
#else
static void file_check(const char* path, size_t length, uint8_t seed) {
    if (LittleFS.exists(path)) {
        File f = LittleFS.open(path, "r");
        bool same = f && f.size() == length;
        for (size_t i = 0; same && i < length; i++) same = f.read() == pattern(i, seed);
        if (f) f.close();
        Serial.printf("EMU file %s %s\n", path, same ? "same" : "differs");
    } else {
        File f = LittleFS.open(path, "w");
        for (size_t i = 0; f && i < length; i++) f.write(pattern(i, seed));
        if (f) f.close();
        Serial.printf("EMU file %s written\n", path);
    }
}
#endif

void setup() {
    Serial.begin(115200);
    delay(200);
    Serial.printf("EMU platform arduino %d.%d.%d idf %s\n", ESP_ARDUINO_VERSION_MAJOR, ESP_ARDUINO_VERSION_MINOR,
                  ESP_ARDUINO_VERSION_PATCH, esp_get_idf_version());

    // LittleFS, as FileSystem.cpp mounts it, but without formatting first.
#if defined(RGNODE_STORAGE)
    Serial.println("EMU storage rgnode");
    bool mounted = littlefs_mount::mount() == ESP_OK;
    if (!mounted) {
        Serial.println("EMU fs unmountable");
        mounted = littlefs_mount::format() == ESP_OK && littlefs_mount::mount() == ESP_OK;
        Serial.printf("EMU fs formatted %s\n", mounted ? "yes" : "no");
    } else {
        Serial.println("EMU fs mounted");
    }
#else
    bool mounted = LittleFS.begin(false, "");
    if (!mounted) {
        Serial.println("EMU fs unmountable");
        mounted = LittleFS.begin(true, "");
        Serial.printf("EMU fs formatted %s\n", mounted ? "yes" : "no");
    } else {
        Serial.println("EMU fs mounted");
    }
#endif
    if (mounted) {
        file_check("/transport_identity", 64, 0x11);   // the node's identity
        file_check("/destination_table", 3000, 0x22);  // the path table, several blocks
#if defined(RGNODE_STORAGE)
        files.create_directory("/cache");
#else
        LittleFS.mkdir("/cache");
#endif
        file_check("/cache/announce", 200, 0x33);
    }

    // The settings image (Arduino's EEPROM: an NVS blob).
    EEPROM.begin(EEPROM_BYTES);
    bool blank = true, same = true;
    for (size_t i = 0; i < EEPROM_BYTES; i++) {
        uint8_t b = EEPROM.read(i);
        if (b != 0xFF) blank = false;
        if (b != pattern(i, 0x44)) same = false;
    }
    if (blank) {
        for (size_t i = 0; i < EEPROM_BYTES; i++) EEPROM.write(i, pattern(i, 0x44));
        EEPROM.commit();
        Serial.println("EMU eeprom written");
    } else {
        Serial.printf("EMU eeprom %s\n", same ? "same" : "differs");
    }

    // Preferences (the battery guard's and the stamps' namespaces are like this).
    Preferences prefs;
    prefs.begin("upgrade", false);
    if (prefs.isKey("u16")) {
        uint8_t blob[20] = {};
        bool ok = prefs.getUShort("u16", 0) == 3400 && prefs.getUChar("u8", 0) == 1
               && prefs.getBytes("blob", blob, sizeof(blob)) == sizeof(blob);
        for (size_t i = 0; ok && i < sizeof(blob); i++) ok = blob[i] == pattern(i, 0x55);
        Serial.printf("EMU prefs %s\n", ok ? "same" : "differs");
    } else {
        uint8_t blob[20];
        for (size_t i = 0; i < sizeof(blob); i++) blob[i] = pattern(i, 0x55);
        prefs.putUShort("u16", 3400);
        prefs.putUChar("u8", 1);
        prefs.putBytes("blob", blob, sizeof(blob));
        Serial.println("EMU prefs written");
    }
    prefs.end();
    Serial.println("EMU done");
}

void loop() { delay(1000); }
#endif
