"""Check the Catch tags of the loglib tests against the rules in AGENTS.md.

For every TEST_CASE, TEST_CASE_METHOD and TEMPLATE_TEST_CASE in test/lib/unit and test/fuzz the check fails on:

- a case without tags;
- a first tag that is not the file name without test_ and .cpp;
- a tag that is not lowercase words joined by underscores, other than fs-events and tags starting with !;
- brackets in a case name;
- a case whose name or tags are not plain string literals, so the check cannot read them.

Invoked from pre-commit.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ROOTS = [ROOT / "test" / "lib" / "unit", ROOT / "test" / "fuzz"]
CASE_RE = re.compile(
    r'\b(?:TEST_CASE_METHOD\s*\(\s*\w+\s*,|(?:TEST_CASE|TEMPLATE_TEST_CASE)\s*\()\s*((?:"(?:[^"\\]|\\.)*"\s*)+)'
    r'(?:,\s*((?:"(?:[^"\\]|\\.)*"\s*)+))?'
)
MACRO_RE = re.compile(r"\b(?:TEST_CASE|TEST_CASE_METHOD|TEMPLATE_TEST_CASE)\s*\(")
LITERAL_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')
TAG_RE = re.compile(r"^(?:[a-z0-9]+(?:_[a-z0-9]+)*|fs-events|!\w+)$")
BRACKETED_RE = re.compile(r"\[([^\]]*)\]")


def joined(literals: str) -> str:
    """Concatenates adjacent string literals, the way the compiler does."""
    return "".join(LITERAL_RE.findall(literals))


def check(path: Path) -> list[str]:
    text = path.read_text(encoding="utf-8")
    stem = path.stem.removeprefix("test_")
    problems = []
    # A case the pattern cannot read would escape every rule below, so it is a problem of its own.
    read = {match.start() for match in CASE_RE.finditer(text)}
    for start in (match.start() for match in MACRO_RE.finditer(text)):
        if start not in read:
            line = text.count("\n", 0, start) + 1
            problems.append(f"{line}: a test case whose name and tags are not plain string literals")
    for match in CASE_RE.finditer(text):
        line = text.count("\n", 0, match.start()) + 1
        name = joined(match.group(1))
        tags = BRACKETED_RE.findall(joined(match.group(2))) if match.group(2) else []
        if "[" in name or "]" in name:
            problems.append(f"{line}: brackets in the case name '{name}'")
        if not tags:
            problems.append(f"{line}: case '{name}' has no tags")
            continue
        if tags[0] != stem:
            problems.append(f"{line}: first tag [{tags[0]}] of '{name}' is not the file name [{stem}]")
        for tag in tags:
            if not TAG_RE.match(tag):
                problems.append(f"{line}: tag [{tag}] of '{name}' is not lowercase words joined by underscores")
    return problems


def default_files() -> list[Path]:
    return sorted(p for root in ROOTS for p in root.rglob("test_*.cpp"))


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("files", nargs="*", type=Path)
    args = parser.parse_args()
    files = args.files or default_files()
    total = 0
    for path in files:
        problems = check(path.resolve())
        total += len(problems)
        shown = path.resolve().relative_to(ROOT).as_posix()
        for problem in problems[:3]:
            print(f"{shown}:{problem}")
        if len(problems) > 3:
            print(f"{shown}: ... and {len(problems) - 3} more")
    print(f"check-test-tags: {total} problem(s) in {len(files)} file(s)")
    return 1 if total else 0


if __name__ == "__main__":
    sys.exit(main())
