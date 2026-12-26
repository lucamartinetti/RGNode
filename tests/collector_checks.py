#!/usr/bin/env python3
"""Checks of the telemetry collector that need no radio and no Reticulum.

    python3 tests/collector_checks.py

What tools/rgnode_telemetry.py gives Prometheus (a reading with the time of
its answer, nothing of a node that left a request unanswered), what it keeps
across a restart (when each node last answered), and when it asks again a
node that did not answer, and that a malformed reply is turned away
(those checks need RNS's msgpack and are skipped without it). The requests
themselves are tested against the node's code in
tests/host_node/run_telemetry.sh.
"""
import json
import os
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools"))
import rgnode_telemetry as collector  # noqa: E402
HERE = os.path.dirname(os.path.abspath(__file__))

A, B, C = bytes([1]) * 16, bytes([2]) * 16, bytes([3]) * 16
failed = []


def check(name, condition, detail=""):
    print("%s  %s%s" % ("ok  " if condition else "FAIL", name, "" if condition or not detail else ": %s" % (detail,)))
    if not condition:
        failed.append(name)


def answered_node(name, address, at):
    node = collector.Node(name, address)
    node.requests = node.answers = 1
    node.up = True
    node.last_reply = at
    node.duration = 0.5
    node.metrics = {("rgnode_battery_volts", ""): 3.6, ("rgnode_interface_rx_packets_total", 'side="lora"'): 7}
    return node


class Clock:
    def __init__(self):
        self.now = 1000.0
        self.slept = []

    def time(self):
        return self.now

    def sleep(self, seconds):
        self.slept.append(seconds)
        self.now += seconds


class FakeCollector:
    """Stands in for Collector: a node answers the requests of a round that `answers` lists for it.

    `answers` is one {node: requests answered} for every round, or a list of them, one a round
    (the last one for the rounds after it). `confirms` is {node: requests it confirmed receiving,
    3.5 s after each, and left unanswered}. Its announces are the real collector's rule, on the
    test's clock."""

    def __init__(self, clock, answers, interval=1800, confirms=None):
        self.clock = clock
        self.answers = answers
        self.confirms = confirms or {}
        self.interval = interval
        self.asked = []          # (seconds since the start, node)
        self.announced = []      # seconds since the start
        self.announced_at = float("-inf")
        self.in_round = {}
        self.lines = []

    def announce_if_due(self, sooner=False):
        if not collector.announce_due(self.clock.now, self.announced_at, sooner):
            return False
        self.announced_at = self.clock.now
        self.announced.append(round(self.clock.now - 1000))
        return True

    def log(self, text):
        self.lines.append(text)

    def pull(self, node, timeout):
        node.requests += 1
        this_round = int((self.clock.now - 1000) // self.interval)
        answers = self.answers[min(this_round, len(self.answers) - 1)] if isinstance(self.answers, list) else self.answers
        self.in_round[this_round, node.name] = request = self.in_round.get((this_round, node.name), 0) + 1
        self.asked.append((round(self.clock.now - 1000), node.name))
        node.confirmed_after = None
        if request in self.confirms.get(node.name, ()):
            node.confirmed += 1
            node.confirmed_after = 3.5
        if request in answers.get(node.name, ()):
            self.clock.now += 2
            node.up, node.duration, node.last_reply = True, 2.0, self.clock.now
            node.answers += 1
            return True
        self.clock.now += timeout
        node.up = False
        return False


def exposition_checks():
    node = answered_node("a", A, 1000.25)
    text = collector.exposition([node], 2700, 1001.0)
    check("a reading carries the time of its answer, in milliseconds",
          'rgnode_battery_volts{node="a"} 3.6 1000250\n' in text
          and 'rgnode_interface_rx_packets_total{node="a",side="lora"} 7 1000250\n' in text
          and 'rgnode_telemetry_reply_duration_seconds{node="a"} 0.5 1000250\n' in text, text)
    check("what the collector counts itself carries no time",
          'rgnode_up{node="a"} 1\n' in text and 'rgnode_telemetry_requests_total{node="a"} 1\n' in text
          and 'rgnode_telemetry_last_reply_timestamp_seconds{node="a"} 1000.25\n' in text, text)
    check("the way the last answer came is given out: in a packet of its own",
          'rgnode_telemetry_reply_over_link{node="a"} 0\n' in text, text)
    node.over_link = True
    check("or over a link", 'rgnode_telemetry_reply_over_link{node="a"} 1\n' in collector.exposition([node], 2700, 1001.0))
    node.confirmed = 3
    check("the requests a node confirmed receiving are counted beside those it answered",
          'rgnode_telemetry_confirmed_total{node="a"} 3\n' in collector.exposition([node], 2700, 1001.0)
          and "# TYPE rgnode_telemetry_confirmed_total counter\n" in collector.exposition([node], 2700, 1001.0))
    node.metrics[("rgnode_reply_route_next_hop", 'next_hop="0a1b2c3d"')] = 1
    node.metrics[("rgnode_chip_temperature_celsius", "")] = 31
    text = collector.exposition([node], 2700, 1001.0)
    check("the next hop is a label, and the chip's temperature a gauge, each with its help",
          'rgnode_reply_route_next_hop{node="a",next_hop="0a1b2c3d"} 1 1000250\n' in text
          and "# HELP rgnode_reply_route_next_hop " in text and "# TYPE rgnode_reply_route_next_hop gauge\n" in text
          and 'rgnode_chip_temperature_celsius{node="a"} 31 1000250\n' in text
          and "# TYPE rgnode_chip_temperature_celsius gauge\n" in text, text)

    node.up = False
    text = collector.exposition([node], 2700, 1100.0)
    check("a node that left a request unanswered has its reading left out at once",
          "rgnode_battery_volts" not in text and "reply_duration" not in text
          and 'rgnode_up{node="a"} 0\n' in text and 'last_reply_timestamp_seconds{node="a"} 1000.25\n' in text, text)

    node.up = True
    check("a reading is given out until it is stale_after old",
          "rgnode_battery_volts" in collector.exposition([node], 2700, 1000.25 + 2700)
          and "rgnode_battery_volts" not in collector.exposition([node], 2700, 1000.25 + 2701))

    new = collector.Node("n", B)
    text = collector.exposition([new], 2700, 1000.0)
    check("a node not asked yet has its three counters and nothing else",
          text.count('{node="n"}') == 3 and "rgnode_up" not in text, text)


def restart_checks(work):
    path = os.path.join(work, collector.STATE_FILE)
    log = []
    nodes = [collector.Node("a", A), collector.Node("b", B)]
    collector.load_last_answers(path, nodes, log.append, now=5000)
    check("no file: nothing known, nothing logged", nodes[0].last_reply is None and not log)

    nodes[0].last_reply = 4000.5
    collector.save_last_answers(path, nodes, log.append)
    after = [collector.Node("renamed", A), collector.Node("b", B), collector.Node("c", C)]
    collector.load_last_answers(path, after, log.append, now=5000)
    check("a restarted collector knows when a node last answered, by its address",
          after[0].last_reply == 4000.5 and after[1].last_reply is None and after[2].last_reply is None and not log, log)
    text = collector.exposition(after, 2700, 5000)
    check("after a restart: the time of the last answer, and no reading and no rgnode_up before a request is settled",
          'rgnode_telemetry_last_reply_timestamp_seconds{node="renamed"} 4000.5\n' in text
          and "rgnode_up" not in text and "reply_duration" not in text, text)

    ahead = [collector.Node("a", A)]
    collector.load_last_answers(path, ahead, log.append, now=3000)
    check("a time ahead of the clock is not taken", ahead[0].last_reply is None)

    with open(path, "w") as file:
        file.write("{ not json")
    broken = [collector.Node("a", A)]
    collector.load_last_answers(path, broken, log.append, now=5000)
    check("a file that cannot be read is said so and changes nothing", broken[0].last_reply is None and len(log) == 1, log)
    for content in ("[1, 2]", '{"%s": 7}' % A.hex(), '{"%s": {"last_reply": true}}' % A.hex(), '{"%s": {"last_reply": "x"}}' % A.hex()):
        with open(path, "w") as file:
            file.write(content)
        odd = [collector.Node("a", A)]
        collector.load_last_answers(path, odd, None, now=5000)
        check("odd content is not taken: %s" % content[:24], odd[0].last_reply is None)


def retry_checks(work):
    path = os.path.join(work, "rounds-" + collector.STATE_FILE)

    def run(answers, names=("a", "b"), retry_after=(120, 300, 600), count=1):
        clock = Clock()
        fake = FakeCollector(clock, answers)
        nodes = [collector.Node(name, address) for name, address in zip(names, (A, B, C))]
        collector.rounds(fake, nodes, 1800, 120, retry_after, path, clock.time, clock.sleep, count)
        return fake, nodes, clock

    fake, nodes, clock = run({"a": {1}, "b": {1}})
    check("every node answers: one request each, then the next round a whole interval after this one began",
          fake.asked == [(0, "a"), (2, "b")] and round(clock.now - 1000) == 1800, (fake.asked, clock.now))
    with open(path) as file:
        saved = json.load(file)
    check("the time of each answer is written down", saved[A.hex()]["last_reply"] == 1002 and saved[B.hex()]["last_reply"] == 1004, saved)

    fake, nodes, clock = run({"a": {1}, "b": {2}})
    check("a node that did not answer is asked again 2 minutes later, alone",
          fake.asked == [(0, "a"), (2, "b"), (242, "b")] and nodes[1].up is True and nodes[1].requests == 2
          and round(clock.now - 1000) == 1800, (fake.asked, clock.now))
    check("the log says which request of the round it was",
          fake.lines == ["a: answered in 2.0 s", "b: no answer, request not confirmed",
                         "b: answered in 2.0 s (request 2 of this round)"], fake.lines)

    fake, nodes, clock = run({"a": {1}})
    check("a silent node is asked 4 times in a round: at the start, then 2, 5 and 10 minutes after each failure",
          fake.asked == [(0, "a"), (2, "b"), (242, "b"), (662, "b"), (1382, "b")]
          and nodes[1].requests == 4 and round(clock.now - 1000) == 1800, (fake.asked, clock.now))

    fake, nodes, clock = run({})
    check("two silent nodes: the retry that would run into the next round is left out",
          fake.asked == [(0, "a"), (120, "b"), (360, "a"), (480, "b"), (900, "a"), (1020, "b")]
          and round(clock.now - 1000) == 1800, (fake.asked, clock.now))

    fake, nodes, clock = run({}, retry_after=())
    check("no waits given: no retries", fake.asked == [(0, "a"), (120, "b")] and round(clock.now - 1000) == 1800, fake.asked)

    # A request the node confirmed receiving and did not answer: it arrived,
    # and the answer did not come back.
    clock = Clock()
    fake = FakeCollector(clock, {"a": {1}}, confirms={"b": {1, 3}})
    nodes = [collector.Node("a", A), collector.Node("b", B)]
    collector.rounds(fake, nodes, 1800, 120, (120, 300), path, clock.time, clock.sleep, 1)
    check("the log says whether an unanswered request was confirmed, each request for itself",
          fake.lines == ["a: answered in 2.0 s", "b: no answer, request confirmed after 3.5 s",
                         "b: no answer, request not confirmed (request 2 of this round)",
                         "b: no answer, request confirmed after 3.5 s (request 3 of this round)"], fake.lines)
    check("and the node counts them", nodes[1].confirmed == 2 and nodes[1].requests == 3 and nodes[1].answers == 0,
          (nodes[1].confirmed, nodes[1].requests))

    fake, nodes, clock = run({"a": {1}, "b": {1}}, count=2)
    check("the second round begins one interval after the first",
          fake.asked == [(0, "a"), (2, "b"), (1800, "a"), (1802, "b")], fake.asked)

    # The collector's announces: every two hours, and sooner, once, after a
    # node that had been answering was silent for a whole round.
    both = {"a": {1}, "b": {1}}
    fake, nodes, clock = run(both, count=9)
    check("every node answers: the collector announces at the start and every two hours",
          fake.announced == [0, 7200, 14400], fake.announced)

    fake, nodes, clock = run([both, {"a": {1}, "b": {2}}, both], count=9)
    check("a node that missed one request and answered the next of the round: no announce sooner",
          fake.announced == [0, 7200, 14400], fake.announced)

    fake, nodes, clock = run([both, {"a": {1}}], count=9)
    check("a node that stops answering: the next announce comes an hour after the last, then every two hours again",
          fake.announced == [0, 3600, 10800], fake.announced)
    check("and the log says why",
          fake.lines.count("announced sooner: b stopped answering") == 1
          and fake.lines.index("announced sooner: b stopped answering") > fake.lines.index("b: no answer, request not confirmed"), fake.lines)

    fake, nodes, clock = run([both, both, both, both, {"a": {1}}], count=9)
    check("a node that stops answering just after an announce: the next one waits until an hour after it",
          fake.announced == [0, 7200, 10800], fake.announced)

    fake, nodes, clock = run([both, both, both, both, {"a": {1}}, both], count=9)
    check("and does not come sooner when the node answers again before then",
          fake.announced == [0, 7200, 14400], fake.announced)

    fake, nodes, clock = run({"a": {1}}, count=9)
    check("a node that has not answered since the collector started brings no announce sooner",
          fake.announced == [0, 7200, 14400], fake.announced)

    check("the rule itself: two hours, or one when sooner",
          not collector.announce_due(7199, 0) and collector.announce_due(7200, 0)
          and not collector.announce_due(3599, 0, sooner=True) and collector.announce_due(3600, 0, sooner=True))


def late_checks(work):
    """A reply that comes after its request was given up."""
    try:
        from RNS.vendor import umsgpack
    except ImportError:
        print("skip  late reply checks (no RNS in this Python)")
        return
    import threading
    path = os.path.join(work, "late-" + collector.STATE_FILE)
    reading = umsgpack.packb({collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{collector.VERSION_NUMBER: 0x0202, 3: 3712}]]]})

    # Node b answers none of its four requests. Its reply to the third comes
    # 310 s after that request was made: the collector waited 120 s for it.
    clock = Clock()
    fake = FakeCollector(clock, {"a": {1}})
    nodes = [collector.Node("a", A), collector.Node("b", B)]
    seen = {}
    plain_sleep = clock.sleep

    def sleep(seconds):
        third = [at for at, name in fake.asked if name == "b"][2:3]
        if third and "taken" not in seen and clock.now - 1000 + seconds >= third[0] + 310:
            before = clock.now
            clock.now = 1000 + third[0] + 310
            seen["up_before"] = nodes[1].up
            seen["taken"] = fake.late(B, reading)
            seen["up_after"], seen["at"], seen["duration"] = nodes[1].up, nodes[1].last_reply, nodes[1].duration
            seen["stranger"] = fake.late(C, reading)
            seen["exposed"] = collector.exposition(nodes, 3600, clock.now)
            clock.now = before
        plain_sleep(seconds)

    collector.rounds(fake, nodes, 1800, 120, (120, 300, 600), path, clock.time, sleep, 1)
    asked_b = [at for at, name in fake.asked if name == "b"]
    check("a node that answers nothing is asked four times in the round", len(asked_b) == 4, fake.asked)
    check("its reply that comes 310 s after a request is taken",
          seen.get("taken") is True and seen.get("up_before") is False and seen.get("up_after") is True, seen)
    check("with the time since that request as its answer time", seen.get("duration") == 310 and seen.get("at") == 1000 + asked_b[2] + 310, seen)
    check("and said so", any(line == "b: answered late, 310 s after the request" for line in fake.lines), fake.lines)
    check("the reading is given out with the time it came",
          'rgnode_battery_volts{node="b"} 3.712 %d' % ((1000 + asked_b[2] + 310) * 1000) in seen.get("exposed", ""), seen.get("exposed"))
    check("an answer counted beside the four requests", nodes[1].answers == 1 and nodes[1].requests == 4, (nodes[1].answers, nodes[1].requests))
    with open(path) as file:
        saved = json.load(file)
    check("the time of the late answer is written down", saved.get(B.hex(), {}).get("last_reply") == 1000 + asked_b[2] + 310, saved)
    check("its next request, unanswered, takes the reading away again",
          nodes[1].up is False and 'rgnode_battery_volts{node="b"}' not in collector.exposition(nodes, 3600, clock.now))
    check("a late reply from an address that is not asked is not taken", seen.get("stranger") is False, seen)

    # A node that stopped answering brings one announce sooner. Its late
    # replies after that, each followed by a request left unanswered, bring
    # no more.
    def announces(late_in_rounds):
        clock = Clock()
        fake = FakeCollector(clock, [{"a": {1}, "b": {1}}, {"a": {1}}])
        nodes = [collector.Node("a", A), collector.Node("b", B)]
        plain_sleep = clock.sleep

        def sleep(seconds):
            this_round = int((clock.now - 1000) // 1800)
            if this_round in late_in_rounds and seconds == 600:
                late_in_rounds.discard(this_round)
                fake.late(B, reading)
            plain_sleep(seconds)

        collector.rounds(fake, nodes, 1800, 120, (120, 300, 600), None, clock.time, sleep, 12)
        return fake.announced, sum(1 for line in fake.lines if "answered late" in line)

    plain, none_late = announces(set())
    with_late, some_late = announces({3, 5, 8})
    check("late replies from a node that stopped answering bring no announce sooner",
          none_late == 0 and some_late == 3 and with_late == plain, (plain, with_late, some_late))

    # A reply the table cannot read, and one for a node not asked yet.
    fake = FakeCollector(Clock(), {})
    nodes = [collector.Node("a", A), collector.Node("b", B)]
    collector.rounds(fake, nodes, 1800, 120, (), None, fake.clock.time, fake.clock.sleep, 1)
    check("a late reply that is not telemetry is not taken", fake.late(A, umsgpack.packb([1, 2])) is False and nodes[0].up is False)
    never = collector.Node("c", C)
    collector.rounds(fake, [never], 1800, 120, (), None, fake.clock.time, lambda seconds: None, 0)
    check("a reply from a node that was not asked yet is not taken", fake.late(C, reading) is False and never.up is None)

    # The collector's own part: a request's confirmation (LXMF's delivery
    # proof), which comes on a thread of LXMF's, when it comes.
    class Asker:
        """As much of a Collector as pull() uses, with a request() that answers and confirms as told."""
        def __init__(self, delivery="packet", links=True):
            self.lock, self.lines, self.confirm, self.plan = threading.Lock(), [], [], []
            self.delivery = delivery
            self.links = links       # whether a link to the node comes up
            self.went = []           # how each request went

        def log(self, text):
            self.lines.append(text)

        def request(self, address, timeout, confirmed, over="packet", link_up=None):
            telemetry, confirm_now = self.plan.pop(0)
            self.confirm.append(confirmed)
            self.went.append(over)
            if over == "link":
                link_up(self.links)
                if not self.links:
                    return None
            if confirm_now:
                confirmed()
            return telemetry

    def pull(asker, node, telemetry, confirm_now):
        asker.plan.append((telemetry, confirm_now))
        return collector.Collector.pull(asker, node, 120)

    asker, node = Asker(), collector.Node("b", B)
    check("a request confirmed and left unanswered: counted, with the time it took",
          pull(asker, node, None, True) is False and node.confirmed == 1 and node.confirmed_after is not None
          and node.up is False and node.requests == 1 and asker.lines == [], (node.confirmed, node.confirmed_after, asker.lines))
    check("a request neither confirmed nor answered",
          pull(asker, node, None, False) is False and node.confirmed == 1 and node.confirmed_after is None and asker.lines == [])
    asker.confirm[1]()
    check("its confirmation after it was given up is counted, and said on its own",
          node.confirmed == 2 and node.confirmed_after is None and len(asker.lines) == 1
          and asker.lines[0].startswith("b: confirmed a request late, "), (node.confirmed, asker.lines))
    pull(asker, node, None, False)
    asker.confirm[1]()
    check("a late confirmation of an earlier request is not the last request's",
          node.confirmed == 3 and node.confirmed_after is None and len(asker.lines) == 2, (node.confirmed_after, asker.lines))
    asker.lines.clear()
    check("an answered request whose confirmation comes after the answer: counted, nothing said",
          pull(asker, node, reading, False) is True and node.up is True and (asker.confirm[3]() or True)
          and node.confirmed == 4 and node.answers == 1 and asker.lines == [], (node.confirmed, asker.lines))

    # The collector's own part: which way a request goes (--delivery).
    asker, node = Asker("auto"), collector.Node("b", B)
    for telemetry, confirm in ((reading, True), (None, True), (reading, True), (reading, True), (None, False), (reading, True)):
        pull(asker, node, telemetry, confirm)
    check("left to choose: in a packet first, the other way after a request left unanswered, and the way that was answered again",
          asker.went == ["packet", "packet", "link", "link", "link", "packet"] and node.way == "packet", asker.went)
    check("the last answer's way is kept for the metric", node.over_link is False and node.asked_over == "packet", (node.over_link, node.asked_over))
    asker, node = Asker("auto"), collector.Node("b", B)
    for telemetry, confirm in ((None, True), (reading, True), (None, False), (reading, True), (None, True), (None, True), (reading, True)):
        pull(asker, node, telemetry, confirm)
    check("a node that has never answered a packet stays on links after a request over one is lost",
          asker.went == ["packet", "link", "link", "link", "link", "link", "link"] and node.way == "link" and node.answers == 3, asker.went)
    asker, node = Asker("auto", links=False), collector.Node("b", B)
    asker.plan = [(None, False), (None, False), (reading, True), (reading, True), (None, False), (None, False), (None, False)]
    lines = []
    for _ in range(5):
        answered = collector.Collector.pull(asker, node, 120)
        lines.append(collector.outcome_text(node, answered))
    check("a node that takes no links (firmware up to 2.0.5): when no link comes up, the same request goes in a packet",
          asker.went == ["packet", "link", "packet", "packet", "packet", "link", "packet"] and node.answers == 2 and node.requests == 5,
          (asker.went, node.answers, node.requests))
    check("and the log says so",
          lines[0] == "no answer, request not confirmed" and lines[1].startswith("answered in ") and lines[1].endswith(" (no link to it came up)")
          and lines[2].startswith("answered in ") and "link" not in lines[2] and lines[3] == "no answer, request not confirmed"
          and lines[4] == "no answer, request not confirmed (no link to it came up)", lines)
    check("an answer that came in a packet after all is not one over a link, and the next request tries a link again",
          node.over_link is False and node.asked_over == "packet" and node.way == "link", (node.over_link, node.asked_over, node.way))
    asker, node = Asker("link", links=False), collector.Node("b", B)
    asker.plan = [(None, False)]
    answered = collector.Collector.pull(asker, node, 120)
    check("told to use links, a request whose link does not come up is not sent in a packet",
          asker.went == ["link"] and not answered and collector.outcome_text(node, answered) == "no answer: the link to it did not come up", asker.went)
    asker, node = Asker("link"), collector.Node("b", B)
    first = pull(asker, node, None, True)
    line = collector.outcome_text(node, first)
    second = pull(asker, node, reading, True)
    check("told to use links, it does, whatever came of the last request",
          asker.went == ["link", "link"] and second and node.over_link and line.startswith("no answer over a link, request confirmed after ")
          and collector.outcome_text(node, second).endswith(" over a link"), (asker.went, line))
    asker, node = Asker("packet"), collector.Node("b", B)
    pull(asker, node, None, False)
    pull(asker, node, None, False)
    check("told to use packets, it does", asker.went == ["packet", "packet"] and node.link_up is None, asker.went)

    # The collector's own part: what LXMF delivers.
    class Message:
        def __init__(self, source, fields, valid=True):
            self.source_hash, self.fields, self.signature_validated = source, fields, valid

    class Half:
        """As much of a Collector as _delivered() uses."""
        def __init__(self):
            self.lock, self.waiting, self.late, self.lines, self.taken = threading.Lock(), {}, None, [], []

        def log(self, text):
            self.lines.append(text)

    def delivered(half, message):
        collector.Collector._delivered(half, message)
        return half

    half = Half()
    half.waiting[A] = waiting = [threading.Event(), None]
    half.late = lambda address, telemetry: half.taken.append(address) or True
    delivered(half, Message(A, {collector.FIELD_TELEMETRY: reading}))
    check("a reply in time goes to the request that waits for it", waiting[1] == reading and waiting[0].is_set() and half.taken == [] and half.lines == [])
    delivered(half, Message(B, {collector.FIELD_TELEMETRY: reading}))
    check("a reply nobody waits for is handed on as a late one", half.taken == [B] and half.lines == [], (half.taken, half.lines))
    delivered(half, Message(B, {collector.FIELD_TELEMETRY: "text"}))
    delivered(half, Message(B, {}))
    check("a message without telemetry is not", half.taken == [B] and len(half.lines) == 2 and all("answers no request" in line for line in half.lines), half.lines)
    delivered(half, Message(B, {collector.FIELD_TELEMETRY: reading}, valid=False))
    check("nor one whose signature was not validated", half.taken == [B] and "could not validate" in half.lines[-1], half.lines)
    half = Half()
    delivered(half, Message(B, {collector.FIELD_TELEMETRY: reading}))
    check("with nobody asking in rounds a late reply is ignored, as before", len(half.lines) == 1 and "answers no request" in half.lines[0], half.lines)
    half.late = lambda address, telemetry: False
    delivered(half, Message(B, {collector.FIELD_TELEMETRY: reading}))
    check("and so is one that is not taken", len(half.lines) == 2 and "answers no request" in half.lines[1], half.lines)


def kept_checks():
    """The LoRa settings of the last reply that had them, when a reply has none (keep_settings())."""
    freq, txp = ("rgnode_lora_frequency_hertz", ""), ("rgnode_lora_tx_power_dbm", "")
    uptime, boots = ("rgnode_uptime_seconds", ""), ("rgnode_boots_total", "")
    lora_rx = ("rgnode_interface_rx_packets_total", 'side="lora"')
    relayed, rssi = ("rgnode_packets_relayed_total", ""), ("rgnode_wifi_rssi_dbm", "")
    full = {uptime: 100, boots: 3, freq: 869525000, txp: 14, lora_rx: 50, relayed: 9, rssi: -60}
    without = {uptime: 1900, boots: 3, lora_rx: 70}
    kept = collector.keep_settings(full, without)
    check("a reply without the settings keeps the last ones", kept.get(freq) == 869525000 and kept.get(txp) == 14, kept)
    check("a count it left out is not kept: it is as of the reply that had it", relayed not in kept, kept)
    check("nor a value of every reply", rssi not in kept, kept)
    check("what it carries is its own", kept.get(lora_rx) == 70, kept)
    kept = collector.keep_settings(full, {uptime: 1900, boots: 3, freq: 868100000})
    check("settings that come are taken whole: one left out of them is gone", kept.get(freq) == 868100000 and txp not in kept, kept)
    check("after the node restarted nothing is kept",
          collector.keep_settings(full, {uptime: 30, boots: 4, lora_rx: 2}) == {uptime: 30, boots: 4, lora_rx: 2})
    check("an uptime gone back is a restart, the count of starts aside",
          collector.keep_settings(full, {uptime: 30, boots: 3}) == {uptime: 30, boots: 3})
    check("a count of starts changed is one too", collector.keep_settings(full, {uptime: 5000, boots: 4}) == {uptime: 5000, boots: 4})
    check("with nothing before, nothing is kept", collector.keep_settings({}, without) == without)

    # Given out with the newest reply's time.
    node = answered_node("a", A, 2000.5)
    node.metrics = collector.keep_settings(full, without)
    text = collector.exposition([node], 2700, 2001.0)
    check("kept settings go out with the time of the newest reply",
          'rgnode_lora_frequency_hertz{node="a"} 869525000 2000500\n' in text and "rgnode_packets_relayed_total" not in text, text)


def decode_checks():
    try:
        from RNS.vendor import umsgpack
    except ImportError:
        print("skip  decode checks (no RNS in this Python)")
        return
    good = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{collector.VERSION_NUMBER: 0x0136}]]]}
    check("a well-formed reply decodes", ("rgnode_info", 'version="1.0.54"') in collector.decode(umsgpack.packb(good)))
    old = {collector.SENSOR_CUSTOM: [["rtnode", [{collector.VERSION_NUMBER: 0x0136, 3: 3712}]]]}
    check("a reply from RTNode's firmware (label \"rtnode\") gives the same metrics",
          collector.decode(umsgpack.packb(old)) == {("rgnode_info", 'version="1.0.54"'): 1, ("rgnode_battery_volts", ""): 3.712},
          collector.decode(umsgpack.packb(old)))
    release = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{collector.VERSION_NUMBER: 0x0201, collector.RELEASE_NUMBER: 0x020100}]]]}
    check("the three numbers (48) are the version, before 42",
          collector.decode(umsgpack.packb(release)) == {("rgnode_info", 'version="2.1.0"'): 1},
          collector.decode(umsgpack.packb(release)))
    two = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{collector.VERSION_NUMBER: 0x0201}]]]}
    check("from a node without 48, 2.0.1 is 2.0.1, not 2.1",
          collector.decode(umsgpack.packb(two)) == {("rgnode_info", 'version="2.0.1"'): 1},
          collector.decode(umsgpack.packb(two)))
    way = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{50: 3, 51: 0x0A1B2C3D, 52: 1, 53: 47, 54: 2, 55: 5}]]]}
    check("the way back: hops, next hop, side, age in seconds, and the two counts",
          collector.decode(umsgpack.packb(way)) == {
              ("rgnode_reply_route_hops", ""): 3, ("rgnode_reply_route_next_hop", 'next_hop="0a1b2c3d"'): 1,
              ("rgnode_reply_route_side", ""): 1, ("rgnode_reply_route_age_seconds", ""): 47 * 60,
              ("rgnode_replies_unacknowledged_total", ""): 2, ("rgnode_route_doubts_total", ""): 5},
          collector.decode(umsgpack.packb(way)))
    direct = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{51: 0}]]]}
    check("a next hop of 0 is none: the requester is a neighbour",
          collector.decode(umsgpack.packb(direct)) == {("rgnode_reply_route_next_hop", 'next_hop="none"'): 1},
          collector.decode(umsgpack.packb(direct)))
    for wrong in (-1, 0x100000000, True, 1.5, "a"):
        check("a next hop that is no 32-bit number (%r) is left out" % (wrong,),
              collector.decode(umsgpack.packb({collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{51: wrong}]]]})) == {})
    for battery, metrics in [
        ([87, True, 31], {("rgnode_battery_percent", ""): 87, ("rgnode_chip_temperature_celsius", ""): 31}),
        ([87, False, -12], {("rgnode_battery_percent", ""): 87, ("rgnode_chip_temperature_celsius", ""): -12}),
        ([87, False, None], {("rgnode_battery_percent", ""): 87}),
        ([87, False, True], {("rgnode_battery_percent", ""): 87}),
        ([87, False], {("rgnode_battery_percent", ""): 87}),
    ]:
        sensors = {collector.SENSOR_BATTERY: battery, collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{}]]]}
        check("the battery sensor %r" % (battery,), collector.decode(umsgpack.packb(sensors)) == metrics,
              collector.decode(umsgpack.packb(sensors)))
    counted = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{59: 70412, 63: 913, 68: 128, 70: 17, 71: 4}]]]}
    check("the counts of what the node did",
          collector.decode(umsgpack.packb(counted)) == {
              ("rgnode_announces_received_total", ""): 70412, ("rgnode_path_requests_received_total", ""): 913,
              ("rgnode_packets_relayed_total", ""): 128, ("rgnode_lora_crc_errors_total", ""): 17,
              ("rgnode_lora_busy_waits_total", ""): 4},
          collector.decode(umsgpack.packb(counted)))
    node = collector.Node("a", A)
    first = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{2: 100, 1: 3, 37: 869525000, 68: 9, 13: 50}]]]}
    second = {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [{2: 1900, 1: 3, 13: 70}]]]}
    collector.take_reply(node, umsgpack.packb(first), 0, lambda text: None, now=10.0)
    collector.take_reply(node, umsgpack.packb(second), 1800, lambda text: None, now=1810.0)
    check("a reply taken keeps the settings of the one before, when it has none",
          node.metrics.get(("rgnode_lora_frequency_hertz", "")) == 869525000 and ("rgnode_packets_relayed_total", "") not in node.metrics
          and node.metrics.get(("rgnode_interface_rx_packets_total", 'side="lora"')) == 70, node.metrics)
    other = {collector.SENSOR_CUSTOM: [["sideband", [{collector.VERSION_NUMBER: 0x0136}]]]}
    try:
        collector.decode(umsgpack.packb(other))
        outcome = "decoded"
    except ValueError:
        outcome = "ValueError"
    check("another custom label is not taken for a node's values", outcome == "ValueError", outcome)
    for name, sensors in [
        ("custom sensor is a number", {collector.SENSOR_CUSTOM: 7}),
        ("custom sensor is true", {collector.SENSOR_CUSTOM: True}),
        ("custom sensor is a float", {collector.SENSOR_CUSTOM: 1.5}),
        ("custom sensor is a map", {collector.SENSOR_CUSTOM: {1: 2}}),
        ("custom sensor holds a number", {collector.SENSOR_CUSTOM: [7]}),
        ("values are not a map", {collector.SENSOR_CUSTOM: [[collector.CUSTOM_LABEL, [7]]]}),
        ("sensors are a list", [1, 2]),
    ]:
        try:
            collector.decode(umsgpack.packb(sensors))
            outcome = "decoded"
        except ValueError:
            outcome = "ValueError"
        except Exception as e:
            outcome = type(e).__name__
        check("malformed reply (%s) is a ValueError" % name, outcome == "ValueError", outcome)


def table_message(kind, rows, kept=None, skipped=0, gave_way=0, kept_for=3600, relays=()):
    """A node's table as RadioNeighbours.h writes it. Rows: (id, medium, rssi x 4, snr x 4 in quarters, samples, last, first),
    with (hops, which relay) after the id in the relayed table, and in the direct one a device's id at the end if there is one."""
    relayed = kind == 0x12
    data = bytes([kind, len(rows) if kept is None else kept, 32 if relayed else 16, skipped]) + gave_way.to_bytes(3, "big") + kept_for.to_bytes(4, "big")
    if relayed:
        data += bytes([len(relays)]) + b"".join(relays)
    for row in rows:
        data += row[0]
        if relayed:
            (hops, which), row = row[1], row[1:]
            data += bytes([hops, row[1] << 4 | which])
        else:
            data += bytes([row[1] | (0x80 if len(row) > 7 else 0)])
        rssi, snr, samples, last, first = row[2:7]
        data += bytes(-value for value in rssi) + bytes(value & 0xFF for value in snr)
        data += samples.to_bytes(2, "big") + last.to_bytes(3, "big") + first.to_bytes(3, "big")
        data += b"".join(row[7:])
    return data


def an_id(n):
    return bytes(range(n, n + 16))


NONE4 = (-128,) * 4
ROW_LORA = (an_id(0), 1, (-82, -84, -139, -78), (37, 35, -26, 40), 41, 12, 3000)
ROW_BLE = (an_id(0), 2, (-60, -61, -70, -55), NONE4, 65535, 5, 10)
ROW_PROGRAM = (an_id(40),) + ROW_LORA[1:] + (an_id(60),)
ROW_FAR = (an_id(20), (3, 1), 1, (-97, -98, -99, -96), (21, 21, 20, 22), 2, 30, 90)
ROW_NEAR = (an_id(30), (2, 0), 2, (-255,) * 4, NONE4, 1, 7, 7)
RELAYS = (an_id(100), an_id(120))


def table_checks():
    direct = collector.decode_table(table_message(0x11, [ROW_BLE, ROW_LORA], kept=11, gave_way=3), 10000.5)
    ble, lora = direct["entries"]
    check("a table's header is read", (direct["kept"], direct["places"], direct["gave_way"], direct["time"], direct["kept_since"]) == (11, 16, 3, 10000.5, 6400.5), direct)
    check("a LoRa entry", lora["node"] == an_id(0).hex() and lora["medium"] == "lora" and lora["samples"] == 41
          and lora["rssi_dbm"] == {"last": -82, "smoothed": -84, "lowest": -139, "highest": -78}
          and lora["snr_db"] == {"last": 9.25, "smoothed": 8.75, "lowest": -6.5, "highest": 10.0}, lora)
    check("its times are counted back from the reply's", lora["last_heard"] == 9988.5 and lora["first_heard"] == 7000.5, lora)
    check("a Bluetooth entry has no SNR, and says so", ble["medium"] == "ble" and ble["snr_db"] is None and ble["rssi_dbm"]["last"] == -60, ble)
    on_device = collector.decode_table(table_message(0x11, [ROW_PROGRAM, ROW_BLE]), 10000)
    program, ble = on_device["entries"]
    check("a program's entry names its device, and another none", (program["node"], program["device"], program["medium"], program["samples"]) == (an_id(40).hex(), an_id(60).hex(), "lora", 41)
          and program["rssi_dbm"] == lora["rssi_dbm"] and ble["device"] is None and lora["device"] is None, on_device)
    text = collector.table_text(on_device, False).splitlines()
    check("for people too", text[-2].endswith("  " + an_id(60).hex()) and text[-1].endswith("  -"), text)
    check("and in JSON", [entry["device"] for entry in collector.table_json(on_device)["entries"]] == [an_id(60).hex(), None])
    relayed = collector.decode_table(table_message(0x12, [ROW_NEAR, ROW_FAR], relays=RELAYS), 10000)
    near, far = relayed["entries"]
    check("a relayed entry has its relay and hops", (far["node"], far["relay"], far["hops"], far["medium"]) == (an_id(20).hex(), an_id(120).hex(), 3, "lora"), far)
    check("and its signal named as the last leg's, not its own", far["last_leg_rssi_dbm"]["last"] == -97 and far["last_leg_snr_db"]["last"] == 5.25
          and "rssi_dbm" not in far and "snr_db" not in far, far)
    check("one without any figure", near["last_leg_rssi_dbm"] is None and near["last_leg_snr_db"] is None and near["medium"] == "ble", near)
    check("an empty table", collector.decode_table(table_message(0x12, []), 1)["entries"] == [] and collector.decode_table(table_message(0x11, []), 1)["entries"] == [])
    good, good_relayed = table_message(0x11, [ROW_LORA]), table_message(0x12, [ROW_FAR], relays=RELAYS)
    for name, data in (("cut short", good[:-1]), ("cut short in a device", table_message(0x11, [ROW_PROGRAM])[:-1]), ("without its device", table_message(0x11, [ROW_PROGRAM])[:-16]), ("too long", good + b"\0"), ("empty", b""), ("another kind", b"\x13" + good[1:]), ("a request", b"\x01" + good[1:]),
                       ("without its relays", good_relayed[:20]), ("without a count of relays", good_relayed[:11]), ("cut short, relayed", good_relayed[:-1]),
                       ("with a relay it does not name", table_message(0x12, [ROW_FAR], relays=RELAYS[:1]))):
        try:
            collector.decode_table(data, 0)
            outcome = "decoded"
        except ValueError:
            outcome = "ValueError"
        check("a table %s is a ValueError" % name, outcome == "ValueError", outcome)

    check("a reply is known by its type, as bytes or as text, and by what it answers",
          collector.table_reply({0xFB: b"rgnb", 0xFC: good}) == (good, (1, 0)) and collector.table_reply({0xFB: "rgnb", 0xFC: table_message(0x12, [], skipped=7)})[1] == (2, 7))
    check("and nothing else is taken for one", not any(collector.table_reply(fields) for fields in
          (None, {}, {0xFC: good}, {0xFB: b"rgfw", 0xFC: good}, {0xFB: b"rgnb"}, {0xFB: b"rgnb", 0xFC: "text"}, {0xFB: b"rgnb", 0xFC: b"\x01"},
           {0xFB: b"rgnb", 0xFC: b"\x01" + good[1:]}, {0xFB: b"rgnb", 0xFC: b"\x13" + good[1:]}, {0xFB: [1], 0xFC: good})))

    # Two replies of one table, a minute apart: an entry heard again in
    # between is in both.
    again = ROW_LORA[:4] + (42, 3, 3060)
    merged = collector.merge_tables([collector.decode_table(table_message(0x11, [ROW_BLE, ROW_LORA], kept=3), 10000),
                                     collector.decode_table(table_message(0x11, [again, (an_id(9), 1) + ROW_LORA[2:]], kept=3, skipped=2), 10065)])
    check("the replies of a table make one, each node once, heard last first", [(entry["node"][:2], entry["medium"], entry["samples"]) for entry in merged["entries"]]
          == [("00", "lora", 42), ("09", "lora", 41), ("00", "ble", 65535)] and merged["time"] == 10065, merged)

    text = collector.table_text(direct, False)
    check("the direct table for people", "2 of the 11 in the table" in text and "3 gave way" in text and "+9.25" in text and "none" in text and "65535+" in text
          and collector.time_text(9988.5) in text and collector.time_text(7000.5) in text, text)
    text = collector.table_text(relayed, True)
    check("the relayed one says whose signal it is", "the last leg, not the signal of the node named" in text and "through " + an_id(120).hex() in text, text)
    as_json = json.loads(json.dumps(collector.table_json(relayed)))
    stamp = as_json["entries"][1]["last_heard"]
    check("as JSON: times with their offset, how many are in the table and how many were sent", as_json["in_table"] == 2 and as_json["sent"] == 2
          and collector.datetime.datetime.fromisoformat(stamp).timestamp() == 9970 and collector.datetime.datetime.fromisoformat(stamp).tzinfo is not None
          and as_json["entries"][1]["last_leg_rssi_dbm"]["last"] == -97 and collector.table_json(None) is None, as_json)

    node = answered_node("a", A, 1000.25)
    without = collector.exposition([node], 2700, 1001.0)
    check("no neighbour series unless there is a table", "neighbour" not in without and "relayed_" not in without and "radio_nodes" not in without, without)
    node.tables = {"direct": collector.decode_table(table_message(0x11, [ROW_BLE, ROW_LORA, ROW_PROGRAM], kept=11), 2000.0),
                   "relayed": collector.decode_table(table_message(0x12, [ROW_FAR], relays=RELAYS), 2065.0)}
    text = collector.exposition([node], 2700, 2100.0)
    one = 'node="a",neighbour="%s",medium="lora"' % an_id(0).hex()
    far = 'node="a",origin="%s",relay="%s",medium="lora"' % (an_id(20).hex(), an_id(120).hex())
    missing = [line for line in (
        'rgnode_neighbour_snr_db{%s,stat="smoothed"} 8.75 2000000\n' % one, 'rgnode_neighbour_rssi_dbm{%s,stat="lowest"} -139 2000000\n' % one,
        'rgnode_neighbour_samples_total{%s} 41 2000000\n' % one, 'rgnode_neighbour_last_heard_timestamp_seconds{%s} 1988 2000000\n' % one,
        'rgnode_neighbour_first_heard_timestamp_seconds{%s} -1000 2000000\n' % one, 'rgnode_radio_nodes{node="a",table="direct"} 11 2000000\n',
        'rgnode_neighbour_device_info{node="a",neighbour="%s",medium="lora",device="%s"} 1 2000000\n' % (an_id(40).hex(), an_id(60).hex()),
        'rgnode_radio_nodes{node="a",table="relayed"} 1 2065000\n', 'rgnode_relayed_hops{%s} 3 2065000\n' % far,
        'rgnode_relayed_last_leg_rssi_dbm{%s,stat="last"} -97 2065000\n' % far, 'rgnode_relayed_last_leg_snr_db{%s,stat="last"} 5.25 2065000\n' % far,
        'rgnode_relayed_last_heard_timestamp_seconds{%s} 2035 2065000\n' % far) if line not in text]
    check("each node heard has its series, with the table's time", not missing, missing)
    check("only the program has a device", text.count("rgnode_neighbour_device_info{") == 1)
    check("Bluetooth has an RSSI and no SNR", 'medium="ble",stat="last"} -60' in text and 'rgnode_neighbour_snr_db{node="a",neighbour="%s",medium="ble"' % an_id(0).hex() not in text)
    check("an old table is given out no longer", "neighbour" not in collector.exposition([node], 2700, 2000 + 2701))

    with open(os.path.join(HERE, "..", "RADIO_NEIGHBOURS.md")) as file:
        document = file.read()
    missing = [name for name, kind, text in collector.NEIGHBOUR_METRICS if "`%s`" % name not in document]
    check("RADIO_NEIGHBOURS.md names every series", not missing, missing)


def table_fetch_checks():
    """What is asked for a table, and when: fetch_table() alone, and in serve's rounds."""
    def table_puller(clock, asked, size, lost=()):
        def pull_table(node, which, skip, timeout):
            asked.append((round(clock.now - 1000), node.name, which, skip))
            clock.now += 2
            if len(asked) in lost:
                return None
            node.table_reply = clock.now
            kind = 0x11 if which == "direct" else 0x12
            rows = [(an_id(i),) + (((2, 0), 1) if kind == 0x12 else (1,)) + ROW_LORA[2:] for i in range(skip, min(size, skip + 8))]
            return collector.decode_table(table_message(kind, rows, kept=size, skipped=skip, relays=RELAYS), clock.now)
        return pull_table

    def fetch(size, **how):
        clock, asked = Clock(), []
        fake = FakeCollector(clock, {}, 1800)
        fake.pull_table = table_puller(clock, asked, size, how.pop("lost", ()))
        node = collector.Node("a", A)
        got = collector.fetch_table(fake, node, "direct", 120, clock=clock.time, sleep=clock.sleep, **how)
        return got, [(at, skip) for at, name, which, skip in asked], len(node.tables["direct"]["entries"]) if got else None

    check("one reply, unless asked for everything", fetch(16) == (True, [(0, 0)], 8), fetch(16))
    check("everything: the rest, each a minute after the last", fetch(16, everything=True) == (True, [(0, 0), (67, 8)], 16), fetch(16, everything=True))
    check("no request for nothing more", fetch(8, everything=True) == (True, [(0, 0)], 8) and fetch(0, everything=True) == (True, [(0, 0)], 0))
    check("a lost one is sent again, a minute later", fetch(16, everything=True, tries=2, lost=(2,)) == (True, [(0, 0), (67, 8), (134, 8)], 16),
          fetch(16, everything=True, tries=2, lost=(2,)))
    check("what came is kept when the rest does not", fetch(16, everything=True, lost=(2,)) == (True, [(0, 0), (67, 8)], 8))
    check("and none is none", fetch(16, tries=2, lost=(1, 2))[0] is False)

    def run(count=1, every=1800, answers=None, timeout=120, interval=1800, lost=()):
        clock, asked = Clock(), []
        fake = FakeCollector(clock, answers or {"a": [1], "b": [1]}, interval)
        fake.pull_table = table_puller(clock, asked, 3, lost)
        nodes = [collector.Node("a", A), collector.Node("b", B)]
        collector.rounds(fake, nodes, interval, timeout, (120, 300, 600), clock=clock.time, sleep=clock.sleep, count=count, neighbours_every=every)
        return fake, asked, nodes

    check("serve asks for no table unless told to", run(every=None)[1] == [])
    asked = run()[1]
    # a answers at 2 s, b at 4 s; each is left its minute, twice.
    check("each node is asked for both, a minute after its last reply", asked == [(67, "a", "direct", 0), (69, "b", "direct", 0), (134, "a", "relayed", 0), (136, "b", "relayed", 0)], asked)
    asked = [at for at, name, which, skip in run(count=4, every=3600)[1] if name == "a" and which == "direct"]
    check("every hour is every other round", asked == [67, 3667], asked)
    check("a node that does not answer telemetry is not asked", all(name == "a" for at, name, which, skip in run(answers={"a": [1]})[1]))
    fake, asked, nodes = run(lost=(1,))
    check("nor for the second when the first got no answer", [(name, which) for at, name, which, skip in asked] == [("a", "direct"), ("b", "direct"), ("b", "relayed")] and nodes[0].tables == {}, asked)
    fake, asked, nodes = run(interval=240, every=240)
    check("nor when that would take the next round's minute", asked == [] and any("no time left" in line for line in fake.lines), fake.lines)


with tempfile.TemporaryDirectory() as work:
    table_checks()
    table_fetch_checks()
    decode_checks()
    kept_checks()
    exposition_checks()
    restart_checks(work)
    retry_checks(work)
    late_checks(work)
print("%d failed" % len(failed) if failed else "all passed")
sys.exit(1 if failed else 0)
