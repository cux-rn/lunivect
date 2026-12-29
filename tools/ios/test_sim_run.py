#!/usr/bin/env python3
"""Tests of tools/ios/sim_run.py that need neither a Mac nor a simulator.

SPDX-License-Identifier: MIT
"""
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import sim_run  # noqa: E402


class SimRunTest(unittest.TestCase):
    def test_command_uses_the_booted_simulator_and_a_full_path(self):
        got = sim_run.command(["tests/lnv_unit_tests", "core.", "--skip=core.log"], {})
        self.assertEqual(got[:4], ["xcrun", "simctl", "spawn", "booted"])
        self.assertTrue(os.path.isabs(got[4]))
        self.assertEqual(got[5:], ["core.", "--skip=core.log"])

    def test_command_takes_the_simulator_that_is_named(self):
        self.assertEqual(sim_run.command(["a"], {"LNV_IOS_SIMULATOR": "ABC"})[3], "ABC")
        self.assertEqual(sim_run.command(["a"], {"LNV_IOS_SIMULATOR": ""})[3], "booted")

    def test_only_our_variables_reach_the_program(self):
        got = sim_run.child_environment({
            "LNV_GOLDEN_KEEP": "1", "MTL_DEBUG_LAYER": "1", "HOME": "/x", "LNV_IOS_SIMULATOR": "ABC", "SIMCTL_CHILD_OLD": "1"})
        self.assertEqual(got["SIMCTL_CHILD_LNV_GOLDEN_KEEP"], "1")
        self.assertEqual(got["SIMCTL_CHILD_MTL_DEBUG_LAYER"], "1")
        self.assertNotIn("SIMCTL_CHILD_HOME", got)
        self.assertNotIn("SIMCTL_CHILD_LNV_IOS_SIMULATOR", got)
        self.assertNotIn("SIMCTL_CHILD_OLD", got)
        self.assertEqual(got["HOME"], "/x")

    def run_main(self, returncode):
        with tempfile.TemporaryDirectory() as folder:
            program = os.path.join(folder, "lnv_x_tests")
            with open(program, "wb"):
                pass
            with mock.patch.object(sim_run.subprocess, "run") as run:
                run.return_value.returncode = returncode
                with mock.patch.object(sim_run.sys, "stderr"):
                    return sim_run.main([program])

    def test_the_status_of_the_program_is_the_status(self):
        self.assertEqual(self.run_main(0), 0)
        self.assertEqual(self.run_main(3), 3)

    def test_a_signal_is_a_failure(self):
        self.assertEqual(self.run_main(-11), 1)
        self.assertEqual(self.run_main(-200), 1)

    def test_what_cannot_be_started(self):
        with mock.patch.object(sim_run.sys, "stderr"):
            self.assertEqual(sim_run.main([]), 2)
            self.assertEqual(sim_run.main([os.path.join("no", "such", "program")]), 2)


if __name__ == "__main__":
    unittest.main()
