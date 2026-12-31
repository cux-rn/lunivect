#!/usr/bin/env python3
"""Make an application for iOS of a program and its Info.plist, and look whether it is a proper one (T7-IOS-01).

    python3 tools/ios/package_app.py --binary <program> --plist <Info.plist> --out <folder> [--ipa <name>.ipa] [--commit <sha>]

It writes <folder>/<CFBundleExecutable>.app, and with --ipa an archive for the tools that install applications on a device. The program
with its symbols goes into <folder>/symbols: the addresses of a crash are looked up in it (atos -o).

The signature is one without a certificate ("ad hoc"). It is the place where a tool that installs the application puts a real one: this
script has no certificate, no profile and no password, and asks for none.

SPDX-License-Identifier: MIT
"""
import argparse
import os
import plistlib
import re
import shutil
import subprocess
import sys
import zipfile

PLATFORMS = {"IOS": "iPhoneOS", "IOSSIMULATOR": "iPhoneSimulator"}
MAX_BYTES = 40 * 1024 * 1024
SYSTEM = ("/usr/lib/", "/System/Library/")
# What is missing without them is not an error of the system's: a small picture, 60 frames, no file in "Files".
NEEDED_KEYS = ("CFBundleIdentifier", "CFBundleExecutable", "CFBundleVersion", "CFBundleShortVersionString", "MinimumOSVersion", "UILaunchScreen",
               "CADisableMinimumFrameDurationOnPhone", "UIApplicationSceneManifest", "UIDeviceFamily", "UISupportedInterfaceOrientations")


def build_versions(text):
    """The pairs (platform, oldest system) of `vtool -show-build`."""
    return list(zip(re.findall(r"^\s*platform (\S+)", text, re.M), re.findall(r"^\s*minos (\S+)", text, re.M)))


def libraries(text):
    """What `otool -L` lists: the paths of the libraries, without the first line, which is the file."""
    return [line.split(" (")[0].strip() for line in text.splitlines()[1:] if line.strip()]


def problems_of_plist(info):
    out = [f"Info.plist has no {key}" for key in NEEDED_KEYS if key not in info]
    out += [f"Info.plist asks for a permission: {key}" for key in info if key.endswith("UsageDescription")]
    if sorted(info.get("UIDeviceFamily", [])) != [1, 2]:
        out.append("UIDeviceFamily is not iPhone and iPad")
    if len(set(info.get("UISupportedInterfaceOrientations", []))) != 4:
        out.append("not all four orientations: an iPad does not divide its screen then")
    return out


def problems_of_program(info, versions, archs, libs):
    out = []
    if len(versions) != 1 or versions[0][0] not in PLATFORMS:
        out.append(f"the program is not for iOS alone: {versions}")
    elif versions[0][1] != info.get("MinimumOSVersion"):
        out.append(f"the program needs iOS {versions[0][1]}, Info.plist says {info.get('MinimumOSVersion')}")
    if archs != ["arm64"]:
        out.append(f"the program is for {' '.join(archs)}, not for arm64")
    out += [f"a library that is not of the system: {lib}" for lib in libs if not lib.startswith(SYSTEM)]
    return out


def problems_of_files(files, executable, size):
    """`files`: paths in the .app."""
    wanted = {executable, "Info.plist", "_CodeSignature/CodeResources"}
    out = [f"a file too many in the application: {name}" for name in sorted(set(files) - wanted)]
    out += [f"a file is missing in the application: {name}" for name in sorted(wanted - set(files))]
    if size > MAX_BYTES:
        out.append(f"the application has {size} bytes, more than {MAX_BYTES}")
    return out


def files_in(app):
    out = []
    for folder in (app, os.path.join(app, "_CodeSignature")):
        if os.path.isdir(folder):
            out += [os.path.relpath(e.path, app).replace(os.sep, "/") for e in os.scandir(folder) if e.name != "_CodeSignature"]
    return sorted(out)


def write_ipa(app, path):
    """Payload/<name>.app/..., the same bytes for the same files. The program is one that can be run."""
    name = os.path.basename(app)
    executable = os.path.splitext(name)[0]
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for file in files_in(app):
            entry = zipfile.ZipInfo(f"Payload/{name}/{file}", (2020, 1, 1, 0, 0, 0))
            entry.compress_type = zipfile.ZIP_DEFLATED
            entry.create_system = 3
            entry.external_attr = (0o100755 if file == executable else 0o100644) << 16
            with open(os.path.join(app, *file.split("/")), "rb") as source:
                archive.writestr(entry, source.read())


def run(*args):
    return subprocess.run(args, check=True, text=True, stdout=subprocess.PIPE).stdout


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--binary", required=True)
    parser.add_argument("--plist", required=True)
    parser.add_argument("--out", required=True)
    parser.add_argument("--ipa")
    parser.add_argument("--commit", default="unknown")
    args = parser.parse_args(argv)

    run("plutil", "-lint", args.plist)
    with open(args.plist, "rb") as source:
        info = plistlib.load(source)
    executable = info["CFBundleExecutable"]
    app = os.path.join(args.out, executable + ".app")
    if os.path.exists(app):
        print(f"package_app.py: {app} is there already", file=sys.stderr)
        return 2
    os.makedirs(app)
    os.makedirs(os.path.join(args.out, "symbols"), exist_ok=True)
    program = os.path.join(app, executable)
    shutil.copyfile(args.binary, os.path.join(args.out, "symbols", executable))
    shutil.copy(args.binary, program)          # with its mode: it is a program there, too
    run("strip", "-S", "-x", program)

    versions = build_versions(run("vtool", "-show-build", program))
    info["LNVCommit"] = args.commit
    info["CFBundleSupportedPlatforms"] = [PLATFORMS.get(versions[0][0], "") if versions else ""]
    with open(os.path.join(app, "Info.plist"), "wb") as target:
        plistlib.dump(info, target, fmt=plistlib.FMT_BINARY)
    run("plutil", "-lint", os.path.join(app, "Info.plist"))
    run("codesign", "--force", "--sign", "-", app)

    files = files_in(app)
    size = sum(os.path.getsize(os.path.join(app, *f.split("/"))) for f in files)
    problems = problems_of_plist(info)
    problems += problems_of_program(info, versions, run("lipo", "-archs", program).split(), libraries(run("otool", "-L", program)))
    problems += problems_of_files(files, executable, size)
    for problem in problems:
        print(f"package_app.py: {problem}", file=sys.stderr)
    if problems:
        return 1
    print(f"{app}: {size} bytes, {versions[0][0]} {versions[0][1]}, arm64, commit {args.commit}")
    if args.ipa:
        path = os.path.join(args.out, args.ipa)
        write_ipa(app, path)
        print(f"{path}: {os.path.getsize(path)} bytes")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
