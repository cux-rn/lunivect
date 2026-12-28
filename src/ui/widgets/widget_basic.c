/*
 * Lunivect UI - Phase 2 basic display & action widgets: Panel, Window, Text, Icon, Button
 * (T2-UI-02 PR 1, RFC-0011 §6, §13).
 * SPDX-License-Identifier: MIT
 */
#include "text_select.h"

#include <math.h>
#include <string.h>

/* ==== Panel (single-child themed surface container) ========================================== */

static LnvMeasureResult lnv_wb_panel_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    return lnv_w_measure_single_child_(self, constraints, false);
}

static void lnv_wb_panel_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    lnv_w_arrange_single_child_(self, content_rect, false);
}

static const LnvUiCallbacksShort_ lnv_cb_panel_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, NULL, lnv_wb_panel_measure_, lnv_wb_panel_arrange_,
    NULL, NULL, NULL, NULL, NULL
};

/* ==== Window (top-level content host with title metadata) ==================================== */

static LnvMeasureResult lnv_wb_window_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    return lnv_w_measure_single_child_(self, constraints, false);
}

static void lnv_wb_window_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    lnv_w_arrange_single_child_(self, content_rect, false);
}

static const LnvUiCallbacksShort_ lnv_cb_window_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, NULL, lnv_wb_window_measure_, lnv_wb_window_arrange_,
    NULL, NULL, NULL, NULL, NULL
};

/* ==== Text (cached LnvTextLayout with wrap/align/overflow/maxLines/lineHeight) =============== */

typedef struct LnvUiTextState_ {
    LnvUiTextCache_ cache;
    LnvUiTextSel_ *sel; /* lazily allocated when selectable is used (RFC-0045 §5 #10) */
} LnvUiTextState_;

static const LnvUiTextCache_ *lnv_wb_text_shown_cache_(const LnvUiTextState_ *st);

static bool lnv_wb_text_selectable_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_SELECTABLE);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return false;
}

static void lnv_wb_text_read_str_(const LnvUi *ui, const LnvUiNode_ *n, const char **out_s, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT);
    *out_s = "";
    *out_len = 0u;
    if (pe != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
            *out_s = v.u.str.ptr;
            *out_len = v.u.str.len;
        }
    }
}

static bool lnv_wb_text_has_acc_name_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_ACCESSIBLE_NAME);
    if (pe != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.len > 0u) return true;
    }
    return false;
}

static LnvUiTextSel_ *lnv_wb_text_ensure_sel_(LnvUi *ui, LnvUiTextState_ *st, const char *txt, size_t len)
{
    if (st->sel == NULL) {
        st->sel = (LnvUiTextSel_ *)lnv_alloc(ui->alloc, sizeof(LnvUiTextSel_), LNV_ALIGNOF(LnvUiTextSel_));
        if (st->sel == NULL) return NULL;
        memset(st->sel, 0, sizeof(*st->sel));
        st->sel->text_len_snap = len;
        st->sel->text_hash = len > 0u ? lnv_hash_bytes(txt, len, 1u) : 0u;
    }
    return st->sel;
}

static bool lnv_wb_text_sel_access_(LnvUi *ui_mut, const LnvUi *ui, LnvNode node, bool ensure_sel, bool window_coords,
                                    void **out_sel, void *out_view, LnvResult *out_err)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvUiTextState_ *st;
    const LnvUiTextCache_ *tc;
    const char *txt = "";
    size_t tlen = 0u;
    LnvRect bounds;
    if (out_err != NULL) *out_err = LNV_OK;
    if (n == NULL) {
        if (out_err != NULL) *out_err = LNV_ERR_STALE_HANDLE;
        return false;
    }
    st = (LnvUiTextState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TEXT);
    if (st == NULL) {
        if (out_err != NULL) *out_err = LNV_ERR_INVALID_ARGUMENT;
        return false;
    }
    lnv_wb_text_read_str_(ui, n, &txt, &tlen);
    if (ensure_sel && ui_mut != NULL && st->sel == NULL) {
        if (lnv_wb_text_ensure_sel_(ui_mut, st, txt, tlen) == NULL) {
            if (out_err != NULL) *out_err = LNV_ERR_OUT_OF_MEMORY;
            return false;
        }
    }
    if (out_sel != NULL) *out_sel = st->sel;
    if (out_view != NULL) {
        LnvUiTextSelView_ *v = (LnvUiTextSelView_ *)out_view;
        size_t clen = 0u;
        const char *cs;
        memset(v, 0, sizeof(*v));
        tc = lnv_wb_text_shown_cache_(st);
        cs = tc->layout != NULL ? lnv_uival_str_cstr_(&ui->strings, tc->text_str_id, &clen) : NULL;
        v->layout = (tc->layout != NULL && clen == tlen && (tlen == 0u || memcmp(cs, txt, tlen) == 0)) ? tc->layout : NULL;
        v->text = txt;
        v->text_len = tlen;
        v->line_shift_cache = st->cache.fitted ? NULL : tc;
        bounds = window_coords ? lnv_node_window_bounds(ui, node) : lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
        v->content_rect = lnv_w_content_rect_(n, bounds);
        v->selectable = lnv_wb_text_selectable_(ui, n);
        v->has_links = false;
        v->disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    }
    return true;
}

static bool lnv_wb_text_sel_query_(const LnvUi *ui, LnvNode node, bool window_coords, LnvUiTextSel_ **out_sel,
                                   LnvUiTextSelView_ *out_view)
{
    void *sp = NULL;
    if (!lnv_wb_text_sel_access_(NULL, ui, node, false, window_coords, &sp, out_view, NULL)) return false;
    if (out_sel != NULL) *out_sel = (LnvUiTextSel_ *)sp;
    return true;
}

/* Takes the LnvUiTextFit_ out of the cache, which has no layout then. NULL if there is none. */
static LnvUiTextFit_ *lnv_wb_text_take_fit_(LnvUiTextState_ *st)
{
    LnvUiTextFit_ *fit;
    if (!st->cache.fitted) return NULL;
    fit = st->cache.fit;
    st->cache.fitted = false;
    st->cache.layout = NULL;
    return fit;
}

static uint8_t lnv_wb_text_fit_mode_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_FIT_MODE);
    LnvValue v;
    if (pe == NULL) return LNV_PROP_FIT_MODE_NONE;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_ENUM && v.u.bits <= LNV_PROP_FIT_MODE_BOTH ? (uint8_t)v.u.bits : LNV_PROP_FIT_MODE_NONE;
}

static void lnv_wb_text_fini_(const LnvWidgetSelf *self)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    LnvUiTextFit_ *fit = st != NULL ? lnv_wb_text_take_fit_(st) : NULL;
    if (fit != NULL) lnv_w_text_fit_destroy_(self->ui, fit);
    if (st != NULL) {
        if (st->sel != NULL) {
            lnv_free(self->ui->alloc, st->sel, sizeof(LnvUiTextSel_), LNV_ALIGNOF(LnvUiTextSel_));
            st->sel = NULL;
        }
        lnv_w_text_cache_fini_(self->ui, &st->cache);
    }
}

static LnvMeasureResult lnv_wb_text_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiPropEntry_ *p_text, *p_align, *p_wrap, *p_over, *p_ml, *p_lh, *p_dec, *p_dstyle;
    LnvValue v;
    LnvUiTextParams_ tp;
    LnvUiTextFit_ *fit;
    uint8_t fit_mode, overflow;
    LnvMeasureResult m;

    m.size = lnv_vec2(0.0f, 0.0f);
    m.baseline = NAN;
    if (st == NULL || n == NULL) return m;

    memset(&tp, 0, sizeof(tp));
    p_text = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT);
    if (p_text != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_text, &v);
        if (v.type == LNV_VALUE_STRING) {
            tp.text = v.u.str.ptr;
            tp.text_len = v.u.str.len;
        }
    }
    p_align = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT_ALIGN);
    if (p_align != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_align, &v);
        if (v.type == LNV_VALUE_ENUM) {
            /* Public LNV_PROP_TEXT_ALIGN uses LnvTextAlign; map to internal tp.align. */
            switch (v.u.bits) {
            case LNV_TEXT_ALIGN_CENTER:  tp.align = 1u; break;
            case LNV_TEXT_ALIGN_END:     tp.align = 2u; break;
            case LNV_TEXT_ALIGN_LEFT:    tp.align = 3u; break;
            case LNV_TEXT_ALIGN_RIGHT:   tp.align = 4u; break;
            case LNV_TEXT_ALIGN_JUSTIFY: tp.align = 5u; break;
            case LNV_TEXT_ALIGN_START:
            default:                     tp.align = 0u; break;
            }
        }
    }
    p_wrap = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT_WRAP);
    if (p_wrap != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_wrap, &v);
        if (v.type == LNV_VALUE_ENUM) {
            /* Public LNV_PROP_TEXT_WRAP uses LnvTextWrap; map to internal tp.wrap. */
            switch (v.u.bits) {
            case LNV_TEXT_WRAP_NONE: tp.wrap = 0u; break;
            case LNV_TEXT_WRAP_CHAR: tp.wrap = 2u; break;
            case LNV_TEXT_WRAP_WORD:
            default:                 tp.wrap = 1u; break;
            }
        }
    } else {
        tp.wrap = 1u; /* word */
    }
    p_over = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT_OVERFLOW);
    if (p_over != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_over, &v);
        if (v.type == LNV_VALUE_ENUM) tp.overflow = (uint8_t)v.u.bits;
    }
    p_ml = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_MAX_LINES);
    if (p_ml != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_ml, &v);
        if (v.type == LNV_VALUE_INT32 && v.u.i > 0) tp.max_lines = (uint32_t)v.u.i;
    }
    p_lh = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_LINE_HEIGHT);
    if (p_lh != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_lh, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f > 0.0f) tp.line_height = v.u.f;
    }
    p_dec = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT_DECORATION);
    if (p_dec != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_dec, &v);
        if (v.type == LNV_VALUE_FLAGS) {
            tp.decoration = (uint8_t)(v.u.bits & (LNV_TEXT_UNDERLINE | LNV_TEXT_STRIKETHROUGH | LNV_TEXT_OVERLINE));
        }
    }
    p_dstyle = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT_DECORATION_STYLE);
    if (p_dstyle != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_dstyle, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits <= LNV_TEXT_DECORATION_DOUBLE) {
            tp.decoration_style = (uint8_t)v.u.bits;
        }
    }
    tp.max_width = constraints.max_width;

    fit = lnv_wb_text_take_fit_(st);
    fit_mode = lnv_wb_text_fit_mode_(self->ui, n);
    overflow = tp.overflow;
    if (fit_mode != LNV_PROP_FIT_MODE_NONE) {
        /* The text asks for the room that all of it takes at its own size. */
        tp.overflow = 0u;
        if (fit_mode == LNV_PROP_FIT_MODE_WIDTH) tp.wrap = 0u;
    } else if (fit != NULL) {
        lnv_w_text_fit_destroy_(self->ui, fit);
        fit = NULL;
        st->cache.valid = false; /* it has no layout */
    }
    m = lnv_w_text_cache_measure_(self->ui, n, &st->cache, &tp);
    if (fit_mode != LNV_PROP_FIT_MODE_NONE) {
        if (fit == NULL) {
            fit = (LnvUiTextFit_ *)lnv_alloc(self->ui->alloc, sizeof(*fit), LNV_ALIGNOF(LnvUiTextFit_));
            if (fit != NULL) memset(fit, 0, sizeof(*fit));
        }
        if (fit == NULL || st->cache.out_of_memory || (tp.text_len > 0u && st->cache.text_str_id == 0u)) {
            self->ui->layout_error = LNV_ERR_OUT_OF_MEMORY;
            st->cache.valid = false;
        }
        if (fit != NULL) {
            if (st->cache.layout != NULL) lnv_text_layout_destroy(st->cache.layout); /* only its size is needed */
            st->cache.fit = fit;
            st->cache.fitted = true;
            fit->mode = fit_mode;
            fit->overflow = overflow;
            fit->wanted_fits = m.size.x <= constraints.max_width &&
                               (fit_mode == LNV_PROP_FIT_MODE_WIDTH ||
                                (!st->cache.truncated && m.size.y <= constraints.max_height));
        }
    }
    m.size.x = fmaxf(constraints.min_width, fminf(m.size.x, constraints.max_width));
    m.size.y = fmaxf(constraints.min_height, fminf(m.size.y, constraints.max_height));
    return m;
}

static void lnv_wb_text_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiPropEntry_ *pe;
    LnvValue v;
    float min_size = 8.0f;
    if (st == NULL || n == NULL) return;
    if (!st->cache.fitted) {
        /* Justified wrapped text must re-layout when arranged to a different width (RFC-0045 §3 #5). */
        if (st->cache.valid && st->cache.align == 5u && st->cache.wrap != 0u && st->cache.layout != NULL &&
            content_rect.w > 0.0f && fabsf(st->cache.max_width - content_rect.w) >= 0.01f) {
            LnvTextMetrics tm;
            const float px = self->ui->layout_active_scale > 0.0f ? 1.0f / self->ui->layout_active_scale : 1.0f;
            lnv_text_layout_metrics(st->cache.layout, &tm);
            if (tm.line_count > 1u || tm.truncated || content_rect.w < st->cache.measured_w - px) {
                uint32_t saved_id = st->cache.text_str_id;
                LnvUiTextParams_ tp;
                lnv_uival_str_retain_(&self->ui->strings, saved_id);
                memset(&tp, 0, sizeof(tp));
                tp.text = lnv_uival_str_cstr_(&self->ui->strings, saved_id, &tp.text_len);
                tp.max_width = content_rect.w;
                tp.max_lines = st->cache.max_lines;
                tp.line_height = st->cache.line_height;
                tp.align = st->cache.align;
                tp.wrap = st->cache.wrap;
                tp.overflow = st->cache.overflow;
                tp.decoration = st->cache.decoration;
                tp.decoration_style = st->cache.decoration_style;
                (void)lnv_w_text_cache_measure_(self->ui, n, &st->cache, &tp);
                lnv_uival_str_release_(&self->ui->strings, saved_id);
            }
        }
        return;
    }
    pe = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_MIN_FONT_SIZE);
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && v.u.f >= 1.0f) min_size = v.u.f;
    }
    lnv_w_text_fit_arrange_(self->ui, n, st->cache.fit, &st->cache, min_size, lnv_vec2(content_rect.w, content_rect.h),
                            self->ui->layout_active_scale);
}

static const LnvUiTextCache_ *lnv_wb_text_shown_cache_(const LnvUiTextState_ *st)
{
    return st->cache.fitted ? &st->cache.fit->shown : &st->cache;
}

static const LnvTextLayout *lnv_wb_text_layout_(const LnvUi *ui, const LnvUiNode_ *n, const char **out_text, size_t *out_len)
{
    const LnvUiTextState_ *st = (const LnvUiTextState_ *)n->widget_state;
    if (st == NULL || !st->cache.fitted || st->cache.fit->shown.layout == NULL) return NULL;
    *out_text = lnv_uival_str_cstr_(&ui->strings, st->cache.fit->shown.text_str_id, out_len);
    return st->cache.fit->shown.layout;
}

bool lnv_wb_text_shown_(const LnvUi *ui, LnvNode node, LnvUiTextShown_ *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiTextState_ *st;
    const LnvUiTextCache_ *tc;
    LnvTextMetrics tm;
    memset(out, 0, sizeof(*out));
    st = (const LnvUiTextState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TEXT);
    if (st == NULL) return false;
    tc = lnv_wb_text_shown_cache_(st);
    lnv_text_layout_metrics(tc->layout, &tm);
    out->font_size = tc->font_size;
    out->lines = tm.line_count;
    out->fits = st->cache.fitted ? st->cache.fit->fits : !tc->truncated;
    out->layout = tc->layout;
    return st->cache.fitted;
}

float lnv_wb_text_line_x_for_test_(const LnvUi *ui, LnvNode node, uint32_t line)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    const LnvUiTextState_ *st = (const LnvUiTextState_ *)lnv_ui_builtin_state_(ui, n, LNV_WIDGET_TEXT);
    const LnvUiTextCache_ *tc;
    LnvTextLine ln;
    if (st == NULL) return NAN;
    tc = lnv_wb_text_shown_cache_(st);
    if (!lnv_text_layout_line(tc->layout, line, &ln)) return NAN;
    if (st->cache.fitted) return ln.x;
    return ln.x + lnv_w_text_line_shift_(tc, line, lnv_w_content_rect_(n, n->layout.bounds).w);
}

static void lnv_wb_text_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiTextState_ *st = (const LnvUiTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextCache_ *tc;
    const LnvUiPropEntry_ *p_dcol;
    LnvColor8 fg, dcol = lnv_color8(0u, 0u, 0u, 0u);
    LnvRect cr;
    if (st == NULL || n == NULL) return;
    tc = lnv_wb_text_shown_cache_(st);
    if (tc->layout == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;
    fg = lnv_w_effective_fg_(self->ui, n);
    p_dcol = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT_DECORATION_COLOR);
    if (p_dcol != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(self->ui, n, p_dcol, &v);
        if (v.type == LNV_VALUE_COLOR) dcol = v.u.color;
    }
    if (st->sel != NULL && st->sel->anchor != st->sel->caret) {
        LnvUiTextSelView_ v;
        bool clip = lnv_w_text_too_large_(self->ui, tc, cr);
        memset(&v, 0, sizeof(v));
        v.layout = tc->layout;
        v.line_shift_cache = st->cache.fitted ? NULL : tc;
        v.content_rect = cr;
        if (clip) lnv_uidraw_push_clip_rect_(self->ui, canvas, cr);
        lnv_text_sel_draw_(self->ui, n, canvas, st->sel, &v);
        if (clip) lnv_canvas_pop(canvas);
    }
    if (st->cache.fitted) { /* laid out in this box: the lines are in their places, where lnv_uisem_drawn_rects_ says */
        lnv_w_text_cache_draw_dec_(self->ui, canvas, tc, lnv_vec2(cr.x, cr.y), cr, lnv_w_text_too_large_(self->ui, tc, cr),
                                   fg, dcol);
        return;
    }
    lnv_w_text_cache_draw_in_dec_(self->ui, canvas, tc, cr, fg, dcol);
}

static bool lnv_wb_text_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || event == NULL) return false;
    if (st->sel == NULL) {
        const char *txt = "";
        size_t tlen = 0u;
        if (!lnv_wb_text_selectable_(self->ui, n)) return false;
        lnv_wb_text_read_str_(self->ui, n, &txt, &tlen);
        if (lnv_wb_text_ensure_sel_(self->ui, st, txt, tlen) == NULL) return false;
    }
    return lnv_text_sel_event_(self->ui, self->node, lnv_wb_text_sel_query_, event);
}

static void lnv_wb_text_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return;
    if (st->sel != NULL && st->sel->internal_prop_write) return;
    if (prop == LNV_PROP_SELECTABLE) {
        bool sel_en = lnv_wb_text_selectable_(self->ui, n);
        if (sel_en) {
            const char *txt = "";
            size_t tlen = 0u;
            lnv_wb_text_read_str_(self->ui, n, &txt, &tlen);
            if (lnv_wb_text_ensure_sel_(self->ui, st, txt, tlen) != NULL) {
                lnv_text_sel_sync_focusability_(self->ui, self->node, lnv_wb_text_sel_query_);
            }
        } else if (st->sel != NULL) {
            lnv_text_sel_set_(self->ui, self->node, st->sel, 0u, 0u);
            lnv_text_sel_sync_focusability_(self->ui, self->node, lnv_wb_text_sel_query_);
        }
    } else if (prop == LNV_PROP_TEXT) {
        const char *txt = "";
        size_t tlen = 0u;
        lnv_wb_text_read_str_(self->ui, n, &txt, &tlen);
        if (st->sel != NULL) {
            uint64_t nh = tlen > 0u ? lnv_hash_bytes(txt, tlen, 1u) : 0u;
            if (tlen != st->sel->text_len_snap || nh != st->sel->text_hash) {
                st->sel->text_len_snap = tlen;
                st->sel->text_hash = nh;
                lnv_text_sel_set_(self->ui, self->node, st->sel, 0u, 0u);
            }
            lnv_text_sel_sync_focusability_(self->ui, self->node, lnv_wb_text_sel_query_);
        } else if (lnv_wb_text_selectable_(self->ui, n) && tlen > 0u) {
            if (lnv_wb_text_ensure_sel_(self->ui, st, txt, tlen) != NULL) {
                lnv_text_sel_sync_focusability_(self->ui, self->node, lnv_wb_text_sel_query_);
            }
        }
    } else if (prop == LNV_PROP_TAB_INDEX && st->sel != NULL) {
        st->sel->forced_neg_tab_index = false;
    }
}

static LnvResult lnv_wb_text_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    LnvUiTextSel_ *sel = NULL;
    LnvUiTextSelView_ v;
    if (sub_id != 0u || io_info == NULL) return LNV_ERR_NOT_FOUND;
    if (!lnv_wb_text_sel_query_(self->ui, self->node, false, &sel, &v)) return LNV_ERR_STALE_HANDLE;
    lnv_text_sel_sem_info_(sel, &v, io_info);
    return LNV_OK;
}

static LnvResult lnv_wb_text_sem_unit_range_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t unit,
                                             uint32_t byte_offset, uint32_t *out_start_byte, uint32_t *out_end_byte)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextSelView_ v;
    LNV_UNUSED(sub_id);
    if (n == NULL || !lnv_wb_text_sel_query_(self->ui, self->node, false, NULL, &v)) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_wb_text_has_acc_name_(self->ui, n)) {
        LnvValue av;
        (void)lnv_uiprop_eval_(self->ui, n, lnv_uireg_prop_by_id_(self->ui, LNV_PROP_ACCESSIBLE_NAME), &av);
        v.text = av.u.str.ptr;
        v.text_len = av.u.str.len;
        v.layout = NULL;
    }
    return lnv_text_sel_sem_unit_range_(&v, unit, byte_offset, out_start_byte, out_end_byte);
}

static LnvResult lnv_wb_text_sem_rects_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t start_byte,
                                        uint32_t end_byte, LnvRect *out_rects, uint32_t max_rects, uint32_t *out_total)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextSelView_ v;
    LNV_UNUSED(sub_id);
    if (n == NULL || !lnv_wb_text_sel_query_(self->ui, self->node, true, NULL, &v)) return LNV_ERR_INVALID_ARGUMENT;
    if (lnv_wb_text_has_acc_name_(self->ui, n)) {
        LnvValue av;
        (void)lnv_uiprop_eval_(self->ui, n, lnv_uireg_prop_by_id_(self->ui, LNV_PROP_ACCESSIBLE_NAME), &av);
        v.text = av.u.str.ptr;
        v.text_len = av.u.str.len;
        v.layout = NULL;
        v.content_rect = lnv_node_window_bounds(self->ui, self->node);
    }
    return lnv_text_sel_sem_rects_(self->ui, &v, start_byte, end_byte, out_rects, max_rects, out_total);
}

static LnvResult lnv_wb_text_sem_hit_test_(const LnvWidgetSelf *self, uint32_t sub_id, LnvVec2 point_dip,
                                           uint32_t *out_byte_offset)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvUiTextSelView_ v;
    LNV_UNUSED(sub_id);
    if (n == NULL || !lnv_wb_text_sel_query_(self->ui, self->node, true, NULL, &v)) return LNV_ERR_STALE_HANDLE;
    if (lnv_wb_text_has_acc_name_(self->ui, n)) {
        LnvValue av;
        (void)lnv_uiprop_eval_(self->ui, n, lnv_uireg_prop_by_id_(self->ui, LNV_PROP_ACCESSIBLE_NAME), &av);
        v.text = av.u.str.ptr;
        v.text_len = av.u.str.len;
        v.layout = NULL;
    }
    return lnv_text_sel_sem_hit_test_(&v, point_dip, out_byte_offset);
}

static LnvSystemCursor lnv_wb_text_cursor_(const LnvUi *ui, const LnvUiNode_ *n)
{
    return lnv_wb_text_selectable_(ui, n) ? LNV_CURSOR_TEXT : LNV_CURSOR_DEFAULT;
}

static const LnvUiClassHooks_ lnv_hooks_text_ = {false, NULL, NULL, lnv_wb_text_cursor_, NULL, NULL, NULL, NULL,
                                                  lnv_wb_text_layout_, NULL, NULL, NULL, NULL, NULL};

static const LnvWidgetCallbacks lnv_cb_text_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    NULL, lnv_wb_text_fini_, lnv_wb_text_measure_, lnv_wb_text_arrange_, lnv_wb_text_draw_,
    lnv_wb_text_event_, NULL, lnv_wb_text_prop_changed_, NULL,
    NULL, lnv_wb_text_sem_info_, NULL, NULL, NULL,
    lnv_wb_text_sem_unit_range_, lnv_wb_text_sem_rects_, lnv_wb_text_sem_hit_test_,
    NULL, NULL, NULL, NULL, NULL, NULL,
};

/* ==== Icon (vector glyph tinted by inherited foreground) ===================================== */

static float lnv_wb_icon_size_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_ICON_SIZE);
    if (ps != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, ps, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f >= 1.0f) return v.u.f;
    }
    return 16.0f;
}

static LnvMeasureResult lnv_wb_icon_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float s = n != NULL ? lnv_wb_icon_size_(self->ui, n) : 16.0f;
    LnvMeasureResult m;
    if (n != NULL) {
        const LnvUiPropEntry_ *pn = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_ICON_NAME);
        if (pn != NULL) {
            LnvValue v;
            (void)lnv_uiprop_eval_(self->ui, n, pn, &v);
            if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL && v.u.str.len > 0u) {
                lnv_ui_icon_mark_needed_(self->ui, v.u.str.ptr);
            }
        }
    }
    m.size.x = fmaxf(constraints.min_width, fminf(s, constraints.max_width));
    m.size.y = fmaxf(constraints.min_height, fminf(s, constraints.max_height));
    m.baseline = m.size.y * 0.85f;
    return m;
}

static void lnv_wb_icon_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiPropEntry_ *pn;
    LnvValue v;
    LnvRect cr, box;
    float s;
    LnvColor8 fg;

    if (n == NULL) return;
    pn = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_ICON_NAME);
    if (pn == NULL) return;
    (void)lnv_uiprop_eval_(self->ui, n, pn, &v);
    if (v.type != LNV_VALUE_STRING || v.u.str.ptr == NULL || v.u.str.len == 0u) return;

    cr = lnv_w_content_rect_(n, bounds);
    s = fminf(lnv_wb_icon_size_(self->ui, n), fminf(cr.w, cr.h));
    if (s <= 0.5f) return;
    box = lnv_rect(cr.x + (cr.w - s) * 0.5f, cr.y + (cr.h - s) * 0.5f, s, s);
    fg = lnv_w_effective_fg_(self->ui, n);
    lnv_ui_icon_draw_(self->ui, canvas, v.u.str.ptr, box, fg);
}

static const LnvUiCallbacksShort_ lnv_cb_icon_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, NULL, lnv_wb_icon_measure_, NULL,
    lnv_wb_icon_draw_, NULL, NULL, NULL, NULL
};

/* ==== Button (text or single child, command, variants, Space/Return activation) ============== */

/* Enum values from metadata/widgets/Button.json: 0=primary, 1=secondary, 2=ghost, 3=danger. */
#define LNV_BTN_VARIANT_PRIMARY 0u
#define LNV_BTN_VARIANT_SECONDARY 1u
#define LNV_BTN_VARIANT_GHOST 2u
#define LNV_BTN_VARIANT_DANGER 3u

typedef struct LnvUiButtonState_ {
    LnvUiTextCache_ label_cache;
    uint8_t applied_variant; /* LNV_BTN_VARIANT_* currently mapped to a style class */
} LnvUiButtonState_;

static const char *lnv_wb_button_variant_class_(uint32_t variant)
{
    switch (variant) {
    case LNV_BTN_VARIANT_PRIMARY: return "primary";
    case LNV_BTN_VARIANT_GHOST: return "ghost";
    case LNV_BTN_VARIANT_DANGER: return "danger";
    case LNV_BTN_VARIANT_SECONDARY:
    default: return NULL;
    }
}

static uint32_t lnv_wb_button_variant_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiPropEntry_ *pv = lnv_uireg_prop_by_id_(ui, LNV_PROP_VARIANT);
    if (pv != NULL) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pv, &v);
        if (v.type == LNV_VALUE_ENUM && v.u.bits <= LNV_BTN_VARIANT_DANGER) return v.u.bits;
    }
    return LNV_BTN_VARIANT_SECONDARY;
}

/* The new class first: without memory the button keeps the old one, and `applied_variant` says so. */
static LnvResult lnv_wb_button_sync_variant_(const LnvWidgetSelf *self)
{
    LnvUiButtonState_ *st = (LnvUiButtonState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t next_v;
    const char *old_cls, *new_cls;
    if (st == NULL || n == NULL) return LNV_OK;
    next_v = lnv_wb_button_variant_(self->ui, n);
    if (next_v == (uint32_t)st->applied_variant) return LNV_OK;
    old_cls = lnv_wb_button_variant_class_(st->applied_variant);
    new_cls = lnv_wb_button_variant_class_(next_v);
    if (new_cls != NULL) {
        LnvResult r = lnv_node_add_class(self->ui, self->node, new_cls);
        if (r != LNV_OK) return r;
    }
    if (old_cls != NULL) (void)lnv_node_remove_class(self->ui, self->node, old_cls);
    st->applied_variant = (uint8_t)next_v;
    return LNV_OK;
}

static LnvResult lnv_wb_button_init_(const LnvWidgetSelf *self)
{
    LnvUiButtonState_ *st = (LnvUiButtonState_ *)self->state;
    if (st != NULL) st->applied_variant = (uint8_t)LNV_BTN_VARIANT_SECONDARY;
    return lnv_wb_button_sync_variant_(self);
}

static void lnv_wb_button_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_VARIANT) {
        self->ui->prop_refused = lnv_wb_button_sync_variant_(self);
    }
}

static void lnv_wb_button_fini_(const LnvWidgetSelf *self)
{
    LnvUiButtonState_ *st = (LnvUiButtonState_ *)self->state;
    if (st != NULL) lnv_w_text_cache_fini_(self->ui, &st->label_cache);
}

static LnvMeasureResult lnv_wb_button_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUiButtonState_ *st = (LnvUiButtonState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiPropEntry_ *p_text;
    LnvValue v;
    LnvMeasureResult m;

    m.size = lnv_vec2(0.0f, 0.0f);
    m.baseline = NAN;
    if (st == NULL || n == NULL) return m;

    if (n->first_child.id != 0u) return lnv_w_measure_single_child_(self, constraints, true);

    p_text = lnv_uireg_prop_by_id_(self->ui, LNV_PROP_TEXT);
    if (p_text != NULL) {
        (void)lnv_uiprop_eval_(self->ui, n, p_text, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.len > 0u) {
            LnvUiTextParams_ tp;
            memset(&tp, 0, sizeof(tp));
            tp.text = v.u.str.ptr;
            tp.text_len = v.u.str.len;
            tp.max_width = constraints.max_width;
            tp.max_lines = 1u;
            tp.align = (n->layout_cache.direction == 2u) ? 2u : 0u; /* line.x = 0; draw centers within cr */
            tp.wrap = 0u;  /* none */
            tp.overflow = 1u; /* ellipsis */
            m = lnv_w_text_cache_measure_(self->ui, n, &st->label_cache, &tp);
            m.size.x = fmaxf(constraints.min_width, fminf(m.size.x, constraints.max_width));
            m.size.y = fmaxf(constraints.min_height, fminf(m.size.y, constraints.max_height));
            /* Shift baseline to match vertical centering performed in lnv_wb_button_draw_. */
            if (!isnan(m.baseline) && m.size.y > st->label_cache.measured_h) {
                m.baseline += (m.size.y - st->label_cache.measured_h) * 0.5f;
            }
            return m;
        }
    }
    if (st->label_cache.layout != NULL) lnv_w_text_cache_fini_(self->ui, &st->label_cache); /* the text has been taken away */
    m.size.x = isfinite(constraints.min_width) ? constraints.min_width : 0.0f;
    m.size.y = isfinite(constraints.min_height) ? constraints.min_height : 0.0f;
    return m;
}

static void lnv_wb_button_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    lnv_w_arrange_single_child_(self, content_rect, true);
}

static void lnv_wb_button_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiButtonState_ *st = (const LnvUiButtonState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvCornerRadii radii;

    if (st == NULL || n == NULL || bounds.w <= 0.0f || bounds.h <= 0.0f) return;
    radii = lnv_w_node_radii_(self->ui, n);

    /* Surface & border are painted by the generic draw pass from theme rules (Button, Button.primary/ghost/danger).
       Draw label when no explicit child content is attached. */
    if (n->first_child.id == 0u && st->label_cache.layout != NULL) {
        LnvRect cr = lnv_w_content_rect_(n, bounds);
        float tx = cr.x + fmaxf(0.0f, (cr.w - st->label_cache.measured_w) * 0.5f);
        float ty = cr.y + fmaxf(0.0f, (cr.h - st->label_cache.measured_h) * 0.5f);
        bool clip_it = lnv_w_text_too_large_(self->ui, &st->label_cache, cr);
        lnv_w_text_cache_draw_(self->ui, canvas, &st->label_cache, lnv_vec2(tx, ty), cr, clip_it,
                               lnv_w_effective_fg_(self->ui, n));
    }

    lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, radii);
}

static bool lnv_wb_button_event_(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n == NULL || (n->states & LNV_STATE_DISABLED) != 0u) return false;

    if (ev->type == LNV_UI_EVENT_POINTER_DOWN && ev->input != NULL &&
        ev->input->u.pointer.button == LNV_BUTTON_LEFT) {
        /* Capture pointer on Button so clicking a child (e.g. Icon/Text) routes CLICK to Button. */
        (void)lnv_node_capture_pointer(self->ui, self->node, ev->input->u.pointer.pointer_id);
        return false;
    }
    if (ev->type == LNV_UI_EVENT_KEY_DOWN && ev->input != NULL && !ev->handled) {
        LnvKey k = ev->input->u.key.key;
        if (k == LNV_KEY_SPACE || k == LNV_KEY_RETURN) {
            LnvClickEventArgs ca;
            ca.button = LNV_BUTTON_LEFT;
            ca.clicks = 1u;
            ca.mods = ev->input->u.key.mods;
            (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_CLICK, LNV_ROUTING_BUBBLE, &ca);
            ev->handled = true;
            return true;
        }
    }
    return false;
}

static const LnvUiCallbacksShort_ lnv_cb_button_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), lnv_wb_button_init_, lnv_wb_button_fini_, lnv_wb_button_measure_,
    lnv_wb_button_arrange_, lnv_wb_button_draw_, lnv_wb_button_event_, NULL, lnv_wb_button_prop_changed_, NULL
};

/* ==== Registration Functions (Declared in include/lunivect/ui_widgets.h) ===================== */

LnvResult lnv_ui_register_widget_panel(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_panel_, &lnv_cb_panel_, 0u, 1u);
}

LnvResult lnv_ui_register_widget_window(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_window_, &lnv_cb_window_, 0u, 1u);
}

LnvResult lnv_ui_register_widget_text(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_text_, &lnv_cb_text_,
                                                    sizeof(LnvUiTextState_), LNV_ALIGNOF(LnvUiTextState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_TEXT, &lnv_hooks_text_);
        ui->text_sel_access[0] = lnv_wb_text_sel_access_;
    }
    return r;
}

LnvResult lnv_ui_register_widget_icon(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_icon_, &lnv_cb_icon_, 0u, 1u);
}

LnvResult lnv_ui_register_widget_button(LnvUi *ui)
{
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_button_, &lnv_cb_button_,
                                             sizeof(LnvUiButtonState_), LNV_ALIGNOF(LnvUiButtonState_));
}
