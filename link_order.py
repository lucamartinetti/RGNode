# Puts the project's own code after the libraries in the image.
#
# A firmware update carries the difference from the image a node runs
# (FIRMWARE_UPDATE.md). The framework's linker script places a program's own
# objects first in the code, the constants and the RAM, so a few new bytes in
# the firmware moved every library function behind them, every call and
# address pointing across the move changed, and the difference grew with it.
# With the libraries first, they stay where they are from one release to the
# next and only the firmware's own part moves.
#
# An environment asks for it with `custom_link_order = libraries_first`. The
# script copies the framework's sections.ld into the build directory, changed
# in four places (code, constants, data, bss): the line that takes "all the
# rest" leaves the own objects out, and a second line takes them at the end
# of the same region. Nothing else of the layout changes. When the
# framework's script does not look as expected the build stops, so that a
# new framework version cannot silently bring the old order back.
import os
import re

Import("env")

OWN_OBJECTS = "*/src/*.o"          # what PlatformIO builds from the project's own sources

# The region, and the line of it before which the own objects go.
REGIONS = {
    ".dram0.data":   "_data_end = ABSOLUTE(.);",
    ".dram0.bss":    "_bss_end = ABSOLUTE(.);",
    ".flash.text":   "*(.stub)",
    ".flash.rodata": "_rodata_end = ABSOLUTE(.);",
}


def libraries_first(script):
    out, kept, done = [], {}, set()
    region = None
    for line in script.split("\n"):
        start = re.match(r"^  (\.[A-Za-z0-9_.]+)[ :(]", line)
        if start:
            region = start.group(1)
        if region in REGIONS and line.startswith(" *(EXCLUDE_FILE("):
            out.append(line.replace("EXCLUDE_FILE(", "EXCLUDE_FILE(" + OWN_OBJECTS + " "))
            kept.setdefault(region, []).append(line)
            continue
        if region in REGIONS and line.strip() == REGIONS[region] and region in kept:
            out.append(" /* the project's own objects, after the libraries (link_order.py) */")
            out.extend(kept.pop(region))
            if region == ".dram0.bss":
                out.append(" . = ALIGN(16);")
            done.add(region)
        out.append(line)
    missing = sorted(set(REGIONS) - done)
    if missing:
        raise ValueError("no place found for the own objects in " + ", ".join(missing))
    return "\n".join(out)


def find_script(name):
    for directory in env.get("LIBPATH", []):
        path = os.path.join(env.subst(str(directory)), name)
        if os.path.isfile(path):
            return path
    return None


if env.GetProjectOption("custom_link_order", "") == "libraries_first":
    flags = [str(flag) for flag in env.Flatten(env.get("LINKFLAGS", []))]
    if "sections.ld" not in flags:
        raise SystemExit("link_order.py: the link flags do not name sections.ld")
    source = find_script("sections.ld")
    if source is None:
        raise SystemExit("link_order.py: sections.ld is in none of the library paths")
    try:
        with open(source) as handle:
            changed = libraries_first(handle.read())
    except ValueError as error:
        raise SystemExit("link_order.py: %s: %s" % (source, error))
    build_dir = env.subst("$BUILD_DIR")
    os.makedirs(build_dir, exist_ok=True)
    target = os.path.join(build_dir, "sections_libraries_first.ld")
    old = None
    if os.path.isfile(target):
        with open(target) as handle:
            old = handle.read()
    if old != changed:
        with open(target, "w") as handle:
            handle.write(changed)
    env.Replace(LINKFLAGS=[target if flag == "sections.ld" else flag for flag in flags])
    env.Depends("$BUILD_DIR/${PROGNAME}.elf", target)
    print("Link order: libraries first (%s)" % target)
