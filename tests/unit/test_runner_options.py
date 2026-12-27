#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The options of the test programs (lnv_test_runner.c): what is not understood runs nothing. Some of these programs open windows
or use the clipboard, so a wrong option must not start all of their tests.

    test_runner_options.py PROGRAM        (runner_probe_main.c)
"""
import subprocess
import sys
import unittest

PROGRAM = ""


def run(*args):
    p = subprocess.run([PROGRAM, *args], capture_output=True, encoding="utf-8", timeout=30)
    ran = [line[len("[ ok ] "):] for line in p.stdout.splitlines() if line.startswith("[ ok ] ")]
    return p.returncode, ran, p


class TestOptions(unittest.TestCase):
    def test_names(self):
        self.assertEqual(run()[:2], (0, ["a.one", "a.two", "b.one"]))
        self.assertEqual(run("a.")[:2], (0, ["a.one", "a.two"]))
        self.assertEqual(run("a.two", "b")[:2], (0, ["a.two", "b.one"]))
        self.assertEqual(run("c")[:2], (2, []))

    def test_filter(self):
        self.assertEqual(run("--filter", "a.")[:2], (0, ["a.one", "a.two"]))
        self.assertEqual(run("--filter", "a.one", "--filter", "b.")[:2], (0, ["a.one", "b.one"]))
        self.assertEqual(run("--filter=a.")[:2], (0, ["a.one", "a.two"]))

    def test_skip(self):
        self.assertEqual(run("a.", "--skip=a.o")[:2], (0, ["a.two"]))
        self.assertEqual(run("--skip=a.")[:2], (0, ["b.one"]))

    def test_list(self):
        code, ran, p = run("--list")
        self.assertEqual((code, ran, p.stdout.split()), (0, [], ["a.one", "a.two", "b.one"]))
        self.assertEqual(run("--list", "b.")[2].stdout.split(), ["b.one"])

    def test_help(self):
        for option in ("--help", "-h", "-?"):
            code, ran, p = run(option)
            self.assertEqual((code, ran), (0, []), option)
            self.assertIn("--list", p.stdout)
            self.assertEqual(run("a.", option)[:2], (0, []))

    def test_wrong(self):
        for args in (["--lst"], ["-v"], ["a.", "--verbose"], ["--skip"], ["--skip="], ["--skip", "a."], ["--"], ["--listen"]):
            code, ran, p = run(*args)
            self.assertEqual((code, ran), (2, []), args)
            self.assertIn("usage", p.stderr, args)

    def test_a_name_that_is_missing(self):
        """A variable of a script that is empty must not mean everything."""
        for args in (["--filter"], ["a.", "--filter"], ["--filter", ""], ["--filter="], [""], ["--filter", "--list"]):
            code, ran, p = run(*args)
            self.assertEqual((code, ran), (2, []), args)
            self.assertIn("usage", p.stderr, args)


if __name__ == "__main__":
    PROGRAM = sys.argv.pop(1)
    unittest.main()
