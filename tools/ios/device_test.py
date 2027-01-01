#!/usr/bin/env python3
"""Go through examples/device-test in a simulator and take a picture of each page (T7-IOS-01).

    python3 tools/ios/device_test.py --app <device-test.app> --out <folder> [--alone]

The simulator is the one in LNV_IOS_SIMULATOR (tools/ios/simulators.py starts one), or the one that is running. The program goes through
its pages by itself (--self-test --hold) and says on its output when a page can be photographed; this script answers with an empty file in
the folder Documents of the program. In between it opens another application and comes back, as a user does.

--alone: as on a real device that a computer has started it on. It gets no argument, only a file self-test in Documents, and no answer to
anything. No pictures.

After that the program is closed while it is in front and opened again at once, three times: each time the display has to use what it draws
(KI-2281). The picture is again.png.

It writes <name>.png, output.txt and lunivect-test.txt into the folder. The exit status is 0 if the program has come to its end and
nothing was wrong. Whether the pictures look right, somebody has to see.

SPDX-License-Identifier: MIT
"""
import argparse
import os
import re
import shutil
import subprocess
import sys
import threading
import time

BUNDLE = "org.lunivect.devicetest"
OTHER = "com.apple.Preferences"
AWAY_SECONDS = 8            # the program wants to have been away for 5
GONE_SECONDS = 90           # the longest that a slow machine may take to send it away; 17 have been seen
GONE = "@后台"              # the program writes it into its report when it is in the background
LONGEST_SECONDS = 900
ANSWER_SECONDS = 120        # for one word to the simulator; installing takes the longest, some 20
AGAIN = 3
AGAIN_SECONDS = 60          # until the display has used something
SEEN = "系统说看见的第一个是"       # once for each time it is opened
DARK = "屏幕一张都没有用上"         # it was in front for three seconds, and nothing of it could be seen
# `keyboard` is for the one who reads the output: what the system writes after it is about its keyboard.
LINE = re.compile(r"DEVICE-TEST (shot|away|locale|keyboard|problem|done) (.*)")


def parse(line):
    """What the program says in this line: (what, name), or None. Its output has other lines too."""
    match = LINE.search(line)
    if not match:
        return None
    what, name = match.group(1), match.group(2).strip()
    # `shot` names a file here: letters only.
    return None if what == "shot" and not re.fullmatch(r"[a-z]{1,20}", name) else (what, name)


def verdict(said, pictures=True):
    """What is wrong with everything that has been said, as a list of sentences."""
    out = [f"the program says: {name}" for what, name in said if what == "problem"]
    if not any(what == "done" for what, _ in said):
        out.append("the program has not come to its end")
    if pictures and not any(what == "shot" for what, _ in said):
        out.append("there is no picture")
    if not pictures and any(what in ("shot", "away", "locale") for what, _ in said):
        out.append("the program waits for somebody")
    return out


def wait_until_gone(report, before, seconds=GONE_SECONDS, sleep=time.sleep):
    """Until the report says once more than `before` times that the program is in the background. False: it never did."""
    for _ in range(int(seconds * 2)):
        if times_gone(report) > before:
            return True
        sleep(0.5)
    return False


def times_gone(report):
    try:
        with open(report, encoding="utf-8", errors="replace") as file:
            return sum(line.rstrip().endswith(GONE) for line in file)
    except OSError:
        return 0


def times_seen(report):
    """How often the program was opened and something of it was seen; and how often nothing was."""
    try:
        with open(report, encoding="utf-8", errors="replace") as file:
            lines = file.readlines()
    except OSError:
        return 0, 0
    return sum(SEEN in line for line in lines), sum(DARK in line for line in lines)


def open_again(launch, look, times=AGAIN, seconds=AGAIN_SECONDS, sleep=time.sleep):
    """launch() closes the program and opens it at once; look() is times_seen. What is wrong, as a list of sentences."""
    out = []
    for i in range(times):
        seen, dark = look()
        launch()
        for _ in range(int(seconds * 2)):
            if look() != (seen, dark):
                break
            sleep(0.5)
        now, still = look()
        if still != dark:
            out.append(f"opened again, time {i + 1}: the display has used nothing for three seconds")
        elif now == seen:
            out.append(f"opened again, time {i + 1}: nothing has been seen in {seconds} seconds")
        sleep(4)                                            # it is in front, and stays there: that is how it is closed
    return out


def simctl(*args, check=True, command=("xcrun", "simctl"), seconds=ANSWER_SECONDS):
    """What simctl says. One that hangs is given up, or the whole job would end without a report; only with `check` is that an error."""
    try:
        return subprocess.run([*command, *args], check=check, text=True, stdout=subprocess.PIPE, timeout=seconds).stdout.strip()
    except subprocess.TimeoutExpired:
        if check:
            raise
        print(f"simctl {args[0]}: no answer in {seconds} seconds", flush=True)
        return ""


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--alone", action="store_true")
    args = parser.parse_args(argv)
    simulator = os.environ.get("LNV_IOS_SIMULATOR") or "booted"
    os.makedirs(args.out, exist_ok=True)

    simctl("uninstall", simulator, BUNDLE, check=False)
    simctl("install", simulator, args.app)
    documents = os.path.join(simctl("get_app_container", simulator, BUNDLE, "data"), "Documents")
    os.makedirs(documents, exist_ok=True)
    report = os.path.join(documents, "lunivect-test.txt")

    said = []
    if args.alone:
        with open(os.path.join(documents, "self-test"), "w", encoding="ascii"):
            pass
    program = subprocess.Popen(["xcrun", "simctl", "launch", "--console", simulator, BUNDLE] + ([] if args.alone else ["--self-test", "--hold"]),
                               text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    watchdog = threading.Timer(LONGEST_SECONDS, program.kill)
    watchdog.start()
    try:
        with open(os.path.join(args.out, "output.txt"), "w", encoding="utf-8", newline="\n") as output:
            for line in program.stdout:
                output.write(line)
                output.flush()
                heard = parse(line)
                if heard is None:
                    continue
                said.append(heard)
                print(" ".join(heard), flush=True)
                if args.alone:
                    continue
                if heard[0] == "shot":
                    simctl("io", simulator, "screenshot", os.path.join(args.out, heard[1] + ".png"), check=False)
                    with open(os.path.join(documents, "go-" + heard[1]), "w", encoding="ascii"):
                        pass
                elif heard[0] == "away":
                    before = times_gone(report)
                    simctl("launch", simulator, OTHER, check=False)
                    if not wait_until_gone(report, before):
                        print("the program has not gone to the background", flush=True)
                    time.sleep(AWAY_SECONDS)
                    simctl("launch", simulator, BUNDLE, check=False)
        program.wait()
    finally:
        watchdog.cancel()
    problems = verdict(said, not args.alone)
    if not args.alone:
        problems += open_again(lambda: simctl("launch", "--terminate-running-process", simulator, BUNDLE, check=False), lambda: times_seen(report))
        simctl("io", simulator, "screenshot", os.path.join(args.out, "again.png"), check=False)
        simctl("terminate", simulator, BUNDLE, check=False)
    if os.path.isfile(report):
        shutil.copyfile(report, os.path.join(args.out, "lunivect-test.txt"))
    if args.alone and os.path.exists(os.path.join(documents, "self-test")):
        problems.append("the file self-test is still there")
    for problem in problems:
        print(f"device_test.py: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
