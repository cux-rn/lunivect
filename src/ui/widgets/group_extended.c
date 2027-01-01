/*
 * Lunivect UI - registers the widgets of LNV_WIDGETS_EXTENDED (RFC-0011 §6, KI-2276).
 * SPDX-License-Identifier: MIT
 */
#include "../ui_internal.h"

LnvResult lnv_ui_register_extended_widgets(LnvUi *ui)
{
    static LnvResult (*const fns[8])(LnvUi *) = {
        lnv_ui_register_widget_list_view, lnv_ui_register_widget_split_view, lnv_ui_register_widget_menu,
        lnv_ui_register_widget_menu_item, lnv_ui_register_widget_menu_separator, lnv_ui_register_widget_dialog,
        lnv_ui_register_widget_tab_view, lnv_ui_register_widget_video_view,
    };
    return lnv_uireg_register_group_(ui, fns, 8u, "lnv_ui_register_extended_widgets");
}
