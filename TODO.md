# TODO

The follow-ups to the hardening (PR 6) and the platform move (PR 7), in the
order they are being done. One commit per item, with a test that fails before
it where one can be written, and a CHANGELOG entry. Tick an item when its
commit is in.

How each item is checked:
- **host**: `tests/host/run.sh` or `tests/native/run.sh`;
- **interop**: the Reticulum/LXMF suites in CI;
- **QEMU**: one of the `tests/qemu_*` runs;
- **build**: the V4, V4 R8 and V3 builds.

**board**: only a board can show it works. Items marked so are done here,
then belong on the bench list at the end.

## P0: keep the node's identity, don't reboot on input

- [x] **1. The transport identity survives a reformat.**
  - What: `FileSystem::init()` formats the partition when a mount fails and
    when a test write fails, which is also what happens when the filesystem
    is full. The node then comes back under a new address. Keep a copy of
    the identity in NVS and restore it from there.
  - Checked by: QEMU (format the partition, boot, same address); host.
- [x] **2. Fuzz `Transport::inbound` on the host.**
  - What: mutated announces, path requests, link requests, proofs and data
    packets go in under ASan/UBSan, with asserts live as on the board. Fix
    whatever it finds; every assert a packet can reach is a reboot.
  - Checked by: host, in CI with a fixed seed and a time budget.
- [x] **3. Save paths and known destinations before a deliberate restart.**
  - What: the node saves them every 24 h, so a restart by the watchdog, the
    TX timeout or the portal forgets every route. Save first, except when
    the restart is for lack of memory.
  - Checked by: host for the save; build; board for the restart.
- [x] **4. The heap watchdog watches the heap the stack uses.**
  - What: it measures internal RAM only, while on the V4 Reticulum's tables
    live in PSRAM. Watch both. Under pressure, trim the announce, reverse
    and link tables rather than the duplicate filter, whose loss invites
    replays.
  - Checked by: native (policy); build; board.

## P1: libraries

- [x] **5. Cryptography on PSA (mbedTLS) and libsodium**, instead of the
  unreviewed `attermann/Crypto`.
  - PSA: AES-CBC, SHA-256/512, HMAC, HKDF and random numbers, on the S3's
    hardware.
  - libsodium: X25519 and Ed25519.
  - Both ship with Arduino-ESP32 4.0. The host builds pin TF-PSA-Crypto or
    mbedTLS and libsodium in `deps.sh`.
  - Checked by: Reticulum 1.6.1's vectors; a differential test against the
    old library; interop; QEMU (the SHA and AES units are emulated); build.
    Stamp timings need a board.
- [x] **6. Drop the MsgPack library** (and ArxContainer, ArxTypeTraits,
  DebugLog). Only `Link.cpp`'s requests and responses use it.
  - Checked by: host, with vectors made by Reticulum's own `umsgpack`.
- [x] **7. Drop XPowersLib from the Heltec builds** (it is for T-Beams).
  - Checked by: build.

## P2: reliability and attack surface

- [x] **8. Backbone DNS and connects off the main loop.**
  - What: each due backbone can hold the loop up to about 27 s. Use a
    non-blocking connect and a DNS lookup that doesn't wait.
  - Checked by: host where the code allows; build; board.
- [x] **9. Telemetry's replay protection survives a reboot.**
  - What: the newest request answered per collector is in RAM only, so a
    recorded request is answered again after every restart. Keep it in NVS.
  - Checked by: native/host; QEMU for NVS.
- [x] **10. The USB host's KISS commands in firewall mode.**
  - What: a data frame from the host goes on air past the firewall, and
    single commands stop the radio or erase settings. Keep what the flasher
    and the setup tools need and refuse the rest.
  - Checked by: host where possible; build.
- [x] **11. Announce replay check.**
  - What: compare with Reticulum's random-blob check on announces and fix
    any difference. Reticulum's announce rate limit is opt-in per
    interface; match it, don't invent one.
  - Checked by: host.
- [x] **12. Link watchdog.**
  - What: `Link::start_watchdog()` is empty, so links never time out. Today
    no node destination accepts links; implement Reticulum's establishment,
    keepalive and stale timeouts anyway, so a future one can't leak.
  - Checked by: host.

## P3: build and repo health

- [x] **13. Remove tracked junk:** `crash.log`, `log.log`, `nohup.out`,
  `issue.txt`, `platformio.ini.bak`, `rnodethv3_firmware.bin`, the root
  `rttnode_firmware.zip` (gitignored, yet tracked).
- [x] **14. `-Wno-format` off;** fix what it hides in first-party code.
- [x] **15. Heltec builds without the RNode console, SD and SPIFFS**, which
  they link but cannot reach.

## P4: off Arduino (PLATFORM.md, section 3)

- [x] **16. Platform layer, first on Arduino** (what can be checked off a
  board).
  - The platform pieces are on ESP-IDF: storage (item 17: `NvsStorage.h`,
    `PosixFileSystem.h`, host-tested), cryptography and entropy (item 5:
    `Cryptography/Backend.h`); clock and log were already `OS::`.
  - Out of `RNode_Firmware.ino` with tests: the LoRa time-on-air formula
    (`LoraAirtime.h`), which was counting every frame short.
  - KISS framing stays: in rttNode builds it is now unused (item 10).
  - Moving the TX queue out of the sketch waits for a board (see Blocked).
- [x] **17. Storage on ESP-IDF:** `Preferences`/`EEPROM` → `nvs_flash`, same
  namespaces and keys; `LittleFS` → esp_littlefs and POSIX.
  - Checked by: QEMU (`tests/qemu_upgrade`, both directions); build.

## Found along the way

- [x] **18. `phone-path-silent` in `tests/host_node/run.sh` was flaky.** About
  one run in two, one scenario's phone got no path to a destination that
  was never announced; on the base branch (#7) too. The node passed the
  request on and the remote answered, but made its announce's stamp first
  (Reticulum 1.6): proof of work that at times took longer than the 15 s a
  transport keeps a path request open, so the answer was not passed back.
  The remote now makes that stamp before the scenario (`stamp_agent.py
  --stamp-silent`); 24 runs of the three scenarios it hit, all passed.

- [x] **19. A stamped path request went out after it had been answered.**
  Seen on the bench below with a phone on Bluetooth: the phone asked for a
  path, the node queued the request for a stamp (7.7 s), the answer came in
  over LoRa after 3 s and went to the phone, and at 7.7 s the stamped
  request went out on LoRa all the same. The job now checks for a path
  learnt since it was queued (`test_stamp_answered`).

## On the bench: a Heltec V4.2 in service, 2026-12-01

A V4.2 (GC1109 front end, 2 MB PSRAM) that serves as a node, on USB. Its
flash was saved first, whole and verified on the chip. The app was written
(and `boot_app0`), keeping its IDF 4.4 bootloader, NVS and LittleFS, as an
update over the air would.

- [x] Starts on ESP-IDF 6.1 under the old bootloader. Same transport identity
  and telemetry address; LoRa settings from the EEPROM image (NVS); its 12
  paths from LittleFS (the new POSIX code).
- [x] Radio: GC1109 detected, frames sent and received, no TX timeouts.
- [x] Battery reading: 3.73 V at start, then 3.79 and 3.80 V in telemetry
  while charging; the old firmware read 3.67 V an hour before. Scale
  unchanged.
- [x] Telemetry end to end: a collector's requests answered over LoRa and
  accepted by it (PSA and libsodium decrypt, verify, sign, encrypt).
- [x] Found and fixed: Transport took 25 s to start (byte-at-a-time reads
  seeking for the file size); now 2.4 s, against about 4 s before.
- [x] Found and fixed: the stamp search was slower than it could be (cloning
  a PSA hash per candidate); one call per candidate now, 32,700 tries/s.
- [x] Timings (`tests/bench_sha`): Ed25519 sign 7.5 ms (old library 39),
  verify 15 ms (63), X25519 12.5 ms (21), AES-CBC 160 B 0.36 ms, HMAC
  0.41 ms, SHA-256 one-shot 33,800/s (old 17,300/s).
- [x] WiFi (station mode, DHCP) and Bluetooth with a phone running Columba:
  MTU 517, 2M PHY, packets both ways, no drops; a path request from the
  phone passed on over LoRa with a stamp, and the answer back to the phone.
  One fragment from the phone was rejected out of the first eight packets.
- [x] Known destinations saved and loaded across a restart: after an hour
  up, the next start loaded 195 of them.
- [x] Updated to rttNode 2.0.0 (the rename) over settings stored by the build before it: no
  setup portal, same identity, same Bluetooth address, WiFi and the phone
  back, the new names in the log and mDNS.
- [ ] The NVS copy of the transport identity (read NVS back).
- Not testable on this bench: USB Ethernet, the button. USB input: the
  board takes none at all on the new platform (a write from the host times
  out), so the KISS drop (item 10) cannot be shown over USB; rttNode reads no
  USB input by design.
- Seen, not new: "No interfaces could process the outbound packet" when an
  announce heard on LoRa has no other interface to go to (this node has
  LoRa only).

## Blocked

**On a board:**
- the bench run of PR 6;
- the bench run of PR 7;
- the bench run of the items above marked board.

The rest of the move off Arduino waits for those runs, because it replaces
code only a board can check:
- the TX queue and split-frame sending out of `RNode_Firmware.ino`;
- WiFi, web server and mDNS on ESP-IDF;
- the radio on `spi_master`;
- the OLED on `esp_lcd`;
- `usb_serial_jtag`/`uart`;
- `adc_oneshot` calibrated against today's readings;
- NimBLE-Arduino → esp-nimble-cpp;
- `app_main`.

**On a decision:**
- Bluetooth pairing or IFAC on BLE, and BLE identity spoofing (a design
  choice);
- dropping the non-Heltec build environments;
- moving the old firmware binaries in `docs/firmware` and `Release/` (about
  190 MB) to GitHub Releases;
- rebasing the OTA PR 2 ("ota for now").
