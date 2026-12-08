#!/usr/bin/env python3
"""Other people's traffic for the interop runs: a station that announces
destinations nobody asked about, as a busy channel is full of.

    chatter_agent.py --name NAME --config FILE --workdir DIR

Commands (JSON on stdin):
    chatter {count}     announce `count` new destinations, a few a second
    quit
Events: ready; chatter {count}.
"""
import argparse
import json
import os
import shutil
import sys
import time

import RNS


def emit(**event):
    sys.stdout.write(json.dumps(event) + "\n")
    sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--name", required=True)
    parser.add_argument("--config", required=True, help="a Reticulum config file")
    parser.add_argument("--workdir", required=True, help="this instance's Reticulum directory; its log goes there")
    args = parser.parse_args()

    os.makedirs(args.workdir, exist_ok=True)
    shutil.copy(args.config, os.path.join(args.workdir, "config"))
    RNS.Reticulum(args.workdir, loglevel=RNS.LOG_DEBUG, logdest=RNS.LOG_FILE)
    time.sleep(1.5)  # the interfaces coming up
    emit(event="ready", name=args.name)

    made = []   # kept: a destination that is let go is deregistered
    for line in sys.stdin:
        try:
            command = json.loads(line)
        except ValueError:
            continue
        if command.get("cmd") == "chatter":
            for _ in range(command["count"]):
                destination = RNS.Destination(RNS.Identity(), RNS.Destination.IN, RNS.Destination.SINGLE, "chatter", "station")
                made.append(destination)
                destination.announce()
                time.sleep(0.25)
            emit(event="chatter", count=command["count"])
        elif command.get("cmd") == "quit":
            break
    emit(event="bye")


if __name__ == "__main__":
    main()
