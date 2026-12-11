from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def make(tmp, *extra, kind="script"):
    source, output = Path(tmp) / "source", Path(tmp) / "output"
    source.mkdir(exist_ok=True)
    (source / "init.lua").write_text("return 1\n")
    args = [sys.executable, str(ROOT / "tools/make_addon.py"), "--name", "app", "--kind", kind, "--version", "1.0.0",
            "--out", str(output)]
    if kind == "script":
        args += ["--caps", "read", "--dir", str(source), "--required-tlos", "none", "--suggested-tlos", "none"]
    else:
        args += ["--platform", f"linux-x64={source}"]
    return subprocess.run(args + list(extra), text=True, capture_output=True), output


class DependencyTests(unittest.TestCase):
    def test_requires_and_wants_become_manifest_records(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, output = make(tmp, "--requires", "buffcore:1.2.0", "--requires", "corelib@owner/corelib@v2",
                                  "--wants", "mapmarks:0.3.0@owner/mapmarks")
            self.assertEqual(result.returncode, 0, result.stderr)
            manifest = (output / "hailstone-addon.txt").read_text()
            self.assertIn("requires buffcore 1.2.0\n", manifest)
            self.assertIn("requires corelib owner/corelib@v2\n", manifest)
            self.assertIn("wants mapmarks 0.3.0 owner/mapmarks\n", manifest)

    def test_bad_dependencies_are_refused(self):
        for extra in (["--requires", "bad!name"], ["--requires", "app"], ["--requires", "x", "--wants", "X"],
                      ["--requires", "x:1.0"], ["--requires", "x@https://example.com/x"],
                      [arg for i in range(17) for arg in ("--requires", f"dep{i}")]):
            with self.subTest(extra=extra[:4]), tempfile.TemporaryDirectory() as tmp:
                result, output = make(tmp, *extra)
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse((output / "hailstone-addon.txt").exists())

    def test_only_scripts_and_plugins_name_other_addons(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, _ = make(tmp, "--requires", "x", kind="tool")
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("only for scripts, plugins and hosted add-ons", result.stderr)


if __name__ == "__main__":
    unittest.main()
