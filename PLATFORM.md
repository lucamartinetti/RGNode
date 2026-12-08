# Platform: libraries, and the way off Arduino

What the `rgnode_heltec_v3`, `rgnode_heltec_v4` and `rgnode_heltec_v4_r8`
builds depend on, whether each dependency is the right one, and how to reach
plain ESP-IDF while always keeping a working firmware. Numbers come from the
V4 build's map file and from grep over the sources it compiles (about 19,700
lines of firmware plus 18,400 in `lib/microReticulum`), as of 2026-11-30.

## Where it stands (2026-12-01)

The firmware now builds on PlatformIO's espressif32 9.0.0: **Arduino-ESP32
4.0.0 on ESP-IDF 6.1.1**, GCC 15, NimBLE-Arduino 2.6.0. That replaces step 2
below (ESP-IDF 5.5 with Arduino 3.3 as a component) with one step to the
current releases, Arduino still the framework. What is known:

- **Verified in QEMU:** a node's LittleFS files, EEPROM image and NVS read
  back after the new firmware is flashed, under the new bootloader or the
  old one, and after going back (`tests/qemu_upgrade`); the battery guard's
  board code (`tests/qemu_power`, 32 checks); the whole V4 firmware starts
  as far as its setup portal (`tests/qemu_firmware`). The partition tables
  are byte for byte the same; the app still marks itself valid under
  rollback as before.
- **Not verified, needs a board:** the radio; WiFi (it does not start in
  QEMU on ESP-IDF 6: the PHY's calibration needs an ADC); Bluetooth with
  Columba and Prns under NimBLE 2.x; the battery ADC's scale, which the
  guard's thresholds depend on (`analogRead()` now goes through
  `adc_oneshot`); USB Ethernet (CherryUSB's PHY hand-over was rewritten for
  ESP-IDF 6); the task watchdog's reconfiguration.

**Cryptography (2026-12-01):** step 3 below is done, ahead of steps 1 and 2:
on ESP-IDF 6.1 the PSA API is already the only one, so there was nothing to
write twice. PSA (TF-PSA-Crypto 1.1.1 in ESP-IDF 6.1.1) does SHA-2, HMAC,
HKDF, AES-CBC and random numbers; libsodium 1.0.21 does X25519 and Ed25519;
`attermann/Crypto` is gone from the builds. The stamp searches copy hash
states with `psa_hash_clone()` (libsodium's SHA-256 state is a PSA operation
in ESP-IDF's port, so it cannot be copied as memory). TF-PSA-Crypto 1.1.2
came out on 2026-11-16; ESP-IDF does not ship it yet. MsgPack and its three
helper libraries are gone too (`Utilities/Pack.h`). Step 4 (storage) is done
as well: NVS and LittleFS through ESP-IDF (`NvsStorage.h`, `LittleFsMount.h`,
`PosixFileSystem.h`), checked against Arduino's libraries both ways in QEMU.

The rest of this document predates the move; where it says ESP-IDF 4.4 or
Arduino-ESP32 2.0.17, that was the platform until then.

## Recommendation

**First (a day): pin everything and drop what Heltec builds don't use.**
The libraries are pinned now (they were `^` ranges, and the crypto library
came from a git branch head with no commit, so whoever could push there
decided the firmware's cryptography at the next clean build); `platform =
espressif32` still floats. Drop XPowersLib (T-Beam only), the RNode console
(`Console.h`, SPIFFS, SD: unreachable on V3/V4 but linked, about 24 KiB) and,
unless wanted, the other ~25 environments with their branches in `Boards.h`,
`Power.h` and `Display.h`.

**Then, in order:** a platform layer so the core is built and tested on the
host; the build moved to ESP-IDF 5.5 with Arduino 3.3 as a component, with
settings and identity proven to survive using flash dumps in QEMU; crypto moved
to mbedTLS's PSA API plus libsodium; Arduino pieces replaced one at a time;
the component dropped; IDF 6.x last. About 7–11 weeks (section 3).

**Keep:** `lib/microReticulum` (own it outright), the in-tree SX1262 driver
(remove Arduino from it), CherryUSB, ArduinoJson for now, NimBLE in its IDF
form (esp-nimble-cpp).

**Don't:** rewrite in Rust now, swap in RadioLib, or write cryptographic
primitives by hand (`NetStamp.h` had its own SHA-256; it now uses the
library's).

**Why move.** ESP-IDF 4.4 came out in January 2022, Espressif supports a
release for [30 months](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/versions.html),
and its last release was v4.4.8 in June 2024
([releases](https://github.com/espressif/esp-idf/releases)): this firmware's
WiFi stack, lwIP, mbedTLS and Bluetooth controller get no security fixes.
Arduino-ESP32 2.0.17 and NimBLE-Arduino 1.4.3 are the last of their lines.
Arduino also blocks testing: its `WiFi` class cannot use the Ethernet that
Espressif's QEMU emulates. Size is not a reason: the Arduino wrappers are
112 KiB of a 1.55 MiB image.

## 1. Inventory

The V4 image (1,585 KiB): `lib/microReticulum` 303 KiB, `RNode_Firmware.ino`
123, WiFi blobs 256, Bluetooth 162 (NimBLE-Arduino 88), lwIP 96, Arduino
wrappers 112 (core 28, `WiFi` 26, SPIFFS 24, `WebServer` 21), mbedTLS 29
(linked for WPA anyway), CherryUSB 26, the Crypto library 15.

**Framework:** Arduino-ESP32 2.0.17 on ESP-IDF 4.4.7, via PlatformIO's
`espressif32` 6.12.0. PlatformIO's official platform stays on Arduino 2.x
([issue 1225](https://github.com/platformio/platform-espressif32/issues/1225));
Arduino 3.3.13 (IDF 5.5) and 4.0.0 (IDF 6.0, released 2026-11-19) are
[current](https://github.com/espressif/arduino-esp32/releases).

| Piece | Version | Used for | Code depending on it | Arduino-bound |
|---|---|---|---|---|
| Core (`millis`, `delay`, GPIO, `String`, `ESP.*`) | 2.0.17 | everywhere | `millis`/`micros` 104 lines in 16 files; `delay` 67/8; GPIO 209/7 (mostly other boards); `String` 89/5; `ESP.*` 27/9 | yes |
| `WiFi` | core | STA/AP, status | 54 lines / 9 files | yes |
| `WiFiClient`, `WiFiServer` | core | TCP backbones, `Remote.h` | 13 / 2 | yes, thin over lwIP |
| `WebServer`, `DNSServer` | core | portal (two routes), captive DNS; dead console | 56 / 2, 7 / 1 | yes |
| `ESPmDNS` | core | `.local` name | 8 / 2 | yes |
| `Preferences` | core | NVS namespaces `rgnode`, `pguard` | 46 / 4 | yes, thin over NVS |
| `EEPROM` | core | 1 KiB settings blob | 150 / 8 | yes; it is the NVS blob `eeprom`/`eeprom` |
| `LittleFS`, `FS` | core | identity, path table, caches | 21 / 3, behind `FileSystem.cpp` | yes, over esp_littlefs |
| `SPI` | core | SX1262 | 49 / 6 | yes |
| `Wire` | core | OLED | 9 / 2 | yes |
| `Serial` | core | KISS host link, logs | 179 / 13 | yes |
| NimBLE-Arduino | 1.4.3 | GATT peripheral (Columba, Prns) | 39 / 2, plus 8 raw `ble_*` calls | yes |
| Adafruit SSD1306, GFX, BusIO | 2.5.18, 2.0.0, 1.17.4 | OLED via two `GFXcanvas1` | 351 drawing calls in `Display.h` | yes |
| XPowersLib | 0.2.9 | nothing on Heltec | 0 | yes |
| CherryUSB (vendored, patched) | 1.6.1 | USB host, CDC-ECM | `EthernetUsb*.h` | no (IDF port) |
| ArduinoJson | 7.4.3 | path table persisted as MessagePack | 90 lines / 8 files in `lib/microReticulum` | no |
| MsgPack (+ ArxContainer, ArxTypeTraits, DebugLog) | 0.4.2, Feb 2024 | Link requests/responses | 27 lines / 3 files | optional |
| Crypto (`attermann/Crypto`, a one-commit copy of rweather's) | pinned to `984dc89` | X25519, Ed25519, AES-CBC, SHA-256/512, HMAC, HKDF, RNG | 10 wrappers in `lib/microReticulum`, `Advertise.h`, `Device.h` | partly (`RNG.cpp` calls `ESP.getEfuseMac()`) |
| `lib/microReticulum` | from upstream 0.2.4 | Reticulum transport | 28 of 58 files changed, `NetStamp.h`, `AnnounceGate.h` new | only via `#ifdef ARDUINO` in 10 files; builds on Linux |
| `sx126x.cpp` | from RNode | SX1262, V4 front end | 978 lines, 87 Arduino calls, derives from `Stream` | yes |

Direct IDF use already exists (63 lines in 7 files, lwIP sockets in 5,
`mbedtls_md` in `Device.h`), and about 3,200 firmware lines are Arduino-free
(`LxmfLite.h`, `Metrics.h`, `PowerGuard.h`, `BleColumba.h`, `BlePrns.h`,
`TelemetryResponder.h`, …).

## 2. Assessment and replacements

| Piece | Verdict | On ESP-IDF 5.5 / 6.x |
|---|---|---|
| `WiFi`, `WiFiClient`, `WiFiServer` | replace | `esp_wifi` + `esp_netif`, lwIP sockets (`TcpInterface.h` already sets socket options directly) |
| `WebServer`, `DNSServer` | replace | `esp_http_server` (two handlers, a form decoder); the DNS responder from IDF's captive-portal example |
| `ESPmDNS` | replace | the `mdns` [registry component](https://docs.espressif.com/projects/esp-idf/en/v5.0/esp32/migration-guides/release-5.x/removed-components.html) |
| `Preferences`, `EEPROM` | replace | `nvs_flash`, same namespaces and keys |
| `LittleFS`, `FS` | replace | [esp_littlefs](https://github.com/joltwallet/esp_littlefs) plus POSIX calls |
| `SPI`, GPIO | replace | `spi_master`, `gpio` ISR service, behind a radio interface |
| `Wire`, Adafruit OLED | replace | `i2c_master` and IDF's [SSD1306 driver](https://docs.espressif.com/projects/esp-idf/en/stable/api-reference/peripherals/lcd/i2c_lcd.html), plus a small 1-bit canvas with `GFXcanvas1`'s method names and font format, so `Display.h` barely changes (u8g2 would mean rewriting all 351 calls) |
| `Serial` | replace | `usb_serial_jtag` (V4), `uart` (V3) |
| `analogRead` | replace | `adc_oneshot` with calibration (see Risks) |
| NimBLE-Arduino 1.4 | replace | [esp-nimble-cpp 2.x](https://components.espressif.com/components/h2zero/esp-nimble-cpp): the same C++ classes on IDF's NimBLE host, not Arduino-bound. NimBLE-Arduino itself [won't build under IDF](https://github.com/h2zero/NimBLE-Arduino) |
| XPowersLib | drop now | — |
| CherryUSB | keep | IDF-native, active, and carries this fork's hub and memory fixes; IDF's TinyUSB is device-side. [`iot_usbh_ecm`](https://components.espressif.com/components/espressif/iot_usbh_ecm) is the fallback |
| ArduinoJson | keep for now | plain C++ (its `ARDUINO` features are optional), and it defines the on-flash path-table format. cJSON has no MessagePack |
| MsgPack | drop | only Link requests/responses use it; stale, three helper libraries. Use `LxmfLite.h`'s bounded, heap-free reader/writer, or [mpack](https://github.com/ludocode/mpack) |
| Crypto | replace | below |
| `MD5.cpp` | later | `esp_rom_md5`; a settings checksum, not security |

### Cryptography

Reticulum needs X25519, Ed25519, AES-256-CBC (AES-128 for old tokens),
HMAC-SHA256, HKDF-SHA256, SHA-256, SHA-512 and a sound random source.

| | Crypto (rweather / attermann) | mbedTLS, PSA API (IDF) | libsodium | Monocypher |
|---|---|---|---|---|
| X25519 / Ed25519 | yes / yes | yes / **no**: [EdDSA PR](https://github.com/Mbed-TLS/mbedtls/pull/5819) open since 2022 | yes / yes | yes / yes |
| AES-CBC | yes, S3 AES unit | yes, hardware | no | no |
| SHA-2, HMAC, HKDF | software | S3 hardware SHA-256/512 | software | SHA-512 only |
| Review | none known; [docs](https://rweather.github.io/arduinolibs/crypto.html) claim constant time only for ChaCha | Trusted Firmware project; fixes ship in IDF releases | [audited 2017](https://www.privateinternetaccess.com/blog/libsodium-audit-results/); constant-time design | [Cure53, 2020](https://cure53.de/pentest-report_monocypher.pdf); constant-time design |
| Maintenance | upstream idle since May 2024; fork is one commit | active; PSA is IDF 6's [only API](https://docs.espressif.com/projects/esp-idf/en/v6.0/esp32s3/migration-guides/release-6.x/6.0/security.html) | 1.0.22 (Apr 2026), [IDF component](https://components.espressif.com/components/espressif/libsodium) | 4.0.3 (Jun 2026), one file, under 50 KB |

**Use PSA for the symmetric parts and libsodium for the curves.** PSA gives
AES-CBC, SHA-2, HMAC, HKDF and random numbers on the S3's hardware, and the
same code runs on IDF 5.5 (mbedTLS 3.6) and IDF 6 (mbedTLS 4). Ed25519 is
missing from mbedTLS, so X25519 and Ed25519 come from libsodium: audited,
packaged by Espressif, and linkable by the host tests. Monocypher is a fine
second choice if size matters. Key files stay as they are (Reticulum stores
the X25519 key and the Ed25519 seed; libsodium expands the seed). libsodium is
stricter than Python Reticulum's OpenSSL on small-order points, non-canonical
signatures and all-zero shared secrets: honest peers never produce them, but
the test vectors should cover them.

While there:

- `NetStamp.h` and `Advertise.h` resume their searches from a copy of the
  library's SHA-256 state; `psa_hash_clone()` does the same with the SHA unit.
- The Crypto library's `AESEsp32.cpp` declares IDF's private `esp_aes_*`
  functions by hand around a 40-byte opaque context: it breaks silently if
  IDF changes that struct.
- `esp_random()` is only guaranteed truly random while WiFi or Bluetooth runs
  or between `bootloader_random_enable()`/`_disable()`
  ([docs](https://docs.espressif.com/projects/esp-idf/en/v5.2.8/esp32s3/api-reference/system/random.html)).
  WiFi is on by default, so first-boot keys normally get it; an identity made
  while LoRa-only does not. Key generation in the platform layer should
  guarantee it (and switch the source off before the battery ADC is read).

### The radio driver

Keep `sx126x.cpp`; give it a six-function interface (SPI transfer, GPIO
read/write, interrupt, delay, clock) and stop deriving it from `Stream`.
[RadioLib](https://github.com/jgromes/RadioLib) is well maintained, supports
the SX1262 and has an
[ESP-IDF example HAL](https://components.espressif.com/components/jgromes/radiolib/versions/7.7.1/examples/NonArduino/ESP-IDF),
but buys little: 8.0.0 (November 2026) just broke its API, and this driver
holds RNode's on-air settings, the V4 front-end detection (GC1109/KCT8103L),
PA gain tables and LNA control. Replacing it means re-proving compatibility
with RNodes on air. Reconsider only for another radio chip.

### The Reticulum core

Keep `lib/microReticulum` as this fork's own code. Upstream
[microReticulum](https://github.com/attermann/microReticulum) is past 0.5.1;
this copy started at 0.2.4 and carries the firewall, announce gate, network
stamps and many fixes. Merging upstream is no longer realistic; its fixes
are ported one by one instead (MICRORETICULUM_BUGS.md §10).
Upstream microReticulum checked up to 5dd9af9 (2026-11-10). Remove its
`library.json` ranges, route its `#ifdef ARDUINO` branches (`Log`, `OS`,
`Stream`) through the platform layer, and put crypto behind the backend above.

Rust is not worth it today. On IDF it would sit on esp-idf-svc, which is
community-maintained ("little to no paid developer time" from Espressif) and
whose repository was [archived in September 2026](https://github.com/esp-rs/esp-idf-svc)
on moving into a monorepo; Espressif's supported Rust path, esp-hal, is
bare-metal and async. The Rust Reticulums are young:
[Reticulum-rs](https://github.com/BeechatNetworkSystemsLtd/Reticulum-rs)
runs on std and tokio; [rsReticulum](https://github.com/ratspeak/rsReticulum) calls
itself experimental; [Prns](https://github.com/KenAKAFrosty/Prns) (since May
2026) has a `no_std` core and an ESP32 firmware, and speaks the BLE protocol
`BlePrns.h` implements. None has this fork's firewall, announce gate or stamp
behaviour; a port means rewriting ~20,000 lines and re-earning what
`CONTRACT_TESTS.md` records. Look at Prns again in a year.

## 3. Migration plan

Each step ends with a firmware that builds, boots and passes the bench suite.
Days are working days for one person who knows the code.

| # | Step | Days | Checked without hardware | Needs a board |
|---|---|---|---|---|
| 0 | Pin the platform (libraries are pinned); drop XPowersLib, the console, unused boards | 0.5–1 | `.pio/libdeps` versions unchanged; image smaller | one boot |
| 1 | **Platform layer**: small interfaces (clock, log, key-value store, files, entropy, radio bus, sockets), first implemented on Arduino. Move KISS framing, TX queue, CSMA, airtime, firewall settings and telemetry sampling out of `RNode_Firmware.ino` (3,600 lines, 70 functions) and `Utilities.h` | 6–10 | `tests/host`, `tests/native`; `host_node` runs the real KISS and TX queue | bench suite once |
| 2 | **ESP-IDF 5.5, Arduino 3.3 as a component**: `idf.py` and a component lock file; same partition CSVs, DIO image header, LittleFS settings; esp-nimble-cpp ([migration guide](https://github.com/h2zero/NimBLE-Arduino/blob/master/docs/1.x_to2.x_migration_guide.md)); Arduino 2→3 changes; `flash.py` and packaging | 5–8 | QEMU: boot, NVS, LittleFS, rollback marking, flash-dump test | V3, V4, V4 R8: radio, WiFi, BLE (Android, iOS), USB Ethernet, update from today's release and back |
| 3 | **Crypto** to PSA + libsodium behind `RNS::Cryptography`; RNG via `psa_generate_random()`; stamps via `psa_hash_clone()`; vectors from Python Reticulum 1.6.1 and a differential test against the old library | 4–6 | host; QEMU (SHA and AES units emulated) | timings; interop with Python Reticulum and RNodes |
| 4 | **Storage**: NVS, esp_littlefs | 2–4 | QEMU fully | smoke test |
| 5 | **Network**: esp_wifi/esp_netif, sockets, `esp_http_server`, DNS, mdns | 6–10 | QEMU on emulated Ethernet: `tests/test_portal_inputs.py`, `test_tcp_framing.py`, `host_node`, Python peers | WiFi STA/AP, captive portal on phones |
| 6 | **Peripherals**: radio on `spi_master`/`gpio`, OLED on esp_lcd, `usb_serial_jtag`/`uart`, `adc_oneshot` | 6–9 | canvas golden images on host; KISS over emulated UART/USB | LoRa against an RNode, display, battery calibration |
| 7 | **Drop Arduino**: `millis`/`delay`/`String`/`ESP.*` via the platform layer, `app_main` | 2–3 | QEMU | 24-hour soak (`tests/bench_load.py`) |
| 8 | **ESP-IDF 6.x** (6.1.1 current; PSA already in place) | 2–4 | QEMU | regression pass |

Total 34–55 days. Arduino 2.0.17 does ship IDF 4.4's libsodium, but doing
step 3 before step 2 would mean writing the symmetric code twice (mbedTLS 2.28).

**QEMU.** Espressif's QEMU emulates on the S3
[an OpenCores Ethernet MAC, UART, USB Serial/JTAG, SHA, AES, RNG, eFuse, PSRAM and SD](https://github.com/espressif/qemu/blob/esp-develop/hw/xtensa/esp32s3.c),
but no WiFi, Bluetooth, ADC, I2C or general-purpose SPI (`tests/qemu_power`
already stubs deep sleep). Once networking goes through `esp_netif`
(`CONFIG_ETH_USE_OPENETH`), the whole node minus its radio runs in QEMU
against `host_node` and Python Reticulum. Timings are not the board's.

**Flash-dump test.** Read the `nvs` and `spiffs` partitions from a board on
today's release (`esptool.py read_flash`), build a QEMU flash image from them
and the new firmware, and check that every setting, the transport identity's
hash, the stamps and the power-guard state survive. This covers most of the
risks below without touching a deployed node.

### Risks

- **IDF API changes.** `esp_task_wdt_init(WDT_TIMEOUT, true)` takes a config
  struct from 5.0; `esp_netif` replaced `tcpip_adapter`; ADC and I2C have new
  drivers; the code includes private headers (`soc/rtc_wdt.h`,
  `hal/wdt_hal.h`, `rom/rtc.h`); IDF 6 removes mbedTLS's legacy API, which
  per Espressif can add around 5% to an image.
- **Flash layout and updates.** Keep the partition tables byte for byte (V4
  `default_16MB.csv`, V3 `default_8MB.csv`; LittleFS lives in the partition
  labelled `spiffs`); OTA never rewrites them. Nodes updated over the air keep
  their IDF 4.4 bootloader. Bootloaders
  [boot newer apps by design](https://docs.espressif.com/projects/esp-idf/en/v5.5.5/esp32s3/api-guides/bootloader.html),
  but Espressif says to test with the bootloader in the field. That bootloader
  has rollback enabled, and Arduino marks the app valid before `setup()`; a
  plain IDF app must call `esp_ota_mark_app_valid_cancel_rollback()` itself,
  after a health check, or the node reverts at its next reset.
- **Settings.** No conversion: the EEPROM blob is NVS `eeprom`/`eeprom` (1,024
  bytes), Preferences use `rgnode` and `pguard`, the RNG seed is `rng`/`seed`.
  A later move to typed keys should leave the blob for rollbacks.
- **Filesystem.** Arduino 2.0.17 bundles esp_littlefs 1.14.1 (littlefs 2.9,
  disk version 2.1), matching current esp_littlefs; set
  `LITTLEFS_DISK_VERSION_2_1` and Arduino's block, cache and lookahead sizes
  explicitly. The danger: `LittleFS.begin(true, "")` formats when a mount
  fails, so a wrong label or block size would wipe the transport identity and
  the node would return with a new address. Mount with
  `format_if_mount_failed = false` until the dump test passes.
- **BLE with phones.** esp-nimble-cpp 2.x changes time units, security and
  power calls, on a different NimBLE host version. Recheck data length, 2M
  PHY, 15 ms connection events, advertising flags and the random address with
  Columba on Android and iOS, and with Prns.
- **Battery readings.** The power guard's 3.40 V / 3.55 V thresholds depend
  on `analogRead`'s scale; calibrated `adc_oneshot` reads differently.
  Calibrate against today's readings on V3, V4 and V4 R8 first.
- **RAM.** Flash has room (the V4 image fills a quarter of its slot); internal
  RAM is tight on the V3, which has no PSRAM. Carry over Arduino's sdkconfig
  choices (SPIRAM malloc, NimBLE memory in PSRAM, 1 kHz tick, core dump to
  flash, the 16 KiB loop stack) and log `ResourceMonitor`'s free internal heap
  and largest block at every step.
