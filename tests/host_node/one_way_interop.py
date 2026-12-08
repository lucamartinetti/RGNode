#!/usr/bin/env python3
"""A node that hears a neighbour which does not hear it.

A node with LoRa only has two gateways in reach, both on the wider network
where the collector is:

    collector - core - - - - - - - - - - loud  ))) node     heard by the node; hears nobody
                    \\- uplink - good  <-> node              hears the node and is heard by it

The loud gateway is one hop nearer to the collector. It has a strong
transmitter, or sits in a noisy place: the node hears it, it does not hear
the node. Requests come to the node through the good gateway, the only way
the node's announces get out. Where the node's answers go is the node's
choice.

Runs, each on a radio channel with one-way links and a second of airtime
(air.py) and with a clock that can be moved for the node (clock_shift.c).
The airtime matters: the node, a transport node, passes on the announce it
heard from the loud gateway, and the good gateway hears that. With an air
as fast as the backbone that copy at times came to the good gateway before
the one from its uplink; Reticulum takes the first, the good gateway's
route to the collector then led through the node, and it left the node's
question unanswered ("next hop is the requestor").

    announces   Up to 2.0.3 the node answers along the shortest route its
                requester's announces gave it. It acknowledges and its
                answers are lost for as long as the requester goes on
                announcing. With the requester quiet for a day the route
                runs out, the node asks, and the good gateway answers.
    forgotten   The same, with a good gateway that has never heard the
                requester: nobody can answer the node's question. One
                announce and a quiet day put that right, in that order.
    heals       From 2.0.4 the node notices the unacknowledged answer and
                asks by itself.
    update      A 2.0.2 node that does not answer its updater is updated
                after a quiet day, by one run of an updater that does not
                announce.

    one_way_interop.py --old-node HOST_NODE_2_0_2 --node HOST_NODE [--python PY] [--only announces,forgotten,heals]

Both nodes built with -DTELEMETRY_REPLY_INTERVAL_S=8 -DFWUPDATE_TRIAL_MINUTES_MIN=1. --python needs rns
1.6.1 and lxmf 1.3.1, or later.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import time

from stamp_interop import Agent, config, tcp_client, tcp_server
import telemetry_interop
import update_interop
from telemetry_interop import Collector, Node, Report, REPLY_INTERVAL

HERE = os.path.dirname(os.path.abspath(__file__))
A_DAY_AND_AN_HOUR = 25 * 3600


AIRTIME = 1     # seconds a frame takes over the air: a radio is slower than the gateways' backbone


class Air(telemetry_interop.Air):
    def __init__(self, python, name, work, ports, reach):
        Agent.__init__(self, python, name, "", work, ("--ports", ",".join(map(str, ports)), "--reach", ",".join(map(str, reach)),
                                                     "--airtime", str(AIRTIME)), script="air.py")

    def deaf(self, port, to, on=True):
        """The station at `port` does not hear the one at `to`."""
        self.process.stdin.write(json.dumps(dict(cmd="deaf", port=port, to=to, on=on)) + "\n")
        self.process.stdin.flush()
        if self.wait("deaf", 10, port=port, to=to, on=on) is None:
            raise RuntimeError("the air did not answer")


class ClockNode(Node):
    """A host_node whose time of day can be moved on."""

    def __init__(self, binary, work, name, lan_port, requesters, clock):
        self.shift_path = os.path.join(work, name + "-clock")
        self.shift = 0
        with open(self.shift_path, "w") as f:
            f.write("0\n")
        self.environment = dict(os.environ, LD_PRELOAD=clock, CLOCK_SHIFT_FILE=self.shift_path)
        super().__init__(binary, work, name, lan_port, None, requesters)

    def start(self):
        self.log = open(self.log_path, "a")
        self.process = subprocess.Popen([self.binary] + self.arguments, stdout=self.log, stderr=subprocess.STDOUT, env=self.environment)

    def time_passes(self, seconds):
        self.shift += seconds
        with open(self.shift_path + ".new", "w") as f:
            f.write("%d\n" % self.shift)
        os.replace(self.shift_path + ".new", self.shift_path)
        time.sleep(3)      # the node reads the file, and its jobs see the new time


class ClockUpdateNode(update_interop.Node):
    """A host_node that takes updates, whose time of day can be moved on."""

    def __init__(self, binary, work, name, lan_port, updaters, public_key, image, clock):
        self.shift_path = os.path.join(work, name + "-clock")
        self.shift = 0
        with open(self.shift_path, "w") as f:
            f.write("0\n")
        self.environment = dict(os.environ, LD_PRELOAD=clock, CLOCK_SHIFT_FILE=self.shift_path)
        super().__init__(binary, work, name, lan_port, None, updaters, public_key, image)

    def start(self):
        self.log = open(self.log_path, "a")
        self.starts += 1
        self.log.write("--- start %d ---\n" % self.starts)
        self.log.flush()
        self.process = subprocess.Popen(self.arguments, stdout=self.log, stderr=subprocess.STDOUT, env=self.environment)

    time_passes = ClockNode.time_passes


def often(interface):
    # A transport node passes on one announce an hour per destination unless
    # told otherwise.
    return interface + "    announce_rate_target = 1\n"


class Site:
    """The channel and the gateways; then a collector and its node (with a binary), or
    whatever a run puts there."""

    def __init__(self, binary, python, work, port, clock):
        self.python, self.work = python, work
        self.node_air, self.good_air, self.loud_air = port, port + 1, port + 2
        self.core_port, self.collector_port, self.up_port, self.others_air = port + 3, port + 4, port + 5, port + 6
        self.agents = []
        self.node = None
        stations = [self.node_air, self.good_air, self.loud_air, self.others_air]
        self.air = self.add(Air(python, "air", work, stations, stations))
        if not self.air.wait("ready", 30):
            raise RuntimeError("the air did not start")
        # The loud gateway hears nobody, and the two gateways are out of each
        # other's reach. The other stations on the channel are in the node's
        # reach only.
        self.air.deaf(self.loud_air, self.node_air)
        self.air.deaf(self.loud_air, self.good_air)
        self.air.deaf(self.good_air, self.loud_air)
        for gateway_air in (self.good_air, self.loud_air):
            self.air.deaf(gateway_air, self.others_air)
            self.air.deaf(self.others_air, gateway_air)
        self.others = self.add(Agent(python, "others", config(False, tcp_client("air", self.others_air)), work, script="chatter_agent.py"))
        if not self.others.wait("ready", 30):
            raise RuntimeError("the other stations did not start")
        core = self.add(Agent(python, "core", config(True, often(tcp_server("core", self.core_port))
                                                     + often(tcp_server("collector", self.collector_port))), work))
        uplink = self.add(Agent(python, "uplink", config(True, often(tcp_client("core", self.core_port))
                                                         + often(tcp_server("down", self.up_port))), work))
        if not core.wait("ready", 30) or not uplink.wait("ready", 30):
            raise RuntimeError("the core or the uplink did not start")
        self.good = self.gateway("good", self.good_air, self.up_port)
        self.loud = self.gateway("loud", self.loud_air, self.core_port)
        if binary is None:
            return
        # The collector announces as it starts: the gateways know it, and the
        # node is not there yet.
        self.collector = self.add(Collector(python, "collector", config(False, tcp_client("core", self.collector_port)), work,
                                            os.path.join(work, "collector-storage")))
        ready = self.collector.wait("ready", 60)
        if not ready:
            raise RuntimeError("the collector did not start")
        self.peer = ready["address"][:8]
        # The loud gateway hears nobody pass the announce on, and so sends it
        # a second time some seconds later. The node starts after that.
        time.sleep(20)
        self.node = ClockNode(binary, work, "node", self.node_air, [ready["address"]], clock)
        self.address = self.node.telemetry_address()

    def add(self, agent):
        self.agents.append(agent)
        return agent

    def gateway(self, name, air_port, up_port):
        gateway = self.add(Agent(self.python, name, config(True, often(tcp_client("air", air_port)) + often(tcp_client("up", up_port))),
                                 self.work))
        if not gateway.wait("ready", 30):
            raise RuntimeError("the gateway %s did not start" % name)
        return gateway

    def replace_good(self):
        """The good gateway is gone and another stands in its place, which has heard nothing yet."""
        self.good.stop()
        self.agents.remove(self.good)
        self.good = self.gateway("good-new", self.good_air, self.up_port)

    def ask(self, wait=24):
        """One request. (acknowledged, answered)"""
        answer = self.collector.raw(self.address, "new", timeout=wait)
        return bool(answer["proved"]), bool(answer["replied"])

    def asks(self, count, wait=24):
        """`count` requests, a reply's interval apart. (how many acknowledged, how many answered)"""
        acknowledged = answered = 0
        for _ in range(count):
            sent = time.time()
            proved, replied = self.ask(wait)
            acknowledged += proved
            answered += replied
            # The node answers a requester once in REPLY_INTERVAL, and says
            # nothing to a request that comes sooner.
            time.sleep(max(0, REPLY_INTERVAL + 2 - (time.time() - sent)))
        return acknowledged, answered

    def routes(self):
        """The hops of the routes to the collector that the node has logged taking, in order."""
        found = []
        for line in self.node.lines():
            if "[PATH+] " + self.peer in line and "hops=" in line:
                found.append(line.split("hops=")[1].split()[0])
        return found

    def announce(self):
        self.collector.call("announce", 20)
        time.sleep(8)

    def others_taken(self):
        """How many routes to stations other than its requester the node has logged taking."""
        return sum(1 for line in self.node.lines() if "[PATH+] " in line and " new " in line and self.peer not in line)

    def traffic(self, count=20):
        """Other stations announce on the channel, `count` of them, and the node takes their
        announces: more of them than the 16 it remembers."""
        before = self.others_taken()
        self.others.process.stdin.write(json.dumps(dict(cmd="chatter", count=count)) + "\n")
        self.others.process.stdin.flush()
        if self.others.wait("chatter", 30 + count, count=count) is None:
            raise RuntimeError("the other stations did not announce")
        deadline = time.time() + 120
        while self.others_taken() - before < 17:
            if time.time() > deadline:
                raise RuntimeError("the node took %d of the other stations' announces" % (self.others_taken() - before))
            time.sleep(1)
        time.sleep(15)     # the node passes them on, and the channel is taken meanwhile

    def node_asked(self, since):
        """How often the node asked for the collector's route, and how often it was sent an
        answer it did not take, in its log from line `since` on."""
        lines = self.node.lines()[since:]
        asked = sum(1 for line in lines if "PATH-REQ-STAMP" in line and self.peer in line)
        came = sum(1 for line in lines if "ANNOUNCE-IN dest=" + self.peer in line)
        taken = sum(1 for line in lines if "[PATH+] " + self.peer in line)
        return asked, came, taken

    def stop(self):
        if self.node:
            self.node.stop()
        for agent in self.agents:
            agent.stop()


def first_answer(site, report):
    """The node's own announce gets out half a minute after it starts; then the first request.
    The node has heard no announce of the collector's: it asks, and the good gateway answers."""
    acknowledged = answered = False
    deadline = time.time() + 120
    while time.time() < deadline and not answered:
        acknowledged, answered = site.ask(20)
    report.check("answers-at-first", acknowledged and answered,
                 "no announce heard yet: the node asked for the way back; routes taken, by hops: %s" % (site.routes() or "none"))
    time.sleep(REPLY_INTERVAL + 2)
    return answered


def announces(binary, python, work, port, report, clock):
    """Up to 2.0.3: answers lost for as long as the requester announces; a quiet day puts it right."""
    site = Site(binary, python, work, port, clock)
    try:
        if not first_answer(site, report):
            return
        # The collector announces. The node hears it from the loud gateway,
        # one hop nearer, and from the good one.
        site.announce()
        acknowledged, answered = site.asks(3)
        report.check("acknowledged-not-answered", acknowledged == 3 and answered == 0,
                     "after an announce: %d of 3 acknowledged, %d answered; routes taken, by hops: %s" % (acknowledged, answered, site.routes()))
        # Asking more often changes nothing, and neither does half a day.
        site.node.time_passes(12 * 3600)
        acknowledged, answered = site.asks(2)
        report.check("half-a-day-later", acknowledged == 2 and answered == 0, "%d of 2 acknowledged, %d answered" % (acknowledged, answered))
        # Each announce starts the day again.
        site.announce()
        site.node.time_passes(13 * 3600)
        acknowledged, answered = site.asks(2)
        report.check("announce-starts-the-day-again", acknowledged == 2 and answered == 0,
                     "25 h after the first announce, 13 h after the second: %d of 2 acknowledged, %d answered" % (acknowledged, answered))
        # The collector says nothing for a day and an hour, and neither does
        # anybody else on the channel. The route runs out, the node asks,
        # the good gateway answers with the announce it holds, and the node
        # does not take it: it is one of the last 16 announces it took, and
        # up to 2.0.3 a node takes none of those again.
        site.node.time_passes(A_DAY_AND_AN_HOUR)
        mark = len(site.node.lines())
        acknowledged, answered = site.asks(2)
        asked, came, taken = site.node_asked(mark)
        report.check("quiet-day-empty-channel", acknowledged == 2 and answered == 0 and asked >= 1 and came >= 1 and taken == 0,
                     "%d of 2 acknowledged, %d answered; the node asked %d time(s), was sent the collector's announce %d time(s), took %d"
                     % (acknowledged, answered, asked, came, taken))
        # On a channel others use, 16 newer announces have long come by.
        site.traffic(20)
        before = len(site.routes())
        mark = len(site.node.lines())
        acknowledged, answered = site.asks(3)
        asked, came, taken = site.node_asked(mark)
        report.check("quiet-day-answers", acknowledged == 3 and answered >= 2,
                     "after 20 announces of others: %d of 3 acknowledged, %d answered; the node asked %d time(s); routes taken since, by hops: %s"
                     % (acknowledged, answered, asked, site.routes()[before:]))
        # And one announce undoes it.
        site.announce()
        acknowledged, answered = site.asks(2)
        report.check("announce-undoes-it", acknowledged == 2 and answered == 0, "%d of 2 acknowledged, %d answered" % (acknowledged, answered))
    finally:
        site.stop()


def forgotten(binary, python, work, port, report, clock):
    """A good gateway that has never heard the collector cannot answer the node's question."""
    site = Site(binary, python, work, port, clock)
    try:
        if not first_answer(site, report):
            return
        site.replace_good()
        # A day on, the node holds no route, and its own announce (every two
        # hours) has brought the requests' way to it through the new gateway.
        site.node.time_passes(A_DAY_AND_AN_HOUR)
        site.traffic(20)
        time.sleep(8)
        acknowledged, answered = site.asks(3)
        report.check("nobody-to-ask", acknowledged >= 2 and answered == 0,
                     "the new gateway never heard the collector: %d of 3 acknowledged, %d answered" % (acknowledged, answered))
        site.node.time_passes(A_DAY_AND_AN_HOUR)
        site.traffic(20)
        time.sleep(8)
        acknowledged, answered = site.asks(2)
        report.check("quiet-alone-no-use", acknowledged >= 1 and answered == 0,
                     "another quiet day: %d of 2 acknowledged, %d answered" % (acknowledged, answered))
        # One announce: the new gateway knows the collector now, and the node
        # has the loud gateway's route again.
        site.announce()
        acknowledged, answered = site.asks(2)
        report.check("one-announce-not-yet", acknowledged == 2 and answered == 0, "%d of 2 acknowledged, %d answered" % (acknowledged, answered))
        site.node.time_passes(A_DAY_AND_AN_HOUR)
        site.traffic(20)
        time.sleep(8)
        acknowledged, answered = site.asks(3)
        report.check("then-a-quiet-day", acknowledged >= 2 and answered >= 2,
                     "one announce, then a quiet day: %d of 3 acknowledged, %d answered" % (acknowledged, answered))
    finally:
        site.stop()


def heals(binary, python, work, port, report, clock):
    """From 2.0.4: the node notices the unacknowledged answer and asks by itself."""
    site = Site(binary, python, work, port, clock)
    try:
        if not first_answer(site, report):
            return
        site.announce()
        first = site.asks(1, wait=38)
        acknowledged, answered = site.asks(4, wait=30)
        report.check("heals-by-itself", acknowledged == 4 and answered >= 3,
                     "after an announce: the first request acknowledged %d, answered %d; the next four: %d acknowledged, %d answered"
                     % (first[0], first[1], acknowledged, answered))
        asked = sum(1 for line in site.node.lines() if "asking the neighbours" in line and site.peer in line)
        report.check("asked-its-neighbours", asked >= 1, "the node asked its neighbours %d time(s)" % asked)
        # The collector's next announce brings the loud gateway's route back,
        # and the node, which asks its neighbours no more than once in ten
        # minutes, finds the way again.
        site.node.time_passes(15 * 60)
        site.announce()
        first = site.asks(1, wait=38)
        acknowledged, answered = site.asks(4, wait=30)
        asked_again = sum(1 for line in site.node.lines() if "asking the neighbours" in line and site.peer in line)
        report.check("heals-again", acknowledged == 4 and answered >= 3 and asked_again == asked + 1,
                     "a quarter of an hour on, after another announce: the first request acknowledged %d, answered %d; the next four: "
                     "%d acknowledged, %d answered; asked its neighbours %d time(s) in all"
                     % (first[0], first[1], acknowledged, answered, asked_again))
        # Within those ten minutes it does not ask, and its answers are lost.
        site.announce()
        acknowledged, answered = site.asks(3, wait=30)
        report.check("not-within-ten-minutes", acknowledged == 3 and answered == 0,
                     "after an announce a minute or two later: %d of 3 acknowledged, %d answered" % (acknowledged, answered))
    finally:
        site.stop()


def update(binary, python, work, port, report, clock):
    """A 2.0.2 node that does not answer its updater, updated after a quiet day."""
    site = Site(None, python, work, port, clock)
    try:
        images = [update_interop.generate(5, 40000)]
        images.append(update_interop.changed(images[0], 50))
        public_key, bundles, _ = update_interop.make_bundles(work, images)
        # The updater announces as it starts, and at no time by itself after.
        updater = site.add(update_interop.Updater(python, "updater", config(False, tcp_client("core", site.collector_port)), work,
                                                  os.path.join(work, "updater-storage"), announce="once"))
        ready = updater.wait("ready", 60)
        if not ready:
            raise RuntimeError("the updater did not start")
        site.peer = ready["address"][:8]
        time.sleep(20)
        node = site.node = ClockUpdateNode(binary, work, "node", site.node_air, [ready["address"]], public_key, images[0], clock)
        address = node.address()

        status = updater.call("status", 150, address=address)
        report.check("answers-at-first", status["ok"], status.get("text", status.get("error")))
        if not status["ok"]:
            return
        # One announce, heard from the loud gateway: no status comes back.
        updater.call("announce", 20)
        time.sleep(8)
        status = updater.call("status", 45, address=address)
        report.check("no-answer-after-announce", not status["ok"], status.get("text", status.get("error")))
        # A quiet day on a channel others use; then the whole update in one
        # run, which announces nothing.
        node.time_passes(A_DAY_AND_AN_HOUR)
        site.traffic(20)
        node.image_size(1, len(images[1]))
        begun = updater.begin("update", 600, address=address, bundle=bundles[0], trial=3)
        update_interop.restarted(node, report, "restarts", seconds=420)
        status = updater.result(begun, 720)
        report.check("updated", status["ok"] and status["state"] == update_interop.IDLE and status["sequence"] == 5,
                     status.get("text", status.get("error")))
        report.check("image-built", node.slot(1)[:len(images[1])] == images[1])
        announces = updater.call("announces", 10)
        report.check("announced-twice-in-all", announces.get("count") == 2,
                     "the updater announced %s time(s): as it started, and the once that broke the way back" % announces.get("count"))
    finally:
        site.stop()


RUNS = [
    ("announces", "2.0.2: a requester that announces, then a quiet day", announces, True),
    ("forgotten", "2.0.2: a good gateway that never heard the requester", forgotten, True),
    ("heals", "the node as it is now: it finds the way back by itself", heals, False),
    ("update", "2.0.2: updated after a quiet day by an updater that does not announce", update, True),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--old-node", help="host_node built from v2.0.2, with -DTELEMETRY_REPLY_INTERVAL_S=8")
    parser.add_argument("--node", help="host_node as it is now, built the same way")
    parser.add_argument("--python", default=sys.executable, help="a Python with rns 1.6.1 and lxmf 1.3.1")
    parser.add_argument("--only", help="runs to do, comma-separated: announces, forgotten, heals, update (default: all there is a node for)")
    parser.add_argument("--base-port", type=int, default=4810)
    args = parser.parse_args()

    only = [name.strip() for name in args.only.split(",")] if args.only else None
    work_root = tempfile.mkdtemp(prefix="rgnode-one-way-")
    print("logs in %s" % work_root, flush=True)
    clock = os.path.join(work_root, "clock_shift.so")
    subprocess.run(["cc", "-shared", "-fPIC", "-o", clock, os.path.join(HERE, "clock_shift.c")], check=True)

    report = Report()
    port = args.base_port
    for key, title, run, old in RUNS:
        binary = args.old_node if old else args.node
        if (only and key not in only) or not binary:
            continue
        work = os.path.join(work_root, key)
        os.makedirs(work)
        port += 10
        print("\n%s" % title, flush=True)
        try:
            run(binary, args.python, work, port, report, clock)
        except RuntimeError as error:
            report.check("could-run", False, str(error))

    print("\n%d checks, %d not as they should be" % (report.checks, report.wrong))
    sys.exit(1 if report.wrong or not report.checks else 0)


if __name__ == "__main__":
    main()
