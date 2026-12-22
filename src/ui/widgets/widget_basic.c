/*
 * Lunivect UI - Phase 2 basic display & action widgets: Panel, Window, Text, Icon, Button
 * (T2-UI-02 PR 1, RFC-0011 §6, §13).
 * SPDX-License-Identifier: MIT
 */
#include "widget_common.h"

#include <math.h>
#include <string.h>

/* ==== Panel (single-child themed surface container) ========================================== */

static LnvMeasureResult lnv_wb_panel_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    return lnv_w_measure_single_child_(self, constraints);
}

static void lnv_wb_panel_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    lnv_w_arrange_single_child_(self, content_rect, false);
}

static const LnvWidgetCallbacks lnv_cb_panel_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, lnv_wb_panel_measure_, lnv_wb_panel_arrange_,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* ==== Window (top-level content host with title metadata) ==================================== */

static LnvMeasureResult lnv_wb_window_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    return lnv_w_measure_single_child_(self, constraints);
}

static void lnv_wb_window_arrange_(const LnvWidgetSelf *self, LnvRect content_rect)
{
    lnv_w_arrange_single_child_(self, content_rect, false);
}

static const LnvWidgetCallbacks lnv_cb_window_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, lnv_wb_window_measure_, lnv_wb_window_arrange_,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};

/* ==== Text (cached LnvTextLayout with wrap/align/overflow/maxLines/lineHeight) =============== */

typedef struct LnvUiTextState_ {
    LnvUiTextCache_ cache;
} LnvUiTextState_;

static void lnv_wb_text_fini_(const LnvWidgetSelf *self)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    if (st != NULL) lnv_w_text_cache_fini_(self->ui, &st->cache);
}

static LnvMeasureResult lnv_wb_text_measure_(const LnvWidgetSelf *self, LnvConstraints constraints)
{
    LnvUiTextState_ *st = (LnvUiTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiPropEntry_ *p_text, *p_align, *p_wrap, *p_over, *p_ml, *p_lh;
    LnvValue v;
    LnvUiTextParams_ tp;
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
            case LNV_TEXT_ALIGN_CENTER: tp.align = 1u; break;
            case LNV_TEXT_ALIGN_END:    tp.align = 2u; break;
            case LNV_TEXT_ALIGN_LEFT:   tp.align = 3u; break;
            case LNV_TEXT_ALIGN_RIGHT:  tp.align = 4u; break;
            case LNV_TEXT_ALIGN_START:
            default:                    tp.align = 0u; break;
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
    tp.max_width = constraints.max_width;

    m = lnv_w_text_cache_measure_(self->ui, n, &st->cache, &tp);
    m.size.x = fmaxf(constraints.min_width, fminf(m.size.x, constraints.max_width));
    m.size.y = fmaxf(constraints.min_height, fminf(m.size.y, constraints.max_height));
    return m;
}

static void lnv_wb_text_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiTextState_ *st = (const LnvUiTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    LnvRect cr;
    if (st == NULL || n == NULL || st->cache.layout == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;
    {
        bool clip_it = (st->cache.measured_w > cr.w + 0.5f || st->cache.measured_h > cr.h + 0.5f);
        lnv_w_text_cache_draw_(self->ui, canvas, &st->cache, lnv_vec2(cr.x, cr.y), cr, clip_it,
                               lnv_w_effective_fg_(self->ui, n));
    }
}

static const LnvWidgetCallbacks lnv_cb_text_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), NULL, lnv_wb_text_fini_, lnv_wb_text_measure_, NULL,
    lnv_wb_text_draw_, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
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

static const LnvWidgetCallbacks lnv_cb_icon_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, lnv_wb_icon_measure_, NULL,
    lnv_wb_icon_draw_, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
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

static void lnv_wb_button_sync_variant_(const LnvWidgetSelf *self)
{
    LnvUiButtonState_ *st = (LnvUiButtonState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    uint32_t next_v;
    const char *old_cls, *new_cls;
    if (st == NULL || n == NULL) return;
    next_v = lnv_wb_button_variant_(self->ui, n);
    if (next_v == (uint32_t)st->applied_variant) return;
    old_cls = lnv_wb_button_variant_class_(st->applied_variant);
    new_cls = lnv_wb_button_variant_class_(next_v);
    if (old_cls != NULL) (void)lnv_node_remove_class(self->ui, self->node, old_cls);
    if (new_cls != NULL) (void)lnv_node_add_class(self->ui, self->node, new_cls);
    st->applied_variant = (uint8_t)next_v;
}

static LnvResult lnv_wb_button_init_(const LnvWidgetSelf *self)
{
    LnvUiButtonState_ *st = (LnvUiButtonState_ *)self->state;
    if (st != NULL) st->applied_variant = (uint8_t)LNV_BTN_VARIANT_SECONDARY;
    lnv_wb_button_sync_variant_(self);
    return LNV_OK;
}

static void lnv_wb_button_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    if (prop == LNV_PROP_VARIANT) {
        lnv_wb_button_sync_variant_(self);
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

    if (n->first_child.id != 0u) {
        LnvMeasureResult cm = lnv_widget_measure_child(self, n->first_child, constraints);
        m.size.x = fmaxf(constraints.min_width, fminf(cm.size.x, constraints.max_width));
        m.size.y = fmaxf(constraints.min_height, fminf(cm.size.y, constraints.max_height));
        m.baseline = cm.baseline;
        /* Shift baseline to match vertical centering performed in lnv_wb_button_arrange_. */
        if (!isnan(m.baseline) && m.size.y > cm.size.y) {
            m.baseline += (m.size.y - cm.size.y) * 0.5f;
        }
        return m;
    }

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
        bool clip_it = (st->label_cache.measured_w > cr.w + 0.5f || st->label_cache.measured_h > cr.h + 0.5f);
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

static const LnvWidgetCallbacks lnv_cb_button_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks), lnv_wb_button_init_, lnv_wb_button_fini_, lnv_wb_button_measure_,
    lnv_wb_button_arrange_, lnv_wb_button_draw_, lnv_wb_button_event_, NULL, lnv_wb_button_prop_changed_, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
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
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_text_, &lnv_cb_text_,
                                             sizeof(LnvUiTextState_), LNV_ALIGNOF(LnvUiTextState_));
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
