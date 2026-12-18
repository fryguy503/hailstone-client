from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

TOOLS = Path(__file__).resolve().parents[1] / "tools"


sys.path.insert(0, str(TOOLS))
from make_addon_simple import install_platform, this_platform
sys.path.pop(0)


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

    def run_simple(self, *args, name="autoloot", kind="script", version="1.3.0", binaries=None):
        return subprocess.run([sys.executable, str(TOOLS / "make_addon_simple.py"), "--name", name,
                               "--kind", kind, "--version", version, "--bin", str(binaries or self.root), *map(str, args)],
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

    def test_hosted_install_prefers_platform_then_any(self):
        packages = {"any": "portable.zip", "linux-x64": "linux.zip"}
        self.assertEqual(install_platform("hosted", packages, "linux-x64"), "linux-x64")
        self.assertEqual(install_platform("hosted", packages, "windows-x64"), "any")
        self.assertEqual(install_platform("hosted", packages, ""), "any")
        self.assertEqual(install_platform("plugin", packages, "windows-x64"), "windows-x64")

    @unittest.skipUnless(os.environ.get("HAILSTONE_TEST_ADDON_BIN"), "needs local installer and example plugin")
    def test_local_hosted_install_and_update(self):
        binaries = Path(os.environ["HAILSTONE_TEST_ADDON_BIN"]).resolve()
        client = self.root / "client"
        client.mkdir()
        platform = this_platform()
        extension = {"linux": ".so", "windows": ".dll", "macos": ".dylib"}[platform.split("-")[0]]
        host = self.root / "host"
        host.mkdir()
        shutil.copyfile(binaries / "hailstone" / "plugins" / ("MQ2Example" + extension), host / ("host" + extension))

        def install(name, kind, version, *args):
            result = self.run_simple("--install", client, "--unsigned", *args, name=name,
                                     kind=kind, version=version, binaries=binaries)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        install("host", "plugin", "1.0.0", "--caps", "read", "--hosts", "apps=managed",
                "--platform", f"{platform}={host}")
        for variant in ("portable", "specific"):
            folder = self.root / variant
            folder.mkdir()
            (folder / "data.txt").write_text(variant)
        common = ("--host", "host", "--slot", "apps", "--dir", self.root / "portable")
        data = client / "plugins" / "host" / "apps" / "sample" / "data.txt"
        install("sample", "hosted", "1.0.0", *common)
        self.assertEqual(data.read_text(), "portable")
        install("sample", "hosted", "1.1.0", *common, "--platform", f"{platform}={self.root / 'specific'}")
        self.assertEqual(data.read_text(), "specific")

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

    def test_cleanup_preserves_inputs_and_install_root(self):
        out = self.root / "out"
        source = out / "release" / "source"
        source.mkdir(parents=True)
        marker = source / "init.lua"
        marker.write_text("keep")
        for args in (("--di", source), ("--plat", f"linux-x64={source}"),
                     ("--dir", self.src, "--install", source)):
            with self.subTest(args=args):
                result = self.run_simple("--out", out, "--unsigned", "--caps", "read", *args)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("must be", result.stderr)
                self.assertEqual(marker.read_text(), "keep")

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
