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
| The node's settings read and changed by the updater, and a restart ("Settings and a restart") | `NodeSettings.h`, `NodeSettingsBoard.h` | on a host, and against Python LXMF; on a Heltec V4.2 over LoRa (below) |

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
| 9 | payload format | 1: an xz stream holding a detools patch. 2: the same with an address map in front of the patch, for a difference only ("An address-aware difference") |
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

### What makes a difference large, and the link order

A difference is much larger than the change it carries. Between 2.0.7 and
2.0.8 about 8 KB of code was new, and the difference was 116 KB, 92 % of it
for program code that had only moved: new code pushes everything behind it
to other addresses, and every call, every constant load and every stored
address that points across such a move changes with it.

The framework's linker script puts a program's own objects first, so each
release moved nearly all of the libraries too (9,700 functions, by about 30
different amounts). The release builds (`custom_link_order =
libraries_first` in platformio.ini, done by `link_order.py`) put the
libraries first and the firmware's own code, constants and variables after
them, so the libraries stay where they are from one release to the next.
2.0.7 and 2.0.8 built that way differ by 68.8 KB where they differed by
116.0 KB: 41 % less. A single added line changes little either way (22.9 KB
to 20.1 KB): there it is the firmware's own code that moves.

- The first update from an image in the old order to one in the new order
  moves everything once: 150.8 KB for 2.0.8, more than a release.
- `link_order.py` changes a copy of the framework's `sections.ld` in the
  build directory and stops the build when that script does not look as it
  expects, as it may after a framework update.

### An address-aware difference (payload format 2)

What is left of a difference after that is the firmware's own code moving:
one added line was still 20 KB. In payload format 2 the node first rewrites
the addresses in its own image to where the same things sit in the new one,
and the patch is made against the image rewritten so. The xz stream then
holds an **address map** and, behind it, a detools patch as before; the
patch size in the manifest is that of both.

| | 2.0.7 to 2.0.8 | 2.0.8 with one line added |
|---|---|---|
| format 1, the framework's link order | 116.0 KB | 22.9 KB |
| format 1, libraries first | 68.8 KB | 20.1 KB |
| format 2, the framework's link order | 69.7 KB | 4.9 KB |
| format 2, libraries first | 43.8 KB | 4.2 KB |

The released V4 images as they are, in the framework's link order (the
whole bundle file, with its manifest):

| | Format 1 | Format 2 |
|---|---|---|
| 2.0.2 to 2.0.3 | 140.6 KB | 84.6 KB |
| 2.0.3 to 2.0.4 | 96.6 KB | 45.9 KB |
| 2.0.4 to 2.0.5 | 123.8 KB | 73.9 KB |
| 2.0.5 to 2.0.6 | 153.2 KB | 96.1 KB |
| 2.0.6 to 2.0.7 | 64.0 KB | 22.9 KB |
| 2.0.7 to 2.0.8 | 116.7 KB | 70.3 KB |

The map, all numbers little-endian:

| Bytes | |
|---|---|
| 4 | `RGA` and the byte 1 |
| 2, 2, 2 | how many regions (16 at most), ranges (16) and moves (1024) follow |
| 2 | 0 |
| 16 each | a **region** of the base image: its offset in the image, its size, the address its first byte is loaded at, and its kind (0: data; 1: Xtensa code). In rising order, none empty, none past the base image, none overlapping |
| 8 each | a **range**: a value from its low end up to, and not with, its high end counts as an address |
| 8 each | a **move**: an address, and how far (signed) everything from that address on has moved. By rising address. Before the first move nothing moved |

The rule, the same in `FwAddressMap.h` and in `rgnode_bundle.py`. A region
is taken in chunks of 4096 bytes from its start, each chunk on its own, so
that any part of the image can be rewritten without the parts before it. In
a chunk:

1. **Stored addresses.** Every 4-byte word that starts at an address
   divisible by 4 and lies whole in the chunk: when its value is an address
   (in a range), the shift for that value is added to it, and its bytes are
   *taken*.
2. **Instructions**, in a region of kind 1, from the start of the chunk
   while 3 bytes are left. A taken byte is stepped over. Otherwise the low
   4 bits of the byte say what stands there: 5 is a call (`CALL0`, `CALL4`,
   `CALL8`, `CALL12`), 1 a constant load (`L32R`), and 8 or more an
   instruction of 2 bytes; everything else has 3. For a call or a load none
   of whose 3 bytes is taken, the target is worked out as the processor
   does; when it is an address, the distance in the instruction is set to
   what leads from where the instruction is now (its address and its shift)
   to where the target is now (the target and its shift), if that is a
   whole number of words and fits the instruction.

Bytes outside every region stay as they are.

The rule looks at bytes and does not know where a function starts. It need
not: it does not have to find every address, nor only addresses. What it
misses or gets wrong is in the patch, and the image that comes out is
compared with the manifest's hash as any other. A map therefore cannot make
a node start a wrong image; a map that is not in order (the table above), or
missing, makes the build fail (reason 10).

`rgnode_bundle.py make --address-aware` finds the moves by itself, from the
two images: stretches of 16 bytes that occur once in each give where the
contents of a region went; the stored addresses of variables that have no
bytes in the image (the bss) give how those moved; and the matching is done
again on the image as rewritten so far, three rounds, because a stretch
with addresses in it matches only once they are right. A stretch is looked
for in every region of its kind, by address: the build tool cuts what goes
to RAM into segments where it suits the image's layout in flash, so two
builds of one firmware need not have the same segments in the same order.
When there are more moves than a map holds, the ones that hold for the
shortest stretches of addresses are left out. It needs ESP32-S3 app images.
It makes the plain difference as well and keeps the smaller bundle: a
change that moves nothing is as small without a map.

- **Only for nodes whose firmware knows format 2.** An older node refuses
  the offer (reason 4) and keeps running; nothing is sent to it. Updates
  *to* the first release with format 2 are format 1.
- While it builds, the node keeps the map (8.6 KB at most; 2 KB for a
  release) and one chunk (4.6 KB) in memory, beside what format 1 needs.
- The self-test at the start of a trial builds a small address-aware
  bundle too, so an image whose rewriting does not work is not confirmed.
- The node gives detools the first 8 bytes of the patch at once
  (`Builder::feed`). detools' C library works out how much patch follows
  its header (5 bytes for an image of this size) from where the header ends
  in the bytes it was just given; with the header in two parts it expects
  more patch than there is and calls a good patch corrupt at its very end.
  The stream comes out of the decompression in parts that end anywhere.
  With format 1 the header is the stream's first bytes and never came in
  two parts; behind a map it can, and did: one of 28 pairs of real images
  failed to build on the host for this reason (reason 10) before the node
  collected the bytes. `tools/rgnode_bundle.py` applies a bundle with
  detools' Python code, which does not have the fault, so it is
  `tests/native/fw_real_images.sh OLD.bin NEW.bin` that says whether a
  node builds a bundle: run it for the images of a release before its
  bundles go out.

### Making one

```
tools/rgnode_bundle.py keygen release.key          # once; asks for a passphrase
tools/rgnode_bundle.py pubkey release.key          # the public key, for the nodes' setup pages
tools/rgnode_bundle.py make --key release.key --board heltec_v4 --sequence 12 --label v2.1.0 \
      --base v2.0.0/rgnode_heltec_v4.bin --new v2.1.0/rgnode_heltec_v4.bin -o v2.1.0-from-v2.0.0.rgfw
tools/rgnode_bundle.py make ... --address-aware ...  # for nodes that know payload format 2: several times smaller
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
| `0x08` | settings request | the numbers of the settings asked for, a byte each |
| `0x09` | set settings | the trial's length in minutes (2; 0: the node's default), the values, ticket (4) |
| `0x0A` | confirm settings | change id (4), ticket (4) |
| `0x0B` | cancel settings | change id (4), ticket (4) |
| `0x0C` | restart | ticket (4) |

From the node, only ever in answer:

| Kind | | Bytes after the kind |
|---|---|---|
| `0x10` | status | state (1), reason (1), flags (1), sequence number running (4), update id in hand (4), progress (2), a bit for each piece held of the first block missing (2; receiving), ticket for the next command (4) |
| `0x11` | info | whether the hash is known yet (1), app slot running (1), size of the image running (4), the start of its SHA-256 (8), sequence number (4), the board's name with its length in front |
| `0x12` | settings | the values asked for, as many as fit |

A status is 20 bytes, so that the message it travels in is one LoRa frame:
127 bytes before encryption with the node's address and signature, the most
that fits. The battery is telemetry's to report; an activation on too little
is refused with reason 11 all the same.
A block is 16 pieces of 256 bytes; the last block of a payload may be
shorter, and so may its last piece.

**Progress** means, by state: the manifest's bytes held (offered), the first
block missing (receiving), sectors of the image written (building), the
minutes left of the trial (settings on trial). With reason 19 it is the
number of the setting that was not taken.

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
| 9 | new settings stored, about to restart with them | 9 | a block did not match its hash and is wanted again |
| 10 | new settings on trial | 10 | the image could not be built, or is not the one named |
| | | 11 | battery low |
| | | 12 | not ready to be started |
| | | 13 | not the update the node has |
| | | 14 | the flash did not take a write |
| | | 15 | busy: restarting or on trial |
| | | 16 | out of memory |
| | | 17 | the self-test failed |
| | | 18 | an old ticket: the command was not taken |
| | | 19 | a setting the node does not have, or a value it does not take |

The reason is about the last thing asked. The state and the update id are
about the update the node has in hand, which after a refused offer is the one
it had before. In states 9 and 10 the update id is the id of the change of
settings.

Flags: `0x01` the last update started was given up for the old image; `0x02`
the self-test passed (on trial); `0x04` charging; `0x08` the last change of
settings was undone.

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
how much is held, and not taken. A later part of an offer whose first part
the node does not hold is refused (reason 13): the updater then offers
again. With the last part the node checks, in this order, and writes
nothing until all of it holds:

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
patch, reading the base from the running image (in payload format 2: as the
address map in front of the patch rewrites it) and writing the new image to
the start of the unused slot, a sector for each pass of the main loop. Then
it reads the image back and compares its SHA-256 with the manifest's. Only
then is the update ready.

### Starting, and the trial

`activate` is taken for an update that is ready, on a battery that is not
low (3.6 V, or charging, or not measured). The node writes down what it
starts and for how long, sets the unused slot to start next, answers, and
restarts a few seconds later.

The new image runs **on trial**. It runs a self-test of the update code (a
signed manifest read and a changed one refused, two small payloads, a plain
and an address-aware one, each built into the image it is to give, a sector
of the staging area written and read back) and works as usual. It takes no
offers.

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
An activation is not sent again when that status says the node is back on
its old image and its last update fell back: the trial is over already
("Lost and late answers", below).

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
- An image on trial that opens the setup portal has its trial ended there
  too. A new image that finds no configuration (one that reads the saved
  settings wrongly, say) waits in its portal, which the main loop never
  reaches; up to 2.0.5 such an image stayed on trial for good.
- Building an image takes a 64 KiB dictionary and about 30 KB more for the
  decompressor, for the minute it lasts. On a board with PSRAM the core puts
  allocations of that size there.
- Telemetry carries the sequence number of the firmware running
  (`rgnode_firmware_sequence`) and the update state (`rgnode_update_state`).
- **Flashing over USB afterwards.** A node that was updated may be running
  from its second app slot. The flashers' update mode (`flash.py`, the web
  flasher) therefore writes, beside the app in the first slot, the record
  that makes the first slot start; settings are kept.

## Settings and a restart

The updater that may send a node new firmware may also read the node's
settings, change them, and restart it: with the same kind of message, from
the same listed address, each command with the node's ticket ("Which
commands count"). A node on a roof can have its Bluetooth turned on, its
airtime limit changed or its backbone moved without anybody going up.
`NodeSettings.h` is the settings, the values and the trial;
`NodeSettingsBoard.h` is where an ESP32 keeps them.

**What cannot be changed this way:** whether the node takes firmware updates,
the updaters it takes them from, and the release keys. They have no number
below and are changed in the setup page only. So an updater cannot make
another address an updater, or a key of its own a release key: who may
send the node firmware is decided by who can press its button.

**What this gives an updater's key.** Without a release key, an updater's
identity alone could send a node nothing it would run. With this it can
change the node's settings, and a change it confirms stays: it can turn a
radio off, move a node to another frequency, or point it at another
backbone. Keep the updater's identity as carefully as the nodes it is
listed on are hard to reach.

### The settings

Each has a number. A **value** on the wire is the setting's number, a
length, and that many bytes: a flag is one byte (0 or 1); a number is 1, 2
or 4 bytes, big-endian; a text is its bytes, none of them a control
character; an address is 16 bytes, or none for no address; a latitude or
longitude is 4 bytes, signed, in millionths of a degree; a limit in percent
is one byte, in tenths. These are the setup page's settings, kept where the
page keeps them, and a value is checked as the page checks it.

<!-- table: tools/rgnode_update.py's SETTINGS_TABLE -->
| Name in `rgnode_update.py` | Number | Value | |
|---|---|---|---|
| `name` | `0x01` | text, up to 32 bytes | the node's name |
| `wifi` | `0x02` | on or off | WiFi |
| `wifi_ssid` | `0x03` | text, up to 32 bytes | the network's name |
| `wifi_password` | `0x04` | text; read back as set or not set, up to 32 bytes | its password |
| `ethernet` | `0x05` | on or off | Ethernet through a USB adapter (V4) |
| `bluetooth` | `0x06` | on or off | Bluetooth peers (V4) |
| `backbone0` | `0x10` | on or off | backbone 0 |
| `backbone0_host` | `0x11` | text, up to 63 bytes | its host |
| `backbone0_port` | `0x12` | 1 to 65535 | its port |
| `backbone1` | `0x13` | on or off | backbone 1 |
| `backbone1_host` | `0x14` | text, up to 63 bytes | its host |
| `backbone1_port` | `0x15` | 1 to 65535 | its port |
| `backbone2` | `0x16` | on or off | backbone 2 |
| `backbone2_host` | `0x17` | text, up to 63 bytes | its host |
| `backbone2_port` | `0x18` | 1 to 65535 | its port |
| `backbone3` | `0x19` | on or off | backbone 3 |
| `backbone3_host` | `0x1A` | text, up to 63 bytes | its host |
| `backbone3_port` | `0x1B` | 1 to 65535 | its port |
| `tcp_server` | `0x20` | on or off | the local TCP server |
| `tcp_server_port` | `0x21` | 1 to 65535 | its port |
| `mdns` | `0x22` | on or off | mDNS |
| `mdns_hostname` | `0x23` | text, up to 32 bytes | the mDNS host name: a-z, 0-9, hyphens inside; empty for the node's own |
| `probe` | `0x24` | on or off | answering `rnprobe` |
| `lora_frequency_hz` | `0x30` | 137000000 to 1020000000 | in Hz |
| `lora_bandwidth_hz` | `0x31` | 7800 to 500000 | in Hz, one the radio has: 7800, 10400, 15600, 20800, 31250, 41700, 62500, 125000, 250000, 500000 |
| `lora_spreading_factor` | `0x32` | 5 to 12 |  |
| `lora_coding_rate` | `0x33` | 5 to 8 | 5 to 8, for 4/5 to 4/8 |
| `lora_tx_power_dbm` | `0x34` | 2 to 30 |  |
| `airtime_limit_15s_percent` | `0x35` | 0 to 25, in tenths | 0: no limit |
| `airtime_limit_1h_percent` | `0x36` | 0 to 25, in tenths | 0: no limit |
| `transit_limit_1h_percent` | `0x37` | 0 to 25, in tenths | for traffic passing through; 0: no limit |
| `lora_announces` | `0x38` | 0, 1 or 2 | which announces are broadcast on LoRa: 0 all; 1 none from the backbones (the node's own and its radio neighbours' still); 2 none, in access point mode (RETICULUM_BEHAVIOUR.md §17) |
| `ifac` | `0x40` | on or off | the interface access code |
| `ifac_name` | `0x41` | text, up to 32 bytes | its network name |
| `ifac_passphrase` | `0x42` | text; read back as set or not set, up to 32 bytes | its passphrase |
| `advert` | `0x50` | on or off | announcing the node for maps |
| `advert_latitude` | `0x51` | -90 to 90 | degrees, to six decimals |
| `advert_longitude` | `0x52` | -180 to 180 | degrees, to six decimals |
| `advert_jitter` | `0x53` | on or off | moving the announced place by about 0.5 km |
| `advert_ifac` | `0x54` | on or off | the access code in the announce |
| `telemetry` | `0x60` | on or off | telemetry |
| `telemetry_announce_hours` | `0x61` | 0 to 24 | hours between announces of the node's LXMF address; 0: the default |
| `telemetry_requester0` | `0x62` | an LXMF address, or `none` | an address that may ask for telemetry |
| `telemetry_requester1` | `0x63` | an LXMF address, or `none` | an address that may ask for telemetry |
| `telemetry_requester2` | `0x64` | an LXMF address, or `none` | an address that may ask for telemetry |
| `telemetry_requester3` | `0x65` | an LXMF address, or `none` | an address that may ask for telemetry |
| `telemetry_neighbours` | `0x66` | on or off | the tables of radio neighbours, with telemetry on ([RADIO_NEIGHBOURS.md](RADIO_NEIGHBOURS.md)) |
| `display_blank_minutes` | `0x70` | 0 to 255 | 0: the display stays on |
| `display_rotation` | `0x71` | 0 to 3 |  |
| `battery_guard` | `0x78` | on or off | the battery guard |
| `battery_guard_sleep_mv` | `0x79` | 2500 to 4500 | sleep below, in mV |
| `battery_guard_wake_mv` | `0x7A` | 2500 to 4500 | wake above, in mV |
| `battery_guard_check_minutes` | `0x7B` | 1 to 999 | minutes between looks while asleep |
<!-- end of table -->

A node without a part has no such setting: a V3 has no Bluetooth setting, a
build without the battery guard none of the guard's.

### Reading

A settings request names up to as many settings as fit a message. The node
answers with their values in the order asked, as many as fit one message;
the updater sees which came and asks for the rest (all 51 take three or
four answers). A setting the node does not have is answered with the length
`0xFF`. A password or passphrase is never sent: its value in an answer is
one byte, 1 when there is one and 0 when it is empty.

### A change, on trial

A wrong WiFi password or LoRa frequency sent to a node on a roof would cut
it off for good. So a change runs on trial, as a new image does:

1. **Set.** The node checks every value in the message first: a setting it
   does not have, or a value the setting does not take, and nothing at all
   is changed (reason 19, with the setting's number). Then it stores a
   record of the old values, stores the new ones, answers (state 9), and
   restarts after five seconds.
2. **On trial.** After the restart the node runs with the new values (state
   10) for the trial's length: 60 minutes unless the set says otherwise, at
   least 5, at most a day.
3. **Confirm**, and the new values stay. The updater does this as soon as the
   node answers it with the new values, which shows they did not cut it off.
4. **Otherwise the old values come back by themselves**, and the node
   restarts with them: when the trial's time is over; at any restart during
   the trial, whatever its cause (a crash with the new values among them);
   or at once on a cancel. The status then carries flag `0x08` until the
   next change.

The **change id** is the first four bytes of the SHA-256 of the values as
sent. Confirm and cancel name it, so that neither can end another change's
trial.

A change is one message: values of 268 bytes at most. A change of more is
made in two, each with its own trial.

The record of the old values is kept in non-volatile storage of its own
(`nodeset`), written before the new values are. A node that loses power
between the two comes up on trial with the old values still in place, and
the trial ends as any other.

While new settings are stored and the restart is ahead, or on trial, the
node takes no other change, no restart command, and no update: an offer or
an activation is answered with reason 15. And with an image on trial, being
built or about to start, it takes no change of settings and no restart
command, for the same reason: the restart would end that trial.

Saving the setup page during a trial ends the trial with what the page
saved: an operator at the node has the last word.

### A restart

The restart command restarts the node five seconds after its answer, and
nothing else. It counts with the ticket, as every command: a recorded one
sent again restarts nothing. The updater sends it once and does not send it
again with a new ticket when the answer is lost, because the node that
restarted has a new ticket and would restart a second time.

### On a board

Run on a Heltec V4.2 with LoRa only, through a gateway node, on 2026-12-05
(the build itself sent to it as an update, 105 KB in 97 minutes):

- all 51 settings read, in 5 seconds;
- a change confirmed: stored, the restart, on trial and the confirmation
  in 30 seconds, and the new value read back;
- a change nobody confirmed, on a 5 minute trial: the node put the old
  value back by itself and restarted, and its status said so;
- a restart on command;
- the first value set again and confirmed.

**After a restart the node's first answer to the updater can take
minutes**, there and after an update: 20 seconds once, 3½ to 4 minutes
four times, and 23 minutes without the updater announcing again. Later
answers come in a second or two. The node needs the way back to the
updater, which it gets from the updater's announce, and over LoRa that
announce comes through the gateway's limit on announces. So a trial is
better not set shorter than about ten minutes over LoRa. What exactly the
node waits for has not been read off a board's log yet.

**A node that acknowledges and does not answer** takes the updater's
messages and sends its answers along a way that does not work. The way back
comes from the updater's announces, which reach a node by every neighbour
it hears, whether or not that neighbour hears the node. Up to 2.0.3 a node
answers along the shortest of those ways for a day after the announce;
from 2.0.4 it notices the unacknowledged answer and asks its neighbours. A
node that holds no way back asks too, and takes the way of a neighbour that
answers, which is one that heard its question.

So for such a node the updater says as little as it can:
`rgnode_update.py --announce once` announces at the start only,
`--announce never` not at all (for an updater whose neighbours already hold
the way to it). The default, `again`, announces at the start and again each
minute while a node does not answer. Those on the way must have heard the
updater before: a node that never did cannot answer for it. With an updater
that never announced at all, a node behind a transport node did not answer
in 400 seconds; with one that announced once, before the node was there,
the whole update went through (`tests/host_node`, run `quiet`). Not run on
a board.

The case itself is played through on a host with the node built from
v2.0.2 (`tests/host_node/run_one_way.sh`; CONTRACT_TESTS.md, "A neighbour
that is heard and does not hear"): after one announce of the updater the
node gives no status, for as long as announces go on coming; a day after
the last one it is updated in one run of an updater that does not
announce. Two things it needs showed there. A neighbour that hears the
node must know the updater: one that had never heard it left the node's
question unanswered, and one announce followed by a quiet day put that
right. And the node does not take that neighbour's answer while the
announce in it is among the last 16 it took, of any destination: on a
channel that others use that is a matter of minutes.

An updater that is a client of a running Reticulum instance is known to
that instance from the moment it starts, without `--announce`: a client
registers its address with the instance it is a client of, and that does
not travel on. Seen with one such instance: after an ordinary start the
announce's copies came back from the neighbours within two seconds; with
`--announce never` none did, and the instance had the client's address.

Three more things are for a node that is reached at some hours only, over
a way that loses most of what is sent:

- `--hours 22-6` keeps the updater to those hours of the day (UTC).
  Outside them it waits, and the wait counts for no `--patience`.
- `rgnode_update.py update BUNDLE NODE` is send, activate and confirm in
  one run. A run that ended can be made again: the node says how far it
  is, and one found ready, or on trial with this update, is taken on from
  there.
- `--gates DIRECTORY` has `update` wait for the operator before each step:
  a file called `ask` before its first message to the node, `send` before
  the update is offered, `activate` before it is started.

`tests/host_node`, run `one-run`: the three waits, the update after them,
and one announce in all.

What cannot be done is an update without the node's answers. An offer, an
activation and a confirmation each carry the ticket of a status the node
sent, and data pieces are not acknowledged; so three answers at the least
have to arrive, and every block's status that does saves sending its
pieces again.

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
- A message that waits for its updater's key holds up none whose key is at
  hand: it is dropped once such a message is in the queue, and when the
  queue is full, a message that can be checked takes the place of the
  first that cannot. With two updaters listed, messages under the address
  of one the node has never heard, which anybody can send, would otherwise
  keep the other's waiting twenty seconds each, eight deep
  ([LXMF_LINKS.md](LXMF_LINKS.md)).
- An answer is sent with a receipt, and is not sent again. While the last
  answer to an updater went unacknowledged, the node keeps to the route of
  the updater's newest announce. If that is the route the answer took, it
  asks its neighbours for the updater's path, no more than once in 10
  minutes, holds the next answer up to 10 seconds for what they say, and
  takes the route of a neighbour that answers: a node that was moved, or
  whose neighbour is gone, otherwise goes on answering along a route that
  no longer works. The route it had comes back if the first answer along
  the neighbour's is not acknowledged either
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9, "The way back").
- **Over a link.** The messages can also come over a Reticulum link to the
  node's LXMF address, as LXMF's direct delivery sends them, and the
  answers then go back on the link: they follow the trail the link's
  request left and need no route to the updater, and the updater's
  announce need not have been heard, since the updater shows its key on
  the link. Everything else is the same: the listed updaters, the queue,
  the signature check, the tickets. An answer goes on a link only when the
  link's other end has shown that it is the updater the answer is for;
  otherwise it goes in a packet, as above. The node keeps three links,
  telemetry's among them ([LXMF_LINKS.md](LXMF_LINKS.md)).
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

```
tools/rgnode_update.py settings <node>                  # all its settings, or the ones named after it
tools/rgnode_update.py set <node> bluetooth=on transit_limit_1h_percent=9.5
tools/rgnode_update.py reboot <node>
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
- **Packet or link** (`--delivery`). `packet`: every message in a packet
  of its own, answered the same way, as up to 2.0.5. `link`: over one link
  to the node, set up with the first message and closed at the end of the
  run, with the answers coming back on it. `auto`, the default: over a link
  when one comes up, else in packets. A node that has never taken a link,
  as one on firmware up to 2.0.5, is tried twice and then left on packets
  for ten minutes. A node that has taken one is tried again with every
  message, which meanwhile goes in a packet: it may be restarting. After
  two answers that did not come over a link, the link is closed and the
  next message sets up a new one. A link saves 16 bytes a message and costs
  five frames once ([LXMF_LINKS.md](LXMF_LINKS.md)).
- **No answer.** After 15 seconds, or three gaps, the updater asks for a
  status; then again after 30 seconds, 1, 2, 5, 10 and 30 minutes, and every
  30 minutes for `--patience` (6 hours by default). Where answers take
  longer, the first wait is longer too (below).
- **`activate`** has the node start the image, waits for the new image to
  answer, checks that its self-test passed, and confirms it. With
  `--no-confirm` it leaves it on trial; `confirm` and `cancel` are the other
  two endings. `--trial` sets the trial's length in minutes.
- **`set`** sends the new values, waits for the node to answer with them
  after its restart, and confirms them; `--no-confirm` leaves them on trial,
  and `confirm-settings` and `cancel-settings` are the two endings. A
  password is better not written in a command line: `set <node>
  wifi_password` asks for it, and `wifi_password=@FILE` reads it from a
  file.

### Lost and late answers

The node answers each copy of a message that reaches it. When an answer
takes longer than the updater's wait, the updater sends the message again,
and the answer to the copy comes in later, while the updater waits for the
answer to its next message. Over LoRa an answer often takes longer than 15
seconds. A status does not say which message it answers, and nodes from
2.0.2 on are to be updated as they are, so the updater tells late answers
by what they say:

- **The first wait follows the answers.** The updater keeps the round trips
  of its last eight messages that went once, while no earlier answer could
  still come, and waits twice the longest of them before it sends a message
  again: 15 seconds at least (or three gaps), five minutes at most. After an
  answer to a message it had to send again, it keeps the wait that brought
  that answer until it has a round trip again (Karn's rule, as in TCP). The
  waits after the first are no shorter than the first. While the node
  restarts into a trial, the updater asks as before, from 15 seconds on: the
  node is silent then, not slow, and a trial can be five minutes short. What
  it waits then teaches it nothing.
- **Commands.** A command uses up the node's ticket, taken or refused, and a
  command with another ticket is answered with the node's ticket. So a
  status that still carries the ticket a command went with was sent before
  the node had the command. It is not taken for the command's answer. The
  one exception: from 2.0.3 a node refuses an activation during a change of
  settings as busy, and keeps its ticket. Once a command is answered with a
  new ticket, the old one is used up: a status that comes later with it is
  not taken for any answer, and does not set the ticket of the next command.
- **Pieces and offers.** After the pieces of a block, or an offer, a status
  that says all the status they went by says, the ticket too, is the answer
  to an earlier request sent twice. It is not taken.
- **The first part of an offer lost.** The node refuses the next part, as
  not the update it has, and the updater offers again, five offers at most.
  A ticket that runs out between the status and the offer ends the same
  way.
- **The answer to an activation lost.** The copy is answered with reason 18
  and the node's status. Restarting or on trial: the updater waits for the
  trial. Back on the old image, with its last update fallen back (flag
  `0x01`): the trial is over already, by a crash, a power cut, or a trial
  that ran out while the node could not be heard. The updater stops there,
  and does not start the image a second time. `status` shows the node, and
  `activate` starts the image again.

What is left:

- A late answer to a status, info or settings request can still be taken
  for the answer to the next request of its kind. The updater then goes by
  a status one round trip old: in `send`, that can mean pieces sent again
  that the node has, or a wait it did not need.
- After pieces or an offer, a late answer that does not say exactly what
  the status before them said is taken: the node changed between the two
  copies, say its ticket ran out. Pieces or an offer then go again, and each
  offer counts towards the five.
- Answers that overtake each other on the way (over two routes) can bring a
  status with an older ticket after one with a newer. A used-up ticket is
  passed over (above). But a status from before the node restarted into
  its trial can still come after the confirmation went, and be taken for
  its answer. The run then ends with an error, while the node may have
  kept the image. `status` shows which.
- The stop after an activation's lost answer also comes when the first copy
  was lost on the way and the ticket ran out before the second came, on a
  node whose earlier update fell back. Nothing was started then, and
  `activate` starts the image.
- Only a status that names the request it answers would settle all of this.
  That changes the messages on both sides, and is not done.

`tests/update_checks.py` plays each case through: a first part lost, every
status of a transfer coming in twice, a late status during an activation
and a confirmation, a trial over before the copy came, and the first wait.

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
- The updater also announces itself again when a node does not answer, no
  more than once a minute. A node needs the way back to the updater to
  answer it, and after a restart it may not have it: seen on two Heltec
  V4.2s, a gateway and a LoRa-only node, each on trial after an update and
  answering nobody for 13 and 23 minutes, until the next command was run
  and announced. With the updater announcing again, the first answer after
  a restart came in 3½ to 4 minutes over LoRa. Why the node's own request
  for the updater's path is not answered sooner is not established yet.
- From 2.0.3 an RGNode transport node keeps the same rate
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §13), and it counts the
  updater's announces like any other's: behind such a gateway the repeat
  announces are passed on while the allowance lasts (six, then about one an
  hour), and past that the node gets the updater's key and path by asking,
  which the rate does not apply to. The two have not run together on boards
  yet: the 3½ to 4 minutes above were measured through a gateway on 2.0.2,
  which kept no such rate.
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
  - `tests/native/fw_random_programs.sh [COUNT [SEED]]` has the node's code
    build address-aware bundles of generated program pairs (random sizes,
    segments cut and ordered alike or not, forwards and backwards, and now
    and then an image that has nothing of its base), each twice: as the
    firmware reads the stream and a few bytes at a time. 2,100 pairs with
    three seeds (2026-12-18): all built as meant.
  - `test_fw_receiver_pieces.cpp` is `test_fw_receiver.cpp` once more with a
    build that reads the payload a byte at a time and takes five bytes of
    patch at a time (`FWUPDATE_BUILD_IN_SIZE`, `FWUPDATE_BUILD_OUT_SIZE`),
    so that the address map and the patch's header arrive in parts.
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
  - An address-aware update (payload format 2) between two made-up
    programs laid out as an ESP32-S3 image, of which the second has a
    function, a text and a variable more: built byte for byte, also after
    a restart in the middle; ten bundles, properly signed, whose map or
    payload is wrong in one way each (no map, only a map, a region past
    the image, moves out of order, a map that does not fit the patch, …):
    nothing is built or started.
- `tests/native/test_fw_address_map.cpp`: the rule on chunks
  `rgnode_bundle.py` rewrote (calls, loads and stored addresses mixed,
  chunks that start off a word or are a few bytes long, the end of the
  address space, every value an address): the same bytes come out. Maps
  not in order are not taken. `fw_vectors.py chunks 20000 |
  test_fw_address_map --check` does the same on random maps and chunks,
  with moves that are not whole words and addresses at both ends of the
  address space.
- `tests/native/test_node_settings.cpp`, with the others: every kind of
  value taken and refused; a change confirmed, not confirmed in time,
  cancelled, and ended by a restart during its trial; a change refused whole
  for one bad value, a setting the board is without, or storage that fails;
  power lost between the record and the values; the setup page saved during
  a trial; a record that is not whole. `test_node_settings --table |
  settings_table.py` checks that the firmware, the updater and the table
  above have the same settings.
- `tests/native/fw_real_images.sh OLD.bin NEW.bin ...` runs real app images
  through the same code on a flash the size of a V4's: the difference, the
  address-aware difference and the whole image, in 256-byte pieces,
  compared byte for byte with NEW.bin. Six pairs of releases from v1.0.49
  to v1.0.54 pass; 2.0.7 to 2.0.8 in both link orders, and 2.0.8 with a
  line added, pass with the address-aware difference.
- `tests/host_node/run_update.sh` builds the node's transport and update
  code for the host, on a board whose flash is two files, and runs
  `tools/rgnode_update.py` against it over Python Reticulum and LXMF
  (`update_interop.py`), through a transport node that requires stamps: a
  transfer with pieces lost and the node restarted half way; start, trial and
  confirmation; a stranger and a forged sender; ten messages under the
  address of a listed updater the node has not heard, which do not keep
  the other updater waiting; a recorded activation played
  back, which its used-up ticket makes count for nothing; an image that restarts on trial, and one nobody confirms, each going
  back to the old image; and a node with LoRa only, updated through a node
  with a backbone. Then the settings (`--only settings`): read, all of them
  and a stranger's request unanswered; a change confirmed and read back; no
  update started during its trial; a bad value and a setting the board is
  without refused; a restart on command, and its recording played back; a
  change undone by a restart during its trial, one cancelled, and one whose
  trial runs out; and an update sent afterwards. About fifteen minutes in
  all. `--delivery link` has every updater of the runs send over a link
  (2026-12-12, rns 1.6.2, lxmf 1.3.2: as many checks as in packets, and
  all as they should be).
- `tests/qemu_update/run.sh` runs the update code on **an emulated ESP32-S3**
  (Espressif's QEMU) with the real bootloader, the V4's partition table and
  flash mode and 2 MB of PSRAM: a small program with `FwReceiver.h` and
  `FwEsp32Board.h` as the firmware has them, driven over the UART, updated to
  a second version of itself and back. Power cut (the emulator killed) four
  times while receiving and four times in the middle of building the image;
  an image on trial given up after a power cycle (on a board whose OTA data
  held nothing yet), after a crash, and when its trial runs out; a confirmed
  image still there after a power cycle; going back with the manifest alone;
  a whole image; what the board refuses; signed address-aware bundles whose
  map is not the patch's or is not in order, which fail without a wrong
  image and without memory lost; and a flasher's update on a board
  that runs from its second slot, which starts with the boot slot record and
  not without. Then the whole firmware, started once: without a radio,
  settings or a network it gets as far as its setup portal, which says the
  update code's part in the start does no harm. Then the same firmware in
  both slots with the second on trial: in its portal, it is given up when
  its trial is over, and the old image starts. 43 checks, about ten
  minutes. The emulator does not show timing, the radio or
  WiFi.
- `tests/fuzz/update/run.sh` fuzzes, with libFuzzer and the sanitizers, what reads
  bytes from the network before any signature is checked, a manifest's
  fields under a good signature, and a payload in the image builder. A run
  of fifteen minutes each on 2026-11-29 (190 million, 18 million and 5.5
  million inputs) found no fault. That is a short run, not the day the plan
  asks for.
- `tests/update_checks.py` checks the two tools without Reticulum: bundles
  made, read back and changed in any byte; address-aware bundles from small
  programs shaped as app images (`tests/native/fw_programs.py`), among them
  images whose segments are cut and ordered differently, maps that are wrong
  and still give the image, and a map that is full; the release key's file; a status
  and an info read from bytes; the time a message is on air; the updater's
  way through a transfer with pieces lost; and its lost and late answers
  ("Lost and late answers").
