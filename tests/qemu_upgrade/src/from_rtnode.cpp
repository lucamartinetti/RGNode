// FromRTNode.h on NVS (tests/qemu_upgrade/run.sh): what RTNode's build, on
// the old platform and Arduino's libraries, left under its names, moved by
// RGNode's code on the new platform.
//   seed     (env seed, old platform): the NVS namespace "rtnode" as RTNode's
//            Preferences write it, another namespace beside it, and the "RT"
//            settings marker in the EEPROM image;
//   migrate  (env migrate, new platform, the firmware's storage code): runs
//            from_rtnode::run() and checks what is where after it.
#if defined(RGNODE_SEED_RTNODE) || defined(RGNODE_MIGRATE)
#include <Arduino.h>

#if defined(RGNODE_SEED_RTNODE)
#include <EEPROM.h>
#include <Preferences.h>
#else
#include "../../../FromRTNode.h"
#endif

static const size_t EEPROM_BYTES = 1024;    // Boards.h, Heltec V3/V4 (CONFIG_OFFSET 0)
static const int MARKER0 = 0x119, MARKER1 = 0x11A;   // FirewallMode.h, ADDR_CONF_APP_MARKER0/1

static uint8_t pattern(size_t i) { return (uint8_t)(i * 7u + 3); }

void setup() {
    Serial.begin(115200);
    delay(200);
    EEPROM.begin(EEPROM_BYTES);
#if defined(RGNODE_SEED_RTNODE)
    // The types RTNode's code writes: u8, u16, u32 and blobs.
    Preferences prefs;
    prefs.begin("rtnode", false);
    uint8_t identity[64];
    for (size_t i = 0; i < sizeof(identity); i++) identity[i] = pattern(i);
    prefs.putBytes("transport_id", identity, sizeof(identity));
    prefs.putUInt("tlm_floor", 1764000000u);
    prefs.putUShort("adv_port", 4242);
    prefs.putUChar("adv_on", 1);
    prefs.end();
    prefs.begin("pguard", false);
    prefs.putUChar("sleeps", 2);
    prefs.end();
    EEPROM.write(MARKER0, 0x52);
    EEPROM.write(MARKER1, 0x54);
    EEPROM.commit();
    Serial.println("EMU seeded");
#else
    from_rtnode::NvsStore store(MARKER0, MARKER1);
    from_rtnode::Result r = from_rtnode::run(store);
    Serial.printf("EMU run from_old=%d entries=%u marker=%d ok=%d\n", r.from_old, (unsigned)r.entries, r.marker, r.ok);

    Preferences prefs;
    bool ok = prefs.begin("rgnode", true);
    uint8_t identity[64] = {};
    bool same = ok && prefs.getBytes("transport_id", identity, sizeof(identity)) == sizeof(identity);
    for (size_t i = 0; same && i < sizeof(identity); i++) same = identity[i] == pattern(i);
    same = same && prefs.getUInt("tlm_floor", 0) == 1764000000u && prefs.getUShort("adv_port", 0) == 4242
           && prefs.getUChar("adv_on", 0) == 1;
    if (ok) prefs.end();
    Serial.printf("EMU rgnode %s\n", same ? "same" : (ok ? "differs" : "missing"));
    Serial.printf("EMU rtnode entries %u\n", (unsigned)store.count("rtnode"));
    prefs.begin("pguard", true);
    Serial.printf("EMU pguard %s\n", prefs.getUChar("sleeps", 0) == 2 ? "same" : "differs");
    prefs.end();
    Serial.printf("EMU marker %c%c\n", EEPROM.read(MARKER0), EEPROM.read(MARKER1));
    Serial.printf("EMU old seed %s\n", from_rtnode::keeps_old_ble_seed() ? "yes" : "no");
#endif
    Serial.println("EMU done");
}

void loop() { delay(1000); }
#endif
