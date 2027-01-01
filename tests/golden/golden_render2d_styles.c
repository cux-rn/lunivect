/*
 * Lunivect tests - Golden page of strokes, fills, borders, fading edges and blend modes (T6-FX-06, RFC-0029 §5). The picture in
 * docs/guides/02-render2d-and-text.md is this page, too.
 * SPDX-License-Identifier: MIT
 */
#if !defined(SF_W)
#  define SF_W 480
#  define SF_H 392
#  define SF_PITCH 2048u
#endif
#include "golden_wide.h"
#include "../render2d/styles_fixture.h"
#include "golden.h"

#define GS_W 240u   /* DIP; the scale decides how much of the target is used */
#define GS_H 196u

static const LnvColor8 gs_ink = {31u, 41u, 66u, 255u}, gs_indigo = {88u, 101u, 242u, 255u}, gs_pink = {250u, 82u, 130u, 255u},
                       gs_amber = {255u, 178u, 66u, 255u}, gs_teal = {28u, 194u, 164u, 255u}, gs_line = {221u, 225u, 236u, 255u};
static const LnvGradientStop gs_warm[3] = {{0.0f, {88u, 101u, 242u, 255u}}, {0.5f, {250u, 82u, 130u, 255u}}, {1.0f, {255u, 178u, 66u, 255u}}};

static LnvCanvasPaint gs_gradient(LnvPaintKind kind, LnvVec2 p0, LnvVec2 p1, float radius)
{
    LnvCanvasPaint p = lnv_canvas_paint_solid(gs_ink);
    p.paint.kind = kind;
    p.paint.stops = gs_warm;
    p.paint.stop_count = 3u;
    p.paint.p0 = p0;
    p.paint.p1 = p1;
    p.paint.radius = radius;
    return p;
}

/* A selection, dots, a ring that fills up, a path, a chart whose end is a guess. Each has the cell from (x, 10), 40 x 40. */
static void gs_strokes(LnvCanvas *c)
{
    static const float ants[2] = {4.0f, 3.0f}, dots[2] = {0.0f, 5.5f}, mixed[4] = {8.0f, 3.0f, 0.0f, 3.0f}, guess[2] = {0.0f, 3.6f};
    static const LnvPathVerb heart_verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
    static const LnvVec2 heart_points[7] = {{165.0f, 47.0f}, {132.0f, 28.0f}, {147.0f, 1.0f}, {165.0f, 20.0f}, {183.0f, 1.0f}, {198.0f, 28.0f}, {165.0f, 47.0f}};
    static const LnvVec2 known[5] = {{193.0f, 42.0f}, {200.0f, 30.0f}, {206.0f, 35.0f}, {212.0f, 20.0f}, {217.0f, 24.0f}};
    static const LnvVec2 later[3] = {{217.0f, 24.0f}, {222.0f, 15.0f}, {229.0f, 11.0f}};
    LnvCanvasPaint paint = lnv_canvas_paint_solid(gs_indigo);
    LnvCanvasStroke s = lnv_canvas_stroke_default(1.5f);
    LnvCanvasShape shape = lnv_canvas_shape_rounded_rect(lnv_rect(12.0f, 13.0f, 36.0f, 34.0f), lnv_corner_radii(6.0f));
    LnvPathData heart;
    s.dashes = ants;
    s.dash_count = 2u;
    s.dash_offset = 1.0f;
    s.flags = LNV_CANVAS_STROKE_FIT_DASHES;
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);

    s.dashes = dots;
    s.stroke.width = 3.5f;
    s.stroke.cap = LNV_STROKE_CAP_ROUND;
    paint = gs_gradient(LNV_PAINT_CONIC_GRADIENT, lnv_vec2(75.0f, 30.0f), lnv_vec2(0.0f, 0.0f), 0.0f);
    shape = lnv_canvas_shape_ellipse(lnv_rect(57.0f, 15.0f, 36.0f, 30.0f));
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);

    s = lnv_canvas_stroke_default(5.0f);
    paint = lnv_canvas_paint_solid(gs_line);
    shape = lnv_canvas_shape_arc(lnv_vec2(120.0f, 30.0f), 15.0f, -1.5707963f, 6.2831853f);
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);
    s.stroke.cap = LNV_STROKE_CAP_ROUND;
    s.trim_end = 0.7f;
    paint = gs_gradient(LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(135.0f, 15.0f), lnv_vec2(105.0f, 45.0f), 0.0f);
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);

    memset(&heart, 0, sizeof(heart));
    heart.verbs = heart_verbs;
    heart.verb_count = 4u;
    heart.points = heart_points;
    heart.point_count = 7u;
    s = lnv_canvas_stroke_default(2.0f);
    s.stroke.cap = LNV_STROKE_CAP_ROUND;
    s.dashes = mixed;
    s.dash_count = 4u;
    s.flags = LNV_CANVAS_STROKE_FIT_DASHES;
    paint = gs_gradient(LNV_PAINT_LINEAR_GRADIENT, lnv_vec2(150.0f, 14.0f), lnv_vec2(180.0f, 44.0f), 0.0f);
    shape = lnv_canvas_shape_path(&heart);
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);

    s = lnv_canvas_stroke_default(2.0f);
    s.stroke.join = LNV_STROKE_JOIN_ROUND;
    s.stroke.cap = LNV_STROKE_CAP_ROUND;
    paint = lnv_canvas_paint_solid(gs_teal);
    shape = lnv_canvas_shape_polyline(known, 5u, false);
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);
    s.dashes = guess;
    s.dash_count = 2u;
    s.dash_offset = -3.6f;
    shape = lnv_canvas_shape_polyline(later, 3u, false);
    lnv_canvas_stroke_shape(c, &shape, &s, &paint);
}

/* A checkerboard, turned dots, a diamond, a mesh, a border with four sides. Cells from (x, 58), 40 x 40. */
static void gs_fills(LnvCanvas *c, const LnvRender2DImage *images)
{
    static const LnvColor8 mesh[16] = {{88u, 101u, 242u, 255u}, {120u, 90u, 240u, 255u}, {200u, 90u, 220u, 255u}, {250u, 82u, 130u, 255u},
                                       {60u, 130u, 250u, 255u}, {130u, 160u, 255u, 255u}, {250u, 150u, 200u, 255u}, {255u, 120u, 110u, 255u},
                                       {28u, 194u, 164u, 255u}, {150u, 230u, 220u, 255u}, {255u, 225u, 180u, 255u}, {255u, 178u, 66u, 255u},
                                       {20u, 160u, 180u, 255u}, {60u, 210u, 160u, 255u}, {190u, 225u, 110u, 255u}, {255u, 205u, 80u, 255u}};
    LnvVec2 points[16];
    LnvCanvasPaint p = lnv_canvas_paint_solid(lnv_color8(255, 255, 255, 255));
    LnvPaint white = p.paint, bar = lnv_paint_solid(gs_line);
    LnvCanvasShape shape = lnv_canvas_shape_rounded_rect(lnv_rect(10.0f, 58.0f, 40.0f, 40.0f), lnv_corner_radii(8.0f));
    LnvRect box = lnv_rect(145.0f, 58.0f, 40.0f, 40.0f);
    LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(box, 4u, 4u, mesh);
    LnvCanvasBorder b = lnv_canvas_border_default(lnv_rect(190.0f, 58.0f, 40.0f, 40.0f), lnv_insets(1.0f, 1.0f, 1.0f, 4.0f), gs_line);
    int i;
    p.paint.kind = LNV_PAINT_PATTERN;
    p.image = images[0];
    /* Shift tile origin by 0.1 DIP so nearest-sampled 5-DIP checker edges stay >= 0.125 px from pixel centers
     * at 125% (and >= 0.3 px at 100%/200%), avoiding GPU tie-break rounding differences (KI-2231). */
    p.tile = lnv_rect(10.1f, 58.1f, 10.0f, 10.0f);
    p.sampling = LNV_CANVAS_SAMPLING_NEAREST;
    lnv_canvas_fill_shape(c, &shape, &p);
    p.image = images[1];
    p.tile = lnv_rect(0.0f, 0.0f, 7.0f, 7.0f);
    p.sampling = LNV_CANVAS_SAMPLING_LINEAR;
    p.transform = lnv_mat3_rotate(0.7853982f);
    shape = lnv_canvas_shape_ellipse(lnv_rect(55.0f, 58.0f, 40.0f, 40.0f));
    lnv_canvas_fill_shape(c, &shape, &p);
    p = gs_gradient(LNV_PAINT_DIAMOND_GRADIENT, lnv_vec2(120.0f, 78.0f), lnv_vec2(0.0f, 0.0f), 26.0f);
    shape = lnv_canvas_shape_rounded_rect(lnv_rect(100.0f, 58.0f, 40.0f, 40.0f), lnv_corner_radii(8.0f));
    lnv_canvas_fill_shape(c, &shape, &p);
    for (i = 0; i < 16; ++i) {
        float dx = i % 4 == 1 || i % 4 == 2 ? (float)(i / 4) * 2.0f - 3.0f : 0.0f, dy = i / 4 == 1 || i / 4 == 2 ? 3.0f - (float)(i % 4) * 2.0f : 0.0f;
        points[i] = lnv_vec2(box.x + box.w * (float)(i % 4) / 3.0f + dx, box.y + box.h * (float)(i / 4) / 3.0f + dy);
    }
    g.points = points;
    lnv_canvas_push_clip_rounded_rect(c, box, lnv_corner_radii(8.0f));
    lnv_canvas_draw_mesh_gradient(c, &g);
    lnv_canvas_pop(c);
    b.radii = lnv_corner_radii(8.0f);
    b.bottom = gs_pink;
    lnv_canvas_fill_rounded_rect(c, b.rect, b.radii, &white);
    lnv_canvas_draw_border(c, &b);
    for (i = 0; i < 3; ++i) lnv_canvas_fill_rounded_rect(c, lnv_rect(197.0f, 67.0f + 7.0f * (float)i, 26.0f - 6.0f * (float)i, 3.0f), lnv_corner_radii(1.5f), &bar);
}

/* A list that goes on up and down, and a row of chips that goes on to the right. */
static void gs_fades(LnvCanvas *c)
{
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255)), bar = lnv_paint_solid(gs_ink), pale = lnv_paint_solid(gs_line);
    LnvPaint tint[3];
    int i;
    tint[0] = lnv_paint_solid(gs_indigo);
    tint[1] = lnv_paint_solid(gs_pink);
    tint[2] = lnv_paint_solid(gs_amber);
    lnv_canvas_fill_rounded_rect(c, lnv_rect(10.0f, 106.0f, 58.0f, 80.0f), lnv_corner_radii(8.0f), &white);
    lnv_canvas_push_edge_fade(c, lnv_rect(10.0f, 108.0f, 58.0f, 52.0f), lnv_insets(0.0f, 9.0f, 0.0f, 18.0f));
    for (i = 0; i < 6; ++i) {
        float y = 103.0f + 12.0f * (float)i;
        lnv_canvas_fill_ellipse(c, lnv_rect(16.0f, y, 8.0f, 8.0f), &tint[i % 3]);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(28.0f, y + 0.5f, 20.0f + (float)(i * 5 % 13), 3.0f), lnv_corner_radii(1.5f), &bar);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(28.0f, y + 5.0f, 14.0f + (float)(i * 7 % 17), 2.0f), lnv_corner_radii(1.0f), &pale);
    }
    lnv_canvas_pop(c);
    lnv_canvas_push_edge_fade(c, lnv_rect(10.0f, 166.0f, 58.0f, 14.0f), lnv_insets(5.0f, 0.0f, 20.0f, 0.0f));
    for (i = 0; i < 5; ++i) lnv_canvas_fill_rounded_rect(c, lnv_rect(15.0f + 16.0f * (float)i, 168.0f, 13.0f, 9.0f), lnv_corner_radii(4.5f), &tint[i % 3]);
    lnv_canvas_pop(c);
}

/* Every mode: a disc in a layer over a square, in a group of their own, in the order of the constants. */
static void gs_modes(LnvCanvas *c)
{
    LnvPaint under = lnv_paint_solid(gs_amber), over = under;
    uint32_t i;
    for (i = 0u; i < 36u; ++i) {
        float x = 78.0f + 17.0f * (float)(i % 9u), y = 106.0f + 20.5f * (float)(i / 9u);
        LnvCanvasLayer l = lnv_canvas_layer_default(), group = l;
        under.kind = over.kind = LNV_PAINT_LINEAR_GRADIENT;
        under.stops = over.stops = gs_warm;
        under.stop_count = over.stop_count = 3u;
        under.p0 = lnv_vec2(x, y);
        under.p1 = lnv_vec2(x + 12.0f, y);
        over.p0 = lnv_vec2(x + 4.0f, y + 18.0f);
        over.p1 = lnv_vec2(x + 4.0f, y + 5.0f);
        group.bounds = l.bounds = lnv_rect(x, y, 16.0f, 19.0f);
        l.blend = i;
        lnv_canvas_push_layer(c, &group);
        lnv_canvas_fill_rounded_rect(c, lnv_rect(x, y, 12.0f, 12.0f), lnv_corner_radii(3.0f), &under);
        lnv_canvas_push_blend_layer(c, &l);
        lnv_canvas_fill_ellipse(c, lnv_rect(x + 3.0f, y + 5.0f, 13.0f, 13.0f), &over);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
}

static void gs_draw(LnvCanvas *c, void *user)
{
    gs_strokes(c);
    gs_fills(c, (const LnvRender2DImage *)user);
    gs_fades(c);
    gs_modes(c);
}

static void gs_run(LnvGpuBackend backend, const char *backend_name, const char *scene, float scale)
{
    static const uint32_t squares[4] = {0xFFF2E8E4u, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFF2E8E4u};
    uint32_t dot[14 * 14], i, w = (uint32_t)((float)GS_W * scale), h = (uint32_t)((float)GS_H * scale);
    LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
    LnvRender2DImage images[2];
    unsigned char *packed;
    char msg[512];
    SfFx f;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    d.width = d.height = 2u;
    d.pixels = squares;
    LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &images[0]));
    for (i = 0u; i < 196u; ++i) {   /* a teal dot on pale teal */
        float x = (float)(i % 14u) - 6.5f, y = (float)(i / 14u) - 6.5f, t = 4.5f - sqrtf(x * x + y * y);
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        dot[i] = 0xFF000000u | (uint32_t)(238.0f - 74.0f * t) << 16 | (uint32_t)(246.0f - 52.0f * t) << 8 | (uint32_t)(222.0f - 194.0f * t);
    }
    d.width = d.height = 14u;
    d.pixels = dot;
    LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &images[1]));
    LNV_CHECK_OK(sf_render(&f, scale, lnv_color8(245, 247, 251, 255), gs_draw, images));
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

#define DEFINE_STYLES_GOLDEN(name, backend_enum)                                                    \
    static void gs_##name##_100(void) { gs_run(backend_enum, #name, "r2d_styles_100", 1.0f); }      \
    static void gs_##name##_125(void) { gs_run(backend_enum, #name, "r2d_styles_125", 1.25f); }     \
    static void gs_##name##_200(void) { gs_run(backend_enum, #name, "r2d_styles_200", 2.0f); }      \
    LNV_TEST_SUITE(golden_styles_##name) = {                                                        \
        {"golden." #name ".r2d_styles_100", gs_##name##_100},                                       \
        {"golden." #name ".r2d_styles_125", gs_##name##_125},                                       \
        {"golden." #name ".r2d_styles_200", gs_##name##_200},                                       \
    };                                                                                              \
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
