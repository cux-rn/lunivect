#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Another program opens a file, and an address, with the test application, in a simulator (KI-2289, RFC-0032 §3).

    python3 tools/ios/open_test.py --app <device-test.app> --out <folder>

Each of the two is opened twice: while the application does not run, so that what it is given is what starts it, and while it is there. It
writes a line into its report for each. For the addresses a copy of the application is installed that has a scheme of its own in its
Info.plist; the one that people get has none. There is a picture after each, in which a question of the system can be seen.

The simulator is the one in LNV_IOS_SIMULATOR, or the one that is running. The exit status is 0 if everything has arrived once.
"""
import argparse
import os
import plistlib
import shutil
import subprocess
import sys
import tempfile
import time

import device_test
import update_test

SCHEME = "lunivect-test"
OPENED = "别的程序用这个程序打开了文件"      # system.c writes it for each LNV_EVENT_OPEN_FILES
TEXT = b"from another program"
READ = f"读到 {len(TEXT)} 字节，和系统说的一样"
SETTLE_SECONDS = 2


def with_scheme(plist):
    """The bytes of Info.plist, with the scheme in it."""
    info = plistlib.loads(plist)
    info["CFBundleURLTypes"] = [{"CFBundleURLName": device_test.BUNDLE, "CFBundleURLSchemes": [SCHEME]}]
    return plistlib.dumps(info)


def application(app, folder):
    """A copy with the scheme. Without a certificate, which a simulator does not ask for."""
    copy = os.path.join(folder, "open.app")
    shutil.copytree(app, copy)
    plist = os.path.join(copy, "Info.plist")
    with open(plist, "rb") as file:
        changed = with_scheme(file.read())
    with open(plist, "wb") as file:
        file.write(changed)
    subprocess.run(["codesign", "--force", "--sign", "-", copy], check=True)
    return copy


def opens(what, url, read, close, open_url, look, report, sleep=time.sleep):
    """What is wrong, as a list of sentences. `read`: it is a file, and the application has to come to its end."""
    out = []
    for when in ("starts the program", "comes to the program"):
        before, had = update_test.lines_with(report, OPENED), update_test.lines_with(report, READ)
        if when.startswith("starts"):
            close()
        open_url(url)
        arrived = update_test.wait(lambda count=before: update_test.lines_with(report, OPENED) > count, sleep=sleep)
        sleep(SETTLE_SECONDS)                               # a second one, and what it has read
        look(what + ("-cold" if when.startswith("starts") else "-warm"))
        times = update_test.lines_with(report, OPENED) - before
        if not arrived:
            out.append(f"the {what} that {when} has not arrived")
        elif times != 1:
            out.append(f"the {what} that {when} has arrived {times} times")
        elif read and update_test.lines_with(report, READ) == had:
            out.append(f"the {what} that {when} could not be read")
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
    with tempfile.TemporaryDirectory() as folder:
        simctl("install", simulator, application(args.app, folder))
    documents = os.path.join(simctl("get_app_container", simulator, bundle, "data"), "Documents")
    os.makedirs(documents, exist_ok=True)
    report, file = os.path.join(documents, "lunivect-test.txt"), os.path.join(documents, "opened.txt")
    with open(file, "wb") as out:
        out.write(TEXT)
    problems = []
    for what, url in (("address", f"{SCHEME}://open/7"), ("file", "file://" + file)):
        problems += opens(what, url, what == "file",
                          lambda: simctl("terminate", simulator, bundle, check=False),
                          lambda address: simctl("openurl", simulator, address, check=False),
                          lambda name: simctl("io", simulator, "screenshot", os.path.join(args.out, f"open-{name}.png"), check=False),
                          report)
    if os.path.isfile(report):
        shutil.copyfile(report, os.path.join(args.out, "open.txt"))
    simctl("terminate", simulator, bundle, check=False)
    for problem in problems:
        print(f"opened by another program: {problem}", flush=True)
    if not problems:
        print("opened by another program: everything has arrived", flush=True)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
