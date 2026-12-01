#!/usr/bin/env python3
"""Checks that the three tables of telemetry values agree.

    test_metrics --table | metrics_table.py

On stdin, the firmware's table (Metrics.h) as `test_metrics --table` prints
it. It is compared with the collector's (tools/rgnode_telemetry.py), and the
collector's with the table in TELEMETRY.md. Needs no Reticulum.
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))

import rgnode_telemetry

START = "<!-- table: tools/rgnode_telemetry.py table --markdown -->"
END = "<!-- end of table -->"


def differences(name_a, a, name_b, b):
    out = []
    for line in a:
        if line not in b:
            out.append("only in %s: %s" % (name_a, line))
    for line in b:
        if line not in a:
            out.append("only in %s: %s" % (name_b, line))
    if not out and a != b:
        out.append("%s and %s list the same values in another order" % (name_a, name_b))
    return out


def main():
    firmware = [line for line in sys.stdin.read().splitlines() if line.strip()]
    collector = rgnode_telemetry.table_lines()
    wrong = differences("Metrics.h", firmware, "rgnode_telemetry.py", collector)

    with open(os.path.join(ROOT, "TELEMETRY.md")) as page:
        text = page.read()
    if START not in text or END not in text:
        wrong.append("TELEMETRY.md has no table between its two markers")
    else:
        documented = text.split(START, 1)[1].split(END, 1)[0].strip().splitlines()
        wrong += differences("TELEMETRY.md", documented, "rgnode_telemetry.py table --markdown", rgnode_telemetry.table_markdown())

    for line in wrong:
        print("FAIL: " + line, file=sys.stderr)
    if not wrong:
        print("the firmware, the collector and TELEMETRY.md have the same %d values" % len(firmware))
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main())
