/*
 * Lunivect tests - Golden page of the effects of lunivect/render2d_effects.h (T6-FX-04b, RFC-0052): one little picture, changed in twenty
 * ways. The picture in docs/guides/02-render2d-and-text.md is this page, too.
 * SPDX-License-Identifier: MIT
 */
#define SF_W 480
#define SF_H 304
#define SF_PITCH 2048u
#include "../render2d/styles_fixture.h"
#include "lunivect/render2d_effects.h"
#include "golden.h"

#define GE_W 88.0f
#define GE_H 68.0f

static void ge_hill(LnvCanvas *c, float x, float y, float w, float h, LnvColor8 col)
{
    LnvPaint p = lnv_paint_solid(col);
    lnv_canvas_fill_ellipse(c, lnv_rect(x, y, w, h), &p);
}

/* A house in the evening. */
static void ge_picture(LnvCanvas *c)
{
    static const LnvGradientStop sky[3] = {{0.0f, {52u, 72u, 160u, 255u}}, {0.6f, {244u, 128u, 116u, 255u}}, {1.0f, {255u, 214u, 130u, 255u}}};
    LnvPaint p = lnv_paint_solid(sky[0].color);
    int i;
    p.kind = LNV_PAINT_LINEAR_GRADIENT;
    p.stops = sky;
    p.stop_count = 3u;
    p.p0 = lnv_vec2(0.0f, 0.0f);
    p.p1 = lnv_vec2(0.0f, 50.0f);
    lnv_canvas_push_clip_rect(c, lnv_rect(0.0f, 0.0f, GE_W, GE_H));
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, GE_W, GE_H), &p);
    ge_hill(c, 58.0f, 10.0f, 16.0f, 16.0f, lnv_color8(255u, 244u, 200u, 255u));
    ge_hill(c, -30.0f, 36.0f, 90.0f, 70.0f, lnv_color8(38u, 110u, 104u, 255u));
    ge_hill(c, 30.0f, 44.0f, 90.0f, 60.0f, lnv_color8(24u, 74u, 84u, 255u));
    p = lnv_paint_solid(lnv_color8(250u, 246u, 236u, 255u));
    lnv_canvas_fill_rect(c, lnv_rect(18.0f, 28.0f, 24.0f, 20.0f), &p);
    p.color = lnv_color8(214u, 60u, 60u, 255u);
    lnv_canvas_fill_rect(c, lnv_rect(15.0f, 23.0f, 30.0f, 6.0f), &p);
    p.color = lnv_color8(60u, 70u, 110u, 255u);
    for (i = 0; i < 4; ++i) lnv_canvas_fill_rect(c, lnv_rect(21.0f + 11.0f * (float)(i % 2), 31.0f + 8.0f * (float)(i / 2), 6.0f, 5.0f), &p);
    lnv_canvas_pop(c);
}

/* For what works on a shape, and for what takes a colour away. */
static void ge_badge(LnvCanvas *c, bool screen)
{
    LnvPaint p = lnv_paint_solid(lnv_color8(20u, 190u, 70u, 255u));
    if (screen) lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, GE_W, GE_H), &p);
    p.color = lnv_color8(88u, 101u, 242u, 255u);
    lnv_canvas_fill_rounded_rect(c, lnv_rect(12.0f, 14.0f, 64.0f, 40.0f), lnv_corner_radii(12.0f), &p);
    p.color = lnv_color8(255u, 178u, 66u, 255u);
    lnv_canvas_fill_ellipse(c, lnv_rect(34.0f, 24.0f, 20.0f, 20.0f), &p);
}

static void ge_draw(LnvCanvas *c, void *user)
{
    LnvVec2 mid = lnv_vec2(0.5f * GE_W, 0.5f * GE_H);
    static const float relief[9] = {-2.0f, -1.0f, 0.0f, -1.0f, 1.0f, 1.0f, 0.0f, 1.0f, 2.0f};
    LnvPaint ground = lnv_paint_solid(lnv_color8(20u, 24u, 40u, 255u));
    LnvFilterOp ops[20];
    uint32_t i;
    ops[0] = lnv_effect_directional_blur(-0.3f, 22.0f);
    ops[1] = lnv_effect_zoom_blur(mid, 0.35f);
    ops[2] = lnv_effect_spin_blur(mid, 0.45f);
    ops[3] = lnv_effect_progressive_blur(lnv_vec2(0.0f, 20.0f), lnv_vec2(0.0f, GE_H), 0.0f, 9.0f);
    ops[4] = lnv_effect_displace(*(const LnvGpuTexture *)user, 14.0f, 14.0f);
    ops[5] = lnv_effect_wave(0.0f, 4.0f, 30.0f, 0.0f);
    ops[6] = lnv_effect_ripple(mid, 6.0f, 16.0f, 0.0f, 50.0f);
    ops[7] = lnv_effect_swirl(mid, 40.0f, 3.0f);
    ops[8] = lnv_effect_vignette(0.9f, 0.35f, 0.65f, lnv_color8(10u, 4u, 30u, 255u));
    ops[9] = lnv_effect_chromatic_aberration(5.0f);
    ops[10] = lnv_effect_pixelate(5.0f);
    ops[11] = lnv_effect_dots(4.0f, 0.6f);
    ops[12] = lnv_effect_scanlines(3.0f, 0.6f);
    ops[13] = lnv_effect_glitch(0.8f, 23u);
    ops[14] = lnv_effect_sharpen(3.0f, 1.5f);
    ops[15] = lnv_effect_hsl(2.4f, 0.3f, 0.0f);
    ops[16] = lnv_effect_convolve(relief, 0.0f, 0.0f);
    ops[17] = lnv_effect_chroma_key(lnv_color8(20u, 190u, 70u, 255u), 0.15f, 0.1f, 0.1f);
    ops[18] = lnv_effect_bevel(9.0f, -2.36f, 0.8f, 0.6f);
    ops[19] = lnv_effect_luminance_to_alpha();
    for (i = 0u; i < 17u; ++i) ops[i].u.custom.flags |= LNV_FILTER_CUSTOM_CLAMP;   /* the picture fills its box */
    ops[11].u.custom.flags = 0u;
    for (i = 0u; i < 20u; ++i) {
        LnvCanvasLayer l = lnv_canvas_layer_default();
        LnvMat3 at = lnv_mat3_translate(4.0f + 96.0f * (float)(i % 5u), 4.0f + 76.0f * (float)(i / 5u));
        lnv_canvas_push_transform(c, &at);
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(0.0f, 0.0f, GE_W, GE_H), lnv_corner_radii(6.0f));
        if (i == 11u || i == 19u) lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, GE_W, GE_H), &ground);
        l.bounds = lnv_rect(0.0f, 0.0f, GE_W, GE_H);
        l.filters = &ops[i];
        l.filter_count = 1u;
        lnv_canvas_push_layer(c, &l);
        if (i == 17u || i == 18u) ge_badge(c, i == 17u);
        else ge_picture(c);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
}

static void ge_run(LnvGpuBackend backend, const char *backend_name)
{
    unsigned char bumps[32 * 32 * 4], *packed;
    LnvGpuTexture map = {0u};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    char msg[512];
    SfFx f;
    uint32_t i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < 32u * 32u; ++i) {   /* four drops of glass */
        float x = (float)(i % 16u) - 7.5f, y = (float)(i / 32u % 16u) - 7.5f, r = sqrtf(x * x + y * y) / 7.5f;
        float by = r < 1.0f ? 3.0f * r * (r * r - 1.0f) : 0.0f;
        bumps[i * 4u] = (unsigned char)(128.0f + 127.0f * by * x / 8.0f);
        bumps[i * 4u + 1u] = (unsigned char)(128.0f + 127.0f * by * y / 8.0f);
        bumps[i * 4u + 2u] = 0u;
        bumps[i * 4u + 3u] = 255u;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = td.height = 32u;
    td.mip_levels = td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    memset(&init, 0, sizeof(init));
    init.data = bumps;
    init.row_pitch = 32u * 4u;
    LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, &init, &map));
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(245, 247, 251, 255), ge_draw, &map));
    sf_read(&f);
    packed = (unsigned char *)malloc((size_t)SF_W * SF_H * 4u);
    if (packed != NULL) {
        for (i = 0u; i < SF_H; ++i) memcpy(packed + (size_t)i * SF_W * 4u, f.px + (size_t)i * SF_PITCH, (size_t)SF_W * 4u);
        if (!golden_check(backend_name, "r2d_effects_100", packed, SF_W, SF_H, msg, sizeof(msg))) lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    LNV_CHECK(packed != NULL);
    free(packed);
    if (map.id != 0u) lnv_gpu_texture_destroy(f.dev, map);
    sf_destroy(&f);
}

#define DEFINE_EFFECTS_GOLDEN(name, backend_enum)                                                   \
    static void ge_##name##_100(void) { ge_run(backend_enum, #name); }                              \
    LNV_TEST_SUITE(golden_effects_##name) = {                                                       \
        {"golden." #name ".r2d_effects_100", ge_##name##_100},                                      \
    };                                                                                              \
    LNV_TEST_SUITE_COUNT(golden_effects_##name);

#if defined(LNV_GOLDEN_D3D11)
DEFINE_EFFECTS_GOLDEN(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_GOLDEN_D3D12)
DEFINE_EFFECTS_GOLDEN(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_GOLDEN_VULKAN)
DEFINE_EFFECTS_GOLDEN(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_GOLDEN_METAL)
DEFINE_EFFECTS_GOLDEN(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_GOLDEN_GLES3)
DEFINE_EFFECTS_GOLDEN(gles3, LNV_GPU_BACKEND_GLES3)
#endif
