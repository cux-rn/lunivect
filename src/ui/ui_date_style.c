/*
 * Lunivect UI - how the date controls of a UI write dates (RFC-0041 section 5).
 * SPDX-License-Identifier: MIT
 *
 * One block holds the style and its strings. Making it and putting it in place are two steps, so that LnvApp can change all
 * windows or none.
 */
#include "ui_date_style.h"

#include <string.h>

/* A copy of `style`, which is checked. The UI keeps the style that it has. */
static LnvResult lnv_uidate_copy_(LnvUi *ui, const LnvDateStyle *style, const char *fn, LnvUiDateStyle_ **out)
{
    size_t bytes = sizeof(LnvUiDateStyle_), len;
    LnvUiDateStyle_ *copy;
    char *text;
    uint32_t i;
    *out = NULL;
    if (style == NULL) return LNV_OK;
    if (!LNV_DESC_HAS(style, LnvDateStyle, time_seconds) || style->first_day_of_week > LNV_WEEKDAY_SATURDAY) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: size or first_day_of_week is wrong", fn);
    }
    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) {
        const char *s = lnv_date_style_string_(style, i);
        if (!lnv_date_style_string_ok_(i, s)) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "%s: %s is wrong (string %u of the style)", fn, i < LNV_DATE_STR_DATE_ ? "a name" : "a pattern", (unsigned)i);
        }
        bytes += strlen(s) + 1u;   /* at most 45 * 257 */
    }
    copy = (LnvUiDateStyle_ *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvUiDateStyle_));
    if (copy == NULL) return lnv_ui_fail_(ui, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(copy, 0, sizeof(*copy));
    copy->bytes = bytes;
    copy->style.size = (uint32_t)sizeof(LnvDateStyle);
    copy->style.first_day_of_week = style->first_day_of_week;
    text = (char *)(copy + 1);
    for (i = 0u; i < LNV_DATE_STR_COUNT_; ++i) {
        const char *s = lnv_date_style_string_(style, i);
        len = strlen(s) + 1u;
        memcpy(text, s, len);
        lnv_date_style_set_string_(&copy->style, i, text);
        text += len;
    }
    *out = copy;
    return LNV_OK;
}

static void lnv_uidate_free_(LnvUi *ui, LnvUiDateStyle_ *style)
{
    if (style != NULL) lnv_free(ui->alloc, style, style->bytes, LNV_ALIGNOF(LnvUiDateStyle_));
}

LnvResult lnv_ui_date_style_prepare_(LnvUi *ui, const LnvDateStyle *style, const char *fn)
{
    LnvUiDateStyle_ *next = NULL;
    LnvResult r = lnv_ui_check_mutable_(ui, fn);
    if (r == LNV_OK) r = lnv_uidate_copy_(ui, style, fn, &next);
    if (r != LNV_OK) return r;
    lnv_uidate_free_(ui, ui->date_style_next);
    ui->date_style_next = next;
    return LNV_OK;
}

void lnv_ui_date_style_finish_(LnvUi *ui, bool use)
{
    uint32_t cursor = 0u;
    uint64_t raw = 0u;
    void *payload = NULL;
    if (!use) {
        lnv_uidate_free_(ui, ui->date_style_next);
        ui->date_style_next = NULL;
        return;
    }
    lnv_uidate_free_(ui, ui->date_style);
    ui->date_style = ui->date_style_next;
    ui->date_style_next = NULL;
    while (lnv_handle_table_next(&ui->nodes, &cursor, &raw, &payload)) {
        LnvUiNode_ *n = (LnvUiNode_ *)payload;
        const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
        if (cls == NULL || !cls->uses_date_style) continue;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
        if (n->widget_id == LNV_WIDGET_CALENDAR) lnv_uisem_notify_name_(ui, lnv_semantic_id_node(n->self_handle));   /* its title */
        else lnv_uisem_notify_value_(ui, lnv_semantic_id_node(n->self_handle));
    }
}

LnvResult lnv_ui_set_date_style(LnvUi *ui, const LnvDateStyle *style)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_date_style_prepare_(ui, style, "lnv_ui_set_date_style");
    if (r == LNV_OK) lnv_ui_date_style_finish_(ui, true);
    return r;
}
