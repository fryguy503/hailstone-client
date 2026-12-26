#!/usr/bin/env python3
r"""Makes any add-on's release in one go (docs/addons.md "For authors"): packages it with make_addon.py, signs the
manifest and checks the signature, and optionally installs it into a Hailstone folder to try. make_addon.py itself is
unchanged, for release scripts that sign on their own. Run from this folder (tools/):

  python make_addon_simple.py --name autoloot --kind script --version 1.3.0 --caps read,events,actions \
      --dir path/to/autoloot [--install <Hailstone folder>]

Every option make_addon.py takes is passed on to it as it is (--caps, --required-tlos, --platform, --author,
--description, --requires and the rest: python make_addon.py --help). Animation packs have their own script,
make_animation_addon.py, which seals them as well.

--out is where the release is made, by default hailstone-release/<name> in the home folder (~/hailstone-release/autoloot,
on Windows %USERPROFILE%\hailstone-release\autoloot): its release/ folder (emptied first) gets the zips and
hailstone-addon.txt. The script prints where they went, and where the signing key is.

The signing key is <keys>/author.key (by default ~/hailstone-keys). It is a secret: whoever has it can publish
updates players' clients accept as yours, and clients keep accepting only the key an add-on was first signed with. So
it is never made by surprise: a missing author.key stops the script, and --new-key makes one (only for an add-on never
released signed). Copy it between machines rather than make another. --unsigned leaves the manifest unsigned
(players' clients then need addons.allow_unsigned).

The steps, each a tool of its own:
  1. hailstone_sign keygen <keys>/author.key             once, with --new-key
  2. tools/make_addon.py ... --out <out>/release          the zips and hailstone-addon.txt
  3. hailstone_sign sign, then verify                    with author.key's public key
  4. hailstone_addon_install_local --root <root> ...     with --install: as the Add-ons screen installs it

Tools are looked for in --bin, else the build folders (build/x64/Release, build/x64/RelWithDebInfo, build/x64/Debug,
build), the newest found; Windows and Linux alike.
"""

import argparse
import os
import platform
import shutil
import sys

from addon_release_util import ROOT, UNSIGNED_NOTE, check_signing_key, find_tool, run, summary, within
from make_addon import MANIFEST, NAME, argument_parser

# The kinds installed from their "any" package; the others from this machine's (core/update_manifest.cpp
# update_platform, tools/addon_install_local.cpp).
PORTABLE = ("script", "ui", "animation", "scene")


def this_platform():
    system = {"win32": "windows", "darwin": "macos"}.get(sys.platform, "linux" if sys.platform.startswith("linux") else "")
    machine = platform.machine().lower()
    arch = "x64" if machine in ("x86_64", "amd64") else "arm64" if machine in ("arm64", "aarch64") else ""
    return f"{system}-{arch}" if system and arch else ""


def install_platform(kind, packages, platform):
    """Match addon_package_to_install in core/addon_manifest.cpp."""
    if kind in PORTABLE or (kind == "hosted" and platform not in packages and "any" in packages):
        return "any"
    return platform


def packages_of(manifest):
    """{platform: zip name} from the manifest's package lines."""
    found = {}
    with open(manifest, encoding="utf-8") as f:
        for line in f:
            words = line.split()
            if len(words) == 5 and words[0] == "package":
                found[words[1]] = words[4]
    return found


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter,
                                 allow_abbrev=False)
    ap.add_argument("--name", required=True, help="the add-on's name")
    ap.add_argument("--kind", required=True, help="script, plugin, tool, upscaler, ui, hosted, animation or scene")
    ap.add_argument("--version", required=True)
    ap.add_argument("--out", help="made here: release/ (emptied first), the zips and the manifest "
                    "(default: hailstone-release/<name> in the home folder)")
    ap.add_argument("--keys", default=os.path.join(os.path.expanduser("~"), "hailstone-keys"),
                    help="where author.key is kept")
    ap.add_argument("--new-key", action="store_true", help="make author.key when it is missing (only for an add-on "
                    "never released signed: players' clients refuse a release under another key)")
    ap.add_argument("--unsigned", action="store_true", help="do not sign the manifest")
    ap.add_argument("--install", metavar="ROOT", help="then install it into this Hailstone folder (the one holding "
                    "addons/), with the game closed")
    ap.add_argument("--source", help="with --install: the repository it is recorded as from (default local/<name>)")
    ap.add_argument("--bin", help="the folder with hailstone_sign and hailstone_addon_install_local")
    a, rest = ap.parse_known_args()

    if not NAME.fullmatch(a.name):
        sys.exit("invalid --name")
    out = os.path.abspath(a.out or os.path.join(os.path.expanduser("~"), "hailstone-release", a.name))
    keys = os.path.abspath(a.keys)
    author_key = os.path.join(keys, "author.key")
    release = os.path.join(out, "release")
    # Check the exact arguments the packager will read, including abbreviated options such as --di.
    args = ["--name", a.name, "--kind", a.kind, "--version", a.version, *rest, "--out", release]
    package = argument_parser().parse_args(args)
    folders = ([package.dir] if package.dir is not None else []) + [
        p.split("=", 1)[1] for p in package.platform if "=" in p]
    if a.install and within(a.install, release):
        sys.exit("--install must be outside the release folder")

    # Checked before making a key or emptying a previous release, including through directory aliases.
    for folder in folders:
        if not os.path.isdir(folder):
            sys.exit(f"{folder}: not a folder")
        if within(out, folder) or within(folder, out):
            sys.exit(f"--out and {folder} must be apart (neither inside the other)")
        if within(keys, folder) or within(folder, keys):
            sys.exit(f"--keys must be separate from {folder}")
    if within(out, keys) or within(keys, out):
        sys.exit("--keys must be separate from --out")
    if os.path.islink(author_key):
        sys.exit("--keys must not hold the signing key as a symbolic link")
    if not a.unsigned:
        check_signing_key(author_key, a.new_key)
    sign = None if a.unsigned else find_tool("hailstone_sign", a.bin)
    install = find_tool("hailstone_addon_install_local", a.bin) if a.install else None

    # 1. The signing key, made once.
    if sign and not os.path.isfile(author_key):
        os.makedirs(keys, exist_ok=True)
        print(f"No signing key yet: making {author_key} (keep it secret, and back it up)")
        run([sign, "keygen", author_key], capture=True)

    # 2. The packages and the manifest.
    if os.path.isdir(release):
        shutil.rmtree(release)
    run([sys.executable, os.path.join(ROOT, "tools", "make_addon.py"), *args],
        hide=None if a.unsigned else UNSIGNED_NOTE)
    manifest = os.path.join(release, MANIFEST)
    packages = packages_of(manifest)

    # 3. Signed and checked against the signing key's own public half.
    if sign:
        run([sign, "sign", author_key, manifest])
        public = run([sign, "public", author_key], capture=True)
        run([sign, "verify", public, manifest])

    # 4. Tried out: this machine's package, as the Add-ons screen picks it.
    if install:
        plat = install_platform(package.kind, packages, this_platform())
        if plat not in packages:
            sys.exit(f"--install: the release has no package for {plat or 'this platform'} "
                     f"(it has {', '.join(packages) or 'none'})")
        run([install, "--root", os.path.abspath(a.install), "--package", os.path.join(release, packages[plat]),
             "--manifest", manifest, "--source", a.source or f"local/{a.name}"])
        print(f"Installed {a.name} into {os.path.abspath(a.install)}.")

    summary(release, [os.path.join(release, p) for p in packages.values()], author_key if sign else None)


if __name__ == "__main__":
    main()
