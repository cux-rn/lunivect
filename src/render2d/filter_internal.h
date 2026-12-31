/*
 * Lunivect Render2D - what filter.c, filter_custom.c, filter_lut.c, filter_outline.c and filter_bloom.c share. What few programs use is in
 * a file of its own, reached through LnvFilterCustom::internal (RFC-0052 §3) or LnvFilterCode, so that a program without it does not contain
 * its code.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_FILTER_INTERNAL_H
#define LUNIVECT_RENDER2D_FILTER_INTERNAL_H

#include "render2d_internal.h"

/* A rectangle over the whole target, and a pipeline with it: filters, and lnv_render2d_output, which is there without them too. */
LnvResult lnv_r2d_flt_vertex_shader_(LnvRender2D *r);
LnvResult lnv_r2d_flt_make_pipeline_(LnvRender2D *r, LnvGpuShader ps, LnvGpuFormat fmt, const char *name, LnvGpuPipeline *out);

#if LNV_RENDER2D_HAS_FILTERS

/* ---- Boxes -------------------------------------------------------------------------------------- */

LNV_INLINE bool r2d_flt_box_empty(LnvR2dBox_ b) { return b.x1 <= b.x0 || b.y1 <= b.y0; }

LNV_INLINE LnvR2dBox_ r2d_flt_box_intersect(LnvR2dBox_ a, LnvR2dBox_ b)
{
    if (b.x0 > a.x0) a.x0 = b.x0;
    if (b.y0 > a.y0) a.y0 = b.y0;
    if (b.x1 < a.x1) a.x1 = b.x1;
    if (b.y1 < a.y1) a.y1 = b.y1;
    return a;
}

LNV_INLINE LnvR2dBox_ r2d_flt_box_union(LnvR2dBox_ a, LnvR2dBox_ b)
{
    if (r2d_flt_box_empty(a)) return b;
    if (r2d_flt_box_empty(b)) return a;
    if (b.x0 < a.x0) a.x0 = b.x0;
    if (b.y0 < a.y0) a.y0 = b.y0;
    if (b.x1 > a.x1) a.x1 = b.x1;
    if (b.y1 > a.y1) a.y1 = b.y1;
    return a;
}

/* No overflow: coordinates and offsets are within +-LNV_R2D_BOX_LIMIT, one step grows a box by less
 * than 2000 pixels, and a chain has at most LNV_CANVAS_MAX_LAYER_FILTERS steps. */
LNV_INLINE LnvR2dBox_ r2d_flt_box_grow(LnvR2dBox_ b, int32_t x, int32_t y)
{
    b.x0 -= x;
    b.y0 -= y;
    b.x1 += x;
    b.y1 += y;
    return b;
}

LNV_INLINE LnvR2dBox_ r2d_flt_box_shift(LnvR2dBox_ b, float dx, float dy)
{
    b.x0 += (int32_t)floorf(dx);
    b.y0 += (int32_t)floorf(dy);
    b.x1 += (int32_t)ceilf(dx);
    b.y1 += (int32_t)ceilf(dy);
    return b;
}

LNV_INLINE int32_t r2d_flt_floor_div(int32_t v, int32_t n) { return v >= 0 ? v / n : -((-v + n - 1) / n); }

/* The cells of an nx x ny grid that touch `b`. */
LNV_INLINE LnvR2dBox_ r2d_flt_box_reduce(LnvR2dBox_ b, int32_t nx, int32_t ny)
{
    b.x0 = r2d_flt_floor_div(b.x0, nx);
    b.y0 = r2d_flt_floor_div(b.y0, ny);
    b.x1 = -r2d_flt_floor_div(-b.x1, nx);
    b.y1 = -r2d_flt_floor_div(-b.y1, ny);
    return b;
}

/* Shrink a range to `m` around its middle, moved so that it holds as much of [keep0, keep1) as it can. */
LNV_INLINE void r2d_flt_range_fit(int32_t *v0, int32_t *v1, int32_t keep0, int32_t keep1, int32_t m)
{
    int32_t lo = *v0, hi = *v1, at;
    if (hi - lo <= m) return;
    at = lo + (hi - lo - m) / 2;
    if (keep0 < lo) keep0 = lo;
    if (keep1 > hi) keep1 = hi;
    if (keep0 < keep1) {
        if (at + m < keep1) at = keep1 - m;
        if (at > keep0) at = keep0;
    }
    *v0 = at;
    *v1 = at + m;
}

/* A box no texture can hold keeps the visible part of the image. What is lost is the outermost reach of a
 * blur, or the far end of a shadow whose offset is larger than a texture. */
LNV_INLINE LnvR2dBox_ r2d_flt_box_fit(LnvR2dBox_ b, LnvR2dBox_ keep, uint32_t max_dim)
{
    r2d_flt_range_fit(&b.x0, &b.x1, keep.x0, keep.x1, (int32_t)max_dim);
    r2d_flt_range_fit(&b.y0, &b.y1, keep.y0, keep.y1, (int32_t)max_dim);
    return b;
}

/* How far a Gaussian reaches, in pixels. */
LNV_INLINE int32_t r2d_flt_blur_reach(float sigma) { return sigma > 0.0f ? (int32_t)ceilf(3.0f * sigma) + 1 : 0; }

/* ---- Recording ------------------------------------------------------------------------------------ */

/* What a pass produced. Texel (0, 0) is cell (box.x0, box.y0) of a grid of nx x ny pixels. */
typedef struct LnvR2dFilterImage_ {
    uint64_t tex_id;
    uint32_t tex_w, tex_h;
    uint32_t pass;
    LnvR2dBox_ box;
    int32_t nx, ny;
    bool coverage;        /* R8 coverage instead of colour */
} LnvR2dFilterImage_;

typedef struct LnvR2dFilterBuilder_ {
    LnvRender2D *r;
    LnvGpuFormat color_format;
    LnvR2dBox_ clip;
    LnvResult result;
} LnvR2dFilterBuilder_;

/* Half extents along the pixel axes of an ellipse (rx, ry) under the linear part of `m`, at most `max`. */
void lnv_r2d_flt_scale_radii_(const LnvMat3 *m, float rx, float ry, float max, float *out_x, float *out_y);
void lnv_r2d_flt_scale_sigma_(const LnvMat3 *m, float sx, float sy, LnvR2dFilterStep_ *s);
/* What a blur step reads for the pixels of `out`. */
LnvR2dBox_ lnv_r2d_flt_blur_input_(const LnvR2dFilterStep_ *s, LnvR2dBox_ out);
/* Append a pass that runs `shader` over `box` (cells of nx x ny pixels), reading `a` and optionally `s`, the latter shifted by (sx, sy)
 * pixels. */
LnvR2dFilterImage_ lnv_r2d_flt_pass_(LnvR2dFilterBuilder_ *b, LnvR2dFilterShader_ shader, LnvR2dBox_ box, int32_t nx, int32_t ny,
                                     bool coverage, const LnvR2dFilterImage_ *a, const LnvR2dFilterImage_ *s, float sx, float sy,
                                     const LnvR2dFilterRows_ *rows);
/* Blur `src` (only its coverage, if `coverage`) for the pixels of `out`. The result may be on a coarser grid. */
LnvR2dFilterImage_ lnv_r2d_flt_blur_(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, float sigma_x, float sigma_y, LnvR2dBox_ out,
                                     bool coverage);
/* Continue the image past its edges over `input`. */
LnvR2dFilterImage_ lnv_r2d_flt_tile_(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, const LnvR2dFilterStep_ *s, LnvR2dBox_ input);

#endif /* LNV_RENDER2D_HAS_FILTERS */

/* ---- LNV_FILTER_CUSTOM ---------------------------------------------------------------------------- */

struct LnvR2dCustomHooks_ {
    LnvResult (*check)(LnvRender2D *r, const LnvFilterCustom *f, const char **out_why);
#if LNV_RENDER2D_HAS_FILTERS
    /* Fill `s`. *out_used = false: the step changes nothing, or cannot be drawn. */
    LnvResult (*resolve)(LnvCanvas *c, const LnvFilterCustom *f, const LnvMat3 *phys, LnvRect box, LnvR2dBox_ clip, LnvR2dFilterStep_ *s,
                         bool *out_used);
    LnvR2dFilterImage_ (*draw)(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s, LnvR2dBox_ out);
    LnvResult (*pipeline)(LnvRender2D *r, const LnvFilterEffect *e, LnvGpuFormat fmt, LnvGpuPipeline *out);
#endif
};

/* ---- LnvFilterCode: filters that few programs use ------------------------------------------------- */

struct LnvR2dFilterPart_ {
    LnvFilterKind kind;
#if LNV_RENDER2D_HAS_FILTERS
    bool (*shader)(LnvR2dFilterShader_ which, LnvGpuShaderFormat format, LnvGpuShaderDesc *out);
    LnvR2dFilterImage_ (*draw)(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s, LnvR2dBox_ out);
#endif
};

#endif /* LUNIVECT_RENDER2D_FILTER_INTERNAL_H */
