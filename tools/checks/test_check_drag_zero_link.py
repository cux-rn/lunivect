#!/usr/bin/env python3
"""Unit tests for tools/checks/check_drag_zero_link.py (T5-REF-01)."""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_drag_zero_link as guard

MSVC = " 0001:00004000       lnv_ui_create              0000000140005000 f   lunivect_ui:ui_tree.c.obj\n"
MSVC_DRAG = " 0001:00005000       lnv_uidrag_step_           0000000140006000 f   lunivect_ui:ui_drag.c.obj\n"
GNU_GONE = (
    "Archive member included to satisfy reference by file (symbol)\n\n"
    "libui.a(ui_drag.c.o)  libapp.a(app.c.o) (lnv_ui_enable_drag_drop)\n\nDiscarded input sections\n\n"
    " .text.lnv_uidrag_step_\n                0x0000000000000000      0x1f2 libui.a(ui_drag.c.o)\n\n"
    "Memory Configuration\n\nLinker script and memory map\n\n"
    " .text.lnv_ui_create\n                0x0000000000401000      0x100 libui.a(ui_tree.c.o)\n"
)
APPLE_GONE = "# Symbols:\n0x100001000\t0x00000100\t[  2] _lnv_ui_create\n\n# Dead Stripped Symbols:\n<<dead>> \t0x00000100\t[  9] _lnv_uidrag_step_\n"


class TestCheckDragZeroLink(unittest.TestCase):
    def test_absent(self):
        for text in (MSVC, GNU_GONE, APPLE_GONE):
            self.assertEqual(guard.check(text, False), [])
            self.assertEqual(len(guard.check(text, True)), 1)

    def test_present(self):
        gnu = GNU_GONE + " .text.lnv_uidrag_step_\n                0x0000000000402000      0x1f2 libui.a(ui_drag.c.o)\n"
        apple = APPLE_GONE.replace("\n# Dead", "0x100002000\t0x00000100\t[  9] _lnv_uidrag_step_\n\n# Dead")
        for text in (MSVC + MSVC_DRAG, gnu, apple):
            self.assertIn("lnv_uidrag_step_", guard.check(text, False)[0])
            self.assertEqual(guard.check(text, True), [])

    def test_wrong_map(self):
        for present in (False, True):
            self.assertEqual(len(guard.check("", present)), 1)
            self.assertEqual(len(guard.check(" lnv_ui_create_floating_window \n", present)), 1)
        self.assertEqual(guard.main([str(pathlib.Path(__file__).parent / "no-such.map")]), 1)


if __name__ == "__main__":
    unittest.main()
