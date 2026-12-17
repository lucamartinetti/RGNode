#!/usr/bin/env python3
"""LXMF vectors for tests/native/test_lxmf_lite.cpp and test_metrics.cpp, from LXMF itself.

    lxmf_vectors.py make > lxmf_vectors.h    fresh vectors (needs lxmf 1.3.1 or later)
    lxmf_vectors.py check < lines            check what `test_metrics --emit` printed

`make` has LXMF pack the messages RGNode has to read: telemetry requests as
Sideband sends them and in a few other shapes, messages that are no request,
and content that is no message at all. `check` goes the other way: it gives
LXMF a telemetry reply and an announce RGNode's code wrote, and fails unless
LXMF reads them as the message and the name they are meant to be, and the
collector (tools/rgnode_telemetry.py) reads every value in the telemetry.

With --sideband FILE (Sideband's sbapp/sideband/sense.py; its licence keeps
it out of this repository) `check` also has Sideband's own code read the
telemetry.
"""

import importlib.util
import os
import sys

import LXMF
import RNS
from RNS.vendor import umsgpack

# Fixed keys, so that the vectors change only when LXMF does.
SOURCE_KEY = bytes(range(1, 65))
DESTINATION_KEY = bytes(range(101, 165))
TIMESTAMP = 1764268800.25
TIMEBASE = 1764265200.5


def delivery(key):
    identity = RNS.Identity.from_bytes(key)
    return RNS.Destination(identity, RNS.Destination.OUT, RNS.Destination.SINGLE, "lxmf", "delivery")


SOURCE = delivery(SOURCE_KEY)
DESTINATION = delivery(DESTINATION_KEY)


def c_bytes(name, data):
    items = ["0x%02x" % b for b in data]
    if len(items) <= 16:
        return "static const uint8_t %s[%d] = { %s };" % (name, len(data), ", ".join(items))
    rows = ["    " + ", ".join(items[i:i + 16]) + "," for i in range(0, len(items), 16)]
    return "static const uint8_t %s[%d] = {\n%s\n};" % (name, len(data), "\n".join(rows))


def message(fields, content="", title="", stamp_cost=None):
    """What LXMF puts in the packet, and what it makes the message's id from."""
    lxm = LXMF.LXMessage(DESTINATION, SOURCE, content, title=title, fields=fields,
                         desired_method=LXMF.LXMessage.OPPORTUNISTIC, stamp_cost=stamp_cost)
    lxm.timestamp = TIMESTAMP
    # The stamp is made as the message is packed, not later by a router.
    lxm.defer_stamp = False
    lxm.pack()
    assert lxm.method == LXMF.LXMessage.OPPORTUNISTIC, "does not fit one packet"
    assert len(lxm.payload) == (5 if stamp_cost else 4), "the list has %d elements" % len(lxm.payload)
    in_packet = lxm.packed[LXMF.LXMessage.DESTINATION_LENGTH:]
    hashed = DESTINATION.hash + SOURCE.hash + umsgpack.packb(lxm.payload[:4])
    assert RNS.Identity.full_hash(hashed) == lxm.hash
    return in_packet, hashed


def request(timebase=TIMEBASE):
    return {LXMF.FIELD_COMMANDS: [{0x01: [timebase, False]}]}


def good_cases():
    ticket = [TIMESTAMP + 21 * 24 * 3600, bytes(range(16))]
    busy = {
        LXMF.FIELD_CUSTOM_DATA: {"a": [1, -5, -200, 2.5, None, True, b"\x00" * 40, "s" * 40, 70000, -70000, 2 ** 40]},
        LXMF.FIELD_THREAD: b"\x07" * 32,
    }
    busy.update(request())
    return [
        # name, fields, content, stamp cost, whether it asks for telemetry
        ("a telemetry request as Sideband sends it", request(), "", None, True),
        ("a telemetry request with a ticket", {**request(), LXMF.FIELD_TICKET: ticket}, "", None, True),
        ("a telemetry request in the old form", {LXMF.FIELD_COMMANDS: [{0x01: TIMEBASE}]}, "", None, True),
        ("a telemetry request after other commands", {LXMF.FIELD_COMMANDS: [{0x02: None}, {0x00: "status"}, {0x01: [0, True]}]}, "", None, True),
        ("a telemetry request among other fields", busy, "", None, True),
        ("a telemetry request with a stamp", request(), "", 4, True),
        ("a text message", {}, "Hello, node", None, False),
        ("a ping command", {LXMF.FIELD_COMMANDS: [{0x02: None}]}, "", None, False),
        ("telemetry, not a request for it", {LXMF.FIELD_TELEMETRY: umsgpack.packb({0x01: 1764268800})}, "", None, False),
        ("commands that are not a list", {LXMF.FIELD_COMMANDS: {0x01: [TIMEBASE, False]}}, "", None, False),
    ]


def bad_cases():
    """Content that is not one well-formed message."""
    head = SOURCE.hash + bytes(64)
    good = umsgpack.packb([TIMESTAMP, b"", b"", request()])
    return [
        ("nothing after the signature", head),
        ("a list of three", head + umsgpack.packb([TIMESTAMP, b"", b""])),
        ("not a list", head + umsgpack.packb({0: TIMESTAMP})),
        ("fields that are nil", head + umsgpack.packb([TIMESTAMP, b"", b"", None])),
        ("fields that are a list", head + umsgpack.packb([TIMESTAMP, b"", b"", [1, 2]])),
        ("a time that is text", head + umsgpack.packb(["now", b"", b"", {}])),
        ("a title that is a number", head + umsgpack.packb([TIMESTAMP, 7, b"", {}])),
        ("a byte after the list", head + good + b"\x00"),
        ("the byte MessagePack never uses", head + good[:-1] + b"\xc1"),
        ("content longer than the packet", head + b"\x94" + umsgpack.packb(TIMESTAMP) + b"\xc4\x00\xc4\xff" + b"\x80"),
        ("a map of more pairs than there are", head + b"\x94" + umsgpack.packb(TIMESTAMP) + b"\xc4\x00\xc4\x00\xdf\xff\xff\xff\xff\x01\x02"),
        ("a list of more elements than there are", head + b"\xdd\xff\xff\xff\xff" + umsgpack.packb(TIMESTAMP) + b"\xc4\x00\xc4\x00\x80"),
    ]


def make():
    out = [
        "// Made by tests/native/lxmf_vectors.py make, with LXMF %s on Reticulum %s." % (LXMF.__version__, RNS.__version__),
        "// Messages LXMF packed, and content that is no message. Not to be edited.",
        "",
        c_bytes("LXMF_DESTINATION", DESTINATION.hash),
        c_bytes("LXMF_SOURCE", SOURCE.hash),
        "static const double LXMF_TIMESTAMP = %r;" % TIMESTAMP,
        "",
    ]
    rows = []
    for index, (name, fields, content, stamp_cost, asks) in enumerate(good_cases()):
        in_packet, hashed = message(fields, content=content, stamp_cost=stamp_cost)
        out.append("// " + name)
        out.append(c_bytes("LXMF_GOOD_%d_CONTENT" % index, in_packet))
        out.append(c_bytes("LXMF_GOOD_%d_HASHED" % index, hashed))
        rows.append('    { "%s", LXMF_GOOD_%d_CONTENT, sizeof(LXMF_GOOD_%d_CONTENT), LXMF_GOOD_%d_HASHED, sizeof(LXMF_GOOD_%d_HASHED), %s },'
                    % (name, index, index, index, index, "true" if asks else "false"))
    out += [
        "",
        "struct LxmfGoodCase {",
        "    const char* name;",
        "    const uint8_t* content;   // what the packet holds: sender, signature, list",
        "    size_t content_length;",
        "    const uint8_t* hashed;    // what LXMF hashed for the message's id",
        "    size_t hashed_length;",
        "    bool telemetry_request;",
        "};",
        "static const LxmfGoodCase LXMF_GOOD_CASES[] = {",
        *rows,
        "};",
        "",
    ]
    rows = []
    for index, (name, content) in enumerate(bad_cases()):
        out.append("// " + name)
        out.append(c_bytes("LXMF_BAD_%d_CONTENT" % index, content))
        rows.append('    { "%s", LXMF_BAD_%d_CONTENT, sizeof(LXMF_BAD_%d_CONTENT) },' % (name, index, index))
    out += [
        "",
        "struct LxmfBadCase {",
        "    const char* name;",
        "    const uint8_t* content;",
        "    size_t content_length;",
        "};",
        "static const LxmfBadCase LXMF_BAD_CASES[] = {",
        *rows,
        "};",
    ]
    print("\n".join(out))


def sideband_telemeter(path):
    """Sideband's Telemeter class, from its sense.py; its geo module is not needed to unpack."""
    import types
    package = types.ModuleType("sideband")
    package.__path__ = []
    geo = types.ModuleType("sideband.geo")
    for name in ("orthodromic_distance", "euclidian_distance", "altitude_to_aamsl", "azalt", "angle_to_horizon",
                 "radio_horizon", "shared_radio_horizon"):
        setattr(geo, name, None)
    sys.modules["sideband"] = package
    sys.modules["sideband.geo"] = geo
    spec = importlib.util.spec_from_file_location("sideband.sense", path)
    sense = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(sense)
    return sense.Telemeter


def check(sideband=None):
    lines = dict(line.split(None, 1) for line in sys.stdin.read().splitlines() if line.strip())
    failures = []

    def expect(ok, what):
        if not ok:
            failures.append(what)

    timestamp = float(lines["timestamp"])
    utc = int(lines["utc"])
    values = {int(number): int(value) for number, value in (pair.split("=") for pair in lines["values"].split())}
    telemetry = bytes.fromhex(lines["telemetry"])
    reply = bytes.fromhex(lines["reply"])
    announce = bytes.fromhex(lines["announce"])
    name = lines["name"]

    # The telemetry, as MessagePack.
    temperature = int(lines["temperature"]) if "temperature" in lines else None
    unpacked = umsgpack.unpackb(telemetry)
    expect(unpacked == {0x01: utc, 0x04: [int(lines["percent"]), lines["charging"] == "1", temperature],
                        0xFF: [["rgnode", [values, None]]]},
           "the telemetry unpacks to something else: %r" % (unpacked,))

    # The reply, as LXMF reads a message it received: signed by the node,
    # the id made over the list as it was sent.
    expect(umsgpack.unpackb(reply) == [timestamp, b"", b"", {LXMF.FIELD_TELEMETRY: telemetry}],
           "the reply's list unpacks to something else")
    hashed = DESTINATION.hash + SOURCE.hash + reply
    signature = SOURCE.sign(hashed + RNS.Identity.full_hash(hashed))
    RNS.Identity.remember(b"\x00" * 32, SOURCE.hash, SOURCE.identity.get_public_key(), None)
    received = LXMF.LXMessage.unpack_from_bytes(DESTINATION.hash + SOURCE.hash + signature + reply)
    expect(received.signature_validated, "LXMF does not validate the reply's signature")
    expect(received.timestamp == timestamp, "LXMF reads another time")
    expect(received.fields == {LXMF.FIELD_TELEMETRY: telemetry}, "LXMF reads other fields")
    expect(received.content == b"" and received.title == b"", "LXMF reads a title or a content")
    in_packet = len(SOURCE.hash) + len(signature) + len(reply)
    expect(in_packet <= RNS.Packet.ENCRYPTED_MDU, "the reply is %d bytes, more than a packet holds" % in_packet)

    # The announce's app data.
    expect(LXMF.display_name_from_app_data(announce) == name, "LXMF reads another name from the announce")
    expect(LXMF.stamp_cost_from_app_data(announce) is None, "LXMF reads a stamp cost from the announce")

    # The collector (tools/rgnode_telemetry.py): every value under its name, scaled.
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools"))
    import rgnode_telemetry
    metrics = rgnode_telemetry.decode(telemetry)
    for number, metric, labels, kind, scale, text in rgnode_telemetry.TABLE:
        if number in values:
            got = metrics.get((metric, labels))
            expect(got is not None and abs(got - values[number] * scale) < 1e-9,
                   "the collector reads %s as %r, not %r" % (metric, got, values[number] * scale))
    if rgnode_telemetry.NEXT_HOP_NUMBER in values:
        label = 'next_hop="%08x"' % values[rgnode_telemetry.NEXT_HOP_NUMBER]
        expect(metrics.get((rgnode_telemetry.NEXT_HOP_NAME, label)) == 1, "the collector has no %s{%s}" % (rgnode_telemetry.NEXT_HOP_NAME, label))
    expect(metrics.get(("rgnode_chip_temperature_celsius", "")) == temperature,
           "the collector reads the temperature as %r" % (metrics.get(("rgnode_chip_temperature_celsius", "")),))

    if sideband:
        telemeter = sideband_telemeter(sideband).from_packed(telemetry)
        expect(telemeter is not None, "Sideband does not unpack the telemetry")
        if telemeter is not None:
            read = telemeter.read_all()
            expect(read.get("time") == {"utc": utc}, "Sideband reads another time: %r" % (read.get("time"),))
            expect(read.get("battery") == {"charge_percent": int(lines["percent"]), "charging": lines["charging"] == "1",
                                           "temperature": temperature},
                   "Sideband reads another battery: %r" % (read.get("battery"),))
            expect(read.get("custom") == {"rgnode": [values, None]}, "Sideband reads other values: %r" % (read.get("custom"),))

    for failure in failures:
        print("FAIL: " + failure, file=sys.stderr)
    if not failures:
        print("LXMF %s reads the reply, the telemetry and the announce%s" % (LXMF.__version__, ", and so does Sideband" if sideband else ""))
    return 1 if failures else 0


if __name__ == "__main__":
    RNS.loglevel = RNS.LOG_CRITICAL
    if len(sys.argv) >= 2 and sys.argv[1] == "make":
        make()
    elif len(sys.argv) >= 2 and sys.argv[1] == "check":
        sideband = sys.argv[3] if len(sys.argv) >= 4 and sys.argv[2] == "--sideband" else None
        sys.exit(check(sideband))
    else:
        sys.exit(__doc__)
