#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of tools/ios/open_test.py: python tools/ios/test_open_test.py. There is no simulator in them."""
import os
import plistlib
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import open_test  # noqa: E402

GOOD = f"1.0  {open_test.OPENED}\n1.0  别的程序打开：{open_test.READ}\n"


class Opens(unittest.TestCase):
    def run_with(self, said, read=True):
        """`said`: what each opening writes into the report."""
        done = []
        with tempfile.TemporaryDirectory() as folder:
            report = os.path.join(folder, "report.txt")

            def open_url(url):
                done.append(url)
                with open(report, "a", encoding="utf-8") as file:
                    file.write(said[done.count(url) - 1])

            problems = open_test.opens("file", "u", read, lambda: done.append("close"), open_url, done.append, report, sleep=lambda seconds: None)
        return problems, done

    def test_both_arrive(self):
        self.assertEqual(self.run_with([GOOD, GOOD]), ([], ["close", "u", "file-cold", "u", "file-warm"]))

    def test_the_one_that_starts_it_is_lost(self):
        problems, _ = self.run_with(["", GOOD])
        self.assertEqual(problems, ["the file that starts the program has not arrived"])

    def test_the_one_that_comes_is_lost(self):
        problems, _ = self.run_with([GOOD, ""])
        self.assertEqual(problems, ["the file that comes to the program has not arrived"])

    def test_twice(self):
        problems, _ = self.run_with([GOOD + GOOD, GOOD])
        self.assertEqual(problems, ["the file that starts the program has arrived 2 times"])

    def test_it_cannot_be_read(self):
        said = f"1.0  {open_test.OPENED}\n"
        self.assertEqual(self.run_with([GOOD, said])[0], ["the file that comes to the program could not be read"])
        self.assertEqual(self.run_with([said, said], read=False)[0], [])


class Scheme(unittest.TestCase):
    def test_the_rest_stays(self):
        info = plistlib.loads(open_test.with_scheme(plistlib.dumps({"CFBundleName": "x"})))
        self.assertEqual(info["CFBundleName"], "x")
        self.assertEqual(info["CFBundleURLTypes"][0]["CFBundleURLSchemes"], [open_test.SCHEME])


if __name__ == "__main__":
    unittest.main()
