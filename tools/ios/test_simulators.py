#!/usr/bin/env python3
"""Tests of tools/ios/simulators.py that need neither a Mac nor a simulator.

SPDX-License-Identifier: MIT
"""
import os
import sys
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import simulators  # noqa: E402

RUNTIME = "com.apple.CoreSimulator.SimRuntime."


def device(name, available=True):
    return {"name": name, "udid": name.replace(" ", "-"), "isAvailable": available, "state": "Shutdown"}


LISTING = {"devices": {
    RUNTIME + "iOS-18-6": [device("iPhone 16 Pro Max"), device("iPad Pro 13-inch (M4)")],
    RUNTIME + "iOS-26-1": [device("iPhone 17"), device("iPhone 17 Pro"), device("iPhone 16e"), device("iPhone 17 Pro Max", False),
                           device("iPad (A16)"), device("iPad Pro 13-inch (M5)"), device("iPad Pro 11-inch (M5)")],
    RUNTIME + "tvOS-26-1": [device("iPhone 99 Pro Max")],
}}


class SimulatorsTest(unittest.TestCase):
    def test_versions_are_compared_as_numbers(self):
        self.assertEqual(simulators.version(RUNTIME + "iOS-26-1"), (26, 1))
        self.assertGreater(simulators.version(RUNTIME + "iOS-18-10"), simulators.version(RUNTIME + "iOS-18-6"))
        self.assertEqual(simulators.version(RUNTIME + "watchOS-26-1"), ())

    def test_the_newest_system_comes_first(self):
        self.assertEqual(simulators.choose(LISTING, "iphone")["name"], "iPhone 17 Pro")
        self.assertEqual(simulators.choose(LISTING, "ipad")["name"], "iPad Pro 13-inch (M5)")

    def test_none(self):
        self.assertIsNone(simulators.choose({"devices": {}}, "iphone"))
        self.assertIsNone(simulators.choose({"devices": {RUNTIME + "iOS-26-1": [device("iPhone 17", False)]}}, "iphone"))

    def test_boot_starts_it_and_says_which(self):
        calls = []
        with mock.patch.object(simulators, "simctl", side_effect=lambda *args, capture=False: calls.append(args) or
                               simulators.json.dumps(LISTING)), mock.patch("builtins.print") as out:
            self.assertEqual(simulators.main(["boot", "iphone"]), 0)
        self.assertEqual([c[0] for c in calls], ["list", "boot", "bootstatus"])
        self.assertIn(mock.call("LNV_IOS_SIMULATOR=iPhone-17-Pro"), out.mock_calls)

    def test_wrong_arguments(self):
        with mock.patch.object(simulators.sys, "stderr"):
            for argv in ([], ["boot"], ["boot", "watch"], ["erase", "iphone"]):
                self.assertEqual(simulators.main(argv), 2)


if __name__ == "__main__":
    unittest.main()
