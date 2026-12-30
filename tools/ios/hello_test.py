#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Start an application in the simulator that is running and look whether there is something to see (T7-IOS-01).

    python3 tools/ios/hello_test.py --app HelloSwift.app --out shots/hello-swift.bmp

For applications that know nothing of tests (examples/ios-app); device_test.py is for the one that does. The picture counts when most of it
has one colour, as the background of a page, and a small part has others: a program that has crashed or shows nothing is either the home
screen, which has pictures everywhere, or all of one colour. A manifest for the App Store has to be in the application too.
"""
import argparse
import os
import plistlib
import struct
import subprocess
import sys
import time

WAIT_S = 120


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


def simctl(*args, check=True):
    return subprocess.run(["xcrun", "simctl", *args], check=check, text=True, stdout=subprocess.PIPE).stdout.strip()


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--app", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args(argv)
    simulator = os.environ.get("LNV_IOS_SIMULATOR", "booted")
    with open(os.path.join(args.app, "Info.plist"), "rb") as source:
        bundle = plistlib.load(source)["CFBundleIdentifier"]
    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)

    simctl("install", simulator, args.app)
    simctl("launch", simulator, bundle)
    end, good, why = time.time() + WAIT_S, False, "no picture"
    while time.time() < end and not good:
        time.sleep(3)
        simctl("io", simulator, "screenshot", "--type=bmp", args.out, check=False)
        try:
            with open(args.out, "rb") as source:
                good, why = verdict(source.read())
        except (OSError, ValueError, struct.error) as error:
            why = str(error)
    # It is still there: this fails if it is not.
    ended = subprocess.run(["xcrun", "simctl", "terminate", simulator, bundle], check=False, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if ended.returncode != 0:
        good, why = False, "it had ended by itself"
    print(f"hello_test.py: {bundle}: {'fine' if good else 'WRONG'}: {why}")
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
