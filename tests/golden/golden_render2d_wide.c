/*
 * Lunivect tests - Golden page of a canvas in half floats, with colours outside of sRGB and light above white (T6-REF-01, RFC-0055).
 * SPDX-License-Identifier: MIT
 *
 * A PNG of this suite has 8 bits, so the page is there twice: at the left the stored values 0..1 as they are, at the right -0.5..2 pressed
 * into 0..1, which shows what the left one cuts off.
 */
#define SF_W 256
#define SF_H 160
#define SF_PITCH 2048u
#include "../render2d/styles_fixture.h"
#include "lunivect/render2d_effects.h"
#include "golden.h"

static void gd_tile(LnvCanvas *c, int i, LnvRect *out)
{
    *out = lnv_rect(8.0f + 62.0f * (float)(i % 4), 8.0f + 50.0f * (float)(i / 4), 54.0f, 44.0f);
    LNV_UNUSED(c);
}

/* What the effects lie on: a gradient from the green to the red of Display P3, and a sun three times as bright as white. */
static void gd_ground(LnvCanvas *c, LnvRect r)
{
    LnvWideStop stops[3];
    LnvPaint g = lnv_paint_solid(lnv_color8(0, 0, 0, 255)), sun;
    stops[0] = lnv_wide_stop(0.0f, lnv_color_p3(0.0f, 0.9f, 0.1f, 1.0f));
    stops[1] = lnv_wide_stop(0.5f, lnv_color_p3(0.1f, 0.15f, 0.5f, 1.0f));
    stops[2] = lnv_wide_stop(1.0f, lnv_color_p3(1.0f, 0.05f, 0.05f, 1.0f));
    g.kind = LNV_PAINT_LINEAR_GRADIENT;
    g.p0 = lnv_vec2(r.x, 0.0f);
    g.p1 = lnv_vec2(r.x + r.w, 0.0f);
    g = lnv_paint_wide_stops(g, stops, 3u);
    sun = lnv_paint_wide(lnv_color_light(lnv_color_p3(1.0f, 0.8f, 0.4f, 1.0f), 3.0f));
    lnv_canvas_fill_rect(c, r, &g);
    lnv_canvas_fill_ellipse(c, lnv_rect(r.x + 18.0f, r.y + 13.0f, 18.0f, 18.0f), &sun);
}

static void gd_layer(LnvCanvas *c, LnvRect r, const LnvFilterOp *op, LnvCanvasBlend blend)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.bounds = r;
    l.blend = blend;
    l.filters = op;
    l.filter_count = op != NULL ? 1u : 0u;
    if (op != NULL) lnv_canvas_push_layer(c, &l);
    else lnv_canvas_push_blend_layer(c, &l);
}

static void gd_draw(LnvCanvas *c, void *user)
{
    LnvFilterOp op;
    LnvWideStop stops[3];
    LnvPaint p, veil = lnv_paint_solid(lnv_color8(255, 160, 60, 160));
    LnvStroke line;
    LnvRect r;
    int i;
    LNV_UNUSED(user);
    memset(&line, 0, sizeof(line));
    line.width = 5.0f;
    line.cap = LNV_STROKE_CAP_ROUND;
    stops[0] = lnv_wide_stop(0.0f, lnv_color_light(lnv_color_p3(0.3f, 0.9f, 1.0f, 1.0f), 3.5f));
    stops[1] = lnv_wide_stop(0.4f, lnv_color_p3(1.0f, 0.0f, 0.8f, 1.0f));
    stops[2] = lnv_wide_stop(1.0f, lnv_color_p3(1.0f, 0.6f, 0.0f, 0.0f));
    for (i = 0; i < 12; ++i) {
        gd_tile(c, i, &r);
        p = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
        p.p0 = lnv_vec2(r.x + 27.0f, r.y + 22.0f);
        p.p1 = lnv_vec2(r.x + 54.0f, r.y + 44.0f);
        p.radius = 26.0f;
        lnv_canvas_push_clip_rect(c, r);
        if (i < 2) {              /* gradients, and a stroke with one */
            p.kind = i == 0 ? LNV_PAINT_RADIAL_GRADIENT : LNV_PAINT_CONIC_GRADIENT;
            p = lnv_paint_wide_stops(p, stops, 3u);
            lnv_canvas_fill_rect(c, r, &p);
        } else if (i == 2) {
            p.kind = LNV_PAINT_LINEAR_GRADIENT;
            p.p0 = lnv_vec2(r.x, r.y);
            p = lnv_paint_wide_stops(p, stops, 3u);
            lnv_canvas_stroke_line(c, lnv_vec2(r.x + 6.0f, r.y + 6.0f), lnv_vec2(r.x + 46.0f, r.y + 30.0f), &line, &p);
            lnv_canvas_stroke_ellipse(c, lnv_rect(r.x + 6.0f, r.y + 16.0f, 24.0f, 24.0f), &line, &p);
        } else if (i == 3) {      /* light that adds up, on nothing */
            LnvCanvasLayer l = lnv_canvas_layer_default();
            int k;
            l.bounds = r;
            lnv_canvas_push_layer(c, &l);
            lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
            for (k = 0; k < 5; ++k) {
                p = lnv_paint_wide(lnv_color_p3(0.05f + 0.1f * (float)k, 0.2f, 0.6f, 0.8f));
                lnv_canvas_fill_ellipse(c, lnv_rect(r.x + 4.0f + 6.0f * (float)k, r.y + 10.0f, 24.0f, 24.0f), &p);
            }
            lnv_canvas_pop(c);
            lnv_canvas_pop(c);
        } else if (i < 9) {       /* filters on the ground */
            if (i == 4) op = lnv_filter_blur(4.0f);
            if (i == 5) op = lnv_filter_bloom(12.0f, 0.8f);
            if (i == 6) op = lnv_filter_saturate(0.4f);
            if (i == 7) op = lnv_effect_hsl(1.2f, 0.1f, 0.0f);
            if (i == 8) op = lnv_effect_sharpen(1.0f, 1.5f);
            gd_layer(c, r, &op, LNV_CANVAS_BLEND_NORMAL);
            gd_ground(c, r);
            lnv_canvas_pop(c);
        } else {                  /* a veil over the lower half of it */
            gd_ground(c, r);
            gd_layer(c, r, NULL, i == 9 ? LNV_CANVAS_BLEND_MULTIPLY : i == 10 ? LNV_CANVAS_BLEND_OVERLAY : LNV_CANVAS_BLEND_COLOR);
            lnv_canvas_fill_rect(c, lnv_rect(r.x, r.y + 22.0f, r.w, 22.0f), &veil);
            lnv_canvas_pop(c);
        }
        lnv_canvas_pop(c);
    }
}

static float gd_half(const unsigned char *p)
{
    const uint32_t h = (uint32_t)p[0] | (uint32_t)p[1] << 8, e = (h >> 10) & 31u, m = h & 1023u;
    const float v = e == 0u ? ldexpf((float)m, -24) : ldexpf((float)(m + 1024u), (int)e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

static unsigned char gd_byte(float v) { return (unsigned char)(lnv_clampf(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

static void gd_run(LnvGpuBackend backend, const char *backend_name)
{
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    unsigned char *out;
    char msg[512];
    uint32_t x, y;
    int k;
    SfFx f;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA16_FLOAT)) return;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(20, 22, 30, 255);
    t.content_scale = 1.0f;
    t.encoding = LNV_GPU_ENCODING_EXTENDED_SRGB;
    t.headroom = 4.0f;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(f.r2d, &t, &c));
    if (c != NULL) {
        gd_draw(c, NULL);
        LNV_CHECK_OK(lnv_canvas_error(c));
        LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    sf_read(&f);
    out = (unsigned char *)malloc((size_t)SF_W * 2u * SF_H * 4u);
    LNV_REQUIRE(out != NULL);
    for (y = 0u; y < SF_H; ++y) {
        for (x = 0u; x < SF_W; ++x) {
            unsigned char *left = out + ((size_t)y * SF_W * 2u + x) * 4u, *right = left + SF_W * 4u;
            for (k = 0; k < 4; ++k) {
                const float v = gd_half(f.px + (size_t)y * SF_PITCH + (size_t)x * 8u + (size_t)k * 2u);
                left[k] = gd_byte(v);
                right[k] = k == 3 ? left[3] : gd_byte((v + 0.5f) / 2.5f);
            }
        }
    }
    if (!golden_check(backend_name, "r2d_wide_100", out, SF_W * 2u, SF_H, msg, sizeof(msg))) lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    free(out);
    sf_destroy(&f);
}

#define DEFINE_WIDE_GOLDEN(name, backend_enum)                                                      \
    static void gd_##name##_100(void) { gd_run(backend_enum, #name); }                              \
    LNV_TEST_SUITE(golden_wide_##name) = {                                                          \
        {"golden." #name ".r2d_wide_100", gd_##name##_100},                                         \
    };                                                                                              \
    LNV_TEST_SUITE_COUNT(golden_wide_##name);

#if defined(LNV_GOLDEN_D3D11)
DEFINE_WIDE_GOLDEN(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_GOLDEN_D3D12)
DEFINE_WIDE_GOLDEN(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_GOLDEN_VULKAN)
DEFINE_WIDE_GOLDEN(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_GOLDEN_METAL)
DEFINE_WIDE_GOLDEN(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_GOLDEN_GLES3)
DEFINE_WIDE_GOLDEN(gles3, LNV_GPU_BACKEND_GLES3)
#endif
