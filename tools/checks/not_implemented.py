#!/usr/bin/env python3
"""Functions that return LNV_ERR_NOT_IMPLEMENTED, and the registry of them (task T1-DOC-01).

AGENTS.md §2.1: an unfinished feature returns LNV_ERR_NOT_IMPLEMENTED and is registered in
docs/status/feature-matrix.md. This module finds every function in src/ that produces that result
(any use of the constant except a comparison) and reads the registry table under the heading
"## 未实现登记" of the feature matrix, whose first column names functions in backticks.
check_repo.py (check 9) requires both sets to be equal: an unregistered function fails CI, and so
does a registered function that no longer returns the code.

Usage: python tools/checks/not_implemented.py [--root DIR]   (prints both lists)
SPDX-License-Identifier: MIT
"""
import argparse
import pathlib
import re
import sys

CODE = "LNV_ERR_NOT_IMPLEMENTED"
REGISTRY_FILE = "docs/status/feature-matrix.md"
REGISTRY_HEADING = "## 未实现登记"
# A function definition starts at column 0: return type, name, "(" - and is not a declaration.
DEF_START = re.compile(r"^(?:static\s+|LNV_INLINE\s+|inline\s+)*[A-Za-z_][\w\s\*]*?\b([A-Za-z_]\w*)\s*\(")
COMPARISON = re.compile(r"[!=]=\s*" + CODE + r"\b|\b" + CODE + r"\s*[!=]=")


def strip_comments(text):
    """Blank out comments and string literals, keeping line numbers and columns."""
    out, i, n = [], 0, len(text)
    while i < n:
        c = text[i]
        if text.startswith("/*", i):
            j = text.find("*/", i + 2)
            j = n if j < 0 else j + 2
            out.append(re.sub(r"[^\n]", " ", text[i:j]))
            i = j
        elif text.startswith("//", i):
            j = text.find("\n", i)
            j = n if j < 0 else j
            out.append(" " * (j - i))
            i = j
        elif c == '"' or c == "'":
            j = i + 1
            while j < n and text[j] != c:
                j += 2 if text[j] == "\\" else 1
            out.append(c + " " * (min(j, n) - i - 1) + (c if j < n else ""))
            i = j + 1
        else:
            out.append(c)
            i += 1
    return "".join(out)


def sites(root):
    """{function name: [(path, line), ...]} for every non-comparison use of the code in src/."""
    root = pathlib.Path(root)
    found = {}
    for path in sorted((root / "src").rglob("*.c")):
        lines = strip_comments(path.read_text(encoding="utf-8")).split("\n")
        func = None
        for no, line in enumerate(lines, 1):
            m = DEF_START.match(line)
            if m and not line.rstrip().endswith(";") and m.group(1) not in {"if", "for", "while", "switch", "return", "sizeof"}:
                func = m.group(1)
            if CODE in line and not COMPARISON.search(line):
                found.setdefault(func or "<file scope>", []).append((path.relative_to(root).as_posix(), no))
    return found


def registry(root):
    """Function names in the registry table, or None if the heading is missing."""
    path = pathlib.Path(root) / REGISTRY_FILE
    if not path.is_file():
        return None
    names, inside = set(), False
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.startswith("## "):
            inside = line.startswith(REGISTRY_HEADING)
            continue
        if inside and line.startswith("|"):
            first = line.split("|")[1]
            names.update(re.findall(r"`([A-Za-z_]\w*)`", first))
    return names if names or inside else None


def check(root):
    """Problems as text lines (empty = consistent)."""
    found, reg = sites(root), registry(root)
    if reg is None:
        if not found:
            return []
        return [f"{REGISTRY_FILE}: no '{REGISTRY_HEADING}' table, but {len(found)} function(s) return {CODE}"]
    problems = []
    for name in sorted(set(found) - reg):
        where = ", ".join(f"{p}:{n}" for p, n in found[name][:3])
        problems.append(f"{where}: {name} returns {CODE} but is not registered in {REGISTRY_FILE} ({REGISTRY_HEADING})")
    for name in sorted(reg - set(found)):
        problems.append(f"{REGISTRY_FILE}: {name} is registered as returning {CODE}, but no longer does; remove the row")
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--root", default=str(pathlib.Path(__file__).resolve().parents[2]))
    a = ap.parse_args(argv)
    for name, where in sorted(sites(a.root).items()):
        print(f"{name}: " + ", ".join(f"{p}:{n}" for p, n in where))
    problems = check(a.root)
    for p in problems:
        print("  " + p)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
