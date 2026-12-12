#!/usr/bin/env python3
"""Matches a newer client's spell look events with the 3.3.5 spell look slots, by the models their kits share.

Usage: tools/match_spell_events.py [--mpqdump PATH] [--dbdef FOLDER] [--examples N] ARCHIVES INSTALL LISTFILE

A 3.3.5 SpellVisual row names its kits by slot (precast, cast, impact, state, channel ...). A newer client's look
names them through SpellVisualEvent rows, each with a start event, an end event and a target type, whose numbers
are not documented for the current client. For each spell of ARCHIVES' Spell.dbc that has a look, this takes the
models of each slot's kit (SpellVisualKit's effects and SpellVisualKitModelAttach, by SpellVisualEffectName's file
name) and the models of each of the spell's retail events' kits (SpellXSpellVisual, SpellVisualEvent,
SpellVisualKitModelAttach, SpellVisualEffectName's file number named through LISTFILE), and counts each (start event,
slot) pair whose kits share a model. src/assets/m2/m2_spells.cpp (visual_db2) places a look's kits by the result,
and docs/unknowns.md keeps the counts; run this again for a newer build, or to place more events.

ARCHIVES is a 3.3.5 archive folder (the stock one: a modified client's tables give nearly the same counts), INSTALL a
local CASC install, LISTFILE a listfile of numbers and names (the community listfile). The tables are read through
mpqdump (built with the M2 models extension), the retail ones' columns by the .dbd files of --dbdef (m2/db2/dbdef/).
Nothing is written but a temporary folder, removed at the end. Prints each (start event, slot) pair's count, most
first, then each start event's best slot; with --examples, that many spells' slots and events side by side.
"""

import argparse
import collections
import json
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

# The 3.3.5 records' fields read (as src/assets/m2/m2_spells.cpp reads them).
SPELL_VISUAL0 = 131  # SpellRec m_spellVisualID[0]
SLOTS = {1: "precast", 2: "cast", 3: "impact", 4: "state", 5: "statedone", 6: "channel", 14: "casterimpact",
         15: "targetimpact"}  # SpellVisualRec's kit fields
KIT_EFFECTS = range(3, 15)  # SpellVisualKitRec's effect names: head ... world
EFFECT_FILE = 2  # SpellVisualEffectNameRec fileName
ATTACH_PARENT, ATTACH_EFFECT = 1, 2  # SpellVisualKitModelAttachRec


def read_dbc(path: Path):
    """A DBC table's rows by id (each a tuple of its 4-byte fields) and a function giving a string by offset."""
    data = path.read_bytes()
    if data[:4] != b"WDBC":
        sys.exit(f"match_spell_events: {path} is not a DBC table")
    rows, fields, size, _ = struct.unpack_from("<4I", data, 4)
    strings = data[20 + rows * size:]
    table = {}
    for i in range(rows):
        values = struct.unpack_from(f"<{fields}I", data, 20 + i * size)
        table[values[0]] = values

    def string(offset: int) -> str:
        end = strings.find(b"\0", offset)
        return strings[offset:end].decode("latin-1")

    return table, string


def stem(name: str) -> str:
    """A file name without its folders and extension, lower case ("Spells\\Fire_Cast_Hand.mdx" -> "fire_cast_hand")."""
    name = name.replace("\\", "/").rsplit("/", 1)[-1].lower()
    return name.rsplit(".", 1)[0] if "." in name else name


def dbd_fields(dbd: Path, layout: str) -> dict:
    """The file field each column of the .dbd layout for `layout` (8 hex digits) is, or "id"/"parent" for a column
    not in the file (the id list's id, the relationship block's parent)."""
    lines = [line.strip() for line in dbd.read_text().splitlines()]
    for i, line in enumerate(lines):
        if not line.startswith("LAYOUT ") or layout not in [h.strip().upper() for h in line[7:].split(",")]:
            continue
        start = i
        while start > 0 and lines[start - 1]:
            start -= 1
        out, field = {}, 0
        for entry in lines[start:]:
            if not entry:
                break
            if entry.startswith(("LAYOUT", "BUILD", "COMMENT")):
                continue
            notes = ""
            if entry.startswith("$"):
                notes, entry = entry[1:].split("$", 1)
            name = re.split(r"[<\[ /]", entry, maxsplit=1)[0]
            if "noninline" in notes.split(","):
                out[name] = "id" if "id" in notes.split(",") else "parent"
            else:
                out[name] = field
                field += 1
        return out
    sys.exit(f"match_spell_events: {dbd.name} has no layout {layout}")


def read_db2(mpqdump: str, install: str, file_id: int, dbd: Path) -> list:
    """A DB2 table's rows through `mpqdump db2`: each a dict of its columns' first elements, by the .dbd's names."""
    out = subprocess.run([mpqdump, "--casc", install, "-", "db2", f"fileid\\{file_id}.db2", "999999999"],
                         capture_output=True, text=True, check=True).stdout
    layout = re.search(r"layout hash ([0-9a-f]{8})", out)
    if not layout:
        sys.exit(f"match_spell_events: mpqdump could not read file {file_id}")
    columns = dbd_fields(dbd, layout.group(1).upper())
    rows, row = [], None
    for line in out.splitlines():
        m = re.match(r"row \d+: id (\d+), parent (\d+)", line)
        if m:
            row = {"id": int(m.group(1)), "parent": int(m.group(2)), "fields": {}}
            rows.append(row)
            continue
        m = re.match(r"  (\d+): (\d+)", line)
        if m and row is not None:
            row["fields"][int(m.group(1))] = int(m.group(2))
    named = []
    for r in rows:
        values = {}
        for name, where in columns.items():
            values[name] = r[where] if where in ("id", "parent") else r["fields"].get(where, 0)
        named.append(values)
    return named


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    parser.add_argument("archives")
    parser.add_argument("install")
    parser.add_argument("listfile")
    parser.add_argument("--mpqdump", default="build/hailstone/tools/mpqdump")
    parser.add_argument("--dbdef", default="m2/db2/dbdef")
    parser.add_argument("--examples", type=int, default=0)
    args = parser.parse_args()
    dbdef = Path(args.dbdef)
    manifest = {t["tableName"]: t.get("db2FileDataID") for t in json.loads((dbdef / "manifest.json").read_text())}

    with tempfile.TemporaryDirectory() as tmp:
        tables = {}
        for name in ("Spell", "SpellVisual", "SpellVisualKit", "SpellVisualEffectName", "SpellVisualKitModelAttach"):
            out = Path(tmp) / f"{name}.dbc"
            subprocess.run([args.mpqdump, args.archives, "extract", f"DBFilesClient\\{name}.dbc", str(out)],
                           capture_output=True, check=True)
            tables[name] = read_dbc(out)
    spells, _ = tables["Spell"]
    visuals, _ = tables["SpellVisual"]
    kits, _ = tables["SpellVisualKit"]
    effects, effect_name = tables["SpellVisualEffectName"]
    attaches, _ = tables["SpellVisualKitModelAttach"]
    attaches_by_kit = collections.defaultdict(list)
    for a in attaches.values():
        attaches_by_kit[a[ATTACH_PARENT]].append(a[ATTACH_EFFECT])

    def old_models(kit: int) -> set:
        out = set()
        if kit not in kits:
            return out
        for e in [kits[kit][f] for f in KIT_EFFECTS] + attaches_by_kit.get(kit, []):
            if e in effects:
                out.add(stem(effect_name(effects[e][EFFECT_FILE])))
        return out

    def db2(name: str) -> list:
        return read_db2(args.mpqdump, args.install, manifest[name], dbdef / f"{name}.dbd")

    x_visuals = db2("SpellXSpellVisual")
    events = db2("SpellVisualEvent")
    new_attaches = db2("SpellVisualKitModelAttach")
    new_effects = {r["ID"]: r for r in db2("SpellVisualEffectName")}
    wanted = {r["ModelFileDataID"] for r in new_effects.values()}
    names = {}
    with open(args.listfile, encoding="utf-8", errors="replace") as f:
        for line in f:
            number, _, name = line.partition(";")
            if number.isdigit() and int(number) in wanted:
                names[int(number)] = stem(name.strip())
    looks_of_spell = collections.defaultdict(list)
    for r in x_visuals:
        looks_of_spell[r["SpellID"]].append(r["SpellVisualID"])
    events_of_look = collections.defaultdict(list)
    for r in events:
        events_of_look[r["SpellVisualID"]].append(r)
    models_of_kit = collections.defaultdict(set)
    for r in new_attaches:
        e = new_effects.get(r["SpellVisualEffectNameID"])
        if e:
            models_of_kit[r["ParentSpellVisualKitID"]].add(names.get(e["ModelFileDataID"],
                                                                     str(e["ModelFileDataID"])))

    votes = collections.Counter()
    shown = 0
    for spell_id, spell in sorted(spells.items()):
        look = spell[SPELL_VISUAL0]
        if look not in visuals:
            continue
        old = {slot: old_models(visuals[look][field]) for field, slot in SLOTS.items() if visuals[look][field]}
        lines = []
        for new_look in looks_of_spell.get(spell_id, []):
            for e in sorted(events_of_look.get(new_look, []), key=lambda r: r["StartEvent"]):
                models = models_of_kit.get(e["SpellVisualKitID"], set())
                hits = [slot for slot, m in old.items() if m & models]
                for slot in hits:
                    votes[(e["StartEvent"], slot)] += 1
                lines.append(f"    start {e['StartEvent']:3} end {e['EndEvent']:3} target {e['TargetType']}: "
                             f"{sorted(models)}{'  <- ' + ', '.join(hits) if hits else ''}")
        if shown < args.examples and lines:
            shown += 1
            print(f"spell {spell_id}, 3.3.5 look {look}")
            for slot, m in old.items():
                print(f"    3.3.5 {slot:12} {sorted(m)}")
            print("\n".join(lines))

    print("(start event, 3.3.5 slot): kits sharing a model")
    for (event, slot), count in votes.most_common():
        print(f"  {event:3} {slot:12} {count}")
    print("each start event's best slot (and its next):")
    by_event = collections.defaultdict(list)
    for (event, slot), count in votes.most_common():
        by_event[event].append((count, slot))
    for event in sorted(by_event):
        ranked = sorted(by_event[event], reverse=True)
        best = f"{ranked[0][1]} {ranked[0][0]}"
        nxt = f", then {ranked[1][1]} {ranked[1][0]}" if len(ranked) > 1 else ""
        print(f"  {event:3} {best}{nxt}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
