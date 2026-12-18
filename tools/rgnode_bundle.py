#!/usr/bin/env python3
"""Makes, signs and checks firmware update bundles for RGNodes.

    rgnode_bundle.py keygen KEYFILE              a new release key; prints its public key
    rgnode_bundle.py pubkey KEYFILE              the public key of a release key, for the nodes' setup pages
    rgnode_bundle.py make --key KEYFILE --board BOARD --sequence N --new NEW.bin [--base OLD.bin]
                          [--address-aware] -o FILE
    rgnode_bundle.py inspect FILE                what a bundle says
    rgnode_bundle.py verify FILE --pubkey HEX [--base OLD.bin] [--new NEW.bin]

A bundle is what a node needs to go from one firmware image to another: a
signed manifest and a payload. With --base the payload is the difference
between the two images, which is what goes over LoRa; without it, it is the
whole new image. NEW.bin and OLD.bin are app images as PlatformIO builds them
(rgnode_heltec_v4.bin), not the merged images the flashers write.

With --address-aware a difference is made against the old image with its
addresses rewritten to where things sit in the new one, which is several
times smaller when code has moved. Only a node whose firmware knows payload
format 2 takes such a bundle; an older one refuses it when it is offered.

A node takes a bundle only when its manifest is signed by a release key the
node was given, names the node's board, carries a sequence number higher than
any the node has confirmed, and, for a difference, starts from exactly the
image the node runs. Keep the release key off any machine that is online.

Needs the `cryptography` package, and `detools` to make or fully verify a
bundle. FIRMWARE_UPDATE.md in the RGNode repository has the formats.
"""

import argparse
import bisect
import getpass
import hashlib
import io
import lzma
import os
import struct
import sys

# ─── The formats, as FwBundle.h in the firmware reads them ──────────────────
MAGIC = b"RTFW\x01"                 # a bundle file, and a node's staging area, start with this
SIGN_CONTEXT = b"RGNode firmware manifest 1\x00"   # signed in front of the SHA-256 of the manifest's body
MANIFEST_MAX = 8192 - len(MAGIC) - 2
FORMAT = 1
BLOCK_SIZE = 4096
BLOCK_HASH_LENGTH = 16
KEY_ID_LENGTH = 8
UPDATE_ID_LENGTH = 4
PIECE_SIZE = 256                    # bytes of payload in one LXMF message
PAYLOAD_XZ_DETOOLS = 1              # an xz stream holding a detools sequential patch
PAYLOAD_XZ_DETOOLS_ADDRESSES = 2    # an xz stream holding an address map, then a detools sequential patch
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


# ─── Address-aware differences (payload format 2) ───────────────────────────
# New code moves what is behind it, and every call, constant load and stored
# address that points across the move changes: most of a plain difference is
# that. Here the node first rewrites the addresses in its own image to where
# the same things sit in the new one, from a short map the payload starts
# with, and the patch is made against that rewritten image.
#
# The rewriting is a fixed rule over the image's bytes (AddressMap.rewrite,
# FwAddressMap.h in the firmware), the same on both sides. It need not find
# every address, nor only addresses: what it gets wrong the patch puts right,
# and the image that comes out is checked against the manifest's hash as ever.
ADDRESS_MAP_MAGIC = b"RGA\x01"
ADDRESS_CHUNK = 4096                # a region is rewritten in pieces of this size, each on its own
ADDRESS_REGIONS_MAX, ADDRESS_RANGES_MAX, ADDRESS_MOVES_MAX = 16, 16, 1024
REGION_WORDS, REGION_CODE = 0, 1    # stored addresses only; or Xtensa instructions too
ESP_IMAGE_MAGIC, ESP_CHIP_ESP32S3 = 0xE9, 9
ESP32S3_CODE = ((0x42000000, 0x44000000), (0x40370000, 0x403E0000))    # flash and RAM a program runs from
ESP32S3_RAM = (0x3FC88000, 0x3FD00000)
_U32 = 0xFFFFFFFF


class AddressMap:
    """What a node needs to rewrite its image: where the image's regions are
    loaded, which values count as addresses, and how far things moved."""

    def __init__(self, regions, ranges, moves):
        self.regions = sorted(regions)      # (offset in the image, size, address of its first byte, kind)
        self.ranges = list(ranges)          # (low, high): a value from low up to high is taken for an address
        self.moves = sorted(moves)          # (address, shift): from this address on, things moved by shift
        self._starts = [move[0] for move in self.moves]

    def pack(self):
        parts = [ADDRESS_MAP_MAGIC, struct.pack("<HHHH", len(self.regions), len(self.ranges), len(self.moves), 0)]
        parts += [struct.pack("<IIII", *region) for region in self.regions]
        parts += [struct.pack("<II", *one) for one in self.ranges]
        parts += [struct.pack("<Ii", *move) for move in self.moves]
        return b"".join(parts)

    @classmethod
    def unpack(cls, data, base_size):
        """The map at the start of `data` and its length, checked as a node checks it."""
        if len(data) < 12 or data[:4] != ADDRESS_MAP_MAGIC:
            raise BundleError("the difference does not start with an address map")
        regions, ranges, moves, zero = struct.unpack_from("<HHHH", data, 4)
        if zero or regions > ADDRESS_REGIONS_MAX or ranges > ADDRESS_RANGES_MAX or moves > ADDRESS_MOVES_MAX:
            raise BundleError("an address map larger than a node takes")
        size = 12 + 16 * regions + 8 * ranges + 8 * moves
        if len(data) < size:
            raise BundleError("the address map is cut short")
        at = 12
        regions = [struct.unpack_from("<IIII", data, at + 16 * i) for i in range(regions)]
        at += 16 * len(regions)
        ranges = [struct.unpack_from("<II", data, at + 8 * i) for i in range(ranges)]
        at += 8 * len(ranges)
        moves = [struct.unpack_from("<Ii", data, at + 8 * i) for i in range(moves)]
        end = 0
        for offset, length, _, kind in regions:
            if offset < end or length == 0 or length > base_size or offset > base_size - length or kind > REGION_CODE:
                raise BundleError("the address map's regions are not in order inside the base image")
            end = offset + length
        if any(low >= high for low, high in ranges):
            raise BundleError("the address map has an empty range")
        if any(moves[i][0] >= moves[i + 1][0] for i in range(len(moves) - 1)):
            raise BundleError("the address map's moves are not in order")
        return cls(regions, ranges, moves), size

    def shift(self, address):
        at = bisect.bisect_right(self._starts, address) - 1
        return self.moves[at][1] if at >= 0 else 0

    def is_address(self, value):
        for low, high in self.ranges:
            if low <= value < high:
                return True
        return False

    def rewrite_chunk(self, data, address, kind):
        """A chunk of a region as the node rewrites it; `address` is where its first byte is loaded."""
        out = bytearray(data)
        size = len(data)
        taken = bytearray(size)
        shift, is_address = self.shift, self.is_address
        # Stored addresses: every aligned word whose value is an address.
        for at in range((-address) & 3, size - 3, 4):
            value = data[at] | data[at + 1] << 8 | data[at + 2] << 16 | data[at + 3] << 24
            if is_address(value):
                taken[at] = taken[at + 1] = taken[at + 2] = taken[at + 3] = 1
                moved = shift(value)
                if moved:
                    out[at:at + 4] = struct.pack("<I", (value + moved) & _U32)
        if kind != REGION_CODE:
            return bytes(out)
        # Instructions, one after the other from the start of the chunk: the
        # calls and the constant loads, which name their target by its
        # distance. A stored address is stepped over a byte at a time.
        at = 0
        while at + 3 <= size:
            if taken[at]:
                at += 1
                continue
            op0 = data[at] & 15
            if (op0 == 5 or op0 == 1) and not (taken[at + 1] or taken[at + 2]):
                pc = (address + at) & _U32
                new_pc = (pc + shift(pc)) & _U32
                if op0 == 5:        # CALL0, CALL4, CALL8, CALL12: 18 bits, in words, from the next aligned word
                    word = data[at] | data[at + 1] << 8 | data[at + 2] << 16
                    offset = word >> 6
                    if offset & 0x20000:
                        offset -= 0x40000
                    target = ((pc & ~3) + 4 + (offset << 2)) & _U32
                    if is_address(target):
                        distance = ((target + shift(target)) & _U32) - ((new_pc & ~3) + 4)
                        if distance % 4 == 0:
                            new_offset = distance // 4
                            if new_offset != offset and -0x20000 <= new_offset < 0x20000:
                                word = (word & 0x3F) | ((new_offset & 0x3FFFF) << 6)
                                out[at], out[at + 1], out[at + 2] = word & 255, word >> 8 & 255, word >> 16
                else:               # L32R: 16 bits, in words, always backwards
                    offset = data[at + 1] | data[at + 2] << 8
                    target = (((pc + 3) & ~3) + ((offset - 0x10000) << 2)) & _U32
                    if is_address(target):
                        distance = ((target + shift(target)) & _U32) - ((new_pc + 3) & ~3)
                        if distance % 4 == 0:
                            new_offset = distance // 4 + 0x10000
                            if new_offset != offset and 0 <= new_offset < 0x10000:
                                out[at + 1], out[at + 2] = new_offset & 255, new_offset >> 8
            at += 2 if op0 >= 8 else 3
        return bytes(out)

    def rewrite(self, base):
        """The base image with its addresses rewritten."""
        out = bytearray(base)
        for offset, size, address, kind in self.regions:
            for at in range(0, size, ADDRESS_CHUNK):
                length = min(ADDRESS_CHUNK, size - at)
                start = offset + at
                out[start:start + length] = self.rewrite_chunk(base[start:start + length], (address + at) & _U32, kind)
        return bytes(out)


def image_regions(image):
    """The segments of an ESP32-S3 app image as regions: (offset, size, address, kind)."""
    if len(image) < 24 or image[0] != ESP_IMAGE_MAGIC or struct.unpack_from("<H", image, 12)[0] != ESP_CHIP_ESP32S3:
        raise BundleError("an address-aware difference needs ESP32-S3 app images")
    regions = []
    at = 24
    for _ in range(image[1]):
        if at + 8 > len(image):
            raise BundleError("the image's segments run past its end")
        address, size = struct.unpack_from("<II", image, at)
        at += 8
        if at + size > len(image):
            raise BundleError("the image's segments run past its end")
        if size:
            kind = REGION_CODE if any(low <= address < high for low, high in ESP32S3_CODE) else REGION_WORDS
            regions.append((at, size, address, kind))
        at += size
    if not regions or len(regions) > ADDRESS_REGIONS_MAX:
        raise BundleError("an image of %d segments" % len(regions))
    return regions


def _moves(samples, least):
    """From (address, shift) samples in address order: where the shift changes. A shift seen fewer than
    `least` times in a row is left out."""
    runs = []
    for address, shift in samples:
        if runs and runs[-1][1] == shift:
            runs[-1][2] += 1
        else:
            runs.append([address, shift, 1])
    moves = []
    for address, shift, count in runs:
        if count >= least and (not moves or moves[-1][1] != shift):
            moves.append((address, shift))
    return moves


def _moves_of_regions(old, old_regions, new, new_regions, window=16):
    """How the contents of the old image's regions moved, from stretches of bytes found once in each image.
    A stretch is looked for in every region of its kind, not in the region at the same place in the list:
    the build tool cuts the segments that go to RAM where it suits the image's layout, so two images of one
    firmware need not have the same segments in the same order."""
    samples = []
    for kind in (REGION_WORDS, REGION_CODE):
        step = 4 if kind == REGION_CODE else 1
        seen, twice = {}, set()
        for offset, size, address, region_kind in old_regions:
            if region_kind != kind:
                continue
            for at in range((-address) % step, size - window + 1, step):
                key = old[offset + at:offset + at + window]
                if key in seen:
                    twice.add(key)
                else:
                    seen[key] = address + at
        for offset, size, address, region_kind in new_regions:
            if region_kind != kind:
                continue
            at = (-address) % step
            while at <= size - window:
                key = new[offset + at:offset + at + window]
                found = seen.get(key)
                if found is not None and key not in twice:
                    samples.append((found, (address + at) - found))
                    at += window
                else:
                    at += step
    samples.sort()
    moves = _moves(samples, 2)
    # What is behind a region did not move with it, unless another region goes on from there.
    starts = {address for _, _, address, _ in old_regions}
    ends = sorted({address + size for _, size, address, _ in old_regions} - starts)
    out = []
    for move in sorted(moves + [(end, None) for end in ends], key=lambda move: (move[0], move[1] is not None)):
        if move[1] is None:
            out.append((move[0], 0))
        elif out and out[-1][0] == move[0]:
            out[-1] = move
        else:
            out.append(move)
    return out


def _moves_of_ram(old, old_regions, new, new_regions, address_map, ram):
    """How the variables without bytes in the image (the bss) moved, from the stored addresses pointing at them:
    the same stored address in the new image says where its variable is now."""
    def place(regions, address):
        for offset, size, start, _ in regions:
            if start <= address and address + 4 <= start + size:
                return offset + (address - start)
        return None
    in_image = [(address, address + size) for _, size, address, _ in old_regions]
    samples = []
    for offset, size, address, _ in old_regions:
        for at in range((-address) & 3, size - 3, 4):
            value = struct.unpack_from("<I", old, offset + at)[0]
            if not ram[0] <= value < ram[1] or any(low <= value < high for low, high in in_image):
                continue
            there = place(new_regions, (address + at + address_map.shift(address + at)) & _U32)
            if there is None:
                continue
            now = struct.unpack_from("<I", new, there)[0]
            if ram[0] <= now < ram[1]:
                samples.append((value, now - value))
    samples.sort()
    return _moves(samples, 3)


def _fewer_moves(moves, most):
    """At most `most` of the moves: those that say the least are left out, each the one that holds for the
    shortest stretch of addresses, which then goes with the move in front of it."""
    moves = list(moves)
    while len(moves) > most:
        spans = [moves[i + 1][0] - moves[i][0] for i in range(len(moves) - 1)]
        del moves[spans.index(min(spans))]
    return moves


def make_address_map(old, new, rounds=3):
    """The address map from `old` to `new`, and `old` rewritten with it. Each round matches the image as
    rewritten so far, which finds more: a stretch holding addresses matches only once they are right."""
    old_regions, new_regions = image_regions(old), image_regions(new)
    ranges = [(address, address + size) for _, size, address, _ in old_regions] + [ESP32S3_RAM]
    rewritten = old
    address_map = None
    for _ in range(rounds):
        moves = _moves_of_regions(rewritten, old_regions, new, new_regions)
        address_map = AddressMap(old_regions, ranges, moves)
        moves = sorted(moves + _moves_of_ram(old, old_regions, new, new_regions, address_map, ESP32S3_RAM))
        merged = []
        for move in moves:
            if merged and merged[-1][0] == move[0]:
                merged[-1] = move
            elif not merged or merged[-1][1] != move[1]:
                merged.append(move)
        address_map = AddressMap(old_regions, ranges, _fewer_moves(merged, ADDRESS_MOVES_MAX))
        rewritten = address_map.rewrite(old)
    return address_map, rewritten


def make_address_aware_patch(base, new):
    """An address map and the detools patch from the rewritten `base` to `new`: payload format 2."""
    address_map, rewritten = make_address_map(base, new)
    return address_map.pack() + make_patch(rewritten, new)


def apply_payload(base, patch, payload_format):
    """The image a decompressed payload gives from `base`."""
    if payload_format == PAYLOAD_XZ_DETOOLS:
        return apply_patch(base, patch)
    if payload_format != PAYLOAD_XZ_DETOOLS_ADDRESSES:
        raise BundleError("payload format %r is not one this tool knows" % payload_format)
    address_map, size = AddressMap.unpack(patch, len(base))
    return apply_patch(address_map.rewrite(base), patch[size:])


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


def make_bundle(private_key, board, sequence, new, base=b"", label="", payload_format=PAYLOAD_XZ_DETOOLS):
    """A signed bundle from `base` (empty: a whole image) to `new`."""
    if not 1 <= sequence <= 0xFFFFFFFF:
        raise BundleError("the sequence number is between 1 and 4294967295")
    if not 1 <= len(board.encode()) <= BOARD_MAX or len(label.encode()) > LABEL_MAX:
        raise BundleError("the board name takes 1 to %d bytes, the label at most %d" % (BOARD_MAX, LABEL_MAX))
    if not new:
        raise BundleError("the new image is empty")
    if payload_format == PAYLOAD_XZ_DETOOLS_ADDRESSES:
        if not base:
            raise BundleError("an address-aware difference needs a base image")
        patch = make_address_aware_patch(base, new)
    elif payload_format == PAYLOAD_XZ_DETOOLS:
        patch = make_patch(base, new)
    else:
        raise BundleError("payload format %r is not one this tool makes" % payload_format)
    payload = compress(patch)
    if apply_payload(base, patch, payload_format) != new:
        raise BundleError("the difference does not give back the new image")
    if decompress(payload) != patch:
        raise BundleError("the payload does not decompress to the difference")
    fields = {
        K_FORMAT: FORMAT,
        K_SEQUENCE: sequence,
        K_BOARD: board,
        K_LABEL: label,
        K_IMAGE_SIZE: len(new),
        K_IMAGE_HASH: hashlib.sha256(new).digest(),
        K_PAYLOAD_FORMAT: payload_format,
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
    payload_format = fields.get(K_PAYLOAD_FORMAT)
    if payload_format not in (PAYLOAD_XZ_DETOOLS, PAYLOAD_XZ_DETOOLS_ADDRESSES) or fields.get(K_BLOCK_SIZE) != BLOCK_SIZE:
        raise BundleError("a payload format or block size this tool does not know")
    if fields.get(K_PAYLOAD_SIZE) != len(bundle.payload):
        raise BundleError("the payload is %d bytes, the manifest says %r" % (len(bundle.payload), fields.get(K_PAYLOAD_SIZE)))
    if fields.get(K_BLOCK_HASHES) != block_hashes(bundle.payload):
        raise BundleError("a block of the payload does not match its hash")
    patch = decompress(bundle.payload)
    if fields.get(K_PATCH_SIZE) != len(patch):
        raise BundleError("the difference is %d bytes, the manifest says %r" % (len(patch), fields.get(K_PATCH_SIZE)))
    is_delta = K_BASE_HASH in fields
    if payload_format == PAYLOAD_XZ_DETOOLS_ADDRESSES and not is_delta:
        raise BundleError("an address-aware payload without a base image")
    if base is not None:
        if is_delta and (len(base) != fields.get(K_BASE_SIZE) or hashlib.sha256(base).digest() != fields[K_BASE_HASH]):
            raise BundleError("the base image is not the one the bundle starts from")
        image = apply_payload(base if is_delta else b"", patch, payload_format)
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
        if fields.get(K_PAYLOAD_FORMAT) == PAYLOAD_XZ_DETOOLS_ADDRESSES:
            lines.append("difference      address-aware (payload format 2): for nodes whose firmware knows it")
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
    from_environment = os.environ.get("RGNODE_KEY_PASSPHRASE")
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
    base = _read(args.base) if args.base else b""
    new = _read(args.new)
    bundle = make_bundle(key, args.board, args.sequence, new, base=base, label=args.label or "")
    if args.address_aware:
        if not base:
            raise BundleError("--address-aware is for a difference: give --base")
        aware = make_bundle(key, args.board, args.sequence, new, base=base, label=args.label or "",
                            payload_format=PAYLOAD_XZ_DETOOLS_ADDRESSES)
        # A change that moves nothing is as small without the map.
        if len(aware.payload) < len(bundle.payload):
            bundle = aware
    check_bundle(bundle, public_bytes(key), base=base, new=new)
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
    make.add_argument("--address-aware", action="store_true",
                      help="make the difference address-aware (payload format 2) when that is smaller; "
                           "only for nodes whose firmware knows the format")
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
        print("rgnode_bundle.py: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
