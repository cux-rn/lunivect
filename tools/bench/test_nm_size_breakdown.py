#!/usr/bin/env python3
"""Unit tests for tools/bench/nm_size_breakdown.py (T5-PERF-02).

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import json
import pathlib
import sys
import tempfile
import textwrap
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import nm_size_breakdown as nsb  # noqa: E402


SYNTHETIC_NM = textwrap.dedent("""\
    0000000000010000 0000000000000100 T SDL_Init
    0000000000010000 0000000000000100 T SDL_Init
    0000000000010100 0000000000000200 T hb_shape
    0000000000010300 0000000000000080 T FT_Load_Glyph
    0000000000010380 0000000000000060 T lnv_gpu_vk_create
    00000000000103e0 0000000000000040 t lnv_gles3_init
    0000000000010420 00000000000000c0 T lnv_ui_draw
    00000000000104e0 0000000000000050 T lnv_r3d_render
    0000000000010530 0000000000000030 T lnv_model_import_fs
    0000000000010560 0000000000000020 T lnv_alloc
    0000000000020000 0000000000000100 R lnv_shader_r2d_ps_spirv
    0000000000020100 0000000000000080 r lnv_shader_r2d_ps_glsl
    0000000000030000 0000000000000040 D lnv_global_state
    0000000000040000 0000000000000020 B lnv_bss_table
""")


class NmSizeBreakdownTest(unittest.TestCase):
    def test_parse_classifies_modules_and_dedups_exact_entries(self):
        parsed = nsb.parse_nm_text(SYNTHETIC_NM, file_bytes=8192)
        mods = parsed["modules"]
        sec = parsed["section_totals"]

        self.assertEqual(parsed["file_bytes"], 8192)
        self.assertEqual(parsed["symbol_count"], 13)
        self.assertEqual(mods["SDL3"]["text"], 0x100)
        self.assertEqual(mods["HarfBuzz"]["text"], 0x200)
        self.assertEqual(mods["FreeType"]["text"], 0x80)
        self.assertEqual(mods["GPU: Vulkan"]["text"], 0x60)
        self.assertEqual(mods["GPU: GLES3"]["text"], 0x40)
        self.assertEqual(mods["Lunivect::UI"]["text"], 0xC0)
        self.assertEqual(mods["Lunivect::Render3D"]["text"], 0x50)
        self.assertEqual(mods["Lunivect::ModelImport"]["text"], 0x30)
        self.assertEqual(mods["Lunivect::Core"]["text"], 0x20)
        self.assertEqual(mods["Built-in Shaders"]["rdata"], 0x180)
        self.assertEqual(parsed["shader_rdata_by_format"], {"spirv": 0x100, "glsl": 0x80})

        self.assertEqual(sum(m["text"] for m in mods.values()), sec["text"])
        self.assertEqual(sum(m["rdata"] for m in mods.values()), sec["rdata"])
        self.assertEqual(sum(m["data"] for m in mods.values()), sec["data"])
        self.assertEqual(sum(m["bss"] for m in mods.values()), sec["bss"])

    def test_empty_input_raises(self):
        with self.assertRaises(ValueError):
            nsb.parse_nm_text("   \n0000000000000000 U puts\n")

    def test_cli_json_and_cross_config_summary(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            nm_p = d / "sample.nm"
            nm_p.write_text(SYNTHETIC_NM, encoding="utf-8")
            j_min = d / "min.json"
            j_full = d / "full.json"
            md_p = d / "summary.md"

            rc = nsb.main(["--nm-file", str(nm_p), "--file-bytes", "4096", "--commit", "abc123", "--json-out", str(j_min)])
            self.assertEqual(rc, 0)
            rc = nsb.main(["--nm-file", str(nm_p), "--file-bytes", "8192", "--commit", "abc123", "--json-out", str(j_full)])
            self.assertEqual(rc, 0)

            rc = nsb.main([
                "--summary-title", "Linux Size Check",
                "--summary-input", f"minimal={j_min}",
                "--summary-input", f"full={j_full}",
                "--commit", "abc123",
                "--date", "2026-12-21",
                "--md-out", str(md_p),
            ])
            self.assertEqual(rc, 0)
            md = md_p.read_text(encoding="utf-8")
            self.assertIn("Linux Size Check", md)
            self.assertIn("`minimal`", md)
            self.assertIn("`full`", md)
            self.assertIn("4,096 B", md)
            self.assertIn("8,192 B", md)
            self.assertIn("Built-in Shaders", md)


if __name__ == "__main__":
    unittest.main()
