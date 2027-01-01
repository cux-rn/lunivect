/*
 * Lunivect Render2D - LNV_FILTER_OUTLINE: its shaders and what it draws, so that a program without it contains neither
 * (LnvFilterCode).
 * SPDX-License-Identifier: MIT
 */
#include "filter_internal.h"
#if LNV_RENDER2D_HAS_FILTERS
#  include "shaders/generated/render2d_filter.h"
#endif

#if LNV_RENDER2D_HAS_FILTERS

/* Sides of `image` truncated by max_texture_2d within `radius` pixels of `out` (KI-304). */
static void r2d_flt_outline_clamp_sides(const LnvRender2D *r, const LnvR2dFilterStep_ *s, LnvR2dBox_ img,
                                        LnvR2dBox_ out, int32_t radius, float clamp[4])
{
    int32_t max_dim = (int32_t)r->caps.max_texture_2d;
    int32_t iw = img.x1 - img.x0;
    int32_t ih = img.y1 - img.y0;
    clamp[0] = (iw >= max_dim && img.x0 > s->extent.x0 && img.x0 > out.x0 - radius) ? 1.0f : 0.0f;
    clamp[1] = (iw >= max_dim && img.x1 < s->extent.x1 && img.x1 < out.x1 + radius) ? 1.0f : 0.0f;
    clamp[2] = (ih >= max_dim && img.y0 > s->extent.y0 && img.y0 > out.y0 - radius) ? 1.0f : 0.0f;
    clamp[3] = (ih >= max_dim && img.y1 < s->extent.y1 && img.y1 < out.y1 + radius) ? 1.0f : 0.0f;
}

/* For every pixel of `out` and of the rows a second pass looks at: the nearest shape (or, inverted, the
 * nearest surroundings) in its row. Distances and coverages, not colours, so always four 8-bit components. */
static LnvR2dFilterImage_ r2d_flt_edge(LnvR2dFilterBuilder_ *b, const LnvR2dFilterImage_ *image, LnvR2dBox_ out,
                                       int32_t radius, bool inverted, const float clamp_sides[4])
{
    LnvR2dFilterRows_ rows;
    LnvR2dFilterImage_ res;
    LnvGpuFormat color_format = b->color_format;
    memset(&rows, 0, sizeof(rows));
    rows.v[0][0] = 1.0f / (float)image->tex_w;
    rows.v[0][2] = (float)radius;
    rows.v[0][3] = inverted ? 1.0f : 0.0f;
    if (clamp_sides != NULL) memcpy(rows.v[1], clamp_sides, sizeof(rows.v[1]));
    b->color_format = LNV_GPU_FORMAT_RGBA8_UNORM;
    res = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_EDGE, r2d_flt_box_grow(out, 0, radius), 1, 1, false, image, NULL, 0.0f, 0.0f, &rows);
    b->color_format = color_format;
    return res;
}

/* Add (or, for `only`, replace the image by) the line on one side of the edge that `edge` describes. */
static LnvR2dFilterImage_ r2d_flt_outline_side(LnvR2dFilterBuilder_ *b, const LnvR2dFilterImage_ *image,
                                               const LnvR2dFilterImage_ *edge, const LnvR2dFilterStep_ *s, LnvR2dBox_ out,
                                               float width, bool inner, float mode, const float clamp_sides[4])
{
    LnvR2dFilterRows_ rows;
    memset(&rows, 0, sizeof(rows));
    memcpy(rows.v[0], s->color, sizeof(rows.v[0]));
    rows.v[1][0] = b->result == LNV_OK ? 1.0f / (float)edge->tex_h : 0.0f;
    rows.v[1][1] = ceilf(width);
    rows.v[1][2] = width;
    rows.v[1][3] = inner ? 1.0f : 0.0f;
    rows.v[2][0] = mode;
    if (clamp_sides != NULL) memcpy(rows.v[3], clamp_sides, sizeof(rows.v[3]));
    return lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_OUTLINE, out, 1, 1, false, image, edge, 0.0f, 0.0f, &rows);
}

static LnvR2dFilterImage_ r2d_flt_outline(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s,
                                          LnvR2dBox_ out)
{
    float outer = s->p.outline.outer, inner = s->p.outline.inner;
    bool only = s->mode != 0u, has_outer = outer > 0.0f || inner <= 0.0f;
    LnvR2dFilterImage_ cur = image, edge_out, edge_in, next;
    memset(&edge_out, 0, sizeof(edge_out));
    /* Both edges come from the image's own shape, also when the inner line has replaced the image. */
    if (has_outer) edge_out = r2d_flt_edge(b, &image, out, (int32_t)ceilf(outer), false, NULL);
    if (inner > 0.0f) {
        int32_t inner_r = (int32_t)ceilf(inner);
        float clamp_sides[4];
        r2d_flt_outline_clamp_sides(b->r, s, image.box, out, inner_r + 1, clamp_sides);
        edge_in = r2d_flt_edge(b, &image, out, inner_r, true, clamp_sides);
        /* With both sides and no image, the outer pass fills everything the inner line leaves uncovered inside. */
        next = r2d_flt_outline_side(b, &image, &edge_in, s, out, inner, true, !only ? 0.0f : (has_outer ? 2.0f : 1.0f), clamp_sides);
        cur = next;
    }
    if (has_outer) {
        next = r2d_flt_outline_side(b, &cur, &edge_out, s, out, outer, false, only ? 1.0f : 0.0f, NULL);
        cur = next;
    }
    return cur;
}

static bool r2d_flt_outline_shader(LnvR2dFilterShader_ which, LnvGpuShaderFormat format, LnvGpuShaderDesc *out)
{
    return which == LNV_R2D_FILTER_PS_EDGE ? lnv_shader_render2d_filter_ps_filter_edge(format, out)
                                           : lnv_shader_render2d_filter_ps_filter_outline(format, out);
}

#endif /* LNV_RENDER2D_HAS_FILTERS */

static const LnvR2dFilterPart_ k_r2d_flt_outline_part = {
    LNV_FILTER_OUTLINE,
#if LNV_RENDER2D_HAS_FILTERS
    r2d_flt_outline_shader,
    r2d_flt_outline,
#endif
};

const void *lnv_filter_outline_code(void) { return &k_r2d_flt_outline_part; }
