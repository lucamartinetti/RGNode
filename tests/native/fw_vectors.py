#!/usr/bin/env python3
"""Vectors for tests/native/test_fw_bundle.cpp and test_fw_receiver.cpp.

    fw_vectors.py make > fw_vectors.h     fresh vectors
    fw_vectors.py self-test > ../../FwSelfTestVectors.h   the firmware's own self-test bundle
    fw_vectors.py check < lines           check what `test_fw_bundle --emit` printed

`make` has tools/rtnode_bundle.py make and sign bundles from images both this
script and the tests can generate (a small pseudo-random generator), manifests
that are wrong in one way each, and update messages as LXMF itself packs
them. `check` gives LXMF a message RTNode's code wrote and fails unless LXMF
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
_spec = importlib.util.spec_from_file_location("rtnode_bundle", os.path.join(HERE, "..", "..", "tools", "rtnode_bundle.py"))
bundle_tool = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bundle_tool)

# Fixed keys, so that the vectors change only when the formats do.
RELEASE_SEED = bytes(range(32))
OTHER_SEED = bytes(range(100, 132))
SOURCE_KEY = bytes(range(1, 65))
DESTINATION_KEY = bytes(range(101, 165))
TIMESTAMP = 1764268800.25
BOARD = "test_board"


def generate(seed, length):
    """Bytes from xorshift32, the same as generate() in the tests."""
    out = bytearray()
    state = seed
    while len(out) < length:
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        out += struct.pack("<I", state)
    return bytes(out[:length])


def images():
    """A base image and the image an update turns it into; and a small image sent whole."""
    base = generate(1, 24000)
    new = bytearray(base)
    new[1000:1000] = generate(2, 100)          # everything after moves
    new[6000:8000] = generate(3, 2000)         # a part replaced
    del new[15000:15300]                       # a part gone
    new += generate(4, 6000)                   # the image grows
    return base, bytes(new), generate(5, 5000)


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
        ("a payload format not known", put(T.K_PAYLOAD_FORMAT, 2), "UnknownFormat"),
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


def lxmf_message(data, custom_type=b"rtfw", extra=None):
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

    out = [
        "// Vectors for test_fw_bundle.cpp and test_fw_receiver.cpp, from tools/rtnode_bundle.py",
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
        c_bytes("FWV_LXMF_TYPE_AS_TEXT", lxmf_message(bytes([0x03]), custom_type="rtfw")),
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
    key = T.private_key_from_seed(hashlib.sha256(b"RTNode firmware update self-test").digest())
    base = generate(11, 256)
    new = bytearray(base)
    new[40:40] = generate(12, 24)
    new[150:170] = generate(13, 20)
    new += generate(14, 96)
    bundle = T.make_bundle(key, "self-test", 1, bytes(new), base=base, label="self-test")
    T.check_bundle(bundle, T.public_bytes(key), base=base, new=bytes(new))
    assert bundle.blocks == 1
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
        "} // namespace FwSelfTest",
        "",
        "#endif // FW_SELF_TEST_VECTORS_H",
    ]))


def check():
    """Lines of `name hex`: a message list RTNode's code wrote, to be read by LXMF."""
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
                  and fields.get(LXMF.FIELD_CUSTOM_TYPE) == b"rtfw" and isinstance(fields.get(LXMF.FIELD_CUSTOM_DATA), bytes))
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
    elif len(sys.argv) == 2 and sys.argv[1] == "check":
        sys.exit(1 if check() else 0)
    else:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
