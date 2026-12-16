# SPDX-License-Identifier: GPL-2.0-only
# Gives every animation a pack manifest (<MODEL>.ini, docs/research/animation-packs.md "The manifest") names its own
# [clip <name>] section with the default settings, so an author sees what can be tuned and changes a value instead
# of writing the section. Sections already there are kept as they are; new ones go at the end, in the order the
# animations are first named.
#
#   python3 manifest_defaults.py DAM.ini [more.ini ...]
#
# Defaults: speed 1 (the clip's own rate), and loop left to the slot (the game loops walks, runs, stands and the
# seated pose, and plays the rest once), so it is written as a comment to uncomment.

import re
import sys

CODE = re.compile(r"^[A-Z][0-9][0-9][A-Z]?$")


def named_clips(lines):
    """Animation names the manifest's slot rules and sets name, first naming first."""
    names, section = [], ""
    for raw in lines:
        line = raw.strip()
        if not line or line.startswith(("#", ";")):
            continue
        if line.startswith("["):
            section = line[1:line.find("]")].strip()
            continue
        targets = []
        if CODE.match(section.upper()) and "->" in line:
            targets = [line.split("->", 1)[1].strip()]
        elif section.lower().startswith("set ") and "=" in line:
            key, value = (p.strip() for p in line.split("=", 1))
            if key.lower() in ("single", "combo"):
                for word in ("pick ", "sequence "):
                    if value.lower().startswith(word):
                        value = value[len(word):]
                targets = [v.strip() for v in value.split(",")]
        for t in targets:
            if t and not t.lower().startswith(("game:", "set:")) and t not in names:
                names.append(t)
    return names


def add_defaults(path):
    text = open(path, encoding="utf-8").read()
    lines = text.splitlines()
    have = {l.strip()[6:-1].strip() for l in lines if l.strip().lower().startswith("[clip ") and l.strip().endswith("]")}
    missing = [n for n in named_clips(lines) if n not in have]
    if not missing:
        return 0
    out = text.rstrip("\n") + "\n\n## Every other animation's settings at their defaults (tools/animation/blender/manifest_defaults.py):\n"
    out += "## speed 1 is the clip's own rate; loop is the slot's own unless uncommented (yes | no).\n"
    for n in missing:
        out += f"[clip {n}]\nspeed = 1.0\n#loop = yes\n"
    open(path, "w", encoding="utf-8").write(out)
    return len(missing)


if __name__ == "__main__":
    for p in sys.argv[1:]:
        print(f"{p}: {add_defaults(p)} clip sections added")
