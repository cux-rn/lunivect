/*
 * Lunivect Render2D - lnv_canvas_push_edge_fade: edges that fade out (RFC-0029 §5.4).
 * SPDX-License-Identifier: MIT
 *
 * A clip and an ordinary layer in it. Before the layer is composited, up to four gradients are taken away from it: no shader but
 * those that every program has.
 */
#include "render2d_internal.h"

static const char r2d_fade_fn[] = "lnv_canvas_push_edge_fade";

/* From the edge through (x0, y0) to where the content is whole. */
static void r2d_fade_side(LnvCanvas *c, LnvRect strip, LnvVec2 edge, LnvVec2 whole)
{
    static const LnvGradientStop stops[2] = {{0.0f, {0u, 0u, 0u, 255u}}, {1.0f, {0u, 0u, 0u, 0u}}};
    LnvPaint p = lnv_paint_solid(stops[0].color);
    if (strip.w <= 0.0f || strip.h <= 0.0f) return;
    p.kind = LNV_PAINT_LINEAR_GRADIENT;
    p.p0 = edge;
    p.p1 = whole;
    p.stops = stops;
    p.stop_count = 2u;
    lnv_canvas_fill_rect(c, strip, &p);
}

/* The LnvR2dPop_ of the layer: the state of the canvas is that after the push. */
static void r2d_fade_pop(LnvCanvas *c)
{
    LnvR2dStackEntry_ *e = &c->stack[c->stack_depth - 1u];
    LnvRect r = e->u.layer.fade_rect;
    LnvInsets w = e->u.layer.fade;
    e->u.layer.pop = NULL;
    c->blend = LNV_R2D_BLEND_ERASE;
    if (c->r2d->passes[c->current_pass].item_count == 0u) w.left = w.top = w.right = w.bottom = 0.0f;   /* nothing is there */
    r2d_fade_side(c, lnv_rect(r.x, r.y, w.left, r.h), lnv_vec2(r.x, 0.0f), lnv_vec2(r.x + w.left, 0.0f));
    r2d_fade_side(c, lnv_rect(r.x + r.w - w.right, r.y, w.right, r.h), lnv_vec2(r.x + r.w, 0.0f), lnv_vec2(r.x + r.w - w.right, 0.0f));
    r2d_fade_side(c, lnv_rect(r.x, r.y, r.w, w.top), lnv_vec2(0.0f, r.y), lnv_vec2(0.0f, r.y + w.top));
    r2d_fade_side(c, lnv_rect(r.x, r.y + r.h - w.bottom, r.w, w.bottom), lnv_vec2(0.0f, r.y + r.h), lnv_vec2(0.0f, r.y + r.h - w.bottom));
    lnv_canvas_pop(c);   /* the layer, and what the blend mode was before it */
    lnv_canvas_pop(c);   /* the clip */
}

/* Both sides may not take more than there is. */
static void r2d_fade_fit(float *a, float *b, float size)
{
    float sum = *a + *b;
    if (sum <= size) return;
    *a *= size / sum;
    *b = size - *a;
}

static void r2d_push_edge_fade(LnvCanvas *c, LnvRect rect, LnvInsets w)
{
    LnvCanvasLayer layer = lnv_canvas_layer_default();
    LnvR2dStackEntry_ *e;
    if (!isfinite(w.left) || !isfinite(w.top) || !isfinite(w.right) || !isfinite(w.bottom) || w.left < 0.0f || w.top < 0.0f ||
        w.right < 0.0f || w.bottom < 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: a width that is negative or not finite", r2d_fade_fn);
        return;
    }
    lnv_canvas_push_clip_rect(c, rect);
    if (!lnv_r2d_canvas_usable_(c) || rect.w <= 0.0f || rect.h <= 0.0f || (w.left <= 0.0f && w.top <= 0.0f && w.right <= 0.0f && w.bottom <= 0.0f)) return;
    r2d_fade_fit(&w.left, &w.right, rect.w);
    r2d_fade_fit(&w.top, &w.bottom, rect.h);
    layer.bounds = rect;
    lnv_canvas_push_layer(c, &layer);
    if (!lnv_r2d_canvas_usable_(c)) return;
    e = &c->stack[c->stack_depth - 1u];
    e->u.layer.pop = r2d_fade_pop;
    e->u.layer.fade = w;
    e->u.layer.fade_rect = rect;
}

void lnv_canvas_push_edge_fade(LnvCanvas *c, LnvRect rect, LnvInsets widths)
{
    LnvR2dPushMark_ mark;
    if (!lnv_r2d_push_begin_(c, &mark)) return;
    r2d_push_edge_fade(c, rect, widths);
    lnv_r2d_push_end_(c, mark);
}
