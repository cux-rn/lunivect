#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""An application that did not use Lunivect is updated to one that does, in a simulator (KI-2292).

    python3 tools/ios/update_test.py --app <device-test.app> --out <folder>

The system keeps with which class an application opened its scene, and opens it with that class again: also when an update has another one.
So the same application is installed twice, one over the other and without removing the first: first as the program of plain_ios.m, which has
a scene of its own (with a class that is still in the program after the update, and with one that is not), and then as it is. In between it
goes to the background, as with a user: that is when the system writes down what it keeps. The second one has to be seen. The pictures are update-plain.png and update-plain-gone.png.

The simulator is the one in LNV_IOS_SIMULATOR, or the one that is running. The exit status is 0 if both could be seen.
"""
import argparse
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import time

import bench_app
import device_test

BEFORE = ("--plain", "--plain-gone")
PLAIN = "纯系统："               # plain_ios.m writes it into the report when it has shown its pictures
SECONDS = 60
AWAY_SECONDS = 8


def lines_with(report, word):
    try:
        with open(report, encoding="utf-8", errors="replace") as file:
            return sum(word in line for line in file)
    except OSError:
        return 0


def wait(condition, seconds=SECONDS, sleep=time.sleep):
    for _ in range(int(seconds * 2)):
        if condition():
            return True
        sleep(0.5)
    return False


def program_before(app, folder, argument):
    """A copy of the application that runs the program without Lunivect. Without a certificate, which a simulator does not ask for."""
    copy = os.path.join(folder, "before.app")
    shutil.copytree(app, copy)
    plist = os.path.join(copy, "Info.plist")
    with open(plist, "rb") as file:
        changed = bench_app.with_bench(file.read(), argument)
    with open(plist, "wb") as file:
        file.write(changed)
    subprocess.run(["codesign", "--force", "--sign", "-", copy], check=True)
    return copy


def update(install, launch, leave, close, report_of, before, after, sleep=time.sleep):
    """What is wrong, or "". The two applications are paths; the functions do what they are called."""
    install(before)
    report = report_of()
    launch()
    if not wait(lambda: lines_with(report, PLAIN) == 1, sleep=sleep):
        return "the program from before the update has not come to its end"
    leave()
    sleep(AWAY_SECONDS)
    close()
    install(after)
    report = report_of()                                    # the system may move it
    launch()
    if not wait(lambda: lines_with(report, device_test.SEEN) > 0, sleep=sleep):
        return "nothing has been seen of the program after the update" + (
            ": the one from before it was there again" if lines_with(report, PLAIN) > 1 else "")
    return ""


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    simulator = os.environ.get("LNV_IOS_SIMULATOR") or "booted"
    simctl, bundle = device_test.simctl, device_test.BUNDLE
    os.makedirs(args.out, exist_ok=True)
    with open(os.path.join(args.app, "Info.plist"), "rb") as file:
        if plistlib.load(file).get("CFBundleIdentifier") != bundle:
            raise SystemExit(f"update_test.py: {args.app} is not {bundle}")
    wrong = 0
    for argument in BEFORE:
        simctl("uninstall", simulator, bundle, check=False)
        with tempfile.TemporaryDirectory() as folder:
            problem = update(lambda app: simctl("install", simulator, app),
                             lambda: simctl("launch", simulator, bundle, check=False),
                             lambda: simctl("launch", simulator, device_test.OTHER, check=False),
                             lambda: simctl("terminate", simulator, bundle, check=False),
                             lambda: os.path.join(simctl("get_app_container", simulator, bundle, "data"), "Documents", "lunivect-test.txt"),
                             program_before(args.app, folder, argument), args.app)
        simctl("io", simulator, "screenshot", os.path.join(args.out, f"update{argument[1:]}.png"), check=False)
        print(f"updated from {argument}: {problem or 'seen'}", flush=True)
        wrong += bool(problem)
    simctl("terminate", simulator, bundle, check=False)
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
