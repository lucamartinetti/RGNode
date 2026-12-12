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

    telemetry_interop.py --node HOST_NODE [--python PY] [--only gateway,lora-only,moved]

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
}


class Collector(Agent):
    """A telemetry_agent.py process."""

    ids = itertools.count(1)

    def __init__(self, python, name, config_text, work, storage):
        super().__init__(python, name, config_text, work, ("--storage", storage), script="telemetry_agent.py")

    def call(self, cmd, seconds, **params):
        call_id = next(Collector.ids)
        self.process.stdin.write(json.dumps(dict(params, cmd=cmd, id=call_id)) + "\n")
        self.process.stdin.flush()
        answer = self.wait(cmd, seconds, id=call_id)
        if answer is None:
            raise RuntimeError("%s did not answer %s" % (self.name, cmd))
        return answer

    def pull(self, address, timeout):
        return self.call("pull", timeout + 30, address=address, timeout=timeout)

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

    def __init__(self, binary, work, name, lan_port, wan_port=None, requesters=None, announce_interval=None):
        self.binary = binary
        self.arguments = ["--lan", "127.0.0.1:%d" % lan_port, "--keep", os.path.join(work, name + "-kept")]
        if wan_port:
            self.arguments += ["--wan", "127.0.0.1:%d" % wan_port]
        if requesters:
            self.arguments += ["--telemetry", ",".join(requesters)]
        if announce_interval:
            self.arguments += ["--announce-interval", str(announce_interval)]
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
        far_node = Node(binary, work, "node", air_port, None, [collector_ready["address"]])
        nodes.append(far_node)
        address = far_node.telemetry_address()

        first = collector.pull(address, 300)
        report.check("answered", first["answered"], "%.1f s" % first["seconds"] if first["answered"] else "")
        if not first["answered"]:
            return
        wrong = values_as_made_up(first["metrics"], backbone=False)
        report.check("values", not wrong, "; ".join(wrong))

        time.sleep(STALE_AFTER + 8)
        stale = collector.pull(address, 40)
        report.check("path-gone-stale", stale["answered"], "%.1f s" % stale["seconds"] if stale["answered"] else "no answer")
    finally:
        for node in nodes:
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
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


RUNS = [
    ("gateway", "a node with a backbone, asked from the backbone", gateway),
    ("lora-only", "a node with LoRa only, asked through a node with a backbone", lora_only),
    ("moved", "a node with LoRa only, moved, and then a neighbour that loses its uplink", moved),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--node", required=True, help="host_node, built with -DTELEMETRY_REPLY_INTERVAL_S=%d" % REPLY_INTERVAL)
    parser.add_argument("--python", default=sys.executable, help="a Python with rns 1.6.1 and lxmf 1.3.1, or later")
    parser.add_argument("--only", help="runs to do, comma-separated: gateway, lora-only, moved (default: all)")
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
        work = os.path.join(work_root, key)
        os.makedirs(work)
        port += 10
        print("\n%s" % title, flush=True)
        try:
            run(args.node, args.python, work, port, report)
        except RuntimeError as error:
            report.check("could-run", False, str(error))

    print("\n%d checks, %d not as they should be" % (report.checks, report.wrong))
    sys.exit(1 if report.wrong or not report.checks else 0)


if __name__ == "__main__":
    main()
