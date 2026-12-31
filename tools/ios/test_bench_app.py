#!/usr/bin/env python3
"""Tests of tools/ios/bench_app.py: python tools/ios/test_bench_app.py.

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
import bench_app  # noqa: E402

PLIST = os.path.join(HERE, "..", "..", "examples", "device-test", "Info.plist")


class Arguments(unittest.TestCase):
    def test_the_rest_stays_as_it_is(self):
        with tempfile.TemporaryDirectory() as folder, open(PLIST, "rb") as source:
            plist = source.read()
            before, after = os.path.join(folder, "a.ipa"), os.path.join(folder, "b.ipa")
            with zipfile.ZipFile(before, "w") as archive:
                program = zipfile.ZipInfo("Payload/device-test.app/device-test", (2020, 1, 1, 0, 0, 0))
                program.create_system, program.external_attr = 3, 0o100755 << 16
                archive.writestr(program, b"the program")
                archive.writestr("Payload/device-test.app/Info.plist", plist)
            bench_app.convert(before, after, "--scene table --seconds 2")
            with zipfile.ZipFile(after) as archive:
                self.assertEqual(archive.read(program.filename), b"the program")
                self.assertEqual(archive.getinfo(program.filename).external_attr, 0o100755 << 16)
                info = plistlib.loads(archive.read("Payload/device-test.app/Info.plist"))
            self.assertEqual(info.pop("LNVBench"), "--scene table --seconds 2")
            self.assertEqual(info, plistlib.loads(plist))
            with self.assertRaises(FileExistsError):
                bench_app.convert(before, after, "--effects")

    def test_only_this_application_and_only_arguments(self):
        with open(PLIST, "rb") as source:
            plist = source.read()
        for wrong in ("", "a" * 121, "--scene\n", "--scene 表格"):
            with self.assertRaises(ValueError):
                bench_app.with_bench(plist, wrong)
        with self.assertRaises(ValueError):
            bench_app.with_bench(plistlib.dumps({"CFBundleIdentifier": "com.example.other"}), "--effects")


if __name__ == "__main__":
    unittest.main()
