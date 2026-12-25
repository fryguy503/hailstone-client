from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SIDE_MODULE = b"\0asm\x01\0\0\0\0\x0f\x08dylink.0" + bytes(40)
PROGRAM = b"\0asm\x01\0\0\0\x01\x04\x01\x60\0\0" + bytes(40)


class WebTests(unittest.TestCase):
    """The browser build's packages (docs/web.md "Plugins")."""

    def run_tool(self, files, kind="plugin", platform="web-wasm32"):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "web"
            for path, data in files.items():
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).write_bytes(data)
            out = Path(tmp) / "out"
            r = subprocess.run([sys.executable, str(ROOT / "tools/make_addon.py"), "--name", "hud", "--kind", kind,
                                "--version", "1.0.0", "--caps", "read" if kind == "plugin" else "", "--platform",
                                f"{platform}={root}", "--out", str(out)], text=True, capture_output=True)
            manifest = out / "hailstone-addon.txt"
            return r, manifest.read_text() if r.returncode == 0 else ""

    def test_a_plugin(self):
        r, manifest = self.run_tool({"hud.wasm": SIDE_MODULE, "ui/modern/hud.lua": b"x = 1\n", "hud.ini": b"[a]\n"})
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("package web-wasm32 ", manifest)
        self.assertIn("hud-1.0.0-web-wasm32.zip", manifest)

    def test_refused(self):
        for files, kind, platform, why in [
                ({"hud.wasm": PROGRAM}, "plugin", "web-wasm32", "side module"),
                ({"hud.so": b"\x7fELF"}, "plugin", "web-wasm32", "exactly one library"),
                ({"hud.wasm": SIDE_MODULE, "x.so": b"\x7fELF"}, "plugin", "web-wasm32", "no other programs"),
                ({"hud.wasm": SIDE_MODULE}, "plugin", "web-x64", "web-wasm32"),
                ({"hud": PROGRAM}, "tool", "web-wasm32", "no tool"),
                ({"hud.wasm": SIDE_MODULE}, "upscaler", "web-wasm32", "no upscaler")]:
            with self.subTest(why=why, kind=kind):
                r, _ = self.run_tool(files, kind, platform)
                self.assertNotEqual(r.returncode, 0)
                self.assertIn(why, r.stderr)


if __name__ == "__main__":
    unittest.main()
