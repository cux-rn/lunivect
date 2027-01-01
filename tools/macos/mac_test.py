#!/usr/bin/env python3
"""Open the application of examples/device-test on this Mac as a user does, and see what comes of it (T7-MAC-01).

    python3 tools/macos/mac_test.py --app "<Lunivect Test.app>" --out <folder>

Three times. First with --self-test --hold: it goes through its pages by itself and says when a page can be photographed, this script answers
with an empty file. Then as with a double click: it looks at itself, and stays on the page for what somebody does by hand. Then once more: it
does not look at itself again.

It writes <name>.png, output.txt and lunivect-test.txt into the folder. The exit status is 0 if nothing was wrong, and if nobody can read in
the report whose computer this is. Whether the pictures look right, somebody has to see.

SPDX-License-Identifier: MIT
"""
import argparse
import getpass
import os
import shutil
import socket
import subprocess
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ios"))
from device_test import parse, verdict  # noqa: E402

FOLDER = os.path.join("Library", "Application Support", "org.lunivect.devicetest")
REPORT = "lunivect-test.txt"
CHECKED = "自检结束："                # the program writes it when it has looked at itself
BEGINS = "自检开始："
LONGEST_SECONDS = 600
PROGRAM = "device-test"


def private(text, names):
    """What in `text` says whose computer it is."""
    low = text.lower()
    out = [f"the report has the name {name!r} in it" for name in names if len(name) > 2 and name.lower() in low]
    out += [f"the report has a path in it: {root}" for root in ("/Users/", "/private/", "/var/folders/", "/Volumes/") if root in text]
    return out


def names_here():
    host = socket.gethostname()
    return [getpass.getuser(), host, host.split(".")[0], os.path.expanduser("~")]


def read(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as file:
            return file.read()
    except OSError:
        return ""


def wait_for(good, seconds, sleep=time.sleep):
    for _ in range(int(seconds * 4)):
        if good():
            return True
        sleep(0.25)
    return good()


def take(out, name):
    subprocess.run(["screencapture", "-x", "-o", os.path.join(out, name + ".png")], check=False, timeout=60)


def is_running():
    return subprocess.run(["pgrep", "-x", PROGRAM], check=False, stdout=subprocess.DEVNULL).returncode == 0


def end():
    subprocess.run(["pkill", "-TERM", "-x", PROGRAM], check=False)
    if not wait_for(lambda: not is_running(), 10):
        subprocess.run(["pkill", "-KILL", "-x", PROGRAM], check=False)


def go_through(app, out, folder):
    """With pictures. What is wrong, as a list of sentences."""
    said, seen = [], 0
    output = os.path.join(out, "output.txt")
    with open(output, "w", encoding="utf-8"):
        pass
    subprocess.run(["open", "-n", "--stdout", output, "--stderr", output, app, "--args", "--self-test", "--hold"], check=True, timeout=120)
    if not wait_for(is_running, 30):
        return ["the program does not run"]
    until = time.monotonic() + LONGEST_SECONDS
    while time.monotonic() < until:
        alive = is_running()
        lines = read(output).split("\n")
        for line in lines[seen:-1]:
            heard = parse(line)
            if heard is None:
                continue
            said.append(heard)
            print(" ".join(heard), flush=True)
            if heard[0] == "shot":
                take(out, heard[1])
                with open(os.path.join(folder, "go-" + heard[1]), "w", encoding="ascii"):
                    pass
        seen = len(lines) - 1
        if not alive:
            break
        time.sleep(0.2)
    else:
        end()
        return verdict(said) + [f"it has not ended in {LONGEST_SECONDS} seconds"]
    return verdict(said)


def as_a_user(app, out, folder):
    """Opened with a double click, and then again."""
    problems = []
    report = os.path.join(folder, REPORT)
    before = read(report).count(CHECKED)
    subprocess.run(["open", app], check=True, timeout=120)
    if not wait_for(lambda: read(report).count(CHECKED) > before or not is_running(), LONGEST_SECONDS):
        problems.append("opened with a double click: it does not come to its end")
    time.sleep(2)
    if not is_running():
        problems.append("opened with a double click: it has gone when it had looked at itself")
    take(out, "stays")
    end()
    begun = read(report).count(BEGINS)
    subprocess.run(["open", app], check=True, timeout=120)
    time.sleep(6)
    if not is_running():
        problems.append("opened again: it does not run")
    if read(report).count(BEGINS) != begun:
        problems.append("opened again: it looks at itself once more")
    take(out, "again")
    end()
    return problems


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    app, out = os.path.abspath(args.app), os.path.abspath(args.out)
    folder = os.path.join(os.path.expanduser("~"), FOLDER)
    if os.path.exists(folder):
        print(f"mac_test.py: {folder} is there already; somebody has used the program here", file=sys.stderr)
        return 2
    os.makedirs(out, exist_ok=True)
    os.makedirs(folder)
    try:
        problems = go_through(app, out, folder)
        problems += as_a_user(app, out, folder)
    finally:
        end()
        if os.path.isfile(os.path.join(folder, REPORT)):
            shutil.copyfile(os.path.join(folder, REPORT), os.path.join(out, REPORT))
    problems += private(read(os.path.join(out, REPORT)), names_here())
    for problem in problems:
        print(f"mac_test.py: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
