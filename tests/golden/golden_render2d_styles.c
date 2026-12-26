/*
 * Lunivect tests - Golden scenes of strokes, fills, borders, fading edges and blend modes (T6-FX-06, RFC-0029 §5).
 * SPDX-License-Identifier: MIT
 */
#define SF_W 320
#define SF_H 240
#define SF_PITCH 1280u
#include "../render2d/styles_fixture.h"
#include "golden.h"

#define GS_W 160u   /* DIP; the scale decides how much of the target is used */
#define GS_H 120u

static void gs_strokes(LnvCanvas *c, const LnvGradientStop *stops)
{
    static const float dash[2] = {7.0f, 4.0f}, dots[2] = {0.0f, 6.0f}, mixed[4] = {9.0f, 3.0f, 2.0f, 3.0f};
    static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 points[5] = {{84.0f, 34.0f}, {92.0f, 0.0f}, {112.0f, 2.0f}, {116.0f, 32.0f}, {100.0f, 20.0f}};
    const LnvVec2 zig[4] = {lnv_vec2(124.0f, 6.0f), lnv_vec2(154.0f, 10.0f), lnv_vec2(126.0f, 22.0f), lnv_vec2(154.0f, 34.0f)};
    LnvCanvasPaint ink = lnv_canvas_paint_solid(lnv_color8(30, 60, 160, 255)), sweep = ink, line = ink;
    LnvCanvasStroke s = lnv_canvas_stroke_default(2.0f);
    LnvCanvasShape shape;
    LnvPathData path;
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 4u;
    path.points = points;
    path.point_count = 5u;
    sweep.paint.kind = LNV_PAINT_CONIC_GRADIENT;
    sweep.paint.stops = stops;
    sweep.paint.stop_count = 3u;
    sweep.paint.p0 = lnv_vec2(60.0f, 20.0f);
    line.paint.kind = LNV_PAINT_LINEAR_GRADIENT;
    line.paint.stops = stops;
    line.paint.stop_count = 3u;
    line.paint.p0 = lnv_vec2(84.0f, 0.0f);
    line.paint.p1 = lnv_vec2(116.0f, 0.0f);
    s.dashes = dash;
    s.dash_count = 2u;
    s.dash_offset = 3.0f;
    s.flags = LNV_CANVAS_STROKE_FIT_DASHES;
    shape = lnv_canvas_shape_rounded_rect(lnv_rect(6.0f, 6.0f, 30.0f, 28.0f), lnv_corner_radii(8.0f));
    lnv_canvas_stroke_shape(c, &shape, &s, &ink);
    s.dashes = dots;
    s.stroke.width = 4.0f;
    s.stroke.cap = LNV_STROKE_CAP_ROUND;
    shape = lnv_canvas_shape_ellipse(lnv_rect(44.0f, 6.0f, 32.0f, 28.0f));
    lnv_canvas_stroke_shape(c, &shape, &s, &sweep);
    s = lnv_canvas_stroke_default(3.0f);
    s.dashes = mixed;
    s.dash_count = 4u;
    shape = lnv_canvas_shape_path(&path);
    lnv_canvas_stroke_shape(c, &shape, &s, &line);
    s = lnv_canvas_stroke_default(4.0f);
    s.stroke.cap = LNV_STROKE_CAP_ROUND;
    s.trim_start = 0.1f;
    s.trim_end = 0.8f;
    shape = lnv_canvas_shape_polyline(zig, 4u, false);
    lnv_canvas_stroke_shape(c, &shape, &s, &ink);
}

static void gs_draw(LnvCanvas *c, void *user)
{
    static const LnvGradientStop stops[3] = {{0.0f, {240u, 70u, 90u, 255u}}, {0.5f, {250u, 200u, 60u, 255u}}, {1.0f, {50u, 130u, 240u, 255u}}};
    static const LnvColor8 mesh[9] = {{240u, 70u, 90u, 255u}, {250u, 200u, 60u, 255u}, {60u, 200u, 140u, 255u},
                                      {200u, 60u, 220u, 255u}, {255u, 255u, 255u, 255u}, {50u, 130u, 240u, 255u},
                                      {40u, 40u, 120u, 255u}, {60u, 180u, 220u, 255u}, {250u, 150u, 60u, 120u}};
    static const LnvVec2 bent[9] = {{84.0f, 42.0f}, {98.0f, 46.0f}, {114.0f, 42.0f}, {86.0f, 56.0f}, {104.0f, 58.0f}, {112.0f, 60.0f},
                                    {84.0f, 76.0f}, {98.0f, 72.0f}, {114.0f, 76.0f}};
    const LnvRender2DImage *image = (const LnvRender2DImage *)user;
    LnvCanvasPaint p = lnv_canvas_paint_solid(lnv_color8(255, 255, 255, 255));
    LnvPaint dark = lnv_paint_solid(lnv_color8(40, 50, 70, 255));
    LnvCanvasShape shape = lnv_canvas_shape_rounded_rect(lnv_rect(6.0f, 42.0f, 32.0f, 34.0f), lnv_corner_radii(6.0f));
    LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(lnv_rect(84.0f, 42.0f, 30.0f, 34.0f), 3u, 3u, mesh);
    LnvInsets widths = {2.0f, 5.0f, 8.0f, 3.0f}, fade = {0.0f, 8.0f, 0.0f, 14.0f};
    LnvCanvasBorder b = lnv_canvas_border_default(lnv_rect(122.0f, 42.0f, 34.0f, 34.0f), widths, lnv_color8(220, 60, 60, 255));
    int i;
    gs_strokes(c, stops);
    p.paint.kind = LNV_PAINT_PATTERN;
    p.image = *image;
    p.tile = lnv_rect(6.0f, 42.0f, 9.0f, 9.0f);
    p.tile_x = LNV_FILTER_TILE_MIRROR;
    p.transform = lnv_mat3_rotate(0.3f);
    lnv_canvas_fill_shape(c, &shape, &p);
    p = lnv_canvas_paint_solid(lnv_color8(255, 255, 255, 255));
    p.paint.kind = LNV_PAINT_DIAMOND_GRADIENT;
    p.paint.stops = stops;
    p.paint.stop_count = 3u;
    p.paint.p0 = lnv_vec2(60.0f, 59.0f);
    p.paint.radius = 17.0f;
    shape = lnv_canvas_shape_ellipse(lnv_rect(44.0f, 42.0f, 32.0f, 34.0f));
    lnv_canvas_fill_shape(c, &shape, &p);
    g.points = bent;
    lnv_canvas_draw_mesh_gradient(c, &g);
    b.radii = lnv_corner_radii(9.0f);
    b.top = lnv_color8(60, 160, 90, 255);
    b.right = lnv_color8(40, 90, 220, 255);
    b.bottom = lnv_color8(240, 190, 40, 255);
    lnv_canvas_draw_border(c, &b);
    lnv_canvas_push_edge_fade(c, lnv_rect(6.0f, 82.0f, 70.0f, 34.0f), fade);
    for (i = 0; i < 9; ++i) lnv_canvas_fill_rounded_rect(c, lnv_rect(8.0f, 80.0f + 5.0f * (float)i, 40.0f + (float)(i * 37 % 26), 3.0f), lnv_corner_radii(1.5f), &dark);
    lnv_canvas_pop(c);
    fade = lnv_insets(16.0f, 0.0f, 16.0f, 0.0f);
    lnv_canvas_push_edge_fade(c, lnv_rect(84.0f, 82.0f, 70.0f, 34.0f), fade);
    lnv_canvas_fill_rect(c, lnv_rect(84.0f, 82.0f, 70.0f, 34.0f), &dark);
    lnv_canvas_pop(c);
}

/* Every mode in a cell of its own: a disc over a disc on what is half there. */
static void gs_draw_modes(LnvCanvas *c, void *user)
{
    LnvPaint page = lnv_paint_solid(lnv_color8(250, 210, 90, 255)), under = lnv_paint_solid(lnv_color8(200, 60, 90, 255));
    LnvPaint over = lnv_paint_solid(lnv_color8(60, 140, 230, 210));
    uint32_t i;
    LNV_UNUSED(user);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 60.0f), &page);
    for (i = 0u; i < 36u; ++i) {
        float x = 1.0f + 17.6f * (float)(i % 9u), y = 1.0f + 30.0f * (float)(i / 9u);
        LnvCanvasLayer l = lnv_canvas_layer_default(), group = l;
        group.bounds = lnv_rect(x, y, 16.0f, 27.0f);
        l.bounds = group.bounds;
        l.blend = i;
        lnv_canvas_push_layer(c, &group);
        lnv_canvas_fill_ellipse(c, lnv_rect(x, y, 13.0f, 17.0f), &under);
        lnv_canvas_push_blend_layer(c, &l);
        lnv_canvas_fill_ellipse(c, lnv_rect(x + 3.0f, y + 8.0f, 13.0f, 17.0f), &over);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
}

static void gs_run(LnvGpuBackend backend, const char *backend_name, const char *scene, float scale, SfDraw draw)
{
    uint32_t pixels[6 * 6], i, w = (uint32_t)((float)GS_W * scale), h = (uint32_t)((float)GS_H * scale);
    LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
    LnvRender2DImage image;
    unsigned char *packed;
    char msg[512];
    SfFx f;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < 36u; ++i) pixels[i] = i % 6u == i / 6u ? 0xFF3040E0u : (i % 6u + i / 6u) % 3u == 0u ? 0xFFE0A030u : 0xFFF4F0E8u;
    d.width = d.height = 6u;
    d.pixels = pixels;
    LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &image));
    LNV_CHECK_OK(sf_render(&f, scale, lnv_color8(244, 246, 250, 255), draw, &image));
    sf_read(&f);
    packed = (unsigned char *)malloc((size_t)w * h * 4u);
    if (packed != NULL) {
        for (i = 0u; i < h; ++i) memcpy(packed + (size_t)i * w * 4u, f.px + (size_t)i * SF_PITCH, (size_t)w * 4u);
        if (!golden_check(backend_name, scene, packed, w, h, msg, sizeof(msg))) lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    LNV_CHECK(packed != NULL);
    free(packed);
    sf_destroy(&f);
}

#define DEFINE_STYLES_GOLDEN(name, backend_enum)                                                                     \
    static void gs_##name##_100(void) { gs_run(backend_enum, #name, "r2d_styles_100", 1.0f, gs_draw); }              \
    static void gs_##name##_125(void) { gs_run(backend_enum, #name, "r2d_styles_125", 1.25f, gs_draw); }             \
    static void gs_##name##_200(void) { gs_run(backend_enum, #name, "r2d_styles_200", 2.0f, gs_draw); }              \
    static void gs_##name##_modes(void) { gs_run(backend_enum, #name, "r2d_blend_modes_100", 1.0f, gs_draw_modes); } \
    LNV_TEST_SUITE(golden_styles_##name) = {                                                                         \
        {"golden." #name ".r2d_styles_100", gs_##name##_100},                                                        \
        {"golden." #name ".r2d_styles_125", gs_##name##_125},                                                        \
        {"golden." #name ".r2d_styles_200", gs_##name##_200},                                                        \
        {"golden." #name ".r2d_blend_modes_100", gs_##name##_modes},                                                 \
    };                                                                                                               \
    LNV_TEST_SUITE_COUNT(golden_styles_##name);

#if defined(LNV_GOLDEN_D3D11)
DEFINE_STYLES_GOLDEN(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_GOLDEN_D3D12)
DEFINE_STYLES_GOLDEN(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_GOLDEN_VULKAN)
DEFINE_STYLES_GOLDEN(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_GOLDEN_METAL)
DEFINE_STYLES_GOLDEN(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_GOLDEN_GLES3)
DEFINE_STYLES_GOLDEN(gles3, LNV_GPU_BACKEND_GLES3)
#endif
