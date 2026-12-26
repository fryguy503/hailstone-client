#!/usr/bin/env python3
"""Fails when a section name or anchor a comment or document names does not exist.

Usage: tools/check_doc_headings.py [repo root]

A document named in a comment or document (`docs/x.md`, `server/README.md` or `CONTRIBUTING.md`) may be followed by
quoted section names ("A", "B" and "C"), with backticks or a markdown link and an optional comma or parenthesis around
them, also across a line break and comment markers. Each quoted name, in lower case and words only, must appear as
whole words in a heading or a bold point (**...**) of that document. A document named here that is not in the
repository is skipped: it is often another project's.

A markdown link to a `.md` file with an anchor (`[text](docs/x.md#anchor)` or `[text](#anchor)`), outside code blocks,
must name a heading of the target as tools/sync_wiki.py anchors it. URLs are skipped.

CI runs it; it exits 1 when a section name or anchor names no heading.
"""

import os
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_comment_paths import EXT, SKIP_NESTED, SKIP_TOP  # noqa: E402
from sync_wiki import heading_texts, headings  # noqa: E402

EXTENSIONS = {f".{ext}" for ext in EXT} | {".in"}
SKIP_FILES = {"CHANGELOG.md"}
TAIL = r'(?:,?\s+(?:and\s+|or\s+)?"[^"]{2,140}")*'
REFERENCE = re.compile(
    r'(?<![\w/.-])((?:docs/[A-Za-z0-9_./-]+|server/README|CONTRIBUTING)\.md)'
    r'`?(?:\]\([^)\s]*\))?,?\s+\(?("[^"]{2,140}"' + TAIL + r")"
)
QUOTED = re.compile(r'"([^"]+)"')
BOLD = re.compile(r"\*\*(.+?)\*\*")
COMMENT_LINE_START = re.compile(r"\n[ \t]*(?://+|--|#+|\*|;|>)?[ \t]*")
LINK = re.compile(r"\]\(([^)\s#]*)#([^)\s]+)\)")
SCHEME = re.compile(r"\w+:")


def norm(text: str) -> str:
    """Lower-case words of text, padded with spaces so a match is whole words."""
    text = re.sub(r"\[([^\]]*)\]\([^)]*\)", r"\1", text)
    text = re.sub(r"[`*_]", "", text.lower())
    return " " + " ".join(re.findall(r"[^\W_]+", text)) + " "


def bold_texts(path: Path) -> list[str]:
    """Normalized bold points of a markdown file, outside code blocks and headings."""
    lines = []
    in_code = False
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.lstrip().startswith("```"):
            in_code = not in_code
            lines.append("")
        elif in_code or line.startswith("#"):
            lines.append("")
        else:
            lines.append(line)
    joined = re.sub(r"\n(?!\n)[ \t]*", " ", "\n".join(lines))
    return [norm(m.group(1)) for m in BOLD.finditer(joined)]


def strip_code_blocks(text: str) -> str:
    """The text with fenced code blocks blanked, keeping its line count."""
    lines = []
    fence = None
    for line in text.splitlines():
        stripped = line.lstrip()
        if fence:
            lines.append("")
            if stripped.startswith(fence):
                fence = None
            continue
        m = re.match(r"(```+|~~~+)", stripped)
        if m:
            fence = m.group(1)
            lines.append("")
            continue
        lines.append(line)
    return "\n".join(lines)


def source_files(root: Path):
    """Repository-relative paths of the files whose text is searched."""
    for dirpath, dirnames, filenames in os.walk(root):
        rel_dir = Path(dirpath).relative_to(root).as_posix()
        rel_dir = "" if rel_dir == "." else rel_dir
        keep = []
        for name in dirnames:
            rel = f"{rel_dir}/{name}" if rel_dir else name
            if name == "__pycache__" or rel in SKIP_NESTED:
                continue
            if not rel_dir and (
                name in SKIP_TOP
                or name == "third_party"
                or (name.startswith(".") and name != ".github")
                or name == "build"
                or name.startswith("build-")
            ):
                continue
            keep.append(name)
        dirnames[:] = keep
        for name in sorted(filenames):
            rel = f"{rel_dir}/{name}" if rel_dir else name
            if rel in SKIP_FILES:
                continue
            if Path(name).suffix.lower() in EXTENSIONS:
                yield rel


def check(root: Path) -> list[str]:
    errors = []
    cache: dict[str, tuple[list[str], list[str]]] = {}

    def terms(doc: str) -> tuple[list[str], list[str]]:
        if doc not in cache:
            path = root / doc
            cache[doc] = ([norm(text) for text in heading_texts(path)], bold_texts(path))
        return cache[doc]

    for rel in source_files(root):
        text = (root / rel).read_text(encoding="utf-8", errors="replace")
        joined = COMMENT_LINE_START.sub("\n", text)
        for m in REFERENCE.finditer(joined):
            doc = m.group(1)
            if not (root / doc).is_file():
                continue
            line = joined.count("\n", 0, m.start()) + 1
            heads, bolds = terms(doc)
            for quote in QUOTED.findall(m.group(2)):
                wanted = norm(quote)
                if wanted.strip() and any(wanted in h for h in heads + bolds):
                    continue
                shown = " ".join(quote.split())
                errors.append(f'{rel}:{line}: {doc} has no heading "{shown}"')
        if not rel.endswith(".md"):
            continue
        clean = strip_code_blocks(text)
        for m in LINK.finditer(clean):
            target, frag = m.group(1), m.group(2)
            if SCHEME.match(target):
                continue
            doc = os.path.normpath((Path(rel).parent / target).as_posix()) if target else rel
            if not doc.endswith(".md") or not (root / doc).is_file():
                continue
            if frag not in headings(root / doc):
                line = clean.count("\n", 0, m.start()) + 1
                errors.append(f"{rel}:{line}: {doc} has no anchor #{frag}")
    return errors


def main() -> int:
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent
    errors = check(root)
    for line in errors:
        print(line)
    if errors:
        print(f"{len(errors)} section reference(s) or anchor(s) name no heading: fix the reference or the heading",
              file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
