#!/usr/bin/env python3
"""Fails when a comment names a file that does not exist.

Usage: tools/check_comment_paths.py [repo root]

A path with at least one folder and a known extension, named in a comment under src/, ui/ or tests/, must exist in
the repository. A path without its leading folder (`app/x.h`) matches a file under any folder (`src/app/x.h`), and
a leading `./` or `../` is ignored. Code and strings are not read: C and C++ comments are // and /* */, Lua comments
-- and --[[ ]] (and its long forms), Python #, and whole # or ; lines in quest, expect, cfg and ini files.

Files of other projects and made-up example names are listed one per line in tools/data/external_paths.txt:
  - `a/b.h` covers that exact path, and `folder/*` covers every path starting with `folder/`;
  - a line that covers no dead reference fails, so a line whose path exists or is no longer named is removed;
  - a `folder/*` line fails when this repository has that folder itself (`folder` or `src/folder`), since it would
    hide our own dead references;
  - a dead reference of this repository never belongs in the list: fix its path instead.

CI runs it; it exits 1 when a dead reference, a redundant line or a folder line of this repository is found.
"""

import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_core_names import C_EXT, LUA_EXT, RAW_STRING  # noqa: E402

DIRS = ("src", "ui", "tests")
SOURCE_EXT = C_EXT | {".metal", ".hlsl", ".js"}
PYTHON_EXT = {".py"}
LINE_COMMENT_EXT = {".quest", ".expect", ".cfg", ".ini"}
EXCEPTIONS = Path("tools/data/external_paths.txt")

EXT = ("cpp cc cxx c hpp hh hxx h inc ipp tpp mm m lua py sh md txt glsl vert frag comp hlsl hlsli metal json "
       "jsonl ini cfg csv cmake yml yaml js go html sql quest expect manifest xml ps1 bat rc toml conf").split()
EXT_SET = set(EXT)
PATH = re.compile(
    r"(?<![\w./\\~$%{}<>*:+@-])((?:[\w.+-]+/)+[\w.+-]*\w\.(?:"
    + "|".join(sorted(EXT, key=len, reverse=True))
    + r"))(?![\w/*<{])(?!\.\w)"
)
LEADING_DOT = re.compile(r"(?<![\w./])(?:\.\.?/)+")

# One pass over C-like text: skip raw strings, strings, characters and numbers, and capture the two comment forms.
C_TOKENS = re.compile(
    RAW_STRING.pattern + r'[\s\S]*?\)\1"'
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r"|\b\d(?:'?[\w.])*"
    r'|(?P<line>//[^\n]*)'
    r'|(?P<block>/\*[\s\S]*?(?:\*/|$))'
)

# Lua: long strings and quoted strings are skipped; --[[ ]] (and --[=[ ]=]) and -- are comments.
LUA_TOKENS = re.compile(
    r"\[(?P<lstr_eq>=*)\[[\s\S]*?(?:\](?P=lstr_eq)\]|$)"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r"|(?P<lcomment>--\[(?P<lc_eq>=*)\[[\s\S]*?(?:\](?P=lc_eq)\]|$))"
    r"|(?P<lline>--[^\n]*)"
)

# Python: triple-quoted and quoted strings (docstrings included) are skipped; # is a comment.
PY_TOKENS = re.compile(
    r"(?P<py3>'''[\s\S]*?(?:'''|$)|\"\"\"[\s\S]*?(?:\"\"\"|$))"
    r'|"(?:\\.|[^"\\\n])*"'
    r"|'(?:\\.|[^'\\\n])*'"
    r"|(?P<pyline>#[^\n]*)"
)

SKIP_TOP = {"dist", "dist-web", "release", "release-symbols"}
SKIP_NESTED = {"plugins/nms", "plugins/projecttriune", "plugins/hsmono"}


def comment_lines(text: str, ext: str) -> list[tuple[int, str]]:
    """(line number, text) for each comment line, with its opening marker blanked."""
    lines = []
    if ext in SOURCE_EXT:
        for m in C_TOKENS.finditer(text):
            number = text.count("\n", 0, m.start()) + 1
            if m.group("line") is not None:
                lines.append((number, "  " + m.group("line")[2:]))
            elif m.group("block") is not None:
                inner = m.group("block")[2:]
                if inner.endswith("*/"):
                    inner = inner[:-2]
                for i, part in enumerate(inner.split("\n")):
                    lines.append((number + i, ("  " if i == 0 else "") + part))
    elif ext in LUA_EXT:
        for m in LUA_TOKENS.finditer(text):
            number = text.count("\n", 0, m.start()) + 1
            if m.group("lcomment") is not None:
                raw = m.group("lcomment")
                opening = re.match(r"--\[=*\[", raw).group(0)
                close = "]" + m.group("lc_eq") + "]"
                inner = raw[len(opening):]
                if inner.endswith(close):
                    inner = inner[:-len(close)]
                for i, part in enumerate(inner.split("\n")):
                    lines.append((number + i, (" " * len(opening) if i == 0 else "") + part))
            elif m.group("lline") is not None:
                lines.append((number, "  " + m.group("lline")[2:]))
    elif ext in PYTHON_EXT:
        for m in PY_TOKENS.finditer(text):
            number = text.count("\n", 0, m.start()) + 1
            if m.group("pyline") is not None:
                lines.append((number, " " + m.group("pyline")[1:]))
    elif ext in LINE_COMMENT_EXT:
        for number, line in enumerate(text.splitlines(), 1):
            stripped = line.lstrip()
            if stripped.startswith(("#", ";")):
                lines.append((number, " " + stripped[1:]))
    return lines


def existing_paths(root: Path) -> set[str]:
    """Every file under root with each tail that still has a folder; skipped folders are pruned."""
    found = set()
    for dirpath, dirnames, filenames in os.walk(root):
        rel_dir = Path(dirpath).relative_to(root).as_posix()
        rel_dir = "" if rel_dir == "." else rel_dir
        keep = []
        for name in dirnames:
            rel = f"{rel_dir}/{name}" if rel_dir else name
            if name == "__pycache__" or rel in SKIP_NESTED:
                continue
            if not rel_dir and (name.startswith((".", "build")) or name in SKIP_TOP):
                continue
            keep.append(name)
        dirnames[:] = keep
        for name in filenames:
            rel = f"{rel_dir}/{name}" if rel_dir else name
            parts = rel.split("/")
            for i in range(len(parts) - 1):
                found.add("/".join(parts[i:]))
    return found


def read_exceptions(path: Path) -> list[str]:
    if not path.exists():
        return []
    rules = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if line and not line.startswith("#"):
            rules.append(line)
    return rules


def own_folder(root: Path, rule: str) -> bool:
    folder = rule[:-2]
    return (root / folder).exists() or (root / "src" / folder).exists()


def has_known_extension(part: str) -> bool:
    return "." in part and part.rsplit(".", 1)[1].lower() in EXT_SET


def references(root: Path) -> list[tuple[str, int, str]]:
    """(file, line, path) for every path a comment under src/, ui/ or tests/ names."""
    found = []
    for d in DIRS:
        base = root / d
        if not base.exists():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or "__pycache__" in path.parts:
                continue
            ext = path.suffix.lower()
            if ext not in SOURCE_EXT and ext not in LUA_EXT and ext not in PYTHON_EXT and ext not in LINE_COMMENT_EXT:
                continue
            text = path.read_text(encoding="utf-8", errors="replace")
            rel = path.relative_to(root).as_posix()
            for number, line in comment_lines(text, ext):
                line = LEADING_DOT.sub("", line)
                for m in PATH.finditer(line):
                    ref = m.group(1)
                    if any(has_known_extension(part) for part in ref.split("/")[:-1]):
                        continue
                    found.append((rel, number, ref))
    return found


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
    existing = existing_paths(root)
    rules = read_exceptions(root / EXCEPTIONS)
    status = 0

    valid = []
    folder_errors = []
    for rule in rules:
        if rule.endswith("/*") and own_folder(root, rule):
            folder_errors.append(rule)
        else:
            valid.append(rule)
    for rule in folder_errors:
        print(f"{EXCEPTIONS}: {rule} is a folder of this repository; list the file")
    if folder_errors:
        print(f"{len(folder_errors)} line(s) of {EXCEPTIONS} name a folder of this repository: list the file",
              file=sys.stderr)
        status = 1

    used = set()
    dead = []
    for file, number, ref in references(root):
        if ref in existing:
            continue
        covered = False
        for rule in valid:
            if rule.endswith("/*") and ref.startswith(rule[:-1]):
                used.add(rule)
                covered = True
            elif rule == ref:
                used.add(rule)
                covered = True
        if not covered:
            dead.append((file, number, ref))
    for file, number, ref in dead:
        print(f"{file}:{number}: names {ref}, which does not exist")
    if dead:
        print(f"{len(dead)} dead path(s) named in comments: fix the path, or put a file of another project in "
              f"{EXCEPTIONS}", file=sys.stderr)
        status = 1

    unused = [rule for rule in valid if rule not in used]
    for rule in unused:
        print(f"{EXCEPTIONS}: {rule} is no longer needed; remove it")
    if unused:
        print(f"{len(unused)} line(s) of {EXCEPTIONS} cover no dead reference: remove them", file=sys.stderr)
        status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
