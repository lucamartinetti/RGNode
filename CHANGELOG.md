# Changelog

RGNode is a derivative of RTNode ([jrl290/RTNode-HeltecV4](https://github.com/jrl290/RTNode-HeltecV4)),
itself a derivative of the RNode firmware. It split from RTNode at 82ae046,
RTNode's v1.0.54, and is maintained separately from here on; everything below
is a change made after that split. Changes are listed newest first; the format
follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## 2.0.11 (2026-12-26)

### Added

- **Radio neighbours.** Whom the node hears by radio, in two tables: the
  nodes heard directly over LoRa or Bluetooth, with their signal (RSSI and,
  over LoRa, SNR: last, smoothed, lowest, highest) and, for a program on
  another device, that device; and the nodes heard through a relay, with
  that relay, the hops and the signal of the last leg. Each entry says when
  it was first and last heard. Telemetry has one signal reading for the
  whole radio, whoever sent the packet. Only announces with a good
  signature are entered, which takes no signature check beside the one they
  get already. Off unless turned on, in the setup page under Telemetry or
  with the updater's `telemetry_neighbours` (`0x66`), and only with
  telemetry on. The tables go to the listed requesters when they ask, under
  the same checks and the same one reply a minute as telemetry. The node
  only listens: it sends nothing for them, and routing does not use them.
  Asked for with `tools/rgnode_telemetry.py neighbours`, or by `serve
  --neighbours`, which gives out Prometheus series for each node heard. Run
  on one board so far. Proposed by valeriogioia
  ([RADIO_NEIGHBOURS.md](RADIO_NEIGHBOURS.md);
  `tests/native/test_radio_neighbours.cpp`,
  `tests/host/test_radio_announces.cpp`, `test_neighbour_request.cpp`).

## 2.0.10 (2026-12-19)

### Fixed

- **A link to a node behind a relay.** Two faults that cost a link through
  a relay on LoRa its packets, where a packet of its own to the same node
  got there. Both were found and measured on a host, with a channel that
  models airtime and collisions; on radios the gain is not measured yet
  (`RETICULUM_BEHAVIOUR.md` §3):
  - At every packet on a link that ended at the node, or on a link between
    others that it heard, the node sent a path request for the link's id,
    which nothing can answer. It went out as the packet came in, which is
    when the other end sends the link's next packet; the two ends of a link
    through a relay do not hear each other, and the frames collided at the
    relay. No path is asked for a packet on a link now
    (`tests/host/test_link_path_request.cpp`).
  - A packet on its way to another relay went into the duplicate filter. A
    node that heard the gateway send a link request to the relay then
    dropped the relay's copy as a duplicate and never answered. Such a
    packet is dropped before the filter, as in Reticulum
    (`tests/host/test_other_relay_copy.cpp`).
- **A link that came up and carried nothing.** A gateway that heard a far
  node's proof of a link request straight from it, before the relay the
  link runs through passed it on, sent that first copy on with its shorter
  hop count. The side that asked for the link then expected everything a
  hop sooner than the relay could deliver it, and dropped it. A link's proof
  is passed on only with the hop count of the link's own way now; the
  relay's copy brings the link up. Found and measured on a host; not seen
  on radios yet (`RETICULUM_BEHAVIOUR.md` §3,
  `tests/host/test_link_proof_hops.cpp`).

## 2.0.9 (2026-12-18)

### Added

- **A review before the setup page saves.** Save & Reboot now opens a
  dialog that lists only the settings that changed, each with its value
  before and after; for a password or passphrase it says only whether it
  will be set, replaced or removed. Cancel goes back to the form with the
  edits kept. With no change it says so, and the node can still be
  restarted. The field for a setup WiFi passphrase of one's own is shown
  only when that choice is selected (`PortalReview.h`, with browser tests
  in `tests/test_portal_review.py`).
- **Address-aware firmware updates (payload format 2).** Most of what was
  left of a difference was the firmware's own code moving: every call,
  constant load and stored address pointing across a move changed. A node
  can now rewrite the addresses in its running image to where the same
  things sit in the new one, from a short map at the start of the payload,
  and the patch is made against that (`FwAddressMap.h`;
  `rgnode_bundle.py make --address-aware`, which finds the moves from the
  two images and keeps the plain difference when that is smaller). With
  the libraries first, 2.0.7 to 2.0.8 is 43.8 KB where it was 116.0 KB, and
  a release with one line added 4.2 KB where it was 22.9 KB. The image
  built is checked against the manifest's hash as before, and the
  self-test of an image on trial builds an address-aware bundle too. Only
  a node running this firmware or a later one takes such a bundle; an
  older one refuses the offer ("a format the node does not know"), so the
  update *to* this release is a plain one. Host tests against the tool's
  own rewriting (random maps and chunks too), on 28 pairs of real images,
  on an emulated ESP32-S3, and fuzzed. The pairs of real images found a
  fault in detools' C library that a patch behind a map can meet (a header
  given to it in two parts makes it call a good patch corrupt); the node
  now gives it the header at once, and a test builds everything from a
  stream that arrives a few bytes at a time.
  ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "An address-aware
  difference".)

### Changed

- **Smaller firmware updates: the libraries first in the image.** A
  difference between two releases was mostly program code that had only
  moved, because the firmware's own code came first and every release
  pushed all the libraries behind it to new addresses. The V3 and V4 builds
  now link the libraries first and the firmware's own code, constants and
  variables after them (`link_order.py`, `custom_link_order` in
  platformio.ini). 2.0.7 and 2.0.8 built this way differ by 68.8 KB where
  they differed by 116.0 KB. The first update onto the new order moves
  everything once and is large (150.8 KB from 2.0.8 to the same code in the
  new order). ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "What makes a
  difference large, and the link order".)

### Fixed

- **The setup page could change a saved value by itself.** When the saved
  bandwidth, telemetry announce interval or display blanking timeout was
  not one of the choices in its list, the page showed another one, and
  saving any other setting stored that one. The page now adds the saved
  value to the list and selects it.
- `test_transit_far` failed now and then on a slow machine: the full
  stamp of its path requests was not always made before the test looked.
  They now carry the cheap stamp other tests use.

## 2.0.8 (2026-12-17)

### Added

- **The way back, in every telemetry reply.** A collector saw that a node's
  replies stopped coming, and not which way they went. Each reply now says
  the route it goes by, as the node writes it: the hops to the requester,
  the neighbour it goes through (the start of its transport id, in the
  `next_hop` label; `none` for a requester next to the node), the side it
  goes out on, and the age of the requester's announce the route came with
  (numbers 50 to 53). Two counters since the node started: answers in a
  packet of their own that were not acknowledged (54), and the routes
  dropped or put in doubt for them (55). A reply on a link says only its
  side. These come first in a reply. Nothing about the routes changes:
  the node only reports them.
- **Firmware update progress.** While a node receives an update, its replies
  carry the blocks stored, the blocks in all, and the pieces stored of the
  block coming in (56 to 58).
- **The chip's temperature**, in whole degrees, in the temperature slot of
  Sideband's battery sensor, which was nil; the collector gives it out as
  `rgnode_chip_temperature_celsius`. It is read once a reply with the
  ESP-IDF's driver, which shares the radio's lock on the sensor; not with
  the old call that hung a WiFi board (Power.h). That read has not run on
  a board with WiFi on, so only a node with WiFi off sends it by default;
  with WiFi on the slot stays nil. Built with `-DTELEMETRY_CHIP_TEMPERATURE`
  a node sends it with WiFi on too, and built with
  `-DTELEMETRY_CHIP_TEMPERATURE=0` the slot stays nil.
- **What the node did, counted** (numbers 59 to 71), from the node's start:
  announces received, sent on, kept off LoRa by the LoRa announces setting,
  and dropped for their stamp; path requests taken in, answered, and passed
  on; routes learned and next hops changed; packets relayed; duplicate
  packets dropped; LoRa frames with a bad CRC (boards with an SX1262); and
  the times a frame waiting to go out found the channel busy. Path requests
  left unanswered are not sent on their own: they are those taken in less
  those answered and those passed on. Counting only: nothing the node does
  changes.
- The collector (`tools/rgnode_telemetry.py`) reads all of these. An older
  collector passes over the new numbers and reads the battery as before.
  TELEMETRY.md explains each, with PromQL.

### Changed

- **Not every value in every reply.** With every value at its largest a
  node's values take 313 to 374 bytes, and a reply has room for 284. The
  LoRa settings now go in the first reply to each requester after the node
  starts, in the first after they change, in the next after a reply that
  carried them was not acknowledged, and otherwise in every fourth; the
  collector gives out the last ones in between. The counters go in two
  groups, both in a reply with room for them, in turns in one without.
  The other values go in every reply and are never left out, where a reply
  too large left out its last values before. The serial log's reply line
  says which groups went (TELEMETRY.md, "Not in every reply"). An older
  collector shows the settings only from the replies that carry them.
- **A route taken in doubt is on trial.** After an unacknowledged answer
  the node asks its neighbours for the way back and takes the first answer
  from a neighbour other than the failed route's (2.0.4). On a way that
  loses many packets that was often a neighbour heard well that held a
  route leading nowhere, and the route that worked was dropped for it: the
  answers then went the dead way until the node asked again, ten minutes
  later at the soonest. Now the route it replaced is kept aside until the
  first answer along the new one is acknowledged; if it is not, that route
  goes and the old one comes back. In a simulation of the node's code with
  a near neighbour losing 30% of packets and a far one holding a dead
  route, an updater's answers arriving went from 39% to 56%, and the
  blocks a node took an hour fivefold; with the far route working, or
  after a move, nothing changed. A route dropped so counts in
  `rgnode_route_doubts_total` (RETICULUM_BEHAVIOUR.md §9).

### Fixed

- **A packet receipt's timeout callback never ran.** The branch that calls
  it was empty; Reticulum calls it. Nothing set one before
  (MICRORETICULUM_BUGS.md, bug 11a).

Tests: `tests/native/test_metrics.cpp` weighs twelve replies in a row with
every value at its largest, for five kinds of node, and fails should a
value of every reply be left out, the settings not go when due, or a group
of counters be left out of two replies in a row; when the settings go, and
the turns of the counters; the temperature in the battery sensor; each
transport count where the node does what it counts
(`tests/host/test_activity_counts.cpp`), and the busy waits
(`tests/native/test_csma.cpp`); any values packed for any room
(`tests/fuzz/fuzz_metrics.cpp`); the way back with no route, by
relays, from a neighbour, over a link and after a doubt, with the two
counters (`tests/host/test_reply_route.cpp`, `test_lxmf_links.cpp`); a
route taken in doubt kept, given back, or ended by a newer announce, on a
way that loses packets (`test_lossy_way_back.cpp`, which fails on the
rule before); the
update's progress (`test_fw_receiver.cpp`); the collector's reading of each,
and its keeping of the settings (`tests/collector_checks.py`,
`lxmf_vectors.py`), and the run against
Python Reticulum 1.6.2 and LXMF 1.3.2 (`telemetry_interop.py`).

## 2.0.7 (2026-12-14)

### Added

- **Which announces go on LoRa.** A gateway put every announce its
  backbones handed over, and those of its radio neighbours, on the channel,
  up to the 2% announce cap, all day. Gateways in range then learned
  internet destinations by radio through it and pulled their traffic across
  the channel. A new setting, "LoRa announces" on the setup page and
  `lora_announces` (`0x38`) for the updater, takes three values: all (0, the
  default, as before); none from the backbones (1): no announce whose route
  leads to a backbone, while the node's own and its radio neighbours' still
  go; none (2): Reticulum's access point mode, no announce at all, the
  node's own included, and paths heard by radio expire after 6 hours
  instead of 24. Path responses go whatever the value, so radios still find
  any destination by asking. Kept in NVS (namespace `radio`), applied at the
  next start (RETICULUM_BEHAVIOUR.md §17). The firewall mode had ignored
  interface modes for announces altogether; it now applies access point
  mode. Tests: `tests/host/test_lora_announces.cpp` (34 checks), the
  settings table.

## 2.0.6 (2026-12-13)

### Added

- **A passphrase for the setup WiFi.** Anyone who joined `RGNode-Setup`
  could read and change every setting. The setup page has a new choice,
  Setup Access: the network stays open (the default, as before), or asks
  for a passphrase the node makes anew each time setup starts, or for one
  of the owner's. The network is then WPA2, so joining it is the sign-in
  and what is typed into the page is private on the air; the page has no
  sign-in of its own. A passphrase the node made is on the display, in
  three groups of four characters and as a QR code a phone joins the
  network from (the open network has its QR code too), and on the USB
  serial console; one of the owner's is shown nowhere, except on the
  serial console when `?` is typed there during setup. A saved passphrase
  that is damaged gives a made one, never an open network, and when the
  access point does not come up asking for its passphrase no page is
  served and the node restarts. The choice is kept in NVS (namespace
  `setup`), not in the EEPROM image, which has no free bytes left. Tests:
  the rules on a host, and on an emulated ESP32-S3 the choice saved and
  read back through the node's storage, the passphrase from the chip's
  random numbers and the display, with the QR code read back by a
  decoder. Not run on a board: QEMU has no WiFi, so the access point
  itself, and a phone's camera on a real display, are untried.
- **Telemetry and updates over a link.** The node's LXMF address takes
  messages over a Reticulum link, as LXMF's direct delivery sends them, and
  answers on the link. An answer on a link follows the trail the link's
  request left, as an acknowledgement does, so the node needs no route to
  whoever asks and need not have heard their announce: a node that
  acknowledged its collector's requests across a public network and whose
  replies never came back can be asked that way. `rgnode_telemetry.py` and
  `rgnode_update.py` have `--delivery auto|packet|link`. Left to choose,
  the collector asks the way a node last answered, over a link after a
  request in a packet left unanswered, and in a packet again only a node
  that has answered one; the updater uses a link when one comes up.
  Messages in a packet of their own work as before, both ways round: older
  tools with this firmware, these tools with older firmware. The node
  answers four link requests at once and then one a minute, keeps three
  links, closes one whose other end has not shown within 30 seconds that
  it is a listed requester or updater, and answers on a link only when its
  other end has shown that it is the peer the answer is for. A link that is
  being set up keeps its place against new link requests. The collector
  has a new gauge, `rgnode_telemetry_reply_over_link`. Run against Python
  Reticulum 1.6.2 and LXMF 1.3.2 on a host, not on a board
  ([LXMF_LINKS.md](LXMF_LINKS.md)).
- `tools/rgnode_telemetry.py` records whether a node confirmed receiving a
  request (LXMF's delivery proof): the new counter
  `rgnode_telemetry_confirmed_total`, and in the log of `serve` "no answer,
  request confirmed after … s" or "no answer, request not confirmed". A
  request confirmed and not answered arrived, and its reply did not come
  back; before, the two could not be told apart
  ([TELEMETRY.md](TELEMETRY.md)).

### Fixed

- **The LoRa frequency in the setup page.** A frequency pasted with a
  space after it could be saved as another one (`869.525 ` as
  869000525 Hz), and the page showed the saved frequency rounded to three
  decimals, so that saving any other setting could move the radio's
  channel. The field takes MHz with a point or a comma and up to six
  decimals, or whole Hz, with spaces around it ignored; it is checked in
  the browser and on the node, and a frequency the node refuses is
  refused before anything is stored. The page shows six decimals. The
  range is the one the update channel's `set` has, 137 to 1020 MHz.
- `tools/rgnode_update.py`, left to choose how it sends (`--delivery auto`,
  the default): after a link that did not come up, the message that
  followed could be lost, and the ones after it were sent again late.
  Reticulum drops its path to a node when a link to it did not come up,
  and what the updater sent next went out with no path. And the seconds
  the link took were counted as the node's time to answer, so the updater
  then waited twice that long before it sent a message again. It showed
  with a node on firmware up to 2.0.5, which takes no link: every ten
  minutes, when the updater tries one again. The updater now waits for
  the path to be back, and starts its clock after the link.
- A path request for the node's interface discovery address was answered
  with an announce without app data, and a receiver that had the node's
  name and radio settings from an advertisement lost them. The answer is
  now the advertisement as last sent. The address is the node's own from
  the start and silent until the first advertisement is ready, and it goes
  silent again when an updater changes the settings, until the restart
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §5).
- A destination of the node's kept every answer it gave to a path request
  until its next announce, which for the discovery address can be six
  hours later: a burst of requests could use up the heap. It keeps the
  last 8 now, and lets them go under heap pressure.
- An image on trial that opened the setup portal was never given up. The
  trial's end was looked at in the main loop only, and the portal runs
  before it: a new image that found no configuration (one that read the
  saved settings wrongly, say) waited in its portal for good, on trial,
  with the old image never started again. The portal's loop now ends the
  trial, of an image and of a change of settings, and an image the update
  code is not watching is given up after the trial its activation set
  (it was the default of six hours). Seen and checked in the emulator
  (`tests/qemu_update`, where the emulated portal now runs its loop
  without an access point); not run on a board.
- A link request that asks for an MTU below Reticulum's own 500 bytes,
  which no Reticulum sends, had the node work out a negative size for the
  link's packets in an unsigned number. Such a request is now dropped, as
  Reticulum fails it when the link's proof does not fit. No destination of
  the node's took links before this release, so it could not be reached;
  found by fuzzing once the LXMF address did
  (`tests/host/test_link_mtu.cpp`).
- A telemetry request or an update message under a listed address whose
  announce the node has not heard waits up to 20 seconds for the key.
  Meanwhile a telemetry request the node could have checked was turned
  away as "busy", and an update message waited behind it, up to eight
  deep. Anybody who knows a listed address can send such messages. One
  whose key is at hand now goes first: the waiting request gives way, and
  in the update queue the head does, and a full queue gives the place of
  the first message that cannot be checked
  (`tests/host/test_lxmf_links.cpp`; `not-kept-out` in
  `tests/host_node/update_interop.py`).
- The LXMF address's own upkeep (its announce, the firewall mentions) ran
  only in a pass of the main loop with no message in hand, so messages
  arriving at every pass, as they can over a backbone, held it up. It now
  runs on every pass; a pass that announces does no step of a message.

### Changed

- On a slow interface (LoRa) the discovery address answers path requests
  only within the announce cap: its answer is the whole advertisement, two
  LoRa frames ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §7).

## 2.0.5 (2026-12-08)

### Fixed

- `tools/rgnode_update.py`: a lost first part of an offer ended `send`
  with "not the update the node has". A node that did not get the first
  part refuses the next one so; the updater now offers again, five offers
  at most. A ticket that ran out between the status and the offer ended
  `send` the same way.
- `tools/rgnode_update.py`: when the answer to `activate` was lost and the
  trial was over before the copy came (the new image crashed, the power
  went, or a short trial ran out while the node could not be heard), the
  updater sent the activation again with the node's new ticket, and the
  image that had just failed started a second time. The copy's answer
  says the node fell back; the updater now stops there.
- `tools/rgnode_update.py`: an answer that took longer than 15 seconds
  made the updater send its message again, and the answer to the copy was
  taken for the answer to its next message. Over LoRa answers often take
  that long. Replayed on the receiver's code with every answer taking 20
  seconds, `activate` gave up on a late "ready" while the node restarted
  onto the trial, which then fell back unconfirmed; with 40 seconds every
  block went three times. The updater now waits twice the longest of its
  last eight round trips before it sends again (15 seconds to five
  minutes; while the node restarts into a trial, 15 seconds as before);
  after a command, it does not take a status that still carries the
  ticket the command went with, or a ticket an earlier command used up;
  after pieces or an offer, it does not take the very status they went by.
  Nothing changes on the node: nodes from 2.0.2 on are updated as they
  are. What is left is in [FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "Lost
  and late answers".
- A copy of an announce one hop farther than the node sent it, heard
  before its retry, did not end the retry, as Reticulum's rule has it: the
  node compared with the time the pending entry was made, not the time of
  the retry, so the check never held. It now does, and the node stops
  retrying announces a node beyond has passed on. Only copies of the same
  announce count, for this rule and for the copies at the node's own hop
  count: in Reticulum an older announce passed on ends the retry of a newer
  one (F4 in the Reticulum findings; RETICULUM_BEHAVIOUR.md §3).
- A node that asked for a path while its neighbour waited to pass the
  destination's announce on got the answer, a path response, first, and
  then dropped the neighbour's broadcast of that announce as heard before.
  A path response is never passed on, so the announce stopped there: nodes
  further on heard of the destination only at its next announce. Reticulum
  does the same. The node now takes that broadcast and passes it on, once
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §16). Found with a
  model of Reticulum's routing and replayed on the node's stack.
- An announce that ingress control held during a flood
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §1) came back one hop
  farther than it was when it was let in: it was held with the node's own
  hop already counted, and the hop was counted again. So it was passed on
  one hop too far. If a path response for its destination had been taken
  while it was held, it was refused as older and farther, and not passed
  on. One held from 4 hops away on LoRa, the distance limit (§10), came
  back as 5 and was dropped. It is now held with the hop count it came
  with. Interfaces with an access code (IFAC) were not affected. Found by
  replaying counterexamples from a model of Reticulum's routing
  ([reticulum-model](https://github.com/lucamartinetti/reticulum-model)) on
  the node's stack.
- After a neighbour moved out of range, the node kept passing packets for
  a destination through it for up to a day: of its up to three routes it
  used the one with the best link speed over hops, and the gone
  neighbour's was a hop shorter than the way the destination's newer
  announces came. The node now uses the route of the newest announce, as
  Reticulum does, also when it is longer; link speed over hops decides
  only between announces emitted in the same second. The other routes are
  kept behind it. While a reply is unacknowledged the node keeps the route
  it uses ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9); that was
  the route taken last, which after a late copy of an older announce was
  the older's. Routes saved for a restart come back with their announce's
  time, and a copy of an announce heard before the restart is still a
  replay (§16). Found with a model of the node's routing and replayed on
  the node's stack, as were the next two.
- An older announce, heard after a newer one over no more hops, was taken,
  and replaced the newer one waiting to be passed on: the nodes behind got
  the older announce. As in Reticulum, while a destination has a route only
  an announce emitted after the newest heard is taken. A broadcast that
  waited while its destination answered a path request is still taken and
  passed on: Reticulum drops it, though a path response is never passed on
  (§16).
- Two copies of an announce passed on by neighbours with the node's own
  hop count, heard before the node's own first send, ended it: the node
  never passed the announce on, on any interface, so its backbone, BLE or
  AP side did not hear it from this node. As in Reticulum, such copies now
  end only the retry, once the node has sent (§3). Reading the pending
  entry after it was erased at the second copy was a use after free; it is
  no longer read.
- A destination heard both by radio and on the backbone: what the
  backbone's server sent through a gateway for its radio side was dropped
  as leading back where it came from, and the server's path request went
  unanswered, the gateway's backbone route being the one used. Both now
  take the gateway's route that is not on the backbone, if there is one
  (§3). Seen on a gateway with 2.0.4.

- Announces over Reticulum's size limits were taken: a frame over the
  500-byte MTU, or a header-1 announce over 484 bytes, which leaves no room
  for the transport id a transport node adds when it passes it on.
  Reticulum 1.6.1 drops both as protocol violations; the node now does too.
  And the largest announce Reticulum allows, 484 bytes with header 1, was
  passed on one byte short: building the copy, the node held its data to
  the MDU (464 bytes), so the copy's signature no longer verified and no
  node after it took it. An announce may now fill the MTU. Such announces
  need about 285 bytes of app data, far more than LXMF's, so they were
  rare. Found by giving the node and a Reticulum 1.6.1 node the same
  generated announces, 90,000 of them, and comparing what each took and
  passed on.
- A damaged path table could make the node read past a buffer at every
  start: a key longer than a destination hash filled the key buffer without
  its end. A shorter key took the tail of the key before it, so its path
  came back under another destination. An entry whose key is not a
  destination hash is now skipped.
- A cached announce cut short, as a power cut while it is written leaves it
  (files are written in place), was read past its end: the JSON reader was
  given no length. Paths restored at boot read their announces this way,
  and so does every answer to a path request from the cache. The reader is
  now given the length; the path behind such a file is dropped, as for a
  missing announce.
- A path restored at boot reads when its announce was emitted from the
  cached announce (since the route choice above); one cut short, though
  whole as a file, was read past its end, and its path restored on an
  announce that could not answer a path request. Such a path is now
  dropped, as for a missing announce.
- Reading the path table at boot waited a second for bytes past the end of
  the file (a Stream's timeout). Files no longer wait.

These were found by fuzzing what a node reads back at boot
(`tests/fuzz/fuzz_persist.cpp`, now run with the other fuzz targets) and
are covered by host tests (`test_announce_size`, `test_persist_damaged`).

- A receipt for a packet the node sent (its LXMF answers are watched by
  them) stayed in the list after its proof came or it timed out: the loops
  meant to take it out went over the wrong list. A receipt still waiting
  was failed once 20 more packets had been sent, answered or not, and every
  proof heard went through all twenty. A concluded receipt now leaves the
  list, as in Reticulum.
- A copy of a path request the node had answered, passed back by a
  neighbour, could be answered again: when the list of request tags was
  full the node let go of the lowest tags, not the oldest. As in Reticulum,
  a full list now becomes the previous one and both are checked.
- `Bytes::mid()` with a length near the largest number read past its
  buffer, and an odd number of hex digits read a byte past its string.
- For links that end at the node, as Reticulum has them (none of the
  firmware's own destinations takes links today; these are the library's
  part):
  - The MTU a link request asks for is held to what its interface carries,
    and the link's proof confirms it in signalling bytes. The node took the
    MTU as asked and sent a proof without them, so the two ends could use
    different MTUs.
  - The link's packets, the proof first, go out on the link's interface
    only. They went out on every interface, LoRa and the backbone included.
  - A packet for the link heard over another interface no longer keeps the
    same packet from being taken when it comes over the link's own.
  - The link's RTT packet no longer goes on to be read as a close request,
    and a link is closed once: the closed callback ran again at every
    teardown.
  - The proof of a packet sent over a link is checked and taken. The check
    was stubbed out, so such a packet's receipt always timed out; behind
    the stub, any signature was taken.

These come from upstream microReticulum, checked up to 5dd9af9
([MICRORETICULUM_BUGS.md](MICRORETICULUM_BUGS.md) §10), and are covered by
host tests (`test_receipts`, `test_pr_tags`, `test_bytes`, `test_link_mtu`,
`test_link_interface`, `test_link_close`, `test_link_proof`).

### Changed

- Timers as Reticulum 1.6.2 has them (the node still had upstream
  microReticulum 0.2.4's): a packet passed on is remembered for its proof
  3 minutes, not 30; a path request the node made is remembered 45 s, not
  10 s, so an answer from beyond the distance limit
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §10) that takes longer
  than 10 s is still taken; a path response waits 0.4 s, not 0.35 s; a
  path request to find a destination again after a link request to it was
  never proven goes at most every 20 s, not 5 s; and a link that ends at
  the node has 5 s of grace before it goes stale, not 2 s. Test:
  `test_timers`.

- What Reticulum 1.6.2 changed, the node now does too
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §5 and §8):
  - **Stamps are required.** The node drops path requests and announces
    whose network stamp is missing or too weak, on every interface, as
    Reticulum 1.6.2 does and cannot be told not to. A phone on Reticulum
    from before 1.6, or one that does not stamp, finds no path through the
    node and is not found through it; the node no longer stamps such a
    phone's path requests for it. Built with `RNS_REQUIRE_STAMPS=0`, the
    node keeps the ways of 1.6.1.
  - **Nothing of its own without a stamp.** An announce of the node's own
    waits for its stamp (minutes, the first time a destination announces;
    the stamp is kept), and a path request of its own that cannot have one
    is not sent.
  - **One announce a second.** An announce of the node's own made in the
    same second as the one before it goes 2.5 s later; another one while
    it waits is dropped.
  - **Interface discovery stamps** are made over the infohash itself, as
    1.6.2 makes them, which 1.6.1 also takes. The 20 rounds of HKDF before
    them, which 1.6.0 and earlier look for, are gone from 1.6.3. A stamp
    kept from before is made again.
  - The tests run against Reticulum 1.6.2 and LXMF 1.3.2.
- The telemetry collector (`tools/rgnode_telemetry.py serve`) keeps a
  reply that comes after its request was given up. It waited two minutes
  for each reply and logged a later one as "answers no request: ignored",
  so a node whose replies took longer over a slow way gave no reading at
  all. Seen with a node reached over a public gateway: its one reply in a
  day came by radio, five minutes after the request, and was thrown away.
  A late reply is now a reading, logged as `answered late`, with the time
  since the node's last request as its answer time; it brings no sooner
  announce when the node's next request goes unanswered.

## 2.0.4 (2026-12-07)

### Fixed

- A node that was moved, or whose neighbour was gone, went on answering its
  telemetry requesters and updaters along the old route for up to a day,
  while their requests reached it through another neighbour: every request
  made the routes through the interface it came over count as fresh, the
  one that no longer worked too, and of its up to three routes the node
  prefers the one with the fewest hops. Seen on a Heltec V4.2 moved out of
  direct reach of its collector: requests that arrived through a public
  gateway were proved, and no reply came back. A reply now asks for an
  acknowledgement, and while the last one went unacknowledged the node
  keeps to the route of the requester's newest announce, as Reticulum
  does. If that is the route the reply took, the node asks its neighbours
  for the requester's path, no more than once in 10 minutes, holds the
  reply up to 10 seconds, and takes the route of a neighbour that answers,
  though the announce that neighbour answers with is one the node has
  heard: the replay check alone would have kept the failed route until the
  requester's next announce. The failed route's own neighbour answers too,
  and usually first; its answer is not taken. A route whose replies are
  acknowledged is left alone, and no route is dropped for want of an
  acknowledgement alone
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9, "The way back",
  which also lists what Reticulum and LXMF do differently). Checked among
  Python transport nodes on a host, where 2.0.3 loses every reply after a
  move and this answers from the second request on
  ([CONTRACT_TESTS.md](CONTRACT_TESTS.md)).
- A proof without a packet hash was checked against every receipt the node
  had open, a signature check each. It is now checked against the receipt
  of the packet it is addressed to. It mattered little while the node asked
  for few receipts; with one for each reply, every proof passing through a
  node would have cost it a signature check.

### Changed

- `tools/rgnode_telemetry.py serve` announces sooner, once, when a node
  that had been answering leaves every request of a round unanswered: no
  sooner than an hour after its last announce, where it otherwise waits two.
  Where no neighbour of a node has a way back to the collector, only an
  announce the node has not heard before brings it one.

## 2.0.3 (2026-12-06)

### Added

- Settings and a restart from the updater
  ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "Settings and a restart"): an
  address listed as an updater may read the node's settings, change them,
  and restart the node, with messages of the same kind as an update's, each
  command with the node's ticket. A change runs on trial: the node keeps the
  old values, restarts with the new ones, and puts the old ones back by
  itself unless the updater confirms the change (after 60 minutes unless
  the change says otherwise, at any restart during the trial, or on a
  cancel). So a change that cuts a node off undoes itself. Every setting of
  the setup page can be read and changed this way but the firmware updates'
  own (on or off, the updaters, the release keys): those are changed on the
  page only. `tools/rgnode_update.py` has `settings`, `set`,
  `confirm-settings`, `cancel-settings` and `reboot`. V4 and V4 R8, where
  firmware updates are on. Run on a Heltec V4.2 over LoRa: read, a change
  confirmed, one left to run out, a restart.
- Interface discovery announces say who made the node: implementation
  `RGNode` and its version, with the stamp costs it asks of announces and
  path requests (fields 0xFD, 0xFC, 0xFB and 0xFA, as Reticulum 1.6.1 sends
  them; [RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §5). Other nodes
  showed an RGNode as "unknown implementation". Reticulum 1.6.1 connects by
  itself only to implementations it knows, so it still does not auto-connect
  to an RGNode unless told to (`autoconnect_unverified_implementations`).
- Tunnel synthesis ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §14):
  when the node connects to a backbone over TCP it first sends one signed
  packet saying which transport node it is, that it runs RGNode and which
  version, and the stamp costs it asks, as Reticulum 1.6.1 nodes do. The
  backbone showed an RGNode as "Unknown implementation, unknown version".
  The node also reads and checks the one the far end sends, and logs it
  as a `[TUNNEL]` line. As a TCP server it does not send its own back (it
  would reach every client). RGNode keeps no tunnels.
- An announce type filter, as in Reticulum 1.6.1's `[filter]`
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §15): announces of
  ignored destination types are dropped on arrival, before the signature
  check; with "required only" on, so are those of every type not allowed,
  except from the node's own devices. Off by default. Build flags
  `RNS_ANNOUNCE_TYPES_IGNORED`, `RNS_ANNOUNCE_TYPES_ALLOWED` (lists of full
  names or `<name hashes>`) and `RNS_ANNOUNCE_TYPES_REQUIRED_ONLY`.

### Fixed

- `tools/rgnode_update.py`: a node that had just restarted (on trial after
  an update, or with new settings) could go unanswered for as long as the
  command ran: 13 and 23 minutes on two boards, until another command was
  run. The node needs the way back to the updater, which the updater's
  announce brings, and the updater announced once, as it started. It now
  announces again when a node does not answer, no more than once a minute.
- Announce rate limiting did nothing: the check was a stub, so the node
  passed on every fresh announce of every destination, however often it
  came. A device announcing every minute on LoRa, Bluetooth or the local TCP
  server reached the backbone through the node every minute, where a
  Reticulum transport node passes it on about once an hour. The node now
  limits each destination as Reticulum does by default
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §13): after six
  announces sooner than an hour apart, about one an hour is passed on. The
  path is still updated and path requests are still answered; path
  responses are never limited. Build flags `RNS_ANNOUNCE_RATE_TARGET`
  (0 = off), `RNS_ANNOUNCE_RATE_GRACE`, `RNS_ANNOUNCE_RATE_PENALTY`.
  The limit counts an updater's announces like any other's: behind a
  gateway that runs it, a node gets the updater's key by asking for its
  path ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "A node that restarts is
  found again by its announce").

## 2.0.2 (2026-12-05)

### Added

- A limit on the airtime spent passing traffic on
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §11): a frame passed on
  between two ends that are both more than one hop away is not sent on LoRa
  while the node's airtime over the last hour is at the limit, 10% unless set
  in the setup page (0 = off): what a node may transmit in the 869.4–869.65
  MHz sub-band. The node's own frames, and those to or from its LoRa
  neighbours and its Bluetooth, LAN or backbone clients, never wait for it;
  they may take it a little past, and a lower limit keeps room for them.
  Path requests other transport nodes passed on count as far: on a busy
  network they are most of what a node passes on.
  Telemetry: `rgnode_lora_transit_held_total` and
  `rgnode_lora_transit_limited`.

### Fixed

- After a restart the backbone could not reach a LoRa device until it
  announced again, up to hours later: the firewall's whitelist of local
  devices is kept in memory only, and the probe sent at start did not make
  devices announce. The routes restored at start now put the devices they
  were learned for back on it ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md)
  §12).
- Telemetry showed 2.0.1 as version "2.1". It carried two numbers (value
  42, `MAJ_VERS` and `MIN_VERS`), which the collector printed as
  major.minor, while releases are named with three. It now carries all
  three (value 48, major × 65536 + minor × 256 + patch), in place of value
  42, so a release with a minor number of its own is told apart too. The
  collector reads value 42 from older nodes as major.0.last (2.0.1,
  1.0.54), as those releases are named. `Config.h` has the three numbers
  beside `FW_RELEASE_TAG`, and a build where they name different versions
  stops.

### Removed

- The path request for its own transport identity that the node sent on LoRa
  at start, meant to make local devices announce: Reticulum nodes do not
  announce for it, so it only added a request to the air at every start.

## 2.0.1 (2026-12-02)

### Changed

- Announces from more than 4 hops away over LoRa are not taken unless the
  destination has a route or a path request waits for it
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §10). On a busy LoRa
  network nine in ten new destinations are 5 or 6 hops away; they turned
  the path table over every few hours, and the firewall's whitelists
  (200 addresses each) within the hour. A destination farther away is
  still reached when a client asks for it, but the node no longer passes
  its announces on. A backbone's announces are not limited.
- The path table has room for 512 destinations on a board with PSRAM (256
  before); full, that is about 1.5 MB of the V4's 2 MB.
- A full path table lets go of the destination farthest and longest
  unheard: its time since heard or used times its hops squared
  ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §10). It went by time
  alone, so on a busy LoRa network, where a node hears over a hundred new
  destinations an hour, most of them 4 to 6 hops away, neighbours 1 and 2
  hops away lost their routes after 80 minutes unheard. A destination's
  three route slots and the 12 routes saved to flash follow the same rule,
  and identities of destinations with no route are the first to go from
  the identity store.
- The announce cache is cleaned with one sorted pass over the routes; it
  asked the whole path table about each cached announce, every minute.

### Added

- Firmware updates over LXMF ([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md)), in
  the V4 builds, off unless turned on in the setup page with an updater's
  address and a release key. An update is a signed bundle (Ed25519 over the
  manifest, which holds a hash for every 4 KB block) carrying the difference
  from the image the node runs (a detools patch, xz-compressed), sent in
  one-packet LXMF messages, over LoRa too, by `tools/rgnode_update.py`. The
  node builds the new image in its unused app slot and starts it on trial;
  unless the updater confirms it, the bootloader goes back to the old one.
  `tools/rgnode_bundle.py` makes and signs bundles. Two telemetry values:
  `rgnode_firmware_sequence` (43) and `rgnode_update_state` (44). Tested on
  a host, against Python LXMF, and on an emulated ESP32-S3
  (`tests/qemu_update`). A Heltec V4.2 took two updates in a row over LoRa,
  sent through a gateway node, each started on trial and confirmed; going
  back to the old image when a trial fails has run in the emulator only.
- The node's LXMF address has a file of its own (`LxmfEndpoint.h`), which
  telemetry and firmware updates share.
- The update mode of `flash.py` and the web flasher also writes the record
  that says which app slot starts (0xe000), so that a board running from its
  second slot after an update starts the image written to the first.
- The path table in the log: a `[PATH+]` line for each route taken, a
  `[PATH-]` line for each destination let go, and every 10 minutes a
  `[PATHS]` summary by distance and age (every route listed every 30).
  `tools/path_trace.py` turns a log into a stream that
  `tests/host/test_path_replay.cpp` replays.

## 2.0.0 (2026-12-01)

### Changed (name and version)

- Renamed to RGNode (Reticulum Gateway Node), so that it is not taken for RTNode: the setup WiFi
  (`RGNode-Setup`), the setup page, the screen, the node's advertised name
  (`RGNode-…`), its mDNS name (`rgnode<XXXX>.local` when none is set), the
  log prefix (`[RGNode]`), the build environments (`rgnode_heltec_v4`, …)
  and with them the release files. `flash.py` fetches RGNode's releases,
  where it fetched RTNode's.
- The build flags are `RGNODE_*` (`RGNODE_BLE`, `RGNODE_ETH_USB`,
  `RGNODE_BENCH_WAN_HOST`, …), where they were `RTNODE_*`. A build given an
  old one stops and names the new one, rather than leaving out what the
  flag turned on.
- The bench and test names say RGNode too: the bench build's IFAC network
  `rgnode-bench`, the LoRa suite's options (`--rgnode-port`,
  `--rgnode-host`, `--rgnode-tcp-port`), and the app names the bench and
  interop scripts announce (`rgnodebench`, `rgnodestamps`, `rgnode_probe`).
- Version 2.0.0, following RTNode 1.0.54, so that versions keep rising for
  nodes that ran RTNode.
- What a node keeps has RGNode's names too: the NVS namespace `rgnode`, the
  settings marker "RG", the Bluetooth address seed `rgnode-ble`. A node
  updated from RTNode moves its own at its first start (`FromRTNode.h`): the
  namespace's entries are copied and the old ones erased, the marker is
  rewritten, and the node keeps its Bluetooth address, which phones know
  (only nodes set up new use the new seed). A power cut during it is finished
  by the next start. Going back to a firmware from before 2.0.0 afterwards
  opens the setup portal.
- Telemetry: the metrics are `rgnode_*`, the custom label `rgnode`, the
  collector `tools/rgnode_telemetry.py`. The collector reads replies labelled
  `rtnode` too, from nodes still on RTNode's firmware; TELEMETRY.md says how a
  dashboard keeps the history under the old names. `tests/old_names.sh` checks
  that the old names are used nowhere else.

### Added

- Reticulum 1.6 network stamps: path requests keep their stamp when passed on,
  and the node stamps its own announces and path requests, the stamps found in
  the background and kept in NVS (RETICULUM_BEHAVIOUR.md §8).
- Telemetry over LXMF: a node answers a listed collector with its battery,
  uptime, airtime and traffic; `tools/rgnode_telemetry.py` collects for
  Prometheus (TELEMETRY.md).
- Battery guard for solar nodes: deep sleep below 3.40 V, back above 3.55 V,
  and growing pauses after repeated brownouts (POWER_GUARD.md).
- Host tests for the Reticulum stack (`tests/host/run.sh`): the library built
  on Linux with AddressSanitizer and UndefinedBehaviorSanitizer, a node with
  fake interfaces and an in-memory filesystem.
- Continuous integration (`.github/workflows/tests.yml`): the native and host
  tests, the telemetry and network stamp checks against Reticulum and LXMF,
  the collector and portal checks, and the V4, V4 R8 and V3 builds, on every
  push.
- Fuzzing (`tests/fuzz/run.sh`, in CI): libFuzzer on `Transport::inbound`
  and everything behind it, on a node set up as a board is (transport on,
  the probe destination, telemetry answering a collector), starting from
  valid announces, path requests, link requests, proofs and a telemetry
  request; and on the LXMF reader.
- QEMU tests: `tests/qemu_upgrade` (a node's files and settings across the
  platform change) and `tests/qemu_firmware` (the whole V4 firmware starts,
  in the emulator build `rgnode_heltec_v4_emu`), with `tests/qemu_power`, in
  CI.
- PLATFORM.md: what the firmware depends on, which libraries to keep or
  replace, and a step-by-step way off Arduino onto plain ESP-IDF.

### Fixed

- A path request waiting for the node's stamp went out even when the answer
  had come in meanwhile, spending airtime on a question already answered.
  Seen on a V4: a phone's request over Bluetooth was answered 4 s before the
  stamp was found, and the request still went out on LoRa. A request whose
  destination gains a path while it waits is now dropped.
- The node's address could change by itself: when the filesystem could not
  be mounted, or a test write failed (as it does when the filesystem is
  full), it was formatted, and with it went the transport identity; the node
  came back under a new address that no peer, path or collector knew. The
  identity is now also kept in NVS and put back before Reticulum starts.
- Known destinations (the identities learnt from announces, which a relayed
  link's proof is checked against) were never saved: the library's save and
  load were empty. After every restart, links through the node to a
  destination failed until it announced again. They are now saved with the
  paths, in a file with a checksum, written whole or not at all, and loaded
  at the start.
- Restarts the node chooses (the radio stuck mid-frame, WiFi gone for good,
  the button held, the log port's `restart`) lost every path learnt since
  the last daily save. Paths and known destinations are now saved first;
  not before a restart for want of memory, which saving needs.
- The heap watchdog looked at internal RAM only, while on the V4 Reticulum's
  tables live in PSRAM: it noticed PSRAM filling up only once Reticulum had
  started taking the internal RAM WiFi needs. Low PSRAM, and allocations
  falling back to internal RAM, now call for relief too (`HeapWatch.h`).
  The relief no longer clears the duplicate filter and the anti-replay
  blobs (about 5 KB, and a replayed packet was then passed on again); it
  releases the older half of the reverse table and the link requests still
  waiting for a proof instead.
- LoRa: after each transmission the next frame skipped its random contention
  window (its start was never reset, so all the time since the last frame
  counted as waited), and nodes relaying the same packet transmitted
  together. Upstream RNode has the same code.
- LoRa: the DIFS wait compared `millis()` with a sum that could wrap, so a
  wait that began just before `millis()` wrapped (every 49.7 days) could
  hold transmissions back until a carrier was heard.
- LoRa: a frame that had not finished 20 s after it started counted as a
  dead modem and restarted the node. At the slowest settings the setup page
  allows, a full frame takes longer (SF12 at 62.5 kHz and 4/8: about 29 s),
  so the node restarted every time it relayed a long announce. The limit is
  now at least twice a full frame's airtime.
- LoRa: when memory for a received packet could not be allocated, the
  packet's bytes stayed in the receive buffer, and the next packet was
  appended to them (or the old one delivered again). The packet is now
  dropped cleanly.

- Bluetooth: when a phone raised the MTU while a packet was going out, the
  next fragments were cut for the new MTU from positions past the end of the
  packet, and the node sent the phone what lay in memory after it (up to
  about 17 KB). The piece size is now fixed for the whole packet.
- Bluetooth: a peer that connected and never identified itself kept one of
  the four slots until the node restarted, and so did a peer whose disconnect
  event was lost. A peer gets 30 s to identify, and a slot whose connection
  is gone is freed.

- Firewall: a packet from the backbone whose transport id (the relay it is
  addressed to) was any address the firewall knew passed, and its destination
  was whitelisted, so that destination's backbone announces then reached the
  path table and LoRa. Transport ids no longer let packets through.
- Firewall: packets from the backbone added addresses to the list of what the
  LAN had asked for (200 entries): ratchet hashes from announces before
  their signature was checked, link ids, and one hash per packet passed on.
  A backbone peer could push out the LAN's entries and block its return
  traffic. Backbone packets now only refresh entries they match.
- Network stamps: stamps for LAN devices' path requests always went before
  the node's own announce stamps, so a steady stream of unstamped path
  requests (one every 0.7 s from anyone on LoRa) kept the node's announces
  unstamped, and unreachable through a backbone that requires stamps. The
  two now take turns.
- Known destinations (the identities the node needs to relay a link
  request's proof): a re-announce did not update an entry, so the cull, which
  goes by time, removed the destinations known longest however often they
  announced, and it kept 100 while the V4's path table holds 256. Links
  through the node to such destinations failed until they announced again.
  Entries are now updated on every announce, and the cull keeps at least as
  many as the path table.
- The node's `rnstransport.local` and interface discovery destinations
  accepted link requests, though nothing serves links there and the library
  never closes a link that goes quiet: each request cost a key exchange, a
  signature, a proof on air and memory kept until the peer closed the link.
  They no longer accept links (the probe and telemetry destinations already
  did not).

- A link request for one of the node's plain destinations rebooted it: the
  path request destination's hash is the same on every node, and Link's
  constructor asserted on the destination's missing key. Only single
  destinations take link requests now, as in Reticulum. Found by fuzzing.
- A cache request naming an announce the node had cached rebooted the node:
  the announce was replayed without an interface and the firewall's check
  asserted. Such requests now go on as ordinary packets, and a packet without
  an interface is dropped.
- An encrypted packet whose token had a valid HMAC but no ciphertext rebooted
  the node (a null read in the PKCS7 unpadding). Tokens must now hold at least
  one whole AES block, and unpadding rejects anything but whole blocks.
- A link request with a link mode the node does not support rebooted it,
  whether it was for one of the node's destinations (an exception thrown as a
  pointer, past every catch) or relayed with its MTU re-encoded (an uncaught
  exception). Such requests are now dropped, as Reticulum does.
- A path request for a destination whose announce was waiting to be
  rebroadcast led to a use after free when the announce was put back in the
  announce table (heap corruption on routine traffic).
- A packet arriving with 255 hops wrapped to 0 hops: an announce became the
  best path and was rebroadcast as if it were the node's own, past the LoRa
  announce cap. Such packets are now dropped.
- The setup portal, opened after a boot loop or by the button, waited for a
  visitor forever: a node on a roof stayed off the network until someone
  power-cycled it. Unused for 10 minutes (no request, no one on its access
  point), it now gives way to a normal start. A node with no configuration
  still waits.
- Setup portal: names and passwords are escaped where the page shows them. A
  `'` in an SSID, password, node name, backbone host or IFAC value ended the
  field early, and the next save stored the damaged value.
- The setup portal no longer sends the saved WiFi password or IFAC passphrase
  to the browser: its access point is open, so anyone nearby could read them
  in the page. Leave the field empty to keep the saved one, type a new one to
  replace it, or tick "Remove" to clear it (for an open network, also when
  changing to a different one).
- A TCP backbone that failed to connect 12 times in a row (about 85 minutes,
  for example while its server or DNS was down) was never tried again until
  the node restarted. It now keeps trying every 10 minutes.
- TCP: a peer that stopped reading (a stuck client, a half-open backbone)
  held the main loop up to 10 s for every frame sent to it, starving LoRa and
  Bluetooth and, with a few such peers, tripping the 60 s task watchdog.
  Frames are now sent without waiting: a socket without room drops the
  frame, and a peer that takes nothing for 30 s is dropped.
- While WiFi was down, the node restarted WiFi every 10 seconds, erasing and
  rewriting the WiFi settings in flash each time (about 17,000 times a day
  during an outage) and cutting short any join slower than 10 seconds. The
  driver now rejoins by itself, a full restart of WiFi follows after 30 s,
  then at growing intervals up to 5 minutes, and the WiFi settings are no
  longer written to flash (they are kept in the EEPROM image as before).
- The announce table let go of at most one finished announce per check (about
  one a second); with more new destinations than that, the table, a whole
  packet per entry, grew without limit. Every finished entry now goes in the
  same pass.
- An entry in the reverse table (which sends a packet's proof back the way the
  packet came) stayed its full 30 minutes after the proof had gone back. It
  is now released when used, as in Reticulum.
- The reverse table had no cap: a peer sending unique packets to a reachable
  destination grew it at line rate. It now holds at most 512 entries
  (`RNS_REVERSE_TABLE_MAX`), the oldest making room.
- The link table (one entry per link request the node relays) had no cap
  either. It now holds at most 256 (`RNS_LINK_TABLE_MAX`): the oldest request
  still waiting for its proof makes room, and established links are never
  pushed out (a new request is dropped instead).
- Two unused copies of the 12 KB persistence buffer took 24 KB of internal
  RAM (it was defined `static` in a header).
- `Cryptography::randomnum()` repeated its first random byte four times, so it
  had 256 values; the random wait before an announce is rebroadcast had 256
  steps. (Keys and other random bytes were not affected.)
- Battery guard docs: without a battery the guard does not sleep for a low
  cell but does pause after brownouts in a row; the setup page and the docs
  said it did nothing.
- A backbone's DNS lookup and connect held up the main loop: each due
  backbone could take a pass of seconds for the lookup and up to 6 s for the
  connect (more when the cached address failed and the name was looked up
  again), during which LoRa and Bluetooth waited. The lookup now runs in a
  task of its own and the connect is non-blocking, both finished by later
  passes of the loop. Not yet run on a board.
- LoRa: each frame's airtime was counted short. RNode's estimate left out
  the 4 symbols of the sync word and start of frame and the rounding up of
  the payload's symbols (Semtech's formula has both), so the airtime the
  node reports, and the airtime limits it enforces, were low by a few
  percent (a full frame at SF10: 2.31 s counted, 2.38 s on air). The formula
  is now Semtech's (`LoraAirtime.h`, checked against the published
  calculators).
- Links never timed out: the library's link watchdog was empty, so a link
  left the tables only when its peer closed it. It now does what
  Reticulum's does, from Transport's jobs: a link whose handshake does not
  complete is closed after its establishment timeout, the initiator of a
  quiet link sends keepalives, and a link that hears nothing for its stale
  time is closed with a LINKCLOSE. (None of the node's own destinations
  takes links today.)
- A replayed announce could refresh an old path. The only replay check was
  a set of the last 16 random blobs heard, for all destinations; on a busy
  network an announce recorded minutes earlier was accepted again, and its
  entry went first, as the newest path. As in Reticulum, the blobs are now
  also kept per destination while it has a path (16 of them), and an
  announce over more hops than its best path must be newer than the newest
  heard; a blob is remembered only for an announce that is taken.
- In firewall mode, what a host sent over USB still went to RNode's KISS
  parser, though nothing ever answered it: a data frame went on air past
  the firewall, and single commands stopped the radio, rewrote or erased the
  settings in EEPROM, or restarted the node. RTNode's USB serial is its log;
  what comes in is now read and dropped. (The WiFi KISS port, 7633, was
  already never opened.)
- Telemetry: a request recorded off the air was answered again after every
  restart; the newest request answered from each collector was kept in RAM
  only. It is now kept in NVS, and after a restart a request no newer than
  it is refused, as before the restart. (A collector whose clock goes back
  is refused until it passes that time again.)
- Telemetry collector: a reply whose custom sensor was a number rather than a
  list raised a TypeError that ended `serve`. Malformed replies are now
  refused like any other reply that is not telemetry, and no error from one
  node's reply stops the collector.
- microReticulum is Apache-2.0, which asks that each changed file say so. Ten
  files changed since the split said nothing, and two had lost RTNode's
  notice when their cryptography was replaced. Every file changed since the
  split now says it was changed for RGNode (after RTNode, where RTNode had
  changed it too), and so does the one changed CherryUSB file, whose change
  `lib/CherryUSB/RTNODE.md` now lists.

### Changed (security)

- The cryptography runs on audited, maintained libraries that ship with
  ESP-IDF: the PSA Crypto API (mbedTLS 4) for SHA-256/512, HMAC, HKDF,
  AES-CBC and random numbers, on the ESP32-S3's SHA and AES units and its
  hardware RNG, and libsodium for X25519 and Ed25519. They replace
  `attermann/Crypto`, a one-commit copy of rweather's library with no known
  review, idle upstream, which reached ESP-IDF's private AES functions with a
  hand-written 40-byte context. Nothing on the wire or on flash changes:
  identities stored by the old firmware keep their address (a test compares
  the two libraries on keys the old one made), and Reticulum 1.6.1 agrees
  with every result (`tests/host/test_crypto_vectors.cpp`, also run on the
  emulated S3: `tests/qemu_crypto`). While there: a token's HMAC is now
  compared in constant time, HKDF passes its context on (unused so far), an
  all-zero X25519 shared secret is refused as OpenSSL refuses it, and raw
  X25519 private keys are clamped, as Python Reticulum's are. Not yet timed
  on a board: the stamp searches now copy a hash state through PSA.
- Network stamps use the Crypto library's SHA-256, as the rest of the stack
  does, instead of a SHA-256 written for them. Stamps are unchanged: the
  tests check them against Reticulum's own vectors, and Reticulum 1.6.1
  accepts the ones the node makes.

### Removed

- The MsgPack library and the three it needs (ArxContainer, ArxTypeTraits,
  DebugLog): only a link's RTT, requests and responses used it.
  `Utilities/Pack.h` reads and writes those, as Reticulum's umsgpack writes
  them, checking every length (`tests/host/test_pack.cpp`, and fuzzed). The
  V4 image is 17 KB smaller.
- RNode's console (a web page with the RNode manual, served from SPIFFS)
  from the RTNode builds: nothing in them can open it, yet it was compiled
  and linked. The V4 image is 28 KB smaller.
- Development leftovers tracked at the top of the tree: serial logs
  (`crash.log`, `log.log`, `nohup.out`), a scratch note (`issue.txt`), an old
  `platformio.ini.bak`, and two binaries the `.gitignore` already lists
  (`rnodethv3_firmware.bin`, a 5.7 MB `rtnode_firmware.zip`). Releases are
  built by `make release`; the flasher pages keep their own copies.
- XPowersLib from the Heltec builds: it drives the T-Beam's power chip, was
  compiled for every Heltec build and never linked.
- Packet logging for a few destinations named in the source (`WATCH_LOG`), a
  development aid that was on in release builds. Its table grew with every
  link request and ratchet announce for those destinations, before the
  firewall's check, and was never pruned.

### Changed

- Storage runs on ESP-IDF, not Arduino's libraries: the settings image
  (EEPROM) and the Preferences namespaces through NVS (`NvsStorage.h`), and
  the files through LittleFS in ESP-IDF's VFS and POSIX calls
  (`LittleFsMount.h`, `PosixFileSystem.h`). Both keep the layout Arduino's
  libraries kept, so a node's settings and files carry over both ways
  (`tests/qemu_upgrade`). A whole file is now written to a new file and
  renamed over the old one; before, the old one was removed first, and a
  power cut in between lost it (the path table among them). The V4 image is
  6 KB smaller.
- The ESP32 platform is espressif32 9.0.0: Arduino-ESP32 4.0 on ESP-IDF 6.1,
  GCC 15 (it was Arduino-ESP32 2.0.17 on ESP-IDF 4.4, which has had no
  security fixes since mid-2024, WiFi, lwIP and Bluetooth included), and
  NimBLE-Arduino 2.6.0. The partition table is the same, and a node's files,
  settings and identity carry over, under the new bootloader or the old one,
  and back (`tests/qemu_upgrade`). Not yet run on a board.
- Format checks are on (`-Wno-format` is gone). What they had hidden: `%u`
  given a `uint32_t` (the same width on the ESP32, so harmless), and file
  paths built with unchecked `snprintf` into 96-byte buffers. Paths are now
  joined by `OS::join_path()`, which gives an empty path rather than a cut-off
  one naming another file.
- Every library is pinned to an exact version in `platformio.ini`: the
  Crypto library came from the head of a git branch, and the others from
  ranges that pulled in whatever was newest (the display library had moved
  to a release days old). The versions are the ones the builds already used.
- The ESP32 platform is pinned too (`espressif32@6.12.0`, Arduino-ESP32
  2.0.17): a fresh install took 9.0.0 (Arduino 4), which does not build this
  code.

- The Reticulum library no longer calls Arduino's `micros()`, `millis()` or
  `Serial` directly (`OS::micros32()`, `OS::millis32()`, `OS::console()`),
  so it builds off the board.
