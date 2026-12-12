#!/usr/bin/env python3
"""A firmware updater for the update interop run (update_interop.py).

Starts Reticulum on the config file it is given, and on it the updater of
tools/rgnode_update.py, with its identity kept in --storage. Takes JSON
commands on stdin, one per line, and answers each with a JSON event that
carries the command's `id`.

Commands (address: the node's LXMF address; bundle: a bundle file):
    info {address}
    status {address}
    send {address, bundle, lose, stop_after}
                        send the bundle as `rgnode_update.py send` does.
                        lose: the share of data pieces dropped on the way;
                        stop_after: give up after that many blocks
    activate {address, bundle, trial}
    await_trial {address, bundle}
    confirm {address, bundle}
    cancel {address, bundle}
    raw {address, kind, data, as, ticket, count}
                        one message in a packet of its own, and whether an
                        answer came. With `ticket`, the node's ticket is put
                        after `data`. kind is
                          "new"     a message with `data` (hex) as its custom data
                          "again"   the last "new" message, once more
                          "forged"  one that says it is from the address `as`,
                                    signed by this updater; `count` of them,
                                    each a message of its own (1)
    announce
    quit
Every command takes `timeout`, in seconds. Events carry `ok`, and `error`
when it is false.

Needs rns 1.6.1 and lxmf 1.3.1, or later.
"""
import argparse
import json
import os
import random
import shutil
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))

import RNS
from RNS.vendor import umsgpack

import rgnode_bundle
import rgnode_update


def emit(**event):
    event.setdefault("t", round(time.time(), 3))
    sys.stdout.write(json.dumps(event) + "\n")
    sys.stdout.flush()


class Stop(Exception):
    pass


class TestUpdater(rgnode_update.Updater):
    """The updater, with a way to lose data pieces before they are sent."""
    lose = 0.0
    lost = 0

    def slow_down(self, progress):
        # The pieces lost here are lost on purpose, not by a node that cannot keep up.
        pass

    def send(self, node, data, link=False):
        if data[0] & 0x7F == rgnode_update.DATA and random.random() < self.lose:
            self.sent += 1
            self.lost += 1
            return None
        return super().send(node, data, link)


def status_fields(status):
    return dict(state=status.state, reason=status.reason, flags=status.flags, sequence=status.sequence,
                update_id=status.update_id.hex(), progress=status.progress,
                pieces=status.pieces, ticket=status.ticket, text=str(status))


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--config", required=True, help="a Reticulum config file")
    parser.add_argument("--workdir", required=True, help="this instance's Reticulum directory; its log goes there")
    parser.add_argument("--storage", required=True, help="where the updater keeps its identity")
    parser.add_argument("--announce", choices=("again", "once", "never"), default="again", help="as the updater's --announce")
    parser.add_argument("--delivery", choices=rgnode_update.DELIVERIES, default="packet", help="as the updater's --delivery")
    args = parser.parse_args()

    random.seed(20261129)
    os.makedirs(args.workdir, exist_ok=True)
    shutil.copy(args.config, os.path.join(args.workdir, "config"))
    reticulum = RNS.Reticulum(args.workdir, loglevel=RNS.LOG_EXTREME, logdest=RNS.LOG_FILE)
    log = open(os.path.join(args.workdir, "updater.log"), "a")

    def write_log(text):
        log.write("%.3f %s\n" % (time.time(), text))
        log.flush()

    updater = TestUpdater(args.storage, name=args.name, reticulum=reticulum, log=write_log)
    # A test does not wait as long as an operator's night does.
    updater.gap = 0.02
    updater.answer_wait = 6
    updater.ask_again_after = (6, 6, 10, 10, 20)
    updater.announcing = args.announce
    updater.delivery = args.delivery
    time.sleep(1.5)  # the interfaces coming up
    if updater.announcing != "never":
        updater.announce()
    emit(event="ready", name=args.name, address=updater.address.hex())

    last = {}

    def bundle_of(command):
        return rgnode_bundle.Bundle.from_bytes(open(command["bundle"], "rb").read())

    def raw(command, address):
        timeout = command.get("timeout", 12)
        node = updater._node(address, timeout)
        kind = command.get("kind", "new")
        if kind == "again":
            content = last["content"]
        else:
            data = bytes.fromhex(command["data"])
            if command.get("ticket"):
                data += updater.ticket(address).to_bytes(4, "big")
            if kind == "forged":
                def forged(timestamp):
                    packed = umsgpack.packb([timestamp, b"", b"", {rgnode_update.FIELD_CUSTOM_TYPE: rgnode_update.CUSTOM_TYPE,
                                                                   rgnode_update.FIELD_CUSTOM_DATA: data}])
                    source = bytes.fromhex(command["as"])
                    hashed = address + source + packed
                    return source + updater.identity.sign(hashed + RNS.Identity.full_hash(hashed)) + packed
                timestamp = time.time()
                for more in range(1, command.get("count", 1)):
                    updater.send_raw(node, forged(timestamp - more))
                content = forged(timestamp)
            else:
                content = updater.message(node, data)
                last["content"] = content
        since = time.time()
        receipt = updater.send_raw(node, content)
        if receipt:
            receipt.set_timeout(timeout)
        answer = updater.wait_answer(address, since, timeout)
        time.sleep(0.5)
        proved = bool(receipt) and receipt.get_status() == RNS.PacketReceipt.DELIVERED
        return dict(replied=answer is not None, proved=proved, **({"status": status_fields(answer)} if answer else {}))

    def run(command):
        cmd = command["cmd"]
        address = bytes.fromhex(command["address"])
        updater.patience = command.get("timeout", 60)
        if cmd == "info":
            info = updater.info(address)
            return dict(board=info.board, slot=info.slot, image_size=info.image_size, image_hash=info.image_hash.hex(),
                        hash_known=info.hash_known, sequence=info.sequence)
        if cmd == "status":
            if command.get("link_again"):
                # The ten minutes after which a node that took no link is tried
                # again are over. And this instance asks for the node's path
                # while the link is on its way: Reticulum, which drops the path
                # after a link that did not come up, then does not ask for it
                # again by itself (it asks once in 20 seconds).
                updater.links[address]["packets_until"] = 0
                threading.Timer(8, RNS.Transport.request_path, (address,)).start()
            return dict(status_fields(updater.status(address)), copies=updater.copies, next_wait=updater.first_wait())
        if cmd == "raw":
            return raw(command, address)
        # Settings and a restart.
        if cmd == "settings":
            names = command["names"]
            got = updater.settings(address, [rgnode_update.setting_named(name)[0] for name in names])
            return dict(values={name: rgnode_update.decode_setting(rgnode_update.setting_named(name)[0],
                                                                    got.get(rgnode_update.setting_named(name)[0])) for name in names})
        if cmd == "set":
            values = b"".join(rgnode_update.encode_setting(name, text) for name, text in command["values"])
            change_id, status = updater.set_settings(address, values, command.get("trial", 0))
            return dict(status_fields(status), change_id=change_id.hex())
        if cmd == "await_settings":
            return status_fields(updater.await_settings_trial(address, bytes.fromhex(command["change_id"]), patience=command.get("timeout", 60)))
        if cmd == "confirm_settings":
            return status_fields(updater.confirm_settings(address, bytes.fromhex(command["change_id"])))
        if cmd == "cancel_settings":
            return status_fields(updater.cancel_settings(address, bytes.fromhex(command["change_id"])))
        if cmd == "reboot":
            return dict(text=updater.reboot(address))
        bundle = bundle_of(command)
        if cmd == "send":
            updater.lose = command.get("lose", 0.0)
            updater.lost = 0
            sent_before = updater.sent
            stop_after = command.get("stop_after")
            blocks = [0]

            def progress(text):
                write_log(text)
                if text.startswith("block "):
                    blocks[0] += 1
                    if stop_after is not None and blocks[0] > stop_after:
                        raise Stop()
            try:
                status = updater.send_bundle(address, bundle, progress=progress)
                return dict(status_fields(status), messages=updater.sent - sent_before, lost=updater.lost, stopped=False)
            except Stop:
                return dict(messages=updater.sent - sent_before, lost=updater.lost, stopped=True)
            finally:
                updater.lose = 0.0
        if cmd == "update":
            return status_fields(updater.update(address, bundle, command.get("trial", 0), gates=command.get("gates"), progress=write_log))
        if cmd == "activate":
            return status_fields(updater.activate(address, bundle, command.get("trial", 0)))
        if cmd == "await_trial":
            return status_fields(updater.await_trial(address, bundle, patience=command.get("timeout", 60)))
        if cmd == "confirm":
            return status_fields(updater.confirm(address, bundle))
        if cmd == "cancel":
            return status_fields(updater.cancel(address, bundle))
        raise rgnode_update.UpdateError("no such command: %s" % cmd)

    for line in sys.stdin:
        try:
            command = json.loads(line)
        except ValueError:
            continue
        cmd = command.get("cmd")
        if cmd == "quit":
            break
        if cmd == "announce":
            updater.announce()
            emit(event="announce", id=command.get("id"), ok=True)
            continue
        if cmd == "announces":
            emit(event="announces", id=command.get("id"), ok=True, count=updater.announces)
            continue
        if cmd == "hours":
            # Whether the updater would send at each of these times, with --hours as given.
            updater.hours = tuple(command["hours"])
            emit(event="hours", id=command.get("id"), ok=True, sends=[updater.in_hours(at) for at in command["times"]])
            updater.hours = None
            continue
        try:
            emit(event=cmd, id=command.get("id"), ok=True, **run(command))
        except (rgnode_update.UpdateError, rgnode_bundle.BundleError, OSError, KeyError) as error:
            emit(event=cmd, id=command.get("id"), ok=False, error=str(error))
    emit(event="bye")
    os._exit(0)


if __name__ == "__main__":
    main()
