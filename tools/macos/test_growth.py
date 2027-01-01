#!/usr/bin/env python3
"""SPDX-License-Identifier: MIT"""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import crash  # noqa: E402
import growth  # noqa: E402

BEFORE = """                 U _malloc
0000000100001000 T _main
0000000100001100 t _gone
0000000100001140 t _same
0000000100001180 s _table
0000000108000000 D _data
0000000108000010 D _end"""
NOW = """0000000100001000 T _main
0000000100001200 t _new
0000000100001210 t _same
0000000100001250 s _table
0000000108000000 D _data
0000000108000010 D _end"""
REPORT = """{"app_name":"a"}
{"exception": {"type": "EXC_BAD_ACCESS", "subtype": "at 0x8"}, "usedImages": [{"name": "a"}],
 "threads": [{"frames": []}, {"triggered": true, "frames": [
  {"imageIndex": 0, "symbol": "f", "symbolLocation": 4, "sourceFile": "/x/y.c", "sourceLine": 7}, {"imageIndex": 9, "imageOffset": 3}]}]}"""


class Growth(unittest.TestCase):
    def test_sizes(self):
        s = growth.sizes(BEFORE.splitlines())
        self.assertEqual(s, {"_main": 0x100, "_gone": 0x40, "_same": 0x40, "_data": 0x10})

    def test_growth(self):
        g = growth.growth(growth.sizes(BEFORE.splitlines()), growth.sizes(NOW.splitlines()))
        self.assertEqual(g, [(0x100, "_main"), (-0x40, "_gone"), (0x10, "_new")])


class Crash(unittest.TestCase):
    def test_frames(self):
        self.assertEqual(crash.frames(REPORT), ["EXC_BAD_ACCESS at 0x8", "    a: f + 4 y.c:7", "    ?: ? + 3"])


if __name__ == "__main__":
    unittest.main()
