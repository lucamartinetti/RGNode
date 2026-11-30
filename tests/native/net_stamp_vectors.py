#!/usr/bin/env python3
"""Network stamp vectors for tests/native/test_net_stamp.cpp, from Reticulum itself.

    net_stamp_vectors.py make > net_stamp_vectors.h    fresh vectors (needs rns 1.6.1 or later)
    net_stamp_vectors.py check < lines                 check what `test_net_stamp --emit` printed

`make` asks the installed Reticulum for targets, values, stamps, a path
request and an announce; the stamps are new each time. `check` goes the
other way: it gives Reticulum the stamps,
the path request and the announce extension RTNode's code made, and fails
unless Reticulum accepts every one at its default costs.
"""

import os
import sys
import tempfile

import RNS
from RNS import Stamps

DEST = bytes.fromhex("6b9f66014d9853faab220fba47d02761")
TID = bytes.fromhex("45450857ab2943cf4d12f6c2064f5ab4")
TAG = bytes.fromhex("a1b2c3d4e5f60718293a4b5c6d7e8f90")


def c_bytes(name, data):
    items = ["0x%02x" % b for b in data]
    if len(items) <= 16:
        return "static const uint8_t %s[%d] = { %s };" % (name, len(data), ", ".join(items))
    rows = ["    " + ", ".join(items[i:i + 16]) + "," for i in range(0, len(items), 16)]
    return "static const uint8_t %s[%d] = {\n%s\n};" % (name, len(data), "\n".join(rows))


def target_bytes(cost):
    return Stamps.target_from_cost(cost).to_bytes(32, "big")


def value_fp(material, stamp):
    # A value is a whole number of 1/256ths, and may be above the highest cost.
    return round(Stamps.stamp_value(material, stamp) * 256)


def value_of_hash(chosen):
    """The value Reticulum gives a stamp whose hash comes out as chosen."""
    real = RNS.Identity.full_hash
    RNS.Identity.full_hash = lambda data: chosen
    try:
        return value_fp(b"", b"")
    finally:
        RNS.Identity.full_hash = real


def meets(chosen, cost_fp):
    """Whether Reticulum accepts a stamp whose hash comes out as chosen, at a cost in 1/256ths."""
    real = RNS.Identity.full_hash
    RNS.Identity.full_hash = lambda data: chosen
    try:
        return Stamps.stamp_valid(b"", cost_fp / 256, b"")
    finally:
        RNS.Identity.full_hash = real


def quiet_reticulum():
    """A Reticulum instance with no interfaces and no shared instance."""
    configdir = tempfile.mkdtemp(prefix="rtnode-vectors-")
    with open(os.path.join(configdir, "config"), "w") as config:
        config.write("[reticulum]\nenable_transport = no\nshare_instance = no\n\n[interfaces]\n")
    return RNS.Reticulum(configdir=configdir, loglevel=RNS.LOG_CRITICAL)


def make():
    print("#pragma once")
    print()
    print("// Network stamp vectors from Reticulum itself, for test_net_stamp.cpp.")
    print("// Don't edit: this is what `net_stamp_vectors.py make` printed, with rns %s." % RNS.__version__)
    print()
    print("// cost in 1/256ths, target")
    print("static const struct { uint16_t cost; uint8_t target[32]; } TARGETS[] = {")
    for cost in (1 / 256, 1.0, 8.0, 8.5, 12.5, 15.8, 23.5, 25.0, 31.99609375, 32.0, 64.25, 99.99609375, 100.0):
        target = ", ".join("0x%02x" % b for b in target_bytes(cost))
        print("    { %5d, { %s } },  // %s" % (Stamps.cost_to_fp(cost), target, Stamps.cost_str(Stamps.cost_to_fp(cost))))
    print("};")
    print()

    # Hashes on and beside a target, and at the ends of the range: the value
    # Reticulum gives each, and whether it accepts each at a cost.
    hashes = [bytes(32), bytes(31) + b"\x01", b"\xff" * 32, b"\x80" + bytes(31), b"\x7f" + b"\xff" * 31]
    for cost in (1 / 256, 8.0, 8.5, 15.8, 23.5, 25.0, 99.99609375, 100.0):
        target = Stamps.target_from_cost(cost)
        hashes += [(target + delta).to_bytes(32, "big") for delta in (-1, 0, 1)]
    print("// hash, its value in 1/256ths, a cost in 1/256ths, whether the hash meets that cost")
    print("static const struct { uint8_t hash[32]; uint32_t value; uint16_t cost; bool meets; } HASHES[] = {")
    for index, chosen in enumerate(hashes):
        value = value_of_hash(chosen)
        cost_fp = (0, 1, 2048, 2176, 4045, 6016, 6400, 25599, 25600)[index % 9]
        print("    { { %s }, %d, %d, %s }," % (", ".join("0x%02x" % b for b in chosen), value, cost_fp, "true" if meets(chosen, cost_fp) else "false"))
    print("};")
    print()

    print("// decimal cost, the same in 1/256ths")
    print("static const struct { double decimal; uint16_t cost; } COSTS[] = {")
    for cost in (0, 0.001, 0.002, 1, 12.5, 15.8, 23.5, 25.0, 25.001953125, 99.999, 100, 250, -3):
        print("    { %r, %d }," % (cost, Stamps.cost_to_fp(cost)))
    print("};")
    print()

    # Path request stamps, at a whole cost, a fractional one and the default.
    material = RNS.Transport.pr_stamp_material(DEST, TAG)
    print(c_bytes("PR_DESTINATION", DEST))
    print(c_bytes("PR_TRANSPORT_ID", TID))
    print(c_bytes("PR_TAG", TAG))
    print("// stamp, its value in 1/256ths")
    print("static const struct { uint8_t stamp[14]; uint32_t value; } PR_STAMPS[] = {")
    default_stamp = None
    for cost in (8.0, 8.5, RNS.Transport.PR_VALUE):
        stamp, _ = Stamps.generate_stamp(material, cost, expand_rounds=0, size=RNS.Identity.STAMPLENGTH)
        assert Stamps.stamp_valid(stamp, cost, material)
        default_stamp = stamp
        print("    { { %s }, %d },  // made for %s" % (", ".join("0x%02x" % b for b in stamp), value_fp(material, stamp), cost))
    print("};")
    request = DEST + TID + TAG + bytes([RNS.Identity.EXTPAYLOADMARKER, 0x00]) + default_stamp
    parsed = RNS.Transport.parse_path_request(request)
    assert parsed == (DEST, TID, TAG, request[48:])
    assert RNS.Transport.validate_pr_stamp(parsed[3][2:], DEST, TAG)
    print("// destination, transport id, tag, extension with the last stamp above")
    print(c_bytes("PR_STAMPED", request))
    print()

    # A real announce, stamped by Reticulum at a value low enough to make here.
    reticulum = quiet_reticulum()
    RNS.Transport.DESTINATION_VALUE = 12.25
    identity = RNS.Identity()
    destination = RNS.Destination(identity, RNS.Destination.IN, RNS.Destination.SINGLE, "rtnode", "vectors")
    destination.set_link_cost(12.5)
    packet = destination.announce(app_data=b"RTNode", send=False)
    if packet is None:
        # The stamp was not ready: Reticulum queued the announce. Make it now.
        packet = destination._announce(app_data=b"RTNode", send=False)
    packet.pack()
    data = packet.data
    app_data = data[64 + 10 + 10 + 64:]
    ext = app_data[-RNS.Identity.EXTPAYLOADLENGTH:]
    stamp_material = destination.hash + identity.get_public_key() + destination.name_hash
    assert destination.stamp_material() == stamp_material
    assert ext[2:16] == destination.stamp
    print("// An announce from Reticulum: destination hash, then the packet's data")
    print("// (public key, name hash, random hash, signature, app data \"RTNode\" + extension).")
    print(c_bytes("ANNOUNCE_DESTINATION", destination.hash))
    print(c_bytes("ANNOUNCE_DATA", data))
    print("static const uint32_t ANNOUNCE_STAMP_VALUE = %d;  // made for 12.25" % value_fp(stamp_material, destination.stamp))
    print("static const uint16_t ANNOUNCE_LINK_COST = %d;" % Stamps.cost_to_fp(destination.get_link_cost()))
    del reticulum


def check():
    """Lines of `name hex`, as `test_net_stamp --emit` prints them."""
    given = {}
    for line in sys.stdin:
        parts = line.split()
        if len(parts) == 2:
            given[parts[0]] = bytes.fromhex(parts[1])

    failures = []

    def expect(ok, what):
        print(("ok    " if ok else "FAIL  ") + what)
        if not ok:
            failures.append(what)

    # A path request RTNode stamped, as Reticulum reads one off the wire.
    request = given["path_request"]
    parsed = RNS.Transport.parse_path_request(request)
    expect(len(request) == RNS.Transport.PR_STAMPED_LENGTH and parsed is not None, "path request has the stamped length and parses")
    destination_hash, transport_id, tag, ext = parsed
    expect(ext is not None and ext[0] == RNS.Identity.EXTPAYLOADMARKER and ext[1] == 0x00, "its extension starts with the marker and no flags")
    stamp = ext[RNS.Transport.PR_EXT_HEADERLENGTH:]
    expect(RNS.Transport.validate_pr_stamp(stamp, destination_hash, tag), "Reticulum accepts its stamp at the default cost (%s)" % RNS.Transport.PR_COST)
    value = Stamps.stamp_value(RNS.Transport.pr_stamp_material(destination_hash, tag), stamp)
    expect(round(value * 256) == int.from_bytes(given["path_request_value"], "big"), "Reticulum gives it the value RTNode did (%s)" % value)

    # An announce extension RTNode made for a destination's stamp material.
    material = given["announce_material"]
    ext = given["announce_ext"]
    expect(len(ext) == RNS.Identity.EXTPAYLOADLENGTH and ext[0] == RNS.Identity.EXTPAYLOADMARKER and ext[1] == 0x00, "announce extension has the length, the marker and no flags")
    stamp = ext[RNS.Identity.EXTHEADERLENGTH:RNS.Identity.EXTHEADERLENGTH + RNS.Identity.STAMPLENGTH]
    expect(Stamps.stamp_valid(stamp, RNS.Transport.DESTINATION_VALUE, material), "Reticulum accepts its stamp at the value announces are made for (%s)" % RNS.Transport.DESTINATION_VALUE)
    expect(Stamps.stamp_valid(stamp, RNS.Transport.DESTINATION_COST, material), "and at the cost announces must meet (%s)" % RNS.Transport.DESTINATION_COST)
    value = Stamps.stamp_value(material, stamp)
    expect(round(value * 256) == int.from_bytes(given["announce_value"], "big"), "Reticulum gives it the value RTNode did (%s)" % value)
    anchor = ext[-1]
    link_cost = Stamps.cost_from_bytes(bytes([anchor & 0x7F, ext[-2]]))
    expect(not anchor & 0x80 and Stamps.cost_to_fp(link_cost) == int.from_bytes(given["announce_link_cost"], "big"), "the extension's link cost reads back (%s)" % link_cost)

    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    if len(sys.argv) == 2 and sys.argv[1] == "make":
        make()
    elif len(sys.argv) == 2 and sys.argv[1] == "check":
        check()
    else:
        sys.exit(__doc__)
