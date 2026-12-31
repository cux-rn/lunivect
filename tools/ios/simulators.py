#!/usr/bin/env python3
"""Choose, make and start iOS simulators (T7-IOS-01).

    python3 tools/ios/simulators.py boot iphone      starts one and prints LNV_IOS_SIMULATOR=<identifier>
    python3 tools/ios/simulators.py boot ipad
    python3 tools/ios/simulators.py choose iphone    prints which one it would be

Of the simulators that there are it takes the newest system, and of those the largest iPhone Pro or iPad Pro: the ones with a cutout,
and with the most points on the screen.

SPDX-License-Identifier: MIT
"""
import json
import re
import subprocess
import sys

# The first that matches wins; what matches none is still better than nothing.
WANTED = {
    "iphone": (r"iPhone \d+ Pro Max", r"iPhone \d+ Pro", r"iPhone \d+", r"iPhone"),
    "ipad": (r"iPad Pro 1[123]-inch", r"iPad Pro", r"iPad Air", r"iPad"),
}


def version(runtime):
    """com.apple.CoreSimulator.SimRuntime.iOS-26-1 -> (26, 1); () for another system."""
    match = re.fullmatch(r"com\.apple\.CoreSimulator\.SimRuntime\.iOS-(\d+(?:-\d+)*)", runtime)
    return tuple(int(part) for part in match.group(1).split("-")) if match else ()


def generation(name):
    numbers = [int(n) for n in re.findall(r"\d+", name)]
    return max(numbers) if numbers else 0


def choose(listing, kind):
    """The entry of `simctl list devices available -j` for this kind of device, or None."""
    best = None
    for runtime, devices in listing.get("devices", {}).items():
        system = version(runtime)
        if not system:
            continue
        for device in devices:
            if not device.get("isAvailable", True):
                continue
            for place, pattern in enumerate(WANTED[kind]):
                if re.match(pattern, device["name"]):
                    rank = (system, -place, generation(device["name"]), device["name"])
                    if best is None or rank > best[0]:
                        best = (rank, device)
                    break
    return best[1] if best else None


def simctl(*args, capture=False):
    return subprocess.run(["xcrun", "simctl", *args], check=True, text=True, stdout=subprocess.PIPE if capture else sys.stderr).stdout


def main(argv):
    if len(argv) != 2 or argv[0] not in ("boot", "choose") or argv[1] not in WANTED:
        print(__doc__.strip(), file=sys.stderr)
        return 2
    device = choose(json.loads(simctl("list", "devices", "available", "-j", capture=True)), argv[1])
    if device is None:
        print(f"simulators.py: there is no simulator of an {argv[1]}", file=sys.stderr)
        return 1
    print(f"simulators.py: {device['name']} {device['udid']}", file=sys.stderr)
    if argv[0] == "choose":
        print(device["udid"])
        return 0
    if device.get("state") != "Booted":
        simctl("boot", device["udid"])
    simctl("bootstatus", device["udid"], "-b")
    print(f"LNV_IOS_SIMULATOR={device['udid']}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
