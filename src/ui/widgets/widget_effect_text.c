/*
 * Lunivect UI Pro - EffectText widget: gradient/brush fill, vector outline, per-piece reveal
 * animations, karaoke wipe, and looping marquee (T6-FX-07, RFC-0048 §3).
 * SPDX-License-Identifier: MIT
 */
#include "text_select.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

typedef struct LnvUiEffectTextState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ marquee_late;
} LnvUiEffectTextState_;

static bool lnv_wet_eval_brush_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, LnvPaint *out_paint)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    memset(out_paint, 0, sizeof(*out_paint));
    if (pe == NULL) return false;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    if (v.type == LNV_VALUE_COLOR) {
        if (v.u.color.a == 0u) return false;
        *out_paint = lnv_paint_solid(v.u.color);
        return true;
    }
    if (v.type == LNV_VALUE_BRUSH) {
        if (v.u.brush.kind == LNV_PAINT_SOLID) {
            if (v.u.brush.color.a == 0u) return false;
            *out_paint = lnv_paint_solid(v.u.brush.color);
            return true;
        }
        if (v.u.brush.stop_count < 2u || v.u.brush.stops == NULL) return false;
        out_paint->kind = v.u.brush.kind;
        out_paint->color = v.u.brush.color;
        out_paint->p0 = v.u.brush.p0;
        out_paint->p1 = v.u.brush.p1;
        out_paint->radius = v.u.brush.radius;
        out_paint->angle = v.u.brush.angle;
        out_paint->stops = v.u.brush.stops;
        out_paint->stop_count = v.u.brush.stop_count;
        out_paint->spread = v.u.brush.spread;
        return true;
    }
    return false;
}

static float lnv_wet_eval_float_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, float fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    if (pe == NULL) return fallback;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return (v.type == LNV_VALUE_FLOAT && isfinite(v.u.f)) ? v.u.f : fallback;
}

static LnvColor8 lnv_wet_eval_color_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, LnvColor8 fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    if (pe == NULL) return fallback;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_COLOR ? v.u.color : fallback;
}

typedef struct LnvWetShiftCtx_ {
    const LnvUiTextCache_ *tc;
    float box_w;
} LnvWetShiftCtx_;

static void lnv_wet_line_shift_cb_(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change)
{
    const LnvWetShiftCtx_ *ctx = (const LnvWetShiftCtx_ *)user;
    io_change->offset.x += lnv_w_text_line_shift_(ctx->tc, piece->line, ctx->box_w);
}

static LnvResult lnv_wet_init_(const LnvWidgetSelf *self)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (st != NULL) {
        st->ui = self->ui;
        st->node = self->node;
    }
    return LNV_OK;
}

static void lnv_wet_fini_(const LnvWidgetSelf *self)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (st != NULL) {
        lnv_ui_late_forget_(self->ui, &st->marquee_late);
    }
}

static void lnv_wet_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextCache_ *tc = NULL;
    const LnvUiTextSel_ *sel = NULL;
    bool fitted = false;
    LnvRect cr;
    LnvColor8 fg, dcol, outline_col;
    LnvPaint fill_paint, outline_paint;
    bool has_paint, has_outline, clip;
    float outline_w;

    if (n == NULL || !lnv_wb_text_effect_view_(self->ui, n, &tc, &fitted, &sel)) return;
    if (tc == NULL || tc->layout == NULL) return;
    cr = lnv_w_content_rect_(n, bounds);
    if (cr.w <= 0.0f || cr.h <= 0.0f) return;

    fg = lnv_w_effective_fg_(self->ui, n);
    dcol = lnv_wet_eval_color_(self->ui, n, LNV_PROP_TEXT_DECORATION_COLOR, lnv_color8(0u, 0u, 0u, 0u));
    has_paint = lnv_wet_eval_brush_(self->ui, n, LNV_PROP_TEXT_PAINT, &fill_paint);
    outline_w = lnv_wet_eval_float_(self->ui, n, LNV_PROP_TEXT_OUTLINE_WIDTH, 0.0f);
    if (outline_w < 0.0f) outline_w = 0.0f;
    outline_col = lnv_wet_eval_color_(self->ui, n, LNV_PROP_TEXT_OUTLINE_COLOR, lnv_color8(0u, 0u, 0u, 255u));
    has_outline = (outline_w > 0.0f && outline_col.a > 0u);
    clip = lnv_w_text_too_large_(self->ui, tc, cr);

    if (sel != NULL && sel->anchor != sel->caret) {
        if (clip) lnv_uidraw_push_clip_rect_(self->ui, canvas, cr);
        lnv_text_sel_draw_(self->ui, n, canvas, sel, tc->layout, fitted ? NULL : tc, cr);
        if (clip) lnv_canvas_pop(canvas);
    }

    /* Plain fast path when no effect properties are active. */
    if (!has_paint && !has_outline) {
        if (fitted) {
            lnv_w_text_cache_draw_dec_(self->ui, canvas, tc, lnv_vec2(cr.x, cr.y), cr, clip, fg, dcol);
        } else {
            lnv_w_text_cache_draw_in_dec_(self->ui, canvas, tc, cr, fg, dcol);
        }
        return;
    }

    if (!has_paint) {
        fill_paint = lnv_paint_solid(fg);
    }
    outline_paint = lnv_paint_solid(outline_col);

    {
        LnvTextDrawDesc desc = lnv_text_draw_desc_default();
        LnvWetShiftCtx_ sctx;
        LnvVec2 origin = lnv_vec2(cr.x, cr.y);
        LnvTextMetrics tm;
        bool need_line_shifts = false;

        lnv_text_layout_metrics(tc->layout, &tm);
        if (!fitted && tm.line_count > 0u) {
            if (tm.line_count == 1u) {
                origin.x += lnv_w_text_line_shift_(tc, 0u, cr.w);
            } else {
                uint32_t li;
                for (li = 0u; li < tm.line_count; ++li) {
                    if (lnv_w_text_line_shift_(tc, li, cr.w) != 0.0f) {
                        need_line_shifts = true;
                        break;
                    }
                }
            }
        }

        desc.fill = &fill_paint;
        if (has_outline) {
            desc.outline = &outline_paint;
            desc.outline_width = outline_w;
        }
        if (need_line_shifts) {
            sctx.tc = tc;
            sctx.box_w = cr.w;
            desc.change = lnv_wet_line_shift_cb_;
            desc.user = &sctx;
        }

        if (clip) {
            LnvRect cbox = lnv_rect(cr.x - outline_w, cr.y - outline_w,
                                    cr.w + 2.0f * outline_w, cr.h + 2.0f * outline_w);
            lnv_uidraw_push_clip_rect_(self->ui, canvas, cbox);
        }
        lnv_canvas_draw_text_layout_ex(canvas, tc->layout, origin, &desc);
        if (dcol.a != 0u && lnv_text_layout_decoration_count(tc->layout) > 0u) {
            /* Explicit textDecorationColor overrides the fill brush on decorations (RFC-0048 §2). */
            lnv_canvas_draw_text_decorations(canvas, tc->layout, origin, dcol);
        }
        if (clip) lnv_canvas_pop(canvas);
    }
}

static const LnvWidgetCallbacks lnv_cb_effect_text_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wet_init_, lnv_wet_fini_, NULL, NULL, lnv_wet_draw_,
    NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL,
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL,
};

LnvResult lnv_ui_register_widget_effect_text(LnvUi *ui)
{
    LnvResult r;
    if (ui == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_register_widget_text(ui);
    if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    return lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_effect_text_, &lnv_cb_effect_text_,
                                             sizeof(LnvUiEffectTextState_), LNV_ALIGNOF(LnvUiEffectTextState_));
}
