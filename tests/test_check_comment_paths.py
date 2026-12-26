"""Tests for tools/check_comment_paths.py: dead paths in comments and the external paths list."""

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_comment_paths  # noqa: E402


def run(root: Path) -> tuple[int, str]:
    out = io.StringIO()
    argv = sys.argv
    sys.argv = [check_comment_paths.__file__, str(root)]
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = check_comment_paths.main()
    finally:
        sys.argv = argv
    return code, out.getvalue()


class Tree:
    def __init__(self):
        self._dir = tempfile.TemporaryDirectory()
        self.root = Path(self._dir.name)
        (self.root / "tools/data").mkdir(parents=True)

    def write(self, rel: str, text: str) -> None:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def close(self):
        self._dir.cleanup()


class CommentPathCheckTest(unittest.TestCase):
    def setUp(self):
        self.tree = Tree()
        self.addCleanup(self.tree.close)

    def check(self, expected: int, *lines: str) -> None:
        code, out = run(self.tree.root)
        self.assertEqual(code, expected, out)
        for line in lines:
            self.assertIn(line, out)

    def test_existing_path_with_or_without_src_passes(self):
        self.tree.write("src/app/x.h", "")
        self.tree.write("src/game/a.h", "// see app/x.h, src/app/x.h\n")
        self.check(0)

    def test_missing_path_reports_file_and_line(self):
        self.tree.write("src/game/a.h", "int x;\n// app/gone.h\n")
        self.check(1, "src/game/a.h:2: names app/gone.h, which does not exist")

    def test_block_comment_reports_line_of_path(self):
        self.tree.write("src/game/a.h", "/*\n\napp/gone.h\n*/\n")
        self.check(1, "src/game/a.h:3: names app/gone.h, which does not exist")

    def test_lua_python_and_quest_comments_report_dead_paths(self):
        cases = [
            ("ui/gamepad/lib/a.lua", "-- app/gone.h\n", 1,
             "ui/gamepad/lib/a.lua:1: names app/gone.h, which does not exist"),
            ("ui/gamepad/lib/a.lua", "--[[\n\napp/gone.h\n]]\n", 3,
             "ui/gamepad/lib/a.lua:3: names app/gone.h, which does not exist"),
            ("tests/check.py", "# app/gone.h\n", 1,
             "tests/check.py:1: names app/gone.h, which does not exist"),
            ("tests/thing.quest", "# app/gone.h\n", 1,
             "tests/thing.quest:1: names app/gone.h, which does not exist"),
        ]
        for rel, text, expected, line in cases:
            with self.subTest(rel=rel, text=text):
                tree = Tree()
                self.addCleanup(tree.close)
                tree.write(rel, text)
                code, out = run(tree.root)
                self.assertEqual(code, 1, out)
                self.assertIn(line, out)

    def test_code_and_strings_do_not_count(self):
        self.tree.write("src/game/a.h",
                        '#include "app/gone.h"\n'
                        'const char* s = "app/gone.h";\n'
                        'const char* r = R"(// app/gone.h)";\n'
                        'const char* c = "// app/gone.h";\n')
        self.tree.write("ui/gamepad/lib/a.lua", "local s = [[ -- app/gone.h ]]\n")
        self.tree.write("tests/a.py", '"""# app/gone.h"""\n')
        self.check(0)

    def test_digit_separator_opens_no_string(self):
        self.tree.write("src/game/a.h", "int n = 1'000; // app/gone.h\n")
        self.check(1, "src/game/a.h:1: names app/gone.h, which does not exist")

    def test_exact_exception_and_missing_one(self):
        self.tree.write("tools/data/external_paths.txt", "zone/a.cpp\n")
        self.tree.write("src/game/a.h", "// zone/a.cpp\n")
        self.check(0)
        self.tree.write("src/game/a.h", "// zone/a.cpp\n// zone/b.cpp\n")
        self.check(1, "src/game/a.h:2: names zone/b.cpp, which does not exist")

    def test_folder_exception(self):
        self.tree.write("tools/data/external_paths.txt", "zone/*\n")
        self.tree.write("src/game/a.h", "// zone/a.cpp\n// zone/b.cpp\n")
        self.check(0)

    def test_unused_exception_fails(self):
        self.tree.write("tools/data/external_paths.txt", "zone/a.cpp\n")
        self.tree.write("src/game/a.h", "int x;\n")
        self.check(1, "tools/data/external_paths.txt: zone/a.cpp is no longer needed; remove it")

    def test_exception_for_existing_path_fails(self):
        self.tree.write("tools/data/external_paths.txt", "app/x.h\n")
        self.tree.write("src/app/x.h", "")
        self.tree.write("src/game/a.h", "// app/x.h\n")
        self.check(1, "tools/data/external_paths.txt: app/x.h is no longer needed; remove it")

    def test_unused_folder_exception_fails(self):
        self.tree.write("tools/data/external_paths.txt", "zone/*\n")
        self.tree.write("src/game/a.h", "int x;\n")
        self.check(1, "tools/data/external_paths.txt: zone/* is no longer needed; remove it")

    def test_folder_exception_for_own_folder_fails(self):
        self.tree.write("tools/data/external_paths.txt", "app/*\n")
        self.tree.write("src/app/x.h", "")
        self.tree.write("src/game/a.h", "// app/gone.h\n")
        self.check(1,
                   "tools/data/external_paths.txt: app/* is a folder of this repository; list the file",
                   "src/game/a.h:1: names app/gone.h, which does not exist")

    def test_not_paths(self):
        self.tree.write("src/game/a.h",
                        "// https://example.org/a/b.h\n"
                        "// /usr/include/a.h\n"
                        "// src/rof2*.{h,cpp}\n"
                        "// map.lua/minimap.lua\n"
                        "// x.h\n")
        self.check(0)

    def test_relative_parent_path_and_build_dir(self):
        self.tree.write("ui/lib/x.lua", "")
        self.tree.write("src/game/a.h", "// ../ui/lib/x.lua\n")
        self.check(0)
        self.tree.write("build/src/app/x.h", "")
        self.tree.write("src/game/a.h", "// src/app/x.h\n")
        self.check(1, "src/game/a.h:1: names src/app/x.h, which does not exist")


if __name__ == "__main__":
    unittest.main()
