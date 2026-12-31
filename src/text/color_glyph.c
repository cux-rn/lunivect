/*
 * Lunivect Text - CPU color glyph rasterizer: COLRv1, COLRv0 and CBDT/sbix (T2-TEXT-02, RFC-0008 §7).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -ffp-contract=off on GCC/Clang (MSVC uses /fp:precise without /fp:contract) for
 * cross-platform deterministic float evaluation (ADR-0005 decision 15).
 */
#include "text_internal.h"

#if defined(LNV_HAS_IMAGE)
#  include "lunivect/image.h"
#  include "../image/image_png.h"
#endif

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_COLOR_H
#include FT_OUTLINE_H
#include FT_IMAGE_H

#include <math.h>
#include <string.h>

#define CG_PI 3.14159265358979323846
#define CG_MAX_CANVAS_DIM 4096u
/* Largest |coordinate| (pixels) accepted for canvas bounds before converting them to int32_t;
 * anything beyond (or Inf/NaN from overflowing nested transforms) is LNV_ERR_LIMIT_EXCEEDED. */
#define CG_MAX_BOUNDS_COORD 16777216.0f
#define CG_STACK_CAP (LNV_TEXT_MAX_COLOR_DEPTH + 4u)
#define CG_SCRATCH_KEEP_MAX_BYTES (4u << 20)

#if defined(__clang__)
#  pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
#  pragma fp_contract(off)
#endif

/* ---- Premultiplied sRGB float4 pixel & affine matrix helpers --------------------------------- */

typedef struct CgRgba_ {
    float r, g, b, a;
} CgRgba_;

typedef struct CgAffine_ {
    float xx, xy, dx;
    float yx, yy, dy;
} CgAffine_;

typedef struct CgStop_ {
    float offset;
    CgRgba_ color; /* premultiplied sRGB */
} CgStop_;

typedef struct CgColorLine_ {
    FT_PaintExtend extend;
    CgStop_ *stops;
    uint32_t count;
    float t0;
    float span; /* stops[count - 1].offset - stops[0].offset */
} CgColorLine_;

typedef struct CgSurface_ {
    CgRgba_ *pixels;
    uint32_t width;
    uint32_t height;
    int32_t left; /* y-up pixel x of col 0 left edge */
    int32_t top;  /* y-up pixel y of row 0 top edge */
} CgSurface_;

typedef struct CgCtx_ {
    LnvTextEngine *engine;
    FT_Face ft_face;
    const LnvGlyphRasterDesc *desc;
    const FT_Color *palette;
    uint32_t palette_entries;
    size_t scratch_used;
    uint32_t paints_visited;
    uint64_t pixel_work;
    uint64_t pixel_work_budget;
    bool uses_foreground;
    uint32_t glyph_stack[CG_STACK_CAP];
    uint32_t glyph_depth;
    const FT_Byte *paint_stack[CG_STACK_CAP];
    uint32_t paint_depth;
} CgCtx_;

static uint32_t cg_max_canvas_dim_for_size(float size_px)
{
    double lim;
    if (!isfinite(size_px) || size_px <= 0.0f) return CG_MAX_CANVAS_DIM;
    lim = ceil((double)size_px * 8.0);
    if (lim < 64.0) return 64u;
    if (lim > (double)CG_MAX_CANVAS_DIM) return CG_MAX_CANVAS_DIM;
    return (uint32_t)lim;
}

static uint64_t cg_budget_for_canvas(uint32_t w, uint32_t h)
{
    uint64_t area = (uint64_t)w * (uint64_t)h;
    uint64_t scaled = area * LNV_TEXT_COLOR_PIXEL_BUDGET_MULT;
    return (scaled > LNV_TEXT_COLOR_PIXEL_BUDGET_MIN) ? scaled : LNV_TEXT_COLOR_PIXEL_BUDGET_MIN;
}

static LnvResult cg_charge_work(CgCtx_ *ctx, uint64_t units)
{
    if (units > ctx->pixel_work_budget || ctx->pixel_work > ctx->pixel_work_budget - units) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    ctx->pixel_work += units;
    return LNV_OK;
}

static void cg_record_stats(const CgCtx_ *ctx)
{
    ctx->engine->last_color_pixel_work = ctx->pixel_work;
    ctx->engine->last_color_pixel_budget = ctx->pixel_work_budget;
    ctx->engine->last_color_paints_visited = ctx->paints_visited;
}

static float cg_clamp01(float v)
{
    if (v < 0.0f) return 0.0f;
    if (v > 1.0f) return 1.0f;
    return v;
}

static uint8_t cg_f2u8(float v)
{
    float c = cg_clamp01(v) * 255.0f + 0.5f;
    int iv = (int)c;
    if (iv < 0) return 0u;
    if (iv > 255) return 255u;
    return (uint8_t)iv;
}

static CgAffine_ cg_affine_identity(void)
{
    CgAffine_ m = {1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    return m;
}

static CgAffine_ cg_affine_mul(CgAffine_ a, CgAffine_ b)
{
    CgAffine_ r;
    r.xx = a.xx * b.xx + a.xy * b.yx;
    r.xy = a.xx * b.xy + a.xy * b.yy;
    r.dx = a.xx * b.dx + a.xy * b.dy + a.dx;
    r.yx = a.yx * b.xx + a.yy * b.yx;
    r.yy = a.yx * b.xy + a.yy * b.yy;
    r.dy = a.yx * b.dx + a.yy * b.dy + a.dy;
    return r;
}

static bool cg_affine_invert(CgAffine_ m, CgAffine_ *out)
{
    double det = (double)m.xx * (double)m.yy - (double)m.xy * (double)m.yx;
    double inv_det;
    if (!isfinite(det) || fabs(det) < 1e-12) return false;
    inv_det = 1.0 / det;
    if (!isfinite(inv_det)) return false;
    out->xx = (float)((double)m.yy * inv_det);
    out->xy = (float)(-(double)m.xy * inv_det);
    out->yx = (float)(-(double)m.yx * inv_det);
    out->yy = (float)((double)m.xx * inv_det);
    out->dx = (float)(-((double)out->xx * (double)m.dx + (double)out->xy * (double)m.dy));
    out->dy = (float)(-((double)out->yx * (double)m.dx + (double)out->yy * (double)m.dy));
    if (!isfinite(out->xx) || !isfinite(out->xy) || !isfinite(out->yx) || !isfinite(out->yy) ||
        !isfinite(out->dx) || !isfinite(out->dy)) {
        return false;
    }
    return true;
}

bool lnv_text_color_affine_invert_for_test_(float xx, float xy, float yx, float yy,
                                            float dx, float dy, float out6[6])
{
    CgAffine_ m, inv;
    m.xx = xx; m.xy = xy; m.yx = yx; m.yy = yy; m.dx = dx; m.dy = dy;
    memset(&inv, 0, sizeof(inv));
    if (!cg_affine_invert(m, &inv)) return false;
    if (out6 != NULL) {
        out6[0] = inv.xx; out6[1] = inv.xy;
        out6[2] = inv.yx; out6[3] = inv.yy;
        out6[4] = inv.dx; out6[5] = inv.dy;
    }
    return true;
}

/* ---- Reusable engine bump scratch arena (0 heap allocs in steady state) ---------------------- */

void lnv_text_color_destroy_(LnvTextEngine *engine)
{
    if (engine == NULL) return;
    if (engine->color_scratch != NULL && engine->color_scratch_cap > 0u) {
        lnv_free(engine->alloc, engine->color_scratch, engine->color_scratch_cap, 16u);
        engine->color_scratch = NULL;
        engine->color_scratch_cap = 0u;
    }
}

/* Release unusually large (> 4 MiB) scratch buffers after a COLOR call finishes so one
 * oversized glyph does not pin tens of MiB for the lifetime of the engine (PR #70 follow-up). */
static void cg_scratch_trim(LnvTextEngine *engine)
{
    if (engine != NULL && engine->color_scratch != NULL &&
        engine->color_scratch_cap > CG_SCRATCH_KEEP_MAX_BYTES) {
        lnv_free(engine->alloc, engine->color_scratch, engine->color_scratch_cap, 16u);
        engine->color_scratch = NULL;
        engine->color_scratch_cap = 0u;
    }
}

/* Ensure the engine's reusable scratch arena has at least `need` bytes (capped at 64 MiB). */
static LnvResult cg_scratch_reserve(CgCtx_ *ctx, size_t need)
{
    LnvTextEngine *e = ctx->engine;
    size_t nc;
    uint8_t *nb;

    if (need > LNV_TEXT_MAX_COLOR_SCRATCH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    if (need <= e->color_scratch_cap) return LNV_OK;

    nc = e->color_scratch_cap == 0u ? 65536u : e->color_scratch_cap;
    while (nc < need) {
        if (nc >= LNV_TEXT_MAX_COLOR_SCRATCH_BYTES / 2u) {
            nc = LNV_TEXT_MAX_COLOR_SCRATCH_BYTES;
            break;
        }
        nc *= 2u;
    }
    if (nc > LNV_TEXT_MAX_COLOR_SCRATCH_BYTES) nc = LNV_TEXT_MAX_COLOR_SCRATCH_BYTES;
    nb = (uint8_t *)lnv_alloc(e->alloc, nc, 16u);
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    if (e->color_scratch != NULL) {
        if (ctx->scratch_used > 0u) {
            memcpy(nb, e->color_scratch, ctx->scratch_used);
        }
        lnv_free(e->alloc, e->color_scratch, e->color_scratch_cap, 16u);
    }
    e->color_scratch = nb;
    e->color_scratch_cap = nc;
    return LNV_OK;
}

/* Allocate `bytes` (16-byte aligned) as an offset into engine->color_scratch so pointers stay
 * valid across arena growth by storing offsets rather than raw pointers across recursive calls. */
static LnvResult cg_scratch_push(CgCtx_ *ctx, size_t bytes, size_t *out_offset)
{
    size_t aligned;
    size_t total;
    LnvResult r;

    if (bytes > LNV_TEXT_MAX_COLOR_SCRATCH_BYTES) return LNV_ERR_LIMIT_EXCEEDED;
    aligned = (bytes + 15u) & ~(size_t)15u;
    if (aligned > LNV_TEXT_MAX_COLOR_SCRATCH_BYTES ||
        ctx->scratch_used > LNV_TEXT_MAX_COLOR_SCRATCH_BYTES - aligned) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    total = ctx->scratch_used + aligned;
    r = cg_scratch_reserve(ctx, total);
    if (r != LNV_OK) return r;
    *out_offset = ctx->scratch_used;
    ctx->scratch_used = total;
    return LNV_OK;
}

static CgRgba_ *cg_scratch_rgba(CgCtx_ *ctx, size_t offset)
{
    return (CgRgba_ *)(void *)(ctx->engine->color_scratch + offset);
}

/* ---- Palette lookup & W3C Compositing and Blending Level 1 (all 28 modes) -------------------- */

static LnvResult cg_lookup_color(CgCtx_ *ctx, uint16_t palette_index, FT_F2Dot14 alpha_214, CgRgba_ *out)
{
    float r, g, b, a;
    float alpha_scale = (float)alpha_214 / 16384.0f;

    if (palette_index == 0xFFFFu) {
        LnvColor8 fg = ctx->desc->foreground;
        ctx->uses_foreground = true;
        r = (float)fg.r / 255.0f;
        g = (float)fg.g / 255.0f;
        b = (float)fg.b / 255.0f;
        a = (float)fg.a / 255.0f;
    } else if (ctx->palette != NULL && (uint32_t)palette_index < ctx->palette_entries) {
        FT_Color c = ctx->palette[palette_index];
        r = (float)c.red / 255.0f;
        g = (float)c.green / 255.0f;
        b = (float)c.blue / 255.0f;
        a = (float)c.alpha / 255.0f;
    } else {
        return LNV_ERR_INVALID_DATA;
    }

    a = cg_clamp01(a * cg_clamp01(alpha_scale));
    out->r = r * a;
    out->g = g * a;
    out->b = b * a;
    out->a = a;
    return LNV_OK;
}

static float cg_min3(float a, float b, float c)
{
    float m = a < b ? a : b;
    return m < c ? m : c;
}

static float cg_max3(float a, float b, float c)
{
    float m = a > b ? a : b;
    return m > c ? m : c;
}

static float cg_lum(float r, float g, float b)
{
    return 0.3f * r + 0.59f * g + 0.11f * b;
}

static float cg_sat(float r, float g, float b)
{
    return cg_max3(r, g, b) - cg_min3(r, g, b);
}

static void cg_clip_color(float *r, float *g, float *b)
{
    float l = cg_lum(*r, *g, *b);
    float n = cg_min3(*r, *g, *b);
    float x = cg_max3(*r, *g, *b);
    if (n < 0.0f) {
        float d = l - n;
        if (d > 1e-7f) {
            *r = l + ((*r - l) * l) / d;
            *g = l + ((*g - l) * l) / d;
            *b = l + ((*b - l) * l) / d;
        } else {
            *r = *g = *b = l;
        }
    }
    if (x > 1.0f) {
        float d = x - l;
        if (d > 1e-7f) {
            *r = l + ((*r - l) * (1.0f - l)) / d;
            *g = l + ((*g - l) * (1.0f - l)) / d;
            *b = l + ((*b - l) * (1.0f - l)) / d;
        } else {
            *r = *g = *b = l;
        }
    }
}

static void cg_set_lum(float *r, float *g, float *b, float l)
{
    float d = l - cg_lum(*r, *g, *b);
    *r += d;
    *g += d;
    *b += d;
    cg_clip_color(r, g, b);
}

static void cg_set_sat(float *r, float *g, float *b, float s)
{
    float *cmin = r, *cmid = g, *cmax = b, *tmp;
    if (*cmin > *cmid) {
        tmp = cmin;
        cmin = cmid;
        cmid = tmp;
    }
    if (*cmid > *cmax) {
        tmp = cmid;
        cmid = cmax;
        cmax = tmp;
    }
    if (*cmin > *cmid) {
        tmp = cmin;
        cmin = cmid;
        cmid = tmp;
    }
    if (*cmax > *cmin) {
        *cmid = ((*cmid - *cmin) * s) / (*cmax - *cmin);
        *cmax = s;
    } else {
        *cmid = 0.0f;
        *cmax = 0.0f;
    }
    *cmin = 0.0f;
}

static float cg_blend_sep(FT_Composite_Mode mode, float cb, float cs)
{
    switch (mode) {
        case FT_COLR_COMPOSITE_SCREEN:
            return cb + cs - cb * cs;
        case FT_COLR_COMPOSITE_OVERLAY:
            return cb <= 0.5f ? (2.0f * cb * cs) : (1.0f - 2.0f * (1.0f - cb) * (1.0f - cs));
        case FT_COLR_COMPOSITE_DARKEN:
            return cb < cs ? cb : cs;
        case FT_COLR_COMPOSITE_LIGHTEN:
            return cb > cs ? cb : cs;
        case FT_COLR_COMPOSITE_COLOR_DODGE:
            if (cb <= 0.0f) return 0.0f;
            if (cs >= 1.0f) return 1.0f;
            {
                float v = cb / (1.0f - cs);
                return v < 1.0f ? v : 1.0f;
            }
        case FT_COLR_COMPOSITE_COLOR_BURN:
            if (cb >= 1.0f) return 1.0f;
            if (cs <= 0.0f) return 0.0f;
            {
                float v = (1.0f - cb) / cs;
                return 1.0f - (v < 1.0f ? v : 1.0f);
            }
        case FT_COLR_COMPOSITE_HARD_LIGHT:
            return cs <= 0.5f ? (2.0f * cb * cs) : (1.0f - 2.0f * (1.0f - cb) * (1.0f - cs));
        case FT_COLR_COMPOSITE_SOFT_LIGHT:
            if (cs <= 0.5f) {
                return cb - (1.0f - 2.0f * cs) * cb * (1.0f - cb);
            } else {
                float d = (cb <= 0.25f) ? (((16.0f * cb - 12.0f) * cb + 4.0f) * cb) : sqrtf(cb);
                return cb + (2.0f * cs - 1.0f) * (d - cb);
            }
        case FT_COLR_COMPOSITE_DIFFERENCE:
            return fabsf(cb - cs);
        case FT_COLR_COMPOSITE_EXCLUSION:
            return cb + cs - 2.0f * cb * cs;
        case FT_COLR_COMPOSITE_MULTIPLY:
            return cb * cs;
        default:
            return cs;
    }
}

static CgRgba_ cg_composite_pixel(FT_Composite_Mode mode, CgRgba_ s, CgRgba_ d)
{
    CgRgba_ o = {0.0f, 0.0f, 0.0f, 0.0f};
    float inv_sa = 1.0f - s.a;
    float inv_da = 1.0f - d.a;

    switch (mode) {
        case FT_COLR_COMPOSITE_CLEAR:
            return o;
        case FT_COLR_COMPOSITE_SRC:
            return s;
        case FT_COLR_COMPOSITE_DEST:
            return d;
        case FT_COLR_COMPOSITE_SRC_OVER:
            o.r = s.r + d.r * inv_sa;
            o.g = s.g + d.g * inv_sa;
            o.b = s.b + d.b * inv_sa;
            o.a = s.a + d.a * inv_sa;
            return o;
        case FT_COLR_COMPOSITE_DEST_OVER:
            o.r = d.r + s.r * inv_da;
            o.g = d.g + s.g * inv_da;
            o.b = d.b + s.b * inv_da;
            o.a = d.a + s.a * inv_da;
            return o;
        case FT_COLR_COMPOSITE_SRC_IN:
            o.r = s.r * d.a;
            o.g = s.g * d.a;
            o.b = s.b * d.a;
            o.a = s.a * d.a;
            return o;
        case FT_COLR_COMPOSITE_DEST_IN:
            o.r = d.r * s.a;
            o.g = d.g * s.a;
            o.b = d.b * s.a;
            o.a = d.a * s.a;
            return o;
        case FT_COLR_COMPOSITE_SRC_OUT:
            o.r = s.r * inv_da;
            o.g = s.g * inv_da;
            o.b = s.b * inv_da;
            o.a = s.a * inv_da;
            return o;
        case FT_COLR_COMPOSITE_DEST_OUT:
            o.r = d.r * inv_sa;
            o.g = d.g * inv_sa;
            o.b = d.b * inv_sa;
            o.a = d.a * inv_sa;
            return o;
        case FT_COLR_COMPOSITE_SRC_ATOP:
            o.r = s.r * d.a + d.r * inv_sa;
            o.g = s.g * d.a + d.g * inv_sa;
            o.b = s.b * d.a + d.b * inv_sa;
            o.a = d.a;
            return o;
        case FT_COLR_COMPOSITE_DEST_ATOP:
            o.r = d.r * s.a + s.r * inv_da;
            o.g = d.g * s.a + s.g * inv_da;
            o.b = d.b * s.a + s.b * inv_da;
            o.a = s.a;
            return o;
        case FT_COLR_COMPOSITE_XOR:
            o.r = s.r * inv_da + d.r * inv_sa;
            o.g = s.g * inv_da + d.g * inv_sa;
            o.b = s.b * inv_da + d.b * inv_sa;
            o.a = s.a * inv_da + d.a * inv_sa;
            return o;
        case FT_COLR_COMPOSITE_PLUS:
            o.r = cg_clamp01(s.r + d.r);
            o.g = cg_clamp01(s.g + d.g);
            o.b = cg_clamp01(s.b + d.b);
            o.a = cg_clamp01(s.a + d.a);
            return o;
        default:
            break;
    }

    /* Separable & HSL non-separable blend modes (W3C Compositing & Blending Level 1). */
    {
        float sa = s.a;
        float da = d.a;
        float csr = sa > 1e-7f ? cg_clamp01(s.r / sa) : 0.0f;
        float csg = sa > 1e-7f ? cg_clamp01(s.g / sa) : 0.0f;
        float csb = sa > 1e-7f ? cg_clamp01(s.b / sa) : 0.0f;
        float cbr = da > 1e-7f ? cg_clamp01(d.r / da) : 0.0f;
        float cbg = da > 1e-7f ? cg_clamp01(d.g / da) : 0.0f;
        float cbb = da > 1e-7f ? cg_clamp01(d.b / da) : 0.0f;
        float br = 0.0f, bg = 0.0f, bb = 0.0f;
        float sada = sa * da;

        if (mode >= FT_COLR_COMPOSITE_SCREEN && mode <= FT_COLR_COMPOSITE_MULTIPLY) {
            br = cg_blend_sep(mode, cbr, csr);
            bg = cg_blend_sep(mode, cbg, csg);
            bb = cg_blend_sep(mode, cbb, csb);
        } else if (mode == FT_COLR_COMPOSITE_HSL_HUE) {
            br = csr;
            bg = csg;
            bb = csb;
            cg_set_sat(&br, &bg, &bb, cg_sat(cbr, cbg, cbb));
            cg_set_lum(&br, &bg, &bb, cg_lum(cbr, cbg, cbb));
        } else if (mode == FT_COLR_COMPOSITE_HSL_SATURATION) {
            br = cbr;
            bg = cbg;
            bb = cbb;
            cg_set_sat(&br, &bg, &bb, cg_sat(csr, csg, csb));
            cg_set_lum(&br, &bg, &bb, cg_lum(cbr, cbg, cbb));
        } else if (mode == FT_COLR_COMPOSITE_HSL_COLOR) {
            br = csr;
            bg = csg;
            bb = csb;
            cg_set_lum(&br, &bg, &bb, cg_lum(cbr, cbg, cbb));
        } else if (mode == FT_COLR_COMPOSITE_HSL_LUMINOSITY) {
            br = cbr;
            bg = cbg;
            bb = cbb;
            cg_set_lum(&br, &bg, &bb, cg_lum(csr, csg, csb));
        } else {
            return s;
        }

        o.r = cg_clamp01(inv_da * s.r + inv_sa * d.r + sada * br);
        o.g = cg_clamp01(inv_da * s.g + inv_sa * d.g + sada * bg);
        o.b = cg_clamp01(inv_da * s.b + inv_sa * d.b + sada * bb);
        o.a = cg_clamp01(sa + da - sada);
        return o;
    }
}

static void cg_blend_src_over_cov(CgRgba_ *dst, CgRgba_ src, float cov)
{
    float sr = src.r * cov;
    float sg = src.g * cov;
    float sb = src.b * cov;
    float sa = src.a * cov;
    float inv = 1.0f - sa;
    dst->r = sr + dst->r * inv;
    dst->g = sg + dst->g * inv;
    dst->b = sb + dst->b * inv;
    dst->a = sa + dst->a * inv;
}

/* ---- ColorLine parsing & evaluation (premultiplied sRGB, PAD / REPEAT / REFLECT) ------------- */

static LnvResult cg_read_colorline(CgCtx_ *ctx, const FT_ColorLine *ft_cl, CgStop_ *stop_buf, CgColorLine_ *out)
{
    FT_ColorStopIterator it = ft_cl->color_stop_iterator;
    FT_ColorStop fts;
    uint32_t count = 0u;
    uint32_t i;

    memset(out, 0, sizeof(*out));
    out->extend = ft_cl->extend;
    out->stops = stop_buf;

    if (it.num_color_stops > LNV_TEXT_MAX_COLOR_STOPS) {
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    while (FT_Get_Colorline_Stops(ctx->ft_face, &fts, &it)) {
        CgStop_ st;
        LnvResult r;
        if (count >= LNV_TEXT_MAX_COLOR_STOPS) return LNV_ERR_LIMIT_EXCEEDED;
        st.offset = (float)fts.stop_offset / 65536.0f;
        r = cg_lookup_color(ctx, fts.color.palette_index, fts.color.alpha, &st.color);
        if (r != LNV_OK) return r;
        /* Stable insertion sort by stop_offset ascending. */
        {
            uint32_t j = count;
            while (j > 0u && stop_buf[j - 1u].offset > st.offset) {
                stop_buf[j] = stop_buf[j - 1u];
                --j;
            }
            stop_buf[j] = st;
        }
        count++;
    }

    out->count = count;
    if (count > 0u) {
        out->t0 = stop_buf[0].offset;
        out->span = stop_buf[count - 1u].offset - out->t0;
        if (out->span > 1e-7f) {
            float inv_span = 1.0f / out->span;
            for (i = 0u; i < count; ++i) {
                stop_buf[i].offset = (stop_buf[i].offset - out->t0) * inv_span;
            }
            stop_buf[0].offset = 0.0f;
            stop_buf[count - 1u].offset = 1.0f;
        }
    }
    return LNV_OK;
}

/* Evaluate a color line at raw gradient parameter `t` (in the same domain as raw stop offsets). */
static CgRgba_ cg_eval_colorline(const CgColorLine_ *cl, float t)
{
    CgRgba_ zero = {0.0f, 0.0f, 0.0f, 0.0f};
    float u;
    uint32_t lo, hi;

    if (cl->count == 0u) return zero;
    if (cl->count == 1u) return cl->stops[0].color;

    if (cl->span <= 1e-7f) {
        if (cl->extend == FT_COLR_PAINT_EXTEND_PAD) {
            return t < cl->t0 ? cl->stops[0].color : cl->stops[cl->count - 1u].color;
        }
        return zero;
    }

    u = (t - cl->t0) / cl->span;
    if (cl->extend == FT_COLR_PAINT_EXTEND_PAD) {
        if (u <= 0.0f) return cl->stops[0].color;
        if (u >= 1.0f) return cl->stops[cl->count - 1u].color;
    } else if (cl->extend == FT_COLR_PAINT_EXTEND_REPEAT) {
        u = u - floorf(u);
    } else { /* REFLECT */
        u = u - 2.0f * floorf(u * 0.5f);
        if (u > 1.0f) u = 2.0f - u;
    }

    /* Binary search for the stop interval containing `u` (handling duplicate stop offsets cleanly). */
    lo = 0u;
    hi = cl->count - 1u;
    while (lo + 1u < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (cl->stops[mid].offset <= u) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    {
        float d = cl->stops[hi].offset - cl->stops[lo].offset;
        if (d <= 1e-7f) return cl->stops[hi].color;
        {
            float f = (u - cl->stops[lo].offset) / d;
            float inv = 1.0f - f;
            CgRgba_ a = cl->stops[lo].color;
            CgRgba_ b = cl->stops[hi].color;
            CgRgba_ out;
            out.r = a.r * inv + b.r * f;
            out.g = a.g * inv + b.g * f;
            out.b = a.b * inv + b.b * f;
            out.a = a.a * inv + b.a * f;
            return out;
        }
    }
}

/* ---- Transform builder for COLRv1 transform paints ------------------------------------------- */

static bool cg_paint_local_transform(const FT_COLR_Paint *p, CgAffine_ *out_local, FT_OpaquePaint *out_child)
{
    const double f16 = 1.0 / 65536.0;
    *out_local = cg_affine_identity();
    switch (p->format) {
        case FT_COLR_PAINTFORMAT_TRANSFORM:
            out_local->xx = (float)((double)p->u.transform.affine.xx * f16);
            out_local->xy = (float)((double)p->u.transform.affine.xy * f16);
            out_local->dx = (float)((double)p->u.transform.affine.dx * f16);
            out_local->yx = (float)((double)p->u.transform.affine.yx * f16);
            out_local->yy = (float)((double)p->u.transform.affine.yy * f16);
            out_local->dy = (float)((double)p->u.transform.affine.dy * f16);
            *out_child = p->u.transform.paint;
            return true;
        case FT_COLR_PAINTFORMAT_TRANSLATE:
            out_local->dx = (float)((double)p->u.translate.dx * f16);
            out_local->dy = (float)((double)p->u.translate.dy * f16);
            *out_child = p->u.translate.paint;
            return true;
        case FT_COLR_PAINTFORMAT_SCALE: {
            float sx = (float)((double)p->u.scale.scale_x * f16);
            float sy = (float)((double)p->u.scale.scale_y * f16);
            float cx = (float)((double)p->u.scale.center_x * f16);
            float cy = (float)((double)p->u.scale.center_y * f16);
            out_local->xx = sx;
            out_local->yy = sy;
            out_local->dx = cx - sx * cx;
            out_local->dy = cy - sy * cy;
            *out_child = p->u.scale.paint;
            return true;
        }
        case FT_COLR_PAINTFORMAT_ROTATE: {
            double rad = ((double)p->u.rotate.angle * f16) * CG_PI;
            float c = (float)cos(rad);
            float s = (float)sin(rad);
            float cx = (float)((double)p->u.rotate.center_x * f16);
            float cy = (float)((double)p->u.rotate.center_y * f16);
            out_local->xx = c;
            out_local->xy = -s;
            out_local->yx = s;
            out_local->yy = c;
            out_local->dx = cx - c * cx + s * cy;
            out_local->dy = cy - s * cx - c * cy;
            *out_child = p->u.rotate.paint;
            return true;
        }
        case FT_COLR_PAINTFORMAT_SKEW: {
            /* OpenType COLRv1 spec: xy = tan(-xSkewAngle), yx = tan(ySkewAngle). */
            double rx = ((double)p->u.skew.x_skew_angle * f16) * CG_PI;
            double ry = ((double)p->u.skew.y_skew_angle * f16) * CG_PI;
            float cx = (float)((double)p->u.skew.center_x * f16);
            float cy = (float)((double)p->u.skew.center_y * f16);
            if (fabs(cos(rx)) < 1e-6 || fabs(cos(ry)) < 1e-6) {
                /* Degenerate 90-degree skew: collapse matrix to zero so child draws nothing. */
                memset(out_local, 0, sizeof(*out_local));
            } else {
                float tx = (float)tan(-rx);
                float ty = (float)tan(ry);
                out_local->xy = tx;
                out_local->yx = ty;
                out_local->dx = -tx * cy;
                out_local->dy = -ty * cx;
            }
            *out_child = p->u.skew.paint;
            return true;
        }
        default:
            return false;
    }
}

/* ---- Cycle & recursion guards ---------------------------------------------------------------- */

static LnvResult cg_enter_paint(CgCtx_ *ctx, FT_OpaquePaint opaque, uint32_t depth, bool *out_pushed)
{
    uint32_t i;
    *out_pushed = false;
    if (depth > LNV_TEXT_MAX_COLOR_DEPTH) return LNV_ERR_LIMIT_EXCEEDED;
    if (++ctx->paints_visited > LNV_TEXT_MAX_COLOR_PAINTS) return LNV_ERR_LIMIT_EXCEEDED;
    if (cg_charge_work(ctx, LNV_TEXT_COLOR_PAINT_WORK_BASE) != LNV_OK) return LNV_ERR_LIMIT_EXCEEDED;
    if (!opaque.insert_root_transform && opaque.p != NULL) {
        for (i = 0u; i < ctx->paint_depth; ++i) {
            if (ctx->paint_stack[i] == opaque.p) return LNV_ERR_INVALID_DATA;
        }
        if (ctx->paint_depth >= CG_STACK_CAP) return LNV_ERR_LIMIT_EXCEEDED;
        ctx->paint_stack[ctx->paint_depth++] = opaque.p;
        *out_pushed = true;
    }
    return LNV_OK;
}

static void cg_leave_paint(CgCtx_ *ctx, bool pushed)
{
    if (pushed && ctx->paint_depth > 0u) ctx->paint_depth--;
}

static LnvResult cg_enter_colr_glyph(CgCtx_ *ctx, uint32_t glyph_id)
{
    uint32_t i;
    for (i = 0u; i < ctx->glyph_depth; ++i) {
        if (ctx->glyph_stack[i] == glyph_id) return LNV_ERR_INVALID_DATA;
    }
    if (ctx->glyph_depth >= CG_STACK_CAP) return LNV_ERR_LIMIT_EXCEEDED;
    ctx->glyph_stack[ctx->glyph_depth++] = glyph_id;
    return LNV_OK;
}

static void cg_leave_colr_glyph(CgCtx_ *ctx)
{
    if (ctx->glyph_depth > 0u) ctx->glyph_depth--;
}

/* ---- Pre-pass: union transformed bounding box when ClipBox is absent ------------------------- */

typedef struct CgBbox_ {
    bool valid;
    float min_x, min_y, max_x, max_y;
} CgBbox_;

static LnvResult cg_bbox_include_outline(CgCtx_ *ctx, uint32_t glyph_id, CgAffine_ m, CgBbox_ *bbox)
{
    FT_Outline *ol;
    int i;
    LnvResult res = cg_charge_work(ctx, LNV_TEXT_COLOR_OUTLINE_WORK_BASE);
    if (res != LNV_OK) return res;
    if (FT_Load_Glyph(ctx->ft_face, (FT_UInt)glyph_id, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) {
        return LNV_OK;
    }
    if (ctx->ft_face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return LNV_OK;
    ol = &ctx->ft_face->glyph->outline;
    if (ol->n_points <= 0) return LNV_OK;
    res = cg_charge_work(ctx, (uint64_t)ol->n_points * 16ull);
    if (res != LNV_OK) return res;

    for (i = 0; i < ol->n_points; ++i) {
        float x = (float)ol->points[i].x;
        float y = (float)ol->points[i].y;
        float tx = m.xx * x + m.xy * y + m.dx;
        float ty = m.yx * x + m.yy * y + m.dy;
        /* Nested PaintTransform/PaintScale can overflow to Inf or NaN; reject before the bounds
         * are converted to int32_t (that conversion is undefined outside the int32_t range). */
        if (!(fabsf(tx) <= CG_MAX_BOUNDS_COORD) || !(fabsf(ty) <= CG_MAX_BOUNDS_COORD)) {
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        if (!bbox->valid) {
            bbox->valid = true;
            bbox->min_x = bbox->max_x = tx;
            bbox->min_y = bbox->max_y = ty;
        } else {
            if (tx < bbox->min_x) bbox->min_x = tx;
            if (tx > bbox->max_x) bbox->max_x = tx;
            if (ty < bbox->min_y) bbox->min_y = ty;
            if (ty > bbox->max_y) bbox->max_y = ty;
        }
    }
    return LNV_OK;
}

static LnvResult cg_collect_bbox(CgCtx_ *ctx, FT_OpaquePaint opaque, CgAffine_ m, uint32_t depth, CgBbox_ *bbox)
{
    FT_COLR_Paint paint;
    CgAffine_ local;
    FT_OpaquePaint child;
    bool pushed = false;
    LnvResult res;

    res = cg_enter_paint(ctx, opaque, depth, &pushed);
    if (res != LNV_OK) return res;

    if (!FT_Get_Paint(ctx->ft_face, opaque, &paint)) {
        cg_leave_paint(ctx, pushed);
        return LNV_ERR_INVALID_DATA;
    }

    if (cg_paint_local_transform(&paint, &local, &child)) {
        uint32_t next_depth = opaque.insert_root_transform ? depth : (depth + 1u);
        res = cg_collect_bbox(ctx, child, cg_affine_mul(m, local), next_depth, bbox);
        cg_leave_paint(ctx, pushed);
        return res;
    }

    switch (paint.format) {
        case FT_COLR_PAINTFORMAT_COLR_LAYERS: {
            FT_LayerIterator it = paint.u.colr_layers.layer_iterator;
            FT_OpaquePaint layer;
            while (FT_Get_Paint_Layers(ctx->ft_face, &it, &layer)) {
                res = cg_collect_bbox(ctx, layer, m, depth + 1u, bbox);
                if (res != LNV_OK) {
                    cg_leave_paint(ctx, pushed);
                    return res;
                }
            }
            break;
        }
        case FT_COLR_PAINTFORMAT_GLYPH:
            res = cg_bbox_include_outline(ctx, (uint32_t)paint.u.glyph.glyphID, m, bbox);
            if (res != LNV_OK) {
                cg_leave_paint(ctx, pushed);
                return res;
            }
            break;
        case FT_COLR_PAINTFORMAT_COLR_GLYPH: {
            FT_OpaquePaint sub;
            res = cg_enter_colr_glyph(ctx, (uint32_t)paint.u.colr_glyph.glyphID);
            if (res != LNV_OK) {
                cg_leave_paint(ctx, pushed);
                return res;
            }
            sub.p = NULL;
            sub.insert_root_transform = 0;
            if (!FT_Get_Color_Glyph_Paint(ctx->ft_face, paint.u.colr_glyph.glyphID, FT_COLOR_NO_ROOT_TRANSFORM, &sub)) {
                cg_leave_colr_glyph(ctx);
                cg_leave_paint(ctx, pushed);
                return LNV_ERR_INVALID_DATA;
            }
            res = cg_collect_bbox(ctx, sub, m, depth + 1u, bbox);
            cg_leave_colr_glyph(ctx);
            cg_leave_paint(ctx, pushed);
            return res;
        }
        case FT_COLR_PAINTFORMAT_COMPOSITE:
            res = cg_collect_bbox(ctx, paint.u.composite.backdrop_paint, m, depth + 1u, bbox);
            if (res == LNV_OK) {
                res = cg_collect_bbox(ctx, paint.u.composite.source_paint, m, depth + 1u, bbox);
            }
            cg_leave_paint(ctx, pushed);
            return res;
        case FT_COLR_PAINTFORMAT_SOLID:
        case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
        case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
        case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT:
            break;
        default:
            cg_leave_paint(ctx, pushed);
            return LNV_ERR_INVALID_DATA;
    }

    cg_leave_paint(ctx, pushed);
    return LNV_OK;
}

/* ---- Direct span shading (solid & gradients) & outline rasterization ------------------------- */

typedef enum CgShaderKind_ {
    CG_SHADER_SOLID = 0,
    CG_SHADER_LINEAR,
    CG_SHADER_RADIAL,
    CG_SHADER_SWEEP
} CgShaderKind_;

typedef struct CgShader_ {
    CgShaderKind_ kind;
    bool valid;
    CgRgba_ solid;
    CgColorLine_ cl;
    CgAffine_ inv_m; /* pixel (y-up) -> local paint space */
    /* Linear: t = lin_ax * px + lin_ay * py + lin_c */
    double lin_ax, lin_ay, lin_c;
    /* Radial in local space */
    double rad_c0x, rad_c0y, rad_r0;
    double rad_dcx, rad_dcy, rad_dr;
    double rad_a;
    /* Sweep in local space */
    double sw_cx, sw_cy;
    double sw_s0, sw_span; /* in turns (degrees / 360) */
} CgShader_;

static CgRgba_ cg_shader_eval(const CgShader_ *sh, float px, float py)
{
    CgRgba_ zero = {0.0f, 0.0f, 0.0f, 0.0f};
    if (!sh->valid) return zero;
    if (sh->kind == CG_SHADER_SOLID) return sh->solid;

    if (sh->kind == CG_SHADER_LINEAR) {
        float t = (float)(sh->lin_ax * (double)px + sh->lin_ay * (double)py + sh->lin_c);
        return cg_eval_colorline(&sh->cl, t);
    }

    {
        double lx = (double)sh->inv_m.xx * (double)px + (double)sh->inv_m.xy * (double)py + (double)sh->inv_m.dx;
        double ly = (double)sh->inv_m.yx * (double)px + (double)sh->inv_m.yy * (double)py + (double)sh->inv_m.dy;

        if (sh->kind == CG_SHADER_RADIAL) {
            double dpx = lx - sh->rad_c0x;
            double dpy = ly - sh->rad_c0y;
            double b = dpx * sh->rad_dcx + dpy * sh->rad_dcy + sh->rad_r0 * sh->rad_dr;
            double c = dpx * dpx + dpy * dpy - sh->rad_r0 * sh->rad_r0;
            double t;

            if (fabs(sh->rad_a) < 1e-12) {
                if (fabs(b) < 1e-12) return zero;
                t = c / (2.0 * b);
                if (sh->rad_r0 + t * sh->rad_dr < 0.0) return zero;
                return cg_eval_colorline(&sh->cl, (float)t);
            }
            {
                double disc = b * b - sh->rad_a * c;
                double sq, t1, t2, hi_t, lo_t;
                if (disc < 0.0) return zero;
                sq = sqrt(disc);
                t1 = (b + sq) / sh->rad_a;
                t2 = (b - sq) / sh->rad_a;
                if (t1 >= t2) {
                    hi_t = t1;
                    lo_t = t2;
                } else {
                    hi_t = t2;
                    lo_t = t1;
                }
                if (sh->rad_r0 + hi_t * sh->rad_dr >= 0.0) {
                    t = hi_t;
                } else if (sh->rad_r0 + lo_t * sh->rad_dr >= 0.0) {
                    t = lo_t;
                } else {
                    return zero;
                }
                return cg_eval_colorline(&sh->cl, (float)t);
            }
        } else { /* CG_SHADER_SWEEP */
            double dx = lx - sh->sw_cx;
            double dy = ly - sh->sw_cy;
            double ang = atan2(dy, dx) / (2.0 * CG_PI);
            double span = sh->sw_span;
            double delta, pos_span, t;
            if (sh->cl.count == 0u) return zero;
            if (sh->cl.count == 1u) return sh->cl.stops[0].color;
            if (ang < 0.0) ang += 1.0;

            if (span > 0.0) {
                delta = ang - sh->sw_s0;
                delta = delta - floor(delta);
                pos_span = span;
            } else {
                delta = sh->sw_s0 - ang;
                delta = delta - floor(delta);
                pos_span = -span;
            }

            if (sh->cl.extend == FT_COLR_PAINT_EXTEND_PAD) {
                /* Effective angular interval after incorporating stop [t0, t0 + span] range. */
                double eff_s0 = sh->sw_s0 + (double)sh->cl.t0 * span;
                double eff_span = (double)sh->cl.span * span;
                if (fabs(eff_span) < 1e-9) {
                    return sh->cl.stops[0].color;
                }
                if (eff_span > 0.0) {
                    delta = ang - eff_s0;
                    delta = delta - floor(delta);
                    pos_span = eff_span;
                } else {
                    delta = eff_s0 - ang;
                    delta = delta - floor(delta);
                    pos_span = -eff_span;
                }
                if (pos_span < 1.0) {
                    if (delta > pos_span) {
                        /* Bisect the uncovered gap per COLRv1 spec. */
                        double mid = 0.5 * (pos_span + 1.0);
                        t = (delta > mid) ? (double)sh->cl.t0 : ((double)sh->cl.t0 + (double)sh->cl.span);
                    } else {
                        t = (double)sh->cl.t0 + (delta / pos_span) * (double)sh->cl.span;
                    }
                } else {
                    /* Full circle or overlapping turns: pick the highest-t pass. */
                    double k = floor((pos_span - delta));
                    double best_d = delta + (k > 0.0 ? k : 0.0);
                    t = (double)sh->cl.t0 + (best_d / pos_span) * (double)sh->cl.span;
                }
            } else {
                t = delta / pos_span;
            }
            return cg_eval_colorline(&sh->cl, (float)t);
        }
    }
}

static LnvResult cg_init_shader(CgCtx_ *ctx, const FT_COLR_Paint *p, CgAffine_ m, CgStop_ *stop_buf, CgShader_ *sh)
{
    const double f16 = 1.0 / 65536.0;
    LnvResult r;
    memset(sh, 0, sizeof(*sh));

    if (p->format == FT_COLR_PAINTFORMAT_SOLID) {
        sh->kind = CG_SHADER_SOLID;
        r = cg_lookup_color(ctx, p->u.solid.color.palette_index, p->u.solid.color.alpha, &sh->solid);
        if (r != LNV_OK) return r;
        sh->valid = true;
        return LNV_OK;
    }

    if (!cg_affine_invert(m, &sh->inv_m)) {
        sh->valid = false;
        return LNV_OK;
    }

    if (p->format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT) {
        double p0x = (double)p->u.linear_gradient.p0.x * f16;
        double p0y = (double)p->u.linear_gradient.p0.y * f16;
        double p1x = (double)p->u.linear_gradient.p1.x * f16;
        double p1y = (double)p->u.linear_gradient.p1.y * f16;
        double p2x = (double)p->u.linear_gradient.p2.x * f16;
        double p2y = (double)p->u.linear_gradient.p2.y * f16;
        double v1x = p1x - p0x, v1y = p1y - p0y;
        double v2x = p2x - p0x, v2y = p2y - p0y;
        double cross = v1x * v2y - v1y * v2x;
        double inv_cross;

        sh->kind = CG_SHADER_LINEAR;
        r = cg_read_colorline(ctx, &p->u.linear_gradient.colorline, stop_buf, &sh->cl);
        if (r != LNV_OK) return r;
        if (fabs(cross) < 1e-9) {
            sh->valid = false;
            return LNV_OK;
        }
        inv_cross = 1.0 / cross;
        /* t(lx, ly) = ((lx - p0x) * v2y - (ly - p0y) * v2x) / cross, composed with inv_m. */
        {
            double gx = v2y * inv_cross;
            double gy = -v2x * inv_cross;
            double gc = (-p0x * v2y + p0y * v2x) * inv_cross;
            sh->lin_ax = gx * (double)sh->inv_m.xx + gy * (double)sh->inv_m.yx;
            sh->lin_ay = gx * (double)sh->inv_m.xy + gy * (double)sh->inv_m.yy;
            sh->lin_c = gx * (double)sh->inv_m.dx + gy * (double)sh->inv_m.dy + gc;
        }
        sh->valid = true;
        return LNV_OK;
    }

    if (p->format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT) {
        double c0x = (double)p->u.radial_gradient.c0.x * f16;
        double c0y = (double)p->u.radial_gradient.c0.y * f16;
        double r0 = (double)p->u.radial_gradient.r0 * f16;
        double c1x = (double)p->u.radial_gradient.c1.x * f16;
        double c1y = (double)p->u.radial_gradient.c1.y * f16;
        double r1 = (double)p->u.radial_gradient.r1 * f16;

        sh->kind = CG_SHADER_RADIAL;
        r = cg_read_colorline(ctx, &p->u.radial_gradient.colorline, stop_buf, &sh->cl);
        if (r != LNV_OK) return r;
        sh->rad_c0x = c0x;
        sh->rad_c0y = c0y;
        sh->rad_r0 = r0;
        sh->rad_dcx = c1x - c0x;
        sh->rad_dcy = c1y - c0y;
        sh->rad_dr = r1 - r0;
        sh->rad_a = sh->rad_dcx * sh->rad_dcx + sh->rad_dcy * sh->rad_dcy - sh->rad_dr * sh->rad_dr;
        if (fabs(sh->rad_dcx) < 1e-9 && fabs(sh->rad_dcy) < 1e-9 && fabs(sh->rad_dr) < 1e-9) {
            sh->valid = false;
            return LNV_OK;
        }
        sh->valid = true;
        return LNV_OK;
    }

    if (p->format == FT_COLR_PAINTFORMAT_SWEEP_GRADIENT) {
        /* OpenType COLRv1: angle_deg = (stored_f2dot14 + 1.0) * 180.0; in turns: (f + 1.0) * 0.5. */
        double s0 = ((double)p->u.sweep_gradient.start_angle * f16 + 1.0) * 0.5;
        double s1 = ((double)p->u.sweep_gradient.end_angle * f16 + 1.0) * 0.5;

        sh->kind = CG_SHADER_SWEEP;
        r = cg_read_colorline(ctx, &p->u.sweep_gradient.colorline, stop_buf, &sh->cl);
        if (r != LNV_OK) return r;
        sh->sw_cx = (double)p->u.sweep_gradient.center.x * f16;
        sh->sw_cy = (double)p->u.sweep_gradient.center.y * f16;
        sh->sw_s0 = s0;
        sh->sw_span = s1 - s0;
        if (fabs(sh->sw_span) < 1e-7) {
            sh->valid = false;
            return LNV_OK;
        }
        sh->valid = true;
        return LNV_OK;
    }

    return LNV_ERR_INVALID_DATA;
}

/* Fill an entire surface with a shader (used when a leaf paint appears outside PaintGlyph, e.g.
 * directly inside PaintComposite or PaintColrLayers). */
static void cg_fill_surface_shader(CgSurface_ *surf, const CgShader_ *sh)
{
    uint32_t row, col;
    if (!sh->valid) return;
    if (sh->kind == CG_SHADER_SOLID) {
        CgRgba_ s = sh->solid;
        float inv = 1.0f - s.a;
        size_t total = (size_t)surf->width * (size_t)surf->height;
        size_t i;
        if (s.a <= 0.0f) return;
        for (i = 0u; i < total; ++i) {
            CgRgba_ *d = &surf->pixels[i];
            d->r = s.r + d->r * inv;
            d->g = s.g + d->g * inv;
            d->b = s.b + d->b * inv;
            d->a = s.a + d->a * inv;
        }
        return;
    }
    for (row = 0u; row < surf->height; ++row) {
        float py = (float)surf->top - (float)row - 0.5f;
        CgRgba_ *dst_row = surf->pixels + (size_t)row * (size_t)surf->width;
        for (col = 0u; col < surf->width; ++col) {
            float px = (float)surf->left + (float)col + 0.5f;
            CgRgba_ s = cg_shader_eval(sh, px, py);
            if (s.a > 0.0f) {
                float inv = 1.0f - s.a;
                dst_row[col].r = s.r + dst_row[col].r * inv;
                dst_row[col].g = s.g + dst_row[col].g * inv;
                dst_row[col].b = s.b + dst_row[col].b * inv;
                dst_row[col].a = s.a + dst_row[col].a * inv;
            }
        }
    }
}

/* Span callback context for direct FT_Outline_Render shading onto a surface (0 temp layer). */
typedef struct CgDirectSpanCtx_ {
    CgSurface_ *surf;
    const CgShader_ *sh;
} CgDirectSpanCtx_;

static void cg_span_cb_direct(int y, int count, const FT_Span *spans, void *user)
{
    CgDirectSpanCtx_ *sc = (CgDirectSpanCtx_ *)user;
    CgSurface_ *surf = sc->surf;
    const CgShader_ *sh = sc->sh;
    int row_i = (int)surf->height - 1 - y;
    CgRgba_ *dst_row;
    float py;
    int i;

    if (row_i < 0 || row_i >= (int)surf->height) return;
    dst_row = surf->pixels + (size_t)row_i * (size_t)surf->width;
    py = (float)surf->top - (float)row_i - 0.5f;

    if (sh->kind == CG_SHADER_SOLID) {
        CgRgba_ solid = sh->solid;
        if (solid.a <= 0.0f) return;
        for (i = 0; i < count; ++i) {
            int x0 = spans[i].x;
            int x1 = x0 + (int)spans[i].len;
            float cov = (float)spans[i].coverage * (1.0f / 255.0f);
            float sr = solid.r * cov;
            float sg = solid.g * cov;
            float sb = solid.b * cov;
            float sa = solid.a * cov;
            float inv = 1.0f - sa;
            int x;
            if (x0 < 0) x0 = 0;
            if (x1 > (int)surf->width) x1 = (int)surf->width;
            for (x = x0; x < x1; ++x) {
                CgRgba_ *d = &dst_row[x];
                d->r = sr + d->r * inv;
                d->g = sg + d->g * inv;
                d->b = sb + d->b * inv;
                d->a = sa + d->a * inv;
            }
        }
        return;
    }

    for (i = 0; i < count; ++i) {
        int x0 = spans[i].x;
        int x1 = x0 + (int)spans[i].len;
        float cov = (float)spans[i].coverage * (1.0f / 255.0f);
        int x;
        if (x0 < 0) x0 = 0;
        if (x1 > (int)surf->width) x1 = (int)surf->width;
        for (x = x0; x < x1; ++x) {
            float px = (float)surf->left + (float)x + 0.5f;
            CgRgba_ s = cg_shader_eval(sh, px, py);
            if (s.a > 0.0f) {
                cg_blend_src_over_cov(&dst_row[x], s, cov);
            }
        }
    }
}

/* Span callback context for writing coverage into a tight A8 mask (used when PaintGlyph's fill is
 * a complex subtree like PaintColrLayers or PaintComposite). */
typedef struct CgMaskSpanCtx_ {
    uint8_t *mask;
    uint32_t width;
    uint32_t height;
    int32_t x_off;
    int32_t y_off;
} CgMaskSpanCtx_;

static void cg_span_cb_mask(int y, int count, const FT_Span *spans, void *user)
{
    CgMaskSpanCtx_ *mc = (CgMaskSpanCtx_ *)user;
    int row_i = (int)mc->height - 1 - (y - mc->y_off);
    uint8_t *dst_row;
    int i;

    if (row_i < 0 || row_i >= (int)mc->height) return;
    dst_row = mc->mask + (size_t)row_i * (size_t)mc->width;
    for (i = 0; i < count; ++i) {
        int x0 = spans[i].x - mc->x_off;
        int x1 = x0 + (int)spans[i].len;
        if (x0 < 0) x0 = 0;
        if (x1 > (int)mc->width) x1 = (int)mc->width;
        if (x1 > x0) {
            memset(dst_row + x0, spans[i].coverage, (size_t)(x1 - x0));
        }
    }
}

/* Load glyph outline in raw font units, transform it to 26.6 surface-local coords, and return its
 * clipped integer pixel bbox [bx0, bx1) x [by0, by1) in surface coords (y-up, 0..height). */
static bool cg_prepare_transformed_outline(CgCtx_ *ctx, uint32_t glyph_id, CgAffine_ m, const CgSurface_ *surf,
                                           int32_t *out_bx0, int32_t *out_by0, int32_t *out_bx1, int32_t *out_by1)
{
    FT_Outline *ol;
    float base_x = (float)surf->left;
    float base_y = (float)(surf->top - (int32_t)surf->height);
    float min_x = 1e30f, min_y = 1e30f, max_x = -1e30f, max_y = -1e30f;
    int i;
    int32_t x0, y0, x1, y1;

    if (FT_Load_Glyph(ctx->ft_face, (FT_UInt)glyph_id, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0) {
        return false;
    }
    if (ctx->ft_face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return false;
    ol = &ctx->ft_face->glyph->outline;
    if (ol->n_points <= 0 || ol->n_contours <= 0) return false;

    for (i = 0; i < ol->n_points; ++i) {
        float x = (float)ol->points[i].x;
        float y = (float)ol->points[i].y;
        float sx = (m.xx * x + m.xy * y + m.dx) - base_x;
        float sy = (m.yx * x + m.yy * y + m.dy) - base_y;
        /* Guard against extreme/NaN coordinates in untrusted fonts before 26.6 conversion. */
        if (!isfinite(sx) || !isfinite(sy)) return false;
        if (sx < -32768.0f) sx = -32768.0f;
        if (sx > 32768.0f) sx = 32768.0f;
        if (sy < -32768.0f) sy = -32768.0f;
        if (sy > 32768.0f) sy = 32768.0f;
        if (sx < min_x) min_x = sx;
        if (sx > max_x) max_x = sx;
        if (sy < min_y) min_y = sy;
        if (sy > max_y) max_y = sy;
        ol->points[i].x = (FT_Pos)llround((double)sx * 64.0);
        ol->points[i].y = (FT_Pos)llround((double)sy * 64.0);
    }

    x0 = (int32_t)floorf(min_x);
    y0 = (int32_t)floorf(min_y);
    x1 = (int32_t)ceilf(max_x);
    y1 = (int32_t)ceilf(max_y);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int32_t)surf->width) x1 = (int32_t)surf->width;
    if (y1 > (int32_t)surf->height) y1 = (int32_t)surf->height;
    if (x1 <= x0 || y1 <= y0) return false;

    *out_bx0 = x0;
    *out_by0 = y0;
    *out_bx1 = x1;
    *out_by1 = y1;
    return true;
}

/* ---- Recursive COLRv1 paint graph evaluator -------------------------------------------------- */

static LnvResult cg_eval_paint(CgCtx_ *ctx, FT_OpaquePaint opaque, CgAffine_ m, uint32_t depth,
                               size_t surf_off, uint32_t surf_w, uint32_t surf_h, int32_t surf_left, int32_t surf_top);

/* Unwrap any transform chain on a PaintGlyph's fill paint to see if it resolves to a direct leaf
 * shader (Solid or Linear/Radial/Sweep gradient). If so, shade directly in the span callback with
 * zero temporary RGBA buffer! */
static LnvResult cg_try_direct_leaf(CgCtx_ *ctx, FT_OpaquePaint fill_opaque, CgAffine_ m, uint32_t depth,
                                    bool *out_is_leaf, FT_COLR_Paint *out_leaf, CgAffine_ *out_leaf_m)
{
    FT_OpaquePaint cur = fill_opaque;
    CgAffine_ cm = m;
    uint32_t d = depth;
    uint32_t pushed_count = 0u;
    LnvResult res = LNV_OK;

    *out_is_leaf = false;
    for (;;) {
        FT_COLR_Paint p;
        CgAffine_ local;
        FT_OpaquePaint child;
        bool pushed = false;

        res = cg_enter_paint(ctx, cur, d, &pushed);
        if (res != LNV_OK) break;
        if (pushed) pushed_count++;

        if (!FT_Get_Paint(ctx->ft_face, cur, &p)) {
            res = LNV_ERR_INVALID_DATA;
            break;
        }
        if (cg_paint_local_transform(&p, &local, &child)) {
            cm = cg_affine_mul(cm, local);
            cur = child;
            d++;
            continue;
        }
        if (p.format == FT_COLR_PAINTFORMAT_SOLID || p.format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT ||
            p.format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT || p.format == FT_COLR_PAINTFORMAT_SWEEP_GRADIENT) {
            *out_is_leaf = true;
            *out_leaf = p;
            *out_leaf_m = cm;
        }
        break;
    }

    while (pushed_count > 0u) {
        cg_leave_paint(ctx, true);
        pushed_count--;
    }
    return res;
}

static LnvResult cg_eval_paint_glyph(CgCtx_ *ctx, uint32_t glyph_id, FT_OpaquePaint fill_opaque, CgAffine_ m,
                                     uint32_t depth, size_t surf_off, uint32_t surf_w, uint32_t surf_h,
                                     int32_t surf_left, int32_t surf_top)
{
    CgSurface_ surf;
    int32_t bx0 = 0, by0 = 0, bx1 = 0, by1 = 0;
    bool is_leaf = false;
    FT_COLR_Paint leaf_paint;
    CgAffine_ leaf_m;
    LnvResult res;
    uint32_t saved_visited = ctx->paints_visited;

    surf.pixels = cg_scratch_rgba(ctx, surf_off);
    surf.width = surf_w;
    surf.height = surf_h;
    surf.left = surf_left;
    surf.top = surf_top;

    /* Fast path: check if the fill paint is a (possibly transformed) solid or gradient leaf. */
    res = cg_try_direct_leaf(ctx, fill_opaque, m, depth + 1u, &is_leaf, &leaf_paint, &leaf_m);
    if (res != LNV_OK) return res;

    if (is_leaf) {
        CgStop_ *stop_buf = NULL;
        size_t stop_mark = ctx->scratch_used;
        CgShader_ sh;

        if (leaf_paint.format != FT_COLR_PAINTFORMAT_SOLID) {
            size_t stop_off = 0u;
            uint32_t nstops = 0u;
            if (leaf_paint.format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT) {
                nstops = leaf_paint.u.linear_gradient.colorline.color_stop_iterator.num_color_stops;
            } else if (leaf_paint.format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT) {
                nstops = leaf_paint.u.radial_gradient.colorline.color_stop_iterator.num_color_stops;
            } else if (leaf_paint.format == FT_COLR_PAINTFORMAT_SWEEP_GRADIENT) {
                nstops = leaf_paint.u.sweep_gradient.colorline.color_stop_iterator.num_color_stops;
            }
            if (nstops > LNV_TEXT_MAX_COLOR_STOPS) return LNV_ERR_LIMIT_EXCEEDED;
            if (nstops > 0u) {
                res = cg_scratch_push(ctx, (size_t)nstops * sizeof(CgStop_), &stop_off);
                if (res != LNV_OK) return res;
                stop_buf = (CgStop_ *)(void *)(ctx->engine->color_scratch + stop_off);
                /* Refresh surf.pixels after potential scratch growth. */
                surf.pixels = cg_scratch_rgba(ctx, surf_off);
            }
        }

        res = cg_init_shader(ctx, &leaf_paint, leaf_m, stop_buf, &sh);
        if (res != LNV_OK) {
            ctx->scratch_used = stop_mark;
            return res;
        }
        if (sh.valid) {
            res = cg_charge_work(ctx, LNV_TEXT_COLOR_OUTLINE_WORK_BASE);
            if (res != LNV_OK) {
                ctx->scratch_used = stop_mark;
                return res;
            }
            if (cg_prepare_transformed_outline(ctx, glyph_id, m, &surf, &bx0, &by0, &bx1, &by1)) {
                uint64_t area = (uint64_t)(bx1 - bx0) * (uint64_t)(by1 - by0);
                FT_Raster_Params rp;
                CgDirectSpanCtx_ sc;
                res = cg_charge_work(ctx, area);
                if (res != LNV_OK) {
                    ctx->scratch_used = stop_mark;
                    return res;
                }
                sc.surf = &surf;
                sc.sh = &sh;
                memset(&rp, 0, sizeof(rp));
                rp.flags = FT_RASTER_FLAG_AA | FT_RASTER_FLAG_DIRECT | FT_RASTER_FLAG_CLIP;
                rp.gray_spans = cg_span_cb_direct;
                rp.user = &sc;
                rp.clip_box.xMin = bx0;
                rp.clip_box.yMin = by0;
                rp.clip_box.xMax = bx1;
                rp.clip_box.yMax = by1;
                (void)FT_Outline_Render((FT_Library)ctx->engine->ft_lib, &ctx->ft_face->glyph->outline, &rp);
            }
        }
        ctx->scratch_used = stop_mark;
        return LNV_OK;
    }

    /* General path: rewind paints_visited from the leaf probe, rasterize glyph mask into tight bbox,
     * evaluate the complex fill paint into a tight sub-canvas, and composite masked onto parent. */
    ctx->paints_visited = saved_visited;
    res = cg_charge_work(ctx, LNV_TEXT_COLOR_OUTLINE_WORK_BASE);
    if (res != LNV_OK) return res;
    if (!cg_prepare_transformed_outline(ctx, glyph_id, m, &surf, &bx0, &by0, &bx1, &by1)) {
        return LNV_OK;
    }

    {
        uint32_t bw = (uint32_t)(bx1 - bx0);
        uint32_t bh = (uint32_t)(by1 - by0);
        size_t mark = ctx->scratch_used;
        size_t mask_bytes = (size_t)bw * (size_t)bh;
        size_t sub_bytes = mask_bytes * sizeof(CgRgba_);
        size_t mask_off = 0u, sub_off = 0u;
        CgMaskSpanCtx_ mc;
        FT_Raster_Params rp;
        int32_t sub_left = surf_left + bx0;
        int32_t sub_top = (surf_top - (int32_t)surf_h) + by1;

        res = cg_charge_work(ctx, 3ull * (uint64_t)bw * (uint64_t)bh);
        if (res != LNV_OK) return res;

        res = cg_scratch_push(ctx, mask_bytes, &mask_off);
        if (res != LNV_OK) return res;
        res = cg_scratch_push(ctx, sub_bytes, &sub_off);
        if (res != LNV_OK) {
            ctx->scratch_used = mark;
            return res;
        }
        memset(ctx->engine->color_scratch + mask_off, 0, mask_bytes);
        memset(ctx->engine->color_scratch + sub_off, 0, sub_bytes);

        mc.mask = ctx->engine->color_scratch + mask_off;
        mc.width = bw;
        mc.height = bh;
        mc.x_off = bx0;
        mc.y_off = by0;
        memset(&rp, 0, sizeof(rp));
        rp.flags = FT_RASTER_FLAG_AA | FT_RASTER_FLAG_DIRECT | FT_RASTER_FLAG_CLIP;
        rp.gray_spans = cg_span_cb_mask;
        rp.user = &mc;
        rp.clip_box.xMin = bx0;
        rp.clip_box.yMin = by0;
        rp.clip_box.xMax = bx1;
        rp.clip_box.yMax = by1;
        (void)FT_Outline_Render((FT_Library)ctx->engine->ft_lib, &ctx->ft_face->glyph->outline, &rp);

        res = cg_eval_paint(ctx, fill_opaque, m, depth + 1u, sub_off, bw, bh, sub_left, sub_top);
        if (res == LNV_OK) {
            const uint8_t *mask = ctx->engine->color_scratch + mask_off;
            const CgRgba_ *sub_px = cg_scratch_rgba(ctx, sub_off);
            CgRgba_ *dst_px = cg_scratch_rgba(ctx, surf_off);
            uint32_t row, col;
            uint32_t dst_row0 = (uint32_t)((int32_t)surf_h - by1);
            for (row = 0u; row < bh; ++row) {
                const uint8_t *mrow = mask + (size_t)row * (size_t)bw;
                const CgRgba_ *srow = sub_px + (size_t)row * (size_t)bw;
                CgRgba_ *drow = dst_px + (size_t)(dst_row0 + row) * (size_t)surf_w + (size_t)bx0;
                for (col = 0u; col < bw; ++col) {
                    if (mrow[col] != 0u && srow[col].a > 0.0f) {
                        float cov = (float)mrow[col] * (1.0f / 255.0f);
                        cg_blend_src_over_cov(&drow[col], srow[col], cov);
                    }
                }
            }
        }
        ctx->scratch_used = mark;
        return res;
    }
}

static LnvResult cg_eval_paint(CgCtx_ *ctx, FT_OpaquePaint opaque, CgAffine_ m, uint32_t depth,
                               size_t surf_off, uint32_t surf_w, uint32_t surf_h, int32_t surf_left, int32_t surf_top)
{
    FT_COLR_Paint paint;
    CgAffine_ local;
    FT_OpaquePaint child;
    bool pushed = false;
    LnvResult res;

    res = cg_enter_paint(ctx, opaque, depth, &pushed);
    if (res != LNV_OK) return res;

    if (!FT_Get_Paint(ctx->ft_face, opaque, &paint)) {
        cg_leave_paint(ctx, pushed);
        return LNV_ERR_INVALID_DATA;
    }

    if (cg_paint_local_transform(&paint, &local, &child)) {
        uint32_t next_depth = opaque.insert_root_transform ? depth : (depth + 1u);
        res = cg_eval_paint(ctx, child, cg_affine_mul(m, local), next_depth, surf_off, surf_w, surf_h, surf_left,
                            surf_top);
        cg_leave_paint(ctx, pushed);
        return res;
    }

    switch (paint.format) {
        case FT_COLR_PAINTFORMAT_COLR_LAYERS: {
            FT_LayerIterator it = paint.u.colr_layers.layer_iterator;
            FT_OpaquePaint layer;
            while (FT_Get_Paint_Layers(ctx->ft_face, &it, &layer)) {
                res = cg_eval_paint(ctx, layer, m, depth + 1u, surf_off, surf_w, surf_h, surf_left, surf_top);
                if (res != LNV_OK) {
                    cg_leave_paint(ctx, pushed);
                    return res;
                }
            }
            break;
        }
        case FT_COLR_PAINTFORMAT_GLYPH:
            res = cg_eval_paint_glyph(ctx, (uint32_t)paint.u.glyph.glyphID, paint.u.glyph.paint, m, depth, surf_off,
                                      surf_w, surf_h, surf_left, surf_top);
            cg_leave_paint(ctx, pushed);
            return res;

        case FT_COLR_PAINTFORMAT_COLR_GLYPH: {
            FT_OpaquePaint sub;
            res = cg_enter_colr_glyph(ctx, (uint32_t)paint.u.colr_glyph.glyphID);
            if (res != LNV_OK) {
                cg_leave_paint(ctx, pushed);
                return res;
            }
            sub.p = NULL;
            sub.insert_root_transform = 0;
            if (!FT_Get_Color_Glyph_Paint(ctx->ft_face, paint.u.colr_glyph.glyphID, FT_COLOR_NO_ROOT_TRANSFORM, &sub)) {
                cg_leave_colr_glyph(ctx);
                cg_leave_paint(ctx, pushed);
                return LNV_ERR_INVALID_DATA;
            }
            res = cg_eval_paint(ctx, sub, m, depth + 1u, surf_off, surf_w, surf_h, surf_left, surf_top);
            cg_leave_colr_glyph(ctx);
            cg_leave_paint(ctx, pushed);
            return res;
        }

        case FT_COLR_PAINTFORMAT_COMPOSITE: {
            FT_Composite_Mode mode = paint.u.composite.composite_mode;
            size_t mark = ctx->scratch_used;
            size_t npix = (size_t)surf_w * (size_t)surf_h;
            size_t buf_bytes = npix * sizeof(CgRgba_);
            size_t back_off = 0u, src_off = 0u;

            if (mode >= FT_COLR_COMPOSITE_MAX) {
                cg_leave_paint(ctx, pushed);
                return LNV_ERR_INVALID_DATA;
            }
            res = cg_charge_work(ctx, 3ull * (uint64_t)npix);
            if (res != LNV_OK) {
                cg_leave_paint(ctx, pushed);
                return res;
            }
            res = cg_scratch_push(ctx, buf_bytes, &back_off);
            if (res == LNV_OK) res = cg_scratch_push(ctx, buf_bytes, &src_off);
            if (res != LNV_OK) {
                ctx->scratch_used = mark;
                cg_leave_paint(ctx, pushed);
                return res;
            }
            memset(ctx->engine->color_scratch + back_off, 0, buf_bytes);
            memset(ctx->engine->color_scratch + src_off, 0, buf_bytes);

            res = cg_eval_paint(ctx, paint.u.composite.backdrop_paint, m, depth + 1u, back_off, surf_w, surf_h,
                                surf_left, surf_top);
            if (res == LNV_OK) {
                res = cg_eval_paint(ctx, paint.u.composite.source_paint, m, depth + 1u, src_off, surf_w, surf_h,
                                    surf_left, surf_top);
            }
            if (res == LNV_OK) {
                const CgRgba_ *bpx = cg_scratch_rgba(ctx, back_off);
                const CgRgba_ *spx = cg_scratch_rgba(ctx, src_off);
                CgRgba_ *dpx = cg_scratch_rgba(ctx, surf_off);
                size_t i;
                for (i = 0u; i < npix; ++i) {
                    CgRgba_ r = cg_composite_pixel(mode, spx[i], bpx[i]);
                    if (r.a > 0.0f) {
                        float inv = 1.0f - r.a;
                        dpx[i].r = r.r + dpx[i].r * inv;
                        dpx[i].g = r.g + dpx[i].g * inv;
                        dpx[i].b = r.b + dpx[i].b * inv;
                        dpx[i].a = r.a + dpx[i].a * inv;
                    }
                }
            }
            ctx->scratch_used = mark;
            cg_leave_paint(ctx, pushed);
            return res;
        }

        case FT_COLR_PAINTFORMAT_SOLID:
        case FT_COLR_PAINTFORMAT_LINEAR_GRADIENT:
        case FT_COLR_PAINTFORMAT_RADIAL_GRADIENT:
        case FT_COLR_PAINTFORMAT_SWEEP_GRADIENT: {
            size_t mark = ctx->scratch_used;
            CgStop_ *stop_buf = NULL;
            CgShader_ sh;
            if (paint.format != FT_COLR_PAINTFORMAT_SOLID) {
                size_t stop_off = 0u;
                uint32_t nstops = 0u;
                if (paint.format == FT_COLR_PAINTFORMAT_LINEAR_GRADIENT) {
                    nstops = paint.u.linear_gradient.colorline.color_stop_iterator.num_color_stops;
                } else if (paint.format == FT_COLR_PAINTFORMAT_RADIAL_GRADIENT) {
                    nstops = paint.u.radial_gradient.colorline.color_stop_iterator.num_color_stops;
                } else {
                    nstops = paint.u.sweep_gradient.colorline.color_stop_iterator.num_color_stops;
                }
                if (nstops > LNV_TEXT_MAX_COLOR_STOPS) {
                    cg_leave_paint(ctx, pushed);
                    return LNV_ERR_LIMIT_EXCEEDED;
                }
                if (nstops > 0u) {
                    res = cg_scratch_push(ctx, (size_t)nstops * sizeof(CgStop_), &stop_off);
                    if (res != LNV_OK) {
                        cg_leave_paint(ctx, pushed);
                        return res;
                    }
                    stop_buf = (CgStop_ *)(void *)(ctx->engine->color_scratch + stop_off);
                }
            }
            res = cg_init_shader(ctx, &paint, m, stop_buf, &sh);
            if (res == LNV_OK) {
                res = cg_charge_work(ctx, (uint64_t)surf_w * (uint64_t)surf_h);
            }
            if (res == LNV_OK) {
                CgSurface_ surf;
                surf.pixels = cg_scratch_rgba(ctx, surf_off);
                surf.width = surf_w;
                surf.height = surf_h;
                surf.left = surf_left;
                surf.top = surf_top;
                cg_fill_surface_shader(&surf, &sh);
            }
            ctx->scratch_used = mark;
            cg_leave_paint(ctx, pushed);
            return res;
        }

        default:
            cg_leave_paint(ctx, pushed);
            return LNV_ERR_INVALID_DATA;
    }

    cg_leave_paint(ctx, pushed);
    return LNV_OK;
}

/* Pack premultiplied float4 canvas into engine->raster_buf as RGBA8_PREMUL. */
static LnvResult cg_pack_output(LnvTextEngine *engine, const CgRgba_ *src, uint32_t w, uint32_t h, int32_t left,
                                int32_t top, bool uses_fg, LnvGlyphBitmap *out_bitmap)
{
    size_t npix = (size_t)w * (size_t)h;
    size_t out_bytes = 0u;
    size_t i;
    uint8_t *dst;
    LnvResult r;

    if (w == 0u || h == 0u) {
        out_bitmap->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
        out_bitmap->flags = uses_fg ? LNV_GLYPH_BITMAP_USES_FOREGROUND : 0u;
        return LNV_OK;
    }
    if (lnv_mul_overflow_size(npix, 4u, &out_bytes)) return LNV_ERR_OUT_OF_MEMORY;
    r = lnv_text_ensure_raster_buf_(engine, out_bytes);
    if (r != LNV_OK) return r;

    dst = engine->raster_buf;
    for (i = 0u; i < npix; ++i) {
        uint8_t a = cg_f2u8(src[i].a);
        uint8_t cr = cg_f2u8(src[i].r);
        uint8_t cg = cg_f2u8(src[i].g);
        uint8_t cb = cg_f2u8(src[i].b);
        /* Enforce premultiplied invariant (c <= a) after rounding. */
        if (cr > a) cr = a;
        if (cg > a) cg = a;
        if (cb > a) cb = a;
        dst[i * 4u + 0u] = cr;
        dst[i * 4u + 1u] = cg;
        dst[i * 4u + 2u] = cb;
        dst[i * 4u + 3u] = a;
    }

    out_bitmap->width = w;
    out_bitmap->height = h;
    out_bitmap->left = left;
    out_bitmap->top = top;
    out_bitmap->pitch = w * 4u;
    out_bitmap->pixels = dst;
    out_bitmap->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
    out_bitmap->flags = uses_fg ? LNV_GLYPH_BITMAP_USES_FOREGROUND : 0u;
    return LNV_OK;
}

/* ---- COLRv1 entry point ---------------------------------------------------------------------- */

static LnvResult cg_rasterize_colrv1(LnvTextEngine *engine, FT_Face ft_face, uint32_t glyph,
                                     const LnvGlyphRasterDesc *desc, const FT_Color *palette, uint32_t palette_entries,
                                     LnvGlyphBitmap *out_bitmap, bool *out_had_color)
{
    FT_OpaquePaint root;
    FT_ClipBox clip;
    CgCtx_ ctx;
    int32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
    uint32_t w, h;
    size_t root_off = 0u;
    size_t root_bytes = 0u;
    LnvResult res;

    *out_had_color = false;
    root.p = NULL;
    root.insert_root_transform = 0;
    if (!FT_Get_Color_Glyph_Paint(ft_face, (FT_UInt)glyph, FT_COLOR_INCLUDE_ROOT_TRANSFORM, &root)) {
        return LNV_OK;
    }
    *out_had_color = true;

    memset(&ctx, 0, sizeof(ctx));
    ctx.engine = engine;
    ctx.ft_face = ft_face;
    ctx.desc = desc;
    ctx.palette = palette;
    ctx.palette_entries = palette_entries;
    ctx.pixel_work_budget = LNV_TEXT_COLOR_PIXEL_BUDGET_MIN;
    ctx.glyph_stack[0] = glyph;
    ctx.glyph_depth = 1u;

    /* Determine canvas bounds: ClipBox if present, otherwise union of transformed PaintGlyph outlines. */
    if (FT_Get_Color_Glyph_ClipBox(ft_face, (FT_UInt)glyph, &clip)) {
        FT_Vector pts[4];
        int i;
        float fx0 = 1e30f, fy0 = 1e30f, fx1 = -1e30f, fy1 = -1e30f;
        pts[0] = clip.bottom_left;
        pts[1] = clip.top_left;
        pts[2] = clip.top_right;
        pts[3] = clip.bottom_right;
        for (i = 0; i < 4; ++i) {
            float x = (float)pts[i].x * (1.0f / 64.0f);
            float y = (float)pts[i].y * (1.0f / 64.0f);
            if (x < fx0) fx0 = x;
            if (x > fx1) fx1 = x;
            if (y < fy0) fy0 = y;
            if (y > fy1) fy1 = y;
        }
        if (!(fabsf(fx0) <= CG_MAX_BOUNDS_COORD) || !(fabsf(fx1) <= CG_MAX_BOUNDS_COORD) ||
            !(fabsf(fy0) <= CG_MAX_BOUNDS_COORD) || !(fabsf(fy1) <= CG_MAX_BOUNDS_COORD)) {
            cg_record_stats(&ctx);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        min_x = (int32_t)floorf(fx0);
        min_y = (int32_t)floorf(fy0);
        max_x = (int32_t)ceilf(fx1);
        max_y = (int32_t)ceilf(fy1);
    } else {
        CgBbox_ bb;
        memset(&bb, 0, sizeof(bb));
        res = cg_collect_bbox(&ctx, root, cg_affine_identity(), 0u, &bb);
        if (res != LNV_OK) {
            cg_record_stats(&ctx);
            return res;
        }
        if (!bb.valid) {
            cg_record_stats(&ctx);
            out_bitmap->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
            return LNV_OK;
        }
        min_x = (int32_t)floorf(bb.min_x);
        min_y = (int32_t)floorf(bb.min_y);
        max_x = (int32_t)ceilf(bb.max_x);
        max_y = (int32_t)ceilf(bb.max_y);
        /* Reset visit counter & stacks for the render pass. */
        ctx.paints_visited = 0u;
        ctx.paint_depth = 0u;
        ctx.glyph_depth = 1u;
        ctx.glyph_stack[0] = glyph;
    }

    if (max_x <= min_x || max_y <= min_y) {
        cg_record_stats(&ctx);
        out_bitmap->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
        return LNV_OK;
    }
    {
        uint32_t max_dim = cg_max_canvas_dim_for_size(desc->size_px);
        if ((int64_t)max_x - (int64_t)min_x > (int64_t)max_dim ||
            (int64_t)max_y - (int64_t)min_y > (int64_t)max_dim) {
            cg_record_stats(&ctx);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
    }
    w = (uint32_t)(max_x - min_x);
    h = (uint32_t)(max_y - min_y);
    ctx.pixel_work_budget = cg_budget_for_canvas(w, h);
    if (lnv_mul_overflow_size((size_t)w * (size_t)h, sizeof(CgRgba_), &root_bytes)) {
        cg_record_stats(&ctx);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    res = cg_charge_work(&ctx, (uint64_t)w * (uint64_t)h);
    if (res != LNV_OK) {
        cg_record_stats(&ctx);
        return res;
    }
    res = cg_scratch_push(&ctx, root_bytes, &root_off);
    if (res != LNV_OK) {
        cg_record_stats(&ctx);
        return res;
    }
    memset(engine->color_scratch + root_off, 0, root_bytes);

    res = cg_eval_paint(&ctx, root, cg_affine_identity(), 0u, root_off, w, h, min_x, max_y);
    cg_record_stats(&ctx);
    if (res != LNV_OK) return res;

    return cg_pack_output(engine, cg_scratch_rgba(&ctx, root_off), w, h, min_x, max_y, ctx.uses_foreground, out_bitmap);
}

/* ---- COLRv0 entry point ---------------------------------------------------------------------- */

static LnvResult cg_rasterize_colrv0(LnvTextEngine *engine, FT_Face ft_face, uint32_t glyph,
                                     const LnvGlyphRasterDesc *desc, const FT_Color *palette, uint32_t palette_entries,
                                     LnvGlyphBitmap *out_bitmap, bool *out_had_color)
{
    FT_LayerIterator it;
    FT_UInt layer_gid = 0u, layer_cid = 0u;
    CgCtx_ ctx;
    bool have_bbox = false;
    int32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
    uint32_t layer_count = 0u;
    uint32_t w, h;
    size_t root_off = 0u, root_bytes = 0u;
    LnvResult res;

    *out_had_color = false;
    memset(&it, 0, sizeof(it));
    if (!FT_Get_Color_Glyph_Layer(ft_face, (FT_UInt)glyph, &layer_gid, &layer_cid, &it)) {
        return LNV_OK;
    }
    *out_had_color = true;

    memset(&ctx, 0, sizeof(ctx));
    ctx.engine = engine;
    ctx.ft_face = ft_face;
    ctx.desc = desc;
    ctx.palette = palette;
    ctx.palette_entries = palette_entries;
    ctx.pixel_work_budget = LNV_TEXT_COLOR_PIXEL_BUDGET_MIN;

    /* Pass 1: compute union pixel bounding box across all layers. */
    do {
        CgRgba_ dummy;
        if (++layer_count > LNV_TEXT_MAX_COLOR_PAINTS) {
            cg_record_stats(&ctx);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
        res = cg_charge_work(&ctx, LNV_TEXT_COLOR_OUTLINE_WORK_BASE);
        if (res != LNV_OK) {
            cg_record_stats(&ctx);
            return res;
        }
        res = cg_lookup_color(&ctx, (uint16_t)layer_cid, 0x4000, &dummy);
        if (res != LNV_OK) {
            cg_record_stats(&ctx);
            return res;
        }
        if (FT_Load_Glyph(ft_face, layer_gid, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) == 0 &&
            ft_face->glyph->format == FT_GLYPH_FORMAT_OUTLINE &&
            FT_Render_Glyph(ft_face->glyph, FT_RENDER_MODE_NORMAL) == 0) {
            uint32_t bw = (uint32_t)ft_face->glyph->bitmap.width;
            uint32_t bh = (uint32_t)ft_face->glyph->bitmap.rows;
            if (bw > 0u && bh > 0u) {
                res = cg_charge_work(&ctx, (uint64_t)bw * (uint64_t)bh);
                if (res != LNV_OK) {
                    cg_record_stats(&ctx);
                    return res;
                }
                int32_t lx0 = (int32_t)ft_face->glyph->bitmap_left;
                int32_t ly1 = (int32_t)ft_face->glyph->bitmap_top;
                int32_t lx1 = lx0 + (int32_t)bw;
                int32_t ly0 = ly1 - (int32_t)bh;
                if (!have_bbox) {
                    have_bbox = true;
                    min_x = lx0;
                    min_y = ly0;
                    max_x = lx1;
                    max_y = ly1;
                } else {
                    if (lx0 < min_x) min_x = lx0;
                    if (ly0 < min_y) min_y = ly0;
                    if (lx1 > max_x) max_x = lx1;
                    if (ly1 > max_y) max_y = ly1;
                }
            }
        }
    } while (FT_Get_Color_Glyph_Layer(ft_face, (FT_UInt)glyph, &layer_gid, &layer_cid, &it));

    if (!have_bbox || max_x <= min_x || max_y <= min_y) {
        out_bitmap->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
        out_bitmap->flags = ctx.uses_foreground ? LNV_GLYPH_BITMAP_USES_FOREGROUND : 0u;
        return LNV_OK;
    }
    {
        uint32_t max_dim = cg_max_canvas_dim_for_size(desc->size_px);
        if ((int64_t)max_x - (int64_t)min_x > (int64_t)max_dim ||
            (int64_t)max_y - (int64_t)min_y > (int64_t)max_dim) {
            cg_record_stats(&ctx);
            return LNV_ERR_LIMIT_EXCEEDED;
        }
    }
    w = (uint32_t)(max_x - min_x);
    h = (uint32_t)(max_y - min_y);
    ctx.pixel_work_budget = cg_budget_for_canvas(w, h);
    if (lnv_mul_overflow_size((size_t)w * (size_t)h, sizeof(CgRgba_), &root_bytes)) {
        cg_record_stats(&ctx);
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    res = cg_charge_work(&ctx, (uint64_t)w * (uint64_t)h);
    if (res != LNV_OK) {
        cg_record_stats(&ctx);
        return res;
    }
    res = cg_scratch_push(&ctx, root_bytes, &root_off);
    if (res != LNV_OK) {
        cg_record_stats(&ctx);
        return res;
    }
    memset(engine->color_scratch + root_off, 0, root_bytes);

    /* Pass 2: render each layer and SRC_OVER composite onto the union canvas. */
    memset(&it, 0, sizeof(it));
    while (FT_Get_Color_Glyph_Layer(ft_face, (FT_UInt)glyph, &layer_gid, &layer_cid, &it)) {
        CgRgba_ col_val;
        const FT_Bitmap *bm;
        uint32_t bw, bh, y, x;
        int32_t ox, oy;
        CgRgba_ *dst_px = cg_scratch_rgba(&ctx, root_off);

        res = cg_charge_work(&ctx, LNV_TEXT_COLOR_OUTLINE_WORK_BASE);
        if (res != LNV_OK) {
            cg_record_stats(&ctx);
            return res;
        }
        res = cg_lookup_color(&ctx, (uint16_t)layer_cid, 0x4000, &col_val);
        if (res != LNV_OK) {
            cg_record_stats(&ctx);
            return res;
        }
        if (col_val.a <= 0.0f) continue;
        if (FT_Load_Glyph(ft_face, layer_gid, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0 ||
            ft_face->glyph->format != FT_GLYPH_FORMAT_OUTLINE ||
            FT_Render_Glyph(ft_face->glyph, FT_RENDER_MODE_NORMAL) != 0) {
            continue;
        }
        bm = &ft_face->glyph->bitmap;
        bw = (uint32_t)bm->width;
        bh = (uint32_t)bm->rows;
        if (bw == 0u || bh == 0u || bm->buffer == NULL) continue;
        res = cg_charge_work(&ctx, (uint64_t)bw * (uint64_t)bh);
        if (res != LNV_OK) {
            cg_record_stats(&ctx);
            return res;
        }
        ox = (int32_t)ft_face->glyph->bitmap_left - min_x;
        oy = max_y - (int32_t)ft_face->glyph->bitmap_top;

        for (y = 0u; y < bh; ++y) {
            int32_t dy = oy + (int32_t)y;
            int src_pitch = bm->pitch;
            int abs_pitch = src_pitch < 0 ? -src_pitch : src_pitch;
            uint32_t src_row = (src_pitch < 0) ? (bh - 1u - y) : y;
            const uint8_t *srow = bm->buffer + (size_t)src_row * (size_t)abs_pitch;
            if (dy < 0 || dy >= (int32_t)h) continue;
            for (x = 0u; x < bw; ++x) {
                int32_t dx = ox + (int32_t)x;
                uint8_t cov_u8;
                if (dx < 0 || dx >= (int32_t)w) continue;
                cov_u8 = (bm->pixel_mode == FT_PIXEL_MODE_GRAY)
                             ? srow[x]
                             : (((srow[x >> 3] & (0x80u >> (x & 7u))) != 0u) ? 255u : 0u);
                if (cov_u8 != 0u) {
                    cg_blend_src_over_cov(&dst_px[(size_t)dy * (size_t)w + (size_t)dx], col_val,
                                          (float)cov_u8 * (1.0f / 255.0f));
                }
            }
        }
    }

    cg_record_stats(&ctx);
    return cg_pack_output(engine, cg_scratch_rgba(&ctx, root_off), w, h, min_x, max_y, ctx.uses_foreground, out_bitmap);
}

/* ---- CBDT / sbix PNG bitmap color glyphs (via HarfBuzz sub-font + Lunivect::Image) ----------- */

#if defined(LNV_HAS_IMAGE)

static void cg_scale_rgba8_box_down(const uint8_t *src, uint32_t sw, uint32_t sh, uint8_t *dst, uint32_t dw,
                                    uint32_t dh)
{
    double sx_ratio = (double)sw / (double)dw;
    double sy_ratio = (double)sh / (double)dh;
    uint32_t dy, dx;

    for (dy = 0u; dy < dh; ++dy) {
        double fy0 = (double)dy * sy_ratio;
        double fy1 = (double)(dy + 1u) * sy_ratio;
        uint32_t iy0 = (uint32_t)floor(fy0);
        uint32_t iy1 = (uint32_t)ceil(fy1);
        if (iy1 > sh) iy1 = sh;
        for (dx = 0u; dx < dw; ++dx) {
            double fx0 = (double)dx * sx_ratio;
            double fx1 = (double)(dx + 1u) * sx_ratio;
            uint32_t ix0 = (uint32_t)floor(fx0);
            uint32_t ix1 = (uint32_t)ceil(fx1);
            double acc[4] = {0.0, 0.0, 0.0, 0.0};
            double wsum = 0.0;
            uint32_t sy, sx;
            if (ix1 > sw) ix1 = sw;
            for (sy = iy0; sy < iy1; ++sy) {
                double wy = ((double)(sy + 1u) < fy1 ? (double)(sy + 1u) : fy1) - ((double)sy > fy0 ? (double)sy : fy0);
                const uint8_t *srow = src + (size_t)sy * (size_t)sw * 4u;
                if (wy <= 0.0) continue;
                for (sx = ix0; sx < ix1; ++sx) {
                    double wx =
                        ((double)(sx + 1u) < fx1 ? (double)(sx + 1u) : fx1) - ((double)sx > fx0 ? (double)sx : fx0);
                    double w;
                    if (wx <= 0.0) continue;
                    w = wx * wy;
                    acc[0] += (double)srow[sx * 4u + 0u] * w;
                    acc[1] += (double)srow[sx * 4u + 1u] * w;
                    acc[2] += (double)srow[sx * 4u + 2u] * w;
                    acc[3] += (double)srow[sx * 4u + 3u] * w;
                    wsum += w;
                }
            }
            {
                uint8_t *d = dst + ((size_t)dy * (size_t)dw + (size_t)dx) * 4u;
                if (wsum > 0.0) {
                    uint8_t a = (uint8_t)llround(acc[3] / wsum);
                    uint8_t r = (uint8_t)llround(acc[0] / wsum);
                    uint8_t g = (uint8_t)llround(acc[1] / wsum);
                    uint8_t b = (uint8_t)llround(acc[2] / wsum);
                    if (r > a) r = a;
                    if (g > a) g = a;
                    if (b > a) b = a;
                    d[0] = r;
                    d[1] = g;
                    d[2] = b;
                    d[3] = a;
                } else {
                    d[0] = d[1] = d[2] = d[3] = 0u;
                }
            }
        }
    }
}

static void cg_scale_rgba8_bilinear(const uint8_t *src, uint32_t sw, uint32_t sh, uint8_t *dst, uint32_t dw,
                                    uint32_t dh)
{
    double sx_ratio = (double)sw / (double)dw;
    double sy_ratio = (double)sh / (double)dh;
    uint32_t dy, dx;

    for (dy = 0u; dy < dh; ++dy) {
        double fy = ((double)dy + 0.5) * sy_ratio - 0.5;
        int32_t iy0 = (int32_t)floor(fy);
        int32_t iy1 = iy0 + 1;
        double wy = fy - (double)iy0;
        if (iy0 < 0) {
            iy0 = 0;
            wy = 0.0;
        }
        if (iy1 >= (int32_t)sh) iy1 = (int32_t)sh - 1;
        if (iy0 >= (int32_t)sh) iy0 = (int32_t)sh - 1;
        for (dx = 0u; dx < dw; ++dx) {
            double fx = ((double)dx + 0.5) * sx_ratio - 0.5;
            int32_t ix0 = (int32_t)floor(fx);
            int32_t ix1 = ix0 + 1;
            double wx = fx - (double)ix0;
            const uint8_t *p00, *p10, *p01, *p11;
            uint8_t *d = dst + ((size_t)dy * (size_t)dw + (size_t)dx) * 4u;
            uint32_t c;
            if (ix0 < 0) {
                ix0 = 0;
                wx = 0.0;
            }
            if (ix1 >= (int32_t)sw) ix1 = (int32_t)sw - 1;
            if (ix0 >= (int32_t)sw) ix0 = (int32_t)sw - 1;
            p00 = src + ((size_t)iy0 * (size_t)sw + (size_t)ix0) * 4u;
            p10 = src + ((size_t)iy0 * (size_t)sw + (size_t)ix1) * 4u;
            p01 = src + ((size_t)iy1 * (size_t)sw + (size_t)ix0) * 4u;
            p11 = src + ((size_t)iy1 * (size_t)sw + (size_t)ix1) * 4u;
            for (c = 0u; c < 4u; ++c) {
                double top = (double)p00[c] * (1.0 - wx) + (double)p10[c] * wx;
                double bot = (double)p01[c] * (1.0 - wx) + (double)p11[c] * wx;
                int v = (int)llround(top * (1.0 - wy) + bot * wy);
                if (v < 0) v = 0;
                if (v > 255) v = 255;
                d[c] = (uint8_t)v;
            }
            if (d[0] > d[3]) d[0] = d[3];
            if (d[1] > d[3]) d[1] = d[3];
            if (d[2] > d[3]) d[2] = d[3];
        }
    }
}

static LnvResult cg_rasterize_bitmap_png(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph,
                                         const LnvGlyphRasterDesc *desc, LnvGlyphBitmap *out_bitmap,
                                         bool *out_had_color)
{
    hb_font_t *sub = NULL;
    hb_blob_t *png_blob = NULL;
    const char *png_data = NULL;
    unsigned int png_len = 0u;
    unsigned int req_ppem;
    int scale_26_6;
    LnvImageDecodeDesc idec;
    LnvImage img;
    LnvResult res;
    hb_glyph_extents_t ext;
    uint32_t dw, dh;
    int32_t left = 0, top = 0;
    size_t out_bytes = 0u;

    *out_had_color = false;
    if (!face->has_bitmap_color) return LNV_OK;

    /* Create a sub-font on the owner thread; never mutate the shared immutable face->hb_font. */
    sub = hb_font_create_sub_font(face->hb_font);
    if (sub == NULL) return LNV_ERR_OUT_OF_MEMORY;

    req_ppem = (unsigned int)ceilf(desc->size_px);
    if (req_ppem < 1u) req_ppem = 1u;
    scale_26_6 = (int)lroundf(desc->size_px * 64.0f);
    if (scale_26_6 < 64) scale_26_6 = 64;
    hb_font_set_ppem(sub, req_ppem, req_ppem);
    hb_font_set_scale(sub, scale_26_6, scale_26_6);

    png_blob = hb_ot_color_glyph_reference_png(sub, (hb_codepoint_t)glyph);
    png_data = hb_blob_get_data(png_blob, &png_len);
    if (png_data == NULL || png_len == 0u) {
        hb_blob_destroy(png_blob);
        hb_font_destroy(sub);
        return LNV_OK;
    }
    *out_had_color = true;

    idec = lnv_image_decode_desc_default();
    idec.alpha = LNV_IMAGE_ALPHA_PREMULTIPLIED;
    idec.limits.max_width = LNV_TEXT_MAX_BITMAP_STRIKE_PX;
    idec.limits.max_height = LNV_TEXT_MAX_BITMAP_STRIKE_PX;
    idec.limits.max_pixels = (uint64_t)LNV_TEXT_MAX_BITMAP_STRIKE_PX * (uint64_t)LNV_TEXT_MAX_BITMAP_STRIKE_PX;
    memset(&img, 0, sizeof(img));

    res = lnv_image_decode_png_(engine->ctx, "lnv_text_rasterize_glyph", png_data, (size_t)png_len, &idec, &img);
    hb_blob_destroy(png_blob);
    if (res != LNV_OK) {
        hb_font_destroy(sub);
        if (res == LNV_ERR_LIMIT_EXCEEDED || res == LNV_ERR_OUT_OF_MEMORY) return res;
        return LNV_ERR_INVALID_DATA;
    }
    if (img.width == 0u || img.height == 0u || img.pixels == NULL) {
        lnv_image_free(&img);
        hb_font_destroy(sub);
        return LNV_ERR_INVALID_DATA;
    }

    memset(&ext, 0, sizeof(ext));
    if (hb_font_get_glyph_extents(sub, (hb_codepoint_t)glyph, &ext) && ext.width > 0 && ext.height < 0) {
        long lw = lroundf((float)ext.width / 64.0f);
        long lh = lroundf((float)(-ext.height) / 64.0f);
        dw = lw > 0 ? (uint32_t)lw : 1u;
        dh = lh > 0 ? (uint32_t)lh : 1u;
        left = (int32_t)lroundf((float)ext.x_bearing / 64.0f);
        top = (int32_t)lroundf((float)ext.y_bearing / 64.0f);
    } else {
        uint32_t max_dim = img.width > img.height ? img.width : img.height;
        float sc = desc->size_px / (float)max_dim;
        long lw = lroundf((float)img.width * sc);
        long lh = lroundf((float)img.height * sc);
        dw = lw > 0 ? (uint32_t)lw : 1u;
        dh = lh > 0 ? (uint32_t)lh : 1u;
        left = 0;
        top = (int32_t)dh;
    }
    hb_font_destroy(sub);

    if (dw > LNV_TEXT_MAX_BITMAP_STRIKE_PX || dh > LNV_TEXT_MAX_BITMAP_STRIKE_PX ||
        lnv_mul_overflow_size((size_t)dw * (size_t)dh, 4u, &out_bytes) ||
        out_bytes > LNV_TEXT_MAX_COLOR_SCRATCH_BYTES) {
        lnv_image_free(&img);
        return LNV_ERR_LIMIT_EXCEEDED;
    }

    res = lnv_text_ensure_raster_buf_(engine, out_bytes);
    if (res != LNV_OK) {
        lnv_image_free(&img);
        return res;
    }

    if (dw == img.width && dh == img.height) {
        memcpy(engine->raster_buf, img.pixels, out_bytes);
    } else if (dw <= img.width && dh <= img.height) {
        cg_scale_rgba8_box_down(img.pixels, img.width, img.height, engine->raster_buf, dw, dh);
    } else {
        cg_scale_rgba8_bilinear(img.pixels, img.width, img.height, engine->raster_buf, dw, dh);
    }

    lnv_image_free(&img);
    out_bitmap->width = dw;
    out_bitmap->height = dh;
    out_bitmap->left = left;
    out_bitmap->top = top;
    out_bitmap->pitch = dw * 4u;
    out_bitmap->pixels = engine->raster_buf;
    out_bitmap->format = LNV_GLYPH_BITMAP_RGBA8_PREMUL;
    out_bitmap->flags = 0u;
    return LNV_OK;
}

#endif /* LNV_HAS_IMAGE */

/* ---- Top-level COLOR dispatcher (COLRv1 -> COLRv0 -> CBDT/sbix -> fallback to GRAY) ---------- */

LnvResult lnv_text_rasterize_color_(LnvTextEngine *engine, const LnvFontFace *face, uint32_t glyph,
                                    const LnvGlyphRasterDesc *desc, LnvGlyphBitmap *out_bitmap, bool *out_had_color)
{
    LnvResult res = LNV_OK;
    *out_had_color = false;

    if (face->has_colr) {
        void *ft_ptr = NULL;
        FT_Face ft_face;
        FT_F26Dot6 char_size;
        FT_Palette_Data pal_data;
        FT_Color *palette = NULL;
        uint32_t pal_entries = 0u;
        FT_UShort pal_idx = 0u;
        bool had_slant = false;

        res = lnv_text_acquire_ft_face_(engine, face, &ft_ptr);
        if (res != LNV_OK) return res;
        ft_face = (FT_Face)ft_ptr;

        char_size = (FT_F26Dot6)lroundf(desc->size_px * 64.0f);
        if (char_size < 64) char_size = 64;
        if (FT_Set_Char_Size(ft_face, 0, char_size, 72u, 72u) != 0) {
            return LNV_ERR_INVALID_DATA;
        }

        memset(&pal_data, 0, sizeof(pal_data));
        if (FT_Palette_Data_Get(ft_face, &pal_data) == 0 && pal_data.num_palettes > 0u) {
            pal_idx = (desc->palette < (uint32_t)pal_data.num_palettes) ? (FT_UShort)desc->palette : 0u;
            if (FT_Palette_Select(ft_face, pal_idx, &palette) == 0) {
                pal_entries = (uint32_t)pal_data.num_palette_entries;
            } else {
                palette = NULL;
            }
        }

        /* Synthetic italic shears the entire COLR paint tree; synthetic bold is ignored on color. */
        if ((desc->synthesis & LNV_FONT_SYNTHETIC_ITALIC) != 0u) {
            FT_Matrix slant;
            slant.xx = 0x10000L;
            slant.xy = 13930L; /* tan(12 deg) in 16.16 */
            slant.yx = 0L;
            slant.yy = 0x10000L;
            FT_Set_Transform(ft_face, &slant, NULL);
            had_slant = true;
        } else {
            FT_Set_Transform(ft_face, NULL, NULL);
        }

        /* 1. Try COLRv1 first. */
        res = cg_rasterize_colrv1(engine, ft_face, glyph, desc, palette, pal_entries, out_bitmap, out_had_color);
        if (res == LNV_OK && !(*out_had_color)) {
            /* 2. Try COLRv0 layers. */
            res = cg_rasterize_colrv0(engine, ft_face, glyph, desc, palette, pal_entries, out_bitmap, out_had_color);
        }

        if (had_slant) {
            FT_Set_Transform(ft_face, NULL, NULL);
        }
        cg_scratch_trim(engine);
        if (res != LNV_OK || *out_had_color) {
            return res;
        }
    }

    /* 3. Try CBDT/sbix bitmap color PNG (when Lunivect::Image is enabled). */
#if defined(LNV_HAS_IMAGE)
    if (face->has_bitmap_color) {
        res = cg_rasterize_bitmap_png(engine, face, glyph, desc, out_bitmap, out_had_color);
        cg_scratch_trim(engine);
        if (res != LNV_OK || *out_had_color) {
            return res;
        }
    }
#endif

#if defined(LNV_TEXT_NATIVE_GLYPHS_)
    /* Apple Color Emoji on iOS has pictures that only the system reads (KI-2260). */
    if (face->has_bitmap_color) {
        res = lnv_text_plat_glyph_picture_(engine, face, glyph, desc->size_px, out_bitmap, out_had_color);
        if (res != LNV_OK || *out_had_color) return res;
    }
#endif

    /* 4. No color data for this glyph: caller falls back to GRAY. */
    return LNV_OK;
}

#if defined(__clang__)
#  pragma STDC FP_CONTRACT DEFAULT
#endif
