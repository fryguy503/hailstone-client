#!/usr/bin/env python3
"""Compare the SDK declarations and versioned Lua names with the reviewed compatibility baseline."""
import argparse
import json
from pathlib import Path
import re
import sys

import gen_ui_api_docs as docs
import migrate_ui_api

ROOT = Path(__file__).resolve().parents[1]
BASELINE = ROOT / "tools/data/public_api.json"
TABLES = {"PluginHostApi", "HailstoneHooks"}


def declaration(text):
    # Keep field names, order, pointer depth, array extents and callback signatures. Ignore source wrapping.
    return re.sub(r"\s*([*(),\[\]])\s*", r"\1", " ".join(text.split()))


def sdk_contract(header):
    """Read the C SDK's named records and callbacks, before the plugin implementation macros."""
    uncommented = re.sub(r"/\*.*?\*/|//[^\n]*", "", header.replace("\\\n", " "), flags=re.S)
    source = uncommented.split("#ifndef HAILSTONE_HOST", 1)[0]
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
    # Also pin expression-valued flags and string entry names in the included SDK headers.
    for name, value in re.findall(r"^#define[ \t]+((?:HS_BULK|HAILSTONE)_\w+)[ \t]+(\([^\n]+\)|U?INT(?:8|16|32|64)_(?:MIN|MAX))[ \t]*$",
                                  source, re.M):
        numbers[name] = re.sub(r"\s+", "", value)
    strings = dict(re.findall(r'^#define[ \t]+(HAILSTONE_\w+)[ \t]+("(?:\\.|[^"\\\n])*")[ \t]*$', source, re.M))
    enums = {}
    for body in re.findall(r"\benum\s*\w*\s*\{([^{}]*)\}", source):
        for entry in body.split(","):
            if not entry.strip():
                continue
            name, assignment, expression = entry.partition("=")
            if not assignment:
                raise ValueError("SDK enum needs an explicit value: " + name.strip())
            enums[name.strip()] = declaration(expression)
    exports = {}
    # Only declarations in the export macros count. Examples in comments do not.
    for result, name, params in re.findall(r"\bHAILSTONE_API\s+(\w+)\s+(\w+)\s*\(([^)]*)\)", uncommented):
        exports[name] = declaration(f"{result}({params})")
    return dict(records=records, callbacks=callbacks, numbers=numbers, strings=strings, enums=enums, exports=exports)


def loader_contract(source):
    """Pin the names and function pointer types the client uses to call plugin exports."""
    # Many optional callbacks such as OnPulse are only comments in the public SDK.
    masked = docs.masked_cpp(source)
    aliases = dict(re.findall(r"\busing\s+(\w+)\s*=\s*([^;]+);", masked))
    entries = {}
    for match in re.finditer(r'\bsymbol\s*<([^<>;]+)>\s*\(\s*\w+\.lib\s*,\s*"(\w+)"\s*\)', source):
        if masked[match.start()] == " ":
            continue
        pointer, name = match.groups()
        pointer = pointer.strip()
        entries[name] = declaration(aliases.get(pointer, pointer))
    return entries


def mq_contract(header):
    """Use the completion lists, checked against live Lua tables in mq_lua_test.cpp."""
    clean = re.sub(r"/\*.*?\*/|//[^\n]*", "", header, flags=re.S)
    members = {}
    for array, prefix in (("kMqNames", ""), ("kMqWebNames", "web."), ("kMqImguiNames", "imgui."),
                          ("kMqLinkNames", "LinkTypes.")):
        table = re.search(rf"\b{array}\[\]\s*=\s*\{{([^}}]*)\}}", clean)
        if not table:
            raise ValueError("missing mq registration list " + array)
        for item in table[1].rstrip(" \n\t,").split(","):
            member = re.fullmatch(r'\s*"(\w+)"\s*', item)
            if not member or prefix + member[1] in members:
                raise ValueError(f"unexpected {array} entry {item}")
            members[prefix + member[1]] = "member"
    return members


def service_contract(module, strings):
    """Associate each Lua method list with the published name and exact version checked by find_service."""
    masked = docs.masked_cpp(module)
    start = masked.index("{", masked.index("find_service(lua_State* L)"))
    end = docs.body_end(masked, start)
    body = masked[start:end]
    version = re.search(r"lua_tointeger\(L,\s*2\)\s*!=\s*(\d+)\b", body)
    if not version:
        raise ValueError("review Lua service version checks")
    tables = {}
    for table in re.compile(r"\bluaL_Reg\s+(\w+)\[\]\s*=\s*\{").finditer(masked, start, end):
        stop = docs.body_end(masked, table.end() - 1)
        # Read each key regardless of the C++ callback spelling (including template arguments).
        # Reject unrecognized entries rather than silently omitting them from the frozen surface.
        methods = []
        sentinel = False
        for entry in re.compile(r"\{").finditer(masked, table.end(), stop):
            if sentinel:
                raise ValueError("method after Lua service sentinel " + table[1])
            if re.match(r"\{\s*nullptr\s*,\s*nullptr\s*\}", masked[entry.start():stop]):
                sentinel = True
                continue
            key = re.match(r'\{\s*"(\w+)"\s*,', module[entry.start():stop])
            if not key:
                raise ValueError("unrecognized Lua service key in " + table[1])
            methods.append(key[1])
        if not sentinel or not methods or len(methods) != len(set(methods)) or table[1] in tables:
            raise ValueError("unexpected Lua service table " + table[1])
        tables[table[1]] = methods
    services = {}
    for macro, table in re.findall(r"if\s*\(name\s*==\s*(HAILSTONE_SERVICE_\w+)\)\s*return\s+(\w+);", body):
        if macro not in strings or table not in tables:
            raise ValueError("missing Lua service name or method list " + macro)
        service = json.loads(strings[macro])
        for method in tables.pop(table):
            key = f"{service}.{version[1]}.{method}"
            if key in services:
                raise ValueError("duplicate Lua service method " + key)
            services[key] = "function"
    if tables or not services:
        raise ValueError("review Lua service registrations")
    return services


def hailstone_contract(module, canvas):
    """Read the script module separately from the UI packs' hs.UI catalog."""
    members = {}

    def add(name, kind):
        if name in members:
            raise ValueError("duplicate hailstone registration: " + name)
        members[name] = kind

    def registrations(source, function):
        masked = docs.masked_cpp(source)
        start = masked.index("{", masked.index("void " + function + "("))
        end = docs.body_end(masked, start)
        return lambda pattern: (m for m in pattern.finditer(source, start, end) if masked[m.start()] != " ")

    root = registrations(module, "register_hailstone")
    for match in root(docs.PAIR):
        add(match[1], "function")
    # The SDK constants are pinned separately. Check the Lua name maps to the right flag.
    integer = re.compile(r'\bset_int\(\s*L\s*,\s*"(\w+)"\s*,\s*(\w+)\s*\)')
    for match in root(integer):
        add(match[1], "number " + match[2])
    subtable = re.compile(r'\bpush_nameplate_canvas\([^;]+;\s*lua_setfield\(\s*L\s*,\s*-2\s*,\s*"(\w+)"\s*\)')
    version = re.compile(r'\blua_pushinteger\(\s*L\s*,\s*(\w+)\s*\);\s*lua_setfield\(\s*L\s*,\s*-2\s*,\s*"(\w+)"\s*\)')
    for table in root(subtable):
        add(table[1], "table")
        nested = registrations(canvas, "push_nameplate_canvas")
        for match in nested(docs.PAIR):
            add(table[1] + "." + match[1], "function")
        for match in nested(version):
            add(table[1] + "." + match[2], "number " + match[1])
    return members


def ui_contract(source, constants):
    hooks = set(re.findall(r'^\s*UI_HOOK_POLICY\("([\w.]+)"\)', source, re.M))
    members = {}
    for kind, flat, module, name, caps in docs.ROW.findall(source):
        if kind == "CONSTANT":
            detail = constants[flat]["value"]
        else:
            gate = sorted(cap.strip().removeprefix("plugin::") for cap in caps.split("|"))
            detail = "|".join(gate) + (" hookable" if flat in hooks else " closed")
        members[f"{module}.{name}"] = f"{kind} {flat} {detail}"
    return members


def binding_shapes(bindings):
    """Collect review signals from direct Lua stack operations. Delegated behaviors still need runtime tests."""
    result, sources = {}, {}
    for flat, binding in bindings.items():
        path = binding["path"]
        if path not in sources:
            text = path.read_text(encoding="utf-8")
            sources[path] = docs.masked_cpp(text), [0] + [m.end() for m in re.finditer("\n", text)]
        masked, lines = sources[path]
        start = masked.index("{", lines[binding["line"] - 1])
        body = masked[start:docs.body_end(masked, start)]
        reads = re.findall(r"\bluaL?_(check\w+|opt\w+|to\w+|is\w+|type)\s*\(\s*L\s*,\s*([1-9]\d*)\b", body)
        arguments = sorted({index + ":" + action for action, index in reads})
        returns = sorted(set(re.findall(r"\breturn\s+(\d+)\s*;", body)))
        pushes = re.findall(r"\blua_(push\w+|newtable|createtable)\s*\(\s*L\b", body)
        if arguments or returns or pushes:
            result[flat] = (" ".join(arguments) + " -> " + "|".join(returns) + " " + ",".join(pushes)).strip()
    return result


def widget_contract(root):
    """Pin each public widget's host context and flag expression independently of hs.UI."""
    def registration(path, begin, end):
        source = (root / path).read_text(encoding="utf-8")
        return source.split(begin, 1)[1].split(end, 1)[0]

    common = registration("src/ui/lua/lua_imgui.cpp", "void register_ui_api(", 'lua_setglobal(L, "ui")')
    host = registration("src/ui/lua/lua_host.cpp", "register_ui_api(L);", "paint::track_ui_state(L)")
    chat = registration("src/app/chat_tab_bar.cpp", "void register_modern_chat_tabs(", "lua_pop(L, 1)")
    widgets = {}
    for scope, group in (("shared", common.split("luaL_newlib(", 1)[0]), ("pack", host), ("pack", chat)):
        mask = docs.masked_cpp(group)
        for pair in docs.PAIR.finditer(group):
            if mask[pair.start()] == "{":
                widgets[pair[1]] = scope
    mask = docs.masked_cpp(common)
    for table in re.finditer(r'SetInts\(L, "(\w+)", \{', common):
        if mask[table.start()] != "S":
            continue
        end = docs.body_end(mask, table.end() - 1)
        for pair in docs.PAIR.finditer(common, table.end(), end):
            if mask[pair.start()] == "{":
                widgets[f"{table[1]}.{pair[1]}"] = pair[2]
    # The contiguous alphanumeric ranges are registered in loops, covered at runtime too.
    for first, count in (("A", 26), ("0", 10)):
        if f"lua_pushinteger(L, ImGuiKey_{first} + i)" not in mask:
            raise ValueError("review the UI key ranges")
        for i in range(count):
            key = chr(ord(first) + i)
            widgets["Key." + key] = "ImGuiKey_" + key
    return widgets


def contract(root):
    # Included records, the separately versioned upscaler and the main header all ship to authors.
    plugin = (root / "sdk/hailstone_plugin.h").read_text(encoding="utf-8")
    headers = re.findall(r'^#include "(hailstone_\w+\.h)"', plugin, re.M)
    headers.append("hailstone_upscaler.h")
    result = sdk_contract("\n".join([(root / "sdk" / h).read_text(encoding="utf-8") for h in headers] + [plugin]))
    result["loader"] = loader_contract((root / "src/plugin/native_plugins.cpp").read_text(encoding="utf-8"))
    result["mq"] = mq_contract((root / "src/mq/lua_mq.h").read_text(encoding="utf-8"))
    module = (root / "src/mq/lua_hailstone.cpp").read_text(encoding="utf-8")
    result["services"] = service_contract(module, result["strings"])
    result["hailstone"] = hailstone_contract(module,
                                             (root / "src/ui/lua/lua_nameplate_canvas.cpp").read_text(encoding="utf-8"))
    catalog = root / "src/app/lua_ui_api.inc"
    mapping = migrate_ui_api.catalog(catalog)
    bindings, constants = docs.implementation_index(root)
    result["ui"] = ui_contract(catalog.read_text(encoding="utf-8"), constants)
    if len(result["ui"]) != len(mapping):
        raise ValueError("incomplete UI registration scan")
    result["widgets"] = widget_contract(root)
    result["ui_stack"] = binding_shapes({key: value for key, value in bindings.items() if key in mapping})
    calls = {}
    for kind, flat, module, name, _ in docs.ROW.findall(catalog.read_text(encoding="utf-8")):
        if kind == "METHOD":
            path = f"{module}.{name}"
            note = docs.documented_excerpt(bindings.get(flat))
            args = docs.call_parameters(flat, "hs.UI." + path, note)
            calls[path] = "..." if args is None else ",".join(n + ("?" if opt else "") for n, opt in args)
    result["ui_parameters"] = calls
    return result


def changes(old, now):
    for group in ("callbacks", "numbers", "strings", "enums", "exports", "loader", "hailstone", "mq", "services",
                  "ui", "widgets", "ui_stack", "ui_parameters"):
        for name, value in old.get(group, {}).items():
            if now.get(group, {}).get(name) != value:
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
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--snapshot", action="store_true", help="print current declarations for review")
    mode.add_argument("--update", action="store_true", help="add compatible declarations to the baseline")
    args = parser.parse_args()
    current = contract(ROOT)
    if args.snapshot:
        print(json.dumps(current, sort_keys=True, indent=2))
        return 0
    baseline = json.loads(BASELINE.read_text(encoding="utf-8"))
    errors = list(changes(baseline, current))
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        return 1
    if baseline != current:
        if not args.update:
            print("Public API additions need a baseline update. Run python3 tools/check_public_api.py --update "
                  "and review the diff.", file=sys.stderr)
            return 1
        BASELINE.write_text(json.dumps(current, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    sys.exit(main())
