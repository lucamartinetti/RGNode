#!/usr/bin/env python3
"""Sends a firmware update to an RTNode over LXMF, and starts it.

    rtnode_update.py address                     this updater's LXMF address, for the nodes' setup pages
    rtnode_update.py info NODE                   what the node runs: board, image, sequence number
    rtnode_update.py status NODE                 where the node is with an update
    rtnode_update.py send BUNDLE NODE            send a bundle, or the rest of it, until the node has built the image
    rtnode_update.py activate BUNDLE NODE        start the image on trial, wait for the node to come back, confirm it
    rtnode_update.py confirm BUNDLE NODE         confirm an image that is on trial
    rtnode_update.py cancel BUNDLE NODE          drop the update; on trial: go back to the old image now

NODE is the node's LXMF address (its telemetry address, on its setup page).
BUNDLE is a file made by rtnode_bundle.py. A node takes updates only from the
LXMF addresses listed in its setup page ("Firmware updates"), so the first
step is `address`, and entering what it prints on each node, with the public
key of the release key that signs the bundles.

Everything can be interrupted and run again: the node says how far it is,
and `send` goes on from there. Over LoRa, give the radio's settings and the
share of airtime the update may take, for the node's gateway to keep to:

    rtnode_update.py send v1.0.55.rtfw <address> --sf 8 --bw 250 --airtime 5

Needs the `rns` and `lxmf` Python packages, and a Reticulum that reaches the
node: a running rnsd is used if there is one, else the interfaces in
--rns-config. The updater keeps its identity in --storage (default
~/.rtnode-update). Lose that directory and the updater has a new address, to
be entered on every node again.

FIRMWARE_UPDATE.md in the RTNode repository describes all of it.
"""

import argparse
import math
import os
import struct
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rtnode_bundle  # noqa: E402

# ─── The messages, as FwBundle.h in the firmware has them ───────────────────
FIELD_CUSTOM_TYPE = 0xFB
FIELD_CUSTOM_DATA = 0xFC
CUSTOM_TYPE = b"rtfw"
OFFER, DATA, STATUS_REQUEST, ACTIVATE, CONFIRM, CANCEL, INFO_REQUEST = 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07
STATUS, INFO = 0x10, 0x11
REPORT = 0x80
PIECE_SIZE = rtnode_bundle.PIECE_SIZE
BLOCK_SIZE = rtnode_bundle.BLOCK_SIZE
PIECES_PER_BLOCK = BLOCK_SIZE // PIECE_SIZE
NO_BLOCK = 0xFFFF

IDLE, OFFERED, CHECKING, RECEIVING, BUILDING, READY, RESTARTING, TRIAL, FAILED = range(9)
STATES = ["idle", "offered", "checking", "receiving", "building", "ready", "restarting", "on trial", "failed"]
REASONS = [
    "", "not a manifest", "signed by a key the node was not given", "bad signature", "a format the node does not know",
    "for another board", "sequence number not higher than the node's", "not the base image the node runs",
    "too large for the node", "a block did not match its hash", "the image could not be built, or is not the one named",
    "battery low", "not ready to be started", "not the update the node has", "the flash did not take a write",
    "busy: restarting or on trial", "out of memory", "the self-test failed",
    "an old ticket: the command was not taken",
]
OLD_TICKET = 18
FLAG_FELL_BACK, FLAG_SELF_TEST, FLAG_CHARGING = 0x01, 0x02, 0x04

PATH_REQUEST_EVERY = 15         # seconds between requests for a node's announce
ANSWER_WAIT = 15                # seconds to wait for an answer before asking again
ASK_AGAIN_AFTER = (30, 60, 120, 300, 600, 1800)   # then every 1800
BACKBONE_GAP = 0.05             # seconds between messages where airtime is no matter
SLOWEST_BACKBONE_GAP = 1.0      # how far the updater slows down by itself when pieces get lost


class UpdateError(Exception):
    pass


class Status:
    def __init__(self, data):
        (self.state, self.reason, self.flags, self.sequence, self.update_id,
         self.progress, self.pieces, self.ticket) = struct.unpack(">BBBI4sHHI", data[1:20])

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
        if self.state == OFFERED:
            text += ", %d bytes of the manifest" % self.progress
        elif self.state == RECEIVING:
            text += ", %d blocks stored" % self.progress
        elif self.state == BUILDING:
            text += ", %d KB of the image written" % (self.progress * 4)
        if self.reason:
            text += " (%s)" % self.reason_text
        if self.flags & FLAG_FELL_BACK:
            text += "; its last update fell back to the old image"
        if self.state == TRIAL:
            text += "; self-test %s" % ("passed" if self.flags & FLAG_SELF_TEST else "NOT passed")
        if self.flags & FLAG_CHARGING:
            text += "; charging"
        return text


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

    def __init__(self, storage, rns_config=None, name="RTNode firmware updater", log=None, reticulum=None):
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
        self.gap = BACKBONE_GAP
        self.answer_wait = ANSWER_WAIT
        self.ask_again_after = ASK_AGAIN_AFTER
        self.patience = 6 * 3600

    def announce(self):
        """The nodes learn the updater's key, and the path to it, from its announce."""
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
        else:
            return
        with self.arrived:
            if isinstance(answer, Status):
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
        if time.time() - self.path_asked.get(address, 0) >= PATH_REQUEST_EVERY:
            self.path_asked[address] = time.time()
            self.RNS.Transport.request_path(address)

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

    def send_raw(self, node, content):
        """One packet, sent once. Whether it arrived shows in the node's next status."""
        self.sent += 1
        return self.RNS.Packet(node, content).send()

    def send(self, node, data):
        return self.send_raw(node, self.message(node, data))

    def wait_answer(self, address, since, seconds, kind=Status):
        """The first answer of `kind` from the node that came after `since`, or None."""
        deadline = time.time() + seconds
        with self.arrived:
            while True:
                for came, answer in self.answers.get(address, []):
                    if came >= since and isinstance(answer, kind):
                        self.answers[address] = [(c, a) for c, a in self.answers[address] if c > came]
                        return answer
                left = deadline - time.time()
                if left <= 0:
                    return None
                self.arrived.wait(left)

    def ask(self, address, data, kind=Status, patience=None, on_wait=None):
        """Sends a message that is answered, again and again at growing intervals until the
        answer comes. Raises UpdateError when none came in `patience` seconds."""
        patience = self.patience if patience is None else patience
        started = time.time()
        waits = iter(self.ask_again_after)
        wait = self.answer_wait
        while True:
            node = self._node(address, max(1, started + patience - time.time()))
            since = time.time()
            self.send(node, data)
            answer = self.wait_answer(address, since, min(wait, max(0.1, started + patience - time.time())), kind)
            if answer is not None:
                return answer
            if time.time() - started >= patience:
                raise UpdateError("%s did not answer in %d seconds" % (address.hex(), patience))
            if on_wait:
                on_wait(wait)
            wait = next(waits, self.ask_again_after[-1])
            # No answer: the path this side holds may lead nowhere any more (the
            # node restarted, a transport node on the way dropped its path).
            # Asking for the path makes the node announce itself along it.
            self.refresh_path(address)

    # ── What an operator does ───────────────────────────────────────────────

    def status(self, address, patience=None):
        return self.ask(address, bytes([STATUS_REQUEST]), patience=patience)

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

    def command(self, address, body, done):
        """Sends a command with the node's ticket. A command whose answer was lost is taken
        and its copy sent again is not: the answer to the copy says the ticket was old, and
        `done(status)` says whether that status shows the command was carried out. If not,
        the command goes again with the new ticket the answer carries."""
        for _ in range(4):
            status = self.ask(address, body + struct.pack(">I", self.ticket(address)))
            if status.reason != OLD_TICKET or done(status):
                return status
        raise UpdateError("the node took no command with its ticket: %s" % status)

    def offer(self, address, bundle, start=0):
        """Sends the manifest from byte `start`; the node answers the last part."""
        manifest = bundle.manifest
        ticket = self.ticket(address)
        node = self._node(address, self.patience)
        since = time.time()
        for at in range(start - start % PIECE_SIZE if start < len(manifest) else 0, len(manifest), PIECE_SIZE):
            part = manifest[at:at + PIECE_SIZE]
            self.send(node, bytes([OFFER]) + bundle.update_id + struct.pack(">HHI", len(manifest), at, ticket) + part)
            time.sleep(self.gap)
        answer = self.wait_answer(address, since, self.answer_wait)
        return answer if answer is not None else self.status(address)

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
                # had an old ticket goes again with the new one.
                if offers > 0 and status.reason and status.reason != OLD_TICKET and not (ours and status.state == OFFERED):
                    raise UpdateError("the node does not take the update: %s" % status.reason_text)
                if offers >= 5:
                    raise UpdateError("the node does not take the offer: %s" % status)
                offers += 1
                progress("offering update %s (%d bytes of manifest)" % (bundle.update_id.hex(), len(bundle.manifest)))
                status = self.offer(address, bundle, status.progress if ours and status.state == OFFERED else 0)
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
            since = time.time()
            for count, index in enumerate(pieces):
                at = block * BLOCK_SIZE + index * PIECE_SIZE
                last = count == len(pieces) - 1
                self.send(node, bytes([DATA | (REPORT if last else 0)]) + bundle.update_id + struct.pack(">HB", block, index)
                          + payload[at:at + PIECE_SIZE])
                time.sleep(self.gap)
            answer = self.wait_answer(address, since, self.answer_wait)
            status = answer if answer is not None else self.status(address)

    def activate(self, address, bundle, trial_minutes=0):
        """Has the node start the image on trial. Returns the node's status: restarting."""
        status = self.command(address, bytes([ACTIVATE]) + bundle.update_id + struct.pack(">H", trial_minutes),
                              lambda s: s.state in (RESTARTING, TRIAL) and s.update_id == bundle.update_id)
        if status.state not in (RESTARTING, TRIAL):
            raise UpdateError("the node does not start the image: %s" % status)
        return status

    def await_trial(self, address, bundle, patience=None, progress=None):
        """Waits for the node to answer from the new image. Returns its status: on trial."""
        progress = progress or (lambda text: None)
        deadline = time.time() + (self.patience if patience is None else patience)
        while True:
            status = self.status(address, patience=max(1, deadline - time.time()))
            if status.state == TRIAL and status.update_id == bundle.update_id:
                return status
            if status.state != RESTARTING:
                raise UpdateError("the node is not on trial with this update: %s" % status)
            progress("the node is restarting")
            time.sleep(max(2.0, self.gap))

    def confirm(self, address, bundle):
        """Has the node keep the image that is on trial. Returns its status: idle, on the new sequence number."""
        sequence = bundle.field(rtnode_bundle.K_SEQUENCE)
        status = self.command(address, bytes([CONFIRM]) + bundle.update_id,
                              lambda s: s.state != TRIAL and s.sequence == sequence)
        if status.state == TRIAL:
            raise UpdateError("the node does not keep the image: %s" % status)
        if status.sequence != sequence:
            raise UpdateError("the node does not run sequence number %d: %s" % (sequence, status))
        return status

    def cancel(self, address, bundle):
        return self.command(address, bytes([CANCEL]) + bundle.update_id, lambda s: s.update_id != bundle.update_id)


# ─── The command line ───────────────────────────────────────────────────────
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
    parser.add_argument("command", choices=("address", "info", "status", "send", "activate", "confirm", "cancel"))
    parser.add_argument("arguments", nargs="*", metavar="[BUNDLE] NODE")
    parser.add_argument("--storage", default=os.path.expanduser("~/.rtnode-update"), help="where the updater keeps its identity")
    parser.add_argument("--rns-config", default=None, help="Reticulum's configuration directory (default: Reticulum's own default)")
    parser.add_argument("--gap", type=float, default=None, help="seconds between two messages (default %.2f, or what --airtime works out to)" % BACKBONE_GAP)
    parser.add_argument("--airtime", type=float, default=None, metavar="PERCENT",
                        help="over LoRa: the share of time the update's messages may be on air; needs --sf and --bw")
    parser.add_argument("--sf", type=int, default=None, help="over LoRa: the spreading factor")
    parser.add_argument("--bw", type=float, default=None, metavar="KHZ", help="over LoRa: the bandwidth in kHz")
    parser.add_argument("--cr", type=int, default=5, help="over LoRa: the coding rate, 5 to 8 (default 5)")
    parser.add_argument("--trial", type=int, default=0, metavar="MINUTES", help="activate: the trial's length (default: the node's, 6 hours)")
    parser.add_argument("--no-confirm", action="store_true", help="activate: start the image and leave it on trial")
    parser.add_argument("--patience", type=float, default=6 * 3600, metavar="SECONDS",
                        help="how long to keep asking a node that does not answer (default 6 hours)")
    args = parser.parse_args(argv)

    def log(text):
        print("%s %s" % (time.strftime("%H:%M:%S"), text), file=sys.stderr, flush=True)

    try:
        gap = args.gap
        if args.airtime is not None:
            if args.sf is None or args.bw is None or not 0 < args.airtime <= 100:
                raise UpdateError("--airtime takes a percentage, and --sf and --bw")
            piece = lora_airtime(483, args.sf, args.bw * 1000.0, args.cr)
            if gap is None:
                gap = piece * 100.0 / args.airtime
            log("a full message is %.0f ms on air; one every %.1f s keeps to %.1f %%" % (piece * 1000, gap, args.airtime))

        wants_bundle = args.command in ("send", "activate", "confirm", "cancel")
        expected = (2 if wants_bundle else 0 if args.command == "address" else 1)
        if len(args.arguments) != expected:
            raise UpdateError("%s takes %s" % (args.command, "BUNDLE NODE" if wants_bundle else "NODE" if expected else "nothing"))
        bundle = rtnode_bundle.Bundle.from_bytes(open(args.arguments[0], "rb").read()) if wants_bundle else None

        updater = Updater(args.storage, args.rns_config, log=log)
        updater.patience = args.patience
        if gap is not None:
            updater.gap = gap
            updater.answer_wait = max(ANSWER_WAIT, 3 * gap)
        if args.command == "address":
            print(updater.address.hex())
            return 0
        address = read_address(args.arguments[-1])
        time.sleep(1.0)        # the interfaces coming up
        updater.announce()

        if args.command == "info":
            print(updater.info(address))
        elif args.command == "status":
            print(updater.status(address))
        elif args.command == "send":
            log(rtnode_bundle.describe(bundle).replace("\n", "\n         "))
            started = time.time()
            status = updater.send_bundle(address, bundle, progress=log)
            print("%s (%d messages, %.0f s)" % (status, updater.sent, time.time() - started))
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
    except (UpdateError, rtnode_bundle.BundleError, OSError) as error:
        print("rtnode_update.py: %s" % error, file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("rtnode_update.py: interrupted; run it again to go on", file=sys.stderr)
        return 130
    return 0


if __name__ == "__main__":
    sys.exit(main())
