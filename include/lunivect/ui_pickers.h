/*
 * Lunivect UI - choosing dates and times (RFC-0041 §5..§7).
 * SPDX-License-Identifier: MIT
 *
 * How a language writes dates is not known here: call lnv_app_set_date_language once (or lnv_ui_set_date_style with your own
 * style), otherwise the controls use English names and the order of ISO 8601.
 * @stability experimental
 */
#ifndef LUNIVECT_UI_PICKERS_H
#define LUNIVECT_UI_PICKERS_H

#include "lunivect/core/date.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

/**
 * How the date controls of `ui` write dates; they are laid out again. Without this call they use lnv_date_style_default().
 * The `lang` property does not change it.
 * @param style NULL: back to the default.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a string is NULL, not UTF-8 or longer than 256 bytes; a pattern lacks a part or
 *         has an unknown letter; `date` has names), LNV_ERR_PRECONDITION (the UI can only be read now),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD. On error the style that was there stays.
 * @ownership Copies `style` and its strings.
 * @thread ui-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_ui_set_date_style(LnvUi *ui, const LnvDateStyle *style);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_PICKERS_H */
