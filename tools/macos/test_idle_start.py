"""Self-test of idle_start.py: what it makes of numbers and text. SPDX-License-Identifier: MIT"""
import ctypes
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import idle_start  # noqa: E402


class IdleStart(unittest.TestCase):
    def test_spread(self):
        got = idle_start.spread([100.0, 102.0, 98.0, 101.0, 99.0, 400.0, 100.0])
        self.assertEqual(got["median"], 100.0)
        self.assertEqual(got["max"], 400.0)
        self.assertLess(got["middle_half_percent"], 5.0)        # one that is far off does not count
        self.assertIsNone(idle_start.spread([1.0, 2.0])["middle_half_percent"])

    def test_last_lines(self):
        self.assertEqual(idle_start.frames_and_wakeups("first frame\n3 frames, 7 loop wake-ups, 0 recoveries\n"), (3, 7))
        self.assertEqual(idle_start.frames_and_wakeups(""), (None, None))

    def test_layout_of_usage(self):
        self.assertEqual(idle_start.Usage.user.offset, 16)
        self.assertEqual(idle_start.Usage.footprint.offset, 16 + 7 * 8)
        self.assertGreaterEqual(ctypes.sizeof(idle_start.Usage), 296)       # rusage_info_v4


if __name__ == "__main__":
    unittest.main()
