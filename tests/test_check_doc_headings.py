"""Tests for tools/check_doc_headings.py: section names and anchors in comments and docs."""

import contextlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "tools"))
import check_doc_headings  # noqa: E402
import sync_wiki  # noqa: E402


def run(root: Path) -> tuple[int, str]:
    out = io.StringIO()
    argv = sys.argv
    sys.argv = [check_doc_headings.__file__, str(root)]
    try:
        with contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = check_doc_headings.main()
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


class DocHeadingsCheckTest(unittest.TestCase):
    def setUp(self):
        self.tree = Tree()
        self.addCleanup(self.tree.close)
        self.tree.write(
            "docs/x.md",
            "# X\n\n## Real name (detail)\n\n- **Bold point.** text\n\nplain words\n",
        )

    def check(self, expected: int, *lines: str) -> str:
        code, out = run(self.tree.root)
        self.assertEqual(code, expected, out)
        for line in lines:
            self.assertIn(line, out)
        return out

    def test_heading_bold_and_plain_text(self):
        self.tree.write("src/a.h",
                        '// docs/x.md "Real name"\n'
                        '// docs/x.md "Bold point"\n'
                        '// docs/x.md "Gone"\n')
        out = self.check(1, 'src/a.h:3: docs/x.md has no heading "Gone"')
        self.assertEqual(out.count("has no heading"), 1)
        self.tree.write("src/a.h", '// docs/x.md "plain words"\n')
        self.check(1, 'src/a.h:1: docs/x.md has no heading "plain words"')

    def test_partial_words_and_case(self):
        self.tree.write("src/a.h", '// docs/x.md "Real nam"\n')
        self.check(1, 'src/a.h:1: docs/x.md has no heading "Real nam"')
        self.tree.write("src/a.h", '// docs/x.md "REAL NAME"\n// docs/x.md "`Real name`"\n')
        self.check(0)

    def test_reference_across_line_breaks(self):
        self.tree.write("src/a.h", '// docs/x.md "Real\n// name"\n')
        self.check(0)
        self.tree.write("src/a.h", '// docs/x.md\n// "Gone"\n')
        self.check(1, 'src/a.h:1: docs/x.md has no heading "Gone"')

    def test_reference_across_line_breaks_in_lua_and_python(self):
        self.tree.write("ui/a.lua", '-- docs/x.md "Real\n-- name"\n')
        self.tree.write("tests/a.py", '# docs/x.md "Real\n# name"\n')
        self.check(0)
        self.tree.write("ui/a.lua", '-- docs/x.md\n-- "Gone"\n')
        self.tree.write("tests/a.py", '# docs/x.md\n# "Gone"\n')
        out = self.check(1,
                         'ui/a.lua:1: docs/x.md has no heading "Gone"',
                         'tests/a.py:1: docs/x.md has no heading "Gone"')
        self.assertEqual(out.count("has no heading"), 2)

    def test_several_quotes_and_markers(self):
        cases = [
            ('// docs/x.md "Real name", "Gone"\n', 1),
            ('// docs/x.md ("Gone")\n', 1),
            ('// `docs/x.md` "Gone"\n', 1),
        ]
        for text, expected in cases:
            with self.subTest(text=text):
                self.tree.write("src/a.h", text)
                out = self.check(expected, 'src/a.h:1: docs/x.md has no heading "Gone"')
                self.assertEqual(out.count("has no heading"), 1)

    def test_skipped_documents_and_code_blocks(self):
        self.tree.write("src/a.h", '// docs/other.md "Gone"\n')
        self.tree.write("CHANGELOG.md", 'docs/x.md "Gone"\n')
        self.check(0)
        self.tree.write("docs/y.md", "# Y\n\n```\n## Inside code\n```\n")
        self.tree.write("src/a.h", '// docs/y.md "Inside code"\n')
        self.check(1, 'src/a.h:1: docs/y.md has no heading "Inside code"')

    def test_markdown_anchors(self):
        self.tree.write("docs/a.md", "[a](x.md#real-name-detail)\n")
        self.check(0)
        self.tree.write("docs/a.md", "[a](x.md#gone)\n")
        self.check(1, "docs/a.md:1: docs/x.md has no anchor #gone")
        self.tree.write("docs/a.md", "[a](#gone)\n")
        self.check(1, "docs/a.md:1: docs/a.md has no anchor #gone")
        self.tree.write("docs/a.md",
                        "https://e.org/x.md#gone\n"
                        "```\n[a](x.md#gone)\n```\n")
        self.check(0)

    def test_sync_wiki_anchor_and_duplicate_headings(self):
        self.assertEqual(sync_wiki.anchor("`get_spawn_page`"), "get_spawn_page")
        self.tree.write("docs/same.md", "# Same\n\n## Same\n")
        self.assertEqual(sync_wiki.headings(self.tree.root / "docs/same.md"), {"same", "same-1"})


if __name__ == "__main__":
    unittest.main()
