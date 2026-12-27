#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Tests of check_registered_tests.py."""
import os
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import check_registered_tests as guard  # noqa: E402


def listing(*commands):
    return {"tests": [{"name": "t", "command": list(c)} for c in commands] + [{"name": "not built"}]}


class TestCheckRegisteredTests(unittest.TestCase):
    def test_all_run(self):
        tests = listing(["C:\\b\\lnv_ui_tests.exe", "ui.a."], ["C:\\b\\lnv_ui_tests.exe", "ui.b", "ui.c."])
        self.assertEqual(guard.check(tests, lambda exe: ["ui.a.x", "ui.b", "ui.b.y", "ui.c.z"]), [])

    def test_missing(self):
        tests = listing(["/b/lnv_ui_tests", "ui.a."])
        self.assertEqual(guard.check(tests, lambda exe: ["ui.a.x", "ui.scroll.x"]),
                         ["lnv_ui_tests: no CTest entry runs ui.scroll.x"])

    def test_skipped(self):
        tests = listing(["/b/lnv_ui_tests", "ui.pro.", "--skip=ui.pro.slow_"])
        self.assertEqual(len(guard.check(tests, lambda exe: ["ui.pro.a", "ui.pro.slow_b"])), 1)
        tests = listing(["/b/lnv_ui_tests", "ui.pro.", "--skip=ui.pro.slow_"], ["/b/lnv_ui_tests", "ui.pro.slow_"])
        self.assertEqual(guard.check(tests, lambda exe: ["ui.pro.a", "ui.pro.slow_b"]), [])

    def test_only_skips(self):
        tests = listing(["/b/lnv_ui_tests", "--skip=ui.slow."])
        self.assertEqual(guard.check(tests, lambda exe: ["ui.a", "ui.slow.b"]),
                         ["lnv_ui_tests: no CTest entry runs ui.slow.b"])

    def test_filter(self):
        tests = listing(["/b/lnv_ui_tests", "--filter", "ui.a"], ["/b/lnv_ui_tests", "--filter=ui.b"])
        self.assertEqual(guard.check(tests, lambda exe: ["ui.a", "ui.b", "ui.c"]), ["lnv_ui_tests: no CTest entry runs ui.c"])

    def test_options_that_run_nothing(self):
        tests = listing(["/b/lnv_ui_tests", "--list", "ui."], ["/b/lnv_ui_tests", "--help"], ["/b/lnv_ui_tests", "ui.a"])
        self.assertEqual(guard.check(tests, lambda exe: ["ui.a", "ui.b"]), ["lnv_ui_tests: no CTest entry runs ui.b"])

    def test_other_programs_are_not_started(self):
        tests = listing(["/b/lnv_ui_tests", "ui."], ["/b/lnv_deps_text_tests"], ["/b/lnv_fuzz_url_replay", "/corpus/url"],
                        ["/b/lunivect-gallery", "--windows", "2"])
        started = []
        self.assertEqual(guard.check(tests, lambda exe: started.append(exe) or ["ui.a"]), [])
        self.assertEqual(started, ["/b/lnv_ui_tests"])

    def test_folder_of_the_shared_library(self):
        tests = listing(["/b/lnv_golden_tests", "golden."], ["/b/lnv_golden_shared_tests", "golden."])
        tests["tests"][1]["properties"] = [{"name": "LABELS", "value": ["golden"]},
                                           {"name": "ENVIRONMENT_MODIFICATION", "value": ["PATH=path_list_prepend:/lib", "A=set:b"]}]
        base = {"Path": "/usr/bin", "X": "1"}
        self.assertEqual(guard.environment(tests, "/b/lnv_golden_tests", base), {"PATH": "/usr/bin", "X": "1"})
        self.assertEqual(guard.environment(tests, "/b/lnv_golden_shared_tests", base), {"PATH": "/lib" + os.pathsep + "/usr/bin", "X": "1"})

    def test_nothing_to_check(self):
        self.assertEqual(len(guard.check(listing(), lambda exe: [])), 1)
        self.assertEqual(guard.check(listing(["/b/lnv_ui_tests", "ui."]), lambda exe: []),
                         ["lnv_ui_tests --list names no test case"])


if __name__ == "__main__":
    unittest.main()
