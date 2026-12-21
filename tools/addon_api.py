#!/usr/bin/env python3
"""Search Hailstone's reviewed add-on API or check the exact names your add-on needs."""
import argparse
import difflib
import json
from pathlib import Path
import re
import sys

BASELINE = Path(__file__).resolve().parent / "data/public_api.json"


def field_names(declaration):
    callback = re.search(r"\(\*(\w+)\)", declaration)
    if callback:
        yield callback[1]
        return
    # A single declaration may define several fields, including multiple arrays.
    for part in declaration.split(","):
        field = re.search(r"(\w+)(?:\[[^\]]*\])*$", part)
        if not field:
            raise ValueError(f"unrecognized SDK field {part}")
        yield field[1]


def catalog(snapshot):
    """A qualified name maps to its printable contract. Retain the position of each SDK declaration."""
    entries = {}
    for group, prefix in (("mq", "mq"), ("hailstone", "hailstone"), ("services", "service"),
                          ("widgets", "ui"), ("loader", "loader"), ("strings", "sdk"), ("numbers", "sdk"),
                          ("enums", "sdk"), ("callbacks", "sdk"), ("exports", "sdk")):
        for name, detail in snapshot.get(group, {}).items():
            entries[f"{prefix}.{name}"] = detail
    params = snapshot.get("ui_parameters", {})
    for name, detail in snapshot.get("ui", {}).items():
        signature = f"({params[name]}) " if name in params else ""
        entries["hs.UI." + name] = signature + detail
    for name, record in snapshot["records"].items():
        layout = ("packed " if record["packed"] else "") + "struct " + record["tag"]
        entries["sdk." + name] = layout + " { " + "; ".join(record["fields"]) + "; }"
        for index, declaration in enumerate(record["fields"], 1):
            for field in field_names(declaration):
                entries[f"sdk.{name}.{field}"] = f"{layout} #{index} {declaration}"
    return entries


def load(path):
    return catalog(json.loads(path.read_text(encoding="utf-8")))


def check(entries, names, previous=None):
    for name in names:
        if name not in entries:
            near = difflib.get_close_matches(name, entries, n=3)
            hint = " (similar names: " + ", ".join(near) + ")" if near else ""
            yield name + " missing" + hint
        elif previous is not None:
            if name not in previous:
                yield name + " missing from reference"
            elif previous[name] != entries[name]:
                yield f"{name} changed from {previous[name]} to {entries[name]}"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--snapshot", type=Path, default=BASELINE, help="target public_api.json")
    parser.add_argument("--json", action="store_true", help="emit a JSON object with entries and errors")
    actions = parser.add_subparsers(required=True, dest="action")
    search = actions.add_parser("find", help="search names case-insensitively")
    search.add_argument("text", nargs="?", default="", help="part of a qualified name, blank for all")
    verify = actions.add_parser("check", help="check exact qualified names")
    verify.add_argument("names", nargs="+", help="names from find, e.g. mq.delay sdk.PluginHostApi.get_service")
    verify.add_argument("--against", type=Path, help="require the same declarations as in this reference snapshot")
    args = parser.parse_args(argv)
    try:
        entries = load(args.snapshot)
        if args.action == "find":
            matches = {k: v for k, v in entries.items() if args.text.casefold() in k.casefold()}
            errors = [] if matches else ["no matching names"]
        else:
            matches = {k: entries[k] for k in args.names if k in entries}
            errors = list(check(entries, args.names, load(args.against) if args.against else None))
    except (OSError, ValueError, KeyError, TypeError, AttributeError) as error:
        parser.error(f"cannot read API snapshot: {error}")
    if args.json:
        print(json.dumps(dict(entries=matches, errors=errors), sort_keys=True, indent=2))
    else:
        for name, detail in sorted(matches.items()):
            print(f"{name}\t{detail}")
        for error in errors:
            print(error, file=sys.stderr)
    return int(bool(errors))


if __name__ == "__main__":
    raise SystemExit(main())
