#!/usr/bin/env python3
"""Makes a Hailstone add-on's packages and its manifest, hailstone-addon.txt (docs/addons.md).

A script is one folder (its init.lua at the top); a plugin is one folder for each platform it is built for, each
with its library (<name>.so, <name>.dll or <name>.dylib) at the top and its windows in ui/<pack>/; a tool (a program
of its own) is one folder for each platform, with its program (<name>, <name>.exe on Windows) and its libraries at
the top and its data anywhere; an upscaler (sdk/hailstone_upscaler.h) is one folder for each platform, with its
provider (<name>.dll, <name>.so, <name>.dylib) and the libraries it loads at the top and data anywhere. UI packs use
one portable folder containing ui/<pack>/ui.ini plus presentation Lua/assets and optional notices; they require no
startup script. A hosted add-on (one a plugin runs, as HSMono runs .NET scripts) names its host and the host's slot,
and is one folder for any platform (--dir: .NET assemblies and data), one for each platform (--platform: native
libraries too), or both; a plugin offers a slot with --hosts, and brings libraries of its own besides its one (a
runtime it loads itself) in a folder named with --bundles. An animation pack is one folder for any platform, with
each model's clips (<CODE>.glb, or <CODE>.hsglb sealed by hailstone_sign seal-pack, whose key goes in with
--pack-key) and manifests (<CODE>.ini) at the top. A scene (behind character select) is one folder for any platform,
with scene.txt and the .glb and .dds files it names at the top. Upload everything in --out to a GitHub release of the add-on's repository: the client finds the manifest as the newest
release's asset and the packages beside it.

usage:
  tools/make_addon.py --name autoloot --kind script --version 1.3.0 --caps read,events,actions \\
      --required-tlos Me,Target --suggested-tlos Spawn \\
      --dir path/to/autoloot --out release/
  tools/make_addon.py --name MQ2Hud --kind plugin --version 2.0.0 --caps read,ui \\
      --required-tlos Me --suggested-tlos none \\
      --platform linux-x64=build-linux/MQ2Hud --platform windows-x64=build-win/MQ2Hud --out release/
  tools/make_addon.py --name texstudio --kind tool --version 1.0.0 \
      --platform linux-x64=dist/linux --platform windows-x64=dist/windows --out release/
  tools/make_addon.py --name xess --kind upscaler --version 1.0.0 \
      --platform windows-x64=dist/windows --out release/
  tools/make_addon.py --name hsmono --kind plugin --version 10.2.0 --caps read,commands,actions,ui \
      --hosts apps=managed,native --bundles runtime/mono=managed,native \
      --platform linux-x64=dist/linux --platform windows-x64=dist/windows --out release/
  tools/make_addon.py --name e3 --kind hosted --version 4.1.0 --host hsmono:10.2.0@owner/hsmono --slot apps \
      --dir dist/e3-any --platform windows-x64=dist/e3-windows --out release/
  build/hailstone_sign seal-pack pack.key animations/mypack sealed/mypack       (an animation pack, sealed)
  tools/make_addon.py --name mypack --kind animation --version 1.0.0 --pack-key pack.key \
      --dir sealed/mypack --out release/
  tools/make_addon.py --name harbour --kind scene --version 1.0.0 --dir select-scenes/harbour --out release/

Optional: --author, --title (the name players see, at most 60 bytes; --name stays the identity), --description,
--notes (the release's page), --min-client (the oldest Hailstone it needs), a
script's or plugin's --required-tlos and --suggested-tlos (left out: a warning, and the client shows them as unknown),
and its --requires and --wants, once for each other add-on it needs or can use: NAME[:VERSION][@SOURCE], as
--requires buffcore:1.2.0 or --wants mapmarks@owner/mapmarks (SOURCE only when the add-on index does not list it).
Then sign it, if you want players' clients to refuse versions signed by anyone else:
  build/hailstone_sign keygen <secret-key-file>          (once; keep the file off GitHub)
  build/hailstone_sign sign <secret-key-file> release/hailstone-addon.txt

Files whose name starts with '.' are left out; a link is stored as the file or folder it points to, which must lie
inside the folder; --out may not lie inside a package's folder. The zips are made
the same way each time (sorted, dated 1980-01-01), so an unchanged package keeps its hash. What a package may hold is checked again by the client.
"""
import argparse
import hashlib
import os
import re
import sys
import zipfile

MANIFEST = "hailstone-addon.txt"
# core/version.cpp parse_version: no leading zeros in the three numbers or a numeric pre-release field.
VERSION = re.compile(r"^v?(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)(-(0|[1-9]\d*|\d*[A-Za-z-][0-9A-Za-z-]*)(\.(0|[1-9]\d*|\d*[A-Za-z-][0-9A-Za-z-]*))*)?(\+[0-9A-Za-z-]+(\.[0-9A-Za-z-]+)*)?$")
NAME = re.compile(r"^[A-Za-z0-9][A-Za-z0-9_-]{0,31}$")
PLATFORM = re.compile(r"^[a-z0-9_-]{1,32}$")
PACK_KEY = re.compile(r"^[0-9A-Fa-f]{64}$")
NOTICES = {"LICENSE", "LICENSE.md", "NOTICE", "NOTICE.md", "README.md"}
TLO_NAME = re.compile(r"[A-Za-z0-9_][A-Za-z0-9_-]*")
MAX_TLO_LIST = 8192  # core/addon_manifest.cpp
MAX_TEXT = 200  # core/addon_manifest.cpp kMaxText: a line of shown text
MAX_TITLE = 60  # core/addon_manifest.h kMaxAddonTitle
CAPS = {"read", "commands", "target", "actions", "move", "chat", "events", "ui", "packets", "extend", "login", "net",
        "web", "all"}
PROGRAMS = (".exe", ".dll", ".so", ".dylib", ".com", ".bat", ".cmd", ".ps1", ".sh", ".asi", ".flt", ".py", ".js",
            ".vbs", ".scr", ".msi", ".jar", ".app")
LIBRARY = {"linux": ".so", "windows": ".dll", "macos": ".dylib", "web": ".wasm"}
VERSIONED_SO = re.compile(r"^[^/]+\.so(\.[0-9]+)+$")


def is_side_module(path):
    """core/binary_header.cpp wasm(): version 1, and "dylink.0" the first section."""
    with open(path, "rb") as f:
        head = f.read(32)
    return re.match(rb"\0asm\x01\0\0\0\0[\x80-\xff]{0,4}[\0-\x7f]\x08dylink\.0", head, re.DOTALL) is not None


def tool_program(name, platform):
    return name + (".exe" if platform.startswith("windows-") else "")


def is_windows_device_name(part):
    """core/windows_names.h is_windows_device_name: CON, PRN, AUX, NUL, CONIN$, CONOUT$, COM1-9, LPT1-9 (and COM / LPT
    with a superscript 1, 2 or 3), in any case, with any extension."""
    stem = "".join(c.lower() if c < "\x80" else c for c in part.split(".", 1)[0]).rstrip(" ")  # ASCII case only
    if stem in ("con", "prn", "aux", "nul", "conin$", "conout$"):
        return True
    if not stem.startswith(("com", "lpt")):
        return False
    digit = stem[3:]
    return (len(digit) == 1 and "1" <= digit <= "9") or digit in ("\u00b9", "\u00b2", "\u00b3")


def is_safe_zip_path(name):
    """core/zip_read.cpp is_safe_zip_path, which the client applies to every name in a package: relative, '/'
    separators, no control character, '\\' or ':', no empty, '.' or '..' part, and no part Windows would store under
    another name or open as a device (a trailing '.' or ' ', aux.lua)."""
    if not name or name.startswith("/"):
        return False
    if any(ord(c) < 0x20 or ord(c) == 0x7F or c in "\\:" for c in name):
        return False
    for part in (name[:-1] if name.endswith("/") else name).split("/"):
        if part in ("", ".", ".."):
            return False
        if part.endswith((".", " ")) or is_windows_device_name(part):
            return False
    return True


def within(path, folder):
    path, folder = os.path.realpath(path), os.path.realpath(folder)
    return path == folder or path.startswith(folder.rstrip(os.sep) + os.sep)


def files_under(root):
    """Every file under root, as '/'-separated names relative to it, sorted; dotfiles and dot-folders left out. A link is stored as the file or folder it points to when that is
    inside root; one that leads out of root, to no file, or back into a folder holding it stops the tool."""
    out = []

    def walk(folder, holding):
        real = os.path.realpath(folder)
        if real in holding:
            sys.exit(f"{folder}: a link to a folder that holds it")
        holding = holding | {real}
        for name in sorted(os.listdir(folder)):
            if name.startswith("."):
                continue
            full = os.path.join(folder, name)
            if os.path.islink(full) and not within(full, root):
                sys.exit(f"{full}: a link out of {root}; copy what it points to in")
            if os.path.isdir(full):
                walk(full, holding)
                continue
            if os.path.islink(full) and not os.path.isfile(full):
                sys.exit(f"{full}: a link to no file")
            out.append(os.path.relpath(full, root).replace(os.sep, "/"))

    walk(root, frozenset())
    return sorted(out)


def pe_il_only(path):
    """core/binary_header.cpp pe_il_only: a PE image whose CLI header has COMIMAGE_FLAGS_ILONLY, a .NET assembly that
    runs wherever its runtime does."""
    import struct
    try:
        with open(path, "rb") as f:
            b = f.read()
        if b[:2] != b"MZ":
            return False
        at = struct.unpack_from("<I", b, 0x3C)[0]
        if b[at:at + 4] != b"PE\0\0":
            return False
        coff = at + 4
        sections, = struct.unpack_from("<H", b, coff + 2)
        optional_size, characteristics = struct.unpack_from("<HH", b, coff + 16)
        if not characteristics & 0x2000:  # IMAGE_FILE_DLL
            return False
        optional = coff + 20
        magic, = struct.unpack_from("<H", b, optional)
        count_at = {0x10B: 92, 0x20B: 108}.get(magic)
        if count_at is None:
            return False
        directories, = struct.unpack_from("<I", b, optional + count_at)
        if directories < 15 or optional_size < count_at + 4 + 15 * 8:
            return False
        rva, size = struct.unpack_from("<II", b, optional + count_at + 4 + 14 * 8)
        if rva == 0 or size < 20:
            return False
        table = optional + optional_size
        for i in range(min(sections, 96)):
            vsize, vaddr, raw_size, raw_at = struct.unpack_from("<IIII", b, table + i * 40 + 8)
            if vaddr <= rva < vaddr + max(vsize, raw_size):
                if rva - vaddr + 20 > raw_size:
                    return False
                flags, = struct.unpack_from("<I", b, raw_at + rva - vaddr + 16)
                return bool(flags & 1)
        return False
    except (OSError, struct.error):
        return False


def bundle_of(bundles, f):
    """core/addon_manifest.cpp addon_bundle_of: the (folder, what) of --bundles that f lies in, in any case."""
    for b, what in bundles:
        if f.lower().startswith(b.lower() + "/"):
            return b, what
    return None


def check(name, kind, files, platform, folder=None, bundles=()):
    """The client's own rules (app/addon_install.cpp unpack_addon), so a mistake shows here, not on a player's
    machine."""
    lowered = set()
    for f in files:
        if not is_safe_zip_path(f):
            sys.exit(f"{f}: a name the client refuses (a '\\', ':' or control character, a part ending in '.' or ' ', "
                     "or a Windows device name such as aux or nul)")
        if f.lower() in lowered:
            sys.exit(f"{f}: two files differ only in case")
        lowered.add(f.lower())
    # A versioned shared library (libfoo.so.1) is a library like any other: no script holds one, and a plugin holds
    # only its own library (docs/addons.md "What it holds"). The client takes it for data, since it never loads it
    # and does not make it runnable, so this is stricter than the client: it is a packaging mistake either way.
    def is_program(f):
        low = f.lower()
        return low.endswith(PROGRAMS) or bool(VERSIONED_SO.match(low.rsplit("/", 1)[-1]))

    if kind == "animation":
        clips = sealed = False
        for f in files:
            if f in NOTICES or f == "pack.ini":
                continue
            if not re.fullmatch(r"[A-Z0-9_]+\.(glb|hsglb|ini)", f):
                sys.exit(f"{f}: expected an uppercase model code and .glb, .hsglb or .ini, pack.ini or a notice")
            if f.endswith(".glb"):
                clips = True
            elif f.endswith(".hsglb"):
                clips = sealed = True
        if not clips:
            sys.exit(f"{folder}: no clips (<CODE>.glb or <CODE>.hsglb)")
        return sealed

    if kind == "scene":
        # app/addon_install.cpp unpack_scene, which also loads the scene
        if name.lower() in ("hailstone", "original"):
            sys.exit(f"{name}: display.select_scene has its own meaning for it; pick another name")
        for f in files:
            if f not in NOTICES and not (f == "scene.txt" or re.fullmatch(r"[^/A-Z]+\.(glb|dds)", f)):
                sys.exit(f"{f}: expected scene.txt, .glb and .dds files in lower case at the top, or a notice")
        if "scene.txt" not in files:
            sys.exit(f"{folder}: no scene.txt")
        return

    if kind == "ui":
        packs, manifests = {}, set()
        paths = {}
        for f in files:
            components = f.split("/")
            for count in range(1, len(components) + 1):
                prefix = "/".join(components[:count])
                role = count == len(components)
                previous = paths.setdefault(prefix.lower(), (prefix, role))
                if previous[0] != prefix:
                    sys.exit(f"{f}: UI path components differ only in case")
                if previous[1] != role:
                    sys.exit(f"{f}: a UI path is both a file and a directory")
            if is_program(f):
                sys.exit(f"{f}: a UI package holds presentation Lua and assets, no programs")
            if f in {"LICENSE", "NOTICE", "NOTICE.md", "README.md"}:
                continue
            parts = f.split("/", 2)
            if len(parts) != 3 or parts[0] != "ui" or not NAME.fullmatch(parts[1]):
                sys.exit(f"{f}: UI files go in ui/<pack>/ with a safe pack name")
            key = parts[1].lower()
            if key in packs and packs[key] != parts[1]:
                sys.exit(f"{f}: UI pack folders differ only in case")
            packs[key] = parts[1]
            if parts[2] == "ui.ini":
                manifests.add(key)
        if not packs or manifests != set(packs):
            sys.exit("every UI pack has ui/<pack>/ui.ini")
        return
    if kind == "hosted":
        # app/addon_install.cpp unpack_hosted: libraries sorted by their header, the host's slot deciding which it
        # takes (the client checks that against the installed host); no Lua, no programs.
        for f in files:
            low = f.lower()
            if low.endswith(".lua"):
                sys.exit(f"{f}: a hosted add-on holds no Lua")
            is_lib = low.endswith((".dll", ".so", ".dylib")) or VERSIONED_SO.match(low.rsplit("/", 1)[-1])
            if not is_lib and low.endswith(PROGRAMS):
                sys.exit(f"{f}: a hosted add-on holds .NET assemblies, libraries and data, no programs")
            if is_lib and platform == "any" and not (low.endswith(".dll") and pe_il_only(os.path.join(folder, *f.split("/")))):
                sys.exit(f"{f}: native code goes in a package for one platform (--platform), not --dir")
        return
    if kind == "script":
        if "init.lua" not in files:
            sys.exit("a script has init.lua at its top")
        for f in files:
            if is_program(f):
                sys.exit(f"{f}: a script may hold Lua and data, no programs")
        return
    lib = LIBRARY.get(platform.split("-", 1)[0])
    if not lib:
        sys.exit(f"{platform}: not a platform Hailstone has plugins for")
    if lib == ".wasm":
        if platform != "web-wasm32":
            sys.exit(f"{platform}: the browser build's platform is web-wasm32")
        if kind != "plugin":
            sys.exit(f"{platform}: a browser runs plugins, no {kind}")
    if kind == "upscaler":
        provider = f"{name}{lib}"
        if provider not in files:
            sys.exit(f"{platform}: the package has its provider at its top, {provider}")
        for f in files:
            low = f.lower()
            is_lib = low.endswith(lib) or (lib == ".so" and VERSIONED_SO.match(low.rsplit("/", 1)[-1]))
            if is_lib:
                if "/" in f:
                    sys.exit(f"{f}: an upscaler's libraries go at its top, beside its provider")
                continue
            if low.endswith(PROGRAMS):
                sys.exit(f"{f}: an upscaler may hold its provider, the libraries it loads for {platform} and data, "
                         "nothing else that runs")
        return
    if kind == "tool":
        program = tool_program(name, platform)
        if program not in files:
            sys.exit(f"{platform}: the package has its program at its top, {program}")
        for f in files:
            low = f.lower()
            is_lib = low.endswith(lib) or (lib == ".so" and VERSIONED_SO.match(low))
            if f == program:
                continue
            if is_lib:
                if "/" in f:
                    sys.exit(f"{f}: a tool's libraries go at its top, beside its program")
                continue
            if low.endswith(PROGRAMS) or VERSIONED_SO.match(low.rsplit("/", 1)[-1]):
                sys.exit(f"{f}: a tool may hold its one program, its libraries for {platform} and data, nothing "
                         "else that runs")
        return
    # Its bundled folders (app/addon_install.cpp, a plugin's package): libraries sorted by their header, as a hosted
    # add-on's are; data; no Lua, no programs.
    for f in files:
        b = bundle_of(bundles, f)
        if not b:
            continue
        low = f.lower()
        if low.endswith(".lua"):
            sys.exit(f"{f}: {b[0]} holds libraries and data, no Lua (Lua goes in ui/<pack>/)")
        is_lib = low.endswith((".dll", ".so", ".dylib")) or VERSIONED_SO.match(low.rsplit("/", 1)[-1])
        if not is_lib:
            if low.endswith(PROGRAMS):
                sys.exit(f"{f}: a plugin may hold libraries in {b[0]}, no programs")
            continue
        managed = low.endswith(".dll") and pe_il_only(os.path.join(folder, *f.split("/")))
        if managed and "managed" not in b[1]:
            sys.exit(f"{f} is a .NET assembly, and --bundles {b[0]} takes none")
        if not managed and "native" not in b[1]:
            sys.exit(f"{f} is native code, and --bundles {b[0]} takes none")
    files = [f for f in files if not bundle_of(bundles, f)]
    libs = [f for f in files if f.lower().endswith(lib)]
    # In any case, as the client compares a plugin's library with its name (HSMono.dll for hsmono).
    if [f.lower() for f in libs] not in ([f"{name}{lib}".lower()], [f"lib{name}{lib}".lower()]):
        sys.exit(f"{platform}: the package has exactly one library at its top, {name}{lib} (found {libs or 'none'})")
    if lib == ".wasm" and not is_side_module(os.path.join(folder, libs[0])):
        sys.exit(f"{platform}: {libs[0]} is not a WebAssembly side module (docs/web.md \"Plugins\")")
    for f in files:
        low = f.lower()
        if low.endswith(".lua") and not low.startswith("ui/"):
            sys.exit(f"{f}: a plugin's Lua goes in ui/<pack>/")
        if is_program(f) and f not in libs:
            sys.exit(f"{f}: a plugin may hold its one library, its windows and data, no other programs")


def make_zip(path, root, names, runnable=()):
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for name in names:
            full = os.path.join(root, *name.split("/"))
            info = zipfile.ZipInfo(name, date_time=(1980, 1, 1, 0, 0, 0))
            info.create_system = 3
            info.external_attr = (0o100000 | (0o755 if name in runnable else 0o644)) << 16
            info.compress_type = zipfile.ZIP_DEFLATED
            with open(full, "rb") as f:
                z.writestr(info, f.read(), compress_type=zipfile.ZIP_DEFLATED, compresslevel=9)
    if os.path.getsize(path) >= 0xFFFFFFFF:
        sys.exit(f"{path}: 4 GiB or more (the client reads no zip64)")


def digest(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def one_line(text, what, limit=MAX_TEXT):
    if any(ord(c) < 32 or ord(c) == 127 for c in text) or len(text.encode("utf-8")) > limit:
        sys.exit(f"--{what}: one line of at most {limit} bytes")
    return text


def tlo_list(value, option):
    if value is None:
        # Optional, as older releases are: no line, and Server Management shows the dependencies as unknown.
        print(f"warning: no {option}; the manifest declares no such list, and Server Management will show it as "
              "unknown (use none for an empty list)", file=sys.stderr)
        return None
    value = value.strip(" \t")
    if value.lower() == "none":
        return []
    names = [name for name in re.split(r"[, \t]+", value) if name]
    invalid_name = any(not TLO_NAME.fullmatch(name) or name.lower() == "none" for name in names)
    if len(value) > MAX_TLO_LIST or not names or invalid_name:
        sys.exit(f"{option}: use exact TLO root names (for example Me,Target), or none (at most {MAX_TLO_LIST} bytes)")
    roots = {}
    for name in names:
        roots.setdefault(name.lower(), name)
    return list(roots.values())


MAX_CFG_LINES = 4  # core/addon_manifest.h kMaxAddonCfgLines
CFG_LINE = re.compile(r"^/[A-Za-z][ -~]{0,198}$")  # addon_cfg_line_ok: one command, printable ASCII, 200 bytes


def cfg_lines(values, kind):
    """--ingame's commands, for the manifest's ingame records."""
    if values and kind not in ("script", "plugin", "hosted"):
        sys.exit("--ingame is only for a script, a plugin or a hosted add-on")
    if len(values) > MAX_CFG_LINES:
        sys.exit(f"--ingame: at most {MAX_CFG_LINES} lines")
    out = []
    for value in values:
        line = value.strip(" \t")
        if not CFG_LINE.fullmatch(line):
            sys.exit(f"--ingame {value!r}: one command (/mono e3), printable ASCII of at most 200 bytes")
        if line.lower() in (had.lower() for had in out):
            sys.exit(f"--ingame {line}: given twice")
        out.append(line)
    return out


MAX_DEPENDENCIES = 16  # core/addon_dependency.h kMaxAddonDependencies
SOURCE = re.compile(r"^[A-Za-z0-9-]{1,39}/[A-Za-z0-9._-]{1,100}([@#][A-Za-z0-9._/-]{1,200})?$")


def dependency_words(spec, flag, own_name, seen):
    """NAME[:VERSION][@SOURCE] as the manifest's words: "NAME [VERSION] [SOURCE]" (core/addon_dependency.h)."""
    name_version, _, source = spec.partition("@")
    name, _, version = name_version.partition(":")
    if not NAME.match(name):
        sys.exit(f"{flag} {spec}: the add-on's name is 1 to 32 letters, digits, '-' and '_'")
    if name.lower() == own_name.lower():
        sys.exit(f"{flag} {spec}: an add-on does not name itself")
    if name.lower() in seen:
        sys.exit(f"{flag} {spec}: {name} is named twice")
    seen.add(name.lower())
    if version and not VERSION.match(version):
        sys.exit(f"{flag} {spec}: {version} is not a version (1.2.3, 1.2.3-beta.1)")
    if source and not SOURCE.match(source):
        sys.exit(f"{flag} {spec}: the source is owner/repo, owner/repo@tag or owner/repo#branch on GitHub")
    return " ".join(w for w in (name, version, source) if w)


def argument_parser():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--name", required=True)
    ap.add_argument("--kind", required=True,
                    choices=["script", "plugin", "tool", "upscaler", "ui", "hosted", "animation", "scene"])
    ap.add_argument("--pack-key", help="an animation pack's key for its sealed files: 64 hex digits, or the file "
                    "hailstone_sign pack-key made")
    ap.add_argument("--version", required=True)
    ap.add_argument("--caps", default="", help="what it needs: read,ui,actions ... (docs/plugins.md); tool/upscaler/UI packages none")
    ap.add_argument("--required-tlos", help="essential TLO roots, or none (scripts and plugins; omitted: unknown)")
    ap.add_argument("--suggested-tlos", help="TLO roots for optional features, or none (scripts and plugins; omitted: unknown)")
    ap.add_argument("--requires", action="append", default=[],
                    help="another add-on it needs, NAME[:VERSION][@SOURCE], once for each (scripts and plugins)")
    ap.add_argument("--wants", action="append", default=[],
                    help="another add-on it can use, NAME[:VERSION][@SOURCE], once for each (scripts and plugins)")
    ap.add_argument("--ingame", action="append", default=[], metavar="COMMAND",
                    help="an InGame.cfg line to ask the player to add after the install, as '/mono e3'; once for each "
                         "(scripts, plugins and hosted add-ons)")
    ap.add_argument("--host", help="a hosted add-on's host plugin, NAME[:VERSION][@SOURCE]")
    ap.add_argument("--slot", help="a hosted add-on's slot in its host (the host's --hosts)")
    ap.add_argument("--hosts", action="append", default=[],
                    help="a plugin's SLOT=managed,native: a folder it takes hosted add-ons into, once for each")
    ap.add_argument("--bundles", action="append", default=[],
                    help="a plugin's FOLDER=managed,native: a folder of its package holding libraries besides its own "
                         "(a runtime it loads itself), once for each")
    ap.add_argument("--dir", help="a script's, UI package's, animation pack's, scene's or hosted add-on's folder for any platform")
    ap.add_argument("--platform", action="append", default=[], help="a plugin's, a tool's or an upscaler's PLATFORM=FOLDER, once for each")
    ap.add_argument("--author", default="")
    ap.add_argument("--title", default="", help="the name players see beside the short name (at most 60 bytes); "
                    "display only, --name stays the identity")
    ap.add_argument("--description", default="")
    ap.add_argument("--removal-reason", help="ask installed users to remove this add-on, with the given reason")
    ap.add_argument("--notes", default="", help="the release's page")
    ap.add_argument("--min-client", default="", help="the oldest Hailstone it works with")
    ap.add_argument("--autoload", action="store_true", help="managed Lua add-on: activate after installation, controlled in Add-ons")
    ap.add_argument("--out", required=True)
    return ap


def main():
    a = argument_parser().parse_args()
    ingame = cfg_lines(a.ingame, a.kind)
    if a.autoload and a.kind != "script":
        sys.exit("--autoload is only for a managed Lua add-on (--kind script)")
    if not NAME.match(a.name):
        sys.exit(f"{a.name}: 1 to 32 letters, digits, '-' and '_', starting with a letter or digit")
    for v in (a.version, a.min_client or "0.0.0"):
        if not VERSION.match(v):
            sys.exit(f"{v}: not a version (1.2.3, 1.2.3-beta.1)")
    caps = [c.strip().lower() for c in a.caps.replace(" ", ",").split(",") if c.strip() and c.strip() != "none"]
    if a.kind in ("tool", "ui", "hosted", "animation", "scene"):
        if caps:
            sys.exit(f"--caps: a {a.kind} package asks for none")
    elif a.kind == "upscaler":
        if caps:
            sys.exit("--caps: an upscaler asks for none (it sees only the frames it upscales)")
    elif not caps or any(c not in CAPS for c in caps):
        sys.exit(f"--caps: some of {', '.join(sorted(CAPS))}")
    managed = a.kind in ("script", "plugin")
    if managed:
        required_tlos = tlo_list(a.required_tlos, "--required-tlos")
        required_names = {name.lower() for name in required_tlos or []}
        suggested_tlos = tlo_list(a.suggested_tlos, "--suggested-tlos")
        if suggested_tlos is not None and required_tlos is not None:
            suggested_tlos = [name for name in suggested_tlos if name.lower() not in required_names]
    elif a.required_tlos is not None or a.suggested_tlos is not None:
        sys.exit("--required-tlos and --suggested-tlos are only for scripts and plugins")
    dependencies = []  # (record, words)
    if (a.requires or a.wants) and not managed and a.kind != "hosted":
        sys.exit("--requires and --wants are only for scripts, plugins and hosted add-ons")
    seen_dependencies = set()
    if a.kind == "hosted":
        if not a.host or not a.slot:
            sys.exit("a hosted add-on takes --host and --slot")
        if not NAME.match(a.slot):
            sys.exit(f"--slot {a.slot}: 1 to 32 letters, digits, '-' and '_'")
        dependencies.append(("host", dependency_words(a.host, "--host", a.name, seen_dependencies)))
    elif a.host or a.slot:
        sys.exit("--host and --slot are only for a hosted add-on")
    hosts = []
    if a.hosts and a.kind != "plugin":
        sys.exit("--hosts is only for a plugin")
    for spec in a.hosts:
        slot, _, what = spec.partition("=")
        words = what.split(",")
        if not NAME.match(slot) or not what or any(w not in ("managed", "native") for w in words) or \
                len(set(words)) != len(words):
            sys.exit(f"--hosts {spec}: SLOT=managed, SLOT=native or SLOT=managed,native")
        if slot.lower() in (h.lower() for h, _ in hosts):
            sys.exit(f"--hosts {slot}: given twice")
        hosts.append((slot, ",".join(w for w in ("managed", "native") if w in words)))
    if len(hosts) > 4:
        sys.exit("--hosts: at most 4 slots")
    bundles = []
    if a.bundles and a.kind != "plugin":
        sys.exit("--bundles is only for a plugin")
    for spec in a.bundles:
        folder, _, what = spec.partition("=")
        words = what.split(",")
        parts = folder.split("/")
        if not 1 <= len(parts) <= 3 or not all(NAME.match(p) for p in parts) or not what or \
                any(w not in ("managed", "native") for w in words) or len(set(words)) != len(words):
            sys.exit(f"--bundles {spec}: FOLDER=managed, FOLDER=native or FOLDER=managed,native "
                     "(FOLDER: 1 to 3 names joined by /)")
        if parts[0].lower() == "ui":
            sys.exit(f"--bundles {folder}: ui/ holds the plugin's windows")
        if parts[0].lower() in (h.lower() for h, _ in hosts):
            sys.exit(f"--bundles {folder}: {parts[0]} is a slot for hosted add-ons (--hosts)")
        for other, _ in bundles:
            o, f = other.lower(), folder.lower()
            if o == f or f.startswith(o + "/") or o.startswith(f + "/"):
                sys.exit(f"--bundles {folder}: overlaps {other}")
        bundles.append((folder, ",".join(w for w in ("managed", "native") if w in words)))
    if len(bundles) > 4:
        sys.exit("--bundles: at most 4 folders")
    for record, specs in (("requires", a.requires), ("wants", a.wants)):
        for spec in specs:
            dependencies.append((record, dependency_words(spec, f"--{record}", a.name, seen_dependencies)))
    if len(dependencies) > MAX_DEPENDENCIES:  # (the host counts)
        sys.exit(f"--requires and --wants: at most {MAX_DEPENDENCIES} other add-ons")
    if a.notes and (not a.notes.startswith(("https://", "http://")) or any(c.isspace() for c in a.notes)):
        sys.exit("--notes: an http(s) address")
    if a.notes:
        one_line(a.notes, "notes")
    removal_reason = None
    if a.removal_reason is not None:
        removal_reason = one_line(a.removal_reason.strip(" \t"), "removal-reason")
        if not removal_reason:
            sys.exit("--removal-reason: a reason is required")

    builds = []  # (platform, folder)
    if a.kind in ("script", "ui", "animation", "scene"):
        if not a.dir or a.platform:
            sys.exit(f"a {a.kind} takes --dir (and no --platform)")
        builds.append(("any", a.dir))
    else:
        if a.kind == "hosted":
            if not a.dir and not a.platform:
                sys.exit("a hosted add-on takes --dir, --platform PLATFORM=FOLDER, or both")
            if a.dir:
                builds.append(("any", a.dir))
        elif a.dir or not a.platform:
            sys.exit(f"a {a.kind} takes --platform PLATFORM=FOLDER, once for each platform (and no --dir)")
        for p in a.platform:
            plat, _, folder = p.partition("=")
            if not PLATFORM.match(plat) or plat == "any" or not folder:
                sys.exit(f"--platform {p}: PLATFORM=FOLDER, as linux-x64=build/MQ2Hud")
            # One package a platform: a second would write the same zip over the first and leave two package lines,
            # the first with the overwritten zip's hash.
            if any(plat == seen for seen, _ in builds):
                sys.exit(f"--platform {plat}: given twice (one folder a platform)")
            builds.append((plat, folder))
    for _, folder in builds:
        if within(a.out, folder):
            sys.exit(f"--out {a.out} is inside {folder}: its zips and manifest would go into the package")
    os.makedirs(a.out, exist_ok=True)

    lines = ["hailstone-addon 1", f"name {a.name}", f"kind {a.kind}", f"version {a.version}"]
    if a.autoload:
        lines.append("autoload 1")
    if a.min_client:
        lines.append(f"min_client {a.min_client}")
    if a.author:
        lines.append(f"author {one_line(a.author, 'author')}")
    title = a.title.strip()  # the client trims a record's text too: a blank title is none
    if title:
        if "##" in title:  # ImGui hides a label's text after "##", which would hide the short name shown beside it
            sys.exit("--title: no '##' (ImGui would hide the short name after it)")
        try:
            title.encode("utf-8")  # a command line's bytes that are not UTF-8 come out as surrogates, which fail here
        except UnicodeEncodeError:
            sys.exit("--title: well-formed UTF-8 only")
        lines.append(f"title {one_line(title, 'title', MAX_TITLE)}")
    if a.description:
        lines.append(f"description {one_line(a.description, 'description')}")
    if removal_reason is not None:
        lines.append(f"removal_reason {removal_reason}")
    lines.append(f"caps {','.join(caps) if caps else 'none'}")
    if managed:
        if required_tlos is not None:
            lines.append(f"required_tlos {','.join(required_tlos) or 'none'}")
        if suggested_tlos is not None:
            lines.append(f"suggested_tlos {','.join(suggested_tlos) or 'none'}")
    for record, words in dependencies:
        lines.append(f"{record} {words}")
    if a.kind == "hosted":
        lines.append(f"slot {a.slot}")
    for slot, what in hosts:
        lines.append(f"hosts {slot} {what}")
    for folder, what in bundles:
        lines.append(f"bundles {folder} {what}")
    for line in ingame:
        lines.append(f"ingame {line}")
    if a.notes:
        lines.append(f"notes {a.notes}")
    pack_key = None
    if a.pack_key:
        if a.kind != "animation":
            sys.exit("--pack-key is only for an animation pack (--kind animation)")
        pack_key = a.pack_key.strip()
        if not PACK_KEY.match(pack_key):
            try:
                with open(a.pack_key, encoding="ascii") as f:
                    pack_key = f.read().strip()
            except OSError:
                sys.exit(f"--pack-key {a.pack_key}: neither 64 hex digits nor a file that holds them")
            if not PACK_KEY.match(pack_key):
                sys.exit(f"--pack-key {a.pack_key}: the file does not hold a pack key (64 hex digits)")
        lines.append(f"pack_key {pack_key.lower()}")
    for plat, folder in builds:
        files = files_under(folder)
        if not files:
            sys.exit(f"{folder}: empty")
        sealed = check(a.name, a.kind, files, plat, folder, bundles)
        if a.kind == "animation" and sealed and not pack_key:
            sys.exit(f"{folder}: holds sealed clips (.hsglb): give their key with --pack-key")
        file = f"{a.name}-{a.version}.zip" if plat == "any" else f"{a.name}-{a.version}-{plat}.zip"
        path = os.path.join(a.out, file)
        make_zip(path, folder, files, [tool_program(a.name, plat)] if a.kind == "tool" else [])
        lines.append(f"package {plat} {os.path.getsize(path)} {digest(path)} {file}")
        print(f"{plat}: {path} ({len(files)} files)")
    manifest = os.path.join(a.out, MANIFEST)
    with open(manifest, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(lines) + "\n")
    print(f"{manifest}: not signed (optional: build/hailstone_sign sign <secret-key-file> {manifest})")


if __name__ == "__main__":
    main()
