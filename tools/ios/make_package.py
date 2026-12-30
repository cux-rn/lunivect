#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Make the package for iOS out of what `cmake --install` has installed: XCFrameworks and a Swift package (T7-IOS-01, RFC-0025 §10.2).

    python3 tools/ios/make_package.py --device PREFIX --simulator PREFIX [--simulator PREFIX] --out dist/ios [--url https://HOST/PATH]

One --device (arm64) and one --simulator for each architecture (arm64, x86_64). Every prefix is from the same sources, built with
-DLNV_ENABLE_SVG=ON. In --out there are then

    Lunivect/                       the folder that goes next to an Xcode project (docs/guides/09-ios-app.md)
        Package.swift               products: Lunivect, LunivectLayout, LunivectAudio, ...
        Frameworks/*.xcframework    one for each part: a static library for devices and one for simulators, its headers and its module
        Sources/                    what a static library cannot carry: the privacy manifests, and which system frameworks to link
        LICENSE, THIRD_PARTY_NOTICES.txt
    and, with --url,
    release/Package.swift           the same, but the XCFrameworks are downloaded from there and compared with their SHA-256
    release/Sources/, release/*.xcframework.zip

Nothing is uploaded, and nothing is signed. It needs a Mac with Xcode (xcrun libtool, lipo, xcodebuild).
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import zipfile
from typing import NamedTuple

ROOT = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
MINIMUM = "15.0"


class Part(NamedTuple):
    """An optional part, as in the SDK for desktops (Lunivect::Layout and so on). A program has what its products have, and of that only
    what it uses."""
    name: str
    libraries: tuple        # as cmake installs them: lib<name>.a in lib/ or lib/lunivect-deps/
    headers: tuple          # below include/lunivect; the first part has all that the others do not have
    needs: tuple = ()       # other parts; all of them need the first one
    frameworks: tuple = ()  # of the system
    cplusplus: bool = False
    defines: tuple = ()     # what CMake defines for whoever links it, and its headers look at


PARTS = (
    Part("Lunivect",
         ("lunivect_core", "lunivect_image", "lunivect_animation", "lunivect_gpu", "lunivect_text", "lunivect_render2d", "lunivect_ui",
          "lunivect_platform", "lunivect_app", "lnv_freetype", "lnv_harfbuzz", "lnv_sheenbidi", "lnv_unibreak"),
         (), frameworks=("AVFoundation", "CoreFoundation", "CoreGraphics", "CoreText", "Foundation", "Metal", "QuartzCore",
                         "UIKit", "UniformTypeIdentifiers"), cplusplus=True),
    Part("LunivectLayout", ("lunivect_layout_syntax", "lunivect_layout"), ("layout.h",)),
    Part("LunivectAudio", ("lunivect_audio", "lunivect_audio_stretch"), ("audio.h",),
         frameworks=("AVFoundation", "AudioToolbox", "CoreAudio", "CoreFoundation", "Foundation"), cplusplus=True),
    Part("LunivectMedia", ("lunivect_media", "lnv_ogg", "lnv_opus", "lnv_vorbis", "lnv_dav1d"), ("media.h", "media_ui.h"),
         needs=("LunivectAudio",), frameworks=("AVFoundation", "AudioToolbox", "CoreFoundation", "CoreMedia", "CoreVideo", "Foundation", "Metal",
                                               "VideoToolbox")),
    Part("LunivectGame2D", ("lunivect_game2d",), ("game2d.h",), needs=("LunivectAudio",), defines=("LNV_HAS_AUDIO",)),
    Part("Lunivect3D", ("lunivect_render3d", "lunivect_scene3d", "lunivect_ext_viewport3d"), ("render3d.h", "scene3d.h", "ext/viewport3d.h")),
    Part("LunivectModelImport", ("lunivect_ext_model_import",), ("ext/model_import.h",), needs=("Lunivect3D",)),
    Part("LunivectSvg", ("lunivect_ext_svg",), ("ext/svg.h",)),
    Part("LunivectInspect", ("lunivect_inspect",), ("inspect.h",)),
)
# For other systems.
NOT_ON_IOS = ("gpu_d3d11.h", "gpu_d3d12.h", "gpu_gles3.h", "gpu_vulkan.h", "platform_android.h")
# Installed, but only for those who write a backend. (Nor are the .hlsli in it: they are for shaderc.py, on a computer.)
NOT_IN_THE_MODULE = ("backend/gpu.h",)


def fail(text):
    raise SystemExit(f"make_package.py: {text}")


def run(*args):
    try:
        return subprocess.run(args, check=True, text=True, stdout=subprocess.PIPE).stdout
    except (OSError, subprocess.CalledProcessError) as error:
        return fail(error)


def libraries_in(prefix):
    """{"lunivect_core": path, ...}: everything that is installed there."""
    out = {}
    for folder in (os.path.join(prefix, "lib"), os.path.join(prefix, "lib", "lunivect-deps")):
        if os.path.isdir(folder):
            for entry in os.scandir(folder):
                if entry.name.startswith("lib") and entry.name.endswith(".a"):
                    out[entry.name[3:-2]] = entry.path
    return out


def problems_of_libraries(found, prefix):
    """The table above and what is installed have to be the same: a library that nobody has put into a part would be missing silently."""
    wanted = {library for part in PARTS for library in part.libraries}
    return ([f"{prefix} has no lib{name}.a" for name in sorted(wanted - set(found))] +
            [f"{prefix}: lib{name}.a belongs to no part (PARTS in make_package.py)" for name in sorted(set(found) - wanted)])


def public_headers(include):
    """Below include/lunivect, with / between folders."""
    root = os.path.join(include, "lunivect")
    out = []
    for folder, _, files in os.walk(root):
        for file in files:
            path = os.path.relpath(os.path.join(folder, file), root).replace(os.sep, "/")
            if not path.startswith(NOT_ON_IOS):
                out.append(path)
    return sorted(out)


def headers_of(part, every):
    others = {header for other in PARTS for header in other.headers}
    if part is PARTS[0]:
        return [header for header in every if header not in others]
    missing = sorted(set(part.headers) - set(every))
    if missing:
        fail(f"{part.name}: there is no {', '.join(missing)}")
    return list(part.headers)


def problems_of_includes(include):
    """A header may include only what its part has, or a part that it needs: `import` of a part without the other would not compile."""
    every = public_headers(include)
    owner = {header: part for part in PARTS for header in headers_of(part, every)}
    out = []
    for header in every:
        with open(os.path.join(include, "lunivect", *header.split("/")), encoding="utf-8") as source:
            for other in re.findall(r'^\s*#\s*include\s+"lunivect/([^"]+)"', source.read(), re.MULTILINE):
                part, need = owner[header], owner.get(other)
                if need is None:
                    out.append(f"{header} includes {other}, which is not in the package")
                elif need not in (part, PARTS[0]) and need.name not in closure(part):
                    out.append(f"{header} ({part.name}) includes {other} ({need.name})")
    return out


def closure(part):
    """The names of all parts that it needs, itself first and the first part last."""
    by_name = {p.name: p for p in PARTS}
    out = []

    def add(name):
        if name not in out:
            out.append(name)
            for need in by_name[name].needs:
                add(need)
    add(part.name)
    if PARTS[0].name in out:
        out.remove(PARTS[0].name)
    return out + [PARTS[0].name]


def module_map(part, headers):
    """For the folder module_folder(part): two libraries with a module.modulemap at the same place cannot be in one Xcode project. `extern
    module` tells clang whose the headers of other parts are; without it they would be in this module once more."""
    by_name = {p.name: p for p in PARTS}
    lines = [f'extern module {name} "../{module_folder(by_name[name])}/module.modulemap"' for name in closure(part)[1:]]
    lines += [f"module {part.name} {{"] + (['    header "defines.h"'] if part.defines else [])
    at = "" if part is PARTS[0] else "../lunivect/"
    lines += [f'    header "{at}{header}"' for header in headers if header.endswith(".h") and header not in NOT_IN_THE_MODULE]
    return "\n".join([*lines, "    export *", "}", ""])


def module_folder(part):
    """Xcode looks only into the folder that is called like the module. For Lunivect that is lunivect/ with the headers: a disk of a Mac does
    not tell one from the other. (On one that does, the compiler has to look into every folder, and Xcode 26 forbids it for Swift.)"""
    return "lunivect" if part is PARTS[0] else part.name


def defines_header(part):
    """CMake tells its users what is there; nobody tells those of the module."""
    return "\n".join([f"/* Before the headers of the module {part.name}. Made by tools/ios/make_package.py.", " * SPDX-License-Identifier: MIT", " */",
                      *[f"#ifndef {name}\n#define {name} 1\n#endif" for name in part.defines], ""])


def stage_headers(part, include, out):
    """The folder that xcodebuild puts into the XCFramework."""
    headers = headers_of(part, public_headers(include))
    for header in headers:
        target = os.path.join(out, "lunivect", *header.split("/"))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        shutil.copyfile(os.path.join(include, "lunivect", *header.split("/")), target)
    folder = os.path.join(out, module_folder(part))
    os.makedirs(folder, exist_ok=True)
    if part is PARTS[0]:
        shutil.copyfile(os.path.join(include, "lunivect.h"), os.path.join(out, "lunivect.h"))
    if part.defines:
        with open(os.path.join(folder, "defines.h"), "w", encoding="utf-8", newline="\n") as target:
            target.write(defines_header(part))
    with open(os.path.join(folder, "module.modulemap"), "w", encoding="utf-8", newline="\n") as target:
        target.write(module_map(part, headers))


def manifest_of(part):
    return os.path.join(ROOT, "tools", "ios", "privacy", part.name + ".xcprivacy")


def has_support(part):
    return bool(part.frameworks or part.cplusplus or os.path.isfile(manifest_of(part)))


def write_support(part, out):
    folder = os.path.join(out, part.name + "Support")
    os.makedirs(os.path.join(folder, "include"))
    name = f"{part.name}Support"
    with open(os.path.join(folder, "include", name + ".h"), "w", encoding="utf-8", newline="\n") as target:
        target.write("/* Nothing: Swift packages want a header here. See Package.swift. */\n")
    with open(os.path.join(folder, name + ".c"), "w", encoding="utf-8", newline="\n") as target:
        target.write(f'#include "{name}.h"\n\n/* Swift packages want a source file. */\nextern const char {name}Version[];\n'
                     f'const char {name}Version[] = "{version()}";\n')
    if os.path.isfile(manifest_of(part)):
        shutil.copyfile(manifest_of(part), os.path.join(folder, "PrivacyInfo.xcprivacy"))


def version():
    with open(os.path.join(ROOT, "CMakeLists.txt"), encoding="utf-8") as source:
        found = re.search(r"project\(\s*[Ll]univect\s+VERSION\s+([0-9.]+)", source.read())
    return found.group(1) if found else fail("CMakeLists.txt tells no version")


def package_swift(places):
    """`places`: {"Lunivect": 'path: "..."' or 'url: "...", checksum: "..."', ...}"""
    products, targets = [], []
    for part in PARTS:
        used = [p for name in closure(part) for p in PARTS if p.name == name]
        names = [n for p in used for n in ([p.name, p.name + "Support"] if has_support(p) else [p.name])]
        products.append(f'        .library(name: "{part.name}", targets: [{", ".join(chr(34) + n + chr(34) for n in names)}]),')
        targets.append(f'        .binaryTarget(name: "{part.name}", {places[part.name]}),')
        if has_support(part):
            settings = [f'.linkedFramework("{framework}")' for framework in part.frameworks]
            settings += ['.linkedLibrary("c++")'] if part.cplusplus else []
            lines = [f'        .target(name: "{part.name}Support", dependencies: ["{part.name}"]']
            if os.path.isfile(manifest_of(part)):
                lines.append('                resources: [.copy("PrivacyInfo.xcprivacy")]')
            if settings:
                lines.append(f'                linkerSettings: [{", ".join(settings)}]')
            targets.append(",\n".join(lines) + "),")
    return "\n".join([
        "// swift-tools-version: 5.9",
        f"// Lunivect {version()} for iOS and iPadOS. Made by tools/ios/make_package.py: docs/guides/09-ios-app.md tells how to use it.",
        "// SPDX-License-Identifier: MIT",
        "import PackageDescription",
        "",
        "let package = Package(",
        '    name: "Lunivect",',
        f'    platforms: [.iOS("{MINIMUM}")],',
        "    products: [", *products, "    ],",
        "    targets: [", *targets, "    ]",
        ")", ""])


def zip_folder(folder, path):
    """The folder at the root of the archive, the same bytes for the same files; links stay links."""
    base = os.path.dirname(folder)
    with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as archive:
        for at, folders, files in os.walk(folder):
            folders.sort()
            for file in sorted(files):
                full = os.path.join(at, file)
                entry = zipfile.ZipInfo(os.path.relpath(full, base).replace(os.sep, "/"), (2020, 1, 1, 0, 0, 0))
                entry.compress_type = zipfile.ZIP_DEFLATED
                entry.create_system = 3
                entry.external_attr = 0o100644 << 16
                with open(full, "rb") as source:
                    archive.writestr(entry, source.read())
    with open(path, "rb") as source:
        return hashlib.sha256(source.read()).hexdigest()       # what `swift package compute-checksum` says too


def make_xcframework(part, prefixes, include, work, out):
    """`prefixes`: ({"lunivect_core": path, ...} of the device, [... of the simulators])."""
    device, simulators = prefixes
    headers = os.path.join(work, part.name, "Headers")
    os.makedirs(headers)
    stage_headers(part, include, headers)
    made = []
    for name, sets in (("device", [device]), ("simulator", simulators)):
        folder = os.path.join(work, part.name, name)
        os.makedirs(folder)
        library = os.path.join(folder, f"lib{part.name}.a")
        singles = []
        for index, found in enumerate(sets):
            single = os.path.join(folder, f"{index}.a")
            run("xcrun", "libtool", "-static", "-no_warning_for_no_symbols", "-o", single, *[found[library] for library in part.libraries])
            singles.append(single)
        run("xcrun", "lipo", "-create", *singles, "-output", library)
        made += ["-library", library, "-headers", headers]
    run("xcodebuild", "-create-xcframework", *made, "-output", os.path.join(out, part.name + ".xcframework"))


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--device", required=True)
    parser.add_argument("--simulator", required=True, action="append")
    parser.add_argument("--out", required=True)
    parser.add_argument("--url", help="where release/*.xcframework.zip will be")
    args = parser.parse_args(argv)
    if args.url is not None and not re.fullmatch(r"https://[^\s\"\\]+", args.url):
        fail("--url: https only, that is all that Swift packages take")
    if os.path.exists(args.out):
        fail(f"{args.out} is there already")

    prefixes = [args.device, *args.simulator]
    found = [libraries_in(prefix) for prefix in prefixes]
    include = os.path.join(args.device, "include")
    problems = [problem for prefix, libraries in zip(prefixes, found) for problem in problems_of_libraries(libraries, prefix)]
    problems += problems_of_includes(include)
    if problems:
        fail("\n  ".join(["", *problems]))

    package = os.path.join(args.out, "Lunivect")
    work = os.path.join(args.out, "work")
    frameworks = os.path.join(package, "Frameworks")
    os.makedirs(frameworks)
    for part in PARTS:
        make_xcframework(part, (found[0], found[1:]), include, work, frameworks)
        if has_support(part):
            write_support(part, os.path.join(package, "Sources"))
    for file in ("LICENSE", "THIRD_PARTY_NOTICES.txt"):
        shutil.copyfile(os.path.join(ROOT, file), os.path.join(package, file))
    with open(os.path.join(package, "Package.swift"), "w", encoding="utf-8", newline="\n") as target:
        target.write(package_swift({part.name: f'path: "Frameworks/{part.name}.xcframework"' for part in PARTS}))
    shutil.rmtree(work)                                        # made above, in a folder that was not there

    if args.url is not None:
        release = os.path.join(args.out, "release")
        os.makedirs(release)
        places = {}
        for part in PARTS:
            file = part.name + ".xcframework.zip"
            checksum = zip_folder(os.path.join(frameworks, part.name + ".xcframework"), os.path.join(release, file))
            places[part.name] = f'url: "{args.url.rstrip("/")}/{file}", checksum: "{checksum}"'
        shutil.copytree(os.path.join(package, "Sources"), os.path.join(release, "Sources"))
        with open(os.path.join(release, "Package.swift"), "w", encoding="utf-8", newline="\n") as target:
            target.write(package_swift(places))
    print(f"{package}: Lunivect {version()}, {len(PARTS)} parts")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
