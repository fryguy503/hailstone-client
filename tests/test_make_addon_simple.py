from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / "tools"


class SimpleAddonTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.home = self.root / "home"
        self.src = self.root / "autoloot"
        self.src.mkdir()
        (self.src / "init.lua").write_text("print('hi')\n")
        self.env = dict(os.environ, HOME=str(self.home), USERPROFILE=str(self.home))

    def run_simple(self, *args):
        return subprocess.run([sys.executable, str(TOOLS / "make_addon_simple.py"), "--name", "autoloot",
                               "--kind", "script", "--version", "1.3.0", "--bin", str(self.root), *map(str, args)],
                              capture_output=True, text=True, env=self.env)

    def test_default_output_and_passed_options(self):
        # No --out: hailstone-release/<name> in the home folder. --caps and --author go on to make_addon.py.
        result = self.run_simple("--dir", self.src, "--caps", "read", "--required-tlos", "Me",
                                 "--suggested-tlos", "none", "--author", "Some One", "--unsigned")
        self.assertEqual(result.returncode, 0, result.stderr)
        release = self.home / "hailstone-release" / "autoloot" / "release"
        manifest = (release / "hailstone-addon.txt").read_text()
        self.assertIn("caps read", manifest)
        self.assertIn("author Some One", manifest)
        self.assertTrue((release / "autoloot-1.3.0.zip").is_file())
        self.assertIn(str(release), result.stdout)
        self.assertNotIn("Signing key", result.stdout)

    def test_previous_release_emptied(self):
        release = self.home / "hailstone-release" / "autoloot" / "release"
        release.mkdir(parents=True)
        (release / "autoloot-1.2.0.zip").write_text("old")
        result = self.run_simple("--dir", self.src, "--caps", "read", "--unsigned")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse((release / "autoloot-1.2.0.zip").exists())

    def test_folders_kept_apart(self):
        # The add-on's own folder inside the output is refused before release/ is emptied.
        out = self.root / "out"
        inside = out / "release" / "autoloot"
        inside.mkdir(parents=True)
        (inside / "init.lua").write_text("")
        result = self.run_simple("--dir", inside, "--out", out, "--caps", "read", "--unsigned")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("must be apart", result.stderr)
        self.assertTrue((inside / "init.lua").exists())
        # Keys inside the default output are refused before a key is made.
        keys = self.home / "hailstone-release" / "autoloot" / "keys"
        keys.mkdir(parents=True)
        result = self.run_simple("--dir", self.src, "--keys", keys, "--caps", "read")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--keys must be separate", result.stderr)
        self.assertFalse((keys / "author.key").exists())

    def test_signing_needs_the_tool(self):
        keys = self.home / "hailstone-keys"
        keys.mkdir(parents=True)
        (keys / "author.key").write_text("key")
        result = self.run_simple("--dir", self.src, "--caps", "read")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("hailstone_sign", result.stderr)

    def test_signing_key_never_made_unasked(self):
        # No author.key: stopped before anything is made, unless --new-key asks for one (which needs the tool).
        result = self.run_simple("--dir", self.src, "--caps", "read")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("--new-key", result.stderr)
        self.assertFalse((self.home / "hailstone-keys").exists())
        self.assertFalse((self.home / "hailstone-release").exists())
        result = self.run_simple("--dir", self.src, "--caps", "read", "--new-key")
        self.assertIn("hailstone_sign", result.stderr)


if __name__ == "__main__":
    unittest.main()
