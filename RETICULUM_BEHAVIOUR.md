# Reticulum behaviour RGNode implements

RGNode is GPL-3, because it is built on the RNode firmware. The Python reference
implementation of Reticulum is under the Reticulum License, whose conditions the
GPL does not allow us to pass on. So nothing in RGNode is translated from the
Python code. Where RGNode needs to behave as a Reticulum node does, the behaviour
is described here, in our own words, and the code is written from these
descriptions.

The numbers below are either facts the network relies on (formats, constants
other nodes check) or parameters chosen so that RGNode behaves like other
Reticulum transport nodes. Sections name the code that implements them.

## 1. Ingress control: announces from a flooding source

*Code: `lib/microReticulum/src/AnnounceGate.h`; wired up in `Interface.cpp`,
`Transport.cpp` (inbound announces, `release_held_announces()`),
`TcpInterface.h` and `BleInterface.h`.*

A device that suddenly sends announces for many destinations the node has never
heard of, such as a new client replaying a big path table or a misbehaving app,
could keep an ESP32 busy checking signatures and fill its path table. Ingress
control holds such announces back and lets them in slowly once the flood is over.

**Sources.** Each interface is a source. A TCP server interface keeps a
separate source for each connected client slot, so that one flooding client does
not get every other client's announces held. A Bluetooth interface starts a new
source for each new peer. When a client or peer goes, its source, and
everything held for it, goes too.

**Arrivals.** Every announce that arrives from a source is recorded with its
arrival time. Only the 48 most recent arrivals are kept. An announce that is
being let back in after being held is not recorded again.

**Rate.** A source's announce rate is the number of recorded arrivals divided
by the seconds since the oldest of them. It counts as zero while there are two
or fewer arrivals, or while no time has passed since the oldest. Each time the
rate is measured, if the oldest arrival is more than 10 seconds old it is
forgotten afterwards. One is forgotten per measurement, so a quiet source's
rate drains away gradually.

**Flood threshold.** A source that is less than 2 hours old floods above
3 announces per second. An older source floods above 10 per second.

**Start of a flood.** When a source that is not flooding measures above its
threshold, it is flooding from then on. The first held announce may be let in
15 seconds later at the earliest. The node logs
`[INGRESS] <source> burst: <rate> announces/s > <threshold>, holding new destinations`.

**End of a flood.** While a source floods, every measurement at or above its
threshold counts as still flooding. The flood ends at the first measurement
that meets all three of these conditions:
- it is below the threshold;
- the source has not measured at or above the threshold for more than 15 seconds;
- the source still has at least two recorded arrivals.

The node then logs `[INGRESS] <source> burst over, <n> announces held`. A
measurement that ends a flood still counts as flooding for the announce that
caused it.

**Which announces are held.** An announce is held only when all of these are
true:
- it arrived on an interface and is not being let back in;
- its destination is not in the path table;
- no path request (the node's own, or one forwarded for someone else) is waiting for it;
- its source is flooding.

Re-announces of known destinations are not held. Announce rate limiting
(§13) handles those.

**Holding.** For each source, the node holds at most one announce per
destination. A newer announce for the same destination replaces the held one,
even when the store is full. An announce 127 or more hops away is never held.
A source holds at most 256 announces, and all sources together at most 512.
Boards without PSRAM allow 32 for each. An announce that cannot be held is
dropped and counted (the `ic_drop` telemetry), and the first drop is logged.
A held announce is kept exactly as it arrived, IFAC included, so it is checked
in full when it is let in.

**Letting held announces in.** Every 5 seconds, counted from the end of the
previous round, the node visits every source of every interface:
1. It measures the source's rate. This can forget an old arrival and can end
   a flood, as above.
2. If the source is not flooding, holds something, its next release time has
   come, and a second measurement is below its threshold, it takes out the
   held announce with the fewest hops. When several tie, the one held longest
   goes first. The source's next release is then 5 seconds later.

When the round is over, each announce taken out goes through inbound
processing as if it had just arrived on its interface. It is neither recorded
as an arrival nor held again.

## 2. Answering path requests the node forwarded

*Code: `Transport::path_request_handler()` and
`Transport::answer_forwarded_path_requests()` in `Transport.cpp`.*

When a device asks the node for a path it does not know, and the node passes
the request on to the rest of the network, it remembers who asked:
- the interface the request came in on;
- any later askers for the same destination, added to the same entry, each interface once;
- the entry lasts as long as a path request does (`PATH_REQUEST_TIMEOUT`);
- at most 64 destinations are remembered at once.

When an announce for that destination is accepted into the path table, every
remembered asker gets it at once as a path response, and the entry is
forgotten. The response is the announce's data, sent on the asker's interface
as a transport packet with this node as the transport, with the announce's hop
count and context flag kept.

The node does not also re-send every announce straight to its local clients.
RGNode treats all its LAN interfaces as local, LoRa included, and that would
double the airtime of every announce on LoRa.

## 3. Relay rules

*Code: `Transport::inbound()` in `Transport.cpp`.*

- **Proofs on an established link** are relayed only by link transport. A
  proof goes out on the side of the link opposite to the one it came in on,
  and nowhere else.
- **A packet with no transport header** names no next hop: its sender
  believes the destination is in range. If the node's path to that
  destination leads back out of the same interface, the two are in range of
  each other and the node does not relay the packet.
- **What the backbone hands to the node goes out by radio.** A destination
  can be heard both ways: by radio through a relay, and on the backbone
  because another gateway, out of this node's reach, puts its announces on
  the wider network. The node uses the route of the newest announce (§16),
  and when that came on the backbone, the backbone route is the one used.
  That is right for what the node's radio side sends. A packet the
  backbone's server sends through this node, and a path request that comes
  from there, are meant for the radio side, though, and both get the route
  the node would choose among those not on the backbone, if there is one.
  Up to 2.0.4 they got the backbone route: the packet was dropped as
  leading back where it came from, and the request went unanswered, the
  requester being the next hop. The radio route was never used. A
  destination heard on the backbone alone is treated as before.

  Read from the code and reproduced in `tests/host/test_backbone_route.cpp`.
  On a board, a Heltec V4 gateway with the 2.0.4 code held a route of 3 hops
  by radio and one of 5 hops on the backbone to the same node, and sent a
  local client's request for that node to the backbone.
- **An announce passed on by neighbours.** While the node waits to pass an
  announce on, it counts the copies it hears from other transport nodes with
  its own hop count: they have passed it on too. Once the node has sent the
  announce, the second such copy ends the retry. Copies heard before the
  node's own first send end nothing, as in Reticulum. Up to 2.0.4 they did:
  two neighbours quicker than the node, or one neighbour's send and its
  retry, ended the pending entry, and the node never passed the announce
  on, on any interface. Its other interfaces (the backbone, BLE, the AP)
  then never heard it from this node, and nobody else may serve them.

  Found with a model of the node's routing and reproduced in
  `tests/host/test_local_rebroadcast.cpp`, as is a use after free at the
  second copy: the erased entry was read again.

  A copy one hop farther than the node sent it, heard before the retry is
  due, says a node beyond has it, and ends the retry, as in Reticulum. Up
  to 2.0.4 the node compared with the time the entry was made instead of
  the time of the retry, and so always retried.

  Unlike Reticulum, only copies of the same announce count, for both
  rules: an older or newer announce for the destination says nothing of
  the one waiting. In Reticulum a neighbour passing on an older announce
  ends the retry of a newer one, which a lost first send then costs
  ([F4](https://github.com/lucamartinetti/reticulum-model/blob/main/FINDINGS.md#f4-an-older-announce-cancels-the-retry-of-a-newer-one-low)).
  Both in `tests/host/test_local_rebroadcast.cpp`.
- **A packet travelling a link back towards its initiator** is relayed only
  when its hop count equals exactly the hop count recorded for that direction
  of the link.
- **A link's proof comes the link's way, or is not passed on.** The proof of
  a link request is relayed only when its hop count is the one the request
  was sent on with: the hops from this node to the destination by the path
  it took. Up to 2.0.9 the count was not looked at. On LoRa a gateway may
  hear a far node's proof straight from it, one hop, before the relay it
  sent the request through passes the same proof on, two hops. It passed on
  the first, with its count of one. The side that had asked for the link, a
  Reticulum instance, then took the link's way to be a hop shorter
  (Reticulum's re-balancing of a link's path) and dropped everything that
  came through the relay as a hop too many, while the gateway, which still
  counted two, dropped what it heard straight from the far node: the link
  came up and nothing sent on it arrived by either way. Now the first copy
  is left alone, and the relay's copy, which the duplicate filter does not
  hold against it (above), brings the link up along the way its packets
  take. No link is lost by this that worked before: a link whose proof
  comes with another count than its way has its packets dropped by the
  rule above anyhow.

  Unlike Reticulum 1.6, which takes a proof with another hop count from the
  link's next-hop interface as news of a shorter or longer way: it changes
  the link's and the path's hop count to match and passes the proof on
  (`Transport.ALLOW_LINK_PATH_REBALANCE`, on by default; with it off
  Reticulum does what the node does now). That holds where what is heard
  one way is heard the other way too, every time. On LoRa a proof heard
  once from beyond the next hop says neither.

  Read from the code, and seen with two host nodes and a Reticulum 1.6.2
  relay on a channel where the gateway hears the far node and the far node
  does not hear the gateway: of 12 requests over a link, none was answered
  before and all 12 after; with Reticulum's re-balancing built into the
  gateway instead, 3 of 12. Reproduced in
  `tests/host/test_link_proof_hops.cpp`.
- **The duplicate filter.** An accepted packet normally goes into the filter
  of packets already seen as soon as it arrives. Two kinds do not:
  - a packet addressed to a link this node carries goes in only once link
    transport has decided that this node is the one to relay it;
  - a link request proof does not go in on arrival.

  On a shared medium such as LoRa the node can hear a copy of such a packet
  before the copy it is meant to relay. Filtering the early copy would make
  it drop the one that matters.
- **A packet for another relay.** A packet in transport names its next hop.
  When that is another transport node, the packet is not this node's: it
  is dropped before the duplicate filter sees it, as in Reticulum. Up to
  2.0.9 its hash went into the filter. On LoRa a node within earshot of a
  sender two hops away hears the packet twice, addressed to the relay and
  then from the relay without that address, with the same hash. A link
  request in the first copy was left alone, since it named another next
  hop, and the relay's copy was dropped as a duplicate: the request was
  never answered. A packet from the node that its gateway heard the same
  way, before the relay passed it on, was lost at the gateway likewise. A
  packet of data in the first copy was taken, and proved, there and then;
  now the node takes the relay's copy.

  Read from the code, and seen with two host nodes and a Reticulum 1.6.2
  relay where the node hears the gateway and the gateway does not hear the
  node. Reproduced in `tests/host/test_other_relay_copy.cpp`.
- **A packet on a link asks for no path.** When a packet without a transport
  header comes from the node's LAN side for a destination it has no path to,
  the node asks for one. Not when the packet is addressed to a link: a
  link's id is never announced, so nothing can answer. Up to 2.0.9 the node
  held back only for the links it relays. At every packet on a link that
  ends at the node itself (to its LXMF address), and on a link between
  others that it merely hears, it sent a path request for the link's id.

  On LoRa that request goes out the moment the packet has come in, which is
  when the other end sends the link's next packet. Two ends in range of each
  other wait for one another. Behind a relay they do not hear each other,
  and the two frames collide at the relay: a link to a node behind a relay
  came up, and what was sent over it right after (the proof of who asks,
  then the message) was lost at the relay, while the same message in a
  packet of its own got there. A node that only hears the link added its
  own request each time.

  Read from the code, and seen with two host nodes and a Reticulum 1.6.2
  relay on a channel that models airtime, carrier sense and collisions.
  Reproduced in `tests/host/test_link_path_request.cpp`.

## 4. When a client goes

*Code: `Transport::forget_interface_routes()`, called by `BleInterface.h`.*

When a peer that had its own interface slot leaves, the node forgets every
path, link and reverse entry that goes through that slot, so nothing is sent
into a connection that no longer exists.

## 5. Interface discovery announces

*Code: `Advertise.h`, `DiscoveryDestination.h`, `DiscoveryPack.h`.*

The announce format follows the description in the Reticulum manual
(https://reticulum.network/manual/interfaces.html). It is sent on the
`rnstransport.discovery.interface` destination, with app data made of a flags
byte, a msgpack map of numbered fields, and a proof-of-work stamp. These
values are what other nodes check:

| What | Value |
|---|---|
| Stamp value | 16. A node on Reticulum 1.5 ignores a value-14 stamp three times in four. |
| Workblock expansion rounds | 0: the stamp is made over the infohash itself, as Reticulum 1.6.2 makes it. 1.6.1 takes this too; 1.6.0 and earlier look only for the 20 rounds of HKDF made before, which 1.6.2 still takes and 1.6.3 is not to. A stamp kept from before is made again. |
| Stamp size | 32 bytes |

From Reticulum 1.6.1 the map also says who made the node and what stamps it
asks for. Nodes show the first two next to the interface ("unknown
implementation" without them), and 1.6.1 connects by itself only to
implementations it knows (Reticulum's own, unless told otherwise), so RGNode
gives its own name rather than passing for Reticulum:

| Field | Number | Value |
|---|---|---|
| Implementation | `0xFD` | `RGNode`, a string |
| Version | `0xFC` | the release, a string such as `2.0.2` (`FW_RELEASE_TAG`) |
| Announce stamp cost | `0xFB` | what an announce's stamp must meet (§8), as a float: 23.5 |
| Path request stamp cost | `0xFA` | what a path request's stamp must meet (§8), as a float: 15.80078125, the 1/256th nearest 15.8 |

The costs are what the node checks when it requires stamps, given whether or
not it does, as other nodes give theirs. The map's field numbers and encoder
are in `DiscoveryPack.h`; `tests/native/test_discovery_pack.cpp` checks the
four fields byte for byte against what Reticulum packs.

These are RGNode's own choices, made to match other nodes:

| What | Value |
|---|---|
| Default interval | 6 hours |
| First announce | 1 minute after boot |
| IFAC network name and key | published only when the user turns that on (off by default) |

Like every announce the node makes, this one also ends in the node's network
stamp once it has one (§8, "Announces"), after the discovery stamp.

**Path requests for the discovery address.** Reticulum 1.6.2 answers one
with an announce without app data: its announcer gives the app data to each
advertisement it makes and sets none for answers. A receiver that keeps the
app data of the last announce it took then loses the name and the radio
settings it had learnt. RGNode answers with the advertisement as it last
sent it, discovery stamp included. What follows from that:

- The address is the node's own from the start, and silent until the first
  advertisement is ready: a path request before then gets no answer rather
  than an empty one, and an earlier advertisement of the node's, repeated
  by a neighbour, is not taken in as a path. With advertising off it stays
  silent.
- When an updater changes the node's settings (FIRMWARE_UPDATE.md, "Settings
  and a restart"), the address goes silent again and the advertisement is
  forgotten, from the moment the new values are stored until the restart:
  the name, radio settings or access code the node is leaving are no longer
  given out. So too when a change on trial is cancelled. A change the node
  refuses leaves the advertisement as it is.
- The answer is about 350 bytes, two LoRa frames, where an announce without
  app data is one. On a slow interface the address therefore answers only
  within the announce cap (§7, "Answers kept to the cap").

`tests/host/test_discovery_path_response.cpp` checks the address's part of
these on the stack, and `tests/native/test_node_settings.cpp` when the board
is told of a change of settings.

## 6. The link MTU in a relayed link request

*Code: `fit_link_request_mtu()` in `Transport.cpp`.*

A link request may end with the MTU its sender wants for the link, together
with the link mode (`LINK_MTU_SIZE` bytes). When the node relays such a
request, it makes sure the request asks for no more than this node can carry:
- If the interface the request goes out on has no hardware MTU, or can
  neither configure its MTU nor has a fixed one, the node removes the MTU
  from the request. The link then uses the default MTU.
- Otherwise the link can have at most the smallest of: the MTU asked for, the
  hardware MTU of the interface the request goes out on, and the hardware MTU
  of the interface it came in on, if that one has one. When that is less than
  what was asked, the node rewrites the request to ask for it, keeping the
  link mode.

Without this, two TCP devices linking through a node with a smaller buffer on
the way (a 1064-byte serial or LoRa frame) agree on an MTU the node cannot
carry, and transfers stall part way.

## 7. The announce cap on slow interfaces

*Code: `Transport::announce_cap_allows()` and
`Transport::process_announce_queues()` in `Transport.cpp`; the LoRa
interface's bitrate and cap in `RNode_Firmware.ino`.*

Relayed announces could take all of a slow interface's airtime. So on an
interface slower than 50 kbps (in practice LoRa) they are kept to a share of
it, 2% (`Type::Reticulum::ANNOUNCE_CAP`).

**What is capped.** Only relayed announces sent to every interface. An
announce this node makes (0 hops), one sent to a single interface (a path
response; the discovery address's are the exception, below), and anything
on an interface whose bitrate is unknown (0) or at least 50 kbps go out at
once.

**When one may go.** Each interface keeps the time its next capped announce
may go. An announce goes at once if nothing is queued and that time has
passed. Sending it moves the time on by its airtime (its size in bits over
the bitrate) divided by the cap: at 2%, fifty times its airtime.

**The queue.** Any other capped announce waits in the interface's queue,
which keeps one announce per destination. A newer announce for a queued
destination (newer by the emission time carried in the announce) takes the
old one's place, with its own hops and a fresh queue time; an older or equal
one is let go. The queue holds at most 64. When it is full, an announce for a
new destination is dropped.

**Sending from the queue.** On each pass of the transport jobs, for each
interface whose time has come:
1. it forgets queued announces more than 3 hours old
   (`QUEUED_ANNOUNCE_LIFE`), counted from their queue time;
2. it sends the queued announce with the fewest hops, the earliest queued
   when several tie;
3. it moves the interface's time on as above, or not at all when the bitrate
   or the cap is unknown.

**Path requests.** A path request the node passes on for a device on the
backbone is not sent on an interface where the cap is in force (announces
queued, or its time not yet come), and sending one moves the time on like an
announce. One passed on for a LAN-side device always goes out, and leaves the
cap alone: the firewall protects LAN-side devices from the backbone, never
from each other.

**Answers kept to the cap.** The discovery address answers a path request
with its whole advertisement (§5), twice the airtime of other answers. On an
interface with a cap that answer is not sent while the cap is in force
(announces queued, or its time not yet come), and sending one moves the time
on like a relayed announce. A request that gets no answer is not kept: who
asked asks again, or takes the next advertisement. Every other destination
of the node's answers at once, as before, and so does this one on an
interface without a cap.

**Kept answers.** As on Reticulum, a destination of the node's keeps each
answer it gave to a path request, to give the same one should the request's
tag come again, and lets those older than 30 seconds go when it next
announces. That can be hours after a burst of requests, so RGNode keeps the
last 8 per destination only; Reticulum sets no limit.

Under heap pressure the node empties every announce queue, and lets the
kept answers go.

## 8. Network stamps

*Code: `lib/microReticulum/src/NetStamp.h` (formats, costs, the search);
tests in `tests/host/test_net_stamp.cpp`, with vectors from Reticulum
itself (`tests/native/net_stamp_vectors.py`).*

From 1.6, Reticulum asks for a little proof of work, a *stamp*, on every
announce and every path request, so that flooding a network with them costs
the sender something
(https://reticulum.network/manual/protecting.html). 1.6.0 reads stamps and
requires none. 1.6.1 also makes them by default. 1.6.2 requires them, and
cannot be told not to: it drops announces and path requests whose stamp is
missing or too weak, and sends none of its own without one. So does the node,
as built.

**A stamp** is 14 bytes. It is good for some *material* at some *cost* when
the SHA-256 of the material followed by the stamp, read as one 256-bit
big-endian number, is no greater than the cost's *target*. The material is
hashed as it is: no workblock is made from it first, as there is for the
32-byte stamp of an interface discovery announce (§5).

**Costs** run from 0 to 100 and are counted in 1/256ths. A cost written as a
decimal is the nearest 1/256th (15.8 is 4045/256). The target for a whole
cost *c* is 2^(256−*c*), so the hash starts with *c* zero bits and each
whole step doubles the work. The 255 steps between two whole costs come from
a table of 256 numbers, M[*f*] = floor(2^33 · 2^(*f*/256)), which every node
holds to the last bit (the SHA-256 of the table, written as decimal numbers
with commas between, is `55ba3ce1…8ac24f48`). For a cost of *c*/256, write
65536 − *c* as 256·*i* + *f* with *f* below 256: the target is
floor(M[*f*] · 2^*i* / 2^33). Cost 0 has every hash pass. A stamp's *value*
is the highest cost it meets (1/256th less when the hash is exactly a
target).

| What | Value |
|---|---|
| Stamp size | 14 bytes |
| First byte of a stamp extension | `0xC1` |
| Path request stamp: value made / cost required | 15.8 / 15.8 (about 57,000 hashes) |
| Announce stamp: value made / cost required | 25 / 23.5 (about 33.5 million hashes) |
| Highest cost | 100 |

**On a path request.** The stamp's material is the destination hash asked
for, then the request's tag: 32 bytes. It does not cover the transport id,
so it stays good when another node passes the request on under its own id.
A path request's data is one of three lengths, and nothing else:

| Bytes | Parts |
|---|---|
| 32 | destination hash, tag (before 1.6, from a node that is not a transport node) |
| 48 | destination hash, transport id, tag (before 1.6, or unstamped) |
| 64 | destination hash, transport id, tag, extension |

The 16-byte extension is the marker `0xC1`, a flags byte, and the stamp. The
flags are `0x00`. A node that stamps, passing on a request from one that
doesn't, may send flags `0xFF` and a stamp of zeros instead, to say so.

**On an announce.** The stamp's material is the destination hash, the public
key and the name hash: 90 bytes, the same for every announce of that
destination, so one stamp serves them all. The announce's app data ends in
an 18-byte extension, signed with the rest of it:

| Bytes | Part |
|---|---|
| 1 | the marker `0xC1` |
| 1 | flags, `0x00` |
| 14 | the stamp |
| 1 | the 1/256ths of the cost the destination asks of a link request |
| 1 | the whole part of that cost; the top bit is kept for a later format and is 0 |

A node that does not read stamps sees those 18 bytes as part of the app
data. Link requests are stamped too, inside the keys they carry; only the
destination checks that, never a node in between.

### Path requests

*Code: `Transport::path_request_handler()`, `path_request()`,
`forward_path_request()`, `request_path()`, `queue_path_request_stamp()` and
`work_on_stamps()` in `Transport.cpp`.*

**Reading one.** A path request whose data is not 32, 48 or 64 bytes is
ignored. The tag is the 16 bytes after the transport id (after the
destination hash in the 32-byte form), and a 64-byte request's extension is
kept beside it.

**Passing one on that has a stamp.** The request goes on under this node's
transport id with the tag and the extension it came with, byte for byte. The
stamp was made by whoever first sent the request and does not cover the
transport id, so it is as good after the hop as before it. An extension that
does not start with the marker is passed on the same way: the node does not
change what it cannot read.

**Stamping.** The node makes a stamp, at value 15.8, for:
- every path request it sends for itself;
- a request it passes on that has no stamp (48 or 32 bytes, or flags
  `0xFF`) and came from a LAN-side device: LoRa, Bluetooth, the local TCP
  server. The stamp is over the destination asked for and the request's own
  tag, so the tag still stops the request coming round again.

A LAN-side device is one of the node's own, as the firewall has it, and the
node does for it what a Reticulum instance does for the programs attached to
it. A phone app from before 1.6 then still finds paths through a backbone
that requires stamps.

A request without a stamp that came from the backbone is passed on as it
came: the node does no proof of work for strangers. (Reticulum 1.6.1 does
none for them either, and adds the `0xFF` extension when it passes such a
request on. RGNode leaves it off: 16 bytes of LoRa airtime that tell the next
node only what the missing stamp already does.)

**The work.** A request waiting for a stamp sits in a queue of eight, enough
for a few devices asking at once. The search for the first one's stamp runs
for up to 2 ms in each pass of the main loop, 16 candidates between looks at
the clock, from a random starting stamp. A stamp at 15.8 takes 57,000 hashes
on average, so the request goes out about a second late.

- With the queue full, a request goes on at once without a stamp, as it did
  before the node made stamps.
- The node queues one request of its own per destination and interface, and
  one copy of a request it passes on.
- A request still waiting after `PATH_REQUEST_TIMEOUT` (15 s) is dropped:
  whoever asked has stopped waiting.
- While the node also needs a stamp for one of its own announces, the two
  take turns, a slice each: a steady stream of unstamped requests from LoRa
  cannot keep the node's own announces unstamped.

| Build flag | Default | |
|---|---|---|
| `RNS_STAMP_PATH_REQUESTS` | 1 | 0: the node makes no path request stamps; ones that arrive are still passed on |
| `RNS_PATH_REQUEST_STAMP_VALUE` | 15.8 | the value its stamps are made for |

### Announces

*Code: `Destination::announce()` and `Destination::stamp_material()` in
`Destination.cpp`; `Transport::announce_stamp()` and
`work_on_announce_stamp()` in `Transport.cpp`; `StampStore.h`.*

**Announces the node passes on** are left as they are. The stamp is part of
the app data the announcing device signed.

**The node's own announces** (its probe destination, the interface
discovery destination of §5 and the telemetry address of §9) end in the
extension once the node has that destination's stamp, made at value 25. The link cost in it is 0: none of the
node's destinations checks a link request's stamp, so nobody need make one.

**Making the stamp** takes 33.5 million hashes on average, minutes on an
ESP32-S3, so it is made once and kept:

- The search starts when the destination first announces. It runs as a path
  request's does, up to 2 ms in a pass of the main loop, but only in a pass
  where no path request is waiting for a stamp.
- Until the stamp is found the destination's announces wait, as Reticulum
  1.6.2's do: where stamps are required, nobody would take one without. When
  it is found, the node makes the last of them, with the same app data and
  the stamp. An announce that would have answered a path request is not
  made. (Built not to require stamps, `RNS_REQUIRE_STAMPS=0`, the node sends
  them without a stamp meanwhile, so that it is reachable at once where
  stamps are not required, then makes the last one again with it.)
- One search runs at a time, and the node keeps stamps for four
  destinations. A fifth announces without one.
- A found stamp is kept in NVS (namespace `rgnode`, key `ns` and the first
  12 hex digits of the destination hash). After a restart it is used again
  if it still meets the value for that destination; otherwise a new one is
  made.
- An announce that the 18 bytes would make larger than a packet holds goes
  without them.

| Build flag | Default | |
|---|---|---|
| `RNS_STAMP_ANNOUNCES` | 1 | 0: the node's announces carry no stamp |
| `RNS_ANNOUNCE_STAMP_VALUE` | 25.0 | the value its stamps are made for |

**Nodes from before 1.6** take the 18 bytes for app data. For the probe
destination that changes nothing. An interface discovery announce they then
ignore: they look for the discovery stamp in the last 32 bytes of the app
data, and find most of the extension there. They ignore the discovery
announce of every Reticulum 1.6.1 node for the same reason.

### Requiring stamps

*Code: `Transport::path_request_handler()` and `Transport::inbound()` in
`Transport.cpp`; `NetStamp::pr_stamp_valid()` and
`NetStamp::announce_stamp_valid()`; tests in
`tests/host/test_stamps_required.cpp`.*

On by default, as on Reticulum 1.6.2 (on 1.6.1 it took `enforce_stamps` in
the configuration). A node that requires stamps drops, on every interface:

- a path request without an extension, with one that does not start with
  the marker, or whose stamp does not meet the path request cost (15.8). It
  is dropped before its tag is remembered, so a copy without a good stamp
  does not shut out one that has it.
- an announce whose app data does not end in an extension the node can
  read, or whose stamp does not meet the announce cost (23.5). It is dropped
  before ingress control (§1) and before its signature is checked: the
  stamp costs two blocks of SHA-256 to check.

The node then does no proof of work for anyone else: an unstamped request
from a LAN-side device is dropped like any other, not stamped. A device on
Reticulum from before 1.6, or one that does not stamp, finds no path through
the node and is not found through it, as through any Reticulum 1.6.2 node.
One dropped packet in 64 is logged, with the count so far.

It also sends nothing of its own without a stamp, as 1.6.2 does not: an
announce of its own waits for its stamp (above), and a path request of its
own that finds the queue for stamps full is not sent.

Built with `RNS_REQUIRE_STAMPS=0` the node keeps the ways of 1.6.1, for a
network whose devices do not all stamp yet: it takes everything, stamps the
path requests of LAN-side devices that did not, and sends its own without a
stamp while it has none.

Two things of 1.6.2's do not apply to the node. Its link requests carry a
stamp of their own, made into the link's key, and a destination checks it
against the link cost it announced: none of the node's destinations takes
links, and the node opens none, so it announces a link cost of 0 and checks
none. And a destination's announce waits for the stamp in Reticulum's
thread for as long as it takes; the node's waits in the loop, above.

| Build flag | Default | |
|---|---|---|
| `RNS_REQUIRE_STAMPS` | 1 | 0: take path requests and announces without a good stamp, and send the node's own without one while it has none |
| `RNS_PATH_REQUEST_COST` | 15.8 | what a path request's stamp must meet |
| `RNS_ANNOUNCE_COST` | 23.5 | what an announce's stamp must meet |

### One announce a second

*Code: `Destination::announce()` in `Destination.cpp`;
`Transport::make_deferred_announces()`; tests in
`tests/host/test_announce_timebase.cpp`.*

An announce carries the second it was made in (§16), and two made in the same
second look alike to the nodes that compare them. From 1.6.2 a destination
that is asked to announce again within the second of its last announce puts
the new one off by 2.5 s; asked once more while one waits, it drops that one.
So does the node, for its own destinations. An announce that answers a path
request goes at once, and still counts as the last announce.

## 9. LXMF messages and telemetry requests

*Code: `LxmfLite.h` (the message, and the MessagePack it takes),
`LxmfEndpoint.h` (the node's LXMF address, which firmware updates use too:
FIRMWARE_UPDATE.md), `Metrics.h` (the telemetry) and `TelemetryResponder.h`
(what the node does with them);
tests in `tests/native/test_lxmf_lite.cpp` and `test_metrics.cpp`, with
vectors from LXMF itself (`tests/native/lxmf_vectors.py`).*

LXMF is the message format of Sideband, Columba, NomadNet and MeshChat
(https://github.com/markqvist/LXMF). RGNode reads one kind of LXMF message
and writes one kind, both small enough for a single packet. It keeps no
conversations, uses no propagation nodes, sets up no links of its own, and
neither makes nor asks for LXMF's own stamps. [TELEMETRY.md](TELEMETRY.md) says what the
feature is for and how to use it; this section is the formats.

**An LXMF address** is the hash of a destination named `lxmf.delivery` on
an identity. The app data of its announce is a MessagePack list: the display
name, as bytes, then the stamp cost the address asks of those who write to
it, or nil for none. Newer versions put more after those two, and a reader
takes what it knows. From Reticulum 1.6 the 18 bytes of §8 follow the list.

**A message** is the destination's address, the sender's address, a
signature, and a MessagePack list of four:

| Part | Bytes | |
|---|---|---|
| destination | 16 | the address written to |
| source | 16 | the sender's address |
| signature | 64 | by the sender's identity |
| list | | the time (Unix seconds, a float), the title (bytes), the content (bytes), the fields (a map from small numbers to values) |

- The message's **id** is the SHA-256 of the destination, the source and
  the list.
- The **signature** is over those same bytes followed by the id.
- A sender who owes the destination an LXMF stamp puts it in the list as a
  fifth element. The id and the signature are made over the list of four,
  without it.
- **In one packet.** A message that fits is sent as one packet to the
  destination's `lxmf.delivery` destination, encrypted for it as any packet
  to a single destination is. The packet's content is the message without
  its first 16 bytes, the destination's address, which the packet carries
  anyway. One packet holds 383 bytes of content: 80 of source and signature,
  and a list of up to 303.
- The receiver **proves** the packet (the acknowledgement of Reticulum's
  packets). Until a proof comes the sender sends the message again, as a new
  packet with the same id: five times in all by default, ten seconds apart,
  or further apart on a slow path.
- The receiver has the sender's public key from the sender's announce, and
  cannot check a message from a sender whose announce it has not heard.

**A telemetry request** is Sideband's. The field `0x09` (commands) holds a
list of commands, each a map from a command's number to its arguments.
Command `0x01` asks the receiver for its telemetry. Its argument is a list
of the time from which telemetry is wanted and whether the sender asks as a
collector; older versions send the time alone.

**Telemetry** is also Sideband's. The field `0x02` holds bytes: a
MessagePack map from a sensor's number to that sensor's data. A reader
passes over the sensors it does not know. Those RGNode sends:

| No. | Sensor | Data |
|---|---|---|
| `0x01` | time | Unix seconds, a whole number. Sideband keeps no telemetry without it. |
| `0x04` | battery | a list: the charge in percent, whether it is charging, and a temperature or nil. Sideband passes the temperature on as it comes and names no unit; RGNode sends its chip's, a whole number of degrees Celsius, or nil when it cannot read it or, by default, has WiFi on ([TELEMETRY.md](TELEMETRY.md)) |
| `0xFF` | custom | a list of entries, each a label and a pair: a value of any kind, and an icon's name or nil |

### What the node does

*Code: `telemetry::on_packet()`, `verify()`, `prove()`, `build()`, `send()`
and `loop()` in `TelemetryResponder.h`; `lxmf_endpoint::heard()`,
`awaiting_route()` and `sent()` in `LxmfEndpoint.h`;
`Transport::heard_from()`, `Transport::keep_newest_path()`,
`Transport::doubt_path()`, `Transport::end_trial()` and
`Transport::firewall_mention()` in `Transport.cpp`; `Telemetry.h`. Tests:
`tests/host/test_reply_route.cpp` and `test_lossy_way_back.cpp` for the
way back, and the run "moved" of
`tests/host_node/telemetry_interop.py` for the same against Python
Reticulum and LXMF ([CONTRACT_TESTS.md](CONTRACT_TESTS.md)).*

Off by default. Turned on, with at least one requester listed, the node has
an LXMF address on its own identity, with the node's name as display name
and no stamp cost. It **announces** the address half a minute after it
starts and then every two hours (1 to 24 in the setup page), and answers
path requests for it as for any of its destinations.

It takes messages that fit one packet: in a packet of their own, or, since
2.0.5, over a link to the address, as Sideband and Columba send theirs by
default ("Over a link", below; up to 2.0.5 a link request to the address
was not accepted, and such a message did not arrive).

**A message that arrives** is answered when all of this holds, checked in
this order. Anything else is counted and dropped, one in sixteen logged:

1. No other request is in hand.
2. It is one well-formed message: a list of at least four, the time a
   number, the title and the content bytes or text, the fields a map, and
   not a byte after the list.
3. Its source is one of the up to four listed requesters.
4. Its fields hold a telemetry request, or, on a node that keeps tables
   of its radio neighbours, a request for one ([RADIO_NEIGHBOURS.md](RADIO_NEIGHBOURS.md)
   has its format). Both count for 5 to 7.
5. It is not the request last answered for that requester, come again.
   That one has its packet proved again, up to four times, and gets no
   second reply: the sender did not get the first proof.
6. Its time is later than that of the last request answered for that
   requester. An old request played back is dropped here. The node keeps
   the time in memory, so after a restart it takes one old request.
7. At least 60 seconds have passed since the last reply to that requester.
8. Its signature is the requester's. If the requester's announce has not
   been heard the node asks for it, with a path request, and keeps the
   message for up to 20 seconds.

The packet's decryption comes before all of them, as for any packet to one
of the node's destinations: the sender's address is inside. The first seven
cost no more than a SHA-256.

**Answering** is four steps, one to a pass of the main loop, so that no
pass holds more than one signature or key agreement:

1. The signature is checked. The request came over some interface, so the
   paths to the requester through that interface count as fresh
   (`Transport::heard_from()`): the reply is then sent once, on the best of
   them, and the node neither asks for the path again nor shortens its
   life, which it does when it sends on a path older than 72 seconds. While
   the last reply went unacknowledged the node first looks for another way
   back (below).
2. The request's packet is proved.
3. The reply is written and signed. It is never sent without a path to the
   requester, since a packet with none goes out on every interface: the
   node asks for the path and waits up to 20 seconds, then drops the
   request.
4. The reply is encrypted and sent, with a receipt. The requester's LXMF
   proves the packet, as it does every message it takes, so this costs no
   airtime. The reply is not sent again: the receipt only tells the node
   whether its way back to the requester works.

**Over a link.** *Code: "Links" and "Answering on a link" in
`LxmfEndpoint.h`. Tests: `tests/host/test_link_gate.cpp`,
`tests/host/test_lxmf_links.cpp`, and the runs `links` and `links-off` of
`tests/host_node/telemetry_interop.py`.
[LXMF_LINKS.md](LXMF_LINKS.md) has the reasons and the costs.*

A message can also come over a Reticulum link to the address, which is
LXMF's direct delivery. It then carries the address it is for in front, and
is otherwise the same message, held to the same eight checks.

- **Link requests** are answered four at once, then one a minute. Three
  links are kept, those being set up among them; for a fourth, one goes: a
  link that has not come up 30 seconds after its request, else one of a
  known peer that has been quiet for a minute. A link that is being set up,
  or is up and has not yet said whose it is, keeps its place. If none can
  go, the request is not answered.
- **A link's other end** shows who it is with Reticulum's `LINKIDENTIFY`:
  its public key and its signature over the link's id. The node closes a
  link whose other end is nobody it answers, one whose other end has said
  nothing 30 seconds after the link came up, and one nothing but keepalives
  has come over for five minutes. It looks at its links on every pass of
  the main loop, also with a request in hand.
- **The key** for check 8 is the one the link's other end has shown to be
  its own, when it has and it is the sender's. The sender's announce is
  then not needed. Otherwise the key comes from the announce, as for a
  packet.
- **The reply** goes on the link, and needs no route, once the link's other
  end has shown that it is the requester. The node waits up to 20 seconds
  for that: LXMF identifies after its first message on a link was
  acknowledged. Without it, or with the link gone, the reply goes in a
  packet as in step 3, by a route; a request whose link went before step 2
  is not acknowledged, and answered the same way. A request that somebody
  recorded and sends over a link of their own so gets no reply on that
  link.
- A request that waits for its requester's key (check 8) gives way to one
  whose key is at hand, from any listed requester, over a link or in a
  packet: whoever knows a listed address can send requests nobody can
  check, and they hold up nothing but each other.

Differences from Reticulum and LXMF: LXMF acknowledges every packet on a
link before it reads it, and the node only what it could check, as it does
for packets. LXMF takes any number of links and resources over them; the
node takes three links and no resources. The limit on link requests is the
node's own (`Destination::set_link_requested_callback()`); Reticulum
answers every one.

**The way back.** A reply goes along a route the node has to the requester,
and each route came with one of the requester's announces. A request can
arrive long after such a route has stopped working: the node was moved, or
the neighbour the route goes through is gone, and the requests come in
through another neighbour. Nothing in a request says which neighbour passed
it on, so the node cannot answer the way the request came.

The node keeps up to three routes to a destination. Up to 2.0.4 it sent on
the best by link speed over hops, which among radio routes is the one with
the fewest hops, and after a move that is the old one. Up to 2.0.3 every
request made the old route count as fresh too, and the replies went along
it until it ran out, a day after its announce. Now it sends on the route of
the newest announce, as Reticulum does (§16).

- Seen on a Heltec V4.2 that was moved out of direct reach of its
  collector, with 2.0.2: over eight hours 14 of the collector's 70 requests
  reached it through a public gateway, four to seven hops away, and were
  proved by it, which it does only for a request it answers. No reply
  arrived. Which route its replies took was read from the code, not from
  that board's log.

Now, while the last reply to a requester went unacknowledged (no proof
within the receipt's time: 6 seconds, 6 more for each hop, and what a full
packet takes on the first hop):

- the node keeps only the route of the requester's newest announce
  (`Transport::keep_newest_path()`), the one it uses, and drops the others.
  If a newer announce has come since the reply, the next reply goes by its
  route and nobody is asked;
- otherwise the route left is the one that failed. The node asks its
  neighbours for the requester's path, no more than once in 10 minutes, and
  holds the reply up to 10 seconds for what they say. A neighbour answers
  with the announce it holds, as a path response, and that is usually an
  announce the node has heard: the replay check would refuse it, and the
  node would keep the failed route until the requester's next announce. For
  two minutes from asking (`Transport::doubt_path()`) such a path response
  is taken all the same, from any neighbour but the failed route's, and the
  first one taken is the route from then on. Its announce is often no newer
  than the failed route's, which would otherwise still be the one used. A
  neighbour whose answer arrives is one that hears the node and that the
  node hears;
- that route is on trial (`Transport::end_trial()`): the failed route is
  kept aside, out of the table, until the first reply along the new one is
  acknowledged or not. Acknowledged, the failed route goes. Not
  acknowledged, the new route goes and the failed one is back, and the
  next reply goes by it without asking anybody. A newer announce taken
  meanwhile ends the trial, and what was kept aside goes.

The neighbour of the failed route answers as well, from what it holds, and
usually first: it does not know that what lies behind it is gone. Its
answer says nothing new and is left to the replay check, so that the doubt
stays open for another neighbour's.

A reply that was acknowledged changes nothing: the routes are kept and
chosen as before. A route is never dropped only because an acknowledgement
did not come: where most packets are lost the acknowledgement is lost more
often than the reply, and the route may be the only one there is.

Up to 2.0.7 the route taken in doubt stayed, and the failed route went at
once. On a way that loses many packets that cost the route that worked:
one lost acknowledgement, and the first neighbour to answer other than the
failed route's own was often one heard well that held an old route leading
nowhere. The replies then went along it, all lost, until the node asked
again ten minutes later and the near neighbour's answer got through. In a
simulation of the node's own code (a near neighbour losing 30% of packets,
acknowledgements among them; a far one holding a route five hops long to a
requester that announced once and is no longer behind it) an updater's
answers went the far way 73% of the time, and 39% of them arrived; with
the trial, 15% and 56%, and five times the blocks an hour. Where the far
route works, and after a move, the figures are as before.

What this does not mend:

- After a restart the node does not know whether its last reply arrived.
  The first reply goes as before, and the rule holds from the next request
  on, which a collector sends two minutes later.
- No neighbour that hears the node holds a route to the requester. Nothing
  answers, the reply goes by the route the node has, and the node learns a
  new way back only from the requester's next announce. So
  `rgnode_telemetry.py` announces sooner when a node stops answering
  ([TELEMETRY.md](TELEMETRY.md)).
- A neighbour that answers from a route that is itself out of date. Its
  answer is taken, and costs one reply: that one is lost, and the node
  goes back to the route it had. When that route was the failed one with
  nothing behind it either, ten minutes later the node asks again.
- A way that loses most of what goes over it. The acknowledgements are lost
  too, so the node asks every ten minutes, tries a neighbour's route for a
  reply, and keeps it only when that reply is acknowledged. A reply whose
  acknowledgement alone was lost so sends the node back to the lossy route,
  and one acknowledged by chance keeps a poor route. None of this makes the
  way lose less.

A path response taken in doubt is an announce the requester signed, checked
as every announce is, but it may be an old one that somebody in radio range
recorded and sends again. For those two minutes such a replay can draw the
next replies to whoever sent it. They stay encrypted to the requester, and
they were being lost already; Reticulum is open to the same once it has
dropped a path.

**Beside Reticulum.** What Python Reticulum 1.6.1 and LXMF 1.3.1 do where
the node does something else (read in `RNS/Transport.py` and
`LXMF/LXMRouter.py`; the run "moved" of `telemetry_interop.py` has the node
among Python transport nodes):

| | Reticulum and LXMF | RGNode |
|---|---|---|
| Routes to a destination | one, that of the newest announce taken; a newer announce replaces it, also over more hops | up to three, that of the newest announce used; while a reply is unacknowledged, only that one is kept |
| A request arrives | changes no route | the routes through that interface count as fresh (`heard_from()`), which stops the node sending on every route older than 72 seconds and asking for each |
| A message nobody acknowledges | LXMF sends it again, up to five times, 10 seconds apart | not sent again: the requester asks again, and airtime is what a node has least of |
| The route of that message | dropped after the second try, and asked for; whatever answers first is taken | kept until a neighbour other than its own answers, then aside until the first reply along that neighbour's route is acknowledged, and back if it is not; asked for at the next request, not at once |
| An announce heard before | refused, unless the path was dropped, or was marked unresponsive after a link over it failed | refused, unless it is a path response from another neighbour within two minutes of asking in doubt |
| The failed route's own neighbour answers first | its answer is the route again | its answer is not taken |
| No path | the first try goes out on every interface, then the path is asked for | nothing is sent: the node asks, waits up to 20 seconds, then drops the request |

Packets the node passes on for others take the route of the newest
announce too (up to 2.0.4 the one with the fewest hops), and nothing there
watches for acknowledgements: a transport node sees no proof of what it
forwards unless the proof comes back through it. That is as it was.

The firmware updates' answers to an updater go the same way
([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "Taking the messages").

Each reply tells what the node knows of this: the route it goes by (hops,
next hop, side, and the age of the announce the route came with), the
answers left unacknowledged since the node started, and the routes it
dropped or doubted for them ([TELEMETRY.md](TELEMETRY.md), "The values"). Telemetry only
reads these: what the node does is as above.

**The reply** is a message whose list is the time, an empty title, an empty
content, and the one field `0x02`. The node has no clock: the time is the
one in the request plus what has passed since it arrived. The telemetry is
the time sensor, the battery sensor on a board that reads its battery, and
one custom entry labelled `rgnode` (`rtnode` from RTNode's firmware) whose
value is a map from the numbers in [TELEMETRY.md](TELEMETRY.md)'s table to
whole numbers. The first of them are the way back: the route the reply
goes by as the node writes it, from `Transport::select_all_paths()`, the
route `Transport::outbound()` sends on first, and the answers left
unacknowledged and routes doubted so far. A reply's list is 19
bytes around its telemetry, which leaves the telemetry 284. With every
value at its largest a node's values take more, 313 to 374 bytes, so a
reply carries those of every reply, and the LoRa settings and the two
groups of counters as they are due and fit: 251 bytes at most on a node
with LoRa and Bluetooth, 272 on one that also has WiFi, a backbone and the
local TCP server, and receives an update (TELEMETRY.md, "Not in every
reply"). The settings go to each requester on their own schedule.

**On a node with a backbone** the firewall would drop requests from the
backbone, which name only the node's own address, and the requesters'
announces, which nobody on the LAN side asked for. The node therefore
mentions its telemetry address and the listed requesters to the firewall
itself, every 30 seconds ([FIREWALL_ADDRESSES.md](FIREWALL_ADDRESSES.md)).

| Setting or build flag | Default | |
|---|---|---|
| Telemetry (setup page) | off | on: the node has an LXMF address and answers the listed requesters |
| Requesters (setup page) | none | up to four LXMF addresses; with none listed nothing starts |
| Announce interval (setup page) | 2 hours | 1, 2, 6, 12 or 24 |
| `TELEMETRY_REPLY_INTERVAL_S` | 60 | seconds between two replies to one requester |
| `lxmf_endpoint::ROUTE_ASK_INTERVAL_S` | 600 | seconds between two requests for the way back to one requester or updater |
| `lxmf_endpoint::ROUTE_WAIT_S` | 10 | seconds a reply waits for the answer to such a request |
| `lxmf_endpoint::ROUTE_DOUBT_S` | 120 | seconds from such a request in which a neighbour's path response is taken though its announce was heard before |

## 10. Which destinations a full path table keeps

*Code: `path_staleness()`, `Transport::cull_path_table()`, the distance
limit and the route slots in `Transport::inbound()`,
`Transport::write_path_table()`, `Transport::dump_paths()` and
`Identity::cull_known_destinations()`; the table's size and the limit in
`RNode_Firmware.ino`. Tests: `tests/host/test_path_hops.cpp`,
`tests/host/test_path_eviction.cpp`, `tests/host/test_path_saved.cpp`,
`tests/host/test_path_replay.cpp` (`tools/path_trace.py` turns a board's log
into a stream it replays).*

Reticulum keeps a path for every destination it hears. A node has room for
a few hundred (512 on a board with PSRAM, 24 without), and one in an area
with a busy LoRa network fills that within hours. One such node, over
LoRa alone, heard some 170 new destinations an hour: 94% of them 4 to 6
hops away (5 the most common), under 2% within 3 hops, and four in five
heard once. With room for 256 its table was full after 85 minutes and from
then on let a destination go every 20 seconds or so. So the node takes
fewer (the distance limit) and has to choose which to let go (staleness).

**Distance limit.** An announce heard on LoRa or another LAN-side interface
from more than 4 hops away is not taken, unless its destination has a
route already or a path request is waiting for it: one the node sent, or
one it passed on for a client. It is dropped on arrival: nothing is kept
for it (no route, identity or cached announce, and no place in the
firewall's whitelists, which every LAN-side packet's addresses go into and
which those announces turned over within the hour), it is not sent on, and
its signature is not checked.
Over 9.6 hours the node above heard 1,219 destinations: 16 within 3 hops,
79 at 4, 1,094 at 5 and 6, and 30 farther. Within 4 hops some 7 new
destinations came an hour against about 105 in all; routes expire after a
day, so 512 places are not filled there, where without the limit they
turned over every five hours. What it costs: a destination farther away is
reached through this node only once someone asks for it. A client that
asks gets the route as before, and the destination keeps it while it
announces; but the node no longer passes those announces on, so its
clients and the backbone do not hear of them from it. A backbone's
announces are not limited: the firewall lets them through for whitelisted
destinations only ([FIREWALL_ADDRESSES.md](FIREWALL_ADDRESSES.md)).

**Staleness.** A destination's staleness is the time since any of its
routes was last heard or used (a route is used when the node forwards over
it), times the square of the hops of its nearest route; a route over 0 hops
counts as 1. When a new destination finds the table full, the destination
with the largest staleness goes; on a tie, the one heard or used longest
ago. A destination twice as far must be heard four times as often to stay:
where the bulk is 5 hops away and lasts about 80 minutes unheard, as on
the node above, a neighbour 3 hops away lasts nearly four hours, one 2 hops
away eight, and one a hop away until its path expires. A destination just
heard is never the one to go.

Choosing by time alone, that node let its neighbours 1 and 2 hops away go
after 80 minutes unheard. Hops without the square gave a neighbour 3 hops
away a little over two hours and one 2 hops away a little over three: in a
replay of that node's traffic, neighbours announcing every three hours
still lost their routes. The price is that the few destinations 7 hops
away or more go sooner: after some 40 minutes unheard at 7 hops and 25 at
9, on that node. Choosing by bitrate over hops alone let LoRa destinations
go first however busy they were.

**Route slots.** A destination keeps up to three routes. When a fourth is
taken, the one with the largest staleness among the other three goes,
rather than the oldest, so that newer emissions heard first over far
routes do not push out the near one. The route used is the newest
announce's (§16); the others are kept behind it, for the node's own
packets when that one has not been heard from for a while, and for what
the backbone hands over (§3).

**Saved for a restart.** The node saves only a few routes to flash (12):
the destinations with the least staleness, those a full table would keep
longest. It used to save those with the best bitrate over hops, so a
neighbour unheard for most of a day was saved over one just heard a hop
further away. A route comes back with the time its announce was emitted
and its random blob, read from the announce saved with it: the route of
the newest is still the one used, and a copy of an announce heard before
the restart is still a replay (§16).

**Identities.** The identities learnt from announces are kept for at least
as many destinations as the table holds. When there are more, those of
destinations with no route go first, oldest first: a destination the table
keeps also keeps the identity that relaying its link proofs needs.

**In the log.** Every route taken is a `[PATH+]` line (destination, hops,
new or again, LAN or WAN side) and every destination let go a `[PATH-]`
line (its hops and seconds since heard or used). Every 10 minutes a
`[PATHS]` summary counts the destinations by distance and by time since
heard or used, what went, and the announces the distance limit did not
take (`[PATH-FAR]` keeps a running count, every 256th); every 30 minutes it
lists every route as `destination:hops:minutes`, with `W` for a route
learnt on the WAN side.

## 11. Airtime for traffic passing through

*Code: `far_ends()` and the `transmit()` calls in `Transport.cpp`,
`TransitCap.h`, and `LoRaInterface::send_outgoing()` in `RNode_Firmware.ino`;
the setting in `FirewallMode.h` and the setup page. Tests:
`tests/host/test_transit_far.cpp`, `tests/native/test_transit_cap.cpp`.*

In the 869.4–869.65 MHz sub-band a LoRa node may transmit 10% of the time,
counted over an hour. A node in a busy network passes on traffic between
other nodes, and that can take it past the limit: one node, a gateway with a
backbone, spent up to 34% of an hour transmitting when its LoRa traffic grew
about fivefold, nearly all of it passed on for others. On another, 96% of the
frames it sent were path requests it passed on.

**The limit.** A frame the node passes on between two ends that are both more
than one hop away is sent only while the node's airtime over the last hour is
below the limit for traffic passing through: 10% unless set otherwise in the
setup page, where 0 turns it off. The node's own frames, and frames to or from
its LoRa neighbours and its Bluetooth, LAN or backbone clients, are never held
back by it, so they may take the node a little past 10%; a lower limit keeps
room for them. A frame held back is not kept for later; it
is dropped, as if lost on the air, and the retries and proofs of whoever sent
it take over. The airtime limits that stop all sending (the 15-second and the
1-hour one) are separate, and stay off unless set; relayed announces have their
own cap, 2% of the airtime (§7).

**How far each end is.**
- A packet passed on by its route: its sender as many hops away as it has come,
  its destination as many as the route says.
- A link's request, traffic and proof: the two ends' hops in the link table.
- A proof sent back the way a packet came: the proof's sender as far as it has
  come, and the packet's sender as far as that packet had come, which the
  reverse table keeps for this.
- An announce passed on, a path response, and an announce the announce cap
  had queued: the announced destination. Whoever asked for a path response is
  not known there, so it is far when its destination is more than one hop
  away.
- A path request passed on: every transport node sends a request on as its
  own, so each arrives from one hop away. One that another transport node
  passed on names it, and whoever asked is beyond it: far. One straight from
  an end device (a client on Bluetooth or LAN, a LoRa device that is not a
  transport) names none: near. A neighbouring transport's own requests are
  far too: they cannot be told from those it passes on.

A client on Bluetooth or LAN, and a node on the backbone, is one hop away:
their packets arrive having come one hop.

**In the log and telemetry.** A `[TRANSIT]` line when the limit starts holding
frames back and when it stops, with how many it held, and a `[LoRa] TX HELD`
line for each (verbose). Telemetry has `rgnode_lora_transit_held_total` and the
state bit `rgnode_lora_transit_limited` (TELEMETRY.md); the last hour's airtime
it is measured against is `rgnode_lora_airtime_ratio`.

## 12. The firewall's whitelist after a restart

*Code: `Transport::read_path_table()` in `Transport.cpp`. Tests:
`tests/host/test_whitelist_restart.cpp` and `tests/qemu_whitelist` (the
same, on an emulated ESP32-S3 with its files on LittleFS, across a power
cycle).*

The firewall lets a packet from the backbone through only when one of its
addresses is on one of two lists: the local devices, whose announces the node
heard on LoRa or its local TCP server, and the addresses those devices'
packets named ([FIREWALL_ADDRESSES.md](FIREWALL_ADDRESSES.md)). Both are kept
in memory, so a restart empties them; the node puts back only the addresses
its own settings name (its updaters and telemetry requesters). From then on
the backbone could not reach a LoRa device until it announced again: on one
gateway, a radio that announces every two hours was out of reach for nearly
two hours after the gateway restarted. A probe the node used to send at
start, a path request for its own transport identity, did not bring devices
back: nodes answer a path request with the announce asked for, and do not
announce themselves for it. It is no longer sent.

Now the routes the node restores at start (§10: the 12 least stale) put back
the destinations they were learned for on LoRa or the local TCP server, as
their announces did before the restart, so those devices are reached at once.
A destination whose route was not among those saved still waits for its next
announce. In the log: `WL#1 from the restored path table: N local
destinations`.

## 13. Announce rate limiting

*Code: `lib/microReticulum/src/AnnounceRate.h`; used in `Transport::inbound()`
and `Transport::jobs()` in `Transport.cpp`. Tests:
`tests/native/test_announce_rate.cpp`, `tests/host/test_announce_rate.cpp`.*

A destination that announces much more often than the network needs, such as
an app announcing every minute, would have every one of its announces passed
on by every transport node on the way. Reticulum transport nodes limit this
for each destination, on every interface, unless configured otherwise. RGNode
does the same, with the same default numbers. In 2.0.2 and before the check was
there but never blocked anything, so the node passed on every fresh announce
it took.

**What is checked.** Every announce the node takes into its path table and
would pass on, except a path response: that is an answer for whoever asked,
and is never limited. The node's own announces do not come through here. An
announce the limit blocks still updates the path table and the cached
announce, so the path stays fresh and path requests for the destination are
answered as before; only passing it on is stopped.

**The numbers.** A *target* interval, 3600 seconds; a *grace*, 5; a
*penalty*, 0 seconds.

**For each destination** the node keeps the time of the last announce it let
through, a count of *violations*, and the time until which the destination
is blocked.

- The first announce of a destination is let through, and its time kept.
- While the destination is blocked, its announces are blocked, and nothing
  else changes.
- Otherwise: if the announce came sooner than the target after the last one
  let through, the violations go up by one; if not, they go down by one, but
  not below zero. When the violations are then more than the grace, the
  destination is blocked until the target, plus the penalty, after the last
  announce let through, and this announce is blocked. If not, it is let
  through and its time kept.

So a destination announcing every minute has its first six announces passed
on, and then about one an hour. One announcing once an hour or less often is
never blocked, and its announces on time also pay back violations from
earlier.

**Memory.** The node remembers as many destinations as its path table holds
(512 on a board with PSRAM, 24 without). When a new one finds the table
full, the entries no longer needed go first (below); then the destination
longest unheard that is not blocked; when all are blocked, the one longest
unheard. Once a minute the node forgets every destination that is not blocked
and has not had an announce let through for an hour, or for the target if
that is longer. Under heap pressure it forgets them all.

**In the log.** One blocked announce in 64 is logged at verbose level:
`[RATE] <destination> announces more often than every 3600s: not passed on
(<n> so far)`. `Transport::announces_rate_blocked()` counts them all; there
is no telemetry value, as the reply has no room for one.

| Build flag | Default | |
|---|---|---|
| `RNS_ANNOUNCE_RATE_TARGET` | 3600 | seconds; 0 turns the limit off |
| `RNS_ANNOUNCE_RATE_GRACE` | 5 | violations allowed before a block |
| `RNS_ANNOUNCE_RATE_PENALTY` | 0 | seconds added to a block |

## 14. Tunnel synthesis: saying who is at the other end of a connection

*Code: `Transport::synthesize_tunnel()` and
`Transport::tunnel_synthesize_handler()` in `Transport.cpp`; `TcpInterface.h`
asks for it when it connects. Tests: `tests/host/test_tunnel_synthesis.cpp`,
with vectors from Reticulum itself (`tests/native/tunnel_vectors.py`).*

When a Reticulum node connects to another over TCP, the side that connected
sends one packet first that says which transport node it is, signed with that
node's identity. From Reticulum 1.6.1 it also says which implementation and
version the node runs, whether it is a transport node, and the stamp costs it
asks. The other side checks it and, from 1.6.1, sends its own back. Nodes
show what they learnt next to the connection (in `rnstatus`: the remote
transport id, "Rem.Vers." and "Rem.Csts."); without it they show "Unknown
implementation, unknown version". Reticulum also uses it to find paths again
quickly when a connection comes back (a *tunnel*); RGNode does not keep
tunnels, and nothing in it depends on them.

**The packet** goes to the plain destination `rnstransport.tunnel.synthesize`
as a broadcast data packet, header type 1, on the one interface concerned.
Its data:

| Bytes | Part |
|---|---|
| 64 | the transport identity's public key |
| 32 | the interface's hash (any 32 bytes that name the interface on this node) |
| 16 | random bytes |
| 64 | the signature |
| the rest | the *extension*: a MessagePack map |

The signature is the transport identity's, over the public key, the interface
hash, the random bytes and the extension, in that order. A packet with less
than the first four parts (176 bytes) or more than a packet's data can hold
(464 bytes) is not valid.

**The extension** has five entries, keyed by small numbers (the same as in
an interface discovery announce, §5):

| Key | Value |
|---|---|
| `0xFD` | the implementation's name, a string: `RGNode` |
| `0xFC` | its version, a string: the release, such as `2.0.2` |
| `0x01` | whether the node is a transport node, a boolean |
| `0xFB` | the cost an announce's stamp must meet (§8), a float |
| `0xFA` | the cost a path request's stamp must meet (§8), a float |

A node on Reticulum 1.6.1 rejects an extension that misses any of the five,
or has a value of the wrong kind (the costs must be floats, not whole
numbers), or a version that does not start with a number, or a name with
characters it would strip. An extension is optional in the format: a node
from before 1.6.1 sends none.

**When RGNode sends it.** On its TCP interface in client mode (the
connection to a backbone), once each time the connection is made, on the
next pass of the main loop. RGNode as a TCP server does not answer with
its own: a TCP server interface sends to all its clients at once, and a
client that gets a second synthesis counts it as a protocol violation. Its
clients then show RGNode as unknown; the backbone it connects to does not.

**When RGNode gets one,** on any interface, it checks the length and the
signature, then reads the extension if there is one (it needs all five
entries, of the right kinds, as above). A good one is logged once per
connection: `[TUNNEL] <interface> is <transport id> (<implementation>
<version>, transport on|off, costs <announce>/<path request>)`, and
remembered on the interface. On the backbone side the firewall lets a
synthesis through to the node (it is never passed on) until one has been
taken on that connection; a TCP client connection forgets the far end's
when it is made again. A bad one is counted and logged (one in 16)
and otherwise ignored: Reticulum drops the connection on a bad signature,
RGNode leaves that to the far end, whose packet it was.

## 15. Announce type filter

*Code: the type filter at the top of `Transport::inbound()`, and
`ignore_destination_type()`, `allow_destination_type()` and
`required_types_only()` in `Transport.cpp`. Test:
`tests/host/test_announce_type_filter.cpp`.*

Reticulum 1.6.1 lets a node drop the announces of destination types it does
not want, as early as it can: an announce carries the *name hash* of its
type (the first 10 bytes of the SHA-256 of the full name, such as
`lxmf.delivery`) right after the public key, so the type is known before the
signature is checked. RGNode can do the same. It is off unless a build turns
it on; with nothing set, every type is taken, as before.

A type is given by its full name, or by its name hash as 20 hex digits
between angle brackets (`<…>`), for a type whose name is not known.

**Ignored types.** An announce of an ignored type is dropped on arrival, on
every interface, whoever sent it.

**Required only.** With this on, an announce is taken only when its type is
allowed, or when it comes straight from a device on one of the node's own
interfaces (LoRa, Bluetooth, the local TCP server: one hop, as it arrives).
A neighbour on the backbone is not one of the node's own devices. Turning it
on also allows `lxmf.delivery`: the node's telemetry and updates need the
announces of the addresses they answer.

An announce that is dropped is dropped before ingress control (§1), the
distance limit (§10) and the firewall, and nothing is kept for it: no path,
no identity, no rebroadcast. That holds for path responses too, so the node
cannot find a path to a type it does not take. One dropped in 64 is logged:
`[TYPE] announce of type <name hash> for <destination> not taken, <n> so
far`; `Transport::announces_type_filtered()` counts them all.

| Build flag | Default | |
|---|---|---|
| `RNS_ANNOUNCE_TYPES_IGNORED` | `""` | a comma-separated list of types always dropped |
| `RNS_ANNOUNCE_TYPES_ALLOWED` | `""` | a comma-separated list of types taken when required only is on |
| `RNS_ANNOUNCE_TYPES_REQUIRED_ONLY` | 0 | 1: only allowed types, and the node's own devices |

PlatformIO passes build flags through a shell: a `<name hash>` in them
needs quoting, or the shell takes `<` for a redirection.

## 16. Which announces are taken, and which route is used

*Code: `Transport::announce_is_fresh()` and the replay checks in
`Transport::inbound()`; `Transport::select_path()`, `select_path_for()`,
`select_all_paths()` and `keep_newest_path()`; `Transport::first_broadcast()`.
Tests: `tests/host/test_older_announce.cpp`, `tests/host/test_route_choice.cpp`,
`tests/host/test_after_path_response.cpp`.*

An announce carries the time its destination emitted it, to the second, in
its random part. For a destination it has a live route to, the node takes
an announce as Reticulum does: never one it has heard before, and otherwise
only one emitted after the newest it has heard, over any number of hops.
For a destination with no live route, any announce not heard before is
taken.

Three differences are kept, all for announces that Reticulum drops after a
path response, which is never passed on:

- An announce emitted in the same second as the newest, over no more hops
  than the nearest route, is taken: Reticulum drops it as not newer. A
  destination that answers a path request and announces in the same second
  would otherwise reach the requester as the answer only.
- A broadcast is held against the broadcasts taken only. One that waited
  (held by ingress control, §1, or in a queue) while a device asked for its
  destination and the destination answered is older than the answer.
  Reticulum drops it, and nodes further on hear of the destination only at
  its next announce. The node takes it and passes it on. The route used is
  still the answer's, the newer.
- The first broadcast of an announce heard so far only as a path response
  is taken and passed on. A neighbour about to pass an announce on, and
  asked for its destination meanwhile, answers with a path response first
  and broadcasts after. Reticulum takes the answer and drops the broadcast
  as heard before, so the announce stops at the node that asked. The node
  takes the broadcast if it came over no more hops than the nearest route
  and no broadcast as new has been taken. From the neighbour that answered,
  it is the same route and adds none. Later copies are replays, as ever.

Up to 2.0.4 an older announce over no more hops than the nearest route was
taken too. Taking an announce replaces the rebroadcast waiting for its
destination, so a node about to pass on the newer announce passed on the
older one instead, and the nodes behind it got the older one: its
application data and its ratchet. It took an older announce arriving late,
held in a queue or by ingress control. Found with a model of the node's
routing.

**Which route is used.** Reticulum keeps one path to a destination, that of
the newest announce it took, and replaces it with the next one taken, also
over more hops. The node keeps up to three routes (§10) and uses the route
of the newest announce, by the time it was emitted. Between routes of
announces emitted in the same second it uses the one with the best link
speed over hops: two announces from the same second, or one taken again as
a path response in doubt (§9). That is where the link's speed still
decides, as Reticulum's interface "gravity" lets the same announce heard
again on a preferred interface replace the path. A copy of an announce
heard before is a replay as ever, so a route over the backbone does not
win over a newer one by radio because its link is faster.

The other routes are kept behind it, in the same order: the node's own
packets also go out on the next when the one in use has not been heard
from or used for 72 seconds (outbound hedging), and what the backbone hands
over takes the first that is not on the backbone (§3).

Up to 2.0.4 the node used the route with the best link speed over hops,
whatever announce it came with. After a neighbour moved out of range, its
route over fewer hops stayed the one used, though the destination's newer
announces came another way: packets passed on for others went to where it
was, until that route expired, a day after its announce. The node never
marks a route unresponsive when something sent along it fails, so nothing
else ended it. It took a neighbour that moved, a radio moved or a link
that faded. RGNode's own LXMF replies had been covered since 2.0.4 (§9),
transit traffic was not.

While a reply is unacknowledged the node keeps only the route it uses
(`keep_newest_path()`, §9). That was the route taken last, which after a
late copy of an older announce was the older's: the newer announce's
route went. Both found with a model of the node's routing.

## 17. Which announces go on LoRa

*Code: the announce rules in `Transport::outbound()`, `route_leads_to_backbone()`
and `path_time_for()` in `Transport.cpp`, the interface's
`announces_from_backbone` in `Interface.h`; the setting in `FirewallMode.h`
(`LORA_ANNOUNCES_*`), `NodeSettings.h` (number `0x38`, `lora_announces`),
`RNode_Firmware.ino` (where the LoRa interface is set up) and the setup page's
"LoRa announces". Test: `tests/host/test_lora_announces.cpp`.*

A gateway passes on by radio every announce its backbones hand over that the
firewall lets through, up to the announce cap (§7), and every announce its
radio neighbours send. The firewall lets a backbone's announce through once
anything on the node's LAN side, a radio included, has named that
destination; with a busy backbone and busy radio neighbours that is the cap,
all day. Other gateways in range then learn internet destinations "by radio,
through this node", sometimes over fewer hops than their own backbones offer,
and pull traffic for them across the channel.

One setting, three values:

| Value | Setup page | On LoRa |
|---|---|---|
| 0 (default) | All (full mode) | every announce, as before the setting |
| 1 | None from the backbones | none whose route leads to a backbone; the node's own and its radio neighbours' still go |
| 2 | None (access point mode) | none at all, the node's own included |

Whatever the value:

- **A path response still goes.** It is sent to the one interface the
  request came from, not broadcast. Radios find any destination, internet
  ones included, by asking for a path; the node answers from its path table,
  or asks its backbones and answers when they do (a request it forwards is
  answered on the interface it came from, as in Reticulum).
- **Only LoRa is concerned.** The backbones, the LAN and Bluetooth get the
  same announces as before.
- **It takes effect at the next start.** It is in NVS (namespace `radio`,
  key `announces`), as the EEPROM image has no room left; a value this
  firmware does not know counts as 0.

**None from the backbones (1)** is RGNode's own rule; Reticulum has none
quite like it. An announce is "from a backbone" when the node's route to its
destination leads out of a backbone interface: the shape of Reticulum's
`announces_from_internal`, which judges an announce by the interface the
route to its destination leads out of. The node's own destinations never
are. The LoRa interface stays in full mode:
its paths last as long as before. An announce that came by radio counts as a
radio neighbour's even when another gateway took it from the internet: this
setting stops the node's own backbones, not someone else's.

Reticulum's modes do not give this. With the LoRa interface roaming and the
backbones in boundary mode, as close as they come, announces heard by radio
would no longer reach the backbones, and radio-only nodes would vanish from
the internet.

**None (2)** is Reticulum's access point mode, as Reticulum has it:

- **No announce is broadcast on the interface.** Not one from a backbone, not
  one a radio neighbour sent, not the node's own. Announces heard by radio
  still go to the backbones and the node's other interfaces.
- **A path heard on it expires sooner:** after `AP_PATH_TIME` instead of
  `PATHFINDER_E`, as Reticulum's `path_timeout_from_interface()` has it. The
  times are this library's, a seventh of Reticulum's: 6 hours and a day, for
  Reticulum's day and week. A roaming interface's paths get
  `ROAMING_PATH_TIME` the same way; RGNode has none.

Radios that hear only this node then learn of each other only by asking for
paths, which takes a request and an answer each time a route is old.

In firewall mode the node applies no other mode rule: announces go to every
other interface, subject to the firewall and the cap.
