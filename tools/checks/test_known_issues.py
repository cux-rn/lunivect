#!/usr/bin/env python3
"""Unit tests for tools/known_issues.py (DECISIONS.md 2026-12-15 / PR #246).

Covers:
  - migrate -> render verbatim round-trip matching original table row-for-row;
  - cells containing escaped pipes (`\\|`, `\\|\\|`) and `<br>` line breaks (including bullet lists);
  - duplicate ID detection (exact and numeric);
  - filename vs `# KI-<NNN>` heading mismatch detection;
  - malformed metadata / missing description detection;
  - snapshot coverage check (missing entry file fails; lagging snapshot table passes);
  - `list` and `list --open` CLI output.

SPDX-License-Identifier: MIT
"""

from __future__ import annotations

import contextlib
import io
import pathlib
import sys
import tempfile
import textwrap
import unittest

TOOLS_DIR = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS_DIR))
import known_issues as ki  # noqa: E402


SAMPLE_TABLE = textwrap.dedent("""\
    # 已知问题

    > 记录所有已知的缺陷、限制与未核验事项，无论由谁引入。格式：ID · 描述 · 影响范围 · 状态 · 登记日期。

    | ID | 描述 | 影响 | 状态 | 登记 |
    |---|---|---|---|---|
    | KI-001 | 简单条目描述 | 模块 A | open | 2026-12-01 |
    | KI-008 | 含逻辑或 `a \\|\\| b` 与标志 `F1 \\| F2` 的描述 | 不可信目录 | 已解决（2026-12-13）：使用 `RESOLVE_BENEATH \\| RESOLVE_NO_SYMLINKS` | 2026-12-01（2026-12-13 更新） |
    | KI-036 | 多行状态条目<br>第二行描述 | 自动合并 | 已解决（2026-12-04）：<br>- 第一条修改；<br>- 第二条修改 | 2026-12-04 |
    | KI-120 | 四位数顺序测试前的条目 | 模块 B | fixed（2026-12-15） | 2026-12-15 |
""")


def _write(path: pathlib.Path, content: str) -> pathlib.Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(content, encoding="utf-8", newline="\n")
    return path


class KnownIssuesTest(unittest.TestCase):
    def test_migrate_render_round_trip_matches_original_row_for_row(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            src_table = _write(root / "KNOWN_ISSUES.md", SAMPLE_TABLE)
            ki_dir = root / "docs" / "known-issues"
            out_table = root / "KNOWN_ISSUES.rendered.md"

            rc_mig = ki.main(["migrate", "--input", str(src_table), "--dir", str(ki_dir)])
            self.assertEqual(rc_mig, 0)

            # Verify pipes and <br> were cleanly unescaped in entry files.
            ki008_text = (ki_dir / "KI-008.md").read_text(encoding="utf-8")
            self.assertIn("`a || b`", ki008_text)
            self.assertIn("`RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS`", ki008_text)
            self.assertNotIn(r"\|", ki008_text)

            ki036_text = (ki_dir / "KI-036.md").read_text(encoding="utf-8")
            self.assertIn("  - 第一条修改；\n  - 第二条修改\n- 登记：2026-12-04", ki036_text)
            self.assertIn("\n多行状态条目\n第二行描述\n", ki036_text)
            self.assertNotIn("<br>", ki036_text)

            rc_ren = ki.main(["render", "--dir", str(ki_dir), "--output", str(out_table)])
            self.assertEqual(rc_ren, 0)

            orig_rows = [ln for ln in SAMPLE_TABLE.splitlines() if ln.startswith("| KI-")]
            rendered_text = out_table.read_text(encoding="utf-8")
            rendered_rows = [ln for ln in rendered_text.splitlines() if ln.startswith("| KI-")]
            self.assertEqual(rendered_rows, orig_rows)
            self.assertIn("本文件由 `tools/known_issues.py render` 生成，是快照；以 `docs/known-issues/` 为准", rendered_text)

            rc_chk = ki.main(["check", "--dir", str(ki_dir), "--table", str(out_table)])
            self.assertEqual(rc_chk, 0)

    def test_numeric_sorting_above_999(self):
        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            for kid in ("KI-1000", "KI-002", "KI-010"):
                _write(
                    ki_dir / f"{kid}.md",
                    f"# {kid}\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nBody of {kid}\n",
                )
            entries, errs = ki.load_entries(ki_dir)
            self.assertEqual(errs, [])
            self.assertEqual([e.id for e in entries], ["KI-002", "KI-010", "KI-1000"])
            table = ki.render_table(entries)
            rows = [ln.split("|")[1].strip() for ln in table.splitlines() if ln.startswith("| KI-")]
            self.assertEqual(rows, ["KI-002", "KI-010", "KI-1000"])

    def test_detects_duplicate_ids_exact_and_numeric(self):
        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            _write(ki_dir / "KI-001.md", "# KI-001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nFirst\n")
            _write(ki_dir / "KI-0001.md", "# KI-0001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nSecond\n")
            errs = ki.check_known_issues(ki_dir)
            self.assertTrue(any("duplicate numeric ID 1" in e for e in errs), errs)

        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            _write(ki_dir / "KI-001.md", "# KI-001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nFirst\n")
            _write(ki_dir / "KI-002.md", "# KI-001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nClash\n")
            errs = ki.check_known_issues(ki_dir)
            self.assertTrue(any("duplicate ID 'KI-001'" in e for e in errs), errs)
            self.assertTrue(any("does not match heading 'KI-001'" in e for e in errs), errs)

        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            dup_table = _write(
                root / "KNOWN_ISSUES.md",
                "| ID | 描述 | 影响 | 状态 | 登记 |\n"
                "|---|---|---|---|---|\n"
                "| KI-001 | a | x | open | 2026-12-15 |\n"
                "| KI-001 | b | y | open | 2026-12-15 |\n",
            )
            _, errs = ki.migrate_table(dup_table, root / "docs" / "known-issues")
            self.assertTrue(any("duplicate ID 'KI-001'" in e for e in errs), errs)

    def test_detects_filename_heading_mismatch_and_bad_format(self):
        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            _write(ki_dir / "KI-005.md", "# KI-006\n- 影响：ui\n- 状态：open\n- 登记：2026-12-15\n\nWrong heading\n")
            errs = ki.check_known_issues(ki_dir)
            self.assertTrue(any("filename stem 'KI-005' does not match heading 'KI-006'" in e for e in errs), errs)

        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            _write(ki_dir / "KI-007.md", "# KI-007\n- 影响：ui\n- 登记：2026-12-15\n\nMissing status\n")
            errs = ki.check_known_issues(ki_dir)
            self.assertTrue(any("missing metadata field '- 状态：...'" in e for e in errs), errs)

        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            _write(ki_dir / "KI-008.md", "# KI-008\n- 影响：ui\n- 状态：open\n- 登记：2026-12-15\n")
            errs = ki.check_known_issues(ki_dir)
            self.assertTrue(any("missing blank line and description body" in e for e in errs), errs)

    def test_a_status_that_says_neither_open_nor_closed_is_an_error(self):
        good = ("open", "fixed（T1）", "**已解决**（2026-12-01）", "mitigated / x", "`closed`", "implemented (untested on Linux)", "partial（x）")
        bad = ("已修（T7-WIN-01）", "done", "fix", "部分核实（2026-12-03）", "opened by mistake")
        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            ki_dir.mkdir(parents=True)
            for i, status in enumerate(good + bad, start=1):
                _write(ki_dir / f"KI-{i:03d}.md", f"# KI-{i:03d}\n- 影响：ui\n- 状态：{status}\n- 登记：2026-12-15\n\nText\n")
            errors = ki.check_known_issues(ki_dir)
            self.assertEqual([e.split(".md")[0][-6:] for e in errors], [f"KI-{i:03d}" for i in range(len(good) + 1, len(good + bad) + 1)], errors)

    def test_snapshot_table_coverage_allows_lag_but_rejects_dangling_ids(self):
        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            ki_dir = root / "docs" / "known-issues"
            _write(ki_dir / "KI-001.md", "# KI-001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nFirst\n")
            _write(ki_dir / "KI-120.md", "# KI-120\n- 影响：ui\n- 状态：open\n- 登记：2026-12-15\n\nNewer entry\n")
            # Snapshot only contains KI-001 (lags behind KI-120): allowed!
            table = _write(
                root / "KNOWN_ISSUES.md",
                ki.TABLE_HEADER + "| KI-001 | First | core | open | 2026-12-15 |\n",
            )
            self.assertEqual(ki.check_known_issues(ki_dir, table), [])

            # Snapshot mentions KI-099 which has no file: must fail!
            table_bad = _write(
                root / "KNOWN_ISSUES.md",
                ki.TABLE_HEADER
                + "| KI-001 | First | core | open | 2026-12-15 |\n"
                + "| KI-099 | Ghost | core | open | 2026-12-15 |\n",
            )
            errs = ki.check_known_issues(ki_dir, table_bad)
            self.assertTrue(any("KI-099" in e and "no entry file" in e for e in errs), errs)

    def test_list_and_list_open(self):
        with tempfile.TemporaryDirectory() as td:
            ki_dir = pathlib.Path(td) / "docs" / "known-issues"
            _write(ki_dir / "KI-001.md", "# KI-001\n- 影响：core\n- 状态：open\n- 登记：2026-12-15\n\nStill open\n")
            _write(ki_dir / "KI-002.md", "# KI-002\n- 影响：core\n- 状态：**已解决（2026-12-15）**\n- 登记：2026-12-15\n\nClosed\n")
            _write(ki_dir / "KI-003.md", "# KI-003\n- 影响：core\n- 状态：fixed（2026-12-15）\n- 登记：2026-12-15\n\nFixed\n")

            buf_all = io.StringIO()
            with contextlib.redirect_stdout(buf_all):
                rc_all = ki.main(["list", "--dir", str(ki_dir)])
            self.assertEqual(rc_all, 0)
            out_all = buf_all.getvalue()
            self.assertIn("KI-001", out_all)
            self.assertIn("KI-002", out_all)
            self.assertIn("KI-003", out_all)
            self.assertIn("Total: 3 entries", out_all)

            buf_open = io.StringIO()
            with contextlib.redirect_stdout(buf_open):
                rc_open = ki.main(["list", "--open", "--dir", str(ki_dir)])
            self.assertEqual(rc_open, 0)
            out_open = buf_open.getvalue()
            self.assertIn("KI-001", out_open)
            self.assertNotIn("KI-002", out_open)
            self.assertNotIn("KI-003", out_open)
            self.assertIn("Total: 1 entries (open only)", out_open)

    def test_backtick_unescaped_pipes_do_not_split_cells(self):
        # Regression test (PR #248): unescaped `|` / `||` inside inline code spans must not split columns.
        table = (
            "| ID | 描述 | 影响 | 状态 | 登记 |\n"
            "|---|---|---|---|---|\n"
            "| KI-126 | 条件 `a || b` 与位掩码 `FLAG_A | FLAG_B` 不应切分列 | `media` / `r2d` | 已解决（2026-12-15）：检查 `x | y` | 2026-12-15 |\n"
            "| KI-127 | 混合 `p | q` 与转义 \\| 符号 | core | open | 2026-12-15 |\n"
        )
        entries, errs = ki.parse_table_rows(table)
        self.assertEqual(errs, [])
        self.assertEqual(len(entries), 2)
        self.assertEqual(entries[0].id, "KI-126")
        self.assertEqual(entries[0].desc, "条件 `a || b` 与位掩码 `FLAG_A | FLAG_B` 不应切分列")
        self.assertEqual(entries[0].impact, "`media` / `r2d`")
        self.assertEqual(entries[0].status, "已解决（2026-12-15）：检查 `x | y`")
        self.assertEqual(entries[1].id, "KI-127")
        self.assertEqual(entries[1].desc, "混合 `p | q` 与转义 | 符号")

        with tempfile.TemporaryDirectory() as td:
            root = pathlib.Path(td)
            src = _write(root / "KNOWN_ISSUES.md", table)
            ki_dir = root / "docs" / "known-issues"
            written, mig_errs = ki.migrate_table(src, ki_dir)
            self.assertEqual(mig_errs, [])
            self.assertEqual(written, 2)
            loaded, load_errs = ki.load_entries(ki_dir)
            self.assertEqual(load_errs, [])
            rendered = ki.render_table(loaded)
            reparsed, reparse_errs = ki.parse_table_rows(rendered)
            self.assertEqual(reparse_errs, [])
            self.assertEqual([e.to_dict() for e in reparsed], [e.to_dict() for e in entries])


if __name__ == "__main__":
    unittest.main(verbosity=2)
