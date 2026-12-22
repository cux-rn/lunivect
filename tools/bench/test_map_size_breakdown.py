#!/usr/bin/env python3
"""Unit tests for tools/bench/map_size_breakdown.py (T4S-PERF-01 / B-SIZE).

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
import map_size_breakdown as msb  # noqa: E402


SYNTHETIC_DUAL_MAP = textwrap.dedent("""\
     hello-quad

     Timestamp is 00000001 (reproducible build file hash)

     Preferred load address is 0000000140000000

     Start         Length     Name                   Class
     0001:00000000 00000400H .text$mn                CODE
     0002:00000000 00000300H .rdata                  DATA
     0002:00000300 00000080H .xdata                  DATA
     0003:00000000 00000040H .data                   DATA
     0004:00000000 00000020H .pdata                  DATA

      Address         Publics by Value              Rva+Base               Lib:Object

     0000:00000000       __ImageBase                0000000140000000     <linker-defined>
     0001:00000000       SDL_Init                   0000000140001000 f   SDL3-static:SDL.c.obj
     0001:00000100       hb_shape                   0000000140001100 f   lnv_harfbuzz:harfbuzz.cc.obj
     0001:00000100       hb_shape_icf_alias         0000000140001100 f   lnv_harfbuzz:harfbuzz.cc.obj
     0001:00000200       vk_init                    0000000140001200 f   lunivect_gpu:vulkan.c.obj
     0001:00000280       d3d_init                   0000000140001280 f   lunivect_gpu:d3d11.c.obj
     0001:00000300       a11y_init                  0000000140001300 f   lunivect_app:a11y_win32.cpp.obj
     0001:00000380       lv_draw                    0000000140001380 f   lunivect_ui:widget_list_view.c.obj
     0002:00000000       lnv_shader_r2d_ps_dxbc     0000000140002000     lunivect_render2d:render2d.c.obj
     0002:00000080       lnv_shader_r2d_ps_spirv    0000000140002080     lunivect_render2d:render2d.c.obj
     0002:00000100       lnv_shader_r2d_ps_msl      0000000140002100     lunivect_render2d:render2d.c.obj
     0002:00000200       ft_table                   0000000140002200     lnv_freetype:ftbase.c.obj
     0002:00000300       $unwind$SDL_Init           0000000140002300     SDL3-static:SDL.c.obj
     0003:00000000       g_sdl_state                0000000140003000     SDL3-static:SDL.c.obj
""")

SYNTHETIC_D3D_MAP = textwrap.dedent("""\
     hello-quad

     Start         Length     Name                   Class
     0001:00000000 00000380H .text$mn                CODE
     0002:00000000 00000300H .rdata                  DATA
     0002:00000300 00000080H .xdata                  DATA
     0003:00000000 00000040H .data                   DATA
     0004:00000000 00000020H .pdata                  DATA

      Address         Publics by Value              Rva+Base               Lib:Object

     0001:00000000       SDL_Init                   0000000140001000 f   SDL3-static:SDL.c.obj
     0001:00000100       hb_shape                   0000000140001100 f   lnv_harfbuzz:harfbuzz.cc.obj
     0001:00000200       d3d_init                   0000000140001200 f   lunivect_gpu:d3d11.c.obj
     0001:00000280       a11y_init                  0000000140001280 f   lunivect_app:a11y_win32.cpp.obj
     0001:00000300       lv_draw                    0000000140001300 f   lunivect_ui:widget_list_view.c.obj
     0002:00000000       lnv_shader_r2d_ps_dxbc     0000000140002000     lunivect_render2d:render2d.c.obj
     0002:00000080       lnv_shader_r2d_ps_spirv    0000000140002080     lunivect_render2d:render2d.c.obj
     0002:00000100       lnv_shader_r2d_ps_msl      0000000140002100     lunivect_render2d:render2d.c.obj
     0002:00000200       ft_table                   0000000140002200     lnv_freetype:ftbase.c.obj
     0002:00000300       $unwind$SDL_Init           0000000140002300     SDL3-static:SDL.c.obj
     0003:00000000       g_sdl_state                0000000140003000     SDL3-static:SDL.c.obj
""")


class MapSizeBreakdownTest(unittest.TestCase):
    """Tests for tools/bench/map_size_breakdown.py (T4S-PERF-01)."""

    def test_reconciles_sections_dedups_icf_and_clamps_subsections(self):
        parsed = msb.parse_map_text(SYNTHETIC_DUAL_MAP, exe_bytes=4096)
        mods = parsed["modules"]
        sec = parsed["section_totals"]

        # Exact byte reconciliation for .text, .rdata, .xdata, .data.
        self.assertEqual(sum(m["text"] for m in mods.values()), sec["text"])
        self.assertEqual(sum(m["rdata"] for m in mods.values()), sec["rdata"])
        self.assertEqual(sum(m["xdata"] for m in mods.values()), sec["xdata"])
        self.assertEqual(sum(m["data"] for m in mods.values()), sec["data"])

        # ICF duplicate at 0001:00000100 must not double-count HarfBuzz.
        self.assertEqual(mods["SDL3"]["text"], 0x100)
        self.assertEqual(mods["HarfBuzz"]["text"], 0x100)
        self.assertEqual(mods["GPU: Vulkan (vulkan.c + volk + VMA)"]["text"], 0x80)
        self.assertEqual(mods["GPU: D3D11 + RHI Core"]["text"], 0x80)

        # Subsection clamp: FreeType .rdata (0x200..0x300) must not spill into .xdata (0x300..0x380).
        self.assertEqual(mods["FreeType"]["rdata"], 0x100)
        self.assertEqual(mods["FreeType"]["xdata"], 0)
        self.assertEqual(mods["SDL3"]["xdata"], 0x80)

        # Shader format attribution.
        sh = parsed["shader_rdata_by_format"]
        self.assertEqual(sh["dxbc"], 0x80)
        self.assertEqual(sh["spirv"], 0x80)
        self.assertEqual(sh["msl"], 0x100)
        self.assertEqual(mods["Built-in Shaders"]["rdata"], 0x200)

        # Sub-highlights.
        hi = parsed["sub_highlights"]
        self.assertEqual(hi["a11y_win32"]["text"], 0x80)
        self.assertEqual(hi["ui_widgets"]["text"], 0x80)

    def test_cli_comparison_outputs_json_and_markdown(self):
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            m1 = d / "dual.map"
            m2 = d / "d3d.map"
            e1 = d / "dual.exe"
            e2 = d / "d3d.exe"
            jout = d / "out.json"
            mout = d / "out.md"
            m1.write_text(SYNTHETIC_DUAL_MAP, encoding="utf-8")
            m2.write_text(SYNTHETIC_D3D_MAP, encoding="utf-8")
            e1.write_bytes(b"\x00" * 4096)
            e2.write_bytes(b"\x00" * 3584)

            rc = msb.main([
                "--map", str(m1), "--exe", str(e1),
                "--compare-map", str(m2), "--compare-exe", str(e2),
                "--commit", "0123456789ab", "--date", "2026-12-14",
                "--json-out", str(jout), "--md-out", str(mout),
            ])
            self.assertEqual(rc, 0)
            data = json.loads(jout.read_text(encoding="utf-8"))
            self.assertEqual(data["dual_backend"]["exe_bytes"], 4096)
            self.assertEqual(data["d3d11_only"]["exe_bytes"], 3584)
            self.assertEqual(data["d3d11_only"]["modules"]["GPU: Vulkan (vulkan.c + volk + VMA)"]["text_plus_rdata"], 0)
            md = mout.read_text(encoding="utf-8")
            self.assertIn("LNV_GPU_VULKAN=OFF", md)
            self.assertIn("0123456789ab", md)
            self.assertIn("Built-in Shaders", md)

    def test_archived_report_reconciles_cleanly(self):
        repo_root = pathlib.Path(__file__).resolve().parents[2]
        rep = repo_root / "reports" / "2026-12-14-b-size-module-breakdown.json"
        if not rep.exists():
            self.skipTest("archived B-SIZE breakdown report not present")
        data = json.loads(rep.read_text(encoding="utf-8"))
        for key in ("dual_backend", "d3d11_only"):
            entry = data[key]
            self.assertEqual(entry["unattributed_by_bucket"].get("text", 0), 0)
            self.assertEqual(entry["unattributed_by_bucket"].get("rdata", 0), 0)
            self.assertEqual(
                sum(m["text"] for m in entry["modules"].values()),
                entry["section_totals"]["text"],
            )
            self.assertEqual(
                sum(m["rdata"] for m in entry["modules"].values()),
                entry["section_totals"]["rdata"],
            )
        # Dual backend must be strictly larger than D3D11-only by Vulkan module cost.
        self.assertGreater(data["dual_backend"]["exe_bytes"], data["d3d11_only"]["exe_bytes"])
        self.assertEqual(
            data["d3d11_only"]["modules"]["GPU: Vulkan (vulkan.c + volk + VMA)"]["text_plus_rdata"],
            0,
        )

    def test_markdown_verdicts_are_dynamic_and_zero_exe_safe(self):
        # 15-tools.md #8: oversized .exe must report exceeded (not hardcoded '均落在 2.5–4.8 MB'),
        # dirty commit must not claim '无本地未提交改动', and exe=0 must not ZeroDivisionError.
        dual_big = msb.parse_map_text(SYNTHETIC_DUAL_MAP, exe_bytes=20 * 1024 * 1024)
        d3d_big = msb.parse_map_text(SYNTHETIC_D3D_MAP, exe_bytes=18 * 1024 * 1024)
        md_big = msb.render_comparison_markdown(dual_big, d3d_big, commit="abc123-modified", date_str="2026-12-14")
        self.assertIn("超出上限", md_big)
        self.assertNotIn("均落在 2.5–4.8 MB", md_big)
        self.assertNotIn("无本地未提交改动", md_big)
        self.assertIn("含本地未提交改动", md_big)

        dual_zero = msb.parse_map_text(SYNTHETIC_DUAL_MAP, exe_bytes=None)
        d3d_zero = msb.parse_map_text(SYNTHETIC_D3D_MAP, exe_bytes=None)
        md_zero = msb.render_comparison_markdown(dual_zero, d3d_zero, commit="unknown", date_str="2026-12-14")
        self.assertIn("n/a", md_zero)

    def test_direct_obj_src_directory_lookup(self):
        cases = [
            ("foo_helper", "widget_combo_box.c.obj", "Lunivect::UI"),
            ("bar_helper", "mi_gltf.c.obj", "Lunivect::ModelImport"),
            ("baz_internal", "r3d_core.c.obj", "Lunivect::Render3D"),
            ("layout_priv", "layout_runtime.c.obj", "Lunivect::Layout"),
            ("lnv_r2d_path_tessellate_fill_", "path.c.obj", "Lunivect::Render2D (excl. shaders)"),
            ("lnv_path_validate", "path.c.obj", "Lunivect::Core"),
            ("main", "hello-quad.c.obj", "Example Entry (hello-quad)"),
        ]
        for sym, obj, expected in cases:
            got, _ = msb.classify_symbol(sym, obj)
            self.assertEqual(got, expected, f"{sym} @ {obj}")
        parsed = msb.parse_map_text(SYNTHETIC_DUAL_MAP, exe_bytes=4096)
        self.assertEqual(parsed["source"], "msvc-map")
        self.assertEqual(parsed["attribution_version"], 2)


if __name__ == "__main__":
    unittest.main(verbosity=2)
