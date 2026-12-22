#!/usr/bin/env python3
"""Unit tests for tools/bench/ld_map_size_breakdown.py (T5-PERF-04).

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
import ld_map_size_breakdown as lms  # noqa: E402


SYNTHETIC_LD_MAP = textwrap.dedent("""\
    Archive member included to satisfy reference by file (symbol)

    third_party/SDL3/libSDL3.a(SDL.c.o)
                                  CMakeFiles/lunivect.dir/src/platform/backend_sdl3.c.o (SDL_Init)

    Linker script and memory map

    .text           0x0000000000010000      0x660
     .text.SDL_Init
                    0x0000000000010000      0x200 third_party/SDL3/libSDL3.a(SDL.c.o)
     .text.lnv_alloc 0x0000000000010200     0x100 CMakeFiles/lunivect.dir/src/core/memory.c.o
     .text.vk_go    0x0000000000010300       0x80 CMakeFiles/lunivect.dir/src/gpu/vulkan/vulkan.c.o
     .text.hb_shape 0x0000000000010380      0x180 third_party/liblnv_harfbuzz.a(harfbuzz.cc.o)
     .text.ft_load  0x0000000000010500       0xc0 third_party/liblnv_freetype.a(ftbase.c.o)
     .text.r3d_draw 0x00000000000105c0       0x60 CMakeFiles/lunivect.dir/src/render3d/render3d.c.o
     .text.crt      0x0000000000010620       0x40 /usr/lib/x86_64-linux-gnu/crti.o

    .rodata         0x0000000000020000      0x1d0
     .rodata.lnv_shader_r2d_ps_spirv
                    0x0000000000020000      0x100 CMakeFiles/lunivect.dir/src/render2d/render2d_shaders_gen.c.o
     .rodata.lnv_shader_r2d_ps_glsl
                    0x0000000000020100       0x80 CMakeFiles/lunivect.dir/src/render2d/render2d_shaders_gen.c.o
     .rodata.str1.1 0x0000000000020180       0x50 CMakeFiles/lunivect.dir/src/platform/backend_sdl3.c.o

    .data           0x0000000000030000       0x40
     .data          0x0000000000030000       0x40 third_party/SDL3/libSDL3.a(SDL_dynapi.c.o)

    .bss            0x0000000000030040       0x20
     .bss           0x0000000000030040       0x20 CMakeFiles/lunivect.dir/src/ui/ui_theme.c.o

    .debug_info     0x0000000000000000     0x5000
     .debug_info    0x0000000000000000     0x5000 CMakeFiles/lunivect.dir/src/core/memory.c.o

    OUTPUT(liblunivect.so elf64-x86-64)
""")


class LdMapSizeBreakdownTest(unittest.TestCase):
    def test_parse_single_and_wrapped_entries(self):
        parsed = lms.parse_ld_map_text(SYNTHETIC_LD_MAP, file_bytes=16384, stripped_bytes=8192)
        mods = parsed["modules"]
        sec = parsed["section_totals"]

        self.assertEqual(parsed["file_bytes"], 16384)
        self.assertEqual(parsed["stripped_bytes"], 8192)
        self.assertEqual(mods["SDL3"]["text"], 0x200)
        self.assertEqual(mods["SDL3"]["data"], 0x40)
        self.assertEqual(mods["Lunivect::Core"]["text"], 0x100)
        self.assertEqual(mods["GPU: Vulkan"]["text"], 0x80)
        self.assertEqual(mods["HarfBuzz"]["text"], 0x180)
        self.assertEqual(mods["FreeType"]["text"], 0xC0)
        self.assertEqual(mods["Lunivect::Render3D"]["text"], 0x60)
        self.assertEqual(mods["CRT / OS / Linker"]["text"], 0x40)
        self.assertEqual(mods["Built-in Shaders"]["rdata"], 0x180)
        self.assertEqual(parsed["shader_rdata_by_format"], {"spirv": 0x100, "glsl": 0x80})
        self.assertEqual(mods["Lunivect::Platform"]["rdata"], 0x50)
        self.assertEqual(mods["Lunivect::UI"]["bss"], 0x20)

        # Debug info must be ignored; totals must reconcile strictly.
        self.assertEqual(sum(m["text"] for m in mods.values()), sec["text"])
        self.assertEqual(sum(m["rdata"] for m in mods.values()), sec["rdata"])
        self.assertEqual(sum(m["data"] for m in mods.values()), sec["data"])
        self.assertEqual(sum(m["bss"] for m in mods.values()), sec["bss"])

    def test_empty_map_raises(self):
        with self.assertRaises(ValueError):
            lms.parse_ld_map_text("no memory map here\n")

    def test_merged_rodata_no_double_count_and_fill_reconciles(self):
        merged = textwrap.dedent("""\
            Linker script and memory map

            .text           0x0000000000010000       0x50
             .text          0x0000000000010000       0x40 CMakeFiles/lunivect.dir/src/ext/model_import/mi_gltf.c.o
             *fill*         0x0000000000010040       0x10

            .rodata         0x00000000002a9000    0x1c1b8
             *(.rodata .rodata.* .gnu.linkonce.r.*)
             .rodata.str1.8
                            0x00000000002a9000    0x1b9b0 CMakeFiles/lunivect.dir/src/core/base.c.o
                                                     0xc2 (size before relaxing)
             .rodata.str1.8
                            0x00000000002c49b0      0x127 CMakeFiles/lunivect.dir/src/core/alloc.c.o
             .rodata.str1.1
                            0x00000000002c49b0       0x1d CMakeFiles/lunivect.dir/src/core/alloc.c.o
             .rodata.cst8   0x00000000002c49b0      0x7f8 CMakeFiles/lunivect.dir/src/core/alloc.c.o
                                                     0x10 (size before relaxing)
             *fill*         0x00000000002c51a8       0x10

            .dynstr         0x00000000002e0000       0x20
             .dynstr        0x00000000002e0000       0x20 linker

            OUTPUT(liblunivect.so elf64-x86-64)
        """)
        parsed = lms.parse_ld_map_text(merged, file_bytes=200000)
        mods = parsed["modules"]
        sec = parsed["section_totals"]
        fill = parsed["fill_by_bucket"]
        self.assertEqual(parsed["attribution_version"], 2)
        self.assertEqual(sec["rdata"], 0x1c1b8)
        self.assertEqual(mods["Merged Strings / Constants Pool"]["rdata"], 0x1b9b0 + 0x7f8)
        self.assertEqual(mods["Lunivect::Core"]["rdata"], 0)
        self.assertEqual(fill["rdata"], 0x10)
        self.assertEqual(mods["Lunivect::ModelImport"]["text"], 0x40)
        self.assertEqual(fill["text"], 0x10)
        self.assertEqual(sec["other"], 0x20)
        self.assertEqual(sum(m["rdata"] for m in mods.values()) + fill["rdata"], sec["rdata"])
        md = lms.render_summary_markdown("Test", [("min", parsed)], commit="abc", date_str="2026-12-22")
        self.assertIn("`other`", md)
        self.assertIn("Fill", md)

    def test_header_mismatch_raises(self):
        bad = textwrap.dedent("""\
            Linker script and memory map

            .text           0x0000000000010000      0x100
             .text          0x0000000000010000       0x40 CMakeFiles/lunivect.dir/src/core/base.c.o

            OUTPUT(liblunivect.so elf64-x86-64)
        """)
        with self.assertRaises(ValueError):
            lms.parse_ld_map_text(bad)

    def test_nm_shader_symbols_reattributed_from_plain_rodata(self):
        plain_rodata = textwrap.dedent("""\
            Linker script and memory map

            .rodata         0x0000000000020000      0x200
             .rodata        0x0000000000020000      0x100 CMakeFiles/lunivect.dir/src/render2d/render2d.c.o
             .rodata        0x0000000000020100      0x100 CMakeFiles/lunivect.dir/src/render3d/r3d_shaders.c.o

            OUTPUT(liblunivect.so elf64-x86-64)
        """)
        nm_out = (
            "0000000000020020 0000000000000080 r lnv_shader_r2d_ps_spirv\n"
            "0000000000020110 0000000000000040 r lnv_shader_r3d_vs_glsl\n"
        )
        syms = lms.parse_nm_shader_symbols(nm_out)
        parsed = lms.parse_ld_map_text(plain_rodata, shader_syms=syms)
        mods = parsed["modules"]
        self.assertEqual(mods["Built-in Shaders"]["rdata"], 0xC0)
        self.assertEqual(mods["Lunivect::Render2D (excl. shaders)"]["rdata"], 0x80)
        self.assertEqual(mods["Lunivect::Render3D"]["rdata"], 0xC0)
        self.assertEqual(parsed["shader_rdata_by_format"], {"spirv": 0x80, "glsl": 0x40})
        self.assertEqual(sum(m["rdata"] for m in mods.values()), parsed["section_totals"]["rdata"])

    def test_cli_summary_shows_stripped_column(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            mp = d / "a.map"
            mp.write_text(SYNTHETIC_LD_MAP, encoding="utf-8")
            j1 = d / "min.json"
            md = d / "sum.md"
            self.assertEqual(lms.main(["--map", str(mp), "--file-bytes", "16384", "--stripped-bytes", "8192", "--commit", "abc", "--json-out", str(j1)]), 0)
            self.assertEqual(lms.main(["--summary-input", f"min={j1}", "--commit", "abc", "--date", "2026-12-22", "--md-out", str(md)]), 0)
            text = md.read_text(encoding="utf-8")
            self.assertIn("Stripped", text)
            self.assertIn("8,192 B", text)
            self.assertIn("16,384 B", text)
            data = json.loads(j1.read_text(encoding="utf-8"))
            self.assertEqual(data["source"], "gnu-ld-map")


if __name__ == "__main__":
    unittest.main()
