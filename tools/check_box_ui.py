#!/usr/bin/env python3
"""Fails when a UiHost field the window sets is left unset in a headless box (docs/dev-ui.md, "Windows and headless
boxes").

Usage: tools/check_box_ui.py [repo root]

While a box is shown nearly every window runs in the box, against the box's own UiHost. Every UiHost field the
window sets (src/app/client_app*.cpp) is set by the box too (src/app/box_app.cpp), by UiApi for both
(src/app/lua_ui.cpp), or listed in tools/data/box_ui_host.txt: the display's own, or a known gap. A box window
reading a field the box leaves unset does nothing, without an error (the Chat Window Manager drew nothing for want
of `chat`). A row that no longer applies fails too. CI runs it (tools/checks.sh, layers); it exits 1 on any finding.
"""

import re
import sys
from pathlib import Path

HOST_CLASSES = ("display", "gap")


def read_rows(path: Path, classes: tuple[str, ...], problems: list[str]) -> dict[str, str]:
    """name -> class, from `<class> <name> <why>` lines (`#` comments and blank lines skipped)."""
    rows: dict[str, str] = {}
    for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 2)
        if len(parts) < 3 or parts[0] not in classes:
            problems.append(f"{path}:{number}: want `<{'|'.join(classes)}> <name> <why>`: {line}")
            continue
        if parts[1] in rows:
            problems.append(f"{path}:{number}: {parts[1]} listed twice")
        rows[parts[1]] = parts[0]
    return rows


def split_top(code: str) -> list[str]:
    """`code` split at the commas outside <>, (), {} and []."""
    parts, depth, start = [], 0, 0
    for i, ch in enumerate(code):
        depth += ch in "<({[" and 1 or 0
        depth -= ch in ">)}]" and 1 or 0
        if ch == "," and depth == 0:
            parts.append(code[start:i])
            start = i + 1
    parts.append(code[start:])
    return parts


def ui_host_fields(header: str) -> set[str]:
    """The data members of `struct UiHost` (its own, not those of the structs nested in it), each of a declaration
    that names several (`std::int32_t air = -1, max_air = 0;`)."""
    start = header.index("struct UiHost {")
    fields: set[str] = set()
    depth = 0
    for line in header[start:].splitlines()[1:]:
        if depth == 0:
            if line.startswith("};"):
                break
            code = line.split("//")[0].strip()
            if code.endswith(";") and not re.match(r"(struct|enum|using|static|friend|bool operator)\b", code):
                for declarator in split_top(code[:-1]):
                    declarator = re.sub(r"\s*(=[^=].*|\{.*\})$", "", declarator.strip())
                    name = re.search(r"([A-Za-z_]\w*)$", declarator)
                    if name:
                        fields.add(name.group(1))
        depth += line.count("{") - line.count("}")
    return fields


ASSIGN = re.compile(r"\b(?:h|hh|host|ui_host_)\s*(?:\.|->)\s*([a-z_]\w*)\s*=(?!=)")


def assigned(paths: list[Path], fields: set[str]) -> set[str]:
    out: set[str] = set()
    for p in paths:
        out |= {m.group(1) for m in ASSIGN.finditer(p.read_text(encoding="utf-8"))} & fields
    return out


def check_host(root: Path, problems: list[str]) -> None:
    data = root / "tools/data/box_ui_host.txt"
    rows = read_rows(data, HOST_CLASSES, problems)
    fields = ui_host_fields((root / "src/app/lua_ui.h").read_text(encoding="utf-8"))
    window = assigned(sorted((root / "src/app").glob("client_app*.cpp")), fields)
    box = assigned([root / "src/app/box_app.cpp"], fields)
    both = assigned([root / "src/app/lua_ui.cpp"], fields)
    for name in sorted(window - box - both - rows.keys()):
        problems.append(f"UiHost::{name} is set by the window and not by the box: set it in src/app/box_app.cpp, or "
                        f"list it in {data.relative_to(root)} (display, or gap)")
    for name, kind in sorted(rows.items()):
        if name in box or name in both:
            problems.append(f"{data.relative_to(root)}: {name} ({kind}) is set on the box now: take the row off")
        elif name not in window:
            problems.append(f"{data.relative_to(root)}: {name} ({kind}) is not set by the window: take the row off")


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
    problems: list[str] = []
    check_host(root, problems)
    for p in problems:
        print(p)
    if problems:
        print(f"{len(problems)} finding(s): docs/dev-ui.md, \"Windows and headless boxes\"")
        return 1
    print("box UI: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main())
