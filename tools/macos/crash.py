#!/usr/bin/env python3
"""Print where a program crashed, from the report that macOS has written about it.

    python3 tools/macos/crash.py <program> [seconds to wait]

SPDX-License-Identifier: MIT
"""
import json
import pathlib
import sys
import time


def frames(text):
    """The lines for the thread that crashed. A report is two JSON objects, the first of them in one line."""
    report = json.loads(text.split("\n", 1)[1])
    images = report.get("usedImages", [])
    out = ["%s %s" % (report.get("exception", {}).get("type", "?"), report.get("exception", {}).get("subtype", ""))]
    for thread in report.get("threads", []):
        if not thread.get("triggered"):
            continue
        for frame in thread.get("frames", [])[:40]:
            index = frame.get("imageIndex", -1)
            image = images[index].get("name", "?") if 0 <= index < len(images) else "?"
            where = " %s:%s" % (pathlib.Path(frame["sourceFile"]).name, frame.get("sourceLine")) if "sourceFile" in frame else ""
            out.append("    %s: %s + %s%s" % (image, frame.get("symbol", "?"), frame.get("symbolLocation", frame.get("imageOffset")), where))
    return out


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    folder = pathlib.Path.home() / "Library/Logs/DiagnosticReports"
    end = time.time() + (float(argv[2]) if len(argv) > 2 else 20)
    while True:
        found = sorted(folder.glob(argv[1] + "*.ips"), key=lambda p: p.stat().st_mtime)
        if found:
            print("\n".join(frames(found[-1].read_text(encoding="utf-8", errors="replace"))))
            return 0
        if time.time() > end:
            print("no crash report of %s" % argv[1])
            return 1
        time.sleep(1)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
