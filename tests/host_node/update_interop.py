#!/usr/bin/env python3
"""Firmware updates over LXMF between RGNode's code and Python LXMF, on a host.

    phone --- host_node --- server --- updater, stranger
        LAN side       backbone

and, for a node that has LoRa only:

    host_node B --- air --- host_node A --- server --- updater
              LAN side of both       backbone

host_node is RGNode's transport and its firmware update code built for the
host (host_node.cpp, FirmwareUpdateResponder.h), on a board whose flash is
two files; when the node "restarts", this test starts it again, and it runs
the slot a bootloader would. The updater is tools/rgnode_update.py, on Python
Reticulum and LXMF (update_agent.py), sending bundles tools/rgnode_bundle.py
made; the stranger is another one, which the node does not list. The server
is a Python transport node that requires stamps; the phone and the air are
plain Python instances (stamp_agent.py).

Each line of the output is one thing the node should or should not have
done. run_update.sh builds the node and calls this.

    update_interop.py --node HOST_NODE [--python PY] [--only gateway,lora-only,settings]

HOST_NODE must be built with -DFWUPDATE_TRIAL_MINUTES_MIN=1 and
-DNODE_SETTINGS_TRIAL_MINUTES_MIN=1, so that a trial can run out within the
test. --python needs rns 1.6.1 and lxmf 1.3.1, or
later, with `cryptography` and `detools`.
"""
import argparse
import hashlib
import importlib.util
import itertools
import json
import os
import struct
import subprocess
import sys
import tempfile
import time

from stamp_interop import Agent, config, tcp_client, tcp_server
from telemetry_interop import Report

HERE = os.path.dirname(os.path.abspath(__file__))
_spec = importlib.util.spec_from_file_location("rgnode_bundle", os.path.join(HERE, "..", "..", "tools", "rgnode_bundle.py"))
bundle_tool = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(bundle_tool)
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import rgnode_update  # noqa: E402  (the settings' names; it starts no Reticulum by itself)

SLOT = 256 * 1024              # host_node's app slots (HostBoard in host_node.cpp)
STAGING = 64 * 1024
BOARD = "host_node"
IDLE, OFFERED, CHECKING, RECEIVING, BUILDING, READY, RESTARTING, TRIAL, FAILED, SETTINGS_RESTARTING, SETTINGS_TRIAL = range(11)
FLAG_FELL_BACK, FLAG_SELF_TEST, FLAG_SETTINGS_REVERTED = 0x01, 0x02, 0x08
ACTIVATE = 0x04
BUSY, OLD_TICKET, BAD_SETTING = 15, 18, 19


def often(interfaces):
    """The interfaces, taking a destination's announces as often as they come. Python Reticulum
    as a transport node allows a destination one announce an hour, with five over; past that an
    announce no longer brings back a path that was dropped when the node's link closed. A node
    here restarts every minute or so, and announces each time."""
    return interfaces.replace("    enabled = yes\n", "    enabled = yes\n    announce_rate_target = 1\n    announce_rate_grace = 100\n")


def generate(seed, length):
    out = bytearray()
    state = seed
    while len(out) < length:
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        out += struct.pack("<I", state)
    return bytes(out[:length])


def changed(image, seed):
    """An image a release later: a part put in, a part replaced, some added."""
    new = bytearray(image)
    new[3000:3000] = generate(seed, 200)
    new[20000:23000] = generate(seed + 1, 3000)
    new += generate(seed + 2, 5000)
    return bytes(new)


class Updater(Agent):
    """An update_agent.py process."""

    ids = itertools.count(1)

    # How every updater of a run sends: main() sets it from --delivery.
    delivery = "packet"

    def __init__(self, python, name, config_text, work, storage, announce="again"):
        super().__init__(python, name, config_text, work,
                         ("--storage", storage, "--announce", announce, "--delivery", Updater.delivery), script="update_agent.py")

    def begin(self, cmd, timeout=60, **params):
        """Starts a command and does not wait for it. Returns what result() takes."""
        call_id = next(Updater.ids)
        self.process.stdin.write(json.dumps(dict(params, cmd=cmd, id=call_id, timeout=timeout)) + "\n")
        self.process.stdin.flush()
        return cmd, call_id

    def result(self, begun, seconds):
        answer = self.wait(begun[0], seconds, id=begun[1])
        if answer is None:
            raise RuntimeError("%s did not answer %s" % (self.name, begun[0]))
        return answer

    def call(self, cmd, timeout=60, **params):
        return self.result(self.begin(cmd, timeout, **params), timeout + 120)

    def logged(self, work, text, seconds=60):
        """Whether the updater's log comes to hold `text` within `seconds`."""
        path = os.path.join(work, self.name, "updater.log")
        deadline = time.time() + seconds
        while time.time() < deadline:
            if os.path.isfile(path) and text in open(path).read():
                return True
            time.sleep(0.3)
        return False


class Node:
    """A host_node process, and the files that are its flash."""

    def __init__(self, binary, work, name, lan_port, wan_port, updaters, public_key, image):
        self.name = name
        self.slots = os.path.join(work, name + "-slots")
        os.makedirs(self.slots)
        os.makedirs(os.path.join(work, name + "-kept"))
        self.arguments = [binary, "--lan", "127.0.0.1:%d" % lan_port, "--keep", os.path.join(work, name + "-kept"),
                          "--update", ",".join(updaters), "--release-key", public_key, "--slots", self.slots, "--board", BOARD]
        if wan_port:
            self.arguments += ["--wan", "127.0.0.1:%d" % wan_port]
        with open(os.path.join(self.slots, "slot0"), "wb") as slot:
            slot.write(image + b"\xff" * (SLOT - len(image)))
        self.image_size(0, len(image))
        self.log_path = os.path.join(work, name + ".log")
        self.process = None
        self.starts = 0
        self.start()

    def image_size(self, slot, size):
        with open(os.path.join(self.slots, "size%d" % slot), "w") as f:
            f.write("%d\n" % size)

    def start(self):
        self.log = open(self.log_path, "a")
        self.starts += 1
        self.log.write("--- start %d ---\n" % self.starts)
        self.log.flush()
        self.process = subprocess.Popen(self.arguments, stdout=self.log, stderr=subprocess.STDOUT)

    def stop(self):
        if self.process:
            if self.process.poll() is None:
                self.process.terminate()
            self.process.wait()
            self.process = None
            self.log.close()

    def restart(self):
        self.stop()
        self.start()

    def ended(self, seconds):
        """Whether the node ended by itself within `seconds`: a restart, or going back."""
        try:
            self.process.wait(timeout=seconds)
            return True
        except subprocess.TimeoutExpired:
            return False

    def lines(self):
        with open(self.log_path) as log:
            text = log.read()
        return text.split("--- start %d ---\n" % self.starts)[-1].splitlines()

    def said(self, start, seconds=30):
        """The first line of this start that begins with `start`."""
        deadline = time.time() + seconds
        while time.time() < deadline:
            for line in self.lines():
                if line.startswith(start):
                    return line
            time.sleep(0.3)
        raise RuntimeError("%s did not say %r; see %s" % (self.name, start, self.log_path))

    def address(self):
        return self.said("HOSTNODE update ").split()[2]

    def slot(self, index):
        with open(os.path.join(self.slots, "slot%d" % index), "rb") as f:
            return f.read()

    def boot(self):
        with open(os.path.join(self.slots, "boot")) as f:
            return [int(value) for value in f.read().split()]


def make_bundles(work, images):
    """A release key, and a bundle from each image to the next. Returns the public key and the bundles' paths."""
    key = bundle_tool.new_private_key()
    paths = []
    for index in range(1, len(images)):
        bundle = bundle_tool.make_bundle(key, BOARD, 4 + index, images[index], base=images[index - 1], label="test-%d" % index)
        path = os.path.join(work, "bundle-%d.rgfw" % index)
        with open(path, "wb") as f:
            f.write(bundle.to_bytes())
        paths.append(path)
    whole = bundle_tool.make_bundle(key, "another_board", 99, images[1], label="for another board")
    other = os.path.join(work, "bundle-other-board.rgfw")
    with open(other, "wb") as f:
        f.write(whole.to_bytes())
    return bundle_tool.public_bytes(key).hex(), paths, other


def update_id(path):
    with open(path, "rb") as f:
        return bundle_tool.Bundle.from_bytes(f.read()).update_id.hex()


def restarted(node, report, name, seconds=30):
    """The node ends by itself (a restart), and is started again."""
    ended = node.ended(seconds)
    report.check(name, ended, "the node ended by itself" if ended else "the node did not restart")
    node.restart()
    return ended


def gateway(binary, python, work, port, report):
    """A node with a backbone, updated from the backbone side."""
    lan_port, wan_port, far_port = port, port + 1, port + 2
    images = [generate(1, 60000)]
    images.append(changed(images[0], 10))
    images.append(changed(images[1], 20))
    public_key, bundles, other_board = make_bundles(work, images)
    agents = []
    node = None
    try:
        server = Agent(python, "server", config(True, often(tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port)), True), work)
        agents.append(server)
        phone = Agent(python, "phone", config(False, tcp_server("lan", lan_port)), work)
        agents.append(phone)
        if not server.wait("ready", 30) or not phone.wait("ready", 30):
            raise RuntimeError("the server or the phone did not start")
        updater = Updater(python, "updater", config(False, tcp_client("far", far_port)), work, os.path.join(work, "updater-storage"))
        agents.append(updater)
        stranger = Updater(python, "stranger", config(False, tcp_client("far", far_port)), work, os.path.join(work, "stranger-storage"))
        agents.append(stranger)
        updater_ready = updater.wait("ready", 60)
        stranger_ready = stranger.wait("ready", 60)
        if not updater_ready or not stranger_ready:
            raise RuntimeError("an updater did not start")

        # The node lists a second updater, whose announce it never hears.
        unheard = os.urandom(16).hex()
        node = Node(binary, work, "node", lan_port, wan_port, [updater_ready["address"], unheard], public_key, images[0])
        address = node.address()

        # The first answer waits for the node's announce to reach the updater,
        # and that for the announce's stamp.
        info = updater.call("info", 300, address=address)
        report.check("info", info["ok"] and info["board"] == BOARD and info["slot"] == 0 and info["image_size"] == len(images[0])
                     and info["hash_known"] and info["image_hash"] == hashlib.sha256(images[0]).digest()[:8].hex() and info["sequence"] == 0,
                     json.dumps({k: info.get(k) for k in ("board", "slot", "image_size", "image_hash", "sequence", "error")}))
        if not info["ok"]:
            return

        # Nobody but the listed updater is answered, whatever it sends.
        answer = stranger.call("raw", 10, address=address, kind="new", data="03")
        report.check("only-the-listed", answer["ok"] and not answer["replied"], "a stranger's status request: answered %s" % answer.get("replied"))
        answer = stranger.call("raw", 10, address=address, kind="forged", data="03", **{"as": updater_ready["address"]})
        report.check("forged", answer["ok"] and not answer["replied"], "a status request under the updater's address, signed by a stranger: answered %s" % answer.get("replied"))

        # Messages the node cannot check, under the address of the updater it
        # has never heard, wait for that updater's key: twenty seconds each,
        # eight of them in the queue. The listed updater's own do not wait
        # behind them.
        flood = stranger.call("raw", 2, address=address, kind="forged", data="03", count=10, **{"as": unheard})
        began = time.time()
        status = updater.call("status", 30, address=address)
        took = time.time() - began
        report.check("not-kept-out", flood["ok"] and not flood["replied"] and status["ok"] and took < 15,
                     "ten messages nobody can check, then the updater's status request: %s"
                     % ("answered in %.1f s" % took if status["ok"] else status.get("error")))

        # An updater left to choose (--delivery auto), and a node that takes no
        # link (firmware up to 2.0.5): after ten minutes of packets the updater
        # tries a link again, twice. Reticulum drops the path to the node after
        # each: the message that follows waits for the path, and arrives as its
        # first copy. And the seconds a link took not to come up are not the
        # node's time to answer: the updater's next wait stays as it was.
        if Updater.delivery == "auto" and updater.logged(work, "no link to it came up", 1):
            tries = [updater.call("status", 120, address=address, link_again=again) for again in (True, False)]
            said = open(os.path.join(work, updater.name, "updater.log")).read().count("no link to it came up")
            report.check("link-tried-again", said == 2 and all(t["ok"] and t["copies"] == 1 and t["next_wait"] < 10 for t in tries),
                         "said %d time(s); %s" % (said, "; ".join("%d copies, the next wait %.0f s" % (t["copies"], t["next_wait"])
                                                                   if t["ok"] else t.get("error", "?") for t in tries)))

        # A bundle for another board is refused.
        answer = updater.call("send", 60, address=address, bundle=other_board)
        report.check("another-board", not answer["ok"] and "another board" in answer.get("error", ""), answer.get("error", "taken"))

        # A transfer stopped after its first block, the node restarted, and
        # the rest sent with pieces lost on the way.
        answer = updater.call("send", 120, address=address, bundle=bundles[0], stop_after=1)
        report.check("stopped-half-way", answer["ok"] and answer["stopped"], "%s messages" % answer.get("messages"))
        node.restart()
        address = node.address()
        status = updater.call("status", 120, address=address)
        report.check("after-a-restart", status["ok"] and status["state"] == RECEIVING and status["progress"] >= 1
                     and status["update_id"] == update_id(bundles[0]), status.get("text", status.get("error")))
        answer = updater.call("send", 180, address=address, bundle=bundles[0], lose=0.2)
        report.check("sent", answer["ok"] and answer.get("state") == READY, "%s messages, %s lost on the way: %s"
                     % (answer.get("messages"), answer.get("lost"), answer.get("text", answer.get("error"))))
        report.check("image-built", node.slot(1)[:len(images[1])] == images[1], "the unused slot holds the new image")
        report.check("running-untouched", node.slot(0)[:len(images[0])] == images[0])
        if not answer["ok"]:
            return

        # Started, on trial, confirmed.
        node.image_size(1, len(images[1]))
        status = updater.call("activate", 60, address=address, bundle=bundles[0], trial=3)
        report.check("activated", status["ok"] and status["state"] == RESTARTING, status.get("text", status.get("error")))
        restarted(node, report, "restarts")
        report.check("new-slot", node.said("HOSTNODE update ").split()[3:] == ["slot", "1", "trial", "1"], node.said("HOSTNODE update "))
        status = updater.call("await_trial", 300, address=address, bundle=bundles[0])
        report.check("on-trial", status["ok"] and status["state"] == TRIAL and status["flags"] & FLAG_SELF_TEST and status["sequence"] == 5,
                     status.get("text", status.get("error")))
        status = updater.call("confirm", 60, address=address, bundle=bundles[0])
        report.check("confirmed", status["ok"] and status["state"] == IDLE and status["sequence"] == 5, status.get("text", status.get("error")))
        report.check("boot-record", node.boot() == [1, 0, 1, 0], "running, on trial, next, next on trial: %s" % node.boot())

        # A recorded activation, sent again, starts nothing: its ticket is used up.
        answer = updater.call("raw", 8, address=address, kind="new", data="04" + update_id(bundles[0]) + "0003", ticket=True)
        again = updater.call("raw", 8, address=address, kind="again")
        report.check("played-back", again["ok"] and again.get("status", {}).get("reason") == OLD_TICKET and not node.ended(1),
                     "an activation sent again: %s; the node kept running" % again.get("status", {}).get("text", "no answer"))

        # The old bundle no longer fits: not the image the node runs, and not newer.
        answer = updater.call("send", 60, address=address, bundle=bundles[0])
        report.check("old-update", not answer["ok"], answer.get("error", "taken"))

        # The next update. Its image restarts before anybody confirms it:
        # the node goes back, says so, and still has the update ready.
        answer = updater.call("send", 180, address=address, bundle=bundles[1])
        report.check("second-sent", answer["ok"] and answer.get("state") == READY, answer.get("text", answer.get("error")))
        node.image_size(0, len(images[2]))
        status = updater.call("activate", 60, address=address, bundle=bundles[1], trial=3)
        restarted(node, report, "second-restarts")
        status = updater.call("await_trial", 300, address=address, bundle=bundles[1])
        report.check("second-on-trial", status["ok"] and status["state"] == TRIAL, status.get("text", status.get("error")))
        node.image_size(1, len(images[1]))
        node.restart()                           # a crash on trial
        address = node.address()
        report.check("crash-on-trial", node.boot()[:2] == [1, 0], "the old slot runs again: %s" % node.boot())
        status = updater.call("status", 300, address=address)
        report.check("says-it-went-back", status["ok"] and status["flags"] & FLAG_FELL_BACK and status["sequence"] == 5
                     and status["state"] == READY, status.get("text", status.get("error")))

        # Started again, and this time nobody confirms: when the trial is
        # over the node goes back by itself.
        node.image_size(0, len(images[2]))
        status = updater.call("activate", 60, address=address, bundle=bundles[1], trial=1)
        restarted(node, report, "third-restarts")
        status = updater.call("await_trial", 300, address=address, bundle=bundles[1])
        report.check("third-on-trial", status["ok"] and status["state"] == TRIAL, status.get("text", status.get("error")))
        ended = node.ended(100)
        report.check("trial-runs-out", ended and node.lines()[-1].startswith("HOSTNODE fallback"),
                     "a minute on trial without a confirmation: %s" % (node.lines()[-1] if ended else "the node kept running"))
        node.image_size(1, len(images[1]))
        node.restart()
        address = node.address()
        status = updater.call("status", 300, address=address)
        report.check("went-back-again", status["ok"] and status["flags"] & FLAG_FELL_BACK and status["sequence"] == 5,
                     status.get("text", status.get("error")))

        # And once more, confirmed.
        node.image_size(0, len(images[2]))
        status = updater.call("activate", 60, address=address, bundle=bundles[1], trial=3)
        restarted(node, report, "fourth-restarts")
        status = updater.call("await_trial", 300, address=address, bundle=bundles[1])
        status = updater.call("confirm", 60, address=address, bundle=bundles[1])
        report.check("second-confirmed", status["ok"] and status["sequence"] == 6 and not status["flags"] & FLAG_FELL_BACK,
                     status.get("text", status.get("error")))
        report.check("second-image", node.slot(0)[:len(images[2])] == images[2] and node.boot()[:2] == [0, 0])
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


def lora_only(binary, python, work, port, report, announce="again"):
    """A node with LoRa only, updated through a node with a backbone. The updater starts
    before the nodes do, so its first announce is one the node does not hear. When that is
    its only one (--announce once), the node gets the updater's key and the way back by
    asking, and from those on the way who did hear it."""
    lan_a, lan_b, wan_port, far_port = port, port + 1, port + 2, port + 3
    images = [generate(2, 40000)]
    images.append(changed(images[0], 30))
    public_key, bundles, _ = make_bundles(work, images)
    agents = []
    nodes = []
    try:
        server = Agent(python, "server", config(True, often(tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port)), True), work)
        agents.append(server)
        # The air: a transport node both boards' LAN sides are on.
        air = Agent(python, "air", config(True, often(tcp_server("a", lan_a) + tcp_server("b", lan_b))), work)
        agents.append(air)
        if not server.wait("ready", 30) or not air.wait("ready", 30):
            raise RuntimeError("the server or the air did not start")
        updater = Updater(python, "updater", config(False, tcp_client("far", far_port)), work, os.path.join(work, "updater-storage"),
                          announce=announce)
        agents.append(updater)
        updater_ready = updater.wait("ready", 60)
        if not updater_ready:
            raise RuntimeError("the updater did not start")

        gateway_node = Node(binary, work, "node-a", lan_a, wan_port, [updater_ready["address"]], public_key, images[0])
        nodes.append(gateway_node)
        node = Node(binary, work, "node-b", lan_b, None, [updater_ready["address"]], public_key, images[0])
        nodes.append(node)
        address = node.address()

        info = updater.call("info", 400, address=address)
        report.check("info", info["ok"] and info["image_hash"] == hashlib.sha256(images[0]).digest()[:8].hex(),
                     json.dumps({k: info.get(k) for k in ("board", "slot", "image_size", "sequence", "error")}))
        if not info["ok"]:
            return
        answer = updater.call("send", 240, address=address, bundle=bundles[0], lose=0.1)
        report.check("sent", answer["ok"] and answer.get("state") == READY, "%s messages, %s lost on the way: %s"
                     % (answer.get("messages"), answer.get("lost"), answer.get("text", answer.get("error"))))
        report.check("image-built", node.slot(1)[:len(images[1])] == images[1])
        if not answer["ok"]:
            return
        node.image_size(1, len(images[1]))
        status = updater.call("activate", 60, address=address, bundle=bundles[0], trial=3)
        report.check("activated", status["ok"] and status["state"] == RESTARTING, status.get("text", status.get("error")))
        restarted(node, report, "restarts")
        status = updater.call("await_trial", 400, address=address, bundle=bundles[0])
        report.check("on-trial", status["ok"] and status["state"] == TRIAL and status["flags"] & FLAG_SELF_TEST,
                     status.get("text", status.get("error")))
        status = updater.call("confirm", 120, address=address, bundle=bundles[0])
        report.check("confirmed", status["ok"] and status["state"] == IDLE and status["sequence"] == 5, status.get("text", status.get("error")))
        if announce == "once":
            announces = updater.call("announces", 10)
            report.check("announced-once", announces.get("count") == 1, "the updater announced %s time(s)" % announces.get("count"))
    finally:
        for started in nodes:
            started.stop()
        for agent in agents:
            agent.stop()


def quiet_updater(binary, python, work, port, report):
    lora_only(binary, python, work, port, report, announce="once")


def one_run(binary, python, work, port, report):
    """A node with LoRa only, updated by one run of an updater that announced once: `update`,
    with the operator's go before each step."""
    lan_a, lan_b, wan_port, far_port = port, port + 1, port + 2, port + 3
    images = [generate(3, 40000)]
    images.append(changed(images[0], 40))
    public_key, bundles, _ = make_bundles(work, images)
    gates = os.path.join(work, "gates")
    os.makedirs(gates)
    agents = []
    nodes = []
    try:
        server = Agent(python, "server", config(True, often(tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port)), True), work)
        agents.append(server)
        air = Agent(python, "air", config(True, often(tcp_server("a", lan_a) + tcp_server("b", lan_b))), work)
        agents.append(air)
        if not server.wait("ready", 30) or not air.wait("ready", 30):
            raise RuntimeError("the server or the air did not start")
        updater = Updater(python, "updater", config(False, tcp_client("far", far_port)), work, os.path.join(work, "updater-storage"),
                          announce="once")
        agents.append(updater)
        updater_ready = updater.wait("ready", 60)
        if not updater_ready:
            raise RuntimeError("the updater did not start")

        # The hours it keeps to: 22-6 goes over midnight, 8-17 does not.
        day = 1796601600   # 2026-12-07 00:00 UTC
        night = updater.call("hours", 10, hours=[22, 6], times=[day + 21 * 3600 + 3599, day + 22 * 3600, day + 29 * 3600 + 3599, day + 30 * 3600])
        office = updater.call("hours", 10, hours=[8, 17], times=[day + 7 * 3600 + 3599, day + 8 * 3600, day + 16 * 3600 + 3599, day + 17 * 3600])
        report.check("hours", night.get("sends") == [False, True, True, False] and office.get("sends") == [False, True, True, False],
                     "22-6: %s, 8-17: %s" % (night.get("sends"), office.get("sends")))

        gateway_node = Node(binary, work, "node-a", lan_a, wan_port, [updater_ready["address"]], public_key, images[0])
        nodes.append(gateway_node)
        node = Node(binary, work, "node-b", lan_b, None, [updater_ready["address"]], public_key, images[0])
        nodes.append(node)
        address = node.address()

        def go(name):
            open(os.path.join(gates, name), "w").close()

        def taken():
            return sum(1 for line in node.lines() if "[Update]" in line and "Taking firmware updates" not in line)

        begun = updater.begin("update", 600, address=address, bundle=bundles[0], trial=3, gates=gates)
        waits = updater.logged(work, "waiting for the go to ask")
        time.sleep(3)
        report.check("waits-to-ask", waits and not updater.logged(work, "the node answers", 1), "the updater's log")
        go("ask")
        answered = updater.logged(work, "the node answers", 420)
        waits = updater.logged(work, "waiting for the go to send", 10)
        time.sleep(3)
        report.check("waits-to-send", answered and waits and not updater.logged(work, "offering update", 1), "the updater's log")
        go("send")
        waits = updater.logged(work, "waiting for the go to activate", 240)
        report.check("image-built", waits and node.slot(1)[:len(images[1])] == images[1])
        time.sleep(3)
        report.check("waits-to-activate", waits and not updater.logged(work, "restarting", 1) and not node.ended(1), "the node runs on")
        node.image_size(1, len(images[1]))
        go("activate")
        restarted(node, report, "restarts")
        status = updater.result(begun, 600)
        report.check("confirmed", status["ok"] and status["state"] == IDLE and status["sequence"] == 5, status.get("text", status.get("error")))
        announces = updater.call("announces", 10)
        report.check("announced-once", announces.get("count") == 1, "the updater announced %s time(s)" % announces.get("count"))
    finally:
        for started in nodes:
            started.stop()
        for agent in agents:
            agent.stop()


def settings(binary, python, work, port, report):
    """A node's settings read and changed by its updater, and a restart (NodeSettings.h)."""
    lan_port, wan_port, far_port = port, port + 1, port + 2
    images = [generate(1, 60000)]
    images.append(changed(images[0], 10))
    public_key, bundles, _ = make_bundles(work, images)
    agents = []
    node = None
    try:
        server = Agent(python, "server", config(True, often(tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port)), True), work)
        agents.append(server)
        phone = Agent(python, "phone", config(False, tcp_server("lan", lan_port)), work)
        agents.append(phone)
        if not server.wait("ready", 30) or not phone.wait("ready", 30):
            raise RuntimeError("the server or the phone did not start")
        updater = Updater(python, "updater", config(False, tcp_client("far", far_port)), work, os.path.join(work, "updater-storage"))
        agents.append(updater)
        stranger = Updater(python, "stranger", config(False, tcp_client("far", far_port)), work, os.path.join(work, "stranger-storage"))
        agents.append(stranger)
        updater_ready = updater.wait("ready", 60)
        stranger_ready = stranger.wait("ready", 60)
        if not updater_ready or not stranger_ready:
            raise RuntimeError("an updater did not start")

        node = Node(binary, work, "node", lan_port, wan_port, [updater_ready["address"]], public_key, images[0])
        address = node.address()

        def name_running():
            return node.said("HOSTNODE settings ").split(" name ", 1)[1]

        # Reading.
        names = ["name", "bluetooth", "wifi_password", "ifac_passphrase", "ethernet", "lora_bandwidth_hz", "transit_limit_1h_percent",
                 "telemetry_requester0", "advert_latitude"]
        got = updater.call("settings", 300, address=address, names=names)
        report.check("read", got["ok"] and got["values"] == {
            "name": "host node", "bluetooth": "off", "wifi_password": "set (not shown)", "ifac_passphrase": "not set",
            "ethernet": "not on this node", "lora_bandwidth_hz": "125000", "transit_limit_1h_percent": "0.0",
            "telemetry_requester0": "none", "advert_latitude": "0.000000"}, json.dumps(got.get("values", got.get("error"))))
        everything = [row[1] for row in rgnode_update.SETTINGS_TABLE]
        got = updater.call("settings", 120, address=address, names=everything)
        report.check("read-all", got["ok"] and len(got["values"]) == len(everything),
                     "%s settings in several answers" % len(got.get("values", [])) if got["ok"] else got.get("error"))
        answer = stranger.call("raw", address=address, data="0801")
        report.check("only-the-listed", answer["ok"] and not answer["replied"], "a stranger's request for a setting: answered %s" % answer.get("replied"))

        # A change, confirmed.
        change = [["name", "terrace"], ["bluetooth", "on"], ["transit_limit_1h_percent", "9.5"], ["wifi_password", "a new password"],
                  ["telemetry_requester0", "ab" * 16], ["advert_latitude", "-45.123456"], ["lora_announces", "1"]]
        status = updater.call("set", address=address, values=change)
        report.check("change-taken", status["ok"] and status["state"] == SETTINGS_RESTARTING, status.get("text", status.get("error")))
        change_id = status.get("change_id", "00000000")
        restarted(node, report, "restarted-with-it")
        report.check("runs-with-it", name_running() == "terrace" and " phase 2 " in node.said("HOSTNODE settings "), node.said("HOSTNODE settings "))
        status = updater.call("await_settings", 120, address=address, change_id=change_id)
        report.check("on-trial", status["ok"] and status["state"] == SETTINGS_TRIAL and status["update_id"] == change_id and status["progress"] == 60,
                     status.get("text", status.get("error")))
        offer = updater.call("raw", address=address, data="04" + "00000000" + "0000", ticket=True)
        report.check("no-update-meanwhile", offer["ok"] and offer.get("status", {}).get("reason") == BUSY and offer["status"]["state"] == SETTINGS_TRIAL,
                     "an activation during the trial: %s" % offer.get("status", {}).get("text"))
        status = updater.call("confirm_settings", address=address, change_id=change_id)
        report.check("confirmed", status["ok"] and status["state"] == IDLE and not status["flags"] & FLAG_SETTINGS_REVERTED,
                     status.get("text", status.get("error")))
        got = updater.call("settings", address=address, names=[name for name, _ in change])
        report.check("read-back", got["ok"] and got["values"] == {
            "name": "terrace", "bluetooth": "on", "transit_limit_1h_percent": "9.5", "wifi_password": "set (not shown)",
            "telemetry_requester0": "ab" * 16, "advert_latitude": "-45.123456", "lora_announces": "1"}, json.dumps(got.get("values", got.get("error"))))
        node.restart()
        report.check("stays", name_running() == "terrace" and " phase 0 " in node.said("HOSTNODE settings "), node.said("HOSTNODE settings "))

        # What is not taken. (A status first: the node drew a new ticket as it started.)
        updater.call("status", 120, address=address)
        status = updater.call("raw", address=address, data="09" + "0000" + "3201" + "63", ticket=True)
        report.check("bad-value", status["ok"] and status.get("status", {}).get("reason") == BAD_SETTING and status["status"]["progress"] == 0x32
                     and not node.ended(1), status.get("status", {}).get("text"))
        status = updater.call("raw", address=address, data="09" + "0000" + "0501" + "01", ticket=True)
        report.check("not-on-this-board", status["ok"] and status.get("status", {}).get("reason") == BAD_SETTING and status["status"]["progress"] == 0x05,
                     status.get("status", {}).get("text"))
        updater.call("status", address=address)
        taken = updater.call("raw", address=address, data="0c", ticket=True, kind="new")
        report.check("reboot", taken["ok"] and taken.get("status", {}).get("state") == RESTARTING, taken.get("status", {}).get("text"))
        restarted(node, report, "reboot-restarts")
        updater.call("status", 120, address=address)
        again = updater.call("raw", address=address, kind="again")
        report.check("played-back", again["ok"] and again.get("status", {}).get("reason") == OLD_TICKET and not node.ended(8),
                     "the recorded restart command, sent again: %s" % again.get("status", {}).get("text"))
        report.check("nothing-changed", name_running() == "terrace", node.said("HOSTNODE settings "))

        # A change that is not confirmed: the node restarts during its trial.
        status = updater.call("set", address=address, values=[["name", "cut off"], ["lora_spreading_factor", "11"]])
        report.check("second-change", status["ok"] and status["state"] == SETTINGS_RESTARTING, status.get("text", status.get("error")))
        change_id = status.get("change_id", "00000000")
        restarted(node, report, "second-restarted")
        report.check("second-runs", name_running() == "cut off", node.said("HOSTNODE settings "))
        node.said("HOSTNODE update ")
        node.restart()              # the power goes, or it crashes with the new values
        restarted(node, report, "restart-during-trial", 15)
        report.check("old-values-back", name_running() == "terrace" and " phase 3 " in node.said("HOSTNODE settings "), node.said("HOSTNODE settings "))
        status = updater.call("status", 120, address=address)
        report.check("says-it-was-undone", status["ok"] and status["state"] == IDLE and status["flags"] & FLAG_SETTINGS_REVERTED,
                     status.get("text", status.get("error")))

        # Cancelled.
        status = updater.call("set", address=address, values=[["name", "third"]])
        change_id = status.get("change_id", "00000000")
        restarted(node, report, "third-restarted")
        status = updater.call("await_settings", 120, address=address, change_id=change_id)
        report.check("third-on-trial", status["ok"] and status["state"] == SETTINGS_TRIAL, status.get("text", status.get("error")))
        status = updater.call("cancel_settings", address=address, change_id=change_id)
        report.check("cancelled", status["ok"] and status["state"] == RESTARTING and status["flags"] & FLAG_SETTINGS_REVERTED,
                     status.get("text", status.get("error")))
        restarted(node, report, "cancel-restarts")
        report.check("cancel-old-values", name_running() == "terrace", node.said("HOSTNODE settings "))

        # Not confirmed in time: the trial runs out (one minute in this build).
        status = updater.call("set", address=address, values=[["name", "fourth"]], trial=1)
        change_id = status.get("change_id", "00000000")
        restarted(node, report, "fourth-restarted")
        report.check("fourth-runs", name_running() == "fourth", node.said("HOSTNODE settings "))
        ended = node.ended(90)
        report.check("trial-runs-out", ended and node.lines()[-1].startswith("HOSTNODE restart"), "ended by itself: %s" % ended)
        node.restart()
        report.check("ran-out-old-values", name_running() == "terrace" and " phase 3 " in node.said("HOSTNODE settings "), node.said("HOSTNODE settings "))

        # An update still goes through afterwards.
        answer = updater.call("send", 300, address=address, bundle=bundles[0])
        report.check("update-after", answer["ok"] and answer.get("state") == READY, answer.get("text", answer.get("error")))
    finally:
        if node:
            node.stop()
        for agent in agents:
            agent.stop()


RUNS = [
    ("gateway", "a node with a backbone, updated from the backbone", gateway),
    ("lora-only", "a node with LoRa only, updated through a node with a backbone", lora_only),
    ("settings", "a node's settings read and changed by its updater, and a restart", settings),
    ("quiet", "a node with LoRa only, updated by an updater that announced once, before the node was there", quiet_updater),
    ("one-run", "a node with LoRa only, updated in one run of the updater, with a go before each step", one_run),
]


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--node", required=True, help="host_node, built with -DFWUPDATE_TRIAL_MINUTES_MIN=1")
    parser.add_argument("--python", default=sys.executable, help="a Python with rns 1.6.1, lxmf 1.3.1, cryptography and detools")
    parser.add_argument("--only", help="runs to do, comma-separated: gateway, lora-only, settings, quiet, one-run (default: all)")
    parser.add_argument("--delivery", choices=("packet", "link", "auto"), default="packet",
                        help="how the updaters send, as rgnode_update.py's --delivery (default packet)")
    parser.add_argument("--base-port", type=int, default=4610)
    args = parser.parse_args()

    only = [name.strip() for name in args.only.split(",")] if args.only else None
    Updater.delivery = args.delivery
    work_root = tempfile.mkdtemp(prefix="rgnode-update-")
    print("logs in %s; the updaters send by %s" % (work_root, args.delivery), flush=True)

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
