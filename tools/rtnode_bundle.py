#!/usr/bin/env python3
"""Makes, signs and checks firmware update bundles for RTNodes.

    rtnode_bundle.py keygen KEYFILE              a new release key; prints its public key
    rtnode_bundle.py pubkey KEYFILE              the public key of a release key, for the nodes' setup pages
    rtnode_bundle.py make --key KEYFILE --board BOARD --sequence N --new NEW.bin [--base OLD.bin] -o FILE
    rtnode_bundle.py inspect FILE                what a bundle says
    rtnode_bundle.py verify FILE --pubkey HEX [--base OLD.bin] [--new NEW.bin]

A bundle is what a node needs to go from one firmware image to another: a
signed manifest and a payload. With --base the payload is the difference
between the two images, which is what goes over LoRa; without it, it is the
whole new image. NEW.bin and OLD.bin are app images as PlatformIO builds them
(rtnode_heltec_v4.bin), not the merged images the flashers write.

A node takes a bundle only when its manifest is signed by a release key the
node was given, names the node's board, carries a sequence number higher than
any the node has confirmed, and, for a difference, starts from exactly the
image the node runs. Keep the release key off any machine that is online.

Needs the `cryptography` package, and `detools` to make or fully verify a
bundle. FIRMWARE_UPDATE.md in the RTNode repository has the formats.
"""

import argparse
import getpass
import hashlib
import io
import lzma
import os
import struct
import sys

# ─── The formats, as FwBundle.h in the firmware reads them ──────────────────
MAGIC = b"RTFW\x01"                 # a bundle file, and a node's staging area, start with this
SIGN_CONTEXT = b"RTNode firmware manifest 1\x00"   # signed in front of the SHA-256 of the manifest's body
MANIFEST_MAX = 8192 - len(MAGIC) - 2
FORMAT = 1
BLOCK_SIZE = 4096
BLOCK_HASH_LENGTH = 16
KEY_ID_LENGTH = 8
UPDATE_ID_LENGTH = 4
PIECE_SIZE = 256                    # bytes of payload in one LXMF message
PAYLOAD_XZ_DETOOLS = 1              # an xz stream holding a detools sequential patch
XZ_DICTIONARY = 64 * 1024           # what the node's decoder is given
BOARD_MAX = 24
LABEL_MAX = 32

# The manifest's body is a MessagePack map with these keys.
K_FORMAT, K_SEQUENCE, K_BOARD, K_LABEL, K_IMAGE_SIZE, K_IMAGE_HASH = 1, 2, 3, 4, 5, 6
K_BASE_SIZE, K_BASE_HASH, K_PAYLOAD_FORMAT, K_PAYLOAD_SIZE, K_PATCH_SIZE = 7, 8, 9, 10, 11
K_BLOCK_SIZE, K_BLOCK_HASHES = 12, 13


class BundleError(Exception):
    pass


# ─── As much MessagePack as a manifest takes ────────────────────────────────
def pack(value):
    if value is None:
        return b"\xc0"
    if isinstance(value, bool):
        raise BundleError("no booleans in a manifest")
    if isinstance(value, int):
        if value < 0:
            raise BundleError("no negative numbers in a manifest")
        if value <= 0x7F:
            return bytes([value])
        if value <= 0xFF:
            return b"\xcc" + struct.pack(">B", value)
        if value <= 0xFFFF:
            return b"\xcd" + struct.pack(">H", value)
        if value <= 0xFFFFFFFF:
            return b"\xce" + struct.pack(">I", value)
        return b"\xcf" + struct.pack(">Q", value)
    if isinstance(value, str):
        data = value.encode("utf-8")
        if len(data) <= 31:
            return bytes([0xA0 | len(data)]) + data
        if len(data) <= 0xFF:
            return b"\xd9" + struct.pack(">B", len(data)) + data
        return b"\xda" + struct.pack(">H", len(data)) + data
    if isinstance(value, (bytes, bytearray)):
        if len(value) <= 0xFF:
            return b"\xc4" + struct.pack(">B", len(value)) + bytes(value)
        if len(value) <= 0xFFFF:
            return b"\xc5" + struct.pack(">H", len(value)) + bytes(value)
        return b"\xc6" + struct.pack(">I", len(value)) + bytes(value)
    if isinstance(value, list):
        if len(value) > 15:
            raise BundleError("list too long")
        return bytes([0x90 | len(value)]) + b"".join(pack(item) for item in value)
    if isinstance(value, dict):
        if len(value) > 15:
            raise BundleError("map too long")
        return bytes([0x80 | len(value)]) + b"".join(pack(key) + pack(value[key]) for key in sorted(value))
    raise BundleError("cannot pack %r" % type(value))


def unpack(data, at=0):
    """One value and where the next starts."""
    def take(count):
        nonlocal at
        if at + count > len(data):
            raise BundleError("manifest cut short")
        piece = data[at:at + count]
        at += count
        return piece

    first = take(1)[0]
    if first <= 0x7F:
        return first, at
    if 0x80 <= first <= 0x8F:
        result = {}
        for _ in range(first & 0x0F):
            key, at = unpack(data, at)
            result[key], at = unpack(data, at)
        return result, at
    if 0x90 <= first <= 0x9F:
        result = []
        for _ in range(first & 0x0F):
            item, at = unpack(data, at)
            result.append(item)
        return result, at
    if 0xA0 <= first <= 0xBF:
        return take(first & 0x1F).decode("utf-8"), at
    if first == 0xC0:
        return None, at
    sizes = {0xC4: 1, 0xC5: 2, 0xC6: 4, 0xD9: 1, 0xDA: 2}
    if first in sizes:
        length = int.from_bytes(take(sizes[first]), "big")
        piece = take(length)
        return (piece if first <= 0xC6 else piece.decode("utf-8")), at
    numbers = {0xCC: 1, 0xCD: 2, 0xCE: 4, 0xCF: 8}
    if first in numbers:
        return int.from_bytes(take(numbers[first]), "big"), at
    raise BundleError("a manifest does not hold MessagePack type 0x%02x" % first)


# ─── Keys ───────────────────────────────────────────────────────────────────
def _ed25519():
    try:
        from cryptography.hazmat.primitives.asymmetric import ed25519
        from cryptography.hazmat.primitives import serialization
    except ImportError:
        raise BundleError("the `cryptography` package is needed (pip install cryptography)")
    return ed25519, serialization


def key_id(public_key):
    return hashlib.sha256(public_key).digest()[:KEY_ID_LENGTH]


def new_private_key():
    ed25519, _ = _ed25519()
    return ed25519.Ed25519PrivateKey.generate()


def private_key_from_seed(seed):
    ed25519, _ = _ed25519()
    return ed25519.Ed25519PrivateKey.from_private_bytes(seed)


def public_bytes(private_key):
    _, serialization = _ed25519()
    return private_key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)


def save_private_key(private_key, path, passphrase):
    _, serialization = _ed25519()
    protection = serialization.BestAvailableEncryption(passphrase) if passphrase else serialization.NoEncryption()
    pem = private_key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, protection)
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "wb") as handle:
        handle.write(pem)


def load_private_key(path, passphrase=None):
    ed25519, serialization = _ed25519()
    with open(path, "rb") as handle:
        pem = handle.read()
    try:
        key = serialization.load_pem_private_key(pem, password=passphrase)
    except TypeError:
        raise BundleError("%s is protected by a passphrase" % path if passphrase is None
                          else "%s is not protected by a passphrase" % path)
    except ValueError:
        raise BundleError("%s: wrong passphrase, or not a private key" % path)
    if not isinstance(key, ed25519.Ed25519PrivateKey):
        raise BundleError("%s is not an Ed25519 key" % path)
    return key


def verify_signature(public_key, message, signature):
    ed25519, _ = _ed25519()
    from cryptography.exceptions import InvalidSignature
    try:
        ed25519.Ed25519PublicKey.from_public_bytes(public_key).verify(signature, message)
        return True
    except InvalidSignature:
        return False


# ─── The payload ────────────────────────────────────────────────────────────
def _detools():
    try:
        import detools
    except ImportError:
        raise BundleError("the `detools` package is needed (pip install detools)")
    return detools


def make_patch(base, new):
    """The detools patch that turns `base` (empty for a whole image) into `new`."""
    detools = _detools()
    patch = io.BytesIO()
    detools.create_patch(io.BytesIO(base), io.BytesIO(new), patch, compression="none", patch_type="sequential")
    return patch.getvalue()


def apply_patch(base, patch):
    detools = _detools()
    result = io.BytesIO()
    detools.apply_patch(io.BytesIO(base), io.BytesIO(patch), result)
    return result.getvalue()


def compress(patch):
    filters = [{"id": lzma.FILTER_LZMA2, "preset": 9 | lzma.PRESET_EXTREME, "dict_size": XZ_DICTIONARY}]
    return lzma.compress(patch, format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC32, filters=filters)


def decompress(payload):
    try:
        return lzma.decompress(payload, format=lzma.FORMAT_XZ)
    except lzma.LZMAError as error:
        raise BundleError("the payload is not a good xz stream: %s" % error)


def signed_bytes(body):
    """What a manifest's signature is made over: a fixed text, then the SHA-256 of the body."""
    return SIGN_CONTEXT + hashlib.sha256(body).digest()


def block_hashes(payload):
    return b"".join(hashlib.sha256(payload[at:at + BLOCK_SIZE]).digest()[:BLOCK_HASH_LENGTH]
                    for at in range(0, len(payload), BLOCK_SIZE))


# ─── A bundle ───────────────────────────────────────────────────────────────
class Bundle:
    """A bundle, taken apart. `manifest` is the signed manifest as a node gets it."""

    def __init__(self, manifest, payload):
        self.manifest = manifest
        self.payload = payload
        outer, end = unpack(manifest)
        if end != len(manifest) or not isinstance(outer, list) or len(outer) != 3:
            raise BundleError("the manifest is not a list of body, key id and signature")
        self.body, self.key_id, self.signature = outer
        if not all(isinstance(part, bytes) for part in outer):
            raise BundleError("the manifest's parts are not bytes")
        fields, end = unpack(self.body)
        if end != len(self.body) or not isinstance(fields, dict):
            raise BundleError("the manifest's body is not a map")
        self.fields = fields

    @property
    def update_id(self):
        return hashlib.sha256(self.manifest).digest()[:UPDATE_ID_LENGTH]

    def field(self, key, default=None):
        return self.fields.get(key, default)

    @property
    def blocks(self):
        return (len(self.payload) + BLOCK_SIZE - 1) // BLOCK_SIZE

    def to_bytes(self):
        return MAGIC + struct.pack(">H", len(self.manifest)) + self.manifest + self.payload

    @classmethod
    def from_bytes(cls, data):
        if data[:len(MAGIC)] != MAGIC:
            raise BundleError("not a bundle (it does not start with RTFW and format 1)")
        (length,) = struct.unpack(">H", data[len(MAGIC):len(MAGIC) + 2])
        start = len(MAGIC) + 2
        if length > MANIFEST_MAX or start + length > len(data):
            raise BundleError("the bundle is cut short")
        return cls(data[start:start + length], data[start + length:])


def make_bundle(private_key, board, sequence, new, base=b"", label=""):
    """A signed bundle from `base` (empty: a whole image) to `new`."""
    if not 1 <= sequence <= 0xFFFFFFFF:
        raise BundleError("the sequence number is between 1 and 4294967295")
    if not 1 <= len(board.encode()) <= BOARD_MAX or len(label.encode()) > LABEL_MAX:
        raise BundleError("the board name takes 1 to %d bytes, the label at most %d" % (BOARD_MAX, LABEL_MAX))
    if not new:
        raise BundleError("the new image is empty")
    patch = make_patch(base, new)
    if apply_patch(base, patch) != new:
        raise BundleError("the difference does not give back the new image")
    payload = compress(patch)
    if decompress(payload) != patch:
        raise BundleError("the payload does not decompress to the difference")
    fields = {
        K_FORMAT: FORMAT,
        K_SEQUENCE: sequence,
        K_BOARD: board,
        K_LABEL: label,
        K_IMAGE_SIZE: len(new),
        K_IMAGE_HASH: hashlib.sha256(new).digest(),
        K_PAYLOAD_FORMAT: PAYLOAD_XZ_DETOOLS,
        K_PAYLOAD_SIZE: len(payload),
        K_PATCH_SIZE: len(patch),
        K_BLOCK_SIZE: BLOCK_SIZE,
        K_BLOCK_HASHES: block_hashes(payload),
    }
    if base:
        fields[K_BASE_SIZE] = len(base)
        fields[K_BASE_HASH] = hashlib.sha256(base).digest()
    body = pack(fields)
    public_key = public_bytes(private_key)
    manifest = pack([body, key_id(public_key), private_key.sign(signed_bytes(body))])
    if len(manifest) > MANIFEST_MAX:
        raise BundleError("the manifest takes %d bytes, more than the %d a node keeps: the payload is too large"
                          % (len(manifest), MANIFEST_MAX))
    return Bundle(manifest, payload)


def check_bundle(bundle, public_key, base=None, new=None):
    """Raises BundleError unless the bundle is what its manifest says, signed by `public_key`.
    With `base` (b"" for a whole image) the payload is also applied."""
    if bundle.key_id != key_id(public_key):
        raise BundleError("signed by key %s, not by %s" % (bundle.key_id.hex(), key_id(public_key).hex()))
    if not verify_signature(public_key, signed_bytes(bundle.body), bundle.signature):
        raise BundleError("the signature is not good")
    fields = bundle.fields
    if fields.get(K_FORMAT) != FORMAT:
        raise BundleError("manifest format %r, not %d" % (fields.get(K_FORMAT), FORMAT))
    if fields.get(K_PAYLOAD_FORMAT) != PAYLOAD_XZ_DETOOLS or fields.get(K_BLOCK_SIZE) != BLOCK_SIZE:
        raise BundleError("a payload format or block size this tool does not know")
    if fields.get(K_PAYLOAD_SIZE) != len(bundle.payload):
        raise BundleError("the payload is %d bytes, the manifest says %r" % (len(bundle.payload), fields.get(K_PAYLOAD_SIZE)))
    if fields.get(K_BLOCK_HASHES) != block_hashes(bundle.payload):
        raise BundleError("a block of the payload does not match its hash")
    patch = decompress(bundle.payload)
    if fields.get(K_PATCH_SIZE) != len(patch):
        raise BundleError("the difference is %d bytes, the manifest says %r" % (len(patch), fields.get(K_PATCH_SIZE)))
    is_delta = K_BASE_HASH in fields
    if base is not None:
        if is_delta and (len(base) != fields.get(K_BASE_SIZE) or hashlib.sha256(base).digest() != fields[K_BASE_HASH]):
            raise BundleError("the base image is not the one the bundle starts from")
        image = apply_patch(base if is_delta else b"", patch)
        if len(image) != fields.get(K_IMAGE_SIZE) or hashlib.sha256(image).digest() != fields.get(K_IMAGE_HASH):
            raise BundleError("applying the bundle does not give the image the manifest names")
        if new is not None and image != new:
            raise BundleError("applying the bundle does not give the new image")
    elif new is not None:
        if len(new) != fields.get(K_IMAGE_SIZE) or hashlib.sha256(new).digest() != fields.get(K_IMAGE_HASH):
            raise BundleError("the new image is not the one the manifest names")


def describe(bundle):
    fields = bundle.fields
    manifest_pieces = (len(bundle.manifest) + PIECE_SIZE - 1) // PIECE_SIZE
    payload_pieces = (len(bundle.payload) + PIECE_SIZE - 1) // PIECE_SIZE
    lines = [
        "update id       %s" % bundle.update_id.hex(),
        "signed by key   %s" % bundle.key_id.hex(),
        "sequence        %s" % fields.get(K_SEQUENCE),
        "board           %s" % fields.get(K_BOARD),
        "label           %s" % (fields.get(K_LABEL) or "-"),
        "image           %s bytes, SHA-256 %s" % (fields.get(K_IMAGE_SIZE), (fields.get(K_IMAGE_HASH) or b"").hex()),
    ]
    if K_BASE_HASH in fields:
        lines.append("from the image  %s bytes, SHA-256 %s" % (fields.get(K_BASE_SIZE), fields[K_BASE_HASH].hex()))
    else:
        lines.append("from the image  none: this is a whole image")
    lines += [
        "payload         %d bytes in %d blocks (%.1f %% of the image)"
        % (len(bundle.payload), bundle.blocks, 100.0 * len(bundle.payload) / max(1, fields.get(K_IMAGE_SIZE) or 1)),
        "manifest        %d bytes" % len(bundle.manifest),
        "LXMF messages   %d for the manifest, %d for the payload" % (manifest_pieces, payload_pieces),
    ]
    return "\n".join(lines)


# ─── The command line ───────────────────────────────────────────────────────
def _passphrase(args, confirm=False):
    if getattr(args, "no_passphrase", False):
        return None
    from_environment = os.environ.get("RTNODE_KEY_PASSPHRASE")
    if from_environment is not None:
        return from_environment.encode() or None
    first = getpass.getpass("Passphrase for the release key: ")
    if confirm and first != getpass.getpass("Once more: "):
        raise BundleError("the two passphrases differ")
    return first.encode() or None


def _load_key(args):
    try:
        return load_private_key(args.key, None)
    except BundleError as error:
        if "protected by a passphrase" not in str(error):
            raise
    return load_private_key(args.key, _passphrase(args))


def _read(path):
    with open(path, "rb") as handle:
        return handle.read()


def _public_key_argument(text):
    try:
        key = bytes.fromhex(text.strip())
    except ValueError:
        key = b""
    if len(key) != 32:
        raise BundleError("a public key is 64 hex digits")
    return key


def command_keygen(args):
    passphrase = _passphrase(args, confirm=True)
    if passphrase is None and not args.no_passphrase:
        raise BundleError("an empty passphrase: say --no-passphrase if the key is to be kept unprotected")
    key = new_private_key()
    save_private_key(key, args.keyfile, passphrase)
    public_key = public_bytes(key)
    print("release key written to %s" % args.keyfile)
    print("public key  %s" % public_key.hex())
    print("key id      %s" % key_id(public_key).hex())


def command_pubkey(args):
    args.key = args.keyfile
    public_key = public_bytes(_load_key(args))
    print("public key  %s" % public_key.hex())
    print("key id      %s" % key_id(public_key).hex())


def command_make(args):
    key = _load_key(args)
    bundle = make_bundle(key, args.board, args.sequence, _read(args.new),
                         base=_read(args.base) if args.base else b"", label=args.label or "")
    check_bundle(bundle, public_bytes(key), base=_read(args.base) if args.base else b"", new=_read(args.new))
    with open(args.output, "wb") as handle:
        handle.write(bundle.to_bytes())
    print(describe(bundle))


def command_inspect(args):
    print(describe(Bundle.from_bytes(_read(args.file))))


def command_verify(args):
    bundle = Bundle.from_bytes(_read(args.file))
    base = _read(args.base) if args.base else (None if K_BASE_HASH in bundle.fields else b"")
    check_bundle(bundle, _public_key_argument(args.pubkey), base=base, new=_read(args.new) if args.new else None)
    print(describe(bundle))
    if base is None:
        print("signature and payload are good; give --base to also apply the difference")
    else:
        print("signature and payload are good, and applying it gives the image the manifest names")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)

    keygen = commands.add_parser("keygen", help="make a release key")
    keygen.add_argument("keyfile")
    keygen.add_argument("--no-passphrase", action="store_true", help="leave the key file unprotected")
    keygen.set_defaults(run=command_keygen)

    pubkey = commands.add_parser("pubkey", help="print a release key's public key")
    pubkey.add_argument("keyfile")
    pubkey.set_defaults(run=command_pubkey)

    make = commands.add_parser("make", help="make and sign a bundle")
    make.add_argument("--key", required=True, help="the release key file")
    make.add_argument("--board", required=True, help="the board the image is for, as the node names it (heltec_v4, ...)")
    make.add_argument("--sequence", required=True, type=int, help="higher than that of every bundle made before")
    make.add_argument("--new", required=True, help="the new app image")
    make.add_argument("--base", help="the app image the nodes run now; without it the bundle holds the whole image")
    make.add_argument("--label", help="a name for people, such as the version")
    make.add_argument("-o", "--output", required=True)
    make.set_defaults(run=command_make)

    inspect = commands.add_parser("inspect", help="print what a bundle says")
    inspect.add_argument("file")
    inspect.set_defaults(run=command_inspect)

    verify = commands.add_parser("verify", help="check a bundle's signature and payload")
    verify.add_argument("file")
    verify.add_argument("--pubkey", required=True, help="the release key's public key, 64 hex digits")
    verify.add_argument("--base", help="the app image the bundle starts from, to apply it as a node would")
    verify.add_argument("--new", help="the app image it is to give")
    verify.set_defaults(run=command_verify)

    args = parser.parse_args(argv)
    try:
        args.run(args)
    except (BundleError, OSError) as error:
        print("rtnode_bundle.py: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
