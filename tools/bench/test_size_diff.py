#!/usr/bin/env python3
"""Unit tests for tools/bench/size_diff.py (T5-PERF-05).

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import json
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import size_diff as sd  # noqa: E402


class SizeDiffTest(unittest.TestCase):
    def test_diff_handles_linux_and_windows_schemas(self):
        base_linux = {
            "commit": "base111",
            "file_bytes": 100000,
            "stripped_bytes": 80000,
            "section_totals": {"text": 60000, "rdata": 20000, "data": 1000, "bss": 500},
            "modules": {
                "SDL3": {"text_plus_rdata": 50000},
                "Lunivect::Core": {"text_plus_rdata": 30000},
            },
        }
        cur_linux = {
            "commit": "cur222",
            "file_bytes": 90000,
            "stripped_bytes": 70000,
            "section_totals": {"text": 52000, "rdata": 18000, "data": 1000, "bss": 500},
            "modules": {
                "SDL3": {"text_plus_rdata": 40000},
                "Lunivect::Core": {"text_plus_rdata": 30000},
            },
        }
        diff = sd.compute_diff({"minimal": base_linux}, {"minimal": cur_linux})
        row = diff["configs"]["minimal"]
        self.assertEqual(row["file_bytes"]["delta"], -10000)
        self.assertEqual(row["stripped_bytes"]["delta"], -10000)
        self.assertEqual(len(row["module_deltas"]), 1)
        self.assertEqual(row["module_deltas"][0]["module"], "SDL3")
        md = sd.render_diff_markdown("Linux delta", diff)
        self.assertIn("-10,000 B (-10.00%)", md)
        self.assertIn("SDL3", md)

        # Windows map_size_breakdown.py wraps under dual_backend with exe_bytes.
        with tempfile.TemporaryDirectory() as td:
            d = pathlib.Path(td)
            b = d / "b.json"
            c = d / "c.json"
            b.write_text(json.dumps({"commit": "w1", "dual_backend": {"exe_bytes": 2048, "section_totals": {"text": 1024, "rdata": 512}, "modules": {"SDL3": {"text_plus_rdata": 1024}}}}), encoding="utf-8")
            c.write_text(json.dumps({"commit": "w2", "dual_backend": {"exe_bytes": 3072, "section_totals": {"text": 2048, "rdata": 512}, "modules": {"SDL3": {"text_plus_rdata": 2048}}}}), encoding="utf-8")
            out_md = d / "d.md"
            self.assertEqual(sd.main(["--title", "Win delta", "--baseline", f"min={b}", "--current", f"min={c}", "--md-out", str(out_md)]), 0)
            self.assertIn("+1,024 B (+50.00%)", out_md.read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
