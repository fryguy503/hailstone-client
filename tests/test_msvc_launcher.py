import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]

# A stand-in for cl.exe or lib.exe under Wine: it counts its runs, prints a /showIncludes line, and fails with
# FAKE_MESSAGE (and FAKE_STATUS) on its first FAKE_FAILS runs.
FAKE_TOOL = """#!/bin/sh
count="$(dirname "$0")/runs.txt"
n=$(( $(cat "$count" 2>/dev/null || echo 0) + 1 ))
echo "$n" > "$count"
echo "Note: including file: z:/src/a.h"
if [ "$n" -le "${FAKE_FAILS:-0}" ]; then
  printf '%b\\n' "$FAKE_MESSAGE"
  exit "${FAKE_STATUS:-2}"
fi
echo "warning on stderr" >&2
exit 0
"""


class MsvcLauncherTests(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.root = Path(self.dir.name)
        self.env = dict(os.environ, PATH=f"{self.root}:{os.environ['PATH']}")
        sleep = self.root / "sleep"
        sleep.write_text('#!/bin/sh\necho "$1" >> "$(dirname "$0")/delays"\n')
        sleep.chmod(0o755)
        self.tool = self.root / "cl"
        self.tool.write_text(FAKE_TOOL)
        self.tool.chmod(0o755)

    def tearDown(self):
        self.dir.cleanup()

    def run_tool(self, fails, message, script="msvc_launcher.sh", args=None, tries=None):
        env = dict(self.env, FAKE_FAILS=str(fails), FAKE_MESSAGE=message)
        env.pop("MSVC_LAUNCHER_TRIES", None)
        if tries:
            env["MSVC_LAUNCHER_TRIES"] = str(tries)
        cmd = ["bash", str(ROOT / "tools/docker" / script)]
        if script == "msvc_launcher.sh":
            cmd.append(str(self.tool))
        else:
            env["LIB_TOOL"] = str(self.tool)
        r = subprocess.run(cmd + (args or ["/c", "a.cpp"]), env=env, capture_output=True, text=True, check=False)
        runs = self.root / "runs.txt"
        return r, int(runs.read_text()) if runs.exists() else 0

    def test_a_passing_tool_runs_once_with_its_output_unchanged(self):
        r, runs = self.run_tool(0, "")
        self.assertEqual(r.returncode, 0)
        self.assertEqual(runs, 1)
        self.assertEqual(r.stdout, "Note: including file: z:/src/a.h\n")
        self.assertEqual(r.stderr, "warning on stderr\n")

    def test_a_header_that_did_not_open_is_compiled_again(self):
        r, runs = self.run_tool(1, "z:/src/a.cpp(6): fatal error C1083: Cannot open include file: 'format': "
                                   "No such file or directory")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(runs, 2)
        self.assertIn("msvc_launcher: C1083 under Wine at try 1 of 5", r.stderr)
        self.assertNotIn("Cannot open include file", r.stdout)
        self.assertIn("Cannot open include file: 'format'", r.stderr)
        self.assertNotIn("Note: including file", r.stderr)
        self.assertEqual(r.stdout.count("Note: including file"), 1)

    def test_retry_delays_and_default_limit(self):
        r, runs = self.run_tool(9, "LINK : fatal error LNK1104: cannot open file 'a.obj'")
        self.assertEqual((r.returncode, runs), (2, 5))
        self.assertEqual((self.root / "delays").read_text().splitlines(), ["1", "2", "3", "4"])
        self.assertEqual(r.stderr.count("cannot open file 'a.obj'"), 4)

    def test_an_object_that_did_not_open_is_archived_again(self):
        r, runs = self.run_tool(2, "LINK : fatal error LNK1104: cannot open file 'a.cpp.obj'", script="msvc_lib.sh",
                                args=["/nologo", "/out:a.lib", "@a.rsp"])
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(runs, 3)
        self.assertIn("LNK1104 under Wine at try 2 of 5", r.stderr)

    def test_an_internal_error_in_file_reading_is_compiled_again(self):
        r, runs = self.run_tool(1, "a.h(29): fatal error C1001: Internal compiler error.\\n"
                                   "(compiler file 'D:\\\\src\\\\p0io.c', line 2581)")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(runs, 2)
        self.assertIn("C1001 (p0io.c) under Wine", r.stderr)

    def test_another_internal_error_is_reported_at_once(self):
        r, runs = self.run_tool(5, "a.cpp(3): fatal error C1001: Internal compiler error.\\n"
                                   "(compiler file 'D:\\\\src\\\\p2\\\\main.c', line 220)")
        self.assertEqual(r.returncode, 2)
        self.assertEqual(runs, 1)

    def test_a_compile_error_is_reported_at_once_with_its_status(self):
        r, runs = self.run_tool(5, "a.cpp(3): error C2065: 'x': undeclared identifier")
        self.assertEqual(r.returncode, 2)
        self.assertEqual(runs, 1)
        self.assertIn("C2065", r.stdout)
        self.assertNotIn("msvc_launcher", r.stderr)

    def test_a_file_that_never_opens_fails_after_the_last_try(self):
        r, runs = self.run_tool(9, "a.cpp(1): fatal error C1083: Cannot open include file: 'gone.h'", tries=2)
        self.assertEqual(r.returncode, 2)
        self.assertEqual(runs, 2)
        self.assertIn("Cannot open include file: 'gone.h'", r.stdout)
        self.assertEqual(r.stderr.count("running it again"), 1)

    @unittest.skipUnless(shutil.which("cmake") and shutil.which("ninja"), "needs CMake and Ninja")
    def test_reconfigure_replaces_the_archiver_in_both_ninja_rules(self):
        # Use native compiler detection to reproduce an older build folder that saved its own archiver.
        (self.root / "CMakeLists.txt").write_text("""cmake_minimum_required(VERSION 3.25)
project(hailstone LANGUAGES C CXX)
add_library(hailstone_lua STATIC a.c)
add_library(hailstone_engine STATIC b.cpp)
""")
        for name in ("a.c", "b.cpp"):
            (self.root / name).touch()
        (self.root / "update-key.pub").write_text("0" * 64)
        (self.root / ".wine").mkdir()
        (self.root / ".wine/system.reg").touch()
        for name in ("wine", "wineserver"):
            (self.root / name).symlink_to("/bin/true")
        env = dict(self.env, HOME=str(self.root), MSVC_DIR=str(self.root), BUILD_TARGETS="help",
                   CMAKE_C_COMPILER_LAUNCHER="", CMAKE_CXX_COMPILER_LAUNCHER="")

        def run(*args):
            result = subprocess.run(args, cwd=self.root, env=env, capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

        run("cmake", "-S", ".", "-B", "build", "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release")
        rules = self.root / "build/CMakeFiles/rules.ninja"
        self.assertNotIn("msvc_lib.sh", rules.read_text())
        run("bash", ROOT / "tools/docker/msvc_build.sh", ".", "build")
        self.assertEqual(rules.read_text().count("/msvc_lib.sh"), 2)

    def test_windows_nightly_caps_jobs_even_with_an_exported_override(self):
        # Exercise only package_build. The rest of nightly.sh fetches and runs the nightly checkout.
        script = (ROOT / "tools/nightly.sh").read_text()
        start = script.index("package_build() {")
        function = script[start:script.index("\n}", start) + 2]
        build = self.root / "tools/docker/build.sh"
        build.parent.mkdir(parents=True)
        build.write_text('#!/bin/sh\necho "$CPUS $JOBS"\n')
        build.chmod(0o755)
        for platform, jobs, expected in [("windows-x64", 20, "4 4"), ("windows-x64", 2, "2 2"),
                                         ("linux-x64", 20, "20 12")]:
            subprocess.run(["bash", "-uc", function + '\npackage_build "$1" nightly package.log', "test", platform],
                           env=dict(self.env, JOBS="12", jobs=str(jobs), cache="."), cwd=self.root, check=True)
            self.assertEqual((self.root / "package.log").read_text().strip(), expected)

    def test_response_file_include_folders_become_z_paths(self):
        rsp = self.root / "a.rsp"
        rsp.write_text('-I/src/include "/I/quoted" -external:I/ext -Iz:/kept /Fo/out/a.obj\n')
        r, _ = self.run_tool(0, "", args=["/c", f"@{rsp}"])
        self.assertEqual(r.returncode, 0)
        self.assertEqual(rsp.read_text(),
                         '-Iz:/src/include "/Iz:/quoted" -external:Iz:/ext -Iz:/kept /Fo/out/a.obj\n')


if __name__ == "__main__":
    unittest.main()
