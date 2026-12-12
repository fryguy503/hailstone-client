#!/usr/bin/env python3
"""Summarize --soak logs without copying player chat or identifiers (docs/stock-acceptance.md)."""
import argparse
from datetime import datetime, timedelta
import math
from pathlib import Path
import re
import sys

SAMPLE = re.compile(r"^\[([\d:. -]+)\] \[info\] soak: (.+)$")
CAMP = re.compile(r"^\[[\d:. -]+\] \[info\] camped out to the desktop: quitting$")
METRICS = ("p95_ms", "p99_ms", "max_ms", "resident_mib", "commit_mib", "gpu_mib")


def read_run(lines):
    """One uninterrupted client log, from the first minute to a confirmed desktop camp."""
    samples = []
    camp = False
    for line in lines:
        if CAMP.match(line.rstrip()) and samples:
            camp = True
        match = SAMPLE.match(line.rstrip())
        if not match:
            continue
        stamp = datetime.fromisoformat(match[1])
        values = dict(token.split("=", 1) for token in match[2].split())
        numeric = {}
        for field in ("elapsed_s", "visits", "frames", "spawns", "cursor_frames", "background_frames", *METRICS):
            if field not in values and field in ("resident_mib", "commit_mib", "gpu_mib"):
                continue
            value = float(values[field])
            if not math.isfinite(value) or value < 0:
                raise ValueError(f"invalid {field}")
            numeric[field] = value
        if not numeric["frames"] or not numeric["visits"] or not values["pack"] or not values["label"]:
            raise ValueError("empty sample")
        previous = samples[-1]["elapsed_s"] if samples else 0
        step = numeric["elapsed_s"] - previous
        if step < 59.99 or step >= 120 or camp or (samples and stamp <= samples[-1]["stamp"]):
            raise ValueError("missing interval, long stall or multiple sessions")
        if samples and abs((stamp - samples[-1]["stamp"]).total_seconds() - step) > 2:
            raise ValueError("log timestamps and elapsed time disagree")
        samples.append(dict(numeric, stamp=stamp, pack=values["pack"], zone=values["label"]))
    if not samples or not camp:
        raise ValueError("need minute samples followed by a confirmed desktop camp")
    return samples


def report(runs, minutes, require_zoning):
    starts, ends = [], []
    for i, run in enumerate(runs, 1):
        starts.append(run[0]["stamp"] - timedelta(seconds=run[0]["elapsed_s"]))
        ends.append(run[-1]["stamp"])
        zones = {s["zone"] for s in run}
        if require_zoning and (len(zones) < 2 or run[-1]["visits"] < 2):
            raise ValueError(f"client {i} needs a sample on each side of a zone change")
        print(f"client {i} packs={','.join(sorted({s['pack'] for s in run}))} samples={len(run)} "
              f"zones={len(zones)} peak_spawns={max(s['spawns'] for s in run):.0f} "
              f"cursor_frames={sum(s['cursor_frames'] for s in run):.0f} "
              f"background_frames={sum(s['background_frames'] for s in run):.0f}")
        for field in METRICS:
            data = [s[field] for s in run if field in s]
            if data:
                print(f"  {field} first={data[0]:.2f} last={data[-1]:.2f} peak={max(data):.2f} "
                      f"samples={len(data)}")
            else:
                print(f"  {field} unavailable")
    overlap = (min(ends) - max(starts)).total_seconds()
    print(f"common time {overlap / 60:.2f} minutes")
    if overlap < minutes * 60:
        raise ValueError("insufficient common time across the clients")


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("logs", type=Path, nargs="+")
    parser.add_argument("--minutes", type=int, default=60)
    parser.add_argument("--require-zoning", action="store_true")
    args = parser.parse_args(argv)
    if args.minutes < 1 or len({p.resolve() for p in args.logs}) != len(args.logs):
        parser.error("use a positive duration and a different log per client")
    try:
        runs = []
        for path in args.logs:
            with path.open(encoding="utf-8", errors="replace") as f:
                runs.append(read_run(f))
        report(runs, args.minutes, args.require_zoning)
    except (OSError, KeyError, ValueError) as exc:
        print(f"soak incomplete: {exc}", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
