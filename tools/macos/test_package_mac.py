#!/usr/bin/env python3
"""Tests of tools/macos/package_mac.py: python tools/macos/test_package_mac.py. They run on every system: nothing of Apple's is called.

SPDX-License-Identifier: MIT
"""
import os
import plistlib
import sys
import tempfile
import unittest
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import package_mac  # noqa: E402

DEVICE_TEST = os.path.join(HERE, "..", "..", "examples", "device-test")
BOTH = [("MACOS", "12.0"), ("MACOS", "12.0")]
LIBS = ["/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit", "/usr/lib/libobjc.A.dylib"]


def info():
    with open(os.path.join(DEVICE_TEST, "Info-macos.plist"), "rb") as source:
        return plistlib.load(source)


class Plist(unittest.TestCase):
    def test_ours(self):
        self.assertEqual(package_mac.problems_of_plist(info()), [])

    def test_wrong(self):
        broken = info()
        del broken["NSHighResolutionCapable"]
        broken["NSMicrophoneUsageDescription"] = "x"
        broken["UILaunchScreen"] = {}
        self.assertEqual(len(package_mac.problems_of_plist(broken)), 4)


class Program(unittest.TestCase):
    def test_good(self):
        self.assertEqual(package_mac.problems_of_program(info(), BOTH, ["x86_64", "arm64"], LIBS), [])
        self.assertEqual(package_mac.problems_of_program(info(), BOTH[:1], ["arm64"], LIBS), [])

    def test_wrong(self):
        for versions, archs, libs in (([("IOS", "12.0")], ["arm64"], LIBS), ([("MACOS", "26.0")], ["arm64"], LIBS), ([], ["arm64"], LIBS),
                                      (BOTH[:1], ["x86_64"], LIBS), (BOTH[:1], ["x86_64", "arm64"], LIBS),
                                      (BOTH[:1], ["arm64"], LIBS + ["/opt/homebrew/lib/libSDL3.dylib"])):
            self.assertNotEqual(package_mac.problems_of_program(info(), versions, archs, libs), [], (versions, archs, libs))


class Archive(unittest.TestCase):
    def test_files(self):
        good = ["Info.plist", "MacOS/device-test", "_CodeSignature/CodeResources"]
        self.assertEqual(package_mac.problems_of_files(good, "device-test", 1000), [])
        self.assertEqual(len(package_mac.problems_of_files(good[1:] + ["Resources/x"], "device-test", 1 << 40)), 3)

    def test_zip(self):
        with tempfile.TemporaryDirectory() as folder:
            app = os.path.join(folder, "Lunivect Test.app")
            for name, data in (("Info.plist", b"1"), ("MacOS/device-test", b"2"), ("_CodeSignature/CodeResources", b"3")):
                path = os.path.join(app, "Contents", *name.split("/"))
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as target:
                    target.write(data)
            self.assertEqual(package_mac.files_only(app), ["Info.plist", "MacOS/device-test", "_CodeSignature/CodeResources"])
            out = os.path.join(folder, "mac.zip")
            package_mac.write_zip(app, os.path.join(DEVICE_TEST, "mac-sheet.txt"), out)
            with zipfile.ZipFile(out) as archive:
                self.assertEqual(sorted(archive.namelist()), ["mac/Lunivect Test.app/Contents/Info.plist", "mac/Lunivect Test.app/Contents/MacOS/device-test",
                                                              "mac/Lunivect Test.app/Contents/_CodeSignature/CodeResources", "mac/" + package_mac.SHEET])
                self.assertEqual(archive.getinfo("mac/Lunivect Test.app/Contents/MacOS/device-test").external_attr >> 16, 0o100755)
                self.assertEqual(archive.getinfo("mac/Lunivect Test.app/Contents/Info.plist").external_attr >> 16, 0o100644)
                sheet = archive.read("mac/" + package_mac.SHEET)
                self.assertTrue(sheet.startswith(b"\xef\xbb\xbf") and "仍要打开".encode() in sheet and b"\r" not in sheet)


class Sheet(unittest.TestCase):
    def test_says_what_the_program_says(self):
        """The words that somebody looks for are there."""
        with open(os.path.join(DEVICE_TEST, "mac-sheet.txt"), encoding="utf-8") as source:
            sheet = source.read()
        with open(os.path.join(DEVICE_TEST, "device-test.lnvl"), encoding="utf-8") as source:
            layout = source.read()
        with open(os.path.join(DEVICE_TEST, "main.c"), encoding="utf-8") as source:
            program = source.read()
        for word in ("用手做", "导出结果", "不对"):
            self.assertIn(word, sheet)
            self.assertIn(word, layout)
        self.assertIn("请先别动鼠标键盘", sheet)
        self.assertIn("请先别动鼠标键盘", program)
        self.assertIn(info()["CFBundleName"], sheet)
        self.assertEqual(layout.count('text = bind "desk.t'), 12)
        self.assertIn("十二件事", sheet)


if __name__ == "__main__":
    unittest.main(verbosity=2)
