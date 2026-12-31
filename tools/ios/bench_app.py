#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make examples/device-test measure how long frames take instead of showing its pages (T7-IOS-01, RFC-0057).

    python tools/ios/bench_app.py lunivect-device-test.ipa lunivect-bench.ipa "--scene all --seconds 8 --effects"

An application on an iPad cannot be given arguments by whoever installs it, so they are in its Info.plist, with the key LNVBench. The
arguments are those of bs_read (benchmarks/app/bench_arguments.h). The rest of the .ipa is the same, and its signature is not valid any
more: it has to be signed anyway before a device takes it. The results are in lunivect-test.txt and lunivect-bench.txt.
"""
import plistlib
import re
import sys
import zipfile

KEY = "LNVBench"
MAX_BYTES = 120                 # DtDevice::bench


def with_bench(plist, arguments):
    """The bytes of Info.plist, with the arguments in it."""
    if not arguments or len(arguments.encode("utf-8")) > MAX_BYTES or not re.fullmatch(r"[ -~]+", arguments):
        raise ValueError(f"arguments: 1 to {MAX_BYTES} characters of ASCII")
    info = plistlib.loads(plist)
    if info.get("CFBundleIdentifier") != "org.lunivect.devicetest":
        raise ValueError(f"that is {info.get('CFBundleIdentifier')}, not the test application")
    info[KEY] = arguments
    return plistlib.dumps(info, fmt=plistlib.FMT_BINARY)


def convert(source, target, arguments):
    with zipfile.ZipFile(source) as old:
        plists = [n for n in old.namelist() if re.fullmatch(r"Payload/[^/]+\.app/Info\.plist", n)]
        if len(plists) != 1:
            raise ValueError(f"{source}: {len(plists)} applications in it")
        changed = with_bench(old.read(plists[0]), arguments)
        with zipfile.ZipFile(target, "x", zipfile.ZIP_DEFLATED) as new:
            for entry in old.infolist():
                new.writestr(entry, changed if entry.filename == plists[0] else old.read(entry))


def main(argv):
    if len(argv) != 3 or any(a.endswith(".ipa") is False for a in argv[:2]):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        convert(*argv)
    except (OSError, ValueError, zipfile.BadZipFile, plistlib.InvalidFileException) as error:
        print(f"bench_app.py: {error}", file=sys.stderr)
        return 1
    print(f"{argv[1]}: {argv[2]}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
