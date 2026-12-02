#!/usr/bin/env python3
"""Repository guard checks (task T1-INFRA-02). Run from anywhere: python tools/checks/check_repo.py

Checks:
  1. text files are UTF-8 without BOM and use LF line endings (.bat/.cmd: CRLF);
  2. a source file in src/<module>/ includes no internal header of another module;
  3. nothing outside poc/ includes anything from poc/;
  4. public headers (include/) do not include operating-system headers;
  5. every TODO/FIXME carries a task id, e.g. TODO(T1-GPU-02);
  6. C/C++ sources and headers in include/, src/, tests/ carry an SPDX license line.
Exit code 0 = clean, 1 = violations found.
SPDX-License-Identifier: MIT
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]
SKIP_DIRS = {".git", ".claude", "build", "out", "third_party", "node_modules"}
BINARY_DIRS = [ROOT / "tests" / "fuzz" / "corpus"]
TEXT_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".m", ".mm", ".cmake", ".txt", ".md", ".json", ".yml", ".yaml",
                 ".py", ".svg", ".in", ".ebnf", ".lnvl", ".bat", ".cmd", ".sh", ".toml", ""}
CODE_SUFFIXES = {".c", ".h", ".cpp", ".hpp", ".m", ".mm"}
OS_HEADERS = re.compile(r'#\s*include\s*[<"](windows\.h|pthread\.h|unistd\.h|sys/[^>"]+|dlfcn\.h|X11/[^>"]+|'
                        r'wayland-[^>"]+|android/[^>"]+|Cocoa/[^>"]+|AppKit/[^>"]+)[>"]')
INCLUDE_QUOTED = re.compile(r'#\s*include\s*"([^"]+)"')
TODO = re.compile(r"\b(TODO|FIXME)\b")
TODO_OK = re.compile(r"\b(TODO|FIXME)\(T\d+-[A-Z0-9]+(-[A-Z0-9]+)*\)")

errors = []


def rel(p):
    return p.relative_to(ROOT).as_posix()


def walk():
    for p in ROOT.rglob("*"):
        if not p.is_file():
            continue
        parts = set(p.relative_to(ROOT).parts)
        if parts & SKIP_DIRS:
            continue
        yield p


def module_of(path):
    r = path.relative_to(ROOT).parts
    if len(r) >= 2 and r[0] == "src":
        return r[1]
    return None


for path in walk():
    if any(b in path.parents for b in BINARY_DIRS):
        continue
    name = path.name
    suffix = path.suffix.lower()
    if suffix not in TEXT_SUFFIXES and name not in {"LICENSE", ".gitignore", ".gitattributes", ".editorconfig"}:
        continue
    data = path.read_bytes()
    if b"\0" in data:
        continue  # binary file with a text-like name
    if data.startswith(b"\xef\xbb\xbf"):
        errors.append(f"{rel(path)}: UTF-8 BOM")
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as e:
        errors.append(f"{rel(path)}: not UTF-8 ({e})")
        continue
    if suffix in {".bat", ".cmd"}:
        if re.search(rb"(?<!\r)\n", data):
            errors.append(f"{rel(path)}: batch file must use CRLF")
    elif b"\r\n" in data:
        errors.append(f"{rel(path)}: CRLF line endings (repository uses LF)")

    # Code and build files only: documents legitimately talk *about* the TODO rule.
    if suffix in CODE_SUFFIXES or suffix in {".py", ".cmake"} or name == "CMakeLists.txt":
        for lineno, line in enumerate(text.splitlines(), 1):
            if TODO.search(line) and not TODO_OK.search(line) and path.name != "check_repo.py":
                errors.append(f"{rel(path)}:{lineno}: TODO/FIXME without task id, use TODO(T<phase>-<AREA>-<n>)")

    if suffix in CODE_SUFFIXES:
        top = path.relative_to(ROOT).parts[0]
        if top in {"include", "src", "tests"} and "SPDX-License-Identifier" not in "\n".join(text.splitlines()[:8]):
            errors.append(f"{rel(path)}: missing SPDX-License-Identifier in the first lines")
        mod = module_of(path)
        for lineno, line in enumerate(text.splitlines(), 1):
            m = INCLUDE_QUOTED.search(line)
            if m:
                target = (path.parent / m.group(1)).resolve()
                try:
                    target_rel = target.relative_to(ROOT).parts
                except ValueError:
                    target_rel = ()
                if target_rel and target_rel[0] == "poc" and path.relative_to(ROOT).parts[0] != "poc":
                    errors.append(f"{rel(path)}:{lineno}: includes experimental code from poc/")
                if mod and len(target_rel) >= 2 and target_rel[0] == "src" and target_rel[1] != mod:
                    errors.append(f"{rel(path)}:{lineno}: src/{mod} includes internal header of src/{target_rel[1]}")
            if path.relative_to(ROOT).parts[0] == "include" and OS_HEADERS.search(line):
                errors.append(f"{rel(path)}:{lineno}: public header includes an OS header")

if errors:
    print("Repository checks FAILED:")
    for e in errors:
        print("  " + e)
    sys.exit(1)
print("Repository checks passed.")
