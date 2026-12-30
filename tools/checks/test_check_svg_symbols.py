#!/usr/bin/env python3
"""Unit tests for tools/checks/check_svg_symbols.py (T6-PAR-11).

SPDX-License-Identifier: MIT
"""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_svg_symbols as guard

# nm of a GCC build: small letters are `static`; the names of strings and of sections come along.
GNU = """\

svg.o:
0000000000000000 r .LC0
0000000000000000 t svg_attr_find_
0000000000000020 d s_names_
0000000000000040 T lnv_svg_compile
                 U _GLOBAL_OFFSET_TABLE_
                 U __stack_chk_fail
                 U lnv_vec_push
                 U lnv_drawing_part_fills
                 U lnv_drawing_part_strokes
                 U memcpy
"""
ASAN = GNU + """\
                 U __asan_init
                 U __asan_report_load1
                 U __start_asan_globals
                 U __stop_asan_globals
                 U __ubsan_handle_type_mismatch_v1
                 w __asan_option_detect_stack_use_after_return
"""
# gcc-nm of -flto: only what other files can see, and no memcpy, which is built in.
LTO = """\

svg.o:
00000000 T lnv_svg_compile
00000000 T lnv_svg_compile_
         U lnv_svg_css_init_
         U lnv_vec_push

svg_css.o:
00000000 T lnv_svg_css_init_
"""
# nm of the same without the plugin.
LTO_BY_NM = """\

svg.o:
0000000000000001 C __gnu_lto_slim
"""
MACH = "\nsvg.o:\n0000000000000040 T _lnv_svg_compile\n0000000000000000 t _svg_attr_find_\n                 U _lnv_vec_push\n                 U _memcpy\n"
DUMPBIN = """\
008 00000000 SECT3  notype ()    Static       | svg_attr_find_
00A 00000000 SECT4  notype ()    External     | lnv_svg_compile
00B 00000000 UNDEF  notype ()    External     | lnv_vec_push
00C 00000000 UNDEF  notype       External     | __imp_strlen
"""


class SvgSymbols(unittest.TestCase):
    def of(self, text, **how):
        return guard.problems("lib", "nm", *guard.names(text, **how))

    def test_builds_that_are_right(self):
        self.assertEqual(self.of(GNU), [])
        self.assertEqual(self.of(ASAN), [])
        self.assertEqual(self.of(LTO), [])
        self.assertEqual(self.of(MACH, underscores=True), [])
        self.assertEqual(self.of(DUMPBIN, dumpbin=True), [])

    def test_a_static_function_is_not_seen_by_other_files(self):
        need, have = guard.names(GNU)
        self.assertNotIn("svg_attr_find_", have)
        self.assertNotIn("s_names_", have)
        self.assertIn("lnv_svg_compile", have)

    def test_a_function_that_others_see_has_the_prefix(self):
        for text in (GNU.replace(" t svg_attr", " T svg_attr"), GNU.replace(" d s_names", " D sx_names")):
            self.assertEqual(len(self.of(text)), 1)
        self.assertEqual(len(self.of(DUMPBIN.replace("Static       | svg", "External     | svg"), dumpbin=True)), 1)

    def test_what_opens_something_is_found(self):
        for name in ("fopen", "open", "socket", "connect", "system", "execve", "lnv_fs_read_all", "start_something"):
            for text in (GNU, ASAN, LTO):
                self.assertEqual(self.of(text + f"                 U {name}\n"), [f"lib needs {name}, which is not in ALLOWED of check_svg_symbols.py"])
        self.assertEqual(len(self.of(DUMPBIN + "00D 00000000 UNDEF  notype       External     | __imp_CreateFileW\n", dumpbin=True)), 1)

    def test_a_tool_that_sees_nothing_is_an_error(self):
        for text in ("", LTO_BY_NM):
            self.assertEqual(self.of(text), ["lib: nm does not say what is in it"])


if __name__ == "__main__":
    unittest.main()
