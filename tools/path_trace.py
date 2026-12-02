#!/usr/bin/env python3
"""Turns a board's serial log into a stream of announces for
tests/host/test_path_replay.cpp (RETICULUM_BEHAVIOUR.md section 10).

Each [PATH+] line, a route the node took, becomes "<seconds> <destination>
<hops>", seconds counted from the first. Lines without the log's time prefix
(DD-HH:MM:SS.mmm) are skipped.

    tools/path_trace.py board.log > trace.txt
    PATH_TRACE=trace.txt tests/host/.build/test_path_replay
"""
import re
import sys

LINE = re.compile(r"(\d+)-(\d\d):(\d\d):(\d\d)\.(\d+) \[\w+\] \[PATH\+\] ([0-9a-f]{8}) hops=(\d+) (?:new|again) (LAN|WAN)")


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    start = None
    with open(sys.argv[1], errors="replace") as log:
        for line in log:
            m = LINE.search(line)
            if not m:
                continue
            day, hh, mm, ss, ms, dest, hops, _side = m.groups()
            t = ((int(day) * 24 + int(hh)) * 60 + int(mm)) * 60 + int(ss) + int(ms) / 10 ** len(ms)
            if start is None:
                start = t
            print(f"{t - start:.3f} {dest} {hops}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
