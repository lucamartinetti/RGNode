#!/usr/bin/env python3
"""Checks of the firmware update tools that need no radio and no Reticulum.

    python3 tests/update_checks.py

What tools/rgnode_bundle.py makes and refuses (a bundle changed in any part
is not good), its release key file, and the parts of tools/rgnode_update.py
that stand alone: a status and an info read from bytes, the time a message
is on air on LoRa, an address as people write it, and the updater's way
through a transfer, against a node that is a few lines of Python here. The
tools against the node's own code are tests/host_node/run_update.sh.

Needs the `cryptography` and `detools` packages.
"""
import hashlib
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import rgnode_bundle as bundles  # noqa: E402
import rgnode_update as update  # noqa: E402

failed = []


def check(name, condition, detail=""):
    print("%s  %s%s" % ("ok  " if condition else "FAIL", name, "" if condition or not detail else ": %s" % (detail,)))
    if not condition:
        failed.append(name)


def refused(action):
    try:
        action()
    except (bundles.BundleError, update.UpdateError) as error:
        return str(error)
    return None


def images():
    base = bytes((i * 7 + (i >> 5)) & 0xFF for i in range(30000))
    new = bytearray(base)
    new[2000:2000] = os.urandom(300)
    new[9000:12000] = os.urandom(3000)
    new += os.urandom(9000)
    return base, bytes(new)


def bundle_checks(work):
    key = bundles.private_key_from_seed(bytes(range(32)))
    public = bundles.public_bytes(key)
    base, new = images()
    delta = bundles.make_bundle(key, "heltec_v4", 12, new, base=base, label="v1.0.55")
    whole = bundles.make_bundle(key, "heltec_v4", 13, new)
    check("a difference is smaller than the whole", len(delta.payload) < len(whole.payload) < len(new),
          "%d, %d, %d" % (len(delta.payload), len(whole.payload), len(new)))
    check("a bundle its key made is good", refused(lambda: bundles.check_bundle(delta, public, base=base, new=new)) is None)
    check("a whole image is good from nothing", refused(lambda: bundles.check_bundle(whole, public, base=b"", new=new)) is None)
    again = bundles.Bundle.from_bytes(delta.to_bytes())
    check("a bundle is read back from its file as it was written", again.manifest == delta.manifest and again.payload == delta.payload
          and again.update_id == hashlib.sha256(delta.manifest).digest()[:4])
    check("the same images and number give the same bundle", bundles.make_bundle(key, "heltec_v4", 12, new, base=base, label="v1.0.55").to_bytes() == delta.to_bytes())

    other = bundles.public_bytes(bundles.private_key_from_seed(bytes(range(1, 33))))
    check("another key does not vouch for it", "signed by key" in (refused(lambda: bundles.check_bundle(delta, other)) or ""))
    check("another base is not its base", "base image" in (refused(lambda: bundles.check_bundle(delta, public, base=new)) or ""))
    check("another image is not its image", refused(lambda: bundles.check_bundle(delta, public, base=base, new=base)) is not None)

    # Any byte of the file changed: not a good bundle. (Every 37th byte is tried, and the first 400.)
    data = bytearray(delta.to_bytes())
    unnoticed = []
    for at in list(range(0, min(400, len(data)))) + list(range(400, len(data), 37)):
        data[at] ^= 0x04
        try:
            bundles.check_bundle(bundles.Bundle.from_bytes(bytes(data)), public, base=base)
            unnoticed.append(at)
        except (bundles.BundleError, UnicodeDecodeError):
            pass
        data[at] ^= 0x04
    check("a bundle with a bit changed anywhere is refused", not unnoticed, "unnoticed at %s" % unnoticed[:10])
    check("a file cut short is refused", refused(lambda: bundles.Bundle.from_bytes(delta.to_bytes()[:200])) is not None)
    check("a file that is no bundle is refused", refused(lambda: bundles.Bundle.from_bytes(b"not a bundle at all")) is not None)

    check("sequence number 0 is not made", refused(lambda: bundles.make_bundle(key, "heltec_v4", 0, new)) is not None)
    check("a board name too long is not made", refused(lambda: bundles.make_bundle(key, "b" * 25, 1, new)) is not None)
    check("an empty image is not made", refused(lambda: bundles.make_bundle(key, "heltec_v4", 1, b"")) is not None)

    # The release key's file.
    path = os.path.join(work, "release.key")
    bundles.save_private_key(key, path, b"a passphrase")
    check("the key file is for its owner alone", os.stat(path).st_mode & 0o077 == 0)
    check("the key comes back with its passphrase", bundles.public_bytes(bundles.load_private_key(path, b"a passphrase")) == public)
    check("not with another", refused(lambda: bundles.load_private_key(path, b"another")) is not None)
    check("not without one", "passphrase" in (refused(lambda: bundles.load_private_key(path, None)) or ""))
    check("a key file is not overwritten", isinstance(_raises(lambda: bundles.save_private_key(key, path, None)), FileExistsError))
    check("the key's id is the start of its public key's hash", bundles.key_id(public) == hashlib.sha256(public).digest()[:8] == delta.key_id)

    # The command line, end to end.
    for name, content in (("old.bin", base), ("new.bin", new)):
        with open(os.path.join(work, name), "wb") as f:
            f.write(content)
    plain = os.path.join(work, "plain.key")
    out = os.path.join(work, "update.rgfw")
    quiet = _quietly(lambda: bundles.main(["keygen", plain, "--no-passphrase"]))
    made = _quietly(lambda: bundles.main(["make", "--key", plain, "--board", "heltec_v4", "--sequence", "3", "--label", "test",
                                          "--base", os.path.join(work, "old.bin"), "--new", os.path.join(work, "new.bin"), "-o", out]))
    public_hex = bundles.public_bytes(bundles.load_private_key(plain)).hex()
    verified = _quietly(lambda: bundles.main(["verify", out, "--pubkey", public_hex, "--base", os.path.join(work, "old.bin")]))
    wrong = _quietly(lambda: bundles.main(["verify", out, "--pubkey", public.hex()]))
    check("keygen, make, verify on the command line", (quiet, made, verified) == (0, 0, 0) and wrong == 1, "%s" % ((quiet, made, verified, wrong),))
    return delta, base, new


def _raises(action):
    try:
        action()
    except Exception as error:   # noqa: BLE001 - the kind is what is asked for
        return error
    return None


def _quietly(action):
    saved = sys.stdout, sys.stderr
    sys.stdout = sys.stderr = open(os.devnull, "w")
    try:
        return action()
    finally:
        sys.stdout.close()
        sys.stdout, sys.stderr = saved


def message_checks():
    status = update.Status(bytes([0x10, 3, 9, 0x05]) + struct.pack(">I4sHHI", 7, b"\xaa\xbb\xcc\xdd", 4, 0x00FF, 0x01020304))
    check("a status read from its 20 bytes", (status.state, status.reason, status.flags, status.sequence, status.update_id, status.progress,
                                             status.pieces, status.ticket)
          == (update.RECEIVING, 9, 5, 7, b"\xaa\xbb\xcc\xdd", 4, 0x00FF, 0x01020304))
    text = str(status)
    check("and said in words", "receiving" in text and "4 blocks stored" in text and "fell back" in text and "charging" in text, text)
    info = update.Info(bytes([0x11, 1, 1]) + struct.pack(">I", 1612464) + bytes(range(8)) + struct.pack(">I", 7) + bytes([9]) + b"heltec_v4")
    check("an info read from its bytes", (info.hash_known, info.slot, info.image_size, info.image_hash, info.sequence, info.board)
          == (True, 1, 1612464, bytes(range(8)), 7, "heltec_v4"))
    check("every state and reason the firmware has is named", len(update.STATES) == 11 and len(update.REASONS) == 20)

    # Settings (NodeSettings.h): values as the command line writes them, and as a node answers.
    values = (update.encode_setting("bluetooth", "on") + update.encode_setting("transit_limit_1h_percent", "9.5")
              + update.encode_setting("advert_latitude", "-45.5") + update.encode_setting("telemetry_requester0", "none")
              + update.encode_setting("name", "terrace") + update.encode_setting("backbone1_port", "4242"))
    check("settings' values as a node takes them",
          values == bytes.fromhex("060101" "37015f" "5104fd49b9a0" "6200" "010774657272616365" "15021092"), values.hex())
    read = {update.SETTING_BY_NUMBER[number][1]: update.decode_setting(number, value) for number, value in update.read_values(values)}
    check("and read back", read == {"bluetooth": "on", "transit_limit_1h_percent": "9.5", "advert_latitude": "-45.500000",
                                    "telemetry_requester0": "none", "name": "terrace", "backbone1_port": "4242"}, str(read))
    answer = update.Values(bytes([0x12, 0x04, 1, 1, 0x05, 0xFF, 0x42, 1, 0]))
    check("a node's answer: a secret as set or not, and a setting it does not have",
          [(number, update.decode_setting(number, value)) for number, value in answer.values]
          == [(0x04, "set (not shown)"), (0x05, "not on this node"), (0x42, "not set")])
    for name, text in (("lora_spreading_factor", "13"), ("bluetooth", "maybe"), ("no_such_setting", "1"), ("mdns_hostname", "x" * 33),
                       ("transit_limit_1h_percent", "26"), ("advert_longitude", "181"), ("telemetry_requester1", "0011"), ("name", "a\nb")):
        check("%s does not take %r" % (name, text[:8]), refused(lambda: update.encode_setting(name, text)) is not None)
    check("an answer that is cut short is not read", refused(lambda: update.read_values(bytes([0x01, 5, 0x61]))) is not None)
    trial = update.Status(bytes([0x10, update.SETTINGS_TRIAL, 0, 0]) + struct.pack(">I4sHHI", 3, b"\xaa\xbb\xcc\xdd", 57, 0, 1))
    check("a change of settings on trial, in words", "on trial" in str(trial) and "aabbccdd" in str(trial) and "57 minutes" in str(trial), str(trial))
    refusal = update.Status(bytes([0x10, 0, update.BAD_SETTING, update.FLAG_SETTINGS_REVERTED]) + struct.pack(">I4sHHI", 3, bytes(4), 0x32, 0, 1))
    check("a refused value names its setting; a change undone is said",
          "lora_spreading_factor" in str(refusal) and "was undone" in str(refusal), str(refusal))

    address = bytes(range(16))
    for written in (address.hex(), "<%s>" % address.hex(), address.hex(":"), address.hex().upper()):
        check("an address written as %s" % written[:12], update.read_address(written) == address)
    check("not an address", refused(lambda: update.read_address("0011")) is not None)

    # A full message is 483 bytes: two LoRa frames. At SF8, 250 kHz, 4/5 that is 704 ms.
    on_air = update.lora_airtime(483, 8, 250000, 5)
    check("a full message's time on air at SF8 and 250 kHz", abs(on_air - 0.704) < 0.002, "%.4f s" % on_air)
    check("one frame is less than two", update.lora_airtime(200, 8, 250000) < update.lora_airtime(255, 8, 250000) < on_air)
    check("a slower setting takes longer", update.lora_airtime(483, 10, 125000) > 6 * on_air)


class Node:
    """As much of a node as the updater's way through a transfer needs: it keeps what it is
    sent and answers with a status. Some pieces are lost on the way to it."""

    def __init__(self, bundle, lose=()):
        self.bundle = bundle
        self.lose = set(lose)          # (block, piece) pairs lost the first time they are sent
        self.manifest = bytearray()
        self.blocks = {}               # block -> {piece: bytes}
        self.stored = set()
        self.state = update.IDLE
        self.statuses = []
        self.pieces_seen = 0
        self.ticket = 0x5EED0001
        self.old_tickets = 0

    def status(self):
        first_missing = next((b for b in range(self.bundle.blocks) if b not in self.stored), self.bundle.blocks)
        in_hand = max(self.blocks) if self.blocks else update.NO_BLOCK
        pieces = sum(1 << i for i in self.blocks.get(in_hand, {})) if self.blocks else 0
        progress = len(self.manifest) if self.state == update.OFFERED else first_missing
        own = self.bundle.update_id if self.state != update.IDLE else bytes(4)
        reason = update.OLD_TICKET if self.old_tickets else 0
        return update.Status(bytes([update.STATUS, self.state, reason, 0]) + struct.pack(">I4sHHI", 0, own, progress, pieces if in_hand == first_missing else 0, self.ticket))

    def take(self, data):
        """An update message's custom data. Returns whether a status is due."""
        kind = data[0] & 0x7F
        if kind == update.OFFER:
            total, offset, ticket = struct.unpack(">HHI", data[5:13])
            if offset == 0 and self.state == update.IDLE:
                if ticket != self.ticket:
                    self.old_tickets += 1
                    return True
                self.ticket += 1
            if offset == len(self.manifest):
                self.manifest += data[13:]
                self.state = update.OFFERED
            if len(self.manifest) == total:
                assert bytes(self.manifest) == self.bundle.manifest
                self.state = update.RECEIVING
                return True
            return False
        if kind == update.DATA:
            block, piece = struct.unpack(">HB", data[5:8])
            self.pieces_seen += 1
            if (block, piece) in self.lose:
                self.lose.discard((block, piece))
            elif block not in self.stored:
                self.blocks = {block: self.blocks.get(block, {})}
                self.blocks[block][piece] = data[8:]
                length = min(update.BLOCK_SIZE, len(self.bundle.payload) - block * update.BLOCK_SIZE)
                if len(self.blocks[block]) == (length + update.PIECE_SIZE - 1) // update.PIECE_SIZE:
                    whole = b"".join(self.blocks[block][i] for i in sorted(self.blocks[block]))
                    assert whole == self.bundle.payload[block * update.BLOCK_SIZE:(block + 1) * update.BLOCK_SIZE]
                    self.stored.add(block)
                    self.blocks = {}
                    if len(self.stored) == self.bundle.blocks:
                        self.state = update.READY
            return bool(data[0] & update.REPORT)
        return kind == update.STATUS_REQUEST


def updater_for(node):
    """An Updater that has no Reticulum under it: what it sends goes to `node`."""
    updater = update.Updater.__new__(update.Updater)
    updater.gap = 0
    updater.answer_wait = 0.01
    updater.ask_again_after = (0.01,)
    updater.patience = 5
    updater.sent = 0
    updater.path_asked = {}
    updater.log = lambda text: None
    pending = []
    updater._node = lambda address, timeout: "node"
    updater.refresh_path = lambda address: None
    updater.slowed = 0

    def slow_down(progress):
        updater.slowed += 1
    updater.slow_down = slow_down

    updater.tickets = {}

    def send(_, data):
        updater.sent += 1
        if node.take(data):
            status = node.status()
            updater.tickets[b"n" * 16] = status.ticket
            pending.append(status)
    updater.send = send
    updater.wait_answer = lambda address, since, seconds, kind=update.Status: pending.pop(0) if pending else None
    return updater


def transfer_checks(delta):
    pieces = (len(delta.payload) + update.PIECE_SIZE - 1) // update.PIECE_SIZE
    offers = (len(delta.manifest) + update.PIECE_SIZE - 1) // update.PIECE_SIZE

    node = Node(delta)
    updater = updater_for(node)
    status = updater.send_bundle(b"n" * 16, delta)
    check("a transfer ends with the node ready", status.state == update.READY and len(node.stored) == delta.blocks and updater.slowed == 0)
    check("and takes a piece a message, an offer and one status request", updater.sent == pieces + offers + 1 and node.pieces_seen == pieces,
          "%d messages for %d pieces and %d parts of the manifest" % (updater.sent, pieces, offers))

    lost = [(0, 3), (0, 15), (1, 0), (delta.blocks - 1, 0)]
    node = Node(delta, lose=lost)
    updater = updater_for(node)
    status = updater.send_bundle(b"n" * 16, delta)
    check("pieces lost on the way are sent again, and only those", status.state == update.READY and node.pieces_seen == pieces + len(lost),
          "%d pieces sent for %d" % (node.pieces_seen, pieces))
    check("and the updater slows down for each block it had to send again", updater.slowed == 3, "%d times" % updater.slowed)

    # A node that does not answer: its path is asked for again, and the updater announces
    # itself again, each no more often than its own interval.
    silent = update.Updater.__new__(update.Updater)
    silent.path_asked = {}
    asked, announced = [], []

    class Transport:
        @staticmethod
        def request_path(address):
            asked.append(address)

    class Reticulum:
        pass
    Reticulum.Transport = Transport
    silent.RNS = Reticulum

    class Router:
        @staticmethod
        def announce(address):
            announced.append(address)
    silent.router = Router
    silent.address = b"u" * 16
    silent.announce()
    for _ in range(3):
        update.Updater.refresh_path(silent, b"n" * 16)
    check("a node that does not answer has its path asked for again, once in a while", len(asked) == 1, "%d times" % len(asked))
    check("and the updater does not announce again at once", len(announced) == 1, "%d announces" % len(announced))
    silent.announced_at -= update.ANNOUNCE_AGAIN_EVERY
    silent.path_asked[b"n" * 16] -= update.PATH_REQUEST_EVERY
    update.Updater.refresh_path(silent, b"n" * 16)
    check("after a minute of silence it does, so that a node that restarted hears it", len(announced) == 2 and len(asked) == 2,
          "%d announces, %d path requests" % (len(announced), len(asked)))

    plain = update.Updater.__new__(update.Updater)
    plain.gap = update.BACKBONE_GAP
    said = []
    for _ in range(8):
        update.Updater.slow_down(plain, said.append)
    check("slowing down doubles the gap, up to a second", plain.gap == update.SLOWEST_BACKBONE_GAP and len(said) == 5, "%s, said %d times" % (plain.gap, len(said)))
    plain.gap = 14.0
    update.Updater.slow_down(plain, said.append)
    check("a gap set by airtime is left alone", plain.gap == 14.0)

    # A node that has part of it already: the updater goes on from there.
    node = Node(delta)
    node.manifest = bytearray(delta.manifest)
    node.state = update.RECEIVING
    node.stored = {0, 1}
    updater = updater_for(node)
    status = updater.send_bundle(b"n" * 16, delta)
    stored_pieces = 2 * update.PIECES_PER_BLOCK
    check("a transfer taken up again sends only what is missing", status.state == update.READY and node.pieces_seen == pieces - stored_pieces,
          "%d pieces sent, %d were there" % (node.pieces_seen, stored_pieces))

    # A node that says no.
    node = Node(delta)
    node.status = lambda: update.Status(bytes([update.STATUS, update.FAILED, 6, 0]) + struct.pack(">I4sHHI", 20, bytes(4), 0, 0, 1))
    node.take = lambda data: True
    updater = updater_for(node)
    said = refused(lambda: updater.send_bundle(b"n" * 16, delta))
    check("a node's refusal ends the transfer with its reason", said is not None and "sequence number not higher" in said, said or "no error")


class CommandNode:
    """A node as far as tickets go: it takes a command with its ticket, and draws a new one
    for every command that carried it. `lose_answers` answers are lost on the way back."""

    def __init__(self, lose_answers=0):
        self.ticket = 0xA0
        self.state = update.READY
        self.taken = 0
        self.lose_answers = lose_answers

    def status(self, reason=0):
        return update.Status(bytes([update.STATUS, self.state, reason, 0]) + struct.pack(">I4sHHI", 3, b"\x01\x02\x03\x04", 0, 0, self.ticket))

    def take(self, data):
        if data[0] == update.STATUS_REQUEST:
            return self.status()
        ticket = struct.unpack(">I", data[-4:])[0]
        if ticket != self.ticket:
            return self.status(update.OLD_TICKET)
        self.ticket += 1
        self.taken += 1
        if data[0] == update.ACTIVATE:
            self.state = update.RESTARTING
        return self.status()


def command_updater(node, cached=None):
    updater = update.Updater.__new__(update.Updater)
    updater.gap = 0
    updater.answer_wait = 0.01
    updater.ask_again_after = (0.01,)
    updater.patience = 5
    updater.log = lambda text: None
    updater.tickets = {} if cached is None else {b"n" * 16: cached}
    updater._node = lambda address, timeout: "node"
    updater.refresh_path = lambda address: None
    pending = []

    def send(_, data):
        status = node.take(data)
        if node.lose_answers:
            node.lose_answers -= 1
            return
        updater.tickets[b"n" * 16] = status.ticket
        pending.append(status)
    updater.send = send
    updater.wait_answer = lambda address, since, seconds, kind=update.Status: pending.pop(0) if pending else None
    return updater


def ticket_checks():
    bundle = type("B", (), {"update_id": b"\x01\x02\x03\x04", "field": lambda self, key: 3})()
    node = CommandNode()
    status = command_updater(node).activate(b"n" * 16, bundle)
    check("with no ticket in hand the updater asks for a status first", status.state == update.RESTARTING and node.taken == 1)

    node = CommandNode()
    status = command_updater(node, cached=0x10).activate(b"n" * 16, bundle)
    check("a ticket that is no longer the node's: the command goes again with the new one", status.state == update.RESTARTING and node.taken == 1)

    node = CommandNode(lose_answers=1)
    status = command_updater(node, cached=node.ticket).activate(b"n" * 16, bundle)
    check("an answer lost: the copy sent again is not taken, and its answer shows the first was",
          status.state == update.RESTARTING and status.reason == update.OLD_TICKET and node.taken == 1)

    node = CommandNode()
    node.take = lambda data: node.status(update.OLD_TICKET) if data[0] != update.STATUS_REQUEST else node.status()
    said = refused(lambda: command_updater(node, cached=1).activate(b"n" * 16, bundle))
    check("a node that never takes the ticket ends in an error, not a loop", said is not None and "ticket" in said, said or "no error")


with tempfile.TemporaryDirectory() as work:
    delta, base, new = bundle_checks(work)
message_checks()
transfer_checks(delta)
ticket_checks()
print("%d not as they should be" % len(failed) if failed else "all as they should be")
sys.exit(1 if failed else 0)
