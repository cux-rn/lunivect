/*
 * Lunivect Render2D - layer filter chains (RFC-0029 §3.2, T6-FX-03).
 * SPDX-License-Identifier: MIT
 *
 * push_layer resolves the chain once: lengths become pixels and, walking backwards from the visible
 * clip, every step learns which part of its result is needed. The layer is recorded over exactly the
 * area that can contribute, also outside the clip. pop then appends one render pass per GPU step
 * behind the layer's own pass; the last one is composited like an ordinary layer.
 *
 * Boxes are in pixels of the main canvas, so they may be negative (content left of or above it).
 */
#include "render2d_internal.h"

#define R2D_EFFECT_MAX_PASSES 4u
#define R2D_EFFECT_MAX_REACH 1024.0f       /* pixels of outset: 256 DIP at four times the size */

#if LNV_RENDER2D_HAS_FILTERS
#  include "shaders/generated/render2d_backdrop.h"
#  include "shaders/generated/render2d_glass.h"
#  include "shaders/generated/render2d_filter.h"
#endif

/* The code of an effect for this device, or NULL. */
static const LnvGpuShaderDesc *r2d_flt_effect_code(const LnvFilterEffect *e, LnvGpuShaderFormat format)
{
    uint32_t i;
    for (i = 0u; i < e->fragment_count; ++i) {
        if (e->fragment[i].format == format && e->fragment[i].code != NULL) return &e->fragment[i];
    }
    return NULL;
}

static LnvResult r2d_flt_check_custom(LnvRender2D *r, const LnvFilterCustom *f, const char **out_why)
{
    LnvGpuTextureDesc td;
    LnvResult res;
    bool ok = isfinite(f->outset) && f->outset >= 0.0f && f->outset <= LNV_FILTER_CUSTOM_MAX_OUTSET && isfinite(f->blur) &&
              f->blur >= 0.0f && (f->flags & ~(LNV_FILTER_CUSTOM_WHOLE | LNV_FILTER_CUSTOM_CLAMP)) == 0u;
    uint32_t k;
    for (k = 0u; k < 16u; ++k) ok = ok && isfinite(f->params[k]);
    if (!ok) {
        *out_why = "invalid parameters: outset is 0..256, blur >= 0, and all numbers are finite";
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (f->effect == NULL || f->effect->size < (uint32_t)sizeof(LnvFilterEffect) || f->effect->fragment == NULL ||
        f->effect->fragment_count == 0u || f->effect->passes < 1u || f->effect->passes > R2D_EFFECT_MAX_PASSES) {
        *out_why = "no effect, or one without shaders or with passes other than 1..4";
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (f->texture.id != 0u && f->blur > 0.0f) {
        *out_why = "a texture and a blur at the same time";
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (r == NULL) return LNV_OK;
    if (r2d_flt_effect_code(f->effect, r->caps.shader_format) == NULL) {
        *out_why = "the effect has no shader in this device's format";
        return LNV_ERR_UNSUPPORTED;
    }
    if (f->texture.id == 0u) return LNV_OK;
    res = lnv_gpu_texture_desc(r->device, f->texture, &td);
    if (res != LNV_OK) {
        *out_why = "invalid or stale texture";
        return res;
    }
    if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u ||
        (lnv_gpu_device_format_features(r->device, td.format) & LNV_GPU_FORMAT_FEATURE_FILTERABLE) == 0u) {
        *out_why = "the texture is not 2D, SAMPLED and of a format that can be filtered";
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_OK;
}

LnvResult lnv_r2d_filter_check_(LnvRender2D *r, const LnvFilterOp *ops, uint32_t count, uint32_t *out_index,
                                const char **out_why)
{
    uint32_t i, k;
    *out_index = 0u;
    *out_why = NULL;
    if (count > LNV_CANVAS_MAX_LAYER_FILTERS) return LNV_ERR_LIMIT_EXCEEDED;
    if (count > 0u && ops == NULL) return LNV_ERR_INVALID_ARGUMENT;
    for (i = 0u; i < count; ++i) {
        const LnvFilterOp *op = &ops[i];
        *out_index = i;
        bool ok = op->flags == 0u;
        switch (op->kind) {
        case LNV_FILTER_NONE:
            break;
        case LNV_FILTER_GAUSSIAN_BLUR:
            ok = ok && isfinite(op->u.blur.sigma_x) && op->u.blur.sigma_x >= 0.0f && isfinite(op->u.blur.sigma_y) &&
                 op->u.blur.sigma_y >= 0.0f && op->u.blur.tile_mode <= LNV_FILTER_TILE_REPEAT;
            break;
        case LNV_FILTER_DROP_SHADOW:
        case LNV_FILTER_INNER_SHADOW:
            ok = ok && isfinite(op->u.shadow.offset.x) && isfinite(op->u.shadow.offset.y) &&
                 isfinite(op->u.shadow.sigma) && op->u.shadow.sigma >= 0.0f && isfinite(op->u.shadow.spread) &&
                 isfinite(op->u.shadow.intensity) && op->u.shadow.intensity >= 0.0f &&
                 (op->u.shadow.flags & ~(op->kind == LNV_FILTER_DROP_SHADOW ? LNV_FILTER_SHADOW_ONLY : 0u)) == 0u;
            break;
        case LNV_FILTER_COLOR_MATRIX:
            for (k = 0u; k < 20u; ++k) ok = ok && isfinite(op->u.matrix.m[k]);
            break;
        case LNV_FILTER_MORPHOLOGY:
            ok = ok && isfinite(op->u.morphology.radius_x) && isfinite(op->u.morphology.radius_y) &&
                 !(op->u.morphology.radius_x < 0.0f && op->u.morphology.radius_y > 0.0f) &&
                 !(op->u.morphology.radius_x > 0.0f && op->u.morphology.radius_y < 0.0f);
            break;
        case LNV_FILTER_COLOR_LUT:
            ok = ok && isfinite(op->u.lut.amount) && op->u.lut.mode <= LNV_FILTER_LUT_CUBE;
            if (ok) {
                LnvGpuTextureDesc td;
                LnvResult res;
                if (op->u.lut.texture.id == 0u) {
                    *out_why = "null look-up texture";
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                if (r == NULL) break;
                res = lnv_gpu_texture_desc(r->device, op->u.lut.texture, &td);
                if (res != LNV_OK) {
                    *out_why = "invalid or stale look-up texture";
                    return res;
                }
                if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u ||
                    td.width < 2u ||
                    (op->u.lut.mode == LNV_FILTER_LUT_CUBE
                         ? td.height < 2u || td.height > 65u || td.width != td.height * td.height
                         : td.height != 1u)) {
                    *out_why = "a look-up texture is 2D, SAMPLED and W x 1, or N*N x N with N <= 65 for a cube";
                    return LNV_ERR_INVALID_ARGUMENT;
                }
                if (td.format == LNV_GPU_FORMAT_RGBA8_UNORM_SRGB || td.format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB ||
                    (lnv_gpu_device_format_features(r->device, td.format) & LNV_GPU_FORMAT_FEATURE_FILTERABLE) == 0u) {
                    *out_why = "a look-up texture needs a format that can be filtered and is not _SRGB";
                    return LNV_ERR_INVALID_ARGUMENT;
                }
            }
            break;
        case LNV_FILTER_OUTLINE:
            ok = ok && isfinite(op->u.outline.outer) && op->u.outline.outer >= 0.0f && isfinite(op->u.outline.inner) &&
                 op->u.outline.inner >= 0.0f && (op->u.outline.flags & ~LNV_FILTER_OUTLINE_ONLY) == 0u;
            break;
        case LNV_FILTER_FADE:
            ok = ok && isfinite(op->u.fade.from.x) && isfinite(op->u.fade.from.y) && isfinite(op->u.fade.to.x) &&
                 isfinite(op->u.fade.to.y) && isfinite(op->u.fade.from_opacity) && isfinite(op->u.fade.to_opacity);
            break;
        case LNV_FILTER_NOISE:
            ok = ok && isfinite(op->u.noise.amount) && isfinite(op->u.noise.size) && op->u.noise.size >= 0.0f &&
                 (op->u.noise.flags & ~LNV_FILTER_NOISE_COLOR) == 0u;
            break;
        case LNV_FILTER_BLOOM:
            ok = ok && isfinite(op->u.bloom.radius) && op->u.bloom.radius >= 0.0f && isfinite(op->u.bloom.intensity) &&
                 op->u.bloom.intensity >= 0.0f && isfinite(op->u.bloom.threshold) && isfinite(op->u.bloom.soft_knee) &&
                 (op->u.bloom.flags & ~LNV_FILTER_BLOOM_ONLY) == 0u;
            break;
        case LNV_FILTER_CUSTOM: {
            LnvResult res = r2d_flt_check_custom(r, &op->u.custom, out_why);
            if (res != LNV_OK) return res;
            break;
        }
        default:
            ok = false;
            break;
        }
        if (!ok) {
            *out_why = "invalid parameters";
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    return LNV_OK;
}

LnvResult lnv_r2d_filter_validate_(LnvRender2D *r, const LnvFilterOp *ops, uint32_t count, const char *fn)
{
    uint32_t i;
    const char *why;
    LnvResult res = lnv_r2d_filter_check_(r, ops, count, &i, &why);
    if (res == LNV_OK) return LNV_OK;
    if (why != NULL) {
        return lnv_r2d_fail_(r, res, "%s: filter %u (kind %u): %s", fn, (unsigned)i, (unsigned)ops[i].kind, why);
    }
    if (res == LNV_ERR_LIMIT_EXCEEDED) {
        return lnv_r2d_fail_(r, res, "%s: filter_count %u exceeds %u", fn, (unsigned)count,
                             (unsigned)LNV_CANVAS_MAX_LAYER_FILTERS);
    }
    return lnv_r2d_fail_(r, res, "%s: filters is NULL", fn);
}

#if LNV_RENDER2D_HAS_FILTERS

#  define R2D_MIN_SIGMA 0.05f        /* below this a Gaussian changes no 8-bit value */
#  define R2D_BLUR_MAX_TEXELS 5.0f   /* larger sigmas are blurred on a coarser grid */
#  define R2D_BLUR_MAX_RADIUS 15     /* 3 sigma, in texels */
#  define R2D_MORPH_STEP 16.0f       /* radius of one dilation or erosion pass */

/* ---- Boxes -------------------------------------------------------------------------------------- */

static bool r2d_flt_box_empty(LnvR2dBox_ b) { return b.x1 <= b.x0 || b.y1 <= b.y0; }

static LnvR2dBox_ r2d_flt_box_intersect(LnvR2dBox_ a, LnvR2dBox_ b)
{
    if (b.x0 > a.x0) a.x0 = b.x0;
    if (b.y0 > a.y0) a.y0 = b.y0;
    if (b.x1 < a.x1) a.x1 = b.x1;
    if (b.y1 < a.y1) a.y1 = b.y1;
    return a;
}

static LnvR2dBox_ r2d_flt_box_union(LnvR2dBox_ a, LnvR2dBox_ b)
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
 * than 1000 pixels, and a chain has at most LNV_CANVAS_MAX_LAYER_FILTERS steps. */
static LnvR2dBox_ r2d_flt_box_grow(LnvR2dBox_ b, int32_t x, int32_t y)
{
    b.x0 -= x;
    b.y0 -= y;
    b.x1 += x;
    b.y1 += y;
    return b;
}

static LnvR2dBox_ r2d_flt_box_shift(LnvR2dBox_ b, float dx, float dy)
{
    b.x0 += (int32_t)floorf(dx);
    b.y0 += (int32_t)floorf(dy);
    b.x1 += (int32_t)ceilf(dx);
    b.y1 += (int32_t)ceilf(dy);
    return b;
}

static int32_t r2d_flt_floor_div(int32_t v, int32_t n) { return v >= 0 ? v / n : -((-v + n - 1) / n); }

/* The cells of an nx x ny grid that touch `b`. */
static LnvR2dBox_ r2d_flt_box_reduce(LnvR2dBox_ b, int32_t nx, int32_t ny)
{
    b.x0 = r2d_flt_floor_div(b.x0, nx);
    b.y0 = r2d_flt_floor_div(b.y0, ny);
    b.x1 = -r2d_flt_floor_div(-b.x1, nx);
    b.y1 = -r2d_flt_floor_div(-b.y1, ny);
    return b;
}

/* Shrink a range to `m` around its middle, moved so that it holds as much of [keep0, keep1) as it can. */
static void r2d_flt_range_fit(int32_t *v0, int32_t *v1, int32_t keep0, int32_t keep1, int32_t m)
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
static LnvR2dBox_ r2d_flt_box_fit(LnvR2dBox_ b, LnvR2dBox_ keep, uint32_t max_dim)
{
    r2d_flt_range_fit(&b.x0, &b.x1, keep.x0, keep.x1, (int32_t)max_dim);
    r2d_flt_range_fit(&b.y0, &b.y1, keep.y0, keep.y1, (int32_t)max_dim);
    return b;
}

/* ---- Resolving a chain --------------------------------------------------------------------------- */

/* NaN (from a transform that overflows) becomes `lo`. */
static float r2d_flt_clamp(float v, float lo, float hi) { return v > lo ? (v < hi ? v : hi) : lo; }

/* Half extents along the pixel axes of an ellipse (rx, ry) under the linear part of `m`: exact for
 * axis-aligned transforms and quarter turns, and for circles under any rotation. */
static void r2d_flt_scale_radii(const LnvMat3 *m, float rx, float ry, float max, float *out_x, float *out_y)
{
    float ax = m->m[0] * rx, cx = m->m[3] * ry, by = m->m[1] * rx, dy = m->m[4] * ry;
    *out_x = r2d_flt_clamp(sqrtf(ax * ax + cx * cx), 0.0f, max);
    *out_y = r2d_flt_clamp(sqrtf(by * by + dy * dy), 0.0f, max);
}

static void r2d_flt_scale_sigma(const LnvMat3 *m, float sx, float sy, LnvR2dFilterStep_ *s)
{
    r2d_flt_scale_radii(m, sx, sy, LNV_FILTER_MAX_SIGMA_PX, &s->sigma_x, &s->sigma_y);
    if (s->sigma_x < R2D_MIN_SIGMA) s->sigma_x = 0.0f;
    if (s->sigma_y < R2D_MIN_SIGMA) s->sigma_y = 0.0f;
}

/* How far a Gaussian reaches, in pixels. */
static int32_t r2d_flt_blur_reach(float sigma) { return sigma > 0.0f ? (int32_t)ceilf(3.0f * sigma) + 1 : 0; }

static bool r2d_flt_is_identity_matrix(const float m[20])
{
    uint32_t row, col;
    for (row = 0u; row < 4u; ++row) {
        for (col = 0u; col < 5u; ++col) {
            if (m[row * 5u + col] != (row == col ? 1.0f : 0.0f)) return false;
        }
    }
    return true;
}

/* A colour as a filter target stores it: premultiplied, linear light if the target is linear. */
static void r2d_flt_stored_color(LnvColor8 c, bool linear, float intensity, float out[4])
{
    float rgb[3];
    uint32_t i;
    rgb[0] = (float)c.r / 255.0f;
    rgb[1] = (float)c.g / 255.0f;
    rgb[2] = (float)c.b / 255.0f;
    out[3] = (float)c.a / 255.0f;
    for (i = 0u; i < 3u; ++i) out[i] = (linear ? lnv_srgb_to_linear(rgb[i]) : rgb[i]) * out[3] * intensity;
}

/* t = canvas pixel . (dx, dy) + t0 is 0 at `from` and 1 at `to`, measured before the transform. */
static void r2d_flt_resolve_fade(const LnvFilterFade *f, const LnvMat3 *phys, LnvR2dFilterStep_ *s)
{
    float x = f->to.x - f->from.x, y = f->to.y - f->from.y, len2 = x * x + y * y;
    float det = phys->m[0] * phys->m[4] - phys->m[3] * phys->m[1];
    s->p.fade.from = r2d_flt_clamp(f->from_opacity, 0.0f, 1.0f);
    s->p.fade.to = r2d_flt_clamp(f->to_opacity, 0.0f, 1.0f);
    s->p.fade.t0 = 1.0f;
    if (len2 > 0.0f && det != 0.0f) {
        float dx, dy, t0;
        x /= len2;
        y /= len2;
        dx = (x * phys->m[4] - y * phys->m[1]) / det;
        dy = (y * phys->m[0] - x * phys->m[3]) / det;
        t0 = -(dx * phys->m[6] + dy * phys->m[7]) - (x * f->from.x + y * f->from.y);
        if (isfinite(dx) && isfinite(dy) && isfinite(t0)) {
            s->p.fade.dx = dx;
            s->p.fade.dy = dy;
            s->p.fade.t0 = t0;
        }
    }
}

/*
 * The light of a bloom is the mean of `levels` blurs, each about twice as wide as the one before. The last one comes in
 * with the weight `top`, so that nothing jumps while the radius grows. Level k, halved k times and enlarged again, is
 * exactly 0 beyond 6 (2^k - 1) pixels and close to a Gaussian of sigma^2 = 1.5 (4^k - 1). A radius of R pixels has
 * log2(1 + R / 2) levels: the widest is then seen about R pixels away.
 */
static void r2d_flt_resolve_bloom(const LnvFilterBloom *b, const LnvMat3 *m, float scale, bool linear, LnvR2dFilterStep_ *s)
{
    /* Half a step of an 8-bit target; the steps of an sRGB target near black are 13 times as fine in linear light. */
    const float seen = linear ? 1.0f / 8192.0f : 1.0f / 512.0f;
    float levels = log2f(1.0f + 0.5f * r2d_flt_clamp(b->radius * scale, 0.0f, LNV_FILTER_MAX_SIGMA_PX)), most;
    uint32_t n = (uint32_t)ceilf(levels), k;
    if (n > LNV_R2D_BLOOM_LEVELS) n = LNV_R2D_BLOOM_LEVELS;
    r2d_flt_stored_color(b->tint, linear, r2d_flt_clamp(b->intensity, 0.0f, 1000.0f), s->color);
    most = s->color[0] > s->color[1] ? s->color[0] : s->color[1];
    if (s->color[2] > most) most = s->color[2];
    if (!(most > 0.0f)) n = 0u;
    s->mode = b->flags;
    s->p.bloom.levels = n;
    if (n == 0u) return;
    s->p.bloom.top = r2d_flt_clamp(levels - (float)(n - 1u), 0.0f, 1.0f);
    s->p.bloom.threshold = r2d_flt_clamp(b->threshold, 0.0f, 1.0f);
    s->p.bloom.knee = s->p.bloom.threshold * r2d_flt_clamp(b->soft_knee, 0.0f, 1.0f);
    /* How far away beside a large bright area each level can still be seen (the tail of the Gaussian). */
    for (k = 1u; k <= n; ++k) {
        float cells = (float)(1u << k), share = k == n ? s->p.bloom.top : 1.0f;
        float bright = most * share * (float)n / (n > 1u ? (float)(n - 1u) + s->p.bloom.top : 1.0f) / seen;
        float end = 6.0f * (cells - 1.0f), tail;
        if (bright <= 1.0f) continue;
        tail = sqrtf(3.0f * (cells * cells - 1.0f) * logf(bright));
        if (tail < end) end = tail;
        if ((int32_t)ceilf(end) > s->p.bloom.reach) s->p.bloom.reach = (int32_t)ceilf(end);
    }
    s->p.bloom.grid_x = (int32_t)floorf(r2d_flt_clamp(m->m[6], -(float)LNV_R2D_BOX_LIMIT, (float)LNV_R2D_BOX_LIMIT) + 0.5f);
    s->p.bloom.grid_y = (int32_t)floorf(r2d_flt_clamp(m->m[7], -(float)LNV_R2D_BOX_LIMIT, (float)LNV_R2D_BOX_LIMIT) + 0.5f);
}

/* Fill `s` from `op`; false = the step changes nothing and is dropped. */
static bool r2d_flt_resolve_step(const LnvRender2D *r, const LnvFilterOp *op, const LnvMat3 *phys, bool linear,
                                 LnvR2dFilterStep_ *s)
{
    float scale = sqrtf(fabsf(phys->m[0] * phys->m[4] - phys->m[3] * phys->m[1]));   /* of lengths, on average */
    memset(s, 0, sizeof(*s));
    s->kind = op->kind;
    switch (op->kind) {
    case LNV_FILTER_GAUSSIAN_BLUR:
        r2d_flt_scale_sigma(phys, op->u.blur.sigma_x, op->u.blur.sigma_y, s);
        s->mode = op->u.blur.tile_mode;
        return s->sigma_x > 0.0f || s->sigma_y > 0.0f;
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW: {
        const LnvFilterShadow *sh = &op->u.shadow;
        const float limit = (float)LNV_R2D_BOX_LIMIT;
        r2d_flt_stored_color(sh->color, linear, r2d_flt_clamp(sh->intensity, 0.0f, 1000.0f), s->color);   /* a half float holds 65504 */
        r2d_flt_scale_sigma(phys, sh->sigma, sh->sigma, s);
        r2d_flt_scale_radii(phys, sh->spread, sh->spread, LNV_FILTER_MAX_RADIUS_PX, &s->radius_x, &s->radius_y);
        /* An inner shadow is cast by the surroundings, so growing it shrinks the shape it falls on. */
        s->erode = (sh->spread < 0.0f) != (op->kind == LNV_FILTER_INNER_SHADOW);
        s->offset_x = r2d_flt_clamp(phys->m[0] * sh->offset.x + phys->m[3] * sh->offset.y, -limit, limit);
        s->offset_y = r2d_flt_clamp(phys->m[1] * sh->offset.x + phys->m[4] * sh->offset.y, -limit, limit);
        s->mode = sh->flags & LNV_FILTER_SHADOW_ONLY;
        return s->color[3] > 0.0f || s->mode != 0u;
    }
    case LNV_FILTER_COLOR_MATRIX:
        memcpy(s->p.matrix, op->u.matrix.m, sizeof(s->p.matrix));
        return !r2d_flt_is_identity_matrix(s->p.matrix);
    case LNV_FILTER_MORPHOLOGY:
        r2d_flt_scale_radii(phys, op->u.morphology.radius_x, op->u.morphology.radius_y, LNV_FILTER_MAX_RADIUS_PX, &s->radius_x,
                    &s->radius_y);
        s->erode = op->u.morphology.radius_x < 0.0f || op->u.morphology.radius_y < 0.0f;
        return s->radius_x > 0.0f || s->radius_y > 0.0f;
    case LNV_FILTER_COLOR_LUT: {
        LnvGpuTextureDesc td;
        if (lnv_gpu_texture_desc(r->device, op->u.lut.texture, &td) != LNV_OK) return false;   /* checked before */
        s->mode = op->u.lut.mode;
        s->p.lut.tex_id = op->u.lut.texture.id;
        s->p.lut.tex_w = td.width;
        s->p.lut.tex_h = td.height;
        s->p.lut.amount = r2d_flt_clamp(op->u.lut.amount, 0.0f, 1.0f);
        return s->p.lut.amount > 0.0f;
    }
    case LNV_FILTER_OUTLINE:
        r2d_flt_stored_color(op->u.outline.color, linear, 1.0f, s->color);
        s->mode = op->u.outline.flags;
        s->p.outline.outer = r2d_flt_clamp(op->u.outline.outer * scale, 0.0f, LNV_FILTER_MAX_RADIUS_PX);
        s->p.outline.inner = r2d_flt_clamp(op->u.outline.inner * scale, 0.0f, LNV_FILTER_MAX_RADIUS_PX);
        return s->mode != 0u || (s->color[3] > 0.0f && (s->p.outline.outer > 0.0f || s->p.outline.inner > 0.0f));
    case LNV_FILTER_FADE:
        r2d_flt_resolve_fade(&op->u.fade, phys, s);
        return s->p.fade.from < 1.0f || s->p.fade.to < 1.0f;
    case LNV_FILTER_NOISE:
        s->mode = op->u.noise.flags;
        s->p.noise.amount = r2d_flt_clamp(op->u.noise.amount, 0.0f, 1.0f);
        s->p.noise.cell = r2d_flt_clamp(op->u.noise.size * scale, 1.0f, 4096.0f);
        s->p.noise.origin_x = r2d_flt_clamp(phys->m[6], -(float)LNV_R2D_BOX_LIMIT, (float)LNV_R2D_BOX_LIMIT);
        s->p.noise.origin_y = r2d_flt_clamp(phys->m[7], -(float)LNV_R2D_BOX_LIMIT, (float)LNV_R2D_BOX_LIMIT);
        s->p.noise.seed = op->u.noise.seed;
        return s->p.noise.amount > 0.0f;
    case LNV_FILTER_BLOOM:
        r2d_flt_resolve_bloom(&op->u.bloom, phys, scale, linear, s);
        return s->p.bloom.levels > 0u || s->mode != 0u;
    case LNV_FILTER_CUSTOM:
        return true;   /* the rest: r2d_flt_resolve_custom */
    default:
        return false;
    }
}

/* The box that shaders take for the one of the layer, if nobody says: what is visible, seen from the layer. */
static LnvRect r2d_flt_visible_rect(const float to_pos[6], LnvR2dBox_ clip)
{
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        float px = (float)((i & 1u) != 0u ? clip.x1 : clip.x0), py = (float)((i & 2u) != 0u ? clip.y1 : clip.y0);
        float x = to_pos[0] * px + to_pos[1] * py + to_pos[2], y = to_pos[3] * px + to_pos[4] * py + to_pos[5];
        if (i == 0u || x < x0) x0 = x;
        if (i == 0u || x > x1) x1 = x;
        if (i == 0u || y < y0) y0 = y;
        if (i == 0u || y > y1) y1 = y;
    }
    return lnv_rect(x0, y0, x1 - x0, y1 - y0);
}

static LnvResult r2d_flt_effect_pipeline(LnvRender2D *r, const LnvFilterEffect *e, LnvGpuFormat fmt, LnvGpuPipeline *out);

/* Fill `s` from u.custom. *out_used = false: the step changes nothing, or cannot be drawn. */
static LnvResult r2d_flt_resolve_custom(LnvCanvas *c, const LnvFilterCustom *f, const LnvMat3 *phys, LnvRect box, LnvR2dBox_ clip,
                                        LnvR2dFilterStep_ *s, bool *out_used)
{
    LnvRender2D *r = c->r2d;
    const LnvR2dEffectInfo_ *info = (const LnvR2dEffectInfo_ *)f->effect->internal;
    float a = phys->m[0], b = phys->m[1], d = phys->m[3], e = phys->m[4], det = a * e - d * b;
    LnvR2dFilterCustom_ *cu;
    LnvGpuPipeline pipeline;
    LnvResult res;
    uint32_t i;
    bool ok = true;
    *out_used = false;
    if (info != NULL) {
        for (i = 0u; i < info->strengths && f->params[i] == 0.0f; ++i) {}
        if (i == info->strengths) return LNV_OK;
    }
    if (!(fabsf(det) > 0.0f)) return LNV_OK;   /* nothing to be seen */
    cu = (LnvR2dFilterCustom_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*cu), LNV_R2D_ALIGNOF(LnvR2dFilterCustom_));
    if (cu == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(cu, 0, sizeof(*cu));
    cu->effect = f->effect;
    cu->tex_id = f->texture.id;
    cu->whole = (f->flags & LNV_FILTER_CUSTOM_WHOLE) != 0u;
    cu->to_px[0] = a;
    cu->to_px[1] = d;
    cu->to_px[2] = phys->m[6];
    cu->to_px[3] = b;
    cu->to_px[4] = e;
    cu->to_px[5] = phys->m[7];
    cu->to_pos[0] = e / det;
    cu->to_pos[1] = -d / det;
    cu->to_pos[2] = (float)(((double)d * (double)phys->m[7] - (double)e * (double)phys->m[6]) / (double)det);
    cu->to_pos[3] = -b / det;
    cu->to_pos[4] = a / det;
    cu->to_pos[5] = (float)(((double)b * (double)phys->m[6] - (double)a * (double)phys->m[7]) / (double)det);
    cu->unit = sqrtf(fabsf(det));
    for (i = 0u; i < 6u; ++i) ok = ok && isfinite(cu->to_px[i]) && isfinite(cu->to_pos[i]);
    if (!ok) return LNV_OK;
    if (!(box.w > 0.0f && box.h > 0.0f)) box = r2d_flt_visible_rect(cu->to_pos, clip);
    cu->rect[0] = box.x;
    cu->rect[1] = box.y;
    cu->rect[2] = box.w;
    cu->rect[3] = box.h;
    memcpy(cu->params, f->params, sizeof(cu->params));
    /* Here and not when the frame is drawn, so that a shader the driver refuses costs this step and not the frame. */
    res = r2d_flt_effect_pipeline(r, f->effect, c->target_format, &pipeline);
    if (res == LNV_ERR_OUT_OF_MEMORY || res == LNV_ERR_DEVICE_LOST) return res;
    if (res != LNV_OK) {   /* no fault of the caller, and better seen without the effect than not at all */
        (void)lnv_r2d_fail_(r, res, "render2d: the shader of the filter effect \"%s\" was refused; layers are drawn without it",
                            f->effect->debug_name != NULL ? f->effect->debug_name : "");
        return LNV_OK;
    }
    s->p.custom = cu;
    s->mode = (f->flags & LNV_FILTER_CUSTOM_CLAMP) != 0u ? LNV_FILTER_TILE_CLAMP : LNV_FILTER_TILE_DECAL;
    r2d_flt_scale_sigma(phys, f->blur, f->blur, s);
    r2d_flt_scale_radii(phys, f->outset, f->outset, R2D_EFFECT_MAX_REACH, &s->radius_x, &s->radius_y);
    *out_used = true;
    return LNV_OK;
}

/* The area a step can cover when its input covers `in`. */
static LnvR2dBox_ r2d_flt_step_extent(const LnvR2dFilterStep_ *s, LnvR2dBox_ in)
{
    int32_t mx = s->erode ? 0 : (int32_t)ceilf(s->radius_x), my = s->erode ? 0 : (int32_t)ceilf(s->radius_y);
    LnvR2dBox_ shadow;
    switch (s->kind) {
    case LNV_FILTER_GAUSSIAN_BLUR:
        if (s->mode != LNV_FILTER_TILE_DECAL) return in;
        return r2d_flt_box_grow(in, r2d_flt_blur_reach(s->sigma_x), r2d_flt_blur_reach(s->sigma_y));
    case LNV_FILTER_DROP_SHADOW:
        shadow = r2d_flt_box_grow(in, r2d_flt_blur_reach(s->sigma_x) + mx, r2d_flt_blur_reach(s->sigma_y) + my);
        shadow = r2d_flt_box_shift(shadow, s->offset_x, s->offset_y);
        return s->mode != 0u ? shadow : r2d_flt_box_union(in, shadow);
    case LNV_FILTER_MORPHOLOGY:
        return r2d_flt_box_grow(in, mx, my);
    case LNV_FILTER_CUSTOM:
        if (s->mode != LNV_FILTER_TILE_DECAL) return in;
        return r2d_flt_box_grow(in, mx + r2d_flt_blur_reach(s->sigma_x), my + r2d_flt_blur_reach(s->sigma_y));
    case LNV_FILTER_OUTLINE:
        mx = (int32_t)ceilf(s->p.outline.outer);
        return r2d_flt_box_grow(in, mx, mx);
    case LNV_FILTER_BLOOM:
        return r2d_flt_box_grow(in, s->p.bloom.reach, s->p.bloom.reach);
    default:
        return in;
    }
}

/* Grid on which `sigma` pixels are at most R2D_BLUR_MAX_TEXELS cells. */
static int32_t r2d_flt_blur_grid(float sigma)
{
    int32_t n = 1;
    while (sigma > R2D_BLUR_MAX_TEXELS * (float)n) n *= 2;
    return n;
}

/* What a blur of `out` reads, including the grid cells it is rounded to. */
static LnvR2dBox_ r2d_flt_blur_input(const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
{
    return r2d_flt_box_grow(out, r2d_flt_blur_reach(s->sigma_x) + 2 * r2d_flt_blur_grid(s->sigma_x),
                    r2d_flt_blur_reach(s->sigma_y) + 2 * r2d_flt_blur_grid(s->sigma_y));
}

/* Input box needed for the shadow cast onto `out`. */
static LnvR2dBox_ r2d_flt_shadow_input(const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
{
    int32_t mx = (int32_t)ceilf(s->radius_x), my = (int32_t)ceilf(s->radius_y);
    LnvR2dBox_ shadow = r2d_flt_box_grow(out, r2d_flt_blur_reach(s->sigma_x) + mx, r2d_flt_blur_reach(s->sigma_y) + my);
    return r2d_flt_box_shift(shadow, -s->offset_x, -s->offset_y);
}

static int64_t r2d_flt_box_area(LnvR2dBox_ b)
{
    return r2d_flt_box_empty(b) ? 0 : ((int64_t)b.x1 - (int64_t)b.x0) * ((int64_t)b.y1 - (int64_t)b.y0);
}

/* What a shadow drawn below its caster needs for `out`: the caster in `out` and the part of it that casts the shadow
 * there, in one box. With an offset of many canvas sizes nearly all of the box would be the gap between the two, and
 * could take gigabytes (KI-308): then the shadow is left out. A box no larger than a 4K screen is always good enough. */
static LnvR2dBox_ r2d_flt_shadow_need(LnvR2dBox_ out, LnvR2dBox_ shadow, LnvR2dBox_ extent)
{
    LnvR2dBox_ both;
    int64_t most;
    out = r2d_flt_box_intersect(out, extent);
    shadow = r2d_flt_box_intersect(shadow, extent);
    both = r2d_flt_box_union(out, shadow);
    most = 4 * (r2d_flt_box_area(out) + r2d_flt_box_area(shadow));
    if (most < 4096LL * 2160LL) most = 4096LL * 2160LL;
    return r2d_flt_box_area(both) > most ? out : both;
}

/* The area of a step's input that contributes to `out` of its result; `extent` is all of the input. */
static LnvR2dBox_ r2d_flt_step_need(const LnvR2dFilterStep_ *s, LnvR2dBox_ out, LnvR2dBox_ extent)
{
    int32_t mx = (int32_t)ceilf(s->radius_x), my = (int32_t)ceilf(s->radius_y);
    LnvR2dBox_ shadow;
    switch (s->kind) {
    case LNV_FILTER_GAUSSIAN_BLUR:
        if (s->mode == LNV_FILTER_TILE_REPEAT) return extent;   /* reads the opposite edge */
        if (s->mode != LNV_FILTER_TILE_DECAL) return r2d_flt_blur_input(s, out);   /* complete: r2d_flt_tile can be skipped */
        return r2d_flt_box_grow(out, r2d_flt_blur_reach(s->sigma_x), r2d_flt_blur_reach(s->sigma_y));
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW:
        shadow = r2d_flt_shadow_input(s, out);
        if (s->mode != 0u) return shadow;
        return r2d_flt_shadow_need(out, shadow, extent);
    case LNV_FILTER_MORPHOLOGY:
        return r2d_flt_box_grow(out, mx, my);
    case LNV_FILTER_OUTLINE:
        mx = (int32_t)ceilf(s->p.outline.outer);
        my = s->p.outline.inner > 0.0f ? (int32_t)ceilf(s->p.outline.inner) + 1 : 0;   /* and its neighbours */
        if (my > mx) mx = my;
        return r2d_flt_box_grow(out, mx, mx);
    case LNV_FILTER_BLOOM:
        return r2d_flt_box_grow(out, s->p.bloom.reach, s->p.bloom.reach);
    case LNV_FILTER_CUSTOM:
        if (s->p.custom->whole) return extent;
        out = r2d_flt_box_grow(out, mx, my);
        return s->sigma_x > 0.0f || s->sigma_y > 0.0f ? r2d_flt_blur_input(s, out) : out;
    default:
        return out;
    }
}

static bool r2d_flt_keeps_opaque(const LnvR2dFilterChain_ *ch)
{
    uint32_t i;
    for (i = 0u; i < ch->count; ++i) {
        const LnvR2dFilterStep_ *s = &ch->steps[i];
        const float *a = &s->p.matrix[15];
        switch (s->kind) {
        case LNV_FILTER_GAUSSIAN_BLUR:
        case LNV_FILTER_MORPHOLOGY:
        case LNV_FILTER_NOISE:
        case LNV_FILTER_COLOR_LUT:   /* what its alpha column holds is not known here; most tables only change colours */
            break;
        case LNV_FILTER_COLOR_MATRIX:
            if (a[0] != 0.0f || a[1] != 0.0f || a[2] != 0.0f || a[3] != 1.0f || a[4] != 0.0f) return false;
            break;
        case LNV_FILTER_BLOOM:
            if (s->mode != 0u) return false;
            break;
        default:
            return false;
        }
    }
    return true;
}

/* `root` != NULL: a backdrop. Its blurs see what is really around `bounds`; where that ends, at the edges of
 * `root`, the last pixels repeat. A blur that asks for an edge gets the one of `bounds`. */
static LnvResult r2d_flt_resolve(LnvCanvas *c, const LnvFilterOp *ops, uint32_t count, const LnvMat3 *phys,
                                 const LnvR2dBox_ *root, bool has_bounds, LnvR2dBox_ bounds, LnvR2dBox_ clip,
                                 LnvR2dFilterChain_ **out_chain, LnvR2dBox_ *out_layer)
{
    LnvRender2D *r = c->r2d;
    LnvR2dFilterChain_ *ch;
    bool linear = lnv_r2d_target_is_linear_(c->target_format), tiled = false;
    LnvR2dBox_ extent, need;
    LnvMat3 m = *phys;   /* to pixels of the target, like the boxes; `phys` is relative to the current pass */
    LnvRect box = c->filter_box;
    uint32_t i, n = 0u;
    c->filter_box.w = 0.0f;

    m.m[6] += (float)c->pass_origin_x;
    m.m[7] += (float)c->pass_origin_y;
    *out_chain = NULL;
    *out_layer = has_bounds ? r2d_flt_box_intersect(bounds, clip) : clip;
    ch = (LnvR2dFilterChain_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*ch), LNV_R2D_ALIGNOF(LnvR2dFilterChain_));
    if (ch == NULL) return LNV_ERR_OUT_OF_MEMORY;
    for (i = 0u; i < count; ++i) {
        if (!r2d_flt_resolve_step(r, &ops[i], &m, linear, &ch->steps[n])) continue;
        if (ch->steps[n].kind == LNV_FILTER_GAUSSIAN_BLUR && ch->steps[n].mode != LNV_FILTER_TILE_DECAL) tiled = true;
        if (ch->steps[n].kind == LNV_FILTER_CUSTOM) {
            bool used;
            LnvResult res = r2d_flt_resolve_custom(c, &ops[i].u.custom, &m, box, clip, &ch->steps[n], &used);
            if (res != LNV_OK) return res;
            if (!used) continue;
            if (ch->steps[n].p.custom->whole || ch->steps[n].mode != LNV_FILTER_TILE_DECAL) tiled = true;   /* "all of it" needs an end */
        }
        n++;
    }
    if (n == 0u) return LNV_OK;
    ch->count = n;
    ch->clip = clip;
    ch->keeps_opaque = r2d_flt_keeps_opaque(ch);

    if (!has_bounds) {
        /* The content is unlimited, except that repeating an edge needs one: then it is the clip. */
        bounds = clip;
        if (!tiled) {
            bounds.x0 = bounds.y0 = -LNV_R2D_BOX_LIMIT;
            bounds.x1 = bounds.y1 = LNV_R2D_BOX_LIMIT;
        }
    }
    extent = root != NULL ? *root : bounds;
    for (i = 0u; i < n; ++i) {
        if (root != NULL && ch->steps[i].kind == LNV_FILTER_GAUSSIAN_BLUR) {
            if (ch->steps[i].mode == LNV_FILTER_TILE_DECAL) ch->steps[i].mode = LNV_FILTER_TILE_CLAMP;
            else extent = bounds;
        }
        if (root != NULL && ch->steps[i].kind == LNV_FILTER_MORPHOLOGY) ch->steps[i].mode = LNV_FILTER_TILE_CLAMP;
        if (root != NULL && ch->steps[i].kind == LNV_FILTER_CUSTOM) {
            if (ch->steps[i].mode == LNV_FILTER_TILE_DECAL) ch->steps[i].mode = LNV_FILTER_TILE_CLAMP;
            else extent = bounds;
        }
        if (root != NULL && ch->steps[i].kind == LNV_FILTER_BLOOM) {   /* what is behind does not move with the shape */
            ch->steps[i].p.bloom.grid_x = ch->steps[i].p.bloom.grid_y = 0;
        }
        ch->steps[i].extent = extent;
        extent = r2d_flt_step_extent(&ch->steps[i], extent);
        ch->steps[i].need = extent;   /* narrowed below */
    }
    need = clip;
    for (i = n; i > 0u; --i) {
        LnvR2dFilterStep_ *s = &ch->steps[i - 1u];
        need = r2d_flt_box_intersect(need, s->need);
        s->need = need;
        if (r2d_flt_box_empty(need)) break;
        need = r2d_flt_box_intersect(r2d_flt_step_need(s, need, s->extent), s->extent);
    }
    *out_layer = r2d_flt_box_empty(need) ? need : r2d_flt_box_fit(need, clip, r->caps.max_texture_2d);
    *out_chain = ch;
    return LNV_OK;
}

LnvResult lnv_r2d_filter_resolve_(LnvCanvas *c, const LnvFilterOp *ops, uint32_t count, const LnvMat3 *phys,
                                  bool has_bounds, LnvR2dBox_ bounds, LnvR2dBox_ clip, LnvR2dFilterChain_ **out_chain,
                                  LnvR2dBox_ *out_layer)
{
    return r2d_flt_resolve(c, ops, count, phys, NULL, has_bounds, bounds, clip, out_chain, out_layer);
}

LnvResult lnv_r2d_backdrop_resolve_(LnvCanvas *c, const LnvFilterOp *ops, uint32_t count, const LnvMat3 *phys,
                                    LnvR2dBox_ root, LnvR2dBox_ bounds, LnvR2dBox_ clip, LnvR2dFilterChain_ **out_chain,
                                    LnvR2dBox_ *out_area)
{
    return r2d_flt_resolve(c, ops, count, phys, &root, true, bounds, clip, out_chain, out_area);
}

/* ---- Recording the passes ------------------------------------------------------------------------ */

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

/* Nothing recorded from now on reads `img`: its texture may be used again (lnv_r2d_pass_release_). */
static void r2d_flt_done(LnvR2dFilterBuilder_ *b, const LnvR2dFilterImage_ *img)
{
    if (b->result == LNV_OK) lnv_r2d_pass_release_(b->r, img->pass);
}

static void r2d_flt_source(const LnvR2dFilterImage_ *src, LnvR2dBox_ out, int32_t nx, int32_t ny, float shift_x, float shift_y,
                          float uv[4], float lim[4])
{
    float sx = (float)src->nx, sy = (float)src->ny, tw = (float)src->tex_w, th = (float)src->tex_h;
    uv[0] = (float)nx / (sx * tw);   /* uv = output texel * uv.xy + uv.zw */
    uv[1] = (float)ny / (sy * th);
    uv[2] = (((float)out.x0 * (float)nx + shift_x) / sx - (float)src->box.x0) / tw;
    uv[3] = (((float)out.y0 * (float)ny + shift_y) / sy - (float)src->box.y0) / th;
    lim[0] = (float)(src->box.x1 - src->box.x0) / tw;
    lim[1] = (float)(src->box.y1 - src->box.y0) / th;
    lim[2] = 1.0f / tw;
    lim[3] = 1.0f / th;
}

/* Append a pass that runs `shader` over `box` (cells of nx x ny pixels), reading `a` and optionally `s`,
 * the latter shifted by (sx, sy) pixels. */
static LnvR2dFilterImage_ r2d_flt_pass(LnvR2dFilterBuilder_ *b, LnvR2dFilterShader_ shader, LnvR2dBox_ box, int32_t nx, int32_t ny,
                               bool coverage, const LnvR2dFilterImage_ *a, const LnvR2dFilterImage_ *s, float sx, float sy,
                               const LnvR2dFilterRows_ *rows)
{
    LnvRender2D *r = b->r;
    LnvR2dFilterImage_ out;
    LnvR2dFilterDraw_ *d;
    LnvR2dPass_ *pass;
    uint32_t idx = 0u;
    memset(&out, 0, sizeof(out));
    if (b->result != LNV_OK) return out;
    box = r2d_flt_box_fit(box, r2d_flt_box_reduce(b->clip, nx, ny), r->caps.max_texture_2d);
    d = (LnvR2dFilterDraw_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*d), LNV_R2D_ALIGNOF(LnvR2dFilterDraw_));
    if (d == NULL) {
        b->result = LNV_ERR_OUT_OF_MEMORY;
        return out;
    }
    b->result = lnv_r2d_pass_acquire_(r, coverage ? LNV_GPU_FORMAT_R8_UNORM : b->color_format, false, box.x0, box.y0,
                                      (uint32_t)(box.x1 - box.x0), (uint32_t)(box.y1 - box.y0), &idx);
    if (b->result != LNV_OK) return out;
    lnv_r2d_pass_complete_(r, idx);
    memset(d, 0, sizeof(*d));
    d->shader = shader;
    d->tex0_id = a->tex_id;
    d->tex1_id = s != NULL ? s->tex_id : a->tex_id;
    d->params.size[0] = (float)(box.x1 - box.x0);
    d->params.size[1] = (float)(box.y1 - box.y0);
    r2d_flt_source(a, box, nx, ny, 0.0f, 0.0f, d->params.uv0, d->params.lim0);
    if (s != NULL) r2d_flt_source(s, box, nx, ny, sx, sy, d->params.uv1, d->params.lim1);
    d->params.rows = *rows;
    pass = &r->passes[idx];
    pass->filter = d;
    out.tex_id = pass->tex.id;
    out.tex_w = pass->tex_w;
    out.tex_h = pass->tex_h;
    out.pass = idx;
    out.box = box;
    out.nx = nx;
    out.ny = ny;
    out.coverage = coverage;
    return out;
}

/* Sigma left for the blur on that grid. Averaging n pixels has the variance (n^2 - 1) / 12 and linear
 * interpolation back to pixels (2 n^2 + 1) / 12 on average: together n^2 / 4, or 1/4 of a cell. */
static float r2d_flt_blur_grid_sigma(float sigma, int32_t n)
{
    float v = sigma / (float)n;
    v = v * v - (n > 1 ? 0.25f : 0.0f);
    return v > 0.0f ? sqrtf(v) : 0.0f;
}

static void r2d_flt_blur_kernel(float sigma, float dir_x, float dir_y, bool from_alpha, LnvR2dFilterRows_ *rows)
{
    float w[R2D_BLUR_MAX_RADIUS + 2], sum = 1.0f;
    int32_t radius = (int32_t)ceilf(3.0f * sigma), i;
    uint32_t pairs = 0u;
    memset(rows, 0, sizeof(*rows));
    memset(w, 0, sizeof(w));
    if (radius > R2D_BLUR_MAX_RADIUS) radius = R2D_BLUR_MAX_RADIUS;
    for (i = 1; i <= radius; ++i) {
        w[i] = expf(-0.5f * (float)i * (float)i / (sigma * sigma));
        sum += 2.0f * w[i];
    }
    rows->v[1][0] = 1.0f / sum;
    for (i = 1; i <= radius; i += 2) {   /* one bilinear tap reads texels i and i + 1 with their weights */
        float pair = w[i] + w[i + 1];
        float *dst = &rows->v[2u + (pairs >> 1)][(pairs & 1u) * 2u];
        dst[0] = (float)i + (pair > 0.0f ? w[i + 1] / pair : 0.0f);
        dst[1] = pair / sum;
        pairs++;
    }
    rows->v[0][0] = dir_x;
    rows->v[0][1] = dir_y;
    rows->v[0][2] = (float)pairs;
    rows->v[0][3] = from_alpha ? 1.0f : 0.0f;
}

/*
 * Blur `src` (only its coverage, if `coverage`) for the pixels of `out`. The result may be on a coarser
 * grid; it then has one more cell around `out` for the bilinear enlargement by whoever reads it.
 */
static LnvR2dFilterImage_ r2d_flt_blur(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, float sigma_x, float sigma_y, LnvR2dBox_ out, bool coverage)
{
    int32_t nx = r2d_flt_blur_grid(sigma_x), ny = r2d_flt_blur_grid(sigma_y);
    float cell_x = r2d_flt_blur_grid_sigma(sigma_x, nx), cell_y = r2d_flt_blur_grid_sigma(sigma_y, ny);
    LnvR2dBox_ used = r2d_flt_box_grow(out, r2d_flt_blur_reach(sigma_x) + 2 * nx, r2d_flt_blur_reach(sigma_y) + 2 * ny);
    LnvR2dBox_ dst = r2d_flt_box_grow(r2d_flt_box_reduce(out, nx, ny), nx > 1 ? 1 : 0, ny > 1 ? 1 : 0);
    LnvR2dFilterRows_ rows;
    LnvR2dFilterImage_ cur = src, next;
    while (b->result == LNV_OK && (cur.nx < nx || cur.ny < ny)) {
        int32_t fx = nx / cur.nx, fy = ny / cur.ny;
        LnvR2dBox_ have = cur.box;
        if (fx > 4) fx = 4;
        if (fy > 4) fy = 4;
        have.x0 *= cur.nx;
        have.x1 *= cur.nx;
        have.y0 *= cur.ny;
        have.y1 *= cur.ny;
        have = r2d_flt_box_intersect(have, used);
        if (r2d_flt_box_empty(have)) break;   /* nothing of the image reaches `out`: any part of it reads as empty */
        memset(&rows, 0, sizeof(rows));
        /* The new cell's centre is a corner of four old ones: one bilinear tap averages 2 x 2, four 4 x 4. */
        rows.v[0][0] = fx == 4 ? 1.0f / (float)cur.tex_w : 0.0f;
        rows.v[0][1] = fy == 4 ? 1.0f / (float)cur.tex_h : 0.0f;
        rows.v[0][2] = (fx == 4 || fy == 4) ? 1.0f : 0.0f;
        rows.v[0][3] = (coverage && !cur.coverage) ? 1.0f : 0.0f;
        next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_SAMPLE, r2d_flt_box_reduce(have, cur.nx * fx, cur.ny * fy), cur.nx * fx,
                           cur.ny * fy, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
        r2d_flt_done(b, &cur);
        cur = next;
    }
    if (cell_x > 0.0f && b->result == LNV_OK) {
        LnvR2dBox_ lines = r2d_flt_box_reduce(used, nx, ny);   /* the rows the vertical pass reads */
        lines.x0 = dst.x0;
        lines.x1 = dst.x1;
        if (lines.y0 < cur.box.y0) lines.y0 = cur.box.y0;
        if (lines.y1 > cur.box.y1) lines.y1 = cur.box.y1;
        if (r2d_flt_box_empty(lines)) lines = dst;
        r2d_flt_blur_kernel(cell_x, 1.0f / (float)cur.tex_w, 0.0f, coverage && !cur.coverage, &rows);
        next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_BLUR, lines, nx, ny, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
        r2d_flt_done(b, &cur);
        cur = next;
    }
    if (cell_y > 0.0f && b->result == LNV_OK) {
        r2d_flt_blur_kernel(cell_y, 0.0f, 1.0f / (float)cur.tex_h, coverage && !cur.coverage, &rows);
        next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_BLUR, dst, nx, ny, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
        r2d_flt_done(b, &cur);
        cur = next;
    }
    return cur;
}

/* Dilate or erode with a rectangle. Radii add up over passes, so large ones take several. */
static LnvR2dFilterImage_ r2d_flt_morph(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, const LnvR2dFilterStep_ *s, LnvR2dBox_ out, bool coverage)
{
    LnvR2dFilterImage_ cur = src, next;
    LnvR2dFilterRows_ rows;
    int axis;
    for (axis = 0; axis < 2; ++axis) {
        float left = axis == 0 ? s->radius_x : s->radius_y;
        while (left > 0.0f && b->result == LNV_OK) {
            float step = left > R2D_MORPH_STEP ? R2D_MORPH_STEP : left;
            LnvR2dBox_ box;
            left -= step;
            if (axis == 0) {
                box = r2d_flt_box_grow(out, (int32_t)ceilf(left), (int32_t)ceilf(s->radius_y));
                if (box.y0 < cur.box.y0) box.y0 = cur.box.y0;
                if (box.y1 > cur.box.y1) box.y1 = cur.box.y1;
                if (r2d_flt_box_empty(box)) box = out;
            } else {
                box = r2d_flt_box_grow(out, 0, (int32_t)ceilf(left));
            }
            memset(&rows, 0, sizeof(rows));
            rows.v[0][0] = axis == 0 ? 1.0f / (float)cur.tex_w : 0.0f;
            rows.v[0][1] = axis == 1 ? 1.0f / (float)cur.tex_h : 0.0f;
            rows.v[0][2] = floorf(step);
            rows.v[0][3] = (coverage && !cur.coverage) ? 1.0f : 0.0f;
            rows.v[1][0] = step;
            rows.v[1][1] = s->erode ? 1.0f : 0.0f;
            next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_MORPH, box, 1, 1, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
            r2d_flt_done(b, &cur);
            cur = next;
        }
    }
    return cur;
}

/* Continue the image past its edges over everything the blur of `out` reads. */
static LnvR2dFilterImage_ r2d_flt_tile(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, const LnvR2dFilterStep_ *s, LnvR2dBox_ input)
{
    /* On a side where the layer was not recorded up to its edge, that edge is out of reach. */
    LnvR2dBox_ edge = r2d_flt_box_intersect(s->extent, src.box);
    LnvR2dFilterRows_ rows;
    LnvR2dFilterImage_ next;
    if (input.x0 >= edge.x0 && input.y0 >= edge.y0 && input.x1 <= edge.x1 && input.y1 <= edge.y1) return src;
    memset(&rows, 0, sizeof(rows));
    rows.v[0][0] = (float)(edge.x0 - src.box.x0) / (float)src.tex_w;
    rows.v[0][1] = (float)(edge.y0 - src.box.y0) / (float)src.tex_h;
    rows.v[0][2] = (float)(edge.x1 - src.box.x0) / (float)src.tex_w;
    rows.v[0][3] = (float)(edge.y1 - src.box.y0) / (float)src.tex_h;
    rows.v[1][0] = (float)s->mode;
    rows.v[1][1] = 0.5f / (float)src.tex_w;
    rows.v[1][2] = 0.5f / (float)src.tex_h;
    next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_TILE, input, 1, 1, false, &src, NULL, 0.0f, 0.0f, &rows);
    r2d_flt_done(b, &src);
    return next;
}

static LnvR2dFilterImage_ r2d_flt_shadow(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
{
    LnvR2dBox_ from = r2d_flt_box_shift(out, -s->offset_x, -s->offset_y);   /* where the shadow of `out` comes from */
    bool spread = s->radius_x > 0.0f || s->radius_y > 0.0f, blur = s->sigma_x > 0.0f || s->sigma_y > 0.0f;
    LnvR2dFilterImage_ cov = image, next;
    LnvR2dFilterRows_ rows;
    /* The combining pass below reads `image` again, so its texture must not be reused before that. */
    lnv_r2d_pass_retain_(b->r, image.pass);
    if (spread) {
        LnvR2dBox_ grown = r2d_flt_box_grow(image.box, s->erode ? 0 : (int32_t)ceilf(s->radius_x), s->erode ? 0 : (int32_t)ceilf(s->radius_y));
        grown = r2d_flt_box_intersect(grown, blur ? r2d_flt_blur_input(s, from) : from);
        if (r2d_flt_box_empty(grown)) {
            grown = from;
            grown.x1 = grown.x0 + 1;   /* the shape is out of reach: one empty pixel stands for it */
            grown.y1 = grown.y0 + 1;
        }
        cov = r2d_flt_morph(b, cov, s, grown, true);
    }
    /* A shape out of reach needs no blur: all of `from` lies outside of it and reads as empty. */
    if (blur && !r2d_flt_box_empty(r2d_flt_box_intersect(cov.box, r2d_flt_blur_input(s, from)))) {
        cov = r2d_flt_blur(b, cov, s->sigma_x, s->sigma_y, from, true);
    }
    memset(&rows, 0, sizeof(rows));
    memcpy(rows.v[0], s->color, sizeof(rows.v[0]));
    rows.v[1][0] = s->kind == LNV_FILTER_INNER_SHADOW ? 2.0f : (s->mode != 0u ? 1.0f : 0.0f);
    rows.v[1][1] = cov.coverage ? 0.0f : 1.0f;
    next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_SHADOW, out, 1, 1, false, &image, &cov, -s->offset_x, -s->offset_y, &rows);
    if (cov.pass != image.pass) r2d_flt_done(b, &cov);
    lnv_r2d_pass_unretain_(b->r, image.pass);
    r2d_flt_done(b, &image);
    return next;
}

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
    res = r2d_flt_pass(b, LNV_R2D_FILTER_PS_EDGE, r2d_flt_box_grow(out, 0, radius), 1, 1, false, image, NULL, 0.0f, 0.0f, &rows);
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
    return r2d_flt_pass(b, LNV_R2D_FILTER_PS_OUTLINE, out, 1, 1, false, image, edge, 0.0f, 0.0f, &rows);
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
        r2d_flt_done(b, &edge_in);
        r2d_flt_done(b, &image);
        cur = next;
    }
    if (has_outer) {
        next = r2d_flt_outline_side(b, &cur, &edge_out, s, out, outer, false, only ? 1.0f : 0.0f, NULL);
        r2d_flt_done(b, &edge_out);
        r2d_flt_done(b, &cur);
        cur = next;
    }
    return cur;
}

/* The cells of the next finer grid that a cell of `b` is enlarged into, by a tent that reaches two cells. */
static LnvR2dBox_ r2d_flt_bloom_spread(LnvR2dBox_ b)
{
    b = r2d_flt_box_grow(b, 2, 2);
    b.x0 *= 2;
    b.y0 *= 2;
    b.x1 *= 2;
    b.y1 *= 2;
    return b;
}

/* What is both asked for and lit; if that is nothing, one cell stands for it (it reads as empty). */
static LnvR2dBox_ r2d_flt_bloom_cells(LnvR2dBox_ asked, LnvR2dBox_ lit)
{
    asked = r2d_flt_box_intersect(asked, lit);
    if (asked.x1 <= asked.x0) asked.x1 = asked.x0 + 1;
    if (asked.y1 <= asked.y0) asked.y1 = asked.y0 + 1;
    return asked;
}

static LnvR2dFilterImage_ r2d_flt_bloom(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
{
    const LnvGpuFormatFeatures half = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_FILTERABLE | LNV_GPU_FORMAT_FEATURE_SAMPLED;
    const uint32_t n = s->p.bloom.levels;
    const float grid_x = -(float)s->p.bloom.grid_x, grid_y = -(float)s->p.bloom.grid_y;   /* from pixels to the grid */
    const LnvGpuFormat color_format = b->color_format;
    const LnvR2dBox_ clip = b->clip;
    LnvR2dBox_ lit[LNV_R2D_BLOOM_LEVELS + 1u], asked[LNV_R2D_BLOOM_LEVELS + 1u], need[LNV_R2D_BLOOM_LEVELS + 1u], up;
    LnvR2dFilterImage_ level[LNV_R2D_BLOOM_LEVELS + 1u], light, next;
    LnvR2dFilterRows_ rows;
    float weight = s->p.bloom.top;   /* of the levels whose mean `light` is */
    uint32_t k;

    /* The light lives in half floats if the device can: it is mostly dim, and `intensity` multiplies every rounding.
     * In 8 bits it fits as well, since a mean of colours is never more than 1; linear light is stored sRGB-encoded
     * then, like in the target itself, or there would be hardly any steps where it is dark. */
    b->color_format = lnv_r2d_target_is_linear_(color_format) ? LNV_GPU_FORMAT_RGBA8_UNORM_SRGB : LNV_GPU_FORMAT_RGBA8_UNORM;
    if (!b->r->bloom_8bit && (lnv_gpu_device_format_features(b->r->device, LNV_GPU_FORMAT_RGBA16_FLOAT) & half) == half) {
        b->color_format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    }
    b->clip = r2d_flt_box_shift(clip, grid_x, grid_y);
    level[0] = image;
    level[0].box = r2d_flt_box_shift(image.box, grid_x, grid_y);
    lit[0] = level[0].box;                                /* cells that can hold light */
    asked[0] = r2d_flt_box_shift(out, grid_x, grid_y);    /* cells that are enlarged */
    for (k = 1u; k <= n; ++k) {
        lit[k] = r2d_flt_box_grow(r2d_flt_box_reduce(lit[k - 1u], 2, 2), 1, 1);
        asked[k] = r2d_flt_box_grow(r2d_flt_box_reduce(asked[k - 1u], 2, 2), 2, 2);
    }
    for (k = n; k >= 1u; --k) {                                     /* and those that the next level is made of */
        need[k] = asked[k];
        if (k < n) {
            up = need[k + 1u];
            up.x0 = 2 * up.x0 - 2;
            up.y0 = 2 * up.y0 - 2;
            up.x1 = 2 * up.x1 + 2;
            up.y1 = 2 * up.y1 + 2;
            need[k] = r2d_flt_box_union(need[k], up);
        }
    }
    memset(&rows, 0, sizeof(rows));
    rows.v[0][0] = s->p.bloom.threshold;
    rows.v[0][1] = s->p.bloom.knee;
    rows.v[0][2] = lnv_r2d_target_is_linear_(color_format) ? 1.0f : 0.0f;
    rows.v[0][3] = 1.0f;
    for (k = 1u; k <= n; ++k) {
        level[k] = r2d_flt_pass(b, LNV_R2D_FILTER_PS_BLOOM, r2d_flt_bloom_cells(need[k], lit[k]), 1 << k, 1 << k, false,
                                &level[k - 1u], NULL, 0.0f, 0.0f, &rows);
        rows.v[0][3] = 0.0f;
    }
    light = n > 0u ? level[n] : image;
    rows.v[1][0] = 1.0f;         /* from here on the shader enlarges */
    for (k = n; k > 1u; --k) {   /* the mean of the levels from k - 1 on */
        rows.v[0][0] = rows.v[0][1] = rows.v[0][2] = weight / (1.0f + weight);
        rows.v[0][3] = 1.0f / (1.0f + weight);
        weight += 1.0f;
        lit[k - 1u] = r2d_flt_box_union(lit[k - 1u], r2d_flt_bloom_spread(lit[k]));
        next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_BLOOM, r2d_flt_bloom_cells(asked[k - 1u], lit[k - 1u]), 1 << (k - 1u), 1 << (k - 1u),
                            false, &level[k - 1u], &light, 0.0f, 0.0f, &rows);
        r2d_flt_done(b, &level[k - 1u]);
        r2d_flt_done(b, &light);
        light = next;
    }
    b->color_format = color_format;
    b->clip = clip;
    for (k = 0u; k < 3u; ++k) rows.v[0][k] = n == 1u ? s->color[k] * s->p.bloom.top : (n > 0u ? s->color[k] : 0.0f);
    rows.v[0][3] = s->mode != 0u ? 0.0f : 1.0f;
    next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_BLOOM, out, 1, 1, false, &image, &light, grid_x, grid_y, &rows);
    if (n > 0u) r2d_flt_done(b, &light);
    r2d_flt_done(b, &image);
    return next;
}

/* Fill `rows` for a step that computes each pixel from the same pixel of the image. */
static LnvR2dFilterShader_ r2d_flt_pixel_rows(const LnvR2dFilterStep_ *s, LnvR2dBox_ out, bool linear, LnvR2dFilterRows_ *rows)
{
    uint32_t row, col;
    memset(rows, 0, sizeof(*rows));
    switch (s->kind) {
    case LNV_FILTER_COLOR_LUT:
        rows->v[0][0] = (float)s->mode;
        rows->v[0][1] = s->p.lut.amount;
        rows->v[0][2] = (float)s->p.lut.tex_w;
        rows->v[0][3] = linear ? 1.0f : 0.0f;
        rows->v[1][0] = (float)s->p.lut.tex_h;
        return LNV_R2D_FILTER_PS_LUT;
    case LNV_FILTER_FADE:
        rows->v[0][0] = s->p.fade.dx;
        rows->v[0][1] = s->p.fade.dy;
        rows->v[0][2] = (float)out.x0 * s->p.fade.dx + (float)out.y0 * s->p.fade.dy + s->p.fade.t0;
        rows->v[1][0] = s->p.fade.from;
        rows->v[1][1] = s->p.fade.to;
        return LNV_R2D_FILTER_PS_FADE;
    case LNV_FILTER_NOISE:
        rows->v[0][0] = s->p.noise.amount;
        rows->v[0][1] = 1.0f / s->p.noise.cell;
        rows->v[0][2] = s->mode != 0u ? 1.0f : 0.0f;
        rows->v[0][3] = linear ? 1.0f : 0.0f;
        rows->v[1][0] = (float)out.x0 + 0.5f - s->p.noise.origin_x;
        rows->v[1][1] = (float)out.y0 + 0.5f - s->p.noise.origin_y;
        rows->v[1][2] = (float)(s->p.noise.seed & 0xFFFFu);
        rows->v[1][3] = (float)(s->p.noise.seed >> 16);
        return LNV_R2D_FILTER_PS_NOISE;
    default:
        for (row = 0u; row < 4u; ++row) {
            for (col = 0u; col < 4u; ++col) rows->v[row][col] = s->p.matrix[row * 5u + col];
            rows->v[4][row] = s->p.matrix[row * 5u + 4u];
        }
        rows->v[5][0] = linear ? 1.0f : 0.0f;
        return LNV_R2D_FILTER_PS_MATRIX;
    }
}

/*
 * LNV_FILTER_CUSTOM. All passes but the last cover `out` and the outset around it, since later ones look that far. What lnv_blurred()
 * reads is always made from `image`, not from what an earlier pass has returned.
 */
static LnvR2dFilterImage_ r2d_flt_custom(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
{
    const LnvR2dFilterCustom_ *cu = s->p.custom;
    const LnvR2dEffectInfo_ *info = (const LnvR2dEffectInfo_ *)cu->effect->internal;
    int32_t mx = (int32_t)ceilf(s->radius_x), my = (int32_t)ceilf(s->radius_y);
    bool blur = s->sigma_x > 0.0f || s->sigma_y > 0.0f, shares = blur && info != NULL && info->blur[0] > 0.0f;
    LnvR2dBox_ seen = cu->whole ? r2d_flt_box_union(out, r2d_flt_box_grow(s->extent, mx, my)) : r2d_flt_box_grow(out, mx, my);
    LnvR2dFilterImage_ cur, soft, next;
    LnvR2dFilterRows_ rows;
    uint32_t i, k, n = cu->effect->passes;
    /* The shader repeats the edge itself; for a blur it has to be there. */
    if (blur && s->mode != LNV_FILTER_TILE_DECAL) image = r2d_flt_tile(b, image, s, r2d_flt_blur_input(s, seen));
    if (b->result != LNV_OK) return image;
    if (s->mode == LNV_FILTER_TILE_DECAL) {
        seen = r2d_flt_box_intersect(seen, r2d_flt_box_grow(image.box, mx + r2d_flt_blur_reach(s->sigma_x), my + r2d_flt_blur_reach(s->sigma_y)));
    }
    if (r2d_flt_box_empty(seen)) seen = out;
    memset(&soft, 0, sizeof(soft));
    memset(&rows, 0, sizeof(rows));
    memcpy(rows.v[4], cu->rect, sizeof(cu->rect));
    memcpy(rows.v[5], cu->params, sizeof(cu->params));
    rows.v[1][3] = cu->unit;
    rows.v[2][3] = lnv_r2d_target_is_linear_(b->color_format) ? 1.0f : 0.0f;
    cur = image;
    lnv_r2d_pass_retain_(b->r, image.pass);   /* read until the end; releasing it before does nothing */
    for (k = 0u; k < n && b->result == LNV_OK; ++k) {
        LnvR2dBox_ box = r2d_flt_box_fit(k + 1u == n ? out : seen, b->clip, b->r->caps.max_texture_2d);
        if (cu->tex_id != 0u) {
            soft.tex_id = cu->tex_id;
            soft.tex_w = soft.tex_h = 1u;
            soft.nx = soft.ny = 1;
        } else if (!blur) {
            soft = image;
        } else if (k == 0u || shares) {
            float share = shares ? info->blur[k] : 1.0f;
            soft = r2d_flt_blur(b, image, s->sigma_x * share, s->sigma_y * share, shares ? box : seen, false);
        }
        if (b->result != LNV_OK) break;
        for (i = 0u; i < 2u; ++i) {
            const float *p = &cu->to_pos[i * 3u], *q = &cu->to_px[i * 3u];
            rows.v[i][0] = p[0];
            rows.v[i][1] = p[1];
            rows.v[i][2] = p[2] + p[0] * (float)box.x0 + p[1] * (float)box.y0;
            rows.v[2u + i][0] = q[0];
            rows.v[2u + i][1] = q[1];
            rows.v[2u + i][2] = q[2] - (float)(i == 0u ? box.x0 : box.y0);
        }
        rows.v[0][3] = (float)k;
        next = r2d_flt_pass(b, LNV_R2D_FILTER_PS_EFFECT, box, 1, 1, false, &cur, &soft, 0.0f, 0.0f, &rows);
        if (b->result != LNV_OK) break;
        b->r->passes[next.pass].filter->effect = cu->effect;
        b->r->passes[next.pass].filter->params.size[2] = s->mode != LNV_FILTER_TILE_DECAL ? 1.0f : 0.0f;
        if (blur && cu->tex_id == 0u && soft.pass != image.pass && (shares || k + 1u == n)) r2d_flt_done(b, &soft);
        if (cur.pass != image.pass) r2d_flt_done(b, &cur);
        cur = next;
    }
    lnv_r2d_pass_unretain_(b->r, image.pass);
    r2d_flt_done(b, &image);
    return cur;
}

LnvResult lnv_r2d_filter_emit_(LnvCanvas *c, const LnvR2dFilterChain_ *ch, uint32_t layer_pass, LnvR2dFilterOut_ *result)
{
    LnvRender2D *r = c->r2d;
    const LnvR2dPass_ *lp = &r->passes[layer_pass];
    LnvR2dFilterRows_ rows;
    LnvR2dFilterBuilder_ b;
    LnvR2dFilterImage_ cur;
    LnvR2dBox_ shown;
    uint32_t i;
    b.r = r;
    b.color_format = lp->format;
    b.clip = ch->clip;
    b.result = LNV_OK;
    memset(&cur, 0, sizeof(cur));
    cur.tex_id = lp->tex.id;
    cur.tex_w = lp->tex_w;
    cur.tex_h = lp->tex_h;
    cur.pass = layer_pass;
    cur.box.x0 = lp->origin_x;
    cur.box.y0 = lp->origin_y;
    cur.box.x1 = lp->origin_x + (int32_t)lp->width;
    cur.box.y1 = lp->origin_y + (int32_t)lp->height;
    cur.nx = cur.ny = 1;
    shown = cur.box;
    memset(result, 0, sizeof(*result));
    result->pass = UINT32_MAX;
    for (i = 0u; i < ch->count && b.result == LNV_OK; ++i) {
        const LnvR2dFilterStep_ *s = &ch->steps[i];
        LnvR2dBox_ out = r2d_flt_box_intersect(s->need, r2d_flt_step_extent(s, cur.box));
        LnvR2dFilterImage_ next;
        if (r2d_flt_box_empty(out)) {   /* nothing of it is visible */
            r2d_flt_done(&b, &cur);
            return LNV_OK;
        }
        memset(&rows, 0, sizeof(rows));
        switch (s->kind) {
        case LNV_FILTER_GAUSSIAN_BLUR:
            next = s->mode != LNV_FILTER_TILE_DECAL ? r2d_flt_tile(&b, cur, s, r2d_flt_blur_input(s, out)) : cur;
            next = r2d_flt_blur(&b, next, s->sigma_x, s->sigma_y, out, false);
            /* A coarse result is enlarged by whoever reads it: the parent, unless another step follows. */
            if (b.result == LNV_OK && (next.nx > 1 || next.ny > 1) && i + 1u < ch->count) {
                LnvR2dFilterImage_ full = r2d_flt_pass(&b, LNV_R2D_FILTER_PS_SAMPLE, out, 1, 1, false, &next, NULL, 0.0f, 0.0f, &rows);
                r2d_flt_done(&b, &next);
                next = full;
            }
            break;
        case LNV_FILTER_DROP_SHADOW:
        case LNV_FILTER_INNER_SHADOW:
            next = r2d_flt_shadow(&b, cur, s, out);
            break;
        case LNV_FILTER_MORPHOLOGY:
            if (s->mode == LNV_FILTER_TILE_CLAMP) {   /* a backdrop: the last pixels repeat, as for a blur */
                cur = r2d_flt_tile(&b, cur, s, r2d_flt_box_grow(out, (int32_t)ceilf(s->radius_x), (int32_t)ceilf(s->radius_y)));
            }
            next = r2d_flt_morph(&b, cur, s, out, false);
            break;
        case LNV_FILTER_OUTLINE:
            next = r2d_flt_outline(&b, cur, s, out);
            break;
        case LNV_FILTER_BLOOM:
            next = r2d_flt_bloom(&b, cur, s, out);
            break;
        case LNV_FILTER_CUSTOM:
            next = r2d_flt_custom(&b, cur, s, out);
            break;
        default: {
            LnvR2dFilterShader_ shader = r2d_flt_pixel_rows(s, out, lnv_r2d_target_is_linear_(b.color_format), &rows);
            LnvR2dFilterImage_ table;
            memset(&table, 0, sizeof(table));
            if (s->kind == LNV_FILTER_COLOR_LUT) {
                table.tex_id = s->p.lut.tex_id;
                table.tex_w = s->p.lut.tex_w;
                table.tex_h = s->p.lut.tex_h;
                table.nx = table.ny = 1;
            }
            next = r2d_flt_pass(&b, shader, out, 1, 1, false, &cur, s->kind == LNV_FILTER_COLOR_LUT ? &table : NULL, 0.0f, 0.0f, &rows);
            r2d_flt_done(&b, &cur);
            break;
        }
        }
        cur = next;
        shown = (cur.nx > 1 || cur.ny > 1) ? out : cur.box;
    }
    if (b.result != LNV_OK) return b.result;
    result->pass = cur.pass;
    result->box = shown;
    result->uv[0] = ((float)shown.x0 / (float)cur.nx - (float)cur.box.x0) / (float)cur.tex_w;
    result->uv[1] = ((float)shown.y0 / (float)cur.ny - (float)cur.box.y0) / (float)cur.tex_h;
    result->uv[2] = ((float)shown.x1 / (float)cur.nx - (float)cur.box.x0) / (float)cur.tex_w;
    result->uv[3] = ((float)shown.y1 / (float)cur.ny - (float)cur.box.y0) / (float)cur.tex_h;
    result->enlarge = cur.nx > 1 || cur.ny > 1;
    return LNV_OK;
}

static LnvResult r2d_flt_shader(LnvRender2D *r, bool found, const LnvGpuShaderDesc *sd, LnvGpuShader *out)
{
    if (!found) return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "render2d: no filter shaders in this device's format");
    return lnv_gpu_shader_create(r->device, sd, out);
}

/* ---- Backdrops (lnv_canvas_draw_backdrop) --------------------------------------------------------- */

/* `inner` over what pass `pass` shows, both the size of `area`. */
static LnvResult r2d_replay_composite(LnvRender2D *r, uint32_t inner, uint32_t pass)
{
    const LnvR2dPass_ *p = &r->passes[inner];
    LnvR2dDrawItem_ item;
    float hx = 0.5f * (float)p->width, hy = 0.5f * (float)p->height;
    memset(&item, 0, sizeof(item));
    item.inst.quad[2] = hx;
    item.inst.quad[3] = hy;
    item.inst.xform_m[0] = 1.0f;
    item.inst.xform_m[3] = 1.0f;
    item.inst.xform_t_size[0] = hx;
    item.inst.xform_t_size[1] = hy;
    item.inst.xform_t_size[2] = hx;
    item.inst.xform_t_size[3] = hy;
    item.inst.params[2] = (float)p->width / (float)p->tex_w;
    item.inst.params[3] = (float)p->height / (float)p->tex_h;
    item.inst.paint0[0] = item.inst.paint0[1] = item.inst.paint0[2] = item.inst.paint0[3] = 1.0f;
    item.inst.paint1[1] = 1.0f;
    item.inst.paint1[2] = 1.0f;
    item.inst.meta[0] = (float)LNV_R2D_KIND_IMAGE_RGBA;
    item.inst.meta[1] = lnv_r2d_target_is_linear_(p->format) ? 1.0f : 0.0f;
    item.inst.meta[2] = (float)LNV_R2D_TEX_EXTRA_NEAREST;
    item.blend = LNV_CANVAS_BLEND_NORMAL;
    item.scissor[2] = p->width;
    item.scissor[3] = p->height;
    item.pass_idx = pass;
    item.extra_tex_id = p->tex.id;
    return lnv_r2d_push_item_(r, &item);
}

static LnvResult r2d_replay(LnvCanvas *c, const uint32_t *passes, uint32_t count, bool canvas, LnvR2dBox_ area, uint32_t *out_pass)
{
    LnvRender2D *r = c->r2d;
    LnvR2dReplay_ *rp = (LnvR2dReplay_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*rp), LNV_R2D_ALIGNOF(LnvR2dReplay_));
    LnvResult res;
    uint32_t i, inner = 0u;
    if (rp == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(rp, 0, sizeof(*rp));
    rp->clear_to_canvas = canvas;
    for (i = count; i > 0u; --i) {
        const LnvR2dPass_ *p = &r->passes[passes[i - 1u]];
        if (p->item_count == 0u) continue;
        if (i != count && p->blends) break;   /* its items blend with the layer alone, not with what is behind it */
        rp->segs[rp->count].pass = passes[i - 1u];
        rp->segs[rp->count].item_count = p->item_count;
        rp->count++;
    }
    if (i > 0u) {
        res = r2d_replay(c, passes, i, false, area, &inner);
        if (res != LNV_OK) return res;
    }
    res = lnv_r2d_pass_acquire_(r, c->target_format, false, area.x0, area.y0, (uint32_t)(area.x1 - area.x0),
                                (uint32_t)(area.y1 - area.y0), out_pass);
    if (res != LNV_OK) return res;
    r->passes[*out_pass].replay = rp;
    if (i > 0u) {
        res = r2d_replay_composite(r, inner, *out_pass);
        if (res != LNV_OK) return res;
    }
    lnv_r2d_pass_complete_(r, *out_pass);
    if (i > 0u) lnv_r2d_pass_release_(r, inner);
    return LNV_OK;
}

LnvResult lnv_r2d_backdrop_replay_(LnvCanvas *c, const uint32_t *passes, uint32_t count, LnvR2dBox_ area, uint32_t *out_pass)
{
    return r2d_replay(c, passes, count, passes[count - 1u] == 0u && c->load == LNV_GPU_LOAD_CLEAR, area, out_pass);
}

LnvResult lnv_r2d_backdrop_shader_(LnvRender2D *r, LnvR2dShaderRec_ **out)
{
    LnvR2dShaderRec_ *rec = &r->backdrop_shader;
    if (rec->ps.id == 0u) {
        LnvGpuShaderDesc sd;
        LnvResult res = r2d_flt_shader(r, lnv_shader_render2d_backdrop_ps_backdrop(r->caps.shader_format, &sd), &sd, &rec->ps);
        if (res != LNV_OK) return res;
        rec->uniform_size = (uint32_t)sizeof(LnvR2dBackdropParams_);
        (void)snprintf(rec->debug_name, sizeof(rec->debug_name), "render2d.backdrop");
    }
    *out = rec;
    return LNV_OK;
}

LnvResult lnv_r2d_glass_shader_(LnvRender2D *r, LnvR2dShaderRec_ **out)
{
    LnvR2dShaderRec_ *rec = &r->glass_shader;
    if (rec->ps.id == 0u) {
        LnvGpuShaderDesc sd;
        LnvResult res = r2d_flt_shader(r, lnv_shader_render2d_glass_ps_glass(r->caps.shader_format, &sd), &sd, &rec->ps);
        if (res != LNV_OK) return res;
        rec->uniform_size = (uint32_t)sizeof(LnvR2dGlassParams_);
        (void)snprintf(rec->debug_name, sizeof(rec->debug_name), "render2d.glass");
    }
    *out = rec;
    return LNV_OK;
}

/* ---- Execution (lnv_render2d_end) ----------------------------------------------------------------- */

static LnvResult r2d_flt_vertex_shader(LnvRender2D *r)
{
    LnvGpuShaderDesc sd;
    if (r->filter_vs.id != 0u) return LNV_OK;
    return r2d_flt_shader(r, lnv_shader_render2d_filter_vs_filter(r->caps.shader_format, &sd), &sd, &r->filter_vs);
}

static LnvResult r2d_flt_make_pipeline(LnvRender2D *r, LnvGpuShader ps, LnvGpuFormat fmt, const char *name, LnvGpuPipeline *out)
{
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r->filter_vs;
    pd.fragment_shader = ps;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_STRIP;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = name;
    return lnv_gpu_pipeline_create(r->device, &pd, out);
}

/* The pipeline of LNV_FILTER_CUSTOM. */
static LnvResult r2d_flt_effect_pipeline(LnvRender2D *r, const LnvFilterEffect *e, LnvGpuFormat fmt, LnvGpuPipeline *out)
{
    int fi = lnv_r2d_target_format_index_(fmt);
    LnvR2dEffectRec_ *rec;
    LnvResult res;
    uint32_t i;
    if (fi < 0) return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "render2d: unsupported filter target format");
    for (i = 0u; i < r->effect_count && r->effects[i].effect != e; ++i) {}
    if (i == r->effect_count) {
        const LnvGpuShaderDesc *code = r2d_flt_effect_code(e, r->caps.shader_format);
        LnvGpuShaderDesc sd;
        LnvGpuShader ps;
        if (code == NULL) return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "render2d: no filter shaders in this device's format");
        if (r->effect_count == r->effect_cap) {
            uint32_t cap = r->effect_cap == 0u ? 8u : r->effect_cap * 2u;
            size_t old_bytes = (size_t)r->effect_cap * sizeof(*rec), bytes;
            if (cap < r->effect_cap || lnv_mul_overflow_size((size_t)cap, sizeof(*rec), &bytes)) return LNV_ERR_OUT_OF_MEMORY;
            rec = (LnvR2dEffectRec_ *)lnv_realloc(r->alloc, r->effects, old_bytes, bytes, LNV_R2D_ALIGNOF(LnvR2dEffectRec_));
            if (rec == NULL) return LNV_ERR_OUT_OF_MEMORY;
            r->effects = rec;
            r->effect_cap = cap;
        }
        sd = *code;
        if (e->debug_name != NULL) sd.debug_name = e->debug_name;
        memset(&ps, 0, sizeof(ps));
        res = lnv_gpu_shader_create(r->device, &sd, &ps);
        if (res == LNV_ERR_OUT_OF_MEMORY || res == LNV_ERR_DEVICE_LOST) return res;
        rec = &r->effects[r->effect_count++];
        memset(rec, 0, sizeof(*rec));
        rec->effect = e;
        rec->ps = ps;
        rec->refused = res != LNV_OK;
    }
    rec = &r->effects[i];
    if (rec->refused) return LNV_ERR_UNSUPPORTED;
    if (rec->pipelines[fi].id == 0u) {
        res = r2d_flt_vertex_shader(r);
        if (res != LNV_OK) return res;
        res = r2d_flt_make_pipeline(r, rec->ps, fmt, e->debug_name != NULL ? e->debug_name : "render2d.effect", &rec->pipelines[fi]);
        if (res != LNV_OK) {
            rec->refused = res != LNV_ERR_OUT_OF_MEMORY && res != LNV_ERR_DEVICE_LOST;
            return res;
        }
    }
    *out = rec->pipelines[fi];
    return LNV_OK;
}

static LnvResult r2d_flt_pipeline(LnvRender2D *r, LnvR2dFilterShader_ which, LnvGpuFormat fmt, LnvGpuPipeline *out)
{
    LnvGpuShaderFormat sf = r->caps.shader_format;
    int fi = lnv_r2d_target_format_index_(fmt);
    LnvGpuShaderDesc sd;
    LnvResult res;
    if (fi < 0) return lnv_r2d_fail_(r, LNV_ERR_INVALID_ARGUMENT, "render2d: unsupported filter target format");
    if (r->filter_pipelines[which][fi].id != 0u) {
        *out = r->filter_pipelines[which][fi];
        return LNV_OK;
    }
    res = r2d_flt_vertex_shader(r);
    if (res != LNV_OK) return res;
    if (r->filter_ps[which].id == 0u) {
        bool found = false;
        switch (which) {
        case LNV_R2D_FILTER_PS_SAMPLE: found = lnv_shader_render2d_filter_ps_filter_sample(sf, &sd); break;
        case LNV_R2D_FILTER_PS_BLUR: found = lnv_shader_render2d_filter_ps_filter_blur(sf, &sd); break;
        case LNV_R2D_FILTER_PS_MORPH: found = lnv_shader_render2d_filter_ps_filter_morph(sf, &sd); break;
        case LNV_R2D_FILTER_PS_SHADOW: found = lnv_shader_render2d_filter_ps_filter_shadow(sf, &sd); break;
        case LNV_R2D_FILTER_PS_MATRIX: found = lnv_shader_render2d_filter_ps_filter_matrix(sf, &sd); break;
        case LNV_R2D_FILTER_PS_TILE: found = lnv_shader_render2d_filter_ps_filter_tile(sf, &sd); break;
        case LNV_R2D_FILTER_PS_LUT: found = lnv_shader_render2d_filter_ps_filter_lut(sf, &sd); break;
        case LNV_R2D_FILTER_PS_FADE: found = lnv_shader_render2d_filter_ps_filter_fade(sf, &sd); break;
        case LNV_R2D_FILTER_PS_NOISE: found = lnv_shader_render2d_filter_ps_filter_noise(sf, &sd); break;
        case LNV_R2D_FILTER_PS_EDGE: found = lnv_shader_render2d_filter_ps_filter_edge(sf, &sd); break;
        case LNV_R2D_FILTER_PS_BLOOM: found = lnv_shader_render2d_filter_ps_filter_bloom(sf, &sd); break;
        default: found = lnv_shader_render2d_filter_ps_filter_outline(sf, &sd); break;
        }
        res = r2d_flt_shader(r, found, &sd, &r->filter_ps[which]);
        if (res != LNV_OK) return res;
    }
    res = r2d_flt_make_pipeline(r, r->filter_ps[which], fmt, "render2d.filter", &r->filter_pipelines[which][fi]);
    if (res != LNV_OK) return res;
    *out = r->filter_pipelines[which][fi];
    return LNV_OK;
}

LnvResult lnv_r2d_filter_prepare_(LnvRender2D *r, uint64_t *upload_bytes)
{
    uint32_t i;
    for (i = 1u; i < r->pass_count; ++i) {
        LnvR2dPass_ *p = &r->passes[i];
        LnvGpuTransient tr;
        LnvResult res;
        if (!p->active || p->filter == NULL) continue;
        if (p->filter->shader == LNV_R2D_FILTER_PS_EFFECT) {
            res = r2d_flt_effect_pipeline(r, p->filter->effect, p->format, &p->filter->pipeline);
        } else {
            res = r2d_flt_pipeline(r, p->filter->shader, p->format, &p->filter->pipeline);
        }
        if (res != LNV_OK) return res;
        res = lnv_gpu_frame_alloc(r->device, sizeof(LnvR2dFilterParams_), r->caps.uniform_offset_alignment, &tr);
        if (res != LNV_OK) return res;
        memcpy(tr.data, &p->filter->params, sizeof(LnvR2dFilterParams_));
        p->filter->ubuf = tr.buffer;
        p->filter->ubuf_offset = tr.offset;
        *upload_bytes += sizeof(LnvR2dFilterParams_);
    }
    return LNV_OK;
}

void lnv_r2d_filter_draw_(LnvRender2D *r, const LnvR2dFilterDraw_ *d, LnvGpuCommandBuffer *cmd)
{
    LnvGpuBindGroupEntry e[3];
    LnvGpuBindGroupDesc g;
    lnv_gpu_cmd_set_pipeline(cmd, d->pipeline);
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].buffer = d->ubuf;
    e[0].offset = d->ubuf_offset;
    e[0].range = sizeof(LnvR2dFilterParams_);
    g.entries = e;
    g.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &g);
    memset(e, 0, sizeof(e));
    e[0].binding = 0u;
    e[0].texture.id = d->tex0_id;
    e[1].binding = 1u;
    e[1].texture.id = d->tex1_id;
    e[2].binding = 2u;
    e[2].sampler = r->smp_linear;
    g.entries = e;
    g.entry_count = 3u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &g);
    lnv_gpu_cmd_draw(cmd, 4u, 1u, 0u, 0u);
}

void lnv_r2d_filter_destroy_(LnvRender2D *r)
{
    uint32_t i, k;
    for (i = 0u; i < LNV_R2D_FILTER_PS_COUNT; ++i) {
        for (k = 0u; k < LNV_R2D_TARGET_FMT_COUNT; ++k) {
            if (r->filter_pipelines[i][k].id != 0u) lnv_gpu_pipeline_destroy(r->device, r->filter_pipelines[i][k]);
        }
        if (r->filter_ps[i].id != 0u) lnv_gpu_shader_destroy(r->device, r->filter_ps[i]);
    }
    for (i = 0u; i < r->effect_count; ++i) {
        for (k = 0u; k < LNV_R2D_TARGET_FMT_COUNT; ++k) {
            if (r->effects[i].pipelines[k].id != 0u) lnv_gpu_pipeline_destroy(r->device, r->effects[i].pipelines[k]);
        }
        if (r->effects[i].ps.id != 0u) lnv_gpu_shader_destroy(r->device, r->effects[i].ps);
    }
    if (r->effects != NULL) {
        lnv_free(r->alloc, r->effects, (size_t)r->effect_cap * sizeof(LnvR2dEffectRec_), LNV_R2D_ALIGNOF(LnvR2dEffectRec_));
    }
    if (r->filter_vs.id != 0u) lnv_gpu_shader_destroy(r->device, r->filter_vs);
}

#endif /* LNV_RENDER2D_HAS_FILTERS */
