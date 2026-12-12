from datetime import datetime, timedelta
from pathlib import Path
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import soak_report as soak


def lines(delay=0):
    start = datetime(2026, 1, 1) + timedelta(minutes=delay)
    for minute in (1, 2, 3):
        yield (f"[{start + timedelta(minutes=minute)}] [info] soak: elapsed_s={minute * 60} "
               f"visits={minute} pack=modern spawns=100 background_frames=0 cursor_frames=0 "
               f"label=zone{minute} frames=3600 p95_ms=16 p99_ms=17 max_ms=18 resident_mib=900")
    yield f"[{start + timedelta(minutes=4)}] [info] camped out to the desktop: quitting"


class SoakTests(unittest.TestCase):
    def test_overlap_and_zoning(self):
        runs = [soak.read_run(lines()), soak.read_run(lines(1))]
        soak.report(runs, 2, True)
        with self.assertRaises(ValueError):
            soak.report(runs, 3, True)
        with self.assertRaises(ValueError):
            soak.report([runs[0][:1]], 1, True)

    def test_incomplete_logout_gap_and_invalid_times(self):
        data = list(lines())
        for bad in (data[:-1], data * 2, [data[0], data[2].replace("180", "182"), data[3]],
                    [data[0].replace("p95_ms=16", "p95_ms=nan"), data[-1]]):
            with self.assertRaises(ValueError):
                soak.read_run(bad)

    def test_unrelated_text_is_ignored(self):
        self.assertEqual(len(soak.read_run(["chat soak: x", *lines()])), 3)
