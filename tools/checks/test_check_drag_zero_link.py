#!/usr/bin/env python3
"""Unit tests for tools/checks/check_drag_zero_link.py (T5-REF-01)."""
import pathlib
import sys
import unittest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import check_drag_zero_link as guard

MSVC = " 0001:00004000       lnv_ui_create              0000000140005000 f   lunivect_ui:ui_tree.c.obj\n"
MSVC_DATE = " 0001:00006000       lnv_platform_date_style    0000000140007000 f   lunivect_platform:date_style.c.obj\n"
MSVC_COLOR = " 0001:00007000       lnv_wclr_set_host_         0000000140008000 f   lunivect_ui:widget_color_picker.c.obj\n"
MSVC_FONT = " 0001:00008000       lnv_wfont_draw_row_        0000000140009000 f   lunivect_ui:widget_font_picker.c.obj\n"
MSVC_AREA = " 0001:00009000       lnv_uiarea_place_          000000014000a000 f   lunivect_ui:widget_scroll_area.c.obj\n"
MSVC_ZOOM = " 0001:0000b000       lnv_uizoom_step_           000000014000c000 f   lunivect_ui:widget_zoom_area.c.obj\n"
MSVC_DOCK = " 0001:0000c000       lnv_wds_settle_            000000014000d000 f   lunivect_ui:widget_dock_space.c.obj\n"
MSVC_ASK = " 0001:0000a000       lnv_uicus_scale_           000000014000b000 f   lunivect_ui:ui_custom.c.obj\n"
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
            self.assertEqual(len(guard.check(text, True)), len(guard.PARTS))

    def test_text_of_a_string(self):
        for name in ("lnv_platform_start_drag", "lnv_uidrag_step_"):
            text = APPLE_GONE.replace("\n# Dead", f"0x100002000\t0x00000040\t[  3] literal string: {name}: the host provides none\n\n# Dead")
            self.assertEqual(guard.check(text, False), [])
            self.assertEqual(len(guard.check(text.replace("literal string: ", "_"), False)), 1)

    def test_present(self):
        gnu = GNU_GONE + " .text.lnv_uidrag_step_\n                0x0000000000402000      0x1f2 libui.a(ui_drag.c.o)\n"
        apple = APPLE_GONE.replace("\n# Dead", "0x100002000\t0x00000100\t[  9] _lnv_uidrag_step_\n\n# Dead")
        for text in (MSVC + MSVC_DRAG, gnu, apple):
            self.assertIn("lnv_uidrag_step_", guard.check(text, False)[0])
            self.assertEqual(len(guard.check(text, False)), 1)
            self.assertEqual(guard.check(text, True), [f"no name of {what} is in the map of a program that uses it"
                                                       for what in guard.PARTS if what != "drag and drop"])
        self.assertEqual(guard.check(MSVC + MSVC_DRAG + MSVC_DATE + MSVC_COLOR + MSVC_FONT + MSVC_AREA + MSVC_ZOOM + MSVC_DOCK + MSVC_ASK,
                                     True), [])
        self.assertEqual(guard.check(MSVC + MSVC_ZOOM, False),
                         ["content that can be zoomed is linked into a program that does not use it: lnv_uizoom_step_"])

    def test_docking(self):
        for name in ("lnv_wds_settle_", "lnv_wdd_begin_", "lnv_uiguide_begin_", "lnv_dock_space_add_panel"):
            self.assertEqual(guard.check(MSVC + MSVC_DOCK.replace("lnv_wds_settle_", name), False),
                             [f"panels that dock is linked into a program that does not use it: {name}"])
        for name in ("lnv_dock_measure_", "lnv_dock_arrange_"):      # the Dock that only lays out
            self.assertEqual(guard.check(MSVC + MSVC_DOCK.replace("lnv_wds_settle_", name), False), [], name)

    def test_each_part_by_itself(self):
        self.assertEqual(guard.check(MSVC + MSVC_DATE, False),
                         ["choosing dates is linked into a program that does not use it: lnv_platform_date_style"])
        self.assertEqual(guard.check(MSVC + MSVC_DATE + MSVC_COLOR + MSVC_FONT + MSVC_AREA + MSVC_ZOOM + MSVC_DOCK + MSVC_ASK, True),
                         ["no name of drag and drop is in the map of a program that uses it"])
        for name in ("lnv_date_time_format", "lnv_uidate_copy_", "lnv_wcal_measure_", "lnv_wdtp_key_", "lnv_calendar_set_date"):
            self.assertEqual(len(guard.check(MSVC + MSVC_DATE.replace("lnv_platform_date_style", name), False)), 1, name)
        for name in ("lnv_app_set_date_language_x", "lnv_update_", "xlnv_date_is_valid"):   # not these
            self.assertEqual(guard.check(MSVC + MSVC_DATE.replace("lnv_platform_date_style", name), False), [], name)

        for name in ("lnv_wclr_hsva_", "lnv_wwell_open_", "lnv_color_picker_set_swatches", "lnv_ui_register_widget_color_well_x"):
            found = guard.check(MSVC + MSVC_COLOR.replace("lnv_wclr_set_host_", name), False)
            want = [] if name.startswith("lnv_ui_") else [f"choosing colors is linked into a program that does not use it: {name}"]
            self.assertEqual(found, want)
        for name in ("lnv_wfont_make_", "lnv_font_family_list_create", "lnv_font_family_x"):
            found = guard.check(MSVC + MSVC_FONT.replace("lnv_wfont_draw_row_", name), False)
            want = [] if name.endswith("_x") else [f"choosing fonts is linked into a program that does not use it: {name}"]
            self.assertEqual(found, want)
        for name in ("lnv_uiarea_rests_", "lnv_scroll_area_reveal", "lnv_uiscroll_follow_", "lnv_uiscroll_step_", "lnv_scroll_view_scroll_to"):
            found = guard.check(MSVC + MSVC_AREA.replace("lnv_uiarea_place_", name), False)
            want = [] if name in ("lnv_uiscroll_step_", "lnv_scroll_view_scroll_to") else \
                [f"scrolling in widgets of an application is linked into a program that does not use it: {name}"]
            self.assertEqual(found, want)

        for name in ("lnv_uicus_timer_", "lnv_uisem_notify_states_", "lnv_ui_get_clipboard_text", "lnv_node_semantics_changed", "lnv_widget_set_timer",
                     "lnv_key_mods_normalize", "lnv_node_text_style", "lnv_uisem_notify_state_", "lnv_ui_check_not_asking_", "lnv_widget_request_timer"):
            found = guard.check(MSVC + MSVC_ASK.replace("lnv_uicus_scale_", name), False)
            want = [] if name in ("lnv_uisem_notify_state_", "lnv_ui_check_not_asking_", "lnv_widget_request_timer") else \
                [f"what widgets of an application call is linked into a program that does not use it: {name}"]
            self.assertEqual(found, want)

    def test_parts_of_the_platform(self):
        parts = {
            "the lazy clipboard": ("lnv_platform_clipboard_set_offer", "lnv_clip_offer_end_", "lnv_clip_read_done_", "lnv_win32_clip_offer_put_"),
            "receiving the drags of other programs": ("lnv_platform_set_drop_handler", "lnv_w32i_drop_"),
            "HTML and files for other programs": ("lnv_clip_html_find_", "lnv_clip_files_decode_"),
            "widgets of an application in layouts": ("lnv_layout_schema_create", "lnv_layout_schema_write_json", "lnvl_schema_write_json",
                                                     "lnvl_app_schema_init", "lnvl_app_schema_add_prop"),
            "reading and writing JSON": ("lnv_json_writer_init", "lnv_json_parse", "lnvl_widgets_add_json"),
            "giving a drag to the system": ("lnv_platform_start_drag", "lnv_w32d_outcome_", "lnv_app_drag_image_draw_"),
        }
        self.assertEqual(set(parts), set(guard.NOT_IN_UI))
        for what, names in parts.items():
            for name in names:
                text = MSVC + f" 0001:00009000       {name} 000000014000a000 f   lunivect_platform:x.c.obj\n"
                self.assertEqual(guard.check(text, False), [f"{what} is linked into a program that does not use it: {name}"])
        for name in ("lnv_platform_clipboard_set_text", "lnv_win32_clip_read_", "lnv_clip_dib_prefix_",   # every program can have these
                     "lnv_layout_schema_release", "lnvl_app_schema_free",   # and these every one that reads layouts
                     "lnv_w32d_shell_unbind_", "$chain$4$lnv_w32d_shell_unbind_",
                     "??_C@_0DJ@NCEHIBBO@lnv_platform_start_drag?3?5the?5ho@"):
            self.assertEqual(guard.check(MSVC + f" 0001:00009000       {name} 000000014000a000 f   lunivect_platform:x.c.obj\n", False), [])

    def test_reads_layouts(self):
        for name in ("lnv_date_time_parse", "lnv_date_is_valid", "lnv_date_days_in_month"):
            text = MSVC + MSVC_DATE.replace("lnv_platform_date_style", name)
            self.assertEqual(guard.check(text, False, True), [], name)
            self.assertEqual(len(guard.check(text, False)), 1, name)
            text += MSVC_DATE.replace("lnv_platform_date_style", "lnv_date_time_format")   # that is a control
            self.assertEqual(guard.check(text, False, True), ["choosing dates is linked into a program that does not use it: lnv_date_time_format"], name)
        self.assertEqual(len(guard.check(MSVC + MSVC_DATE + MSVC_DRAG, False, True)), 2)

    def test_wrong_map(self):
        for present in (False, True):
            self.assertEqual(len(guard.check("", present)), 1)
            self.assertEqual(len(guard.check(" lnv_ui_create_floating_window \n", present)), 1)
        self.assertEqual(guard.main([str(pathlib.Path(__file__).parent / "no-such.map")]), 1)


if __name__ == "__main__":
    unittest.main()
