#!/usr/bin/env python3
"""A telemetry collector for the telemetry interop run (telemetry_interop.py).

Starts Reticulum on the config file it is given, and on it the collector of
tools/rgnode_telemetry.py, with its identity kept in --storage. Takes JSON
commands on stdin, one per line, and answers each with a JSON event that
carries the command's `id`.

Commands:
    pull {address, timeout, over, keep, way}
                                ask a node as the collector does. over is
                                "packet" (default), "link" or "auto"; with
                                keep, what the collector knows of the node
                                is kept for the next pull of it; way sets
                                the way "auto" starts with
    table {address, which, timeout, over}
                                ask a node for a table of radio neighbours
    direct {address, timeout}   ask it as LXMF's direct delivery does, left
                                to LXMF: a link, the request, and only then
                                who the collector is
    links {address, count, timeout}
                                set up that many links to the node at once,
                                say nothing on them, and count those that
                                come up
    raw {address, timeout, kind, as}
                                send a request in a packet of its own and
                                watch what comes back. kind is
                                  "new"     a fresh request
                                  "again"   the last request sent, once more
                                  "old"     a request dated before the last one
                                  "forged"  a request that says it is from
                                            the address `as`, signed by this collector
                                  "make"    a fresh request, written and not
                                            sent: the event has its `content`
    replay {address, content, timeout}
                                set up a link to the node, say nothing of
                                who this is, and send `content` over it:
                                somebody else's request, recorded
    announce                    announce the collector
    quit
Events: ready {address}; pull {answered, metrics, seconds, confirmed,
        over, link_up, way}; raw {proved, replied}; direct {delivered,
        replied, seconds}; links {up, closed}; replay {up, proved,
        on_link}.

--quiet: the collector never announces itself, so nobody holds its key or a
route to it.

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
    parser.add_argument("--quiet", action="store_true", help="never announce the collector")
    args = parser.parse_args()

    os.makedirs(args.workdir, exist_ok=True)
    shutil.copy(args.config, os.path.join(args.workdir, "config"))
    reticulum = RNS.Reticulum(args.workdir, loglevel=RNS.LOG_EXTREME, logdest=RNS.LOG_FILE)
    log = open(os.path.join(args.workdir, "collector.log"), "a")
    collector = rgnode_telemetry.Collector(args.storage, name=args.name, reticulum=reticulum,
                                           log=lambda text: (log.write(text + "\n"), log.flush()))
    time.sleep(1.5)  # the interfaces coming up
    if not args.quiet:
        collector.announce()
    emit(event="ready", name=args.name, address=collector.address.hex())
    kept = {}  # node address -> what the collector knows of it, for pulls that keep it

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
            if kind == "make":
                return dict(proved=False, replied=False, content=content.hex())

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

    def direct(command):
        # LXMF's own direct delivery, as Sideband uses it: LXMF sets up the
        # link, sends the request, and shows who it is on the link once the
        # request was acknowledged. The reply comes back on the link.
        address = bytes.fromhex(command["address"])
        timeout = command.get("timeout", 30)
        node = node_destination(address, timeout)
        if node is None:
            return dict(delivered=False, replied=False, error="the node's announce did not come")
        fields = {rgnode_telemetry.FIELD_COMMANDS: [{rgnode_telemetry.COMMAND_TELEMETRY_REQUEST: [time.time(), False]}]}
        message = LXMF.LXMessage(node, collector.destination, "", fields=fields, desired_method=LXMF.LXMessage.DIRECT)
        delivered = threading.Event()
        message.register_delivery_callback(lambda message: delivered.set())
        waiting = [threading.Event(), None]
        with collector.lock:
            collector.waiting[address] = waiting
        started = time.time()
        collector.router.handle_outbound(message)
        waiting[0].wait(timeout)
        seconds = round(time.time() - started, 2)
        with collector.lock:
            collector.waiting.pop(address, None)
        link = collector.router.direct_links.get(address)
        if link is not None:
            link.teardown()
        return dict(delivered=delivered.is_set(), replied=waiting[1] is not None, seconds=seconds)

    def replay(command):
        address = bytes.fromhex(command["address"])
        timeout = command.get("timeout", 30)
        node = node_destination(address, timeout)
        if node is None:
            return dict(up=False, proved=False, on_link=0, error="the node's announce did not come")
        settled = threading.Event()
        came = []
        link = RNS.Link(node, established_callback=lambda link: settled.set(), closed_callback=lambda link: settled.set())
        settled.wait(timeout)
        if link.status != RNS.Link.ACTIVE:
            return dict(up=False, proved=False, on_link=0)
        link.set_packet_callback(lambda data, packet: came.append(len(data)))
        receipt = RNS.Packet(link, address + bytes.fromhex(command["content"])).send()
        deadline = time.time() + timeout
        while time.time() < deadline:
            time.sleep(0.2)
        proved = bool(receipt) and receipt.get_status() == RNS.PacketReceipt.DELIVERED
        closed = link.status == RNS.Link.CLOSED
        link.teardown()
        return dict(up=True, proved=proved, on_link=len(came), closed=closed)

    def links(command):
        address = bytes.fromhex(command["address"])
        timeout = command.get("timeout", 20)
        node = node_destination(address, timeout)
        if node is None:
            return dict(up=0, closed=0, error="the node's announce did not come")
        made = [RNS.Link(node) for _ in range(command.get("count", 1))]
        deadline = time.time() + timeout
        while time.time() < deadline:
            time.sleep(0.2)
        up = sum(1 for link in made if link.status == RNS.Link.ACTIVE)
        closed = sum(1 for link in made if link.status == RNS.Link.CLOSED)
        for link in made:
            link.teardown()
        return dict(up=up, closed=closed)

    for line in sys.stdin:
        try:
            command = json.loads(line)
        except ValueError:
            continue
        cmd = command.get("cmd")
        if cmd == "pull":
            address = bytes.fromhex(command["address"])
            node = kept.get(address) if command.get("keep") else None
            if node is None:
                node = rgnode_telemetry.Node("node", address)
            if command.get("keep"):
                kept[address] = node
            if command.get("way"):
                node.way = command["way"]
            collector.delivery = command.get("over", "packet")
            before = node.confirmed
            started = time.time()
            answered = collector.pull(node, command.get("timeout", 60))
            # The node's confirmation of an answered request can come a
            # moment after the answer.
            grace = time.time() + 2
            while answered and node.confirmed == before and time.time() < grace:
                time.sleep(0.05)
            metrics = {name + ("{%s}" % labels if labels else ""): value for (name, labels), value in node.metrics.items()}
            emit(event="pull", id=command.get("id"), answered=answered, metrics=metrics, seconds=round(time.time() - started, 2),
                 confirmed=node.confirmed - before, confirmed_after=node.confirmed_after, over=node.asked_over,
                 link_up=node.link_up, way=node.way, outcome=rgnode_telemetry.outcome_text(node, answered))
        elif cmd == "table":
            node = rgnode_telemetry.Node("node", bytes.fromhex(command["address"]))
            collector.delivery = command.get("over", "packet")
            started = time.time()
            answered = rgnode_telemetry.fetch_table(collector, node, command["which"], command.get("timeout", 60))
            emit(event="table", id=command.get("id"), answered=answered, table=node.tables.get(command["which"]), identity=node.identity,
                 identity_of_collector=collector.identity.hash.hex(),
                 seconds=round(time.time() - started, 2), now=time.time())
        elif cmd == "direct":
            emit(event="direct", id=command.get("id"), **direct(command))
        elif cmd == "links":
            emit(event="links", id=command.get("id"), **links(command))
        elif cmd == "replay":
            emit(event="replay", id=command.get("id"), **replay(command))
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
