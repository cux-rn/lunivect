#!/usr/bin/env python3
"""Run a test program that was built for the iOS simulator (T7-IOS-01).

The root CMakeLists.txt sets this script as CMAKE_CROSSCOMPILING_EMULATOR for builds with the SDK iphonesimulator, so CTest runs
every test as:

    python3 tools/ios/sim_run.py <executable> [arguments...]

`xcrun simctl spawn` starts the program inside a simulator that has been started already. It is a process of the Mac: it reads the
source tree and writes into the build directory like any other, and its exit status is the one of this script.

Environment:
  LNV_IOS_SIMULATOR   which simulator, its identifier or name (default: booted)
  everything that begins with LNV_ or MTL_ is passed on to the program

SPDX-License-Identifier: MIT
"""
import os
import signal
import subprocess
import sys

PASSED = ("LNV_", "MTL_", "ASAN_", "UBSAN_")


def child_environment(env):
    """simctl passes on what begins with SIMCTL_CHILD_, without that prefix."""
    out = {name: value for name, value in env.items() if not name.startswith("SIMCTL_CHILD_")}
    for name, value in env.items():
        if name.startswith(PASSED) and name != "LNV_IOS_SIMULATOR":
            out["SIMCTL_CHILD_" + name] = value
    return out


def command(argv, env):
    program = os.path.abspath(argv[0])
    return ["xcrun", "simctl", "spawn", env.get("LNV_IOS_SIMULATOR") or "booted", program, *argv[1:]]


def main(argv):
    if not argv:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    if not os.path.isfile(argv[0]):
        print(f"sim_run.py: there is no {argv[0]}", file=sys.stderr)
        return 2
    try:
        code = subprocess.run(command(argv, os.environ), env=child_environment(os.environ), check=False).returncode
    except FileNotFoundError:
        print("sim_run.py: there is no xcrun: the simulator needs a Mac with Xcode", file=sys.stderr)
        return 2
    if code < 0:
        try:
            name = signal.Signals(-code).name
        except ValueError:
            name = str(-code)
        print(f"sim_run.py: {os.path.basename(argv[0])} was ended by signal {name}", file=sys.stderr)
        return 1
    return code


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
