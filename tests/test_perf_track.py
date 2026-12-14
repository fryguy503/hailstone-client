import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch
import subprocess

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("perf_track", ROOT / "tools/perf_track.py")
perf_track = importlib.util.module_from_spec(spec)
spec.loader.exec_module(perf_track)

# As app::bench_line writes it (tests/frame_bench_test.cpp), after the log's own prefix.
LINE = ("[2026-11-26 03:40:01.123] [info] bench: label=qeytoqrg frames=600 mean_ms=4.100 p50_ms=4.000 "
        "p95_ms=5.000 p99_ms=6.000 max_ms=9.000 hitches=1 resident_mib=1500.5 gpu_mib=800.0")


class ParseTests(unittest.TestCase):
    def test_the_last_bench_line_is_read(self):
        text = "noise\n" + LINE.replace("4.100", "1.0") + "\nmore\n" + LINE + "\n"
        r = perf_track.parse_bench(text)
        self.assertEqual(r["label"], "qeytoqrg")
        self.assertEqual(r["mean_ms"], 4.1)
        self.assertEqual(r["resident_mib"], 1500.5)
        self.assertNotIn("commit_mib", r)

    def test_the_memory_checkpoints_after_it_are_not_the_bench_line(self):
        text = LINE + "\n[info] memory checkpoint: bench: resident 958.80 MiB\n" \
                      "[info] memory GPU: bench: heap 1 (device-local), allocation bytes 571.90 MiB\n"
        self.assertEqual(perf_track.parse_bench(text)["mean_ms"], 4.1)

    def test_no_bench_line(self):
        self.assertIsNone(perf_track.parse_bench("[info] frame time: 1 ms\n"))

    def test_runs_are_combined_by_median(self):
        runs = [perf_track.parse_bench(LINE.replace("mean_ms=4.100", f"mean_ms={v}")) for v in ("3", "9", "4")]
        self.assertEqual(perf_track.combine(runs)["mean_ms"], 4.0)


class CompletionTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.log = Path(tmp.name) / "scene.log"
        self.csv = self.log.with_suffix(".csv")

    def run_bench(self, text, status=0, client=False):
        with patch.object(perf_track.subprocess, "run", return_value=subprocess.CompletedProcess([], status, text)):
            return perf_track.run_once(["viewer", "--bench", "600"], 10, self.log, {}, client=client)

    def test_exit_after_result_and_timeout_are_failures(self):
        self.assertIsNone(self.run_bench(LINE, 17))
        self.assertIn("17", self.log.read_text())
        error = subprocess.TimeoutExpired(["viewer"], 10, output=LINE.encode())
        with patch.object(perf_track.subprocess, "run", side_effect=error):
            self.assertIsNone(perf_track.run_once(["viewer"], 10, self.log, {}))
        self.assertIn("timed out", self.log.read_text())

    def test_requires_complete_frames_and_finite_measures(self):
        for before, after in (("600", "599"), ("4.100", "nan"), ("p99_ms", "unknown"), ("800.0", "inf")):
            with self.subTest(after=after):
                self.assertIsNone(self.run_bench(LINE.replace(before, after)))
        self.assertEqual(self.run_bench(LINE)["frames"], 600)

    def test_camp_must_follow_the_result_for_the_logged_in_client(self):
        camp = "[info] camped out to the desktop: quitting"
        self.assertIsNone(self.run_bench(LINE, client=True))
        self.assertIsNone(self.run_bench(camp + "\n" + LINE, client=True))
        self.assertIsNone(self.run_bench(LINE + "\n[warn] --bench: still in game 60 s after /camp desktop; quitting",
                                         client=True))
        self.assertIsNotNone(self.run_bench(LINE + "\n" + camp + "\n[info] bye", client=True))
        # A GM's camp: the server drops the session and the client leaves the game without camp_finished.
        gm = ("[warn] link death in game: lost the connection to the zone server: the server closed the session\n"
              "[info] --bench: out of the game after /camp desktop: quitting")
        self.assertIsNotNone(self.run_bench(LINE + "\n" + gm, client=True))
        self.assertIsNone(self.run_bench(gm + "\n" + LINE, client=True))

    def measure(self, zones, runs, repeat=1, warmup=0):
        with patch.dict(perf_track.os.environ, EQ_GAME_DIR="fixture"), \
                patch.object(perf_track, "run_once", side_effect=runs):
            return perf_track.main(["--hailstone", "viewer", "--csv", str(self.csv), "--logs", str(self.log.parent),
                                    "--zones", zones, "--repeat", str(repeat), "--warmup", str(warmup)])

    def test_a_missing_scene_warmup_or_repeat_leaves_history_untouched(self):
        result = perf_track.parse_bench(LINE)
        self.assertEqual(self.measure("qeytoqrg,other", [result, None]), 2)
        self.assertEqual(self.measure("qeytoqrg", [None], warmup=1), 2)
        self.assertEqual(self.measure("qeytoqrg", [result, None], repeat=2), 2)
        self.assertEqual(self.measure("other", [result]), 2)
        self.assertFalse(self.csv.exists())
        self.assertEqual(self.measure("qeytoqrg", [result] * 3, repeat=2, warmup=1), 0)
        self.assertEqual(len(perf_track.read_history(self.csv)), 1)


class CompareTests(unittest.TestCase):
    def history(self, means, scene="viewer:qeytoqrg"):
        return [{"scene": scene, "mean_ms": str(m), "p99_ms": "6", "resident_mib": "1500", "gpu_mib": "800"}
                for m in means]

    def test_a_rise_past_share_and_floor_is_a_regression(self):
        _, reg = perf_track.compare(self.history([4.0, 4.1, 3.9]), "viewer:qeytoqrg",
                                    {"mean_ms": 5.0, "p99_ms": 6.0, "resident_mib": 1500.0, "gpu_mib": 800.0})
        self.assertEqual([r[0] for r in reg], ["mean_ms"])
        self.assertEqual(reg[0][2], 4.0)

    def test_small_frames_need_the_absolute_floor_too(self):
        # 0.2 -> 0.4 ms doubles, but stays under the 0.25 ms floor.
        _, reg = perf_track.compare(self.history([0.2, 0.2, 0.2]), "viewer:qeytoqrg", {"mean_ms": 0.4})
        self.assertEqual(reg, [])

    def test_too_little_history_or_another_scene_compares_nothing(self):
        _, reg = perf_track.compare(self.history([1.0, 1.0]), "viewer:qeytoqrg", {"mean_ms": 50.0})
        self.assertEqual(reg, [])
        _, reg = perf_track.compare(self.history([1.0] * 5, scene="viewer:qeynos2"), "viewer:qeytoqrg",
                                    {"mean_ms": 50.0})
        self.assertEqual(reg, [])

    def test_only_the_last_window_counts(self):
        hist = self.history([10.0] * 10 + [4.0] * 7)
        _, reg = perf_track.compare(hist, "viewer:qeytoqrg", {"mean_ms": 5.0}, window=7)
        self.assertEqual([r[0] for r in reg], ["mean_ms"])

    def test_a_client_scene_is_flagged_on_memory_only(self):
        hist = self.history([4.0] * 3, scene="client:qeytoqrg")
        _, reg = perf_track.compare(hist, "client:qeytoqrg",
                                    {"mean_ms": 9.0, "p99_ms": 20.0, "resident_mib": 1700.0, "gpu_mib": 800.0})
        self.assertEqual([r[0] for r in reg], ["resident_mib"])

    def test_history_round_trip(self):
        with tempfile.TemporaryDirectory() as d:
            path = Path(d) / "sub" / "perf.csv"
            perf_track.append_rows(path, [{"scene": "viewer:a", "mean_ms": 1.5, "commit": "abc"}])
            perf_track.append_rows(path, [{"scene": "viewer:a", "mean_ms": 2.5}])
            rows = perf_track.read_history(path)
            self.assertEqual([r["mean_ms"] for r in rows], ["1.5", "2.5"])
            self.assertEqual(rows[0]["commit"], "abc")

    def test_split_host(self):
        self.assertEqual(perf_track.split_host("10.0.0.1:5998"), ("10.0.0.1", 5998))
        self.assertEqual(perf_track.split_host("example.test"), ("example.test", 5999))


if __name__ == "__main__":
    unittest.main()
