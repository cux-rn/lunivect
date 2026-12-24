#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Every test case of a test program is run by some CTest entry.

CI runs the tests with ctest, and an entry names the cases it runs by their first letters ("lnv_ui_tests ui.drag.").
A suite that no entry names is compiled, passes when somebody runs it by hand, and is never run by CI: 77 cases were
found like that on 2026-12-25 (KI-2094). This asks ctest for its commands and every test program for its cases.

Usage: check_registered_tests.py --ctest <ctest> --build-dir <dir> [--config <name>]
"""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import subprocess
import sys

PROGRAM = re.compile(r"lnv_\w+_tests(\.exe)?", re.ASCII)


def is_run(case: str, commands: list[list[str]]) -> bool:
    """The rule of tests/unit/lnv_test_runner.c."""
    for args in commands:
        prefixes = [a for a in args if not a.startswith("-")]
        skipped = [a[len("--skip="):] for a in args if a.startswith("--skip=")]
        if any(case.startswith(s) for s in skipped):
            continue
        if not prefixes or any(case.startswith(p) for p in prefixes):
            return True
    return False


def programs(ctest_json: dict) -> dict[str, list[list[str]]]:
    """Test programs with the arguments of all their entries. Those that are never given a name run everything."""
    found: dict[str, list[list[str]]] = {}
    for test in ctest_json.get("tests", []):
        command = test.get("command") or []
        if command and PROGRAM.fullmatch(pathlib.PurePath(command[0].replace("\\", "/")).name):
            found.setdefault(command[0], []).append(command[1:])
    return {exe: args for exe, args in found.items() if all(args)}


def check(ctest_json: dict, cases_of) -> list[str]:
    errors: list[str] = []
    found = programs(ctest_json)
    if not found:
        return ["ctest lists no test program; wrong build directory?"]
    for exe, commands in found.items():
        cases = cases_of(exe)
        name = pathlib.PurePath(exe.replace("\\", "/")).name
        if not cases:
            errors.append(f"{name} --list names no test case")
        errors += [f"{name}: no CTest entry runs {case}" for case in cases if not is_run(case, commands)]
    return errors


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--ctest", required=True)
    parser.add_argument("--build-dir", required=True)
    parser.add_argument("--config", default="")
    args = parser.parse_args(argv)
    command = [args.ctest, "--show-only=json-v1"] + (["-C", args.config] if args.config else [])
    listing = subprocess.run(command, cwd=args.build_dir, capture_output=True, encoding="utf-8", timeout=60, check=True)

    def cases_of(exe: str) -> list[str]:
        out = subprocess.run([exe, "--list"], capture_output=True, encoding="utf-8", timeout=60, check=True)
        return out.stdout.split()

    errors = check(json.loads(listing.stdout), cases_of)
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        print("Add them to an add_test() in tests/CMakeLists.txt.", file=sys.stderr)
        return 1
    print("Every test case is run by a CTest entry.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
