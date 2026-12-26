# Radio neighbours

Whom a node hears by radio, how well and when, in two tables:

- **Heard directly**: the nodes whose own announces come straight to this
  one over LoRa or Bluetooth, each with its signal; programs on another
  device too, with that device.
- **Heard through a relay**: the nodes whose announces another node passed
  on, each with that relay, the number of hops, and the signal of the last
  leg, from the relay to here.

Telemetry ([TELEMETRY.md](TELEMETRY.md)) carries the RSSI and SNR of the
last LoRa packet, whoever sent it. On a roof with several neighbours that
does not say which one is heard well, which one has gone quiet, or what is
reached only through another.

It is the receiving side only. How well a neighbour hears this node is
not something listening can tell, and is not part of this.

The node only listens. It sends nothing to find its neighbours, nothing
about routing uses the tables, and they go only to a listed telemetry
requester that asks for them.

**One board so far**, a gateway with an earlier build: both tables answered.
The tables, the requests and the collector are tested on a host, against
Python LXMF too ("Tests", below). No test reaches the reading of
Bluetooth's RSSI.

## Turning it on

In the setup page, under Telemetry: **Radio neighbours**, off unless turned
on; one setting for both tables. It works with telemetry on and a requester
listed, and does nothing without. A node that takes firmware updates can
have it set from afar: `rgnode_update.py set NODE telemetry_neighbours=on`
([FIRMWARE_UPDATE.md](FIRMWARE_UPDATE.md), "Settings and a restart").
While off, the node keeps no tables at all.

The tables are in memory only: **a restart empties both**. "First heard" is
the first time since then, not ever, and the same node starts over with one
sample. Each reply says since when its table is kept, so a first heard just
after that means nothing.

## Asking for them

```
$ python tools/rgnode_telemetry.py neighbours roof=<telemetry address>
roof: address 2d711642b726b04401627ca9fbac32f5, identity a1fce4363854ff888cff4b8e7875d600
Heard directly: 4 of the 4 in the table, at 2026-12-26 10:05:03. The table is kept since 2026-12-25 08:05:03.
                                                  SNR, dB                       RSSI, dBm
  Node                                    Medium     last    avg    low   high    last   avg   low  high  Samples  First heard          Last heard           On the device
  148de9c5a7a44d19e56cd9ae1a554bf6        LoRa      +5.25  +5.00  +3.50  +6.00     -98   -98  -102   -96        7  2026-12-25 11:49:43  2026-12-26 10:04:12  3e23e8160039594a33894f6564e1b134
  ca978112ca1bbdcafac231b39a23dc4d        BLE        none                          -61   -63   -78   -55        9  2026-12-26 08:04:53  2026-12-26 10:03:58  -
  3e23e8160039594a33894f6564e1b134        LoRa      +5.50  +5.25  +3.00  +6.75     -97   -98  -103   -95       23  2026-12-25 08:14:52  2026-12-26 09:34:59  -
  ca978112ca1bbdcafac231b39a23dc4d        LoRa      -6.25  -4.50  -9.75  -1.00    -112  -110  -119  -104        4  2026-12-25 17:05:03  2026-12-26 00:53:03  -
Heard through a relay: 3 of the 3 in the table, at 2026-12-26 10:06:09. The table is kept since 2026-12-25 08:05:03.
The signal is the relay's, received here: the last leg, not the signal of the node named.
                                                  SNR, dB                       RSSI, dBm
  Node                              Hops  Medium     last    avg    low   high    last   avg   low  high  Samples  First heard          Last heard
 through 3e23e8160039594a33894f6564e1b134
  2e7d2c03a9507ae265ecf5b5356885a5     2  LoRa      +5.00  +5.25  +3.00  +6.50     -98   -98  -103   -95       11  2026-12-25 10:12:38  2026-12-26 09:59:19
  18ac3e7343f016890c510e93f9352611     4  LoRa      +5.75  +5.50  +4.00  +6.00     -96   -97  -101   -95        3  2026-12-25 22:59:29  2026-12-26 07:34:09
 through 3f79bb7b435b05321651daefd374cdc6
  2e7d2c03a9507ae265ecf5b5356885a5     3  LoRa      -9.50  -9.50  -9.50  -9.50    -118  -118  -118  -118        1  2026-12-25 09:39:29  2026-12-25 09:39:29
```

(Made-up values.)

- A node gives one reply a minute, of any kind, so this takes over a
  minute, and one more for each further reply a full table takes. `--first`
  asks for one reply of each table, those heard last.
- **Samples** are few. Announces are rare by design, so a neighbour gives a
  few a day. That is enough to say who is heard, how well on average and
  who has gone quiet. It is not enough to tune an antenna by watching the
  numbers move.
- **RSSI** over LoRa is the radio's own figure, as
  `rgnode_lora_last_rssi_dbm` is. On a board with an amplifier in front of
  its receiver it includes that amplifier's gain, so compare it between
  neighbours of one node and not between boards. SNR has no such offset.
- Without an answer, the node may have its radio neighbours turned off.

`--json` has all it takes to draw who hears whom. For each node asked: its
`address` and `identity`; and `direct` and `relayed`, each with the table's
`time`, `kept_since`, how many entries are `in_table` and how many were
`sent`, its `places`, how many `gave_way`, and the `entries`: `node`,
`medium`, `samples`, `first_heard`, `last_heard`, and

- in `direct`: `rssi_dbm` and `snr_db`, the signal from `node` to the node
  asked; and `device`, the transport identity of the device that `node` is
  a program on, or `null` when its announce names none;
- in `relayed`: `relay`, `hops`, and `last_leg_rssi_dbm` and
  `last_leg_snr_db`, the signal from `relay` to the node asked. Nothing
  here says how well anybody hears `node` itself.

Identities, relays and the node asked are all named by identity hash, so
the same node has the same name everywhere. A signal has `last`,
`smoothed`, `lowest` and `highest`, or is `null` where there is none. Times
are ISO 8601, in the collector's local time with its offset.

### In Prometheus

`rgnode_telemetry.py serve --neighbours SECONDS` asks each node for one
reply of each table too, once in that many seconds (no less than
`--interval`), after its telemetry. As those heard last come first, the
rounds together carry everybody who announces. Off by default: it costs the
airtime below, and every node ever heard becomes a series.

| Metric | Labels | |
|---|---|---|
| `rgnode_radio_nodes` | `table` | entries in the table, `direct` or `relayed` |
| `rgnode_radio_nodes_gave_way_total` | `table` | entries that gave their place to another |
| `rgnode_radio_nodes_since_timestamp_seconds` | `table` | since when the table is kept |
| `rgnode_neighbour_rssi_dbm` | `neighbour`, `medium`, `stat` | heard directly; `stat` is `last`, `smoothed`, `lowest` or `highest` |
| `rgnode_neighbour_snr_db` | `neighbour`, `medium`, `stat` | the same; not over Bluetooth |
| `rgnode_neighbour_samples_total` | `neighbour`, `medium` | stops at 65,535 |
| `rgnode_neighbour_first_heard_timestamp_seconds` | `neighbour`, `medium` | |
| `rgnode_neighbour_last_heard_timestamp_seconds` | `neighbour`, `medium` | |
| `rgnode_neighbour_device_info` | `neighbour`, `medium`, `device` | 1; which device a program runs on, only for those whose announce names it |
| `rgnode_relayed_hops` | `origin`, `relay`, `medium` | to the node `origin`, heard through `relay` |
| `rgnode_relayed_last_leg_rssi_dbm` | `origin`, `relay`, `medium`, `stat` | of the relay, not of `origin` |
| `rgnode_relayed_last_leg_snr_db` | `origin`, `relay`, `medium`, `stat` | the same; not over Bluetooth |
| `rgnode_relayed_samples_total` | `origin`, `relay`, `medium` | stops at 65,535 |
| `rgnode_relayed_first_heard_timestamp_seconds` | `origin`, `relay`, `medium` | |
| `rgnode_relayed_last_heard_timestamp_seconds` | `origin`, `relay`, `medium` | |

All carry `node`, the one that was asked, and the time of its table. A node
that is not in a reply has no new reading.

## Who is entered, and where

Only announces count: of all packets, only they say who sent them. A node
is entered under the hash of its identity, once the announce's signature
was found good.

| An announce heard by radio | Entered |
|---|---|
| at 1 hop | heard directly: the identity that announces, with the signal it was received with, and the device, if a transport id in its header names one |
| at 2 hops or more, with a relay's transport id in its header | heard through a relay: the identity that announces, with the relay, the hops, and the signal of the frame, which the relay sent |
| the same, but a path response | nowhere |
| at 2 hops or more, with no relay named | nowhere: nobody can be named |
| with a bad signature | nowhere |

Hops are as Reticulum counts them: 1 when the announce was received from
the device it was made on.

A relay gets no entry, and no sample, for what it passes on. It is heard
directly only when it announces itself, or a program on it does.

**Programs on another device.** Where programs share a device's Reticulum
instance, that instance sends their announces, with its own transport id
and without counting a hop. The frame came straight from the device, so the
program is heard directly, and its entry names the device. An announce of
the device's own names none. The entry has the device of the newest
announce. (With Reticulum's option `local_hops_delta` an instance claims
some hops more on purpose, for itself and its programs. They then show as
heard through it, and nothing tells them from nodes that are.)

**Path responses.** A relay answers a request for a path with the last
announce it kept, of whatever age. That does not say the node was heard: it
may have been off for a week. So a relay's path responses are not entered.
At 1 hop the answer came from the device itself, for itself or for a
program on it, and is a direct reception. No other device's can come with
1 hop: a relay's own distance to anybody not on it is 1 at least, and its
answer is counted one more here. Of a program, such an answer proves that
its device was heard, not that the program still runs.

**Announces this node sent.** What it sends out over LoRa for the clients
of its TCP server, and for nodes it relays, comes back from the relays that
hear it, at least two hops farther than this node's own distance. These
entries are kept: they can be the only sign of a relay, and they show that
the relay hears this node.

Announces from the local TCP server or a backbone are never entered. Nor
are the node's own that come back, nor one the node does not take at all:
one without the network stamp a node asks for, of a type it is set to
ignore, one that ingress control had no room to hold, or one from farther
than the distance limit (four hops) for a destination it has no route to
([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §1, §8, §10, §15). So
nodes far away are missing from the second table, as they are from the
node's paths.

**LoRa and Bluetooth do not mix.** Each entry is for one medium, and a node
heard over both has two. Bluetooth's RSSI is its connection's, at most five
seconds old when the announce came. It has no SNR, which is sent and shown
as none, not as 0. A V3 has no Bluetooth.

**Several relays, other hops.** There is an entry for each node, relay and
medium, so a change of relay shows: the new one has an entry of its own,
and the old one stays with the time it was last heard. The hops are those
of the last announce through that relay. 2 hops is the relay alone in
between.

**In both tables.** Every neighbour's announce comes back from the relays
around it, and would fill the second table with nodes heard directly. So
while a node was heard directly in the last six hours, copies from a relay
are not entered. After that they are, and the node is in both tables: the
times say that it was heard directly until then, and through whom since.

### How far to trust it

The signature covers the node's identity, not the way the announce came:

- **Proven**: that the node named made the announce.
- **Not proven**: the relay's or the device's id and the number of hops,
  which are not signed. Somebody in radio range can write any into a frame.
- **A real announce can be replayed.** Recorded and sent again, it enters
  its node as heard now, and directly, with the signal of whoever replayed
  it.
- Identities cost nothing to make, so somebody can fill the tables with
  real ones of their own and push others out.

Nothing but these tables is affected.

## What the node keeps

16 places for nodes heard directly, 32 for those heard through a relay. An
entry has the last, smoothed, lowest and highest RSSI and SNR, a count of
samples, and the times first and last heard. A smoothed value moves an
eighth of the way to each new reading.

16 is more than a LoRa node and its few Bluetooth connections usually hear
directly; there are always more nodes behind a relay than beside one.

In a full table the entry heard longest ago gives its place to a new one.
Ranking by signal would need a figure that LoRa and Bluetooth share, and
there is none; and a strong signal would push out the weak neighbours one
wants to know about. How many gave way is counted, so a collector can tell
the table is too small for the site.

Times are seconds since the node started, a clock that nothing sets. An
announce that ingress control held back is entered when it is let in, with
the signal and the time it arrived with.

## The messages

LXMF messages of one packet, as telemetry's are
([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9), with LXMF's fields
for an application's own data: the custom type (`0xFB`) is `rgnb`, and the
custom data (`0xFC`) is below. Sideband's telemetry has no place for such a
table, so unlike telemetry this format is RGNode's own; firmware updates
use the same two fields with the type `rgfw`. Numbers are big-endian.

**A request** is `0x01` for the nodes heard directly or `0x02` for those
heard through a relay. A second byte, if there is one, is how many entries
to pass over: what did not fit one reply is asked for so. Entries are
sorted when asked for, so one heard between two requests can come twice, or
have moved past. A request is held to every check a telemetry request is:
the listed requesters only, their signature, newer than the last request
answered, and one reply a minute, of any kind. A node with the tables
turned off neither answers nor acknowledges it, as one with older firmware
does not.

**A reply** begins with

| Bytes | |
|---|---|
| 1 | `0x11` direct, `0x12` through a relay |
| 1 | entries in the table |
| 1 | places in the table |
| 1 | entries passed over |
| 3 | entries that gave way to others |
| 4 | how long the table has been kept, in seconds |

then, for nodes heard through a relay, one byte with the number of relays
in this reply and their transport ids, 16 bytes each. Entries follow, those
heard last first, as many as fit:

| Bytes | |
|---|---|
| 16 | the node's identity |
| 1 | through a relay only: hops |
| 1 | medium: 1 LoRa, 2 Bluetooth, and `0x80` more when the entry ends with a device; through a relay, the medium in the upper four bits and which of the relays above, from 0, in the lower |
| 4 | RSSI last, smoothed, lowest, highest, each as dBm below zero (97 is -97 dBm); `0xFF`: none |
| 4 | SNR last, smoothed, lowest, highest, signed, in quarters of a dB; `0x80`: none |
| 2 | samples, up to 65,535 |
| 3 | age of the last, in seconds, up to 16,777,215 (194 days) |
| 3 | age of the first, the same |
| 16 | heard directly only, and only with that `0x80`: the transport id of the device it is a program on |

A reply has room for 275 bytes beside the type: eight nodes heard directly
(seven with up to two on a named device, six with up to four, five if all
are), or seven heard through one relay (five, if each has a relay of its
own). Full tables take two to four replies and five to seven.

**The time.** The node has no clock. A reply's time is the requester's,
from its request, and what passed since it arrived, as for telemetry; the
collector counts the ages back from it. So every time is early by as long
as the request took to arrive: a second or so, or minutes over a slow way
where it was sent more than once.

## What it costs the node

As [PERFORMANCE_STRATEGY.md](PERFORMANCE_STRATEGY.md) asks of every change.
Sizes are of the builds; nothing here was measured on a board, except the
signature check (`tests/bench_sha`).

| | Off | On |
|---|---|---|
| Flash | 6.8 kB more on every board; a V3 then uses 50.5 % of its slot | the same |
| Static RAM | none on a V3, 48 bytes on a V4 (Bluetooth) | the same |
| Heap | none; while ingress control holds announces, 24 bytes more for each | 3.3 KB when telemetry starts, where Reticulum's other objects are (PSRAM on a V4), and no more after |
| Loop time | a copy of 24 bytes per radio packet | the same, and for each announce by radio whose signature was good, one SHA-256 of 64 bytes and a walk over at most 48 entries |
| Signature checks | none | none: Transport checks each copy of an announce it takes, 15 ms each, with or without this. A bad one goes no further, so a flood of them costs what it did |
| Bluetooth's task | nothing | a command to the controller for the RSSI, and the wait for its answer, once in five seconds for each connection that writes. `loop()` never waits for it |
| Flash writes | none | one when the setting is changed |
| Airtime | none | none until asked. Each request over LoRa at SF8 and 250 kHz: the request 0.3 s, its proof 0.15 s, the reply up to 0.7 s when full (1.2 s at SF9), and the reply's proof. Everything from full tables is seven to eleven of these, a minute apart |

## What it does not say

That a neighbour hears this node, how many of its packets are lost, or how
far away it is. An announce heard is a reception, one way. A neighbour
that is quiet may simply have sent nothing.

## Tests

- `tests/native/test_radio_neighbours.cpp`: the tables (places, two media,
  devices, relays, hops, limits, times across a clock's wrap) and their bytes.
- `tests/host/test_radio_announces.cpp`: which announces Transport hands
  on, with what signal; bad signatures, TCP and backbones, ingress control.
- `tests/host/test_neighbour_request.cpp`: who is entered in which table,
  path responses and programs on a device included, who gets them, the rate limit, and a node with them turned off.
- `tests/host_node/run_telemetry.sh`: the node and the collector against
  Python Reticulum and LXMF, in packets and over a link, and beside a
  device whose shared instance serves a program
  ([CONTRACT_TESTS.md](CONTRACT_TESTS.md)).
- `tests/collector_checks.py`: reading the tables, their series and JSON,
  and what is asked for when.
