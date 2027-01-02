#!/usr/bin/env python3
"""Self-tests for brand assets and tools/brand/export.py (TR-BRAND-01, KI-006, KI-007).
SPDX-License-Identifier: MIT
"""
import pathlib
import struct
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET
import zlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import export as brand_export  # noqa: E402


def _make_png(w, h, rgba=(0x13, 0x18, 0x20, 0xFF)):
    row = b"\x00" + bytes(rgba) * w
    raw = row * h

    def chunk(kind, data):
        crc = zlib.crc32(kind + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


class BrandTests(unittest.TestCase):
    def test_all_branding_svgs_well_formed(self):
        svgs = sorted(brand_export.BRAND.glob("*.svg"))
        self.assertGreaterEqual(len(svgs), 15)
        for p in svgs:
            root = ET.parse(p).getroot()
            self.assertTrue(root.tag.endswith("svg"), p.name)
            vb = root.get("viewBox")
            self.assertIsNotNone(vb, p.name)
            self.assertEqual(len(vb.split()), 4, p.name)

    def test_wordmark_filled_derivatives_have_no_strokes(self):
        pairs = [
            ("wordmark.svg", "wordmark-filled.svg", "#D3DFEF", "#7E9EC7"),
            ("wordmark-light.svg", "wordmark-light-filled.svg", "#263346", "#5A7DAE"),
        ]
        for master_name, filled_name, main_color, dot_color in pairs:
            m_root = ET.parse(brand_export.BRAND / master_name).getroot()
            f_root = ET.parse(brand_export.BRAND / filled_name).getroot()
            self.assertEqual(f_root.get("viewBox"), m_root.get("viewBox"))
            fills = set()
            paths = 0
            for el in f_root.iter():
                for attr in el.attrib:
                    self.assertFalse(attr.startswith("stroke"), f"{filled_name} has {attr}")
                if "fill" in el.attrib:
                    fills.add(el.attrib["fill"])
                if el.tag.endswith("path"):
                    paths += 1
                    self.assertTrue(el.attrib.get("d", "").strip().endswith("Z"), f"{filled_name} unclosed path")
            self.assertEqual(paths, 8, filled_name)
            self.assertIn(main_color, fills)
            self.assertIn(dot_color, fills)

    def test_ico_roundtrip_and_hash_manifest(self):
        with tempfile.TemporaryDirectory() as tmp:
            ico_path = pathlib.Path(tmp) / "favicon.ico"
            pngs = {s: _make_png(s, s) for s in brand_export.WEB_ICO_SIZES}
            brand_export.write_ico(ico_path, pngs)
            self.assertEqual(brand_export.ico_sizes(ico_path.read_bytes()), brand_export.WEB_ICO_SIZES)

            win_ico = pathlib.Path(tmp) / "app.ico"
            win_pngs = {s: _make_png(s, s) for s in [16, 48, 256]}
            brand_export.write_ico(win_ico, win_pngs)
            self.assertEqual(brand_export.ico_sizes(win_ico.read_bytes()), [16, 48, 256])

            # prepared_svg inserts an Obsidian full-bleed background when background=True.
            out_svg = brand_export.prepared_svg(brand_export.BRAND / "logo-small.svg", 32, tmp, background=True)
            root = ET.parse(out_svg).getroot()
            first = list(root)[0]
            self.assertTrue(first.tag.endswith("rect"))
            self.assertEqual(first.get("fill"), brand_export.OBSIDIAN)

        hashes = brand_export.read_hashes(pathlib.Path(__file__).resolve().parent / "icons.sha256")
        self.assertIn("web/favicon.ico", hashes)
        self.assertIn("web/favicon.svg", hashes)
        self.assertIn("web/apple-touch-icon.png", hashes)


if __name__ == "__main__":
    unittest.main()
