#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of tools/ios/update_test.py: python tools/ios/test_update_test.py. There is no simulator in them."""
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import device_test  # noqa: E402
import update_test  # noqa: E402


class Updates(unittest.TestCase):
    def run_with(self, starts):
        """`starts`: what each start writes into the report."""
        done = []
        with tempfile.TemporaryDirectory() as folder:
            report = os.path.join(folder, "report.txt")

            def launch():
                done.append("launch")
                with open(report, "a", encoding="utf-8") as file:
                    file.write(starts[done.count("launch") - 1])

            problem = update_test.update(lambda app: done.append(app), launch, lambda: done.append("leave"), lambda: done.append("close"),
                                         lambda: report, "old", "new", sleep=lambda seconds: None)
        return problem, done

    def test_the_new_one_is_seen(self):
        problem, done = self.run_with([f"{update_test.PLAIN}5 秒\n", f"0.4  {device_test.SEEN}第 2 帧\n"])
        self.assertEqual((problem, done), ("", ["old", "launch", "leave", "close", "new", "launch"]))

    def test_the_old_one_is_there_again(self):
        problem, _ = self.run_with([f"{update_test.PLAIN}5 秒\n", f"{update_test.PLAIN}5 秒\n"])
        self.assertIn("there again", problem)

    def test_a_black_window(self):
        problem, _ = self.run_with([f"{update_test.PLAIN}5 秒\n", "可以操作了\n"])
        self.assertTrue(problem and "again" not in problem)

    def test_the_old_one_does_not_run(self):
        problem, done = self.run_with(["", ""])
        self.assertIn("before the update", problem)
        self.assertNotIn("new", done)


if __name__ == "__main__":
    unittest.main()
