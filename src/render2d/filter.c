/*
 * Lunivect Render2D - layer filter chains (RFC-0029 §3.2, T6-FX-03).
 * SPDX-License-Identifier: MIT
 *
 * push_layer resolves the chain once: lengths become pixels and, walking backwards from the visible
 * clip, every step learns which part of its result is needed. The layer is recorded over exactly the
 * area that can contribute, also outside the clip. pop then appends one pass per GPU step behind the
 * layer's own pass; the last one is composited like an ordinary layer. passes.c says at the end of the
 * canvas which of all these are drawn together.
 *
 * Boxes are in pixels of the main canvas, so they may be negative (content left of or above it).
 */
#include "filter_internal.h"

#include "shaders/generated/render2d_filter.h"
#if LNV_RENDER2D_HAS_FILTERS
#  include "shaders/generated/render2d_backdrop.h"
#  include "shaders/generated/render2d_glass.h"
#endif

/* Whether `code` belongs to a filter of this kind. */
static bool r2d_flt_has_code(LnvFilterCode code, LnvFilterKind kind, const char **out_why)
{
    if (code != NULL && ((const LnvR2dFilterPart_ *)code())->kind == kind) return true;
    *out_why = kind == LNV_FILTER_COLOR_LUT ? "not made with lnv_filter_color_lut()"
                                            : (kind == LNV_FILTER_OUTLINE ? "not made with lnv_filter_outline()"
                                                                          : "not made with lnv_filter_bloom()");
    return false;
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
                if (!r2d_flt_has_code(op->u.lut.code, op->kind, out_why)) return LNV_ERR_INVALID_ARGUMENT;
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
            if (ok && !r2d_flt_has_code(op->u.outline.code, op->kind, out_why)) return LNV_ERR_INVALID_ARGUMENT;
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
            if (ok && !r2d_flt_has_code(op->u.bloom.code, op->kind, out_why)) return LNV_ERR_INVALID_ARGUMENT;
            break;
        case LNV_FILTER_CUSTOM: {
            const struct LnvR2dCustomHooks_ *hooks = (const struct LnvR2dCustomHooks_ *)op->u.custom.internal;
            LnvResult res = LNV_ERR_INVALID_ARGUMENT;
            if (hooks != NULL) res = hooks->check(r, &op->u.custom, out_why);
            else *out_why = "not made with lnv_filter_custom()";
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

/* ---- What lnv_render2d_output needs too, also in a build without filters ------------------------------ */

static LnvResult r2d_flt_shader(LnvRender2D *r, bool found, const LnvGpuShaderDesc *sd, LnvGpuShader *out)
{
    if (!found) return lnv_r2d_fail_(r, LNV_ERR_UNSUPPORTED, "render2d: no filter shaders in this device's format");
    return lnv_gpu_shader_create(r->device, sd, out);
}

LnvResult lnv_r2d_flt_vertex_shader_(LnvRender2D *r)
{
    LnvGpuShaderDesc sd;
    if (r->filter_vs.id != 0u) return LNV_OK;
    return r2d_flt_shader(r, lnv_shader_render2d_filter_vs_filter(r->caps.shader_format, &sd), &sd, &r->filter_vs);
}

LnvResult lnv_r2d_flt_make_pipeline_(LnvRender2D *r, LnvGpuShader ps, LnvGpuFormat fmt, const char *name, LnvGpuPipeline *out)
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

#if LNV_RENDER2D_HAS_FILTERS

#  define R2D_MIN_SIGMA 0.05f        /* below this a Gaussian changes no 8-bit value */
#  define R2D_BLUR_MAX_TEXELS 5.0f   /* larger sigmas are blurred on a coarser grid */
#  define R2D_BLUR_MAX_RADIUS 15     /* 3 sigma, in texels */
#  define R2D_MORPH_STEP 16.0f       /* radius of one dilation or erosion pass */

/* ---- Resolving a chain --------------------------------------------------------------------------- */

/* NaN (from a transform that overflows) becomes `lo`. */
static float r2d_flt_clamp(float v, float lo, float hi) { return v > lo ? (v < hi ? v : hi) : lo; }

/* Half extents along the pixel axes of an ellipse (rx, ry) under the linear part of `m`: exact for
 * axis-aligned transforms and quarter turns, and for circles under any rotation. */
void lnv_r2d_flt_scale_radii_(const LnvMat3 *m, float rx, float ry, float max, float *out_x, float *out_y)
{
    float ax = m->m[0] * rx, cx = m->m[3] * ry, by = m->m[1] * rx, dy = m->m[4] * ry;
    *out_x = r2d_flt_clamp(sqrtf(ax * ax + cx * cx), 0.0f, max);
    *out_y = r2d_flt_clamp(sqrtf(by * by + dy * dy), 0.0f, max);
}

void lnv_r2d_flt_scale_sigma_(const LnvMat3 *m, float sx, float sy, LnvR2dFilterStep_ *s)
{
    lnv_r2d_flt_scale_radii_(m, sx, sy, LNV_FILTER_MAX_SIGMA_PX, &s->sigma_x, &s->sigma_y);
    if (s->sigma_x < R2D_MIN_SIGMA) s->sigma_x = 0.0f;
    if (s->sigma_y < R2D_MIN_SIGMA) s->sigma_y = 0.0f;
}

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
static bool r2d_flt_resolve_step(LnvRender2D *r, const LnvFilterOp *op, const LnvMat3 *phys, bool linear,
                                 LnvR2dFilterStep_ *s)
{
    float scale = sqrtf(fabsf(phys->m[0] * phys->m[4] - phys->m[3] * phys->m[1]));   /* of lengths, on average */
    memset(s, 0, sizeof(*s));
    s->kind = op->kind;
    switch (op->kind) {
    case LNV_FILTER_GAUSSIAN_BLUR:
        lnv_r2d_flt_scale_sigma_(phys, op->u.blur.sigma_x, op->u.blur.sigma_y, s);
        s->mode = op->u.blur.tile_mode;
        return s->sigma_x > 0.0f || s->sigma_y > 0.0f;
    case LNV_FILTER_DROP_SHADOW:
    case LNV_FILTER_INNER_SHADOW: {
        const LnvFilterShadow *sh = &op->u.shadow;
        const float limit = (float)LNV_R2D_BOX_LIMIT;
        r2d_flt_stored_color(sh->color, linear, r2d_flt_clamp(sh->intensity, 0.0f, 1000.0f), s->color);   /* a half float holds 65504 */
        lnv_r2d_flt_scale_sigma_(phys, sh->sigma, sh->sigma, s);
        lnv_r2d_flt_scale_radii_(phys, sh->spread, sh->spread, LNV_FILTER_MAX_RADIUS_PX, &s->radius_x, &s->radius_y);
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
        lnv_r2d_flt_scale_radii_(phys, op->u.morphology.radius_x, op->u.morphology.radius_y, LNV_FILTER_MAX_RADIUS_PX, &s->radius_x,
                    &s->radius_y);
        s->erode = op->u.morphology.radius_x < 0.0f || op->u.morphology.radius_y < 0.0f;
        return s->radius_x > 0.0f || s->radius_y > 0.0f;
    case LNV_FILTER_COLOR_LUT: {
        LnvGpuTextureDesc td;
        if (lnv_gpu_texture_desc(r->device, op->u.lut.texture, &td) != LNV_OK) return false;   /* checked before */
        r->filter_lut = (const LnvR2dFilterPart_ *)op->u.lut.code();
        s->mode = op->u.lut.mode;
        s->p.lut.tex_id = op->u.lut.texture.id;
        s->p.lut.tex_w = td.width;
        s->p.lut.tex_h = td.height;
        s->p.lut.amount = r2d_flt_clamp(op->u.lut.amount, 0.0f, 1.0f);
        return s->p.lut.amount > 0.0f;
    }
    case LNV_FILTER_OUTLINE:
        r->filter_outline = (const LnvR2dFilterPart_ *)op->u.outline.code();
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
        r->filter_bloom = (const LnvR2dFilterPart_ *)op->u.bloom.code();
        r2d_flt_resolve_bloom(&op->u.bloom, phys, scale, linear, s);
        return s->p.bloom.levels > 0u || s->mode != 0u;
    case LNV_FILTER_CUSTOM:
        return true;   /* the rest: LnvR2dCustomHooks_::resolve */
    default:
        return false;
    }
}

/* Set by r2d_flt_resolve_step(). */
static const LnvR2dFilterPart_ *r2d_flt_part_of(const LnvRender2D *r, LnvFilterKind kind)
{
    return kind == LNV_FILTER_COLOR_LUT ? r->filter_lut : (kind == LNV_FILTER_OUTLINE ? r->filter_outline : r->filter_bloom);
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
LnvR2dBox_ lnv_r2d_flt_blur_input_(const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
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
        if (s->mode == LNV_FILTER_TILE_REPEAT) {
            /* Only axes where blur reach crosses an edge need the opposite side of `extent` (KI-2243). */
            LnvR2dBox_ in = lnv_r2d_flt_blur_input_(s, out);
            if (in.x0 < extent.x0 || in.x1 > extent.x1) {
                in.x0 = extent.x0;
                in.x1 = extent.x1;
            }
            if (in.y0 < extent.y0 || in.y1 > extent.y1) {
                in.y0 = extent.y0;
                in.y1 = extent.y1;
            }
            return in;
        }
        if (s->mode != LNV_FILTER_TILE_DECAL) return lnv_r2d_flt_blur_input_(s, out);   /* complete: r2d_flt_tile can be skipped */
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
        if (s->p.custom->whole) return extent;   /* r2d_flt_whole_extent */
        out = r2d_flt_box_grow(out, mx, my);
        return s->sigma_x > 0.0f || s->sigma_y > 0.0f ? lnv_r2d_flt_blur_input_(s, out) : out;
    default:
        return out;
    }
}

/* What a shader that looks at all of `extent` gets for `out` of its result. The layer of a picture that is shown at 16 times its size would
 * take gigabytes, on a canvas of any size: beyond what always fits only what lies around `out` is there. */
static LnvR2dBox_ r2d_flt_whole_extent(LnvR2dBox_ out, LnvR2dBox_ extent)
{
    LnvR2dBox_ b = extent;
    int64_t most = 4 * r2d_flt_box_area(out);
    float w, h, m;
    if (most < 4096LL * 2160LL) most = 4096LL * 2160LL;
    if (r2d_flt_box_area(extent) <= most || r2d_flt_box_empty(out)) return extent;
    w = (float)(out.x1 - out.x0);
    h = (float)(out.y1 - out.y0);
    m = 0.25f * (sqrtf((w - h) * (w - h) + 4.0f * (float)most) - (w + h));   /* (w + 2 m) (h + 2 m) = most */
    b = r2d_flt_box_intersect(r2d_flt_box_grow(out, (int32_t)m, (int32_t)m), extent);
    /* A side that ends early leaves room for the other. */
    if (b.x1 - b.x0 < (int32_t)(w + 2.0f * m) - 1) {
        m = 0.5f * ((float)most / (float)(b.x1 - b.x0) - h);
        b.y0 = out.y0 - (int32_t)lnv_minf(m, (float)LNV_R2D_BOX_LIMIT);
        b.y1 = out.y1 + (int32_t)lnv_minf(m, (float)LNV_R2D_BOX_LIMIT);
    } else if (b.y1 - b.y0 < (int32_t)(h + 2.0f * m) - 1) {
        m = 0.5f * ((float)most / (float)(b.y1 - b.y0) - w);
        b.x0 = out.x0 - (int32_t)lnv_minf(m, (float)LNV_R2D_BOX_LIMIT);
        b.x1 = out.x1 + (int32_t)lnv_minf(m, (float)LNV_R2D_BOX_LIMIT);
    }
    return r2d_flt_box_intersect(b, extent);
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
    bool linear = lnv_r2d_is_linear_(c, c->target_format), tiled = false;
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
    memset(ch, 0, sizeof(*ch));
    for (i = 0u; i < count; ++i) {
        if (!r2d_flt_resolve_step(r, &ops[i], &m, linear, &ch->steps[n])) continue;
        if (ch->steps[n].kind == LNV_FILTER_GAUSSIAN_BLUR && ch->steps[n].mode != LNV_FILTER_TILE_DECAL) tiled = true;
        if (ch->steps[n].kind == LNV_FILTER_CUSTOM) {
            bool used;
            const struct LnvR2dCustomHooks_ *hooks = (const struct LnvR2dCustomHooks_ *)ops[i].u.custom.internal;
            LnvResult res = hooks->resolve(c, &ops[i].u.custom, &m, box, clip, &ch->steps[n], &used);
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
        if (s->kind == LNV_FILTER_CUSTOM && s->p.custom->whole) s->extent = r2d_flt_whole_extent(need, s->extent);
        need = r2d_flt_box_intersect(r2d_flt_step_need(s, need, s->extent), s->extent);
    }
    /* KI-2243: when a REPEAT Gaussian blur crosses an edge of a much larger layer extent, record the layer
     * into a replay_only pass over the full extent (0 VRAM) and stitch only the visible + opposite-edge strips
     * into `strip_box` at filter emission time instead of allocating the whole extent. */
    if (root == NULL && !r2d_flt_box_empty(need)) {
        for (i = 0u; i < n; ++i) {
            const LnvR2dFilterStep_ *s = &ch->steps[i];
            if (s->kind == LNV_FILTER_GAUSSIAN_BLUR && s->mode == LNV_FILTER_TILE_REPEAT) {
                LnvR2dBox_ ext = s->extent;
                LnvR2dBox_ in_box = lnv_r2d_flt_blur_input_(s, s->need);
                int64_t ext_w = (int64_t)ext.x1 - (int64_t)ext.x0;
                int64_t ext_h = (int64_t)ext.y1 - (int64_t)ext.y0;
                int64_t in_w = (int64_t)in_box.x1 - (int64_t)in_box.x0;
                int64_t in_h = (int64_t)in_box.y1 - (int64_t)in_box.y0;
                bool cross_x = in_box.x0 < ext.x0 || in_box.x1 > ext.x1;
                bool cross_y = in_box.y0 < ext.y0 || in_box.y1 > ext.y1;
                bool stitch_x = cross_x && in_w < ext_w;
                bool stitch_y = cross_y && in_h < ext_h;
                if ((stitch_x || stitch_y) && ext_w > 0 && ext_h > 0) {
                    LnvR2dBox_ sb;
                    int64_t sb_w, sb_h, need_w = (int64_t)need.x1 - (int64_t)need.x0, need_h = (int64_t)need.y1 - (int64_t)need.y0;
                    sb.x0 = stitch_x ? in_box.x0 : (cross_x ? ext.x0 : in_box.x0);
                    sb.x1 = stitch_x ? in_box.x1 : (cross_x ? ext.x1 : in_box.x1);
                    sb.y0 = stitch_y ? in_box.y0 : (cross_y ? ext.y0 : in_box.y0);
                    sb.y1 = stitch_y ? in_box.y1 : (cross_y ? ext.y1 : in_box.y1);
                    sb_w = (int64_t)sb.x1 - (int64_t)sb.x0;
                    sb_h = (int64_t)sb.y1 - (int64_t)sb.y0;
                    if (sb_w > 0 && sb_h > 0 && sb_w <= (int64_t)r->caps.max_texture_2d &&
                        sb_h <= (int64_t)r->caps.max_texture_2d &&
                        (need_w > (int64_t)r->caps.max_texture_2d || need_h > (int64_t)r->caps.max_texture_2d ||
                         (r2d_flt_box_area(need) > 512LL * 512LL && r2d_flt_box_area(need) > 4 * r2d_flt_box_area(sb)))) {
                        uint32_t j;
                        ch->repeat_strips = true;
                        ch->repeat_step = i;
                        ch->strip_box = sb;
                        ch->repeat_extent = ext;
                        for (j = 0u; j < i; ++j) {
                            ch->steps[j].need = sb;
                            ch->steps[j].extent = sb;
                        }
                        *out_layer = ext;
                        *out_chain = ch;
                        return LNV_OK;
                    }
                }
                break;
            }
            /* Only position-independent color filters may precede a strip-stitched REPEAT blur. */
            if (s->kind != LNV_FILTER_COLOR_MATRIX && s->kind != LNV_FILTER_COLOR_LUT) break;
        }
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
LnvR2dFilterImage_ lnv_r2d_flt_pass_(LnvR2dFilterBuilder_ *b, LnvR2dFilterShader_ shader, LnvR2dBox_ box, int32_t nx, int32_t ny,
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
    d->params.size[3] = r->canvas.extended ? 1.0f : 0.0f;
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

static void r2d_flt_set_tile_rows(LnvR2dFilterRows_ *rows, const LnvR2dFilterImage_ *src, LnvR2dBox_ edge, uint32_t mode)
{
    if (mode == LNV_FILTER_TILE_DECAL || r2d_flt_box_empty(edge)) return;
    rows->v[7][0] = (float)(edge.x0 - src->box.x0) / (float)src->tex_w;
    rows->v[7][1] = (float)(edge.y0 - src->box.y0) / (float)src->tex_h;
    rows->v[7][2] = (float)(edge.x1 - src->box.x0) / (float)src->tex_w;
    rows->v[7][3] = (float)(edge.y1 - src->box.y0) / (float)src->tex_h;
    rows->v[8][0] = (float)mode;
    rows->v[8][1] = 0.5f / (float)src->tex_w;
    rows->v[8][2] = 0.5f / (float)src->tex_h;
}

/*
 * Blur `src` (only its coverage, if `coverage`) for the pixels of `out`. When `tile_step` is non-NULL
 * and its mode is not DECAL, the edge continuation happens inside the first downsample pass that fits in
 * max_texture_2d or directly inside the 1:1 blur passes so edges are never truncated by max_texture_2d (KI-306).
 * The result may be on a coarser grid; it then has one more cell around `out` for bilinear enlargement.
 */
static LnvR2dFilterImage_ r2d_flt_blur_ex(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, float sigma_x, float sigma_y,
                                          LnvR2dBox_ out, bool coverage, const LnvR2dFilterStep_ *tile_step)
{
    int32_t nx = r2d_flt_blur_grid(sigma_x), ny = r2d_flt_blur_grid(sigma_y);
    float cell_x = r2d_flt_blur_grid_sigma(sigma_x, nx), cell_y = r2d_flt_blur_grid_sigma(sigma_y, ny);
    LnvR2dBox_ used = r2d_flt_box_grow(out, sigma_x > 0.0f ? r2d_flt_blur_reach(sigma_x) + 2 * nx : 0,
                                       sigma_y > 0.0f ? r2d_flt_blur_reach(sigma_y) + 2 * ny : 0);
    LnvR2dBox_ dst = r2d_flt_box_grow(r2d_flt_box_reduce(out, nx, ny), nx > 1 ? 1 : 0, ny > 1 ? 1 : 0);
    uint32_t mode = tile_step != NULL ? tile_step->mode : LNV_FILTER_TILE_DECAL;
    LnvR2dBox_ edge = mode != LNV_FILTER_TILE_DECAL ? r2d_flt_box_intersect(tile_step->extent, src.box) : src.box;
    LnvR2dBox_ used_px = r2d_flt_box_reduce(used, nx, ny);
    bool tile_x, tile_y;
    LnvR2dFilterRows_ rows;
    LnvR2dFilterImage_ cur = src, next;
    used_px.x0 *= nx;
    used_px.x1 *= nx;
    used_px.y0 *= ny;
    used_px.y1 *= ny;
    if (r2d_flt_box_empty(edge)) mode = LNV_FILTER_TILE_DECAL;
    tile_x = mode != LNV_FILTER_TILE_DECAL && sigma_x > 0.0f && (used_px.x0 < edge.x0 || used_px.x1 > edge.x1);
    tile_y = mode != LNV_FILTER_TILE_DECAL && sigma_y > 0.0f && (used_px.y0 < edge.y0 || used_px.y1 > edge.y1);
    while (b->result == LNV_OK && (cur.nx < nx || cur.ny < ny)) {
        int32_t fx = nx / cur.nx, fy = ny / cur.ny;
        int32_t next_nx, next_ny;
        LnvR2dBox_ have = cur.box, box;
        bool use_tile = false;
        if (fx > 4) fx = 4;
        if (fy > 4) fy = 4;
        next_nx = cur.nx * fx;
        next_ny = cur.ny * fy;
        have.x0 *= cur.nx;
        have.x1 *= cur.nx;
        have.y0 *= cur.ny;
        have.y1 *= cur.ny;
        have = r2d_flt_box_intersect(have, used);
        if (!tile_x && !tile_y && r2d_flt_box_empty(have)) break;   /* nothing of the image reaches `out` */
        box = r2d_flt_box_reduce(have, next_nx, next_ny);
        memset(&rows, 0, sizeof(rows));
        if (tile_x || tile_y) {
            LnvR2dBox_ red_used = r2d_flt_box_reduce(used, next_nx, next_ny);
            LnvR2dBox_ red_edge = r2d_flt_box_reduce(edge, next_nx, next_ny);
            LnvR2dBox_ cur_edge = r2d_flt_box_reduce(edge, cur.nx, cur.ny);
            LnvR2dBox_ pass_edge = cur.box;
            bool clear_x = false, clear_y = false;
            if (tile_x) {
                pass_edge.x0 = cur_edge.x0;
                pass_edge.x1 = cur_edge.x1;
                if ((uint32_t)(red_used.x1 - red_used.x0) <= b->r->caps.max_texture_2d) {
                    box.x0 = red_used.x0;
                    box.x1 = red_used.x1;
                    use_tile = true;
                    clear_x = true;
                } else {
                    LnvR2dBox_ lim = mode == LNV_FILTER_TILE_REPEAT ? red_edge : r2d_flt_box_intersect(red_used, red_edge);
                    box.x0 = lim.x0;
                    box.x1 = lim.x1;
                    if (fx > 1 && (red_edge.x0 * next_nx < edge.x0 || red_edge.x1 * next_nx > edge.x1)) use_tile = true;
                }
            }
            if (tile_y) {
                pass_edge.y0 = cur_edge.y0;
                pass_edge.y1 = cur_edge.y1;
                if ((uint32_t)(red_used.y1 - red_used.y0) <= b->r->caps.max_texture_2d) {
                    box.y0 = red_used.y0;
                    box.y1 = red_used.y1;
                    use_tile = true;
                    clear_y = true;
                } else {
                    LnvR2dBox_ lim = mode == LNV_FILTER_TILE_REPEAT ? red_edge : r2d_flt_box_intersect(red_used, red_edge);
                    box.y0 = lim.y0;
                    box.y1 = lim.y1;
                    if (fy > 1 && (red_edge.y0 * next_ny < edge.y0 || red_edge.y1 * next_ny > edge.y1)) use_tile = true;
                }
            }
            if (use_tile) r2d_flt_set_tile_rows(&rows, &cur, pass_edge, mode);
            if (clear_x) tile_x = false;
            if (clear_y) tile_y = false;
        }
        if (r2d_flt_box_empty(box)) break;
        /* The new cell's centre is a corner of four old ones: one bilinear tap averages 2 x 2, four 4 x 4. */
        rows.v[0][0] = fx == 4 ? 1.0f / (float)cur.tex_w : 0.0f;
        rows.v[0][1] = fy == 4 ? 1.0f / (float)cur.tex_h : 0.0f;
        rows.v[0][2] = (fx == 4 || fy == 4) ? 1.0f : 0.0f;
        rows.v[0][3] = (coverage && !cur.coverage) ? 1.0f : 0.0f;
        next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_SAMPLE, box, next_nx, next_ny, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
        cur = next;
    }
    if (cell_x > 0.0f && b->result == LNV_OK) {
        LnvR2dBox_ lines = r2d_flt_box_reduce(used, nx, ny);   /* the rows the vertical pass reads */
        lines.x0 = dst.x0;
        lines.x1 = dst.x1;
        if (tile_y) {
            LnvR2dBox_ ce = r2d_flt_box_reduce(edge, cur.nx, cur.ny);
            if (mode == LNV_FILTER_TILE_REPEAT) {
                lines.y0 = ce.y0;
                lines.y1 = ce.y1;
            } else {
                if (lines.y0 < ce.y0) lines.y0 = ce.y0;
                if (lines.y1 > ce.y1) lines.y1 = ce.y1;
            }
        } else {
            if (lines.y0 < cur.box.y0) lines.y0 = cur.box.y0;
            if (lines.y1 > cur.box.y1) lines.y1 = cur.box.y1;
        }
        if (r2d_flt_box_empty(lines)) lines = dst;
        r2d_flt_blur_kernel(cell_x, 1.0f / (float)cur.tex_w, 0.0f, coverage && !cur.coverage, &rows);
        if (tile_x) {
            LnvR2dBox_ h_edge = cur.box;
            LnvR2dBox_ ce = r2d_flt_box_reduce(edge, cur.nx, cur.ny);
            h_edge.x0 = ce.x0;
            h_edge.x1 = ce.x1;
            r2d_flt_set_tile_rows(&rows, &cur, h_edge, mode);
            tile_x = false;
        }
        next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_BLUR, lines, nx, ny, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
        cur = next;
    }
    if (cell_y > 0.0f && b->result == LNV_OK) {
        r2d_flt_blur_kernel(cell_y, 0.0f, 1.0f / (float)cur.tex_h, coverage && !cur.coverage, &rows);
        if (tile_y) {
            LnvR2dBox_ v_edge = cur.box;
            LnvR2dBox_ ce = r2d_flt_box_reduce(edge, cur.nx, cur.ny);
            if (ce.y0 > v_edge.y0) v_edge.y0 = ce.y0;
            if (ce.y1 < v_edge.y1) v_edge.y1 = ce.y1;
            r2d_flt_set_tile_rows(&rows, &cur, v_edge, mode);
            tile_y = false;
        }
        next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_BLUR, dst, nx, ny, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
        cur = next;
    }
    return cur;
}

LnvR2dFilterImage_ lnv_r2d_flt_blur_(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, float sigma_x, float sigma_y, LnvR2dBox_ out, bool coverage)
{
    return r2d_flt_blur_ex(b, src, sigma_x, sigma_y, out, coverage, NULL);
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
            next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_MORPH, box, 1, 1, coverage, &cur, NULL, 0.0f, 0.0f, &rows);
            cur = next;
        }
    }
    return cur;
}

/* Continue the image past its edges over everything the blur of `out` reads. */
LnvR2dFilterImage_ lnv_r2d_flt_tile_(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ src, const LnvR2dFilterStep_ *s, LnvR2dBox_ input)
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
    next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_TILE, input, 1, 1, false, &src, NULL, 0.0f, 0.0f, &rows);
    return next;
}

static LnvR2dFilterImage_ r2d_flt_shadow(LnvR2dFilterBuilder_ *b, LnvR2dFilterImage_ image, const LnvR2dFilterStep_ *s, LnvR2dBox_ out)
{
    LnvR2dBox_ from = r2d_flt_box_shift(out, -s->offset_x, -s->offset_y);   /* where the shadow of `out` comes from */
    bool spread = s->radius_x > 0.0f || s->radius_y > 0.0f, blur = s->sigma_x > 0.0f || s->sigma_y > 0.0f;
    LnvR2dFilterImage_ cov = image, next;
    LnvR2dFilterRows_ rows;
    if (spread) {
        LnvR2dBox_ grown = r2d_flt_box_grow(image.box, s->erode ? 0 : (int32_t)ceilf(s->radius_x), s->erode ? 0 : (int32_t)ceilf(s->radius_y));
        grown = r2d_flt_box_intersect(grown, blur ? lnv_r2d_flt_blur_input_(s, from) : from);
        if (r2d_flt_box_empty(grown)) {
            grown = from;
            grown.x1 = grown.x0 + 1;   /* the shape is out of reach: one empty pixel stands for it */
            grown.y1 = grown.y0 + 1;
        }
        cov = r2d_flt_morph(b, cov, s, grown, true);
    }
    /* A shape out of reach needs no blur: all of `from` lies outside of it and reads as empty. */
    if (blur && !r2d_flt_box_empty(r2d_flt_box_intersect(cov.box, lnv_r2d_flt_blur_input_(s, from)))) {
        cov = lnv_r2d_flt_blur_(b, cov, s->sigma_x, s->sigma_y, from, true);
    }
    memset(&rows, 0, sizeof(rows));
    memcpy(rows.v[0], s->color, sizeof(rows.v[0]));
    rows.v[1][0] = s->kind == LNV_FILTER_INNER_SHADOW ? 2.0f : (s->mode != 0u ? 1.0f : 0.0f);
    rows.v[1][1] = cov.coverage ? 0.0f : 1.0f;
    next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_SHADOW, out, 1, 1, false, &image, &cov, -s->offset_x, -s->offset_y, &rows);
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

/* Stitch the visible region and opposite-edge wrap strips of a replay_only layer pass into one compact pass (KI-2243). */
static LnvResult r2d_flt_stitch_repeat(LnvRender2D *r, uint32_t layer_pass, LnvR2dBox_ sb, LnvR2dBox_ ext, uint32_t *out_pass)
{
    const LnvR2dPass_ *lp = &r->passes[layer_pass];
    LnvR2dReplay_ *rp;
    LnvResult res;
    int32_t rx0[2], rx1[2], sx[2], ry0[2], ry1[2], sy[2];
    uint32_t nx = 0u, ny = 0u, ix, iy;
    int32_t ext_w = ext.x1 - ext.x0, ext_h = ext.y1 - ext.y0;
    int32_t mx0 = sb.x0 > ext.x0 ? sb.x0 : ext.x0, mx1 = sb.x1 < ext.x1 ? sb.x1 : ext.x1;
    int32_t my0 = sb.y0 > ext.y0 ? sb.y0 : ext.y0, my1 = sb.y1 < ext.y1 ? sb.y1 : ext.y1;

    if (mx1 > mx0) {
        rx0[nx] = mx0; rx1[nx] = mx1; sx[nx] = 0; nx++;
    }
    if (sb.x0 < ext.x0) {
        rx0[nx] = sb.x0; rx1[nx] = ext.x0 < sb.x1 ? ext.x0 : sb.x1; sx[nx] = ext_w; nx++;
    } else if (sb.x1 > ext.x1) {
        rx0[nx] = ext.x1 > sb.x0 ? ext.x1 : sb.x0; rx1[nx] = sb.x1; sx[nx] = -ext_w; nx++;
    }
    if (my1 > my0) {
        ry0[ny] = my0; ry1[ny] = my1; sy[ny] = 0; ny++;
    }
    if (sb.y0 < ext.y0) {
        ry0[ny] = sb.y0; ry1[ny] = ext.y0 < sb.y1 ? ext.y0 : sb.y1; sy[ny] = ext_h; ny++;
    } else if (sb.y1 > ext.y1) {
        ry0[ny] = ext.y1 > sb.y0 ? ext.y1 : sb.y0; ry1[ny] = sb.y1; sy[ny] = -ext_h; ny++;
    }

    rp = (LnvR2dReplay_ *)lnv_arena_alloc(&r->frame_arena, sizeof(*rp), LNV_R2D_ALIGNOF(LnvR2dReplay_));
    if (rp == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(rp, 0, sizeof(*rp));
    for (iy = 0u; iy < ny; ++iy) {
        for (ix = 0u; ix < nx; ++ix) {
            if (rx1[ix] <= rx0[ix] || ry1[iy] <= ry0[iy]) continue;
            rp->segs[rp->count].pass = layer_pass;
            rp->segs[rp->count].item_count = lp->item_count;
            rp->segs[rp->count].shift_x = sx[ix];
            rp->segs[rp->count].shift_y = sy[iy];
            rp->segs[rp->count].has_clip = true;
            rp->segs[rp->count].clip[0] = (uint32_t)(rx0[ix] - sb.x0);
            rp->segs[rp->count].clip[1] = (uint32_t)(ry0[iy] - sb.y0);
            rp->segs[rp->count].clip[2] = (uint32_t)(rx1[ix] - rx0[ix]);
            rp->segs[rp->count].clip[3] = (uint32_t)(ry1[iy] - ry0[iy]);
            rp->count++;
        }
    }
    res = lnv_r2d_pass_acquire_(r, lp->format, false, sb.x0, sb.y0, (uint32_t)(sb.x1 - sb.x0),
                                (uint32_t)(sb.y1 - sb.y0), out_pass);
    if (res != LNV_OK) return res;
    r->passes[*out_pass].replay = rp;
    lnv_r2d_pass_complete_(r, *out_pass);
    return LNV_OK;
}

LnvResult lnv_r2d_filter_emit_(LnvCanvas *c, const LnvR2dFilterChain_ *ch, uint32_t layer_pass, LnvR2dFilterOut_ *result)
{
    LnvRender2D *r = c->r2d;
    const LnvR2dPass_ *lp;
    LnvR2dFilterRows_ rows;
    LnvR2dFilterBuilder_ b;
    LnvR2dFilterImage_ cur;
    LnvR2dBox_ shown;
    uint32_t i;
    if (ch->repeat_strips) {
        uint32_t stitched = 0u;
        LnvResult sr = r2d_flt_stitch_repeat(r, layer_pass, ch->strip_box, ch->repeat_extent, &stitched);
        if (sr != LNV_OK) return sr;
        layer_pass = stitched;
    }
    lp = &r->passes[layer_pass];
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
        LnvR2dFilterStep_ st_local;
        LnvR2dBox_ out;
        LnvR2dFilterImage_ next;
        if (ch->repeat_strips && i == ch->repeat_step) {
            st_local = *s;
            if (ch->strip_box.x0 < ch->repeat_extent.x0 || ch->strip_box.x1 > ch->repeat_extent.x1) {
                st_local.extent.x0 = ch->strip_box.x0;
                st_local.extent.x1 = ch->strip_box.x1;
            }
            if (ch->strip_box.y0 < ch->repeat_extent.y0 || ch->strip_box.y1 > ch->repeat_extent.y1) {
                st_local.extent.y0 = ch->strip_box.y0;
                st_local.extent.y1 = ch->strip_box.y1;
            }
            s = &st_local;
        }
        out = r2d_flt_box_intersect(s->need, r2d_flt_step_extent(s, cur.box));
        if (r2d_flt_box_empty(out)) {   /* nothing of it is visible */
            return LNV_OK;
        }
        memset(&rows, 0, sizeof(rows));
        switch (s->kind) {
        case LNV_FILTER_GAUSSIAN_BLUR:
            next = r2d_flt_blur_ex(&b, cur, s->sigma_x, s->sigma_y, out, false, s->mode != LNV_FILTER_TILE_DECAL ? s : NULL);
            /* A coarse result is enlarged by whoever reads it: the parent, unless another step follows. */
            if (b.result == LNV_OK && (next.nx > 1 || next.ny > 1) && i + 1u < ch->count) {
                LnvR2dFilterImage_ full = lnv_r2d_flt_pass_(&b, LNV_R2D_FILTER_PS_SAMPLE, out, 1, 1, false, &next, NULL, 0.0f, 0.0f, &rows);
                next = full;
            }
            break;
        case LNV_FILTER_DROP_SHADOW:
        case LNV_FILTER_INNER_SHADOW:
            next = r2d_flt_shadow(&b, cur, s, out);
            break;
        case LNV_FILTER_MORPHOLOGY:
            if (s->mode == LNV_FILTER_TILE_CLAMP) {   /* a backdrop: the last pixels repeat, as for a blur */
                cur = lnv_r2d_flt_tile_(&b, cur, s, r2d_flt_box_grow(out, (int32_t)ceilf(s->radius_x), (int32_t)ceilf(s->radius_y)));
            }
            next = r2d_flt_morph(&b, cur, s, out, false);
            break;
        case LNV_FILTER_OUTLINE:
        case LNV_FILTER_BLOOM:
            next = r2d_flt_part_of(r, s->kind)->draw(&b, cur, s, out);
            break;
        case LNV_FILTER_CUSTOM:
            next = s->p.custom->hooks->draw(&b, cur, s, out);
            break;
        default: {
            LnvR2dFilterShader_ shader = r2d_flt_pixel_rows(s, out, lnv_r2d_is_linear_(c, b.color_format), &rows);
            LnvR2dFilterImage_ table;
            memset(&table, 0, sizeof(table));
            if (s->kind == LNV_FILTER_COLOR_LUT) {
                table.tex_id = s->p.lut.tex_id;
                table.tex_w = s->p.lut.tex_w;
                table.tex_h = s->p.lut.tex_h;
                table.nx = table.ny = 1;
            }
            next = lnv_r2d_flt_pass_(&b, shader, out, 1, 1, false, &cur, s->kind == LNV_FILTER_COLOR_LUT ? &table : NULL, 0.0f, 0.0f, &rows);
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
    item.inst.meta[1] = lnv_r2d_is_stored_(&r->canvas, p->format, p->format) ? 1.0f : 0.0f;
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
    res = lnv_r2d_flt_vertex_shader_(r);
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
        case LNV_R2D_FILTER_PS_LUT: found = r->filter_lut->shader(which, sf, &sd); break;
        case LNV_R2D_FILTER_PS_FADE: found = lnv_shader_render2d_filter_ps_filter_fade(sf, &sd); break;
        case LNV_R2D_FILTER_PS_NOISE: found = lnv_shader_render2d_filter_ps_filter_noise(sf, &sd); break;
        case LNV_R2D_FILTER_PS_BLOOM: found = r->filter_bloom->shader(which, sf, &sd); break;
        default: found = r->filter_outline->shader(which, sf, &sd); break;
        }
        res = r2d_flt_shader(r, found, &sd, &r->filter_ps[which]);
        if (res != LNV_OK) return res;
    }
    res = lnv_r2d_flt_make_pipeline_(r, r->filter_ps[which], fmt, "render2d.filter", &r->filter_pipelines[which][fi]);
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
            res = p->filter->custom->hooks->pipeline(r, p->filter->custom->effect, p->format, &p->filter->pipeline);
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

void lnv_r2d_filter_move_(LnvR2dFilterDraw_ *d, uint32_t which, float kx, float ky, float ox, float oy)
{
    float *uv = which == 0u ? d->params.uv0 : d->params.uv1, *lim = which == 0u ? d->params.lim0 : d->params.lim1;
    float (*v)[4] = d->params.rows.v;
    uint32_t i;
    for (i = 0u; i < 4u; ++i) {
        uv[i] *= (i & 1u) != 0u ? ky : kx;
        lim[i] *= (i & 1u) != 0u ? ky : kx;
    }
    v[LNV_R2D_FILTER_AT][2u * which] = ox;
    v[LNV_R2D_FILTER_AT][2u * which + 1u] = oy;
    /* Lengths in uv that some have besides. */
    switch (d->shader) {
    case LNV_R2D_FILTER_PS_SAMPLE:
    case LNV_R2D_FILTER_PS_BLUR:
        if (which == 0u) {
            v[0][0] *= kx;
            v[0][1] *= ky;
            for (i = 0u; i < 4u; ++i) v[7][i] *= (i & 1u) != 0u ? ky : kx;
            v[8][1] *= kx;
            v[8][2] *= ky;
        }
        break;
    case LNV_R2D_FILTER_PS_MORPH:
    case LNV_R2D_FILTER_PS_EDGE:
        if (which == 0u) {
            v[0][0] *= kx;
            v[0][1] *= ky;
        }
        break;
    case LNV_R2D_FILTER_PS_TILE:
        if (which == 0u) {
            for (i = 0u; i < 4u; ++i) v[0][i] *= (i & 1u) != 0u ? ky : kx;
            v[1][1] *= kx;
            v[1][2] *= ky;
        }
        break;
    case LNV_R2D_FILTER_PS_OUTLINE:
        if (which == 1u) v[1][0] *= ky;
        break;
    default:
        break;
    }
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
}

#endif /* LNV_RENDER2D_HAS_FILTERS */
