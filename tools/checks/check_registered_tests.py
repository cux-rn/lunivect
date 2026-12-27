#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Every test case of a test program is run by some CTest entry.

CI runs the tests with ctest, and an entry names the cases it runs by their first letters ("lnv_ui_tests ui.drag.").
A suite that no entry names is compiled, passes when somebody runs it by hand, and is never run by CI: 78 cases were
found like that on 2026-12-25 (KI-2094). This asks ctest for its commands and every test program for its cases.

Usage: check_registered_tests.py --ctest <ctest> --build-dir <dir> [--config <name>]
"""
from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import subprocess
import sys

PROGRAM = re.compile(r"lnv_\w+_tests(\.exe)?", re.ASCII)


def is_run(case: str, commands: list[list[str]]) -> bool:
    """The rule of tests/unit/lnv_test_runner.c."""
    for args in commands:
        if any(a.startswith("-") and a != "--filter" and not a.startswith(("--skip=", "--filter=")) for a in args):
            continue   # --list, --help, or something that it does not know
        prefixes = [a[len("--filter="):] if a.startswith("--filter=") else a for a in args if not a.startswith("-") or a.startswith("--filter=")]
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


def environment(ctest_json: dict, exe: str, base: dict[str, str]) -> dict[str, str]:
    """`base` with the folders that an entry of this program puts in front of PATH: a test of the shared library needs its folder."""
    env = {(k.upper() if k.upper() == "PATH" else k): v for k, v in base.items()}
    for test in ctest_json.get("tests", []):
        if (test.get("command") or [""])[0] != exe:
            continue
        for prop in test.get("properties", []):
            if prop["name"] != "ENVIRONMENT_MODIFICATION":
                continue
            value = prop["value"]
            for change in value if isinstance(value, list) else [value]:
                if change.startswith("PATH=path_list_prepend:"):
                    env["PATH"] = change[len("PATH=path_list_prepend:"):] + os.pathsep + env.get("PATH", "")
        break
    return env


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

    tests = json.loads(listing.stdout)

    def cases_of(exe: str) -> list[str]:
        out = subprocess.run([exe, "--list"], capture_output=True, encoding="utf-8", timeout=60, check=True,
                             env=environment(tests, exe, dict(os.environ)))
        return out.stdout.split()

    errors = check(tests, cases_of)
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        print("Add them to an add_test() in tests/CMakeLists.txt.", file=sys.stderr)
        return 1
    print("Every test case is run by a CTest entry.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
