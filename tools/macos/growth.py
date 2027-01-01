#!/usr/bin/env python3
"""Print which functions and tables have made a program bigger.

    python3 tools/macos/growth.py <program before> <program now> [how many]

Both have to be the linker's own, not stripped. A symbol reaches to the next one.

SPDX-License-Identifier: MIT
"""
import subprocess
import sys


def sizes(lines):
    """The bytes of each name, from the lines of `nm -n`: address, letter, name."""
    out = {}
    last = None
    for line in lines:
        parts = line.split(None, 2)
        if len(parts) != 3 or parts[1] in "UuAa":
            continue
        at = int(parts[0], 16)
        # Far apart: another segment begins here.
        if last is not None and at - last[0] < 1 << 20:
            out[last[1]] = out.get(last[1], 0) + at - last[0]
        last = (at, parts[2])
    return out


def growth(before, now):
    """(bytes, name), the biggest change first."""
    found = [(now.get(name, 0) - before.get(name, 0), name) for name in set(before) | set(now)]
    return sorted((f for f in found if f[0] != 0), key=lambda f: (-abs(f[0]), f[1]))


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    both = []
    for program in argv[1:3]:
        text = subprocess.run(["nm", "-n", program], capture_output=True, text=True, check=True).stdout
        both.append(sizes(text.splitlines()))
    for size, name in growth(*both)[:int(argv[3]) if len(argv) > 3 else 60]:
        print("    %+6d %s" % (size, name))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
