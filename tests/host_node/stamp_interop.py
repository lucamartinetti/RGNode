#!/usr/bin/env python3
"""Network stamps between RGNode's transport and Python Reticulum, on a host.

    phone --- host_node --- server --- remote
        LAN side       backbone

host_node is RGNode's transport built for the host (host_node.cpp); the
other three are Python Reticulum instances (stamp_agent.py). The server is a
transport node, and in most scenarios it and the remote require stamps, as
Reticulum 1.6.2 does by default. Each scenario looks at four things:

    phone-path         the phone finds a path to the remote's announced destination
    phone-path-silent  the phone finds a path to a destination the remote never announced
    phone-announce     the server learns of the phone from the phone's announce
    node-announce      the server learns of the node's probe destination from the node's announce

and says whether each came out as that scenario should have it (CONTRACT_TESTS.md,
"Network stamps, on a host"). run.sh builds the nodes and calls this.

    stamp_interop.py --nodes DIR [--python PY] [--old-python PY] [--only NAME,...]

DIR holds the builds: plain/host_node (as built: requires stamps),
lenient/host_node (does not), off/host_node (no stamping), busy/host_node
(an announce stamp it never finds), and before/host_node if a tree from
before the change was built. --python needs rns 1.6.1 or later; --old-python,
for a phone on Reticulum from before 1.6, an earlier rns. Where a scenario
has the others not require stamps, they are told not to (stamp_agent.py
--lenient): Reticulum 1.6.2 requires them unless told.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))

CHECKS = ("phone-path", "phone-path-silent", "phone-announce", "node-announce")

# name, node build, the server and the remote require stamps, the phone, and
# what should come out for the four checks.
SCENARIOS = [
    # The tree before the change: a path request loses its stamp in the
    # node, so no path is found even by a phone that stamps.
    ("before, phone on 1.6",              "before",  True,  "new",      (False, False, True,  False)),
    ("before, phone without stamps",      "before",  True,  "unstamped", (False, False, False, False)),
    ("before, nobody requires stamps",    "before",  False, "old",      (True,  True,  True,  True)),
    # As built, the node requires stamps, as Reticulum 1.6.2 does: a stamp
    # passes through; a path request or an announce without one goes no
    # further than the node.
    ("phone on 1.6",                      "plain",   True,  "new",      (True,  True,  True,  True)),
    ("phone without stamps",              "plain",   True,  "unstamped", (False, False, False, True)),
    ("phone on Reticulum before 1.6",     "plain",   True,  "old",      (False, False, False, True)),
    ("node requires stamps, phone on 1.6",          "plain", False, "new",      (True,  True,  True,  True)),
    ("node requires stamps, phone without stamps",  "plain", False, "unstamped", (False, False, False, True)),
    # Built not to require them (RNS_REQUIRE_STAMPS=0, the ways of 1.6.1):
    # the node stamps for a phone that does not. An announce the phone did
    # not stamp is beyond the node's help.
    ("not required, phone without stamps",          "lenient", True,  "unstamped", (True, True, False, True)),
    ("not required, phone before 1.6",              "lenient", True,  "old",       (True, True, False, True)),
    # Where nobody requires stamps, everything works as it did.
    ("nobody requires stamps, phone on 1.6",        "lenient", False, "new", (True, True, True, True)),
    ("nobody requires stamps, phone before 1.6",    "lenient", False, "old", (True, True, True, True)),
    # Stamping turned off in the build: stamps still pass through.
    ("stamping off, phone on 1.6",        "off",     True,  "new",      (True,  True,  True,  False)),
    ("stamping off, phone without stamps", "off",    True,  "unstamped", (False, False, False, False)),
    # A path request's stamp does not wait for an announce stamp in the making.
    ("busy with an announce stamp",       "busy",    True,  "unstamped", (True,  True,  False, False)),
]


class Agent:
    """A stamp_agent.py process (or another script that speaks as it does): commands in, events out."""

    def __init__(self, python, name, config, work, extra=(), script="stamp_agent.py"):
        config_path = os.path.join(work, name + ".config")
        with open(config_path, "w") as f:
            f.write(config)
        self.name = name
        self.process = subprocess.Popen(
            [python, os.path.join(HERE, script), "--name", name, "--config", config_path,
             "--workdir", os.path.join(work, name), *extra],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
        self.events = []
        self.condition = threading.Condition()
        threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        for line in self.process.stdout:
            try:
                event = json.loads(line)
            except ValueError:
                continue
            with self.condition:
                self.events.append(event)
                self.condition.notify_all()

    def wait(self, kind, seconds, **match):
        deadline = time.time() + seconds
        with self.condition:
            while True:
                for event in self.events:
                    if event.get("event") == kind and all(event.get(k) == v for k, v in match.items()):
                        self.events.remove(event)
                        return event
                left = deadline - time.time()
                if left <= 0:
                    return None
                self.condition.wait(left)

    def ask(self, cmd, seconds=30, **params):
        self.process.stdin.write(json.dumps(dict(params, cmd=cmd)) + "\n")
        self.process.stdin.flush()
        return self.wait(cmd, seconds, dest=params["dest"]) if "dest" in params else None

    def knows(self, dest):
        answer = self.ask("has_path", dest=dest)
        return bool(answer and answer["found"])

    def stop(self):
        try:
            self.process.stdin.write('{"cmd": "quit"}\n')
            self.process.stdin.flush()
            self.process.wait(timeout=5)
        except Exception:
            self.process.kill()


def config(transport, interfaces, require_stamps=False):
    stamps = "[stamps]\n  enforce_stamps = yes\n" if require_stamps else ""
    return ("[reticulum]\n  enable_transport = {}\n  share_instance = No\n  panic_on_interface_error = No\n"
            "[logging]\n  loglevel = 7\n{}[interfaces]\n{}").format("Yes" if transport else "No", stamps, interfaces)


def tcp_server(name, port, mode="full"):
    return ("  [[{n}]]\n    type = TCPServerInterface\n    enabled = yes\n    ingress_control = No\n"
            "    mode = {m}\n    listen_ip = 127.0.0.1\n    listen_port = {p}\n").format(n=name, p=port, m=mode)


def tcp_client(name, port):
    return ("  [[{n}]]\n    type = TCPClientInterface\n    enabled = yes\n    ingress_control = No\n"
            "    target_host = 127.0.0.1\n    target_port = {p}\n").format(n=name, p=port)


def wait_until(condition, seconds, every=1.0):
    deadline = time.time() + seconds
    while True:
        if condition():
            return True
        if time.time() >= deadline:
            return False
        time.sleep(every)


def run_scenario(node, python, phone_python, phone_stamps, require_stamps, expected, work, port):
    """Returns {check: (came out, detail)}."""
    lan_port, wan_port, far_port = port, port + 1, port + 2
    seen = {}
    agents = []
    node_process = None
    node_log = open(os.path.join(work, "node.log"), "w+")
    try:
        # The listener the node's backbone connects to is a gateway, as a
        # home server's is for its clients: it looks further for paths it
        # does not know.
        lenient = () if require_stamps else ("--lenient",)
        server = Agent(python, "server", config(True, tcp_server("backbone", wan_port, "gateway") + tcp_server("far", far_port), require_stamps), work,
                       extra=lenient)
        agents.append(server)
        if not server.wait("ready", 30):
            raise RuntimeError("the server did not start")
        remote = Agent(python, "remote", config(False, tcp_client("far", far_port), require_stamps), work,
                       extra=("--stamp-silent",) + lenient)
        agents.append(remote)
        phone = Agent(phone_python, "phone", config(False, tcp_server("lan", lan_port)), work, (() if phone_stamps else ("--no-stamps",)) + lenient)
        agents.append(phone)
        remote_ready = remote.wait("ready", 240)   # it makes its silent destination's stamp first
        phone_ready = phone.wait("ready", 30)
        if not remote_ready or not phone_ready:
            raise RuntimeError("the remote or the phone did not start")

        keep = os.path.join(work, "kept")
        os.makedirs(keep)
        node_process = subprocess.Popen([node, "--lan", "127.0.0.1:%d" % lan_port, "--wan", "127.0.0.1:%d" % wan_port, "--keep", keep],
                                        stdout=node_log, stderr=subprocess.STDOUT)
        time.sleep(2)

        # The remote announces (having made its stamp, which takes Python a
        # while). The server passes the announce to the node's backbone
        # link, where the firewall keeps it from the LAN side.
        remote.ask("announce")
        if not wait_until(lambda: server.knows(remote_ready["dest"]), 240):
            raise RuntimeError("the server never heard the remote's announce")
        # The server sends a new announce on once more a few seconds later.
        # That must not be what gives the phone its path.
        time.sleep(12)

        for check, dest in (("phone-path", remote_ready["dest"]), ("phone-path-silent", remote_ready["silent"])):
            found = phone.ask("path", 60, dest=dest, timeout=30)
            ok = bool(found and found["found"])
            seen[check] = (ok, "%.1f s" % found["seconds"] if ok else "")

        # Making a stamp for an announce takes Python some seconds, more on a
        # busy machine; an announce without one goes at once.
        phone.ask("announce")
        heard = wait_until(lambda: server.knows(phone_ready["dest"]), 240 if expected["phone-announce"] else 20)
        seen["phone-announce"] = (heard, "")

        # The node announced its probe destination as it started, and does
        # so again when it has a stamp.
        node_log.flush()
        node_log.seek(0)
        probe = None
        for line in node_log.read().splitlines():
            if line.startswith("HOSTNODE identity"):
                probe = line.split()[4]
        if probe is None:
            raise RuntimeError("the node did not start; see %s" % node_log.name)
        accepted = wait_until(lambda: server.knows(probe), 240 if expected["node-announce"] else 20, every=2.0)
        value = server.ask("value", dest=probe) if accepted else None
        seen["node-announce"] = (accepted, "stamp value %.2f" % value["value"] if value and value["value"] else "")
    finally:
        if node_process:
            node_process.terminate()
            node_process.wait()
        for agent in agents:
            agent.stop()
        node_log.close()
    return seen


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--nodes", required=True, help="the directory run.sh built the nodes in")
    parser.add_argument("--python", default=sys.executable, help="a Python with rns 1.6.1 or later")
    parser.add_argument("--old-python", help="a Python with rns from before 1.6, for the scenarios with such a phone")
    parser.add_argument("--only", help="scenario names to run, comma-separated (default: all that can run)")
    parser.add_argument("--base-port", type=int, default=4310)
    args = parser.parse_args()

    only = [name.strip() for name in args.only.split(",")] if args.only else None
    work_root = tempfile.mkdtemp(prefix="rgnode-stamps-")
    print("logs in %s" % work_root, flush=True)

    ran = 0
    wrong = 0
    port = args.base_port
    for name, build, require_stamps, phone, expected in SCENARIOS:
        if only and name not in only:
            continue
        node = os.path.join(args.nodes, build, "host_node")
        if not os.path.exists(node):
            print("\n%s: skipped, no %s build" % (name, build), flush=True)
            continue
        if phone == "old" and not args.old_python:
            print("\n%s: skipped, no --old-python" % name, flush=True)
            continue
        work = os.path.join(work_root, name.replace(" ", "-").replace(",", ""))
        os.makedirs(work)
        port += 10
        print("\n%s  (%s build; the server and the remote %s stamps)" % (name, build, "require" if require_stamps else "do not require"), flush=True)
        expected = dict(zip(CHECKS, expected))
        try:
            seen = run_scenario(node, args.python, args.old_python if phone == "old" else args.python,
                                phone == "new", require_stamps, expected, work, port)
        except RuntimeError as error:
            print("  FAIL  could not run: %s" % error, flush=True)
            wrong += 1
            ran += 1
            continue
        ran += 1
        for check in CHECKS:
            came_out, detail = seen[check]
            as_expected = came_out == expected[check]
            wrong += 0 if as_expected else 1
            print("  %-4s  %-18s %-3s %s%s" % ("ok" if as_expected else "FAIL", check, "yes" if came_out else "no", detail,
                                              "" if as_expected else "  (should be %s)" % ("yes" if expected[check] else "no")), flush=True)

    print("\n%d scenarios, %d checks not as they should be" % (ran, wrong))
    sys.exit(1 if wrong or not ran else 0)


if __name__ == "__main__":
    main()
