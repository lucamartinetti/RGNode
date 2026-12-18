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
import threading
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "native"))
import fw_programs as programs  # noqa: E402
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


def address_aware_checks(work):
    """Payload format 2: an address map in front of the difference."""
    key = bundles.private_key_from_seed(bytes(range(32)))
    public = bundles.public_bytes(key)
    aware_format = bundles.PAYLOAD_XZ_DETOOLS_ADDRESSES
    base, new = programs.aware_images()
    plain = bundles.make_bundle(key, "heltec_v4", 5, new, base=base)
    aware = bundles.make_bundle(key, "heltec_v4", 5, new, base=base, payload_format=aware_format)
    check("an address-aware difference is smaller than the plain one", len(aware.payload) < 0.9 * len(plain.payload),
          "%d, %d" % (len(aware.payload), len(plain.payload)))
    check("it is good, and says its format", refused(lambda: bundles.check_bundle(aware, public, base=base, new=new)) is None
          and aware.field(bundles.K_PAYLOAD_FORMAT) == aware_format and plain.field(bundles.K_PAYLOAD_FORMAT) == bundles.PAYLOAD_XZ_DETOOLS
          and "address-aware" in bundles.describe(aware) and "address-aware" not in bundles.describe(plain))
    patch = bundles.decompress(aware.payload)
    address_map, size = bundles.AddressMap.unpack(patch, len(base))
    check("its payload: the map, then a patch for the base rewritten with it",
          bundles.apply_payload(base, patch, aware_format) == new and bundles.apply_patch(address_map.rewrite(base), patch[size:]) == new
          and address_map.pack() == patch[:size])
    check("the same images give the same bundle", bundles.make_bundle(key, "heltec_v4", 5, new, base=base, payload_format=aware_format).to_bytes()
          == aware.to_bytes())
    check("not for another base", "base image" in (refused(lambda: bundles.check_bundle(aware, public, base=new)) or ""))
    check("not without a base", "needs a base" in (refused(lambda: bundles.make_bundle(key, "heltec_v4", 5, new, payload_format=aware_format)) or ""))
    check("not from images that are no ESP32-S3 app images",
          "ESP32-S3" in (refused(lambda: bundles.make_bundle(key, "heltec_v4", 5, new, base=images()[0], payload_format=aware_format)) or "")
          and "ESP32-S3" in (refused(lambda: bundles.make_bundle(key, "heltec_v4", 5, images()[0], base=base, payload_format=aware_format)) or ""))
    check("a payload format the tool does not know is not made", refused(lambda: bundles.make_bundle(key, "heltec_v4", 5, new, base=base, payload_format=3)) is not None)

    # Nothing the map says can give another image: the patch is made against what the map makes of the base.
    moves = address_map.moves
    for name, other in (("a map that says nothing moved", bundles.AddressMap(address_map.regions, address_map.ranges, [])),
                        ("a map with moves that are not the real ones", bundles.AddressMap(address_map.regions, address_map.ranges,
                                                                                         [(address, 4 * (i % 7) - 12) for i, (address, _) in enumerate(moves)])),
                        ("a map without ranges", bundles.AddressMap(address_map.regions, [], moves)),
                        ("a map that takes everything for code", bundles.AddressMap([(o, n, a, 1) for o, n, a, _ in address_map.regions],
                                                                                    [(0, 0xFFFFFFFF)], moves))):
        with_it = other.pack() + bundles.make_patch(other.rewrite(base), new)
        check("%s still gives the image" % name, bundles.apply_payload(base, with_it, aware_format) == new)
    for name, wrong in (("no map", patch[size:]), ("a map cut short", patch[:size - 3]), ("a map of another version", b"RGA\x02" + patch[4:]),
                        ("a map with moves out of order", patch[:size - 16] + patch[size - 8:size] + patch[size - 16:size - 8] + patch[size:]),
                        ("a map with a region past the base", patch[:12 + 4] + struct.pack("<I", len(base)) + patch[12 + 8:])):
        check("%s is refused" % name, refused(lambda: bundles.apply_payload(base, wrong, aware_format)) is not None)

    # The build tool cuts and orders an image's segments as suits its layout: the moves are found all the same.
    _, cut = programs.aware_images(cut=40)
    aware_cut = bundles.make_bundle(key, "heltec_v4", 5, cut, base=base, payload_format=aware_format)
    plain_cut = bundles.make_bundle(key, "heltec_v4", 5, cut, base=base)
    back = bundles.make_bundle(key, "heltec_v4", 6, base, base=cut, payload_format=aware_format)
    plain_back = bundles.make_bundle(key, "heltec_v4", 6, base, base=cut)
    check("images whose segments are cut and ordered differently: the moves are found",
          len(aware_cut.payload) < 0.9 * len(plain_cut.payload) and len(back.payload) < 0.9 * len(plain_back.payload)
          and len(aware_cut.payload) < len(aware.payload) + 48,
          "%d against %d plain, back %d against %d; with the same segments %d"
          % (len(aware_cut.payload), len(plain_cut.payload), len(back.payload), len(plain_back.payload), len(aware.payload)))
    check("and the bundles are good", refused(lambda: bundles.check_bundle(aware_cut, public, base=base, new=cut)) is None
          and refused(lambda: bundles.check_bundle(back, public, base=cut, new=base)) is None)

    # A larger program, and one changed in many places.
    large_base, large_new = programs.aware_images(functions_count=600, seed=5)
    large = bundles.make_bundle(key, "heltec_v4", 7, large_new, base=large_base, payload_format=aware_format)
    large_plain = bundles.make_bundle(key, "heltec_v4", 7, large_new, base=large_base)
    check("a larger program: less than half of the plain difference", len(large.payload) < 0.5 * len(large_plain.payload),
          "%d, %d" % (len(large.payload), len(large_plain.payload)))
    most = bundles.ADDRESS_MOVES_MAX
    try:
        bundles.ADDRESS_MOVES_MAX = 6                 # more moves than a map holds: the ones that say the most are kept
        few = bundles.make_bundle(key, "heltec_v4", 7, large_new, base=large_base, payload_format=aware_format)
    finally:
        bundles.ADDRESS_MOVES_MAX = most
    few_moves = bundles.AddressMap.unpack(bundles.decompress(few.payload), len(large_base))[0].moves
    all_moves = bundles.AddressMap.unpack(bundles.decompress(large.payload), len(large_base))[0].moves
    check("more moves than a map holds: the map is full, the bundle good and still the smaller",
          len(all_moves) > 6 == len(few_moves) and refused(lambda: bundles.check_bundle(few, public, base=large_base, new=large_new)) is None
          and len(large.payload) <= len(few.payload) < len(large_plain.payload),
          "%d moves kept of %d; %d bytes, %d with all, %d plain" % (len(few_moves), len(all_moves), len(few.payload), len(large.payload), len(large_plain.payload)))
    same = bundles.make_bundle(key, "heltec_v4", 8, base, base=base, payload_format=aware_format)
    check("an image onto itself", refused(lambda: bundles.check_bundle(same, public, base=base, new=base)) is None)
    other_program = programs.program(*programs.program_parts(30, 77))
    unrelated = bundles.make_bundle(key, "heltec_v4", 9, other_program, base=base, payload_format=aware_format)
    check("an image that has nothing of the base", refused(lambda: bundles.check_bundle(unrelated, public, base=base, new=other_program)) is None)

    # The command line keeps the smaller of the two.
    paths = {}
    for name, content in (("old.bin", base), ("new.bin", new), ("flat-old.bin", images()[0])):
        paths[name] = os.path.join(work, "aware-" + name)
        with open(paths[name], "wb") as f:
            f.write(content)
    key_path = os.path.join(work, "aware.key")
    out = os.path.join(work, "aware.rgfw")
    _quietly(lambda: bundles.main(["keygen", key_path, "--no-passphrase"]))
    common = ["make", "--key", key_path, "--board", "heltec_v4", "--sequence", "3", "-o", out]
    made = _quietly(lambda: bundles.main(common + ["--base", paths["old.bin"], "--new", paths["new.bin"], "--address-aware"]))
    with open(out, "rb") as f:
        chosen = bundles.Bundle.from_bytes(f.read())
    check("make --address-aware on the command line", made == 0 and chosen.field(bundles.K_PAYLOAD_FORMAT) == aware_format
          and len(chosen.payload) == len(aware.payload))
    made = _quietly(lambda: bundles.main(common + ["--base", paths["old.bin"], "--new", paths["old.bin"], "--address-aware"]))
    with open(out, "rb") as f:
        chosen = bundles.Bundle.from_bytes(f.read())
    check("it keeps the plain difference when that is no larger", made == 0 and chosen.field(bundles.K_PAYLOAD_FORMAT) == bundles.PAYLOAD_XZ_DETOOLS)
    check("and wants a base", _quietly(lambda: bundles.main(common + ["--new", paths["new.bin"], "--address-aware"])) != 0)


def outcome(action):
    """What an action returns, or the updater's error in words."""
    try:
        return action()
    except update.UpdateError as error:
        return str(error)


def is_state(status, state):
    return isinstance(status, update.Status) and status.state == state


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

    def __init__(self, bundle, lose=(), lose_parts=(), echo=False):
        self.bundle = bundle
        self.lose = set(lose)          # (block, piece) pairs lost the first time they are sent
        self.lose_parts = set(lose_parts)   # offsets of manifest parts lost the first time they are sent
        self.echo = echo               # each status comes after the one before, sent again (a late answer)
        self.unknown = False           # a later part of an offer the node did not have the start of
        self.last = None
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
        reason = update.OLD_TICKET if self.old_tickets else update.UNKNOWN_UPDATE if self.unknown else 0
        return update.Status(bytes([update.STATUS, self.state, reason, 0]) + struct.pack(">I4sHHI", 0, own, progress, pieces if in_hand == first_missing else 0, self.ticket))

    def take(self, data):
        """An update message's custom data. Returns whether a status is due."""
        kind = data[0] & 0x7F
        if kind == update.OFFER:
            total, offset, ticket = struct.unpack(">HHI", data[5:13])
            if offset in self.lose_parts:
                self.lose_parts.discard(offset)
                return False
            if offset > 0 and self.state == update.IDLE:
                self.unknown = True
                return True
            if offset == 0 and self.state == update.IDLE:
                if ticket != self.ticket:
                    self.old_tickets += 1
                    return True
                self.ticket += 1
                self.unknown = False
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


def bare_updater():
    """An Updater with what __init__ sets, without Reticulum and LXMF."""
    updater = update.Updater.__new__(update.Updater)
    updater.log = lambda text: None
    updater.arrived = threading.Condition()
    updater.answers = {}
    updater.tickets = {}
    updater.sent = 0
    updater.path_asked = {}
    updater.hours = None
    updater.waited_for_hours = 0.0
    updater.delivery = "packet"
    updater.links = {}
    updater.learn_answers()
    return updater


def answer(updater, status):
    """A status as the LXMF delivery callback takes it."""
    with updater.arrived:
        updater.tickets[b"n" * 16] = status.ticket
        updater.answers.setdefault(b"n" * 16, []).append((time.time(), status))
        updater.arrived.notify_all()


def updater_for(node):
    """An Updater that has no Reticulum under it: what it sends goes to `node`."""
    updater = bare_updater()
    updater.gap = 0
    updater.answer_wait = 0.01
    updater.ask_again_after = (0.01,)
    updater.patience = 5
    updater._node = lambda address, timeout: "node"
    updater.refresh_path = lambda address: None
    updater.slowed = 0

    def slow_down(progress):
        updater.slowed += 1
    updater.slow_down = slow_down

    def send(_, data, link=False):
        updater.sent += 1
        if node.take(data):
            if node.echo and node.last is not None:
                answer(updater, node.last)
            node.last = node.status()
            answer(updater, node.last)
    updater.send = send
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
    silent.announces = 0
    silent.announcing = "again"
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

    # The first part of the manifest lost on the way: the node knows nothing of the parts
    # after it, and says so. The offer goes again.
    node = Node(delta, lose_parts=[0])
    updater = updater_for(node)
    said = refused(lambda: updater.send_bundle(b"n" * 16, delta))
    check("a first part of the manifest lost: the offer goes again", said is None and node.state == update.READY
          and updater.sent == pieces + 2 * offers + 1, said or "%d messages" % updater.sent)

    # Every status comes in twice, the second one late, as the answers to a message sent
    # twice do: the late one, which says all the status the updater went by says, is not
    # taken for the answer to what it sent after.
    node = Node(delta, echo=True)
    updater = updater_for(node)
    status = updater.send_bundle(b"n" * 16, delta)
    check("a late answer is not taken for the answer to the next message", status.state == update.READY
          and node.pieces_seen == pieces and updater.sent == pieces + offers + 1,
          "%d messages, %d pieces for %d" % (updater.sent, node.pieces_seen, pieces))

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

    def __init__(self, lose_answers=0, falls_back=False, late=False):
        self.ticket = 0xA0
        self.state = update.READY
        self.flags = 0
        self.taken = 0
        self.lose_answers = lose_answers
        self.falls_back = falls_back   # the image started fails at once: the node is back before the copy comes
        self.late = late               # before the answer to a command, a status of before it comes in late
        self.stale = []                # statuses that come in before the next answer, from another way

    def status(self, reason=0):
        return update.Status(bytes([update.STATUS, self.state, reason, self.flags]) + struct.pack(">I4sHHI", 3, b"\x01\x02\x03\x04", 0, 0, self.ticket))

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
            if self.falls_back:
                # It restarts into the image, which fails; the old one starts with a new ticket.
                self.state, self.flags, self.ticket = update.READY, update.FLAG_FELL_BACK, self.ticket + 0x100
        if data[0] == update.CONFIRM:
            self.state = update.IDLE
        return self.status()


def command_updater(node, cached=None):
    updater = bare_updater()
    updater.gap = 0
    updater.answer_wait = 0.01
    updater.ask_again_after = (0.01,)
    updater.patience = 5
    if cached is not None:
        updater.tickets[b"n" * 16] = cached
    updater._node = lambda address, timeout: "node"
    updater.refresh_path = lambda address: None

    def send(_, data, link=False):
        before = node.status()
        status = node.take(data)
        if node.lose_answers:
            node.lose_answers -= 1
            return
        if node.late and data[0] != update.STATUS_REQUEST:
            answer(updater, before)
        while node.stale:
            answer(updater, node.stale.pop(0))
        answer(updater, status)
    updater.send = send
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

    node = CommandNode(lose_answers=1, falls_back=True)
    said = refused(lambda: command_updater(node, cached=node.ticket).activate(b"n" * 16, bundle))
    check("an answer lost, and the copy finds the trial over: the image is not started a second time",
          said is not None and "fell back" in said and node.taken == 1, said or "no error")

    node = CommandNode()
    node.flags = update.FLAG_FELL_BACK
    status = command_updater(node, cached=0x10).activate(b"n" * 16, bundle)
    check("a node whose last update fell back, sent an old ticket once: the command goes again with the new one",
          status.state == update.RESTARTING and node.taken == 1)

    node = CommandNode(late=True)
    updater = command_updater(node, cached=node.ticket)
    status = outcome(lambda: updater.activate(b"n" * 16, bundle))
    check("a late status that still carries the command's ticket is not taken for its answer",
          is_state(status, update.RESTARTING) and node.taken == 1, str(status))
    node.state = update.TRIAL
    status = outcome(lambda: updater.confirm(b"n" * 16, bundle))
    check("and the same for a confirmation", is_state(status, update.IDLE) and node.taken == 2, str(status))

    node = CommandNode()
    updater = command_updater(node, cached=node.ticket)
    before = node.status()
    updater.activate(b"n" * 16, bundle)
    node.state, node.flags = update.TRIAL, update.FLAG_SELF_TEST
    node.stale.append(before)
    status = outcome(lambda: updater.await_trial(b"n" * 16, bundle))
    check("a status from before an activation, overtaken by its answer, is not taken later", is_state(status, update.TRIAL),
          str(status))

    node = CommandNode()

    def never(data):
        # Each command finds a ticket newer than the one it carries.
        if data[0] == update.STATUS_REQUEST:
            return node.status()
        node.ticket += 1
        return node.status(update.OLD_TICKET)
    node.take = never
    said = refused(lambda: command_updater(node, cached=1).activate(b"n" * 16, bundle))
    check("a node that never takes the ticket ends in an error, not a loop", said is not None and "ticket" in said, said or "no error")


def wait_checks():
    updater = bare_updater()
    updater.answer_wait = update.ANSWER_WAIT
    check("with no answer yet, the first wait is 15 s", updater.first_wait() == 15)
    updater.took(20, True)
    check("answers that take 20 s: twice that", updater.first_wait() == 40)
    updater.took(400, True)
    check("five minutes at most", updater.first_wait() == update.LONGEST_FIRST_WAIT)
    updater.learn_answers()
    updater.took(20, False)
    check("an answer that may be to an earlier copy tells nothing", updater.first_wait() == 15 and updater.round_trips == [])

    node = CommandNode(lose_answers=1)
    updater = command_updater(node)
    updater.ask_again_after = (0.05,)
    updater.status(b"n" * 16)
    check("an answer that came after a copy: no round trip, and the next first wait is the one that brought it",
          updater.copies == 2 and updater.round_trips == [] and updater.first_wait() == 0.05,
          "%d copies, %s, %s" % (updater.copies, updater.round_trips, updater.first_wait()))

    # A node that restarts is silent for a while, not slow: the waits are the short ones,
    # and the wait that brought the answer is not kept.
    node = CommandNode(lose_answers=1)
    updater = command_updater(node)
    updater.ask_again_after = (0.2,)
    updater.waited_long = 0.1
    sent = []
    send = updater.send
    updater.send = lambda to, data, link=False: (sent.append(time.time()), send(to, data))
    updater.status(b"n" * 16, restarting=True)
    check("while the node restarts, the first wait is the short one, and teaches nothing",
          updater.copies == 2 and sent[1] - sent[0] < 0.08 and updater.waited_long == 0.1,
          "%d copies, %.2f s apart, %s" % (updater.copies, sent[1] - sent[0], updater.waited_long))


def link_checks():
    """Which way a message goes (--delivery): over a link to the node, or in a packet of its own."""
    sent = []        # ("link" or "packet", the bytes)
    links = []       # every link set up
    with_path = []   # for each message sent, whether there was a path to the node

    class Transport:
        """The path to the node, as an instance that is no transport node holds it: gone a
        moment after a link that did not come up, and back a moment after it is asked for."""
        path, goes_at, back_at = True, None, None
        asked = []

        @staticmethod
        def has_path(address):
            now = time.time()
            if Transport.goes_at is not None and now >= Transport.goes_at:
                Transport.path, Transport.goes_at = False, None
            if Transport.back_at is not None and now >= Transport.back_at:
                Transport.path, Transport.back_at = True, None
            return Transport.path

        @staticmethod
        def request_path(address):
            Transport.asked.append(time.time())
            Transport.back_at = time.time() + 0.1

    class Link:
        ACTIVE, CLOSED = 2, 4
        comes_up = True
        takes = 0            # seconds until it is up, or closed

        def __init__(self, destination, established_callback=None, closed_callback=None):
            time.sleep(Link.takes)
            self.status = Link.ACTIVE if Link.comes_up else Link.CLOSED
            self.identified = None
            self.torn_down = False
            links.append(self)
            if not Link.comes_up and not Reticulum.transports and Transport.has_path(None):
                Transport.goes_at = time.time() + 0.15
            (established_callback if Link.comes_up else closed_callback)(self)

        def set_packet_callback(self, callback):
            self.callback = callback

        def identify(self, identity):
            self.identified = identity

        def teardown(self):
            self.torn_down = True
            self.status = Link.CLOSED

    class Packet:
        def __init__(self, destination, data):
            self.way = "link" if isinstance(destination, Link) else "packet"
            self.data = data

        def send(self):
            sent.append((self.way, self.data))
            with_path.append(Transport.has_path(None))
            return True

    class Reticulum:
        transports = True    # a transport node keeps its paths

        @staticmethod
        def transport_enabled():
            return Reticulum.transports
    Reticulum.Link, Reticulum.Packet, Reticulum.Transport, Reticulum.Reticulum = Link, Packet, Transport, Reticulum

    class Destination:
        hash = b"n" * 16

    def updater_with(delivery):
        updater = update.Updater.__new__(update.Updater)
        updater.RNS = Reticulum
        updater.delivery = delivery
        updater.links = {}
        updater.identity = "the updater's identity"
        updater.hours = None
        updater.sent = 0
        updater.log = lambda text: None
        del sent[:], links[:], with_path[:], Transport.asked[:]
        Transport.path, Transport.goes_at, Transport.back_at = True, None, None
        return updater

    Link.comes_up = True
    updater = updater_with("auto")
    for _ in range(3):
        updater.send_raw(Destination, b"content")
    check("over a link when one comes up: set up once, the updater shown on it first, the node's address in front of each message",
          len(links) == 1 and links[0].identified == updater.identity and sent == [("link", b"n" * 16 + b"content")] * 3, (len(links), sent))
    updater.refresh_path = lambda address: update.Updater.refresh_path(updater, address)
    updater.path_asked, updater.announcing = {Destination.hash: time.time()}, "never"
    updater.refresh_path(Destination.hash)
    check("one answer that did not come leaves the link", not links[0].torn_down and updater.links[Destination.hash]["link"] is links[0])
    updater.refresh_path(Destination.hash)
    updater.send_raw(Destination, b"content")
    check("a second one closes it, and the next message sets up a new one", links[0].torn_down and len(links) == 2 and sent[-1][0] == "link")
    Link.comes_up = False
    links[1].status = Link.CLOSED
    for _ in range(4):
        updater.send_raw(Destination, b"content")
    check("a node that took a link before is tried on every message while none comes up, and each message goes in a packet meanwhile",
          len(links) == 6 and [way for way, _ in sent[-4:]] == ["packet"] * 4 and sent[-1][1] == b"content", (len(links), sent[-4:]))
    updater.close_links()

    updater = updater_with("auto")
    for _ in range(5):
        updater.send_raw(Destination, b"content")
    check("a node that never took one (firmware up to 2.0.5): two tries, then packets without trying, for ten minutes",
          len(links) == 2 and [way for way, _ in sent] == ["packet"] * 5, (len(links), sent))
    updater.links[Destination.hash]["packets_until"] = time.time() - 1
    Link.comes_up = True
    updater.send_raw(Destination, b"content")
    check("then a link is tried again, and used when it comes up", len(links) == 3 and sent[-1][0] == "link")

    Link.comes_up = False
    updater = updater_with("link")
    for _ in range(3):
        updater.send_raw(Destination, b"content")
    check("told to use links: nothing goes in a packet, and every message tries", len(links) == 3 and sent == [] and updater.sent == 0, (len(links), sent))
    updater = updater_with("packet")
    updater.send_raw(Destination, b"content")
    check("told to use packets: no link is set up", links == [] and sent == [("packet", b"content")])
    Link.comes_up = True
    updater = updater_with("auto")
    updater.send_raw(Destination, b"content")
    updater.close_links()
    check("the links are closed at the end of a run", links[0].torn_down and updater.links[Destination.hash]["link"] is None)

    # After a link that did not come up, an instance that is no transport node
    # drops the path, and asks again only if it has not just asked. Here it
    # never asks: the message that follows waits for the path, and the updater
    # asks for it.
    Link.comes_up, Link.takes, Reticulum.transports = False, 0.3, False
    gone_wait, update.PATH_GONE_WAIT = update.PATH_GONE_WAIT, 0.5
    try:
        updater = updater_with("auto")
        for _ in range(3):
            updater.send_raw(Destination, b"content")
        check("after a link that did not come up, the message waits for the path Reticulum drops then, and the updater asks for it",
              len(links) == 2 and [way for way, _ in sent] == ["packet"] * 3 and with_path == [True] * 3 and len(Transport.asked) == 2,
              (len(links), with_path, len(Transport.asked)))

        # The seconds a link takes to come up, or not to, are not the node's
        # time to answer: the next wait would be twice as long for them.
        node = CommandNode()
        updater = command_updater(node)
        updater.RNS, updater.delivery, updater.identity = Reticulum, "auto", "the updater's identity"
        updater._node = lambda address, timeout: Destination
        Reticulum.transports = True
        del links[:]
        updater.status(Destination.hash)
        check("a link that took its time not to come up is not counted as the node's time to answer",
              len(links) == 1 and updater.copies == 1 and updater.round_trips and max(updater.round_trips) < 0.15
              and updater.first_wait() == updater.answer_wait, (len(links), updater.copies, updater.round_trips, updater.first_wait()))
    finally:
        Link.comes_up, Link.takes, Reticulum.transports = True, 0, True
        update.PATH_GONE_WAIT = gone_wait


with tempfile.TemporaryDirectory() as work:
    delta, base, new = bundle_checks(work)
    address_aware_checks(work)
message_checks()
transfer_checks(delta)
ticket_checks()
wait_checks()
link_checks()
print("%d not as they should be" % len(failed) if failed else "all as they should be")
sys.exit(1 if failed else 0)
