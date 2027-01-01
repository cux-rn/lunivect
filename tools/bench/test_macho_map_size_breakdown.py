"""Self-test of macho_map_size_breakdown.py. SPDX-License-Identifier: MIT"""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import macho_map_size_breakdown as macho  # noqa: E402
import size_diff  # noqa: E402

MAP = """# Path: liblunivect.dylib
# Arch: arm64
# Object files:
[  0] linker synthesized
[  1] /b/src/CMakeFiles/lunivect.dir/core/alloc.c.o
[  2] /b/src/liblunivect_ui.a[7](layout.c.o)
[  3] /b/src/CMakeFiles/lunivect.dir/src/render2d/shaders.c.o
# Sections:
# Address\tSize    \tSegment\tSection
0x00001000\t0x00000100\t__TEXT\t__text
0x00001100\t0x00000020\t__TEXT\t__cstring
0x00001120\t0x00000010\t__TEXT\t__unwind_info
0x00002000\t0x00000080\t__DATA_CONST\t__const
0x00003000\t0x00000040\t__DATA\t__bss
# Symbols:
# Address\tSize    \tFile  Name
0x00001000\t0x00000040\t[  1] _lnv_alloc
0x00001040\t0x00000080\t[  2] _lnv_ui_layout
0x00001040\t0x00000080\t[  2] _lnv_ui_layout_again
0x000010D0\t0x00000030\t[  2] -[LnvView draw]
0x00001100\t0x00000020\t[  1] literal string: hello
0x00001120\t0x00000010\t[  0] compact unwind info
0x00002000\t0x00000070\t[  3] _lnv_shader_rect_msl
0x00003000\t0x00000040\t[  1] _g_state
# Dead Stripped Symbols:
#        \tSize    \tFile  Name
<<dead>>\t0x00000100\t[  1] _never
"""


class MachoMap(unittest.TestCase):
    def test_every_byte_has_an_owner(self):
        got = macho.parse(MAP.replace("core/alloc", "src/core/alloc"), file_bytes=1000, stripped_bytes=800)
        modules = got["modules"]
        self.assertEqual(modules["Lunivect::Core"]["text"], 0x40)
        self.assertEqual(modules["Lunivect::UI"]["text"], 0xB0)      # the second name of a function adds nothing
        self.assertEqual(modules["Built-in Shaders"]["rdata"], 0x70)
        self.assertEqual(got["shader_rdata_by_format"], {"msl": 0x70})
        self.assertEqual(modules["Merged Strings / Constants Pool"]["rdata"], 0x20)
        self.assertEqual(modules["Unwind / Exception Tables"]["rdata"], 0x10)
        self.assertEqual(modules["Lunivect::Core"]["bss"], 0x40)
        self.assertEqual(got["fill_by_bucket"]["text"], 0x10)
        self.assertEqual(got["fill_by_bucket"]["rdata"], 0x10)
        self.assertEqual(got["section_totals"], {"text": 0x100, "rdata": 0xB0, "data": 0, "bss": 0x40, "other": 0})

    def test_what_is_removed_is_not_counted(self):
        self.assertNotIn("_never", str(macho.parse(MAP)))
        self.assertEqual(macho.parse(MAP)["entry_count"], 7)

    def test_not_a_map(self):
        for text in ("", "nothing", MAP.split("# Symbols:")[0]):
            with self.assertRaises(ValueError):
                macho.parse(text)

    def test_size_diff_reads_it(self):
        before, now = macho.parse(MAP, 1000, 800), macho.parse(MAP.replace("0x00001000\t0x00000040", "0x00001000\t0x00000030"), 990, 790)
        text = size_diff.render_diff_markdown("sizes", size_diff.compute_diff({"ui": before}, {"ui": now}))
        self.assertIn("-10", text)


if __name__ == "__main__":
    unittest.main()
