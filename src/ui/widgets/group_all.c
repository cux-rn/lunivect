/*
 * Lunivect UI - lnv_ui_register_builtin_widgets as a function, with all four groups, for other languages and for pointers to it (RFC-0011 §6, KI-2276).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui.h"

LnvResult (lnv_ui_register_builtin_widgets)(LnvUi *ui, uint32_t groups)
{
    return lnv_ui_register_widget_groups_(ui, groups);
}
