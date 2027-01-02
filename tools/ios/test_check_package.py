#!/usr/bin/env python3
"""Tests of tools/ios/check_package.py and tools/ios/hello_test.py: python tools/ios/test_check_package.py. They run on every system.

SPDX-License-Identifier: MIT
"""
import json
import os
import re
import struct
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import check_package as cp  # noqa: E402
import hello_test  # noqa: E402
import make_package as mp  # noqa: E402
import resolve_package  # noqa: E402

VTOOL = """a.dylib:
Load command 9
      cmd LC_BUILD_VERSION
  cmdsize 32
 platform IOSSIMULATOR
    minos 15.0
      sdk 26.1
"""


def picture(width, height, color_at, bits=32):
    step = bits // 8
    line = (width * bits + 31) // 32 * 4
    rows = b"".join(b"".join(bytes(color_at(x, y))[:3] + b"\xff" * (step - 3) for x in range(width)).ljust(line, b"\0") for y in range(height))
    return b"BM" + struct.pack("<IHHI", 54 + len(rows), 0, 0, 54) + struct.pack("<IiiHHIIiiII", 40, width, height, 1, bits, 0, len(rows), 0, 0, 0, 0) + rows


class Package(unittest.TestCase):
    def test_functions_of_other_parts(self):
        text = "0000000100004000 T _lnv_ui_create\n0000000100005000 t _lnv_media_open\n                 U _memcpy\n0000000100005000 T _lnv_audio_x\n"
        self.assertEqual(cp.foreign_symbols(text), ["lnv_audio_x", "lnv_media_open"])
        self.assertEqual(cp.foreign_symbols("0 T _lnv_media_controls_create\n0 T _lnv_viewport3d_register\n"), ["lnv_viewport3d_register"])

    def test_the_prefixes_are_those_of_the_parts(self):
        """A program is asked for functions that begin like those that the headers of the parts have; all of them have to be known."""
        every = mp.public_headers(os.path.join(mp.ROOT, "include"))
        for part in mp.PARTS[1:]:
            for header in mp.headers_of(part, every):
                with open(os.path.join(mp.ROOT, "include", "lunivect", *header.split("/")), encoding="utf-8") as source:
                    for name in re.findall(r"^(?:LNV_MUST_CHECK )?LNV_API[^(;]*?\b(lnv_\w+)\(", source.read(), re.MULTILINE):
                        self.assertTrue(name.startswith(cp.FOREIGN), f"{header}: {name}")

    def test_versions(self):
        self.assertEqual(cp.minimum_versions(VTOOL), {("IOSSIMULATOR", "15.0")})

    def test_what_is_downloaded(self):
        sums = {f"{p.name}.xcframework.zip": f"{i:064x}" for i, p in enumerate(mp.PARTS)}
        text = mp.package_swift({p.name: f'url: "https://example.com/1.0/{p.name}.xcframework.zip", '
                                         f'checksum: "{sums[p.name + ".xcframework.zip"]}"' for p in mp.PARTS})
        self.assertEqual({name for name, _ in resolve_package.downloads(text).values()}, {p.name for p in mp.PARTS})
        self.assertEqual(resolve_package.problems(text, list(sums), sums.get), [])
        self.assertEqual(resolve_package.problems(text, list(sums)[1:], sums.get), [f"{list(sums)[0]} is not there"])
        self.assertEqual(resolve_package.problems(text, [*sums, "Old.zip"], sums.get), ["Old.zip is not in Package.swift"])
        wrong = dict(sums, **{"LunivectSvg.xcframework.zip": "0" * 64})
        self.assertEqual(resolve_package.problems(text, list(sums), wrong.get),
                         ["LunivectSvg.xcframework.zip has another checksum than Package.swift says"])
        self.assertEqual(resolve_package.problems("", [], sums.get), ["Package.swift downloads nothing"])
        local = resolve_package.from_folder(text)
        self.assertNotIn("https://example.com", local)
        self.assertIn('.binaryTarget(name: "LunivectSvg", path: "LunivectSvg.xcframework.zip")', local)

    def test_table(self):
        self.assertEqual(cp.table([("a", 1234567), ("longer", 5)]), "a       1,234,567 bytes\nlonger          5 bytes")


class Picture(unittest.TestCase):
    def test_a_page(self):
        for bits in (24, 32):
            page = picture(90, 180, lambda x, y: (20, 20, 20) if 60 < y < 80 and x < 40 else (250, 250, 250), bits)
            self.assertTrue(hello_test.verdict(page)[0])

    def test_nothing_and_something_else(self):
        self.assertFalse(hello_test.verdict(picture(90, 180, lambda x, y: (0, 0, 0)))[0])
        self.assertFalse(hello_test.verdict(picture(90, 180, lambda x, y: (x * 2, y, 9)))[0])
        # Only the clock at the top: that is not the application's.
        self.assertFalse(hello_test.verdict(picture(90, 180, lambda x, y: (0, 0, 0) if y > 170 else (250, 250, 250)))[0])

    def test_a_crash_report(self):
        body = {"exception": {"type": "EXC_CRASH", "signal": "SIGABRT"}, "faultingThread": 1, "usedImages": [{"name": "libobjc.A.dylib"}, {"name": "HelloC"}],
                "threads": [{"frames": []}, {"frames": [{"imageIndex": 0, "symbol": "objc_exception_throw", "symbolLocation": 12, "imageOffset": 1},
                                                        {"imageIndex": 1, "imageOffset": 4096}]}]}
        text = hello_test.crash_text('{"app_name":"HelloC"}\n' + json.dumps(body))
        self.assertIn("SIGABRT", text)
        self.assertIn("libobjc.A.dylib  objc_exception_throw + 12", text)
        self.assertIn("HelloC  0x1000", text)
        for bad in ("", "{}\n", "{}\n[]", '{}\n{"faultingThread": 9, "threads": []}'):
            self.assertIn("cannot be read", hello_test.crash_text(bad))

    def test_the_number_of_the_process(self):
        said = "org.lunivect.hello.c: 28421\n[error] core: org.lunivect.hello.c: 5 of them\n"
        self.assertEqual(hello_test.number_of(said, "org.lunivect.hello.c"), 28421)
        self.assertIsNone(hello_test.number_of(said, "org.lunivect.hello.swift"))
        self.assertEqual(hello_test.stuck_at("", "org.lunivect.hello.c", "none"), "the system has not started it")

    def test_broken_files(self):
        good = picture(9, 18, lambda x, y: (0, 0, 0))
        for bad in (b"PNG", good[:-40], good[:28] + b"\x10\x00" + good[30:]):
            with self.assertRaises((ValueError, struct.error)):
                hello_test.verdict(bad)


if __name__ == "__main__":
    unittest.main()
