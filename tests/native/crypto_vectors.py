#!/usr/bin/env python3
"""Cryptography vectors for tests/host/test_crypto_vectors.cpp, from Reticulum itself.

    crypto_vectors.py make > ../host/crypto_vectors.h    fresh vectors (needs rns 1.6.1)
    crypto_vectors.py check < lines                      check what `test_crypto_vectors --emit` printed

`make` asks the installed Reticulum (on OpenSSL, through PyCA) for SHA-256,
SHA-512, HMAC, HKDF, AES-CBC, X25519 and Ed25519 results on fixed inputs,
and for tokens, identity-encrypted messages and signatures it makes (new
each time: tokens carry a random IV). `check` goes the other way: Reticulum
decrypts the tokens and messages RTNode's code made, checks its signatures,
and derives the same public keys and addresses from its new keys.
"""

import hashlib
import sys

import RNS
from RNS.Cryptography import AES, HMAC, Token, hkdf
from RNS.Cryptography import Ed25519PrivateKey, Ed25519PublicKey, X25519PrivateKey, X25519PublicKey


def det(label, length):
    """Fixed bytes for a label (SHA-256 chained), so `make` is repeatable where it can be."""
    out = b""
    counter = 0
    while len(out) < length:
        out += hashlib.sha256(("%s/%d" % (label, counter)).encode()).digest()
        counter += 1
    return out[:length]


def h(data):
    return '"' + (data or b"").hex() + '"'


def table(name, columns, rows):
    lines = ["static const char* const %s[][%d] = {" % (name, columns)]
    for row in rows:
        lines.append("    { " + ", ".join(row) + " },")
    lines.append("};")
    return "\n".join(lines)


def clamp(k):
    k = bytearray(k)
    k[0] &= 0xF8
    k[31] = (k[31] & 0x7F) | 0x40
    return bytes(k)


def make():
    out = ["// Made by tests/native/crypto_vectors.py from Reticulum %s; do not edit." % RNS.__version__,
           "// Hex strings; \"\" is an absent salt or context.",
           "#pragma once", ""]

    rows = []
    for n in (0, 1, 55, 56, 63, 64, 65, 111, 112, 127, 128, 129, 300):
        msg = bytes(i % 256 for i in range(n))
        rows.append([h(msg), h(RNS.Cryptography.sha256(msg)), h(RNS.Cryptography.sha512(msg))])
    out.append("// message, SHA-256, SHA-512")
    out.append(table("HASH_VECTORS", 3, rows))

    rows = []
    for i, (klen, mlen) in enumerate(((16, 0), (32, 13), (64, 64), (65, 200), (100, 31), (1, 1))):
        key, msg = det("hmac-key-%d" % i, klen), det("hmac-msg-%d" % i, mlen)
        rows.append([h(key), h(msg), h(HMAC.new(key, msg).digest())])
    out.append("// key, message, HMAC-SHA256")
    out.append(table("HMAC_VECTORS", 3, rows))

    rows = []
    cases = ((32, 32, None, None), (64, 32, 32, None), (64, 32, 16, b"context"), (42, 22, 13, bytes(range(0xf0, 0xfa))),
             (200, 64, 64, None), (1, 1, None, b"x"))
    for i, (length, ilen, slen, context) in enumerate(cases):
        ikm = det("hkdf-ikm-%d" % i, ilen)
        salt = det("hkdf-salt-%d" % i, slen) if slen else None
        rows.append(['"%d"' % length, h(ikm), h(salt), h(context), h(hkdf(length=length, derive_from=ikm, salt=salt, context=context))])
    out.append("// length, input key material, salt, context, output")
    out.append(table("HKDF_VECTORS", 5, rows))

    for bits, cls in ((128, AES.AES_128_CBC), (256, AES.AES_256_CBC)):
        rows = []
        for i, n in enumerate((16, 48, 80, 496)):
            key, iv, pt = det("aes%d-key-%d" % (bits, i), bits // 8), det("aes%d-iv-%d" % (bits, i), 16), det("aes%d-pt-%d" % (bits, i), n)
            rows.append([h(key), h(iv), h(pt), h(cls.encrypt(pt, key, iv))])
        out.append("// key, IV, plaintext, ciphertext (AES-%d-CBC, no padding)" % bits)
        out.append(table("AES%d_VECTORS" % bits, 4, rows))

    # X25519: two keys stored clamped (as this stack generates them) and two
    # raw ones (as Python stores os.urandom(32); clamped inside the evaluation).
    keys = [clamp(det("x25519-%d" % i, 32)) for i in range(2)] + [det("x25519-raw-%d" % i, 32) for i in range(2)]
    pubs = [X25519PrivateKey.from_private_bytes(k).public_key().public_bytes() for k in keys]
    out.append("// private key, public key")
    out.append(table("X25519_KEY_VECTORS", 2, [[h(k), h(p)] for k, p in zip(keys, pubs)]))
    rows = []
    for i, k in enumerate(keys):
        peer = pubs[(i + 1) % len(keys)]
        shared = X25519PrivateKey.from_private_bytes(k).exchange(X25519PublicKey.from_public_bytes(peer))
        rows.append([h(k), h(peer), h(shared)])
    out.append("// private key, peer public key, shared secret")
    out.append(table("X25519_SHARED_VECTORS", 3, rows))

    rows = []
    for i, n in enumerate((0, 10, 500)):
        seed, msg = det("ed25519-seed-%d" % i, 32), det("ed25519-msg-%d" % i, n)
        key = Ed25519PrivateKey.from_private_bytes(seed)
        rows.append([h(seed), h(key.public_key().public_bytes()), h(msg), h(key.sign(msg))])
    out.append("// seed, public key, message, signature")
    out.append(table("ED25519_VECTORS", 4, rows))

    rows = []
    for i, (klen, n) in enumerate(((64, 0), (64, 1), (64, 16), (64, 100), (32, 15), (32, 33))):
        key, pt = det("token-key-%d" % i, klen), det("token-pt-%d" % i, n)
        rows.append([h(key), h(pt), h(Token(key).encrypt(pt))])
    out.append("// key, plaintext, token (made by Reticulum; random IV)")
    out.append(table("TOKEN_VECTORS", 3, rows))

    rows = []
    for i, n in enumerate((1, 64, 300)):
        prv = clamp(det("identity-x-%d" % i, 32)) + det("identity-ed-%d" % i, 32)
        identity = RNS.Identity.from_bytes(prv)
        pt, msg = det("identity-pt-%d" % i, n), det("identity-msg-%d" % i, n)
        rows.append([h(prv), h(identity.get_public_key()), h(identity.hash), h(pt), h(identity.encrypt(pt)),
                     h(msg), h(identity.sign(msg))])
    out.append("// private key, public key, address hash, plaintext, ciphertext to it, message, its signature")
    out.append(table("IDENTITY_VECTORS", 7, rows))

    head, body = out[:4], out[4:]
    print("\n".join(head))
    for i in range(0, len(body), 2):
        print("\n".join(body[i:i + 2]) + "\n")


def check():
    failures = checked = 0
    for line in sys.stdin:
        parts = line.split()
        if not parts or parts[0] not in ("token", "identity", "x25519", "ed25519"):
            continue
        kind, values = parts[0], [b"" if p == "-" else bytes.fromhex(p) for p in parts[1:]]
        try:
            if kind == "token":          # key, plaintext, token
                ok = Token(values[0]).decrypt(values[2]) == values[1]
            elif kind == "identity":     # private key, address hash, plaintext, ciphertext, message, signature
                identity = RNS.Identity.from_bytes(values[0])
                ok = (identity.hash == values[1] and identity.decrypt(values[3]) == values[2]
                      and identity.validate(values[5], values[4]))
            elif kind == "x25519":       # private key, public key
                ok = X25519PrivateKey.from_private_bytes(values[0]).public_key().public_bytes() == values[1]
            else:                        # seed, public key, message, signature
                key = Ed25519PrivateKey.from_private_bytes(values[0])
                pub = key.public_key()
                ok = pub.public_bytes() == values[1] and key.sign(values[2]) == values[3]
                Ed25519PublicKey.from_public_bytes(values[1]).verify(values[3], values[2])
        except Exception as e:
            ok = False
            print("  error: %s" % e)
        checked += 1
        if not ok:
            failures += 1
            print("FAIL %s" % line.strip()[:120])
    print("crypto_vectors check: %d checked, %d failed" % (checked, failures))
    return 1 if failures or checked == 0 else 0


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "make":
        make()
    elif len(sys.argv) == 2 and sys.argv[1] == "check":
        sys.exit(check())
    else:
        print(__doc__)
        sys.exit(2)
