#!/usr/bin/env python3
"""Type into Lunivect's text controls on an attached Android device as a soft keyboard does, and say what went wrong (RFC-0025 §5.2).

    python tools/android/ime_probe.py [app-debug.apk]
    python tools/android/ime_probe.py --installed

The APK is the one of examples/android-hello (`gradle -p examples/android-hello assembleDebug`). The program in it types through the
InputConnection that a real keyboard gets: composing, committing, corrections, emoji, the delete key, passwords, a maximal length, the
application writing in between, changes of the control while somebody types, long texts and random edits. After every step the control has
to have the text and the selection that the keyboard has. It takes about two minutes.

The screen has to be on and unlocked, and a soft keyboard has to be chosen in the system's settings. The example is uninstalled afterwards.
With --installed it is one that is there already, and stays: some devices do not let adb install anything unless somebody agrees on the
screen. The exit code is 0 if everything was right, 1 if something was wrong, 2 if it could not be run.

Host environment: ADB and ANDROID_SERIAL as for adb_run.py.

SPDX-License-Identifier: MIT
"""
import os
import re
import sys
import time

import adb_run

PACKAGE = "org.lunivect.hello"
TAG = "IMEPROBE"
APK = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "examples", "android-hello", "app", "build", "outputs", "apk",
                   "debug", "app-debug.apk")
MODES = (("ui", "true", 480), ("plain", "false", 60))


def judge(log):
    """(good, bad) of the program's last line, or None if it has not come to it."""
    done = re.findall(r"^DONE good=(\d+) bad=(\d+)\s*$", log, re.MULTILINE)
    return (int(done[-1][0]), int(done[-1][1])) if done else None


def wrong(log):
    """What went wrong, each with the lines that belong to it."""
    out = []
    mine = False
    for line in log.splitlines():
        if line.startswith("BAD "):
            mine = True
        elif line.startswith(("ok ", "DONE ", "---------")):
            mine = False
        if mine:
            out.append(line)
    return out


def run_mode(ui, seconds):
    adb_run.adb("shell", "am", "force-stop", PACKAGE)
    adb_run.adb("logcat", "-c")
    adb_run.adb("shell", "am", "start", "-W", "-n", f"{PACKAGE}/.HelloActivity", "--ez", "ui_mode", ui, "--ez", "ime_probe", "true")
    end = time.monotonic() + seconds
    while True:
        time.sleep(3)
        log = adb_run.adb("logcat", "-d", "-v", "raw", "-s", f"{TAG}:V").replace("\r", "")
        if judge(log) is not None:
            return log
        if not adb_run.adb("shell", "pidof", PACKAGE, check=False).strip():
            raise adb_run.AdbError("the program has ended (adb logcat says why)")
        if time.monotonic() > end:
            raise adb_run.AdbError("no result: is the screen on and unlocked?")


def main(argv):
    installed = argv == ["--installed"]
    if not installed and (len(argv) > 1 or any(a.startswith("-") for a in argv)):
        print(__doc__)
        return 2
    apk = argv[0] if argv else APK
    if not installed and not os.path.isfile(apk):
        print(f"ime_probe: there is no {apk}", file=sys.stderr)
        return 2
    bad = 0
    try:
        adb_run.check_device()
        if not installed:
            said = adb_run.adb("install", "-r", "-t", apk)
            if "Success" not in said:
                raise adb_run.AdbError(f"not installed: {said.strip()}")
        try:
            for name, ui, seconds in MODES:
                log = run_mode(ui, seconds)
                result = judge(log)
                bad += result[1]
                print(f"{name}: {result[0]} right, {result[1]} wrong")
                for line in wrong(log):
                    print("  " + line)
        finally:
            if installed:
                adb_run.adb("shell", "am", "force-stop", PACKAGE, check=False)
            else:
                adb_run.adb("uninstall", PACKAGE, check=False)
    except adb_run.AdbError as e:
        print(f"ime_probe: {e}", file=sys.stderr)
        return 2
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
