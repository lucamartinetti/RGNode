#!/usr/bin/env python3
"""A telemetry collector for the telemetry interop run (telemetry_interop.py).

Starts Reticulum on the config file it is given, and on it the collector of
tools/rgnode_telemetry.py, with its identity kept in --storage. Takes JSON
commands on stdin, one per line, and answers each with a JSON event that
carries the command's `id`.

Commands:
    pull {address, timeout}     ask a node as the collector does
    raw {address, timeout, kind, as}
                                send a request in a packet of its own and
                                watch what comes back. kind is
                                  "new"     a fresh request
                                  "again"   the last request sent, once more
                                  "old"     a request dated before the last one
                                  "forged"  a request that says it is from
                                            the address `as`, signed by this collector
    announce                    announce the collector
    quit
Events: ready {address}; pull {answered, metrics, seconds};
        raw {proved, replied}.

Needs rns 1.6.1 and lxmf 1.3.1, or later.
"""
import argparse
import json
import os
import shutil
import sys
import time
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))

import LXMF
import RNS
from RNS.vendor import umsgpack

import rgnode_telemetry


def emit(**event):
    event.setdefault("t", round(time.time(), 3))
    sys.stdout.write(json.dumps(event) + "\n")
    sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--config", required=True, help="a Reticulum config file")
    parser.add_argument("--workdir", required=True, help="this instance's Reticulum directory; its log goes there")
    parser.add_argument("--storage", required=True, help="where the collector keeps its identity")
    args = parser.parse_args()

    os.makedirs(args.workdir, exist_ok=True)
    shutil.copy(args.config, os.path.join(args.workdir, "config"))
    reticulum = RNS.Reticulum(args.workdir, loglevel=RNS.LOG_EXTREME, logdest=RNS.LOG_FILE)
    log = open(os.path.join(args.workdir, "collector.log"), "a")
    collector = rgnode_telemetry.Collector(args.storage, name=args.name, reticulum=reticulum,
                                           log=lambda text: (log.write(text + "\n"), log.flush()))
    time.sleep(1.5)  # the interfaces coming up
    collector.announce()
    emit(event="ready", name=args.name, address=collector.address.hex())

    last = {}  # what the last raw request was: its content and its time

    def node_destination(address, timeout):
        deadline = time.time() + timeout
        if RNS.Identity.recall(address) is None:
            RNS.Transport.request_path(address)
        while RNS.Identity.recall(address) is None:
            if time.time() > deadline:
                return None
            time.sleep(0.2)
        return RNS.Destination(RNS.Identity.recall(address), RNS.Destination.OUT, RNS.Destination.SINGLE, "lxmf", "delivery")

    def raw(command):
        address = bytes.fromhex(command["address"])
        timeout = command.get("timeout", 20)
        kind = command.get("kind", "new")
        node = node_destination(address, timeout)
        if node is None:
            return dict(proved=False, replied=False, error="the node's announce did not come")

        if kind == "again":
            content = last["content"]
        else:
            timestamp = time.time()
            if kind == "old":
                timestamp = last["timestamp"] - 30
            fields = {rgnode_telemetry.FIELD_COMMANDS: [{rgnode_telemetry.COMMAND_TELEMETRY_REQUEST: [timestamp, False]}]}
            packed = umsgpack.packb([timestamp, b"", b"", fields])
            source = bytes.fromhex(command["as"]) if kind == "forged" else collector.address
            hashed = address + source + packed
            signature = collector.identity.sign(hashed + RNS.Identity.full_hash(hashed))
            content = source + signature + packed
            if kind == "new":
                last["content"] = content
                last["timestamp"] = timestamp

        waiting = [threading.Event(), None]
        with collector.lock:
            collector.waiting[address] = waiting
        receipt = RNS.Packet(node, content).send()
        if receipt:
            receipt.set_timeout(timeout)
        deadline = time.time() + timeout
        # The whole time, also after a proof or a reply: a second reply, or a
        # late one, is what some scenarios look for.
        while time.time() < deadline:
            time.sleep(0.2)
        with collector.lock:
            collector.waiting.pop(address, None)
        proved = bool(receipt) and receipt.get_status() == RNS.PacketReceipt.DELIVERED
        return dict(proved=proved, replied=waiting[1] is not None)

    for line in sys.stdin:
        try:
            command = json.loads(line)
        except ValueError:
            continue
        cmd = command.get("cmd")
        if cmd == "pull":
            node = rgnode_telemetry.Node("node", bytes.fromhex(command["address"]))
            started = time.time()
            answered = collector.pull(node, command.get("timeout", 60))
            # The node's confirmation of an answered request can come a
            # moment after the answer.
            grace = time.time() + 2
            while answered and node.confirmed == 0 and time.time() < grace:
                time.sleep(0.05)
            metrics = {name + ("{%s}" % labels if labels else ""): value for (name, labels), value in node.metrics.items()}
            emit(event="pull", id=command.get("id"), answered=answered, metrics=metrics, seconds=round(time.time() - started, 2),
                 confirmed=node.confirmed, confirmed_after=node.confirmed_after)
        elif cmd == "raw":
            emit(event="raw", id=command.get("id"), **raw(command))
        elif cmd == "announce":
            collector.announce()
            emit(event="announce", id=command.get("id"))
        elif cmd == "quit":
            break
    emit(event="bye")
    os._exit(0)


if __name__ == "__main__":
    main()
