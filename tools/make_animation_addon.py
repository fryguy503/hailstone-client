#!/usr/bin/env python3
r"""Makes an animation pack add-on from a pack folder in one go (docs/addons.md "Animation packs"): seals its clips,
packages it, signs the manifest and checks the signature, and optionally installs it into a Hailstone folder to try.
Run from this folder (tools/):

  python make_animation_addon.py --pack <pack folder> --name mypack --version 1.0.0 \
      --author "Your Name" --description "Combat and travel animations for the Luclin models." \
      --out ~/hailstone-release/mypack [--install <Hailstone folder>]

--author and --description are optional; the Add-ons screen shows them, and the install records them.

On Windows (PowerShell): --out $env:USERPROFILE\hailstone-release\mypack.

The steps, each a tool of its own (run them by hand for anything this does not cover):
  1. hailstone_sign pack-key <keys>/<name>.key          once a pack: the key its sealed files open with
     hailstone_sign keygen <keys>/author.key            once: the key the manifest is signed with
  2. hailstone_sign seal-pack ... <temp folder>          each <CODE>.glb into <CODE>.hsglb; the .ini files copied
                                                         (the folder is deleted once they are in the zip)
  3. tools/make_addon.py --kind animation ...            <out>/release: the zip and hailstone-addon.txt
  4. hailstone_sign sign, then verify                    with author.key's public key
  5. hailstone_addon_install_local --root <root> ...     with --install: as the Add-ons screen installs it

Keys are made the first time and reused after: keep the folder (by default ~/hailstone-keys) out of every repository
and back it up. author.key is a secret: whoever has it can publish updates players' clients accept as yours. A new
author.key means players must remove the add-on and install it again. The pack key is no secret from players (the
manifest carries it); reusing it is tidy, not required.

--plain makes a pack that is not sealed (its .glb files as they are). --unsigned leaves the manifest unsigned
(players' clients then need addons.allow_unsigned). Tools are looked for in --bin, else the build folders
(build/x64/Release, build/x64/RelWithDebInfo, build/x64/Debug, build), the newest found; Windows and Linux alike.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

from make_addon import NAME

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = ".exe" if os.name == "nt" else ""
BUILD_DIRS = ["build/x64/Release", "build/x64/RelWithDebInfo", "build/x64/Debug", "build"]


def find_tool(name, bin_dir):
    if bin_dir:
        path = os.path.join(bin_dir, name + EXE)
        if not os.path.isfile(path):
            sys.exit(f"{path}: not there (build the {name} target)")
        return path
    found = [os.path.join(ROOT, d, name + EXE) for d in BUILD_DIRS]
    found = [p for p in found if os.path.isfile(p)]
    if not found:
        sys.exit(f"{name}{EXE} is in none of {', '.join(BUILD_DIRS)}: build its target, or give --bin")
    return max(found, key=os.path.getmtime)


def run(args, capture=False):
    print(">", " ".join(f'"{a}"' if " " in a else a for a in args), flush=True)
    r = subprocess.run(args, stdout=subprocess.PIPE if capture else None, text=True)
    if r.returncode != 0:
        sys.exit(f"stopped: {os.path.basename(args[0])} failed ({r.returncode})")
    return r.stdout.strip() if capture else None


def within(path, folder):
    path, folder = os.path.normcase(os.path.realpath(path)), os.path.normcase(os.path.realpath(folder))
    return path == folder or path.startswith(folder.rstrip(os.sep) + os.sep)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--pack", required=True, help="the pack's folder: <CODE>.glb and <CODE>.ini files")
    ap.add_argument("--name", required=True, help="the add-on's name: its folder under animations/")
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", required=True, help="made here: release/ (emptied first), the zip and the manifest")
    ap.add_argument("--keys", default=os.path.join(os.path.expanduser("~"), "hailstone-keys"),
                    help="where author.key and <name>.key are kept (made when missing)")
    ap.add_argument("--install", metavar="ROOT", help="then install it into this Hailstone folder (the one holding "
                    "animations/ and addons/), with the game closed")
    ap.add_argument("--source", help="with --install: the repository it is recorded as from (default local/<name>)")
    ap.add_argument("--plain", action="store_true", help="do not seal: ship the .glb files as they are")
    ap.add_argument("--unsigned", action="store_true", help="do not sign the manifest")
    ap.add_argument("--bin", help="the folder with hailstone_sign and hailstone_addon_install_local")
    ap.add_argument("--author", default="", help="who made it, as the Add-ons screen shows it (one line)")
    ap.add_argument("--description", default="", help="what it is, one line, as the Add-ons screen shows it")
    ap.add_argument("--notes", default="", help="the release's page")
    a = ap.parse_args()

    if not NAME.fullmatch(a.name) or (not a.plain and a.name.lower() == "author"):
        sys.exit("invalid --name (author is reserved for the signing key when sealing)")

    pack = os.path.abspath(a.pack)
    if not os.path.isdir(pack):
        sys.exit(f"--pack {pack}: not a folder")
    out = os.path.abspath(a.out)
    if within(out, pack) or within(pack, out):
        sys.exit("--out and --pack must be apart (neither inside the other)")
    author_key = os.path.join(a.keys, "author.key")
    pack_key = os.path.join(a.keys, f"{a.name}.key")

    # Check before creating keys or emptying a previous release, including through directory aliases.
    for folder in (pack, out):
        if within(folder, a.keys) or within(a.keys, folder):
            sys.exit("--keys must be separate from --out and --pack")
    if os.path.islink(author_key) or os.path.islink(pack_key):
        sys.exit("--keys must not contain symbolic links for the signing or pack key")
    sign = find_tool("hailstone_sign", a.bin)
    os.makedirs(a.keys, exist_ok=True)

    # 1. The keys, made once.
    if not a.unsigned and not os.path.isfile(author_key):
        print(f"No signing key yet: making {author_key} (keep it secret, and back it up)")
        run([sign, "keygen", author_key], capture=True)
    if not a.plain and not os.path.isfile(pack_key):
        print(f"No key for {a.name} yet: making {pack_key}")
        run([sign, "pack-key", pack_key], capture=True)

    # 2. Sealed into a temporary folder (all of it goes into the zip, so it is not kept), or the folder as it is.
    release = os.path.join(out, "release")
    # (sealed/ is where earlier versions of this script left the sealed files.)
    for d in (release, os.path.join(out, "sealed")):
        if os.path.isdir(d):
            shutil.rmtree(d)
    temp = None if a.plain else tempfile.mkdtemp(prefix="hailstone-seal-")
    try:
        if a.plain:
            folder = pack
        else:
            folder = os.path.join(temp, a.name)
            run([sign, "seal-pack", pack_key, pack, folder], capture=True)

        # 3. The package and its manifest.
        cmd = [sys.executable, os.path.join(ROOT, "tools", "make_addon.py"), "--name", a.name, "--kind", "animation",
               "--version", a.version, "--dir", folder, "--out", release]
        if not a.plain:
            cmd += ["--pack-key", pack_key]
        for flag, value in (("--author", a.author), ("--description", a.description), ("--notes", a.notes)):
            if value:
                cmd += [flag, value]
        run(cmd)
    finally:
        if temp:
            shutil.rmtree(temp, ignore_errors=True)
    manifest = os.path.join(release, "hailstone-addon.txt")
    zips = [f for f in os.listdir(release) if f.endswith(".zip")]
    if len(zips) != 1:
        sys.exit(f"{release}: expected one package, found {zips}")
    package = os.path.join(release, zips[0])

    # 4. Signed and checked against the signing key's own public half (not the key the manifest names).
    if not a.unsigned:
        run([sign, "sign", author_key, manifest])
        public = run([sign, "public", author_key], capture=True)
        run([sign, "verify", public, manifest])

    # 5. Tried out.
    if a.install:
        install = find_tool("hailstone_addon_install_local", a.bin)
        run([install, "--root", os.path.abspath(a.install), "--package", package, "--manifest", manifest,
             "--source", a.source or f"local/{a.name}"])
        print(f"Installed: pick {a.name} as the animation pack in Options.")

    print(f"\nRelease files: {release}")
    print(f"  {os.path.basename(package)} and hailstone-addon.txt: upload both to the add-on's GitHub release.")
    if not a.plain:
        print(f"Pack key: {pack_key}")
    if not a.unsigned:
        print(f"Signing key: {author_key} (secret)")


if __name__ == "__main__":
    main()
