#!/usr/bin/env python3
"""Tests of tools/ios/device_test.py: python tools/ios/test_device_test.py. They run on every system: there is no simulator in them.

SPDX-License-Identifier: MIT
"""
import os
import re
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import device_test  # noqa: E402

PROGRAM = os.path.join(HERE, "..", "..", "examples", "device-test", "main.c")


class Said(unittest.TestCase):
    def test_lines(self):
        self.assertEqual(device_test.parse("DEVICE-TEST shot draw\r\n"), ("shot", "draw"))
        self.assertEqual(device_test.parse("2026-12-30 device-test[7:8] DEVICE-TEST done 0 problems"), ("done", "0 problems"))
        self.assertEqual(device_test.parse("DEVICE-TEST problem 双指放大\n"), ("problem", "双指放大"))
        self.assertIsNone(device_test.parse("org.lunivect.devicetest: 4711"))
        self.assertIsNone(device_test.parse("DEVICE-TEST shot ../../x"))

    def test_verdict(self):
        good = [("shot", "device"), ("done", "0 problems")]
        self.assertEqual(device_test.verdict(good), [])
        self.assertEqual(len(device_test.verdict(good + [("problem", "x")])), 1)
        self.assertEqual(len(device_test.verdict(good[:1])), 1)
        self.assertEqual(len(device_test.verdict([])), 2)
        # Alone: it takes no pictures, and waits for nobody.
        self.assertEqual(device_test.verdict(good[1:], False), [])
        self.assertEqual(len(device_test.verdict(good, False)), 1)
        self.assertEqual(len(device_test.verdict([("away", "now")] + good[1:], False)), 1)

    def test_what_the_program_says_is_understood(self):
        with open(PROGRAM, encoding="utf-8") as source:
            text = source.read()
        self.assertIn('"DEVICE-TEST %s %s\\n"', text)
        for name in re.findall(r'dt_shot\("([^"]+)"\)', text):
            self.assertEqual(device_test.parse(f"DEVICE-TEST shot {name}"), ("shot", name))
        for what in re.findall(r'dt_say\("([^"]+)"', text):
            self.assertIsNotNone(device_test.parse(f"DEVICE-TEST {what} name"), what)


if __name__ == "__main__":
    unittest.main()
