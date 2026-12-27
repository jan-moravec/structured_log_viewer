"""Check comments against the rules in AGENTS.md.

In lib/include, lib/src, the test folders (TEST_ROOTS) and the app folders (APP_ROOTS) the check fails on:

- a header under lib/include, TEST_ROOTS or APP_ROOTS that does not start with a /** */ file comment
  with an @brief, placed above #pragma once. Source files need no file comment;
- a backtick in a comment;
- a triple-slash comment;
- a /** */ comment in a header that does not start with @brief;
- a /** */ comment in a source file that uses @brief;
- a comment that uses @p;
- a multi-line /** */ comment whose */ is not on its own line.

The rules that need a reader are not checked, such as // above a top-level
declaration, spelling and comments that restate a name.

Invoked from pre-commit.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HEADER_ROOT = ROOT / "lib" / "include"
SOURCE_ROOT = ROOT / "lib" / "src"
# Test code. The unit tests and the code that they share with the benchmarks and the fuzz targets.
TEST_ROOTS = [
    ROOT / "test" / "common",
    ROOT / "test" / "lib" / "support",
    ROOT / "test" / "lib" / "bench",
    ROOT / "test" / "lib" / "unit",
    ROOT / "test" / "fuzz",
]
# Folders of the app whose comments follow the rules.
APP_FOLDERS = ["application", "models", "session", "settings", "support", "window"]
APP_ROOTS = [ROOT / "app" / kind / folder for folder in APP_FOLDERS for kind in ("include", "src")]
COMMENT_RE = re.compile(r"/\*.*?\*/|//[^\n]*", re.S)
DOC_RE = re.compile(r"/\*\*(?!/).*?\*/", re.S)


def check_doc_comment(body: str, is_header: bool) -> list[str]:
    problems = []
    first = body[3:].lstrip(" \t\n*")
    if is_header and not first.startswith("@brief"):
        problems.append("header comment without @brief")
    if not is_header and "@brief" in body:
        problems.append("@brief in a source file")
    if "\n" in body and not re.search(r"\n[ \t]*\*/$", body):
        problems.append("*/ at the end of a text line, put it on its own line")
    return problems


def check(path: Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    problems = []
    if path.suffix == ".hpp" and any(path.is_relative_to(root) for root in [HEADER_ROOT, *TEST_ROOTS, *APP_ROOTS]):
        head = text.lstrip()
        pragma = head.find("#pragma once")
        if not head.startswith("/**") or "@brief" not in head[: max(pragma, 0)]:
            problems.append("1: header does not start with a /** */ file comment with @brief above #pragma once")
    for match in COMMENT_RE.finditer(text):
        if match.group().startswith("///"):
            line = text.count("\n", 0, match.start()) + 1
            problems.append(f"{line}: triple-slash comment, use /** */")
        if "`" in match.group():
            line = text.count("\n", 0, match.start() + match.group().index("`")) + 1
            problems.append(f"{line}: backtick in comment")
        if re.search(r"(?<![\w@])@p\b", match.group()):
            line = text.count("\n", 0, match.start()) + 1
            problems.append(f"{line}: @p in a comment, name the parameter in plain words")
    is_header = path.suffix == ".hpp"
    for index, match in enumerate(DOC_RE.finditer(text)):
        # The file comment of a header has its own rule, checked above.
        if is_header and index == 0 and not text[: match.start()].strip():
            continue
        line = text.count("\n", 0, match.start()) + 1
        problems.extend(f"{line}: {problem}" for problem in check_doc_comment(match.group(), is_header))
    return problems


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("files", nargs="*", type=Path)
    args = parser.parse_args()
    files = args.files or [
        *sorted(HEADER_ROOT.rglob("*.hpp")),
        *sorted(p for p in SOURCE_ROOT.rglob("*") if p.suffix in (".cpp", ".hpp")),
        *sorted(p for root in [*TEST_ROOTS, *APP_ROOTS] for p in root.rglob("*") if p.suffix in (".cpp", ".hpp")),
    ]
    total = 0
    for path in files:
        problems = check(path.resolve())
        total += len(problems)
        shown = path.resolve().relative_to(ROOT).as_posix()
        for problem in problems[:3]:
            print(f"{shown}:{problem}")
        if len(problems) > 3:
            print(f"{shown}: ... and {len(problems) - 3} more")
    print(f"check-loglib-docs: {total} problem(s) in {len(files)} file(s)")
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())
