/*
 * Lunivect UI - Phase 2 input & display controls: CheckBox, RadioButton, Switch, ProgressBar, Slider, Tooltip
 * (T2-UI-02 PR 2, RFC-0011 §6, §10, §11, §13).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

/* ==== Shared Control Helpers (lnv_wc_*) ====================================================== */

static bool lnv_wc_bool_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, bool def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_BOOL) return v.u.b;
    }
    return def_v;
}

static float lnv_wc_float_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, float def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) return v.u.f;
    }
    return def_v;
}

static uint32_t lnv_wc_enum_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, uint32_t def_v)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_ENUM) return v.u.bits;
    }
    return def_v;
}

static const char *lnv_wc_str_prop_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId pid, size_t *out_len)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, pid);
    if (out_len != NULL) *out_len = 0u;
    if (pe != NULL && lnv_uiprop_is_applicable_(ui, n, pe)) {
        LnvValue v;
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING && v.u.str.ptr != NULL) {
            if (out_len != NULL) *out_len = v.u.str.len;
            return v.u.str.ptr;
        }
    }
    return NULL;
}

static bool lnv_wc_is_disabled_(const LnvUiNode_ *n)
{
    return n == NULL || (n->states & LNV_STATE_DISABLED) != 0u || (n->layout_cache.flags & LNV_UI_HOT_FLAG_ENABLED) == 0u;
}

static bool lnv_wc_is_rtl_(const LnvUiNode_ *n)
{
    return n != NULL && n->layout_cache.direction == 2u;
}

static bool lnv_wc_reduced_motion_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

static float lnv_wc_clampf_(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void lnv_wc_emit_bool_change_(LnvUi *ui, LnvNode node, LnvPropId prop, bool old_b, bool new_b)
{
    LnvValueChangedEventArgs va;
    memset(&va, 0, sizeof(va));
    va.property = prop;
    va.old_value.type = LNV_VALUE_BOOL;
    va.old_value.u.b = old_b;
    va.new_value.type = LNV_VALUE_BOOL;
    va.new_value.u.b = new_b;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
}

static void lnv_wc_emit_float_change_(LnvUi *ui, LnvNode node, LnvPropId prop, float old_f, float new_f)
{
    LnvValueChangedEventArgs va;
    memset(&va, 0, sizeof(va));
    va.property = prop;
    va.old_value.type = LNV_VALUE_FLOAT;
    va.old_value.u.f = old_f;
    va.new_value.type = LNV_VALUE_FLOAT;
    va.new_value.u.f = new_f;
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE, &va);
    (void)lnv_uiev_dispatch_ext_(ui, node, LNV_UI_EVENT_CHANGE, LNV_ROUTING_BUBBLE, NULL);
}

static void lnv_wc_sync_checked_state_(LnvUi *ui, LnvNode node, bool checked)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, node);
    bool has = n != NULL && (n->states & LNV_STATE_CHECKED) != 0u;
    if (has != checked) {
        (void)lnv_node_set_state(ui, node, LNV_STATE_CHECKED, checked);
    }
}

static LnvMeasureResult lnv_wc_measure_labeled_(LnvUi *ui, const LnvUiNode_ *n, LnvUiTextCache_ *tc,
                                                float ind_w, float ind_h, float gap, LnvConstraints c)
{
    LnvMeasureResult out;
    size_t tlen = 0u;
    const char *txt = lnv_wc_str_prop_(ui, n, LNV_PROP_TEXT, &tlen);
    float total_w = ind_w;
    float total_h = ind_h;
    out.baseline = ind_h * 0.8f;

    if (txt != NULL && tlen > 0u) {
        LnvUiTextParams_ tp;
        LnvMeasureResult tm;
        memset(&tp, 0, sizeof(tp));
        tp.text = txt;
        tp.text_len = tlen;
        tp.max_width = isfinite(c.max_width) ? fmaxf(0.0f, c.max_width - ind_w - gap) : INFINITY;
        tp.wrap = 0u;
        tm = lnv_w_text_cache_measure_(ui, n, tc, &tp);
        total_w = ind_w + gap + tm.size.x;
        total_h = fmaxf(ind_h, tm.size.y);
        if (!isnan(tm.baseline)) {
            out.baseline = (total_h - tm.size.y) * 0.5f + tm.baseline;
        }
    } else if (tc->layout != NULL) {
        lnv_w_text_cache_fini_(ui, tc);
    }

    total_h = fmaxf(total_h, 24.0f);
    out.size.x = fmaxf(c.min_width, fminf(total_w, c.max_width));
    out.size.y = fmaxf(c.min_height, fminf(total_h, c.max_height));
    return out;
}

static void lnv_wc_labeled_rects_(const LnvUiNode_ *n, LnvRect bounds, float ind_w, float ind_h, float gap,
                                  LnvRect *out_ind, LnvRect *out_text)
{
    LnvRect cr = lnv_w_content_rect_(n, bounds);
    bool rtl = lnv_wc_is_rtl_(n);
    float iy = cr.y + (cr.h - ind_h) * 0.5f;
    if (rtl) {
        *out_ind = lnv_rect(cr.x + cr.w - ind_w, iy, ind_w, ind_h);
        *out_text = lnv_rect(cr.x, cr.y, fmaxf(0.0f, cr.w - ind_w - gap), cr.h);
    } else {
        *out_ind = lnv_rect(cr.x, iy, ind_w, ind_h);
        *out_text = lnv_rect(cr.x + ind_w + gap, cr.y, fmaxf(0.0f, cr.w - ind_w - gap), cr.h);
    }
}

static LnvColor8 lnv_wc_label_color_(const LnvUi *ui, const LnvUiNode_ *n)
{
    if (lnv_wc_is_disabled_(n) && !lnv_w_has_local_or_binding_(n, LNV_PROP_FOREGROUND)) {
        return lnv_w_theme_color_(ui, n, "color.textDisabled", lnv_color8(154u, 164u, 178u, 255u));
    }
    return lnv_w_effective_fg_(ui, n);
}

static void lnv_wc_draw_cached_label_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvRect text_r,
                                      bool rtl, LnvColor8 color)
{
    float ox, oy;
    bool clip_it;
    if (tc == NULL || tc->layout == NULL || text_r.w <= 0.0f || text_r.h <= 0.0f) return;
    oy = text_r.y + (text_r.h - tc->measured_h) * 0.5f;
    ox = rtl ? (text_r.x + fmaxf(0.0f, text_r.w - tc->measured_w)) : text_r.x;
    clip_it = lnv_w_text_too_large_(ui, tc, text_r);
    lnv_w_text_cache_draw_(ui, canvas, tc, lnv_vec2(ox, oy), text_r, clip_it, color);
}

/* ==== CheckBox =============================================================================== */

typedef struct LnvUiToggleState_ {
    LnvUiTextCache_ cache;
    bool in_sync;
} LnvUiToggleState_;

static LnvResult lnv_wc_cb_init_(const LnvWidgetSelf *self)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL) {
        lnv_wc_sync_checked_state_(self->ui, self->node, lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false));
    }
    return LNV_OK;
}

static void lnv_wc_toggle_fini_(const LnvWidgetSelf *self)
{
    LnvUiToggleState_ *st = (LnvUiToggleState_ *)self->state;
    if (st != NULL) lnv_w_text_cache_fini_(self->ui, &st->cache);
}

static void lnv_wc_cb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_CHECKED) {
        const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
        if (n != NULL) {
            lnv_wc_sync_checked_state_(self->ui, self->node, lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false));
        }
    }
}

static void lnv_wc_cb_toggle_(const LnvWidgetSelf *self)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    bool old_c, indet, new_c;
    if (lnv_wc_is_disabled_(n)) return;
    old_c = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
    indet = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_INDETERMINATE, false);
    if (indet) {
        (void)lnv_node_set_bool(self->ui, self->node, LNV_PROP_INDETERMINATE, false);
        new_c = true;
    } else {
        new_c = !old_c;
    }
    (void)lnv_node_set_bool(self->ui, self->node, LNV_PROP_CHECKED, new_c);
    lnv_wc_sync_checked_state_(self->ui, self->node, new_c);
    lnv_wc_emit_bool_change_(self->ui, self->node, LNV_PROP_CHECKED, old_c, new_c);
}

static bool lnv_wc_cb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (lnv_wc_is_disabled_(n)) return false;
    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        (void)lnv_node_capture_pointer(self->ui, self->node, event->input->u.pointer.pointer_id);
        return true;
    }
    if (event->type == LNV_UI_EVENT_CLICK) {
        const LnvClickEventArgs *ca = (const LnvClickEventArgs *)event->args;
        if (ca == NULL || ca->button == LNV_BUTTON_LEFT) {
            lnv_wc_cb_toggle_(self);
            return true;
        }
    }
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL && event->input->u.key.key == LNV_KEY_SPACE) {
        lnv_wc_cb_toggle_(self);
        return true;
    }
    return false;
}

static LnvMeasureResult lnv_wc_cb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiToggleState_ *st = (LnvUiToggleState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult zero = {lnv_vec2(0.0f, 0.0f), NAN};
    if (st == NULL || n == NULL) return zero;
    return lnv_wc_measure_labeled_(self->ui, n, &st->cache, 18.0f, 18.0f, 8.0f, c);
}

static void lnv_wc_cb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiToggleState_ *st = (const LnvUiToggleState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect ind_r, txt_r;
    bool checked, indet, hover, pressed, disabled;
    LnvCornerRadii rr = lnv_corner_radii(4.0f);
    if (st == NULL || n == NULL) return;

    lnv_wc_labeled_rects_(n, bounds, 18.0f, 18.0f, 8.0f, &ind_r, &txt_r);
    checked = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
    indet = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_INDETERMINATE, false);
    hover = (n->states & LNV_STATE_HOVER) != 0u;
    pressed = (n->states & LNV_STATE_PRESSED) != 0u;
    disabled = lnv_wc_is_disabled_(n);

    if (checked || indet) {
        LnvColor8 fill = lnv_w_theme_color_(self->ui, n,
                                            pressed ? "color.accentPressed" : (hover ? "color.accentHover" : "color.accent"),
                                            lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
        LnvColor8 glyph = lnv_w_theme_color_(self->ui, n, "color.accentText", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
        LnvPaint fp, gp;
        LnvStroke gs;
        if (disabled) {
            fill = lnv_w_color_with_alpha_(fill, 0.5f);
            glyph = lnv_w_color_with_alpha_(glyph, 0.7f);
        }
        fp = lnv_paint_solid(fill);
        lnv_canvas_fill_rounded_rect(canvas, ind_r, rr, &fp);

        gp = lnv_paint_solid(glyph);
        memset(&gs, 0, sizeof(gs));
        gs.width = 2.0f;
        gs.cap = LNV_STROKE_CAP_ROUND;
        gs.join = LNV_STROKE_JOIN_ROUND;
        if (indet) {
            lnv_canvas_stroke_line(canvas, lnv_vec2(ind_r.x + 4.0f, ind_r.y + 9.0f),
                                   lnv_vec2(ind_r.x + 14.0f, ind_r.y + 9.0f), &gs, &gp);
        } else {
            LnvVec2 pts[3];
            pts[0] = lnv_vec2(ind_r.x + 4.0f, ind_r.y + 9.5f);
            pts[1] = lnv_vec2(ind_r.x + 7.5f, ind_r.y + 13.0f);
            pts[2] = lnv_vec2(ind_r.x + 14.0f, ind_r.y + 5.5f);
            lnv_canvas_stroke_polyline(canvas, pts, 3u, &gs, &gp);
        }
    } else {
        LnvColor8 bg = lnv_w_theme_color_(self->ui, n,
                                          pressed ? "color.surfacePressed" : (hover ? "color.surfaceHover" : "color.surface"),
                                          lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
        LnvColor8 br = lnv_w_theme_color_(self->ui, n,
                                          disabled ? "color.border" : (hover ? "color.accent" : "color.borderStrong"),
                                          lnv_color8(0x94u, 0xA0u, 0xB0u, 0xFFu));
        LnvPaint fp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(bg, 0.6f) : bg);
        LnvPaint bp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(br, 0.6f) : br);
        LnvStroke bs;
        lnv_canvas_fill_rounded_rect(canvas, ind_r, rr, &fp);
        memset(&bs, 0, sizeof(bs));
        bs.width = 1.5f;
        bs.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, ind_r, rr, &bs, &bp);
    }

    lnv_wc_draw_cached_label_(self->ui, canvas, &st->cache, txt_r, lnv_wc_is_rtl_(n),
                              lnv_wc_label_color_(self->ui, n));
    lnv_w_draw_focus_ring_(self->ui, n, canvas, ind_r, rr);
}

static void lnv_wc_cb_semantics_(const LnvWidgetSelf *self, LnvSemantics *out)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL && lnv_wc_bool_prop_(self->ui, n, LNV_PROP_INDETERMINATE, false)) {
        out->states &= ~LNV_SEM_STATE_CHECKED;
        out->states |= LNV_SEM_STATE_MIXED;
    }
}

static const LnvUiCallbacksShort_ lnv_cb_check_box_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), lnv_wc_cb_init_, lnv_wc_toggle_fini_, lnv_wc_cb_measure_, NULL,
    lnv_wc_cb_draw_, lnv_wc_cb_event_, lnv_wc_cb_semantics_, lnv_wc_cb_prop_changed_, NULL
};

/* ==== RadioButton ============================================================================ */

static bool lnv_wc_rb_same_group_(const LnvUi *ui, const LnvUiNode_ *a, const LnvUiNode_ *b)
{
    size_t la = 0u, lb = 0u;
    const char *ga = lnv_wc_str_prop_(ui, a, LNV_PROP_GROUP_NAME, &la);
    const char *gb = lnv_wc_str_prop_(ui, b, LNV_PROP_GROUP_NAME, &lb);
    if (la == 0u && lb == 0u) return a->parent.id == b->parent.id;
    if (la != lb || ga == NULL || gb == NULL) return false;
    return memcmp(ga, gb, la) == 0;
}

static LnvNode lnv_wc_rb_scope_root_(const LnvUi *ui, const LnvUiNode_ *n)
{
    size_t gl = 0u;
    const LnvUiPropEntry_ *ps;
    LnvNode cur;
    uint32_t guard = 0u;
    (void)lnv_wc_str_prop_(ui, n, LNV_PROP_GROUP_NAME, &gl);
    if (gl == 0u) return n->parent;
    ps = lnv_uireg_prop_by_id_(ui, LNV_PROP_FOCUS_SCOPE);
    cur = n->parent;
    while (cur.id != 0u && guard++ <= LNV_UI_MAX_DEPTH + 1u) {
        const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur);
        if (cn == NULL) break;
        if (ps != NULL) {
            LnvValue v;
            (void)lnv_uiprop_eval_(ui, cn, ps, &v);
            if (v.type == LNV_VALUE_BOOL && v.u.b) return cur;
        }
        if (cn->parent.id == 0u) return cur;
        cur = cn->parent;
    }
    return ui->root;
}

static void lnv_wc_rb_collect_peers_rec_(LnvUi *ui, LnvNode cur_h, const LnvUiNode_ *ref, bool named)
{
    const LnvUiNode_ *cn = lnv_ui_get_node_(ui, cur_h);
    LnvNode ch;
    if (cn == NULL) return;
    ch = cn->first_child;
    while (ch.id != 0u) {
        const LnvUiNode_ *child = lnv_ui_get_node_(ui, ch);
        if (child == NULL) break;
        if (child->widget_id == LNV_WIDGET_RADIO_BUTTON && lnv_wc_rb_same_group_(ui, ref, child)) {
            if (lnv_vec_push(&ui->widget_node_scratch, &ch) != LNV_OK) return;
        }
        if (named && child->first_child.id != 0u) {
            lnv_wc_rb_collect_peers_rec_(ui, ch, ref, true);
        }
        ch = child->next_sibling;
    }
}

static size_t lnv_wc_rb_collect_peers_(LnvUi *ui, const LnvUiNode_ *n)
{
    size_t gl = 0u;
    size_t mark = ui->widget_node_scratch.count;
    LnvNode scope;
    if (n == NULL) return 0u;
    (void)lnv_wc_str_prop_(ui, n, LNV_PROP_GROUP_NAME, &gl);
    scope = lnv_wc_rb_scope_root_(ui, n);
    if (scope.id == 0u) return 0u;
    lnv_wc_rb_collect_peers_rec_(ui, scope, n, gl > 0u);
    return ui->widget_node_scratch.count - mark;
}

static void lnv_wc_rb_uncheck_peers_(LnvUi *ui, LnvNode chosen, bool emit_peer_change)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, chosen);
    size_t mark, cnt, i;
    if (n == NULL) return;
    mark = ui->widget_node_scratch.count;
    cnt = lnv_wc_rb_collect_peers_(ui, n);
    for (i = 0u; i < cnt; ++i) {
        LnvNode peer = *LNV_VEC_AT(&ui->widget_node_scratch, LnvNode, mark + i);
        LnvUiNode_ *pn;
        LnvUiToggleState_ *pst;
        if (peer.id == chosen.id) continue;
        pn = lnv_ui_get_node_(ui, peer);
        if (pn == NULL || !lnv_wc_bool_prop_(ui, pn, LNV_PROP_CHECKED, false)) continue;
        pst = (LnvUiToggleState_ *)pn->widget_state;
        if (pst != NULL) pst->in_sync = true;
        (void)lnv_node_set_bool(ui, peer, LNV_PROP_CHECKED, false);
        lnv_wc_sync_checked_state_(ui, peer, false);
        if (pst != NULL) pst->in_sync = false;
        if (emit_peer_change) {
            lnv_wc_emit_bool_change_(ui, peer, LNV_PROP_CHECKED, true, false);
        }
    }
    ui->widget_node_scratch.count = mark;
}

static LnvResult lnv_wc_rb_init_(const LnvWidgetSelf *self)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL) {
        bool c = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
        lnv_wc_sync_checked_state_(self->ui, self->node, c);
        if (c) lnv_wc_rb_uncheck_peers_(self->ui, self->node, false);
    }
    return LNV_OK;
}

static void lnv_wc_rb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiToggleState_ *st = (LnvUiToggleState_ *)self->state;
    if (prop == LNV_PROP_CHECKED && (st == NULL || !st->in_sync)) {
        const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
        if (n != NULL) {
            bool c = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
            lnv_wc_sync_checked_state_(self->ui, self->node, c);
            if (c) lnv_wc_rb_uncheck_peers_(self->ui, self->node, false);
        }
    }
}

static void lnv_wc_rb_select_(LnvUi *ui, LnvNode target)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(ui, target);
    LnvUiToggleState_ *st;
    if (lnv_wc_is_disabled_(n)) return;
    if (lnv_wc_bool_prop_(ui, n, LNV_PROP_CHECKED, false)) return;
    st = (LnvUiToggleState_ *)n->widget_state;
    if (st != NULL) st->in_sync = true;
    (void)lnv_node_set_bool(ui, target, LNV_PROP_CHECKED, true);
    lnv_wc_sync_checked_state_(ui, target, true);
    if (st != NULL) st->in_sync = false;
    lnv_wc_rb_uncheck_peers_(ui, target, false);
    lnv_wc_emit_bool_change_(ui, target, LNV_PROP_CHECKED, false, true);
}

static bool lnv_wc_rb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (lnv_wc_is_disabled_(n)) return false;
    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        (void)lnv_node_capture_pointer(self->ui, self->node, event->input->u.pointer.pointer_id);
        return true;
    }
    if (event->type == LNV_UI_EVENT_CLICK) {
        const LnvClickEventArgs *ca = (const LnvClickEventArgs *)event->args;
        if (ca == NULL || ca->button == LNV_BUTTON_LEFT) {
            lnv_wc_rb_select_(self->ui, self->node);
            return true;
        }
    }
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        if (k == LNV_KEY_SPACE) {
            lnv_wc_rb_select_(self->ui, self->node);
            return true;
        }
        if (k == LNV_KEY_UP || k == LNV_KEY_DOWN || k == LNV_KEY_LEFT || k == LNV_KEY_RIGHT) {
            int dir = (k == LNV_KEY_DOWN || k == LNV_KEY_RIGHT) ? 1 : -1;
            size_t mark = self->ui->widget_node_scratch.count;
            size_t cnt = lnv_wc_rb_collect_peers_(self->ui, n);
            size_t idx = cnt, step;
            LnvNode chosen = {0u};
            for (step = 0u; step < cnt; ++step) {
                LnvNode p = *LNV_VEC_AT(&self->ui->widget_node_scratch, LnvNode, mark + step);
                if (p.id == self->node.id) {
                    idx = step;
                    break;
                }
            }
            if (idx < cnt && cnt > 1u) {
                for (step = 1u; step < cnt; ++step) {
                    size_t next = (dir > 0) ? ((idx + step) % cnt) : ((idx + cnt - (step % cnt)) % cnt);
                    LnvNode cand = *LNV_VEC_AT(&self->ui->widget_node_scratch, LnvNode, mark + next);
                    const LnvUiNode_ *pn = lnv_ui_get_node_(self->ui, cand);
                    if (pn != NULL && !lnv_wc_is_disabled_(pn) && pn->layout_cache.visibility == 0u) {
                        chosen = cand;
                        break;
                    }
                }
            }
            self->ui->widget_node_scratch.count = mark;
            if (chosen.id != 0u) {
                (void)lnv_node_focus(self->ui, chosen, LNV_FOCUS_ARROW);
                lnv_wc_rb_select_(self->ui, chosen);
            }
            return true;
        }
    }
    return false;
}

static LnvMeasureResult lnv_wc_rb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiToggleState_ *st = (LnvUiToggleState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult zero = {lnv_vec2(0.0f, 0.0f), NAN};
    if (st == NULL || n == NULL) return zero;
    return lnv_wc_measure_labeled_(self->ui, n, &st->cache, 18.0f, 18.0f, 8.0f, c);
}

static void lnv_wc_rb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiToggleState_ *st = (const LnvUiToggleState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect ind_r, txt_r;
    bool checked, hover, pressed, disabled;
    LnvCornerRadii circ_r = lnv_corner_radii(9.0f);
    if (st == NULL || n == NULL) return;

    lnv_wc_labeled_rects_(n, bounds, 18.0f, 18.0f, 8.0f, &ind_r, &txt_r);
    checked = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
    hover = (n->states & LNV_STATE_HOVER) != 0u;
    pressed = (n->states & LNV_STATE_PRESSED) != 0u;
    disabled = lnv_wc_is_disabled_(n);

    {
        LnvColor8 bg = lnv_w_theme_color_(self->ui, n,
                                          pressed ? "color.surfacePressed" : (hover ? "color.surfaceHover" : "color.surface"),
                                          lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
        LnvColor8 accent = lnv_w_theme_color_(self->ui, n,
                                              pressed ? "color.accentPressed" : (hover ? "color.accentHover" : "color.accent"),
                                              lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
        LnvColor8 border = checked ? accent
                                   : lnv_w_theme_color_(self->ui, n,
                                                        disabled ? "color.border" : (hover ? "color.accent" : "color.borderStrong"),
                                                        lnv_color8(0x94u, 0xA0u, 0xB0u, 0xFFu));
        LnvPaint fp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(bg, 0.6f) : bg);
        LnvPaint bp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(border, 0.5f) : border);
        LnvStroke bs;
        lnv_canvas_fill_rounded_rect(canvas, ind_r, circ_r, &fp);
        memset(&bs, 0, sizeof(bs));
        bs.width = checked ? 2.0f : 1.5f;
        bs.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, ind_r, circ_r, &bs, &bp);

        if (checked) {
            LnvRect dot = lnv_rect(ind_r.x + 5.0f, ind_r.y + 5.0f, 8.0f, 8.0f);
            LnvPaint dp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(accent, 0.5f) : accent);
            lnv_canvas_fill_rounded_rect(canvas, dot, lnv_corner_radii(4.0f), &dp);
        }
    }

    lnv_wc_draw_cached_label_(self->ui, canvas, &st->cache, txt_r, lnv_wc_is_rtl_(n),
                              lnv_wc_label_color_(self->ui, n));
    lnv_w_draw_focus_ring_(self->ui, n, canvas, ind_r, circ_r);
}

static const LnvUiCallbacksShort_ lnv_cb_radio_button_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), lnv_wc_rb_init_, lnv_wc_toggle_fini_, lnv_wc_rb_measure_, NULL,
    lnv_wc_rb_draw_, lnv_wc_rb_event_, NULL, lnv_wc_rb_prop_changed_, NULL
};

/* ==== Switch ================================================================================= */

typedef struct LnvUiSwitchState_ {
    LnvUiTextCache_ cache;
    float anim_from;
    float anim_to;
    int64_t anim_start_ns;
    bool animating;
    bool interactive_toggle;
} LnvUiSwitchState_;

#define LNV_WC_SWITCH_ANIM_NS (120LL * LNV_NS_PER_MS)

static LnvResult lnv_wc_sw_init_(const LnvWidgetSelf *self)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL) {
        lnv_wc_sync_checked_state_(self->ui, self->node, lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false));
    }
    return LNV_OK;
}

static void lnv_wc_sw_fini_(const LnvWidgetSelf *self)
{
    LnvUiSwitchState_ *st = (LnvUiSwitchState_ *)self->state;
    if (st != NULL) lnv_w_text_cache_fini_(self->ui, &st->cache);
}

static void lnv_wc_sw_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiSwitchState_ *st = (LnvUiSwitchState_ *)self->state;
    if (prop == LNV_PROP_CHECKED) {
        const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
        bool c = n != NULL && lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
        lnv_wc_sync_checked_state_(self->ui, self->node, c);
        if (st != NULL && !st->interactive_toggle) {
            st->animating = false;
            st->anim_to = c ? 1.0f : 0.0f;
            st->anim_from = st->anim_to;
        }
    }
}

static float lnv_wc_sw_thumb_t_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiSwitchState_ *st)
{
    bool c = lnv_wc_bool_prop_(ui, n, LNV_PROP_CHECKED, false);
    if (!st->animating || lnv_wc_reduced_motion_(ui) || !ui->has_frame) {
        return c ? 1.0f : 0.0f;
    }
    {
        int64_t elapsed = ui->frame.time_ns - st->anim_start_ns;
        float u = (elapsed <= 0) ? 0.0f : ((elapsed >= LNV_WC_SWITCH_ANIM_NS) ? 1.0f : ((float)elapsed / (float)LNV_WC_SWITCH_ANIM_NS));
        float eased = u * u * (3.0f - 2.0f * u);
        return st->anim_from + (st->anim_to - st->anim_from) * eased;
    }
}

static void lnv_wc_sw_toggle_(const LnvWidgetSelf *self)
{
    LnvUiSwitchState_ *st = (LnvUiSwitchState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    bool old_c, new_c;
    if (lnv_wc_is_disabled_(n)) return;
    old_c = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
    new_c = !old_c;
    if (st != NULL) {
        float cur_t = lnv_wc_sw_thumb_t_(self->ui, n, st);
        st->interactive_toggle = true;
        (void)lnv_node_set_bool(self->ui, self->node, LNV_PROP_CHECKED, new_c);
        lnv_wc_sync_checked_state_(self->ui, self->node, new_c);
        st->interactive_toggle = false;
        if (!lnv_wc_reduced_motion_(self->ui) && self->ui->has_frame) {
            st->anim_from = cur_t;
            st->anim_to = new_c ? 1.0f : 0.0f;
            st->anim_start_ns = self->ui->frame.time_ns;
            st->animating = true;
            lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, 16LL * LNV_NS_PER_MS));
        } else {
            st->animating = false;
        }
    } else {
        (void)lnv_node_set_bool(self->ui, self->node, LNV_PROP_CHECKED, new_c);
        lnv_wc_sync_checked_state_(self->ui, self->node, new_c);
    }
    lnv_wc_emit_bool_change_(self->ui, self->node, LNV_PROP_CHECKED, old_c, new_c);
}

static bool lnv_wc_sw_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiSwitchState_ *st = (LnvUiSwitchState_ *)self->state;
    LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (event->type == LNV_UI_EVENT_TIMER && st != NULL && st->animating) {
        lnv_ui_mark_node_dirty_handle_(self->ui, self->node, LNV_UI_DIRTY_RENDER);
        if (!self->ui->has_frame || lnv_wc_reduced_motion_(self->ui) ||
            (self->ui->frame.time_ns - st->anim_start_ns) >= LNV_WC_SWITCH_ANIM_NS) {
            st->animating = false;
        } else {
            lnv_widget_request_timer(self, lnv_ui_deadline_add_(self->ui->frame.time_ns, 16LL * LNV_NS_PER_MS));
        }
        return true;
    }
    if (lnv_wc_is_disabled_(n)) return false;
    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        (void)lnv_node_capture_pointer(self->ui, self->node, event->input->u.pointer.pointer_id);
        return true;
    }
    if (event->type == LNV_UI_EVENT_CLICK) {
        const LnvClickEventArgs *ca = (const LnvClickEventArgs *)event->args;
        if (ca == NULL || ca->button == LNV_BUTTON_LEFT) {
            lnv_wc_sw_toggle_(self);
            return true;
        }
    }
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL &&
        (event->input->u.key.key == LNV_KEY_SPACE || event->input->u.key.key == LNV_KEY_RETURN)) {
        lnv_wc_sw_toggle_(self);
        return true;
    }
    return false;
}

static LnvMeasureResult lnv_wc_sw_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiSwitchState_ *st = (LnvUiSwitchState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult zero = {lnv_vec2(0.0f, 0.0f), NAN};
    if (st == NULL || n == NULL) return zero;
    return lnv_wc_measure_labeled_(self->ui, n, &st->cache, 38.0f, 20.0f, 8.0f, c);
}

static void lnv_wc_sw_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiSwitchState_ *st = (const LnvUiSwitchState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect tr, txt_r, thumb_r;
    bool checked, hover, pressed, disabled, rtl;
    float t, t_vis, tx;
    LnvCornerRadii pill_r = lnv_corner_radii(10.0f);
    if (st == NULL || n == NULL) return;

    lnv_wc_labeled_rects_(n, bounds, 38.0f, 20.0f, 8.0f, &tr, &txt_r);
    checked = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_CHECKED, false);
    hover = (n->states & LNV_STATE_HOVER) != 0u;
    pressed = (n->states & LNV_STATE_PRESSED) != 0u;
    disabled = lnv_wc_is_disabled_(n);
    rtl = lnv_wc_is_rtl_(n);
    t = lnv_wc_sw_thumb_t_(self->ui, n, st);
    t_vis = rtl ? (1.0f - t) : t;

    if (checked) {
        LnvColor8 fill = lnv_w_theme_color_(self->ui, n,
                                            pressed ? "color.accentPressed" : (hover ? "color.accentHover" : "color.accent"),
                                            lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
        LnvPaint fp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(fill, 0.5f) : fill);
        lnv_canvas_fill_rounded_rect(canvas, tr, pill_r, &fp);
    } else {
        LnvColor8 bg = lnv_w_theme_color_(self->ui, n,
                                          pressed ? "color.surfacePressed" : (hover ? "color.surfaceHover" : "color.surfaceSubtle"),
                                          lnv_color8(0xEFu, 0xF2u, 0xF6u, 0xFFu));
        LnvColor8 br = lnv_w_theme_color_(self->ui, n,
                                          disabled ? "color.border" : (hover ? "color.accent" : "color.borderStrong"),
                                          lnv_color8(0x94u, 0xA0u, 0xB0u, 0xFFu));
        LnvPaint fp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(bg, 0.6f) : bg);
        LnvPaint bp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(br, 0.5f) : br);
        LnvStroke bs;
        lnv_canvas_fill_rounded_rect(canvas, tr, pill_r, &fp);
        memset(&bs, 0, sizeof(bs));
        bs.width = 1.25f;
        bs.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, tr, pill_r, &bs, &bp);
    }

    tx = tr.x + 3.0f + (tr.w - 20.0f) * t_vis;
    thumb_r = lnv_rect(tx, tr.y + 3.0f, 14.0f, 14.0f);
    {
        LnvColor8 tc = checked ? lnv_w_theme_color_(self->ui, n, "color.accentText", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu))
                               : lnv_w_theme_color_(self->ui, n, "color.textMuted", lnv_color8(0x59u, 0x63u, 0x70u, 0xFFu));
        LnvPaint tp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(tc, 0.55f) : tc);
        lnv_canvas_fill_rounded_rect(canvas, thumb_r, lnv_corner_radii(7.0f), &tp);
    }

    lnv_wc_draw_cached_label_(self->ui, canvas, &st->cache, txt_r, rtl, lnv_wc_label_color_(self->ui, n));
    lnv_w_draw_focus_ring_(self->ui, n, canvas, tr, pill_r);
}

static const LnvUiCallbacksShort_ lnv_cb_switch_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), lnv_wc_sw_init_, lnv_wc_sw_fini_, lnv_wc_sw_measure_, NULL,
    lnv_wc_sw_draw_, lnv_wc_sw_event_, NULL, lnv_wc_sw_prop_changed_, NULL
};

/* ==== ProgressBar ============================================================================ */

typedef struct LnvUiProgressState_ {
    bool timer_active;
} LnvUiProgressState_;

static void lnv_wc_pb_maybe_arm_timer_(const LnvWidgetSelf *self)
{
    LnvUiProgressState_ *st = (LnvUiProgressState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    bool indet;
    if (st == NULL || n == NULL) return;
    indet = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_INDETERMINATE, false);
    if (indet && n->layout_cache.visibility == 0u) {
        int64_t base = self->ui->has_frame ? self->ui->frame.time_ns : 0;
        st->timer_active = true;
        lnv_widget_request_timer(self, lnv_ui_deadline_add_(base, 16LL * LNV_NS_PER_MS));
    } else {
        st->timer_active = false;
    }
}

static void lnv_wc_pb_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_INDETERMINATE || prop == LNV_PROP_VISIBILITY) {
        lnv_wc_pb_maybe_arm_timer_(self);
    }
}

static bool lnv_wc_pb_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    if (event->type == LNV_UI_EVENT_TIMER) {
        LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
        if (n != NULL && lnv_wc_bool_prop_(self->ui, n, LNV_PROP_INDETERMINATE, false) &&
            lnv_w_shown_(self->ui, self->node, n->layout.bounds.w, n->layout.bounds.h)) {
            lnv_ui_mark_node_dirty_(self->ui, n, LNV_UI_DIRTY_RENDER);
            lnv_wc_pb_maybe_arm_timer_(self);
        } else if (self->state != NULL) {
            ((LnvUiProgressState_ *)self->state)->timer_active = false;
        }
        return true;
    }
    return false;
}

static LnvMeasureResult lnv_wc_pb_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvMeasureResult m;
    (void)self;
    m.size.x = fmaxf(c.min_width, fminf(160.0f, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(8.0f, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wc_pb_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr, tr;
    float h, rad, lo, hi, val;
    bool indet, disabled, rtl;
    LnvCornerRadii rr;
    if (n == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    h = fminf(cr.h, fmaxf(6.0f, cr.h));
    tr = lnv_rect(cr.x, cr.y + (cr.h - h) * 0.5f, cr.w, h);
    rad = h * 0.5f;
    rr = lnv_corner_radii(rad);
    lo = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MIN, 0.0f);
    hi = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MAX, 100.0f);
    val = lnv_wc_float_prop_(self->ui, n, LNV_PROP_VALUE, 0.0f);
    indet = lnv_wc_bool_prop_(self->ui, n, LNV_PROP_INDETERMINATE, false);
    disabled = lnv_wc_is_disabled_(n);
    rtl = lnv_wc_is_rtl_(n);

    {
        LnvColor8 track = lnv_w_theme_color_(self->ui, n, "color.surfaceSubtle", lnv_color8(0xEEu, 0xF1u, 0xF6u, 0xFFu));
        LnvColor8 br = lnv_w_theme_color_(self->ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
        LnvPaint tp = lnv_paint_solid(track);
        LnvPaint bp = lnv_paint_solid(lnv_w_color_with_alpha_(br, 0.7f));
        LnvStroke bs;
        lnv_canvas_fill_rounded_rect(canvas, tr, rr, &tp);
        memset(&bs, 0, sizeof(bs));
        bs.width = 1.0f;
        bs.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_rounded_rect(canvas, tr, rr, &bs, &bp);
    }

    {
        LnvColor8 fill = lnv_w_theme_color_(self->ui, n, "color.accent", lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
        LnvPaint fp = lnv_paint_solid(disabled ? lnv_w_color_with_alpha_(fill, 0.5f) : fill);
        if (indet) {
            float bar_w = tr.w * 0.35f;
            float phase = 0.5f;
            float bx, calm;
            const LnvUiProgressState_ *st = (const LnvUiProgressState_ *)self->state;
            /* Drawn, so it is shown: it may have stopped while something above it was not. */
            if (st != NULL && !st->timer_active) lnv_wc_pb_maybe_arm_timer_(self);
            if (lnv_w_progress_calm_(self->ui, &calm)) {
                fp = lnv_paint_solid(lnv_w_color_with_alpha_(fill, disabled ? 0.5f * calm : calm));
            } else if (self->ui->has_frame) {
                int64_t period = 1500LL * LNV_NS_PER_MS;
                int64_t mod = self->ui->frame.time_ns % period;
                if (mod < 0) mod += period;
                phase = (float)mod / (float)period;
            }
            if (rtl) phase = 1.0f - phase;
            bx = tr.x - bar_w + (tr.w + bar_w) * phase;
            lnv_uidraw_push_clip_(self->ui, canvas, tr, rr);
            lnv_canvas_fill_rounded_rect(canvas, lnv_rect(bx, tr.y, bar_w, tr.h), rr, &fp);
            lnv_canvas_pop(canvas);
        } else {
            float frac = (hi > lo) ? lnv_wc_clampf_((val - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
            float fw = tr.w * frac;
            if (fw > 0.5f) lnv_uidraw_bar_part_(self->ui, canvas, tr, rad, rtl, fw, &fp);
        }
    }
}

static const LnvUiCallbacksShort_ lnv_cb_progress_bar_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, NULL, lnv_wc_pb_measure_, NULL,
    lnv_wc_pb_draw_, lnv_wc_pb_event_, NULL, lnv_wc_pb_prop_changed_, NULL
};

/* ==== Slider ================================================================================= */

typedef struct LnvUiSliderState_ {
    bool dragging;
    bool changed_in_drag;
    uint64_t drag_pointer_id;
} LnvUiSliderState_;

static float lnv_wc_sl_snap_(float v, float lo, float hi, float step)
{
    float clamped;
    if (!(hi > lo)) return lo;
    clamped = lnv_wc_clampf_(v, lo, hi);
    if (step > 0.0f) {
        clamped = lo + floorf((clamped - lo) / step + 0.5f) * step;
        clamped = lnv_wc_clampf_(clamped, lo, hi);
    }
    return clamped;
}

static float lnv_wc_sl_value_from_point_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 local_pt)
{
    LnvRect cr = lnv_w_content_rect_(n, lnv_rect(0.0f, 0.0f, n->layout.bounds.w, n->layout.bounds.h));
    uint32_t orient = lnv_wc_enum_prop_(ui, n, LNV_PROP_ORIENTATION, 0u);
    float lo = lnv_wc_float_prop_(ui, n, LNV_PROP_MIN, 0.0f);
    float hi = lnv_wc_float_prop_(ui, n, LNV_PROP_MAX, 100.0f);
    float step = lnv_wc_float_prop_(ui, n, LNV_PROP_STEP, 0.0f);
    float r = 8.0f;
    float t = 0.0f;

    if (orient == 1u) { /* vertical: bottom = min, top = max */
        float span = fmaxf(1.0f, cr.h - 2.0f * r);
        t = 1.0f - lnv_wc_clampf_((local_pt.y - (cr.y + r)) / span, 0.0f, 1.0f);
    } else { /* horizontal */
        float span = fmaxf(1.0f, cr.w - 2.0f * r);
        t = lnv_wc_clampf_((local_pt.x - (cr.x + r)) / span, 0.0f, 1.0f);
        if (lnv_wc_is_rtl_(n)) t = 1.0f - t;
    }
    return lnv_wc_sl_snap_(lo + t * (hi - lo), lo, hi, step);
}

static bool lnv_wc_sl_apply_value_(const LnvWidgetSelf *self, float target_val, bool emit_commit)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    float lo, hi, step, old_v, new_v;
    if (n == NULL) return false;
    lo = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MIN, 0.0f);
    hi = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MAX, 100.0f);
    step = lnv_wc_float_prop_(self->ui, n, LNV_PROP_STEP, 0.0f);
    old_v = lnv_wc_float_prop_(self->ui, n, LNV_PROP_VALUE, 0.0f);
    new_v = lnv_wc_sl_snap_(target_val, lo, hi, step);
    if (fabsf(new_v - old_v) <= 1e-6f) return false;
    (void)lnv_node_set_float(self->ui, self->node, LNV_PROP_VALUE, new_v);
    lnv_wc_emit_float_change_(self->ui, self->node, LNV_PROP_VALUE, old_v, new_v);
    if (emit_commit) {
        (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
    }
    return true;
}

static void lnv_wc_sl_release_(const LnvWidgetSelf *self, LnvUiSliderState_ *st, bool release_capture)
{
    bool changed = st->changed_in_drag;
    uint64_t pid = st->drag_pointer_id;
    st->dragging = false;
    st->changed_in_drag = false;
    /* Only drop the pointer track on UP/CANCEL; calling lnv_ui_release_pointer on a still-active
     * first finger during second-finger takeover removes that finger from two-finger gestures (pinch). */
    if (release_capture) (void)lnv_ui_release_pointer(self->ui, pid);
    if (changed) {
        (void)lnv_uiev_dispatch_ext_(self->ui, self->node, LNV_UI_EVENT_VALUE_COMMITTED, LNV_ROUTING_BUBBLE, NULL);
    }
}

static bool lnv_wc_sl_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiSliderState_ *st = (LnvUiSliderState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (st == NULL || n == NULL) return false;
    /* A cancel ends the drag of a slider that was disabled meanwhile. */
    if (lnv_wc_is_disabled_(n) && event->type != LNV_UI_EVENT_POINTER_CANCEL) return false;

    if (event->type == LNV_UI_EVENT_POINTER_DOWN && event->input != NULL &&
        event->input->u.pointer.button == LNV_BUTTON_LEFT) {
        uint64_t pid = event->input->u.pointer.pointer_id;
        float nv;
        (void)lnv_node_focus(self->ui, self->node, LNV_FOCUS_POINTER);
        n = lnv_ui_get_node_(self->ui, self->node);
        st = (LnvUiSliderState_ *)lnv_ui_builtin_state_(self->ui, n, LNV_WIDGET_SLIDER);
        if (st == NULL || lnv_wc_is_disabled_(n)) return true;
        if (st->dragging) {
            /* Commit the first pointer's drag before another pointer takes over. */
            lnv_wc_sl_release_(self, st, false);
            n = lnv_ui_get_node_(self->ui, self->node);
            st = (LnvUiSliderState_ *)lnv_ui_builtin_state_(self->ui, n, LNV_WIDGET_SLIDER);
            if (st == NULL || lnv_wc_is_disabled_(n)) return true;
        }
        (void)lnv_node_capture_pointer(self->ui, self->node, pid);
        st->dragging = true;
        st->changed_in_drag = false;
        st->drag_pointer_id = pid;
        nv = lnv_wc_sl_value_from_point_(self->ui, n, event->position);
        if (lnv_wc_sl_apply_value_(self, nv, false)) {
            st = (LnvUiSliderState_ *)lnv_ui_builtin_state_(self->ui, lnv_ui_get_node_(self->ui, self->node), LNV_WIDGET_SLIDER);
            if (st != NULL) st->changed_in_drag = true;
        }
        return true;
    }
    if (event->type == LNV_UI_EVENT_POINTER_MOVE && st->dragging) {
        if (event->input == NULL || event->input->u.pointer.pointer_id == st->drag_pointer_id) {
            float nv = lnv_wc_sl_value_from_point_(self->ui, n, event->position);
            if (lnv_wc_sl_apply_value_(self, nv, false)) {
                st = (LnvUiSliderState_ *)lnv_ui_builtin_state_(self->ui, lnv_ui_get_node_(self->ui, self->node), LNV_WIDGET_SLIDER);
                if (st != NULL) st->changed_in_drag = true;
            }
            return true;
        }
    }
    if ((event->type == LNV_UI_EVENT_POINTER_UP || event->type == LNV_UI_EVENT_POINTER_CANCEL) && st->dragging) {
        if (event->input == NULL || event->input->u.pointer.pointer_id == st->drag_pointer_id) {
            lnv_wc_sl_release_(self, st, true);
            return true;
        }
    }
    if (event->type == LNV_UI_EVENT_KEY_DOWN && event->input != NULL) {
        LnvKey k = event->input->u.key.key;
        float lo = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MIN, 0.0f);
        float hi = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MAX, 100.0f);
        float step = lnv_wc_float_prop_(self->ui, n, LNV_PROP_STEP, 0.0f);
        float cur = lnv_wc_float_prop_(self->ui, n, LNV_PROP_VALUE, 0.0f);
        uint32_t orient = lnv_wc_enum_prop_(self->ui, n, LNV_PROP_ORIENTATION, 0u);
        bool rtl_h = (orient == 0u && lnv_wc_is_rtl_(n));
        float range = fmaxf(0.0f, hi - lo);
        float inc = (step > 0.0f) ? step : (range * 0.01f);
        float page = (step > 0.0f) ? fmaxf(step * 5.0f, range * 0.1f) : (range * 0.1f);
        float target = cur;
        bool handled = true;

        if (k == LNV_KEY_RIGHT) target = cur + (rtl_h ? -inc : inc);
        else if (k == LNV_KEY_LEFT) target = cur + (rtl_h ? inc : -inc);
        else if (k == LNV_KEY_UP) target = cur + inc;
        else if (k == LNV_KEY_DOWN) target = cur - inc;
        else if (k == LNV_KEY_PAGEUP) target = cur + page;
        else if (k == LNV_KEY_PAGEDOWN) target = cur - page;
        else if (k == LNV_KEY_HOME) target = lo;
        else if (k == LNV_KEY_END) target = hi;
        else handled = false;

        if (handled) {
            (void)lnv_wc_sl_apply_value_(self, target, true);
            return true;
        }
    }
    return false;
}

static LnvMeasureResult lnv_wc_sl_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t orient = n != NULL ? lnv_wc_enum_prop_(self->ui, n, LNV_PROP_ORIENTATION, 0u) : 0u;
    float dw = (orient == 1u) ? 24.0f : 160.0f;
    float dh = (orient == 1u) ? 160.0f : 24.0f;
    LnvMeasureResult m;
    m.size.x = fmaxf(c.min_width, fminf(dw, c.max_width));
    m.size.y = fmaxf(c.min_height, fminf(dh, c.max_height));
    m.baseline = NAN;
    return m;
}

static void lnv_wc_sl_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr, track_r, fill_r, thumb_r;
    uint32_t orient;
    float lo, hi, val, frac, r = 8.0f, th = 4.0f;
    float cx, cy;
    bool hover, pressed, disabled, rtl;
    LnvColor8 track_c, border_c, accent_c, surf_c;
    LnvPaint tp, bp, ap, sp;
    LnvStroke bs, ts;

    if (n == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    orient = lnv_wc_enum_prop_(self->ui, n, LNV_PROP_ORIENTATION, 0u);
    lo = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MIN, 0.0f);
    hi = lnv_wc_float_prop_(self->ui, n, LNV_PROP_MAX, 100.0f);
    val = lnv_wc_float_prop_(self->ui, n, LNV_PROP_VALUE, 0.0f);
    frac = (hi > lo) ? lnv_wc_clampf_((val - lo) / (hi - lo), 0.0f, 1.0f) : 0.0f;
    hover = (n->states & LNV_STATE_HOVER) != 0u;
    pressed = (n->states & LNV_STATE_PRESSED) != 0u;
    disabled = lnv_wc_is_disabled_(n);
    rtl = lnv_wc_is_rtl_(n);

    if (orient == 1u) {
        float span = fmaxf(0.0f, cr.h - 2.0f * r);
        cx = cr.x + cr.w * 0.5f;
        cy = cr.y + r + span * (1.0f - frac);
        track_r = lnv_rect(cx - th * 0.5f, cr.y + r, th, span);
        fill_r = lnv_rect(cx - th * 0.5f, cy, th, fmaxf(0.0f, (cr.y + r + span) - cy));
    } else {
        float span = fmaxf(0.0f, cr.w - 2.0f * r);
        float t_vis = rtl ? (1.0f - frac) : frac;
        cx = cr.x + r + span * t_vis;
        cy = cr.y + cr.h * 0.5f;
        track_r = lnv_rect(cr.x + r, cy - th * 0.5f, span, th);
        fill_r = rtl ? lnv_rect(cx, cy - th * 0.5f, fmaxf(0.0f, (cr.x + r + span) - cx), th)
                     : lnv_rect(cr.x + r, cy - th * 0.5f, fmaxf(0.0f, cx - (cr.x + r)), th);
    }

    track_c = lnv_w_theme_color_(self->ui, n, "color.borderStrong", lnv_color8(0xB4u, 0xBFu, 0xCEu, 0xFFu));
    border_c = lnv_w_theme_color_(self->ui, n, "color.border", lnv_color8(0xD8u, 0xDEu, 0xE8u, 0xFFu));
    accent_c = lnv_w_theme_color_(self->ui, n,
                                  pressed ? "color.accentPressed" : (hover ? "color.accentHover" : "color.accent"),
                                  lnv_color8(0x25u, 0x63u, 0xEBu, 0xFFu));
    surf_c = lnv_w_theme_color_(self->ui, n, "color.surface", lnv_color8(0xFFu, 0xFFu, 0xFFu, 0xFFu));
    if (disabled) accent_c = lnv_w_color_with_alpha_(accent_c, 0.45f);

    tp = lnv_paint_solid(lnv_w_color_with_alpha_(track_c, 0.55f));
    bp = lnv_paint_solid(border_c);
    ap = lnv_paint_solid(accent_c);
    sp = lnv_paint_solid(surf_c);

    lnv_canvas_fill_rounded_rect(canvas, track_r, lnv_corner_radii(2.0f), &tp);

    if (fill_r.w > 0.5f && fill_r.h > 0.5f) {
        lnv_canvas_fill_rounded_rect(canvas, fill_r, lnv_corner_radii(2.0f), &ap);
    }

    thumb_r = lnv_rect(cx - r, cy - r, 2.0f * r, 2.0f * r);
    if (!disabled) {
        LnvPaint sh = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 28u));
        LnvRect sr = lnv_rect(cx - r, cy - r + 1.0f, 2.0f * r, 2.0f * r);
        lnv_canvas_fill_rounded_rect(canvas, sr, lnv_corner_radii(r), &sh);
    }
    if ((pressed || hover) && !disabled) {
        LnvPaint halo = lnv_paint_solid(lnv_w_color_with_alpha_(accent_c, pressed ? 0.24f : 0.12f));
        LnvRect hr = lnv_rect(cx - r - 3.0f, cy - r - 3.0f, 2.0f * (r + 3.0f), 2.0f * (r + 3.0f));
        lnv_canvas_fill_rounded_rect(canvas, hr, lnv_corner_radii(r + 3.0f), &halo);
    }
    lnv_canvas_fill_rounded_rect(canvas, thumb_r, lnv_corner_radii(r), &sp);
    memset(&ts, 0, sizeof(ts));
    ts.width = 2.0f;
    ts.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rounded_rect(canvas, thumb_r, lnv_corner_radii(r), &ts, disabled ? &bp : &ap);
    (void)bs;

    lnv_w_draw_focus_ring_(self->ui, n, canvas, thumb_r, lnv_corner_radii(r));
}

static const LnvUiCallbacksShort_ lnv_cb_slider_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, NULL, lnv_wc_sl_measure_, NULL,
    lnv_wc_sl_draw_, lnv_wc_sl_event_, NULL, NULL, NULL
};

/* ==== Tooltip (text or single child, non-focusable overlay label) ============================ */

typedef struct LnvUiTooltipState_ {
    LnvUiTextCache_ cache;
} LnvUiTooltipState_;

static void lnv_wc_tt_fini_(const LnvWidgetSelf *self)
{
    LnvUiTooltipState_ *st = (LnvUiTooltipState_ *)self->state;
    if (st != NULL) lnv_w_text_cache_fini_(self->ui, &st->cache);
}

static LnvMeasureResult lnv_wc_tt_measure_(const LnvWidgetSelf *self, LnvConstraints c)
{
    LnvUiTooltipState_ *st = (LnvUiTooltipState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvMeasureResult zero = {lnv_vec2(0.0f, 0.0f), NAN};
    size_t tlen = 0u;
    const char *txt;
    if (st == NULL || n == NULL) return zero;
    if (n->first_child.id != 0u) {
        return lnv_w_measure_single_child_(self, c, false);
    }
    txt = lnv_wc_str_prop_(self->ui, n, LNV_PROP_TEXT, &tlen);
    if (txt != NULL && tlen > 0u) {
        LnvUiTextParams_ tp;
        LnvMeasureResult m;
        memset(&tp, 0, sizeof(tp));
        tp.text = txt;
        tp.text_len = tlen;
        tp.max_width = fminf(c.max_width, 320.0f);
        tp.wrap = 1u;
        m = lnv_w_text_cache_measure_(self->ui, n, &st->cache, &tp);
        m.size.x = fmaxf(c.min_width, fminf(m.size.x, c.max_width));
        m.size.y = fmaxf(c.min_height, fminf(m.size.y, c.max_height));
        return m;
    }
    if (st->cache.layout != NULL) lnv_w_text_cache_fini_(self->ui, &st->cache);
    zero.size.x = fmaxf(c.min_width, 0.0f);
    zero.size.y = fmaxf(c.min_height, 0.0f);
    return zero;
}

static void lnv_wc_tt_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    if (n != NULL && n->first_child.id != 0u) {
        lnv_w_arrange_single_child_(self, content_rect, false);
    }
}

static void lnv_wc_tt_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiTooltipState_ *st = (const LnvUiTooltipState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    if (st == NULL || n == NULL || n->first_child.id != 0u || st->cache.layout == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;
    lnv_w_text_cache_draw_in_(self->ui, canvas, &st->cache, cr, lnv_w_effective_fg_(self->ui, n));
}

static const LnvUiCallbacksShort_ lnv_cb_tooltip_ = {
    (uint32_t)sizeof(LnvUiCallbacksShort_), NULL, lnv_wc_tt_fini_, lnv_wc_tt_measure_, lnv_wc_tt_arrange_,
    lnv_wc_tt_draw_, NULL, NULL, NULL, NULL
};

/* ==== Public Registration Functions (ui_widgets.h) =========================================== */

LnvResult lnv_ui_register_widget_check_box(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_check_box_, &lnv_cb_check_box_,
                                                    sizeof(LnvUiToggleState_), LNV_ALIGNOF(LnvUiToggleState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_CHECK_BOX, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_ui_register_widget_radio_button(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_radio_button_, &lnv_cb_radio_button_,
                                                    sizeof(LnvUiToggleState_), LNV_ALIGNOF(LnvUiToggleState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_RADIO_BUTTON, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_ui_register_widget_switch(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_switch_, &lnv_cb_switch_,
                                                    sizeof(LnvUiSwitchState_), LNV_ALIGNOF(LnvUiSwitchState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_SWITCH, &lnv_hooks_leave_);
    return r;
}

LnvResult lnv_ui_register_widget_progress_bar(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_progress_bar_, &lnv_cb_progress_bar_,
                                                    sizeof(LnvUiProgressState_), LNV_ALIGNOF(LnvUiProgressState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_PROGRESS_BAR, &lnv_hooks_leave_);
        lnv_uireg_set_touch_part_(ui, LNV_WIDGET_PROGRESS_BAR, lnv_uitouch_no_part_);
    }
    return r;
}

static bool lnv_wc_sl_touch_part_(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out)
{
    LNV_UNUSED(at);
    out->axes = lnv_wc_enum_prop_(ui, n, LNV_PROP_ORIENTATION, 0u) == 0u ? LNV_UITOUCH_X_ : LNV_UITOUCH_Y_;
    return true;
}

LnvResult lnv_ui_register_widget_slider(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_slider_, &lnv_cb_slider_,
                                                    sizeof(LnvUiSliderState_), LNV_ALIGNOF(LnvUiSliderState_));
    if (r == LNV_OK) {
        lnv_uireg_set_hooks_(ui, LNV_WIDGET_SLIDER, &lnv_hooks_leave_);
        lnv_uireg_set_touch_part_(ui, LNV_WIDGET_SLIDER, lnv_wc_sl_touch_part_);
    }
    return r;
}

LnvResult lnv_ui_register_widget_tooltip(LnvUi *ui)
{
    LnvResult r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_tooltip_, &lnv_cb_tooltip_,
                                                    sizeof(LnvUiTooltipState_), LNV_ALIGNOF(LnvUiTooltipState_));
    if (r == LNV_OK) lnv_uireg_set_hooks_(ui, LNV_WIDGET_TOOLTIP, &lnv_hooks_leave_);
    return r;
}
