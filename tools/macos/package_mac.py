#!/usr/bin/env python3
"""Make an application for macOS of a program and its Info.plist, and look whether it is a proper one (T7-MAC-01).

    python3 tools/macos/package_mac.py --binary <program> --plist <Info.plist> --out <folder> [--zip <name>.zip --sheet <text>] [--commit <sha>]

It writes <folder>/<CFBundleName>.app, and with --zip an archive to send to somebody with a Mac: a folder with the application in it and the
sheet that says what to do. The program with its symbols goes into <folder>/symbols.

The signature is one without a certificate ("ad hoc"), without which a Mac with an Apple chip runs nothing at all. Nobody has looked at the
application for Apple, so the system asks the user before it opens it the first time; the sheet says how.

SPDX-License-Identifier: MIT
"""
import argparse
import os
import plistlib
import re
import shutil
import sys
import zipfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "ios"))
from package_app import build_versions, files_in, libraries, run  # noqa: E402

MAX_BYTES = 80 * 1024 * 1024
SYSTEM = ("/usr/lib/", "/System/Library/")
ARCHS = ("arm64", "x86_64")
NEEDED_KEYS = ("CFBundleIdentifier", "CFBundleName", "CFBundleExecutable", "CFBundleVersion", "CFBundleShortVersionString", "LSMinimumSystemVersion",
               "NSHighResolutionCapable", "NSPrincipalClass")
SHEET = "先看这个.txt"


def problems_of_plist(info):
    out = [f"Info.plist has no {key}" for key in NEEDED_KEYS if key not in info]
    out += [f"Info.plist asks for a permission: {key}" for key in info if key.endswith("UsageDescription")]
    out += [f"Info.plist has a key of iOS: {key}" for key in info if key.startswith("UI") or key == "MinimumOSVersion"]
    if info.get("NSHighResolutionCapable") is not True:
        out.append("the window would have half of the pixels")
    return out


def problems_of_program(info, versions, archs, libs):
    """`versions`: a pair for each of `archs`."""
    out = []
    if not versions or any(platform != "MACOS" for platform, _ in versions):
        out.append(f"the program is not for macOS alone: {versions}")
    out += [f"the program needs macOS {oldest}, Info.plist says {info.get('LSMinimumSystemVersion')}" for _, oldest in versions
            if oldest != info.get("LSMinimumSystemVersion")]
    if "arm64" not in archs or set(archs) - set(ARCHS) or len(archs) != len(versions):
        out.append(f"the program is for {' '.join(archs)}")
    out += [f"a library that is not of the system: {lib}" for lib in libs if not lib.startswith(SYSTEM)]
    return out


def problems_of_files(files, executable, size):
    """`files`: paths in Contents."""
    wanted = {"MacOS/" + executable, "Info.plist", "_CodeSignature/CodeResources"}
    out = [f"a file too many in the application: {name}" for name in sorted(set(files) - wanted)]
    out += [f"a file is missing in the application: {name}" for name in sorted(wanted - set(files))]
    if size > MAX_BYTES:
        out.append(f"the application has {size} bytes, more than {MAX_BYTES}")
    return out


def contents_of(app):
    """The files in Contents: what a program like this one has."""
    contents = os.path.join(app, "Contents")
    return sorted(files_in(contents) + ["MacOS/" + name for name in os.listdir(os.path.join(contents, "MacOS"))] if os.path.isdir(contents) else [])


def files_only(app):
    return [name for name in contents_of(app) if os.path.isfile(os.path.join(app, "Contents", *name.split("/")))]


def write_zip(app, sheet, path):
    """<name of the zip>/<name>.app/Contents/... and the sheet, the same bytes for the same files. The program is one that can be run."""
    top = os.path.splitext(os.path.basename(path))[0]
    name = os.path.basename(app)

    def add(archive, where, data, mode):
        entry = zipfile.ZipInfo(f"{top}/{where}", (2020, 1, 1, 0, 0, 0))
        entry.compress_type = zipfile.ZIP_DEFLATED
        entry.create_system = 3
        entry.external_attr = (0o100000 | mode) << 16
        archive.writestr(entry, data)

    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        if sheet is not None:
            with open(sheet, encoding="utf-8") as source:
                # The mark at the beginning says that it is UTF-8: TextEdit would take it for something older.
                add(archive, SHEET, b"\xef\xbb\xbf" + source.read().encode("utf-8"), 0o644)
        for file in files_only(app):
            with open(os.path.join(app, "Contents", *file.split("/")), "rb") as source:
                add(archive, f"{name}/Contents/{file}", source.read(), 0o755 if file.startswith("MacOS/") else 0o644)


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", required=True)
    parser.add_argument("--plist", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--zip")
    parser.add_argument("--sheet")
    parser.add_argument("--commit", default="unknown")
    args = parser.parse_args(argv)

    run("plutil", "-lint", args.plist)
    with open(args.plist, "rb") as source:
        info = plistlib.load(source)
    executable = info["CFBundleExecutable"]
    if not re.fullmatch(r"[A-Za-z0-9 _-]+", info["CFBundleName"]):
        print("package_mac.py: CFBundleName is not one for a file", file=sys.stderr)
        return 2
    app = os.path.join(args.out, info["CFBundleName"] + ".app")
    if os.path.exists(app):
        print(f"package_mac.py: {app} is there already", file=sys.stderr)
        return 2
    os.makedirs(os.path.join(app, "Contents", "MacOS"))
    os.makedirs(os.path.join(args.out, "symbols"), exist_ok=True)
    program = os.path.join(app, "Contents", "MacOS", executable)
    shutil.copyfile(args.binary, os.path.join(args.out, "symbols", executable))
    shutil.copy(args.binary, program)          # with its mode: it is a program there, too
    run("strip", "-S", "-x", program)

    info["LNVCommit"] = args.commit
    info["CFBundleSupportedPlatforms"] = ["MacOSX"]
    plist = os.path.join(app, "Contents", "Info.plist")
    with open(plist, "wb") as target:
        plistlib.dump(info, target)
    run("plutil", "-lint", plist)
    run("codesign", "--force", "--sign", "-", app)
    run("codesign", "--verify", "--strict", app)

    files = files_only(app)
    size = sum(os.path.getsize(os.path.join(app, "Contents", *f.split("/"))) for f in files)
    versions = build_versions(run("vtool", "-show-build", program))
    archs = run("lipo", "-archs", program).split()
    libs = [lib for arch in archs for lib in libraries(run("otool", "-arch", arch, "-L", program))]
    problems = problems_of_plist(info) + problems_of_program(info, versions, archs, libs) + problems_of_files(files, executable, size)
    for problem in problems:
        print(f"package_mac.py: {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"{app}: {size} bytes, macOS {versions[0][1]}, {' '.join(archs)}, commit {args.commit}")
    if args.zip:
        path = os.path.join(args.out, args.zip)
        write_zip(app, args.sheet, path)
        print(f"{path}: {os.path.getsize(path)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
