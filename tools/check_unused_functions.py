#!/usr/bin/env python3
"""Fails when a function declared in a header under src/ is used nowhere.

Usage: tools/check_unused_functions.py [--update] [repo root]

A function declared in a header under src/ (free or in a class) whose name appears nowhere else in the code than its
own declarations and definitions is unused. Declarations are found with comments and strings removed, at namespace or
class level only, outside parentheses, with a type before the name and `;`, `{`, `= 0` or `= default` after it.
Everything else counts as a use: function bodies, initializers, default arguments, macros (preprocessor lines),
`override` / `final`, `using` and `friend`. Constructors, destructors and operators do not count.

Uses are searched in C and C++ files, `.js` and `.html` under src, sdk, tests, tools, plugins, server, web, shaders
and cmake, and in every word of CMakeLists.txt and `*.cmake`. A word that starts with `_` also counts without that
underscore (the browser build calls `_name`). `#if` lines are not evaluated, so code of every platform counts.
plugins/nms, plugins/projecttriune, plugins/hsmono and `__pycache__` are skipped.

The list in tools/data/unused_functions.txt holds `<name> <header>` per line; `#` lines are comments. A function not in
the list fails, and so does a listed one that is used, gone or in another header: remove it. `--update` removes only
such redundant lines and never adds one, leaving the other lines and comments as they are.

What it does not see: a name that also appears elsewhere in the code counts as used; names a macro makes with `##`
are not seen as declarations; repositories that build on this code (hailstone-texstudio, hailstone-nms and server
plugins) are not searched, so the functions they call belong in the list.
"""

import os
import re
import sys
from collections import Counter, defaultdict
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_comment_paths import C_TOKENS, SKIP_NESTED  # noqa: E402
from check_core_names import C_EXT  # noqa: E402

ROOTS = ("src", "sdk", "tests", "tools", "plugins", "server", "web", "shaders", "cmake")
EXTENSIONS = C_EXT | {".js", ".html"}
LIST = Path("tools/data/unused_functions.txt")

WORD = re.compile(r"[A-Za-z_]\w*")
TOK = re.compile(r"[A-Za-z_]\w*|[(){};]|\n[ \t]*#(?:[^\n\\]|\\[\s\S])*")
LPAREN = re.compile(r"\s*\(")
NOT = {"return", "else", "throw", "new", "case", "goto", "delete", "co_return", "co_await", "co_yield",
       "using", "typedef", "friend", "operator", "define"}
SCOPE = re.compile(r"\b(?:namespace|class|struct|union)\b|\bextern\s*\"")
PRE = re.compile(r"\[\[[^\]]*\]\]|\b(?:public|private|protected)\s*:(?!:)|\btemplate\s*<[^;{}()]*>|"
                 r"\b(?:alignas|noexcept|explicit)\s*\([^()]*\)")
QUAL = re.compile(r"(?:[A-Za-z_]\w*(?:<[^()<>]*>)?::)+$")
CHARS = re.compile(r"[\w:<>,&*\s\[\]]*$")
TAIL = re.compile(r"\s*(?:(?:const|noexcept)\b\s*|&&?\s*|\[\[[^\]]*\]\]\s*)*(?:->[\w:<>,&*\s]+)?"
                  r"(?:=\s*(?:0|default|delete)\s*)?[;{]")
SKIP_TYPES = {"static", "inline", "constexpr", "virtual", "extern", "explicit"}


def has_type(head: str) -> bool:
    head = PRE.sub(" ", head)
    head = re.sub(r'extern\s+"[^"]*"', "", head).strip()
    if not head or not CHARS.match(head):
        return False
    head = QUAL.sub("", head).strip()
    return any(word not in SKIP_TYPES for word in WORD.findall(head))


def blank(match: re.Match) -> str:
    text = match.group(0)
    if match.group("line") is not None or match.group("block") is not None:
        return re.sub(r"[^\n]", " ", text)
    if text[0].isdigit():
        return text
    if len(text) > 1:
        return '"' + re.sub(r"[^\n]", " ", text[1:-1]) + '"'
    return text


def add_word(uses: Counter, word: str) -> None:
    uses[word] += 1
    if word.startswith("_") and len(word) > 1:
        uses[word[1:]] += 1


def add_words(uses: Counter, text: str) -> None:
    for word in WORD.findall(text):
        add_word(uses, word)


def scan(text: str) -> tuple[list[tuple[str, int]], Counter]:
    """(name, line) of each declaration and definition, and a Counter of uses in text."""
    source = "\n" + C_TOKENS.sub(blank, text)
    own = []
    uses = Counter()
    stack = [True]
    start = 0
    par = 0
    for match in TOK.finditer(source):
        token = match.group(0)
        if token[0] == "\n":
            add_words(uses, token)
            if par == 0:
                start = match.end()
            continue
        if token == "(":
            par += 1
            continue
        if token == ")":
            par = max(0, par - 1)
            continue
        if token == "{":
            top = stack[-1] if stack[-1] is True else stack[-1][0]
            head = source[start:match.start()]
            scope = (top and par == 0 and bool(SCOPE.search(head))
                     and not re.search(r"\)\s*(?:const|noexcept|override|final|\s)*$", head))
            stack.append((scope, par))
            par = 0
            start = match.end()
            continue
        if token == "}":
            if len(stack) > 1:
                par = stack.pop()[1]
            start = match.end()
            continue
        if token == ";":
            if par == 0:
                start = match.end()
            continue
        top = stack[-1] if stack[-1] is True else stack[-1][0]
        if top and par == 0 and token not in NOT:
            open_paren = LPAREN.match(source, match.end())
            if open_paren:
                head = source[start:match.start()]
                if (has_type(head)
                        and not (set(WORD.findall(head)) & NOT)
                        and "=" not in re.sub(r"<[^;{}()]*>", "", head)):
                    depth = 1
                    j = open_paren.end()
                    while j < len(source) and depth:
                        depth += (source[j] == "(") - (source[j] == ")")
                        j += 1
                    if TAIL.match(source, j):
                        own.append((token, source.count("\n", 0, match.start())))
                        continue
        add_word(uses, token)
    return own, uses


def source_files(root: Path):
    """Repository-relative paths of the C, JS and HTML files whose uses are searched."""
    for top in ROOTS:
        base = root / top
        if not base.exists():
            continue
        for dirpath, dirnames, filenames in os.walk(base):
            rel_dir = Path(dirpath).relative_to(root).as_posix()
            dirnames[:] = [
                name for name in dirnames
                if name not in ("__pycache__", "node_modules")
                and f"{rel_dir}/{name}" not in SKIP_NESTED
                and not name.startswith("build")
            ]
            for name in sorted(filenames):
                path = Path(dirpath) / name
                if path.suffix.lower() in EXTENSIONS:
                    yield path.relative_to(root).as_posix()


def cmake_files(root: Path):
    """CMakeLists.txt and `*.cmake` files outside build folders and third_party."""
    for dirpath, dirnames, filenames in os.walk(root):
        rel_dir = Path(dirpath).relative_to(root).as_posix()
        rel_dir = "" if rel_dir == "." else rel_dir
        keep = []
        for name in dirnames:
            rel = f"{rel_dir}/{name}" if rel_dir else name
            if (name in ("__pycache__", "node_modules") or rel in SKIP_NESTED or name.startswith("build")
                    or (not rel_dir and (name.startswith(".") or name == "third_party"))):
                continue
            keep.append(name)
        dirnames[:] = keep
        for name in sorted(filenames):
            if name == "CMakeLists.txt" or name.endswith(".cmake"):
                yield Path(dirpath) / name


def unused_functions(root: Path) -> list[tuple[str, str, int]]:
    """(name, header, line) of each function declared in a src/ header and used nowhere."""
    uses: Counter = Counter()
    decls: dict[str, list[tuple[str, int]]] = defaultdict(list)
    for rel in source_files(root):
        text = (root / rel).read_text(encoding="utf-8", errors="replace")
        own, file_uses = scan(text)
        uses.update(file_uses)
        if rel.startswith("src/"):
            for name, line in own:
                decls[name].append((rel, line))
    for path in cmake_files(root):
        add_words(uses, path.read_text(encoding="utf-8", errors="replace"))
    unused = []
    for name, entries in decls.items():
        headers = [(path, line) for path, line in entries if path.endswith((".h", ".hpp"))]
        if headers and not uses[name]:
            unused.extend((name, path, line) for path, line in headers)
    return sorted(unused, key=lambda entry: (entry[1], entry[2], entry[0]))


def main() -> int:
    args = [arg for arg in sys.argv[1:] if arg != "--update"]
    update = len(args) != len(sys.argv) - 1
    root = Path(args[0]).resolve() if args else Path(__file__).resolve().parent.parent
    list_path = root / LIST
    unused = unused_functions(root)
    unused_keys = {(name, path) for name, path, _ in unused}
    raw_lines = list_path.read_text(encoding="utf-8").splitlines(keepends=True) if list_path.exists() else []
    kept_lines = []
    covered = set()
    stale = []
    for raw in raw_lines:
        stripped = raw.strip()
        if not stripped or stripped.startswith("#"):
            kept_lines.append(raw)
            continue
        parts = stripped.split()
        name = parts[0] if parts else ""
        header = parts[1] if len(parts) > 1 else ""
        if len(parts) == 2 and (name, header) in unused_keys:
            covered.add((name, header))
            kept_lines.append(raw)
        else:
            stale.append(stripped)
    status = 0
    if stale:
        if update:
            list_path.write_text("".join(kept_lines), encoding="utf-8")
            print(f"{LIST}: removed {len(stale)} line(s)")
        else:
            for stripped in stale:
                print(f"{LIST}: {stripped} is no longer needed; remove it")
            print(f"{len(stale)} line(s) of {LIST} no longer cover an unused function: remove them",
                  file=sys.stderr)
            status = 1
    missing = [entry for entry in unused if (entry[0], entry[1]) not in covered]
    for name, path, line in missing:
        print(f"{path}:{line}: {name} is used nowhere")
    if missing:
        print(f"{len(missing)} unused function(s) in src headers: remove them, or list the ones other repositories "
              f"use in {LIST}", file=sys.stderr)
        status = 1
    return status


if __name__ == "__main__":
    sys.exit(main())
