# Telemetry over LXMF

An RGNode on a roof can be checked from afar with `rnprobe`: it is there, and
this is the round trip. How its battery is doing, how much airtime it has
used, how long it has been up and what it carries are on its display and
its serial log, and nowhere else.

With telemetry turned on, a node answers a request for those values. The
request and the answer are LXMF messages, so they travel as everything else
does on a Reticulum network, and a node with LoRa and nothing else is asked
the same way as one on WiFi:

```
collector ── LXMF: "send me your telemetry" ──> node        one LoRa frame
collector <── LXMF: the telemetry ────────────── node        two LoRa frames
```

The node only answers. It sends no telemetry it was not asked for, and it is
asked by the addresses its operator listed and by nobody else. How often is
the collector's business, set in one place, not on a roof.

The request is Sideband's telemetry request and the answer is Sideband's
telemetry format, so nothing here is a protocol of RGNode's own
([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9 has the formats). The
one exception is separate and off by default: the tables of the nodes heard
by radio ([RADIO_NEIGHBOURS.md](RADIO_NEIGHBOURS.md)). The
values themselves are named and typed for Prometheus, and
`tools/rgnode_telemetry.py` is a collector that asks a list of nodes and
serves what they say at `/metrics`.

**Run on two boards so far** (2026-11-28, Heltec V4.2): one with WiFi and
a backbone, asked over that backbone, and one with LoRa only, asked through
the first. Both answered every request, in about half a second over the
backbone and a second and a half over LoRa at SF8 and 250 kHz
([CONTRACT_TESTS.md](CONTRACT_TESTS.md), "Results log"). What has not been
measured on a board is in "Open" there: what each signature costs the main
loop, and how many requests are answered over days. The message formats,
the node's code and the collector are also tested on a host against LXMF
1.3.1 on Reticulum 1.6.1 ("Telemetry over LXMF, on a host").

## Setting it up

1. **The collector's address.** On the machine that will ask (it needs
   Python with `rns` and `lxmf`, and a Reticulum that reaches the nodes; a
   running `rnsd` is used if there is one):

   ```
   tools/rgnode_telemetry.py address
   ```

   prints an LXMF address. The collector keeps the identity behind it in
   `~/.rgnode-telemetry` (`--storage`). Keep that directory: without it the
   collector has a new address, to be entered on every node again.

2. **Each node.** In the configuration portal, under "Telemetry (LXMF)":
   set Telemetry to Enabled and put the collector's address in Requester 1.
   The same page shows the node's own Telemetry Address once the node has
   started normally at least once. Save.

3. **Ask.**

   ```
   tools/rgnode_telemetry.py pull roof=<the node's telemetry address>
   ```

   prints the node's values in the Prometheus text format, or nothing for a
   node that did not answer in two minutes (`--timeout`). The first answer
   from a node can take a while: the node announces its address half a
   minute after it starts, and where the network requires stamps
   (Reticulum 1.6.2) the announce counts only once the node has made the
   stamp for the new address, some ten minutes the first time.

4. **Keep asking.**

   ```
   tools/rgnode_telemetry.py serve roof=<address> shed=<address> --interval 1800
   ```

   asks every node every half hour and serves the latest answers at
   `http://127.0.0.1:9469/metrics` (`--listen`). A Prometheus job for it:

   ```yaml
   scrape_configs:
     - job_name: rgnode
       scrape_interval: 2m
       static_configs:
         - targets: ["127.0.0.1:9469"]
   ```

   Every series carries the label `node`, the name given on the command
   line. What a node reported comes with the time its answer arrived, so
   Prometheus stores a reading once, at that time, and never takes an old
   reading for a new one. A node that leaves a request unanswered has
   `rgnode_up` at 0 and its values left out until it answers again. It is
   asked again in the same round, 2, 5 and 10 minutes after each request it
   left unanswered (`--retry-after`), as long as that fits before the next
   round: a request lost to a path that was not there yet, or to a node
   that had just started, costs minutes and not the interval. A reply
   that comes after its request was given up (the collector waits
   `--timeout` seconds, 120 unless told otherwise, and a reply over a slow
   way can take minutes) is a reading all the same: the log says
   `answered late`, and its answer time is the time since the node's last
   request. When each
   node last answered is kept in `--storage` (`last_answers.json`), so a
   restarted collector still gives it out.

   The collector announces its address when it starts and every two hours.
   The nodes learn the way back to it from that. When a node that had been
   answering leaves every request of a round unanswered, the next announce
   comes sooner, once, and no sooner than an hour after the last one, which
   is how often transport nodes pass a destination's announces on: a node
   that was moved, or whose neighbour is gone, may still get the requests
   and answer along a route that no longer works. It then asks its
   neighbours for the way back, and where none of them has one, only an
   announce it has not heard before brings it a new route
   ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9, "The way back").

   **Packet or link** (`--delivery`). A request goes in a packet of its
   own, and so does the reply, which needs every node on the way back to
   hold a route to the collector. Or the collector sets up a Reticulum link
   to the node, as LXMF's direct delivery does, and request and reply both
   go over it: the reply then follows the trail the link's request left,
   and needs no route. A link costs five frames more a request
   ([LXMF_LINKS.md](LXMF_LINKS.md)), and firmware up to 2.0.5 takes none.
   Left to choose (`auto`, the default), the collector asks a node the way
   the node last answered, in a packet to begin with, and over a link
   after a request in a packet the node left unanswered. After one over a
   link left unanswered it goes back to a packet only for a node that has
   answered a packet since the collector started. When a link does not
   come up, the request goes in a packet after all. `packet` and `link`
   keep it to the one. The log says which way each request went.

   Before a request the collector makes sure it has a path to the node, and
   asks for one if not. LXMF would send its first copy without a path, look
   for one only afterwards and give up after a few copies; on a network
   whose transport node forgets unused paths within minutes that lost
   requests to nodes that were there.

## In Prometheus and Grafana

- **A scrape reaches no node.** It reads what the collector last heard. How
  often the nodes are asked is `--interval`, whatever the scrape interval.
- **A reading is one sample, at the time the node answered.** The collector
  gives each of a node's values that time, so scraping more often adds
  nothing to them: with nodes asked every half hour, a series has a sample
  every half hour. For a plain `rgnode_battery_volts` Prometheus looks back
  5 minutes only, so ask for the last reading within a little more than an
  interval:

  ```
  last_over_time(rgnode_battery_volts[40m])                        # the current reading, with nodes asked every half hour
  ```

  A node that missed a request then shows as a gap, not as a flat line.
  Prometheus refuses samples about an hour old, with a warning in its log at
  every scrape, so a reading is given out for 50 minutes at most
  (`--stale-after`).
- **Scrape every two minutes or so.** `rgnode_up`, the time of the last
  answer and the request counters are the collector's own and carry no
  time. Prometheus takes a series it has not seen for five minutes to be
  gone, and two minutes is the slowest that gets through one failed scrape.
  It is also how soon a new reading is in Prometheus.
- **Take rates between two readings.** A counter has one sample an interval,
  so take the rate between the last two, in a window a little longer than
  two intervals. With nodes asked every half hour:

  ```
  irate(rgnode_interface_rx_packets_total{side="lora"}[70m]) * 3600   # LoRa packets an hour, between the last two answers
  irate(rgnode_interface_tx_bytes_total{side="wan"}[70m])             # bytes a second to the backbone
  last_over_time(rgnode_lora_airtime_ratio[40m])                      # the node's own figure for the last hour
  ```

  With two or three samples in the window, `rate()` and `increase()` guess
  at what happened before the first and after the last, and the result
  moves with where the samples fall.

- **Is a node there, and is its path good?**

  ```
  rgnode_up == 0                                                   # did not answer the last request
  time() - rgnode_telemetry_last_reply_timestamp_seconds           # seconds since it last answered
  sum by (node) (increase(rgnode_telemetry_answers_total[6h]))
    / sum by (node) (increase(rgnode_telemetry_requests_total[6h])) # share of requests answered
  sum by (node) (increase(rgnode_telemetry_confirmed_total[6h]))
    / sum by (node) (increase(rgnode_telemetry_requests_total[6h])) # share of requests the node confirmed receiving
  ```

  A retry is a request too, so a node that is silent for a round counts
  four unanswered ones, not one.

- **A fall of `rgnode_uptime_seconds`**, or a step in `rgnode_boots_total`,
  is a restart; `rgnode_reset_reason` then says what kind.
- **Counters start again** when a node restarts (and the collector's two when
  the collector does). `rate()` and `increase()` allow for that.

### From RTNode's names

Before 2.0.0 the metrics were `rtnode_*`, the collector
`tools/rtnode_telemetry.py`, its default storage `~/.rtnode-telemetry`, and a
reply's custom label `rtnode`. Nothing else changed: the numbers, units and
labels are the same.

- The collector reads replies with either label, so nodes still on RTNode's
  firmware are collected as before, under the new names.
- Started without `--storage`, it moves `~/.rtnode-telemetry` to
  `~/.rgnode-telemetry`. Its identity, and with it the address the nodes list,
  stays the same.
- History stays under the old names. A query reads both, the new where there
  is one, with `or`; the series match, since only their names differ:

  ```promql
  last_over_time(rgnode_battery_volts[40m]) or last_over_time(rtnode_battery_volts[40m])
  ```

## The values

The firmware names every value once, in `Metrics.h`: its number in a reply,
its Prometheus name, its type, and what the number sent is in. The table
below is the same one (`tools/rgnode_telemetry.py table --markdown` prints
it, and `tests/native/metrics_table.py` checks that the firmware, the
collector and this page agree). A value keeps its number for good, so a
collector can be newer or older than a node.

A node sends a value only when it has one: no battery values on a board
that does not read its battery, no WiFi signal without WiFi, no noise floor
before the radio has measured it. Not every value goes in every reply
either; the column "Sent in" says which do ("Not in every reply", below).

<!-- table: tools/rgnode_telemetry.py table --markdown -->
| No. | Prometheus metric | Type | The number sent | Sent in | What it is |
|---|---|---|---|---|---|
| 1 | `rgnode_boots_total` | counter | as it is | every reply | Times the node has started. |
| 2 | `rgnode_uptime_seconds` | gauge | as it is | every reply | Time since the node started. |
| 3 | `rgnode_battery_volts` | gauge | thousandths | every reply | Battery voltage. |
| 5 | `rgnode_bluetooth_peers` | gauge | as it is | every reply | Bluetooth peers connected. |
| 6 | `rgnode_lora_airtime_seconds_total` | counter | thousandths | radio counters | Time the node has spent transmitting on LoRa. |
| 7 | `rgnode_lora_channel_utilization_ratio` | gauge | ten-thousandths | every reply | Share of the last hour the LoRa channel was in use, by anyone. |
| 8 | `rgnode_lora_airtime_ratio` | gauge | ten-thousandths | every reply | Share of the last hour the node was transmitting on LoRa. |
| 9 | `rgnode_lora_noise_floor_dbm` | gauge | as it is | every reply | LoRa noise floor. |
| 10 | `rgnode_lora_last_rssi_dbm` | gauge | as it is | every reply | Signal strength of the last LoRa packet received. |
| 11 | `rgnode_lora_last_snr_db` | gauge | quarters | every reply | Signal to noise ratio of the last LoRa packet received. |
| 12 | `rgnode_lora_tx_dropped_packets_total` | counter | as it is | radio counters | Packets not sent on LoRa because its queue was full. |
| 49 | `rgnode_lora_transit_held_total` | counter | as it is | radio counters | Frames passing through between far ends not sent on LoRa: the last hour's airtime was at the transit limit. |
| 13 | `rgnode_interface_rx_packets_total{side="lora"}` | counter | as it is | radio counters | Reticulum packets received. |
| 14 | `rgnode_interface_tx_packets_total{side="lora"}` | counter | as it is | radio counters | Reticulum packets sent. |
| 15 | `rgnode_interface_rx_bytes_total{side="lora"}` | counter | as it is | radio counters | Bytes of Reticulum packets received. |
| 16 | `rgnode_interface_tx_bytes_total{side="lora"}` | counter | as it is | radio counters | Bytes of Reticulum packets sent. |
| 17 | `rgnode_interface_rx_packets_total{side="wan"}` | counter | as it is | radio counters | Reticulum packets received. |
| 18 | `rgnode_interface_tx_packets_total{side="wan"}` | counter | as it is | radio counters | Reticulum packets sent. |
| 19 | `rgnode_interface_rx_bytes_total{side="wan"}` | counter | as it is | radio counters | Bytes of Reticulum packets received. |
| 20 | `rgnode_interface_tx_bytes_total{side="wan"}` | counter | as it is | radio counters | Bytes of Reticulum packets sent. |
| 21 | `rgnode_interface_rx_packets_total{side="lan"}` | counter | as it is | radio counters | Reticulum packets received. |
| 22 | `rgnode_interface_tx_packets_total{side="lan"}` | counter | as it is | radio counters | Reticulum packets sent. |
| 23 | `rgnode_interface_rx_bytes_total{side="lan"}` | counter | as it is | radio counters | Bytes of Reticulum packets received. |
| 24 | `rgnode_interface_tx_bytes_total{side="lan"}` | counter | as it is | radio counters | Bytes of Reticulum packets sent. |
| 25 | `rgnode_firewall_blocked_packets_total` | counter | as it is | network counters | Backbone packets the firewall dropped. |
| 26 | `rgnode_announces_dropped_total` | counter | as it is | network counters | Announces dropped with the held announces full. |
| 27 | `rgnode_paths` | gauge | as it is | every reply | Destinations in the path table. |
| 28 | `rgnode_links` | gauge | as it is | every reply | Links the node is carrying. |
| 29 | `rgnode_heap_free_bytes` | gauge | units of 1024 | every reply | Free internal heap. |
| 30 | `rgnode_heap_min_free_bytes` | gauge | units of 1024 | every reply | Least free internal heap since the node started. |
| 31 | `rgnode_backbone_connects_total` | counter | as it is | network counters | Times a backbone connection came up. |
| 32 | `rgnode_wifi_disconnects_total` | counter | as it is | network counters | Times WiFi was lost. |
| 33 | `rgnode_reset_reason` | gauge | as it is | every reply | Why the node last started: the ESP32's reset reason code. |
| 34 | `rgnode_wifi_rssi_dbm` | gauge | as it is | every reply | WiFi signal strength. |
| 35 | `rgnode_telemetry_replies_total` | counter | as it is | network counters | Telemetry replies sent. |
| 36 | `rgnode_telemetry_rejected_total` | counter | as it is | network counters | Messages to the telemetry address that got no reply. |
| 37 | `rgnode_lora_frequency_hertz` | gauge | as it is | settings | LoRa frequency. |
| 38 | `rgnode_lora_bandwidth_hertz` | gauge | as it is | settings | LoRa bandwidth. |
| 39 | `rgnode_lora_spreading_factor` | gauge | as it is | settings | LoRa spreading factor. |
| 40 | `rgnode_lora_coding_rate` | gauge | as it is | settings | LoRa coding rate, the 5 to 8 of 4/5 to 4/8. |
| 41 | `rgnode_lora_tx_power_dbm` | gauge | as it is | settings | LoRa transmit power, as configured. |
| 43 | `rgnode_firmware_sequence` | gauge | as it is | every reply | Sequence number of the firmware update the node runs; 0 for a firmware flashed by hand. |
| 44 | `rgnode_update_state` | gauge | as it is | every reply | Where the node is with a firmware update: 0 idle, 3 receiving, 4 building, 5 ready, 7 on trial, 8 failed. |
| 45 | `rgnode_battery_guard_sleeps_total` | counter | as it is | every reply | Times the battery guard put the node to sleep, since power was last cut. |
| 46 | `rgnode_battery_guard_last_sleep_reason` | gauge | as it is | every reply | Why the battery guard last put the node to sleep: 1 low at start, 2 low while running, 3 brownouts. |
| 47 | `rgnode_battery_guard_last_sleep_volts` | gauge | thousandths | every reply | Battery voltage when the battery guard last put the node to sleep. |
| 50 | `rgnode_reply_route_hops` | gauge | as it is | every reply | Hops to the requester by the route the reply went. |
| 52 | `rgnode_reply_route_side` | gauge | as it is | every reply | Where the reply went out: 1 lora, 2 wan, 3 lan, 4 bluetooth. |
| 53 | `rgnode_reply_route_age_seconds` | gauge | minutes | every reply | Age of the requester's announce that the reply's route came with, on the requester's clock. |
| 54 | `rgnode_replies_unacknowledged_total` | counter | as it is | every reply | Answers sent in a packet of their own that were not acknowledged: telemetry replies, and answers to an updater. |
| 55 | `rgnode_route_doubts_total` | counter | as it is | every reply | Routes to a requester or updater dropped or put in doubt after an answer to it was not acknowledged, and routes taken in doubt dropped again because the first answer along them was not. |
| 56 | `rgnode_update_blocks_stored` | gauge | as it is | every reply | Blocks of the firmware update being received that are stored. |
| 57 | `rgnode_update_blocks` | gauge | as it is | every reply | Blocks in the firmware update being received. |
| 58 | `rgnode_update_pieces_stored` | gauge | as it is | every reply | Pieces stored of the block being received, of up to 16. |
| 59 | `rgnode_announces_received_total` | counter | as it is | network counters | Announces that came in, on any side, copies included. |
| 60 | `rgnode_announces_rebroadcast_total` | counter | as it is | network counters | Announces of other nodes the node sent on, each try counted; path responses not. |
| 61 | `rgnode_announces_kept_off_lora_total` | counter | as it is | network counters | Announces not broadcast on LoRa because of the LoRa announces setting. |
| 62 | `rgnode_announces_stamp_rejected_total` | counter | as it is | network counters | Announces dropped for a stamp that was missing or not good enough. |
| 63 | `rgnode_path_requests_received_total` | counter | as it is | network counters | Path requests taken in: well formed, stamped where required, and not a copy of one taken. |
| 64 | `rgnode_path_requests_answered_total` | counter | as it is | network counters | Path requests taken in that the node answered, for itself or from its path table. |
| 65 | `rgnode_path_requests_forwarded_total` | counter | as it is | network counters | Path requests taken in for a path the node did not know, passed on, or waiting on one passed on. |
| 66 | `rgnode_paths_learned_total` | counter | as it is | network counters | Routes the node took to a destination it had no live route to. |
| 67 | `rgnode_next_hop_changes_total` | counter | as it is | network counters | Announces taken that changed the neighbour or the side a known destination is reached through. |
| 68 | `rgnode_packets_relayed_total` | counter | as it is | network counters | Packets passed on as a transport node: to a next hop, on a link, or a proof on its way back. |
| 69 | `rgnode_duplicate_packets_dropped_total` | counter | as it is | network counters | Packets dropped as copies of one the node had already taken. |
| 70 | `rgnode_lora_crc_errors_total` | counter | as it is | radio counters | LoRa frames received with a bad CRC. |
| 71 | `rgnode_lora_busy_waits_total` | counter | as it is | radio counters | Times a frame waiting to go out on LoRa found the channel busy. |
| 4, bit 0 | `rgnode_lora_online` | gauge | 0 or 1 | every reply | The LoRa radio is on. |
| 4, bit 1 | `rgnode_wifi_connected` | gauge | 0 or 1 | every reply | WiFi is connected. |
| 4, bit 2 | `rgnode_backbone_connected` | gauge | 0 or 1 | every reply | At least one backbone connection is up. |
| 4, bit 3 | `rgnode_lan_client_connected` | gauge | 0 or 1 | every reply | A device is connected to the local TCP server. |
| 4, bit 4 | `rgnode_lora_airtime_locked` | gauge | 0 or 1 | every reply | LoRa sending is paused by an airtime limit. |
| 4, bit 5 | `rgnode_battery_charging` | gauge | 0 or 1 | every reply | The battery is charging or full. |
| 4, bit 6 | `rgnode_ethernet_up` | gauge | 0 or 1 | every reply | Wired Ethernet is up. |
| 4, bit 7 | `rgnode_bluetooth_running` | gauge | 0 or 1 | every reply | Bluetooth is on. |
| 4, bit 8 | `rgnode_battery_guard_on` | gauge | 0 or 1 | every reply | The battery guard is on (POWER_GUARD.md). |
| 4, bit 9 | `rgnode_lora_transit_limited` | gauge | 0 or 1 | every reply | Frames passing through between far ends are held back: the last hour's airtime is at the transit limit. |
| 42 | `rgnode_info{version="…"}` | gauge, always 1 | major × 256 + the last number | every reply | The firmware version, in the version label. Sent before 2.0.2; read as major.0.last. |
| 48 | `rgnode_info{version="…"}` | gauge, always 1 | major × 65536 + minor × 256 + patch | every reply | The firmware version, in the version label. |
| 51 | `rgnode_reply_route_next_hop{next_hop="…"}` | gauge, always 1 | its first 4 bytes, as a number; 0 for none | every reply | The neighbour the reply went through: the start of its transport id, in the next_hop label. |
| — | `rgnode_up` | gauge | added by the collector | — | Whether the node answered the last request. |
| — | `rgnode_battery_percent` | gauge | added by the collector | — | Battery charge, as the node estimates it from the voltage. |
| — | `rgnode_chip_temperature_celsius` | gauge | added by the collector | — | Temperature of the node's chip, in whole degrees. |
| — | `rgnode_telemetry_last_reply_timestamp_seconds` | gauge | added by the collector | — | When the node last answered, on the collector's clock. |
| — | `rgnode_telemetry_reply_duration_seconds` | gauge | added by the collector | — | How long the last answer took, from request to reply. |
| — | `rgnode_telemetry_requests_total` | counter | added by the collector | — | Requests the collector has sent to the node. |
| — | `rgnode_telemetry_answers_total` | counter | added by the collector | — | Requests the node answered. |
| — | `rgnode_telemetry_confirmed_total` | counter | added by the collector | — | Requests the node confirmed receiving, answered or not. |
| — | `rgnode_telemetry_reply_over_link` | gauge | added by the collector | — | Whether the last answer came over a link (1) or in a packet of its own (0). |
<!-- end of table -->

Notes on some of them:

- **Counters start at 0 when the node starts**, all but `rgnode_boots_total`,
  which is kept in flash. They are 32 bits wide and wrap round.
- **The sides** are the firewall's: `lora` is the radio, `wan` the backbone
  connections together, `lan` the local TCP server. What Bluetooth peers
  send and receive is not counted on its own; it shows on the side it goes
  out on.
- **`rgnode_battery_percent` and `rgnode_battery_charging`** are the node's
  guesses from the voltage and whether it is rising. A Heltec V4 measures
  the battery's voltage and nothing else: no charge current, no solar
  current.
- **`rgnode_firewall_blocked_packets_total`** on a node with a backbone
  goes up by one for each reply sent to a requester on the backbone side:
  the requester acknowledges the reply, and the node, which does not wait
  for that, drops the acknowledgement like any packet nobody asked for.
- **The share of requests answered** (`rgnode_telemetry_answers_total` over
  `rgnode_telemetry_requests_total`) is itself a measure of the path to the
  node: over LoRa a request and its reply are three frames that all have to
  arrive.
- **`rgnode_telemetry_confirmed_total`** tells the two ways apart. A node
  acknowledges the packet of a request it takes before it writes its reply
  (RETICULUM_BEHAVIOUR.md §9), and that acknowledgement comes back the way
  the request went: it needs no route of the node's to the collector. A
  request confirmed and not answered arrived, and the reply was lost or had
  no way back; the collector's log says "no answer, request confirmed after
  … s". One not confirmed did not arrive, or its acknowledgement was lost,
  or the node did not take it: asked too soon after the last one, by a
  collector it does not list, or by one whose announce it has not heard and
  whose signature it so cannot check. The log says "no answer, request not
  confirmed". Reticulum waits for an acknowledgement for some seconds a hop
  only, so one that comes later is not counted; one that comes after the
  collector gave the request up is counted, and the log says "confirmed a
  request late".
- **`rgnode_telemetry_reply_over_link`** at 1 says the node's replies in
  packets were not getting back and the collector went over to a link
  (`--delivery auto`), or was told to use one. It is there once the node
  has answered. With `--delivery link`, a request whose link did not come
  up is in the log as "no answer: the link to it did not come up", and is
  neither confirmed nor answered; with `auto` it went in a packet instead,
  and the log line ends "(no link to it came up)".
- **The way back** (`rgnode_reply_route_*`) is the route the reply went by,
  as the node had it when it wrote the reply: the hops to the requester,
  the neighbour it went through, the side it went out on (1 lora, 2 wan,
  3 lan, 4 bluetooth) and the age of the requester's announce the route
  came with. It is the route of the newest announce, the one the node
  sends on first. Should nothing have come over that route for 72 seconds,
  the node sends the reply on its next route as well, and the reply does
  not show that one. The neighbour is the first eight hex digits of its
  transport identity's hash, in the `next_hop` label, as `rnpath` shows the
  next hop in full; `none` is a requester that is itself a neighbour. The
  age is on the requester's clock: the time in its request, plus what passed
  until the reply, less the time in its announce, in whole minutes. It is
  left out when the announce does not say when it was sent, or says a time
  more than a minute after the reply's: the request was then not made on
  the clock the announce was. A reply on a link goes by no route, and says
  only the side of the link.

  ```
  last_over_time(rgnode_reply_route_hops[40m])                       # hops back to the collector
  count by (node, next_hop) (last_over_time(rgnode_reply_route_next_hop[40m]))   # the neighbour the replies go through
  count by (node) (count_over_time(rgnode_reply_route_next_hop[1d]))  # how many neighbours they went through today
  last_over_time(rgnode_reply_route_age_seconds[40m]) / 3600         # hours since the collector's announce the route came with
  ```

  The announces of a collector go out every two hours, so an age of more
  than that says no newer one has reached the node: the route is what the
  last one to arrive said.
- **`rgnode_replies_unacknowledged_total`** counts the node's answers sent in
  a packet of their own, telemetry replies and answers to an updater, that
  were not acknowledged in time: Reticulum waits some seconds a hop. A reply
  on a link is not counted. A reply the collector got but whose
  acknowledgement was lost counts too, so this is an upper bound on the
  replies lost.
- **`rgnode_route_doubts_total`** counts what the node did about it
  (RETICULUM_BEHAVIOUR.md §9, "The way back"): each route to a requester or
  an updater it dropped, keeping the route of the newest announce or of a
  neighbour's answer, each time it put the route left in doubt and asked
  its neighbours for another, and each neighbour's route it took in doubt
  and dropped again because the first answer along it was not acknowledged
  either.

  ```
  increase(rgnode_replies_unacknowledged_total[6h])                  # answers not acknowledged in six hours
  increase(rgnode_route_doubts_total[6h])                            # routes dropped or doubted for them
  ```

  Both start at 0 when the node starts.
- **`rgnode_update_blocks_stored`**, **`rgnode_update_blocks`** and
  **`rgnode_update_pieces_stored`** are there while the node receives a
  firmware update (`rgnode_update_state` 3), and not otherwise. A block is
  up to 16 pieces; the pieces are those of the block that is coming in.

  ```
  last_over_time(rgnode_update_blocks_stored[40m]) / last_over_time(rgnode_update_blocks[40m])   # share of the update stored
  ```

- **What the node did as a transport node** is counted where Reticulum's
  transport does it, all sides together:
  - `rgnode_announces_received_total`: every announce that came in, copies
    from other neighbours included, before the node decides what to do
    with it. Those dropped for their stamp,
    `rgnode_announces_stamp_rejected_total`, are among them, as are those
    the ingress limit holds back (`rgnode_announces_dropped_total` counts
    those it dropped).
  - `rgnode_announces_rebroadcast_total`: each time the node sent another
    node's announce on, retries included; not its own announces, and not
    the path responses it sends to a requester.
  - `rgnode_announces_kept_off_lora_total`: each time an announce, the
    node's own included, was not broadcast on LoRa because of the LoRa
    announces setting (RETICULUM_BEHAVIOUR.md §17). It is 0 with the
    setting at "all".
  - `rgnode_path_requests_received_total`: the path requests the node took
    in: well formed, stamped where it requires stamps, and not a copy of one
    it already took. Of them, `rgnode_path_requests_answered_total` it
    answered, for its own destination or from its path table, and
    `rgnode_path_requests_forwarded_total` it passed on because it knew no
    path, or held while one it passed on was out. The rest it left
    unanswered, as Reticulum does: a request for a path through the
    neighbour that asked, one for its own destination while the side's
    announce cap is in force, one for a path it does not know from a side
    it does not search for. They are received less answered less
    forwarded.
  - `rgnode_paths_learned_total`: routes taken to a destination the node had
    no live route to. `rgnode_next_hop_changes_total`: announces taken that
    moved a known destination's route to another neighbour or another side.
    Many of these on a node that stays put say its neighbours come and go.
  - `rgnode_packets_relayed_total`: packets the node passed on as a
    transport node: to a next hop, on a link it carries, or a proof on its
    way back. Not announces, not path requests.
  - `rgnode_duplicate_packets_dropped_total`: packets dropped because the
    node had already taken the same one, usually the same frame heard from
    two neighbours.

  ```
  increase(rgnode_announces_received_total[6h])                       # announces heard in six hours
  increase(rgnode_announces_kept_off_lora_total[6h])                  # announces the setting kept off the air
  increase(rgnode_path_requests_received_total[6h]) - increase(rgnode_path_requests_answered_total[6h])
    - increase(rgnode_path_requests_forwarded_total[6h])              # path requests left unanswered
  increase(rgnode_next_hop_changes_total[6h])                         # routes that moved
  increase(rgnode_packets_relayed_total[6h])                          # packets relayed
  ```

- **`rgnode_lora_crc_errors_total`** counts LoRa frames the radio received
  with a bad CRC, which Reticulum never sees: collisions, frames from the
  edge of reach, interference. Boards with an SX1262 radio send it (the
  Heltec V3 and V4). **`rgnode_lora_busy_waits_total`** counts the times a
  frame waiting to go out found the channel busy, one for each busy spell
  however long it lasted. Both say how crowded the channel is, beside
  `rgnode_lora_channel_utilization_ratio`.

  ```
  increase(rgnode_lora_crc_errors_total[6h])
    / (increase(rgnode_lora_crc_errors_total[6h]) + increase(rgnode_interface_rx_packets_total{side="lora"}[6h]))   # share of frames lost to a bad CRC
  increase(rgnode_lora_busy_waits_total[6h])                          # frames that had to wait for the channel
  ```

- **`rgnode_chip_temperature_celsius`** is the temperature of the node's
  ESP32 chip, in whole degrees, read once a reply. A board in the sun, or
  one working hard, runs warmer than the air around it, so it says how hot
  the box gets, not the weather. It travels in the temperature slot of
  Sideband's battery sensor ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md)
  §9), and is sent by a node that also sends its battery. The sensor is set
  up for 10 to 50 °C, where it is most precise; outside that it reads less
  well.

  Only a node with WiFi off sends it, by default: off in its settings, and
  not running. The radio reads the same sensor for WiFi's transmit power,
  and the old way of reading it hung a node with WiFi on (CONTRACT_TESTS.md,
  "Found and fixed, 2026-10-24"). The read used here shares the radio's
  lock and should not, but it has not yet run on a board with WiFi on; until
  it has, a node with WiFi on leaves the slot nil. Bluetooth's clock
  tracking reads the sensor too, and a node with Bluetooth on and WiFi off
  does send its temperature. Firmware built with
  `-DTELEMETRY_CHIP_TEMPERATURE` (1) sends it with WiFi on as well, and built
  with `-DTELEMETRY_CHIP_TEMPERATURE=0` leaves the slot nil, as releases
  before it did.

### Not in every reply

A reply is one packet (Limits, below), and a node's values at their largest
do not all fit in one, so some go in some replies only:

- **The LoRa settings** (frequency, bandwidth, spreading factor, coding
  rate, transmit power) go in the first reply to each requester after the
  node starts, in the first after they change, in the next after a reply
  that carried them was not acknowledged, and otherwise in every fourth.
  Between those the collector gives out the last ones it had, with each
  reply's time, so `last_over_time(rgnode_lora_frequency_hertz[40m])` shows
  them all the time. It keeps none after the node restarts, and has none
  after it restarts itself, until the next reply that carries them: within
  four replies.
- **The counters** go in two groups, those of the radio and the sides
  ("radio counters") and those of transport, connections and telemetry
  ("network counters"). A reply that has room for both carries both; one
  that has not carries one, the one left out last time, and the next
  carries the other. While every counter is under 65,536 every node has
  room for both, but the largest (WiFi, a backbone, the local TCP server
  and Bluetooth) in a reply with its settings while it receives an update.
  Counters of bytes pass that first. A group goes whole or not at all. The
  collector does not keep a counter across a reply that left it out: a
  count is as of the reply that carried it. With nodes asked every half
  hour, a counter whose replies take turns has a sample every hour, so take
  its rates in a window a little longer than two hours: `irate(x[130m])`,
  or `increase(x[6h])`.

The values of every reply always go: the node's state, battery, signal,
heap, version and the way back.

## In the serial log

```
[Telemetry] Answering telemetry requests at <the node's address> from 1 listed requester(s)
[Telemetry] Announcing <address>
[Telemetry] Reply to <requester>: N values (G), B bytes, T ms after the request (check V, proof P, sign S, send E ms)
[Telemetry] Reply to <requester>: nodes heard directly (N in the table, from S), B bytes, ...
[Telemetry] Reply to <requester>: nodes heard through relays (N in the table, from S), B bytes, ...
[Telemetry] Not answered: <why> (N messages not answered so far)
```

G is the groups the reply carried besides the values of every reply: `s`
the LoRa settings, `r` the radio counters, `n` the network counters, `-`
none of them. The four times in the reply line are what the node's
signature check, its two signatures and its key agreement took, each in a
pass of the main loop of its own. A message that is not answered is
always counted, and one in sixteen is logged, with the reason for that
one.

## Who can ask

The node answers a request when it is signed by one of the up to four LXMF
addresses in its setup page, is newer than the last one it answered for
that address, and comes at least a minute after it. A request for the
radio neighbours ([RADIO_NEIGHBOURS.md](RADIO_NEIGHBOURS.md)) is held to
the same, and shares that minute. The checks, in the
order the node makes them, are in
[RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §9.

What that leaves open:

- **The node's telemetry address is public**, as a phone's LXMF address is:
  it is announced, with the node's name, and anyone can send packets to it.
  In an LXMF app it shows up as a contact, one that never answers.
  Each costs the node a decryption before it can tell who sent it, as a
  packet to its `rnprobe` address already does. Nobody but a listed
  requester gets a reply, or even an acknowledgement, and over LoRa such
  packets are limited by the airtime they cost the sender.
- **A recorded request played back** is dropped: the node remembers the
  time of the last request it answered for each requester. It remembers in
  memory, so after a restart one old request is answered once, to the
  requester and not to whoever played it.
- **The values travel encrypted** to the requester's key. The request's
  size and timing, and that this address answers, are visible on the way.
- **Anyone can ask the address for a link**, and the node answers a link
  request before it can know who asks. It answers four at once and then one
  a minute, keeps three links, and closes one whose other end has not shown
  within 30 seconds that it is a listed requester. A request on a link is
  held to the same checks, and its reply goes on the link only when the
  link's other end has shown that it is the requester: a recorded request
  sent over somebody else's link gets nothing there
  ([LXMF_LINKS.md](LXMF_LINKS.md)).

## What it costs the node

As [PERFORMANCE_STRATEGY.md](PERFORMANCE_STRATEGY.md) asks of every change.
Off, it costs one comparison per pass of the main loop.

| | On |
|---|---|
| Flash | 17.3 KB, on or off (V4: 1,594,317 to 1,612,049 bytes) |
| Static RAM | 160 bytes, on or off (V4: 83,600 to 83,760 bytes, 25.5 % to 25.6 %): the settings, and one more announce stamp kept |
| Heap | about 700 bytes when it starts, where Reticulum's other objects are (PSRAM on a V4): the address's destination and the requesters. A few hundred bytes more for the request in hand, freed when it is answered |
| Loop time | nothing per forwarded packet. A request is answered over five passes of the loop, each with at most one of: a decryption, a signature check, a signature, a signature, an encryption. On a V4.2 the reply to a request sent over WiFi was back 0.4 to 0.6 s after the request left, all five included; what each takes is in the reply's log line and has not been read off a board yet |
| Flash writes | one per boot (the boot count) |
| Airtime | the address's announce, about 200 bytes every two hours, and once more when its stamp is found. For each request answered over LoRa: the request (one frame, about 235 bytes), a proof of it (about 85 bytes), the reply (two frames, about 400 bytes together) and a proof of that. On a node with a backbone, each requester's announce is passed on to LoRa when it comes, about 200 bytes |
| Announce stamps | one more destination to make a network stamp for, once: some ten minutes of 2 ms slices, as for the others ([RETICULUM_BEHAVIOUR.md](RETICULUM_BEHAVIOUR.md) §8) |

Asking a LoRa-only node every half hour at SF8 and 250 kHz comes to about a
second of airtime per request and hop, a few hundredths of a percent. Over
a link it is about two seconds, of which the node itself sends 0.8 where it
sent 0.65 ([LXMF_LINKS.md](LXMF_LINKS.md)).

## Limits

- **A phone has not been tried.** Sideband and Columba send their requests
  over a link. Up to 2.0.5 the node took none; now it does, and answers a
  listed requester on it. That was run against Python LXMF's direct
  delivery, which is what Sideband uses, and not against either app.
- **The node has no clock.** The time in a reply is the time in the request
  plus what passed in between, so it is the collector's clock.
- **A reply is one packet**, 284 bytes of telemetry at most. With every
  counter past 65,535 and every other value at its largest, a node's values
  all together come to 313 bytes with LoRa and Bluetooth, 323 while it
  receives an update, 340 with WiFi and a backbone, 364 with the local TCP
  server as well and 374 while it also receives an update. Such a node
  sends the values of every reply, the LoRa settings when they are due and
  one group of counters, the other in the next reply ("Not in every
  reply"): 193 to 251 bytes with LoRa and Bluetooth, 254 to 272 for the
  largest. With every counter under 65,536 they come to 245 to 290 bytes,
  and all but the last carry both groups in every reply.
  `tests/native/test_metrics.cpp` weighs twelve replies of each, and fails
  should a value of every reply be left out, the settings not go when due,
  or a group of counters be left out of two replies in a row.
- **A requester whose clock is set back** gets no reply until its clock has
  passed the time of the last request the node answered, or the node
  restarts.
- **The collector does not ask again early.** A request that gets no answer
  is not repeated before the next round. One sent just after the collector's
  own Reticulum has restarted, before a node with a backbone has dialled it
  again, is lost that way, and the node reads `rgnode_up` 0 for an interval.
- **After a node with a backbone restarts**, the LoRa-only nodes behind it
  cannot be asked until their announces have reached it again: the next
  one comes within the announce interval.
