/*
 * Lunivect UI Pro - SpinBox widget (double-precision numeric input, locale-independent
 * lnv_parse_f64/lnv_format_f64, decimal step rounding, Slider-aligned events; T5-UI-05, RFC-0023 §8.1).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"
#include "lunivect/ui_pro.h"

#include <float.h>
#include <math.h>
#include <string.h>

#define LNV_WSB_EDIT_BUF_CAP 64u

typedef struct LnvUiSpinBoxState_ {
    double value;
    double min_val;
    double max_val;
    double step;
    int32_t decimals;

    char display_buf[LNV_WSB_EDIT_BUF_CAP];
    char edit_buf[LNV_WSB_EDIT_BUF_CAP];
    size_t edit_len;
    bool editing;
    bool internal_prop_write;
    uint8_t hovered_part; /* 0=none, 1=inc, 2=dec */
    float wheel_rest;     /* part of a notch that has not made a step yet */
    LnvUiTextCache_ tc;
} LnvUiSpinBoxState_;

static double lnv_wsb_clamp_(double v, double lo, double hi)
{
    if (isnan(v)) return lo;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static double lnv_wsb_round_decimals_(double v, int32_t decimals)
{
    double scale;
    if (!isfinite(v)) return v;
    if (decimals <= 0) return round(v);
    if (decimals > 15) decimals = 15;
    if (fabs(v) >= 1e16) return v;
    scale = pow(10.0, (double)decimals);
    if (!isfinite(scale) || fabs(v) >= DBL_MAX / scale) return v;
    return round(v * scale) / scale;
}

static double lnv_wsb_big_step_(double step)
{
    if (step > DBL_MAX / 10.0) return DBL_MAX;
    return 10.0 * step;
}

static double lnv_wsb_step_target_(double cur, double delta, double lo, double hi, int32_t decimals)
{
    double raw;
    if (delta > 0.0 && cur > DBL_MAX - delta) return hi;
    if (delta < 0.0 && cur < -DBL_MAX - delta) return lo;
    raw = cur + delta;
    return lnv_wsb_round_decimals_(raw, decimals);
}

static void lnv_wsb_format_u64_rev_(uint64_t v, char *buf, size_t *pos, size_t cap)
{
    char tmp[32];
    size_t n = 0u;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v > 0u && n < sizeof(tmp));
    while (n > 0u && *pos + 1u < cap) {
        buf[(*pos)++] = tmp[--n];
    }
}

static void lnv_wsb_format_display_(LnvUiSpinBoxState_ *st)
{
    double r = lnv_wsb_round_decimals_(st->value, st->decimals);
    int dec = st->decimals < 0 ? 0 : (st->decimals > 15 ? 15 : st->decimals);
    size_t pos = 0u;
    if (!isfinite(r)) {
        st->display_buf[0] = '0';
        st->display_buf[1] = '\0';
        return;
    }
    if (r == 0.0) r = 0.0; /* normalize -0.0 */
    if (fabs(r) <= 1e12) {
        bool neg = (r < 0.0);
        double ar = fabs(r);
        double ipart = 0.0;
        double fpart = modf(ar, &ipart);
        uint64_t scale = 1u;
        uint64_t frac = 0u;
        uint64_t whole = (uint64_t)ipart;
        int i;
        for (i = 0; i < dec; ++i) scale *= 10u;
        if (dec > 0) {
            frac = (uint64_t)llround(fpart * (double)scale);
            if (frac >= scale) {
                frac -= scale;
                whole += 1u;
            }
        }
        if (neg && (whole > 0u || frac > 0u)) {
            st->display_buf[pos++] = '-';
        }
        lnv_wsb_format_u64_rev_(whole, st->display_buf, &pos, sizeof(st->display_buf));
        if (dec > 0 && pos + 1u < sizeof(st->display_buf)) {
            char fbuf[16];
            int j;
            st->display_buf[pos++] = '.';
            for (j = dec - 1; j >= 0; --j) {
                fbuf[j] = (char)('0' + (frac % 10u));
                frac /= 10u;
            }
            for (j = 0; j < dec && pos + 1u < sizeof(st->display_buf); ++j) {
                st->display_buf[pos++] = fbuf[j];
            }
        }
        st->display_buf[pos] = '\0';
        return;
    }
    if (lnv_format_f64(r, 15, st->display_buf, sizeof(st->display_buf), &pos) != LNV_OK) {
        st->display_buf[0] = '0';
        st->display_buf[1] = '\0';
    }
}

static LnvResult lnv_wsb_resolve_(const LnvUi *ui, LnvNode node, LnvUiSpinBoxState_ **out_st,
                                  const LnvUiNode_ **out_n)
{
    const LnvUiNode_ *n;
    LnvUiSpinBoxState_ *st;
    LnvResult r;
    if (ui == NULL || node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ui->ctx);
    if (r != LNV_OK) return r;
    n = lnv_ui_get_node_(ui, node);
    if (n == NULL) return LNV_ERR_STALE_HANDLE;
    if (n->widget_id != LNV_WIDGET_SPIN_BOX) return LNV_ERR_INVALID_ARGUMENT;
    st = (LnvUiSpinBoxState_ *)n->widget_state;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (out_st != NULL) *out_st = st;
    if (out_n != NULL) *out_n = n;
    return LNV_OK;
}

/* The same for a function that changes something. */
static LnvResult lnv_wsb_resolve_mutable_(LnvUi *ui, LnvNode node, const char *fn,
                                          LnvUiSpinBoxState_ **out_st, const LnvUiNode_ **out_n)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_check_mutable_(ui, fn);
    return r == LNV_OK ? lnv_wsb_resolve_(ui, node, out_st, out_n) : r;
}

static void lnv_wsb_sync_props_(LnvUi *ui, LnvNode node, LnvUiSpinBoxState_ *st)
{
    double min_v = st->min_val, max_v = st->max_val, step_v = st->step, val_v = st->value;
    int32_t dec_v = st->decimals;
    st->internal_prop_write = true;
    (void)lnv_node_set_float(ui, node, LNV_PROP_MIN, (float)min_v);
    if (lnv_wsb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = true;
    (void)lnv_node_set_float(ui, node, LNV_PROP_MAX, (float)max_v);
    if (lnv_wsb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = true;
    (void)lnv_node_set_float(ui, node, LNV_PROP_STEP, (float)step_v);
    if (lnv_wsb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = true;
    (void)lnv_node_set_int(ui, node, LNV_PROP_DECIMALS, dec_v);
    if (lnv_wsb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = true;
    (void)lnv_node_set_float(ui, node, LNV_PROP_VALUE, (float)val_v);
    if (lnv_wsb_resolve_(ui, node, &st, NULL) != LNV_OK) return;
    st->internal_prop_write = false;
    lnv_wsb_format_display_(st);
    lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_MEASURE | LNV_UI_DIRTY_RENDER);
}

static void lnv_wsb_user_apply_(LnvUi *ui, LnvNode node, LnvUiSpinBoxState_ *st, double target)
{
    double next = lnv_wsb_clamp_(target, st->min_val, st->max_val);
    bool changed;
    if (next == 0.0) next = 0.0;
    changed = (next != st->value);
    st->value = next;
    lnv_wsb_sync_props_(ui, node, st);
    if (lnv_ui_get_node_(ui, node) == NULL) return;
    if (changed) {
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
        if (lnv_ui_get_node_(ui, node) == NULL) return;
        (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
        if (lnv_ui_get_node_(ui, node) == NULL) return;
        lnv_uisem_notify_value_(ui, lnv_semantic_id_node(node));
    }
}

static void lnv_wsb_commit_edit_buf_(LnvUi *ui, LnvNode node, LnvUiSpinBoxState_ *st)
{
    double parsed = 0.0;
    size_t consumed = 0u;
    if (!st->editing) return;
    st->editing = false;
    if (st->edit_len > 0u &&
        lnv_parse_f64(st->edit_buf, st->edit_len, &parsed, &consumed) == LNV_OK &&
        consumed == st->edit_len && isfinite(parsed)) {
        lnv_wsb_user_apply_(ui, node, st, parsed);
    } else {
        lnv_wsb_format_display_(st);
        lnv_ui_mark_node_dirty_handle_(ui, node, LNV_UI_DIRTY_RENDER);
    }
}

/* ==== Widget Callbacks ======================================================================= */

static LnvResult lnv_wsb_init_(const LnvWidgetSelf *self)
{
    LnvUiSpinBoxState_ *st = (LnvUiSpinBoxState_ *)self->state;
    if (st == NULL) return LNV_ERR_STALE_HANDLE;
    memset(st, 0, sizeof(*st));
    st->min_val = 0.0;
    st->max_val = 100.0;
    st->step = 1.0;
    st->decimals = 0;
    st->value = 0.0;
    lnv_wsb_format_display_(st);
    return LNV_OK;
}

static void lnv_wsb_fini_(const LnvWidgetSelf *self)
{
    LnvUiSpinBoxState_ *st = (LnvUiSpinBoxState_ *)self->state;
    if (st == NULL) return;
    lnv_w_text_cache_fini_(self->ui, &st->tc);
}

static LnvMeasureResult lnv_wsb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    lnv_ui_icon_mark_needed_(self->ui, "chevron-up");
    lnv_ui_icon_mark_needed_(self->ui, "chevron-down");
    m.size.x = fmaxf(c.min_width, fminf(140.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(34.0f, c.max_height));
    m.baseline = NAN;
    return m;
}

typedef struct LnvWsbGeom_ {
    bool is_rtl;
    bool has_steppers;
    float btn_w;
    float sep_x;
    float mid_y;
    LnvRect inc_rect;
    LnvRect dec_rect;
} LnvWsbGeom_;

static bool lnv_wsb_pt_in_(LnvVec2 p, LnvRect r)
{
    return r.w > 0.0f && r.h > 0.0f && p.x >= r.x && p.x < r.x + r.w && p.y >= r.y && p.y < r.y + r.h;
}

static LnvWsbGeom_ lnv_wsb_compute_geom_(const LnvUiNode_ *n, LnvRect box)
{
    LnvWsbGeom_ g;
    memset(&g, 0, sizeof(g));
    if (n == NULL) return g;
    g.is_rtl = (n->layout_cache.direction == 2u);
    if (box.w >= 16.0f && box.h >= 12.0f) {
        float bw = (box.w >= 36.0f) ? 22.0f : floorf(box.w * 0.5f);
        float hh = box.h * 0.5f;
        float bx = g.is_rtl ? box.x : (box.x + box.w - bw);
        g.has_steppers = true;
        g.btn_w = bw;
        g.sep_x = g.is_rtl ? (box.x + bw) : bx;
        g.mid_y = box.y + hh;
        g.inc_rect = lnv_rect(bx, box.y, bw, hh);
        g.dec_rect = lnv_rect(bx, box.y + hh, bw, box.h - hh);
    }
    return g;
}

static LnvRect lnv_wsb_text_rect_(const LnvUiNode_ *n, LnvRect box, const LnvWsbGeom_ *g)
{
    LnvRect cr = lnv_w_content_rect_(n, box);
    float reserved = g->has_steppers ? g->btn_w : 0.0f;
    float tx = (g->is_rtl && g->has_steppers) ? (cr.x + reserved + 6.0f) : (cr.x + 8.0f);
    return lnv_rect(tx, cr.y + 4.0f, fmaxf(4.0f, cr.w - reserved - 14.0f), fmaxf(4.0f, cr.h - 8.0f));
}

static void lnv_wsb_text_input_(const LnvWidgetSelf *self)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect local;
    LnvWsbGeom_ g;
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    if (n == NULL || (n->states & LNV_STATE_FOCUSED) == 0u || (n->states & LNV_STATE_DISABLED) != 0u) return;
    local = lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h);
    g = lnv_wsb_compute_geom_(n, local);
    cfg.enabled = true;
    cfg.autocorrect = false;
    cfg.kind = LNV_TEXT_INPUT_DECIMAL;
    cfg.caret_dip = lnv_wsb_text_rect_(n, local, &g);
    lnv_widget_set_text_input_ex(self, &cfg);
}

static void lnv_wsb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiSpinBoxState_ *st = (LnvUiSpinBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    bool focused, disabled;
    LnvColor8 bg, border, fg;
    LnvPaint bp, fp;
    LnvStroke bs;
    const char *txt;
    size_t tlen;
    if (st == NULL || n == NULL) return;

    focused = (n->states & (LNV_STATE_FOCUSED | LNV_STATE_FOCUS_VISIBLE)) != 0u;
    disabled = (n->states & LNV_STATE_DISABLED) != 0u;
    bg = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
    border = lnv_w_theme_color_(self->ui, n, focused ? "color.accent" : "color.borderStrong",
                                focused ? lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu) : lnv_color8(0xB4u, 0xBFu, 0xCEu, 0xFFu));
    fg = lnv_w_effective_fg_(self->ui, n);
    if (disabled) fg = lnv_w_color_with_alpha_(fg, 0.45f);
    {
        LnvCornerRadii rad = lnv_w_theme_radii_(self->ui, n, "radius.sm", 5.0f);
        bp = lnv_paint_solid(bg);
        fp = lnv_paint_solid(border);
        lnv_canvas_fill_rounded_rect(canvas, bounds, rad, &bp);

        cr = lnv_w_content_rect_(n, bounds);
        txt = st->editing ? st->edit_buf : st->display_buf;
        tlen = st->editing ? st->edit_len : strlen(st->display_buf);
        {
            LnvWsbGeom_ g = lnv_wsb_compute_geom_(n, bounds);
            float reserved = g.has_steppers ? g.btn_w : 0.0f;

            if (g.has_steppers) {
                LnvColor8 step_bg = lnv_w_theme_color_(self->ui, n, "color.surfaceSubtle",
                                                       lnv_color8(0xEEu, 0xF1u, 0xF6u, 0xFFu));
                LnvColor8 step_hov = lnv_w_theme_color_(self->ui, n, "color.surfaceHover",
                                                        lnv_color8(0xE4u, 0xE9u, 0xF2u, 0xFFu));
                LnvColor8 sep_c = lnv_w_theme_color_(self->ui, n, "color.border", lnv_color8(0xCBu, 0xD2u, 0xDCu, 0xFFu));
                LnvPaint p_sbg = lnv_paint_solid(step_bg);
                LnvPaint p_shov = lnv_paint_solid(step_hov);
                LnvPaint sp = lnv_paint_solid(lnv_w_color_with_alpha_(sep_c, 0.8f));
                LnvColor8 ic_col = lnv_w_color_with_alpha_(fg, disabled ? 0.45f : 0.82f);
                float icon_sz = fminf(10.0f, fmaxf(6.0f, fminf(g.btn_w - 2.0f, bounds.h * 0.34f)));
                LnvRect inc_fill = lnv_rect(g.inc_rect.x + 1.0f, g.inc_rect.y + 1.0f,
                                            fmaxf(0.0f, g.inc_rect.w - 2.0f), fmaxf(0.0f, g.inc_rect.h - 1.0f));
                LnvRect dec_fill = lnv_rect(g.dec_rect.x + 1.0f, g.dec_rect.y,
                                            fmaxf(0.0f, g.dec_rect.w - 2.0f), fmaxf(0.0f, g.dec_rect.h - 1.0f));
                lnv_canvas_fill_rect(canvas, inc_fill, (st->hovered_part == 1u && !disabled) ? &p_shov : &p_sbg);
                lnv_canvas_fill_rect(canvas, dec_fill, (st->hovered_part == 2u && !disabled) ? &p_shov : &p_sbg);
                float sb_scale = lnv_ui_effective_content_scale_(self->ui, n->self_handle);
                lnv_canvas_fill_rect(canvas, lnv_w_snap_vrule_(g.sep_x, bounds.y + 1.0f, 1.0f,
                                                               fmaxf(0.0f, bounds.h - 2.0f), sb_scale),
                                     &sp);
                lnv_canvas_fill_rect(canvas, lnv_w_snap_hrule_(g.inc_rect.x + 1.0f, g.mid_y,
                                                               fmaxf(0.0f, g.btn_w - 2.0f), 1.0f, sb_scale),
                                     &sp);
                lnv_ui_icon_draw_(
                    self->ui, canvas, "chevron-up",
                    lnv_rect(g.inc_rect.x + (g.inc_rect.w - icon_sz) * 0.5f,
                             g.inc_rect.y + (g.inc_rect.h - icon_sz) * 0.5f, icon_sz, icon_sz),
                    (st->hovered_part == 1u && !disabled) ? lnv_w_on_fill_(self->ui, n, ic_col, step_hov) : ic_col);
                lnv_ui_icon_draw_(
                    self->ui, canvas, "chevron-down",
                    lnv_rect(g.dec_rect.x + (g.dec_rect.w - icon_sz) * 0.5f,
                             g.dec_rect.y + (g.dec_rect.h - icon_sz) * 0.5f, icon_sz, icon_sz),
                    (st->hovered_part == 2u && !disabled) ? lnv_w_on_fill_(self->ui, n, ic_col, step_hov) : ic_col);
            }

            if (tlen > 0u && cr.w > reserved + 6.0f) {
                LnvUiTextParams_ tp;
                LnvRect tr = lnv_wsb_text_rect_(n, bounds, &g);
                memset(&tp, 0, sizeof(tp));
                tp.text = txt;
                tp.text_len = tlen;
                tp.max_width = tr.w;
                tp.max_lines = 1u;
                tp.wrap = 0u;
                tp.overflow = 1u;
                tp.align = 0u;
                tp.font_family_override = lnv_w_theme_string_(self->ui, n, "font.mono", "monospace");
                (void)lnv_w_text_cache_measure_(self->ui, n, &st->tc, &tp);
                lnv_w_text_cache_draw_(
                    self->ui, canvas, &st->tc,
                    lnv_vec2(tr.x, bounds.y + fmaxf(0.0f, (bounds.h - st->tc.measured_h) * 0.5f)), tr, true, fg);
            }
        }

        memset(&bs, 0, sizeof(bs));
        bs.width = focused ? 1.5f : 1.0f;
        bs.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, bounds, rad, &bs, &fp);
        lnv_w_draw_focus_ring_(self->ui, n, canvas, bounds, rad);
    }
}

static bool lnv_wsb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiSpinBoxState_ *st = (LnvUiSpinBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || event == NULL) return false;

    if (event->type == LNV_UI_EVENT_FOCUS_LOST) {
        /* Runs also when the box has just been disabled so text input turns off cleanly. */
        lnv_widget_set_text_input(self, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f));
        n = lnv_ui_get_node_(self->ui, self->node);
        st = (n != NULL && n->widget_id == LNV_WIDGET_SPIN_BOX) ? (LnvUiSpinBoxState_ *)n->widget_state : NULL;
        if (st != NULL) {
            st->wheel_rest = 0.0f;
            if ((n->flags & LNV_UI_NODE_FLAG_TEARDOWN) == 0u) {
                lnv_wsb_commit_edit_buf_(self->ui, self->node, st);
            }
        }
        return false;
    }

    if ((n->states & LNV_STATE_DISABLED) != 0u) return false;

    if (event->type == LNV_UI_EVENT_FOCUS_GAINED) {
        lnv_wsb_text_input_(self);
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_LEAVE) {
        if (st->hovered_part != 0u) {
            st->hovered_part = 0u;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_MOVE) {
        LnvWsbGeom_ g = lnv_wsb_compute_geom_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
        uint8_t next_part = 0u;
        if (g.has_steppers) {
            if (lnv_wsb_pt_in_(event->position, g.inc_rect)) next_part = 1u;
            else if (lnv_wsb_pt_in_(event->position, g.dec_rect)) next_part = 2u;
        }
        if (next_part != st->hovered_part) {
            st->hovered_part = next_part;
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return false;
    }

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        LnvWsbGeom_ g = lnv_wsb_compute_geom_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
        bool had_focus = (n->states & LNV_STATE_FOCUSED) != 0u;
        bool hit_inc = g.has_steppers && lnv_wsb_pt_in_(event->position, g.inc_rect);
        bool hit_dec = g.has_steppers && lnv_wsb_pt_in_(event->position, g.dec_rect);
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        if (hit_inc || hit_dec) {
            /* Re-resolve after focus in case focus handler mutated/destroyed the node. */
            const LnvUiNode_ *n_cur = lnv_ui_get_node_(self->ui, self->node);
            LnvUiSpinBoxState_ *st_cur = (n_cur != NULL && n_cur->widget_id == LNV_WIDGET_SPIN_BOX)
                                             ? (LnvUiSpinBoxState_ *)n_cur->widget_state
                                             : NULL;
            if (st_cur != NULL && (n_cur->states & LNV_STATE_DISABLED) == 0u) {
                double delta = hit_inc ? st_cur->step : -st_cur->step;
                st_cur->editing = false;
                lnv_wsb_user_apply_(self->ui, self->node, st_cur,
                                    lnv_wsb_step_target_(st_cur->value, delta, st_cur->min_val, st_cur->max_val,
                                                         st_cur->decimals));
            }
        } else if (had_focus) {
            lnv_wsb_text_input_(self);
        }
        return true;
    }

    if (event->type == LNV_UI_EVENT_TEXT_INPUT && event->input != NULL && event->input->u.text.text != NULL) {
        const char *ins = event->input->u.text.text;
        size_t ins_len = strlen(ins);
        if (!st->editing) {
            st->editing = true;
            st->edit_len = 0u;
            st->edit_buf[0] = '\0';
        }
        if (st->edit_len + ins_len < sizeof(st->edit_buf)) {
            memcpy(st->edit_buf + st->edit_len, ins, ins_len);
            st->edit_len += ins_len;
            st->edit_buf[st->edit_len] = '\0';
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        }
        return true;
    }

    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        if (k == LNV_KEY_RETURN) {
            lnv_wsb_commit_edit_buf_(self->ui, self->node, st);
            return true;
        }
        if (k == LNV_KEY_ESCAPE && st->editing) {
            st->editing = false;
            st->edit_len = 0u;
            st->edit_buf[0] = '\0';
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        if (k == LNV_KEY_BACKSPACE && st->editing && st->edit_len > 0u) {
            while (st->edit_len > 0u && (((uint8_t)st->edit_buf[st->edit_len - 1u]) & 0xC0u) == 0x80u) {
                --st->edit_len;
            }
            if (st->edit_len > 0u) --st->edit_len;
            st->edit_buf[st->edit_len] = '\0';
            lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
            return true;
        }
        if (k == LNV_KEY_UP) {
            st->editing = false;
            lnv_wsb_user_apply_(self->ui, self->node, st,
                                lnv_wsb_step_target_(st->value, st->step, st->min_val, st->max_val, st->decimals));
            return true;
        }
        if (k == LNV_KEY_DOWN) {
            st->editing = false;
            lnv_wsb_user_apply_(self->ui, self->node, st,
                                lnv_wsb_step_target_(st->value, -st->step, st->min_val, st->max_val, st->decimals));
            return true;
        }
        if (k == LNV_KEY_PAGEUP) {
            st->editing = false;
            lnv_wsb_user_apply_(self->ui, self->node, st,
                                lnv_wsb_step_target_(st->value, lnv_wsb_big_step_(st->step),
                                                     st->min_val, st->max_val, st->decimals));
            return true;
        }
        if (k == LNV_KEY_PAGEDOWN) {
            st->editing = false;
            lnv_wsb_user_apply_(self->ui, self->node, st,
                                lnv_wsb_step_target_(st->value, -lnv_wsb_big_step_(st->step),
                                                     st->min_val, st->max_val, st->decimals));
            return true;
        }
        if (k == LNV_KEY_HOME) {
            st->editing = false;
            lnv_wsb_user_apply_(self->ui, self->node, st, st->min_val);
            return true;
        }
        if (k == LNV_KEY_END) {
            st->editing = false;
            lnv_wsb_user_apply_(self->ui, self->node, st, st->max_val);
            return true;
        }
    }

    if (event->type == LNV_UI_EVENT_POINTER_WHEEL && event->input != NULL &&
        (n->states & LNV_STATE_FOCUSED) != 0u) {
        float wy = event->input->u.pointer.wheel_y;
        float notches;
        double delta;
        if (!isfinite(wy) || wy == 0.0f) return false;
        /* A touchpad sends many small parts: one step for each whole notch. */
        if ((wy > 0.0f) != (st->wheel_rest > 0.0f)) st->wheel_rest = 0.0f;
        st->wheel_rest = fmaxf(-100.0f, fminf(st->wheel_rest + wy, 100.0f));
        notches = truncf(st->wheel_rest * 1.001f);
        if (notches == 0.0f) return true;
        st->wheel_rest -= notches;
        delta = (double)notches * st->step;
        st->editing = false;
        lnv_wsb_user_apply_(self->ui, self->node, st,
                            lnv_wsb_step_target_(st->value, delta, st->min_val, st->max_val, st->decimals));
        return true;
    }
    return false;
}

static void lnv_wsb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiSpinBoxState_ *st = (const LnvUiSpinBoxState_ *)self->state;
    out->role = LNV_ROLE_SPIN_BUTTON;
    if (st != NULL) {
        out->value = (float)st->value;
        out->min_value = (float)st->min_val;
        out->max_value = (float)st->max_val;
        out->value_text = st->display_buf;
    }
}

static LnvRect lnv_wsb_step_btn_rect_(const LnvUi *ui, LnvNode node, uint32_t sub_id)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    LnvWsbGeom_ g = lnv_wsb_compute_geom_(n, lnv_node_window_bounds(ui, node));
    if (!g.has_steppers) return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
    if (sub_id == 1u) return g.inc_rect;
    if (sub_id == 2u) return g.dec_rect;
    return lnv_rect(0.0f, 0.0f, 0.0f, 0.0f);
}

static uint32_t lnv_wsb_sem_virtual_children_(const LnvWidgetSelf *self, uint32_t *out_sub_ids, uint32_t max)
{
    LNV_UNUSED(self);
    if (out_sub_ids != NULL) {
        if (max >= 1u) out_sub_ids[0] = 1u;
        if (max >= 2u) out_sub_ids[1] = 2u;
    }
    return 2u;
}

static LnvResult lnv_wsb_sem_info_(const LnvWidgetSelf *self, uint32_t sub_id, LnvSemanticInfo *io_info)
{
    const LnvUiSpinBoxState_ *st = (const LnvUiSpinBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL || io_info == NULL) return LNV_ERR_STALE_HANDLE;
    if (sub_id == 0u) {
        io_info->base.actions |= LNV_SEM_ACTION_INCREMENT | LNV_SEM_ACTION_DECREMENT | LNV_SEM_ACTION_SET_VALUE;
        io_info->step = (float)st->step;
        return LNV_OK;
    }
    if (sub_id != 1u && sub_id != 2u) return LNV_ERR_NOT_FOUND;
    io_info->base.role = LNV_ROLE_BUTTON;
    io_info->base.name = lnv_ui_get_builtin_str_(
        self->ui, (sub_id == 1u) ? LNV_UI_STR_SPIN_INCREMENT : LNV_UI_STR_SPIN_DECREMENT);
    io_info->base.actions = LNV_SEM_ACTION_CLICK;
    io_info->set_size = 2u;
    io_info->pos_in_set = sub_id;
    if (n->layout.has_arranged) {
        io_info->bounds_dip = lnv_wsb_step_btn_rect_(self->ui, self->node, sub_id);
    }
    return LNV_OK;
}

static LnvResult lnv_wsb_sem_action_(const LnvWidgetSelf *self, uint32_t sub_id, uint32_t action, const LnvValue *arg)
{
    LnvUiSpinBoxState_ *st = (LnvUiSpinBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return LNV_ERR_STALE_HANDLE;
    if ((n->states & LNV_STATE_DISABLED) != 0u) return LNV_ERR_PRECONDITION;

    if (sub_id == 1u || sub_id == 2u) {
        double delta;
        if (action != LNV_SEM_ACTION_CLICK) return LNV_ERR_UNSUPPORTED;
        delta = (sub_id == 1u) ? st->step : -st->step;
        st->editing = false;
        lnv_wsb_user_apply_(self->ui, self->node, st,
                            lnv_wsb_step_target_(st->value, delta, st->min_val, st->max_val, st->decimals));
        return LNV_OK;
    }
    if (sub_id != 0u) return LNV_ERR_NOT_FOUND;

    if (action == LNV_SEM_ACTION_INCREMENT || action == LNV_SEM_ACTION_DECREMENT) {
        double delta = (action == LNV_SEM_ACTION_INCREMENT) ? st->step : -st->step;
        st->editing = false;
        lnv_wsb_user_apply_(self->ui, self->node, st,
                            lnv_wsb_step_target_(st->value, delta, st->min_val, st->max_val, st->decimals));
        return LNV_OK;
    }
    if (action == LNV_SEM_ACTION_SET_VALUE) {
        double val = 0.0;
        if (arg == NULL) return LNV_ERR_INVALID_ARGUMENT;
        if (arg->type == LNV_VALUE_FLOAT) {
            val = (double)arg->u.f;
        } else if (arg->type == LNV_VALUE_INT32) {
            val = (double)arg->u.i;
        } else if (arg->type == LNV_VALUE_STRING && arg->u.str.ptr != NULL) {
            size_t consumed = 0u;
            if (lnv_parse_f64(arg->u.str.ptr, arg->u.str.len, &val, &consumed) != LNV_OK ||
                consumed != arg->u.str.len) {
                return LNV_ERR_INVALID_DATA;
            }
        } else {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (!isfinite(val)) return LNV_ERR_INVALID_ARGUMENT;
        st->editing = false;
        lnv_wsb_user_apply_(self->ui, self->node, st, lnv_wsb_round_decimals_(val, st->decimals));
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

static uint32_t lnv_wsb_sem_hit_test_sub_(const LnvWidgetSelf *self, LnvVec2 local_point)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvWsbGeom_ g;
    if (n == NULL) return 0u;
    g = lnv_wsb_compute_geom_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    if (!g.has_steppers) return 0u;
    if (lnv_wsb_pt_in_(local_point, g.inc_rect)) return 1u;
    if (lnv_wsb_pt_in_(local_point, g.dec_rect)) return 2u;
    return 0u;
}

static void lnv_wsb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiSpinBoxState_ *st = (LnvUiSpinBoxState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiPropEntry_ *pe;
    LnvValue v;
    bool own;
    if (st == NULL || n == NULL) return;
    own = st->internal_prop_write;
    st->internal_prop_write = false;
    if (own) return;
    pe = lnv_uireg_prop_by_id_(self->ui, prop);
    if (pe == NULL || !lnv_uiprop_is_applicable_(self->ui, n, pe)) return;
    memset(&v, 0, sizeof(v));
    (void)lnv_uiprop_eval_(self->ui, n, pe, &v);
    if (prop == LNV_PROP_VALUE && v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) {
        st->value = lnv_wsb_clamp_((double)v.u.f, st->min_val, st->max_val);
        lnv_wsb_sync_props_(self->ui, self->node, st);
    } else if (prop == LNV_PROP_MIN && v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) {
        st->min_val = (double)v.u.f;
        if (st->max_val < st->min_val) st->max_val = st->min_val;
        st->value = lnv_wsb_clamp_(st->value, st->min_val, st->max_val);
        lnv_wsb_sync_props_(self->ui, self->node, st);
    } else if (prop == LNV_PROP_MAX && v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) {
        st->max_val = (double)v.u.f;
        if (st->min_val > st->max_val) st->min_val = st->max_val;
        st->value = lnv_wsb_clamp_(st->value, st->min_val, st->max_val);
        lnv_wsb_sync_props_(self->ui, self->node, st);
    } else if (prop == LNV_PROP_STEP && v.type == LNV_VALUE_FLOAT && isfinite(v.u.f) && v.u.f > 0.0f) {
        st->step = (double)v.u.f;
        lnv_wsb_sync_props_(self->ui, self->node, st);
    } else if (prop == LNV_PROP_DECIMALS && v.type == LNV_VALUE_INT32 && v.u.i >= 0 && v.u.i <= 15) {
        st->decimals = v.u.i;
        lnv_wsb_sync_props_(self->ui, self->node, st);
    }
}

/* ==== Public C API (ui_pro.h) ================================================================ */

LnvResult lnv_spin_box_set_value(LnvUi *ui, LnvNode node, double value)
{
    LnvUiSpinBoxState_ *st = NULL;
    LnvResult r = lnv_wsb_resolve_(ui, node, &st, NULL);
    if (r == LNV_OK) r = lnv_ui_check_mutable_(ui, "lnv_spin_box_set_value");
    if (r != LNV_OK) return r;
    st->editing = false;
    st->value = lnv_wsb_clamp_(value, st->min_val, st->max_val);
    lnv_wsb_sync_props_(ui, node, st);
    return LNV_OK;
}

LnvResult lnv_spin_box_get_value(const LnvUi *ui, LnvNode node, double *out_value)
{
    LnvUiSpinBoxState_ *st = NULL;
    LnvResult r;
    if (out_value == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_wsb_resolve_(ui, node, &st, NULL);
    if (r != LNV_OK) return r;
    *out_value = st->value;
    return LNV_OK;
}

LnvResult lnv_spin_box_set_range(LnvUi *ui, LnvNode node,
                                 double min_val, double max_val,
                                 double step, int32_t decimals)
{
    LnvUiSpinBoxState_ *st = NULL;
    LnvResult r;
    if (!isfinite(min_val) || !isfinite(max_val) || min_val > max_val ||
        !isfinite(step) || step <= 0.0 || decimals < 0 || decimals > 15) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_wsb_resolve_mutable_(ui, node, "lnv_spin_box_set_range", &st, NULL);
    if (r != LNV_OK) return r;
    st->min_val = min_val;
    st->max_val = max_val;
    st->step = step;
    st->decimals = decimals;
    st->value = lnv_wsb_clamp_(st->value, min_val, max_val);
    lnv_wsb_sync_props_(ui, node, st);
    return LNV_OK;
}

/* ==== Registration =========================================================================== */

static const LnvUiCallbacksSem_ lnv_cb_spin_box_ = {
    (uint32_t)sizeof(LnvUiCallbacksSem_),
    lnv_wsb_init_, lnv_wsb_fini_, lnv_wsb_measure_, NULL, lnv_wsb_draw_,
    lnv_wsb_event_, lnv_wsb_semantics_, lnv_wsb_prop_changed_, NULL,
    lnv_wsb_sem_virtual_children_, lnv_wsb_sem_info_, lnv_wsb_sem_action_,
    NULL, lnv_wsb_sem_hit_test_sub_
};

LnvResult lnv_ui_register_widget_spin_box(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_spin_box_, &lnv_cb_spin_box_,
                                                    sizeof(LnvUiSpinBoxState_),
                                                    LNV_ALIGNOF(LnvUiSpinBoxState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_SPIN_BOX, &lnv_hooks_leave_);
    return r;
}
