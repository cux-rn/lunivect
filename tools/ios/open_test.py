#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Another program opens a file with the test application, in a simulator (KI-2289, RFC-0032 §3).

    python3 tools/ios/open_test.py --app <device-test.app> --out <folder>

Twice: while the application does not run, so that the file is what starts it, and while it is there. It reads the file and writes that into its
report. There is a picture after each. Not with an address: there the system asks first whether to open the application, and nobody answers.

The simulator is the one in LNV_IOS_SIMULATOR, or the one that is running. The exit status is 0 if both have arrived, once.
"""
import argparse
import os
import shutil
import sys
import time

import device_test
import update_test

OPENED = "别的程序用这个程序打开了文件"      # system.c writes it for each LNV_EVENT_OPEN_FILES
TEXT = b"from another program"
READ = f"读到 {len(TEXT)} 字节，和系统说的一样"
SETTLE_SECONDS = 2


def opens(close, open_file, look, report, sleep=time.sleep):
    """What is wrong, as a list of sentences."""
    out = []
    for when in ("starts the program", "comes to the program"):
        cold, before, had = when.startswith("starts"), update_test.lines_with(report, OPENED), update_test.lines_with(report, READ)
        if cold:
            close()
        open_file()
        arrived = update_test.wait(lambda count=before: update_test.lines_with(report, OPENED) > count, sleep=sleep)
        sleep(SETTLE_SECONDS)                               # a second one, and what it has read
        look("cold" if cold else "warm")
        times = update_test.lines_with(report, OPENED) - before
        if not arrived:
            out.append(f"the file that {when} has not arrived")
        elif times != 1:
            out.append(f"the file that {when} has arrived {times} times")
        elif update_test.lines_with(report, READ) == had:
            out.append(f"the file that {when} could not be read")
    return out


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    simulator = os.environ.get("LNV_IOS_SIMULATOR") or "booted"
    simctl, bundle = device_test.simctl, device_test.BUNDLE
    os.makedirs(args.out, exist_ok=True)
    simctl("uninstall", simulator, bundle, check=False)
    simctl("install", simulator, args.app)
    documents = os.path.join(simctl("get_app_container", simulator, bundle, "data"), "Documents")
    os.makedirs(documents, exist_ok=True)
    report, file = os.path.join(documents, "lunivect-test.txt"), os.path.join(documents, "opened.txt")
    with open(file, "wb") as out:
        out.write(TEXT)
    problems = opens(lambda: simctl("terminate", simulator, bundle, check=False),
                     lambda: simctl("openurl", simulator, "file://" + file, check=False),
                     lambda name: simctl("io", simulator, "screenshot", os.path.join(args.out, f"open-{name}.png"), check=False), report)
    if os.path.isfile(report):
        shutil.copyfile(report, os.path.join(args.out, "open.txt"))
    simctl("terminate", simulator, bundle, check=False)
    for problem in problems:
        print(f"opened by another program: {problem}", flush=True)
    if not problems:
        print("opened by another program: the file has arrived, both times", flush=True)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
