/*
 * Lunivect Render2D - LNV_FILTER_BLOOM: its shaders and what it draws, so that a program without it contains neither
 * (LnvFilterCode).
 * SPDX-License-Identifier: MIT
 */
#include "filter_internal.h"
#if LNV_RENDER2D_HAS_FILTERS
#  include "shaders/generated/render2d_filter.h"
#endif

#if LNV_RENDER2D_HAS_FILTERS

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
    b->color_format = lnv_r2d_is_linear_(&b->r->canvas, color_format) ? LNV_GPU_FORMAT_RGBA8_UNORM_SRGB : LNV_GPU_FORMAT_RGBA8_UNORM;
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
    rows.v[0][2] = lnv_r2d_is_linear_(&b->r->canvas, color_format) ? 1.0f : 0.0f;
    rows.v[0][3] = 1.0f;
    for (k = 1u; k <= n; ++k) {
        level[k] = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_BLOOM, r2d_flt_bloom_cells(need[k], lit[k]), 1 << k, 1 << k, false,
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
        next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_BLOOM, r2d_flt_bloom_cells(asked[k - 1u], lit[k - 1u]), 1 << (k - 1u), 1 << (k - 1u),
                            false, &level[k - 1u], &light, 0.0f, 0.0f, &rows);
        light = next;
    }
    b->color_format = color_format;
    b->clip = clip;
    for (k = 0u; k < 3u; ++k) rows.v[0][k] = n == 1u ? s->color[k] * s->p.bloom.top : (n > 0u ? s->color[k] : 0.0f);
    rows.v[0][3] = s->mode != 0u ? 0.0f : 1.0f;
    next = lnv_r2d_flt_pass_(b, LNV_R2D_FILTER_PS_BLOOM, out, 1, 1, false, &image, &light, grid_x, grid_y, &rows);
    return next;
}

static bool r2d_flt_bloom_shader(LnvR2dFilterShader_ which, LnvGpuShaderFormat format, LnvGpuShaderDesc *out)
{
    (void)which;
    return lnv_shader_render2d_filter_ps_filter_bloom(format, out);
}

#endif /* LNV_RENDER2D_HAS_FILTERS */

static const LnvR2dFilterPart_ k_r2d_flt_bloom_part = {
    LNV_FILTER_BLOOM,
#if LNV_RENDER2D_HAS_FILTERS
    r2d_flt_bloom_shader,
    r2d_flt_bloom,
#endif
};

const void *lnv_filter_bloom_code(void) { return &k_r2d_flt_bloom_part; }
