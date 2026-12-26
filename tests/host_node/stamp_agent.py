#!/usr/bin/env python3
"""One Python Reticulum instance for the network stamp interop run (stamp_interop.py).

Starts Reticulum on the config file it is given and takes JSON commands on
stdin, one per line, answering with JSON events on stdout. It owns
rgnodestamps.<name> (announced on command) and rgnodestamps.<name>.silent
(never announced, so the only way to find it is a path request that this
instance answers).

Commands: announce; path {dest, timeout}; has_path {dest}; value {dest}; quit.
Events: ready, announced, path, has_path, value.

Runs on Reticulum from before 1.6 too, where --no-stamps changes nothing.
"""
import argparse
import json
import os
import shutil
import sys
import time

import RNS


def emit(**event):
    event.setdefault("t", round(time.time(), 3))
    sys.stdout.write(json.dumps(event) + "\n")
    sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--config", required=True, help="a Reticulum config file")
    parser.add_argument("--workdir", required=True, help="this instance's Reticulum directory; its log goes there")
    parser.add_argument("--stamp-silent", action="store_true",
                        help="make the silent destination's announce stamp before reporting ready")
    parser.add_argument("--no-stamps", action="store_true",
                        help="put no stamps on path requests and announces, as Reticulum before 1.6")
    parser.add_argument("--lenient", action="store_true",
                        help="require no stamps of others, as Reticulum 1.6.1 by default (1.6.2 requires them)")
    args = parser.parse_args()

    os.makedirs(args.workdir, exist_ok=True)
    shutil.copy(args.config, os.path.join(args.workdir, "config"))
    RNS.Reticulum(args.workdir, loglevel=RNS.LOG_EXTREME, logdest=RNS.LOG_FILE)
    if args.no_stamps and hasattr(RNS.Transport, "STAMP_PRS"):
        RNS.Transport.STAMP_PRS = False
        RNS.Transport.STAMP_DESTINATIONS = False
    if args.lenient and hasattr(RNS.Transport, "STAMPS_ENFORCED"):
        RNS.Transport.STAMPS_ENFORCED = False
        RNS.Transport.LR_STAMPS_ENFORCED = False
    identity = RNS.Identity()

    destinations = {}
    for key, aspects in (("main", (args.name,)), ("silent", (args.name, "silent"))):
        destination = RNS.Destination(identity, RNS.Destination.IN, RNS.Destination.SINGLE, "rgnodestamps", *aspects)
        destination.set_proof_strategy(RNS.Destination.PROVE_ALL)
        destinations[key] = destination

    # A path request for a destination that was never announced is answered
    # with an announce, whose stamp (Reticulum 1.6) is made then: seconds of
    # proof of work, at times more than the 15 s a transport keeps the
    # request open (Transport.PATH_REQUEST_TIMEOUT), and the answer is then
    # not passed back. Made here instead, it is ready (and kept) when asked
    # for, and phone-path-silent measures the path request's way through the
    # node rather than the remote's luck.
    if args.stamp_silent and getattr(RNS.Transport, "STAMP_DESTINATIONS", False) and hasattr(destinations["silent"], "_await_stamp"):
        destinations["silent"]._await_stamp()

    time.sleep(1.5)  # the interfaces coming up
    emit(event="ready", name=args.name, version=RNS.__version__, dest=destinations["main"].hash.hex(),
         silent=destinations["silent"].hash.hex(), identity=identity.hash.hex(), transport=RNS.Transport.identity.hash.hex(),
         requires_stamps=getattr(RNS.Transport, "STAMPS_ENFORCED", False),
         stamps=getattr(RNS.Transport, "STAMP_PRS", False))

    for line in sys.stdin:
        try:
            command = json.loads(line)
        except ValueError:
            continue
        cmd = command.get("cmd")
        if cmd == "announce":
            destinations["main"].announce()
            emit(event="announced", dest=destinations["main"].hash.hex())
        elif cmd == "path":
            dest = bytes.fromhex(command["dest"])
            start = time.time()
            RNS.Transport.request_path(dest)
            deadline = start + command.get("timeout", 15)
            while not RNS.Transport.has_path(dest) and time.time() < deadline:
                time.sleep(0.05)
            found = RNS.Transport.has_path(dest)
            emit(event="path", dest=command["dest"], found=found, seconds=round(time.time() - start, 2),
                 hops=RNS.Transport.hops_to(dest) if found else None)
        elif cmd == "has_path":
            dest = bytes.fromhex(command["dest"])
            emit(event="has_path", dest=command["dest"], found=RNS.Transport.has_path(dest))
        elif cmd == "value":
            # The value of the stamp on the destination's last announce, where Reticulum reads stamps.
            dest = bytes.fromhex(command["dest"])
            recall = getattr(RNS.Identity, "recall_stamp_value", None)
            emit(event="value", dest=command["dest"], value=recall(dest) if recall else None)
        elif cmd == "quit":
            break
    emit(event="bye")
    os._exit(0)


if __name__ == "__main__":
    main()
