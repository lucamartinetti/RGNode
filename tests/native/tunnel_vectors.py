#!/usr/bin/env python3
"""Tunnel synthesis vectors for tests/host/test_tunnel_synthesis.cpp, from Reticulum itself.

    tunnel_vectors.py make > tunnel_vectors.h   fresh vectors (needs rns 1.6.1 or later)
    tunnel_vectors.py check < lines             check what `test_tunnel_synthesis --emit` printed

`make` has the installed Reticulum sign tunnel synthesis packets as a 1.6.1
node does (RETICULUM_BEHAVIOUR.md section 14), and some it rejects, for RGNode
to read. `check` goes the other way: it hands the packet RGNode made to
Reticulum's own handler, on a TCP-like interface, and fails unless Reticulum
takes it without a protocol violation and reads RGNode's name and version.
"""

import os
import sys
import tempfile

import RNS
import RNS.Discovery as D
from RNS.vendor import umsgpack


def c_bytes(name, data):
    items = ["0x%02x" % b for b in data]
    rows = ["    " + ", ".join(items[i:i + 16]) + "," for i in range(0, len(items), 16)]
    return "static const uint8_t %s[%d] = {\n%s\n};" % (name, len(data), "\n".join(rows))


def synthesis(identity, ext):
    """The data of a tunnel synthesis packet, signed by identity, with ext (a dict, or None)."""
    interface_hash = RNS.Identity.full_hash(b"tunnel_vectors interface")
    tunnel_id_data = identity.get_public_key() + interface_hash
    random_hash = RNS.Identity.get_random_hash()
    ext_payload = umsgpack.packb(ext) if ext is not None else b""
    signature = identity.sign(tunnel_id_data + random_hash + ext_payload)
    return tunnel_id_data + random_hash + signature + ext_payload


def make():
    identity = RNS.Identity()
    from RNS._version import __version__
    full = {D.TRANSPORT_IMPL: D.IMPLEMENTATION_NAME, D.TRANSPORT_VERS: __version__,
            D.TRANSPORT: True, D.DST_COST: 23.5, D.PR_COST: 15.8}
    missing = dict(full)
    del missing[D.PR_COST]
    whole_cost = dict(full)
    whole_cost[D.DST_COST] = 23
    out = [
        "// Made by tests/native/tunnel_vectors.py make, with rns %s. Do not edit." % __version__,
        "#pragma once",
        "#include <cstdint>",
        "",
        "// The transport identity hash that signed them.",
        c_bytes("TUNNEL_SIGNER", identity.hash),
        'static const char* const TUNNEL_VERSION = "%s";' % __version__,
        "// As a 1.6.1 node sends it.",
        c_bytes("TUNNEL_FULL", synthesis(identity, full)),
        "// As a node before 1.6.1 sends it: no extension.",
        c_bytes("TUNNEL_LEGACY", synthesis(identity, None)),
        "// Rejected: the path request cost is missing.",
        c_bytes("TUNNEL_MISSING", synthesis(identity, missing)),
        "// Rejected: a cost as a whole number, not a float.",
        c_bytes("TUNNEL_WHOLE_COST", synthesis(identity, whole_cost)),
    ]
    print("\n".join(out))


def reticulum():
    """A Reticulum instance with no interfaces, in a throwaway config directory."""
    configdir = tempfile.mkdtemp(prefix="rgnode-tunnel-")
    with open(os.path.join(configdir, "config"), "w") as config:
        config.write("[reticulum]\nenable_transport = no\nshare_instance = no\n\n[interfaces]\n")
    return RNS.Reticulum(configdir=configdir, loglevel=RNS.LOG_CRITICAL)


def check():
    data = None
    for line in sys.stdin:
        if line.startswith("synthesis "):
            data = bytes.fromhex(line.split()[1])
    if data is None:
        print("no synthesis line in the input", file=sys.stderr)
        return 1

    instance = reticulum()

    class Wire(RNS.Interfaces.Interface.Interface):
        def __str__(self): return "check"

    interface = Wire()
    interface.tunnels_allowed = True
    interface.synthesis_emitted = True  # no answer: this script has no transport identity

    class Carrier:
        receiving_interface = interface

    RNS.Transport.tunnel_synthesize_handler(data, Carrier())
    ok = (interface.protocol_violations == 0 and interface.remote_transport is not None
          and getattr(interface, "remote_impl", None) == "RGNode" and getattr(interface, "remote_vers", None))
    if not ok:
        print("Reticulum did not take RGNode's tunnel synthesis: %d violation(s), impl %r, version %r" % (
            interface.protocol_violations, getattr(interface, "remote_impl", None), getattr(interface, "remote_vers", None)),
            file=sys.stderr)
        return 1
    print("tunnel_vectors: Reticulum %s takes RGNode's tunnel synthesis (%s %s, transport %s, costs %s/%s)" % (
        __import__("RNS._version", fromlist=["__version__"]).__version__, interface.remote_impl,
        ".".join(map(str, interface.remote_vers)), interface.remote_is_tn, interface.remote_dst_cost, interface.remote_pr_cost))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2 or sys.argv[1] not in ("make", "check"):
        print(__doc__.strip(), file=sys.stderr)
        sys.exit(2)
    sys.exit(make() if sys.argv[1] == "make" else check())
