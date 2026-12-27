/*
 * Lunivect Render2D - lnv_canvas_draw_border: a width and a colour for each side (RFC-0029 §5.2).
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"
#include "shaders/generated/render2d_border.h"

/* Rows of the record behind the paint; the same numbers are in the shader. */
#define R2D_BORDER_ROW LNV_R2D_FX_PAINT_ROWS

static const char r2d_border_fn[] = "lnv_canvas_draw_border";

/* A width in whole pixels, but not less than one. */
static float r2d_border_snap(float w)
{
    if (w <= 0.0f) return 0.0f;
    w = floorf(w + 0.5f);
    return w >= 1.0f ? w : 1.0f;
}

static void r2d_border_fit(float *a, float *b, float size)
{
    float sum = *a + *b;
    if (sum <= size) return;
    *a *= size / sum;
    *b = size - *a;
}

void lnv_canvas_draw_border(LnvCanvas *c, const LnvCanvasBorder *b)
{
    LnvRender2D *r;
    LnvCanvasPaint paint;
    LnvR2dFxStyle_ style;
    LnvR2dShaderRec_ *shader;
    LnvR2dDrawItem_ item;
    LnvGpuShaderDesc sd;
    LnvCornerRadii radii;
    LnvInsets w;
    LnvMat3 mp;
    const float *m;
    float hx, hy, mx = 1.5f, my = 1.5f;
    uint32_t index = 0u;
    bool found;

    if (!lnv_r2d_canvas_usable_(c)) return;
    if (b == NULL || !LNV_DESC_HAS(b, LnvCanvasBorder, bottom)) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: border is NULL or its size is too small", r2d_border_fn);
        return;
    }
    w = b->widths;
    radii = b->radii;
    if (!isfinite(b->rect.x) || !isfinite(b->rect.y) || !isfinite(b->rect.w) || !isfinite(b->rect.h) || !isfinite(radii.top_left) ||
        !isfinite(radii.top_right) || !isfinite(radii.bottom_right) || !isfinite(radii.bottom_left) || !isfinite(w.left) || !isfinite(w.top) ||
        !isfinite(w.right) || !isfinite(w.bottom) || w.left < 0.0f || w.top < 0.0f || w.right < 0.0f || w.bottom < 0.0f) {
        lnv_r2d_canvas_fail_(c, LNV_ERR_INVALID_ARGUMENT, "%s: a number that is not finite, or a width below 0", r2d_border_fn);
        return;
    }
    if (b->rect.w <= 0.0f || b->rect.h <= 0.0f || (w.left <= 0.0f && w.top <= 0.0f && w.right <= 0.0f && w.bottom <= 0.0f)) return;
    paint = lnv_canvas_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    if (!lnv_r2d_fx_paint_(c, &paint, r2d_border_fn, &style)) return;

    memset(&item, 0, sizeof(item));
    mp = lnv_r2d_canvas_phys_transform_(c);
    m = mp.m;
    radii = lnv_r2d_clamp_radii_(radii, b->rect.w, b->rect.h);
    if (c->snapping && lnv_r2d_canvas_is_axis_aligned_positive_(&c->transform)) {   /* like r2d_draw_rrect_impl */
        float x0 = floorf(m[6] + b->rect.x * m[0] + 0.5f), x1 = floorf(m[6] + (b->rect.x + b->rect.w) * m[0] + 0.5f);
        float y0 = floorf(m[7] + b->rect.y * m[4] + 0.5f), y1 = floorf(m[7] + (b->rect.y + b->rect.h) * m[4] + 0.5f);
        float unit = m[0] < m[4] ? m[0] : m[4];
        if (!(x1 > x0) || !(y1 > y0)) return;
        hx = 0.5f * (x1 - x0);
        hy = 0.5f * (y1 - y0);
        w.left = r2d_border_snap(w.left * m[0]);
        w.right = r2d_border_snap(w.right * m[0]);
        w.top = r2d_border_snap(w.top * m[4]);
        w.bottom = r2d_border_snap(w.bottom * m[4]);
        radii.top_left *= unit;
        radii.top_right *= unit;
        radii.bottom_right *= unit;
        radii.bottom_left *= unit;
        radii = lnv_r2d_clamp_radii_(radii, 2.0f * hx, 2.0f * hy);
        item.inst.xform_m[0] = item.inst.xform_m[3] = 1.0f;
        item.inst.xform_t_size[0] = 0.5f * (x0 + x1);
        item.inst.xform_t_size[1] = 0.5f * (y0 + y1);
        item.inst.paint1[2] = 1.0f;
    } else {
        LnvVec2 at = lnv_mat3_transform_point(mp, lnv_vec2(b->rect.x + 0.5f * b->rect.w, b->rect.y + 0.5f * b->rect.h));
        hx = 0.5f * b->rect.w;
        hy = 0.5f * b->rect.h;
        item.inst.xform_m[0] = m[0];
        item.inst.xform_m[1] = m[1];
        item.inst.xform_m[2] = m[3];
        item.inst.xform_m[3] = m[4];
        item.inst.xform_t_size[0] = at.x;
        item.inst.xform_t_size[1] = at.y;
        item.inst.paint1[2] = m[1] == 0.0f && m[3] == 0.0f ? 1.0f : 0.0f;
        lnv_r2d_aa_margin_(item.inst.xform_m, 1.5f, &mx, &my);
    }
    r2d_border_fit(&w.left, &w.right, 2.0f * hx);
    r2d_border_fit(&w.top, &w.bottom, 2.0f * hy);
    item.inst.xform_t_size[2] = hx;
    item.inst.xform_t_size[3] = hy;
    item.inst.quad[2] = hx + mx;
    item.inst.quad[3] = hy + my;
    item.inst.params[0] = radii.top_left;
    item.inst.params[1] = radii.top_right;
    item.inst.params[2] = radii.bottom_right;
    item.inst.params[3] = radii.bottom_left;

    r = c->r2d;
    if (lnv_r2d_fx_(c, r2d_border_fn) == NULL) return;
    found = lnv_shader_render2d_border_ps_border(r->caps.shader_format, &sd);
    shader = lnv_r2d_fx_shader_(c, LNV_R2D_FX_BORDER, found, &sd, "render2d.border", r2d_border_fn);
    if (shader == NULL) return;
    style.rows = R2D_BORDER_ROW + 5u;
    memcpy(style.row[R2D_BORDER_ROW], &w, sizeof(w));   /* left, top, right, bottom */
    lnv_r2d_fx_color_(b->left, c->opacity, style.row[R2D_BORDER_ROW + 1u]);
    lnv_r2d_fx_color_(b->top, c->opacity, style.row[R2D_BORDER_ROW + 2u]);
    lnv_r2d_fx_color_(b->right, c->opacity, style.row[R2D_BORDER_ROW + 3u]);
    lnv_r2d_fx_color_(b->bottom, c->opacity, style.row[R2D_BORDER_ROW + 4u]);
    if (!lnv_r2d_fx_style_(c, &style, r2d_border_fn, &item, &index)) return;
    item.inst.meta[1] = (float)index;
    item.custom_shader = shader;
    lnv_r2d_fx_push_(c, &item, r2d_border_fn);
}
