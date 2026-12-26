#!/usr/bin/env python3
"""Telemetry over LXMF between RGNode's code and Python LXMF, on a host.

    phone --- host_node --- server --- collector, stranger
        LAN side       backbone

and, for a node that has LoRa only:

    host_node B --- air --- host_node A --- server --- collector
              LAN side of both       backbone

and, for a node that has LoRa only and is moved (the run "moved"):

                         near ------------------.
    host_node --- air --- far --- far-uplink --- core --- collector
                         new --- new-uplink ----'

and, for whom the node hears by radio (the run "device"):

    host_node --- device: a shared instance --- collector, a program on it

There the air is a radio channel (air.py): what one station sends, every
station in reach hears. The node is in reach of the near neighbour, then of
the far one instead, then of the new one too while the far one has lost its
uplink.

host_node is RGNode's transport and its telemetry responder built for the
host (host_node.cpp, TelemetryResponder.h), answering with made-up values.
The collector is tools/rgnode_telemetry.py, on Python Reticulum and LXMF
(telemetry_agent.py); the stranger is another one, which the node does not
list. The server is a Python transport node that requires stamps, as
Reticulum 1.6.2 is to do by default; the phone and the air are plain Python
instances (stamp_agent.py), the air a transport node standing in for the
radio channel between two boards.

Each line of the output is one thing the node should or should not have
done (CONTRACT_TESTS.md, "Telemetry over LXMF, on a host").
run_telemetry.sh builds the node and calls this.

    telemetry_interop.py --node HOST_NODE [--python PY] [--only gateway,lora-only,moved,device]

HOST_NODE must be built with -DTELEMETRY_REPLY_INTERVAL_S=8, so that the wait
between two replies to one requester does not take a minute each time.
--python needs rns 1.6.1 and lxmf 1.3.1, or later.
"""
import argparse
import itertools
import json
import os
import subprocess
import sys
import tempfile
import time

from stamp_interop import Agent, config, tcp_client, tcp_server

REPLY_INTERVAL = 8          # what the node under test was built with
STALE_AFTER = 72            # Transport's PATH_STALE_THRESHOLD, seconds

# What host_node.cpp makes up, as the collector should give it out.
MADE_UP = {
    "rgnode_boots_total": 7,
    "rgnode_uptime_seconds": 4242,
    "rgnode_battery_volts": 3.987,
    "rgnode_battery_percent": 87,
    "rgnode_lora_online": 1,
    "rgnode_wifi_connected": 0,
    "rgnode_battery_charging": 0,
    "rgnode_lora_noise_floor_dbm": -112,
    "rgnode_lora_last_snr_db": -9.25,
    'rgnode_info{version="2.0.1"}': 1,
    "rgnode_update_blocks_stored": 120,
    "rgnode_update_blocks": 412,
    "rgnode_update_pieces_stored": 5,
    "rgnode_chip_temperature_celsius": 31,
    "rgnode_lora_crc_errors_total": 17,
    "rgnode_lora_busy_waits_total": 4,
}

# The way back the reply took (TELEMETRY.md, "The values"): real, not made
# up. Side: 1 the node's LAN side, which stands for LoRa; 2 its backbone.
LORA, WAN = 1, 2


def way_back(metrics):
    """(hops, next hop, side, age in seconds, unacknowledged, doubts) of a reply; None for what it lacks."""
    next_hops = [name.split('"')[1] for name in metrics if name.startswith("rgnode_reply_route_next_hop{")]
    return (metrics.get("rgnode_reply_route_hops"), next_hops[0] if len(next_hops) == 1 else None,
            metrics.get("rgnode_reply_route_side"), metrics.get("rgnode_reply_route_age_seconds"),
            metrics.get("rgnode_replies_unacknowledged_total"), metrics.get("rgnode_route_doubts_total"))


def check_way_back(report, name, metrics, hops, side, next_hop=True, unacknowledged=0, doubts=0):
    """A reply that went by a route: its hops and side as given, a next hop (or "none"), an age of under
    ten minutes, and the counts. hops None: one over a link, with a side and no route."""
    got_hops, got_next, got_side, age, got_unack, got_doubts = way_back(metrics)
    if hops is None:
        ok = got_hops is None and got_next is None and age is None and got_side == side
    else:
        ok = (got_hops == hops and got_side == side and (got_next not in (None, "none") if next_hop else got_next == "none")
              and age is not None and 0 <= age < 600)
    ok = ok and (unacknowledged is None or got_unack == unacknowledged) and (doubts is None or got_doubts == doubts)
    report.check(name, ok, "hops %r, next hop %r, side %r, age %r s, unacknowledged %r, doubts %r"
                 % (got_hops, got_next, got_side, age, got_unack, got_doubts))
    return got_next


class Collector(Agent):
    """A telemetry_agent.py process."""

    ids = itertools.count(1)

    def __init__(self, python, name, config_text, work, storage, quiet=False):
        super().__init__(python, name, config_text, work, ("--storage", storage) + (("--quiet",) if quiet else ()),
                         script="telemetry_agent.py")

    def call(self, cmd, seconds, **params):
        call_id = next(Collector.ids)
        self.process.stdin.write(json.dumps(dict(params, cmd=cmd, id=call_id)) + "\n")
        self.process.stdin.flush()
        answer = self.wait(cmd, seconds, id=call_id)
        if answer is None:
            raise RuntimeError("%s did not answer %s" % (self.name, cmd))
        return answer

    def pull(self, address, timeout, **how):
        return self.call("pull", timeout + 30, address=address, timeout=timeout, **how)

    def table(self, address, which, timeout, **how):
        return self.call("table", timeout + 30, address=address, which=which, timeout=timeout, **how)

    def direct(self, address, timeout):
        return self.call("direct", timeout + 60, address=address, timeout=timeout)

    def links(self, address, count, timeout):
        return self.call("links", timeout + 60, address=address, count=count, timeout=timeout)

    def replay(self, address, content, timeout):
        return self.call("replay", 2 * timeout + 60, address=address, content=content, timeout=timeout)

    def raw(self, address, kind, timeout=12, **params):
        return self.call("raw", timeout + 60, address=address, kind=kind, timeout=timeout, **params)


class Air(Agent):
    """An air.py process: a radio channel, with stations in and out of reach."""

    def __init__(self, python, name, work, ports, reach):
        super().__init__(python, name, "", work, ("--ports", ",".join(map(str, ports)), "--reach", ",".join(map(str, reach))),
                         script="air.py")

    def reach(self, port, on):
        self.process.stdin.write(json.dumps(dict(cmd="reach", port=port, on=on)) + "\n")
        self.process.stdin.flush()
        if self.wait("reach", 10, port=port, on=on) is None:
            raise RuntimeError("the air did not answer")


class Node:
    """A host_node process."""

    def __init__(self, binary, work, name, lan_port, wan_port=None, requesters=None, announce_interval=None, neighbours=None):
        self.binary = binary
        self.arguments = ["--lan", "127.0.0.1:%d" % lan_port, "--keep", os.path.join(work, name + "-kept")]
        if wan_port:
            self.arguments += ["--wan", "127.0.0.1:%d" % wan_port]
        if requesters:
            self.arguments += ["--telemetry", ",".join(requesters)]
        if announce_interval:
            self.arguments += ["--announce-interval", str(announce_interval)]
        if neighbours:
            self.arguments += ["--neighbours", neighbours]
        os.makedirs(os.path.join(work, name + "-kept"), exist_ok=True)
        self.log_path = os.path.join(work, name + ".log")
        self.process = None
        self.start()

    def start(self):
        self.log = open(self.log_path, "a")
        self.process = subprocess.Popen([self.binary] + self.arguments, stdout=self.log, stderr=subprocess.STDOUT)

    def stop(self):
        if self.process:
            self.process.terminate()
            self.process.wait()
            self.process = None
            self.log.close()

    def lines(self):
        with open(self.log_path) as log:
            return log.read().splitlines()

    def telemetry_address(self, seconds=20):
        deadline = time.time() + seconds
        while time.time() < deadline:
            for line in self.lines():
                if line.startswith("HOSTNODE telemetry "):
                    return line.split()[2]
            time.sleep(0.5)
        raise RuntimeError("the node did not start its telemetry; see %s" % self.log_path)


class Report:
    def __init__(self):
        self.checks = 0
        self.wrong = 0

    def check(self, name, ok, detail=""):
        self.checks += 1
        self.wrong += 0 if ok else 1
        print("  %-4s  %-22s %s" % ("ok" if ok else "FAIL", name, detail), flush=True)
        return ok


def values_as_made_up(metrics, backbone):
    expected = dict(MADE_UP, rgnode_backbone_connected=1 if backbone else 0)
    wrong = ["%s is %r, not %r" % (name, metrics.get(name), value) for name, value in expected.items()
             if metrics.get(name) is None or abs(metrics[name] - value) > 1e-9]
    # The counters of the node's links are real. The request came in, and the
    # node's announces went out, over the side it was asked from; on its LAN
    # side a node with a backbone has only sent, to a phone that says nothing.
    counted = [("wan", "rx"), ("wan", "tx"), ("lora", "tx")] if backbone else [("lora", "rx"), ("lora", "tx")]
    for side, way in counted:
        for what in ("packets", "bytes"):
            name = 'rgnode_interface_%s_%s_total{side="%s"}' % (way, what, side)
            if not metrics.get(name, 0) > 0:
                wrong.append("%s is %r" % (name, metrics.get(name)))
    # What transport did is counted for real: the node took the collector's
    # announce before it could answer, and learned the route back from it.
    for name in ("rgnode_announces_received_total", "rgnode_paths_learned_total"):
        if not metrics.get(name, 0) > 0:
            wrong.append("%s is %r" % (name, metrics.get(name)))
    if not backbone and any('side="wan"' in name for name in metrics):
        wrong.append("a node without a backbone reports one")
    return wrong


def gateway(binary, python, work, port, report):
    """A node with a backbone, asked from the backbone side."""
    lan_port, wan_port, far_port = port, port + 1, port + 2
    agents = []
    node = None
    try:
        server = Agent(python, "server", config(True, tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port), True), work)
        agents.append(server)
        phone = Agent(python, "phone", config(False, tcp_server("lan", lan_port)), work)
        agents.append(phone)
        if not server.wait("ready", 30) or not phone.wait("ready", 30):
            raise RuntimeError("the server or the phone did not start")
        collector_storage = os.path.join(work, "collector-storage")
        collector = Collector(python, "collector", config(False, tcp_client("far", far_port)), work, collector_storage)
        agents.append(collector)
        stranger = Collector(python, "stranger", config(False, tcp_client("far", far_port)), work, os.path.join(work, "stranger-storage"))
        agents.append(stranger)
        collector_ready = collector.wait("ready", 60)
        stranger_ready = stranger.wait("ready", 60)
        if not collector_ready or not stranger_ready:
            raise RuntimeError("a collector did not start")

        node = Node(binary, work, "node", lan_port, wan_port, [collector_ready["address"]])
        address = node.telemetry_address()
        replies = 0   # what the node has sent so far, as it counts them

        # The first answer waits for the node's announce to reach the
        # collector, and that for the announce's stamp: the server takes no
        # announce without one.
        first = collector.pull(address, 240)
        report.check("answered", first["answered"], "%.1f s" % first["seconds"] if first["answered"] else "")
        if not first["answered"]:
            return
        report.check("request-confirmed", first.get("confirmed") == 1, "the collector counts %r confirmed" % first.get("confirmed"))
        wrong = values_as_made_up(first["metrics"], backbone=True)
        report.check("values", not wrong, "; ".join(wrong))
        check_way_back(report, "way-back", first["metrics"], 2, WAN)
        report.check("counts-its-replies", first["metrics"].get("rgnode_telemetry_replies_total") == replies,
                     "says %r before this one" % first["metrics"].get("rgnode_telemetry_replies_total"))
        replies += 1

        # One reply to a requester in REPLY_INTERVAL seconds.
        at_once = collector.pull(address, 5)
        report.check("too-soon", not at_once["answered"], "asked again at once: %s" % ("answered" if at_once["answered"] else "no answer"))
        time.sleep(REPLY_INTERVAL + 2)
        later = collector.pull(address, 30)
        report.check("after-the-interval", later["answered"] and later["metrics"].get("rgnode_telemetry_replies_total") == replies
                     and later["metrics"].get("rgnode_telemetry_rejected_total", 0) >= 1,
                     "replies before it %r, messages not answered %r" % (later["metrics"].get("rgnode_telemetry_replies_total"),
                                                                        later["metrics"].get("rgnode_telemetry_rejected_total")))
        replies += 1 if later["answered"] else 0
        rejected = later["metrics"].get("rgnode_telemetry_rejected_total", 0)

        # Its radio neighbours, of which this node keeps no table.
        time.sleep(REPLY_INTERVAL + 2)
        off = collector.table(address, "direct", 12)
        report.check("no-neighbours-when-off", not off["answered"], "a node with them turned off: %s" % ("answered" if off["answered"] else "no answer"))

        # Someone the node does not list, and someone using a listed address.
        unlisted = stranger.pull(address, 25)
        report.check("stranger", not unlisted["answered"], "an unlisted collector: %s" % ("answered" if unlisted["answered"] else "no answer"))
        forged = stranger.raw(address, "forged", **{"as": collector_ready["address"]})
        report.check("forged", not forged["proved"], "a listed address, another's signature: %s" % ("acknowledged" if forged["proved"] else "not acknowledged"))

        # A request, then the same request once more: acknowledged both
        # times, answered once. Then one dated before it.
        time.sleep(REPLY_INTERVAL + 2)
        fresh = collector.raw(address, "new")
        report.check("request-in-a-packet", fresh["proved"] and fresh["replied"], "acknowledged %s, answered %s" % (fresh["proved"], fresh["replied"]))
        replies += 1 if fresh["replied"] else 0
        again = collector.raw(address, "again")
        report.check("sent-again", again["proved"] and not again["replied"], "acknowledged %s, answered %s" % (again["proved"], again["replied"]))
        old = collector.raw(address, "old")
        report.check("older", not old["proved"] and not old["replied"], "acknowledged %s, answered %s" % (old["proved"], old["replied"]))

        # None of that was answered, and all of it was counted.
        time.sleep(REPLY_INTERVAL + 2)
        after = collector.pull(address, 30)
        report.check("only-the-listed", after["answered"] and after["metrics"].get("rgnode_telemetry_replies_total") == replies
                     and after["metrics"].get("rgnode_telemetry_rejected_total", 0) > rejected,
                     "replies before it %r (expected %d), messages not answered %r (before: %r)"
                     % (after["metrics"].get("rgnode_telemetry_replies_total"), replies,
                        after["metrics"].get("rgnode_telemetry_rejected_total"), rejected))
        replies += 1 if after["answered"] else 0

        # The path back to the collector is by now older than Transport
        # takes for fresh, and the collector announces nothing new: the
        # node goes on answering, twice more.
        for attempt in ("path-gone-stale", "path-stale-again"):
            time.sleep(STALE_AFTER + 8)
            stale = collector.pull(address, 40)
            report.check(attempt, stale["answered"], "%.1f s" % stale["seconds"] if stale["answered"] else "no answer")

        # The node restarts, with its identity kept: it has forgotten the
        # collector's key and the path, and asks for them.
        node.stop()
        node.start()
        restarted = collector.pull(address, 120)
        report.check("node-restarted", restarted["answered"] and restarted["metrics"].get("rgnode_telemetry_replies_total") == 0,
                     "%.1f s" % restarted["seconds"] if restarted["answered"] else "no answer")

        # The collector restarts, with its identity kept.
        collector.stop()
        agents.remove(collector)
        collector = Collector(python, "collector", config(False, tcp_client("far", far_port)), work, collector_storage)
        agents.append(collector)
        again_ready = collector.wait("ready", 60)
        if not again_ready or again_ready["address"] != collector_ready["address"]:
            raise RuntimeError("the collector did not come back as itself")
        time.sleep(REPLY_INTERVAL + 2)
        back = collector.pull(address, 120)
        report.check("collector-restarted", back["answered"], "%.1f s" % back["seconds"] if back["answered"] else "no answer")
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


def lora_only(binary, python, work, port, report):
    """A node without a backbone, asked through one that has it."""
    air_port, wan_port, far_port = port, port + 1, port + 2
    agents = []
    nodes = []
    try:
        server = Agent(python, "server", config(True, tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port), True), work)
        agents.append(server)
        # The air passes on what it hears, a path request for a destination
        # it does not know included: a listener in gateway mode does that.
        air = Agent(python, "air", config(True, tcp_server("air", air_port, "gateway")), work)
        agents.append(air)
        if not server.wait("ready", 30) or not air.wait("ready", 30):
            raise RuntimeError("the server or the air did not start")
        collector = Collector(python, "collector", config(False, tcp_client("far", far_port)), work, os.path.join(work, "collector-storage"))
        agents.append(collector)
        collector_ready = collector.wait("ready", 60)
        if not collector_ready:
            raise RuntimeError("the collector did not start")

        nodes.append(Node(binary, work, "gateway", air_port, wan_port))
        far_node = Node(binary, work, "node", air_port, None, [collector_ready["address"]], neighbours="-97,5.25")
        nodes.append(far_node)
        address = far_node.telemetry_address()

        first = collector.pull(address, 300)
        report.check("answered", first["answered"], "%.1f s" % first["seconds"] if first["answered"] else "")
        if not first["answered"]:
            return
        wrong = values_as_made_up(first["metrics"], backbone=False)
        report.check("values", not wrong, "; ".join(wrong))
        # collector, server, node A, the air (a transport node), node B
        check_way_back(report, "way-back", first["metrics"], 4, LORA)

        # The same over a link, which passes through the node with the backbone.
        time.sleep(REPLY_INTERVAL + 2)
        linked = collector.pull(address, 60, over="link")
        report.check("over-a-link", linked["answered"] and linked["link_up"], linked.get("outcome", ""))
        if linked["answered"]:
            check_way_back(report, "way-back-on-a-link", linked["metrics"], None, LORA)

        # Whom the node hears by radio: nobody directly, and the gateway's
        # announce through one relay, the air. The collector's came only as
        # the answer to the node's path request, so it is not entered.
        for name, which, over in (("neighbours-direct", "direct", "packet"), ("neighbours-relayed", "relayed", "packet"),
                                  ("neighbours-over-a-link", "relayed", "link")):
            time.sleep(REPLY_INTERVAL + 2)
            answer = collector.table(address, which, 60, over=over)
            table = answer["table"] or {"entries": [], "kept": None, "time": 0}
            entries = table["entries"]
            good = answer["answered"] and table["kept"] == len(entries) and answer["now"] - 60 < table["time"] <= answer["now"]
            if which == "direct":
                good = good and entries == []
            else:
                good = good and len(entries) == 1 and entries[0]["node"] != answer["identity_of_collector"] and all(
                    entry["hops"] == 2 and entry["medium"] == "lora" and set(entry["last_leg_rssi_dbm"].values()) == {-97}
                    and set(entry["last_leg_snr_db"].values()) == {5.25}
                    and table["kept_since"] - 1 <= entry["first_heard"] <= entry["last_heard"] <= table["time"] for entry in entries)
            report.check(name, good, "%.1f s, %r" % (answer["seconds"], [(entry["node"][:8], entry.get("relay", "")[:8], entry.get("hops"), entry["samples"]) for entry in entries]))

        time.sleep(STALE_AFTER + 8)
        stale = collector.pull(address, 40)
        report.check("path-gone-stale", stale["answered"], "%.1f s" % stale["seconds"] if stale["answered"] else "no answer")
    finally:
        for node in nodes:
            node.stop()
        for agent in agents:
            agent.stop()


def device(binary, python, work, port, report):
    """A node beside a device whose shared Reticulum instance serves a program, the collector."""
    for transport in (True, False):
        case = "device-transport-%s" % ("on" if transport else "off")
        os.makedirs(os.path.join(work, case))
        agents = []
        node = None
        try:
            def shared(on, interfaces):
                return config(on, interfaces).replace("share_instance = No", "share_instance = Yes\n  instance_name = rgnode-%d-%d" % (os.getpid(), port))
            host = Agent(python, "device", shared(transport, tcp_server("radio", port)), os.path.join(work, case))
            agents.append(host)
            host_ready = host.wait("ready", 60)
            if not host_ready:
                raise RuntimeError("the device did not start")
            collector = Collector(python, "collector", shared(False, ""), os.path.join(work, case), os.path.join(work, case, "storage"), quiet=True)
            agents.append(collector)
            ready = collector.wait("ready", 60)
            if not ready:
                raise RuntimeError("the collector did not start")
            node = Node(binary, os.path.join(work, case), "node", port, None, [ready["address"]], neighbours="-97,5.25")
            address = node.telemetry_address()
            time.sleep(3)
            # The program's announce, and one of the device's own.
            collector.call("announce", 90)
            host.ask("announce")
            report.check(case, collector.pull(address, 120)["answered"], "a program on it asks the node")
            time.sleep(REPLY_INTERVAL + 2)
            answer = collector.table(address, "direct", 60)
            entries = {entry["node"]: entry for entry in (answer["table"] or {"entries": []})["entries"]}
            program, own = entries.get(answer["identity_of_collector"]), entries.get(host_ready["identity"])
            report.check("program-is-direct", program is not None and program["device"] == host_ready["transport"]
                         and set(program["rssi_dbm"].values()) == {-97} and set(program["snr_db"].values()) == {5.25},
                         "on %s, really %s" % (program and str(program["device"])[:8], host_ready["transport"][:8]))
            report.check("device-is-direct", own is not None and own["device"] is None, "%r" % (own and (own["node"][:8], own["device"]),))
            time.sleep(REPLY_INTERVAL + 2)
            answer = collector.table(address, "relayed", 60)
            report.check("nobody-relayed", answer["answered"] and answer["table"]["entries"] == [], "")
        finally:
            if node:
                node.stop()
            for agent in reversed(agents):
                agent.stop()


def links(binary, python, work, port, report):
    """A node with a backbone, asked over a link (LXMF_LINKS.md)."""
    lan_port, wan_port, far_port = port, port + 1, port + 2
    agents = []
    node = None

    def said(pull):
        return pull.get("outcome", "")

    try:
        # The server does not go looking for a path it does not hold (its
        # listener is in Reticulum's default mode, not "gateway"): what the
        # node asks about somebody who never announced gets no answer, as
        # on a network where the requests reach a node and nothing of the
        # requester does.
        server = Agent(python, "server", config(True, tcp_server("backbone", wan_port) + tcp_server("far", far_port), True), work)
        agents.append(server)
        phone = Agent(python, "phone", config(False, tcp_server("lan", lan_port)), work)
        agents.append(phone)
        if not server.wait("ready", 30) or not phone.wait("ready", 30):
            raise RuntimeError("the server or the phone did not start")
        far = config(False, tcp_client("far", far_port))
        collector = Collector(python, "collector", far, work, os.path.join(work, "collector-storage"))
        # Listed on the node, and never announced: nobody holds its key or a route to it.
        quiet = Collector(python, "quiet", far, work, os.path.join(work, "quiet-storage"), quiet=True)
        stranger = Collector(python, "stranger", far, work, os.path.join(work, "stranger-storage"))
        agents += [collector, quiet, stranger]
        ready = [agent.wait("ready", 60) for agent in (collector, quiet, stranger)]
        if not all(ready):
            raise RuntimeError("a collector did not start")

        node = Node(binary, work, "node", lan_port, wan_port, [ready[0]["address"], ready[1]["address"]])
        address = node.telemetry_address()
        replies = 0   # what the node has sent so far, as it counts them

        first = collector.pull(address, 240)
        report.check("answered", first["answered"], "in a packet, %.1f s" % first["seconds"] if first["answered"] else "")
        if not first["answered"]:
            return
        replies += 1

        # The same over a link: set up, the collector shown, the request, the
        # reply on the link, the link closed.
        time.sleep(REPLY_INTERVAL + 2)
        linked = collector.pull(address, 30, over="link")
        report.check("over-a-link", linked["answered"] and linked["link_up"] and linked["confirmed"] == 1, said(linked))
        wrong = values_as_made_up(linked["metrics"], backbone=True) if linked["answered"] else ["no answer"]
        report.check("link-values", not wrong and linked["metrics"].get("rgnode_telemetry_replies_total") == replies,
                     "; ".join(wrong) or "replies before it %r" % linked["metrics"].get("rgnode_telemetry_replies_total"))
        if linked["answered"]:
            check_way_back(report, "way-back-on-a-link", linked["metrics"], None, WAN)
        replies += 1 if linked["answered"] else 0

        # A requester the node lists and has never heard announce: no key to
        # check a packet's signature with, no route for a reply. On a link it
        # shows its key itself, and the reply needs no route.
        unheard = quiet.pull(address, 25)
        report.check("unheard-in-a-packet", not unheard["answered"] and unheard["confirmed"] == 0, said(unheard))
        heard = quiet.pull(address, 30, over="link")
        report.check("unheard-over-a-link", heard["answered"] and heard["confirmed"] == 1, said(heard))
        replies += 1 if heard["answered"] else 0

        # Left to choose, the collector finds the way that works and stays on it.
        time.sleep(REPLY_INTERVAL + 2)
        one = quiet.pull(address, 25, over="auto", keep=True, way="packet")
        two = quiet.pull(address, 30, over="auto", keep=True)
        time.sleep(REPLY_INTERVAL + 2)
        three = quiet.pull(address, 30, over="auto", keep=True)
        report.check("finds-the-way", not one["answered"] and one["over"] == "packet" and two["answered"] and two["over"] == "link"
                     and three["answered"] and three["over"] == "link",
                     "; ".join("%s: %s" % (pull["over"], said(pull)) for pull in (one, two, three)))
        replies += sum(1 for pull in (two, three) if pull["answered"])

        # LXMF's own direct delivery, as Sideband sends by default: the link,
        # the request, and who the sender is only once the request was
        # acknowledged. The reply waits for that and comes on the link.
        time.sleep(REPLY_INTERVAL + 2)
        direct = collector.direct(address, 40)
        report.check("lxmf-direct", direct["delivered"] and direct["replied"],
                     "acknowledged %s, answered %s, %.1f s" % (direct["delivered"], direct["replied"], direct.get("seconds", 0)))
        replies += 1 if direct["replied"] else 0

        # Somebody the node does not list: its link comes up, is closed when
        # it shows who it is, and its request is not answered.
        unlisted = stranger.pull(address, 20, over="link")
        closed = any("nobody the node answers" in line for line in node.lines())
        report.check("stranger-link", not unlisted["answered"] and unlisted["link_up"] and unlisted["confirmed"] == 0 and closed,
                     "%s; the node closed the link: %s" % (said(unlisted), closed))

        # A listed requester's request, recorded and sent over somebody
        # else's link: nothing comes back on that link. The reply goes to
        # the requester, by its route.
        time.sleep(REPLY_INTERVAL + 2)
        recorded = collector.raw(address, "make", timeout=5)
        replayed = stranger.replay(address, recorded["content"], 28)
        report.check("replayed-on-a-link", replayed["up"] and replayed["on_link"] == 0,
                     "link up %s, acknowledged %s, packets back on the link %d" % (replayed["up"], replayed["proved"], replayed["on_link"]))
        replies += 1 if replayed["proved"] else 0

        # More link requests at once than the node answers, with nothing
        # said on the links: three links at most are kept.
        flood = stranger.links(address, 12, 15)
        refused = any("A link request not answered" in line for line in node.lines())
        report.check("link-flood", 1 <= flood["up"] <= 3 and refused,
                     "of 12 links %d up; the node left requests unanswered: %s" % (flood["up"], refused))
        time.sleep(REPLY_INTERVAL + 2)
        after = collector.pull(address, 30, over="link")
        report.check("after-the-flood", after["answered"] and after["metrics"].get("rgnode_telemetry_replies_total") == replies,
                     "%s; replies before it %r (expected %d)" % (said(after), after.get("metrics", {}).get("rgnode_telemetry_replies_total"), replies))
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


def links_off(binary, python, work, port, report):
    """A node that takes no links, as firmware up to 2.0.5."""
    lan_port, wan_port, far_port = port, port + 1, port + 2
    agents = []
    node = None
    try:
        server = Agent(python, "server", config(True, tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port), True), work)
        agents.append(server)
        phone = Agent(python, "phone", config(False, tcp_server("lan", lan_port)), work)
        agents.append(phone)
        if not server.wait("ready", 30) or not phone.wait("ready", 30):
            raise RuntimeError("the server or the phone did not start")
        collector = Collector(python, "collector", config(False, tcp_client("far", far_port)), work, os.path.join(work, "collector-storage"))
        agents.append(collector)
        ready = collector.wait("ready", 60)
        if not ready:
            raise RuntimeError("the collector did not start")
        node = Node(binary, work, "node", lan_port, wan_port, [ready["address"]])
        address = node.telemetry_address()

        first = collector.pull(address, 240)
        report.check("answered", first["answered"], "in a packet, %.1f s" % first["seconds"] if first["answered"] else "")
        if not first["answered"]:
            return
        time.sleep(REPLY_INTERVAL + 2)
        linked = collector.pull(address, 30, over="link")
        report.check("no-link", not linked["answered"] and linked["link_up"] is False, linked.get("outcome", ""))
        # Left to choose, and started on a link: when none comes up the same
        # request goes in a packet, and the collector stays with packets.
        one = collector.pull(address, 60, over="auto", keep=True, way="link")
        time.sleep(REPLY_INTERVAL + 2)
        two = collector.pull(address, 30, over="auto", keep=True)
        report.check("falls-back", one["answered"] and one["over"] == "packet" and one["link_up"] is False
                     and two["answered"] and two["over"] == "packet" and two["link_up"] is None,
                     "; ".join("%s: %s" % (pull["over"], pull.get("outcome", "")) for pull in (one, two)))
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


def moved(binary, python, work, port, report):
    """A node with LoRa only whose way back to the collector stops working."""
    node_air, near_air, far_air, new_air = port, port + 1, port + 2, port + 3
    core_port, collector_port, far_up_port, new_up_port = port + 4, port + 5, port + 6, port + 7
    announce_interval = 30   # the node's, where a board has two hours
    agents = []
    node = None
    try:
        # A transport node passes on one announce an hour per destination
        # unless told otherwise, and the node here announces every half
        # minute.
        def often(interface):
            return interface + "    announce_rate_target = 1\n"

        air = Air(python, "air", work, [node_air, near_air, far_air, new_air], [node_air, near_air])
        agents.append(air)
        core = Agent(python, "core", config(True, often(tcp_server("core", core_port)) + often(tcp_server("collector", collector_port))), work)
        agents.append(core)
        far_uplink = Agent(python, "far-uplink", config(True, often(tcp_client("core", core_port)) + often(tcp_server("down", far_up_port))), work)
        agents.append(far_uplink)
        new_uplink = Agent(python, "new-uplink", config(True, often(tcp_client("core", core_port)) + often(tcp_server("down", new_up_port))), work)
        agents.append(new_uplink)
        if not all(agent.wait("ready", 30) for agent in (air, core, far_uplink, new_uplink)):
            raise RuntimeError("the air, the core or an uplink did not start")
        near = Agent(python, "near", config(True, often(tcp_client("air", near_air)) + often(tcp_client("core", core_port))), work)
        agents.append(near)
        far = Agent(python, "far", config(True, often(tcp_client("air", far_air)) + often(tcp_client("up", far_up_port))), work)
        agents.append(far)
        new = Agent(python, "new", config(True, often(tcp_client("air", new_air)) + often(tcp_client("up", new_up_port))), work)
        agents.append(new)
        if not all(agent.wait("ready", 30) for agent in (near, far, new)):
            raise RuntimeError("a neighbour did not start")
        collector = Collector(python, "collector", config(False, tcp_client("core", collector_port)), work, os.path.join(work, "collector-storage"))
        agents.append(collector)
        collector_ready = collector.wait("ready", 60)
        if not collector_ready:
            raise RuntimeError("the collector did not start")
        peer = collector_ready["address"][:8]

        node = Node(binary, work, "node", node_air, None, [collector_ready["address"]], announce_interval)
        address = node.telemetry_address()

        def said(text, since=0):
            return sum(1 for line in node.lines()[since:] if text in line and peer in line)

        def asked(name, expect_answer, wait, detail):
            answer = collector.raw(address, "new", timeout=wait)
            ok = answer["proved"] and answer["replied"] == expect_answer
            report.check(name, ok, "%s: acknowledged %s, answered %s" % (detail, answer["proved"], answer["replied"]))
            return ok

        # In reach of the near neighbour only: asked and answered through it.
        first = collector.pull(address, 240)
        report.check("answered", first["answered"], "%.1f s" % first["seconds"] if first["answered"] else "")
        if not first["answered"]:
            return
        near_hop = check_way_back(report, "way-back", first["metrics"], 3, LORA)
        time.sleep(REPLY_INTERVAL + 2)
        asked("answered-again", True, 12, "through the near neighbour")
        time.sleep(1)
        asked("answer-acknowledged", True, 12, "and once more")
        report.check("sees-acknowledgement", said("was acknowledged") >= 1 and said("was not acknowledged") == 0,
                     "the node counts %d answers acknowledged by Python LXMF, %d not" % (said("was acknowledged"), said("was not acknowledged")))

        # The node is moved: out of reach of the near neighbour, in reach of
        # a far one. The collector's next announce comes by the far one,
        # over more hops; the route through the near one is still there.
        air.reach(near_air, False)
        air.reach(far_air, True)
        collector.call("announce", 20)
        time.sleep(announce_interval + 12)      # the node's next announce, which brings requests the new way
        mark = len(node.lines())
        asked("moved-first-answer", True, 20, "by the route of the newest announce, though the old one has fewer hops")
        asked("moved-next-answer", True, 20, "the next answer")
        report.check("moved-without-asking", said("was not acknowledged", mark) == 0
                     and said("asking the neighbours", mark) == 0, "the node used the newer announce's route at once and asked nobody")

        # The far neighbour loses its uplink and does not know. Another
        # neighbour comes in reach; it holds the collector's announce, the
        # same one, and the collector announces nothing.
        time.sleep(REPLY_INTERVAL + 2)
        asked("far-answer-acknowledged", True, 12, "through the far neighbour")
        far_uplink.stop()
        agents.remove(far_uplink)
        air.reach(new_air, True)
        time.sleep(announce_interval + 12)
        mark = len(node.lines())
        asked("uplink-gone-first-answer-lost", False, 38, "the one route goes through a neighbour with nothing behind it")
        asked("uplink-gone-next-answer", True, 30, "the next answer")
        report.check("uplink-gone-asked", said("asking the neighbours", mark) == 1,
                     "the node asked its neighbours %d time(s) and took the answer of the one that is not the failed route's" % said("asking the neighbours", mark))
        time.sleep(REPLY_INTERVAL + 2)
        asked("new-answer-acknowledged", True, 12, "through the new neighbour")

        # What the replies tell of it: the answer lost, and the route that
        # was doubted for it and then dropped. The way back is now the new
        # neighbour: collector, core, new uplink, new neighbour, node.
        time.sleep(REPLY_INTERVAL + 2)
        last = collector.pull(address, 30)
        report.check("last-answered", last["answered"], "%.1f s" % last["seconds"] if last["answered"] else "no answer")
        if last["answered"]:
            new_hop = check_way_back(report, "way-back-after-doubt", last["metrics"], 4, LORA, unacknowledged=None, doubts=None)
            unacknowledged, doubts = way_back(last["metrics"])[4:]
            report.check("doubts-counted", unacknowledged is not None and unacknowledged >= 1 and doubts is not None and doubts >= 1
                         and new_hop != near_hop,
                         "%r answer(s) unacknowledged, %r route(s) doubted or dropped; next hop %r, at first %r"
                         % (unacknowledged, doubts, new_hop, near_hop))
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


RUNS = [
    ("gateway", "a node with a backbone, asked from the backbone", gateway),
    ("lora-only", "a node with LoRa only, asked through a node with a backbone", lora_only),
    ("device", "a node that hears a program on a device with a shared instance", device),
    ("moved", "a node with LoRa only, moved, and then a neighbour that loses its uplink", moved),
    ("links", "a node with a backbone, asked over a link", links),
    ("links-off", "a node that takes no links, as firmware up to 2.0.5", links_off),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--node", required=True, help="host_node, built with -DTELEMETRY_REPLY_INTERVAL_S=%d" % REPLY_INTERVAL)
    parser.add_argument("--python", default=sys.executable, help="a Python with rns 1.6.1 and lxmf 1.3.1, or later")
    parser.add_argument("--node-no-links", help="host_node built with -DLXMF_LINKS=0 as well, for the run links-off (without it: not run)")
    parser.add_argument("--only", help="runs to do, comma-separated: gateway, lora-only, device, moved, links, links-off (default: all)")
    parser.add_argument("--base-port", type=int, default=4510)
    args = parser.parse_args()

    only = [name.strip() for name in args.only.split(",")] if args.only else None
    work_root = tempfile.mkdtemp(prefix="rgnode-telemetry-")
    print("logs in %s" % work_root, flush=True)

    report = Report()
    port = args.base_port
    for key, title, run in RUNS:
        if only and key not in only:
            continue
        binary = args.node
        if key == "links-off":
            if not args.node_no_links:
                print("\n%s: not run (no --node-no-links)" % title, flush=True)
                continue
            binary = args.node_no_links
        work = os.path.join(work_root, key)
        os.makedirs(work)
        port += 10
        print("\n%s" % title, flush=True)
        try:
            run(binary, args.python, work, port, report)
        except RuntimeError as error:
            report.check("could-run", False, str(error))

    print("\n%d checks, %d not as they should be" % (report.checks, report.wrong))
    sys.exit(1 if report.wrong or not report.checks else 0)


if __name__ == "__main__":
    main()
