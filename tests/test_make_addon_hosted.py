from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def managed_assembly(il_only=True):
    """tests/addon_test_util.h managed_assembly: a PE32 DLL whose CLI header has COMIMAGE_FLAGS_ILONLY."""
    b = bytearray(0x400)
    b[0:2] = b"MZ"
    struct.pack_into("<I", b, 0x3C, 0x80)
    b[0x80:0x84] = b"PE\0\0"
    struct.pack_into("<HH", b, 0x84, 0x014C, 1)
    struct.pack_into("<HH", b, 0x94, 0xE0, 0x2102)
    struct.pack_into("<H", b, 0x98, 0x10B)
    struct.pack_into("<I", b, 0x98 + 92, 16)
    struct.pack_into("<II", b, 0x98 + 96 + 14 * 8, 0x2008, 72)
    section = 0x98 + 0xE0
    b[section:section + 5] = b".text"
    struct.pack_into("<IIII", b, section + 8, 0x1000, 0x2000, 0x200, 0x200)
    struct.pack_into("<I", b, 0x208, 72)
    struct.pack_into("<I", b, 0x208 + 16, 1 if il_only else 0)
    return bytes(b)


def run(tmp, *args):
    output = Path(tmp) / "output"
    result = subprocess.run([sys.executable, str(ROOT / "tools/make_addon.py"), "--version", "1.0.0",
                             "--out", str(output), *args], text=True, capture_output=True)
    return result, output


def folder(tmp, name, files):
    root = Path(tmp) / name
    for path, data in files.items():
        (root / path).parent.mkdir(parents=True, exist_ok=True)
        (root / path).write_bytes(data)
    return root


class HostedTests(unittest.TestCase):
    def test_ingame_lines(self):
        with tempfile.TemporaryDirectory() as tmp:
            any_dir = folder(tmp, "any", {"E3.dll": managed_assembly()})
            base = ["--name", "e3", "--kind", "hosted", "--host", "hsmono", "--slot", "apps", "--dir", str(any_dir)]
            result, output = run(tmp, *base, "--ingame", " /mono e3 ")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("\ningame /mono e3\n", (output / "hailstone-addon.txt").read_text())
            for bad in (["mono e3"], ["/"], ["/say a\tb"], ["/say \u00e9"], ["/say " + "x" * 200],
                        ["/mono e3", "/MONO e3"], ["/a", "/b", "/c", "/d", "/e"]):
                result, _ = run(tmp, *base, *(w for line in bad for w in ("--ingame", line)))
                self.assertNotEqual(result.returncode, 0, bad)
                self.assertIn("--ingame", result.stderr)

    def test_a_hosted_addon_names_its_host_and_slot(self):
        with tempfile.TemporaryDirectory() as tmp:
            any_dir = folder(tmp, "any", {"E3.dll": managed_assembly(), "E3.dll.config": b"<configuration/>"})
            win_dir = folder(tmp, "win", {"E3.dll": managed_assembly(), "libs/64bit/sqlite3.dll": b"MZ native"})
            result, output = run(tmp, "--name", "e3", "--kind", "hosted", "--host", "hsmono:10.2.0@owner/hsmono",
                                 "--slot", "apps", "--requires", "buffcore", "--dir", str(any_dir),
                                 "--platform", f"windows-x64={win_dir}")
            self.assertEqual(result.returncode, 0, result.stderr)
            manifest = (output / "hailstone-addon.txt").read_text()
            self.assertIn("kind hosted\n", manifest)
            self.assertIn("caps none\n", manifest)
            self.assertIn("host hsmono 10.2.0 owner/hsmono\n", manifest)
            self.assertIn("requires buffcore\n", manifest)
            self.assertIn("slot apps\n", manifest)
            self.assertIn("package any ", manifest)
            self.assertIn("package windows-x64 ", manifest)
            self.assertTrue((output / "e3-1.0.0.zip").exists())
            self.assertTrue((output / "e3-1.0.0-windows-x64.zip").exists())

    def test_a_plugin_offers_slots(self):
        with tempfile.TemporaryDirectory() as tmp:
            lib = folder(tmp, "lin", {"hsmono.so": b"\x7fELF"})
            result, output = run(tmp, "--name", "hsmono", "--kind", "plugin", "--caps", "read",
                                 "--required-tlos", "none", "--suggested-tlos", "none",
                                 "--hosts", "apps=native,managed", "--platform", f"linux-x64={lib}")
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("hosts apps managed,native\n", (output / "hailstone-addon.txt").read_text())

    def test_what_a_hosted_package_may_not_hold(self):
        cases = [
            ({"E3.dll": managed_assembly(), "init.lua": b"return 1\n"}, "no Lua"),
            ({"E3.dll": managed_assembly(), "E3Discord.exe": b"MZ"}, "no programs"),
            ({"libs/64bit/sqlite3.dll": b"MZ native"}, "native code"),
            ({"E3.dll": managed_assembly(il_only=False)}, "native code"),
            ({"libsqlite3.so.0": b"\x7fELF"}, "native code"),
        ]
        for files, why in cases:
            with self.subTest(files=list(files)), tempfile.TemporaryDirectory() as tmp:
                src = folder(tmp, "any", files)
                result, output = run(tmp, "--name", "e3", "--kind", "hosted", "--host", "hsmono", "--slot", "apps",
                                     "--dir", str(src))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(why, result.stderr)
                self.assertFalse((output / "hailstone-addon.txt").exists())

    def test_bad_hosted_options_are_refused(self):
        cases = [
            (["--kind", "hosted", "--slot", "apps"], "--host and --slot"),
            (["--kind", "hosted", "--host", "hsmono"], "--host and --slot"),
            (["--kind", "hosted", "--host", "hsmono", "--slot", "../up"], "--slot"),
            (["--kind", "hosted", "--host", "e3", "--slot", "apps"], "does not name itself"),
            (["--kind", "hosted", "--host", "hsmono", "--slot", "apps", "--caps", "read"], "asks for none"),
            (["--kind", "script", "--host", "hsmono", "--caps", "read"], "only for a hosted"),
            (["--kind", "script", "--hosts", "apps=managed", "--caps", "read"], "only for a plugin"),
        ]
        for extra, why in cases:
            with self.subTest(extra=extra), tempfile.TemporaryDirectory() as tmp:
                src = folder(tmp, "any", {"E3.dll": managed_assembly(), "init.lua": b"return 1\n"})
                result, _ = run(tmp, "--name", "e3", *extra, "--dir", str(src))
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(why, result.stderr)

    def test_bad_slots_offered_are_refused(self):
        for spec in ("apps", "apps=lua", "apps=managed,managed", "../up=managed"):
            with self.subTest(spec=spec), tempfile.TemporaryDirectory() as tmp:
                lib = folder(tmp, "lin", {"hsmono.so": b"\x7fELF"})
                result, _ = run(tmp, "--name", "hsmono", "--kind", "plugin", "--caps", "read", "--hosts", spec,
                                "--platform", f"linux-x64={lib}")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("--hosts", result.stderr)


class BundleTests(unittest.TestCase):
    def plugin(self, tmp, files, *extra):
        win = folder(tmp, "win", {"hsmono.dll": b"MZ plugin", **files})
        return run(tmp, "--name", "hsmono", "--kind", "plugin", "--caps", "read", "--required-tlos", "none",
                   "--suggested-tlos", "none", *extra, "--platform", f"windows-x64={win}")

    def test_a_plugin_bundles_a_runtime(self):
        with tempfile.TemporaryDirectory() as tmp:
            result, output = self.plugin(tmp, {"runtime/mono/mono-2.0-sgen.dll": b"MZ native",
                                               "runtime/mono/lib/mono/4.5/mscorlib.dll": managed_assembly(),
                                               "runtime/mono/etc/mono/config": b"<configuration/>"},
                                         "--hosts", "apps=managed", "--bundles", "runtime/mono=native,managed")
            self.assertEqual(result.returncode, 0, result.stderr)
            manifest = (output / "hailstone-addon.txt").read_text()
            self.assertIn("hosts apps managed\n", manifest)
            self.assertIn("bundles runtime/mono managed,native\n", manifest)

    def test_the_library_is_named_after_the_plugin_in_any_case(self):
        with tempfile.TemporaryDirectory() as tmp:
            win = folder(tmp, "win", {"HSMono.dll": b"MZ plugin"})
            result, _ = run(tmp, "--name", "hsmono", "--kind", "plugin", "--caps", "read", "--required-tlos", "none",
                            "--suggested-tlos", "none", "--platform", f"windows-x64={win}")
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_what_a_bundled_folder_may_not_hold(self):
        cases = [
            ({"runtime/mono/mono.exe": b"MZ"}, "managed,native", "no programs"),
            ({"runtime/mono/x.lua": b"return 1\n"}, "managed,native", "no Lua"),
            ({"runtime/mono/mono-2.0-sgen.dll": b"MZ native"}, "managed", "native code"),
            ({"runtime/mono/mscorlib.dll": managed_assembly()}, "native", ".NET assembly"),
            ({"libs/sqlite3.dll": b"MZ native"}, "managed,native", "exactly one library"),
        ]
        for files, what, why in cases:
            with self.subTest(files=list(files)), tempfile.TemporaryDirectory() as tmp:
                result, output = self.plugin(tmp, files, "--bundles", f"runtime/mono={what}")
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(why, result.stderr)
                self.assertFalse((output / "hailstone-addon.txt").exists())

    def test_bad_bundles_are_refused(self):
        cases = [
            (["--bundles", "rt"], "--bundles"),
            (["--bundles", "rt=lua"], "--bundles"),
            (["--bundles", "rt=native,native"], "--bundles"),
            (["--bundles", "../rt=native"], "--bundles"),
            (["--bundles", "a/b/c/d=native"], "--bundles"),
            (["--bundles", "ui/rt=native"], "ui/ holds"),
            (["--hosts", "apps=managed", "--bundles", "apps/rt=native"], "slot for hosted"),
            (["--bundles", "rt=native", "--bundles", "RT/x=managed"], "overlaps"),
        ]
        for extra, why in cases:
            with self.subTest(extra=extra), tempfile.TemporaryDirectory() as tmp:
                result, _ = self.plugin(tmp, {}, *extra)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(why, result.stderr)
        with tempfile.TemporaryDirectory() as tmp:
            src = folder(tmp, "s", {"init.lua": b"return 1\n"})
            result, _ = run(tmp, "--name", "s", "--kind", "script", "--caps", "read", "--bundles", "rt=native",
                            "--dir", str(src))
            self.assertIn("only for a plugin", result.stderr)


if __name__ == "__main__":
    unittest.main()
