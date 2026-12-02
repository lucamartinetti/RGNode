# Firmware updates over LXMF: prior art, design and plan

**Status:** a plan, written 2026-11-29. Stages 1 and 2 are built
([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md) has how to use it, the formats and
what the node does, as the code has them), tested on a host and, for the
board's side, on an emulated ESP32-S3 with the real bootloader, where the
questions of stage 0 came out as hoped. **Nothing has run on a board**: what
only a board can show is listed there, and stage 3 has not begun. Where the
code differs from this plan, the code and that page are right: a staging
area of 1 MB on a smaller slot, two telemetry values and not four, and the
image looked for in the unused slot before any block is asked for. Section
12 lists the decisions, one made and six still open (the code follows the
recommendation in each).

**Scope:** updating the firmware of an RGNode that cannot be reached by hand
(a roof, a mast), over the path telemetry already uses
([TELEMETRY.md](TELEMETRY.md)): LXMF messages, relayed onto LoRa where a node
has nothing else.

Three roles are named throughout:

- the **node**: the RGNode being updated;
- the **updater**: a program on a machine with Python Reticulum and LXMF, the
  kind of machine that runs the telemetry collector;
- the **gateway**: an RGNode with a backbone and LoRa, through which
  LoRa-only nodes are reached.

Firmware references are to this branch's base, `telemetry` at `9d6d54d`.
Sizes and airtimes marked *measured* were measured on 2026-11-29 on a
workstation from the released binaries; those marked *computed* come from the
LoRa formula and the firmware's constants. Nothing here has run on a board.

## 1. In one page

- **Nobody sends firmware over Reticulum or LXMF today**, and the two big LoRa
  mesh projects refuse to send it over LoRa at all, because a whole image
  costs hours of airtime. The projects that do it over slow radio (LoRaWAN,
  one MeshCore pull request) all arrive at the same three ideas: send a
  **delta**, sign it, and make the transfer **resumable**.
- **The board is ready for it.** The Heltec V4 build already has two 6.4 MB
  app slots (the image is 1.6 MB), and the bootloader it ships with falls
  back to the old slot when a new image restarts before saying it is good.
  The firmware has no update code of any kind.
- **A delta is small enough for LoRa.** *Measured* between real releases: 15 KB
  for a small fix, 42 KB for a bug-fix release, 96 KB for a feature the size
  of telemetry, 151 KB for the v1.0.54 rewrite. A whole compressed image is
  922 KB.
- **What that costs on the air** (at 250 kHz and SF8), *computed*: a 96 KB
  update is about 4.5 minutes of transmission by the gateway, spread over an
  hour and a half if the gateway is held to 5 % airtime. A whole image is 44
  minutes of transmission, over 14 hours at 5 %: possible, for emergencies
  only.
- **The design:** the update is a signed bundle. The updater sends it as
  ordinary one-packet LXMF messages to the node's existing LXMF address; the
  node checks every 4 KB against the signed list before it writes it, builds
  the new image in the unused slot, and starts it **on trial**. The new
  firmware becomes permanent only after the updater has talked to it over the
  radio. If that does not happen, or it crashes, the node returns to the old
  firmware by itself.
- **The key that signs releases is on no online machine.** The updater can
  only pass on what was signed, and only versions newer than what a node
  runs.

## 2. What exists (prior art)

### In the Reticulum world

| Project | What it does for updates |
|---|---|
| RNode firmware (stock and CE) | USB only (`rnodeconf`, web flasher). The device compares the hash of its firmware with a hash the host wrote to EEPROM; that hash is not signed and nothing on the device checks a signature over the image. ESP32 builds have a single app slot. |
| RTNode-HeltecV4 | USB only. The setup page configures, it does not update. |
| microReticulum (upstream, 0.4.0) | No update support. It has had large transfers (`Resource`) since June 2026, with open problems on lossy LoRa links (issue 93, a transport loop that deadlocks when a transfer is interrupted). RGNode vendors version 0.2.4, where `Resource` is an empty stub. |
| ScotMesh's firmware | The closest: a command over Reticulum opens a 20-minute window, then the image travels over Bluetooth or a WiFi access point. No image signature seen. |
| RTNode PR 46 (open) | Remote configuration over a Reticulum link, each answer in one packet. Not updates, but it is the first code that makes an RTNode accept a link. |

No project moves a firmware image over Reticulum or LXMF. No published
measurement of a large transfer over an RNode link states its radio settings;
one Rust implementation reports about 237 bytes a second through a LoRa hop,
with one link set-up in ten timing out.

### In other LoRa meshes

- **Meshtastic** does not send firmware over LoRa and says so. Maintainers:
  "simply not feasible", and "those numbers wreck any mesh" (a 2.1 MB image is
  4.5 hours of pure airtime on their default settings). Updates go over
  Bluetooth or WiFi, after a command has put the node into update mode.
- **MeshCore**: the command `start ota`, sent over LoRa, makes a repeater open
  a WiFi access point for a browser upload. People fly a small Bluetooth
  updater to roofs by drone. One open pull request (2864, running in a fork)
  sends updates through the mesh itself: a signed container, 1 KB blocks each
  with its own proof, fragments of about 160 bytes, a list of allowed signers,
  resumable, and **deltas: a 385 KB image becomes 7 KB from the previous
  release**. Its author expects transfers to take days. It is the only
  multi-hop LoRa mesh implementation found.
- **LoRaWAN FUOTA** (LoRa Alliance TS003 to TS006) is the mature one. It sends
  to many devices at once without acknowledgements, adds redundant fragments
  so that each device can lose some (the server chooses how many), and polls
  for what is missing at the end. Published sessions: 100 KB in 6 minutes as a
  broadcast, over 9 hours one device at a time under a 1 % duty cycle. Every
  serious deployment uses deltas (36 KB in place of 180 KB in Arm's example).

### Patterns worth copying

| Pattern | From | Used here |
|---|---|---|
| Delta against the running image, refused when the base differs | LoRaWAN FUOTA, MeshCore PR | yes |
| Blocks, each checked against a signed hash on arrival | BitTorrent, Seluge, MeshCore PR | yes, as a flat list (one sender, so no per-block proofs) |
| Send unacknowledged pieces, then ask what is missing per block | Bluetooth Mesh firmware transfer, LoRaWAN | yes |
| Resume from the last complete block | Bluetooth Mesh | yes |
| Verify, then apply, as separate steps the operator controls | Bluetooth Mesh, Zigbee | yes |
| Test boot, then confirm or revert | MCUboot, ESP-IDF | yes, with ESP-IDF's own mechanism |
| Sequence number that only goes up; a wanted downgrade is old firmware under a new number | IETF SUIT (RFC 9124) | yes |
| Signing key offline, the online machine only distributes | TUF, Uptane | yes |
| Redundant fragments (forward error correction) | LoRaWAN | no: it pays off for broadcasts to many devices without a return channel; here one node answers for itself |
| Nodes pass updates on to each other | Deluge, MeshCore PR | no: this is for a handful of nodes, and one canary at a time is safer |

## 3. What the board and the firmware give us

Read from the build and the installed framework (PlatformIO `espressif32`
6.12.0, Arduino core 2.0.17, ESP-IDF 4.4.7):

| Fact | Consequence |
|---|---|
| V4 partition table: `otadata`, two app slots of 6,400 KB, a 3.4 MB filesystem. The app image is 1,612 KB. | Room for a second image, and 4.8 MB to spare in each slot. No repartitioning, so boards already flashed can take it. |
| The shipped bootloader is built with app rollback (the option is set in the SDK's configuration for every ESP32-S3 variant, and the bootloader binary contains the code). | A new image that restarts before it is confirmed is abandoned and the old one starts. One attempt. Not yet seen on a board: stage 0. |
| The Arduino core confirms a new image by itself at start, unless the firmware defines `verifyRollbackLater()`. | One function to add, or the fallback never triggers. |
| The firmware has a 60-second task watchdog. | A new image that hangs is reset, and so falls back too. |
| ESP-IDF 4.4 cannot resume a half-written update (`esp_ota_begin` starts over; resume exists only from 5.5). | The node writes the unused slot itself (`esp_partition_write`) and hands over with `esp_ota_set_boot_partition`, which checks the image's structure and checksum once more. |
| The SDK already links libsodium; the ROM contains a deflate decoder. | An audited Ed25519 for the release signature without a new dependency, and a decompressor that adds nothing to the image. |
| The node reads and writes LXMF messages of one packet only, and accepts no links (`LxmfLite.h`, `TelemetryResponder.h`). | The first version uses one-packet messages. Section 6 explains why that is also the more robust choice. |
| A node has no clock: its time is time since start plus a saved offset. | No expiry dates in anything signed. |
| V3 boards: two slots of 3,264 KB. | Enough, but untested: V4 first. |

One trap for the USB tools: `flash.py` can write the app alone at slot 0. A
node that has been updated over the air may be running from slot 1, and would
ignore it. The flashers must also reset the boot-slot record (the merged image
already does).

## 4. Sizes and airtime

### Sizes (*measured*)

V4 app images, delta in bsdiff's format, compressed with xz for a decoder
with 64 KB of memory:

| From → to | What changed | Delta | Share of the image |
|---|---|---|---|
| v1.0.49 → v1.0.50 | a small fix | 15 KB | 1 % |
| v1.0.52 → v1.0.53 | a bug-fix release | 42 KB | 3 % |
| v1.0.54-stamps.1 → v1.0.54-telemetry.1 | a feature (telemetry) | 96 KB | 6 % |
| v1.0.53 → v1.0.54 | Reticulum layer rewritten | 151 KB | 10 % |
| v1.0.49 → v1.0.54 | five releases at once | 336 KB | 21 % |
| nothing → v1.0.54-telemetry.1 | the whole image | 922 KB | 57 % |

- **The decoder's memory hardly matters.** A decoder with 8 MB of memory
  would make the deltas 1 % smaller at most. With deflate, whose decoder is
  in the chip's ROM and needs 32 KB, they are 17 to 34 % bigger (21, 53, 116
  and 177 KB for the first four).
- heatshrink, which Espressif's own delta component uses, gives deltas 1.5 to
  2.3 times the size of xz. Not worth it on a radio link.
- Skipping releases costs: update nodes one release at a time.

To measure again: `detools` (0.53.1) makes the uncompressed patch between two
app images (`create_patch`, compression `none`), then `xz` (preset 9e) with a
64 KiB dictionary, or `zlib` at level 9.

### Airtime (*computed*)

At SF8, 250 kHz, coding rate 4/5, with the firmware's preamble, a full
255-byte LoRa frame is 370 ms on air. A full Reticulum packet is two frames:
704 ms. As a one-packet LXMF message it carries 256 bytes of update, after the
sender's address, the signature LXMF puts on every message, and encryption.

| Update | Packets | Transmission by the gateway | Elapsed at 5 % airtime | at 10 % |
|---|---|---|---|---|
| 15 KB | 60 | 44 s | 15 min | 7 min |
| 42 KB | 166 | 2 min | 40 min | 20 min |
| 96 KB | 375 | 4.5 min | 1.5 h | 45 min |
| 151 KB | 589 | 7 min | 2.4 h | 1.2 h |
| 922 KB (whole image) | 3,603 | 44 min | 14.5 h | 7.3 h |

- The figures include the node's own transmissions: one short status message
  per 16 packets, 3 % of the total.
- Lost packets are sent again: add the loss rate. A second LoRa hop doubles
  the transmission time on the channel.
- Where a duty cycle is the law it is the ceiling: 10 % in the European
  sub-band 869.4 to 869.65 MHz (ERC Recommendation 70-03), 1 % or less in
  the rest of the 868 MHz band. A channel is usually shared with other people's
  nodes, so the updater's default is 5 % for the gateway, and it can be told
  to work at night.
- A node with a backbone is updated through it in seconds, with no airtime.
- Slower settings scale with the frame time: SF10 at 125 kHz is about six
  times these figures.

## 5. Principles

1. **The node's part is small and does only what it is told.** A fault in the
   update code of a flashed firmware can only be repaired through that same
   code. So timing, retries, pacing, ordering and choice of delta live in the
   updater, which can be changed any day. The node verifies, stores, reports,
   switches.
2. **Nothing is written that has not been checked against a signature**, and
   the signing key is on no machine that is online.
3. **The old firmware stays intact until the new one has proved itself** by
   being reached over the radio.
4. **Everything can stop at any moment** (power, link, updater) and continue
   later from where it was, without a progress record that could itself be
   wrong.
5. **Existing building blocks first**: LXMF messages as they are, Ed25519 and
   SHA-256, ESP-IDF's slots and fallback, bsdiff and xz, the fields RFC 9124
   says a firmware manifest needs.
6. **Airtime is the budget.** Deltas by default; the updater keeps to a stated
   share of the channel.

## 6. How the update travels

### The choice

| | A. One-packet LXMF messages (recommended first) | B. One LXMF message with the bundle attached, over a link |
|---|---|---|
| What it is | The updater cuts the bundle into 256-byte pieces, one LXMF message each | What any LXMF client does with a file: a link, then Reticulum's large transfer (`Resource`) |
| Needs in the node | What telemetry already has | Accepting links, and a `Resource` receiver: neither exists in RTNode; upstream's has open faults on lossy links; all of it would be new code that can never be fixed remotely if wrong |
| Airtime | 256 bytes per 704 ms | 464 bytes per 704 ms: 1.8 times better |
| When the link or the node drops | Nothing is lost but the pieces in the air | The whole message starts again (a `Resource` cannot resume), so the bundle would have to be cut into several messages anyway |
| Could be sent from Sideband or Columba | No, it needs the updater | Yes, once the node accepts links |
| Cost per packet for the node | One decryption and one signature check (some tens of ms) | None per packet |

The recommendation is A, with the message format made so that B is a later
change of piece size and nothing else: a piece is "bytes at this place in this
block", of any length. When a node can take a link, the updater sends 4 KB
pieces, LXMF carries them as it carries any larger message, and the airtime
nearly halves. The verification, the installer and the fallback are the same.

A is LXMF's own extension point, not a new protocol beside it: each message
is a normal signed LXMF message whose fields hold LXMF's "custom type" and
"custom data" (`0xFB`, `0xFC`). The node's existing LXMF address is used, so
no new address is announced.

### The messages

From the updater (an LXMF address listed on the node as allowed to update):

| Message | Says |
|---|---|
| offer | the signed manifest, in pieces if it does not fit one packet |
| data | update id, block number, piece number, 256 bytes; optionally "and report" |
| status? | report now |
| activate | update id, and how long the trial may last |
| confirm | update id: stay on this firmware |
| cancel | update id: drop it |

From the node, only ever as an answer: **status**, in one LoRa frame: the
state (idle, receiving, building, ready, on trial, failed and why), what it
runs (sequence number, start of the image hash), how many blocks it has, which
pieces of the block in hand are missing, battery voltage, whether its last
update fell back.

### A transfer

```
updater                                              node
  ── offer (manifest) ───────────────────────────────>  checks signature, board,
  <─────────────────────────────────────── status ────  sequence, base image
  ── data: block 0, pieces 0..15 (last: "report") ───>  16 pieces = 4,096 bytes:
  <──────────── status: block 0 missing pieces 3, 9 ──  hash checked, then written
  ── data: block 0, pieces 3 and 9 ──────────────────>
  ...                                                   all blocks: builds the image
  ── status? ────────────────────────────────────────>  in the unused slot, checks
  <────────────────────────────── status: ready ──────  its hash
  ── activate (trial: 6 h) ──────────────────────────>  switches slot, restarts
                              ... node restarts, announces ...
  ── status? ────────────────────────────────────────>  new firmware, on trial
  <──────────── status: on trial, self-test passed ───
  ── confirm ────────────────────────────────────────>  permanent
  <────────────────────────── status: idle, new seq ──
```

- Data pieces are not acknowledged one by one. The status after each block
  says what is missing, which costs 3 % of the airtime where an
  acknowledgement per packet costs 21 %.
- Commands (offer, activate, confirm, cancel) are acknowledged as telemetry
  requests are, and carry the ticket from the node's last status: a random
  number the node draws as it starts, after every command that carried it,
  and ten minutes after giving it out. A recorded command cannot be played
  back, also not after a restart, and no clock is trusted. (Built first with
  the updater's time instead; replaced before any board ran it, because a
  clock far ahead once would have shut the node to all commands. See
  FIRMWARE_UPDATE.md, "Which commands count".)
- A piece that arrives twice, or for a block already stored, changes nothing.
- The node never transmits for an update except in answer to the updater.

### One packet, byte by byte

Checked with LXMF 1.3.1 itself: the most custom data that still travels as one
packet is 275 bytes. A data message uses 264 of them.

| Part of a data message | Bytes |
|---|---|
| Reticulum header | 19 (35 on a hop where it also carries a transport node's address) |
| Reticulum's encryption: one-time public key, IV, HMAC | 80 |
| The updater's LXMF address | 16 |
| The updater's signature over the message | 64 |
| LXMF's list: the time, an empty title, an empty content, the two field numbers, the type `rgfw` | 28 |
| Piece header: kind with the "report" flag, update id (4), block (2), piece (1) | 8 |
| **Update data** | **256** |
| Padding to the cipher's block | 12 |
| **On the last LoRa hop** | **483**, in two LoRa frames (255 and 230 bytes with RNode's header byte) |

So 256 of the 483 bytes on air are update. The rest is what makes each piece
a message that only the node can read and that only a listed updater can have
sent.

A **status** is 20 bytes of custom data: state, reason, flags, the sequence
number running, the update id, the first block missing, the block in hand and
the map of its 16 pieces, the battery voltage. With everything around it that
is 243 bytes even with a transport node's address in the header: one LoRa
frame, about 360 ms. A **command** is smaller still. The acknowledgement of a
command is Reticulum's proof, 83 bytes.

### What the node does with a data piece

Cheapest checks first; anything that fails is counted and dropped.

1. The packet is decrypted, as every packet to one of the node's addresses
   is. The sender's address is inside.
2. It is one well-formed LXMF message whose custom type is `rgfw`.
3. Its sender is one of the listed updaters.
4. The update id is that of the manifest in hand, the block is one not yet
   stored, the piece is one not yet held. A piece that comes twice stops
   here, before any signature check.
5. The message's signature is the updater's. This is the expensive step (tens
   of milliseconds), and it is needed: without it anyone could send one false
   piece per block under the updater's address and stall the update.
6. The 256 bytes go into the block in hand, a 4 KB buffer in memory. One
   block is in hand at a time; a piece for another block starts that block
   and drops the unfinished one.
7. With the last piece of a block: SHA-256 of the 4 KB, compared with the
   manifest's entry for that block. If it matches, the block's flash sector
   is erased, written and read back. If not, the block is dropped and the
   next status says so.
8. If the piece carried "report", a status is sent.

### Pace and loss

- The updater sends one block, 16 pieces, then waits for the status. It
  moves to the next block only when the status says the block is stored.
- Between pieces it waits as long as the airtime share asks: 704 ms on air at
  5 % is one piece every 14 seconds, so a block every 3 minutes 45 seconds.
  Through a backbone there is no such wait, and the node's signature check
  sets the pace.
- **A lost piece** shows in the status as a hole in the block's map. Only the
  missing pieces are sent again, the last of them with "report". At one piece
  lost in ten, that is one or two pieces and one more status per block: about
  15 % more airtime.
- **A lost status, or a lost last piece**: the updater hears nothing, and
  asks with `status?` after a wait. It asks again after 30 seconds, then 1,
  2, 5, 10 and 30 minutes, and then every 30 minutes for as long as the
  update is wanted.
- The node never repeats anything by itself. All waiting and repeating is
  the updater's, where it can be changed.

### When something stops

| What | What is lost | How it goes on |
|---|---|---|
| The node restarts | The block in hand: 15 pieces at most | At start the node reads the manifest back from flash, checks its signature again and compares each stored block with its hash. It sends nothing. The updater's next `status?` is answered with the first block missing, and the updater continues there |
| The gateway restarts, or the path is gone for hours | The pieces sent meanwhile | The updater gets no status and falls back to asking every 30 minutes. When an answer comes it continues |
| The updater is stopped, for a minute or a week | Nothing | Started again with the same bundle it sends the offer; the node knows the manifest and answers with where it is |
| The power fails while a block is written | That block | Its hash does not match at the next start, so it counts as missing |
| The power fails while the image is built | Nothing | All blocks are still there; the build starts again |

A half-received update stays on the node until it is completed, cancelled, or
replaced by another offer.

## 7. The bundle

One file per (release, board, base release), made on a workstation.

**Manifest** (MessagePack, like everything in LXMF; the fields are those of
RFC 9124's information model):

| Field | For |
|---|---|
| format version | so the format can change |
| sequence number | only higher than the node's is accepted |
| board | `heltec_v4`, `heltec_v4_r8`, …: a node refuses another board's firmware |
| version label | for people; decides nothing |
| image size and SHA-256 | what must be in the slot before it may start |
| payload kind | delta (bsdiff + xz) or whole image (xz) |
| base image SHA-256 | delta only: must equal the running image's |
| payload size, block size, one 16-byte hash per 4 KB block | each block is checked before it is written |
| key id and Ed25519 signature | over all of the above |

A 96 KB delta has 24 blocks: a manifest of about 550 bytes, three packets.

**Payload:** the delta or the image, compressed. Whether xz (smaller, needs a
small decoder of about 10 KB added to the firmware) or deflate (17 to 34 %
bigger for a delta, decoder already in ROM) is decided by a measurement in
stage 0.

**No payload at all** when the unused slot already holds the image the
manifest names: the node sees the hash and reports "ready". This makes going
back to the previous release a matter of two packets: sign its manifest under
a new sequence number.

## 8. On the node

### Where things are kept

```
running slot  (6.4 MB)   [ firmware N .................. | free ]
unused slot   (6.4 MB)   [ firmware N-1, then N+1 ...... | staging: manifest + bundle ]
                           built here only once the        last 2 MB of the slot
                           whole bundle is in and checked
```

- The bundle is collected at the end of the unused slot. The old firmware at
  the start of that slot stays whole until the complete bundle has been
  verified.
- **No progress record.** After a restart the node reads the manifest back,
  checks its signature again, and compares every stored block with its hash.
  What matches is there; what does not is asked for again. A power cut in the
  middle of a write leaves a block that does not match, nothing more.
- In memory: one 4 KB block in hand. The filesystem is not used.

### Steps

1. **Offer.** Sender is on the list; manifest signature is good under one of
   the node's two release keys; board matches; sequence number is higher than
   the highest the node has confirmed; for a delta, the base is the running
   image; sizes fit. Otherwise a status with the reason, and nothing is
   erased.
2. **Receive.** Pieces into the block in hand; a full block is hashed, and
   written only if it matches.
3. **Build.** All blocks present: the payload is decoded into the start of
   the unused slot, a 4 KB sector per pass of the main loop so that the node
   keeps routing, and the result's SHA-256 is compared with the manifest's.
   State "ready".
4. **Activate.** Refused on a low battery (threshold to be set from the
   discharge curve, about 3.6 V) unless charging. Otherwise
   `esp_ota_set_boot_partition`, the trial length saved, restart.
5. **Trial.** The bootloader starts the new image and marks it "being
   tested". The firmware runs a self-test of its update code (known-answer
   checks of signature, hash, decoder, and a write to the staging area) and
   works normally. It confirms itself when the updater's `confirm` arrives,
   which the updater sends only after it has received a status from the new
   firmware: proof that messages pass both ways and that the update code
   answers. **If the trial ends without it, the node restarts and the
   bootloader returns to the old firmware.** So does any crash, watchdog
   reset or brown-out during the trial.
6. **After a fallback** the old firmware reports "last update fell back". The
   bundle and the built image are still there, so a second try needs no
   second transfer.

Default trial: 6 hours (settable per activation, 1 to 24). It has to be
longer than the time the updater's side can need to find a restarted node
again: a transport node elsewhere can hold a stale route to it until the
node's next announce, and the telemetry address is announced every 2 hours by
default. A firmware that crashes falls back at once; the 6 hours only apply to
one that runs but cannot be reached.

### Settings (setup page, "Firmware updates (LXMF)")

Off by default. Two release keys (public, 64 hex digits each), two updater
addresses. Without a key the feature is inert. Both can only be changed with
the board in hand.

### Telemetry

Four new values in the table of `Metrics.h`, so a dashboard shows the state
of every node without the updater: the sequence number running, the update
state, the share of the bundle stored, and the count of fallbacks.

## 9. Security

| Threat | Answer |
|---|---|
| Someone on the channel sends their own firmware | The manifest's Ed25519 signature, by a key that is on no online machine; the image's hash is in the manifest |
| The updater's machine is taken over | It holds no signing key. It can start, cancel or mistime updates to genuine releases newer than what runs. It cannot install anything else |
| An old, genuine release is replayed to bring back a fault | Sequence number; the node keeps the highest it confirmed |
| Firmware for another board | Board in the manifest; a delta also names its base image |
| Rubbish sent to wear flash or burn airtime | Only messages signed by a listed updater are read; nothing is erased before a manifest verifies; each block is checked before it is written; sizes are fixed by the manifest |
| A recorded `activate` or `cancel` played back | A ticket from the node, used up by the command that carries it |
| A command's copy that arrives late, after the node's state changed | The same: the first copy used the ticket |
| The updater's clock wrong, or its host replaced | Nothing depends on it: tickets come from the node |
| A genuine release that does not work | Trial, self-test, confirm; automatic fallback |
| A genuine release whose update code is broken but which is otherwise reachable | The confirm exchange runs through the update code; and the release checklist (section 11) requires updating *from* every release candidate on the bench |
| The signing key is lost or stolen | Two key slots, so a second key can be in place from the start; replacing keys needs the board in hand in the first version |
| Updates are blocked (jamming, a dead gateway) | Cannot be prevented; visible, since telemetry shows what each node runs |
| Someone with the board in hand | Out of scope: no secure boot, USB flashes anything |

Cryptography: Ed25519 (libsodium, already in the SDK) for the release
signature; SHA-256 (mbedTLS, hardware-assisted) for image and blocks; LXMF's
own signature and Reticulum's encryption on every message, unchanged. No
construction of our own.

## 10. Stages

Each stage ends with a gate. No node should go on a roof with a build that
has not passed the gate of stage 3.

**Stage 0. The platform, on one bench board.** *Small; needs a board on USB.*
- The fallback really happens with the shipped bootloader: an image that
  never confirms, one that crashes at start, one that hangs.
- Writing the unused slot by hand and switching to it; the staging area
  survives; what the USB flashers do to a node running from slot 1.
- Measure: erase and write times and what they do to the main loop; Ed25519
  with libsodium; xz and deflate decoders (time, memory); a signature check
  per LXMF message.
- **Gate:** a table of results, and xz or deflate decided.

**Stage 1. The bundle, on a workstation.** *About the size of the telemetry
formats work.*
- `tools/rgnode_bundle.py`: make a key, make a bundle (delta or whole), sign,
  inspect, verify.
- The node's side of it as plain C++ with no Arduino in it (manifest reader,
  block check, decoder), tested on a host as `LxmfLite.h` is, with test
  vectors from the Python tool and a fuzzer on everything that reads bytes
  from the network.
- The decoders (bsdiff's patch routine, xz-embedded) are small, widely used,
  permissively licensed code, added under `lib/` with their licences.
- **Gate:** bundles for the six release pairs of section 4 rebuild the exact
  image on a host; a day of fuzzing without a fault.

**Stage 2. The node and the updater, over a backbone.** *The largest stage.*
- `FirmwareUpdate.h` (messages, states, staging, build, switch, trial), the
  setup page section, the four telemetry values, `verifyRollbackLater()`.
- `tools/rgnode_update.py`: offer, send with pacing, resume, activate,
  confirm, cancel; its state on disk. Its own LXMF identity, separate from the
  collector's, so that reading telemetry gives no right to update.
- Host test in the style of `tests/host_node`: the node's code against Python
  LXMF with packets dropped, reordered and repeated; wrong signature, wrong
  board, old sequence, wrong base, replayed commands.
- On the bench, through a WiFi backbone (seconds per update): power cut or
  reset in every state; a build that crashes; one that hangs; one with the
  radio off (falls back when the trial ends); low battery.
- **Gate:** 50 updates back and forth without attention; every case in the
  failure list ends with a node that runs and answers.

**Stage 3. Over LoRa.** *Mostly elapsed time.*
- A LoRa-only node within reach as the canary: a delta at 5 % airtime;
  measured airtime against section 4; the node restarted mid-transfer; the
  gateway restarted mid-transfer; a pause of a day; a forced failure that
  must fall back by itself.
- Then the other LoRa-only nodes; the gateway last, through its backbone.
- **Gate:** airtime within 20 % of the computed figure; fallback seen over
  LoRa; an update *from* the stage's own build to a next one.

**Stage 4. Operation.**
- The updater run beside the telemetry collector, when there is an update,
  not as a permanent service.
- For Prometheus: firmware and update state per node, and example alerts (a
  node on trial past its time, a fallback, an update that has stopped moving).
- `FIRMWARE_UPDATE.md`, replacing this plan.

**Later, only if needed.**
- Bigger pieces over a link (section 6, B), if airtime proves to be the limit.
- A second, independent way in for a node whose update code has failed: a
  command that opens a WiFi access point for a short time to upload the same
  signed bundle from the ground below (what ScotMesh and MeshCore do).
- Replacing a release key remotely, by a command signed with the current one.

**Not planned:** updating the bootloader or the partition table; broadcasts
to many nodes; redundant fragments; nodes passing updates to each other.

This branch, `firmware-update`, is stacked on `telemetry` and needs it. The
project's rules hold: behaviour written down in the repository's own words,
nothing translated from Python Reticulum, no change to radio, front-end,
Ethernet or Bluetooth code.

## 11. Release checklist (once it exists)

1. Build; archive the exact binary (a delta needs its base byte for byte).
2. Make and sign bundles: one delta from each release still running
   somewhere, and the whole image.
3. Bench: update to the candidate over LXMF, then **from** the candidate to a
   dummy next build. A release that cannot be updated from is not released.
4. Settings: the new firmware reads the old one's settings, and does not
   rewrite them in a way the old one cannot read until it is confirmed.
   Otherwise a fallback lands on settings it does not understand.
5. Canary (one node), wait a day, then the rest, one at a time; the gateway
   last.

## 12. Open decisions

| | Question | Recommendation |
|---|---|---|
| 1 | One-packet LXMF messages now, or build link and large-transfer support in the node first? | **Decided 2026-11-29: one-packet messages** (section 6): twice the airtime, far less new code on the node, nothing lost when a link drops |
| 2 | Where does the signing key live? | Made and kept on a workstation, encrypted, with a second key made at the same time and stored offline; public keys entered in the setup page, not compiled in, so the firmware carries nobody's key and every operator signs for their own nodes |
| 3 | Manifest in MessagePack with RFC 9124's fields, or a full SUIT manifest (CBOR, COSE)? | MessagePack: SUIT's format is still a draft, would be more code on the node than the rest of the updater, and nothing here would read it |
| 4 | Trial length and what confirms | 6 hours; confirmed by the updater after a two-way exchange with the new firmware |
| 5 | Airtime share and hours | 5 % for the gateway, any hour; nights only is a setting of the updater |
| 6 | A bench rig | Stages 0 and 2 need a V4 on USB that can be flashed, reset and read by a script. Without it every bench test is done by hand |
| 7 | Which boards | V4 and V4 R8; V3 when one is at hand |

## 13. What is not known yet

- Whether the fallback works on a board as the code says (stage 0).
- The loss rate on a LoRa hop under a steady stream. Telemetry over one hop
  has been answered nearly every time, but that is one exchange every half
  hour.
- How long the node's main loop stalls while it erases flash, and whether
  LoRa reception suffers.
- The battery voltage below which a flash write is unsafe on a V4.2.

## Sources

- Measurements: the V4 app images published for the web flasher, with
  `detools` 0.53.1 and `xz` (section 4).
- Firmware and framework: `platformio.ini`, the built partition table,
  `Device.h`, `LxmfLite.h`, `TelemetryResponder.h`, `Config.h`;
  `esp32-hal-misc.c` and the ESP32-S3 `sdkconfig.h` and bootloader of Arduino
  core 2.0.17; the documented sizes and limits of LXMF 1.3.1 and Reticulum
  1.6.1.
- Meshtastic: <https://meshtastic.org/docs/faq/>,
  <https://github.com/meshtastic/firmware/discussions/3932>
- MeshCore: <https://github.com/meshcore-dev/MeshCore/pull/2864>,
  <https://meshenvy.org/writing/remote-firmware-updates-over-the-mesh>,
  <https://blog.meshcore.io/2026/04/01/esp-ota-update>
- LoRaWAN FUOTA:
  <https://lora-alliance.org/wp-content/uploads/2020/11/fragmented_data_block_transport_v1.0.0.pdf>,
  <https://www.thethingsnetwork.org/article/firmware-updates-over-low-power-wide-area-networks.md>
- Bluetooth Mesh:
  <https://docs.zephyrproject.org/latest/services/connectivity/bluetooth/api/mesh/dfu.html>
- SUIT: <https://www.rfc-editor.org/rfc/rfc9124.txt>,
  <https://www.rfc-editor.org/rfc/rfc9019.txt>; TUF:
  <https://theupdateframework.io/docs/security/>; MCUboot:
  <https://github.com/mcu-tools/mcuboot/blob/main/docs/design.md>
- ESP-IDF 4.4 OTA and rollback:
  <https://docs.espressif.com/projects/esp-idf/en/v4.4.7/esp32s3/api-reference/system/ota.html>
- Reticulum side: <https://github.com/attermann/microReticulum/pull/54>,
  <https://github.com/attermann/microReticulum/issues/93>,
  <https://github.com/ScotMesh/microReticulum_Firmware>,
  <https://github.com/jrl290/RTNode-HeltecV4/pull/46>,
  <https://codeberg.org/Lew_Palm/leviculum/issues/53>
