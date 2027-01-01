#!/usr/bin/env python3
"""Tests of tools/ios/device_test.py: python tools/ios/test_device_test.py. They run on every system: there is no simulator in them.

SPDX-License-Identifier: MIT
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import device_test  # noqa: E402

PROGRAM = os.path.join(HERE, "..", "..", "examples", "device-test", "main.c")
REPORT = os.path.join(HERE, "..", "..", "examples", "device-test", "report.c")
PAGES = os.path.join(HERE, "..", "..", "examples", "device-test", "pages.c")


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
        folder, seen = os.path.dirname(PROGRAM), set()
        for name in sorted(os.listdir(folder)):             # the steps of the other pages say it to main.c
            if name.endswith(".c"):
                with open(os.path.join(folder, name), encoding="utf-8") as source:
                    seen |= set(re.findall(r'\bshot = "([^"]+)"', source.read()))
        self.assertGreater(len(seen), 3)
        for name in seen:                                   # the program waits for ever for an answer to one that nobody understands
            self.assertEqual(device_test.parse(f"DEVICE-TEST shot {name}"), ("shot", name))

    def test_away_begins_when_the_program_is_gone(self):
        with open(REPORT, encoding="utf-8") as source:
            self.assertIn(f'"{device_test.GONE}"', source.read())
        with tempfile.TemporaryDirectory() as folder:
            report = os.path.join(folder, "report.txt")
            self.assertEqual(device_test.times_gone(report), 0)
            with open(report, "w", encoding="utf-8") as file:
                file.write(f"   1.000  {device_test.GONE}\n   2.000  @前台\n   3.000  离开\n")
            slept = []

            def slow(seconds):
                slept.append(seconds)
                if len(slept) == 34:   # 17 s, as the machine that this is for
                    with open(report, "a", encoding="utf-8") as file:
                        file.write(f"  20.000  {device_test.GONE}\n")

            self.assertTrue(device_test.wait_until_gone(report, 1, sleep=slow))
            self.assertEqual(len(slept), 34)
            self.assertFalse(device_test.wait_until_gone(report, 2, 3, sleep=slept.append))
            self.assertEqual(len(slept), 40)

    def test_a_simulator_that_does_not_answer(self):
        python = (sys.executable, "-c")
        self.assertEqual(device_test.simctl("print('launched')", command=python), "launched")
        self.assertEqual(device_test.simctl("import time; time.sleep(30)", check=False, command=python, seconds=0.2), "")
        with self.assertRaises(subprocess.TimeoutExpired):
            device_test.simctl("import time; time.sleep(30)", command=python, seconds=0.2)

    def test_opened_again_it_has_to_be_seen(self):
        with open(PROGRAM, encoding="utf-8") as source:
            self.assertIn(device_test.DARK, source.read())
        with open(PAGES, encoding="utf-8") as source:
            self.assertIn(device_test.SEEN, source.read())
        with tempfile.TemporaryDirectory() as folder:
            report = os.path.join(folder, "report.txt")
            self.assertEqual(device_test.times_seen(report), (0, 0))
            says = []

            def launch():
                with open(report, "a", encoding="utf-8") as file:
                    file.write(f"   0.100  {says.pop(0)}\n")

            def run(*lines):
                says[:] = lines
                slept.clear()
                return device_test.open_again(launch, lambda: device_test.times_seen(report), len(lines), 10, slept.append)

            slept = []
            seen, dark = f"启动：{device_test.SEEN}第 2 帧", f"可以操作 3 秒了，{device_test.DARK}"
            self.assertEqual(run(seen, seen, seen), [])
            self.assertEqual(slept, [4, 4, 4])
            self.assertEqual(run(seen, dark, seen), ["opened again, time 2: the display has used nothing for three seconds"])
            self.assertEqual(run("打不开"), ["opened again, time 1: nothing has been seen in 10 seconds"])
            self.assertEqual(len(slept), 21)
            self.assertEqual(device_test.times_seen(report), (5, 1))


if __name__ == "__main__":
    unittest.main()
