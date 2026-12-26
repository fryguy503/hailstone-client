"""Tests for tools/check_unused_functions.py: unused functions in src headers and the list."""

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_unused_functions  # noqa: E402


def run(root: Path, *args: str) -> tuple[int, str]:
    out = io.StringIO()
    argv = sys.argv
    sys.argv = [check_unused_functions.__file__, *args, str(root)]
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = check_unused_functions.main()
    finally:
        sys.argv = argv
    return code, out.getvalue()


class Tree:
    def __init__(self):
        self._dir = tempfile.TemporaryDirectory()
        self.root = Path(self._dir.name)

    def write(self, rel: str, text: str) -> None:
        path = self.root / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")

    def close(self):
        self._dir.cleanup()


class UnusedFunctionCheckTest(unittest.TestCase):
    def setUp(self):
        self.tree = Tree()
        self.addCleanup(self.tree.close)

    def check(self, expected: int, *lines: str, args: tuple[str, ...] = ()) -> str:
        code, out = run(self.tree.root, *args)
        self.assertEqual(code, expected, out)
        for line in lines:
            self.assertIn(line, out)
        return out

    def write_gone(self):
        self.tree.write("src/game/a.h", "#pragma once\nint gone_fn();\n")
        self.tree.write("src/game/a.cpp", "int gone_fn() { return 1; }\n")

    def test_unused_declaration_reports_header_line(self):
        self.write_gone()
        out = self.check(1, "src/game/a.h:2: gone_fn is used nowhere")
        self.assertEqual(out.count("is used nowhere"), 1)

    def test_uses_in_sources_tests_tools_mm_and_platform_code(self):
        cases = [
            ("src/game/b.cpp", "int caller() { return gone_fn(); }\n"),
            ("tests/t.cpp", "int test() { return gone_fn(); }\n"),
            ("tools/t.cpp", "int tool() { return gone_fn(); }\n"),
            ("src/game/b.mm", "int objc() { return gone_fn(); }\n"),
            ("src/game/b.cpp", "#ifdef _WIN32\nint win() { return gone_fn(); }\n#endif\n"),
        ]
        for rel, text in cases:
            with self.subTest(rel=rel, text=text):
                tree = Tree()
                self.addCleanup(tree.close)
                tree.write("src/game/a.h", "#pragma once\nint gone_fn();\n")
                tree.write("src/game/a.cpp", "int gone_fn() { return 1; }\n")
                tree.write(rel, text)
                code, out = run(tree.root)
                self.assertEqual(code, 0, out)

    def test_comments_strings_macros_tables_and_inline_callers(self):
        self.write_gone()
        self.tree.write("src/game/b.cpp", '// gone_fn\nconst char* s = "gone_fn";\n')
        self.check(1, "src/game/a.h:2: gone_fn is used nowhere")
        self.tree.write("src/game/b.cpp", "#define CALL gone_fn\n")
        self.check(0)
        self.tree.write("src/game/b.cpp", "void (*const table[])() = {&gone_fn};\n")
        self.check(0)
        self.tree.write("src/game/a.h",
                        "#pragma once\nint gone_fn();\ninline int caller() { return gone_fn(); }\n")
        self.tree.write("src/game/a.cpp",
                        "int gone_fn() { return 1; }\nint use_caller() { return caller(); }\n")
        self.tree.write("src/game/b.cpp", "")
        self.check(0)

    def test_methods_virtuals_constructors_and_destructors(self):
        self.tree.write("src/game/a.h",
                        "#pragma once\nclass X {\npublic:\n    int gone_fn() const { return x_; }\n"
                        "    int x_ = 0;\n};\n")
        self.check(1, "src/game/a.h:4: gone_fn is used nowhere")
        self.tree.write("src/game/a.h",
                        "#pragma once\nclass X {\npublic:\n    int gone_fn() const;\n};\n")
        self.tree.write("src/game/a.cpp", "int X::gone_fn() const { return 1; }\n")
        self.check(1, "src/game/a.h:4: gone_fn is used nowhere")
        self.tree.write("src/game/a.h",
                        "#pragma once\nclass Base {\npublic:\n    virtual void f() = 0;\n};\n"
                        "class Derived : public Base {\npublic:\n    void f() override {}\n};\n")
        self.tree.write("src/game/a.cpp", "")
        self.check(0)
        self.tree.write("src/game/a.h",
                        "#pragma once\nclass X {\npublic:\n    X();\n    ~X();\n};\n")
        self.check(0)

    def test_initializers_default_arguments_and_templates(self):
        self.tree.write("src/game/a.h",
                        "#pragma once\n"
                        "int gone_fn();\n"
                        "static const int k = gone_fn();\n")
        self.tree.write("src/game/a.cpp", "int gone_fn() { return 1; }\n")
        self.check(0)
        self.tree.write("src/game/a.h",
                        "#pragma once\n"
                        "int gone_fn();\n"
                        "void g(int a = gone_fn());\n")
        self.tree.write("src/game/a.cpp", "int gone_fn() { return 1; }\nvoid use_g() { g(); }\n")
        self.check(0)
        self.tree.write("src/game/a.h", "#pragma once\ntemplate <class T> T gone_fn(T v) { return v; }\n")
        self.tree.write("src/game/a.cpp", "")
        self.check(1, "src/game/a.h:2: gone_fn is used nowhere")

    def test_browser_cmake_and_cpp_only(self):
        self.write_gone()
        self.tree.write("web/x.js", "_gone_fn();\n")
        self.check(0)
        self.tree.write("web/x.js", "")
        self.tree.write("CMakeLists.txt", "target_sources(hailstone PRIVATE gone_fn)\n")
        self.check(0)
        self.tree.write("CMakeLists.txt", "")
        self.tree.write("src/game/a.h", "#pragma once\n")
        self.tree.write("src/game/a.cpp", "int only_here() { return 1; }\n")
        self.check(0)

    def test_list_covers_unused_function(self):
        self.write_gone()
        self.tree.write("tools/data/unused_functions.txt",
                        "# keep this comment\n"
                        "gone_fn src/game/a.h\n")
        self.check(0)

    def test_same_name_in_another_header_is_not_covered(self):
        self.tree.write("src/game/a.h", "#pragma once\nint gone_fn();\n")
        self.tree.write("src/game/b.h", "#pragma once\nint gone_fn();\n")
        self.tree.write("src/game/a.cpp", "int gone_fn() { return 1; }\n")
        self.tree.write("tools/data/unused_functions.txt", "gone_fn src/game/a.h\n")
        out = self.check(1, "src/game/b.h:2: gone_fn is used nowhere")
        self.assertEqual(out.count("is used nowhere"), 1)

    def test_stale_list_lines_fail(self):
        cases = [
            ("used", "int gone_fn() { return 1; }\nint caller() { return gone_fn(); }\n", "gone_fn src/game/a.h"),
            ("gone", "", "gone_fn src/game/a.h"),
            ("wrong header", "int gone_fn() { return 1; }\n", "gone_fn src/game/b.h"),
        ]
        for label, cpp, entry in cases:
            with self.subTest(label=label):
                tree = Tree()
                self.addCleanup(tree.close)
                if label == "gone":
                    tree.write("src/game/a.h", "#pragma once\n")
                else:
                    tree.write("src/game/a.h", "#pragma once\nint gone_fn();\n")
                tree.write("src/game/a.cpp", cpp)
                tree.write("tools/data/unused_functions.txt", f"{entry}\n")
                code, out = run(tree.root)
                self.assertEqual(code, 1, out)
                self.assertIn(f"tools/data/unused_functions.txt: {entry} is no longer needed; remove it", out)
                self.assertEqual(out.count("no longer needed"), 1)

    def test_update_removes_only_stale_lines(self):
        self.tree.write("src/game/a.h",
                        "#pragma once\nint gone_fn();\nint used_fn();\nint new_fn();\n")
        self.tree.write("src/game/a.cpp",
                        "int gone_fn() { return 1; }\nint used_fn() { return 2; }\n"
                        "int caller() { return used_fn(); }\n")
        self.tree.write("tools/data/unused_functions.txt",
                        "# keep this comment\n"
                        "used_fn src/game/a.h\n"
                        "gone_fn src/game/a.h\n")
        out = self.check(1, "src/game/a.h:4: new_fn is used nowhere", args=("--update",))
        self.assertEqual((self.tree.root / "tools/data/unused_functions.txt").read_text(encoding="utf-8"),
                         "# keep this comment\ngone_fn src/game/a.h\n")
        self.assertNotIn("new_fn src/game/a.h", out)
        self.assertEqual(out.count("is used nowhere"), 1)


if __name__ == "__main__":
    unittest.main()
