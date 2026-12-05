#!/usr/bin/env python3
"""Checks that the firmware and the updater have the same settings.

    test_node_settings --table | settings_table.py

On stdin, the firmware's table (NodeSettings.h) as `test_node_settings
--table` prints it: a line for each setting with its number, type, lowest
and highest. It is compared with the updater's (tools/rgnode_update.py),
and the updater's with the table in FIRMWARE_UPDATE.md. Needs no Reticulum.
"""

import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, "..", "..")
sys.path.insert(0, os.path.join(ROOT, "tools"))

import rgnode_update  # noqa: E402

START = "<!-- table: tools/rgnode_update.py's SETTINGS_TABLE -->"
END = "<!-- end of table -->"


def main():
    failures = []
    firmware = [line.strip() for line in sys.stdin if line.strip()]
    updater = ["0x%02x %s %d %d" % (number, kind, low, high) for number, _, kind, low, high, _ in rgnode_update.SETTINGS_TABLE]
    for line in firmware:
        if line not in updater:
            failures.append("only in the firmware: %s" % line)
    for line in updater:
        if line not in firmware:
            failures.append("only in the updater: %s" % line)

    names = [row[1] for row in rgnode_update.SETTINGS_TABLE]
    numbers = [row[0] for row in rgnode_update.SETTINGS_TABLE]
    if len(set(names)) != len(names) or len(set(numbers)) != len(numbers):
        failures.append("the updater names a setting, or gives a number, twice")

    # Every setting is in the document's table, and the table has no other.
    text = open(os.path.join(ROOT, "FIRMWARE_UPDATE.md"), encoding="utf-8").read()
    if START not in text or END not in text:
        failures.append("FIRMWARE_UPDATE.md has no table of settings between its markers")
    else:
        table = text[text.index(START):text.index(END, text.index(START))]
        documented = [line.split("|")[1].strip().strip("`") for line in table.splitlines()
                      if line.startswith("| `")]
        for name in names:
            if name not in documented:
                failures.append("not in FIRMWARE_UPDATE.md's table: %s" % name)
        for name in documented:
            if name not in names:
                failures.append("in FIRMWARE_UPDATE.md's table only: %s" % name)

    for failure in failures:
        print("FAIL: %s" % failure, file=sys.stderr)
    if failures:
        return 1
    print("settings_table: %d settings, the same in the firmware, the updater and the document" % len(updater))
    return 0


if __name__ == "__main__":
    sys.exit(main())
