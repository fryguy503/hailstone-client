#!/usr/bin/env python3
"""What m2_create_race_images.py and m2_create_item_images.py share: they differ only in the tool that writes the
list (m2races, m2items) and the folder it is written to (race-images/, item-images/). See their own help."""

import argparse
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

EXE = ".exe" if os.name == "nt" else ""
CHECKOUT = Path(__file__).resolve().parent.parent  # this repository, whose build folders may hold the client
LISTFILE = "community-listfile.csv"


def m2_folder_of(path):
    """The pack's m2 folder from the path given: the folder itself when it holds assets.txt, else its m2/."""
    path = Path(path).resolve()
    if (path / "assets.txt").is_file():
        return path
    if (path / "m2" / "assets.txt").is_file():
        return path / "m2"
    sys.exit(f"{path} holds no assets.txt, nor does its m2 folder: give the pack's m2 folder")


def read_assets(path):
    """assets.txt's keys (lower case) -> values, '#' starting a comment; the first line of a key wins, as a later
    duplicate is most likely an old line kept for reference."""
    keys = {}
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = line.split("#", 1)[0].strip()
        if "=" not in line:
            continue
        key, value = (part.strip() for part in line.split("=", 1))
        key = key.lower()
        if key and value and key not in keys:
            keys[key] = value
    return keys


def pack_path(pack, value):
    """A folder assets.txt names: absolute, or relative to the pack's folder (as the client reads it)."""
    p = Path(value)
    return p if p.is_absolute() or p.drive else pack / p


def find_listfile(m2, pack, given, none):
    if none:
        return None
    if given:
        listfile = Path(given).resolve()
        if not listfile.is_file():
            sys.exit(f"the listfile {listfile} is not there")
        return listfile
    if (m2 / LISTFILE).is_file():
        return m2 / LISTFILE
    found = sorted(m2.glob("*listfile*.csv")) or sorted(pack.glob("*listfile*.csv"))
    return found[0] if found else None


def find_hailstone(given, pack):
    if given:
        return Path(given).resolve()
    name = "hailstone" + EXE
    for folder in [pack, *pack.parents]:
        if (folder / name).is_file():
            return folder / name
    # The client whose tools/ folder this script is in (the build copies it there).
    here = Path(__file__).resolve().parent.parent
    if (here / name).is_file():
        return here / name
    # This checkout's builds: build/hailstone/ (Ninja), build/x64/hailstone/ (Visual Studio), and build-*/.
    for build in sorted(CHECKOUT.glob("build*")):
        for folder in (build / "hailstone", build / "x64" / "hailstone"):
            if (folder / name).is_file():
                return folder / name
    return None


def find_tool(tool, given, hailstone):
    """m2races or m2items: in the client's tools/ folder, else beside it, in an older build's folders, or on PATH."""
    if given:
        return Path(given).resolve()
    name = tool + EXE
    folders = []
    if hailstone:
        here = hailstone.parent
        build = here.parent
        folders += [here / "tools", here, build,
                    *(build / c for c in ("Release", "RelWithDebInfo", "MinSizeRel", "Debug"))]
    for folder in folders:
        if (folder / name).is_file():
            return folder / name
    found = shutil.which(tool)
    return Path(found) if found else None


class Run:
    """The processes of a run on one pack, noted in <race-images or item-images>/running.txt (this script's and its
    copies' ids) so that --stop from another prompt can end them."""

    def __init__(self, folder):
        self.noted = folder / "running.txt"

    def note(self, processes):
        try:
            self.noted.parent.mkdir(parents=True, exist_ok=True)
            self.noted.write_text("\n".join(str(p) for p in [os.getpid(), *(q.pid for q in processes)]) + "\n")
        except OSError:
            pass

    def forget(self):
        try:
            self.noted.unlink()
        except OSError:
            pass

    def stop_noted(self):
        """--stop: ends the processes a run on this pack noted (its copies first, the script last)."""
        if not self.noted.is_file():
            print(f"nothing running ({self.noted} is not there)")
            return
        pids = [int(l) for l in self.noted.read_text().split() if l.strip().isdigit()]
        for pid in reversed(pids):
            if pid == os.getpid():
                continue
            if os.name == "nt":
                subprocess.call(["taskkill", "/F", "/T", "/PID", str(pid)],
                                stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            else:
                try:
                    os.kill(pid, 15)
                except OSError:
                    pass
        self.forget()
        print(f"stopped {len(pids)} process(es); pictures already saved are kept (run again without --redo for "
              "the rest)")

    def all(self, commands, cwd=None):
        """Runs the commands at once and waits for them all; their exit codes. Ctrl+C (or Ctrl+Break) ends every
        one of them: the wait is in short steps, as a plain wait for a process cannot be interrupted on Windows, and
        the client's copies are window programs the console's Ctrl+C does not reach, so they are ended here."""
        running = []
        for command in commands:
            print(">", subprocess.list2cmdline([str(c) for c in command]), flush=True)
            running.append(subprocess.Popen([str(c) for c in command], cwd=cwd))
        self.note(running)
        try:
            while any(p.poll() is None for p in running):
                time.sleep(0.5)
        except KeyboardInterrupt:
            print(f"\nstopping {sum(p.poll() is None for p in running)} running process(es)...", flush=True)
            for p in running:
                if p.poll() is None:
                    p.terminate()  # TerminateProcess on Windows, SIGTERM elsewhere
            deadline = time.time() + 10
            for p in running:
                try:
                    p.wait(timeout=max(0.1, deadline - time.time()))
                except subprocess.TimeoutExpired:
                    p.kill()
            self.forget()
            print("stopped; pictures already saved are kept (run again without --redo to draw the rest)")
            sys.exit(130)
        self.forget()
        return [p.returncode for p in running]

    def one(self, command, cwd=None):
        return self.all([command], cwd)[0]


def batch_summary(hailstone, since):
    """The looks (or items) the batch could not draw, from the viewers' logs written by this run (viewer.log, and
    viewer.<pid>.log for each copy that found it taken)."""
    batch = []
    for log in sorted((hailstone.parent / "logs").glob("viewer*.log")):
        if log.stat().st_mtime < since:
            continue
        lines = log.read_text(encoding="utf-8", errors="replace").splitlines()
        batch += [l for l in lines if "--model-batch:" in l]
    not_drawn = [l for l in batch if "not drawn" in l]
    out = []  # the batch's own summary is on the console already
    if not_drawn:
        out.append(f"{len(not_drawn)} not drawn; the first few:")
        out += ["  " + l.split("--model-batch: ", 1)[-1] for l in not_drawn[:5]]
    return out


class Kind:
    """What a script pictures: the tool that writes its list, the folder beside the pack's list it is written to, and
    whether each look is a video too (a spell look's WebM beside its still, at --fps frames a second)."""

    def __init__(self, tool, folder, video=False):
        self.tool = tool      # "m2races"
        self.folder = folder  # "race-images"
        self.video = video


RACES = Kind("m2races", "race-images")
ITEMS = Kind("m2items", "item-images")
SPELLS = Kind("m2spells", "spell-images", video=True)


def main(kind, doc):
    """The script for `kind`, its --help `doc`."""
    parser = argparse.ArgumentParser(description=doc, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("path", help="the pack's m2 folder (holding assets.txt), or the pack's own folder")
    parser.add_argument("--redo", action="store_true", help="delete the pictures there and draw them all again")
    parser.add_argument("--size", type=int, default=512,
                        help="the pictures' height in pixels, and their width (a spell's three times it) (512)")
    if kind.video:
        parser.add_argument("--fps", type=int, default=10, help="the videos' frames a second (5 to 30; 10)")
        parser.add_argument("--all-spells", action="store_true",
                            help="every spell look, not only those of spells a player learns (class skills, pet "
                                 "abilities and talents) and the spells they trigger")
        parser.add_argument("--skill-categories", metavar="CATEGORIES",
                            help="the skill line categories whose spells are a player's (7 class skills, the default; "
                                 "9 secondary skills such as racials and riding; 11 professions; comma-separated, "
                                 "as 7,9)")
    parser.add_argument("--instances", type=int, default=1,
                        help="copies of the client drawing at once, each its share of the list (1 to 64; 1)")
    parser.add_argument("--game-dir", help="the EQ game folder (default: hailstone.ini's assets.path)")
    parser.add_argument("--hailstone", help="the client, when it is not above the pack nor in this checkout's build")
    parser.add_argument("--" + kind.tool, dest="tool", help=f"{kind.tool}, when it is not in the client's tools/ folder")
    parser.add_argument("--listfile", help=f"a listfile of numbers and names (default: {LISTFILE} in the folder "
                                           "given, else a *listfile*.csv there or in the pack's folder)")
    parser.add_argument("--no-listfile", action="store_true", help="use no listfile even when one is found")
    parser.add_argument("--list-only", action="store_true", help="step 1 alone: the list and index page")
    parser.add_argument("--draw-only", action="store_true", help="step 2 alone: draw from the list there")
    parser.add_argument("--stop", action="store_true",
                        help="end a run on this pack and every copy of the client it started")
    args = parser.parse_args()

    m2 = m2_folder_of(args.path)
    pack = m2.parent
    out = m2 / kind.folder
    run = Run(out)
    if args.stop:
        run.stop_noted()
        return

    assets = read_assets(m2 / "assets.txt")
    mpq = pack_path(pack, assets["mpq"]) if "mpq" in assets else None
    casc = pack_path(pack, assets["casc"]) if "casc" in assets else None
    if not mpq and not casc:
        sys.exit(f"{m2 / 'assets.txt'} names no archive folder (mpq = ...) or CASC install (casc = ...)")
    for what, folder in (("mpq", mpq), ("casc", casc)):
        if folder and not folder.is_dir():
            sys.exit(f"assets.txt's {what} folder {folder} is not there")

    hailstone = find_hailstone(args.hailstone, pack)
    tool = find_tool(kind.tool, args.tool, hailstone)
    images = out / "images"
    jobs = out / "jobs.txt"
    print(f"pack:      {pack}")
    print(f"archives:  {mpq or '-'}" + (f"  (CASC {casc})" if casc else ""))
    print(f"client:    {hailstone or 'not found'}")

    if not args.draw_only:
        if not tool:
            sys.exit(f"{kind.tool} was not found: name it with --{kind.tool}")
        command = [tool]
        if "mpq_locale" in assets:
            command += ["--locale", assets["mpq_locale"]]
        if casc:
            command += ["--casc", casc]
            if "casc_product" in assets:
                command += ["--casc-product", assets["casc_product"]]
        listfile = find_listfile(m2, pack, args.listfile, args.no_listfile)
        print(f"listfile:  {listfile or 'none (files named by number stay numbers)'}")
        if listfile:
            command += ["--listfile", listfile]
        if kind.video and args.all_spells:
            command += ["--all-spells"]
        elif kind.video and args.skill_categories:
            command += ["--skill-categories", args.skill_categories]
        command += ["--images", mpq or "-", m2]
        started = time.time()
        code = run.one(command)
        if not jobs.is_file() or jobs.stat().st_mtime < started - 2:
            sys.exit(f"{kind.tool} failed (exit code {code}): no new {jobs}")
        if code:
            print(f"{kind.tool} reported problems (exit code {code}); its list is written, going on", flush=True)
        if args.list_only:
            return

    if not hailstone:
        sys.exit("the client was not found above the pack nor in this checkout's build: name it with --hailstone")
    if not jobs.is_file():
        sys.exit(f"{jobs} is not there: run without --draw-only first")
    if args.redo and images.is_dir():
        removed = 0
        for picture in [*images.glob("*.jpg"), *images.glob("*.webm")]:
            picture.unlink()
            removed += 1
        print(f"deleted {removed} pictures from {images}")
    command = [hailstone, "--textures", pack, "--model-batch", jobs, "--batch-size", args.size]
    if kind.video:
        command += ["--batch-fps", max(5, min(args.fps, 30))]
    if args.game_dir:
        command += ["--game-dir", args.game_dir]
    started = time.time()
    instances = max(1, min(args.instances, 64))
    if instances == 1:
        code = run.one(command, cwd=hailstone.parent)
    else:
        # Each copy its share (--batch-part K/N): every N-th look of the list, so none is drawn twice.
        codes = run.all([command + ["--batch-part", f"{k}/{instances}"] for k in range(1, instances + 1)],
                        cwd=hailstone.parent)
        code = max(codes)
        print(f"{instances} copies done in {time.time() - started:.0f} s (exit codes {codes})")
    for line in batch_summary(hailstone, started - 2):
        print(line)
    drawn = len(list(images.glob("*.jpg"))) if images.is_dir() else 0
    if kind.video and images.is_dir():
        print(f"{len(list(images.glob('*.webm')))} videos beside them")
    print(f"{drawn} pictures in {images}")
    print(f"open {out / 'index.html'} to browse them")
    sys.exit(code)


