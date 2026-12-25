/*
 * Lunivect UI - internal: the LnvDateStyle of a UI (RFC-0041 section 5).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_UI_DATE_STYLE_H
#define LUNIVECT_UI_DATE_STYLE_H

#include "../core/date_pattern.h"
#include "lunivect/ui_pickers.h"
#include "ui_internal.h"

LNV_EXTERN_C_BEGIN

LNV_INLINE const LnvDateStyle *lnv_ui_date_style_(const LnvUi *ui)
{
    return ui->date_style != NULL ? &ui->date_style->style : lnv_date_style_default();
}

/* First step: check and copy `style` (NULL: the default). Second step: use the copy, or throw it away. app.c does the first
 * step for all windows before the second one. */
LnvResult lnv_ui_date_style_prepare_(LnvUi *ui, const LnvDateStyle *style, const char *fn);
void lnv_ui_date_style_finish_(LnvUi *ui, bool use);

LNV_EXTERN_C_END

#endif /* LUNIVECT_UI_DATE_STYLE_H */
