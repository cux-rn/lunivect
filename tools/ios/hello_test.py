#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Start an application in the simulator that is running and look whether there is something to see (T7-IOS-01).

    python3 tools/ios/hello_test.py --app HelloSwift.app --out shots/hello-swift.bmp

For applications that know nothing of tests (examples/ios-app); device_test.py is for the one that does. The picture counts when most of it
has one colour, as the background of a page, and a small part has others: a program that has crashed or shows nothing is either the home
screen, which has pictures everywhere, or all of one colour. What the program writes goes into shots/hello-swift.txt; when it ends by itself,
that and the crash report are printed.
"""
import argparse
import glob
import json
import os
import plistlib
import re
import struct
import subprocess
import sys
import time

WAIT_S = 360                                # one that has just started may take minutes over its first application


def pixels(data):
    """Of a BMP file with 24 or 32 bits: (width, height, the rows as bytes, bytes for a pixel)."""
    if data[:2] != b"BM":
        raise ValueError("not a BMP file")
    start, = struct.unpack_from("<I", data, 10)
    width, height = struct.unpack_from("<ii", data, 18)
    bits, = struct.unpack_from("<H", data, 28)
    if bits not in (24, 32) or width <= 0 or height == 0:
        raise ValueError(f"{width}x{height} with {bits} bits")
    step, line = bits // 8, (width * bits + 31) // 32 * 4
    height = abs(height)
    if start + line * height > len(data):
        raise ValueError("the file is too short")
    return width, height, [data[start + y * line:start + y * line + width * step] for y in range(height)], step


def verdict(data):
    """(is that a page, why). The part of the pixels that are not the most frequent colour, without the status bar at the top."""
    _, height, rows, step = pixels(data)
    count = {}
    for y in range(height // 12, height - height // 12, 3):         # BMP files begin at the bottom; it is the same above and below
        row = rows[y]
        for x in range(0, len(row) - step + 1, 3 * step):
            color = row[x:x + 3]
            count[color] = count.get(color, 0) + 1
    total = sum(count.values())
    other = total - max(count.values())
    part = other / total
    if part < 0.002:
        return False, "everything has the same colour"
    if part > 0.5:
        return False, f"{part:.0%} is not background: that is another application"
    return True, f"{part:.1%} is not background"


def crash_text(report, frames=16):
    """What a crash report (.ips: two JSON texts, one after the other) says about the reason and the place."""
    _, _, body = report.partition("\n")
    try:
        crash = json.loads(body)
        images = crash.get("usedImages", [])
        out = [f"{key}: {json.dumps(crash[key])[:400]}" for key in ("exception", "termination", "asi") if key in crash]
        thread = crash.get("lastExceptionBacktrace") or crash["threads"][crash["faultingThread"]]["frames"]
        for frame in thread[:frames]:
            index = frame.get("imageIndex", -1)
            image = images[index].get("name", "?") if 0 <= index < len(images) else "?"
            out.append(f"  {image}  {frame.get('symbol', hex(frame.get('imageOffset', 0)))} + {frame.get('symbolLocation', 0)}")
        return "\n".join(out)
    except (ValueError, KeyError, IndexError, TypeError, AttributeError) as error:
        return f"the crash report cannot be read ({error!r}): {report[:1500]}"


def crash_of(program, since):
    """The report of a crash of `program` after that time, or None. The system takes some seconds to write it."""
    for _ in range(20):
        found = [path for path in glob.glob(os.path.expanduser(f"~/Library/Logs/DiagnosticReports/{program}*.ips")) if os.path.getmtime(path) >= since]
        if found:
            with open(max(found, key=os.path.getmtime), encoding="utf-8", errors="replace") as source:
                return source.read()
        time.sleep(1)
    return None


def number_of(said, bundle):
    """Of the process, which simctl writes before what the program says; None: it has not been started."""
    found = re.search(rf"^{re.escape(bundle)}: ([0-9]+)\s*$", said, re.MULTILINE)
    return int(found.group(1)) if found else None


def stuck_at(said, bundle, path):
    """Where a program is that runs and shows nothing."""
    number = number_of(said, bundle)
    if number is None:
        return "the system has not started it"
    try:                                            # a program in the simulator is one of the computer
        subprocess.run(["sample", str(number), "1", "-mayDie", "-file", path], check=False, timeout=120, stdout=subprocess.DEVNULL)
        with open(path, encoding="utf-8", errors="replace") as source:
            text = source.read()
    except (OSError, subprocess.TimeoutExpired) as error:
        return f"it runs, and where it is cannot be found out: {error}"
    return "\n".join(text[max(text.find("Call graph:"), 0):].splitlines()[:60])


def simctl(*args, check=True):
    return subprocess.run(["xcrun", "simctl", *args], check=check, text=True, stdout=subprocess.PIPE).stdout.strip()


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    simulator = os.environ.get("LNV_IOS_SIMULATOR", "booted")
    with open(os.path.join(args.app, "Info.plist"), "rb") as source:
        about = plistlib.load(source)
    bundle, program = about["CFBundleIdentifier"], about["CFBundleExecutable"]
    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)

    simctl("install", simulator, args.app)
    begin, good, why = time.time(), False, "no picture"
    said = os.path.splitext(args.out)[0] + ".txt"
    with open(said, "wb") as output:
        console = subprocess.Popen(["xcrun", "simctl", "launch", "--console", simulator, bundle], stdout=output, stderr=subprocess.STDOUT)
    while time.time() < begin + WAIT_S and not good and console.poll() is None:
        time.sleep(3)
        simctl("io", simulator, "screenshot", "--type=bmp", args.out, check=False)
        try:
            with open(args.out, "rb") as source:
                good, why = verdict(source.read())
        except (OSError, ValueError, struct.error) as error:
            why = str(error)
    if console.poll() is not None:              # simctl stays as long as the program does
        good, why = False, "it has ended by itself"
        with open(said, encoding="utf-8", errors="replace") as source:
            print(source.read()[-4000:])
        crash = crash_of(program, begin)
        print(crash_text(crash) if crash is not None else "there is no crash report: it has called exit")
    elif not good:
        with open(said, encoding="utf-8", errors="replace") as source:
            print(stuck_at(source.read(), bundle, os.path.splitext(args.out)[0] + ".sample.txt"))
    took = time.time() - begin
    simctl("terminate", simulator, bundle, check=False)
    console.wait()
    print(f"hello_test.py: {bundle}: {'fine' if good else 'WRONG'} after {took:.0f} s: {why}")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
