# RGNode Contract Tests

Read with [CORE_PRINCIPLES.md](CORE_PRINCIPLES.md) (the firewall rules),
[FIREWALL_ADDRESSES.md](FIREWALL_ADDRESSES.md) and
[PERFORMANCE_STRATEGY.md](PERFORMANCE_STRATEGY.md) (the budgets). This file
covers whether the node does what the apps on either side of it rely on:

- **The LAN routes freely.** Announces, path discovery, links and resources
  pass between every pair of LAN media: RGNode's local TCP server, Bluetooth
  (Prns native; Columba's protocol is covered by `tests/bench_ble_columba.py`)
  and LoRa.
- **The WAN firewall holds.** WAN packets without a whitelisted address die
  at reception; unsolicited WAN announces never reach the LAN; LAN traffic
  goes everywhere and teaches the whitelists; the replies it asked for get
  back in.
- **Links and resources work** across every crossing above, both ways, and
  keep working while the LAN churns.
- **WiFi, Bluetooth and LoRa coexist**: all three carry traffic at once and
  the node stays healthy.

Everything runs from `tests/bench_contracts.py`, which starts one
`tests/contract_agent.py` per endpoint. An agent is a Reticulum instance on
exactly one medium, driven over stdin with JSON commands; it owns an
announced destination and a *silent* one that is never announced, so the
only way to find the silent one is a path request that the agent answers.

## The bench

| Piece | What | Notes |
|---|---|---|
| Node | V4.2, `rgnode_heltec_v4_bench` | backbones off, local TCP server on 4242, TX power 2 dBm; Bluetooth on (the default). For the WAN suite, build with `PLATFORMIO_BUILD_FLAGS="'-DRGNODE_BENCH_WAN_HOST=\"<Mac IP>\"' -DRGNODE_BENCH_WAN_PORT=4290"` |
| Node log | host-timestamped serial log (`<time> <line>` per line) | `--node-log`; the WAN flood and the soak read the node's own `[RES]`, `[STALL]`, table and whitelist reports from it |
| TCP | agents on RGNode's local TCP server | `tcp`, `tcp2`, … (a trailing digit starts another agent on the same medium) |
| Bluetooth | prnsd 0.3.7 on the Mac, `tests/prnsd/config`; agent on its loopback port 4270 | start prnsd from Terminal: macOS gives Bluetooth only to apps it can ask |
| LoRa | stock RNode (Heltec V3, fw 1.86) on a serial port | 914.875 MHz, SF10, 125 kHz, CR 4/5, 2 dBm |
| WAN | stand-in backbone: `../.venv/bin/rnsd --config tests/wan-backbone` | one TCP server on 4290 (gateway mode, no ingress control) and nothing else, so no test traffic leaves the bench; the WAN agents connect to it too |

```
../.venv/bin/python tests/bench_contracts.py lan  --media tcp,prnsd,lora --rnode-port /dev/cu.usbserial-0001
../.venv/bin/python tests/bench_contracts.py wan  --media tcp,tcp2 --node-log <serial log>
../.venv/bin/python tests/bench_contracts.py soak --media tcp,prnsd,lora --rnode-port /dev/cu.usbserial-0001 \
    --node-log <serial log> --soak-s 1800
../.venv/bin/python tests/bench_lora_neighbour.py --node-log <serial log>
```

`bench_lora_neighbour.py` plays two LoRa devices in range of each other with
the one RNode: first as a Reticulum endpoint that announces, then raw over
KISS, sending what its neighbour would (a packet, a link request, a packet on
that link — none naming a next hop) and listening for RGNode sending any of
them again.

Results go to `tests/bench-results/<time>-contracts-<suite>/results.json`.

## The checks

**lan**, for every ordered pair of agents:

| Check | Passes when |
|---|---|
| announce | A's announce reaches B |
| path | A finds B's silent destination (skipped through prnsd unless `--prnsd-gateway`: see below) |
| link | A's Link to B carries 3 echoes (400 B; 200 B with LoRa) and a resource (20 kB; 1.5 kB with LoRa) that B receives intact (SHA-256) |
| packet | A sends B 3 single packets (no link; 10 s apart on LoRa, as an app sends messages); all arrive and all 3 proofs come back |

**wan**, with LAN agents `a`, `b` and a WAN agent `w`:

| Check | Passes when |
|---|---|
| wan-path-unmentioned | `w` finds no path to `a`'s silent destination: the request dies at the firewall |
| wan-announce-held | `w`'s announce reaches no LAN agent |
| lan-announce-out | each LAN agent's announce reaches `w` |
| lan-path-wan, lan-path-wan-silent | `a` finds `w`'s destinations, announced and silent |
| lan-path-lan | `a` finds `b`'s silent destination, which puts it on the whitelist |
| lan-link-wan, wan-link-lan | links both ways carry echoes and an intact resource |
| lan-packet-wan, wan-packet-lan | single packets both ways arrive and their proofs come back (through the reverse table) |
| wan-path-mentioned | `w` finds `b`'s silent destination once the LAN has mentioned it |
| wan-announce-known | `w`'s next announce reaches `a`, which asked for it |
| wan-link-survives-churn | after `b` announces 260 fresh destinations (more than the whitelists hold), open links still carry echoes, the WAN side speaking first as well as the LAN side |
| wan-reaches-quiet-lan | after the churn, `w` can still open a link to `a`, which has stayed quiet |
| wan-flood | a WAN agent announces fresh destinations at 20/s for 60 s: no LAN agent hears one, echoes on a LAN–WAN and a LAN–LAN link keep coming back (≥ 90 %), the node neither reboots nor panics |

**announce cap** (`tests/bench_announce_cap.py`), a LAN agent on the local TCP
server and a WAN agent on the stand-in backbone, with the node's serial log.
LoRa (under 50 kbps) sends a relayed announce only once the previous one has
had tx_time / 2 % to clear; the rest queue. LAN-side path requests are never
held back; backbone ones wait for the cap:

| Check | Passes when |
|---|---|
| cap-spacing | the LAN's five fresh announces leave LoRa at least a cap window apart (`--window`; 90 s for 183 B at 814 bps) |
| lan-preq-out | LAN path requests for unknown destinations go out on LoRa within 5 s while those announces are queued |
| wan-preq-held | a backbone path request for a whitelisted unknown destination is searched for (DISCOVERY-EXPIRED) but not sent on LoRa in that window |
| wan-uncapped | the backbone hears every flooded announce |
| node-stayed-up | the node neither panics nor restarts during the run |

**soak**, all at once for `--soak-s`:

| Flow | Traffic | Passes when |
|---|---|---|
| wifi<->bt | TCP ↔ Prns: echo every 1 s (400 B), resource every 60 s (20 kB) | loss ≤ 1 %, every resource intact |
| wifi<->lora | TCP ↔ LoRa: echo every 30 s (100 B) | loss ≤ 10 % |
| bt<->lora | Prns ↔ LoRa: echo every 60 s (100 B) | loss ≤ 10 % |
| wan<->wifi | WAN ↔ TCP: echo every 2 s (400 B), resource every 120 s (20 kB) | loss ≤ 1 %, every resource intact |
| soak-node | the node's own reports | no reboot, no panic |

At SF10 an echo round over LoRa (request, proof, reply) is about 5 s of
airtime; the two LoRa flows keep the channel about a quarter busy.

## Network stamps, on a host

Reticulum 1.6's stamps on path requests and announces
([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §8) are checked against
Python Reticulum without a board. `tests/host_node/run.sh` builds RGNode's
transport for the host (`host_node.cpp`: `lib/microReticulum`, compiled as
the V4 firmware compiles it, with one TCP link where a board has its radio
and one where it has its backbone) and puts it between three Python
instances (`stamp_agent.py`):

```
phone --- host_node --- server --- remote
    LAN side       backbone
```

The server is a transport node whose listener for the node is in gateway
mode. In most scenarios it and the remote require stamps, as Reticulum 1.6.2
does by default; where they should not, they are told not to
(`stamp_agent.py --lenient`), as 1.6.1 was by default.

```
pio run -e rgnode_heltec_v4        # once: fetches the libraries the host build uses
tests/host_node/run.sh --before <commit> --python <python with rns 1.6.2> --old-python <python with rns 1.5.7>
```

`--before` also builds the tree as it was at a commit from before the
change, and `--old-python` gives the phone a Reticulum from before 1.6; both
are optional and the scenarios that need them are skipped without. It takes
about a quarter of an hour, most of it Python making value-25 stamps.

| Check | Yes when |
|---|---|
| phone-path | the phone finds a path to the remote's announced destination (asked 12 s after the server heard the announce, so the path comes from the request) |
| phone-path-silent | the phone finds a path to a destination the remote never announced (the remote makes that destination's stamp before the scenario starts; see below) |
| phone-announce | the server learns of the phone from the phone's announce |
| node-announce | the server learns of the node's probe destination from the node's announce |

A Reticulum 1.6 destination answers a path request with an announce, and
makes its stamp then if it has none: seconds of proof of work, at times
more than the 15 s a transport keeps a path request open
(`PATH_REQUEST_TIMEOUT`, the same in the node). The answer then comes back
too late to be passed on, and phone-path-silent failed about one scenario in
ten, on any build. The remote therefore makes its silent destination's stamp
before it reports ready (`stamp_agent.py --stamp-silent`), so the check
measures the request's way through the node.

What should come out (rns 1.6.2; the old phone on rns 1.5.7). The node as
built requires stamps; `lenient` is built with `RNS_REQUIRE_STAMPS=0`, as
are `off` and `busy`:

| Scenario | Node build | Others require stamps | phone-path | phone-path-silent | phone-announce | node-announce |
|---|---|---|---|---|---|---|
| before, phone on 1.6 | before the change | yes | no | no | yes | no |
| before, phone without stamps | before the change | yes | no | no | no | no |
| before, nobody requires stamps | before the change | no | yes | yes | yes | yes |
| phone on 1.6 | as built | yes | yes | yes | yes | yes |
| phone without stamps | as built | yes | no | no | no | yes |
| phone on Reticulum before 1.6 | as built | yes | no | no | no | yes |
| node requires stamps, phone on 1.6 | as built | no | yes | yes | yes | yes |
| node requires stamps, phone without stamps | as built | no | no | no | no | yes |
| not required, phone without stamps | `lenient` | yes | yes | yes | no | yes |
| not required, phone before 1.6 | `lenient` | yes | yes | yes | no | yes |
| nobody requires stamps, phone on 1.6 | `lenient` | no | yes | yes | yes | yes |
| nobody requires stamps, phone before 1.6 | `lenient` | no | yes | yes | yes | yes |
| stamping off, phone on 1.6 | `off`: `RNS_STAMP_PATH_REQUESTS=0`, `RNS_STAMP_ANNOUNCES=0` | yes | yes | yes | yes | no |
| stamping off, phone without stamps | the same | yes | no | no | no | no |
| busy with an announce stamp | `busy`: `RNS_ANNOUNCE_STAMP_VALUE=60` (never found) | yes | yes | yes | no | no |

Read across:

- **Before the change** a node loses the stamp of every path request it
  passes on, so behind a server that requires stamps even a phone on 1.6
  finds nothing. The phone's own announce gets through: its stamp is in the
  app data, which the node never read.
- **A phone that stamps** has its stamp passed on. **A phone that does not**
  gets nothing through a node as built, as through any Reticulum 1.6.2
  node. Built not to require stamps, the node stamps such a phone's path
  requests for it; its announces the node cannot help: the stamp would have
  to be in the data the phone signed. Such a phone finds others, and is not
  found from beyond a node that requires stamps, until its app is on
  Reticulum 1.6.
- **The node's own announce** is taken by the server once the node has made
  its stamp, and a node restarted with the stamp it kept is taken at once.

This is the transport code and nothing a board adds: no radio, no 2 ms
slices on an ESP32, no NVS, no heap limits. Those are in "Open".

## Telemetry over LXMF, on a host

Telemetry ([TELEMETRY.md](TELEMETRY.md); the formats and the node's rules
are in [RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9) is checked
against Python LXMF without a board, in three layers.

**The formats** (`tests/native/run.sh`). `test_lxmf_lite.cpp` reads messages
that LXMF 1.3.1 packed (`lxmf_vectors.py make`): telemetry requests as
Sideband sends them, with a ticket, in the old form, among other commands
and fields, with an LXMF stamp; messages that are no request; and content
that is no message. For each message the bytes the id is made over must be
the bytes LXMF hashed. Every part of a message, and every message with one
byte changed eleven ways, has to be refused or read within its own bytes.
`test_metrics.cpp` packs telemetry into every size of buffer up to the
largest, and weighs twelve replies in a row with every value at its
largest, for five kinds of node: each must be one packet, with every value
of every reply, the LoRa settings when they are due, and no group of
counters left out of two replies in a row. The other way:

```
c++ -std=c++17 -o /tmp/test_metrics tests/native/test_metrics.cpp
/tmp/test_metrics --emit | python tests/native/lxmf_vectors.py check [--sideband <Sideband's sense.py>]
/tmp/test_metrics --table | python tests/native/metrics_table.py
```

The first has LXMF read a reply RGNode's code wrote: it validates the
signature over it, and finds the telemetry field and the name in the
announce. With `--sideband` Sideband's own code reads the telemetry too.
The second checks that the firmware, the collector and TELEMETRY.md hold
the same table of values.

**The node's code and the collector** (`tests/host_node/run_telemetry.sh`).
`host_node` is RGNode's transport with `TelemetryResponder.h` on top, as
the firmware has it, answering with made-up values. The collector is
`tools/rgnode_telemetry.py` on Python Reticulum and LXMF; the stranger is a
second one, which the node does not list. The server requires stamps.

```
phone --- host_node --- server --- collector, stranger
    LAN side       backbone

host_node B --- air --- host_node A --- server --- collector
          LAN side of both       backbone
```

```
pio run -e rgnode_heltec_v4        # once: fetches the libraries the host build uses
tests/host_node/run_telemetry.sh --python <python with rns 1.6.1 and lxmf 1.3.1>
```

It takes about fifteen minutes, most of them spent letting a path go stale.
The node under test answers a requester every 8 seconds
(`TELEMETRY_REPLY_INTERVAL_S`), not every 60, to keep it to that.

What should come out, and did on 2026-11-28 (rns 1.6.1, lxmf 1.3.1). The
checks of the way back (`way-back` and the like, here and in the runs
below) came in on 2026-12-17, when all the runs came out right again on
rns 1.6.2 and lxmf 1.3.2:

| Check | The node |
|---|---|
| answered | answers the collector's first request, once its announce, with its stamp, has reached the collector through the server |
| request-confirmed | acknowledges the request it answers, and the collector counts it as confirmed |
| values | sends the values it was given, and the collector gives them out under their Prometheus names |
| way-back | says how the reply went back: two hops, through the server, out on the backbone, by an announce under ten minutes old, with no answer unacknowledged and no route doubted |
| counts-its-replies | counts the replies it has sent |
| too-soon | does not answer a second request that comes at once |
| no-neighbours-when-off | does not answer a request for its radio neighbours, of which it keeps no table |
| after-the-interval | answers the next one after the interval, and has counted the one it did not answer |
| stranger | does not answer a collector it does not list |
| forged | neither answers nor acknowledges a request that names the listed collector and is signed by someone else |
| request-in-a-packet | acknowledges and answers a request sent in a packet by hand |
| sent-again | acknowledges that same request when it comes again, and does not answer it twice |
| older | neither acknowledges nor answers a request dated before the last one |
| only-the-listed | has sent as many replies as the collector got, and counted the rest |
| path-gone-stale, path-stale-again | still answers when its path to the collector is older than 72 seconds and the collector has announced nothing new, twice running |
| node-restarted | answers after a restart with its identity kept, having asked for the collector's key and path again |
| collector-restarted | answers the collector after the collector restarts with its identity kept |

and for node B, which has no backbone and is asked through node A, which
has: answered, values, way-back (four hops: the server, A and the air are
transport nodes; out on its LAN side, which stands for LoRa),
path-gone-stale, over-a-link (B is asked over a link that passes through A,
and answers on it), way-back-on-a-link (the reply on the link says only
its side), and neighbours-direct, neighbours-relayed and
neighbours-over-a-link (B keeps the tables of its radio neighbours,
RADIO_NEIGHBOURS.md, with a made-up signal for all it hears on its LAN
side: nobody directly; and through one relay, the air, node A, with that
signal and times between the table's start and now. The collector is not
there: its announce came only as the answer to B's path request). Node A lists nobody and has
telemetry off; its firewall lets the request through to B because B's
announce came from the LAN side, and the collector's announce through to B
because B asked for it.

The run "device" has a node beside a device whose shared Reticulum instance
serves a program, the collector, once with the device's transport on and
once off: device-transport-on and -off (the program asks the node and gets
an answer), program-is-direct (heard directly, on that device),
device-is-direct (the device's own announce, naming no device) and
nobody-relayed.

The two stale-path checks are there for `Transport::heard_from()`. With
that call taken out of the responder (tried once, 2026-11-28), they are the
two that do not come out right, and the other thirteen do: the node answers
until its path to the collector is 72 seconds old, and then has no path
until the collector announces again or the node restarts.

**Over a link** (the runs `links` and `links-off`;
[LXMF_LINKS.md](LXMF_LINKS.md)). A node with a backbone, as in the first
picture, and three collectors the node lists: one as above, one that never
announces and that the node so cannot find ("quiet"; the server's listener
is not in gateway mode here, or the server would answer the node's path
request for it), and one that sends with LXMF's own direct delivery. The
stranger is not listed. The node answers a link request every 2 seconds
after the first four (`LXMF_LINK_EVERY_S`), not every 60. `links-off` is
the node built with `-DLXMF_LINKS=0`, which takes no links, as firmware up
to 2.0.5.

```
tests/host_node/run_telemetry.sh --python <python> --only links,links-off
```

About three minutes. What should come out, and did on 2026-12-12 (rns
1.6.2, lxmf 1.3.2):

| Check | The node |
|---|---|
| answered | answers a first request in a packet |
| over-a-link | answers a request that comes over a link on that link, 0.3 s after the collector began setting the link up |
| link-values | sends the same values, and counts the reply |
| way-back-on-a-link | says only the side its link is on: no hops, next hop or age, as the reply takes no route |
| unheard-in-a-packet | neither acknowledges nor answers the quiet collector's request in a packet: it has no key to check it with |
| unheard-over-a-link | answers the same collector over a link, where the collector shows its key, though the earlier request is still waiting for it |
| finds-the-way | is asked by a collector left to choose (`auto`): in a packet first, unanswered; then over a link, answered; and over a link again |
| lxmf-direct | answers a message sent by LXMF's direct delivery, which shows who it is only after the node's acknowledgement, on the link |
| stranger-link | closes the link of a collector it does not list, and neither acknowledges nor answers its request |
| replayed-on-a-link | acknowledges a listed collector's recorded request that a stranger sends over a link of its own, and sends nothing back on that link |
| link-flood | asked for twelve links at once, has no more than three up, and leaves link requests unanswered |
| after-the-flood | answers the collector over a link afterwards, and has sent no reply to anybody else |

| Check | The node that takes no links |
|---|---|
| answered | answers a request in a packet |
| no-link | does not answer a link request: the collector's link does not come up |
| falls-back | is asked by a collector left to choose, which starts on a link: no link comes up, the same request goes in a packet and is answered, and the next goes in a packet |

**The way back, among Python transport nodes** (the run `moved`;
[RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9, "The way back"). The
node has LoRa only. `air.py` stands in for the radio channel: what one
station sends, every station in reach hears, and a station put out of reach
stays up and hears nothing, as a radio too far away. The three neighbours
and the three nodes behind them are Python transport nodes; the collector
is as above. The node announces every 30 seconds where a board does every
two hours, so that a run does not wait hours for requests to find the new
way in; the Python nodes are told to pass that on (`announce_rate_target`),
which by default they do once an hour.

```
                     near ------------------.
host_node --- air --- far --- far-uplink --- core --- collector
                     new --- new-uplink ----'
```

```
tests/host_node/run_telemetry.sh --python <python> --only moved
```

About five minutes. What should come out, and did on 2026-12-08 (rns 1.6.1,
lxmf 1.3.1):

| Check | The node |
|---|---|
| answered, answered-again, answer-acknowledged | in reach of the near neighbour only, is asked and answers through it |
| sees-acknowledgement | counts its answers as acknowledged: the proof Python LXMF sends for each is the one its receipt waits for |
| moved-first-answer | out of reach of the near neighbour and in reach of the far one, with the collector's next announce heard through the far one: answers by the far neighbour, the route of the newest announce, though the old route has fewer hops |
| moved-next-answer | answers the next request by the far neighbour |
| moved-without-asking | has no answer go unacknowledged, and asks nobody |
| far-answer-acknowledged | goes on answering that way |
| uplink-gone-first-answer-lost | the far neighbour's uplink is gone, which the neighbour does not know, and a new neighbour is in reach that holds the collector's announce, the one the node has heard: the answer goes to the far neighbour and is lost |
| uplink-gone-next-answer | at the next request asks its neighbours, takes the new neighbour's path response and answers through it within the ten seconds |
| uplink-gone-asked | asked once |
| new-answer-acknowledged | goes on answering that way |
| way-back | (checked at the first answer) says it went three hops, through the near neighbour |
| last-answered, way-back-after-doubt | answered once more, says it went four hops, through the new neighbour and its uplink |
| doubts-counted | counts the answer that was lost as unacknowledged, and the routes it dropped or doubted for it; the next hop is no longer the near neighbour's |

The same run with the node built from 2.0.3 (its tree, this `host_node.cpp`):
the answer after the move is lost, and so is the next one and every one
after it, while each request is acknowledged. That is what the board
described in §9 did. Built from 2.0.4, the first answer after the move
went by the old route, which has fewer hops, and was lost; the next went
by the route of the newest announce, without asking.

**A neighbour that is heard and does not hear** (`tests/host_node/run_one_way.sh`).
A node with LoRa only has two gateways in reach. The loud one is a hop
nearer to the collector: the node hears it, and it hears nobody. The good
one hears the node and is heard by it. Requests reach the node through the
good gateway, the only way its announces get out; where its answers go is
the node's choice. Four things are made for this run: one-way links on
the radio channel (`air.py`, command `deaf`), a second of airtime for every
frame on it (`--airtime`), a clock that can be moved on for the node, so
that a route's day passes in seconds (`clock_shift.c`, preloaded: the node
reads the time of day with `gettimeofday`), and a station that announces
destinations nobody asked about, as a channel in use is full of
(`chatter_agent.py`).

```
collector --- core ---------------- loud  ))) host_node
                  `--- uplink ----- good <--> host_node
```

```
tests/host_node/run_one_way.sh --python <python>
```

About twenty-five minutes. The first, second and fourth run are of the
node built whole from v2.0.2, the third of the node as it is now. What came
out on 2026-12-07 (rns 1.6.1, lxmf 1.3.1), 23 checks:

| Run | Check | The node |
|---|---|---|
| `announces` | answers-at-first | has heard no announce of the collector's, asks for the way back, takes the good gateway's answer and answers |
| | acknowledged-not-answered | after one announce of the collector's holds the loud gateway's route, a hop shorter: acknowledges each request and its answers arrive nowhere |
| | half-a-day-later | does the same 12 hours on |
| | announce-starts-the-day-again | and 25 hours after that announce, a second one having come 13 hours ago |
| | quiet-day-empty-channel | with no announce for 25 hours has no route, asks, and does not take the good gateway's answer: it is one of the last 16 announces the node took |
| | quiet-day-answers | after 20 announces of other stations takes that answer, and answers |
| | announce-undoes-it | at the collector's next announce is back where it was |
| `forgotten` | nobody-to-ask | with a good gateway that never heard the collector, and no route: acknowledges, asks, and gets no answer |
| | quiet-alone-no-use | a day later the same |
| | one-announce-not-yet | after one announce holds the loud gateway's route |
| | then-a-quiet-day | and a day after that announce asks, is answered by the good gateway, and answers |
| `heals` | heals-by-itself, asked-its-neighbours | as it is now: loses the first answer after an announce, asks its neighbours at the next request and answers through the good gateway |
| | heals-again | does so again after the collector's next announce, a quarter of an hour on: one answer lost for each announce |
| | not-within-ten-minutes | and after an announce a minute later does not: it asks its neighbours once in ten minutes, and until then its answers go by the loud gateway's route |
| `update` | no-answer-after-announce | built from v2.0.2, with an updater in the collector's place: gives no status after the updater's one announce |
| | restarts, updated, image-built | a day later is updated in one run of an updater that does not announce (`update`, `--announce once` at its start a day before) |

So for a node up to 2.0.3 behind such a neighbour, a requester that goes on
announcing keeps the way back shut, and one that is quiet for a day opens
it, provided a neighbour that hears the node still knows the requester, and
the node has taken 16 other announces since the requester's last. The node
as it is now loses one answer for each announce of the requester.

Without the airtime the runs came out differently from one time to the
next. The node is a transport node and passes on the announce it heard from
the loud gateway; the good gateway hears that copy, and at times it came
before the copy from the good gateway's own uplink. Reticulum takes the
first copy of an announce, whatever its hops. The good gateway's route to
the collector then led through the node, and it left the node's question
for the way back unanswered ("next hop is the requestor"): the node as it
is now did not find the way back either, and asks once in ten minutes. On
a radio channel the backbone's copy is the first by seconds; a good
gateway whose backbone is slow or down at that moment would do the same.

This is the node's code and nothing a board adds: no radio, no frames, no
NVS, no heap limits, no ESP32 doing signatures. Those are in "Open".

## What is not an RGNode fault

- **prnsd does not look for unknown paths in full mode.** A transport node
  forwards a request for a destination it does not know only when it arrived
  on a gateway-mode interface (RNS `DISCOVER_PATHS_FOR`; Prns
  `recursively_forwards_unknown_paths`). `tests/prnsd/config` sets `mode =
  gateway`; a prnsd started with it can run the path checks through Bluetooth
  (`--prnsd-gateway`). The prnsd on the bench on 2026-09-28 ran an older copy
  of the config, so those checks were skipped. Bluetooth path discovery
  itself was shown with Columba phones (b0c7a86).
- **RNS 1.5.2 holds repeat path requests for 45 s.** A transport node that
  has passed on a request for a destination batches further requests for it
  until an answer comes or `PATH_REQUEST_GATE_TIMEOUT` (45 s) passes. LAN
  path requests reach the stand-in too (LAN packets go everywhere) and the
  node answers only the LAN requester, so a WAN request for the same
  destination within 45 s — up to 50 s, as the gate entry goes at the next
  5-second table cull — never reaches the node. `wan-path-mentioned` waits
  55 s.
- **LoRa is half duplex.** A step that starts while the last one's frames
  (a link close, a late proof) are still on air collides with them. The
  harness leaves `--lora-settle` (5 s) of quiet after each LoRa step; a lost
  single frame still fails a check, as it would for an app.

## Found and fixed, 2026-09-28

All on `bench/instrumentation`, found by these suites:

1. **Link proofs sent back the way they came** (51b9262). A firewall-mode
   block sent every proof on a link to the link's outbound interface, in
   either direction, before link transport forwarded it properly. On LoRa a
   destination's delivery proof went back on air, colliding with its next
   frame; TCP → LoRa lost 2 of 3 echoes.
2. **Link requests forwarded twice** (21292d6). A firewall-mode block sent
   every LAN link request again, raw, and replaced the link entry forwarding
   had made. Over LoRa the copy went on air while the destination was
   sending its link proof: TCP → LoRa links failed outright.
3. **Split LoRa packets glued to other packets' bytes** (a6d2e37). A second
   half with no first half was taken as a first half, and `loop()` staged
   every received packet through the reassembly buffer. A 275-byte echo
   arrived with its first 21 bytes from the proof before it, typed as a
   proof. `[RES]` now counts discarded halves (`split_drop`).
4. **In-use addresses evicted from the whitelists** (7b682b2). The lists
   were culled oldest-added first at 200 and a hit never refreshed an entry:
   after 260 fresh LAN announces, WAN-to-LAN echoes on an open link went
   from 3/3 to 0/3. Hits now refresh an entry, and link ids in the link
   table count as known.
5. **Busy paths evicted from a 24-entry table** (9afcd4e). Eviction went by
   bitrate over hops, so LoRa destinations went first and multi-hop WAN ones
   next; the churn evicted the path to a WAN endpoint in use and the next
   link to it failed. Eviction now goes by last use, and with Reticulum's
   heap in PSRAM (V4) the table holds 256.

6. **Backbone proofs skipped the whitelist** (5eb13db). WAN proofs
   were exempt, so an unrelated one reached transport processing and the
   packet hashlist, and its destination was added to WL#2 — a WAN peer could
   churn the whitelist with junk proofs. A WAN proof now passes only when it
   answers this node's traffic (a link in the link table, a packet in the
   reverse table, one of its own receipts) and seeds nothing.
   `lan-packet-wan` covers the reverse-table case.

7. **Traffic between direct LoRa neighbours repeated** (62747ca). Reticulum
   names the next hop in every packet but the last; on the last hop the
   destination is in range and nobody should relay. FWD-CHECK (v1.0.41)
   relayed such packets whenever the node had a path — back out of the
   interface they came in on. Two LoRa devices talking directly had every
   packet and link request sent again, and every packet of their link.
   `bench_lora_neighbour.py` showed all three on air, and passes now.

## Found and fixed, 2026-10-24

**The temperature read hung the radio** (`init_pmu()` in `Power.h`). Every
ESP32-S3 build read the chip's temperature sensor once a second
(`update_pmu()` → Arduino's `temperatureRead()`), although firewall mode
sends no KISS frames and so never reports it. The radio code (the PHY) reads
the same sensor on core 0, about 1.5 times a second on the bench, for WiFi's
TX power control and Bluetooth's clock tracking; it holds `rtc_spinlock`
with interrupts off while it waits for the conversion. `temperatureRead()`
configures and restarts the sensor on every call, and `temp_sensor_set_config()`
and `temp_sensor_start()` rewrite the sensor's control register without that
lock. One landing inside the PHY's wait clears the conversion bit; the
conversion never finishes and the interrupt watchdog reboots the node. The
V4.2 bench build rebooted this way once in about 50 minutes with WiFi on.
Firewall builds no longer start the sensor; RNode builds are unchanged.

The panic shows it: core 0 in `temperature_sensor_get_raw_value()` polling
the ready bit, with `SENS_SAR_TCTRL` = `0x00c19083` (sensor powered, ready
clear, conversion bit cleared), and core 1 in `temperatureRead()` waiting
for the lock. A test build reproduced it (local branch `scratch/temp-read-hammer`, not pushed). It
counts raw reads per core (`-Wl,--wrap=temp_sensor_get_raw_value`) and runs
`temperatureRead()`'s unlocked calls back to back on core 1, about 30,000 a
second. It hung four times in 11 minutes of running (5 to 526 s after each
boot's start) with the same register value, two through WiFi and two
through the Bluetooth controller, so either radio alone can hit it. Reading
the temperature on every loop pass (~1,270 a second) did not reproduce it in
53 minutes: the window is a few instructions wide.

## Open

- **Network stamps have not run on a board.** The host run above covers
  what the node says and accepts. On a V4 it remains to see: how long a
  path request stamp takes (the node logs `PATH-REQ-STAMP - … stamped after
  N tries, M ms`; expected about a second) and an announce stamp
  (`ANNOUNCE-STAMP - … stamped after N tries, S s`; expected some ten
  minutes, once per destination); that the loop and the heap stay within
  PERFORMANCE_STRATEGY.md's budgets while an announce stamp is made; and
  that a restart finds the stamp in NVS (`ANNOUNCE-STAMP - … has its stamp
  from an earlier run`).
- **Telemetry on a board: the first run only.** Two V4.2 answered every
  request on 2026-11-28 (Results log), watched from the collector's side
  for half an hour, without a serial log. On a V4 it remains to see: what
  a reply costs the loop (the node logs `[Telemetry] Reply to …: N values (G),
  B bytes, T ms after the request (check V, proof P, sign S, send E ms)`, the
  four times being a signature check, two signatures and a key agreement,
  each in its own pass; `[STALL]` must stay quiet); that a request is one
  LoRa frame and a reply two; the share of requests answered over a day at
  one request every half hour, on a node with a backbone and on one with
  LoRa only; that the values agree with the display; and heap and loop
  timing against PERFORMANCE_STRATEGY.md's budgets with telemetry on.
  Seen in that first run and not explained: the node with WiFi reported
  the last LoRa packet from its neighbour, a metre or so away, at 0 dBm
  (and a weak packet at −88 dBm, the neighbour itself reading −16 dBm the
  other way), with a noise floor of −88 dBm against the neighbour's −103.
  The value is the firmware's own `last_rssi`; whether it is the receiver
  at the top of its scale or a reading fault was not looked into.
- **Loop time.** `[STALL]` and `[RES]` now attribute time to `rx` (Reticulum
  processing a received packet), `jobs` (`reticulum.loop()`: Transport jobs,
  every interface's `loop()`, the filesystem), `ble` and `display` (measured
  2026-09-28 on the V4.2 bench build):
  - the display costs 31 ms per push, about 6 pushes a second: ~11 s of
    every minute on the loop core, and any packet can wait up to 31 ms
    behind it;
  - `reticulum.loop()` takes ~25 s of every minute even idle — ~0.24 ms on
    each of ~1,800 passes a second, with Transport's periodic jobs on top
    (100–470 ms per run under churn, most of the once-a-minute stall
    alongside ~0.5 s of path-persistence flash writes);
  - under a 20/s WAN announce flood, receive processing is ~3 ms per packet
    and the loop's p50 LAN → WAN echo RTT rises from ~200 ms to ~750 ms.
  Nothing is lost and the soak passes, but the loop is far over its 50 ms
  budget. Slow passes now say where they went — `[RLOOP]` (a
  `reticulum.loop()` pass of 100 ms or more: housekeeping, interface loops,
  filesystem, Transport), `[JOBS]` (a Transport jobs run of 100 ms or more,
  by section) and `[RJOBS]` (cache clean or persist of 50 ms or more) — and
  under the WAN suite they show three things:
  - the TCP interfaces processed a whole burst of received packets in one
    pass (up to 360 ms under the flood) while the other radios waited; a
    budget of four frames per client per pass (f666ba6) brought the worst
    pass to ~210 ms — what is left is single packets that are expensive on
    their own;
  - releasing one held announce costs ~100 ms (verification and path work),
    every 5 s during a burst;
  - the once-a-minute stall was `persist_data()` (0.3–1.2 s) plus cache
    clean (up to 0.2 s) plus the table cull (0.1–0.17 s). Paths are now
    saved an hour after start and then daily, the clock offset hourly
    (ba3219e): no flash at all after the startup minute, and the idle loop
    maximum is ~150 ms — the table cull — instead of 1–2.6 s.
  The display question stands too: does it need 6 pushes a second?
- **A quiet backbone is re-dialled every 2 minutes.** The backbone
  connection drops itself after 120 s without receiving anything
  (`TCP_IF_READ_TIMEOUT`) and reconnects. Busy public backbones never go
  quiet that long, but the bench stand-in does, and so could a small
  community one; anything crossing at that moment is lost. Dead peers are
  already caught by TCP keepalive on that socket (10 s idle, 3 probes 5 s
  apart; lwIP has `LWIP_TCP_KEEPALIVE`), which is all Python RNS uses. A
  different value would break DESIGN_PRINCIPLES.md §4; the choice is whether
  to rely on keepalive alone — for James, as this area has had half-open
  regressions before.
- **The Prns peer dropped and did not come back** (2026-09-28 17:55):
  `left (reason 0x208)` — an HCI connection timeout, the radio link to the
  Mac silent — after 571 s, and prnsd had not reconnected minutes later
  while the node advertised a free slot. The earlier prnsd stayed connected
  for hours of tests. Not yet known whether the Mac, prnsd or the node.
- **Whitelists are 200 entries with a linear search.** In use they no longer
  evict, but a LAN with more than 200 addresses active at once would push
  idle ones out, and the search cost grows with the cap. A set would allow a
  larger cap on PSRAM boards.
- **README's interface modes are stale**: it says LoRa is `MODE_GATEWAY`
  and the backbone `MODE_BACKBONE`; the firmware sets every interface to
  `MODE_FULL`.
- **A flood fills LoRa's announce queue.** The queue keeps the newest
  announce per destination, 64 destinations at most, sent fewest hops then
  oldest first, one per cap window (90 s at SF10). After a LAN flood (the wan
  suite's 260-announce churn) a real LAN device's announce can wait for LoRa
  behind up to ~96 minutes of stale ones, or miss LoRa while the queue is
  full; other interfaces still get it at once. The
  reference does the same with a larger queue; nothing seen in use needs
  more.

## Results log

| Date | Firmware | Suite | Result | Notes |
|---|---|---|---|---|
| 2026-09-28 | cc6371e | lan tcp,prnsd | 4/6 | paths through prnsd unanswered: prnsd in full mode (above) |
| 2026-09-28 | cc6371e | lan tcp,prnsd,lora | 12/14 | TCP → LoRa echoes 1/3, LoRa → prnsd 0/3: fixes 1 and 3 |
| 2026-09-28 | + 51b9262, a6d2e37 | lan tcp,prnsd,lora | 11/14 | TCP → LoRa and LoRa → TCP links failed: fix 2, and the harness's own collision after a link close (settle time) |
| 2026-09-28 | + 21292d6 | lan tcp,prnsd,lora | **14/14** | LoRa echo RTT p50 8.1–8.8 s (SF10), 1.5 kB resources in 21–23 s |
| 2026-09-28 | 21292d6 + stand-in backbone | wan tcp,tcp2 | 14/15 | wan-path-mentioned: the RNS path gate (above); flood PASS, 1201 announces, none leaked |
| 2026-09-28 | same | wan tcp,tcp2 | 14/16 | wan-link-survives-churn (WAN first) 0/3: fix 4; flood phase's LAN–WAN link failed to open: fix 5 |
| 2026-09-28 | + 7b682b2, 9afcd4e | wan tcp,tcp2 | **16/16** | flood: 1201 announces, 0 leaked; echoes LAN–LAN 41/41 (p50 310 ms), LAN–WAN 33/33 (p50 753 ms); heap min 118 KB; stall max 2.0 s |
| 2026-09-28 | same | soak tcp,prnsd,lora + wan, 30 min | **5/5** | WiFi↔BT 1643/1643 echoes (p50 380, p95 614 ms), 29/29 resources; WAN↔WiFi 891/891 (p50 236, p95 602 ms), 14/14 resources; WiFi↔LoRa 59/60 and BT↔LoRa 29/30 (p50 5.4 s); no reboot or panic, heap min 118 KB, stall max 992 ms, no Bluetooth disconnect, no LoRa queue or split drops |
| 2026-09-28 | + backbone proof filter (5eb13db), loop-time causes | wan tcp,tcp2 | **18/18** | with lan-packet-wan and wan-packet-lan (3/3 arrived, 3/3 proved each way); flood: 1201 announces, 0 leaked, LAN–WAN echo p50 752 ms |
| 2026-09-28 | same | lan tcp,prnsd,lora | **20/20** | with single packets on every pair (3/3 arrived, 3/3 proved, LoRa included); LoRa echo RTT p50 7.8–9.8 s |
| 2026-09-28 | + slow-pass lines (202ea41), TCP frame budget (f666ba6) | wan tcp,tcp2 | **18/18** | flood: LAN–LAN echo p50 262 ms (was ~300); LAN–WAN p50 ~860 ms, dominated by the WAN test agent processing the whole flood itself |
| 2026-09-28 | f666ba6 | lan tcp,prnsd,lora | **20/20** | final regression |
| 2026-09-28 | 935b9e6 | lora neighbour | FAIL | RTNode sent again a data packet, a link request and a link packet between direct neighbours |
| 2026-09-28 | + 62747ca, ba3219e | lora neighbour | **PASS** | none repeated; no link entry made |
| 2026-09-28 | same | lan tcp,prnsd,lora `--prnsd-gateway` | 22/24 | Bluetooth paths through prnsd pass (tcp→prnsd 0.45 s, prnsd→tcp 0.29 s, lora→prnsd 4.4 s); prnsd→lora held by prnsd's path gate after another agent's request (checks now use a fresh destination); lora→prnsd packets lost with the Prns peer, which dropped (0x208) |
| 2026-09-28 | same | wan tcp,tcp2 | **18/18** | flood LAN–LAN echo p50 199 ms |
| 2026-10-19 | 8b29734, R8 bench build (`rtnode_heltec_v4_r8` + RTNODE_BENCH flags) on a V4 R8 (ESP32-S3R8, 8 MB octal PSRAM) | wan tcp,tcp2 | **18/18** | first run on an R8; flood: 1201 announces, 0 leaked, LAN–LAN echo p50 186 ms, LAN–WAN p50 495 ms; no reboot or panic, heap min 157 KB, stall max 255 ms. Before 8b29734 the R8 was detected as a GC1109 (its CSD reads LOW) |
| 2026-10-19 | same | lan tcp,tcp2,tcp3 | **24/24** | no LoRa radio or prnsd on the bench this time; stalls up to 3.0 s in TCP writes during the 20 kB resources (as on the V4.2) |
| 2026-10-19 | 8b29734 release R8 build, saved settings 921.125 MHz SF9 CR 4/7 10 dBm | LoRa probe to a second RTNode (rnstransport.probe, through the R8's TCP server) | **20/20** | proofs back over LoRa, RTT p50 2.1 s, max 4.2 s (first, just after the far node restarted); neighbour heard at −61 dBm (nodes close together, so range is not measured); CSMA held one send while the channel was busy; loop max 143 ms, no queue drops |
| 2026-10-19 | v1.0.52 release image (`Release/v1.0.52/rtnode_heltec_v4_r8.bin`, app-only update) on the R8 | LoRa probe to the second RTNode | **10/10** | RTT p50 2.1 s, max 2.3 s; KCT8103L selected, Bluetooth up, local TCP server on 4242, port 7633 closed |
| 2026-10-24 | ce1232a (LoRa bitrate + 2 % announce cap) alone, on main 7ceb826; bench build on the V4.2, saved LoRa 914.875 MHz SF10 125 kHz CR 4/6 (814 bps) | announce cap (scratch version of the script) | LAN held back | relayed announces 90 s apart, but both LAN path requests made while announces were queued never reached LoRa (the one before the flood did) |
| 2026-10-24 | + 4cfa5d4 (LAN-side path requests skip the cap; 3 h queue life) | announce cap | 4/5 | the node panicked 244 s in (the temperature read, see Found and fixed, 2026-10-24), so the spacing check saw its boot announce; the path request checks passed before it |
| 2026-10-24 | same | announce cap | **5/5** | announces left LoRa 90.3, 90.3, 89.3 s apart; LAN path requests out on LoRa in 0.4–0.5 s while announces were queued; the backbone's request for a whitelisted destination was searched for and kept off LoRa; the backbone heard 5/5 flooded announces (spread over 30 s by ingress control) |
| 2026-10-24 | same | wan tcp,tcp2 | **18/18** | flood: 1201 announces, 0 leaked, LAN–LAN echo p50 223 ms, LAN–WAN p50 493 ms; no reboot or panic, heap min 126 KB, stall max 292 ms; during the 260-announce churn LoRa sent three relayed announces 90 s apart and dropped nothing |
| 2026-10-24 | same | lan tcp,tcp2,tcp3 | **24/24** | no LoRa agent or prnsd on the bench |
| 2026-10-24 | same, R8 bench build (`rtnode_heltec_v4_r8` + RTNODE_BENCH flags) on the staging V4 R8 (ESP32-S3R8, MAC 14:c1:9f:ce:1b:e8) on the M5, saved LoRa 914.875 MHz SF10 125 kHz CR 4/6 | announce cap | **5/5** | KCT8103L detected, 8184 KB PSRAM, Bluetooth up; announces left LoRa 90.5, 90.5, 89.6 s apart; LAN path requests out on LoRa in 0.9–1.1 s; the backbone's request held and searched for; backbone heard 5/5; serial log streamed over ssh from the M5 |
| 2026-10-24 | same | wan tcp,tcp2 | **18/18** | flood: 1201 announces, 0 leaked, LAN–LAN echo p50 181 ms, LAN–WAN p50 423 ms; no reboot or panic, heap min 151 KB, stall max 340 ms |
| 2026-10-24 | same | lan tcp,tcp2,tcp3 | **24/24** | |
| 2026-10-24 | same | announce cap, again | 4/5, not a cap fault | the M5 lost its USB link to the R8 151 s in (the M5 on battery at 7 %); up to then announces 89.6 s apart, LAN path requests out in 0.5 s, the backbone's held; cap-spacing saw only the logged part |
| 2026-10-24 | same, after the M5 was back on power | announce cap, again | **5/5** | announces 90.6, 89.5, 90.5 s apart; LAN path requests out in 0.1 s; the backbone's held and searched for; backbone heard 5/5. The R8 was then put back on this branch's plain `rtnode_heltec_v4_r8` build (saved settings, backbone to the staging Pi) |
| 2026-10-24 | 7ceb826 + temperature read on every loop pass (`scratch/temp-read-hammer` 1731158), V4.2 bench build, WiFi on | lan tcp,tcp2 back to back for 20 min, then 20 min idle | 48/48 runs 8/8, **no panic** in 53 min | the race's window is a few instructions wide; not reproduced this way |
| 2026-10-24 | + 21ce5ea: `temperatureRead()`'s unlocked calls back to back on core 1, raw reads counted per core | idle on WiFi, 13 min | **4 panics** (5–526 s after each start) | the stock build's signature: core 0 in the PHY's sensor read, `SENS_SAR_TCTRL` 0x00c1908x; two through WiFi TX power control, two through Bluetooth's clock tracking; the PHY read ~1.5/s |
| 2026-10-24 | the fix (ab3d2cc; 9a077fd before its merge), V4.2 bench build, WiFi on | lan tcp,tcp2 back to back for 20 min, then 20 min idle | 47/47 runs 8/8, **no panic** | |
| 2026-10-24 | same | wan tcp,tcp2 | **18/18** | flood: 1201 announces, 0 leaked, LAN–LAN echo p50 190 ms, stall max 270 ms, heap min 105 KB |
| 2026-10-24 | same | lan tcp,tcp2,tcp3 | **24/24** | 47 min up, no restart |
| 2026-10-24 | bb4794b (main with the announce cap rework and the temperature fix), V4.2 bench build | announce cap | **5/5** | announces 90.4, 89.4, 90.4 s apart; LAN path requests out in ~1 s; the backbone's held and searched for; backbone heard 5/5 |
| 2026-10-24 | same | wan tcp,tcp2 | **18/18** | flood: 1201 announces, 0 leaked, LAN–LAN echo p50 201 ms, LAN–WAN p50 414 ms; no reboot or panic, heap min 124 KB |
| 2026-10-24 | same | lan tcp,tcp2,tcp3 | **24/24** | |
| 2026-10-25 | cc79780 (branch `behaviour-rewrite`: Reticulum behaviour rewritten from RETICULUM_BEHAVIOUR.md), V4.2 bench build, WiFi on | announce cap | **5/5** | announces 89.3, 90.3, 90.4 s apart; LAN path requests out in 0.1–0.2 s; the backbone's held and searched for; backbone heard 5/5 |
| 2026-10-25 | same | wan tcp,tcp2 | **18/18** | flood: 1201 announces, 0 leaked, LAN–LAN echo p50 200 ms, LAN–WAN p50 507 ms; no reboot or panic, heap min 125 KB, stall max 289 ms; ingress control held per client slot, stopped at 256 and logged its drops |
| 2026-10-25 | same | lan tcp,tcp2,tcp3 | **24/24** | |
| 2026-10-25 | same | path response (`bench_path_response.py`) | **PASS** | answered from the cache in 1.19 s |
| 2026-10-25 | same | ingress release (`bench_ingress_release.py`) | **PASS** | burst logged 0.6 s in, over 21.5 s after the flood stopped, 256 held; nothing leaked; releases 0.8, 5.2, 5.2 s apart, oldest first |
| 2026-11-28 | 68e3e5d (branch `telemetry`), release V4 build, flashed over the running settings of two V4.2: A with WiFi and one backbone (an rsReticulum 1.5.1 transport node on the LAN), B with LoRa and Bluetooth only; 869.525 MHz SF8 250 kHz CR 4/5 | telemetry over LXMF: `tools/rtnode_telemetry.py` on rns 1.6.0 and lxmf 1.3.0, attached to that transport node, asking A (1 hop) and B (2 hops, through A and LoRa) | **A 15/15, B 7/7** | first run on boards, half an hour, no serial log. A answered 40 s after its restart (its announce goes out at 30 s), then in 0.4–0.6 s; B in 1.4–1.5 s, 4.0 s the first time. Ten rounds 100 s apart with the collector announcing once: answered throughout, so also on a path older than 72 s (`heard_from()`). A request 33 s after a reply was answered when LXMF sent it again after the minute. Internal heap min 182 KB (A), 186 KB (B); A's firewall had dropped 1,757 backbone packets in its first 5 minutes |
| 2026-11-28 | same build, same two boards | the collector as a service, one request to each every 30 minutes, first four and a half hours | A 8/10, B 10/10 | A's two misses were the request sent right after the transport node behind the collector had restarted (once a redeploy, once the host rebooting), before A had dialled it again; the collector does not ask again before the next round. B, asked half a minute later through A, answered both times. No restart of either board; A's battery 3.69 V to 3.47 V, B's on charge to 4.09 V |
