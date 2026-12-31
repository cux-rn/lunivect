/*
 * Lunivect UI - registers the widgets of LNV_WIDGETS_PRO (RFC-0011 §6, KI-2276).
 * SPDX-License-Identifier: MIT
 */
#include "../ui_internal.h"

LnvResult lnv_ui_register_pro_widgets(LnvUi *ui)
{
    static LnvResult (*const fns[13])(LnvUi *) = {
        lnv_ui_register_widget_text_area, lnv_ui_register_widget_combo_box, lnv_ui_register_widget_toast,
        lnv_ui_register_widget_spin_box, lnv_ui_register_widget_rich_text, lnv_ui_register_widget_tree_view,
        lnv_ui_register_widget_table_view, lnv_ui_register_widget_property_grid, lnv_ui_register_widget_dock_space,
        lnv_ui_register_widget_tool_bar, lnv_ui_register_widget_status_bar, lnv_ui_register_widget_command_palette,
        lnv_ui_register_widget_menu_bar,
    };
    return lnv_uireg_register_group_(ui, fns, 13u, "lnv_ui_register_pro_widgets");
}
