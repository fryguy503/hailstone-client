import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / "tools"


class AnimationPackageTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.pack = self.root / "input"
        self.pack.mkdir()
        self.out = self.root / "output"

    def rejected(self, keys, reason, name="moves", out=True, env=None):
        cmd = [sys.executable, str(TOOLS / "make_animation_addon.py"), "--pack", self.pack, "--keys", keys,
               "--name", name, "--version", "1.0.0", "--bin", self.root]
        if out:
            cmd += ["--out", self.out]
        result = subprocess.run(cmd, capture_output=True, text=True, env=env)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(reason, result.stderr)

    def test_preserve_keys_before_output_cleanup(self):
        for area in ("release", "sealed"):
            with self.subTest(area=area):
                keys = self.out / area / "keys"
                keys.mkdir(parents=True)
                marker = keys / "author.key"
                marker.write_text("sentinel")
                self.rejected(keys, "--keys must be separate")
                self.assertEqual(marker.read_text(), "sentinel")
                self.assertFalse((keys / "moves.key").exists())

    def test_preserve_install_root(self):
        for area in ("release", "sealed"):
            root = self.out / area / "client"
            root.mkdir(parents=True)
            marker = root / "settings.ini"
            marker.write_text("keep")
            result = subprocess.run([sys.executable, str(TOOLS / "make_animation_addon.py"), "--pack", self.pack,
                                     "--name", "moves", "--version", "1.0.0", "--out", self.out,
                                     "--install", root, "--plain", "--unsigned"], capture_output=True, text=True)
            self.assertIn("--install must be outside", result.stderr)
            self.assertEqual(marker.read_text(), "keep")

    def test_directory_alias(self):
        alias = self.root / "alias"
        self.out.mkdir()
        try:
            alias.symlink_to(self.out, target_is_directory=True)
        except OSError:
            self.skipTest("directory symlinks unavailable")
        self.rejected(alias / "release", "--keys must be separate")
        self.assertFalse((self.out / "release").exists())

    def test_default_output(self):
        # Without --out the release goes to hailstone-release/<name> in the home folder: keys inside it are refused.
        home = self.root / "home"
        keys = home / "hailstone-release" / "moves" / "keys"
        keys.mkdir(parents=True)
        env = dict(os.environ, HOME=str(home), USERPROFILE=str(home))
        self.rejected(keys, "--keys must be separate", out=False, env=env)
        self.assertFalse((keys / "moves.key").exists())

    def test_signing_key_never_made_unasked(self):
        keys = self.root / "keys"
        self.rejected(keys, "--new-key")
        self.assertFalse(keys.exists())

    def test_invalid_key_names(self):
        for name in ("../moves", "author", "Author"):
            self.rejected(self.root / "keys", "invalid --name", name)
        self.assertFalse((self.root / "keys").exists())

    def test_model_filenames(self):
        cmd = [sys.executable, str(TOOLS / "make_addon.py"), "--name", "moves", "--kind", "animation",
               "--dir", self.pack, "--version", "1.0.0", "--out", self.out]
        (self.pack / "DAM.glb").write_bytes(b"clip")
        (self.pack / "pack.ini").touch()
        for name in ("daf.glb", "DAF.GLB", "daf.hsglb", "DAF.INI"):
            with self.subTest(name=name):
                path = self.pack / name
                path.touch()
                result = subprocess.run(cmd, capture_output=True, text=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("uppercase model code", result.stderr)
                path.unlink()
        subprocess.run(cmd, check=True, capture_output=True)
