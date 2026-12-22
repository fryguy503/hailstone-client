#!/usr/bin/env python3
"""Fails when a command the window registers is missing from a headless box (docs/research/headless-boxes.md,
"Commands").

Usage: tools/check_box_commands.py [repo root]

While a box is shown every line runs in the box but the display's own (app/box_view_input.h: kDisplayWords, the
/debug_ commands and kDisplayCommandHandlers). A client command the window registers itself
(`add_command(plugin::Hooks::kClient, "/name"` in src/app/client_app*) is therefore either one of the display's, also
registered by the box (src/app/box_app.cpp), or listed in tools/data/box_commands.txt as a known gap. Otherwise the
box answers it "That is not a valid command" (/removebuff from E3 did). The commands both register through
app/player_commands.cpp need nothing here. A row that no longer applies fails too. CI runs it (tools/checks.sh,
layers); it exits 1 on any finding.
"""

import re
import sys
from pathlib import Path

REGISTER = re.compile(r'add_command\(\s*plugin::Hooks::kClient,\s*"(/[a-z0-9_]+)"')


def registered(paths: list[Path]) -> set[str]:
    names: set[str] = set()
    for path in paths:
        names.update(REGISTER.findall(path.read_text(encoding="utf-8")))
    return names


def display_words(header: str) -> set[str]:
    start = header.index("kDisplayWords = {")
    body = header[start : header.index("};", start)]
    return set(re.findall(r'"(/[a-z0-9_]+)"', body))


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
    app = root / "src" / "app"
    window = registered(sorted(app.glob("client_app*.cpp")) + sorted(app.glob("client_app*.h")))
    box = registered([app / "box_app.cpp"])
    display = display_words((app / "box_view_input.h").read_text(encoding="utf-8"))
    problems: list[str] = []
    gaps_file = root / "tools" / "data" / "box_commands.txt"
    gaps: set[str] = set()
    for number, line in enumerate(gaps_file.read_text(encoding="utf-8").splitlines(), 1):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(None, 1)
        if len(parts) < 2 or not parts[0].startswith("/"):
            problems.append(f"{gaps_file}:{number}: want `/<command> <why>`: {line}")
            continue
        gaps.add(parts[0])
    for name in sorted(window):
        if name.startswith("/debug_") or name in display or name in box or name in gaps:
            continue
        problems.append(
            f"{name}: the window registers it (src/app/client_app*) but a box does not: register it in both "
            "(app/player_commands.cpp), make it the display's (kDisplayWords, app/box_view_input.h), or list it in "
            "tools/data/box_commands.txt"
        )
    for name in sorted(gaps):
        if name not in window or name in box or name in display:
            problems.append(f"{gaps_file}: {name} no longer applies (not the window's alone): remove its row")
    for p in problems:
        print(p)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
