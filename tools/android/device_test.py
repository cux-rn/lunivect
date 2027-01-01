#!/usr/bin/env python3
"""Go through examples/device-test on an Android device and take a picture of each page (T7-AND-01).

    python tools/android/device_test.py --apk <app-release.apk> --out <folder> [--root] [--alone] [--remove]

What it does and what it writes is what tools/ios/device_test.py does in a simulator: the program goes through its pages by itself, says when
a page can be photographed and when it wants to be sent away; after that it is closed and opened again three times. <name>.png, output.txt and
lunivect-test.txt are in the folder, and crash.txt if it has crashed. The exit status is 0 if the program has come to its end and nothing was
wrong. Whether the pictures look right, somebody has to see. They show the whole screen, with the status bar: they are not for others.

At the end somebody with a screen reader goes through it (Reader.java in the program): what TalkBack would find on each page, and what comes of
what it does there, is in heard.txt and reader.txt. TalkBack itself stays off, and how it sounds nobody has heard then.

--root: some devices ask their user before they install something from a computer; with root they do not. The file goes to
/data/local/tmp and is installed from there.
--alone: no pictures, and the program waits for nobody.
--remove: uninstall it at the end.
--page: one page of the program alone, while something is being changed there.
--reader: only the part with the screen reader.

ANDROID_SERIAL says which device if there are several. The screen is turned on for this and off again afterwards; a device that is locked with
a code stays as it is. Nothing is changed in the settings.

SPDX-License-Identifier: MIT
"""
import argparse
import importlib.util
import os
import queue
import re
import shlex
import subprocess
import sys
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from adb_run import find_adb  # noqa: E402

_spec = importlib.util.spec_from_file_location("ios_device_test", os.path.join(HERE, "..", "ios", "device_test.py"))
ios = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(ios)

BUNDLE = "org.lunivect.devicetest"
ACTIVITY = f"{BUNDLE}/.DeviceTestActivity"
TAG = "LunivectTest"
FOLDER = f"/sdcard/Android/data/{BUNDLE}/files"
REPORT = f"{FOLDER}/lunivect-test.txt"
STAGED = "/data/local/tmp/lunivect-device-test.apk"
SILENCE_SECONDS = 5         # then somebody looks whether the program is still there
READER_SECONDS = 300

# Some of what is on the pages, and as what a service has to find it: page and name, class and what is said of it.
HEARD = {("设备", "这台设备"): ("TextView", "标题"), ("设备", "导出"): ("Button", "能点"), ("打字", "中文"): ("EditText", "能点 能写"),
         ("打字", "密码"): ("EditText", "能点 能写 密码"), ("声音", "放音乐"): ("Button", "能点"), ("声音", "短片"): ("ImageView", ""),
         ("颜色", "广色域和 HDR"): ("Switch", "能点"), ("读屏", "灯"): ("Switch", "能点"), ("读屏", "亮度"): ("SeekBar", ""),
         ("读屏", "全部歌曲"): ("CheckBox", "能点"), ("读屏", "名字"): ("EditText", "能点 能写"), ("导出", "导出结果"): ("Button", "能点")}


def reader_said(text):
    """What Reader.java has written: the places where a reader stops, and what is wrong with them."""
    heard = re.findall(r"^INSTRUMENTATION_STATUS: heard=(.*)$", text, re.M)
    checks = re.findall(r"^INSTRUMENTATION_STATUS: check=(good|bad): (.*)$", text, re.M)
    wrong = [f"screen reader: {what}" for how, what in checks if how == "bad"]
    if not checks or not re.search(r"^INSTRUMENTATION_CODE: 0\s*$", text, re.M):
        wrong.append("the screen reader has not come to its end")
    places = {}
    for line in heard:
        page, kind, name, _, marks, _ = (line.split("|") + [""] * 6)[:6]
        places.setdefault((page, name), (kind, marks.split()))
    for place, (kind, marks) in HEARD.items():
        found = places.get(place)
        if found is None:
            wrong.append(f"screen reader: nothing is called {place[1]} on {place[0]}")
        elif found[0] != kind or not set(marks.split()) <= set(found[1]):
            wrong.append(f"screen reader: {place[1]} on {place[0]} is {found[0]} {' '.join(found[1])}, not {kind} {marks}")
    return heard, wrong


# What the program says that its window has, and what the system calls that (ADATASPACE_...).
SPACES = {"窗口用普通（sRGB）": (0, 142671872), "窗口用广色域（Display P3）": (143261696,), "窗口用广色域和 HDR（浮点）": (406913024,)}


def window_space(composer):
    """What `dumpsys SurfaceFlinger` says of the window of this program: the number of its colours, and what stands there. None: no window."""
    layer = re.search(r"SurfaceView\[" + re.escape(BUNDLE) + r"/[^\n]*\(BLAST\)[^\n]*\n(?:(?![ *]*Layer )[^\n]*\n){0,20}?"
                      r"[^\n]* dataspace=(\w+) \((\d+)\)([^\n]*)", composer)
    if layer is None:
        return None
    wants = re.search(r"desired hdr/sdr ratio=([0-9.]+)", layer.group(3))
    return int(layer.group(2)), layer.group(1) + (f", {float(wants.group(1)):g} times as bright as white wanted" if wants else "")


def same_space(report, composer):
    """What is wrong when the two do not say the same of the window; "" for nothing."""
    said = [name for line in report.splitlines() for name in SPACES if name in line]
    has = window_space(composer)
    if not said or has is None:
        return "nobody says which colours the window has"
    return "" if has[0] in SPACES[said[-1]] else f"the program says {said[-1]}, the system {has[1]}"


class Device:
    def __init__(self, adb, seconds=ios.ANSWER_SECONDS):
        self.adb, self.seconds = adb, seconds

    def run(self, *args):
        """What adb says to this, as bytes; b"" if it hangs."""
        try:
            return subprocess.run([self.adb, *args], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                  timeout=self.seconds).stdout
        except subprocess.TimeoutExpired:
            print(f"adb {args[0]}: no answer in {self.seconds} seconds", flush=True)
            return b""

    def shell(self, *words):
        """`words` arrive in the device's shell as they are."""
        return self.run("shell", " ".join(shlex.quote(w) for w in words)).decode("utf-8", "replace").strip()

    def install(self, apk, root):
        if not root:
            return self.run("install", "-r", "-t", apk).decode("utf-8", "replace").strip()
        self.run("push", apk, STAGED)
        said = self.shell("su", "-c", f"pm install -r -t {STAGED}")
        self.shell("rm", "-f", STAGED)
        return said

    def installed(self):
        return "package:" in self.shell("pm", "path", BUNDLE)

    def start(self, arguments="", fresh=False):
        """In front, as if its symbol had been touched. fresh: it is closed before."""
        if fresh:
            self.shell("am", "force-stop", BUNDLE)
        self.shell("am", "start", "-n", ACTIVITY, *(["--es", "args", arguments] if arguments else []))

    def speak(self, locale):
        """This program has a language of its own, or that of the system again (Android 13). Nothing else on the device changes."""
        self.shell("cmd", "locale", "set-app-locales", BUNDLE, "--user", "current", "--locales", locale)

    def runs(self):
        return self.shell("pidof", BUNDLE) != ""

    def report(self, to):
        """A copy of the report. False: there is none."""
        text = self.run("exec-out", "cat", REPORT)
        if not text or text.startswith(b"cat: "):
            return False
        with open(to, "wb") as file:
            file.write(text)
        return True

    def read(self, to):
        """Somebody with a screen reader goes through it. What they say goes into the file `to`, and is returned."""
        self.shell("am", "force-stop", BUNDLE)
        with open(to, "wb") as file:
            reader = subprocess.Popen([self.adb, "shell", f"am instrument -w -r {BUNDLE}/.Reader"], stdin=subprocess.DEVNULL, stdout=file,
                                      stderr=subprocess.STDOUT)
            try:
                for _ in range(40):                         # some systems do not let a program open its window by itself
                    with open(to, "rb") as so_far:
                        if b"ready=yes" in so_far.read():
                            break
                    time.sleep(0.25)
                self.start()
                reader.wait(READER_SECONDS)
            except subprocess.TimeoutExpired:
                print(f"the screen reader is not through in {READER_SECONDS} seconds", flush=True)
            finally:
                reader.kill()
                reader.wait()
        with open(to, encoding="utf-8", errors="replace") as file:
            return file.read()

    def picture(self, to):
        data = self.run("exec-out", "screencap", "-p")
        at = data.find(b"\x89PNG")                          # some devices say something about their displays before it
        if at < 0:
            print(f"there is no picture for {os.path.basename(to)}", flush=True)
            return
        with open(to, "wb") as file:
            file.write(data[at:])


def lines_of(program, into):
    """Its lines, one after the other, and None at the end."""
    for line in program.stdout:
        into.put(line)
    into.put(None)


def listen(lines, runs, heard, longest=ios.LONGEST_SECONDS, silence=SILENCE_SECONDS, now=time.monotonic):
    """Calls heard(line) with each line that comes, until it says True, the program is gone (runs() is False) or time is over."""
    end = now() + longest
    while now() < end:
        try:
            line = lines.get(timeout=silence)
        except queue.Empty:
            if not runs():
                return
            continue
        if line is None or heard(line):
            return


def read_through(device, out):
    """What is wrong with what a screen reader finds."""
    heard, wrong = reader_said(device.read(os.path.join(out, "reader.txt")))
    with open(os.path.join(out, "heard.txt"), "w", encoding="utf-8", newline="\n") as file:
        file.write("".join(line + "\n" for line in heard))
    print(f"a screen reader stops at {len(heard)} places", flush=True)
    return wrong


def go_through(device, args):
    """The program goes through its pages by itself. What was wrong."""
    said = []
    report = os.path.join(args.out, "lunivect-test.txt")
    log = subprocess.Popen([device.adb, "logcat", "-v", "raw", "-s", f"{TAG}:V"], stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, text=True, encoding="utf-8", errors="replace")
    lines = queue.Queue()
    threading.Thread(target=lines_of, args=(log, lines), daemon=True).start()
    with tempfile.TemporaryDirectory() as folder, open(os.path.join(args.out, "output.txt"), "w", encoding="utf-8", newline="\n") as output:
        copy = os.path.join(folder, "report.txt")

        def times(count):
            """count(report) of the report as it is now."""
            return count(copy) if device.report(copy) else count(os.path.join(folder, "none"))

        def words():
            """The report as it is now."""
            if not device.report(copy):
                return ""
            with open(copy, encoding="utf-8", errors="replace") as file:
                return file.read()

        def heard(line):
            output.write(line)
            output.flush()
            what = ios.parse(line)
            if what is None:
                return False
            said.append(what)
            print(" ".join(what), flush=True)
            if what[0] == "done":
                return True
            if args.alone:
                return False
            if what[0] == "shot":
                device.picture(os.path.join(args.out, what[1] + ".png"))
                if what[1] == "color":
                    composer = device.run("shell", "dumpsys SurfaceFlinger").decode("utf-8", "replace")
                    print("the system says of the window:", (window_space(composer) or (0, "nothing"))[1], flush=True)
                    other = same_space(words(), composer)
                    if other:
                        said.append(("problem", other))
                device.shell("touch", f"{FOLDER}/go-{what[1]}")
            elif what[0] == "locale" and re.fullmatch(r"-|[A-Za-z-]{2,20}", what[1]):
                device.speak("" if what[1] == "-" else what[1])
            elif what[0] == "away":
                before = times(ios.times_gone)
                device.shell("input", "keyevent", "KEYCODE_HOME")
                for _ in range(ios.GONE_SECONDS):
                    if times(ios.times_gone) > before:
                        break
                    time.sleep(1)
                else:
                    print("the program has not gone to the background", flush=True)
                time.sleep(ios.AWAY_SECONDS)
                device.start()
            return False

        device.start("--self-test" + ("" if args.alone else " --hold") + (f" --page {args.page}" if args.page else ""), fresh=True)
        try:
            listen(lines, device.runs, heard)
        finally:
            log.kill()
            if any(what == "locale" for what, _ in said):
                device.speak("")
        problems = ios.verdict(said, not args.alone)
        if not any(what == "done" for what, _ in said):
            with open(os.path.join(args.out, "crash.txt"), "wb") as file:
                file.write(device.run("logcat", "-d", "-b", "crash", "-v", "brief", "-t", "200"))
        device.report(report)
        if not args.alone and not args.page:
            problems += ios.open_again(lambda: device.start(fresh=True), lambda: times(ios.times_seen))
            device.picture(os.path.join(args.out, "again.png"))
            device.report(report)
            problems += read_through(device, args.out)
    return problems


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--apk", help="without it, the one that is installed")
    parser.add_argument("--out", required=True)
    parser.add_argument("--root", action="store_true")
    parser.add_argument("--alone", action="store_true")
    parser.add_argument("--remove", action="store_true")
    parser.add_argument("--page", choices=["draw", "touch", "typing", "system", "sound", "color", "voice", "life"], help="that one alone")
    parser.add_argument("--reader", action="store_true")
    args = parser.parse_args(argv)
    device = Device(find_adb())
    os.makedirs(args.out, exist_ok=True)
    if args.apk:
        said = device.install(args.apk, args.root)
        if "Success" not in said:
            print(f"device_test.py: not installed: {said[-300:]}", file=sys.stderr)
            return 1
    elif not device.installed():
        print(f"device_test.py: {BUNDLE} is not on the device: --apk", file=sys.stderr)
        return 1
    device.shell("rm", "-rf", FOLDER)                       # the report of another time, and its answers
    device.shell("input", "keyevent", "KEYCODE_WAKEUP")
    device.shell("wm", "dismiss-keyguard")
    device.run("logcat", "-c")
    problems = read_through(device, args.out) if args.reader else go_through(device, args)
    device.shell("am", "force-stop", BUNDLE)
    if args.remove:
        device.shell(*(["su", "-c", f"pm uninstall {BUNDLE}"] if args.root else ["pm", "uninstall", BUNDLE]))
    device.shell("input", "keyevent", "KEYCODE_SLEEP")
    for problem in problems:
        print(f"device_test.py: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
