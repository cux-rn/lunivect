#!/usr/bin/env python3
"""Unit tests for tools/checks/check_unused_parts.py (T5-PAR-03)."""
import contextlib
import io
import pathlib
import sys
import tempfile
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_unused_parts as guard

MSVC_UNUSED = " 0001:00000010       lnv_version                0000000140001010 f   lunivect_core:base.c.obj\n"
MSVC_USED = MSVC_UNUSED + """\
 0001:00000100       lnv_json_parse             0000000140001100 f   lunivect_core:json_read.c.obj
 0001:00000900       lnv_json_writer_init       0000000140001900 f   lunivect_core:json_write.c.obj
 0001:00000a00       lnv_file_path_normalize    0000000140001a00 f   lunivect_core:file_path.c.obj
 0001:00000b00       lnv_str_cmp_natural        0000000140001b00 f   lunivect_core:text_natural.c.obj
 0001:00000b80       lnv_url_resolve            0000000140001b80 f   lunivect_core:url.c.obj
 0001:00000bc0       lnv_mime_detect            0000000140001bc0 f   lunivect_core:mime.c.obj
 0001:00000c00       lnv_dir_open               0000000140001c00 f   lunivect_core:files.c.obj
 0001:00000d00       lnv_fs_make_dir            0000000140001d00 f   lunivect_core:files_ops.c.obj
 0001:00000e00       lnv_fs_write_all           0000000140001e00 f   lunivect_core:files_save.c.obj
 0001:00000f00       lnv_fs_copy_file           0000000140001f00 f   lunivect_core:files_copy.c.obj
 0001:00001000       lnv_fs_remove_tree         0000000140002000 f   lunivect_core:files_tree.c.obj
 0001:00001100       lnv_date_time_format       0000000140002100 f   lunivect_core:date.c.obj
"""
# GNU ld opened the object files for a function that was thrown away afterwards.
GNU_UNUSED = """\
Archive member included to satisfy reference by file (symbol)

liblunivect_core.a(json_read.c.o)
                              liblunivect_core.a(settings.c.o) (lnv_json_parse)

Discarded input sections

 .text.lnv_json_parse
                0x0000000000000000      0x5d2 liblunivect_core.a(json_read.c.o)
 .text.lnv_json_writer_init
                0x0000000000000000       0x2c liblunivect_core.a(json_write.c.o)

Memory Configuration

 .text.lnv_version
                0x0000000000001139        0x6 liblunivect_core.a(base.c.o)
 .text          0x000000000000113f        0x0 liblunivect_core.a(json_read.c.o)
 .rodata.lnv_json_parse.str1.1
                0x00000000000ff75c       0xad liblunivect_core.a(json_read.c.o)
"""
GNU_USED = GNU_UNUSED + """\
 .text.lnv_json_parse
                0x0000000000001140      0x5d2 liblunivect_core.a(json_read.c.o)
 .text.lnv_json_writer_init
                0x0000000000001720       0x2c liblunivect_core.a(json_write.c.o)
 .text.lnv_file_path_normalize
                0x0000000000001750      0x100 liblunivect_core.a(file_path.c.o)
 .text.lnv_str_cmp_natural
                0x0000000000001850      0x100 liblunivect_core.a(text_natural.c.o)
 .text.lnv_url_decode
                0x0000000000001900       0x20 liblunivect_core.a(url.c.o)
 .text.lnv_mime_from_name
                0x0000000000001920       0x20 liblunivect_core.a(mime.c.o)
 .text.lnv_os_path_
                0x0000000000001950      0x100 liblunivect_core.a(os_path.c.o)
 .text.lnv_fs_rename
                0x0000000000001a50      0x100 liblunivect_core.a(files_ops.c.o)
 .text.lnv_file_save_begin_
                0x0000000000001b50      0x100 liblunivect_core.a(files_save.c.o)
 .text.lnv_fs_copy_file
                0x0000000000001c50      0x100 liblunivect_core.a(files_copy.c.o)
 .text.lnv_fs_remove_tree
                0x0000000000001d50      0x100 liblunivect_core.a(files_tree.c.o)
 .text.lnv_date_time_format
                0x0000000000001e50      0x100 liblunivect_core.a(date.c.o)
"""
APPLE_UNUSED = """\
# Symbols:
0x100003F20\t0x00000008\t[  2] _lnv_version
0x100007A10\t0x00000035\t[  2] literal string: %s: too long for lnv_json_parse and lnv_fs_copy_file\n

# Dead Stripped Symbols:
<<dead>>\t0x000005D0\t[  3] _lnv_json_parse
<<dead>>\t0x0000002C\t[  4] _lnv_json_writer_init
"""
APPLE_USED = """\
0x100003F30\t0x000005D0\t[  3] _lnv_json_parse
0x100004500\t0x0000002C\t[  4] _lnv_json_writer_init
0x100004530\t0x00000100\t[  5] _lnv_file_path_normalize
0x100004630\t0x00000100\t[  6] _lnv_str_cmp_natural
0x100004710\t0x00000010\t[  6] _lnv_url_parse
0x100004720\t0x00000010\t[  6] _lnv_mime_from_data
0x100004730\t0x00000100\t[  7] _lnv_fs_stat
0x100004830\t0x00000100\t[  8] _lnv_fs_current_dir
0x100004930\t0x00000100\t[  9] _lnv_os_resolve_
0x100004A30\t0x00000100\t[ 10] _lnv_fs_copy_file
0x100004B30\t0x00000100\t[ 11] _lnv_fs_remove_tree
0x100004C30\t0x00000100\t[ 12] _lnv_date_time_format
""" + APPLE_UNUSED


RENDER2D_NAMES = ("lnv_r2d_fx_paint_", "lnv_canvas_stroke_shape", "lnv_canvas_fill_shape", "lnv_canvas_draw_mesh_gradient",
                  "lnv_canvas_push_blend_layer", "lnv_canvas_draw_border", "lnv_canvas_push_edge_fade", "lnv_canvas_stroke_curves",
                  "lnv_canvas_draw_text_layout_ex", "lnv_text_layout_piece_count", "lnv_particles_create", "lnv_particle_homes_from_path",
                  "lnv_particle_homes_from_pixels", "lnv_particle_homes_from_text", "lnv_filter_custom", "lnv_effect_wave",
                  "lnv_filter_color_lut_code", "lnv_filter_outline_code", "lnv_filter_bloom_code",
                  "lnv_canvas_push_warp_layer", "lnv_render2d_image_create_hdr", "lnv_r2d_yuv_begin_", "lnv_drawing_create")
UI_NAMES = RENDER2D_NAMES + tuple(f"lnv_ui_register_widget_{n}" for n in (
    "effect_text", "animated_image", "particle_view", "tilt_view", "mirror_view", "glass_view")) + ("lnv_ui_enable_machines_", "lnv_ui_prepare_use_")


class TestCheckUnusedParts(unittest.TestCase):
    def test_parts_that_stay_out(self) -> None:
        for unused, used in ((MSVC_UNUSED, MSVC_USED), (GNU_UNUSED, GNU_USED), (APPLE_UNUSED, APPLE_USED)):
            self.assertEqual(guard.check(unused, used), [])

    def test_part_that_is_linked_anyway(self) -> None:
        for used in (MSVC_USED, GNU_USED, APPLE_USED):
            errors = guard.check(used, used)
            self.assertEqual(len(errors), len(guard.PARTS), errors)
            self.assertTrue(all("does not use it" in e for e in errors), errors)

    def test_part_that_cannot_be_seen(self) -> None:
        for unused in (MSVC_UNUSED, GNU_UNUSED, APPLE_UNUSED):
            errors = guard.check(unused, unused)
            self.assertEqual(len(errors), len(guard.PARTS), errors)
            self.assertTrue(all("cannot see it" in e for e in errors), errors)

    def test_parts_of_render2d(self) -> None:
        parts = guard.ALL_PARTS["render2d"]
        used = MSVC_UNUSED + "".join(f" 0001:0000{i:04x}  {name}  0000000140001000 f  x.obj\n" for i, name in enumerate(RENDER2D_NAMES))
        self.assertEqual(guard.check(MSVC_UNUSED, used, parts), [])
        self.assertEqual(len(guard.check(used, used, parts)), len(parts))
        self.assertEqual(len(guard.check(MSVC_UNUSED, MSVC_UNUSED, parts)), len(parts))

    def test_parts_of_drawings(self) -> None:
        """A picture with a stretched gradient may have the shader for such fills, but not the one for dashes, or the blend modes."""
        fills = MSVC_UNUSED + " 0001:00000001  lnv_canvas_fill_shape  0000000140001000 f  x.obj\n"
        used = fills + "".join(f" 0001:0000100{i}  {name}  0000000140001000 f  x.obj\n" for i, name in enumerate(
            ("lnv_canvas_stroke_shape", "lnv_canvas_push_blend_layer")))
        self.assertEqual(guard.check(fills, used, guard.ALL_PARTS["drawing_fills"]), [])
        self.assertEqual(len(guard.check(used, used, guard.ALL_PARTS["drawing_fills"])), 2)
        self.assertTrue(any("fills with patterns" in e for e in guard.check(fills, used, guard.ALL_PARTS["drawing"])))

    def test_parts_of_layouts(self) -> None:
        """A program that has not enabled the state machines, and one that has only compiled layouts."""
        def line(name):
            return f" 0001:00000100       {name}             0000000140001100 f   x.c.obj\n"
        without = MSVC_UNUSED + line("lnvl_sema_analyze_with_") + line("lnvl_binary_decode_with_") + line("lnv_ui_machine_bridge_")
        machines = line("lnv_ui_enable_machines_") + line("lnvl_binary_machines_")
        both = without + machines + line("sema_parse_machine_")
        parts, binary = guard.FUNCTION_PARTS["layout"], guard.FUNCTION_PARTS["layout_binary"]
        self.assertEqual(guard.check(without, both, parts), [])
        self.assertEqual(len(guard.check(both, both, parts)), 3)
        self.assertEqual(guard.check(MSVC_UNUSED + machines, both, binary), [])
        self.assertEqual(len(guard.check(both, both, binary)), 1)

    def test_groups_of_widgets(self) -> None:
        """The names come from the comments in ui.h."""
        def line(name):
            return f" 0001:00000100       {name}             0000000140001100 f   x.c.obj\n"
        self.assertEqual(list(guard.WIDGET_GROUPS), ["LNV_WIDGETS_LAYOUT", "LNV_WIDGETS_BASIC", "LNV_WIDGETS_EXTENDED", "LNV_WIDGETS_PRO"])
        for group, last in (("LAYOUT", "scroll_view"), ("BASIC", "text_field"), ("EXTENDED", "video_view"), ("PRO", "menu_bar")):
            self.assertRegex(f" lnv_ui_register_widget_{last} ", guard.WIDGET_GROUPS[f"LNV_WIDGETS_{group}"])
        layout, basic = guard.FUNCTION_PARTS["ui_layout_only"], guard.FUNCTION_PARTS["ui_basic_only"]
        without = MSVC_UNUSED + line("lnv_ui_register_widget_row") + line("lnv_ui_register_widget_scroll_view")
        with_basic = without + line("lnv_ui_register_widget_check_box")
        every = with_basic + line("lnv_ui_register_widget_split_view") + line("lnv_ui_register_widget_table_view") + line("lnv_r2d_wave_strips_")
        for prefix in ("wtf", "wta", "wlv", "wtab", "wds", "wtlb", "wstb", "wsv", "wmb"):
            every += line(f"lnv_{prefix}_init_")
        self.assertEqual(guard.check(without, every, layout), [])
        self.assertEqual(guard.check(with_basic, every, basic), [])
        self.assertEqual(len(guard.check(with_basic, every, layout)), 1)
        self.assertEqual(len(guard.check(every, every, basic)), 3 + 8)
        self.assertEqual(guard.check(with_basic + line("lnv_wtf_draw_") + line("lnv_wmb_edit_"), every, basic), [])
        self.assertEqual(len(guard.check(with_basic + line("lnv_wtf_draw_"), every, layout)), 2)
        self.assertEqual(len(guard.check(with_basic + line("lnv_wlv_flush_models_"), every, basic)), 1)
        self.assertEqual(len(guard.check(with_basic + line("lnv_r2d_kept_wave_"), every, basic)), 1)
        self.assertEqual(len(guard.check(without + line("lnv_ui_register_pro_widgets"), every, basic)), 1)

    def test_parts_of_3d(self) -> None:
        def line(name):
            return f" 0001:00000100       {name}             0000000140001100 f   x.c.obj\n"
        widgets = MSVC_UNUSED + line("lnv_ui_create")
        scene = MSVC_UNUSED + line("lnv_s3d_create") + line("lnv_r3d_create")
        both = widgets + scene + line("lnv_ui_register_widget_viewport3d")
        self.assertEqual(guard.check(widgets, both, guard.ALL_PARTS["viewport3d"]), [])
        self.assertEqual(guard.check(scene, both, guard.ALL_PARTS["viewport3d_control"]), [])
        self.assertEqual(len(guard.check(both, both, guard.ALL_PARTS["viewport3d"])), 3)
        self.assertEqual(len(guard.check(both, both, guard.ALL_PARTS["viewport3d_control"])), 2)

    def test_single_functions(self) -> None:
        with tempfile.TemporaryDirectory() as folder:
            used = "".join(f" 0001:00000100       {n}  0000000140001100 f   x.c.obj\n" for n in UI_NAMES)
            u, w = pathlib.Path(folder, "unused.map"), pathlib.Path(folder, "used.map")
            u.write_text(MSVC_UNUSED + " 0001:00000200       lnv_ui_prepare_use_  0000000140001200 f   ui.c.obj\n", encoding="utf-8")
            w.write_text(MSVC_UNUSED + used, encoding="utf-8")
            args = ["--of", "ui", "--unused-map", str(u), "--used-map", str(w)]
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(guard.main(args), 0)
                self.assertEqual(guard.main(args + ["--functions=1"]), 1)
            self.assertIn("lnv_ui_prepare_use_", err.getvalue())

    def test_text_effects_without_the_public_function(self) -> None:
        """EffectText calls what is behind lnv_canvas_draw_text_layout_ex: if Text did so as well, every program would have it."""
        for of in ("render2d", "ui"):
            for name in ("lnv_r2d_draw_text_ex_", "lnv_text_layout_visit_pieces_"):
                errors = guard.check(MSVC_UNUSED + f" 0001:00000999  {name}  0000000140001000 f  x.obj\n", MSVC_UNUSED, guard.ALL_PARTS[of])
                self.assertTrue(any(f"'{name}' is linked" in e for e in errors), errors)

    def test_names_of_strings(self) -> None:
        """clang-cl keeps the messages of a whole object file in a Debug build; the name of a string has the beginning of its text."""
        text = " 0002:00000999  ??_C@_0DM@LNOGAKPD@lnv_date_time_format?3?5out?5of?5memory@  0000000140001000  x.obj\n"
        self.assertEqual(guard.check(MSVC_UNUSED + text, MSVC_USED), [])
        self.assertTrue(guard.check(MSVC_UNUSED + text.replace("??_C@_0DM@LNOGAKPD@", "").replace("?3?5out?5of?5memory@", ""), MSVC_USED))

    def test_linux_drag_out(self) -> None:
        """Linux programs that never start a drag must not link X11/Wayland drag-out functions (KI-2408)."""
        def sec(name):
            return f" .text.{name}\n                0x0000000000002000      0x100 liblunivect_platform.a(drag.c.o)\n"
        names = ("lnv_x11_handle_motion_", "lnv_x11_find_target_at_", "lnv_wl_drain_lazy_sends_")
        without = GNU_UNUSED
        with_drag = GNU_UNUSED + "".join(sec(n) for n in names)
        parts = guard.FUNCTION_PARTS["linux_drag_out"]
        self.assertEqual(guard.check(without, with_drag, parts), [])
        self.assertEqual(len(guard.check(with_drag, with_drag, parts)), 3)
        self.assertEqual(len(guard.check(without, without, parts)), 3)
        for leaked in names:
            errors = guard.check(without + sec(leaked), with_drag, parts)
            self.assertEqual(len(errors), 1, errors)
            self.assertIn(leaked, errors[0])
        with tempfile.TemporaryDirectory() as folder:
            u, w = pathlib.Path(folder, "u.map"), pathlib.Path(folder, "w.map")
            u.write_text(without + sec(names[0]), encoding="utf-8")
            w.write_text(with_drag, encoding="utf-8")
            args = ["--of", "linux_drag_out", "--unused-map", str(u), "--used-map", str(w)]
            with contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()) as err:
                self.assertEqual(guard.main(args), 0)
                self.assertEqual(guard.main(args + ["--functions=1"]), 1)
            self.assertIn(names[0], err.getvalue())

    def test_wrong_file(self) -> None:
        self.assertTrue(any("right file" in e for e in guard.check("", MSVC_USED)))
        self.assertTrue(any("right file" in e for e in guard.check(MSVC_UNUSED, "")))


if __name__ == "__main__":
    unittest.main()
