/*
 * Lunivect UI - functions for widgets that an application writes itself (include/lunivect/ui_custom.h, RFC-0043 §6, §8.1, §10):
 * what they can ask the UI for, and what they can tell it. Each is a thin layer over what the built-in widgets use, and a program
 * that does not call it does not have it. ScrollArea is in widgets/widget_scroll_area.c.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/ui_custom.h"
#include "ui_internal.h"
#include "widgets/widget_common.h"

#include <math.h>
#include <string.h>

LnvResult lnv_ui_check_not_asking_(const LnvUi *ui, const char *fn, LnvNode arranged)
{
    LnvResult r = lnv_ui_enter_(ui, fn);
    if (r != LNV_OK) return r;
    if (ui->callback_depth >= LNV_UI_ASKING_) {
        return lnv_ui_fail_(ui, LNV_ERR_PRECONDITION, "%s: called in a callback that only reads", fn);
    }
    if (arranged.id != 0u && ui->layout_phase == 2u && ui->layout_active_node.id == arranged.id && !ui->in_draw &&
        ui->read_only_depth == 0u) {
        return LNV_OK;
    }
    return lnv_ui_check_mutable_(ui, fn);
}

/* ==== What a widget can ask for (RFC-0043 §6) ================================================ */

LnvTextEngine *lnv_ui_text_engine(const LnvUi *ui)
{
    return ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK ? ui->text : NULL;
}

LnvFontCollection *lnv_ui_fonts(const LnvUi *ui)
{
    return ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK ? ui->fonts : NULL;
}

int64_t lnv_ui_time_ns(const LnvUi *ui)
{
    return ui != NULL && lnv_context_check_thread(ui->ctx) == LNV_OK && ui->has_frame ? ui->frame.time_ns : 0;
}

/* lnv_ui_effective_content_scale_ is that of the window that is laid out or drawn just now, and a widget can ask about a node in
 * another one. */
static float lnv_uicus_scale_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvViewportId viewport = lnv_ui_node_viewport_(ui, n->self_handle);
    const LnvUiViewport_ *slot = viewport != LNV_VIEWPORT_MAIN ? lnv_ui_viewport_find_const_(ui, viewport) : NULL;
    if (slot != NULL && slot->metrics.content_scale > 0.0f) return slot->metrics.content_scale;
    while (n->parent.id != 0u) {
        const LnvUiNode_ *p = lnv_ui_get_node_(ui, n->parent);
        if (p == NULL) break;
        n = p;
    }
    if ((n->flags & (LNV_UI_NODE_FLAG_ROOT | LNV_UI_NODE_FLAG_POPUP_ROOT)) != 0u) {
        return ui->has_frame && ui->frame.content_scale > 0.0f ? ui->frame.content_scale : 1.0f;
    }
    return lnv_ui_effective_content_scale_(ui, n->self_handle); /* in no window, such as the picture of what is dragged */
}

float lnv_node_content_scale(const LnvUi *ui, LnvNode node)
{
    const LnvUiNode_ *n;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return 1.0f;
    n = lnv_ui_get_node_(ui, node);
    return n != NULL ? lnv_uicus_scale_(ui, n) : 1.0f;
}

LnvResult lnv_node_text_style(const LnvUi *ui, LnvNode node, LnvTextStyle *out_style, uint64_t *out_key)
{
    const LnvUiNode_ *n;
    LnvUiTextExtView_ ext;
    LnvResult r;
    if (out_key != NULL) *out_key = 0u;
    LNV_VERIFY_ARG(ui != NULL && out_style != NULL);
    memset(out_style, 0, sizeof(*out_style));
    r = lnv_ui_enter_(ui, "lnv_node_text_style");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    lnv_w_text_style_(ui, n, n->inherit_cache.font_size, &ext, out_style);
    out_style->color = n->inherit_cache.foreground;
    if (out_style->features == ext.own) { /* there was no memory to keep them anywhere else */
        out_style->features = NULL;
        out_style->feature_count = 0u;
        r = LNV_ERR_OUT_OF_MEMORY;
    }
    if (out_key != NULL) {
        struct {
            float size, letter_spacing, scale;
            uint32_t weight, style, fonts, features;
        } k;
        uint64_t h = 0u;
        if (out_style->font.family != NULL) h = lnv_hash_bytes(out_style->font.family, strlen(out_style->font.family) + 1u, h);
        if (out_style->lang != NULL) h = lnv_hash_bytes(out_style->lang, strlen(out_style->lang) + 1u, h ^ 1u);
        if (out_style->feature_count > 0u) {
            h = lnv_hash_bytes(out_style->features, (size_t)out_style->feature_count * sizeof(*out_style->features), h);
        }
        memset(&k, 0, sizeof(k));
        k.size = out_style->size;
        k.letter_spacing = out_style->letter_spacing;
        k.scale = lnv_uicus_scale_(ui, n);
        k.weight = out_style->font.weight;
        k.style = out_style->font.style;
        k.fonts = ui->fonts_version;
        k.features = out_style->feature_count;
        h = lnv_hash_bytes(&k, sizeof(k), h);
        *out_key = h != 0u ? h : 1u;
    }
    return r;
}

LnvResult lnv_node_theme_token(const LnvUi *ui, LnvNode node, const char *name, LnvValue *out_value)
{
    const LnvUiNode_ *n;
    LnvResult r;
    LNV_VERIFY_ARG(out_value != NULL);
    memset(out_value, 0, sizeof(*out_value));
    LNV_VERIFY_ARG(ui != NULL);
    r = lnv_ui_enter_(ui, "lnv_node_theme_token");
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    return n != NULL ? lnv_theme_token(lnv_uistyle_effective_theme_ext_(ui, n), name, out_value) : LNV_ERR_STALE_HANDLE;
}

LnvResult lnv_ui_set_clipboard_text(LnvUi *ui, const char *utf8)
{
    static const LnvNode none = {0u};
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && utf8 != NULL);
    r = lnv_ui_check_not_asking_(ui, "lnv_ui_set_clipboard_text", none);
    if (r != LNV_OK) return r;
    if (!lnv_uival_utf8_valid_(utf8, strlen(utf8))) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_set_clipboard_text: invalid UTF-8");
    }
    if (!ui->has_host || ui->host.set_clipboard_text == NULL) return LNV_ERR_UNSUPPORTED;
    /* What the program has offered before is let go of in there, and the widget that copies is not done. */
    lnv_ui_begin_read_only_(ui);
    r = ui->host.set_clipboard_text(ui->host.user, utf8);
    lnv_ui_end_read_only_(ui);
    return r;
}

LnvResult lnv_ui_get_clipboard_text(LnvUi *ui, LnvStrBuf *io_text)
{
    static const LnvNode none = {0u};
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && io_text != NULL);
    r = lnv_ui_check_not_asking_(ui, "lnv_ui_get_clipboard_text", none);
    if (r != LNV_OK) return r;
    if (!ui->has_host || ui->host.get_clipboard_text == NULL) return LNV_ERR_UNSUPPORTED;
    /* This program can have offered the text itself, and makes it now: LnvDataOffer.provide (RFC-0040 §7.4). */
    lnv_ui_begin_read_only_(ui);
    r = ui->host.get_clipboard_text(ui->host.user, io_text);
    lnv_ui_end_read_only_(ui);
    return r;
}

void *lnv_ui_widget_user(const LnvUi *ui, LnvWidgetClassId widget)
{
    const LnvUiClassEntry_ *c;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return NULL;
    c = lnv_uireg_class_by_id_(ui, widget);
    while (c != NULL && c->user == NULL) c = lnv_uireg_class_by_slot_(ui, c->base_slot);
    return c != NULL ? c->user : NULL;
}
