#!/usr/bin/env python3
"""Tests of tools/ios/make_package.py: python tools/ios/test_make_package.py. They run on every system: nothing of Apple's is called.

SPDX-License-Identifier: MIT
"""
import hashlib
import os
import re
import sys
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import make_package as mp  # noqa: E402

INCLUDE = os.path.join(mp.ROOT, "include")


def part(name):
    return next(p for p in mp.PARTS if p.name == name)


class Parts(unittest.TestCase):
    def test_every_header_is_in_one_part_and_includes_only_what_is_there(self):
        every = mp.public_headers(INCLUDE)
        owned = [header for p in mp.PARTS for header in mp.headers_of(p, every)]
        self.assertEqual(sorted(owned), every)
        self.assertIn("app.h", mp.headers_of(part("Lunivect"), every))
        self.assertNotIn("media.h", mp.headers_of(part("Lunivect"), every))
        self.assertNotIn("gpu_d3d12.h", every)
        self.assertEqual(mp.problems_of_includes(INCLUDE), [])

    def test_a_header_of_another_part(self):
        with tempfile.TemporaryDirectory() as folder:
            for p in mp.PARTS:
                for header in p.headers or ("app.h",):
                    path = os.path.join(folder, "lunivect", *header.split("/"))
                    os.makedirs(os.path.dirname(path), exist_ok=True)
                    with open(path, "w", encoding="utf-8") as target:
                        target.write('#  include "lunivect/media.h"\n' if header in ("app.h", "media_ui.h") else "")
            self.assertEqual(mp.problems_of_includes(folder), ["app.h (Lunivect) includes media.h (LunivectMedia)"])

    def test_every_library_is_in_one_part(self):
        names = [library for p in mp.PARTS for library in p.libraries]
        self.assertEqual(len(names), len(set(names)))
        found = dict.fromkeys(names, "")
        self.assertEqual(mp.problems_of_libraries(found, "p"), [])
        del found["lunivect_ui"]
        found["lunivect_new"] = ""
        self.assertEqual(mp.problems_of_libraries(found, "p"),
                         ["p has no liblunivect_ui.a", "p: liblunivect_new.a belongs to no part (PARTS in make_package.py)"])

    def test_the_libraries_are_those_of_the_build(self):
        """What CMake installs, read from its files: a module that is new there is not forgotten here."""
        installed = set()
        for folder in ("src", "third_party"):
            for at, _, files in os.walk(os.path.join(mp.ROOT, folder)):
                if "CMakeLists.txt" in files and (folder == "src" or at == os.path.join(mp.ROOT, folder)):
                    with open(os.path.join(at, "CMakeLists.txt"), encoding="utf-8") as source:
                        for targets in re.findall(r"install\(TARGETS\s+([^)]*?)\s+EXPORT\s+LunivectTargets", source.read()):
                            installed |= set(targets.split())
        others = {"lnv_agdk", "lnv_d3d12ma", "lnv_vma", "lnv_volk", "lnv_vulkan_headers", "lunivect_android_entry"}     # not on iOS
        self.assertEqual({name for name in installed - others if not name.startswith("SDL3")},
                         {library for p in mp.PARTS for library in p.libraries})

    def test_what_a_part_needs(self):
        self.assertEqual(mp.closure(part("Lunivect")), ["Lunivect"])
        self.assertEqual(mp.closure(part("LunivectMedia")), ["LunivectMedia", "LunivectAudio", "Lunivect"])
        self.assertEqual(mp.closure(part("LunivectModelImport")), ["LunivectModelImport", "Lunivect3D", "Lunivect"])


class Guide(unittest.TestCase):
    def test_the_guide_shows_the_examples(self):
        with open(os.path.join(mp.ROOT, "docs", "guides", "09-ios-app.md"), encoding="utf-8") as file:
            guide = file.read()
        for path, language, first in (("HelloC/main.c", "c", '#include "lunivect/app.h"'), ("HelloSwift/main.swift", "swift", "import Foundation")):
            with open(os.path.join(mp.ROOT, "examples", "ios-app", *path.split("/")), encoding="utf-8") as file:
                code = file.read()
            self.assertIn(f"```{language}\n{code[code.index(first):].rstrip()}\n```", guide, path)

    def test_the_guide_names_the_parts_and_the_reasons(self):
        with open(os.path.join(mp.ROOT, "docs", "guides", "09-ios-app.md"), encoding="utf-8") as file:
            guide = file.read()
        for part in mp.PARTS:
            self.assertIn(f"| `{part.name}` |", guide)
            for framework in part.frameworks:
                self.assertIn(f"`{framework}`", guide)
            manifest = os.path.join(mp.ROOT, "tools", "ios", "privacy", part.name + ".xcprivacy")
            if os.path.exists(manifest):
                with open(manifest, encoding="utf-8") as file:
                    for reason in re.findall(r"<string>([0-9A-F]{4}\.[0-9])</string>", file.read()):
                        self.assertIn(f"`{reason}`", guide)


class Files(unittest.TestCase):
    def test_headers_and_modules(self):
        with tempfile.TemporaryDirectory() as folder:
            for name in ("Lunivect", "LunivectGame2D"):
                mp.stage_headers(part(name), INCLUDE, os.path.join(folder, name))
            first, second = os.path.join(folder, "Lunivect"), os.path.join(folder, "LunivectGame2D")
            self.assertTrue(os.path.isfile(os.path.join(first, "lunivect.h")))
            self.assertTrue(os.path.isfile(os.path.join(first, "lunivect", "core", "base.h")))
            self.assertEqual(sorted(os.listdir(second)), ["LunivectGame2D", "lunivect"])
            self.assertEqual(os.listdir(os.path.join(second, "lunivect")), ["game2d.h"])
            for name, root in (("Lunivect", first), ("LunivectGame2D", second)):    # Xcode looks nowhere else
                folders = [entry for entry in os.listdir(root) if entry.lower() == name.lower()]
                self.assertEqual(len(folders), 1)
                self.assertIn("module.modulemap", os.listdir(os.path.join(root, folders[0])))
            with open(os.path.join(first, "lunivect", "module.modulemap"), encoding="utf-8") as source:
                text = source.read()
            self.assertTrue(text.startswith('module Lunivect {\n    header "'))
            for header in re.findall(r'header "([^"]+)"', text):
                self.assertTrue(os.path.isfile(os.path.join(first, "lunivect", *header.split("/"))), header)
            self.assertNotIn("backend/gpu.h", text)
            self.assertNotIn("hlsli", text)
            with open(os.path.join(second, "LunivectGame2D", "module.modulemap"), encoding="utf-8") as source:
                self.assertEqual(source.read(), 'extern module LunivectAudio "../LunivectAudio/module.modulemap"\n'
                                 'extern module Lunivect "../lunivect/module.modulemap"\n'
                                 'module LunivectGame2D {\n    header "defines.h"\n    header "../lunivect/game2d.h"\n    export *\n}\n')
            with open(os.path.join(second, "LunivectGame2D", "defines.h"), encoding="utf-8") as source:
                self.assertIn("#define LNV_HAS_AUDIO 1\n", source.read())
            # Both in the include folder of one Xcode project: no file twice.
            files = [os.path.relpath(os.path.join(at, file), root).lower() for root in (first, second)
                     for at, _, names in os.walk(root) for file in names]
            self.assertEqual(len(files), len(set(files)))

    def test_package_swift(self):
        text = mp.package_swift({p.name: f'path: "Frameworks/{p.name}.xcframework"' for p in mp.PARTS})
        self.assertIn('.binaryTarget(name: "LunivectMedia", path: "Frameworks/LunivectMedia.xcframework")', text)
        self.assertIn('.library(name: "LunivectMedia", targets: ["LunivectMedia", "LunivectMediaSupport", "LunivectAudio", '
                      '"LunivectAudioSupport", "Lunivect", "LunivectSupport"])', text)
        self.assertIn('.library(name: "LunivectSvg", targets: ["LunivectSvg", "Lunivect", "LunivectSupport"])', text)
        self.assertIn('.linkedFramework("VideoToolbox")', text)
        targets = set(re.findall(r'\.(?:binaryTarget|target)\(name: "([^"]+)"', text))
        used = {name for line in re.findall(r"targets: \[(.*?)\]\)", text) for name in re.findall(r'"([^"]+)"', line)}
        self.assertEqual(targets, used)
        self.assertEqual(text.count("("), text.count(")"))
        self.assertEqual(text.count("["), text.count("]"))

    def test_support_has_the_manifest(self):
        with tempfile.TemporaryDirectory() as folder:
            mp.write_support(part("LunivectAudio"), folder)
            self.assertTrue(os.path.isfile(os.path.join(folder, "LunivectAudioSupport", "PrivacyInfo.xcprivacy")))
            self.assertTrue(os.path.isfile(os.path.join(folder, "LunivectAudioSupport", "include", "LunivectAudioSupport.h")))
        for file in os.listdir(os.path.join(HERE, "privacy")):
            self.assertIn(os.path.splitext(file)[0], {p.name for p in mp.PARTS})

    def test_zip(self):
        with tempfile.TemporaryDirectory() as folder:
            os.makedirs(os.path.join(folder, "A.xcframework", "ios-arm64"))
            with open(os.path.join(folder, "A.xcframework", "ios-arm64", "libA.a"), "wb") as target:
                target.write(b"!<arch>\n")
            one, two = os.path.join(folder, "1.zip"), os.path.join(folder, "2.zip")
            checksum = mp.zip_folder(os.path.join(folder, "A.xcframework"), one)
            os.utime(os.path.join(folder, "A.xcframework", "ios-arm64", "libA.a"), (1, 1))
            self.assertEqual(checksum, mp.zip_folder(os.path.join(folder, "A.xcframework"), two))
            with zipfile.ZipFile(one) as archive:
                self.assertEqual(archive.namelist(), ["A.xcframework/ios-arm64/libA.a"])
            with open(one, "rb") as source:
                self.assertEqual(hashlib.sha256(source.read()).hexdigest(), checksum)

    def test_only_https(self):
        for url in ("http://example.com/x", "https://example.com/a b", 'https://example.com/"'):
            with self.assertRaises(SystemExit):
                mp.main(["--device", "a", "--simulator", "b", "--out", "c", "--url", url])


if __name__ == "__main__":
    unittest.main()
