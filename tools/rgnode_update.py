#!/usr/bin/env python3
"""Sends a firmware update to an RGNode over LXMF, and starts it.

    rgnode_update.py address                     this updater's LXMF address, for the nodes' setup pages
    rgnode_update.py info NODE                   what the node runs: board, image, sequence number
    rgnode_update.py status NODE                 where the node is with an update
    rgnode_update.py send BUNDLE NODE            send a bundle, or the rest of it, until the node has built the image
    rgnode_update.py activate BUNDLE NODE        start the image on trial, wait for the node to come back, confirm it
    rgnode_update.py confirm BUNDLE NODE         confirm an image that is on trial
    rgnode_update.py update BUNDLE NODE          all of it in one run: send, activate, confirm (see below)
    rgnode_update.py cancel BUNDLE NODE          drop the update; on trial: go back to the old image now

    rgnode_update.py settings NODE [NAME ...]    the node's settings, all or the ones named
    rgnode_update.py set NODE NAME=VALUE ...     change settings: the node restarts with them on trial, and
                                                 they are confirmed once it answers; if it does not, the
                                                 node puts the old ones back by itself
    rgnode_update.py confirm-settings NODE       keep the settings that are on trial
    rgnode_update.py cancel-settings NODE        on trial: go back to the old settings now
    rgnode_update.py reboot NODE                 restart the node

NODE is the node's LXMF address (its telemetry address, on its setup page).
BUNDLE is a file made by rgnode_bundle.py. A node takes updates only from the
LXMF addresses listed in its setup page ("Firmware updates"), so the first
step is `address`, and entering what it prints on each node, with the public
key of the release key that signs the bundles.

Everything can be interrupted and run again: the node says how far it is,
and `send` goes on from there. Over LoRa, give the radio's settings and the
share of airtime the update may take, for the node's gateway to keep to:

    rgnode_update.py send v2.1.0.rgfw <address> --sf 8 --bw 250 --airtime 5

A node far off, reached at some hours only, or one that acknowledges and
does not answer, is better updated in one run that says little:

    rgnode_update.py update v2.1.0.rgfw <address> --announce once --hours 22-6 --gates <directory> --trial 1440

`update` is send, activate and confirm in one run of the updater, so that it
announces itself once at most. --hours keeps it to the hours of the day (UTC)
in which the node is reached. With --gates it waits for a file called ask,
send and activate in that directory before the first message to the node,
before the update is offered and before it is started.

Needs the `rns` and `lxmf` Python packages, and a Reticulum that reaches the
node: a running rnsd is used if there is one, else the interfaces in
--rns-config. The updater keeps its identity in --storage (default
~/.rgnode-update). Lose that directory and the updater has a new address, to
be entered on every node again.

FIRMWARE_UPDATE.md in the RGNode repository describes all of it.
"""

import argparse
import getpass
import hashlib
import math
import os
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rgnode_bundle  # noqa: E402

# ─── The messages, as FwBundle.h in the firmware has them ───────────────────
FIELD_CUSTOM_TYPE = 0xFB
FIELD_CUSTOM_DATA = 0xFC
CUSTOM_TYPE = b"rgfw"
OFFER, DATA, STATUS_REQUEST, ACTIVATE, CONFIRM, CANCEL, INFO_REQUEST = 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07
SETTINGS_REQUEST, SETTINGS_SET, SETTINGS_CONFIRM, SETTINGS_CANCEL, REBOOT = 0x08, 0x09, 0x0A, 0x0B, 0x0C
STATUS, INFO, SETTINGS = 0x10, 0x11, 0x12
REPORT = 0x80
CUSTOM_DATA_MAX = 275
PIECE_SIZE = rgnode_bundle.PIECE_SIZE
BLOCK_SIZE = rgnode_bundle.BLOCK_SIZE
PIECES_PER_BLOCK = BLOCK_SIZE // PIECE_SIZE
NO_BLOCK = 0xFFFF

IDLE, OFFERED, CHECKING, RECEIVING, BUILDING, READY, RESTARTING, TRIAL, FAILED, SETTINGS_RESTARTING, SETTINGS_TRIAL = range(11)
STATES = ["idle", "offered", "checking", "receiving", "building", "ready", "restarting", "on trial", "failed",
          "new settings stored, restarting", "new settings on trial"]
REASONS = [
    "", "not a manifest", "signed by a key the node was not given", "bad signature", "a format the node does not know",
    "for another board", "sequence number not higher than the node's", "not the base image the node runs",
    "too large for the node", "a block did not match its hash", "the image could not be built, or is not the one named",
    "battery low", "not ready to be started", "not the update the node has", "the flash did not take a write",
    "busy: restarting or on trial", "out of memory", "the self-test failed",
    "an old ticket: the command was not taken",
    "a setting the node does not have, or a value it does not take",
]
UNKNOWN_UPDATE = 13
BUSY = 15
OLD_TICKET = 18
BAD_SETTING = 19
FLAG_FELL_BACK, FLAG_SELF_TEST, FLAG_CHARGING, FLAG_SETTINGS_REVERTED = 0x01, 0x02, 0x04, 0x08

# ─── The settings, as NodeSettings.h in the firmware has them ───────────────
# Number, name, type, lowest, highest (a text's: its longest), and how the
# value is written here: "" as it is, "percent" for tenths of a percent.
# tests/native/settings_table.py compares this with the firmware's.
NOT_HERE = 0xFF


def _backbone(slot):
    base = 0x10 + 3 * slot
    return [(base, "backbone%d" % slot, "flag", 0, 1, ""),
            (base + 1, "backbone%d_host" % slot, "text", 0, 63, ""),
            (base + 2, "backbone%d_port" % slot, "number16", 1, 65535, "")]


SETTINGS_TABLE = [
    (0x01, "name", "text", 0, 32, ""),
    (0x02, "wifi", "flag", 0, 1, ""),
    (0x03, "wifi_ssid", "text", 0, 32, ""),
    (0x04, "wifi_password", "secret", 0, 32, ""),
    (0x05, "ethernet", "flag", 0, 1, ""),
    (0x06, "bluetooth", "flag", 0, 1, ""),
] + _backbone(0) + _backbone(1) + _backbone(2) + _backbone(3) + [
    (0x20, "tcp_server", "flag", 0, 1, ""),
    (0x21, "tcp_server_port", "number16", 1, 65535, ""),
    (0x22, "mdns", "flag", 0, 1, ""),
    (0x23, "mdns_hostname", "text", 0, 32, ""),
    (0x24, "probe", "flag", 0, 1, ""),
    (0x30, "lora_frequency_hz", "number32", 137000000, 1020000000, ""),
    (0x31, "lora_bandwidth_hz", "number32", 7800, 500000, ""),
    (0x32, "lora_spreading_factor", "number8", 5, 12, ""),
    (0x33, "lora_coding_rate", "number8", 5, 8, ""),
    (0x34, "lora_tx_power_dbm", "number8", 2, 30, ""),
    (0x35, "airtime_limit_15s_percent", "number8", 0, 250, "percent"),
    (0x36, "airtime_limit_1h_percent", "number8", 0, 250, "percent"),
    (0x37, "transit_limit_1h_percent", "number8", 0, 250, "percent"),
    (0x38, "lora_announces", "number8", 0, 2, ""),
    (0x40, "ifac", "flag", 0, 1, ""),
    (0x41, "ifac_name", "text", 0, 32, ""),
    (0x42, "ifac_passphrase", "secret", 0, 32, ""),
    (0x50, "advert", "flag", 0, 1, ""),
    (0x51, "advert_latitude", "degrees", 0, 90000000, ""),
    (0x52, "advert_longitude", "degrees", 0, 180000000, ""),
    (0x53, "advert_jitter", "flag", 0, 1, ""),
    (0x54, "advert_ifac", "flag", 0, 1, ""),
    (0x60, "telemetry", "flag", 0, 1, ""),
    (0x61, "telemetry_announce_hours", "number8", 0, 24, ""),
    (0x62, "telemetry_requester0", "address", 0, 0, ""),
    (0x63, "telemetry_requester1", "address", 0, 0, ""),
    (0x64, "telemetry_requester2", "address", 0, 0, ""),
    (0x65, "telemetry_requester3", "address", 0, 0, ""),
    (0x66, "telemetry_neighbours", "flag", 0, 1, ""),
    (0x70, "display_blank_minutes", "number8", 0, 255, ""),
    (0x71, "display_rotation", "number8", 0, 3, ""),
    (0x78, "battery_guard", "flag", 0, 1, ""),
    (0x79, "battery_guard_sleep_mv", "number16", 2500, 4500, ""),
    (0x7A, "battery_guard_wake_mv", "number16", 2500, 4500, ""),
    (0x7B, "battery_guard_check_minutes", "number16", 1, 999, ""),
]
SETTING_BY_NAME = {row[1]: row for row in SETTINGS_TABLE}
SETTING_BY_NUMBER = {row[0]: row for row in SETTINGS_TABLE}
NUMBER_WIDTH = {"number8": 1, "number16": 2, "number32": 4}
FLAG_WORDS = {"on": 1, "yes": 1, "true": 1, "1": 1, "off": 0, "no": 0, "false": 0, "0": 0}


def setting_named(name):
    if name not in SETTING_BY_NAME:
        raise UpdateError("no setting is called %r; `settings NODE` lists them" % name)
    return SETTING_BY_NAME[name]


def encode_setting(name, text):
    """A setting's value as the node takes it, from how it is written on the command line."""
    number, _, kind, low, high, unit = setting_named(name)
    try:
        if kind == "flag":
            if text.strip().lower() not in FLAG_WORDS:
                raise ValueError("on or off")
            value = bytes([FLAG_WORDS[text.strip().lower()]])
        elif kind in NUMBER_WIDTH:
            n = int(round(float(text) * 10)) if unit == "percent" else int(text, 0)
            if not low <= n <= high:
                raise ValueError("from %s to %s" % ((low / 10, high / 10) if unit == "percent" else (low, high)))
            value = n.to_bytes(NUMBER_WIDTH[kind], "big")
        elif kind in ("text", "secret"):
            value = text.encode("utf-8")
            if len(value) > high or any(c < 0x20 or c == 0x7F for c in value):
                raise ValueError("up to %d bytes, no control characters" % high)
        elif kind == "address":
            value = b"" if text.strip().lower() in ("", "none") else read_address(text)
        elif kind == "degrees":
            n = int(round(float(text) * 1e6))
            if not -high <= n <= high:
                raise ValueError("within %g degrees" % (high / 1e6))
            value = n.to_bytes(4, "big", signed=True)
        else:
            raise ValueError("a %s" % kind)
    except ValueError as error:
        raise UpdateError("%s does not take %r (%s)" % (name, text, error))
    return bytes([number, len(value)]) + value


def decode_setting(number, value):
    """A setting's value as the node sent it, for people. None: the node has no such setting."""
    if value is None:
        return "not on this node"
    _, _, kind, _, _, unit = SETTING_BY_NUMBER.get(number, (number, "", "", 0, 0, ""))
    if kind == "flag":
        return "on" if value == b"\x01" else "off"
    if kind == "secret":
        return "set (not shown)" if value == b"\x01" else "not set"
    if kind in NUMBER_WIDTH:
        n = int.from_bytes(value, "big")
        return "%.1f" % (n / 10) if unit == "percent" else str(n)
    if kind == "text":
        return value.decode("utf-8", "replace")
    if kind == "address":
        return value.hex() if value else "none"
    if kind == "degrees":
        return "%.6f" % (int.from_bytes(value, "big", signed=True) / 1e6)
    return value.hex()


def read_values(data):
    """The values in a node's answer: a list of (number, bytes, or None where the node has no such setting)."""
    values, at = [], 0
    while at < len(data):
        if at + 2 > len(data):
            raise UpdateError("an answer with values that is not whole")
        number, length = data[at], data[at + 1]
        at += 2
        if length == NOT_HERE:
            values.append((number, None))
            continue
        if at + length > len(data):
            raise UpdateError("an answer with values that is not whole")
        values.append((number, data[at:at + length]))
        at += length
    return values

PATH_REQUEST_EVERY = 15         # seconds between requests for a node's announce
ANNOUNCE_AGAIN_EVERY = 60       # seconds between the updater's own announces to a node that does not answer
ANSWER_WAIT = 15                # seconds to wait for an answer before asking again, at least
ASK_AGAIN_AFTER = (30, 60, 120, 300, 600, 1800)   # then every 1800
ROUND_TRIPS_KEPT = 8            # the first wait is twice the longest of the last eight round trips,
LONGEST_FIRST_WAIT = 300        # and five minutes at most
BACKBONE_GAP = 0.05             # seconds between messages where airtime is no matter
SLOWEST_BACKBONE_GAP = 1.0      # how far the updater slows down by itself when pieces get lost

# How the messages go to a node (--delivery). "packet": each in a packet of
# its own, answered the same way, which needs the node to hold a route to the
# updater. "link": over a Reticulum link to the node, as LXMF's direct
# delivery, answered on the link; firmware up to 2.0.5 takes no links.
# "auto": over a link when one comes up, else in packets.
DELIVERIES = ("auto", "packet", "link")
LINK_OPEN_WAIT = 60             # seconds a link gets to come up, at most (Reticulum gives it some seconds a hop)
LINK_OPEN_TRIES = 2             # auto: links to a node that did not come up, one after the other, and never one that did,
LINK_TRY_AGAIN_AFTER = 600      # before its messages go in packets for this long
LINK_MISSES = 2                 # answers that did not come over a link before it is set up anew
PATH_GONE_WAIT = 2              # seconds Reticulum gets to drop the path after a link that did not come up,
PATH_BACK_WAIT = 20             # and the path to come back, before the next message goes


class UpdateError(Exception):
    pass


class Status:
    def __init__(self, data):
        (self.state, self.reason, self.flags, self.sequence, self.update_id,
         self.progress, self.pieces, self.ticket) = struct.unpack(">BBBI4sHHI", data[1:20])

    def same(self, other):
        """Whether `other` says all that this status says, the ticket too."""
        return isinstance(other, Status) and vars(self) == vars(other)

    @property
    def state_name(self):
        return STATES[self.state] if self.state < len(STATES) else "state %d" % self.state

    @property
    def reason_text(self):
        return REASONS[self.reason] if self.reason < len(REASONS) else "reason %d" % self.reason

    def __str__(self):
        text = "%s, sequence number %d" % (self.state_name, self.sequence)
        if any(self.update_id):
            text += ", update %s" % self.update_id.hex()
        if self.state in (SETTINGS_RESTARTING, SETTINGS_TRIAL):
            text = "%s, change %s" % (self.state_name, self.update_id.hex())
            if self.state == SETTINGS_TRIAL:
                text += ", %d minutes left before the old ones come back" % self.progress
        elif self.state == OFFERED:
            text += ", %d bytes of the manifest" % self.progress
        elif self.state == RECEIVING:
            text += ", %d blocks stored" % self.progress
        elif self.state == BUILDING:
            text += ", %d KB of the image written" % (self.progress * 4)
        if self.reason == BAD_SETTING:
            name = SETTING_BY_NUMBER[self.progress][1] if self.progress in SETTING_BY_NUMBER else "number 0x%02x" % self.progress
            text += " (%s: %s)" % (self.reason_text, name)
        elif self.reason:
            text += " (%s)" % self.reason_text
        if self.flags & FLAG_FELL_BACK:
            text += "; its last update fell back to the old image"
        if self.flags & FLAG_SETTINGS_REVERTED:
            text += "; its last change of settings was undone"
        if self.state == TRIAL:
            text += "; self-test %s" % ("passed" if self.flags & FLAG_SELF_TEST else "NOT passed")
        if self.flags & FLAG_CHARGING:
            text += "; charging"
        return text


def sent_before(ticket):
    """For a command sent with `ticket`: whether a status was sent before the command reached
    the node. A command with the node's ticket uses it up, taken or refused, and one with
    another ticket is answered with the node's; so a status that still carries the ticket is
    a late answer to an earlier message. The one exception: from 2.0.3 a node refuses an
    activation as busy during a change of settings, and keeps its ticket."""
    return lambda status: status.ticket == ticket and status.reason != BUSY


class Values:
    """A node's answer to a request for settings."""
    def __init__(self, data):
        self.values = read_values(data[1:])


class Info:
    def __init__(self, data):
        self.hash_known = bool(data[1])
        self.slot = data[2]
        self.image_size, = struct.unpack(">I", data[3:7])
        self.image_hash = data[7:15]
        self.sequence, = struct.unpack(">I", data[15:19])
        self.board = data[20:20 + data[19]].decode("ascii", "replace")

    def __str__(self):
        return "board %s, app slot %d, image of %d bytes, SHA-256 %s, sequence number %d" % (
            self.board, self.slot, self.image_size,
            self.image_hash.hex() + "..." if self.hash_known else "not known yet (ask again)", self.sequence)


def lora_airtime(length, sf, bw_hz, cr=5):
    """Seconds on air of a Reticulum packet of `length` bytes on an RNode: frames of up to
    255 bytes, each with RNode's header byte, the preamble as the firmware sets it."""
    symbol = (2 ** sf) / bw_hz
    preamble = max(18, math.ceil(0.024 / symbol))

    def frame(payload):
        symbols = 8 + max(math.ceil((8 * payload - 4 * sf + 28 + 16) / (4 * sf)) * cr, 0)
        return (preamble + 4.25 + symbols) * symbol

    if length + 1 <= 255:
        return frame(length + 1)
    return frame(255) + frame(length + 2 - 255)


class Updater:
    """An LXMF address that sends firmware updates to nodes and takes their answers."""

    def __init__(self, storage, rns_config=None, name="RGNode firmware updater", log=None, reticulum=None):
        import LXMF
        import RNS
        self.LXMF = LXMF
        self.RNS = RNS
        self.log = log or (lambda text: None)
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
        # No stamp is asked of those who write to the updater: a node makes none.
        self.destination = self.router.register_delivery_identity(self.identity, display_name=name, stamp_cost=None)
        self.router.register_delivery_callback(self._delivered)
        self.address = self.destination.hash
        self.arrived = threading.Condition()
        self.answers = {}      # node address -> list of (time it came, Status or Info)
        self.tickets = {}      # node address -> the ticket in its latest status
        self.sent = 0          # messages sent, of any kind
        self.path_asked = {}   # node address -> when its path was last asked for
        self.announced_at = 0  # when this updater last announced itself
        self.announces = 0     # how often it did
        # When the updater announces by itself: "again" (at the start, and again each minute
        # while a node does not answer), "once" (at the start) or "never". See --announce.
        self.announcing = "again"
        # The hours of the day, UTC, in which the updater sends: (from, to), or None for
        # always. Outside them it waits, and that time counts for no patience. See --hours.
        self.hours = None
        self.waited_for_hours = 0.0
        self.delivery = "auto"   # see DELIVERIES and --delivery
        self.links = {}        # node address -> the link to it, and how the links to it fared
        self.gap = BACKBONE_GAP
        self.answer_wait = ANSWER_WAIT
        self.ask_again_after = ASK_AGAIN_AFTER
        self.patience = 6 * 3600
        self.learn_answers()

    def learn_answers(self):
        """What the updater learns from the node's answers (Lost and late answers in
        FIRMWARE_UPDATE.md): nothing yet."""
        self.spent = set()       # tickets the node has used up: of commands answered with another ticket
        self.round_trips = []    # seconds from a message to its answer, of the last messages sent once
        self.waited_long = 0     # the wait that brought an answer after none came in time
        self.late_until = 0      # until then an answer may be a late one, to a message sent earlier
        self.owed_since = None   # when a message was sent whose answer did not come in time
        self.copies = 0          # how often the message last asked for was sent

    def announce(self):
        """The nodes learn the updater's key, and the path to it, from its announce."""
        self.announced_at = time.time()
        self.announces += 1
        self.router.announce(self.address)

    def _delivered(self, message):
        # An answer counts only when LXMF validated its signature and it is a
        # status or an info.
        fields = message.fields or {}
        data = fields.get(FIELD_CUSTOM_DATA)
        if not message.signature_validated or fields.get(FIELD_CUSTOM_TYPE) != CUSTOM_TYPE or not isinstance(data, bytes):
            self.log("a message from %s that is no answer to an update: ignored" % message.source_hash.hex())
            return
        if data[:1] == bytes([STATUS]) and len(data) == 20:
            answer = Status(data)
        elif data[:1] == bytes([INFO]) and len(data) >= 20 and len(data) == 20 + data[19]:
            answer = Info(data)
        elif data[:1] == bytes([SETTINGS]):
            try:
                answer = Values(data)
            except UpdateError:
                return
        else:
            return
        with self.arrived:
            if isinstance(answer, Status) and answer.ticket not in self.spent:
                # The ticket for the node's next command: the one in its latest status.
                self.tickets[message.source_hash] = answer.ticket
            self.answers.setdefault(message.source_hash, []).append((time.time(), answer))
            self.arrived.notify_all()

    # ── Sending ─────────────────────────────────────────────────────────────

    def _node(self, address, timeout):
        """The node's destination, once its key and a path to it are known."""
        RNS = self.RNS
        deadline = time.time() + timeout
        asked_at = 0
        while RNS.Identity.recall(address) is None or not RNS.Transport.has_path(address):
            if time.time() > deadline:
                raise UpdateError("%s: %s" % (address.hex(), "its announce did not come" if RNS.Identity.recall(address) is None
                                              else "no path to it came"))
            if time.time() - asked_at >= PATH_REQUEST_EVERY:
                RNS.Transport.request_path(address)
                asked_at = time.time()
            time.sleep(0.2)
        return RNS.Destination(RNS.Identity.recall(address), RNS.Destination.OUT, RNS.Destination.SINGLE, "lxmf", "delivery")

    def slow_down(self, progress):
        """Pieces of a block just sent did not arrive. Where the gap is not set by airtime, the
        likeliest reason is a node that checks signatures more slowly than the pieces come (its
        queue holds eight): twice the gap, up to a second."""
        if self.gap < SLOWEST_BACKBONE_GAP:
            self.gap = min(SLOWEST_BACKBONE_GAP, max(self.gap * 2, BACKBONE_GAP))
            progress("pieces were lost on the way; slower now, one message every %.2f s" % self.gap)

    def refresh_path(self, address):
        """After an answer that did not come: asks for the node's path again, and announces
        this updater again. A node that restarted may not have the way back to the updater
        any more, and it does not come back while the updater says nothing: a node on trial
        after an update, or with new settings, then answered nobody until the next command
        was run (seen on two boards, 2026-12-05)."""
        now = time.time()
        # Over a link: the node may have restarted, and know nothing of the
        # link any more. After LINK_MISSES answers that did not come the link
        # is closed, and the next message sets up a new one.
        held = getattr(self, "links", {}).get(address)
        if held is not None and held["link"] is not None:
            held["misses"] += 1
            if held["misses"] >= LINK_MISSES or held["link"].status != self.RNS.Link.ACTIVE:
                self.log("%s: no answer over the link: it is closed, the next message sets up a new one" % address.hex())
                held["link"].teardown()
                held["link"] = None
        if now - self.path_asked.get(address, 0) >= PATH_REQUEST_EVERY:
            self.path_asked[address] = now
            self.RNS.Transport.request_path(address)
        if self.announcing == "again" and now - getattr(self, "announced_at", 0) >= ANNOUNCE_AGAIN_EVERY:
            self.announce()

    def message(self, node, data, timestamp=None):
        """An update message as the packet's content: the updater's address, its signature, the list."""
        LXMF = self.LXMF
        lxm = LXMF.LXMessage(node, self.destination, "", fields={FIELD_CUSTOM_TYPE: CUSTOM_TYPE, FIELD_CUSTOM_DATA: data},
                             desired_method=LXMF.LXMessage.OPPORTUNISTIC)
        if timestamp is not None:
            lxm.timestamp = timestamp
        lxm.defer_stamp = False
        lxm.pack()
        if lxm.method != LXMF.LXMessage.OPPORTUNISTIC:
            raise UpdateError("a message of %d bytes does not fit one packet" % len(data))
        return lxm.packed[LXMF.LXMessage.DESTINATION_LENGTH:]

    def link_to(self, node):
        """The link to send to `node` over, set up when there is none. None when the message is
        to go in a packet of its own.

        The link is to the node's LXMF address, as LXMF's direct delivery has it. The updater
        shows on it who it is (Reticulum's link identification, which LXMF does too) before it
        says anything else, so the node can check a message's signature without the updater's
        announce, and answers on the link: what goes over a link follows the trail the link's
        request left, both ways, and the node needs no route to the updater."""
        if self.delivery == "packet":
            return None
        RNS = self.RNS
        held = self.links.setdefault(node.hash, {"link": None, "failed": 0, "worked": False, "packets_until": 0, "misses": 0})
        if held["link"] is not None and held["link"].status == RNS.Link.ACTIVE:
            return held["link"]
        if held["link"] is not None:
            # Gone, or gone quiet: the node keeps few links, so this one is
            # not left for it to find out about.
            held["link"].teardown()
            held["link"] = None
        if time.time() < held["packets_until"]:
            return None
        settled = threading.Event()
        link = RNS.Link(node, established_callback=lambda link: settled.set(), closed_callback=lambda link: settled.set())
        settled.wait(LINK_OPEN_WAIT)
        if link.status == RNS.Link.ACTIVE:
            link.set_packet_callback(self._from_link)
            link.identify(self.identity)
            held.update(link=link, failed=0, worked=True, misses=0)
            self.log("%s: a link to it is up" % node.hash.hex())
            return link
        link.teardown()
        held["failed"] += 1
        if self.delivery == "auto" and not held["worked"] and held["failed"] >= LINK_OPEN_TRIES:
            # Firmware up to 2.0.5, or a node set to take none.
            held["failed"] = 0
            held["packets_until"] = time.time() + LINK_TRY_AGAIN_AFTER
            self.log("%s: no link to it came up; its messages go in packets of their own for %d minutes"
                     % (node.hash.hex(), LINK_TRY_AGAIN_AFTER // 60))
        self.path_back(node)
        return None

    def path_back(self, node):
        """After a link that did not come up, waits for the path to the node to be there again.

        A Reticulum instance that is no transport node drops its path to a destination when
        a link to it did not come up, within a second or so, and asks for the path again
        unless it asked in the last 20 seconds. What is sent meanwhile has no path: it goes
        out with no next hop, and no transport node passes it on. So the updater waits for
        the path to go, and asks for it until it is back. A path that does not come in
        PATH_BACK_WAIT seconds is left to the next message's own wait (_node())."""
        RNS = self.RNS
        if RNS.Reticulum.transport_enabled():
            return
        gone_by = time.time() + PATH_GONE_WAIT
        while RNS.Transport.has_path(node.hash) and time.time() < gone_by:
            time.sleep(0.1)
        # Reticulum's own request, when it sent one, gets a second first.
        deadline, ask_at = time.time() + PATH_BACK_WAIT, time.time() + 1
        while not RNS.Transport.has_path(node.hash) and time.time() < deadline:
            if time.time() >= ask_at:
                RNS.Transport.request_path(node.hash)
                ask_at = time.time() + PATH_REQUEST_EVERY
            time.sleep(0.1)

    def _from_link(self, data, packet):
        # What comes over a link the updater set up: an LXMF message, with the
        # address it is for in front. LXMF reads it and checks its signature
        # against the sender's announce.
        packet.prove()
        try:
            message = self.LXMF.LXMessage.unpack_from_bytes(data)
        except Exception as e:
            self.log("something over a link that is no LXMF message: ignored (%s)" % e)
            return
        if message.destination_hash != self.address:
            return
        held = self.links.get(message.source_hash)
        if held is not None:
            held["misses"] = 0
        self._delivered(message)

    def close_links(self):
        """Closes the links the updater set up: a node keeps few at once."""
        for held in self.links.values():
            if held["link"] is not None:
                held["link"].teardown()
                held["link"] = None

    def send_raw(self, node, content, link=False):
        """One packet, sent once. Whether it arrived shows in the node's next status. Over a
        link to the node when there is one (link_to()), with the node's address in front, as
        LXMF has a message on a link; else in a packet of its own. `link`: what link_to()
        said, from a caller that asked it already (ask()); left out, it is asked here."""
        self.wait_for_hours()
        if link is False:
            link = self.link_to(node)
        if link is None and self.delivery == "link":
            return None
        self.sent += 1
        if link is not None:
            try:
                return self.RNS.Packet(link, node.hash + content).send()
            except Exception as e:
                # The link went while the message was on its way out.
                self.log("%s: not sent over the link: %s" % (node.hash.hex(), e))
                self.links[node.hash]["link"] = None
                return None
        return self.RNS.Packet(node, content).send()

    def send(self, node, data, link=False):
        return self.send_raw(node, self.message(node, data), link)

    def in_hours(self, now=None):
        """Whether the updater may send now."""
        if self.hours is None:
            return True
        first, last = self.hours
        hour = time.gmtime(time.time() if now is None else now).tm_hour
        return first <= hour < last if first < last else hour >= first or hour < last

    def wait_for_hours(self):
        if self.in_hours():
            return
        started = time.time()
        self.log("outside the hours %02d to %02d UTC: nothing is sent until then" % self.hours)
        while not self.in_hours():
            time.sleep(20)
        self.waited_for_hours += time.time() - started
        self.log("inside the hours again")

    def wait_answer(self, address, since, seconds, kind=Status, skip=None):
        """The first answer of `kind` from the node that came after `since`, or None. One that
        `skip` says cannot be the answer to what was sent is dropped, and the wait goes on; so
        is a status with a ticket the node has used up, which was sent before that."""
        deadline = time.time() + seconds
        with self.arrived:
            while True:
                held = self.answers.get(address, [])
                at = next((i for i, (came, answer) in enumerate(held) if came >= since and isinstance(answer, kind)), None)
                if at is not None:
                    answer = held[at][1]
                    self.answers[address] = held[at + 1:]
                    late = isinstance(answer, Status) and answer.ticket in self.spent
                    if not late and (skip is None or not skip(answer)):
                        return answer
                    self.log("a late answer, to a message sent before: %s" % answer)
                    continue
                left = deadline - time.time()
                if left <= 0:
                    return None
                self.arrived.wait(left)

    # ── How long answers take ───────────────────────────────────────────────
    # Over LoRa an answer can take longer than the first wait. The message is
    # then sent again, both copies are answered, and the second answer comes
    # in while the updater waits for the answer to its next message. So the
    # updater learns how long answers take and waits that long before it
    # sends again; it takes a round trip only from a message sent once, when
    # no earlier answer can still be on its way (Karn's rule, as in TCP).

    def first_wait(self):
        """How long to wait for an answer before sending again: `answer_wait` at least, twice
        the longest of the last round trips, and after a message whose answer did not come in
        time, the wait that brought it; five minutes at most, unless `answer_wait` is longer."""
        wait = max(self.waited_long, 2 * max(self.round_trips) if self.round_trips else 0)
        return max(self.answer_wait, min(LONGEST_FIRST_WAIT, wait))

    def took(self, seconds, sure):
        """An answer came `seconds` after the message it answers. `sure`: the message was sent
        once and no earlier answer could still come, so this is its round trip."""
        if sure:
            self.round_trips = (self.round_trips + [seconds])[-ROUND_TRIPS_KEPT:]
            self.waited_long = 0

    def ask(self, address, data, kind=Status, patience=None, on_wait=None, skip=None, restarting=False):
        """Sends a message that is answered, again and again at growing intervals until the
        answer comes. Raises UpdateError when none came in `patience` seconds. An answer that
        `skip` says cannot be the answer to this message is not taken. `restarting`: the node
        is restarting, and is silent while it does, not slow to answer. The waits do not follow
        the answers then (a trial can be a few minutes short), and teach nothing."""
        patience = self.patience if patience is None else patience
        started = time.time()
        waited_before = self.waited_for_hours
        waits = iter(self.ask_again_after)
        wait = first = self.answer_wait if restarting else self.first_wait()
        # An answer still owed to an earlier message may come first.
        earliest = self.owed_since
        self.copies = 0
        while True:
            # What was spent outside the hours is not the node's silence.
            spent = lambda: time.time() - started - (self.waited_for_hours - waited_before)
            node = self._node(address, max(1, patience - spent()))
            self.wait_for_hours()
            # A link is set up before the clock starts: the seconds it takes to
            # come up, or not to, are not the node's time to answer.
            link = self.link_to(node)
            since = time.time()
            earliest = since if earliest is None else earliest
            sure = self.copies == 0 and earliest == since and since >= self.late_until
            self.send(node, data, link)
            self.copies += 1
            answer = self.wait_answer(address, since, min(wait, max(0.1, patience - spent())), kind, skip)
            if answer is not None:
                self.took(time.time() - since, sure)
                if earliest != since:
                    # It may be the answer to an earlier copy, or to an earlier message
                    # whose wait ran out: the answers to the later ones can come up to that
                    # much later (an answer is taken to come in five minutes, or not at
                    # all). Until a round trip is known, the first wait is this one.
                    self.late_until = max(self.late_until, time.time() + min(since - earliest, LONGEST_FIRST_WAIT))
                    if not restarting:
                        self.waited_long = max(self.waited_long, wait)
                self.owed_since = None
                return answer
            if spent() >= patience:
                raise UpdateError("%s did not answer in %d seconds" % (address.hex(), patience))
            if on_wait:
                on_wait(wait)
            wait = max(first, next(waits, self.ask_again_after[-1]))
            # No answer: the path this side holds may lead nowhere any more (the
            # node restarted, a transport node on the way dropped its path).
            # Asking for the path makes the node announce itself along it.
            self.refresh_path(address)

    # ── What an operator does ───────────────────────────────────────────────

    def status(self, address, patience=None, restarting=False):
        return self.ask(address, bytes([STATUS_REQUEST]), patience=patience, restarting=restarting)

    def info(self, address, patience=None):
        """What the node runs. Its image's hash takes the node a moment the first time."""
        info = self.ask(address, bytes([INFO_REQUEST]), kind=Info, patience=patience)
        for _ in range(10):
            if info.hash_known:
                break
            time.sleep(max(1.0, self.gap))
            info = self.ask(address, bytes([INFO_REQUEST]), kind=Info, patience=patience)
        return info

    def ticket(self, address):
        """The ticket in the node's latest status, which its next command is to carry."""
        if address not in self.tickets:
            self.status(address)
        return self.tickets[address]

    def command(self, address, body, done, stop=None):
        """Sends a command with the node's ticket. A command whose answer was lost is taken
        and its copy sent again is not: the answer to the copy says the ticket was old, and
        `done(status)` says whether that status shows the command was carried out. If not,
        the command goes again with the new ticket the answer carries; unless it was sent
        more than once and `stop(status)` raises UpdateError, because what the first copy
        started is over already. A status that still carries the ticket the command went with
        is a late answer to an earlier message (sent_before), and is not taken."""
        for _ in range(4):
            ticket = self.ticket(address)
            status = self.ask(address, body + struct.pack(">I", ticket), skip=sent_before(ticket))
            self.answered(ticket, status)
            if status.reason != OLD_TICKET or done(status):
                return status
            if stop is not None and self.copies > 1:
                stop(status)
        raise UpdateError("the node took no command with its ticket: %s" % status)

    def answered(self, ticket, status):
        """A command sent with `ticket` was answered. With another ticket, taken or refused, the
        node has used this one up and never has it again: a status that still carries it comes
        late, from before (answers that overtook each other on the way)."""
        if status.ticket != ticket:
            self.spent.add(ticket)

    def reported(self, address, since, sent_at, base):
        """The status the node sends after messages sent from `since` on, the last of them, at
        `sent_at`, asking for it. One that says all that `base` says, the status they went by,
        is no answer to them but to an earlier message sent again, and is not taken. When no
        status comes in time, asks for one."""
        wait = self.first_wait()
        answer = self.wait_answer(address, since, wait, skip=lambda s: base is not None and s.same(base))
        if answer is not None:
            self.took(time.time() - sent_at, sent_at >= self.late_until)
            return answer
        # The answer may still come, later than the wait: the next wait is longer.
        self.waited_long = max(self.waited_long, 2 * wait)
        self.owed_since = sent_at
        return self.status(address)

    def offer(self, address, bundle, start=0, base=None):
        """Sends the manifest from byte `start`; the node answers the last part. `base` is the
        status the offer goes by."""
        manifest = bundle.manifest
        ticket = self.ticket(address)
        node = self._node(address, self.patience)
        since = time.time()
        for at in range(start - start % PIECE_SIZE if start < len(manifest) else 0, len(manifest), PIECE_SIZE):
            part = manifest[at:at + PIECE_SIZE]
            self.send(node, bytes([OFFER]) + bundle.update_id + struct.pack(">HHI", len(manifest), at, ticket) + part)
            sent_at = time.time()
            time.sleep(self.gap)
        return self.reported(address, since, sent_at, base)

    def send_bundle(self, address, bundle, progress=None):
        """Sends the bundle, or what the node still misses of it, until the node has built the
        image. Returns the node's status: ready. Raises UpdateError when the node refuses it."""
        progress = progress or (lambda text: None)
        payload = bundle.payload
        blocks = bundle.blocks
        status = self.status(address)
        offers = 0
        waited = 0
        sent_block = None      # the block sent last: asked for again, some of it was lost
        while True:
            ours = status.update_id == bundle.update_id
            if status.state in (TRIAL, RESTARTING):
                raise UpdateError("the node is %s: %s" % (status.state_name, status))
            if not ours or status.state in (IDLE, OFFERED) or (status.state == FAILED and not ours):
                # Not ours yet (or only in part). An offer just refused says why; one that
                # had an old ticket goes again with the new one, and so does one whose
                # first part was lost: the node does not know the parts after it.
                if offers > 0 and status.reason and status.reason not in (OLD_TICKET, UNKNOWN_UPDATE) \
                        and not (ours and status.state == OFFERED):
                    raise UpdateError("the node does not take the update: %s" % status.reason_text)
                if offers >= 5:
                    raise UpdateError("the node does not take the offer: %s" % status)
                offers += 1
                progress("offering update %s (%d bytes of manifest)" % (bundle.update_id.hex(), len(bundle.manifest)))
                status = self.offer(address, bundle, status.progress if ours and status.state == OFFERED else 0, base=status)
                continue
            if status.state == FAILED:
                raise UpdateError("the node gave the update up: %s" % status.reason_text)
            if status.state == READY:
                return status
            if status.state in (CHECKING, BUILDING):
                # Nothing to send: the node is busy with what it has.
                waited += 1
                time.sleep(min(30.0, max(1.0, self.gap) * min(waited, 8)))
                status = self.status(address)
                continue
            waited = 0
            # Receiving: the pieces the node misses of the first block it misses.
            block = status.progress
            if block == sent_block:
                self.slow_down(progress)
            sent_block = block
            if block >= blocks:
                status = self.status(address)
                continue
            length = min(BLOCK_SIZE, len(payload) - block * BLOCK_SIZE)
            pieces = [index for index in range((length + PIECE_SIZE - 1) // PIECE_SIZE)
                      if not status.pieces & (1 << index)]
            progress("block %d of %d: %d piece(s)%s" % (block + 1, blocks, len(pieces),
                                                        " (%s)" % status.reason_text if status.reason else ""))
            node = self._node(address, self.patience)
            since = sent_at = time.time()
            for count, index in enumerate(pieces):
                at = block * BLOCK_SIZE + index * PIECE_SIZE
                last = count == len(pieces) - 1
                self.send(node, bytes([DATA | (REPORT if last else 0)]) + bundle.update_id + struct.pack(">HB", block, index)
                          + payload[at:at + PIECE_SIZE])
                sent_at = time.time()
                time.sleep(self.gap)
            status = self.reported(address, since, sent_at, status)

    def activate(self, address, bundle, trial_minutes=0):
        """Has the node start the image on trial. Returns the node's status: restarting."""

        def fell_back(status):
            # The first copy's answer was lost, and the copy finds the node back on its old
            # image: the trial started and is over. Sent again, the command would start the
            # image a second time.
            if status.flags & FLAG_FELL_BACK and status.state not in (RESTARTING, TRIAL) \
                    and status.update_id in (bundle.update_id, bytes(4)):
                raise UpdateError("the node runs its old image and says its last update fell back: the answer to "
                                  "activate was lost, and the trial it started may be over. The image is not started "
                                  "a second time; `status` shows the node, and activate starts it again: %s" % status)

        status = self.command(address, bytes([ACTIVATE]) + bundle.update_id + struct.pack(">H", trial_minutes),
                              lambda s: s.state in (RESTARTING, TRIAL) and s.update_id == bundle.update_id, fell_back)
        if status.state not in (RESTARTING, TRIAL):
            raise UpdateError("the node does not start the image: %s" % status)
        return status

    def await_trial(self, address, bundle, patience=None, progress=None):
        """Waits for the node to answer from the new image. Returns its status: on trial."""
        progress = progress or (lambda text: None)
        deadline = time.time() + (self.patience if patience is None else patience)
        while True:
            status = self.status(address, patience=max(1, deadline - time.time()), restarting=True)
            if status.state == TRIAL and status.update_id == bundle.update_id:
                return status
            if status.state != RESTARTING:
                raise UpdateError("the node is not on trial with this update: %s" % status)
            progress("the node is restarting")
            time.sleep(max(2.0, self.gap))

    def confirm(self, address, bundle):
        """Has the node keep the image that is on trial. Returns its status: idle, on the new sequence number."""
        sequence = bundle.field(rgnode_bundle.K_SEQUENCE)
        status = self.command(address, bytes([CONFIRM]) + bundle.update_id,
                              lambda s: s.state != TRIAL and s.sequence == sequence)
        if status.state == TRIAL:
            raise UpdateError("the node does not keep the image: %s" % status)
        if status.sequence != sequence:
            raise UpdateError("the node does not run sequence number %d: %s" % (sequence, status))
        return status

    def go(self, gates, name, progress):
        """Waits for the operator's go for a step: a file called `name` in the directory
        `gates`. The updater stays as it is meanwhile, and sends nothing."""
        if not gates:
            return
        path = os.path.join(gates, name)
        told = False
        while not os.path.exists(path):
            if not told:
                progress("waiting for the go to %s (a file %s)" % (name, path))
                told = True
            time.sleep(5)
        progress("go: %s" % name)

    def update(self, address, bundle, trial_minutes=0, gates=None, progress=None):
        """The whole of an update in one run of the updater, which so announces once at most:
        asks the node where it is, sends the bundle, starts it on trial and confirms it.
        With `gates`, waits for the operator's go before the first message to the node
        (ask), before the update is offered (send) and before it is started (activate).
        A run that ended can be made again: the node says how far it is. Returns the node's
        status: idle, on the new sequence number."""
        progress = progress or (lambda text: None)
        self.go(gates, "ask", progress)
        status = self.status(address)
        progress("the node answers: %s" % status)
        on_trial = status.state == TRIAL and status.update_id == bundle.update_id
        if not on_trial:
            if not (status.state == READY and status.update_id == bundle.update_id):
                self.go(gates, "send", progress)
                status = self.send_bundle(address, bundle, progress=progress)
                progress("%s" % status)
            self.go(gates, "activate", progress)
            progress("%s" % self.activate(address, bundle, trial_minutes))
        status = self.await_trial(address, bundle, progress=progress)
        progress("%s" % status)
        if not status.flags & FLAG_SELF_TEST:
            raise UpdateError("the new image's self-test did not pass: not confirmed; it goes back when its trial ends, or with `cancel`")
        return self.confirm(address, bundle)

    def cancel(self, address, bundle):
        return self.command(address, bytes([CANCEL]) + bundle.update_id, lambda s: s.update_id != bundle.update_id)

    # ── Settings and a restart ──────────────────────────────────────────────

    def settings(self, address, numbers, patience=None):
        """The node's values of the settings with these numbers: {number: bytes, or None where
        the node has no such setting}. A secret comes as b"\\x01" (set) or b"\\x00"."""
        wanted, got = list(numbers), {}
        while wanted:
            answer = self.ask(address, bytes([SETTINGS_REQUEST]) + bytes(wanted), kind=Values, patience=patience)
            came = [number for number, _ in answer.values if number in wanted]
            if not came:
                raise UpdateError("the node's answer holds none of the settings asked for")
            for number, value in answer.values:
                got[number] = value
            wanted = [number for number in wanted if number not in came]
        return got

    def set_settings(self, address, values, trial_minutes=0):
        """Has the node store new values and restart with them, on trial. `values` are
        encode_setting()'s, joined. Returns the change's id and the node's status."""
        if 1 + 2 + len(values) + 4 > CUSTOM_DATA_MAX:
            raise UpdateError("these values are %d bytes, too many for one message: change fewer settings at once" % len(values))
        change_id = hashlib.sha256(values).digest()[:4]
        status = self.command(address, bytes([SETTINGS_SET]) + struct.pack(">H", trial_minutes) + values,
                              lambda s: s.state in (SETTINGS_RESTARTING, SETTINGS_TRIAL) and s.update_id == change_id)
        if status.state not in (SETTINGS_RESTARTING, SETTINGS_TRIAL) or status.update_id != change_id:
            raise UpdateError("the node does not take the change: %s" % status)
        return change_id, status

    def await_settings_trial(self, address, change_id, patience=None, progress=None):
        """Waits for the node to answer with the new settings. Returns its status: on trial."""
        progress = progress or (lambda text: None)
        deadline = time.time() + (self.patience if patience is None else patience)
        while True:
            status = self.status(address, patience=max(1, deadline - time.time()), restarting=True)
            if status.state == SETTINGS_TRIAL and status.update_id == change_id:
                return status
            if status.state != SETTINGS_RESTARTING:
                raise UpdateError("the node is not on trial with this change: %s" % status)
            progress("the node is restarting")
            time.sleep(max(2.0, self.gap))

    def confirm_settings(self, address, change_id):
        """Has the node keep the settings that are on trial."""
        status = self.command(address, bytes([SETTINGS_CONFIRM]) + change_id, lambda s: s.state != SETTINGS_TRIAL)
        if status.state == SETTINGS_TRIAL or status.flags & FLAG_SETTINGS_REVERTED:
            raise UpdateError("the node does not keep the change: %s" % status)
        return status

    def cancel_settings(self, address, change_id):
        """On trial: has the node go back to the old settings now."""
        return self.command(address, bytes([SETTINGS_CANCEL]) + change_id, lambda s: s.state != SETTINGS_TRIAL)

    def reboot(self, address):
        """Has the node restart. Sent once with a fresh ticket: a node that restarted draws a
        new ticket, so the command sent again would be answered as an old one, and sending it
        with the new ticket would restart the node a second time."""
        self.status(address)
        ticket = self.tickets[address]
        status = self.ask(address, bytes([REBOOT]) + struct.pack(">I", ticket), skip=sent_before(ticket))
        self.answered(ticket, status)
        if status.state == RESTARTING:
            return "restarting"
        if status.reason == OLD_TICKET:
            return "the node answers with a new ticket: it has restarted"
        raise UpdateError("the node does not restart: %s" % status)


# ─── The command line ───────────────────────────────────────────────────────
def _value_starts(values):
    """Where each value starts in a list of them."""
    at = 0
    while at < len(values):
        yield at
        at += 2 + values[at + 1]


def read_address(text):
    cleaned = "".join(c for c in text if c not in " :<>")
    try:
        address = bytes.fromhex(cleaned)
    except ValueError:
        address = b""
    if len(address) != 16:
        raise UpdateError("%r is not an LXMF address (32 hex digits)" % text)
    return address


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("command", choices=("address", "info", "status", "send", "update", "activate", "confirm", "cancel",
                                            "settings", "set", "confirm-settings", "cancel-settings", "reboot"))
    parser.add_argument("arguments", nargs="*", metavar="[BUNDLE] NODE [NAME[=VALUE] ...]")
    parser.add_argument("--storage", default=os.path.expanduser("~/.rgnode-update"), help="where the updater keeps its identity")
    parser.add_argument("--rns-config", default=None, help="Reticulum's configuration directory (default: Reticulum's own default)")
    parser.add_argument("--gap", type=float, default=None, help="seconds between two messages (default %.2f, or what --airtime works out to)" % BACKBONE_GAP)
    parser.add_argument("--airtime", type=float, default=None, metavar="PERCENT",
                        help="over LoRa: the share of time the update's messages may be on air; needs --sf and --bw")
    parser.add_argument("--sf", type=int, default=None, help="over LoRa: the spreading factor")
    parser.add_argument("--bw", type=float, default=None, metavar="KHZ", help="over LoRa: the bandwidth in kHz")
    parser.add_argument("--cr", type=int, default=5, help="over LoRa: the coding rate, 5 to 8 (default 5)")
    parser.add_argument("--trial", type=int, default=0, metavar="MINUTES",
                        help="activate, set: the trial's length (default: the node's, 6 hours for an image, 1 hour for settings)")
    parser.add_argument("--no-confirm", action="store_true", help="activate, set: start the trial and leave it unconfirmed")
    parser.add_argument("--announce", choices=("again", "once", "never"), default="again",
                        help="when the updater announces itself: at the start and again each minute while a node "
                             "does not answer (the default); once, at the start; or never. An announce reaches a "
                             "node by every neighbour the node hears, and the node answers along the shortest of "
                             "those ways, whether or not that neighbour hears the node. A node that holds no way "
                             "back asks its neighbours instead, and is answered by one that hears it. So for a "
                             "node far off that acknowledges and does not answer: announce as little as can be. "
                             "'never' is for an updater whose neighbours already hold the way to it")
    parser.add_argument("--hours", default=None, metavar="FROM-TO",
                        help="send only between these hours of the day, UTC: 22-6 is from 22:00 to 06:00. Outside "
                             "them the updater waits, and that time counts for no --patience. For a node that "
                             "is reached at some hours only")
    parser.add_argument("--gates", default=None, metavar="DIRECTORY",
                        help="update: wait for a go before each step, a file called ask, send or activate in "
                             "this directory")
    parser.add_argument("--delivery", choices=DELIVERIES, default="auto",
                        help="how the messages go to the node: each in a 'packet' of its own; over a 'link' to the node, answered "
                             "on the link, which needs no route from the node back to the updater (firmware after 2.0.5); or "
                             "'auto' (default): over a link when one comes up, else in packets")
    parser.add_argument("--patience", type=float, default=6 * 3600, metavar="SECONDS",
                        help="how long to keep asking a node that does not answer (default 6 hours)")
    args = parser.parse_args(argv)

    def log(text):
        print("%s %s" % (time.strftime("%H:%M:%S"), text), file=sys.stderr, flush=True)

    updater = None
    try:
        gap = args.gap
        if args.airtime is not None:
            if args.sf is None or args.bw is None or not 0 < args.airtime <= 100:
                raise UpdateError("--airtime takes a percentage, and --sf and --bw")
            piece = lora_airtime(483, args.sf, args.bw * 1000.0, args.cr)
            if gap is None:
                gap = piece * 100.0 / args.airtime
            log("a full message is %.0f ms on air; one every %.1f s keeps to %.1f %%" % (piece * 1000, gap, args.airtime))

        wants_bundle = args.command in ("send", "activate", "confirm", "cancel", "update")
        wants_names = args.command in ("settings", "set")
        expected = (2 if wants_bundle else 0 if args.command == "address" else 1)
        if (len(args.arguments) < 1 or (args.command == "set" and len(args.arguments) < 2)) if wants_names else len(args.arguments) != expected:
            raise UpdateError("%s takes %s" % (args.command, "NODE NAME=VALUE ..." if args.command == "set" else "NODE [NAME ...]" if wants_names
                                               else "BUNDLE NODE" if wants_bundle else "NODE" if expected else "nothing"))
        bundle = rgnode_bundle.Bundle.from_bytes(open(args.arguments[0], "rb").read()) if wants_bundle else None
        hours = None
        if args.hours:
            try:
                first, last = (int(part) for part in args.hours.split("-"))
            except ValueError:
                raise UpdateError("--hours takes FROM-TO, as in 22-6")
            if not (0 <= first <= 23 and 0 <= last <= 24 and first != last):
                raise UpdateError("--hours takes two different hours of the day, as in 22-6")
            hours = (first, last)

        # What is to be read or changed, checked before anything is sent.
        numbers, values = [], b""
        if args.command == "settings":
            numbers = [setting_named(name)[0] for name in args.arguments[1:]] or [row[0] for row in SETTINGS_TABLE]
        elif args.command == "set":
            for word in args.arguments[1:]:
                name, equals, text = word.partition("=")
                if not equals:
                    # A secret given by name alone is asked for, so that it is in no command line.
                    if setting_named(name)[2] != "secret":
                        raise UpdateError("%r: a change is written NAME=VALUE" % word)
                    text = getpass.getpass("%s: " % name)
                elif text.startswith("@") and setting_named(name)[2] == "secret":
                    text = open(text[1:], encoding="utf-8").read().rstrip("\r\n")
                values += encode_setting(name, text)
            if len(set(values[i] for i in _value_starts(values))) != len(args.arguments) - 1:
                raise UpdateError("a setting is named twice")

        updater = Updater(args.storage, args.rns_config, log=log)
        updater.patience = args.patience
        updater.announcing = args.announce
        updater.delivery = args.delivery
        updater.hours = hours
        if gap is not None:
            updater.gap = gap
            updater.answer_wait = max(ANSWER_WAIT, 3 * gap)
        if args.command == "address":
            print(updater.address.hex())
            return 0
        address = read_address(args.arguments[0] if wants_names else args.arguments[-1])
        time.sleep(1.0)        # the interfaces coming up
        if updater.announcing != "never":
            updater.announce()

        if args.command == "info":
            print(updater.info(address))
        elif args.command == "status":
            print(updater.status(address))
        elif args.command == "send":
            log(rgnode_bundle.describe(bundle).replace("\n", "\n         "))
            started = time.time()
            status = updater.send_bundle(address, bundle, progress=log)
            print("%s (%d messages, %.0f s)" % (status, updater.sent, time.time() - started))
        elif args.command == "update":
            log(rgnode_bundle.describe(bundle).replace("\n", "\n         "))
            print("%s (%d messages)" % (updater.update(address, bundle, args.trial, gates=args.gates, progress=log), updater.sent))
        elif args.command == "activate":
            log("%s" % updater.activate(address, bundle, args.trial))
            status = updater.await_trial(address, bundle, progress=log)
            log("%s" % status)
            if not status.flags & FLAG_SELF_TEST:
                raise UpdateError("the new image's self-test did not pass: not confirmed; it goes back when its trial ends, or with `cancel`")
            if args.no_confirm:
                print(status)
            else:
                print(updater.confirm(address, bundle))
        elif args.command == "confirm":
            print(updater.confirm(address, bundle))
        elif args.command == "cancel":
            print(updater.cancel(address, bundle))
        elif args.command == "settings":
            got = updater.settings(address, numbers)
            width = max(len(SETTING_BY_NUMBER[number][1]) for number in numbers)
            for number in numbers:
                print("%-*s  %s" % (width, SETTING_BY_NUMBER[number][1], decode_setting(number, got.get(number))))
        elif args.command == "set":
            change_id, status = updater.set_settings(address, values, args.trial)
            log("%s" % status)
            status = updater.await_settings_trial(address, change_id, progress=log)
            log("%s" % status)
            if args.no_confirm:
                print(status)
            else:
                print(updater.confirm_settings(address, change_id))
        elif args.command in ("confirm-settings", "cancel-settings"):
            status = updater.status(address)
            if status.state != SETTINGS_TRIAL:
                raise UpdateError("the node has no change of settings on trial: %s" % status)
            print(updater.confirm_settings(address, status.update_id) if args.command == "confirm-settings"
                  else updater.cancel_settings(address, status.update_id))
        elif args.command == "reboot":
            print(updater.reboot(address))
    except (UpdateError, rgnode_bundle.BundleError, OSError) as error:
        print("rgnode_update.py: %s" % error, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("rgnode_update.py: interrupted; run it again to go on", file=sys.stderr)
        return 130
    finally:
        if updater is not None:
            updater.close_links()
            time.sleep(0.5)    # the links' closing packets going out
    return 0


if __name__ == "__main__":
    sys.exit(main())
