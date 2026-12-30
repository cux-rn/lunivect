#!/usr/bin/env python3
"""Tests of ime_probe.py that need no device.

SPDX-License-Identifier: MIT
"""
import contextlib
import io
import os
import tempfile
import unittest
from unittest import mock

import adb_run
import ime_probe

GOOD = "--------- beginning of main\nok english 0\nok pinyin 0\nDONE good=2 bad=0\n"
BAD = "ok english 0\nBAD emoji 1\n control 'x' 1,1\n keyboard 'y' 1,1\nok fast 1\nDONE good=2 bad=1\n"


class Judge(unittest.TestCase):
    def test_result(self):
        self.assertEqual(ime_probe.judge(GOOD), (2, 0))
        self.assertEqual(ime_probe.judge(BAD), (2, 1))
        self.assertIsNone(ime_probe.judge("ok english 0\n"))
        self.assertIsNone(ime_probe.judge("BAD x\n control 'DONE good=9 bad=0'\n"))

    def test_wrong(self):
        self.assertEqual(ime_probe.wrong(GOOD), [])
        self.assertEqual(ime_probe.wrong(BAD), ["BAD emoji 1", " control 'x' 1,1", " keyboard 'y' 1,1"])


class Main(unittest.TestCase):
    def run_main(self, logs, *args, installed="Success", alive="123"):
        """The exit code, what was printed, and the commands that the device got."""
        calls = []
        logs = iter(logs)

        def adb(*a, check=True):
            calls.append(" ".join(a))
            if a[:2] == ("logcat", "-d"):
                return next(logs)
            return {"install": installed, "shell pidof": alive}.get(a[0] if a[0] != "shell" else " ".join(a[:2]), "")

        with tempfile.TemporaryDirectory() as d:
            apk = os.path.join(d, "a.apk")
            with open(apk, "wb"):
                pass
            out = io.StringIO()
            with mock.patch.object(adb_run, "adb", adb), mock.patch.object(adb_run, "check_device", lambda: None), \
                    mock.patch.object(ime_probe.time, "sleep", lambda s: None), contextlib.redirect_stdout(out), \
                    contextlib.redirect_stderr(out):
                rc = ime_probe.main(list(args) or [apk])
        return rc, out.getvalue(), calls

    def test_right(self):
        rc, out, calls = self.run_main(["", GOOD, GOOD])
        self.assertEqual(rc, 0, out)
        self.assertEqual(calls[-1], "uninstall org.lunivect.hello")
        self.assertEqual(sum("ime_probe true" in c for c in calls), 2)

    def test_wrong(self):
        rc, out, calls = self.run_main([BAD, GOOD])
        self.assertEqual(rc, 1)
        self.assertIn("BAD emoji 1", out)
        self.assertIn("uninstall org.lunivect.hello", calls)

    def test_installed(self):
        rc, _, calls = self.run_main([GOOD, GOOD], "--installed")
        self.assertEqual(rc, 0)
        self.assertFalse([c for c in calls if "install" in c])
        self.assertEqual(self.run_main([], "--installed", "x.apk")[0], 2)

    def test_cannot(self):
        rc, out, calls = self.run_main([""], alive="")
        self.assertEqual(rc, 2)
        self.assertIn("has ended", out)
        self.assertIn("uninstall org.lunivect.hello", calls)
        rc, out, _ = self.run_main([], installed="Failure [X]")
        self.assertEqual(rc, 2)
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(ime_probe.main(["no-such.apk"]), 2)


if __name__ == "__main__":
    unittest.main()
