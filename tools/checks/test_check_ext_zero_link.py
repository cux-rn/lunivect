#!/usr/bin/env python3
"""Unit tests for tools/checks/check_ext_zero_link.py (T5-EXT-01)."""
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_ext_zero_link as guard


SAMPLE_OFF_MAP = """
 0001:00001000       lnv_context_create        0000000180002000 f   lunivect_core:context.c.obj
 0001:00004000       lnv_ui_create             0000000180005000 f   lunivect_ui:ui_tree.c.obj
"""

SAMPLE_ON_MAP = SAMPLE_OFF_MAP + """
 0001:00010000       lnv_ext_register_all      0000000180011000 f   lunivect_ext:ext_register.c.obj
"""


class TestCheckExtZeroLink(unittest.TestCase):
    def test_off_map_clean_passes(self) -> None:
        self.assertEqual(guard.check_map_text(SAMPLE_OFF_MAP, expect_present=False), [])

    def test_off_map_with_ext_symbol_fails(self) -> None:
        errs = guard.check_map_text(SAMPLE_ON_MAP, expect_present=False)
        self.assertTrue(any("zero-link FAIL" in e for e in errs))

    def test_off_map_with_future_ext_prefix_fails(self) -> None:
        future_map = SAMPLE_OFF_MAP + "\n 0001:00020000  lnv_ext_register_code_editor  0x1 foo.obj\n"
        self.assertTrue(any("zero-link FAIL" in e for e in guard.check_map_text(future_map, expect_present=False)))
        buf_map = SAMPLE_OFF_MAP + "\n 0001:00020000  lnv_code_buf_create  0x1 code_editor_buf.c.obj\n"
        self.assertTrue(any("zero-link FAIL" in e for e in guard.check_map_text(buf_map, expect_present=False)))
        # src/ext/model_import/ is a separate module and MUST NOT trigger Ext OFF failure.
        mi_map = SAMPLE_OFF_MAP + "\n 0001:00020000  lnv_model_import_fs  0x1 src/ext/model_import/mi_gltf.c.o\n"
        self.assertEqual(guard.check_map_text(mi_map, expect_present=False), [])

    def test_off_map_missing_ui_fails(self) -> None:
        errs = guard.check_map_text("lnv_context_create\n", expect_present=False)
        self.assertTrue(any("base-intact FAIL" in e for e in errs))

    def test_on_map_passes_counter_proof(self) -> None:
        self.assertEqual(guard.check_map_text(SAMPLE_ON_MAP, expect_present=True), [])

    def test_on_map_missing_group_fails_counter_proof(self) -> None:
        errs = guard.check_map_text(SAMPLE_OFF_MAP, expect_present=True)
        self.assertEqual(len(errs), len(guard.EXPECTED_EXT_ON_GROUPS))

    def test_exports_off_and_on(self) -> None:
        base_exports = ["lnv_context_create", "lnv_ui_create"]
        self.assertEqual(guard.check_exports_list(base_exports, expect_present=False), [])
        self.assertTrue(guard.check_exports_list(base_exports + ["lnv_ext_register_all"], expect_present=False))
        self.assertTrue(guard.check_exports_list(base_exports + ["lnv_ext_register_code_editor"], expect_present=False))
        self.assertTrue(guard.check_exports_list(base_exports + ["lnv_code_buf_create"], expect_present=False))
        self.assertEqual(guard.check_exports_list(base_exports + ["lnv_ext_register_all"], expect_present=True), [])
        self.assertTrue(guard.check_exports_list(base_exports, expect_present=True))
        # Empty export table or missing baseline export must fail.
        self.assertTrue(any("empty" in e for e in guard.check_exports_list([], expect_present=False)))
        self.assertTrue(any("lnv_context_create" in e for e in guard.check_exports_list(["lnv_ui_create"], expect_present=False)))

    def test_cli_roundtrip(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            p = pathlib.Path(td) / "lunivect.map"
            p.write_text(SAMPLE_OFF_MAP, encoding="utf-8")
            self.assertEqual(guard.main(["--map", str(p)]), 0)
            self.assertEqual(guard.main(["--map", str(p), "--expect-present"]), 1)
            p.write_text(SAMPLE_ON_MAP, encoding="utf-8")
            self.assertEqual(guard.main(["--map", str(p), "--expect-present"]), 0)
            self.assertEqual(guard.main(["--map", str(p)]), 1)


if __name__ == "__main__":
    unittest.main()
