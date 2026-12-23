import contextlib
from html.parser import HTMLParser
import io
import json
from pathlib import Path
import struct
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools"))
import renderer_matrix as matrix


class Links(HTMLParser):
    def __init__(self):
        super().__init__()
        self.assets = set()
        self.sliders = []

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        for key in ("src", "href"):
            if key in attrs and not attrs[key].startswith("#"):
                self.assets.add(attrs[key])
        if tag == "input" and attrs["type"] == "range":
            self.sliders.append(attrs["aria-label"])


class Matrix(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.out = self.root / "report"
        self.output = io.StringIO()
        self.argv = ["--out", str(self.out)]

    def main(self, *args):
        with contextlib.redirect_stdout(self.output), contextlib.redirect_stderr(self.output):
            return matrix.main(self.argv + list(args))

    def capture(self, folder, value, width=2):
        folder.mkdir(parents=True)
        matrix.write_png(folder / "screen.png", [bytes([value, 10, 20] * width)])

    def add(self, renderer, scenes, base, change, bench=False, complete=True):
        root = self.root / f"captures {len(self.argv)}"
        report = {"renderers": {"candidate": renderer}, "complete": complete, "scenes": {}}
        for scene in scenes:
            folder = root / scene / "capture"
            self.capture(folder / "reference", base)
            self.capture(folder / "candidate", base + change)
            entry = report["scenes"][scene] = {"image": {"rgb_mae": 999}}
            if bench:
                runs = {"reference": {"frames": 100, "mean_ms": 2, "p95_ms": 3},
                        "candidate": {"frames": 100, "mean_ms": 3, "p95_ms": 5}}
                entry["bench"] = {"medians": runs, "runs": {k: [v] for k, v in runs.items()}, "notes": "private"}
        (root / "summary.json").write_text(json.dumps(report), encoding="utf-8")
        self.argv.extend(["--input", f"{renderer}={root}"])
        return root

    def read(self):
        report = json.loads((self.out / "summary.json").read_text(encoding="utf-8"))
        page = (self.out / "report.html").read_text(encoding="utf-8")
        links = Links()
        links.feed(page)
        for name in links.assets:
            path = self.out / name
            self.assertTrue(path.is_file(), name)
            self.assertIn(self.out, path.resolve().parents)
        self.assertNotIn(str(self.root), page + str(report))
        return report, page, links

    def test_unfiltered_rgba_scanline_is_available_to_a_later_up_filter(self):
        def chunk(tag, data):
            return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))

        def write(raw):
            header = struct.pack(">IIBBBBB", 1, 2, 8, 6, 0, 0, 0)
            image.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) +
                              chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

        image = self.root / "filtered.png"
        plain = bytes([0, 42, 20, 10, 255])
        write(plain + bytes([2, 254, 1, 2, 1]))
        self.assertEqual(matrix.parity.probe_test.read_png(image)[3],
                         [bytes([42, 20, 10, 255]), bytes([40, 21, 12, 0])])
        self.assertEqual(matrix.rgb(image)[3], [bytes([42, 20, 10]), bytes([40, 21, 12])])
        for invalid in (plain, plain + bytes([5, 0, 0, 0, 0])):
            write(invalid)
            with self.assertRaises(ValueError):
                matrix.rgb(image)

    def test_paired_native_images_and_timings_with_partial_coverage(self):
        self.add("vulkan", ["hills", "plates"], 10, 0)
        self.add("dx12", ["hills"], 140, -6, bench=True)
        self.add("opengl", ["hills", "rain"], 70, 2)
        self.assertEqual(self.main(), 0, self.output.getvalue())
        report, page, links = self.read()
        self.assertTrue(report["complete"])
        self.assertEqual(len(set(links.sliders)), 5)
        self.assertEqual(set(report["scenes"]), {"hills", "plates", "rain"})
        hills = report["scenes"]["hills"]
        pairs = hills["pairs"]
        self.assertEqual(pairs["vulkan"]["image"]["exact_pct"], 100)
        self.assertEqual(pairs["opengl"]["image"]["max_channel_difference"], 2)
        dx = pairs["dx12"]
        self.assertEqual(dx["image"]["rgb_mae"], 2)
        self.assertEqual(dx["bench"]["change_pct"]["mean_ms"], 50)
        self.assertIn("2.000 → 3.000 ms (+50.0%)", page)
        self.assertIn("500.0 → 333.3 FPS", page)
        self.assertIn("P95 (ms)", page)
        self.assertNotIn("private", str(report))
        self.assertEqual(matrix.rgb(self.out / dx["reference"])[3][0][0], 140)
        self.assertEqual(matrix.rgb(self.out / dx["difference"])[3], [bytes([6, 0, 0] * 2)])
        sheet = matrix.rgb(self.out / hills["sheet"])
        self.assertGreater(sheet[0], 3 * hills["size"][0])
        self.assertTrue(any(bytes([24, 0, 0] * 2) in row for row in sheet[3]))
        self.assertIn(hills["sheet"], links.assets)

    def test_explicit_fallbacks_and_extra_model_folder_with_escaped_title(self):
        probes = ("taa", "fsr1", "fsr3", "smaa", "plates")
        self.add("vulkan", probes, 10, 0)
        self.add("opengl", probes, 10, 0)
        models = self.root / "models"
        for name in ["reference", "vulkan", "dx12"]:
            self.capture(models / "Orc & elf" / name, 22, width=4)
        self.assertEqual(self.main("--extra", str(models)), 0, self.output.getvalue())
        report, page, links = self.read()
        for scene in probes:
            pairs = report["scenes"][scene]["pairs"]
            self.assertNotIn("fallback", pairs["vulkan"])
            self.assertIn(pairs["opengl"]["fallback"], page)
        self.assertEqual(report["scenes"]["Orc & elf"]["size"], [4, 1])
        self.assertIn("Orc &amp; elf", page)
        self.assertIn("Intentional fallback", page)
        self.assertEqual(len(links.sliders), 12)
        self.assertNotIn("Metal", page)

    def test_archived_dx12_side_by_side_with_current_dx12_and_native_metal(self):
        probes = ("taa", "fsr1", "fsr3", "smaa", "plates")
        old = self.add("dx12", probes, 10, 1)
        self.argv[-1] = f"dx12@v3={old}"
        v4 = self.add("dx12", probes, 10, 4)
        self.argv[-1] = f"dx12@v4={v4}"
        current = self.add("dx12", probes, 10, 2)
        file = current / "summary.json"
        data = json.loads(file.read_text())
        data["candidate_api"] = 25
        file.write_text(json.dumps(data))
        self.add("metal", probes, 10, 3)
        self.assertEqual(self.main(), 0, self.output.getvalue())
        report, page, links = self.read()
        self.assertEqual(report["renderers"], ["dx12@v3", "dx12@v4", "dx12", "metal"])
        self.assertEqual(len(set(links.sliders)), 20)
        self.assertIn("Metal", page)
        for scene in probes:
            pairs = report["scenes"][scene]["pairs"]
            self.assertNotIn("fallback", pairs["metal"])
            self.assertIn("fallback", pairs["dx12@v3"])
            self.assertEqual(pairs["dx12@v3"]["image"]["max_channel_difference"], 1)
            self.assertEqual(pairs["dx12@v4"]["image"]["max_channel_difference"], 4)
            current = pairs["dx12"]
            self.assertEqual(current["image"]["max_channel_difference"], 2)
            if scene in ("taa", "fsr1", "smaa"):
                self.assertNotIn("fallback", current)
                self.assertIn(current["detail"], page)
            else:
                self.assertIn(current["fallback"], page)
        self.assertIn("67%", report["scenes"]["fsr3"]["pairs"]["dx12"]["fallback"])
        self.assertIn("camera motion", report["scenes"]["taa"]["pairs"]["dx12"]["detail"])

    def test_metal_uses_recorded_fallbacks_for_old_captures_only(self):
        root = self.add("metal", ["fsr3", "pok"], 5, 0)
        file = root / "summary.json"
        data = json.loads(file.read_text())
        data["scenes"]["fsr3"]["fallback"] = "Legacy <edge filter>"
        data["scenes"]["pok"]["log"] = "private"
        file.write_text(json.dumps(data))
        self.assertEqual(self.main(), 0, self.output.getvalue())
        report, page, _ = self.read()
        self.assertIn("Legacy &lt;edge filter&gt;", page)
        self.assertNotIn("fallback", report["scenes"]["pok"]["pairs"]["metal"])
        self.assertNotIn("private", str(report))
        self.assertNotIn("Metal is experimental", page)

    def test_detected_api_selects_column_and_rejects_conflicting_tag(self):
        root = self.add("dx12", ["taa"], 5, 1)
        file = root / "summary.json"
        data = json.loads(file.read_text())
        data["candidate_api"] = 3
        file.write_text(json.dumps(data))
        self.assertEqual(self.main(), 0, self.output.getvalue())
        report, _, _ = self.read()
        self.assertIn("fallback", report["scenes"]["taa"]["pairs"]["dx12@v3"])
        self.argv[-1] = f"dx12@v4={root}"
        self.assertEqual(self.main("--out", str(self.root / "wrong")), 2)
        data["candidate_api"] = 4
        file.write_text(json.dumps(data))
        self.assertEqual(self.main("--out", str(self.root / "current")), 0)

    def test_disjoint_inputs_and_incomplete_run_are_visible(self):
        self.add("dx12", ["ui"], 4, 1)
        self.add("dx12", ["crowd"], 4, 1, complete=False)
        self.assertEqual(self.main(), 0)
        report, page, _ = self.read()
        self.assertFalse(report["complete"])
        self.assertIn("Incomplete input runs", page)
        self.assertEqual(len(report["scenes"]), 2)

    def test_mismatched_sizes_missing_files_and_duplicate_scenes_are_errors(self):
        root = self.add("vulkan", ["hills"], 4, 1)
        candidate = root / "hills/capture/candidate/screen.png"
        matrix.write_png(candidate, [bytes(3)])
        self.assertEqual(self.main(), 2)
        self.assertFalse((self.out / "report.html").exists())
        candidate.unlink()
        self.assertEqual(self.main("--out", str(self.root / "missing")), 2)
        self.add("vulkan", ["hills"], 4, 1)
        self.assertEqual(self.main("--out", str(self.root / "duplicate")), 2)

    def test_refuses_nonempty_output_and_incorrect_renderer_label(self):
        root = self.add("dx12", ["ui"], 4, 1)
        self.argv[-1] = f"opengl={root}"
        self.assertEqual(self.main(), 2)
        self.out.mkdir()
        old = self.out / "report.html"
        old.write_text("keep")
        with self.assertRaises(SystemExit):
            self.main()
        self.assertEqual(old.read_text(), "keep")


if __name__ == "__main__":
    unittest.main()
