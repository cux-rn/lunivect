#!/usr/bin/env python3
"""Tests of tools/macos/mac_test.py: python tools/macos/test_mac_test.py. They run on every system: no program is opened in them.

SPDX-License-Identifier: MIT
"""
import os
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import mac_test  # noqa: E402

PROGRAM = os.path.join(HERE, "..", "..", "examples", "device-test")


class Private(unittest.TestCase):
    def test_names(self):
        names = ["bobby", "Bobbys-Mac.local", "Bobbys-Mac", "/Users/bobby", "ab"]
        self.assertEqual(mac_test.private("  1.0  自检结束：0 处不对 ab", names), [])
        self.assertEqual(len(mac_test.private("opened by BOBBY", names)), 1)
        self.assertEqual(len(mac_test.private("cannot open /Users/someone/x", names)), 1)
        self.assertEqual(len(mac_test.private("cannot open /Users/bobby/x", names)), 3)

    def test_here(self):
        self.assertTrue(all(mac_test.names_here()))


class Waiting(unittest.TestCase):
    def test_wait(self):
        times = []
        self.assertTrue(mac_test.wait_for(lambda: len(times) == 3, 5, times.append))
        self.assertFalse(mac_test.wait_for(lambda: False, 1, times.append))


class Program(unittest.TestCase):
    """What this script looks for is what the program says, and where it writes."""
    def test_words(self):
        with open(os.path.join(PROGRAM, "main.c"), encoding="utf-8") as source:
            main = source.read()
        self.assertIn(f'"{mac_test.CHECKED}', main)
        self.assertIn(f'"{mac_test.BEGINS}', main)
        with open(os.path.join(PROGRAM, "device_macos.m"), encoding="utf-8") as source:
            self.assertIn(f'@"{os.path.basename(mac_test.FOLDER)}"', source.read())
        with open(os.path.join(PROGRAM, "report.h"), encoding="utf-8") as source:
            self.assertIn(f'"{mac_test.REPORT}"', source.read())


if __name__ == "__main__":
    unittest.main(verbosity=2)
