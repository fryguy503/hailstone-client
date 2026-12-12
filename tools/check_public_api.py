#!/usr/bin/env python3
"""Compare the SDK declarations and versioned Lua names with the reviewed compatibility baseline."""
import argparse
import json
from pathlib import Path
import re
import sys

import migrate_ui_api

ROOT = Path(__file__).resolve().parents[1]
BASELINE = ROOT / "tools/data/public_api.json"
TABLES = {"PluginHostApi", "HailstoneHooks"}


def declaration(text):
    # Keep field names, order, pointer depth, array extents and callback signatures. Ignore source wrapping.
    return re.sub(r"\s*([*(),\[\]])\s*", r"\1", " ".join(text.split()))


def sdk_contract(header):
    """Read the C SDK's named records and callbacks, before the plugin implementation macros."""
    source = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.S).split("#ifndef HAILSTONE_HOST", 1)[0]
    records = {}
    packed = False
    for m in re.finditer(r"#pragma\s+pack\s*\(([^)]*)\)|typedef\s+struct\s+(\w+)\s*\{([^{}]*)\}\s*(\w+)\s*;", source):
        pragma, tag, body, name = m.groups()
        if pragma:
            value = declaration(pragma)
            if value not in ("push,1", "pop") or packed == (value == "push,1"):
                raise ValueError(f"unexpected SDK packing directive: {pragma}")
            packed = value == "push,1"
            continue
        fields = [declaration(f) for f in body.split(";") if f.strip()]
        records[name] = dict(tag=tag, packed=packed, fields=fields)
    if packed or len(records) != len(re.findall(r"typedef\s+struct\s+\w+\s*\{", source)) or not TABLES <= records.keys():
        raise ValueError("incomplete SDK record scan")
    callbacks = {name: declaration(before + after) for before, name, after in
                 re.findall(r"typedef\s+([^;{}]*?)\(\s*\*\s*(\w+)\s*\)(\s*\([^;{}]*\))\s*;", source)}
    numbers = dict(re.findall(r"^#define[ \t]+((?:HS_BULK|HAILSTONE)_\w+)[ \t]+(0x[\da-fA-F]+|\d+)[uUlL]*[ \t]*$",
                              source, re.M))
    return dict(records=records, callbacks=callbacks, numbers=numbers)


def contract(root):
    result = sdk_contract((root / "sdk/hailstone_plugin.h").read_text(encoding="utf-8"))
    catalog = root / "src/app/lua_ui_api.inc"
    migrate_ui_api.catalog(catalog)  # Also reject duplicate bindings and duplicate targets.
    result["ui"] = {f"{module}.{member}": kind for kind, _, module, member in
                    migrate_ui_api.ROW.findall(catalog.read_text(encoding="utf-8"))}
    return result


def changes(old, now):
    for group in ("callbacks", "numbers", "ui"):
        for name, value in old[group].items():
            if now[group].get(name) != value:
                yield f"{group}: removed or changed {name} (was {value})"
    for name, record in old["records"].items():
        new = now["records"].get(name)
        if new is None:
            yield f"missing SDK record {name}"
            continue
        if record["tag"] != new["tag"]:
            yield f"{name}: struct tag changed"
        if record["packed"] != new["packed"]:
            yield f"{name}: packing changed"
        fields = record["fields"]
        for i, field in enumerate(fields):
            if i >= len(new["fields"]) or field != new["fields"][i]:
                yield f"{name}: expected field {i + 1} to be {field}"
                break
        if name not in TABLES and len(fields) < len(new["fields"]):
            yield f"{name}: fixed record grew"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--snapshot", action="store_true", help="print current declarations for review")
    args = parser.parse_args()
    current = contract(ROOT)
    if args.snapshot:
        print(json.dumps(current, sort_keys=True, indent=2))
        return 0
    errors = list(changes(json.loads(BASELINE.read_text(encoding="utf-8")), current))
    for error in errors:
        print(error, file=sys.stderr)
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
