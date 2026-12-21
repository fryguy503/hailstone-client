import contextlib
from html.parser import HTMLParser
import io
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import renderer_parity as parity


def png(pixel):
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))

    header = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress(b"\0" + bytes(pixel))) + chunk(b"IEND", b""))


LINE = ("[info] bench: label=qeytoqrg frames=600 mean_ms=4 p50_ms=3.9 p95_ms=5 "
        "p99_ms=6 max_ms=7 hitches=0 resident_mib=123\n")


class ReportLinks(HTMLParser):
    def __init__(self):
        super().__init__()
        self.links, self.images, self.sliders, self.scripts = [], [], [], []

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == "img":
            self.images.append(attrs["src"])
        if tag == "a":
            self.links.append(attrs["href"])
        if tag == "input" and attrs.get("type") == "range":
            self.sliders.append(attrs["aria-label"])
        if tag == "script" and "src" in attrs:
            self.scripts.append(attrs["src"])


class Measurements(unittest.TestCase):
    def test_peak_percentiles_are_per_pixel_and_ignore_alpha(self):
        left = (100, 1, 3, [bytes(300)])
        right = (100, 1, 4, [bytes([0, 0, 0, 255] * 94 + [2, 1, 0, 99] +
                                  [0, 0, 9, 255] * 4 + [1, 17, 0, 0])])
        result = parity.compare(left, right)
        self.assertAlmostEqual(result["rgb_mae"], (3 + 4 * 9 + 18) / 300)
        self.assertEqual(result["max_channel_difference"], 17)
        self.assertEqual((result["p95"], result["p99"]), (2, 9))
        self.assertEqual((result["exact_pct"], result["within_2_pct"]), (94, 95))
        self.assertEqual((result["over_8_pct"], result["over_16_pct"]), (5, 1))
        self.assertEqual(parity.compare(right, right)["within_2_pct"], 100)

    def test_reject_different_dimensions_and_short_rows(self):
        left = (1, 1, 3, [bytes(3)])
        for right in ((1, 2, 3, [bytes(3), bytes(3)]), (1, 1, 3, [bytes(2)]), (1, 1, 4, [])):
            with self.assertRaises(ValueError):
                parity.compare(left, right)

    def test_bench_must_be_complete_and_finite_for_the_right_scene(self):
        for bad in ("", LINE.replace("600", "599"), LINE.replace("qeytoqrg", "oasis"),
                    LINE.replace("p95_ms", "missing"), LINE.replace("p95_ms=5", "p95_ms=nan"),
                    LINE.replace("123", "inf"), LINE.replace("hitches=0", "hitches=-1")):
            with self.assertRaises(ValueError):
                parity.benchmark(bad, "hills", 600)
        self.assertEqual(parity.benchmark(LINE.replace("qeytoqrg", "unnamed"), "ui", 600)["mean_ms"], 4)


class Runs(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name).resolve()
        self.game, self.out = root / "game assets", root / "new report"
        self.game.mkdir()
        self.old, self.new = root / "old.exe", root / "new.exe"
        self.old.touch()
        self.new.touch()
        self.argv = ["--reference", str(self.old), "--candidate", str(self.new), "--game-dir", str(self.game),
                     "--out", str(self.out)]
        self.calls, self.profiles = [], set()
        self.output = io.StringIO()

    def client(self, cmd, **kwargs):
        self.calls.append(cmd)
        env = kwargs["env"]
        profile = Path(env["HAILSTONE_DATA_DIR"])
        self.assertEqual(Path(kwargs["cwd"]), profile)
        self.assertIn(self.out, profile.parents)
        self.assertFalse(any(profile.iterdir()))
        self.assertNotIn(profile, self.profiles)
        self.profiles.add(profile)
        self.assertNotIn("HAILSTONE_LIVE_PASSWORD", env)
        self.assertEqual(env["HAILSTONE_LIGHTING_PLUS"], "1")
        self.assertEqual(env["HAILSTONE_WORLD_LIGHT"], "1")
        self.assertEqual(env["HAILSTONE_WORLD_FX"], "1")
        self.assertEqual(cmd[cmd.index("--game-dir") + 1], str(self.game))
        self.assertIn("--frame-dt", cmd)
        self.assertIn("--no-vsync", cmd)
        self.assertIn("--no-audio", cmd)
        self.assertIn("--zone" if "--ui-demo" not in cmd else "--ui-demo", cmd)
        if os.name == "nt":
            self.assertEqual(kwargs["creationflags"], subprocess.CREATE_NO_WINDOW)
            self.assertEqual(kwargs["startupinfo"].wShowWindow, subprocess.SW_HIDE)
        if "--bench" in cmd:
            self.assertNotIn("--screenshot", cmd)
            self.assertNotIn("--frames", cmd)
            timing = LINE.replace("mean_ms=4", "mean_ms=6") if cmd[0] == str(self.new) else LINE
        else:
            target = Path(cmd[cmd.index("--screenshot") + 1])
            target.write_bytes(png([3, 0, 0, 255] if cmd[0] == str(self.new) else [0, 0, 0, 255]))
            timing = ""
        return subprocess.CompletedProcess(cmd, 0, "private message\n" + timing)

    def main(self, *extra, run=None):
        with patch.object(parity.subprocess, "run", side_effect=run or self.client), \
             patch.object(parity, "SIZE", (1, 1)), \
             patch.dict(os.environ, {"HAILSTONE_LIVE_PASSWORD": "private message"}), \
             contextlib.redirect_stdout(self.output), contextlib.redirect_stderr(self.output):
            return parity.main(self.argv + list(extra))

    def test_fresh_profiles_and_alternating_benchmarks(self):
        result = self.main("--scene", "Hills", "--renderer", "legacy", "--bench", "600", "--repeat", "3")
        self.assertEqual(result, 0, self.output.getvalue())
        a, b = str(self.old), str(self.new)
        self.assertEqual([cmd[0] for cmd in self.calls], [a, b, a, b, b, a, a, b])
        for cmd in self.calls:
            if cmd[0] == a:
                self.assertNotIn("--renderer", cmd)
            else:
                self.assertEqual(cmd[cmd.index("--renderer") + 1], "legacy")
        self.assertFalse(any(p.exists() for p in self.profiles))
        self.assertFalse(any(self.game.iterdir()))
        report = json.loads((self.out / "summary.json").read_text())
        self.assertTrue(report["complete"])
        hills = report["scenes"]["hills"]
        self.assertEqual(hills["image"]["rgb_mae"], 1)
        self.assertEqual(hills["bench"]["change_pct"]["mean_ms"], 50)
        self.assertEqual(hills["bench"]["medians"]["candidate"]["p95_ms"], 5)
        page = (self.out / "report.html").read_text(encoding="utf-8")
        self.assertIn("Reference · vulkan", page)
        self.assertIn("Candidate · legacy", page)
        self.assertIn("3 runs per build · 600 timed frames", page)
        self.assertIn("FPS from mean time</th><td>250.0</td><td>166.7</td>", page)
        self.assertIn("Mean (ms)</th><td>4.000</td><td>6.000</td>", page)
        self.assertIn("+50.00%", page)
        self.assertNotIn("private message", page)
        self.assertNotIn(str(self.game), page)
        self.assertNotIn("private message", self.output.getvalue() + str(report))
        logs = list(self.out.rglob("run.log"))
        self.assertEqual(len(logs), 8)
        for log in logs:
            self.assertNotIn("private message", log.read_text())

    def test_default_captures_eight_scenes_with_early_fire_frame(self):
        self.assertEqual(parity.SIZE, (1280, 720))
        self.assertEqual(self.main(), 0, self.output.getvalue())
        self.assertEqual(len(self.calls), 16)
        for cmd in self.calls:
            self.assertNotIn("--bench", cmd)
            if cmd[0] == str(self.new):
                self.assertEqual(cmd[cmd.index("--renderer") + 1], "vulkan")
            self.assertEqual(cmd[cmd.index("--frames") + 1], "28" if "--fire" in cmd else "120")
        page = (self.out / "report.html").read_text(encoding="utf-8")
        links = ReportLinks()
        links.feed(page)
        self.assertEqual(len(set(links.sliders)), 8)
        self.assertEqual(len(set(links.images)), 16)
        self.assertFalse(links.scripts)
        for path in links.images:
            self.assertIn(path, links.links)
            self.assertTrue((self.out / path).is_file())
        for name in parity.DEFAULT_SCENES:
            self.assertIn(f"#{name}", links.links)
        self.assertIn("summary.json", links.links)
        self.assertIn("Within 2</dt><dd>0.000%", page)
        self.assertNotIn("Time change", page)
        self.assertNotIn("Incomplete run", page)

    def test_native_pass_probes_are_opt_in_and_identical_for_both_builds(self):
        args = [arg for scene in parity.SCENES if scene not in parity.DEFAULT_SCENES for arg in ("--scene", scene)]
        self.assertEqual(self.main(*args), 0, self.output.getvalue())
        for left, right in zip(self.calls[::2], self.calls[1::2]):
            self.assertEqual(left[1:-1], right[3:-1])
            self.assertEqual(left.count("--msaa"), 1)
        commands = [" ".join(cmd) for cmd in self.calls]
        for flag in ("--smaa ultra", "--upscaler taa", "--upscaler fsr3", "--upscaler fsr1 --render-scale 67",
                     "--lighting classic",
                     "--plate-test", "--no-dither"):
            self.assertTrue(any(flag in cmd for cmd in commands))

    def test_portable_api_is_recorded_and_probe_notes_match_the_capture(self):
        def candidate(api):
            def run(cmd, **kwargs):
                result = self.client(cmd, **kwargs)
                if "--renderer" in cmd:
                    result.stdout += f"Renderer: dx12 (portable rendering API v{api}, experimental)\n"
                return result
            return run

        for api in (3, 4):
            self.out = self.out.parent / f"capture-{api}"
            self.assertEqual(self.main("--out", str(self.out), "--renderer", "dx12", "--scene", "taa",
                                       "--scene", "fsr3", run=candidate(api)), 0, self.output.getvalue())
            report = json.loads((self.out / "summary.json").read_text())
            page = (self.out / "report.html").read_text(encoding="utf-8")
            self.assertEqual(report["candidate_api"], api)
            self.assertIn(f"API v{api}", page)
            self.assertNotIn("private message", page + str(report))
            taa = report["scenes"]["taa"]
            self.assertEqual("fallback" in taa, api == 3)
            self.assertIn(taa["fallback" if api == 3 else "detail"], page)
            self.assertIn(report["scenes"]["fsr3"]["fallback"], page)

    def test_metal_is_opt_in_and_reports_spatial_filter(self):
        self.assertEqual(self.main("--scene", "smaa", "--renderer", "metal"), 0)
        self.assertNotIn("--renderer", self.calls[0])
        self.assertEqual(self.calls[1][1:3], ["--renderer", "metal"])
        report = json.loads((self.out / "summary.json").read_text())
        self.assertIn("SMAA Ultra is unavailable", report["scenes"]["smaa"]["fallback"])
        self.assertIn("Metal", (self.out / "report.html").read_text(encoding="utf-8"))

    def test_never_write_inside_game_folder_or_reuse_old_results(self):
        self.out.mkdir()
        old = self.out / "keep"
        old.write_text("original")
        for target in (self.out, self.game, self.game / "new directory"):
            with self.assertRaises(SystemExit):
                self.main("--out", str(target))
        self.assertFalse(self.calls)
        self.assertEqual(old.read_text(), "original")
        self.assertFalse(any(self.game.iterdir()))

    def test_failed_client_cannot_leave_a_successful_result(self):
        result = self.main("--scene", "rain", run=lambda *a, **kw: subprocess.CompletedProcess([], 17, "private message"))
        self.assertEqual(result, 2)
        self.assertFalse(json.loads((self.out / "summary.json").read_text())["complete"])
        self.assertIn("Incomplete run", (self.out / "report.html").read_text(encoding="utf-8"))
        self.assertIn("17", self.output.getvalue())
        self.assertNotIn("private message", self.output.getvalue())

    def test_report_escapes_renderer_labels_and_marks_unreported_optional_metrics(self):
        metrics = parity.compare((1, 1, 3, [bytes(3)]), (1, 1, 4, [bytes(4)]))
        ref = parity.benchmark(LINE, "hills", 600)
        candidate = {k: v for k, v in ref.items() if k != "resident_mib"}
        bench = {"runs": {"reference": [ref], "candidate": [candidate]},
                 "medians": {"reference": ref, "candidate": candidate}, "change_pct": {}}
        page = parity.report_html({"size": [1280, 720], "complete": True,
                                   "renderers": {"reference": "vulkan", "candidate": "<test>"},
                                   "scenes": {"hills": {"image": metrics, "bench": bench}}})
        self.assertIn("&lt;test&gt;", page)
        self.assertNotIn("<test>", page)
        self.assertIn("Resident MiB</th><td>123</td><td>—</td>", page)
        self.assertNotIn("GPU MiB", page)

    def test_timeout_and_missing_image_are_failures(self):
        self.assertEqual(self.main("--scene", "fire", run=subprocess.TimeoutExpired(["client"], 300)), 2)
        self.assertIn("timeout", self.output.getvalue())
        other = self.out.parent / "other"
        self.assertEqual(self.main("--scene", "fire", "--out", str(other),
                                   run=lambda *a, **kw: subprocess.CompletedProcess([], 0, "")), 2)
        self.assertIn("unreadable screenshot", self.output.getvalue())


if __name__ == "__main__":
    unittest.main()
