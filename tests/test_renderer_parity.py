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
from types import SimpleNamespace
import unittest
from unittest.mock import patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import renderer_parity as parity


def png(pixel, side=1):
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))

    header = struct.pack(">IIBBBBB", side, side, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
            chunk(b"IDAT", zlib.compress((b"\0" + bytes(pixel) * side) * side)) + chunk(b"IEND", b""))


LINE = ("[info] bench: label=qeytoqrg frames=600 mean_ms=4 p50_ms=3.9 p95_ms=5 "
        "p99_ms=6 max_ms=7 hitches=0 resident_mib=123\n")
SCENE = ("[info] scene: 4x MSAA, upscaler fsr1, render scale 1.00 (2x2), tonemap 0, exposure +0.00 EV, "
         "shadows 2048, light shadows 8 x 512, grade +0.00 / 1.00 / 1.00, SMAA off\n")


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


class ViewerLighting(unittest.TestCase):
    @unittest.skipUnless(os.getenv("HAILSTONE_TEST_CLIENT") and os.getenv("EQ_GAME_DIR"),
                         "needs the built viewer, a display and Bazaar assets")
    def test_opengl_lamp_shadows_reach_the_crowd_scene(self):
        # Without the viewer's lamp plan these two captures are identical. Hold the camera, time
        # and dither fixed so the comparison sees the shadow, not post-processing noise.
        with tempfile.TemporaryDirectory() as folder:
            args = SimpleNamespace(candidate=Path(os.environ["HAILSTONE_TEST_CLIENT"]).resolve(),
                                   game_dir=Path(os.environ["EQ_GAME_DIR"]).resolve(), renderer="opengl")
            shots = []
            for count in (0, 8):
                args.out = Path(folder) / str(count)
                options = f"{parity.DEFAULT_OPTIONS} --light-shadows {count}"
                with patch.dict(parity.OPTIONS, {"crowd_still": options}):
                    shot, _ = parity.launch(args, "crowd_still", "candidate")
                    shots.append(shot)
            self.assertGreater(parity.compare(*shots)["rgb_mae"], 1.0)


class Measurements(unittest.TestCase):
    def test_require_positive_renderer_evidence_even_for_vulkan(self):
        legacy = "[info] GPU: example (Vulkan 1.3.0), BC textures: yes\n"
        parity.check_renderer(legacy, "vulkan", "reference")
        for renderer in ("vulkan", "metal", "opengl", "dx12"):
            for line in ("", legacy, "[info] Renderer: wrong", f"[info] Renderer: {renderer}\nRenderer: wrong"):
                with self.assertRaises(ValueError):
                    parity.check_renderer(line, renderer, "candidate")
        with self.assertRaises(ValueError):
            parity.check_renderer("[info] Renderer: metal", "metal", "candidate")
        with self.assertRaises(ValueError):
            parity.check_renderer("[info] Renderer: vulkan\nMetal presentation: active", "vulkan", "reference")
        with self.assertRaises(ValueError):
            parity.check_renderer("[info] Renderer: opengl\n" + legacy, "vulkan", "reference")

    def test_upscaler_probe_rejects_fallback(self):
        self.assertIn("upscaler fsr3", parity.active_scene(SCENE.replace("fsr1", "fsr3"), "fsr3"))
        with self.assertRaises(ValueError):
            parity.active_scene(SCENE.replace("fsr1", "taa"), "fsr3")
        with self.assertRaises(ValueError):
            parity.active_scene("", "hills")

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
        renderer = cmd[cmd.index("--renderer") + 1] if "--renderer" in cmd else "vulkan"
        selected = f"[2026-12-09 14:03:22.123] [info] Renderer: {renderer}\n"
        if renderer == "metal":
            selected += "[info] Metal presentation: active\n"
        return subprocess.CompletedProcess(cmd, 0, "private message\n" + selected + SCENE + timing)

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
        self.assertEqual(hills["bench"]["regressions"], ["mean_ms"])
        self.assertEqual(hills["bench"]["medians"]["candidate"]["p95_ms"], 5)
        page = (self.out / "report.html").read_text(encoding="utf-8")
        self.assertIn("Reference · vulkan", page)
        self.assertIn("Candidate · legacy", page)
        self.assertIn("3 runs per build · 600 timed frames", page)
        self.assertIn("FPS from mean time</th><td>250.0</td><td>166.7</td>", page)
        self.assertIn("Mean (ms) <strong>Regression</strong></th><td>4.000</td><td>6.000</td>", page)
        self.assertIn("+50.00%", page)
        self.assertNotIn("private message", page)
        self.assertNotIn(str(self.game), page)
        self.assertNotIn("private message", self.output.getvalue() + str(report))
        logs = list(self.out.rglob("run.log"))
        self.assertEqual(len(logs), 8)
        for log in logs:
            self.assertNotIn("private message", log.read_text())

    def test_metal_retina_size_and_active_settings(self):
        def retina(cmd, **kwargs):
            result = self.client(cmd, **kwargs)
            if "--screenshot" in cmd:
                Path(cmd[cmd.index("--screenshot") + 1]).write_bytes(png([1, 2, 3, 255], 2))
            return result
        result = self.main("--renderer", "metal", "--scene", "hills", "--bench", "600", run=retina)
        self.assertEqual(result, 0, self.output.getvalue())
        report = json.loads((self.out / "summary.json").read_text())
        self.assertEqual(report["size"], [2, 2])
        self.assertEqual(report["scenes"]["hills"]["image"]["exact_pct"], 100)
        self.assertIn("4x MSAA", report["scenes"]["hills"]["active_scene"])
        page = (self.out / "report.html").read_text(encoding="utf-8")
        self.assertIn("Candidate · metal", page)
        self.assertIn("2 × 2", page)

    def test_metal_fallback_or_changed_render_size_invalidates_a_run(self):
        for name in ("capture", "timing", "scene", "retina"):
            def mismatch(cmd, **kwargs):
                result = self.client(cmd, **kwargs)
                if cmd[0] == str(self.new):
                    if name == "retina":
                        Path(cmd[cmd.index("--screenshot") + 1]).write_bytes(png([1, 2, 3, 255], 2))
                    elif name == "scene" and "--bench" in cmd:
                        result.stdout = result.stdout.replace("(2x2)", "(1x1)")
                    elif name == ("timing" if "--bench" in cmd else "capture"):
                        result.stdout = "[info] Renderer: vulkan\n" + SCENE + LINE
                return result
            self.out = self.out.parent / name
            result = self.main("--renderer", "metal", "--scene", "hills", "--bench", "600",
                               "--out", str(self.out), run=mismatch)
            self.assertEqual(result, 2)
            report = json.loads((self.out / "summary.json").read_text())
            self.assertFalse(report["complete"])
            self.assertNotIn("bench", report["scenes"].get("hills", {}))
        self.assertIn("could not confirm renderer metal", self.output.getvalue())
        self.assertIn("active scene settings differ", self.output.getvalue())
        self.assertIn("dimensions differ", self.output.getvalue())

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
        pok = [cmd for cmd in commands if "--zone poknowledge " in cmd]
        self.assertEqual(len(pok), 8)
        for cmd in pok:
            self.assertIn(parity.POK, cmd)
            self.assertIn("--pos -220 -220 50 --look 45 -12", cmd)
            self.assertNotIn("--stand", cmd)
        for mode in ("modern --msaa 4", "smooth --msaa 1"):
            self.assertEqual(sum(f"--lighting {mode}" in cmd for cmd in pok), 2)
        modern = [cmd for cmd in pok if "--lighting modern --msaa 1 --shadows 0 --light-shadows 0" in cmd]
        self.assertEqual(len(modern), 4)
        self.assertEqual(sum("--depth-prepass" in cmd for cmd in modern), 2)
        for flag in ("--smaa ultra", "--upscaler taa", "--upscaler fsr3", "--upscaler fsr1 --render-scale 67",
                     "--lighting classic",
                     "--plate-test", "--no-dither"):
            self.assertTrue(any(flag in cmd for cmd in commands))

    def test_direct3d_probes_name_their_fallbacks(self):
        self.assertEqual(self.main("--scene", "taa", "--scene", "fsr3", "--renderer", "dx12"), 0, self.output.getvalue())
        report = json.loads((self.out / "summary.json").read_text(encoding="utf-8"))
        page = (self.out / "report.html").read_text(encoding="utf-8")
        self.assertIn(report["scenes"]["taa"]["detail"], page)
        self.assertIn(report["scenes"]["fsr3"]["fallback"], page)
        self.assertIn("Direct3D 12 is experimental", page)

    def fallbacks_are_named(self, renderer, title):
        self.assertEqual(self.main("--scene", "taa", "--scene", "smaa", "--renderer", renderer), 0, self.output.getvalue())
        report = json.loads((self.out / "summary.json").read_text(encoding="utf-8"))
        page = (self.out / "report.html").read_text(encoding="utf-8")
        for scene in ("taa", "smaa"):
            self.assertIn(report["scenes"][scene]["fallback"], page)
        self.assertIn(f"{title} is experimental", page)

    def test_opengl_probes_name_their_fallbacks(self):
        self.fallbacks_are_named("opengl", "OpenGL")
        self.assertIn("SMAA High", parity.probe_notes("opengl", "taa")["fallback"])
        self.assertIn("EASU", parity.probe_notes("opengl", "fsr1")["detail"])
        self.assertIn("spatial", parity.probe_notes("opengl", "fsr3")["fallback"])
        self.assertIn("SMAA Ultra", parity.probe_notes("opengl", "smaa")["fallback"])

    def test_metal_probes_use_the_full_scene(self):
        for scene in ("taa", "smaa", "pok_depth"):
            self.assertEqual(parity.probe_notes("metal", scene), {})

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
                                   run=lambda *a, **kw: subprocess.CompletedProcess([], 0, "Renderer: vulkan")), 2)
        self.assertIn("unreadable screenshot", self.output.getvalue())


if __name__ == "__main__":
    unittest.main()
