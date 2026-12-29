#!/usr/bin/env python3
"""Tests of tools/ios/package_app.py: python tools/ios/test_package_app.py. They run on every system: nothing of Apple's is called.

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
import package_app  # noqa: E402

PLIST = os.path.join(HERE, "..", "..", "examples", "device-test", "Info.plist")
VTOOL = """build/device-test:
Load command 9
      cmd LC_BUILD_VERSION
  cmdsize 32
 platform IOS
    minos 15.0
      sdk 26.1
   ntools 1
     tool LD
  version 1230.1
"""
OTOOL = """build/device-test:
\t/System/Library/Frameworks/UIKit.framework/UIKit (compatibility version 1.0.0, current version 9126.2.4)
\t/usr/lib/libobjc.A.dylib (compatibility version 1.0.0, current version 228.0.0)
"""


def info():
    with open(PLIST, "rb") as source:
        return plistlib.load(source)


class Output(unittest.TestCase):
    def test_vtool(self):
        self.assertEqual(package_app.build_versions(VTOOL), [("IOS", "15.0")])
        self.assertEqual(package_app.build_versions(""), [])

    def test_otool(self):
        self.assertEqual(package_app.libraries(OTOOL), ["/System/Library/Frameworks/UIKit.framework/UIKit", "/usr/lib/libobjc.A.dylib"])


class Problems(unittest.TestCase):
    def program(self, versions=(("IOS", "15.0"),), archs=("arm64",), libs=("/usr/lib/libc++.1.dylib",)):
        return package_app.problems_of_program(info(), list(versions), list(archs), list(libs))

    def test_good(self):
        self.assertEqual(package_app.problems_of_plist(info()), [])
        self.assertEqual(self.program(), [])
        self.assertEqual(package_app.problems_of_files(["Info.plist", "_CodeSignature/CodeResources", "device-test"], "device-test", 1000), [])

    def test_the_only_name_that_is_registered(self):
        self.assertEqual(info()["CFBundleIdentifier"], "org.lunivect.devicetest")
        self.assertEqual(info()["CFBundleDisplayName"], "Lunivect Test")

    def test_plist(self):
        for key in package_app.NEEDED_KEYS:
            broken = info()
            del broken[key]
            self.assertTrue(package_app.problems_of_plist(broken), key)
        asks = dict(info(), NSCameraUsageDescription="to see")
        self.assertEqual(len(package_app.problems_of_plist(asks)), 1)
        self.assertEqual(len(package_app.problems_of_plist(dict(info(), UIDeviceFamily=[1]))), 1)
        self.assertEqual(len(package_app.problems_of_plist(dict(info(), UISupportedInterfaceOrientations=["UIInterfaceOrientationPortrait"]))), 1)

    def test_program(self):
        self.assertEqual(len(self.program(versions=(("MACOS", "15.0"),))), 1)
        self.assertEqual(len(self.program(versions=(("IOS", "17.0"),))), 1)
        self.assertEqual(len(self.program(versions=())), 1)
        self.assertEqual(len(self.program(archs=("arm64", "x86_64"))), 1)
        self.assertEqual(len(self.program(libs=("@rpath/libSDL3.dylib", "/opt/homebrew/lib/libz.dylib"))), 2)

    def test_files(self):
        good = ["Info.plist", "_CodeSignature/CodeResources", "device-test"]
        self.assertEqual(len(package_app.problems_of_files(good + ["notes.txt"], "device-test", 1)), 1)
        self.assertEqual(len(package_app.problems_of_files(good[:2], "device-test", 1)), 1)
        self.assertEqual(len(package_app.problems_of_files(good, "device-test", package_app.MAX_BYTES + 1)), 1)


class Archive(unittest.TestCase):
    def test_ipa(self):
        with tempfile.TemporaryDirectory() as folder:
            app = os.path.join(folder, "device-test.app")
            os.makedirs(os.path.join(app, "_CodeSignature"))
            for name in ("device-test", "Info.plist", "_CodeSignature/CodeResources"):
                with open(os.path.join(app, *name.split("/")), "wb") as target:
                    target.write(name.encode())
            self.assertEqual(package_app.files_in(app), ["Info.plist", "_CodeSignature/CodeResources", "device-test"])
            first, second = os.path.join(folder, "a.ipa"), os.path.join(folder, "b.ipa")
            package_app.write_ipa(app, first)
            package_app.write_ipa(app, second)
            with open(first, "rb") as a, open(second, "rb") as b:
                self.assertEqual(a.read(), b.read())
            with zipfile.ZipFile(first) as archive:
                self.assertEqual(archive.read("Payload/device-test.app/device-test"), b"device-test")
                self.assertEqual(archive.getinfo("Payload/device-test.app/device-test").external_attr >> 16, 0o100755)
                self.assertEqual(archive.getinfo("Payload/device-test.app/Info.plist").external_attr >> 16, 0o100644)
                self.assertEqual(len(archive.namelist()), 3)


if __name__ == "__main__":
    unittest.main()
