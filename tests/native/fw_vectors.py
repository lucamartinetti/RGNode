#!/usr/bin/env python3
"""Vectors for tests/native/test_fw_bundle.cpp and test_fw_receiver.cpp.

    fw_vectors.py make > fw_vectors.h     fresh vectors
    fw_vectors.py self-test > ../../FwSelfTestVectors.h   the firmware's own self-test bundle
    fw_vectors.py check < lines           check what `test_fw_bundle --emit` printed
    fw_vectors.py chunks COUNT [SEED]     COUNT random chunks, address maps and what the chunks are rewritten to,
                                          for `test_fw_address_map --check`

`make` has tools/rgnode_bundle.py make and sign bundles from images both this
script and the tests can generate (a small pseudo-random generator), manifests
that are wrong in one way each, and update messages as LXMF itself packs
them. `check` gives LXMF a message RGNode's code wrote and fails unless LXMF
reads it as the message it is meant to be.

Needs lxmf 1.3.1 or later, `cryptography` and `detools`.
"""

import hashlib
import importlib.util
import os
import struct
import sys

import LXMF
import RNS
from RNS.vendor import umsgpack

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from fw_programs import _filler, aware_images, generate  # noqa: E402
_spec = importlib.util.spec_from_file_location("rgnode_bundle", os.path.join(HERE, "..", "..", "tools", "rgnode_bundle.py"))
bundle_tool = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bundle_tool)

# Fixed keys, so that the vectors change only when the formats do.
RELEASE_SEED = bytes(range(32))
OTHER_SEED = bytes(range(100, 132))
SOURCE_KEY = bytes(range(1, 65))
DESTINATION_KEY = bytes(range(101, 165))
TIMESTAMP = 1764268800.25
BOARD = "test_board"


def images():
    """A base image and the image an update turns it into; and a small image sent whole."""
    base = generate(1, 24000)
    new = bytearray(base)
    new[1000:1000] = generate(2, 100)          # everything after moves
    new[6000:8000] = generate(3, 2000)         # a part replaced
    del new[15000:15300]                       # a part gone
    new += generate(4, 6000)                   # the image grows
    return base, bytes(new), generate(5, 5000)


def aware_bundle(key, board, sequence, base, new, label=""):
    """An address-aware bundle, and that it is worth it: smaller than the plain difference."""
    T = bundle_tool
    aware = T.make_bundle(key, board, sequence, new, base=base, label=label, payload_format=T.PAYLOAD_XZ_DETOOLS_ADDRESSES)
    plain = T.make_bundle(key, board, sequence, new, base=base, label=label)
    T.check_bundle(aware, T.public_bytes(key), base=base, new=new)
    assert len(aware.payload) < len(plain.payload), "the address-aware difference is not the smaller one"
    return aware


def with_patch(key, good, patch):
    """A properly signed bundle like `good` with another decompressed payload."""
    T = bundle_tool
    payload = T.compress(patch)
    fields = {**good.fields, T.K_PAYLOAD_SIZE: len(payload), T.K_PATCH_SIZE: len(patch), T.K_BLOCK_HASHES: T.block_hashes(payload)}
    return signed_manifest(key, T.pack(fields)), payload


def bad_address_maps(key, good, base):
    """(name, manifest, payload): the address-aware bundle with a map, or a payload, wrong in one way each.
    All are properly signed and decompress: the node gets as far as the fault."""
    T = bundle_tool
    patch = T.decompress(good.payload)
    address_map, size = T.AddressMap.unpack(patch, len(base))
    rest = patch[size:]

    def changed(regions=None, ranges=None, moves=None):
        return T.AddressMap(regions or address_map.regions, ranges or address_map.ranges, moves or address_map.moves).pack() + rest

    first = address_map.regions[0]
    last = address_map.regions[-1]
    swapped = list(address_map.moves)
    swapped[1], swapped[2] = swapped[2], swapped[1]
    raw_moves = address_map.pack()[:size - 8 * len(swapped)] + b"".join(struct.pack("<Ii", *m) for m in swapped)
    return [(name, *with_patch(key, good, wrong)) for name, wrong in (
        ("no address map in front of the patch", rest),
        ("an address map and nothing else", patch[:size]),
        ("a stream that ends inside the address map", patch[:size - 5]),
        ("an address map of another version", b"RGA\x02" + patch[4:]),
        ("a region that ends past the base image", changed(regions=address_map.regions[:-1] + [(last[0], len(base) - last[0] + 1, last[2], last[3])])),
        ("regions that overlap", changed(regions=[first, (first[0] + first[1] - 4, 8, 0x3C100000, 0)] + address_map.regions[2:])),
        ("a region of a kind not known", changed(regions=[(first[0], first[1], first[2], 2)] + address_map.regions[1:])),
        ("a range that is empty", changed(ranges=address_map.ranges[:-1] + [(0x3FC90000, 0x3FC90000)])),
        ("moves that are not in order", raw_moves + rest),
        ("a map that says nothing moved, with the patch made for the real one", changed(moves=[(0, 0)])),
    )]


def chunk_vectors():
    """The bytes the chunks are cut from, and (name, map, address, kind, where the chunk's bytes come from, its
    length, the SHA-256 of the chunk rewritten): chunks as tools/rgnode_bundle.py rewrites them, for the node's
    code to rewrite the same way. A chunk comes from the mixed bytes (source 0, from an offset) or from
    generate() (source: the seed)."""
    T = bundle_tool
    at = 0x42010000
    near = T.AddressMap([(0, 4096, at, 1)], [(at - 0x8000, at + 0x8000), (0x3FC90000, 0x3FC91000)],
                        [(at - 0x8000, 0), (at - 0x1000, 12), (at + 0x100, -8), (at + 0x400, 4096), (at + 0x800, 6),
                         (at + 0x1000, -0x30000), (0x3FC90000, 64), (0x3FC90800, -4)])
    # Bytes that are mostly instructions, with stored addresses among them.
    mixed = bytearray(_filler(77, 1800)[:4096])
    picks = generate(78, 4 * 400)
    for i in range(400):
        where, what, low, high = picks[4 * i:4 * i + 4]
        spot = (where | (what & 0x0F) << 8) % 4090
        if what & 0x80:
            mixed[spot:spot + 3] = struct.pack("<I", 0x25 | ((((low | high << 8) - 0x8000) >> 3 & 0x3FFFF) << 6))[:3]
        elif what & 0x40:
            mixed[spot:spot + 3] = bytes([0x81, low, 0xF8 | (high & 7)])
        else:
            spot &= ~3
            mixed[spot:spot + 4] = struct.pack("<I", (at - 0x4000 + (low | high << 8)) if what & 0x20 else 0x3FC90000 + (low | (high & 0x0F) << 8))
    mixed = bytes(mixed)
    everything = T.AddressMap([(0, 4096, 0, 1)], [(0, 0xFFFFFFFF)], [(0x10000000, 1000), (0x80000000, -1000), (0xF0000000, 0x7FFFFFFF)])
    nothing = T.AddressMap([(0, 4096, at, 1)], [(1, 2)], [])
    cases = [
        ("calls, constant loads and stored addresses", near, at, 1, 0, 0, 4096),
        ("the same bytes as data: stored addresses only", near, at, 0, 0, 0, 4096),
        ("a chunk that does not start on a word", near, at + 0x401, 1, 0, 1, 4095),
        ("a short chunk", near, at + 0x800, 1, 0, 0x800, 1001),
        ("no bytes", near, at, 1, 0, 0, 0),
        ("three bytes", near, at + 3, 1, 0, 3, 3),
        ("five bytes", near, at + 6, 1, 0, 6, 5),
        ("the end of the address space", near, 0xFFFFF800, 1, 0, 0, 2048),
        ("every value an address", everything, 0x0FFFF000, 1, 79, 0, 4096),
        ("every value an address, as data", everything, 0x7FFFF800, 0, 80, 0, 4096),
        ("nothing an address", nothing, at, 1, 0, 0, 4096),
    ]
    out = []
    for name, address_map, address, kind, source, offset, length in cases:
        data = mixed[offset:offset + length] if source == 0 else generate(source, length)
        rewritten = address_map.rewrite_chunk(data, address, kind)
        assert len(rewritten) == length and (name == "nothing an address") == (rewritten == data) or length < 6, name
        out.append((name, address_map.pack(), address, kind, source, offset, length, hashlib.sha256(rewritten).digest()))
    return mixed, out


def random_chunks(count, seed):
    """Lines of `map address kind chunk sha256`, in hex: a random address map, a random chunk with calls,
    constant loads and stored addresses that point into the map's ranges, and the SHA-256 of the chunk as
    tools/rgnode_bundle.py rewrites it. Addresses, ranges and moves are also put at the ends of the address
    space, and the moves are not all whole words, to reach the corners of the rule's arithmetic."""
    import random
    T = bundle_tool
    rng = random.Random(seed)
    for _ in range(count):
        corner = rng.random()
        if corner < 0.1:
            address = rng.randrange(0, 0x3000)
        elif corner < 0.2:
            address = 0x100000000 - rng.randrange(1, 0x3000)
        else:
            address = rng.choice((0x42000000, 0x40370000, 0x3C000000, rng.randrange(0, 0x100000000))) + rng.randrange(0, 0x100000)
        address &= 0xFFFFFFFF
        if rng.random() < 0.8:
            address &= ~3
        length = rng.choice((0, 1, 2, 3, 4, 5, 7, 4093, 4094, 4095, 4096, 4096, 4096, rng.randrange(0, 4097), rng.randrange(0, 4097)))
        ranges = []
        for _ in range(rng.randrange(0, 5)):
            kind = rng.random()
            if kind < 0.5:
                low = max(0, address - rng.randrange(0, 0x40000))
                high = min(0xFFFFFFFF, address + rng.randrange(1, 0x50000))
            elif kind < 0.7:
                low = rng.randrange(0, 0xFFFFFFFE)
                high = min(0xFFFFFFFF, low + rng.randrange(1, 0x100000))
            elif kind < 0.85:
                low, high = 0, rng.randrange(1, 0x100000)
            else:
                low, high = 0xFFFFFFFF - rng.randrange(1, 0x100000), 0xFFFFFFFF
            if low < high:
                ranges.append((low, high))
        moves = {}
        for _ in range(rng.choice((0, 1, 2, 5, 20, 60))):
            where = rng.random()
            at = (address + rng.randrange(-0x42000, 0x42000)) & 0xFFFFFFFF if where < 0.7 else rng.randrange(0, 0x100000000)
            how = rng.random()
            shift = (4 * rng.randrange(-64, 64) if how < 0.6 else rng.randrange(-200, 200) if how < 0.75
                     else 4 * rng.randrange(-0x20000, 0x20000) if how < 0.9 else rng.choice((-0x80000000, 0x7FFFFFFF, 0x7FFFFFFC, -4, 4)))
            moves[at] = shift
        address_map = T.AddressMap([(0, 4096, address, 1)], ranges, sorted(moves.items()))
        data = bytearray(rng.randbytes(length))
        style = rng.random()
        if style < 0.6 and length >= 8:
            data = bytearray(_filler(rng.randrange(1, 1 << 30), length)[:length])
            for _ in range(rng.randrange(0, length // 6 + 1)):
                spot = rng.randrange(0, length - 4)
                what = rng.random()
                near = (address + rng.randrange(-0x3F000, 0x3F000)) & 0xFFFFFFFF
                if what < 0.35:          # a call to somewhere near
                    pc = address + spot
                    offset = ((near - ((pc & ~3) + 4)) >> 2) & 0x3FFFF
                    data[spot:spot + 3] = struct.pack("<I", 0x05 | rng.randrange(0, 4) << 4 | offset << 6)[:3]
                elif what < 0.7:         # a constant loaded from somewhere before
                    data[spot:spot + 3] = bytes([0x01 | rng.randrange(0, 16) << 4]) + struct.pack("<H", rng.choice((rng.randrange(0xC000, 0x10000), rng.randrange(0, 0x10000))))
                else:                    # a stored address
                    spot -= (address + spot) & 3 if rng.random() < 0.9 and spot >= 3 else 0
                    value = near if rng.random() < 0.7 or not ranges else rng.randrange(*rng.choice(ranges))
                    data[spot:spot + 4] = struct.pack("<I", value)
        data = bytes(data[:length])
        kind = rng.choice((0, 1, 1, 1))
        rewritten = address_map.rewrite_chunk(data, address, kind)
        yield "%s %08x %d %s %s" % (address_map.pack().hex(), address, kind, data.hex() or "-", hashlib.sha256(rewritten).hexdigest())


def delivery(key):
    identity = RNS.Identity.from_bytes(key)
    return RNS.Destination(identity, RNS.Destination.OUT, RNS.Destination.SINGLE, "lxmf", "delivery")


def c_bytes(name, data):
    items = ["0x%02x" % b for b in data]
    rows = ["    " + ", ".join(items[i:i + 16]) + "," for i in range(0, len(items), 16)]
    return "static const uint8_t %s[%d] = {\n%s\n};" % (name, len(data), "\n".join(rows))


def signed_manifest(key, body, key_id=None, signature=None):
    public_key = bundle_tool.public_bytes(key)
    return bundle_tool.pack([
        body,
        key_id if key_id is not None else bundle_tool.key_id(public_key),
        signature if signature is not None else key.sign(bundle_tool.signed_bytes(body)),
    ])


def bad_manifests(key, other, good):
    """(name, bytes, verdict) for manifests that are wrong in one way each. All but the
    first few are properly signed, so that the reader gets as far as the fault."""
    fields = dict(good.fields)
    T = bundle_tool

    def with_fields(change):
        changed = dict(fields)
        change(changed)
        return signed_manifest(key, T.pack(changed))

    def drop(key_number):
        return with_fields(lambda f: f.pop(key_number))

    def put(key_number, value):
        return with_fields(lambda f: f.__setitem__(key_number, value))

    body = good.body
    cases = [
        ("signed by a key the node does not have", signed_manifest(other, body), "UnknownKey"),
        ("another key's signature under the node's key id",
         signed_manifest(key, body, signature=other.sign(T.signed_bytes(body))), "BadSignature"),
        ("signature over the body alone, without the context",
         signed_manifest(key, body, signature=key.sign(hashlib.sha256(body).digest())), "BadSignature"),
        ("a key id of the wrong length", signed_manifest(key, body, key_id=b"\x00" * 7), "Malformed"),
        ("a signature of the wrong length", signed_manifest(key, body, signature=b"\x00" * 63), "Malformed"),
        ("a list of two", T.pack([body, T.key_id(T.public_bytes(key))]), "Malformed"),
        ("bytes after the list", good.manifest + b"\x00", "Malformed"),
        ("an empty body", signed_manifest(key, b""), "Malformed"),
        ("a body that is a list", signed_manifest(key, T.pack([1, 2, 3])), "Malformed"),
        ("bytes after the body's map", signed_manifest(key, body + b"\xc0"), "Malformed"),
        ("format 2", put(T.K_FORMAT, 2), "UnknownFormat"),
        ("no format", drop(T.K_FORMAT), "Malformed"),
        ("a payload format not known", put(T.K_PAYLOAD_FORMAT, 3), "UnknownFormat"),
        ("an address map for a whole image",
         with_fields(lambda f: (f.__setitem__(T.K_PAYLOAD_FORMAT, 2), f.pop(T.K_BASE_SIZE), f.pop(T.K_BASE_HASH))), "Malformed"),
        ("a block size not known", put(T.K_BLOCK_SIZE, 8192), "UnknownFormat"),
        ("no sequence number", drop(T.K_SEQUENCE), "Malformed"),
        ("sequence number 0", put(T.K_SEQUENCE, 0), "Malformed"),
        ("a sequence number too large", put(T.K_SEQUENCE, 0x100000000), "Malformed"),
        ("no board", drop(T.K_BOARD), "Malformed"),
        ("an empty board", put(T.K_BOARD, ""), "Malformed"),
        ("a board name too long", put(T.K_BOARD, "b" * 25), "Malformed"),
        ("a board name with a control character", put(T.K_BOARD, "bo\nard"), "Malformed"),
        ("a board that is bytes", put(T.K_BOARD, b"board"), "Malformed"),
        ("a label too long", put(T.K_LABEL, "l" * 33), "Malformed"),
        ("no image size", drop(T.K_IMAGE_SIZE), "Malformed"),
        ("image size 0", put(T.K_IMAGE_SIZE, 0), "Malformed"),
        ("an image hash of 31 bytes", put(T.K_IMAGE_HASH, b"\x01" * 31), "Malformed"),
        ("a base hash without a base size", drop(T.K_BASE_SIZE), "Malformed"),
        ("a base size without a base hash", drop(T.K_BASE_HASH), "Malformed"),
        ("base size 0", put(T.K_BASE_SIZE, 0), "Malformed"),
        ("no payload size", drop(T.K_PAYLOAD_SIZE), "Malformed"),
        ("payload size 0", put(T.K_PAYLOAD_SIZE, 0), "Malformed"),
        ("no patch size", drop(T.K_PATCH_SIZE), "Malformed"),
        ("a block hash too few", put(T.K_BLOCK_HASHES, fields[T.K_BLOCK_HASHES][:-16]), "Malformed"),
        ("a block hash too many", put(T.K_BLOCK_HASHES, fields[T.K_BLOCK_HASHES] + b"\x00" * 16), "Malformed"),
        ("block hashes that are text", put(T.K_BLOCK_HASHES, "x" * len(fields[T.K_BLOCK_HASHES])), "Malformed"),
        ("a payload size that needs another block", put(T.K_PAYLOAD_SIZE, fields[T.K_PAYLOAD_SIZE] + 4096), "Malformed"),
    ]
    # A key met twice: the map written by hand, with the sequence number in it two times.
    pairs = b"".join(T.pack(k) + T.pack(v) for k, v in sorted(fields.items()))
    twice = bytes([0x80 | (len(fields) + 1)]) + pairs + T.pack(T.K_SEQUENCE) + T.pack(fields[T.K_SEQUENCE] + 1)
    cases.append(("the sequence number twice", signed_manifest(key, twice), "Malformed"))
    # A key not known, after the known ones: passed over.
    return cases


def lxmf_message(data, custom_type=b"rgfw", extra=None):
    """What LXMF puts in the packet for a message with our two fields."""
    fields = {LXMF.FIELD_CUSTOM_TYPE: custom_type, LXMF.FIELD_CUSTOM_DATA: data}
    if extra:
        fields.update(extra)
    lxm = LXMF.LXMessage(delivery(DESTINATION_KEY), delivery(SOURCE_KEY), "", title="", fields=fields,
                         desired_method=LXMF.LXMessage.OPPORTUNISTIC)
    lxm.timestamp = TIMESTAMP
    lxm.defer_stamp = False
    lxm.pack()
    assert lxm.method == LXMF.LXMessage.OPPORTUNISTIC, "does not fit one packet"
    return lxm.packed[LXMF.LXMessage.DESTINATION_LENGTH:]


def make():
    T = bundle_tool
    key = T.private_key_from_seed(RELEASE_SEED)
    other = T.private_key_from_seed(OTHER_SEED)
    base, new, small = images()
    delta = T.make_bundle(key, BOARD, 7, new, base=base, label="v-test-7")
    whole = T.make_bundle(key, BOARD, 8, small, label="")
    T.check_bundle(delta, T.public_bytes(key), base=base, new=new)
    T.check_bundle(whole, T.public_bytes(key), base=b"", new=small)
    assert delta.blocks >= 3 and len(delta.payload) % T.BLOCK_SIZE != 0, "the delta is to take several blocks, the last short"
    unknown_field = signed_manifest(key, T.pack({**delta.fields, 14: [1, {2: b"x"}], 15: "later"}))
    aware_base, aware_new = aware_images()
    aware = aware_bundle(key, BOARD, 9, aware_base, aware_new)

    out = [
        "// Vectors for test_fw_bundle.cpp and test_fw_receiver.cpp, from tools/rgnode_bundle.py",
        "// and LXMF %s (tests/native/fw_vectors.py make). Not written by hand." % LXMF.__version__,
        "#ifndef FW_VECTORS_H",
        "#define FW_VECTORS_H",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        c_bytes("FWV_PUBLIC_KEY", T.public_bytes(key)),
        c_bytes("FWV_OTHER_KEY", T.public_bytes(other)),
        'static const char FWV_BOARD[] = "%s";' % BOARD,
        "static const double FWV_TIMESTAMP = %r;" % TIMESTAMP,
        "",
        "// A difference: from generate(1, ...) changed as images() in fw_vectors.py says.",
        c_bytes("FWV_DELTA_MANIFEST", delta.manifest),
        c_bytes("FWV_DELTA_PAYLOAD", delta.payload),
        c_bytes("FWV_DELTA_UPDATE_ID", delta.update_id),
        c_bytes("FWV_DELTA_IMAGE_HASH", hashlib.sha256(new).digest()),
        c_bytes("FWV_DELTA_BASE_HASH", hashlib.sha256(base).digest()),
        "static const uint32_t FWV_DELTA_SEQUENCE = 7;",
        'static const char FWV_DELTA_LABEL[] = "v-test-7";',
        "static const uint32_t FWV_DELTA_IMAGE_SIZE = %d;" % len(new),
        "static const uint32_t FWV_DELTA_BASE_SIZE = %d;" % len(base),
        "static const uint32_t FWV_DELTA_PATCH_SIZE = %d;" % delta.fields[T.K_PATCH_SIZE],
        "static const uint32_t FWV_DELTA_BLOCKS = %d;" % delta.blocks,
        "",
        "// A whole image: generate(5, 5000).",
        c_bytes("FWV_WHOLE_MANIFEST", whole.manifest),
        c_bytes("FWV_WHOLE_PAYLOAD", whole.payload),
        "static const uint32_t FWV_WHOLE_SEQUENCE = 8;",
        "static const uint32_t FWV_WHOLE_IMAGE_SIZE = %d;" % len(small),
        "",
        "// The difference's manifest with two fields a later version might add.",
        c_bytes("FWV_UNKNOWN_FIELD_MANIFEST", unknown_field),
        "",
        "// The difference's manifest, properly signed, naming an image its payload does not give.",
        c_bytes("FWV_LYING_MANIFEST", signed_manifest(key, T.pack({**delta.fields, T.K_IMAGE_HASH: b"\x5a" * 32}))),
        "",
        "// Properly signed, for the difference's payload with ten bytes after the end of its xz stream.",
        c_bytes("FWV_TRAILING_MANIFEST", signed_manifest(key, T.pack({
            **delta.fields, T.K_PAYLOAD_SIZE: len(delta.payload) + 10, T.K_BLOCK_HASHES: T.block_hashes(delta.payload + bytes(10))}))),
        "",
        "// Properly signed, saying the payload decompresses to a byte more, and to a byte less, than it does.",
        c_bytes("FWV_PATCH_LONGER_MANIFEST", signed_manifest(key, T.pack({**delta.fields, T.K_PATCH_SIZE: delta.fields[T.K_PATCH_SIZE] + 1}))),
        c_bytes("FWV_PATCH_SHORTER_MANIFEST", signed_manifest(key, T.pack({**delta.fields, T.K_PATCH_SIZE: delta.fields[T.K_PATCH_SIZE] - 1}))),
        "",
        "// An address-aware difference (payload format 2): aware_images() in fw_vectors.py.",
        c_bytes("FWV_AWARE_MANIFEST", aware.manifest),
        c_bytes("FWV_AWARE_PAYLOAD", aware.payload),
        c_bytes("FWV_AWARE_BASE", aware_base),
        c_bytes("FWV_AWARE_IMAGE", aware_new),
        "static const uint32_t FWV_AWARE_PLAIN_PAYLOAD_SIZE = %d;" % len(T.make_bundle(key, BOARD, 9, aware_new, base=aware_base).payload),
        "static const uint32_t FWV_AWARE_PATCH_SIZE = %d;" % aware.fields[T.K_PATCH_SIZE],
        "",
        "// The same, properly signed, with an address map or a payload wrong in one way each.",
        "struct FwvBadAddressMap { const char* name; const uint8_t* manifest; size_t manifest_length; const uint8_t* payload; size_t payload_length; };",
    ]
    wrong_maps = bad_address_maps(key, aware, aware_base)
    for index, (_, manifest, payload) in enumerate(wrong_maps):
        out.append(c_bytes("FWV_BAD_MAP_MANIFEST_%d" % index, manifest))
        out.append(c_bytes("FWV_BAD_MAP_PAYLOAD_%d" % index, payload))
    out.append("static const FwvBadAddressMap FWV_BAD_ADDRESS_MAPS[] = {")
    for index, (name, _, _) in enumerate(wrong_maps):
        out.append('    { "%s", FWV_BAD_MAP_MANIFEST_%d, sizeof(FWV_BAD_MAP_MANIFEST_%d), FWV_BAD_MAP_PAYLOAD_%d, sizeof(FWV_BAD_MAP_PAYLOAD_%d) },'
                   % (name, index, index, index, index))
    out += [
        "};",
        "",
        "// Chunks of a base image and what tools/rgnode_bundle.py rewrites them to (test_fw_address_map.cpp).",
        "// A chunk's bytes are FWV_CHUNK_BYTES from `offset` (source 0) or generate(source, length); `hash` is the",
        "// SHA-256 of the chunk rewritten.",
        "struct FwvChunk { const char* name; const uint8_t* map; size_t map_length; uint32_t address; uint8_t kind;",
        "                  uint32_t source; size_t offset; size_t length; uint8_t hash[32]; };",
    ]
    chunk_bytes, chunks = chunk_vectors()
    out.append(c_bytes("FWV_CHUNK_BYTES", chunk_bytes))
    maps = []
    for _, packed, *_ in chunks:
        if packed not in maps:
            maps.append(packed)
            out.append(c_bytes("FWV_CHUNK_MAP_%d" % (len(maps) - 1), packed))
    out.append("static const FwvChunk FWV_CHUNKS[] = {")
    for name, packed, address, kind, source, offset, length, digest in chunks:
        index = maps.index(packed)
        out.append('    { "%s", FWV_CHUNK_MAP_%d, sizeof(FWV_CHUNK_MAP_%d), 0x%08xUL, %d, %d, %d, %d, { %s } },'
                   % (name, index, index, address, kind, source, offset, length, ", ".join("0x%02x" % b for b in digest)))
    out += [
        "};",
        "",
        "// Manifests that are wrong in one way each.",
        "struct FwvBadManifest { const char* name; const uint8_t* bytes; size_t length; const char* verdict; };",
    ]
    cases = bad_manifests(key, other, delta)
    for index, (_, data, _) in enumerate(cases):
        out.append(c_bytes("FWV_BAD_%d" % index, data))
    out.append("static const FwvBadManifest FWV_BAD_MANIFESTS[] = {")
    for index, (name, data, verdict) in enumerate(cases):
        out.append('    { "%s", FWV_BAD_%d, sizeof(FWV_BAD_%d), "%s" },' % (name, index, index, verdict))
    out.append("};")

    # Messages, as LXMF packs them. The custom data of the first is a status
    # request; the tests write the same message and compare.
    piece = bytes([0x82]) + delta.update_id + struct.pack(">HB", 1, 15) + delta.payload[4096 + 15 * 256:4096 + 16 * 256]
    out += [
        "",
        "// LXMF messages (the sender's address, the signature, the list) carrying update messages.",
        c_bytes("FWV_LXMF_STATUS_REQUEST", lxmf_message(bytes([0x03]))),
        c_bytes("FWV_LXMF_DATA", lxmf_message(piece)),
        c_bytes("FWV_LXMF_DATA_CUSTOM", piece),
        c_bytes("FWV_LXMF_LARGEST", lxmf_message(bytes(275))),
        c_bytes("FWV_LXMF_OTHER_TYPE", lxmf_message(bytes([0x03]), custom_type=b"else")),
        c_bytes("FWV_LXMF_WITH_OTHER_FIELDS", lxmf_message(bytes([0x03]), extra={LXMF.FIELD_THREAD: b"t" * 16, 0x7F: [1, 2, {3: None}]})),
        c_bytes("FWV_LXMF_TYPE_AS_TEXT", lxmf_message(bytes([0x03]), custom_type="rgfw")),
        "",
        "#endif // FW_VECTORS_H",
    ]
    print("\n".join(out))


def make_self_test():
    """FwSelfTestVectors.h: a bundle small enough to keep in the firmware, which the
    update code reads and builds at the start of a trial to see that it still can."""
    T = bundle_tool
    # A key for this alone. Its private half is these 32 bytes, for anyone to
    # read, so it must never be given to a node as a release key; the
    # self-test hands it to the reader itself and no node's settings hold it.
    key = T.private_key_from_seed(hashlib.sha256(b"RGNode firmware update self-test").digest())
    base = generate(11, 256)
    new = bytearray(base)
    new[40:40] = generate(12, 24)
    new[150:170] = generate(13, 20)
    new += generate(14, 96)
    bundle = T.make_bundle(key, "self-test", 1, bytes(new), base=base, label="self-test")
    T.check_bundle(bundle, T.public_bytes(key), base=base, new=bytes(new))
    assert bundle.blocks == 1
    # And an address-aware one: a small program and the same with a function more.
    aware_base, aware_new = aware_images(functions_count=16, seed=31)
    aware = aware_bundle(key, "self-test", 2, aware_base, aware_new, label="self-test")
    assert aware.blocks == 1 and len(aware_new) <= T.BLOCK_SIZE
    print("\n".join([
        "// The firmware update code's self-test vectors: a small signed bundle and the image it",
        "// starts from (tests/native/fw_vectors.py self-test). Not written by hand.",
        "//",
        "// The key that signed it is public, private half and all. It is used by the self-test",
        "// alone and must never be entered on a node as a release key.",
        "#ifndef FW_SELF_TEST_VECTORS_H",
        "#define FW_SELF_TEST_VECTORS_H",
        "#include <stddef.h>",
        "#include <stdint.h>",
        "",
        "namespace FwSelfTest {",
        "",
        c_bytes("PUBLIC_KEY", T.public_bytes(key)),
        "static const uint32_t SEQUENCE = 1;",
        c_bytes("MANIFEST", bundle.manifest),
        c_bytes("PAYLOAD", bundle.payload),
        c_bytes("BASE", base),
        "",
        "// An address-aware difference (payload format 2), between two small made-up programs.",
        "static const uint32_t AWARE_SEQUENCE = 2;",
        c_bytes("AWARE_MANIFEST", aware.manifest),
        c_bytes("AWARE_PAYLOAD", aware.payload),
        c_bytes("AWARE_BASE", aware_base),
        "",
        "} // namespace FwSelfTest",
        "",
        "#endif // FW_SELF_TEST_VECTORS_H",
    ]))


def check():
    """Lines of `name hex`: a message list RGNode's code wrote, to be read by LXMF."""
    failures = 0
    for line in sys.stdin:
        name, _, text = line.strip().partition(" ")
        if not name:
            continue
        packed = bytes.fromhex(text)
        try:
            payload = umsgpack.unpackb(packed)
            timestamp, title, content, fields = payload
            ok = (timestamp == TIMESTAMP and title == b"" and content == b""
                  and fields.get(LXMF.FIELD_CUSTOM_TYPE) == b"rgfw" and isinstance(fields.get(LXMF.FIELD_CUSTOM_DATA), bytes))
            if name == "status_request":
                ok = ok and packed == lxmf_message(bytes([0x03]))[80:]
        except Exception as error:
            ok = False
            print("FAIL: %s: %s" % (name, error), file=sys.stderr)
        if not ok:
            failures += 1
            print("FAIL: LXMF does not read %s as the message it is meant to be" % name, file=sys.stderr)
    return failures


if __name__ == "__main__":
    RNS.loglevel = 0
    if len(sys.argv) == 2 and sys.argv[1] == "make":
        make()
    elif len(sys.argv) == 2 and sys.argv[1] == "self-test":
        make_self_test()
    elif len(sys.argv) in (3, 4) and sys.argv[1] == "chunks":
        for line in random_chunks(int(sys.argv[2]), int(sys.argv[3]) if len(sys.argv) == 4 else 1):
            print(line)
    elif len(sys.argv) == 2 and sys.argv[1] == "check":
        sys.exit(1 if check() else 0)
    else:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
