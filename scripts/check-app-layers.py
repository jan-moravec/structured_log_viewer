#!/usr/bin/env python3
"""Enforce the folder rules of the app.

The sources and headers of the app are sorted into folders. A file may include
headers from its own folder and from the folders listed before it in
APP_FOLDERS, but not from those listed after it. Every include of an app header
names its folder.

Invoked from pre-commit, which also runs the self-test: it checks that a header
from a higher folder is reported.
"""

from __future__ import annotations

import argparse
import re
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# Lowest first. Keep in step with the table in CONTRIBUTING.md.
APP_FOLDERS = (
    "support",
    "settings",
    "theme",
    "models",
    "session",
    "views",
    "docks",
    "dialogs",
    "tabs",
    "commands",
    "window",
    "application",
)
SOURCE_SUFFIXES = {".hpp", ".h", ".cpp", ".cc"}

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*([<"])([^>"]+)[>"]', re.M)


def violations_in(root: Path) -> list[str]:
    """Returns the includes below root/app that break the folder rules."""
    app = root / "app"
    headers = {path.name for path in (app / "include").rglob("*.hpp")}
    violations: list[str] = []
    for tree in (app / "include", app / "src"):
        for path in sorted(tree.rglob("*")):
            if path.suffix not in SOURCE_SUFFIXES:
                continue
            name = path.relative_to(root).as_posix()
            folder = path.relative_to(tree).parts[0]
            if folder not in APP_FOLDERS:
                violations.append(f"{name}: is in no known folder")
                continue
            rank = APP_FOLDERS.index(folder)
            for quote, include in INCLUDE_RE.findall(path.read_text(encoding="utf-8")):
                target = include.split("/")[0]
                if "/" in include and target in APP_FOLDERS:
                    if APP_FOLDERS.index(target) > rank:
                        violations.append(f"{name}: folder {folder} must not include {include}")
                elif quote == '"' and include.split("/")[-1] in headers:
                    violations.append(f"{name}: include {include} with its folder")
    return violations


def self_test() -> list[str]:
    """Checks the check on a small tree of its own."""
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        headers = root / "app" / "include"
        for name in ("support/low.hpp", "window/high.hpp"):
            (headers / name).parent.mkdir(parents=True, exist_ok=True)
            (headers / name).write_text("#pragma once\n", encoding="utf-8")
        sources = root / "app" / "src" / "views"
        sources.mkdir(parents=True)
        (sources / "view.cpp").write_text(
            '#include "support/low.hpp"\n#include "window/high.hpp"\n#include "low.hpp"\n#include <QString>\n',
            encoding="utf-8",
        )
        found = violations_in(root)
    expected = [
        "app/src/views/view.cpp: folder views must not include window/high.hpp",
        "app/src/views/view.cpp: include low.hpp with its folder",
    ]
    return [] if found == expected else [f"self-test found {found} instead of {expected}"]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true", help="check the check first")
    arguments = parser.parse_args()

    violations = self_test() if arguments.self_test else []
    violations += violations_in(ROOT)
    if violations:
        print("app folder rule violations:", file=sys.stderr)
        for item in violations:
            print(f"  {item}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
