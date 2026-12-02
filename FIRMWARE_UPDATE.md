# Firmware updates over LXMF

An RGNode on a roof can be asked how it is doing
([TELEMETRY.md](TELEMETRY.md)). This is the other half: giving it a new
firmware without going up there, over the same LXMF messages, relayed onto
LoRa where a node has nothing else.

**It has run on a board** (2026-12-02): a Heltec V4.2 on the bench took two
updates in a row over LoRa, sent through a gateway node, each started on
trial and confirmed by the updater. Going back to the old image when a
trial fails has run in the emulator only. The Heltec V4 and V4 R8 builds
have it, off until it is turned on in the setup page. What it was tested
on:

| Part | Where | Tested |
|---|---|---|
| Making and signing a bundle | `tools/rgnode_bundle.py` | on a host |
| Reading a manifest, checking its signature; the messages | `FwBundle.h` | on a host; fuzzed |
| What the node does with an update: storing, building, trial, going back | `FwReceiver.h` | on a host on a flash that is memory; on an emulated ESP32-S3 |
| Taking the messages from LXMF and answering them | `FirmwareUpdateResponder.h`, `LxmfEndpoint.h` | on a host, against Python LXMF |
| The updater that sends a bundle to a node | `tools/rgnode_update.py` | against the node's code on a host |
| The board: flash, boot slots, the bootloader's way back, saved values | `FwEsp32Board.h` | on an emulated ESP32-S3 with the real bootloader; on a Heltec V4.2, all but the way back |
| Settings, the setup page, start and main loop | `FirmwareUpdate.h`, `FirewallMode.h`, `FirewallConfig.h` | on a Heltec V4.2 |

"Tests" at the end says what each of these runs, and "On a board for the
first time" what only a board can show. Why it is made as it is, what other
projects do, and the stages are in
[FIRMWARE_UPDATE_PLAN.md](FIRMWARE_UPDATE_PLAN.md). This page is how to use
it, the formats, and the node's behaviour, as the code has them.

## Setting it up

1. **A release key.** On a workstation, once:

   ```
   tools/rgnode_bundle.py keygen release.key
   ```

   It asks for a passphrase and prints the public key. Whoever holds this
   file decides what your nodes run: keep it off any machine that is online,
   and make a second key the same way to keep somewhere else, for the day the
   first is lost.

2. **The updater's address.** On the machine that will send updates (Python
   with `rns` and `lxmf`, and a Reticulum that reaches the nodes):

   ```
   tools/rgnode_update.py address
   ```

   The updater keeps the identity behind it in `~/.rgnode-update`.

3. **Each node**, with the board in hand: flash a firmware that has firmware
   updates (the V4 and V4 R8 builds), and in the configuration portal, under
   "Firmware updates (LXMF)", set it to Enabled, put the updater's address in
   Updater 1 and the release key's public key in Release key 1 (the spare in
   Release key 2). The node's own address is the Telemetry Address on the
   same page. Save.

4. **A new firmware.** Build it, keep its app image
   (`rgnode_heltec_v4.bin`), and make a bundle from the image the nodes run:

   ```
   tools/rgnode_bundle.py make --key release.key --board heltec_v4 --sequence 1 --label v2.1.0 \
         --base v2.0.0/rgnode_heltec_v4.bin --new v2.1.0/rgnode_heltec_v4.bin -o v2.1.0.rgfw
   ```

   The board is `heltec_v4` for the V4 build (a V4.2 or V4.3 runs it) and
   `heltec_v4_r8` for the R8 build. The sequence number is higher with every
   bundle.

5. **Send it, then start it.** Copy the bundle to the updater's machine:

   ```
   tools/rgnode_update.py info <node>                              # what it runs now
   tools/rgnode_update.py send v2.1.0.rgfw <node> --sf 8 --bw 250 --airtime 5
   tools/rgnode_update.py activate v2.1.0.rgfw <node>
   ```

   `send` can be stopped and run again at any time. `activate` restarts the
   node into the new firmware, waits for it to answer, and confirms it; if it
   never answers, the node is back on the old firmware when its trial is
   over, six hours later by default.

The firmware with this is 143 KB larger (1,756 KB on a V4), most of it the
signature library.

## In short

```
workstation                 updater                         node
  rgnode_bundle.py make       sends the bundle in             checks every 4 KB against the
  (signs with a key that      one-packet LXMF messages  ──>   signed manifest, stores it, builds
   is on no online machine)   and asks how far it is   <──    the new image in the unused app slot
                              activate                  ──>   starts it on trial
                              confirm                   ──>   keeps it; without that, it goes
                                                              back to the old image by itself
```

- A node takes an update only when its manifest is **signed by a release key
  the node was given**, names the node's board, has a **sequence number
  higher** than any the node has confirmed, and, for a difference, starts
  from **exactly the image the node runs**.
- The running image is never written. The new one is built beside it and
  started only when its SHA-256 is the one the manifest names.
- The node keeps **no record of how far it is**. After a restart it reads the
  manifest back, checks its signature again and compares what is stored with
  the manifest's hashes.

## A bundle

One file takes a node from one image to another. `rgnode_bundle.py make`
writes it:

| Bytes | |
|---|---|
| 5 | `RTFW`, then `0x01` |
| 2 | the manifest's length, big-endian |
| | the manifest |
| | the payload |

A node's staging area starts the same way, with the payload's blocks from
byte 8192 on.

### The manifest

A MessagePack list of three, all bytes: the **body**, the **id of the key**
that signed it (the first 8 bytes of the SHA-256 of the public key), and the
**signature**: Ed25519 over the text `RGNode firmware manifest 1` with a
zero byte after it, followed by the SHA-256 of the body.

The signature is checked over the body as bytes. Only a body whose signature
is good is read as fields.

The body is a MessagePack map from numbers to values. The fields are those
RFC 9124 asks of a firmware manifest:

| Key | Field | |
|---|---|---|
| 1 | format | 1. A node refuses any other |
| 2 | sequence number | 1 to 4294967295. Only one higher than the node's is taken; to go back to an older firmware, sign it under a new number |
| 3 | board | text, as the node names its board (`heltec_v4`, …) |
| 4 | label | text for people, such as the version. Decides nothing |
| 5 | image size | of the new image, in bytes |
| 6 | image hash | its SHA-256 |
| 7 | base size | only in a difference: the size of the image it starts from |
| 8 | base hash | only in a difference: that image's SHA-256 |
| 9 | payload format | 1: an xz stream holding a detools patch |
| 10 | payload size | |
| 11 | patch size | the payload decompressed |
| 12 | block size | 4096 |
| 13 | block hashes | 16 bytes for each block of the payload: the start of the block's SHA-256 |

A key met twice makes the manifest bad. A key the node does not know is
passed over, so that a later version can add fields; a change an older node
must not misread takes a new format number. A manifest is at most 8185 bytes,
which is 2 MB of payload.

The **update id** is the first 4 bytes of the SHA-256 of the whole manifest.

### The payload

The images are app images as PlatformIO builds them, not the merged images
the flashers write. The payload is a [detools](https://github.com/eerimoq/detools)
patch (sequential, without a compression of its own) from the base image to
the new one, compressed as one xz stream (LZMA2, a 64 KiB dictionary,
CRC32). A whole image is the same thing from an empty base: one decoder for
both. Nothing may follow the stream, and it must hold exactly the patch size
the manifest names.

Between RTNode releases a difference has been 1 to 10 % of the image
(FIRMWARE_UPDATE_PLAN.md, "Sizes and airtime").

### Making one

```
tools/rgnode_bundle.py keygen release.key          # once; asks for a passphrase
tools/rgnode_bundle.py pubkey release.key          # the public key, for the nodes' setup pages
tools/rgnode_bundle.py make --key release.key --board heltec_v4 --sequence 12 --label v2.1.0 \
      --base v2.0.0/rgnode_heltec_v4.bin --new v2.1.0/rgnode_heltec_v4.bin -o v2.1.0-from-v2.0.0.rgfw
tools/rgnode_bundle.py inspect v2.1.0-from-v2.0.0.rgfw
tools/rgnode_bundle.py verify v2.1.0-from-v2.0.0.rgfw --pubkey <64 hex digits> --base v2.0.0/rgnode_heltec_v4.bin
```

- Without `--base` the bundle holds the whole image.
- `make` applies its own bundle before it writes it, and `verify` does what a
  node does: the signature, every block's hash, and, with `--base`, the image
  that comes out.
- A difference needs its base byte for byte: keep every released binary.
- The release key signs what every node with its public key will run. Keep
  it off any machine that is online. `RGNODE_KEY_PASSPHRASE` gives the
  passphrase where nobody can type it.
- Needs Python with `cryptography`, and `detools` to make or fully verify.

## The messages

Each is the custom data of an ordinary LXMF message whose custom type is
`rgfw` (LXMF's fields `0xFB` and `0xFC`), small enough for one packet: one
packet holds 275 bytes of custom data beside the type. Numbers are
big-endian. The first byte is the kind.

From the updater:

| Kind | | Bytes after the kind |
|---|---|---|
| `0x01` | offer: a part of the manifest | update id (4), the manifest's length (2), where this part goes (2), ticket (4), up to 256 bytes |
| `0x02` | data: a piece of a block | update id (4), block (2), piece (1), up to 256 bytes. With `0x80` added to the kind: answer with a status |
| `0x03` | status request | none |
| `0x04` | activate | update id (4), the trial's length in minutes (2; 0: the node's default), ticket (4) |
| `0x05` | confirm | update id (4), ticket (4) |
| `0x06` | cancel | update id (4), ticket (4) |
| `0x07` | info request | none |

From the node, only ever in answer:

| Kind | | Bytes after the kind |
|---|---|---|
| `0x10` | status | state (1), reason (1), flags (1), sequence number running (4), update id in hand (4), progress (2), a bit for each piece held of the first block missing (2; receiving), ticket for the next command (4) |
| `0x11` | info | whether the hash is known yet (1), app slot running (1), size of the image running (4), the start of its SHA-256 (8), sequence number (4), the board's name with its length in front |

A status is 20 bytes, so that the message it travels in is one LoRa frame:
127 bytes before encryption with the node's address and signature, the most
that fits. The battery is telemetry's to report; an activation on too little
is refused with reason 11 all the same.
A block is 16 pieces of 256 bytes; the last block of a payload may be
shorter, and so may its last piece.

**Progress** means, by state: the manifest's bytes held (offered), the first
block missing (receiving), sectors of the image written (building).

| State | | Reason | |
|---|---|---|---|
| 0 | idle | 0 | none |
| 1 | offered: parts of a manifest have come | 1 | not a manifest, or one that contradicts itself |
| 2 | checking a manifest and what is stored | 2 | signed by a key the node was not given |
| 3 | receiving | 3 | bad signature |
| 4 | building the image | 4 | a format the node does not know |
| 5 | ready: the image is there and is the one named | 5 | another board |
| 6 | restarting | 6 | sequence number not higher |
| 7 | on trial | 7 | not the base image the node runs |
| 8 | failed | 8 | too large for the node |
| | | 9 | a block did not match its hash and is wanted again |
| | | 10 | the image could not be built, or is not the one named |
| | | 11 | battery low |
| | | 12 | not ready to be started |
| | | 13 | not the update the node has |
| | | 14 | the flash did not take a write |
| | | 15 | busy: restarting or on trial |
| | | 16 | out of memory |
| | | 17 | the self-test failed |
| | | 18 | an old ticket: the command was not taken |

The reason is about the last thing asked. The state and the update id are
about the update the node has in hand, which after a refused offer is the one
it had before.

Flags: `0x01` the last update started was given up for the old image; `0x02`
the self-test passed (on trial); `0x04` charging.

## What the node does

*Code: `FwReceiver.h`. Everything that touches the board is behind its
`Platform`, so the same code runs on a host.*

### Where things are kept

```
running slot   [ the image running ............................ | not used ]
unused slot    [ the old image; later the new one .. |  manifest  | block 0 | block 1 | ... ]
                 built only once every block is there   8 KB        4 KB each: the staging area
```

The staging area is the end of the unused app slot. A block goes into it
only after its 4096 bytes matched the manifest's hash for it, and is read
back and compared once more after the write. In memory the node holds one
block.

### An offer

The parts of a manifest come in order; a part after a gap is answered with
how much is held, and not taken. With the last part the node checks, in this
order, and writes nothing until all of it holds:

1. the signature, under one of the node's two release keys;
2. the manifest's hash starts with the offer's update id;
3. the board;
4. the sequence number is higher than the highest the node has confirmed;
5. the image fits the slot before the staging area, the payload the staging
   area;
6. for a difference: the SHA-256 of the running image, over the base size,
   is the base hash.

Then the manifest is written to the staging area. Before it asks for
anything, the node looks at what the start of the unused slot holds: if that
is already the image the manifest names, the update is ready with the
manifest alone. It is, when the update goes back to the firmware before the
last one, which that slot still holds: going back costs three packets and no
payload. Otherwise the blocks already there (from the same update, before a
restart or a cancel) are found by their hashes.

An offer of the update the node already has is answered with a status and
changes nothing: that is how an updater that was restarted finds out where to
continue. An offer of another update replaces the one in hand, once it has
passed the checks; one that does not pass leaves the node with what it had.

### Pieces

A piece is taken when it belongs to the update in hand, to a block not yet
stored, is not held already and has the length its place calls for.
`wants()` says so before the message's signature is checked, so that a piece
that comes twice costs no signature check. One block is in hand at a time: a
piece of another block starts that block and drops the unfinished one. The
status gives the pieces held only of the first block missing, the one the
updater sends next.

With a block's last piece the block is hashed. If it matches it is written
and read back; if not it is dropped, and the next status says so.

### Building

With every block stored the node decompresses the payload and applies the
patch, reading the base from the running image and writing the new image to
the start of the unused slot, a sector for each pass of the main loop. Then
it reads the image back and compares its SHA-256 with the manifest's. Only
then is the update ready.

### Starting, and the trial

`activate` is taken for an update that is ready, on a battery that is not
low (3.6 V, or charging, or not measured). The node writes down what it
starts and for how long, sets the unused slot to start next, answers, and
restarts a few seconds later.

The new image runs **on trial**. It runs a self-test of the update code (a
signed manifest read and a changed one refused, a small payload built into
the image it is to give, a sector of the staging area written and read
back) and works as usual. It takes no offers.

- `confirm`, for the update that was started, with the self-test passed:
  the image is kept, and its sequence number is the node's from now on.
- No confirmation before the trial is over (6 hours unless the activation
  said otherwise, 5 minutes to 24 hours): the node gives the image up and
  restarts into the old one.
- A restart of any kind during the trial: the bootloader takes the old
  image.
- `cancel` during the trial: the node goes back at once.

After going back, the old image says so in its status (flag `0x01`), counts
it, and finds the update still ready: starting it again needs no second
transfer.

### Which commands count

A new offer's first part, an activation, a confirmation and a cancellation
are commands. Each carries a **ticket**: four bytes the node gives in every
status, drawn at random. A command counts only with the node's ticket of the
moment, and any command that carries it uses it up, taken or refused: the
node draws a new one. It draws one as it starts, too, and ten minutes (by
its own count of seconds) after a status first gave the current one out.

So a recorded command sent again counts for nothing, after a restart as
well; a command the node refused does not count later; and a copy of a
command held back on the way until the node is somewhere else (say, an
activation's copy arriving after a trial fell back) starts nothing. No clock
plays a part: the updater's time in its messages is not looked at, and
nothing about tickets is saved, so an updater with a wrong clock, a new
updater host, or a node whose saved values were erased all work as before.

A command with another ticket is answered, with reason 18 and the ticket of
now. The updater uses that: a command whose answer was lost was taken, so
its copy is answered with reason 18; the updater sees from that status
whether the command was carried out (restarting, on trial, the new sequence
number, the update gone) and sends it again with the new ticket only if not.

On an ESP32 the ticket is SHA-256 over eight of ESP-IDF's random numbers, a
count of starts kept in NVS, a count of draws and the microseconds since
start, because ESP-IDF's random numbers are true random only while Wi-Fi or
Bluetooth runs. The ticket travels encrypted to the updater; a listener sees
none.

Data pieces, status requests and info requests carry no ticket: a piece that
comes again changes nothing, and a request changes nothing.

### What outlives a restart

In flash, as data: the staging area. In NVS (namespace `fwupdate`), as 20
bytes whose layout is fixed (version 2), so that a firmware reads what the
one before it wrote: the highest sequence number confirmed, what was started
and in which slot, how often the node went back. Beside it, a count of
starts (key `starts`) for the tickets.

At a start the node knows from these, and from which slot runs, whether it
is on trial, was confirmed while the record of it was lost, or went back.

### On an ESP32

*Code: `FwEsp32Board.h`, `FirmwareUpdate.h`.*

- The unused slot is the one ESP-IDF would update next; it is read, erased
  and written through the partition API. The staging area is its last 2 MB
  where the slot is 6 MB or more (a V4's is 6.4 MB), its last 1 MB in a
  smaller one. `esp_ota_set_boot_partition` checks the built image once more
  (structure, checksum, hash) before the slot is set to start.
- The bootloader the Arduino core ships starts a newly set slot "pending
  verification" and returns to the other slot if the image restarts before
  it is marked valid. The core marks it valid by itself unless
  `verifyRollbackLater()` says to wait, which this firmware does; the mark is
  set by a confirmation.
- An image on trial has its trial ended whatever the settings say: with
  updates turned off, or no updater listed, nobody can confirm it and it is
  given up when the default trial is over.
- Building an image takes a 64 KiB dictionary and about 30 KB more for the
  decompressor, for the minute it lasts. On a board with PSRAM the core puts
  allocations of that size there.
- Telemetry carries the sequence number of the firmware running
  (`rgnode_firmware_sequence`) and the update state (`rgnode_update_state`).
- **Flashing over USB afterwards.** A node that was updated may be running
  from its second app slot. The flashers' update mode (`flash.py`, the web
  flasher) therefore writes, beside the app in the first slot, the record
  that makes the first slot start; settings are kept.

## Taking the messages

*Code: `FirmwareUpdateResponder.h`; `LxmfEndpoint.h` for the node's LXMF
address, which telemetry uses too.*

A message is the update code's when it comes from one of the up to two
listed updaters and its custom type is `rgfw`. Nobody else is answered.

- A data piece the node has no use for (held already, of a block stored, of
  another update) goes no further, unless it asks for a status. Everything
  else waits in a queue of 8 for its signature check. What does not fit is
  dropped, and asked for again by the updater after the block's status.
- One message is in hand at a time, and each pass of the main loop does one
  step of it, so that no pass holds more than one signature or key
  agreement: the signature is checked and the message acted on; the packet
  of an offer or a command is acknowledged (a data piece's is not); the
  status is written and signed; it is encrypted and sent.
- If the updater's announce has not been heard, the node asks for it and
  keeps the message for up to 20 seconds. A status is never sent without a
  path to the updater.
- **Answers to an updater are limited**: eight at once, then two a second.
  A recorded message sent again and again, which the tickets make harmless,
  gets no more than that; an updater asks for about one status a block.
- A node whose image is on trial starts the update code whatever its
  settings say, because the trial has to end.

## The updater

```
tools/rgnode_update.py address                          # once: this updater's LXMF address, for the nodes' setup pages
tools/rgnode_update.py info <node>                      # board, slot, image, sequence number
tools/rgnode_update.py send v2.1.0-from-v2.0.0.rgfw <node> --sf 8 --bw 250 --airtime 5
tools/rgnode_update.py activate v2.1.0-from-v2.0.0.rgfw <node>
```

`<node>` is the node's LXMF address. The updater keeps its identity in
`~/.rgnode-update` (`--storage`), and nothing else: the node says how far it
is, so every command can be interrupted and run again.

- **`send`** offers the manifest, then sends the first block the node misses,
  the last piece asking for a status, and goes by that status: the missing
  pieces again, or the next block. It ends when the node has built the image
  and found it to be the one the manifest names, or with the node's reason
  for refusing.
- **Pace.** `--gap` is the wait between two messages (0.05 s by default,
  for a backbone). Over LoRa give `--sf`, `--bw` and `--airtime`, a
  percentage: the tool works out how long a full message is on air on an
  RNode with those settings and waits accordingly. That is the airtime of the
  last hop; the gateway that relays onto LoRa is the transmitter it keeps to.
  Without `--airtime`, when pieces of a block did not arrive the updater
  doubles the gap, up to a second: a node that checks signatures more slowly
  than the pieces come holds eight in its queue and drops the rest.
- **No answer.** After 15 seconds, or three gaps, the updater asks for a
  status; then again after 30 seconds, 1, 2, 5, 10 and 30 minutes, and every
  30 minutes for `--patience` (6 hours by default).
- **`activate`** has the node start the image, waits for the new image to
  answer, checks that its self-test passed, and confirms it. With
  `--no-confirm` it leaves it on trial; `confirm` and `cancel` are the other
  two endings. `--trial` sets the trial's length in minutes.

## A node that restarts is found again by its announce

An update restarts the node once, and a trial that fails restarts it twice.
Each time the node announces its LXMF address half a minute after it starts,
and those who had a path to it need that announce.

Python Reticulum 1.6.1, as a transport node, allows a destination **one
announce an hour**, with five over. Past that an announce is no longer passed
on, and it does not bring back a path the transport node dropped when the
node's link to it closed: packets for the node are then dropped there, while
the sender still believes in its path. (Seen in `update_interop.py`, which
restarts a node six times in five minutes; `announce_rate_target` and
`announce_rate_grace` on the transport node's interface raise the allowance.)

- A node that hangs off a transport node by LoRa keeps its path there, since
  the radio interface does not go away when the node restarts.
- The updater asks for the node's path again whenever a message goes
  unanswered. A path request is answered with an announce that the rate does
  not apply to.
- More than five restarts within the hour, through a Python transport node
  the node is linked to by TCP, can leave it unreachable until its announces
  are an hour apart again. Do not start an image a sixth time in a row; find
  out why it goes back.

## On a board for the first time

What the emulator and the host tests cannot show, what to look at on a
bench board with USB at hand before any node that is hard to reach gets
this, and what the first runs showed. They were on a Heltec V4.2 on the
bench, LoRa only (WiFi and Bluetooth off), charging, updated over one LoRa
hop at SF8 and 250 kHz from a gateway node with a backbone:

| Not shown without a board | What to look at | Seen on the first runs (2026-12-02) |
|---|---|---|
| The bootloader's way back on the real chip | Start an update and pull the power during the trial: the old firmware must run again, and `rgnode_update.py status` must say that the last update fell back | Not tried yet |
| Flash erases while the radio, WiFi and Bluetooth run: a sector erase stops the processor for tens of milliseconds | During `send` and while the image is built (a minute or so): does the node still route, does a phone on Bluetooth stay connected, does the reset counter stay where it was | No restart in a 90-minute `send` and the build; the main loop's longest pass as without an update (the hourly save, about 2.4 s); WiFi and Bluetooth not tried |
| Memory under the firmware's real load | `rgnode_heap_min_free_bytes` before and after an update | Internal RAM's low point 211 KB, 7 KB under a run without an update; PSRAM as without one |
| How long a signature check takes on the board, and so how fast pieces can come over a backbone | The time `send` takes over WiFi; pieces that did not fit the queue are sent again, so it only costs time | Not measured: the runs were over LoRa |
| Loss on a real LoRa hop, and the airtime the transfer takes | `send` with `--airtime`, against `rgnode_lora_airtime_seconds_total` of the gateway | A 94 KB difference: 378 messages, 3 pieces sent again, 90 minutes at `--airtime 5`; the gateway's airtime went from 2.7 % to 7.8 % |
| The battery level below which a flash write is no longer safe | Not known; an image is not started below 3.6 V unless charging | Not known |

On a V4, opening the USB serial port resets the board (the port's DTR and
RTS lines), and a reset during a trial goes back to the old image. Keep a
serial console closed from `activate` until the image is confirmed, or keep
one open throughout that does not open the port again.

A first run, on one board: flash the build over USB; set updater and key;
`info`; make a bundle from that build to a second build of the same source
with another version number; `send` it through the backbone; `activate`; and
then the same again with `activate --no-confirm` and the power pulled.

## Tests

No board is needed for any of these.

- `tests/native/run.sh` builds and runs `test_fw_bundle.cpp` and
  `test_fw_receiver.cpp` with the others, with the address and
  undefined-behaviour sanitizers on. They need `libsodium`.
  - The manifests and messages are `rgnode_bundle.py`'s and LXMF's own
    (`fw_vectors.py make`); what the node's code writes is read back by LXMF
    (`test_fw_bundle --emit | fw_vectors.py check`).
  - Manifests wrong in one way each; a good one with each single bit
    changed, cut at each length, and changed at random: never taken.
  - The receiver on a flash that is memory, which behaves as NOR flash does
    and can lose power in the middle of any write: a whole update to a
    confirmed image; pieces lost, repeated, out of order and damaged; a
    restart in the middle; **power lost at every single write of an
    update**; blocks and images that go bad in flash; every refusal; trial,
    confirmation, going back, and the records lost at each point; and tens
    of thousands of messages, restarts and power cuts in random order, in
    which the node must never start a slot that does not hold the image a
    signed manifest names.
- `tests/native/fw_real_images.sh OLD.bin NEW.bin ...` runs real app images
  through the same code on a flash the size of a V4's: the difference and
  the whole image, in 256-byte pieces, compared byte for byte with NEW.bin.
  Six pairs of releases from v1.0.49 to v1.0.54 pass.
- `tests/host_node/run_update.sh` builds the node's transport and update
  code for the host, on a board whose flash is two files, and runs
  `tools/rgnode_update.py` against it over Python Reticulum and LXMF
  (`update_interop.py`), through a transport node that requires stamps: a
  transfer with pieces lost and the node restarted half way; start, trial and
  confirmation; a stranger and a forged sender; a recorded activation played
  back, which its used-up ticket makes count for nothing; an image that restarts on trial, and one nobody confirms, each going
  back to the old image; and a node with LoRa only, updated through a node
  with a backbone. About ten minutes.
- `tests/qemu_update/run.sh` runs the update code on **an emulated ESP32-S3**
  (Espressif's QEMU) with the real bootloader, the V4's partition table and
  flash mode and 2 MB of PSRAM: a small program with `FwReceiver.h` and
  `FwEsp32Board.h` as the firmware has them, driven over the UART, updated to
  a second version of itself and back. Power cut (the emulator killed) four
  times while receiving and four times in the middle of building the image;
  an image on trial given up after a power cycle (on a board whose OTA data
  held nothing yet), after a crash, and when its trial runs out; a confirmed
  image still there after a power cycle; going back with the manifest alone;
  a whole image; what the board refuses; and a flasher's update on a board
  that runs from its second slot, which starts with the boot slot record and
  not without. Then the whole firmware, started once: without a radio,
  settings or a network it gets as far as its setup portal, which says the
  update code's part in the start does no harm. 39 checks, about five
  minutes. The emulator does not show timing, the radio or
  WiFi.
- `tests/fuzz/update/run.sh` fuzzes, with libFuzzer and the sanitizers, what reads
  bytes from the network before any signature is checked, a manifest's
  fields under a good signature, and a payload in the image builder. A run
  of fifteen minutes each on 2026-11-29 (190 million, 18 million and 5.5
  million inputs) found no fault. That is a short run, not the day the plan
  asks for.
- `tests/update_checks.py` checks the two tools without Reticulum: bundles
  made, read back and changed in any byte; the release key's file; a status
  and an info read from bytes; the time a message is on air; and the
  updater's way through a transfer with pieces lost.
