/*
 * Lunivect UI - registers the widgets of LNV_WIDGETS_BASIC (RFC-0011 §6, KI-2276).
 * SPDX-License-Identifier: MIT
 */
#include "../ui_internal.h"

LnvResult lnv_ui_register_basic_widgets(LnvUi *ui)
{
    static LnvResult (*const fns[14])(LnvUi *) = {
        lnv_ui_register_widget_panel, lnv_ui_register_widget_window, lnv_ui_register_widget_text,
        lnv_ui_register_widget_icon, lnv_ui_register_widget_button, lnv_ui_register_widget_image,
        lnv_ui_register_widget_canvas, lnv_ui_register_widget_check_box, lnv_ui_register_widget_radio_button,
        lnv_ui_register_widget_switch, lnv_ui_register_widget_progress_bar, lnv_ui_register_widget_slider,
        lnv_ui_register_widget_tooltip, lnv_ui_register_widget_text_field,
    };
    return lnv_uireg_register_group_(ui, fns, 14u, "lnv_ui_register_basic_widgets");
}
