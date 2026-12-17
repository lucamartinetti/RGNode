# RGNode — Reticulum Gateway Node for Heltec WiFi LoRa 32 V4 (with support for V3)

> **RGNode (Reticulum Gateway Node) is a derivative firmware, not RTNode.** It is derived from
> [RTNode](https://github.com/jrl290/RTNode-HeltecV4) by jrl290, which is itself
> derived from the [RNode firmware](https://github.com/markqvist/RNode_Firmware)
> by Mark Qvist. RGNode split from RTNode at RTNode's v1.0.54 (November 2026)
> and is developed separately; it is not made or supported by the authors of
> RTNode or RNode, so report its problems here, not to them. What has changed
> since the split is in [CHANGELOG.md](CHANGELOG.md). A node running RTNode
> 1.0.54 can be updated to RGNode and keeps its settings, address and paths.

A custom firmware for the **Heltec WiFi LoRa 32 V4** (ESP32-S3 + SX1262) that operates as a **Transport Node** — bridging a local LoRa radio network with a remote TCP/IP backbone (such as [rmap.world](https://rmap.world)) over WiFi.

This project was primarily developed with the use of AI assistance.

## Release Policy

All published firmware releases should be treated as **Beta** unless a release is explicitly called stable. In practice, that means they are lightly tested and aimed at early adopters who can validate on real hardware.

For tooling compatibility, version tags can stay numeric (for example `v1.0.30`), but user-facing release labels in docs, flash tools, and release titles should include **Beta**.

```
  Android / Sideband                                             Remote
  ┌──────────┐          ┌────────────┐                         Reticulum
  │ Sideband │◄── BT ──►│ RNode (BT) │                         Backbone
  │   App    │          └─────┬──────┘                         (rnsd /
  └──────────┘                │                                rmap.world)
                         LoRa Radio                                ▲
                              │            ┌──────────────┐  WiFi  │
                       ◄── RF mesh ──────► │   RGNode    │ ◄─TCP──┘
                              │            │Transport Node│    ▲
                        Other RNodes       └──────────────┘    │
                                                           ┌───┴───┐
                                                           │ Router│
                                                           └───────┘
```

Built on [microReticulum](https://github.com/attermann/microReticulum) (a C++ port of the [Reticulum](https://reticulum.network/) network stack) and the [RNode firmware](https://github.com/markqvist/RNode_Firmware) by Mark Qvist.

## Features

- **Bidirectional LoRa ↔ TCP bridging** — local LoRa mesh nodes can reach the global Reticulum backbone and vice versa
- **Web-based configuration portal** — WiFi SSID/password, backbone host/port, LoRa parameters, all configurable via captive portal
- **OLED status display** — real-time status indicators for LoRa, WiFi, WAN (backbone), LAN (local TCP), plus IP address, port, and airtime
- **Optional local TCP server** — serve local devices on your WiFi in addition to the backbone connection
- **Automatic reconnection** — WiFi and TCP connections recover from drops with exponential backoff
- **Battery guard for solar nodes** — sleeps when the battery runs low or after brownouts in a row, instead of restarting all night, and wakes on a timer to look again ([POWER_GUARD.md](POWER_GUARD.md))
- **ESP32 memory-optimized** — table sizes, timeouts, and caching tuned for the constrained MCU environment
- **Dual board support** — supports both Heltec V3 (8MB flash) and V4 (16MB flash, 2MB PSRAM) with automatic board and PSRAM detection
- **Telemetry over LXMF (optional)** — battery, uptime, airtime and traffic, sent on request to the LXMF addresses you list, and collected for Prometheus by `tools/rgnode_telemetry.py` ([TELEMETRY.md](TELEMETRY.md))
- **Telemetry and updates over a link** — the node's LXMF address also takes its messages over a Reticulum link, as LXMF's direct delivery sends them, and answers on the link, which needs no route from the node back to whoever asks ([LXMF_LINKS.md](LXMF_LINKS.md))
- **Firmware updates over LXMF (optional, V4)** — a signed update sent to the node in small pieces, also over LoRa, started on trial and given up for the old firmware unless it is confirmed ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md))
- **Settings and a restart from the updater (V4, with firmware updates on)** — the address that may send a node firmware may also read its settings, change them and restart it; a change runs on trial, and the node puts the old values back by itself unless the change is confirmed, so one that cuts the node off undoes itself ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "Settings and a restart")
- **Airtime limit for traffic passing through** — frames passed on between two nodes more than one hop away wait while the node's LoRa airtime over the last hour is at the limit (10% unless set); its own frames, and those of its neighbours and clients, never do ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §11)
- **Network stamps required** — announces and path requests without a strong enough stamp are dropped, as Reticulum 1.6.2 drops them; the node's own announces and path requests carry one ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §5 and §8)
- **Announce rate limiting** — a destination's announces are passed on as a Reticulum transport node passes them: after six sooner than an hour apart, about one an hour; its path is still updated and path requests are still answered ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §13)
- **Says what it is** — implementation `RGNode` and its version, in interface discovery announces and to the backbone it connects to, as Reticulum 1.6 nodes do ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §5 and §14)

## Hardware

This firmware was designed for the **Heltec WiFi LoRa 32 V4**. This board was chosen for its 2MB PSRAM and LoRa capabilities. While the V3 is supported, it uses the ESP32-S3FN8 which has **no PSRAM**. The firmware **detects PSRAM at runtime** and allocates the TLSF memory pool from SPIRAM when available, falling back to internal SRAM (~170 KB) on boards without PSRAM.

| Component | Heltec V3 | Heltec V4 |
|-----------|-----------|----------|
| **MCU** | ESP32-S3 (ESP32-S3FN8) | ESP32-S3 (ESP32-S3FH4R2) |
| **Flash** | 8 MB | 16 MB |
| **PSRAM** | None | 2 MB (QSPI) |
| **Radio** | SX1262 | SX1262 + PA (see below) |
| **TX Power** | Up to 22 dBm | Up to 28 dBm |
| **Display** | SSD1306 OLED 128×64 | SSD1306 OLED 128×64 |
| **WiFi** | 2.4 GHz 802.11 b/g/n | 2.4 GHz 802.11 b/g/n |
| **USB** | Native USB CDC | Native USB CDC |

The Heltec V4 has two board revisions that use different front-end modules. The firmware auto-detects the FEM type at boot:

| Revision | PA | TX control | RX control |
|----------|----|-----------|------------|
| V4.2 | GC1109 | CSD + CPS (CTX driven by DIO2) | CSD low |
| V4.3 | KCT8103L | CSD + CTX (CPS driven by DIO2) | CSD + CTX low |

A single `rgnode_heltec_v4` binary runs correctly on both revisions.

#### V4 R8 (8 MB PSRAM)

Heltec also makes the V4 with an **ESP32-S3R8** (8 MB *octal* PSRAM). Its PSRAM
needs a different driver, and it takes GPIO33–37, so Heltec moved the OLED power
switch (Vext) to GPIO40 and the LED to GPIO46 and dropped the battery divider's
control pin. The **`rgnode_heltec_v4_r8`** build has both. So far it has run on
one R8 (October 2026), where WiFi, the setup portal, Bluetooth, the firewall and
LAN contract tests, and LoRa round trips to a second RTNode all passed
(`CONTRACT_TESTS.md`). Its range has not been measured.

Every R8 has the V4.3's KCT8103L front end, but its CSD reads low at boot like a
V4.2's, so the R8 build does not detect the front end: it always uses the
KCT8103L once its octal PSRAM is running. The v1.0.51 R8 build did detect, took
the R8 for a V4.2 and left the KCT8103L's TX path unselected, so expect less
range from it; v1.0.52 fixes this.

- The standard V4 build also runs on an R8, without its PSRAM: no Bluetooth,
  smaller tables, and probably a blank screen.
- The R8 build on a 2 MB V4 (flashed by mistake) boots without PSRAM and keeps
  the V4 pins; flash the standard build again to get the PSRAM back.
- Both flashers pick the R8 build when they detect 8 MB of PSRAM (from
  v1.0.52; v1.0.51's offered it as an opt-in). The web flasher has a box to use
  the standard V4 build instead, and `flash.py` takes `--board v4`.

## Quick Start

### Option A: Web Flasher (easiest — no tools required)

RGNode's web flasher is at **https://lucamartinetti.github.io/RGNode/** (from 2.0.0). RTNode's web flasher (jrl290.github.io/RTNode-HeltecV4) installs RTNode, not RGNode.

Open it in Chrome or Edge, connect your node via USB, and follow the two-step flow:

1. **Detect** — click *Detect* and select your device from the browser's serial port picker. The flasher identifies the board (V3 or V4) automatically using PSRAM detection.
2. **Flash** — choose *Update firmware* (app only, settings preserved) or *Full install* (erases everything — use for first-time installs), then click *Flash Firmware*.

The web flasher presents all published firmware versions as **Beta** so the light-testing status is visible at selection time.

> Web Serial requires **Chrome 89+** or **Microsoft Edge**. Firefox and Safari are not supported.  
> On Linux, add your user to the `dialout` group first: `sudo usermod -a -G dialout $USER` (then log out and back in).

### Option B: flash.py (Python CLI)

The easiest way to flash from the command line. You only need Python 3 and a USB cable.

```bash
# Clone this repo (or download just flash.py + the firmware binary)
git clone https://github.com/lucamartinetti/RGNode.git
cd RGNode

# Download the latest Beta firmware from GitHub Releases and flash
# (auto-detects V3 vs V4 from flash size)
python flash.py

# Optional: use your machine's installed esptool instead of the bundled copy
python flash.py --use-system-esptool

# Or specify board explicitly
python flash.py --board v3
python flash.py --board v4
python flash.py --board v4-r8   # V4 with 8 MB PSRAM (chosen automatically on an R8)

# Or flash a local binary
python flash.py --file rgnode_heltec_v4.bin
```

By default, `flash.py` uses the bundled `Release/esptool/esptool.py` for reproducible flashing and labels fetched GitHub firmware as **Beta**. Only use `--use-system-esptool` if you explicitly want to override that with a host-installed esptool.

The flash utility auto-detects whether a V3 or V4 is connected by querying the flash size (8MB = V3, 16MB = V4). You can override with `--board v3` or `--board v4`. It will list all available serial ports and prompt you to choose one. If no ports are detected, you may need to hold the **BOOT** button while pressing **RESET** to enter download mode.

### Option C: Build from Source (PlatformIO)

For development or customization:

```bash
# Prerequisites: PlatformIO installed (VS Code extension or CLI)

git clone https://github.com/lucamartinetti/RGNode.git
cd RGNode

# Build for V4
pio run -e rgnode_heltec_v4

# Build for V3
pio run -e rgnode_heltec_v3

# Build for V4 R8 (8 MB octal PSRAM)
pio run -e rgnode_heltec_v4_r8

# Flash (via PlatformIO)
pio run -e rgnode_heltec_v4 -t upload

# Or create a merged binary and flash with the utility
python flash.py --merge-only    # creates merged firmware bin
python flash.py                 # flash it (auto-detects board)

# Monitor serial output (optional)
pio device monitor -e rgnode_heltec_v4
```

### Option D: Manual esptool Flash

If you have the merged binary (`rgnode_heltec_v4.bin`), you can flash it with a single esptool command:

```bash
esptool.py --chip esp32s3 --port /dev/ttyACM0 --baud 921600 \
  write_flash -z --flash_mode qio --flash_freq 80m --flash_size 16MB \
  0x0 rgnode_heltec_v4.bin
```

Replace `/dev/ttyACM0` with your serial port (`/dev/cu.usbmodem*` on macOS, `COM3` on Windows).

On first boot (or if no configuration is found), the device automatically enters the **Configuration Portal**.

## Configuration Portal

### Entering Config Mode

The config portal activates automatically on:
- **First boot** — when no saved configuration exists
- **Button hold >5 seconds** — hold the PRG button for 5+ seconds, the device reboots into config mode

When active, the device creates a WiFi access point named **`RGNode-Setup`**. It is an open network unless [Setup Access](#-setup-access) says otherwise: then it asks for a passphrase, either one the node made, which is on the display, or your own. A captive portal should appear automatically when you connect; if not, browse to `http://10.0.0.1`.

### Config Page Options

The web form's sections include:

#### 📶 IP Network
| Field | Description |
|-------|-------------|
| **Ethernet (USB adapter, experimental)** | V4 only. Enable/Disable, **disabled by default**. A USB Ethernet adapter that speaks CDC-ECM, on the USB-C port, carries the TCP backbones and the local TCP server, as WiFi does, with WiFi on or off. The board can't power the adapter: use one with a charging port, which powers both (or feed 5 V into the header, JP4 pin 2). While the adapter is in use USB serial is off until the next restart, and the log goes to the TX pin (GPIO43, 115200 baud); with a computer on the USB port at power-up the port stays USB serial. Takes effect after a restart |
| **WiFi** | Enable/Disable |
| **SSID** | Your WiFi network name |
| **Password** | WiFi password |

#### 🌐 TCP Backbone
| Field | Description |
|-------|-------------|
| **Mode** | `Disabled` or `Client (connect to backbone)` |
| **Backbone Host** | IP address or hostname of backbone server (e.g. `rmap.world`) |
| **Backbone Port** | TCP port (default: `4242`) |

#### 📡 Local TCP Server (optional)
| Field | Description |
|-------|-------------|
| **Local TCP Server** | Enable/Disable — runs a TCP server on your WiFi for local Reticulum nodes to connect |
| **TCP Port** | Port to listen on (default: `4242`) |

#### 📱 Bluetooth (V4)
| Field | Description |
|-------|-------------|
| **Bluetooth Peers** | Enable/Disable — lets phones running [Columba](https://github.com/torlando-tech/columba), and Prns nodes, join the local network over Bluetooth LE, up to four at a time. **Enabled by default.** Bluetooth peers are LAN-side, trusted like LoRa; takes effect after a restart and uses about 70 KB of memory while on. Needs the board's PSRAM: on V4 boards with 8 MB octal PSRAM, whose PSRAM this build does not start yet, Bluetooth stays off and the page says so |

Bluetooth peers speak one of two protocols, both other projects' work: the native protocol of [Prns](https://github.com/KenAKAFrosty/Prns), by The Prns Authors, which Prns nodes and Retichat phones use ([`BlePrns.h`](BlePrns.h)), and the protocol of [ble-reticulum](https://github.com/torlando-tech/ble-reticulum), by torlando-tech, which Columba phones use ([`BleColumba.h`](BleColumba.h)). See [License](#license).

#### 🔋 Battery Guard
| Field | Description |
|-------|-------------|
| **Battery Guard** | Enable/Disable. **Enabled by default**; without a battery it only pauses after brownouts in a row |
| **Sleep below** | `3.40` V — sleeps once the battery stays below this for a minute |
| **Wake above** | `3.55` V — after a sleep, a power-on or a brownout, starts only above this |
| **Look every** | `30` minutes — how often a sleeping node wakes to look at the battery |

After two brownout restarts in a row the node also pauses, 5 minutes at first, up to an hour. PRG wakes it at any time. See [POWER_GUARD.md](POWER_GUARD.md).

#### 📻 LoRa Radio
| Field | Description |
|-------|-------------|
| **Frequency** | e.g. `867.200` MHz — must match your other RNodes |
| **Bandwidth** | 7.8 kHz – 500 kHz (typically `125 kHz`) |
| **Spreading Factor** | SF6 – SF12 (typically `SF7` for backbone, `SF10` for long range) |
| **Coding Rate** | 4/5 – 4/8 |
| **TX Power** | 2 – 28 dBm |
| **15s limit / 1hr limit (%)** | 0 – 25: transmitting pauses while the LoRa airtime over the last 15 seconds or hour is at this. 0 = off |
| **Traffic passing through, 1hr limit (%)** | 0 – 25, default 10: frames passed on between two nodes more than one hop away wait while the airtime over the last hour is at this; the node's own frames, and those to or from its neighbours and clients, do not. 0 = off. See [RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §11 |

#### 📍 Device Advertisement
Optional: announce this node and its parameters on the Reticulum network so external maps such as [rmap.world](https://rmap.world) can automatically place a pin for it. **Disabled by default** — only enable if you want this node to be publicly listed.

When enabled, the firmware periodically (~every 6 hours, matching the Reticulum default) emits an interface-discovery announce as described in the [Reticulum manual](https://reticulum.network/manual/interfaces.html). The announce is sent on the destination `rnstransport.discovery.interface` and contains:

- Interface type (`RNodeInterface`) and the node's transport-identity hash
- Discovery name (`RGNode-<short-hash>`)
- Latitude, longitude and height (decimal degrees / metres)
- Operating LoRa parameters (frequency, bandwidth, spreading factor, coding rate)
- Implementation (`RGNode`), version, and the stamp costs the node asks of announces and path requests, as Reticulum 1.6 sends them
- IFAC network name and key — only when **Publish Network Access (IFAC)** is set to Yes (default No), as in Reticulum's `publish_ifac`

The payload is sealed with a proof-of-work stamp (value 16, Reticulum's `DEFAULT_STAMP_VALUE`) made over the infohash itself, as Reticulum 1.6.2 makes it; 1.6.1 takes it too, while 1.6.0 and earlier look for a stamp made after 20 rounds of HKDF and do not show the node. It is worked in short slices so the node keeps running meanwhile; the stamp is cached so the proof-of-work only re-runs when the advertised parameters change.

| Field | Description |
|-------|-------------|
| **Advertise Device** | Enable/Disable advertising this node's parameters |
| **Latitude** | GPS latitude in decimal degrees (e.g. `37.774929`). North positive, South negative. Leave blank to omit |
| **Longitude** | GPS longitude in decimal degrees (e.g. `-122.419416`). East positive, West negative. Leave blank to omit |
| **Use Browser Location** | Button that fills the latitude/longitude fields from the browser's geolocation service (requires user permission; some browsers block it on plain HTTP origins) |
| **Randomize Offset** | When enabled, the *advertised* coordinates are shifted by a deterministic per-device offset of approximately half a kilometre (about half a mile) for privacy. The exact stored coordinates are not changed, and the offset is stable across announces so the pin doesn't move around |
| **Publish Network Access (IFAC)** | Include the IFAC network name and passphrase in the advertisement. Default **No**: anyone who hears the advertisement could then join the IFAC-protected network |

#### 📈 Telemetry (LXMF)
Optional: let a collector ask this node how it is doing (battery, uptime, airtime, traffic and more) over the Reticulum network itself, so that it also works for a node that has LoRa and nothing else. **Disabled by default.** [TELEMETRY.md](TELEMETRY.md) describes it, with the list of values and the collector that serves them to Prometheus.

| Field | Description |
|-------|-------------|
| **Telemetry** | Enable/Disable. Enabled, the node has an LXMF address and announces it |
| **Requester 1–4** | The LXMF addresses that may ask, 32 hex digits each (`tools/rgnode_telemetry.py address` prints the collector's). The node answers nobody else. With none listed, telemetry does not start |
| **Announce the telemetry address every** | 1 to 24 hours (default 2) |
| **Telemetry Address** | Shown, not set: this node's LXMF address, to give to the collector. Available after the first normal boot |

#### 📦 Firmware updates (LXMF) (V4)
Optional: let an updater send this node a new firmware over the Reticulum network itself, also to a node that has LoRa and nothing else. The node takes only firmware signed by a release key listed here, runs it on trial, and goes back to the firmware before by itself unless the updater confirms it. **Disabled by default.** [FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md) describes it, with the tools that make an update and send it.

| Field | Description |
|-------|-------------|
| **Firmware updates** | Enable/Disable. Enabled, with an updater and a key listed, the node takes updates at its LXMF address (the Telemetry Address above) |
| **Updater 1–2** | The LXMF addresses that may send an update, 32 hex digits each (`tools/rgnode_update.py address` prints an updater's). The node answers nobody else |
| **Release key 1–2** | The public keys an update's manifest may be signed with, 64 hex digits each (`tools/rgnode_bundle.py pubkey` prints one). The second is for a spare key |

An updater listed here may also read and change the node's other settings, and restart it (`tools/rgnode_update.py settings`, `set`, `reboot`). A change runs on trial: unless the updater confirms it, the old values come back by themselves. The three fields above are not among the settings it can change: they are set on this page only.

#### 🔑 Setup Access
Who can join the setup WiFi. Anyone who joins it can read and change every setting on the page, so on a node that others can reach, give it a passphrase. The network is then protected with WPA2, which also keeps what you type into the page private on the air. The page itself has no sign-in: joining the network is the sign-in.

| Choice | What the setup WiFi asks for |
|--------|------------------------------|
| **Open** | Nothing: anyone nearby can join. The default, and what a node set up before this choice existed has |
| **A new passphrase each time** | Twelve letters and digits the node makes anew each time setup starts. The display shows them in three groups of four (typed without spaces), with a QR code a phone's camera joins the network from. Reading it takes being at the node |
| **A passphrase of my own** | 8 to 32 characters you choose. The display does not show it. The page never shows it either: leave the field empty to keep the saved one |

The choice takes effect the next time setup starts. The node also writes how to join to its USB serial console (115200 baud) when setup starts: the network's name, and a passphrase it made. Typing `?` there while setup is open writes the passphrase in use, also one of your own. That is the way in for a node with no display, or one that is too far gone to read, and for a forgotten passphrase; whoever can plug into the node could rewrite its firmware anyway. Connect the console first and then start setup: opening the port restarts many boards, and a setup started with the button does not come back after a restart.

The node never opens the network in place of one with a passphrase. Should a saved passphrase of your own be damaged, it makes one instead. Should the access point not start with its passphrase, no setup page is served: the node says so on the display and the console and restarts.

The setup page is plain HTTP on a network only the node and you are on. With an open network, what you save, a WiFi password included, crosses the air unencrypted; with a passphrase it does not.

After saving, the device reboots with the new configuration applied.

## OLED Display Layout

The 128×64 OLED is split into two panels:

### Left Panel — Status Indicators (64×64)

```
 ● LORA  ● BLE   ← radio online; BLE filled = a Bluetooth peer connected (V4)
 ○ wifi  ● ETH   ← unfilled circle = WiFi disconnected; ETH filled = wired address (V4)
 ● WAN           ← filled = backbone TCP connected
 ● LAN           ← filled = local TCP client connected
 ────────────────
 Air:0.3%        ← current LoRa airtime
 ▓▓▓▓▓ |||||||   ← battery, signal quality
```

- **Filled circle (●)** = active/connected
- **Unfilled circle (○)** = inactive/disconnected
- Labels are UPPERCASE when active, lowercase when inactive (except LAN which is always uppercase)
- **BLE** sits beside LORA on the V4: `ble` with an unfilled circle while Bluetooth waits for a peer, `BLE` filled once a Columba phone or Prns node is connected. **Hidden** when Bluetooth is disabled in configuration, or cannot run (no PSRAM)
- **ETH** sits beside WIFI, under BLE, on the V4: `eth` with an unfilled circle while the USB port hosts the Ethernet adapter but has no wired address yet, `ETH` filled once DHCP has given one. **Hidden** when Ethernet is disabled in configuration, or the port stayed USB serial because a computer was on it at power-up
- **LAN row is hidden** when the Local TCP Server is disabled in configuration — the remaining layout stays in place

### Right Panel — Device Info (64×64)

```
 ▓▓  RGNode    ▓▓  ← title bar (inverted)
 867.200MHz       ← LoRa frequency
 SF7 125k         ← spreading factor & bandwidth
 ────────────────  ← separator
 192.168.1.42     ← WiFi IP address (or "No WiFi")
 Port:4242        ← Local TCP server port
 ────────────────  ← separator
```

- **Port** shows the Local TCP server port (the port local nodes connect to), not the backbone port
- **Port line is hidden** when the Local TCP Server is disabled

## Interface Modes

Every interface runs in `MODE_FULL`; what separates the two sides is the
firewall ([CORE_PRINCIPLES.md](CORE_PRINCIPLES.md),
[FIREWALL_ADDRESSES.md](FIREWALL_ADDRESSES.md)):

- **LAN** — LoRa, the optional local TCP server and Bluetooth peers. Trusted:
  their traffic passes freely across every interface, and every address it
  mentions is whitelisted so the replies can come back.
- **WAN** — the TCP backbone connections. Every packet is checked at
  reception, before it touches any table: it passes only if it carries a
  whitelisted address, belongs to a link in the link table or to one that
  ends at this node, or is a proof for a packet this node forwarded. Unsolicited backbone announces never
  reach the LAN.

[CONTRACT_TESTS.md](CONTRACT_TESTS.md) tests both sides on the bench.

### LoRa Interface

Announces are forwarded in both directions, and Transport's own path-probe
packets are transmitted. A destination that announces more often than once
an hour is passed on about once an hour after its first six, on every
interface ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §13).

### TCP Backbone Interface

Filtered at reception as above, so thousands of backbone destinations never
reach the path table. Only registered when WiFi is enabled and a backbone
is configured.

Some backbones block a public IP address after repeated short connections.
RGNode counts sessions shorter than 25 seconds for each backbone IP address.
After four such sessions, RGNode waits 12 hours before it tries that address
again. During the wait it looks up the backbone's name about every 10
minutes, and connects if the name leads to another address. A stable
connection resets the retry delay. The count resets only after 12 hours
without a short session.

RGNode saves the counts in non-volatile storage (NVS). The timer uses the
running time that Reticulum saves. Time with the power off does not count.
A session that a restart cuts short counts too, but not one that a power loss
cuts short.

### Optional Local TCP Server

When both WiFi and the local TCP server are enabled, a TCP server on the WiFi network allows local Reticulum nodes to connect. Announces are forwarded freely to and from local TCP clients (matching standard Reticulum transport node behaviour). Also registered as a local-client interface so Transport forwards announces, link packets, and proofs to connected clients.

Local TCP clients should be endpoint clients, not transport routers. If an application such as Meshchat is configured with Reticulum transport mode enabled, it can relay WAN-scale traffic into RGNode through the LAN side, even when RGNode's own WAN/backbone interface is disabled. That defeats the firewall model and can fill routing/cache state from the trusted side. Disable transport mode on Meshchat/Reticulum clients connected to the Local TCP Server unless you are intentionally testing bounded LAN-side transport behavior.

**Implementation details:**
- Each TCP interface must have a **unique name** to produce a unique interface hash — the backbone uses `"TcpInterface"` and the local server uses `"LocalTcpInterface"`. Without distinct names, both interfaces produce the same hash, causing the interface map lookup to fail when routing packets.
- TCP interfaces are configured with a **10 Mbps bitrate**, which causes Reticulum's Transport to prefer TCP paths over LoRa paths (typically ~1–10 kbps) when both are available for the same destination.
- When the Local TCP Server is disabled, its status indicator (LAN) and port number are hidden from the OLED display.

## Routing & Memory Customizations

The ESP32-S3 has limited RAM compared to a desktop Reticulum node. Several customizations were made to the microReticulum library to operate reliably within these constraints:

### Table Size Limits

| Table | Default (Desktop) | RGNode | Rationale |
|-------|-------------------|-----------|-----------|
| Path table (`_destination_table`) | Unbounded | **24 entries**; **512** with the Reticulum heap in PSRAM (V4) | Prevents unbounded growth. When full, the destination longest unheard and unused, weighted by the square of its hops, goes first; announces from more than 4 hops away on LoRa are not taken unless asked for ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §10) |
| Hash list (`_hashlist`) | 1,000,000 | **100** | Packet dedup list; small is fine for low-throughput LoRa |
| Path request tags (`_max_pr_tags`) | 32,000 | **32** | Pending path requests rarely exceed a few dozen |
| Answers to path requests a destination keeps (`PR_RESPONSES_MAX`) | Unbounded | **8** | Kept until the destination next announces, which can be hours after a burst of requests ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §7) |
| Known destinations | 100 | **24** | Identity cache; rarely need more on a transport node |
| Max queued announces | 16 | **4** | Outbound announce queue; LoRa is slow, no point queuing many |
| Max receipts | 1,024 | **20** | Packet receipt tracking |
| Links to the node's LXMF address | Unbounded | **3**, and link requests answered four at once, then one a minute | A link request costs a key agreement, a signature and a proof on the air before the node can know who asks ([LXMF_LINKS.md](LXMF_LINKS.md)) |

### Timeout Reductions

| Setting | Default | RGNode | Rationale |
|---------|---------|-----------|-----------|
| Destination timeout | 7 days | **1 day** | Free memory faster; stale paths re-resolve automatically |
| Pathfinder expiry | 7 days | **1 day** | Same as above |
| AP path time | 24 hours | **6 hours** | AP paths go stale faster in mesh environments |
| Roaming path time | 6 hours | **1 hour** | Mobile nodes change paths frequently |
| Table cull interval | 5 seconds | **60 seconds** | Less CPU overhead on culling |
| Job/Clean/Persist intervals | 5m/15m/12h | **60s/60s/60s** | More frequent housekeeping for MCU stability |

### Selective Backbone Caching

The most critical optimization: **backbone announces are not stored in the path table by default**. A backbone like `rmap.world` may advertise hundreds of destinations. Storing them all would evict every local LoRa path.

Instead:
1. Backbone announces are received and their packets cached to flash storage
2. When a local LoRa node requests a path, the transport node checks its cache and responds directly
3. Only **specifically requested** paths get a path table entry
4. Path table culling prioritizes evicting backbone entries over local ones

### Default Route Forwarding

When a transport-addressed packet arrives from LoRa but the transport node has no path table entry for it, the firmware:
1. Strips the transport headers (converts `HEADER_2` → `HEADER_1/BROADCAST`)
2. Forwards the raw packet to the backbone interface
3. Creates reverse-table entries so proofs can route back to the sender

This acts as a **default route** — any packet the transport node can't route locally gets forwarded to the backbone.

### Cached Packet Unpacking Fix

The original microReticulum `get_cached_packet()` function called `update_hash()` after deserializing cached packets from flash. However, `update_hash()` only computes the packet hash — it does **not** parse the raw bytes into fields like `destination_hash`, `data`, `flags`, etc.

This was changed to call `unpack()` instead, which parses all packet fields AND computes the hash. Without this fix, path responses contained empty destination hashes and were silently dropped by LoRa nodes.

> **Note:** `unpack()` only parses the plaintext routing envelope (destination hash, flags, hops, transport headers). It does not decrypt the end-to-end encrypted payload. Every Reticulum transport node performs equivalent header parsing during normal routing — this is standard behavior, not a security concern.

### Path Table Update Fix

The C++ `std::map::insert()` method silently does nothing when a key already exists — unlike Python's `dict[key] = value` which replaces. The original microReticulum code used `insert()` to update path table entries, meaning stale LoRa paths were never replaced by newer TCP paths (or vice versa).

This was fixed by calling `erase()` before `insert()`, ensuring updated path entries always replace stale ones. Without this fix, the transport node would continue routing packets via an old interface even after a better path was learned.

### Interface Name Uniqueness

Each RNS interface must have a **unique name** because the name is hashed to produce the interface identifier used in path table lookups. If two interfaces share the same name, they produce the same hash, and `std::map` can only store one — causing the Transport layer to fail to resolve the correct outbound interface for packets.

The TcpInterface constructor accepts an explicit `name` parameter: the backbone uses `"TcpInterface"` and the local server uses `"LocalTcpInterface"`.

## Connecting to the Backbone

### Example: Connect to rmap.world

In the configuration portal:
1. Set WiFi SSID and password
2. Set TCP Backbone Mode to **Client**
3. Set Backbone Host to `rmap.world`
4. Set Backbone Port to `4242`
5. Save and reboot

### Example: Local rnsd Server

On your server, configure `rnsd` with a TCP Server Interface in `~/.reticulum/config`:

```ini
[interfaces]
  [[TCP Server Interface]]
    type = TCPServerInterface
    listen_host = 0.0.0.0
    listen_port = 4242
```

Then configure the transport node as a **Client** pointing to your server's IP.

### Example: rnsd Connects to Transport Node

On your server, configure `rnsd` with a TCP Client Interface:

```ini
[interfaces]
  [[TCP Client to Transport Node]]
    type = TCPClientInterface
    target_host = <transport-node-ip>
    target_port = 4242
```

Set the transport node's **Local TCP Server** to **Enabled** (port 4242).

## Architecture

### Key Files

| File | Purpose |
|------|---------|
| `RNode_Firmware.ino` | Main firmware — transport mode initialization, interface setup, button handling |
| `FirewallMode.h` | Transport node state struct, EEPROM load/save, configuration defaults |
| `FirewallConfig.h` | Web-based captive portal for configuration |
| `TcpInterface.h` | TCP interface for both backbone and local server (implements `RNS::InterfaceImpl`) with HDLC framing, unique naming, and 10 Mbps bitrate |
| `Display.h` | OLED display layout — transport node status page |
| `flash.py` | Python CLI flash utility — list serial ports, download from GitHub, merge & flash firmware |
| `docs/index.html` | Browser-based web flasher — auto-detects board, two-step Detect + Flash UI, no Python required |
| `Boards.h` | Board variant definitions for V3 and V4 |
| `platformio.ini` | Build targets: `rgnode_heltec_v3`, `rgnode_heltec_v4`, and `rgnode_heltec_v4-local` |

### Library Patches

The firmware depends on [microReticulum](https://github.com/attermann/microReticulum) `0.2.4`, automatically fetched by PlatformIO on first build. After the first build, the library sources under `.pio/libdeps/rgnode_heltec_v4/microReticulum/src/` need the patches described in "Routing & Memory Customizations" above. Key files modified:

| File | Changes |
|------|---------|
| `Transport.cpp` | Selective caching, default route forwarding, transport-aware culling, `get_cached_packet()` unpack fix, path table `erase()+insert()` fix, memory limits |
| `Transport.h` | `MODE_BACKBONE`, `PacketEntry`, `Callbacks`, `cull_path_table()`, configurable table sizes |
| `Identity.cpp` | `_known_destinations_maxsize` = 24, `cull_known_destinations()` |
| `Type.h` | `MODE_BACKBONE` = 0x20, reduced `MAX_QUEUED_ANNOUNCES`, `MAX_RECEIPTS`, shorter timeouts |

### Tests

None of these needs a board; CI runs them on every pull request and push to
main (`.github/workflows/tests.yml`). The QEMU ones need Espressif's QEMU
(`qemu-esp-xtensa`, or `--qemu`).

| Run | What it checks |
|-----|----------------|
| `tests/host/run.sh` | The Reticulum stack (`lib/microReticulum`) built on Linux with AddressSanitizer and UndefinedBehaviorSanitizer: a node with fake LoRa and backbone interfaces, the firewall, the tables' limits, packets that used to crash it. Fetches the libraries at pinned commits first. |
| `tests/fuzz/run.sh` | libFuzzer (clang) on what a node does with any frame from the air or a backbone, set up as a board is, on what comes over a link to the node's LXMF address, on the LXMF reader, and on the files a node reads back at boot (path table, cached announces, known destinations). Starts from valid packets and files; inputs that once crashed it stay in `tests/fuzz/regressions/`. |
| `tests/native/run.sh` | Code with no library behind it: LXMF and telemetry encoding, the battery guard's decisions, the announce gate, the portal's rules, reconnect backoff. |
| `tests/collector_checks.py` | The telemetry collector. |
| `tests/power_sim/run.sh`, `tests/qemu_power/run.sh` | The battery guard on a simulated solar node, and its board code on Espressif's QEMU (POWER_GUARD.md). |
| `tests/qemu_upgrade/run.sh` | In QEMU: a node's files, settings and identity carry over from the previous ESP32 platform to this one, and back, and between Arduino's storage libraries and the firmware's own (ESP-IDF). |
| `tests/qemu_crypto/run.sh` | In QEMU: the stack's cryptography on the board's own libraries (ESP-IDF's PSA Crypto on the SHA and AES units, libsodium) against Reticulum's results. |
| `tests/qemu_firmware/run.sh` | In QEMU: the whole V4 firmware (`rgnode_heltec_v4_emu`) starts as far as its setup portal. |
| `tests/qemu_portal_access/run.sh` | In QEMU: the setup WiFi's choice saved and read back through the node's storage, its passphrase from the chip's random numbers and the display that shows it, with the QR code read back by a decoder (zxing-cpp). The access point itself is not covered: QEMU has no WiFi. |
| `tests/host_node/run.sh` | RGNode's transport against Python Reticulum on a host (CONTRACT_TESTS.md). |

The `tests/bench_*.py` scripts need boards.

### Memory Usage (typical, V4)

| Resource | Used | Available |
|----------|------|----------|
| RAM | ~21.2% | 320 KB |
| Flash | ~19.3% | 16 MB |
| PSRAM | Dynamic | 2 MB |

## License

This project is licensed under the **GNU General Public License v3.0** — see [LICENSE](LICENSE) for details.

Two files implement other projects' Bluetooth LE protocols and keep those projects' licenses, which GPL-3.0 allows:
- [`BlePrns.h`](BlePrns.h) — the native protocol of [Prns](https://github.com/KenAKAFrosty/Prns), the work of The Prns Authors (MIT OR Apache-2.0, see [licenses/Prns-LICENSE-MIT](licenses/Prns-LICENSE-MIT) and [licenses/Prns-LICENSE-APACHE](licenses/Prns-LICENSE-APACHE)).
- [`BleColumba.h`](BleColumba.h) — the protocol of [ble-reticulum](https://github.com/torlando-tech/ble-reticulum) by torlando-tech (MIT, see [licenses/ble-reticulum-LICENSE](licenses/ble-reticulum-LICENSE)), as [Columba](https://github.com/torlando-tech/columba) speaks it. RGNode also follows Columba's 15-second keepalive; no Columba code is used.

Based on:
- [RTNode](https://github.com/jrl290/RTNode-HeltecV4) by jrl290 (GPL-3.0), from which RGNode split at
  RTNode's v1.0.54; the changes since are listed in [CHANGELOG.md](CHANGELOG.md)
- [RNode Firmware](https://github.com/markqvist/RNode_Firmware) by Mark Qvist (GPL-3.0), on which RTNode is built
- [microReticulum](https://github.com/attermann/microReticulum) by Chad Attermann (Apache-2.0, see
  [lib/microReticulum/LICENSE](lib/microReticulum/LICENSE)). RGNode carries a modified copy; each file
  we changed says so at the top.

RGNode works with [Reticulum](https://reticulum.network/) nodes, but nothing we added is translated
from the Python reference implementation, which is under the Reticulum License. Where RGNode needs
to behave as a Reticulum node does, the behaviour is described in
[RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) and the code is written from that description.

Includes:
- [CherryUSB](https://github.com/cherry-embedded/CherryUSB) v1.6.1 by sakumisu, with files by Espressif Systems and Loogg (Apache-2.0), the USB host behind Ethernet through a USB adapter on the V4. Its notices and license are kept in [lib/CherryUSB](lib/CherryUSB); RTNode's changes to it are listed in [lib/CherryUSB/RTNODE.md](lib/CherryUSB/RTNODE.md)

