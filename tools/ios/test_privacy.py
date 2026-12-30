#!/usr/bin/env python3
"""Tests of tools/ios/privacy.py: python tools/ios/test_privacy.py. They run on every system: nm is not called.

SPDX-License-Identifier: MIT
"""
import os
import plistlib
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import privacy  # noqa: E402

LIBRARY = """
libLunivect.a(fs.c.o):
                 U _fstat
                 U _memcpy
libLunivect.a(files_ops.c.o):
                 U _lstat
                 U _statfs
libLunivect.a:time.c.o:
                 U _clock_gettime
"""


def manifest(*entries, **more):
    info = {"NSPrivacyTracking": False, "NSPrivacyTrackingDomains": [], "NSPrivacyCollectedDataTypes": [], "NSPrivacyAccessedAPITypes": [
        {"NSPrivacyAccessedAPIType": privacy.PREFIX + kind, "NSPrivacyAccessedAPITypeReasons": list(reasons)} for kind, reasons in entries]}
    info.update(more)
    return [("m", plistlib.dumps(info))]


class Used(unittest.TestCase):
    def test_a_library(self):
        used = privacy.categories(privacy.symbols_used(LIBRARY), set())
        self.assertEqual(used, {"FileTimestamp": ["fstat in fs.c.o", "lstat in files_ops.c.o"]})
        # The one that is left to the application counts everywhere else.
        used = privacy.categories(privacy.symbols_used(LIBRARY.replace("U _memcpy", "U _statfs")), set())
        self.assertEqual(used["DiskSpace"], ["statfs in fs.c.o"])

    def test_a_program(self):
        text = "                 U _stat$INODE64\n                 U _statfs\n_mach_absolute_time\n                 U _OBJC_CLASS_$_NSUserDefaults\n"
        used = privacy.categories(privacy.symbols_used(text), {"systemUptime"})
        self.assertEqual(used, {"FileTimestamp": ["stat"], "DiskSpace": ["statfs"], "SystemBootTime": ["mach_absolute_time", "systemUptime"],
                                "UserDefaults": ["OBJC_CLASS_$_NSUserDefaults"]})

    def test_names_that_only_look_alike(self):
        self.assertEqual(privacy.categories(privacy.symbols_used("U _lnv_fs_stat\nU _status\nU _NSUserDefaultsDidChangeNotification\n"), set()), {})
        self.assertEqual(privacy.selectors_used(b"\x00mySystemUptime\x00systemUptimeOf:\x00activeInputModesX\x00"), set())
        self.assertEqual(privacy.selectors_used(b"\x01\x00activeInputModes\x00count\x00systemUptime\x00"), {"activeInputModes", "systemUptime"})


class Manifests(unittest.TestCase):
    def test_the_same(self):
        said, problems = privacy.declared(manifest(("FileTimestamp", ["C617.1", "0A2A.1"])))
        self.assertEqual(problems, [])
        self.assertEqual(privacy.compare({"FileTimestamp": ["stat"]}, said), [])

    def test_too_little_and_too_much(self):
        said, _ = privacy.declared(manifest(("FileTimestamp", ["C617.1"])))
        self.assertEqual(privacy.compare({"SystemBootTime": ["mach_absolute_time in audio.c.o"]}, said),
                         ["SystemBootTime is used, and no manifest says so: mach_absolute_time in audio.c.o",
                          "a manifest has FileTimestamp, and nothing uses it"])

    def test_what_apple_does_not_know(self):
        self.assertIn("m: 35F9.1 is no reason for FileTimestamp", privacy.declared(manifest(("FileTimestamp", ["35F9.1"])))[1])
        self.assertIn("m: no reason for DiskSpace", privacy.declared(manifest(("DiskSpace", [])))[1])
        self.assertTrue(privacy.declared(manifest(("Files", ["C617.1"])))[1])
        self.assertTrue(privacy.declared([("m", b"not a list")])[1])
        self.assertTrue(privacy.declared([("m", plistlib.dumps({"NSPrivacyTracking": False}))])[1])

    def test_ours_can_be_read(self):
        folder = os.path.join(HERE, "privacy")
        for file in os.listdir(folder):
            with open(os.path.join(folder, file), "rb") as source:
                said, problems = privacy.declared([(file, source.read())])
            self.assertEqual(problems, [])
            self.assertEqual(len(said), 1)


if __name__ == "__main__":
    unittest.main()
