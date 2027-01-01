#!/usr/bin/env python3
"""Unit tests for tools/sdk/compare_repro.py.

SPDX-License-Identifier: MIT
"""
import pathlib
import struct
import tempfile
import unittest
import zipfile

import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import compare_repro as cr  # noqa: E402


def write_zip(path: pathlib.Path, files: dict[str, bytes]) -> None:
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, data in sorted(files.items()):
            zi = zipfile.ZipInfo(name, date_time=(2026, 1, 1, 0, 0, 0))
            zf.writestr(zi, data)


class CompareReproTests(unittest.TestCase):
    def test_identical_archives(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            a, b = d / "a.zip", d / "b.zip"
            files = {"root/include/a.h": b"int x;\n", "root/lib/liba.a": b"!<arch>\nhello"}
            write_zip(a, files)
            write_zip(b, files)
            rep = cr.compare_archives(a, b, "linux-x64")
            self.assertTrue(rep["identical_archive"])
            self.assertEqual(rep["identical_members"], 2)
            self.assertEqual(rep["differing_members"], [])
            self.assertIn("IDENTICAL", cr.render_markdown(rep))

    def test_diagnoses_pe_timestamp_and_ar_mtime(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            a, b = d / "a.zip", d / "b.zip"
            pe1 = bytearray(0x80)
            pe1[0:2] = b"MZ"
            struct.pack_into("<I", pe1, 0x3C, 0x40)
            pe1[0x40:0x44] = b"PE\x00\x00"
            struct.pack_into("<I", pe1, 0x48, 1700000001)
            pe2 = bytearray(pe1)
            struct.pack_into("<I", pe2, 0x48, 1700000099)

            ar1 = b"!<arch>\n" + b"a.obj/          1700000001  0     0     100644  4         `\n1234"
            ar2 = b"!<arch>\n" + b"a.obj/          1700000099  0     0     100644  4         `\n1234"

            write_zip(a, {"r/bin/app.exe": bytes(pe1), "r/lib/x.lib": ar1, "r/SHA256SUMS.txt": b"aaa\n"})
            write_zip(b, {"r/bin/app.exe": bytes(pe2), "r/lib/x.lib": ar2, "r/SHA256SUMS.txt": b"bbb\n"})
            rep = cr.compare_archives(a, b, "windows-x64")
            self.assertFalse(rep["identical_archive"])
            self.assertEqual(len(rep["differing_members"]), 3)
            by_path = {x["path"]: x["reason"] for x in rep["differing_members"]}
            self.assertIn("TimeDateStamp", by_path["bin/app.exe"])
            self.assertIn("mtime", by_path["lib/x.lib"])
            self.assertIn("cascades", by_path["SHA256SUMS.txt"])


if __name__ == "__main__":
    unittest.main(verbosity=1)
