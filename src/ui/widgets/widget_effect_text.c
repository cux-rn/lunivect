/*
 * Lunivect UI Pro - EffectText widget: gradient/brush fill, vector outline, per-piece reveal
 * animations, karaoke wipe, and looping marquee (T6-FX-07, RFC-0048 §3).
 * SPDX-License-Identifier: MIT
 */
#include "text_select.h"
#include "../ui_late.h"

#include <math.h>
#include <string.h>

LNV_EXTERN_C_BEGIN
bool lnv_text_layout_run_bounds_(const LnvTextLayout *layout, uint32_t run_index, float *out_x0, float *out_x1);
LNV_EXTERN_C_END

#define LNV_WET_REVEAL_WINDOW_ 6.0f             /* simultaneous moving pieces in fade and rise (RFC-0048 §3) */
#define LNV_WET_MARQUEE_PAUSE_NS_ 1500000000LL  /* 1.5 s hold before and after each marquee loop */
#define LNV_WET_MARQUEE_FADE_DIP_ 16.0f         /* edge fade width at each scrolling end */

typedef struct LnvUiEffectTextState_ {
    LnvUi *ui;
    LnvNode node;
    LnvUiLate_ marquee_late;
    LnvUiTextCache_ marquee_cache; /* unclipped, un-ellipsized single-line layout for marquee */
    double marquee_offset;         /* DIP into current cycle [0, cycle_w) */
    int64_t marquee_last_ns;
    int64_t marquee_pause_rem_ns;  /* remaining pause time while !marquee_scrolling */
    bool marquee_init;
    bool marquee_scrolling;
    bool marquee_rtl;
    bool marquee_drawn;            /* true after draw; false if window stopped drawing */
    bool marquee_paused_ext;       /* frozen by hover / selection / disabled / hidden */
    uint32_t marquee_text_str_id;
} LnvUiEffectTextState_;

static bool lnv_wet_reduced_motion_(const LnvUi *ui)
{
    return ui->anim_driver != NULL && lnv_anim_driver_reduced_motion(ui->anim_driver);
}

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

static uint32_t lnv_wet_eval_enum_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, uint32_t fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    if (pe == NULL) return fallback;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_ENUM ? (uint32_t)v.u.bits : fallback;
}

static bool lnv_wet_eval_bool_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, bool fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    if (pe == NULL) return fallback;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_BOOL ? v.u.b : fallback;
}

static LnvColor8 lnv_wet_eval_color_(const LnvUi *ui, const LnvUiNode_ *n, LnvPropId id, LnvColor8 fallback)
{
    const LnvUiPropEntry_ *pe = lnv_uireg_prop_by_id_(ui, id);
    LnvValue v;
    if (pe == NULL) return fallback;
    (void)lnv_uiprop_eval_(ui, n, pe, &v);
    return v.type == LNV_VALUE_COLOR ? v.u.color : fallback;
}

/* ---- Reveal helpers -------------------------------------------------------------------------- */

typedef struct LnvWetChangeCtx_ {
    const LnvUiTextCache_ *tc;
    float box_w;
    bool apply_shift;
    uint32_t mode;
    float reveal;
    float rise_px;
    bool draw_rest;
} LnvWetChangeCtx_;

static float lnv_wet_piece_progress_(uint32_t mode, float reveal, uint32_t index, uint32_t count)
{
    if (count == 0u || reveal >= 1.0f) return 1.0f;
    if (reveal <= 0.0f) return 0.0f;
    if (mode == LNV_PROP_TEXT_REVEAL_MODE_TYPE) {
        uint32_t shown = (uint32_t)floorf(reveal * (float)count + 1e-6f);
        return index < shown ? 1.0f : 0.0f;
    }
    /* fade / rise: 6 pieces move simultaneously with uniform stagger; all reach 1 at reveal == 1. */
    {
        float span = (float)count + LNV_WET_REVEAL_WINDOW_ - 1.0f;
        float t = (reveal * span - (float)index) / LNV_WET_REVEAL_WINDOW_;
        if (t <= 0.0f) return 0.0f;
        if (t >= 1.0f) return 1.0f;
        return t;
    }
}

static void lnv_wet_change_cb_(void *user, const LnvGlyphPiece *piece, LnvGlyphChange *io_change)
{
    const LnvWetChangeCtx_ *ctx = (const LnvWetChangeCtx_ *)user;
    if (ctx->apply_shift) {
        io_change->offset.x += lnv_w_text_line_shift_(ctx->tc, piece->line, ctx->box_w);
    }
    if (ctx->reveal < 1.0f && ctx->mode != LNV_PROP_TEXT_REVEAL_MODE_WIPE) {
        float p = lnv_wet_piece_progress_(ctx->mode, ctx->reveal, piece->index, piece->count);
        if (ctx->draw_rest) {
            io_change->opacity *= (1.0f - p);
        } else {
            io_change->opacity *= p;
            if (ctx->mode == LNV_PROP_TEXT_REVEAL_MODE_RISE) {
                io_change->offset.y += (1.0f - p) * ctx->rise_px;
            }
        }
    }
}

static void lnv_wet_line_y_(const LnvTextLine *ln, float *out_top, float *out_h)
{
    float h = ln->ascent + ln->descent + ln->gap;
    float top = ln->baseline - ln->ascent - ln->gap * 0.5f;
    if (h <= 0.0f) {
        h = ln->ascent + ln->descent;
        top = ln->baseline - ln->ascent;
    }
    *out_top = top;
    *out_h = h;
}

static void lnv_wet_draw_pass_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, LnvVec2 origin,
                               const LnvPaint *fill, const LnvPaint *outline, float outline_w,
                               LnvColor8 dcol, LnvWetChangeCtx_ *cctx, bool use_change)
{
    LnvTextDrawDesc desc = lnv_text_draw_desc_default();
    desc.fill = fill;
    if (outline != NULL && outline_w > 0.0f) {
        desc.outline = outline;
        desc.outline_width = outline_w;
    }
    if (use_change) {
        desc.change = lnv_wet_change_cb_;
        desc.user = cctx;
    }
    lnv_canvas_draw_text_layout_ex(canvas, tc->layout, origin, &desc);
    if (dcol.a != 0u && lnv_text_layout_decoration_count(tc->layout) > 0u) {
        lnv_canvas_draw_text_decorations(canvas, tc->layout, origin, dcol);
    }
    LNV_UNUSED(ui);
}

/* Draw wipe mode clipped line-by-line (proportional to line width; RTL segments sweep from right). */
static void lnv_wet_draw_wipe_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, bool fitted,
                               LnvRect cr, LnvVec2 origin, const LnvPaint *fill, const LnvPaint *rest_paint,
                               const LnvPaint *outline, float outline_w, LnvColor8 dcol,
                               LnvWetChangeCtx_ *cctx, bool apply_shift, float reveal)
{
    LnvTextMetrics tm;
    float total_w = 0.0f, rem, pad_x, pad_y;
    uint32_t li, split_line;
    LnvTextLine ln;
    float split_top = 0.0f, split_h = 0.0f, split_cut;
    LnvRect full_box;

    lnv_text_layout_metrics(tc->layout, &tm);
    if (tm.line_count == 0u) return;
    for (li = 0u; li < tm.line_count; ++li) {
        if (lnv_text_layout_line(tc->layout, li, &ln) && ln.width > 0.0f) {
            total_w += ln.width;
        }
    }
    if (total_w <= 0.0f) return;

    pad_x = outline_w + 4.0f;
    pad_y = outline_w + 4.0f;
    full_box = lnv_rect(cr.x - pad_x, cr.y - pad_y, fmaxf(cr.w, tm.width) + 2.0f * pad_x,
                        fmaxf(cr.h, tm.height) + 2.0f * pad_y);

    if (reveal <= 0.0f) {
        if (rest_paint != NULL) {
            lnv_wet_draw_pass_(ui, canvas, tc, origin, rest_paint, outline, outline_w, dcol, cctx, apply_shift);
        }
        return;
    }

    rem = reveal * total_w;
    split_line = tm.line_count;
    for (li = 0u; li < tm.line_count; ++li) {
        float lw = 0.0f;
        if (lnv_text_layout_line(tc->layout, li, &ln) && ln.width > 0.0f) lw = ln.width;
        if (rem < lw) {
            split_line = li;
            break;
        }
        rem -= lw;
    }

    if (split_line >= tm.line_count) {
        lnv_wet_draw_pass_(ui, canvas, tc, origin, fill, outline, outline_w, dcol, cctx, apply_shift);
        return;
    }

    lnv_wet_line_y_(&ln, &split_top, &split_h);
    split_top += origin.y;
    if (split_line > 0u) {
        LnvRect top_clip = lnv_rect(full_box.x, full_box.y, full_box.w, split_top - full_box.y);
        if (top_clip.h > 0.0f) {
            lnv_uidraw_push_clip_rect_(ui, canvas, top_clip);
            lnv_wet_draw_pass_(ui, canvas, tc, origin, fill, outline, outline_w, dcol, cctx, apply_shift);
            lnv_canvas_pop(canvas);
        }
    }

    if (rest_paint != NULL && split_line + 1u < tm.line_count) {
        float bot_y = split_top + split_h;
        LnvRect bot_clip = lnv_rect(full_box.x, bot_y, full_box.w, (full_box.y + full_box.h) - bot_y);
        if (bot_clip.h > 0.0f) {
            lnv_uidraw_push_clip_rect_(ui, canvas, bot_clip);
            lnv_wet_draw_pass_(ui, canvas, tc, origin, rest_paint, outline, outline_w, dcol, cctx, apply_shift);
            lnv_canvas_pop(canvas);
        }
    }

    /* Active `split_line`: sweep bidi runs in reading order; RTL runs sweep right-to-left (RFC-0048 §3). */
    {
        float line_shift = (!fitted && tm.line_count > 1u) ? lnv_w_text_line_shift_(tc, split_line, cr.w) : 0.0f;
        float clip_top = (split_line == 0u) ? full_box.y : split_top;
        float clip_bot = (split_line + 1u == tm.line_count) ? (full_box.y + full_box.h) : (split_top + split_h);
        float clip_h = clip_bot - clip_top;
        uint32_t rc = lnv_text_layout_run_count(tc->layout);
        uint32_t r_begin = rc, r_end = rc, ri, step;
        bool has_prev = false;
        size_t prev_start = 0u;
        uint32_t prev_ri = 0u;

        for (ri = 0u; ri < rc; ++ri) {
            LnvGlyphRun run;
            if (!lnv_text_layout_run(tc->layout, ri, &run)) continue;
            if (run.line == split_line) {
                if (r_begin == rc) r_begin = ri;
                r_end = ri + 1u;
            } else if (run.line > split_line) {
                break;
            }
        }
        if (clip_h > 0.0f && r_begin < r_end) {
            float line_left = origin.x + line_shift + ln.x;
            float line_right = line_left + ln.width;
            for (step = 0u; step < (r_end - r_begin); ++step) {
                uint32_t best = UINT32_MAX;
                size_t best_start = 0u;
                LnvGlyphRun run;
                float rx0 = 0.0f, rx1 = 0.0f, rw, pad_l, pad_r;
                bool rtl;

                for (ri = r_begin; ri < r_end; ++ri) {
                    if (!lnv_text_layout_run(tc->layout, ri, &run)) continue;
                    if (has_prev && (run.text_start < prev_start || (run.text_start == prev_start && ri <= prev_ri))) {
                        continue;
                    }
                    if (best == UINT32_MAX || run.text_start < best_start) {
                        best = ri;
                        best_start = run.text_start;
                    }
                }
                if (best == UINT32_MAX) break;
                has_prev = true;
                prev_start = best_start;
                prev_ri = best;
                if (!lnv_text_layout_run(tc->layout, best, &run)) continue;
                if (!lnv_text_layout_run_bounds_(tc->layout, best, &rx0, &rx1)) continue;
                rx0 += origin.x + line_shift;
                rx1 += origin.x + line_shift;
                rw = rx1 - rx0;
                if (rw <= 0.0f) continue;
                pad_l = (rx0 <= line_left + 0.5f) ? pad_x : 0.0f;
                pad_r = (rx1 >= line_right - 0.5f) ? pad_x : 0.0f;
                rtl = (run.bidi_level & 1u) != 0u;

                if (rem >= rw) {
                    LnvRect rev_clip = lnv_rect(rx0 - pad_l, clip_top, rw + pad_l + pad_r, clip_h);
                    lnv_uidraw_push_clip_rect_(ui, canvas, rev_clip);
                    lnv_wet_draw_pass_(ui, canvas, tc, origin, fill, outline, outline_w, dcol, cctx, apply_shift);
                    lnv_canvas_pop(canvas);
                    rem -= rw;
                } else if (rem <= 0.0f) {
                    if (rest_paint != NULL) {
                        LnvRect rest_clip = lnv_rect(rx0 - pad_l, clip_top, rw + pad_l + pad_r, clip_h);
                        lnv_uidraw_push_clip_rect_(ui, canvas, rest_clip);
                        lnv_wet_draw_pass_(ui, canvas, tc, origin, rest_paint, outline, outline_w, dcol, cctx, apply_shift);
                        lnv_canvas_pop(canvas);
                    }
                } else {
                    LnvRect rev_clip, rest_clip;
                    if (rtl) {
                        split_cut = rx1 - rem;
                        rev_clip = lnv_rect(split_cut, clip_top, (rx1 + pad_r) - split_cut, clip_h);
                        rest_clip = lnv_rect(rx0 - pad_l, clip_top, split_cut - (rx0 - pad_l), clip_h);
                    } else {
                        split_cut = rx0 + rem;
                        rev_clip = lnv_rect(rx0 - pad_l, clip_top, split_cut - (rx0 - pad_l), clip_h);
                        rest_clip = lnv_rect(split_cut, clip_top, (rx1 + pad_r) - split_cut, clip_h);
                    }
                    if (rest_paint != NULL && rest_clip.w > 0.0f) {
                        lnv_uidraw_push_clip_rect_(ui, canvas, rest_clip);
                        lnv_wet_draw_pass_(ui, canvas, tc, origin, rest_paint, outline, outline_w, dcol, cctx, apply_shift);
                        lnv_canvas_pop(canvas);
                    }
                    if (rev_clip.w > 0.0f) {
                        lnv_uidraw_push_clip_rect_(ui, canvas, rev_clip);
                        lnv_wet_draw_pass_(ui, canvas, tc, origin, fill, outline, outline_w, dcol, cctx, apply_shift);
                        lnv_canvas_pop(canvas);
                    }
                    rem = 0.0f;
                }
            }
        }
    }
}

/* ---- Marquee helpers (RFC-0048 §3) ----------------------------------------------------------- */

static void lnv_wet_marquee_reset_(LnvUiEffectTextState_ *st)
{
    st->marquee_offset = 0.0;
    st->marquee_scrolling = false;
    st->marquee_init = false;
    st->marquee_pause_rem_ns = LNV_WET_MARQUEE_PAUSE_NS_;
    st->marquee_paused_ext = false;
}

/* Build or refresh the unclipped single-line marquee layout when eligible; returns true if marquee applies. */
static bool lnv_wet_marquee_prepare_(LnvUi *ui, const LnvUiNode_ *n, LnvUiEffectTextState_ *st,
                                     const LnvUiTextCache_ *tc, bool fitted, LnvRect cr,
                                     float *out_text_w, bool *out_rtl)
{
    LnvUiTextParams_ tp;
    LnvTextMetrics tm_base, tm_m;
    LnvTextLine ln_m;
    LnvGlyphRun run0;
    float speed, px;
    const LnvUiPropEntry_ *pe;
    LnvValue v;

    if (out_text_w != NULL) *out_text_w = 0.0f;
    if (out_rtl != NULL) *out_rtl = false;

    if (!lnv_wet_eval_bool_(ui, n, LNV_PROP_MARQUEE, false)) return false;
    if (lnv_wet_reduced_motion_(ui) || fitted || cr.w <= 0.0f || tc == NULL || tc->layout == NULL) return false;
    speed = lnv_wet_eval_float_(ui, n, LNV_PROP_MARQUEE_SPEED, 40.0f);
    if (!(speed > 0.0f)) return false;

    lnv_text_layout_metrics(tc->layout, &tm_base);
    if (tm_base.line_count != 1u) return false;

    memset(&tp, 0, sizeof(tp));
    pe = lnv_uireg_prop_by_id_(ui, LNV_PROP_TEXT);
    if (pe != NULL) {
        (void)lnv_uiprop_eval_(ui, n, pe, &v);
        if (v.type == LNV_VALUE_STRING) {
            tp.text = v.u.str.ptr;
            tp.text_len = v.u.str.len;
        }
    }
    if (tp.text == NULL || tp.text_len == 0u) return false;
    tp.max_width = 0.0f;
    tp.max_lines = 0u;
    tp.line_height = tc->line_height;
    tp.align = 0u;
    tp.wrap = 0u;      /* none */
    tp.overflow = 0u;  /* clip (no ellipsis while scrolling) */
    tp.decoration = tc->decoration;
    tp.decoration_style = tc->decoration_style;

    (void)lnv_w_text_cache_measure_(ui, n, &st->marquee_cache, &tp);
    if (st->marquee_cache.layout == NULL) return false;

    lnv_text_layout_metrics(st->marquee_cache.layout, &tm_m);
    px = ui->layout_active_scale > 0.0f ? (1.0f / ui->layout_active_scale) : 1.0f;
    if (tm_m.line_count != 1u || tm_m.width <= cr.w + px) return false;

    if (st->marquee_text_str_id != st->marquee_cache.text_str_id) {
        st->marquee_text_str_id = st->marquee_cache.text_str_id;
        lnv_wet_marquee_reset_(st);
    }

    if (out_text_w != NULL) *out_text_w = tm_m.width;
    if (out_rtl != NULL) {
        bool rtl = false;
        if (lnv_text_layout_line(st->marquee_cache.layout, 0u, &ln_m) && ln_m.rtl) rtl = true;
        else if (lnv_text_layout_run(st->marquee_cache.layout, 0u, &run0) && (run0.bidi_level & 1u) != 0u) rtl = true;
        *out_rtl = rtl;
    }
    return true;
}

static bool lnv_wet_marquee_is_externally_paused_(const LnvUiNode_ *n, const LnvUiTextSel_ *sel)
{
    if (n == NULL) return true;
    if ((n->states & (LNV_STATE_HOVER | LNV_STATE_DISABLED)) != 0u) return true;
    if (n->layout_cache.visibility != 0u || (n->flags & LNV_UI_NODE_FLAG_HIDDEN_BY_PARENT) != 0u) return true;
    if (!n->layout.has_arranged) return true;
    if (sel != NULL && sel->anchor != sel->caret) return true;
    return false;
}

static void lnv_wet_marquee_late_run_(void *user);

static void lnv_wet_marquee_schedule_(LnvUi *ui, LnvUiEffectTextState_ *st)
{
    st->marquee_late.run = lnv_wet_marquee_late_run_;
    st->marquee_late.user = st;
    st->marquee_late.after_bindings = true;
    if (st->marquee_scrolling) {
        lnv_ui_late_(ui, &st->marquee_late);
    } else if (ui->has_frame) {
        int64_t rem = st->marquee_pause_rem_ns > 0 ? st->marquee_pause_rem_ns : 1LL;
        lnv_ui_late_at_(ui, &st->marquee_late, ui->frame.time_ns + rem);
    } else {
        lnv_ui_late_(ui, &st->marquee_late);
    }
}

static void lnv_wet_marquee_late_run_(void *user)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)user;
    LnvUi *ui;
    LnvUiNode_ *n;
    const LnvUiTextCache_ *tc = NULL;
    const LnvUiTextSel_ *sel = NULL;
    bool fitted = false, rtl = false;
    LnvRect cr;
    float text_w = 0.0f, speed, gap;
    double cycle_w;
    int64_t now_ns, dt_ns;

    if (st == NULL || st->ui == NULL) return;
    ui = st->ui;
    n = lnv_ui_get_node_(ui, st->node);
    if (n == NULL || !lnv_wb_text_effect_view_(ui, n, &tc, &fitted, &sel)) return;

    cr = lnv_w_content_rect_(n, n->layout.bounds);
    if (!lnv_wet_marquee_prepare_(ui, n, st, tc, fitted, cr, &text_w, &rtl)) {
        lnv_wet_marquee_reset_(st);
        return;
    }
    st->marquee_rtl = rtl;

    if (lnv_wet_marquee_is_externally_paused_(n, sel)) {
        st->marquee_paused_ext = true;
        return;
    }

    /* If a renderer is attached and the window was not drawn since the previous step, hold still
     * without requesting further frames until draw runs again (RFC-0048 §3). */
    if (ui->render2d != NULL && st->marquee_init && !st->marquee_drawn) {
        st->marquee_paused_ext = true;
        return;
    }

    if (!ui->has_frame) {
        lnv_wet_marquee_schedule_(ui, st);
        return;
    }
    now_ns = ui->frame.time_ns;

    if (!st->marquee_init) {
        st->marquee_init = true;
        st->marquee_scrolling = false;
        st->marquee_offset = 0.0;
        st->marquee_pause_rem_ns = LNV_WET_MARQUEE_PAUSE_NS_;
        st->marquee_last_ns = now_ns;
        st->marquee_paused_ext = false;
        lnv_wet_marquee_schedule_(ui, st);
        return;
    }

    if (st->marquee_paused_ext) {
        st->marquee_paused_ext = false;
        st->marquee_last_ns = now_ns;
        lnv_wet_marquee_schedule_(ui, st);
        return;
    }

    dt_ns = now_ns - st->marquee_last_ns;
    st->marquee_last_ns = now_ns;
    if (dt_ns < 0) dt_ns = 0;

    speed = lnv_wet_eval_float_(ui, n, LNV_PROP_MARQUEE_SPEED, 40.0f);
    gap = lnv_wet_eval_float_(ui, n, LNV_PROP_MARQUEE_GAP, 48.0f);
    if (gap < 0.0f) gap = 0.0f;
    cycle_w = (double)text_w + (double)gap;

    if (!st->marquee_scrolling) {
        if (dt_ns >= st->marquee_pause_rem_ns) {
            int64_t excess = dt_ns - st->marquee_pause_rem_ns;
            st->marquee_pause_rem_ns = 0;
            st->marquee_scrolling = true;
            st->marquee_offset = (double)speed * ((double)excess * 1e-9);
            if (cycle_w > 0.0 && st->marquee_offset >= cycle_w) {
                st->marquee_offset = 0.0;
                st->marquee_scrolling = false;
                st->marquee_pause_rem_ns = LNV_WET_MARQUEE_PAUSE_NS_;
            }
            st->marquee_drawn = false;
            lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
        } else {
            st->marquee_pause_rem_ns -= dt_ns;
        }
    } else {
        st->marquee_offset += (double)speed * ((double)dt_ns * 1e-9);
        if (cycle_w > 0.0 && st->marquee_offset >= cycle_w) {
            st->marquee_offset = 0.0;
            st->marquee_scrolling = false;
            st->marquee_pause_rem_ns = LNV_WET_MARQUEE_PAUSE_NS_;
        }
        st->marquee_drawn = false;
        lnv_ui_mark_node_dirty_(ui, n, LNV_UI_DIRTY_RENDER);
    }

    lnv_wet_marquee_schedule_(ui, st);
}

static void lnv_wet_wake_marquee_(LnvUi *ui, LnvUiEffectTextState_ *st)
{
    if (st == NULL) return;
    st->marquee_late.run = lnv_wet_marquee_late_run_;
    st->marquee_late.user = st;
    st->marquee_late.after_bindings = true;
    lnv_ui_late_(ui, &st->marquee_late);
}

/* ---- Widget lifecycle & callbacks ------------------------------------------------------------ */

static LnvResult lnv_wet_init_(const LnvWidgetSelf *self)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (st != NULL) {
        st->ui = self->ui;
        st->node = self->node;
        st->marquee_pause_rem_ns = LNV_WET_MARQUEE_PAUSE_NS_;
    }
    return LNV_OK;
}

static void lnv_wet_fini_(const LnvWidgetSelf *self)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (st != NULL) {
        lnv_ui_late_forget_(self->ui, &st->marquee_late);
        lnv_w_text_cache_fini_(self->ui, &st->marquee_cache);
    }
}

static void lnv_wet_prop_changed_(const LnvWidgetSelf *self, LnvPropId prop)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (st == NULL) return;
    if (prop == LNV_PROP_MARQUEE || prop == LNV_PROP_TEXT || prop == LNV_PROP_MARQUEE_SPEED ||
        prop == LNV_PROP_MARQUEE_GAP || prop == LNV_PROP_ENABLED || prop == LNV_PROP_WIDTH ||
        prop == LNV_PROP_TEXT_WRAP || prop == LNV_PROP_MAX_LINES || prop == LNV_PROP_FIT_MODE ||
        prop == LNV_PROP_VISIBILITY || prop == LNV_PROP_SELECTABLE) {
        if (prop == LNV_PROP_MARQUEE || prop == LNV_PROP_TEXT) {
            lnv_wet_marquee_reset_(st);
        }
        lnv_wet_wake_marquee_(self->ui, st);
    }
}

static bool lnv_wet_event_(const LnvWidgetSelf *self, LnvUiEvent *event)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    if (st != NULL && event != NULL) {
        if (event->type == LNV_UI_EVENT_POINTER_ENTER || event->type == LNV_UI_EVENT_POINTER_LEAVE ||
            event->type == LNV_UI_EVENT_SELECTION_CHANGE || event->type == LNV_UI_EVENT_POINTER_UP) {
            lnv_wet_wake_marquee_(self->ui, st);
        }
    }
    return false; /* always let base Text selection handler run */
}

static void lnv_wet_draw_content_(LnvUi *ui, LnvCanvas *canvas, const LnvUiTextCache_ *tc, bool fitted,
                                  LnvRect cr, LnvVec2 origin, const LnvPaint *fill_paint,
                                  const LnvPaint *rest_ptr, const LnvPaint *out_ptr, float outline_w,
                                  LnvColor8 dcol, uint32_t reveal_mode, float reveal, bool need_line_shifts)
{
    LnvWetChangeCtx_ cctx;
    bool has_reveal = (reveal < 1.0f);

    memset(&cctx, 0, sizeof(cctx));
    cctx.tc = tc;
    cctx.box_w = cr.w;
    cctx.apply_shift = need_line_shifts;
    cctx.mode = reveal_mode;
    cctx.reveal = reveal;
    cctx.rise_px = 0.5f * tc->font_size;

    if (has_reveal && reveal_mode == LNV_PROP_TEXT_REVEAL_MODE_WIPE) {
        lnv_wet_draw_wipe_(ui, canvas, tc, fitted, cr, origin, fill_paint, rest_ptr,
                           out_ptr, outline_w, dcol, &cctx, need_line_shifts, reveal);
    } else if (has_reveal) {
        if (rest_ptr != NULL) {
            cctx.draw_rest = true;
            lnv_wet_draw_pass_(ui, canvas, tc, origin, rest_ptr, out_ptr, outline_w,
                               lnv_color8(0u, 0u, 0u, 0u), &cctx, true);
        }
        if (reveal > 0.0f) {
            cctx.draw_rest = false;
            lnv_wet_draw_pass_(ui, canvas, tc, origin, fill_paint, out_ptr, outline_w,
                               dcol, &cctx, true);
        }
    } else {
        lnv_wet_draw_pass_(ui, canvas, tc, origin, fill_paint, out_ptr, outline_w,
                           dcol, &cctx, need_line_shifts);
    }
}

static void lnv_wet_draw_(const LnvWidgetSelf *self, LnvCanvas *canvas, LnvRect bounds)
{
    LnvUiEffectTextState_ *st = (LnvUiEffectTextState_ *)self->state;
    const LnvUiNode_ *n = lnv_ui_get_node_(self->ui, self->node);
    const LnvUiTextCache_ *tc = NULL;
    const LnvUiTextSel_ *sel = NULL;
    bool fitted = false, marquee_on = false, marquee_rtl = false;
    float marquee_text_w = 0.0f;
    LnvRect cr;
    LnvColor8 fg, dcol, outline_col, rest_col;
    LnvPaint fill_paint, outline_paint, rest_paint;
    bool has_paint, has_outline, has_reveal, clip;
    float outline_w, reveal;
    uint32_t reveal_mode;

    if (st == NULL || n == NULL || !lnv_wb_text_effect_view_(self->ui, n, &tc, &fitted, &sel)) return;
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
    reveal = lnv_wet_eval_float_(self->ui, n, LNV_PROP_TEXT_REVEAL, 1.0f);
    if (reveal < 0.0f) reveal = 0.0f;
    if (reveal > 1.0f) reveal = 1.0f;
    reveal_mode = lnv_wet_eval_enum_(self->ui, n, LNV_PROP_TEXT_REVEAL_MODE, LNV_PROP_TEXT_REVEAL_MODE_TYPE);
    rest_col = lnv_wet_eval_color_(self->ui, n, LNV_PROP_TEXT_REST_COLOR, lnv_color8(0u, 0u, 0u, 0u));
    has_reveal = (reveal < 1.0f);
    clip = lnv_w_text_too_large_(self->ui, tc, cr);

    marquee_on = lnv_wet_marquee_prepare_(self->ui, n, st, tc, fitted, cr, &marquee_text_w, &marquee_rtl);
    if (marquee_on) {
        st->marquee_rtl = marquee_rtl;
        st->marquee_drawn = true;
        if (!lnv_wet_marquee_is_externally_paused_(n, sel)) {
            if (!st->marquee_init && self->ui->has_frame) {
                st->marquee_init = true;
                st->marquee_scrolling = false;
                st->marquee_offset = 0.0;
                st->marquee_pause_rem_ns = LNV_WET_MARQUEE_PAUSE_NS_;
                st->marquee_last_ns = self->ui->frame.time_ns;
                st->marquee_paused_ext = false;
                lnv_wet_marquee_schedule_(self->ui, st);
            } else if (st->marquee_paused_ext && self->ui->has_frame) {
                st->marquee_paused_ext = false;
                st->marquee_last_ns = self->ui->frame.time_ns;
                lnv_wet_marquee_schedule_(self->ui, st);
            } else if (!st->marquee_late.waits) {
                lnv_wet_marquee_schedule_(self->ui, st);
            }
        }
    }

    if (sel != NULL && sel->anchor != sel->caret) {
        if (clip) lnv_uidraw_push_clip_rect_(self->ui, canvas, cr);
        lnv_text_sel_draw_(self->ui, n, canvas, sel, tc->layout, fitted ? NULL : tc, cr);
        if (clip) lnv_canvas_pop(canvas);
    }

    /* Plain fast path when no effect properties or marquee are active. */
    if (!has_paint && !has_outline && !has_reveal && !marquee_on) {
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
    rest_paint = lnv_paint_solid(rest_col);

    {
        const LnvPaint *out_ptr = has_outline ? &outline_paint : NULL;
        const LnvPaint *rest_ptr = (rest_col.a > 0u) ? &rest_paint : NULL;
        float rise_pad = (has_reveal && reveal_mode == LNV_PROP_TEXT_REVEAL_MODE_RISE) ? (0.5f * tc->font_size) : 0.0f;

        if (marquee_on) {
            float gap = lnv_wet_eval_float_(self->ui, n, LNV_PROP_MARQUEE_GAP, 48.0f);
            float cycle_w, off = (float)st->marquee_offset;
            float fw = fminf(LNV_WET_MARQUEE_FADE_DIP_, cr.w * 0.5f);
            float pad_v = outline_w + rise_pad + 2.0f;
            LnvInsets fade = {0.0f, 0.0f, 0.0f, 0.0f};
            LnvRect fade_box = lnv_rect(cr.x, cr.y - pad_v, cr.w, cr.h + 2.0f * pad_v);
            float x1, x2;

            if (gap < 0.0f) gap = 0.0f;
            cycle_w = marquee_text_w + gap;

            /* 16 DIP fade on each scrolling end; the resting end does not fade while stopped at 0. */
            if (!marquee_rtl) {
                fade.left = (off > 0.01f) ? fw : 0.0f;
                fade.right = fw;
                x1 = cr.x - off;
                x2 = x1 + cycle_w;
            } else {
                fade.right = (off > 0.01f) ? fw : 0.0f;
                fade.left = fw;
                x1 = cr.x + cr.w - marquee_text_w + off;
                x2 = x1 - cycle_w;
            }

            lnv_canvas_push_edge_fade(canvas, fade_box, fade);
            if (!has_paint && !has_outline && !has_reveal) {
                lnv_w_text_cache_draw_dec_(self->ui, canvas, &st->marquee_cache, lnv_vec2(x1, cr.y),
                                           fade_box, false, fg, dcol);
                if (x2 < cr.x + cr.w + outline_w && x2 + marquee_text_w > cr.x - outline_w) {
                    lnv_w_text_cache_draw_dec_(self->ui, canvas, &st->marquee_cache, lnv_vec2(x2, cr.y),
                                               fade_box, false, fg, dcol);
                }
            } else {
                lnv_wet_draw_content_(self->ui, canvas, &st->marquee_cache, true, cr, lnv_vec2(x1, cr.y),
                                      &fill_paint, rest_ptr, out_ptr, outline_w, dcol, reveal_mode, reveal, false);
                if (x2 < cr.x + cr.w + outline_w && x2 + marquee_text_w > cr.x - outline_w) {
                    lnv_wet_draw_content_(self->ui, canvas, &st->marquee_cache, true, cr, lnv_vec2(x2, cr.y),
                                          &fill_paint, rest_ptr, out_ptr, outline_w, dcol, reveal_mode, reveal, false);
                }
            }
            lnv_canvas_pop(canvas);
            return;
        }

        {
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

            if (clip) {
                LnvRect cbox = lnv_rect(cr.x - outline_w, cr.y - outline_w,
                                        cr.w + 2.0f * outline_w, cr.h + 2.0f * outline_w + rise_pad);
                lnv_uidraw_push_clip_rect_(self->ui, canvas, cbox);
            }
            lnv_wet_draw_content_(self->ui, canvas, tc, fitted, cr, origin, &fill_paint, rest_ptr,
                                  out_ptr, outline_w, dcol, reveal_mode, reveal, need_line_shifts);
            if (clip) lnv_canvas_pop(canvas);
        }
    }
}

static const LnvWidgetCallbacks lnv_cb_effect_text_ = {
    (uint32_t)sizeof(LnvWidgetCallbacks),
    lnv_wet_init_, lnv_wet_fini_, NULL, NULL, lnv_wet_draw_,
    lnv_wet_event_, NULL, lnv_wet_prop_changed_, NULL,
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
