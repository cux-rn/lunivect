/*
 * Lunivect UI core tests entry point (T2-UI-01, RFC-0011).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"

LNV_DECLARE_SUITE(ui_core)
LNV_DECLARE_SUITE(ui_style)
LNV_DECLARE_SUITE(ui_anim)
LNV_DECLARE_SUITE(ui_read_only)
LNV_DECLARE_SUITE(ui_layout)
LNV_DECLARE_SUITE(ui_events)
LNV_DECLARE_SUITE(ui_custom)
LNV_DECLARE_SUITE(ui_area)
LNV_DECLARE_SUITE(ui_scroll)
LNV_DECLARE_SUITE(ui_touch)
LNV_DECLARE_SUITE(ui_binding)
LNV_DECLARE_SUITE(ui_popup)
LNV_DECLARE_SUITE(ui_semantics)
LNV_DECLARE_SUITE(ui_semantics_ex)
LNV_DECLARE_SUITE(ui_draw)
LNV_DECLARE_SUITE(ui_effects)
LNV_DECLARE_SUITE(ui_drag)
LNV_DECLARE_SUITE(ui_reorder)
LNV_DECLARE_SUITE(ui_reorder_tabs)
LNV_DECLARE_SUITE(ui_reorder_tree)
LNV_DECLARE_SUITE(ui_widgets_basic)
LNV_DECLARE_SUITE(ui_widgets_controls)
LNV_DECLARE_SUITE(ui_widgets_media)
LNV_DECLARE_SUITE(ui_widgets_extended)
LNV_DECLARE_SUITE(ui_widgets_overlays)
LNV_DECLARE_SUITE(ui_video_view)
LNV_DECLARE_SUITE(ui_widgets_pro)
LNV_DECLARE_SUITE(ui_widgets_tiles)
LNV_DECLARE_SUITE(ui_widgets_date)
LNV_DECLARE_SUITE(ui_widgets_color)
LNV_DECLARE_SUITE(ui_widgets_font)
LNV_DECLARE_SUITE(ui_widget_reentry)
LNV_DECLARE_SUITE(ui_widget_rows)
LNV_DECLARE_SUITE(ui_text_props)
LNV_DECLARE_SUITE(ui_viewports)
LNV_DECLARE_SUITE(ui_reentrancy_matrix)
LNV_DECLARE_SUITE(ui_event_invariants)
LNV_DECLARE_SUITE(ui_workbench_p1)
LNV_DECLARE_SUITE(ui_workbench_p2)
LNV_DECLARE_SUITE(ui_menu_bar)
LNV_DECLARE_SUITE(ui_workbench_p3)
LNV_DECLARE_SUITE(ui_workbench_p4)

static const LnvTestSuiteRef g_suites[] = {
    LNV_SUITE_REF(ui_core),
    LNV_SUITE_REF(ui_style),
    LNV_SUITE_REF(ui_anim),
    LNV_SUITE_REF(ui_read_only),
    LNV_SUITE_REF(ui_layout),
    LNV_SUITE_REF(ui_events),
    LNV_SUITE_REF(ui_custom),
    LNV_SUITE_REF(ui_area),
    LNV_SUITE_REF(ui_scroll),
    LNV_SUITE_REF(ui_touch),
    LNV_SUITE_REF(ui_binding),
    LNV_SUITE_REF(ui_popup),
    LNV_SUITE_REF(ui_semantics),
    LNV_SUITE_REF(ui_semantics_ex),
    LNV_SUITE_REF(ui_draw),
    LNV_SUITE_REF(ui_effects),
    LNV_SUITE_REF(ui_drag),
    LNV_SUITE_REF(ui_reorder),
    LNV_SUITE_REF(ui_reorder_tabs),
    LNV_SUITE_REF(ui_reorder_tree),
    LNV_SUITE_REF(ui_widgets_basic),
    LNV_SUITE_REF(ui_widgets_controls),
    LNV_SUITE_REF(ui_widgets_media),
    LNV_SUITE_REF(ui_widgets_extended),
    LNV_SUITE_REF(ui_widgets_overlays),
    LNV_SUITE_REF(ui_video_view),
    LNV_SUITE_REF(ui_widgets_pro),
    LNV_SUITE_REF(ui_widgets_tiles),
    LNV_SUITE_REF(ui_widgets_date),
    LNV_SUITE_REF(ui_widgets_color),
    LNV_SUITE_REF(ui_widgets_font),
    LNV_SUITE_REF(ui_widget_reentry),
    LNV_SUITE_REF(ui_widget_rows),
    LNV_SUITE_REF(ui_text_props),
    LNV_SUITE_REF(ui_viewports),
    LNV_SUITE_REF(ui_reentrancy_matrix),
    LNV_SUITE_REF(ui_event_invariants),
    LNV_SUITE_REF(ui_workbench_p1),
    LNV_SUITE_REF(ui_workbench_p2),
    LNV_SUITE_REF(ui_menu_bar),
    LNV_SUITE_REF(ui_workbench_p3),
    LNV_SUITE_REF(ui_workbench_p4),
};

int main(int argc, char **argv)
{
    return lnv_test_run(g_suites, sizeof(g_suites) / sizeof(g_suites[0]), argc, argv);
}
