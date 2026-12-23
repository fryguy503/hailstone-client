#!/usr/bin/env python3
"""Generate tools/tlo-vscode/data/tlo.json (the Hailstone TLO catalogue) from the client docs.

Source of truth: docs/scripting-reference.md in this checkout. The catalogue is committed beside the VS Code
extension so it works without a build; `--check` fails when it drifts from the docs or from the roots
src/mq/tlo_game.cpp registers. Use `tlodump --out FILE` to export the built-in registry and
`--dump FILE` to compare that file with the docs.

    python tools/gen_tlo_catalog.py [--docs PATH] [--src PATH] [--out PATH] [--dump FILE] [--check]
"""
import argparse
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)

SMALL_WORDS = {"int", "float", "string", "bool"}

# Rows in the docs that abbreviate a run of members as "A .. B".
# Expanded from src/mq/tlo_game.cpp (the registration order there).
BUFF_SHORTCUTS = [
    "Crippled", "Maloed", "Tashed", "Hasted", "Beneficial", "DSed", "RevDSed", "Aego",
    "Skin", "Focus", "Regen", "Symbol", "Clarity", "Pred", "Strength", "Brells", "SV", "SE",
    "HybridHP", "Growth", "Shining", "Dotted",
]
RANGES = {
    ("BaseSTR", "BaseWIS"): ["BaseSTR", "BaseSTA", "BaseCHA", "BaseDEX", "BaseINT", "BaseAGI", "BaseWIS"],
    ("HeroicSTRBonus", "HeroicCHABonus"): [
        "HeroicSTRBonus", "HeroicINTBonus", "HeroicWISBonus", "HeroicAGIBonus",
        "HeroicDEXBonus", "HeroicSTABonus", "HeroicCHABonus",
    ],
    ("STR", "WIS"): ["STR", "STA", "AGI", "DEX", "CHA", "INT", "WIS"],
    ("svCold", "svCorruption"): ["svCold", "svFire", "svMagic", "svDisease", "svPoison", "svCorruption"],
    ("HeroicSTR", "HeroicCHA"): ["HeroicSTR", "HeroicINT", "HeroicWIS", "HeroicAGI", "HeroicDEX", "HeroicSTA", "HeroicCHA"],
    ("HeroicSvMagic", "HeroicSvCorruption"): [
        "HeroicSvMagic", "HeroicSvFire", "HeroicSvCold", "HeroicSvDisease", "HeroicSvPoison", "HeroicSvCorruption",
    ],
    ("AugSlot1", "AugSlot6"): ["AugSlot%d" % i for i in range(1, 7)],
    ("Crippled", "Dotted"): BUFF_SHORTCUTS,
}

# Types whose members the docs describe in prose, not in a table.
SUPPLEMENT = {
    "lua": {
        "doc": "the client's Lua scripts",
        "members": [
            ("Script", "luascript", True, "a script the client holds, by name"),
            ("Dir", "string", True, "a folder: the scripts' or modules'"),
        ],
    },
    "luascript": {
        "doc": "a Lua script the client holds",
        "members": [
            ("Name", "string", False, ""),
            ("Status", "string", False, "RUNNING, PAUSED, EXITED or ERROR"),
            ("Arguments", "string", False, "comma-joined"),
            ("ReturnCount", "int", False, "always 0"),
        ],
    },
    "windowchild": {
        "doc": "a window's child, Window[name].Child[child]",
        "members": [
            ("Text", "string", False, "the child's text; \"\" when the window gives it none"),
            ("Enabled", "bool", False, "TRUE unless the window disables it"),
            ("Value", "float", False, "a gauge's value 0..1000; NULL for anything else"),
            ("List", "string", True, "a cell's text (row[,column]), or the first row holding a text"),
            ("Open", "bool", False, "its window is open and the window does not hide it"),
            ("Name", "string", False, "the child's name"),
        ],
    },
    "skill": {
        "doc": "a skill of the skill table",
        "members": [
            ("Name", "string", False, ""),
            ("ID", "int", False, "0-based"),
            ("ReuseTime", "int", False, "ms"),
            ("AltTimer", "int", False, "its combat type"),
            ("Activated", "bool", False, ""),
            ("MinLevel", "int", True, "the player's class without one"),
            ("SkillCap", "int", False, "at the player's level and class, with items, AAs and buffs"),
            ("Auto", "bool", False, "FALSE: RoF2 has no auto skills list"),
        ],
    },
    "cursorattachment": {
        "doc": "what the mouse carries",
        "members": [
            ("Type", "string", False, "ITEM, MONEY, MEMORIZE_SPELL, SPELL_GEM, ..."),
            ("Index", "int", False, "the book slot or the button's value; -1 for an item link, an item or money"),
            ("ItemID", "int", False, ""),
            ("Quantity", "int", False, "a stack's count, money's count"),
            ("ButtonText", "string", False, ""),
            ("Item", "item", False, "the held item, a slot's or a link's"),
            ("Spell", "spell", False, "a gem's or the book slot's"),
            ("IconID", "int", False, "-1, as MQ's for RoF2"),
        ],
    },
    "range": {
        "doc": "Range",
        "members": [
            ("Between", "bool", True, "Between[a,b:n]: a <= n <= b"),
            ("Inside", "bool", True, "Inside[a,b:n]: a < n < b"),
        ],
    },
    "hailstone": {
        "doc": "client information",
        "members": [
            ("NativeNameplateManager", "bool", False, "true on builds with the built-in manager"),
        ],
    },
    "macroquest": {
        "doc": "MacroQuest compatibility values",
        "inherits": ["everquest"],
        "members": [
            ("Build", "int", False, "4"),
            ("BuildName", "string", False, "Emu"),
            ("BuildDate", "string", False, ""),
            ("Version", "string", False, ""),
            ("Path", "string", True, "Path[config] or Path[resources]"),
        ],
    },
}


def split_row(line):
    line = line.strip()
    assert line.startswith("|"), line
    s = line[1:]
    cells, cur, i = [], "", 0
    while i < len(s):
        ch = s[i]
        if ch == "\\" and i + 1 < len(s) and s[i + 1] == "|":
            cur += "|"
            i += 2
            continue
        if ch == "|":
            cells.append(cur.strip())
            cur = ""
            i += 1
            continue
        cur += ch
        i += 1
    if cur.strip():
        cells.append(cur.strip())
    return cells


def ticks(cell):
    return re.findall(r"`([^`]+)`", cell)


def norm_gives(cell, known):
    """Return the list of type tokens a 'Gives' cell names."""
    out = []
    for t in ticks(cell):
        t = t.strip()
        if t in known or t in SMALL_WORDS:
            out.append(t)
    if out:
        return out
    bare = cell.replace("`", " ").strip()
    for part in bare.split(","):
        w = part.strip().lower()
        if w in SMALL_WORDS:
            out.append(w)
    return out


def table_block(lines, start, limit):
    i = start + 1
    while i < limit and not lines[i].startswith("|"):
        i += 1
    j = i
    while j < limit and lines[j].startswith("|"):
        j += 1
    return i + 1, j


def parse_docs(path):
    lines = open(path, encoding="utf-8").read().splitlines()
    start = lines.index("## Top-level objects")
    types_at = lines.index("## Data types")
    small_at = lines.index("### Small types")
    pure_at = lines.index("### Pure types")
    end = next(i for i in range(types_at, len(lines)) if lines[i].startswith("## ") and lines[i] != "## Data types")

    # Pass 1: type names from ### headings and the Small types table.
    type_docs = {}
    headings = []  # (line_index, [types])
    for i in range(types_at, small_at):
        if lines[i].startswith("### "):
            names = [n.strip() for n in lines[i][4:].split(" and ")]
            headings.append((i, names))

    section_prose = {}
    for i in range(small_at + 1, pure_at):
        if lines[i].startswith("| `"):
            cells = split_row(lines[i])
            if len(cells) >= 3:
                t = ticks(cells[0])
                if t:
                    for name in t[0].split(","):
                        type_docs[name.strip()] = {"small": True}
    known = set(type_docs) | set(SMALL_WORDS) | {n for _, ns in headings for n in ns if n != "Small types"}
    known |= set(SUPPLEMENT)

    types = {}

    def add_member(t, name, gives, indexed, doc):
        types.setdefault(t, {"doc": "", "inherits": [], "members": {}})
        mem = types[t]["members"]
        old = mem.get(name)
        if old is None:
            mem[name] = {"name": name, "gives": gives or None, "index": indexed, "doc": doc}
            return
        # Later rows ("Name, Level, ... | | shared note") annotate a member
        # already listed: keep the typed row's result type.
        if gives and not old["gives"]:
            old["gives"] = gives
        old["index"] = old["index"] or indexed
        if doc and doc not in old["doc"]:
            old["doc"] = (old["doc"] + " " + doc).strip()

    # Data type sections.
    for idx, (i, names) in enumerate(headings):
        stop = headings[idx + 1][0] if idx + 1 < len(headings) else small_at
        prose = []
        cur_types = [n for n in names if n != "Small types"]
        for n in cur_types:
            types.setdefault(n, {"doc": "", "inherits": [], "members": {}})
            type_docs.setdefault(n, {})
        row_types = list(cur_types)
        for j in range(i + 1, stop):
            line = lines[j]
            if not line.startswith("|"):
                if line.strip() and not line.startswith("-"):
                    prose.append(line.strip())
                continue
            cells = split_row(line)
            if len(cells) < 2:
                continue
            first = cells[0].replace("`", "").strip()
            if first in ("Member",) or set(first) <= set("-: "):
                continue
            if "member" in first and len(cells) >= 3 and ticks(cells[0]):
                # "More `group` members" style: retarget the rows that follow.
                row_types = [t.strip() for t in ticks(cells[0])[0].split(",") if t.strip() in types]
                continue
            if len(cells) < 3:
                continue
            names_cell, gives_cell, what = cells[0], cells[1], cells[2]
            names = ticks(names_cell)
            givens = norm_gives(gives_cell, known)
            if not names:
                continue
            expanded = []
            for tok in names:
                tok = tok.strip()
                if " .. " in tok or ".." in tok:
                    a, b = [p.strip() for p in tok.split("..", 1)]
                    key = (a.split(".")[-1], b.split(".")[-1])
                    pre = a.split(".")[0] + "." if "." in a else ""
                    for r in RANGES.get(key, []):
                        expanded.append(pre + r)
                else:
                    expanded.append(tok)
            for tok in expanded:
                tgt = row_types
                if "." in tok:
                    q, tok = tok.split(".", 1)
                    if q in types:
                        tgt = [q]
                base = tok.split("[", 1)[0].strip().lstrip("=").strip()
                indexed = "[" in tok
                for t in tgt:
                    if len(givens) == len(expanded):
                        g = givens[expanded.index(tok) if tok in expanded else 0]
                    else:
                        g = givens[0] if givens else None
                    add_member(t, base, g, indexed, what if what else "")
        for n in cur_types:
            types[n]["doc"] = prose[0] if len(prose) == 1 else " ".join(prose[:2]).strip()
            # inherited members from the prose
            inherits = []
            for p in prose:
                for m in re.finditer(r"every `([a-z_0-9]+)` member", p):
                    if m.group(1) in known or m.group(1) in types:
                        inherits.append(m.group(1))
            for m in re.finditer(r"has every `([a-z_0-9]+)` member|every `([a-z_0-9]+)` member", " ".join(prose)):
                pass
            types[n]["inherits"] = sorted(set(inherits))

    # Small types table (the first contiguous table after the heading).
    small_lo, small_end = table_block(lines, small_at, pure_at)
    for i in range(small_lo, small_end):
        if not lines[i].startswith("| `"):
            continue
        cells = split_row(lines[i])
        if len(cells) < 3:
            continue
        tnames = [x.strip() for x in ticks(cells[0])[0].split(",")]
        members_cell = cells[2]
        # split on top-level commas (outside parens and backticks)
        chunks, cur, depth, in_tick = [], "", 0, False
        for ch in members_cell:
            if ch == "`":
                in_tick = not in_tick
            elif not in_tick and ch == "(":
                depth += 1
            elif not in_tick and ch == ")":
                depth -= 1
            if ch == "," and depth == 0 and not in_tick:
                chunks.append(cur)
                cur = ""
                continue
            cur += ch
        if cur.strip():
            chunks.append(cur)
        for t in tnames:
            entry = types.setdefault(t, {"doc": t, "inherits": [], "members": {}})
            entry["doc"] = t if not entry.get("doc") else entry["doc"]
            for ch in chunks:
                ch = ch.strip()
                tk = ticks(ch)
                if not tk:
                    continue
                if " member of" in ch:
                    typed = [x for x in tk if (x in types) or (x in known)]
                    if typed:
                        entry["inherits"].append(typed[-1])
                    continue
                if "every" in ch and " member" in ch:
                    typed = [x for x in tk if (x in types) or (x in known)]
                    if typed:
                        entry["inherits"].append(typed[-1])
                    continue
                spec = tk[0]
                names = [n.strip() for n in re.split(r",|\band\b", spec.split("[", 1)[0]) if n.strip()]
                indexed = "[" in spec
                g = None
                for extra in tk[1:]:
                    cand = extra.split(";")[0].strip()
                    if cand in known or cand in SMALL_WORDS:
                        g = cand
                        break
                if g is None:
                    m = re.match(r"\s*\(([a-z_0-9]+)\b", ch[len(spec) + 2:] if False else "")
                for n in names:
                    add_member(t, n, g, indexed, " | ".join(tk[1:])[:160] if len(tk) > 1 else "")

    # Pure types: names only (contiguous table after the heading).
    pure_lo, pure_end = table_block(lines, pure_at, end)
    for i in range(pure_lo, pure_end):
        if lines[i].startswith("| `"):
            cells = split_row(lines[i])
            if len(cells) >= 2 and ticks(cells[0]):
                pure = ticks(cells[0])[0].strip()
                ms = ticks(cells[1])
                entry = types.setdefault(pure, {"doc": "every number, string and boolean has these members", "inherits": [], "members": {}})
                # Names in the members cell are backticked; those with args have [.
                with_args = set()
                plain = []
                for m in ms:
                    nm = m.split("[", 1)[0].strip()
                    if "[" in m:
                        with_args.add(nm)
                # Re-scan the raw cell for all member names (backticked) with index markers.
                for m in re.finditer(r"`([A-Za-z_][A-Za-z_0-9]*)(\[[^`]*\])?`", cells[1]):
                    plain.append((m.group(1), bool(m.group(2))))
                seen = set()
                for nm, ix in plain:
                    # Lower-case backticks in this cell name other types in
                    # prose ("`sep` a space by default"), not members.
                    if nm in seen or not nm[:1].isupper():
                        continue
                    seen.add(nm)
                    add_member(pure, nm, None, ix, "")

    # Root table.
    roots = []
    i = start + 1
    while i < types_at and not lines[i].startswith("| `"):
        i += 1
    while i < types_at and lines[i].startswith("|"):
        cells = split_row(lines[i])
        if len(cells) < 4:
            i += 1
            continue
        names = [n.strip() for t in ticks(cells[0]) for n in t.split(",")]
        givens = norm_gives(cells[2], known)
        g = givens[0] if givens else None
        for n in names:
            if not n:
                continue
            roots.append({"name": n, "gives": g, "index": cells[1], "doc": cells[3]})
        i += 1

    # Supplements.
    for t, spec in SUPPLEMENT.items():
        entry = types.setdefault(t, {"doc": spec.get("doc", ""), "inherits": [], "members": {}})
        if spec.get("doc"):
            entry["doc"] = spec["doc"]
        entry["inherits"] = sorted(set(entry.get("inherits", []) + spec.get("inherits", [])))
        for name, gives, indexed, doc in spec["members"]:
            add_member(t, name, gives, indexed, doc)

    # Resolve gives to known type names; record unknown ones.
    for t, entry in types.items():
        entry["members"] = list(entry["members"].values())

    def resolve(g):
        if not g:
            return None
        g = g.strip().lower()
        return g

    unknown = set()
    for r in roots:
        r["gives"] = resolve(r["gives"])
        if r["gives"] and r["gives"] not in types:
            unknown.add(r["gives"])
            r["gives"] = None
    for t, entry in types.items():
        for m in entry["members"]:
            m["gives"] = resolve(m["gives"])
            if m["gives"] and m["gives"] not in types:
                unknown.add(m["gives"])
                m["gives"] = None

    return roots, types, unknown


def cpp_roots(src_path):
    if not os.path.exists(src_path):
        return None
    text = open(src_path, encoding="utf-8", errors="replace").read()
    names = set(re.findall(r'add_tlo\("([A-Za-z_][A-Za-z_0-9]*)"', text))
    # Roots registered in a loop share one add_tlo call, e.g.
    #     for (const char* name : {"Navigation", "Nav"}) r.add_tlo(name, ...)
    for var, listed, body in re.findall(
            r"for\s*\(\s*const\s+char\s*\*\s*(\w+)\s*:\s*\{([^}]*)\}\s*\)\s*\{?(.*?)(?:\}|\n\s*\n)", text, re.S):
        if "add_tlo(%s" % var in body:
            names.update(re.findall(r'"([A-Za-z_][A-Za-z_0-9]*)"', listed))
    return names


def fold(name):
    return name.casefold() if isinstance(name, str) else name


def compare_dump(data, dump):
    """Compare the docs catalogue with a tlodump registry dump.

    Returns (issues, notes). Issues are real disagreements that should fail
    --check: roots, root result types, member names and declared result types
    that contradict each other. Notes are expected asymmetries: the runtime
    registry does not evaluate a TLO to learn its result type, and docs cover
    prose types the runtime never registers.
    """
    issues, notes = [], []
    dump_roots = {fold(r["name"]): r for r in dump.get("roots", [])}
    doc_roots = {fold(r["name"]): r for r in data["roots"]}
    addon = sorted(r["name"] for r in dump.get("roots", []) if r.get("origin") == "addon")
    for key in sorted(set(doc_roots) - set(dump_roots)):
        issues.append("root in docs but not registered: %s" % doc_roots[key]["name"])
    for key in sorted(set(dump_roots) - set(doc_roots)):
        r = dump_roots[key]
        if r.get("origin") != "addon":
            notes.append("root registered but not in docs: %s" % r["name"])
    for key in sorted(set(doc_roots) & set(dump_roots)):
        d, r = doc_roots[key], dump_roots[key]
        if fold(d.get("gives")) != fold(r.get("gives")):
            if r.get("gives") is None:
                notes.append("root type only in docs: %s docs=%s" % (d["name"], d.get("gives")))
            else:
                issues.append("root type differs: %s docs=%s registry=%s" % (d["name"], d.get("gives"), r.get("gives")))

    dump_types = {fold(k): v for k, v in dump.get("types", {}).items()}
    doc_types = {fold(k): (k, v) for k, v in data["types"].items()}
    docs_only_types = set(doc_types) - set(dump_types)
    reg_only_types = set(dump_types) - set(doc_types)
    for key in sorted(docs_only_types):
        notes.append("type only in docs (prose): %s" % doc_types[key][0])
    for key in sorted(reg_only_types):
        notes.append("type registered but not in docs: %s" % key)

    def member_set(t):
        ms = t.get("members") or []
        items = ms.items() if isinstance(ms, dict) else ((m["name"], m) for m in ms)
        return {fold(k) for k, _ in items}

    def is_alias(dg, rg):
        dk, rk = fold(dg), fold(rg)
        return (dk in docs_only_types and rk in reg_only_types
                and member_set(doc_types[dk][1]) == member_set(dump_types[rk]))
    for key in sorted(set(doc_types) & set(dump_types)):
        name, d = doc_types[key]
        r = dump_types[key]
        d_parent = d["inherits"][0] if d["inherits"] else None
        r_parent = r["inherits"][0] if r.get("inherits") else None
        if fold(d_parent) != fold(r_parent):
            if r_parent is None:
                notes.append("inherits only in docs: %s docs=%s" % (name, d_parent))
            else:
                notes.append("inherits differ: %s docs=%s registry=%s" % (name, d_parent, r_parent))
        doc_members = {fold(m["name"]): m for m in d["members"]}
        reg_members = {fold(k): v for k, v in (r.get("members") or {}).items()} if isinstance(r.get("members"), dict) else None
        if reg_members is None:
            reg_members = {fold(m["name"]): m for m in (r.get("members") or [])}
        if not reg_members:
            notes.append("type has no members in the registry: %s" % name)
            continue
        for mkey in sorted(set(doc_members) - set(reg_members)):
            notes.append("member only in docs: %s.%s" % (name, doc_members[mkey]["name"]))
        for mkey in sorted(set(doc_members) & set(reg_members)):
            dm, rm = doc_members[mkey], reg_members[mkey]
            dg, rg = fold(dm.get("gives")), fold(rm.get("gives"))
            if dg != rg:
                if rg is None:
                    notes.append("member result type only in docs: %s.%s docs=%s" % (name, dm["name"], dm.get("gives")))
                elif dg is None:
                    notes.append("member result type only in the registry: %s.%s registry=%s" % (name, dm["name"], rm.get("gives")))
                elif is_alias(dm.get("gives"), rm.get("gives")):
                    notes.append("type alias: %s.%s docs=%s registry=%s" % (name, dm["name"], dm.get("gives"), rm.get("gives")))
                else:
                    issues.append("member result type differs: %s.%s docs=%s registry=%s" % (name, dm["name"], dm.get("gives"), rm.get("gives")))
        for mkey in sorted(set(reg_members) - set(doc_members)):
            notes.append("member in the registry but not in docs: %s.%s" % (name, reg_members[mkey]["name"]))
    if addon:
        print("add-on roots in the dump (not expected in docs): %s" % ", ".join(addon))
    return issues, notes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--docs", default=os.path.join(ROOT, "docs", "scripting-reference.md"))
    ap.add_argument("--src", default=os.path.join(ROOT, "src", "mq", "tlo_game.cpp"))
    ap.add_argument("--out", default=os.path.join(HERE, "tlo-vscode", "data", "tlo.json"))
    ap.add_argument("--dump", default="", help="the JSON written by the tlodump tool: compare the registry with the docs")
    ap.add_argument("--check", action="store_true", help="exit 1 when the docs, the C++ roots or --dump disagree")
    args = ap.parse_args()

    roots, types, unknown = parse_docs(args.docs)
    if unknown:
        print("unresolved gives types: %s" % ", ".join(sorted(unknown)), file=sys.stderr)

    data = {
        "version": 1,
        "source": "docs/scripting-reference.md",
        "roots": roots,
        "types": {k: {"doc": v["doc"], "inherits": v["inherits"], "members": v["members"]} for k, v in types.items()},
    }
    expected = json.dumps(data, indent=0, ensure_ascii=False) + "\n"
    failed = False
    if args.check:
        try:
            with open(args.out, encoding="utf-8") as f:
                failed = f.read() != expected
        except FileNotFoundError:
            failed = True
        if failed:
            print(f"{args.out} is missing or stale. Run tools/gen_tlo_catalog.py to regenerate it.", file=sys.stderr)
    else:
        os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
        with open(args.out, "w", encoding="utf-8", newline="\n") as f:
            f.write(expected)

    nm = sum(len(v["members"]) for v in types.values())
    print("%d roots, %d types, %d members -> %s" % (len(roots), len(types), nm, args.out))

    doc_names = {r["name"] for r in roots}
    cpp = cpp_roots(args.src)
    if cpp is None:
        print(f"Cannot check TLO roots without {args.src}", file=sys.stderr)
        failed = True
    else:
        only_doc = sorted(doc_names - cpp)
        only_cpp = sorted(cpp - doc_names)
        if only_doc:
            print("in docs but not registered in tlo_game.cpp: %s" % ", ".join(only_doc))
        if only_cpp:
            print("registered in tlo_game.cpp but not in docs: %s" % ", ".join(only_cpp))
        failed = failed or bool(only_doc or only_cpp)
    if args.dump:
        with open(args.dump, encoding="utf-8") as f:
            dump = json.load(f)
        issues, notes = compare_dump(data, dump)
        for line in issues:
            print("registry: " + line)
        for line in notes:
            print("registry note: " + line)
        print("registry dump: %d disagreements, %d notes" % (len(issues), len(notes)))
        failed = failed or bool(issues)
    return 1 if args.check and failed else 0


if __name__ == "__main__":
    sys.exit(main())
