/*
 * Lunivect Render2D - LNV_FILTER_CUSTOM: shaders of the application, and of src/render2d/effects, as steps of a filter chain (RFC-0052).
 * filter.c finds this code through LnvFilterCustom::internal, which only lnv_filter_custom() sets.
 * SPDX-License-Identifier: MIT
 */
#include "filter_internal.h"

#define R2D_EFFECT_MAX_PASSES 4u
#define R2D_EFFECT_MAX_REACH 1024.0f       /* pixels of outset: 256 DIP at four times the size */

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

#if LNV_RENDER2D_HAS_FILTERS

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
        res = lnv_r2d_flt_vertex_shader_(r);
        if (res != LNV_OK) return res;
        res = lnv_r2d_flt_make_pipeline_(r, rec->ps, fmt, e->debug_name != NULL ? e->debug_name : "render2d.effect", &rec->pipelines[fi]);
        if (res != LNV_OK) {
            rec->refused = res != LNV_ERR_OUT_OF_MEMORY && res != LNV_ERR_DEVICE_LOST;
            return res;
        }
    }
    *out = rec->pipelines[fi];
    return LNV_OK;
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
    cu->hooks = (const struct LnvR2dCustomHooks_ *)f->internal;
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
    lnv_r2d_flt_scale_sigma_(phys, f->blur, f->blur, s);
    lnv_r2d_flt_scale_radii_(phys, f->outset, f->outset, R2D_EFFECT_MAX_REACH, &s->radius_x, &s->radius_y);
    *out_used = true;
    return LNV_OK;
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
    if (blur && s->mode != LNV_FILTER_TILE_DECAL) image = lnv_r2d_flt_tile_(b, image, s, lnv_r2d_flt_blur_input_(s, seen));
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
    rows.v[2][3] = lnv_r2d_is_linear_(&b->r->canvas, b->color_format) ? 1.0f : 0.0f;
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
            soft = lnv_r2d_flt_blur_(b, image, s->sigma_x * share, s->sigma_y * share, shares ? box : seen, false);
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
        next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_EFFECT, box, 1, 1, false, &cur, &soft, 0.0f, 0.0f, &rows);
        if (b->result != LNV_OK) break;
        b->r->passes[next.pass].filter->custom = cu;
        b->r->passes[next.pass].filter->params.size[2] = s->mode != LNV_FILTER_TILE_DECAL ? 1.0f : 0.0f;
        if (blur && cu->tex_id == 0u && soft.pass != image.pass && (shares || k + 1u == n)) r2d_flt_done(b, &soft);
        if (cur.pass != image.pass) r2d_flt_done(b, &cur);
        cur = next;
    }
    lnv_r2d_pass_unretain_(b->r, image.pass);
    r2d_flt_done(b, &image);
    return cur;
}

#endif /* LNV_RENDER2D_HAS_FILTERS */

static const struct LnvR2dCustomHooks_ k_r2d_custom_hooks = {
    r2d_flt_check_custom,
#if LNV_RENDER2D_HAS_FILTERS
    r2d_flt_resolve_custom,
    r2d_flt_custom,
    r2d_flt_effect_pipeline,
#endif
};

LnvFilterOp lnv_filter_custom(const LnvFilterEffect *effect, float outset, const float *params, uint32_t param_count)
{
    LnvFilterOp f = lnv_filter_blur(0.0f);
    uint32_t i;
    f.kind = LNV_FILTER_CUSTOM;
    f.u.custom.texture.id = 0u;
    f.u.custom.effect = effect;
    f.u.custom.internal = &k_r2d_custom_hooks;
    f.u.custom.outset = outset;
    f.u.custom.blur = 0.0f;
    f.u.custom.flags = 0u;
    for (i = 0u; i < 16u; ++i) f.u.custom.params[i] = params != NULL && i < param_count ? params[i] : 0.0f;
    return f;
}
