"""What make_animation_addon.py and make_addon_simple.py share: finding the client's built tools, running them, the
signing key's checks, and the summary each prints at the end (docs/addons.md "For authors")."""

import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = ".exe" if os.name == "nt" else ""
BUILD_DIRS = ["build/x64/Release", "build/x64/RelWithDebInfo", "build/x64/Debug", "build"]

# make_addon.py's last line when it leaves the manifest unsigned: these scripts sign it next, so it is not shown.
UNSIGNED_NOTE = ": not signed (optional: "


def find_tool(name, bin_dir):
    """`name` in `bin_dir`, else the newest in the checkout's build folders; stops when there is none."""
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


def run(args, capture=False, hide=None):
    """Runs `args`, stopping when it fails; its output, or with `capture` its stripped stdout. A line of its stdout
    holding `hide` is left out."""
    print(">", " ".join(f'"{a}"' if " " in a else a for a in args), flush=True)
    piped = capture or hide is not None
    r = subprocess.run(args, stdout=subprocess.PIPE if piped else None, text=True)
    if hide is not None and not capture:
        for line in r.stdout.splitlines():
            if hide not in line:
                print(line)
    if r.returncode != 0:
        sys.exit(f"stopped: {os.path.basename(args[0])} failed ({r.returncode})")
    return r.stdout.strip() if capture else None


def within(path, folder):
    """Whether `path` is `folder` or inside it, through links too."""
    path, folder = os.path.normcase(os.path.realpath(path)), os.path.normcase(os.path.realpath(folder))
    return path == folder or path.startswith(folder.rstrip(os.sep) + os.sep)


def check_signing_key(author_key, new_key):
    """Stops when there is no signing key and --new-key was not given. Players' clients accept an add-on's updates
    only under the key it was first signed with, so a key made by accident (on another machine, in another folder)
    makes a release they refuse."""
    if os.path.isfile(author_key) or new_key:
        return
    sys.exit(f"no signing key {author_key}. Copy in the author.key this add-on was signed with before (players' "
             "clients refuse a release under another), give --keys for the folder that holds it, or give --new-key "
             "to make one for an add-on never released signed")


def summary(release, packages, author_key=None, pack_key=None):
    """Where everything went: the release to upload and the keys to keep."""
    print("\nDone.")
    print(f"  Release:     {release}")
    print(f"               upload {', '.join(os.path.basename(p) for p in packages)} and hailstone-addon.txt to the "
          "add-on's GitHub release")
    if author_key:
        print(f"  Signing key: {author_key}")
        print("               secret: back it up and keep it off GitHub; players' clients accept only this key's updates")
    if pack_key:
        print(f"  Pack key:    {pack_key}")
        print("               opens the sealed files (the manifest carries it); reused for the pack's next release")
