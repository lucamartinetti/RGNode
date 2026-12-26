#!/usr/bin/env python3
"""Asks RGNode nodes for their telemetry over LXMF and gives it out for Prometheus.

    rgnode_telemetry.py address                      this collector's LXMF address, for the nodes' setup pages
    rgnode_telemetry.py pull NAME=ADDRESS ...        ask each node once and print the answers
    rgnode_telemetry.py serve NAME=ADDRESS ...       keep asking, and serve the answers at /metrics
    rgnode_telemetry.py neighbours NAME=ADDRESS ...  ask each node whom it hears by radio, directly and through relays
    rgnode_telemetry.py table [--markdown]           the table of values

A node answers only the LXMF addresses listed in its setup page ("Telemetry"),
so the first step is `address`, and entering what it prints on each node.
ADDRESS is the node's telemetry address, shown on the same page. Needs the
`rns` and `lxmf` Python packages, and a Reticulum that reaches the nodes: a
running rnsd is used if there is one, else the interfaces in --rns-config.

The collector keeps its identity in --storage (default
~/.rgnode-telemetry; a ~/.rtnode-telemetry left by the collector's RTNode
name is moved there). Lose that directory and the collector has a new
address, to be entered on every node again. `serve` also keeps there when
each node last answered, so that a restart does not forget it.

It also reads nodes that still run RTNode's firmware, whose replies carry
the label "rtnode" where RGNode's carry "rgnode"; the metrics are the same.
TELEMETRY.md in the RGNode repository describes all of it, and
RADIO_NEIGHBOURS.md the tables of radio neighbours.
"""

import argparse
import datetime
import http.server
import json
import os
import struct
import sys
import threading
import time

# The table of values: number in a reply, Prometheus name, labels, type, what
# the number is multiplied by, help. The same table as Metrics.h in the
# firmware (tests/native/metrics_table.py checks). A number keeps its
# meaning for good.
TABLE = [
    (1, "rgnode_boots_total", "", "counter", 1, "Times the node has started."),
    (2, "rgnode_uptime_seconds", "", "gauge", 1, "Time since the node started."),
    (3, "rgnode_battery_volts", "", "gauge", 0.001, "Battery voltage."),
    (5, "rgnode_bluetooth_peers", "", "gauge", 1, "Bluetooth peers connected."),
    (6, "rgnode_lora_airtime_seconds_total", "", "counter", 0.001, "Time the node has spent transmitting on LoRa."),
    (7, "rgnode_lora_channel_utilization_ratio", "", "gauge", 0.0001, "Share of the last hour the LoRa channel was in use, by anyone."),
    (8, "rgnode_lora_airtime_ratio", "", "gauge", 0.0001, "Share of the last hour the node was transmitting on LoRa."),
    (9, "rgnode_lora_noise_floor_dbm", "", "gauge", 1, "LoRa noise floor."),
    (10, "rgnode_lora_last_rssi_dbm", "", "gauge", 1, "Signal strength of the last LoRa packet received."),
    (11, "rgnode_lora_last_snr_db", "", "gauge", 0.25, "Signal to noise ratio of the last LoRa packet received."),
    (12, "rgnode_lora_tx_dropped_packets_total", "", "counter", 1, "Packets not sent on LoRa because its queue was full."),
    (49, "rgnode_lora_transit_held_total", "", "counter", 1, "Frames passing through between far ends not sent on LoRa: the last hour's airtime was at the transit limit."),
    (13, "rgnode_interface_rx_packets_total", 'side="lora"', "counter", 1, "Reticulum packets received."),
    (14, "rgnode_interface_tx_packets_total", 'side="lora"', "counter", 1, "Reticulum packets sent."),
    (15, "rgnode_interface_rx_bytes_total", 'side="lora"', "counter", 1, "Bytes of Reticulum packets received."),
    (16, "rgnode_interface_tx_bytes_total", 'side="lora"', "counter", 1, "Bytes of Reticulum packets sent."),
    (17, "rgnode_interface_rx_packets_total", 'side="wan"', "counter", 1, "Reticulum packets received."),
    (18, "rgnode_interface_tx_packets_total", 'side="wan"', "counter", 1, "Reticulum packets sent."),
    (19, "rgnode_interface_rx_bytes_total", 'side="wan"', "counter", 1, "Bytes of Reticulum packets received."),
    (20, "rgnode_interface_tx_bytes_total", 'side="wan"', "counter", 1, "Bytes of Reticulum packets sent."),
    (21, "rgnode_interface_rx_packets_total", 'side="lan"', "counter", 1, "Reticulum packets received."),
    (22, "rgnode_interface_tx_packets_total", 'side="lan"', "counter", 1, "Reticulum packets sent."),
    (23, "rgnode_interface_rx_bytes_total", 'side="lan"', "counter", 1, "Bytes of Reticulum packets received."),
    (24, "rgnode_interface_tx_bytes_total", 'side="lan"', "counter", 1, "Bytes of Reticulum packets sent."),
    (25, "rgnode_firewall_blocked_packets_total", "", "counter", 1, "Backbone packets the firewall dropped."),
    (26, "rgnode_announces_dropped_total", "", "counter", 1, "Announces dropped with the held announces full."),
    (27, "rgnode_paths", "", "gauge", 1, "Destinations in the path table."),
    (28, "rgnode_links", "", "gauge", 1, "Links the node is carrying."),
    (29, "rgnode_heap_free_bytes", "", "gauge", 1024, "Free internal heap."),
    (30, "rgnode_heap_min_free_bytes", "", "gauge", 1024, "Least free internal heap since the node started."),
    (31, "rgnode_backbone_connects_total", "", "counter", 1, "Times a backbone connection came up."),
    (32, "rgnode_wifi_disconnects_total", "", "counter", 1, "Times WiFi was lost."),
    (33, "rgnode_reset_reason", "", "gauge", 1, "Why the node last started: the ESP32's reset reason code."),
    (34, "rgnode_wifi_rssi_dbm", "", "gauge", 1, "WiFi signal strength."),
    (35, "rgnode_telemetry_replies_total", "", "counter", 1, "Telemetry replies sent."),
    (36, "rgnode_telemetry_rejected_total", "", "counter", 1, "Messages to the telemetry address that got no reply."),
    (37, "rgnode_lora_frequency_hertz", "", "gauge", 1, "LoRa frequency."),
    (38, "rgnode_lora_bandwidth_hertz", "", "gauge", 1, "LoRa bandwidth."),
    (39, "rgnode_lora_spreading_factor", "", "gauge", 1, "LoRa spreading factor."),
    (40, "rgnode_lora_coding_rate", "", "gauge", 1, "LoRa coding rate, the 5 to 8 of 4/5 to 4/8."),
    (41, "rgnode_lora_tx_power_dbm", "", "gauge", 1, "LoRa transmit power, as configured."),
    (43, "rgnode_firmware_sequence", "", "gauge", 1, "Sequence number of the firmware update the node runs; 0 for a firmware flashed by hand."),
    (44, "rgnode_update_state", "", "gauge", 1, "Where the node is with a firmware update: 0 idle, 3 receiving, 4 building, 5 ready, 7 on trial, 8 failed."),
    (45, "rgnode_battery_guard_sleeps_total", "", "counter", 1, "Times the battery guard put the node to sleep, since power was last cut."),
    (46, "rgnode_battery_guard_last_sleep_reason", "", "gauge", 1, "Why the battery guard last put the node to sleep: 1 low at start, 2 low while running, 3 brownouts."),
    (47, "rgnode_battery_guard_last_sleep_volts", "", "gauge", 0.001, "Battery voltage when the battery guard last put the node to sleep."),
    (50, "rgnode_reply_route_hops", "", "gauge", 1, "Hops to the requester by the route the reply went."),
    (52, "rgnode_reply_route_side", "", "gauge", 1, "Where the reply went out: 1 lora, 2 wan, 3 lan, 4 bluetooth."),
    (53, "rgnode_reply_route_age_seconds", "", "gauge", 60, "Age of the requester's announce that the reply's route came with, on the requester's clock."),
    (54, "rgnode_replies_unacknowledged_total", "", "counter", 1, "Answers sent in a packet of their own that were not acknowledged: telemetry replies, and answers to an updater."),
    (55, "rgnode_route_doubts_total", "", "counter", 1, "Routes to a requester or updater dropped or put in doubt after an answer to it was not acknowledged, and routes taken in doubt dropped again because the first answer along them was not."),
    (56, "rgnode_update_blocks_stored", "", "gauge", 1, "Blocks of the firmware update being received that are stored."),
    (57, "rgnode_update_blocks", "", "gauge", 1, "Blocks in the firmware update being received."),
    (58, "rgnode_update_pieces_stored", "", "gauge", 1, "Pieces stored of the block being received, of up to 16."),
    (59, "rgnode_announces_received_total", "", "counter", 1, "Announces that came in, on any side, copies included."),
    (60, "rgnode_announces_rebroadcast_total", "", "counter", 1, "Announces of other nodes the node sent on, each try counted; path responses not."),
    (61, "rgnode_announces_kept_off_lora_total", "", "counter", 1, "Announces not broadcast on LoRa because of the LoRa announces setting."),
    (62, "rgnode_announces_stamp_rejected_total", "", "counter", 1, "Announces dropped for a stamp that was missing or not good enough."),
    (63, "rgnode_path_requests_received_total", "", "counter", 1, "Path requests taken in: well formed, stamped where required, and not a copy of one taken."),
    (64, "rgnode_path_requests_answered_total", "", "counter", 1, "Path requests taken in that the node answered, for itself or from its path table."),
    (65, "rgnode_path_requests_forwarded_total", "", "counter", 1, "Path requests taken in for a path the node did not know, passed on, or waiting on one passed on."),
    (66, "rgnode_paths_learned_total", "", "counter", 1, "Routes the node took to a destination it had no live route to."),
    (67, "rgnode_next_hop_changes_total", "", "counter", 1, "Announces taken that changed the neighbour or the side a known destination is reached through."),
    (68, "rgnode_packets_relayed_total", "", "counter", 1, "Packets passed on as a transport node: to a next hop, on a link, or a proof on its way back."),
    (69, "rgnode_duplicate_packets_dropped_total", "", "counter", 1, "Packets dropped as copies of one the node had already taken."),
    (70, "rgnode_lora_crc_errors_total", "", "counter", 1, "LoRa frames received with a bad CRC."),
    (71, "rgnode_lora_busy_waits_total", "", "counter", 1, "Times a frame waiting to go out on LoRa found the channel busy."),
]

# The replies a value goes in (Metrics.h, "Which replies a value goes in").
# Most go in every reply. The LoRa settings go in some: the first after the
# node starts, the first after they change, and every fourth; in between
# the collector gives out the last ones (keep_settings()). The counters go
# in two groups, both in a reply with room for them, in turns in one
# without.
EVERY_REPLY = "every reply"
GROUPS = {}
GROUPS.update({number: "settings" for number in (37, 38, 39, 40, 41)})
GROUPS.update({number: "radio counters" for number in (6, 12, 49, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 70, 71)})
GROUPS.update({number: "network counters" for number in (25, 26, 31, 32, 35, 36, 59, 60, 61, 62, 63, 64, 65, 66, 67, 68, 69)})

# Number 4 is a set of bits, each a gauge that is 0 or 1.
STATE_NUMBER = 4
STATE_BITS = [
    (0, "rgnode_lora_online", "The LoRa radio is on."),
    (1, "rgnode_wifi_connected", "WiFi is connected."),
    (2, "rgnode_backbone_connected", "At least one backbone connection is up."),
    (3, "rgnode_lan_client_connected", "A device is connected to the local TCP server."),
    (4, "rgnode_lora_airtime_locked", "LoRa sending is paused by an airtime limit."),
    (5, "rgnode_battery_charging", "The battery is charging or full."),
    (6, "rgnode_ethernet_up", "Wired Ethernet is up."),
    (7, "rgnode_bluetooth_running", "Bluetooth is on."),
    (8, "rgnode_battery_guard_on", "The battery guard is on (POWER_GUARD.md)."),
    (9, "rgnode_lora_transit_limited", "Frames passing through between far ends are held back: the last hour's airtime is at the transit limit."),
]

# The version label of rgnode_info. Number 48 is the firmware's three numbers,
# major * 65536 + minor * 256 + patch (Config.h). Before it, RTNode's 1.0.x and
# RGNode's releases before 2.0.2 sent 42, major * 256 + the last number, read as
# major.0.last, as those releases are named.
VERSION_NUMBER = 42
RELEASE_NUMBER = 48
INFO_HELP = "The firmware version, in the version label."

# Number 51, the next hop of the reply's route: the first 4 bytes of the
# neighbour's transport id, 0 when the requester is itself a neighbour. It
# becomes the next_hop label, in eight hex digits or "none"; the value is 1.
NEXT_HOP_NUMBER = 51
NEXT_HOP_NAME = "rgnode_reply_route_next_hop"
NEXT_HOP_HELP = "The neighbour the reply went through: the start of its transport id, in the next_hop label."

# What the collector adds, per node. Battery charge and temperature come from
# the battery sensor, outside the numbered values; RGNode puts the chip's
# temperature in that sensor's slot for one.
COLLECTOR_METRICS = [
    ("rgnode_up", "gauge", "Whether the node answered the last request."),
    ("rgnode_battery_percent", "gauge", "Battery charge, as the node estimates it from the voltage."),
    ("rgnode_chip_temperature_celsius", "gauge", "Temperature of the node's chip, in whole degrees."),
    ("rgnode_telemetry_last_reply_timestamp_seconds", "gauge", "When the node last answered, on the collector's clock."),
    ("rgnode_telemetry_reply_duration_seconds", "gauge", "How long the last answer took, from request to reply."),
    ("rgnode_telemetry_requests_total", "counter", "Requests the collector has sent to the node."),
    ("rgnode_telemetry_answers_total", "counter", "Requests the node answered."),
    ("rgnode_telemetry_confirmed_total", "counter", "Requests the node confirmed receiving, answered or not."),
    ("rgnode_telemetry_reply_over_link", "gauge", "Whether the last answer came over a link (1) or in a packet of its own (0)."),
]

# What serve --neighbours adds. The first three are per table; `neighbour` is a
# node heard directly, `origin` one heard through the relay in `relay`, whose
# signal is the relay's: the last leg, not the origin's own.
NEIGHBOUR_METRICS = [
    ("rgnode_radio_nodes", "gauge", "Entries in a table of nodes heard by radio: direct, or relayed."),
    ("rgnode_radio_nodes_gave_way_total", "counter", "Entries of a full table that gave their place to a new one."),
    ("rgnode_radio_nodes_since_timestamp_seconds", "gauge", "Since when the node has kept the table: its last start. Nothing in it was first heard before."),
    ("rgnode_neighbour_rssi_dbm", "gauge", "Signal strength of a node heard directly: the last, smoothed, lowest and highest, in the stat label."),
    ("rgnode_neighbour_snr_db", "gauge", "Signal to noise ratio of a node heard directly, the same. LoRa only."),
    ("rgnode_neighbour_samples_total", "counter", "Announces heard directly from a node. Stops at 65535."),
    ("rgnode_neighbour_first_heard_timestamp_seconds", "gauge", "When a node was first heard directly, since the table is kept."),
    ("rgnode_neighbour_last_heard_timestamp_seconds", "gauge", "When a node was last heard directly."),
    ("rgnode_neighbour_device_info", "gauge", "1, and which device a program heard directly runs on. Only for those whose announce names it."),
    ("rgnode_relayed_hops", "gauge", "Hops to a node heard through a relay: 2 with the relay alone in between."),
    ("rgnode_relayed_last_leg_rssi_dbm", "gauge", "Signal strength of the relay that passed on a node's announces, not of that node."),
    ("rgnode_relayed_last_leg_snr_db", "gauge", "Signal to noise ratio of the relay that passed on a node's announces, not of that node. LoRa only."),
    ("rgnode_relayed_samples_total", "counter", "Announces of a node heard through a relay, copies included. Stops at 65535."),
    ("rgnode_relayed_first_heard_timestamp_seconds", "gauge", "When a node was first heard through a relay, since the table is kept."),
    ("rgnode_relayed_last_heard_timestamp_seconds", "gauge", "When a node was last heard through a relay."),
]

# How a request goes to a node (--delivery). "packet": in a packet of its own,
# answered the same way, which needs the node to hold a route to the
# collector. "link": over a Reticulum link to the node, as LXMF's direct
# delivery, answered on the link; firmware up to 2.0.5 takes no links.
# "auto": the way the node last answered; a link after a request in a packet
# it left unanswered; a packet again, after one over a link left unanswered,
# only for a node that has answered a packet.
DELIVERIES = ("auto", "packet", "link")

# LXMF and Sideband's numbers (RETICULUM_BEHAVIOUR.md §9 in the RGNode repository).
FIELD_TELEMETRY = 0x02
FIELD_COMMANDS = 0x09
COMMAND_TELEMETRY_REQUEST = 0x01
SENSOR_TIME = 0x01
SENSOR_BATTERY = 0x04
SENSOR_CUSTOM = 0xFF
CUSTOM_LABEL = "rgnode"
OLD_CUSTOM_LABEL = "rtnode"   # RTNode's firmware, and RGNode before 2.0.0
FIELD_CUSTOM_TYPE = 0xFB
FIELD_CUSTOM_DATA = 0xFC

# The tables of radio neighbours (RadioNeighbours.h, RADIO_NEIGHBOURS.md): the
# custom type of their messages, the kinds, and their layout.
TABLE_TYPE = b"rgnb"
TABLES = {"direct": 0x01, "relayed": 0x02}      # the request's kind; the reply's has REPLY_BIT too
REPLY_BIT = 0x10
TABLE_HEADER = struct.Struct(">BBBB3sI")
DIRECT_ENTRY = struct.Struct(">16sB4B4bH3s3s")
RELAYED_ENTRY = struct.Struct(">16sBB4B4bH3s3s")
MEDIA = {1: "lora", 2: "ble"}
ON_DEVICE = 0x80        # in a direct entry's medium: the device's transport id follows the entry
RSSI_NONE = 0xFF
SNR_NONE = -128
STATS = ("last", "smoothed", "lowest", "highest")
# How long after a node's last reply it is asked for a table. A node gives a
# requester one reply a minute, of any kind.
TABLE_AFTER = 65

ANNOUNCE_INTERVAL = 2 * 60 * 60
# serve: how soon after its last announce the collector announces again once
# a node that had been answering leaves a request unanswered. The node may
# have lost the way back, and learns a new one from an announce it has not
# heard before. No sooner than an hour: transport nodes pass a destination's
# announces on once an hour and count earlier ones against it.
ANNOUNCE_SOONER_INTERVAL = 60 * 60
# How often a path is asked for again while a request waits for one. Reticulum
# passes on a request for the same path once in 20 seconds.
PATH_REQUEST_EVERY = 30
# serve: the waits before asking again a node that left a request unanswered,
# within a round. No shorter than a minute: a node answers a requester once a minute.
RETRY_AFTER = (120, 300, 600)
# serve: where in --storage the time of each node's last answer is kept.
STATE_FILE = "last_answers.json"


def table_lines():
    """The table as tests/native/test_metrics --table prints it."""
    lines = []
    for number, name, labels, kind, scale, text in TABLE:
        lines.append("%d\t%s\t%g\t%s\t%s%s\t%s" % (number, kind, scale, GROUPS.get(number, EVERY_REPLY), name,
                                                  "{%s}" % labels if labels else "", text))
    for bit, name, text in STATE_BITS:
        lines.append("%d.%d\tgauge\t1\t%s\t%s\t%s" % (STATE_NUMBER, bit, EVERY_REPLY, name, text))
    lines.append("%d\tinfo\t1\t%s\trgnode_info\t%s" % (VERSION_NUMBER, EVERY_REPLY, INFO_HELP))
    lines.append("%d\tinfo\t1\t%s\trgnode_info\t%s" % (RELEASE_NUMBER, EVERY_REPLY, INFO_HELP))
    lines.append("%d\tinfo\t1\t%s\t%s\t%s" % (NEXT_HOP_NUMBER, EVERY_REPLY, NEXT_HOP_NAME, NEXT_HOP_HELP))
    return lines


def table_markdown():
    """The table as TELEMETRY.md has it."""
    rows = ["| No. | Prometheus metric | Type | The number sent | Sent in | What it is |", "|---|---|---|---|---|---|"]
    units = {1: "as it is", 0.001: "thousandths", 0.0001: "ten-thousandths", 0.25: "quarters", 1024: "units of 1024", 60: "minutes"}
    for number, name, labels, kind, scale, text in TABLE:
        rows.append("| %d | `%s%s` | %s | %s | %s | %s |" % (number, name, "{%s}" % labels if labels else "", kind, units[scale],
                                                         GROUPS.get(number, EVERY_REPLY), text))
    for bit, name, text in STATE_BITS:
        rows.append("| %d, bit %d | `%s` | gauge | 0 or 1 | %s | %s |" % (STATE_NUMBER, bit, name, EVERY_REPLY, text))
    rows.append("| %d | `rgnode_info{version=\"…\"}` | gauge, always 1 | major × 256 + the last number | %s | %s Sent before 2.0.2; read as major.0.last. |" % (VERSION_NUMBER, EVERY_REPLY, INFO_HELP))
    rows.append("| %d | `rgnode_info{version=\"…\"}` | gauge, always 1 | major × 65536 + minor × 256 + patch | %s | %s |" % (RELEASE_NUMBER, EVERY_REPLY, INFO_HELP))
    rows.append("| %d | `%s{next_hop=\"…\"}` | gauge, always 1 | its first 4 bytes, as a number; 0 for none | %s | %s |" % (NEXT_HOP_NUMBER, NEXT_HOP_NAME, EVERY_REPLY, NEXT_HOP_HELP))
    for name, kind, text in COLLECTOR_METRICS:
        rows.append("| — | `%s` | %s | added by the collector | — | %s |" % (name, kind, text))
    return rows


def decode(telemetry):
    """A reply's telemetry as {metric: value}: metric is (name, labels). Raises ValueError when it is not telemetry."""
    from RNS.vendor import umsgpack
    try:
        sensors = umsgpack.unpackb(telemetry)
    except Exception as e:
        raise ValueError("not MessagePack: %s" % e)
    if not isinstance(sensors, dict):
        raise ValueError("not a map of sensors")

    values = None
    custom = sensors.get(SENSOR_CUSTOM)
    for entry in custom if isinstance(custom, list) else []:
        if isinstance(entry, list) and len(entry) == 2 and entry[0] in (CUSTOM_LABEL, OLD_CUSTOM_LABEL) \
                and isinstance(entry[1], list) and len(entry[1]) >= 1 and isinstance(entry[1][0], dict):
            values = entry[1][0]
    if values is None:
        raise ValueError("no %r values in it" % CUSTOM_LABEL)

    def whole(value):
        return isinstance(value, int) and not isinstance(value, bool)

    metrics = {}
    for number, name, labels, kind, scale, text in TABLE:
        if whole(values.get(number)):
            metrics[(name, labels)] = values[number] * scale
    if whole(values.get(STATE_NUMBER)):
        for bit, name, text in STATE_BITS:
            metrics[(name, "")] = (values[STATE_NUMBER] >> bit) & 1
    if whole(values.get(RELEASE_NUMBER)):
        release = values[RELEASE_NUMBER]
        metrics[("rgnode_info", 'version="%d.%d.%d"' % (release >> 16, (release >> 8) & 0xFF, release & 0xFF))] = 1
    elif whole(values.get(VERSION_NUMBER)):
        version = values[VERSION_NUMBER]
        metrics[("rgnode_info", 'version="%d.0.%d"' % (version >> 8, version & 0xFF))] = 1
    next_hop = values.get(NEXT_HOP_NUMBER)
    if whole(next_hop) and 0 <= next_hop <= 0xFFFFFFFF:
        metrics[(NEXT_HOP_NAME, 'next_hop="%s"' % ("%08x" % next_hop if next_hop else "none"))] = 1

    def number(value):
        return isinstance(value, (int, float)) and not isinstance(value, bool)

    # Sideband's battery sensor: [percent, charging, temperature]. RGNode
    # puts its chip's temperature there, in whole degrees; nodes before it
    # (and those that cannot read it) send nil.
    battery = sensors.get(SENSOR_BATTERY)
    if isinstance(battery, list) and len(battery) >= 1 and number(battery[0]):
        metrics[("rgnode_battery_percent", "")] = battery[0]
    if isinstance(battery, list) and len(battery) >= 3 and number(battery[2]):
        metrics[("rgnode_chip_temperature_celsius", "")] = battery[2]
    return metrics


def table_reply(fields):
    """A table's bytes from a message's fields, and what they answer: (kind, entries passed over). None for any other message."""
    if not isinstance(fields, dict) or fields.get(FIELD_CUSTOM_TYPE) not in (TABLE_TYPE, TABLE_TYPE.decode()):
        return None
    data = fields.get(FIELD_CUSTOM_DATA)
    if not isinstance(data, bytes) or len(data) < TABLE_HEADER.size or data[0] & ~REPLY_BIT not in TABLES.values() or not data[0] & REPLY_BIT:
        return None
    return data, (data[0] & ~REPLY_BIT, data[3])


def decode_table(data, at):
    """One reply's part of a table of radio neighbours. `at` is the time in the reply; the ages in it are counted back from there.
    Raises ValueError when it is not one."""
    if len(data) < TABLE_HEADER.size:
        raise ValueError("%d bytes is no table" % len(data))
    kind, kept, places, skipped, gave_way, kept_for = TABLE_HEADER.unpack_from(data)
    rest = data[TABLE_HEADER.size:]
    relayed = kind == TABLES["relayed"] | REPLY_BIT
    if not relayed and kind != TABLES["direct"] | REPLY_BIT:
        raise ValueError("kind %#x is no table" % kind)
    relays = []
    if relayed:
        if not rest or len(rest) < 1 + 16 * rest[0]:
            raise ValueError("the relays are cut short")
        relays = [rest[1 + 16 * i:17 + 16 * i].hex() for i in range(rest[0])]
        rest = rest[1 + 16 * len(relays):]
    layout = RELAYED_ENTRY if relayed else DIRECT_ENTRY
    entries = []
    while rest:
        if len(rest) < layout.size:
            raise ValueError("%d bytes left, an entry has %d" % (len(rest), layout.size))
        fields, rest = layout.unpack_from(rest), rest[layout.size:]
        entry = {"node": fields[0].hex()}
        if relayed:
            hops, which = fields[1:3]
            if which & 15 >= len(relays):
                raise ValueError("an entry's relay is not in the reply")
            entry.update({"relay": relays[which & 15], "hops": hops})
            fields, medium = fields[3:], which >> 4
        else:
            fields, medium = fields[2:], fields[1]
            entry["device"] = None
            if medium & ON_DEVICE:
                if len(rest) < 16:
                    raise ValueError("an entry's device is cut short")
                entry["device"], rest, medium = rest[:16].hex(), rest[16:], medium & ~ON_DEVICE
        entry["medium"] = MEDIA.get(medium, "medium %d" % medium)
        # A relayed frame was received from the relay: its signal is named so.
        prefix = "last_leg_" if relayed else ""
        entry[prefix + "rssi_dbm"] = None if fields[0] == RSSI_NONE else dict(zip(STATS, (-value for value in fields[0:4])))
        entry[prefix + "snr_db"] = None if fields[4] == SNR_NONE else dict(zip(STATS, (value * 0.25 for value in fields[4:8])))
        entry["samples"] = fields[8]
        entry["first_heard"] = at - int.from_bytes(fields[10], "big")
        entry["last_heard"] = at - int.from_bytes(fields[9], "big")
        entries.append(entry)
    return {"time": at, "kept_since": at - kept_for, "kept": kept, "places": places, "gave_way": int.from_bytes(gave_way, "big"),
            "skipped": skipped, "entries": entries}


def merge_tables(parts):
    """One table of the replies that carried it, asked for one after another. An entry heard again in
    between comes in two of them: the later one is kept."""
    entries = {}
    for part in parts:
        for entry in part["entries"]:
            entries[(entry["node"], entry.get("relay"), entry["medium"])] = entry
    table = dict(parts[-1], entries=sorted(entries.values(), key=lambda entry: -entry["last_heard"]))
    del table["skipped"]
    return table


def time_text(at):
    return datetime.datetime.fromtimestamp(round(at)).strftime("%Y-%m-%d %H:%M:%S")


def table_json(table):
    """A table as `neighbours --json` prints it: times in ISO 8601, in local time with its offset."""
    if table is None:
        return None
    def iso(at):
        return datetime.datetime.fromtimestamp(round(at)).astimezone().isoformat()
    return {"time": iso(table["time"]), "kept_since": iso(table["kept_since"]), "in_table": table["kept"], "sent": len(table["entries"]),
            "places": table["places"], "gave_way": table["gave_way"],
            "entries": [dict(entry, first_heard=iso(entry["first_heard"]), last_heard=iso(entry["last_heard"])) for entry in table["entries"]]}


def table_text(table, relayed):
    """A table for people."""
    lines = ["Heard %s: %d of the %d in the table, at %s. The table is kept since %s." % (
        "through a relay" if relayed else "directly", len(table["entries"]), table["kept"], time_text(table["time"]), time_text(table["kept_since"]))]
    if table["gave_way"]:
        lines.append("It is full (%d places): %d gave way to nodes heard later." % (table["places"], table["gave_way"]))
    if not table["entries"]:
        return "\n".join(lines)
    if relayed:
        lines.append("The signal is the relay's, received here: the last leg, not the signal of the node named.")
    columns = "  %-32s  %4s  %-6s  %28s  %24s  %7s  %-19s  %-19s  %s"
    head = [columns % ("", "", "", "SNR, dB".ljust(28), "RSSI, dBm".ljust(24), "", "", "", ""),
            columns % ("Node", "Hops" if relayed else "", "Medium", "   last    avg    low   high", "  last   avg   low  high", "Samples", "First heard", "Last heard", "" if relayed else "On the device")]
    def figures(values, form, width):
        return "".join(form % values[stat] for stat in STATS) if values else "none".rjust(width // 4).ljust(width)
    def row(entry):
        prefix = "last_leg_" if relayed else ""
        return columns % (entry["node"], entry.get("hops", ""), {"lora": "LoRa", "ble": "BLE"}.get(entry["medium"], entry["medium"]),
                          figures(entry[prefix + "snr_db"], "%+7.2f", 28), figures(entry[prefix + "rssi_dbm"], "%6d", 24),
                          "65535+" if entry["samples"] == 65535 else entry["samples"], time_text(entry["first_heard"]), time_text(entry["last_heard"]),
                          "" if relayed else entry["device"] or "-")
    if not relayed:
        return "\n".join(line.rstrip() for line in lines + head + [row(entry) for entry in table["entries"]])
    lines += head
    for relay in dict.fromkeys(entry["relay"] for entry in table["entries"]):
        lines += [" through %s" % relay] + [row(entry) for entry in table["entries"] if entry["relay"] == relay]
    return "\n".join(line.rstrip() for line in lines)


class Node:
    def __init__(self, name, address):
        self.name = name
        self.address = address
        self.metrics = {}
        self.up = None            # None until the first request is settled
        self.asked_at = None      # when the last request to it was made
        self.late = False         # its last answer came after the request was given up
        self.last_reply = None
        self.duration = None
        self.requests = 0
        self.answers = 0
        self.confirmed = 0        # requests it confirmed receiving (LXMF's delivery proof)
        self.confirmed_after = None   # seconds its last request took to be confirmed; None: not confirmed
        self.way = "packet"       # how its next request goes when the collector chooses ("auto")
        self.packet_answered = False  # whether it has answered a request in a packet since the collector started
        self.asked_over = "packet"    # how its last request went
        self.link_up = None       # whether the link of its last request came up; None: it went in a packet
        self.over_link = False    # whether its last answer came over a link
        self.identity = None      # its identity's hash, once its announce is known
        # The tables of radio neighbours it last sent, by name (TABLES). Set
        # whole, never changed: a scrape can come at any time.
        self.tables = {}
        self.table_reply = None   # when it last sent one
        self.tables_asked = None  # serve: when it was last asked for them


def parse_nodes(arguments):
    nodes = []
    for argument in arguments:
        name, equals, address = argument.partition("=")
        try:
            address_bytes = bytes.fromhex(address.strip("<>"))
        except ValueError:
            address_bytes = b""
        if not equals or not name or len(address_bytes) != 16:
            raise SystemExit("%r: a node is NAME=ADDRESS, the address 32 hex digits" % argument)
        if any(c in name for c in '"\\\n'):
            raise SystemExit("%r: a node's name cannot hold quotes, backslashes or line ends" % name)
        nodes.append(Node(name, address_bytes))
    if len({node.address for node in nodes}) != len(nodes) or len({node.name for node in nodes}) != len(nodes):
        raise SystemExit("a node is listed twice")
    return nodes


def load_last_answers(path, nodes, log=None, now=None):
    """Gives each Node the time of its last answer as save_last_answers() left it, by address. A missing or unreadable file changes nothing."""
    now = time.time() if now is None else now
    try:
        with open(path) as file:
            saved = json.load(file)
    except FileNotFoundError:
        return
    except (OSError, ValueError) as e:
        if log:
            log("%s: not read: %s" % (path, e))
        return
    for node in nodes:
        entry = saved.get(node.address.hex()) if isinstance(saved, dict) else None
        at = entry.get("last_reply") if isinstance(entry, dict) else None
        # A time ahead of the clock is not one this collector wrote.
        if isinstance(at, (int, float)) and not isinstance(at, bool) and 0 < at <= now + 60:
            node.last_reply = float(at)


def save_last_answers(path, nodes, log=None):
    """Writes when each Node last answered, by address, for the collector to find after a restart."""
    saved = {node.address.hex(): {"name": node.name, "last_reply": node.last_reply} for node in nodes if node.last_reply is not None}
    try:
        with open(path + ".tmp", "w") as file:
            json.dump(saved, file, indent=1, sort_keys=True)
            file.write("\n")
        os.replace(path + ".tmp", path)
    except OSError as e:
        if log:
            log("%s: not written: %s" % (path, e))


def exposition(nodes, stale_after=None, now=None):
    """The nodes' values in the Prometheus text format.

    What a node reported carries the time its answer arrived, in milliseconds:
    Prometheus then stores a reading once, at that time, however often it
    scrapes, and never takes an old reading for a new one. A reading is given
    out until the node leaves a request unanswered, or is older than
    stale_after seconds. What the collector counts itself (rgnode_up, the
    time of the last answer, requests and answers) carries no time: it is
    current at every scrape."""
    now = time.time() if now is None else now
    families = {}

    def add(name, kind, text, labels, value, at=None):
        families.setdefault(name, (kind, text, []))[2].append((labels, value, at))

    helps = {name: (kind, text) for number, name, labels, kind, scale, text in TABLE}
    helps.update({name: ("gauge", text) for bit, name, text in STATE_BITS})
    helps["rgnode_info"] = ("gauge", INFO_HELP)
    helps[NEXT_HOP_NAME] = ("gauge", NEXT_HOP_HELP)
    helps.update({name: (kind, text) for name, kind, text in COLLECTOR_METRICS + NEIGHBOUR_METRICS})

    for node in nodes:
        label = 'node="%s"' % node.name
        fresh = bool(node.up) and node.last_reply is not None and (stale_after is None or now - node.last_reply <= stale_after)
        if fresh:
            at = int(round(node.last_reply * 1000))
            for (name, labels), value in node.metrics.items():
                add(name, *helps[name], label + ("," + labels if labels else ""), value, at)
            add("rgnode_telemetry_reply_duration_seconds", *helps["rgnode_telemetry_reply_duration_seconds"], label, node.duration, at)
        if node.up is not None:
            add("rgnode_up", *helps["rgnode_up"], label, 1 if node.up else 0)
        if node.last_reply is not None:
            add("rgnode_telemetry_last_reply_timestamp_seconds", *helps["rgnode_telemetry_last_reply_timestamp_seconds"], label, node.last_reply)
        add("rgnode_telemetry_requests_total", *helps["rgnode_telemetry_requests_total"], label, node.requests)
        add("rgnode_telemetry_answers_total", *helps["rgnode_telemetry_answers_total"], label, node.answers)
        add("rgnode_telemetry_confirmed_total", *helps["rgnode_telemetry_confirmed_total"], label, node.confirmed)
        if node.last_reply is not None:
            add("rgnode_telemetry_reply_over_link", *helps["rgnode_telemetry_reply_over_link"], label, 1 if node.over_link else 0)
        for which, table in node.tables.items():
            if stale_after is not None and now - table["time"] > stale_after:
                continue
            at = int(round(table["time"] * 1000))
            def put(name, labels, value):
                add(name, *helps[name], label + "," + labels, value, at)
            put("rgnode_radio_nodes", 'table="%s"' % which, table["kept"])
            put("rgnode_radio_nodes_gave_way_total", 'table="%s"' % which, table["gave_way"])
            put("rgnode_radio_nodes_since_timestamp_seconds", 'table="%s"' % which, int(round(table["kept_since"])))
            for entry in table["entries"]:
                if which == "relayed":
                    name, leg = "rgnode_relayed_", "last_leg_"
                    this = 'origin="%s",relay="%s",medium="%s"' % (entry["node"], entry["relay"], entry["medium"])
                    put(name + "hops", this, entry["hops"])
                else:
                    name, leg = "rgnode_neighbour_", ""
                    this = 'neighbour="%s",medium="%s"' % (entry["node"], entry["medium"])
                    if entry["device"]:
                        put(name + "device_info", this + ',device="%s"' % entry["device"], 1)
                for figure in ("rssi_dbm", "snr_db"):
                    for stat, value in (entry[leg + figure] or {}).items():
                        put(name + leg + figure, this + ',stat="%s"' % stat, value)
                put(name + "samples_total", this, entry["samples"])
                put(name + "first_heard_timestamp_seconds", this, int(round(entry["first_heard"])))
                put(name + "last_heard_timestamp_seconds", this, int(round(entry["last_heard"])))

    lines = []
    for name in sorted(families):
        kind, text, samples = families[name]
        lines.append("# HELP %s %s" % (name, text))
        lines.append("# TYPE %s %s" % (name, kind))
        for labels, value, at in samples:
            lines.append("%s{%s} %s%s" % (name, labels, ("%.6f" % value).rstrip("0").rstrip(".") if isinstance(value, float) else value,
                                          "" if at is None else " %d" % at))
    return "\n".join(lines) + "\n"


class Collector:
    """An LXMF address that asks nodes for telemetry and takes their replies."""

    def __init__(self, storage, rns_config=None, name="RGNode telemetry collector", log=None, reticulum=None, delivery="auto"):
        import LXMF
        import RNS
        self.LXMF = LXMF
        self.RNS = RNS
        self.log = log or (lambda text: None)
        self.delivery = delivery
        os.makedirs(storage, exist_ok=True)
        # A program that has started Reticulum itself hands it over.
        self.reticulum = reticulum or RNS.Reticulum(rns_config)

        identity_path = os.path.join(storage, "identity")
        if os.path.isfile(identity_path):
            self.identity = RNS.Identity.from_file(identity_path)
        else:
            self.identity = RNS.Identity()
            self.identity.to_file(identity_path)

        self.router = LXMF.LXMRouter(identity=self.identity, storagepath=os.path.join(storage, "lxmf"))
        # No stamp is asked of those who write to the collector: a node makes none.
        self.destination = self.router.register_delivery_identity(self.identity, display_name=name, stamp_cost=None)
        self.router.register_delivery_callback(self._delivered)
        self.address = self.destination.hash
        self.lock = threading.Lock()
        # What waits for an answer. Telemetry: node address -> [event, its
        # bytes or None]. A table: (node address, what table_reply() says it
        # answers) -> [event, (its bytes, the time in the reply) or None].
        self.waiting = {}
        # Called with (address, telemetry) for a reply that comes when no
        # request waits for it; True when it was taken.
        self.late = None
        self.announced_at = 0

    def announce(self):
        """The nodes learn the collector's key, and the path to it, from its announce."""
        self.router.announce(self.address)
        self.announced_at = time.time()

    def announce_if_due(self, sooner=False):
        """Announces when the last announce is old enough. True when it did."""
        if not announce_due(time.time(), self.announced_at, sooner):
            return False
        self.announce()
        return True

    def _delivered(self, message):
        # A reply counts only when LXMF validated its signature, it comes
        # from a node that was asked, and it holds what was asked for.
        if not message.signature_validated:
            self.log("a message from %s whose signature LXMF could not validate: ignored" % message.source_hash.hex())
            return
        telemetry = (message.fields or {}).get(FIELD_TELEMETRY)
        with self.lock:
            table = None if isinstance(telemetry, bytes) else table_reply(message.fields)
            waiting = self.waiting.get((message.source_hash, table[1]) if table else message.source_hash) \
                if table or isinstance(telemetry, bytes) else None
            if waiting is not None:
                waiting[1] = (table[0], message.timestamp) if table else telemetry
                waiting[0].set()
                return
        # A reply can take minutes over a slow way and come after its
        # request was given up: whoever asks in rounds takes it then.
        if isinstance(telemetry, bytes) and self.late is not None and self.late(message.source_hash, telemetry):
            return
        self.log("a message from %s that answers no request: ignored" % message.source_hash.hex())

    def request(self, address, timeout=120, confirmed=None, over="packet", link_up=None, table=None):
        """Asks the node at `address` for its telemetry. Returns the telemetry's bytes, or None when no reply came in `timeout` seconds.

        With `table`, a pair of a table's kind (TABLES) and how many of its
        entries to pass over, it asks for that instead, and returns the
        reply's bytes and the time in it.

        `confirmed`, when given, is called once the node confirms that the
        request arrived: with LXMF's delivery proof, which comes back the way
        the request went and needs no route of the node's to the collector.
        It is called on another thread, and can be after request() has
        returned. Reticulum waits for the proof of each copy LXMF sends for
        some seconds a hop only: a later one is not seen.

        `over` is "packet", or "link" for a request over a link to the node,
        answered on the link; `link_up`, when given, is then called with
        whether the link came up."""
        LXMF, RNS = self.LXMF, self.RNS
        deadline = time.time() + timeout

        # The node's key comes with its announce, and so does the path to it:
        # ask for the announce when either is missing, before the request is
        # handed to LXMF. LXMF sends its first copy with or without a path and
        # gives up after a few; left to itself it spends them finding the path.
        asked_at = 0
        while RNS.Identity.recall(address) is None or not RNS.Transport.has_path(address):
            if time.time() > deadline:
                self.log("%s: %s" % (address.hex(), "its announce did not come" if RNS.Identity.recall(address) is None else "no path to it came"))
                return None
            if time.time() - asked_at >= PATH_REQUEST_EVERY:
                RNS.Transport.request_path(address)
                asked_at = time.time()
            time.sleep(0.2)

        node = RNS.Destination(RNS.Identity.recall(address), RNS.Destination.OUT, RNS.Destination.SINGLE, "lxmf", "delivery")
        fields = {FIELD_COMMANDS: [{COMMAND_TELEMETRY_REQUEST: [time.time(), False]}]}
        key = address
        if table is not None:
            fields = {FIELD_CUSTOM_TYPE: TABLE_TYPE, FIELD_CUSTOM_DATA: bytes(table)}
            key = (address, tuple(table))
        if over == "link":
            return self._request_on_link(key, node, fields, deadline, confirmed, link_up)
        message = LXMF.LXMessage(node, self.destination, "", fields=fields, desired_method=LXMF.LXMessage.OPPORTUNISTIC)
        if confirmed is not None:
            message.register_delivery_callback(lambda message: confirmed())

        waiting = [threading.Event(), None]
        with self.lock:
            self.waiting[key] = waiting
        try:
            self.router.handle_outbound(message)
            waiting[0].wait(max(0, deadline - time.time()))
        finally:
            with self.lock:
                self.waiting.pop(key, None)
            if waiting[1] is None:
                # Stop LXMF sending it again after we have stopped listening.
                try:
                    self.router.cancel_outbound(message.message_id)
                except Exception:
                    pass
        return waiting[1]

    def _request_on_link(self, key, node, fields, deadline, confirmed, link_up):
        """The request as LXMF's direct delivery has it: over a Reticulum link to the node's
        LXMF address, in one packet. The collector shows on the link who it is (Reticulum's
        link identification, which LXMF does too) before it asks, so the node can check the
        request's signature without the collector's announce, and answers on the link: what
        goes over a link follows the trail the link's request left, both ways, and the node
        needs no route to the collector. The link is closed when the request is done with."""
        LXMF, RNS = self.LXMF, self.RNS
        settled = threading.Event()
        link = RNS.Link(node, established_callback=lambda link: settled.set(), closed_callback=lambda link: settled.set())
        waiting = [threading.Event(), None]
        try:
            # Reticulum gives a link request some seconds a hop, then closes the link itself.
            settled.wait(max(0, deadline - time.time()))
            up = link.status == RNS.Link.ACTIVE
            if link_up is not None:
                link_up(up)
            if not up:
                return None
            link.set_packet_callback(self._from_link)
            link.identify(self.identity)
            message = LXMF.LXMessage(node, self.destination, "", fields=fields, desired_method=LXMF.LXMessage.DIRECT)
            message.defer_stamp = False
            message.pack()
            if message.representation != LXMF.LXMessage.PACKET:
                return None
            with self.lock:
                self.waiting[key] = waiting
            receipt = RNS.Packet(link, message.packed).send()
            if receipt and confirmed is not None:
                receipt.set_delivery_callback(lambda receipt: confirmed())
            waiting[0].wait(max(0, deadline - time.time()))
        finally:
            with self.lock:
                if self.waiting.get(key) is waiting:
                    self.waiting.pop(key, None)
            link.teardown()
        return waiting[1]

    def _from_link(self, data, packet):
        # What comes over a link the collector set up: an LXMF message, with
        # the address it is for in front. LXMF reads it and checks its
        # signature against the sender's announce.
        packet.prove()
        try:
            message = self.LXMF.LXMessage.unpack_from_bytes(data)
        except Exception as e:
            self.log("something over a link that is no LXMF message: ignored (%s)" % e)
            return
        if message.destination_hash != self.address:
            self.log("a message over a link for somebody else: ignored")
            return
        self._delivered(message)

    def pull(self, node, timeout=120):
        """Asks a Node and records what came of it. True when it answered with telemetry the table can read."""
        started = time.time()
        node.requests += 1
        node.confirmed_after = None
        over = node.way if self.delivery == "auto" else self.delivery
        node.asked_over = over
        node.link_up = None
        this = {"open": True, "answered": False}

        def link_up(up):
            node.link_up = up

        def confirmed():
            # Counted whenever it comes. It is the request's time while the
            # request waits for its answer; after a request was given up it
            # is said on its own.
            after = time.time() - started
            with self.lock:
                node.confirmed += 1
                late = not this["open"] and not this["answered"]
                if this["open"]:
                    node.confirmed_after = after
            if late:
                self.log("%s: confirmed a request late, %.0f s after it" % (node.name, after))

        telemetry = self.request(node.address, timeout, confirmed, over, link_up)
        left = timeout - (time.time() - started)
        if telemetry is None and self.delivery == "auto" and over == "link" and node.link_up is False and left >= 1:
            # No link came up: firmware up to 2.0.5 takes none. The same
            # request goes in a packet, in what is left of its time.
            over = node.asked_over = "packet"
            telemetry = self.request(node.address, left, confirmed, over)
        answered = telemetry is not None and take_reply(node, telemetry, started, self.log)
        with self.lock:
            this["open"], this["answered"] = False, answered
        if answered:
            node.over_link = over == "link"
            node.packet_answered = node.packet_answered or over == "packet"
        else:
            node.up = False
        # Left to choose, the collector asks a node the way it last answered,
        # and over a link after a request in a packet it left unanswered.
        # After one over a link, in a packet again only for a node that has
        # answered a packet: one that never has (it acknowledges, and its
        # replies find no way back) would lose every request after a lost one.
        if answered:
            node.way = over
        elif over == "packet":
            node.way = "link"
        else:
            node.way = "packet" if node.packet_answered else "link"
        return answered

    def pull_table(self, node, which, skip=0, timeout=120):
        """Asks a Node for a table of radio neighbours (TABLES), from entry `skip` on, the way its telemetry goes.
        Returns that part of it (decode_table()), or None.

        What came of it changes nothing of how its telemetry is asked for,
        and is not in the counts of requests and answers."""
        import RNS
        started = time.time()
        up = []
        table = (TABLES[which], skip)
        over = node.way if self.delivery == "auto" else self.delivery
        reply = self.request(node.address, timeout, None, over, up.append, table)
        left = timeout - (time.time() - started)
        if reply is None and self.delivery == "auto" and up == [False] and left >= 1:
            reply = self.request(node.address, left, None, "packet", None, table)
        identity = RNS.Identity.recall(node.address)
        if identity is not None:
            node.identity = identity.hash.hex()
        if reply is None:
            return None
        node.table_reply = time.time()
        try:
            return decode_table(*reply)
        except ValueError as e:
            self.log("%s: its reply is no table of neighbours: %s" % (node.name, e))
            return None


def keep_settings(previous, metrics):
    """A reply's metrics, with the LoRa settings of the last reply that had
    them when this one has none. The node leaves its settings out of a reply
    when they are as it last sent them (GROUPS), so they still hold, and are
    given out with each new reply's time. After a restart of the node (its
    uptime went back, or its count of starts changed) none are kept: the
    node sends them in its first reply. The counters a reply leaves out are
    not kept: a count is as of the reply that carried it."""
    uptime, boots = ("rgnode_uptime_seconds", ""), ("rgnode_boots_total", "")
    if (uptime in previous and uptime in metrics and metrics[uptime] < previous[uptime]) \
            or (boots in previous and boots in metrics and metrics[boots] != previous[boots]):
        return metrics
    settings = [(name, labels) for number, name, labels, kind, scale, text in TABLE if GROUPS.get(number) == "settings"]
    if any(key in metrics for key in settings):
        return metrics
    kept = dict(metrics)
    kept.update({key: previous[key] for key in settings if key in previous})
    return kept


def take_reply(node, telemetry, asked_at, log, now=None):
    """Makes a reply's telemetry the Node's reading. False when the table cannot read it."""
    try:
        metrics = decode(telemetry)
    except Exception as e:
        # Whatever a reply holds, one node's answer must not stop the
        # collector (a TypeError from a malformed reply did).
        log("%s: its reply is not telemetry: %s" % (node.name, e))
        return False
    node.metrics = keep_settings(node.metrics, metrics)
    node.up = True
    node.answers += 1
    node.last_reply = time.time() if now is None else now
    node.duration = node.last_reply - asked_at
    return True


def fetch_table(collector, node, which, timeout, everything=False, tries=1, until=None, clock=time.time, sleep=time.sleep):
    """Asks a Node for a table of radio neighbours and keeps it in node.tables. True when it came.

    One reply carries the entries heard last. With `everything` the rest is
    asked for too. Each request waits until TABLE_AFTER after the node's last
    reply, and is sent up to `tries` times; none is sent that could still
    wait for its answer TABLE_AFTER before `until`."""
    parts, skip, left = [], 0, tries
    while True:
        last = max(node.last_reply or 0, node.table_reply or 0)
        wait = max(0, last + TABLE_AFTER - clock()) if last else 0
        if until is not None and clock() + wait + timeout + TABLE_AFTER > until:
            collector.log("%s: no time left in this round to ask whom it hears" % node.name)
            break
        if wait:
            sleep(wait)
        part = collector.pull_table(node, which, skip, timeout)
        if part is None:
            left -= 1
            if left <= 0:
                break
            # It may have answered, and the answer got lost: its minute first.
            sleep(TABLE_AFTER)
            continue
        left = tries
        parts.append(part)
        skip += len(part["entries"])
        if not everything or not part["entries"] or skip >= part["kept"]:
            break
    tables = {name: table for name, table in node.tables.items() if name != which}
    if parts:
        tables[which] = merge_tables(parts)
    node.tables = tables
    return bool(parts)


def outcome_text(node, answered):
    """What came of a node's last request, for the log."""
    on_link = getattr(node, "asked_over", "packet") == "link"
    no_link = getattr(node, "link_up", None) is False
    if on_link and no_link and not answered:
        return "no answer: the link to it did not come up"
    # Left to choose, the collector sent it in a packet after all.
    fell_back = " (no link to it came up)" if no_link else ""
    if answered:
        return "answered in %.1f s%s%s" % (node.duration, " over a link" if on_link else "", fell_back)
    way = " over a link" if on_link else ""
    if node.confirmed_after is None:
        return "no answer%s, request not confirmed%s" % (way, fell_back)
    return "no answer%s, request confirmed after %.1f s%s" % (way, node.confirmed_after, fell_back)


def announce_due(now, announced_at, sooner=False):
    """Whether the collector is to announce: every ANNOUNCE_INTERVAL, or, with
    `sooner`, ANNOUNCE_SOONER_INTERVAL after its last announce."""
    return now - announced_at >= (ANNOUNCE_SOONER_INTERVAL if sooner else ANNOUNCE_INTERVAL)


def rounds(collector, nodes, interval, timeout, retry_after=(), state_path=None, clock=time.time, sleep=time.sleep, count=None,
           neighbours_every=None):
    """Asks every node once an interval, for ever or `count` times.

    A node that left its request unanswered is asked again in the same round,
    after each of retry_after's waits in turn, as long as that leaves the
    next round alone: a request lost to a path that was not there yet, or to
    a node that had just started, then costs minutes and not a whole
    interval. When a node answers, the time is written to state_path.

    When a node that had been answering leaves every request of a round
    unanswered, the collector's next announce comes sooner, once
    (announce_due()): a node that was moved, or whose neighbour is gone, may
    still get the requests and send its answers along a route that no longer
    works, and it takes a new route from an announce it has not heard before.

    A reply that comes after its request was given up (minutes late, over a
    slow way) is a reading all the same, with the time from the node's last
    request as its answer time. It is given out until the node's next
    request ends unanswered, and that request is not a node that stopped
    answering: no announce comes sooner for it.

    With neighbours_every, a node that answered is asked for its tables of
    radio neighbours too, once in that many seconds: one reply of each, the
    entries heard last, after its telemetry and only while that leaves the
    next round's request its own minute."""
    lost = set()    # nodes that stopped answering, with no announce since
    by_address = {node.address: node for node in nodes}
    settling = threading.Lock()     # a late reply comes on a thread of its own

    def settled(node, answered, answering):
        with settling:
            if answered and state_path:
                save_last_answers(state_path, nodes, collector.log)
            if answered:
                lost.discard(node.name)
            elif answering:
                lost.add(node.name)

    def ask(node, request):
        answering = node.up and not node.late
        node.asked_at = clock()
        answered = collector.pull(node, timeout)
        node.late = False
        collector.log("%s: %s%s" % (node.name, outcome_text(node, answered), "" if request == 1 else " (request %d of this round)" % request))
        settled(node, answered, answering)
        return answered

    def late(address, telemetry):
        node = by_address.get(address)
        if node is None or node.asked_at is None or not take_reply(node, telemetry, node.asked_at, collector.log, clock()):
            return False
        node.late = True
        collector.log("%s: answered late, %.0f s after the request" % (node.name, node.duration))
        settled(node, True, True)
        return True

    collector.late = late

    done = 0
    while count is None or done < count:
        if collector.announce_if_due(sooner=bool(lost)):
            if lost:
                collector.log("announced sooner: %s stopped answering" % ", ".join(sorted(lost)))
            lost.clear()
        started = clock()
        unanswered = [node for node in nodes if not ask(node, 1)]
        for retry, wait in enumerate(retry_after):
            # Each node still open may take its whole timeout.
            if not unanswered or clock() + wait + timeout * len(unanswered) > started + interval:
                break
            sleep(wait)
            unanswered = [node for node in unanswered if not ask(node, retry + 2)]
        # Half an interval early counts as due: rounds do not start to the second.
        due = [node for node in nodes if neighbours_every and node.up
               and (node.tables_asked is None or clock() - node.tables_asked >= neighbours_every - interval / 2)]
        for which in TABLES:
            for node in list(due):
                node.tables_asked = clock()
                if fetch_table(collector, node, which, timeout, until=started + interval, clock=clock, sleep=sleep):
                    collector.log("%s: %d nodes heard %s" % (node.name, node.tables[which]["kept"], "directly" if which == "direct" else "through relays"))
                else:
                    collector.log("%s: did not say whom it hears (are its radio neighbours turned on?)" % node.name)
                    due.remove(node)
        sleep(max(1, started + interval - clock()))
        done += 1


def serve(collector, nodes, listen, interval, timeout, stale_after, retry_after=(), state_path=None, neighbours_every=None):
    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path.split("?")[0] != "/metrics":
                self.send_error(404)
                return
            body = exposition(nodes, stale_after).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/plain; version=0.0.4; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *args):
            pass

    host, _, port = listen.rpartition(":")
    server = http.server.ThreadingHTTPServer((host or "127.0.0.1", int(port)), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    collector.log("serving http://%s:%d/metrics" % server.server_address[:2])

    if state_path:
        load_last_answers(state_path, nodes, collector.log)
    rounds(collector, nodes, interval, timeout, retry_after, state_path, neighbours_every=neighbours_every)


def default_storage(log):
    """~/.rgnode-telemetry; a ~/.rtnode-telemetry from before the rename is moved there, keeping the address."""
    storage = os.path.expanduser("~/.rgnode-telemetry")
    old = os.path.expanduser("~/.rtnode-telemetry")
    if not os.path.exists(storage) and os.path.isdir(old):
        os.rename(old, storage)
        log("moved %s to %s (the collector's identity, so its address stays)" % (old, storage))
    return storage


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("address", "pull", "serve", "neighbours", "table"))
    parser.add_argument("nodes", nargs="*", metavar="NAME=ADDRESS")
    parser.add_argument("--storage", default=None, help="where the collector keeps its identity (default ~/.rgnode-telemetry)")
    parser.add_argument("--rns-config", default=None, help="Reticulum's configuration directory (default: Reticulum's own default)")
    parser.add_argument("--timeout", type=float, default=120, help="seconds to wait for a node's reply (default 120)")
    parser.add_argument("--interval", type=float, default=1800, help="serve: seconds between rounds of requests (default 1800)")
    parser.add_argument("--listen", default="127.0.0.1:9469", help="serve: address and port of /metrics (default 127.0.0.1:9469)")
    parser.add_argument("--stale-after", type=float, default=None,
                        help="serve: seconds after which a node's last reading is no longer given out, also while its next request "
                             "is still open (default: one and a half intervals, 50 minutes at most)")
    parser.add_argument("--retry-after", default=",".join("%d" % wait for wait in RETRY_AFTER), metavar="SECONDS[,SECONDS...]",
                        help="serve: how long to wait before asking again a node that left a request unanswered, one wait a retry, "
                             "within the round (default %(default)s; 'none' for no retries)")
    parser.add_argument("--delivery", choices=DELIVERIES, default="auto",
                        help="how a request goes to a node: in a 'packet' of its own; over a 'link' to the node, answered on the "
                             "link, which needs no route from the node back to the collector (firmware after 2.0.5); or 'auto' "
                             "(default): the way the node last answered, a link after a packet it left unanswered, and a packet again only for "
                             "a node that has answered one")
    parser.add_argument("--neighbours", type=float, default=None, metavar="SECONDS",
                        help="serve: also ask each node whom it hears by radio, once in this many seconds, and give out series for each "
                             "of them (default: not at all)")
    parser.add_argument("--json", action="store_true", help="neighbours: print JSON, with every value")
    parser.add_argument("--first", action="store_true",
                        help="neighbours: one reply of each table, those heard last, and not the rest, which takes a minute a reply")
    parser.add_argument("--markdown", action="store_true", help="table: as the Markdown table in TELEMETRY.md")
    arguments = parser.parse_args()

    if arguments.command == "table":
        print("\n".join(table_markdown() if arguments.markdown else table_lines()))
        return 0

    def log(text):
        print(time.strftime("%H:%M:%S ") + text, file=sys.stderr, flush=True)

    if arguments.storage is None:
        arguments.storage = default_storage(log)
    collector = Collector(arguments.storage, arguments.rns_config, log=log, delivery=arguments.delivery)
    if arguments.command == "address":
        print(collector.address.hex())
        return 0

    nodes = parse_nodes(arguments.nodes)
    if not nodes:
        parser.error("%s needs at least one NAME=ADDRESS" % arguments.command)
    if arguments.interval < 60:
        parser.error("--interval is at least 60: a node answers a requester once a minute")
    try:
        retry_after = [] if arguments.retry_after.strip().lower() in ("", "none") else [float(wait) for wait in arguments.retry_after.split(",")]
    except ValueError:
        parser.error("--retry-after is a list of seconds, or 'none'")
    if arguments.neighbours is not None and arguments.neighbours < arguments.interval:
        parser.error("--neighbours is at least --interval: a node is asked once a round at most")
    if any(wait < 60 for wait in retry_after):
        parser.error("--retry-after: each wait is at least 60, a node answers a requester once a minute")
    collector.announce()

    if arguments.command == "pull":
        answered = [collector.pull(node, arguments.timeout) for node in nodes]
        print(exposition(nodes), end="")
        return 0 if all(answered) else 1

    if arguments.command == "neighbours":
        answered = list(nodes)
        for which in TABLES:
            for node in list(answered):
                if not fetch_table(collector, node, which, arguments.timeout, everything=not arguments.first, tries=2):
                    log("%s: no answer; its telemetry and \"Radio neighbours\" must be on, and this collector listed" % node.name)
                    answered.remove(node)
        if arguments.json:
            print(json.dumps({node.name: {"address": node.address.hex(), "identity": node.identity,
                                          **{which: table_json(node.tables.get(which)) for which in TABLES}} for node in nodes}, indent=1))
        else:
            for node in nodes:
                print("%s: address %s, identity %s" % (node.name, node.address.hex(), node.identity or "not known"))
                for which, table in node.tables.items():
                    print(table_text(table, which == "relayed"))
                print()
        return 0 if len(answered) == len(nodes) else 1

    stale_after = arguments.stale_after if arguments.stale_after is not None else min(1.5 * arguments.interval, 3000)
    serve(collector, nodes, arguments.listen, arguments.interval, arguments.timeout, stale_after,
          retry_after, os.path.join(arguments.storage, STATE_FILE), arguments.neighbours)


if __name__ == "__main__":
    sys.exit(main())
