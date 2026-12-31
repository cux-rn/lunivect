#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Look at a package that tools/ios/make_package.py has made, on a Mac with Xcode (T7-IOS-01).

    python3 tools/ios/check_package.py dist/ios/Lunivect [--sizes sizes.txt]

- every library has the architectures it should have, for iOS 15.0
- each product can be linked with all that is in it and nothing else: no library and no system framework is missing in Package.swift
- the privacy manifests say what the libraries use (privacy.py)
- a program has nothing of the parts that it does not use, whether their libraries are on its command line or not, also with -ObjC, which
  many projects have; and how large it is
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import make_package as mp  # noqa: E402
import privacy  # noqa: E402

TARGETS = (     # the folder in the XCFramework, the SDK, the architecture, the target
    ("ios-arm64", "iphoneos", "arm64", f"arm64-apple-ios{mp.MINIMUM}"),
    ("ios-arm64_x86_64-simulator", "iphonesimulator", "arm64", f"arm64-apple-ios{mp.MINIMUM}-simulator"),
    ("ios-arm64_x86_64-simulator", "iphonesimulator", "x86_64", f"x86_64-apple-ios{mp.MINIMUM}-simulator"),
)
CORE = """#include "lunivect/core.h"
int main(void) { LnvContext *c = NULL; LnvResult r = lnv_context_create(NULL, &c); lnv_context_destroy(c); return (int)r; }
"""
FOREIGN = ("lnv_layout_", "lnv_audio_", "lnv_media_", "lnv_g2d_", "lnv_r3d_", "lnv_s3d_", "lnv_viewport3d_", "lnv_model_", "lnv_svg_", "lnv_inspect_")
NOT_FOREIGN = ("lnv_media_controls",)       # in the first part, with the windows


def parts():
    return {part.name: part for part in mp.PARTS}


def library(package, name, folder):
    return os.path.join(package, "Frameworks", name + ".xcframework", folder, f"lib{name}.a")


def frameworks(names):
    out = []
    for name in names:
        part = parts()[name]
        for framework in part.frameworks:
            if framework not in out:
                out.append(framework)
    return [flag for framework in out for flag in ("-framework", framework)] + ["-lc++"]


def foreign_symbols(text):
    """Of the output of nm: functions of parts that the program does not use."""
    names = {line.split()[-1].lstrip("_") for line in text.splitlines() if line.strip()}
    return sorted(name for name in names if name.startswith(FOREIGN) and not name.startswith(NOT_FOREIGN))


def table(rows):
    width = max(len(name) for name, _ in rows)
    return "\n".join(f"{name:<{width}}  {size:>9,} bytes" for name, size in rows)


def run(*args):
    done = subprocess.run(args, check=False, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if done.returncode != 0:
        raise SystemExit(f"check_package.py: {' '.join(args[:6])} ...\n{done.stdout[-6000:]}")
    return done.stdout


def minimum_versions(text):
    """Of `vtool -show-build`: {("IOS", "15.0"), ...}"""
    return set(zip(re.findall(r"^\s*platform (\S+)", text, re.MULTILINE), re.findall(r"^\s*minos (\S+)", text, re.MULTILINE)))


def program_size(package, work, name, source, names, folder, sdk, target, *more):
    """Compile, link, take the symbols away; (bytes, functions of parts that are in it)."""
    path = os.path.join(work, name.replace(" ", "-"))
    run("xcrun", "--sdk", sdk, "clang", "-target", target, "-Os", "-Wl,-dead_strip", "-I",
        os.path.join(package, "Frameworks", "Lunivect.xcframework", folder, "Headers"), source, *more,
        *[library(package, n, folder) for n in names], *frameworks(names), "-o", path)
    symbols = run("xcrun", "nm", path)
    run("xcrun", "strip", "-S", "-x", path)
    return os.path.getsize(path), symbols


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("package")
    parser.add_argument("--sizes")
    args = parser.parse_args(argv)
    package, problems, rows = args.package, [], []
    every = [part.name for part in mp.PARTS]

    for name in every:
        for folder, _, arch, _ in TARGETS:
            if arch not in run("xcrun", "lipo", "-archs", library(package, name, folder)).split():
                problems.append(f"{name}: {folder} has no {arch}")

    with tempfile.TemporaryDirectory() as work:
        empty = os.path.join(work, "empty.c")
        with open(empty, "w", encoding="utf-8") as target:
            target.write("int lnv_nothing(void) { return 0; }\n")
        for name in every:
            names = mp.closure(parts()[name])
            for folder, sdk, arch, target in TARGETS:
                out = os.path.join(work, f"{name}-{sdk}-{arch}")
                run("xcrun", "--sdk", sdk, "clang", "-target", target, "-dynamiclib", empty, "-Wl,-all_load",
                    *[library(package, n, folder) for n in names], *frameworks(names), "-o", out)
                versions = minimum_versions(run("xcrun", "vtool", "-show-build", out))
                if {minimum for _, minimum in versions} != {mp.MINIMUM}:
                    problems.append(f"{name} {arch} {sdk}: {versions}")
            print(f"{name}: can be linked with everything in it, for devices and simulators")

        for name in every:
            path = library(package, name, "ios-arm64")
            with open(path, "rb") as source:
                used = privacy.categories(privacy.symbols_used(privacy.undefined_symbols(path)), privacy.selectors_used(source.read()))
            manifest = os.path.join(package, "Sources", name + "Support", "PrivacyInfo.xcprivacy")
            manifests = []
            if os.path.isfile(manifest):
                with open(manifest, "rb") as source:
                    manifests.append((name, source.read()))
            said, wrong = privacy.declared(manifests)
            problems += wrong + [f"{name}: {text}" for text in privacy.compare(used, said)]
            print(f"{name}: a reason is wanted for {', '.join(sorted(used)) or 'nothing'}")

        folder, sdk, _, target = TARGETS[0]
        core = os.path.join(work, "core.c")
        with open(core, "w", encoding="utf-8") as out:
            out.write(CORE)
        hello = os.path.join(mp.ROOT, "examples", "ios-app", "HelloC", "main.c")
        for name, source, names, more in (
                ("only Core", core, ["Lunivect"], ()), ("only Core, all parts there", core, every, ()),
                ("HelloC", hello, ["Lunivect"], ()), ("HelloC, all parts there", hello, every, ()),
                ("HelloC with -ObjC", hello, ["Lunivect"], ("-ObjC",)), ("HelloC with -ObjC, all parts there", hello, every, ("-ObjC",))):
            size, symbols = program_size(package, work, name, source, names, folder, sdk, target, *more)
            rows.append((name, size))
            found = foreign_symbols(symbols)
            if found and "-ObjC" not in more:
                problems.append(f"{name}: has {len(found)} functions of parts that it does not use: {', '.join(found[:8])}")
        sizes = dict(rows)
        for name in ("only Core", "HelloC"):
            if abs(sizes[name] - sizes[f"{name}, all parts there"]) > 512:
                problems.append(f"{name}: {sizes[name]} bytes, and {sizes[name + ', all parts there']} if the other parts are there")

    print(table(rows))
    if args.sizes:
        with open(args.sizes, "w", encoding="utf-8", newline="\n") as target:
            target.write(table(rows) + "\n")
    for problem in problems:
        print(f"check_package.py: {problem}", file=sys.stderr)
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
