#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Which APIs a program or a library uses that Apple wants a reason for, and whether its PrivacyInfo.xcprivacy says the same (T7-IOS-01).

    python3 tools/ios/privacy.py --manifest PrivacyInfo.xcprivacy [--manifest ...] FILE ...
    python3 tools/ios/privacy.py FILE ...                        only tell what they use

FILE is a program (MyApp.app/MyApp) or a static library. A category that is used and in no manifest, or in a manifest and not used, is an
error: App Store Connect does not take the first, and the second tells the user something that is not true. The reasons themselves cannot
be read out of a program; only that they are ones for this category is looked at.

The list is Apple's of 2026-12-31:
https://developer.apple.com/documentation/bundleresources/app-privacy-configuration/nsprivacyaccessedapitypes/nsprivacyaccessedapitype
It needs a Mac (xcrun nm), or llvm-nm in the PATH.
"""
import argparse
import plistlib
import re
import shutil
import subprocess
import sys

PREFIX = "NSPrivacyAccessedAPICategory"
# Functions, constants and classes as the linker sees them, and methods as they are called.
SYMBOLS = {
    "FileTimestamp": ("getattrlist", "getattrlistbulk", "fgetattrlist", "getattrlistat", "stat", "fstat", "fstatat", "lstat",
                      "NSFileCreationDate", "NSFileModificationDate", "NSURLContentModificationDateKey", "NSURLCreationDateKey"),
    "SystemBootTime": ("mach_absolute_time",),
    "DiskSpace": ("statfs", "statvfs", "fstatfs", "fstatvfs", "NSFileSystemFreeSize", "NSFileSystemSize", "NSURLVolumeAvailableCapacityKey",
                  "NSURLVolumeAvailableCapacityForImportantUsageKey", "NSURLVolumeAvailableCapacityForOpportunisticUsageKey",
                  "NSURLVolumeTotalCapacityKey"),
    "ActiveKeyboards": (),
    "UserDefaults": ("OBJC_CLASS_$_NSUserDefaults",),
}
SELECTORS = {
    "FileTimestamp": ("fileModificationDate", "fileCreationDate"),
    "SystemBootTime": ("systemUptime",),
    "ActiveKeyboards": ("activeInputModes",),
}
REASONS = {
    "FileTimestamp": ("DDA9.1", "C617.1", "3B52.1", "0A2A.1"),
    "SystemBootTime": ("35F9.1", "8FFB.1", "3D61.1"),
    "DiskSpace": ("85F4.1", "E174.1", "7D9E.1", "B728.1"),
    "ActiveKeyboards": ("3EC4.1", "54BD.1"),
    "UserDefaults": ("CA92.1", "1C8F.1", "C56D.1", "AC6B.1"),
}
# lnv_fs_disk_space (src/core/files_ops.c) tells an application how much room there is. Only the application knows what for, there is no reason
# for libraries that pass it on, and a program that does not call it does not have it. So it is in the manifest of the application
# (docs/guides/09-ios-app.md), not in ours: here, and nowhere else in our libraries.
LEFT_TO_THE_PROGRAM = {("DiskSpace", "statfs", "files_ops.c.o")}


def symbols_used(text):
    """Of the output of `nm -u`: [(symbol, object file or "")]. A library has a line "lib.a(file.o):" or "lib.a:file.o:" before each part."""
    out, where = [], ""
    for line in text.splitlines():
        line = line.strip()
        if line.endswith(":"):
            inside = re.search(r"\(([^()]+)\):$", line) or re.search(r"([^:/]+):$", line)
            where = inside.group(1) if inside else ""
        elif line:
            name = line.split()[-1]
            out.append(((name[1:] if name.startswith("_") else name).split("$INODE64")[0].split("$DARWIN")[0], where))
    return out


def selectors_used(data):
    """Names of methods are plain strings in the file, each with a zero after it."""
    wanted = {name.encode() for names in SELECTORS.values() for name in names}
    return {found.decode() for found in re.findall(rb"(?<![A-Za-z0-9_:])([A-Za-z0-9_]+)\x00", data) if found in wanted}


def categories(symbols, selectors):
    """{"FileTimestamp": ["stat in fs.c.o", ...], ...}"""
    out = {}
    for category, names in SYMBOLS.items():
        used = sorted({f"{name} in {where}" if where else name for name, where in symbols
                       if name in names and (category, name, where) not in LEFT_TO_THE_PROGRAM})
        used += sorted(name for name in SELECTORS.get(category, ()) if name in selectors)
        if used:
            out[category] = used
    return out


def declared(manifests):
    """What the manifests say: ({"FileTimestamp", ...}, [problem, ...])."""
    said, problems = set(), []
    for name, data in manifests:
        try:
            info = plistlib.loads(data)
        except (plistlib.InvalidFileException, ValueError) as error:
            problems.append(f"{name}: not a property list: {error}")
            continue
        for key in ("NSPrivacyTracking", "NSPrivacyTrackingDomains", "NSPrivacyCollectedDataTypes", "NSPrivacyAccessedAPITypes"):
            if key not in info:
                problems.append(f"{name}: there is no {key}")
        for entry in info.get("NSPrivacyAccessedAPITypes", []):
            kind = str(entry.get("NSPrivacyAccessedAPIType", ""))
            category = kind[len(PREFIX):] if kind.startswith(PREFIX) else ""
            reasons = entry.get("NSPrivacyAccessedAPITypeReasons", [])
            if category not in REASONS:
                problems.append(f"{name}: there is no category {kind!r}")
                continue
            if not reasons:
                problems.append(f"{name}: no reason for {category}")
            problems += [f"{name}: {reason} is no reason for {category}" for reason in reasons if reason not in REASONS[category]]
            said.add(category)
    return said, problems


def compare(used, said):
    return ([f"{category} is used, and no manifest says so: {', '.join(used[category][:6])}" for category in sorted(set(used) - said)] +
            [f"a manifest has {category}, and nothing uses it" for category in sorted(said - set(used))])


def undefined_symbols(path):
    tool = ["xcrun", "nm"] if shutil.which("xcrun") else ["llvm-nm"]
    # A library may have files without symbols; nm says so on the other output.
    return subprocess.run([*tool, "-u", path], check=True, text=True, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL).stdout


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--manifest", action="append", default=[])
    parser.add_argument("file", nargs="+")
    args = parser.parse_args(argv)
    symbols, selectors, manifests = [], set(), []
    for path in args.file:
        symbols += symbols_used(undefined_symbols(path))
        with open(path, "rb") as source:
            selectors |= selectors_used(source.read())
    for path in args.manifest:
        with open(path, "rb") as source:
            manifests.append((path, source.read()))
    if not symbols:
        print("privacy.py: no symbols at all: that cannot be right", file=sys.stderr)
        return 1
    used = categories(symbols, selectors)
    for category, names in used.items():
        print(f"{category}: {', '.join(names)}")
    if not args.manifest:
        return 0
    said, problems = declared(manifests)
    problems += compare(used, said)
    for problem in problems:
        print(f"privacy.py: {problem}", file=sys.stderr)
    if not problems:
        print(f"the manifests say the same: {', '.join(sorted(said)) or 'nothing'}")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
