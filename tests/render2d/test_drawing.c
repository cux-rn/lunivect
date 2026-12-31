/*
 * Lunivect tests - drawings (T6-PAR-11, RFC-0056 §2): every command gives the pixels of the canvas function that it stands for,
 * colors, images that are drawings, and data that is broken in every place.
 * SPDX-License-Identifier: MIT
 */
#include "styles_fixture.h"
#include "lnvd_writer.h"

#include "lunivect/render2d_effects.h"

#include <float.h>

/* ==== Scenes: once written as data, and once drawn ============================================= */

typedef struct DrOut {
    DwData *d;        /* write */
    LnvCanvas *c;     /* or draw */
    LnvRect masked;   /* bounds of the mask that is open */
} DrOut;

static const LnvPathVerb k_star_verbs[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
static const LnvVec2 k_star_points[] = {{60.0f, 6.0f}, {83.0f, 76.0f}, {23.0f, 33.0f}, {97.0f, 33.0f}, {37.0f, 76.0f}};
static const LnvPathVerb k_curve_verbs[] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_QUAD_TO, LNV_PATH_LINE_TO};
static const LnvVec2 k_curve_points[] = {{12.0f, 70.0f}, {30.0f, -20.0f}, {60.0f, 110.0f}, {80.0f, 30.0f}, {100.0f, 5.0f}, {108.0f, 40.0f}, {104.0f, 70.0f}};
static const LnvPathVerb k_square_verbs[] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
static const LnvVec2 k_square_points[] = {{20.0f, 15.0f}, {90.0f, 20.0f}, {80.0f, 60.0f}, {25.0f, 70.0f}};

static LnvPathData dr_path(const LnvPathVerb *verbs, uint32_t nv, const LnvVec2 *points, uint32_t np)
{
    LnvPathData p;
    p.verbs = verbs;
    p.verb_count = nv;
    p.points = points;
    p.point_count = np;
    return p;
}
static LnvPathData dr_star(void) { return dr_path(k_star_verbs, 6u, k_star_points, 5u); }
static LnvPathData dr_curve(void) { return dr_path(k_curve_verbs, 4u, k_curve_points, 7u); }
static LnvPathData dr_square(void) { return dr_path(k_square_verbs, 5u, k_square_points, 4u); }

static LnvStroke dr_line(float width, LnvStrokeCap cap, LnvStrokeJoin join, float miter)
{
    LnvStroke s;
    memset(&s, 0, sizeof(s));
    s.width = width;
    s.cap = cap;
    s.join = join;
    s.miter_limit = miter;
    return s;
}

static void o_transform(DrOut *o, LnvMat3 m)
{
    if (o->d != NULL) dw_transform(o->d, m);
    else lnv_canvas_push_transform(o->c, &m);
}
static void o_clip_rect(DrOut *o, LnvRect r)
{
    if (o->d != NULL) dw_clip_rect(o->d, r);
    else lnv_canvas_push_clip_rect(o->c, r);
}
static void o_clip_path(DrOut *o, LnvPathData p, LnvFillRule rule)
{
    if (o->d != NULL) dw_clip_path(o->d, dw_path(o->d, &p), rule);
    else lnv_canvas_push_clip_path(o->c, &p, rule);
}
static void o_layer(DrOut *o, LnvRect bounds, float opacity)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.bounds = bounds;
    l.opacity = opacity;
    if (o->d != NULL) dw_layer(o->d, bounds, opacity);
    else lnv_canvas_push_layer(o->c, &l);
}
static void o_masked(DrOut *o, LnvRect bounds)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.bounds = o->masked = bounds;
    if (o->d != NULL) dw_masked(o->d, bounds);
    else lnv_canvas_push_layer(o->c, &l);
}
static void o_mask(DrOut *o, bool by_brightness)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp f = lnv_effect_luminance_to_alpha();
    l.bounds = o->masked;
    l.blend = LNV_CANVAS_BLEND_DST_IN;
    if (by_brightness) {
        l.filters = &f;
        l.filter_count = 1u;
    }
    if (o->d != NULL) dw_mask(o->d, by_brightness);
    else lnv_canvas_push_blend_layer(o->c, &l);
}
static void o_pop(DrOut *o, int count)   /* `count` on the canvas, one command */
{
    if (o->d != NULL) {
        dw_pop(o->d);
        return;
    }
    while (count-- > 0) lnv_canvas_pop(o->c);
}
static LnvCanvasPaint dr_paint_with(const LnvPaint *paint, const LnvMat3 *m)
{
    LnvCanvasPaint p = lnv_canvas_paint_from(*paint);
    p.flags = LNV_CANVAS_PAINT_NO_DITHER;
    if (m != NULL) p.transform = *m;
    return p;
}
static void o_fill(DrOut *o, LnvPathData p, LnvFillRule rule, LnvPaint paint, const LnvMat3 *m)
{
    if (o->d != NULL) {
        dw_fill(o->d, dw_path(o->d, &p), rule, &paint, 0u, m);
    } else if (m == NULL) {
        lnv_canvas_fill_path(o->c, &p, rule, &paint);
    } else {
        LnvCanvasPaint with = dr_paint_with(&paint, m);
        LnvCanvasShape s = lnv_canvas_shape_path(&p);
        s.fill_rule = rule;
        lnv_canvas_fill_shape(o->c, &s, &with);
    }
}
static void o_stroke(DrOut *o, LnvPathData p, LnvStroke line, const float *dashes, uint32_t count, float offset, LnvPaint paint, const LnvMat3 *m)
{
    if (o->d != NULL) {
        dw_stroke(o->d, dw_path(o->d, &p), &line, dashes, count, offset, &paint, 0u, m);
    } else if (m == NULL && dashes == NULL) {
        lnv_canvas_stroke_path(o->c, &p, &line, &paint);
    } else {
        LnvCanvasPaint with = dr_paint_with(&paint, m);
        LnvCanvasShape s = lnv_canvas_shape_path(&p);
        LnvCanvasStroke cs = lnv_canvas_stroke_default(line.width);
        cs.stroke = line;
        cs.dashes = dashes;
        cs.dash_count = count;
        cs.dash_offset = offset;
        lnv_canvas_stroke_shape(o->c, &s, &cs, &with);
    }
}
static void o_rect(DrOut *o, LnvRect r, LnvCornerRadii radii, LnvPaint paint, const LnvMat3 *m)
{
    if (o->d != NULL) {
        dw_fill_rect(o->d, r, radii, &paint, 0u, m);
    } else if (m == NULL) {
        lnv_canvas_fill_rounded_rect(o->c, r, radii, &paint);
    } else {
        LnvCanvasPaint with = dr_paint_with(&paint, m);
        LnvCanvasShape s = lnv_canvas_shape_rounded_rect(r, radii);
        lnv_canvas_fill_shape(o->c, &s, &with);
    }
}
static void o_ellipse(DrOut *o, LnvRect r, LnvPaint paint, const LnvMat3 *m)
{
    if (o->d != NULL) {
        dw_fill_ellipse(o->d, r, &paint, 0u, m);
    } else if (m == NULL) {
        lnv_canvas_fill_ellipse(o->c, r, &paint);
    } else {
        LnvCanvasPaint with = dr_paint_with(&paint, m);
        LnvCanvasShape s = lnv_canvas_shape_ellipse(r);
        lnv_canvas_fill_shape(o->c, &s, &with);
    }
}

static LnvPaint dr_solid(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { return lnv_paint_solid(lnv_color8(r, g, b, a)); }

static LnvPaint dr_linear(LnvVec2 from, LnvVec2 to, const LnvGradientStop *stops, uint32_t count)
{
    LnvPaint p;
    memset(&p, 0, sizeof(p));
    p.kind = LNV_PAINT_LINEAR_GRADIENT;
    p.p0 = from;
    p.p1 = to;
    p.stops = stops;
    p.stop_count = count;
    return p;
}
static LnvPaint dr_radial(LnvVec2 center, float radius, const LnvGradientStop *stops, uint32_t count)
{
    LnvPaint p = dr_linear(center, center, stops, count);
    p.kind = LNV_PAINT_RADIAL_GRADIENT;
    p.radius = radius;
    return p;
}

static LnvMat3 dr_matrix(float a, float b, float c, float d, float e, float f)
{
    LnvMat3 m;
    m.m[0] = a;
    m.m[1] = b;
    m.m[2] = 0.0f;
    m.m[3] = c;
    m.m[4] = d;
    m.m[5] = 0.0f;
    m.m[6] = e;
    m.m[7] = f;
    m.m[8] = 1.0f;
    return m;
}

static const LnvGradientStop k_stops[3] = {{0.0f, {250u, 40u, 30u, 255u}}, {0.4f, {240u, 220u, 60u, 160u}}, {1.0f, {20u, 60u, 200u, 255u}}};

static void sc_paths(DrOut *o)
{
    o_fill(o, dr_star(), LNV_FILL_EVEN_ODD, dr_solid(200u, 60u, 20u, 255u), NULL);
    o_stroke(o, dr_curve(), dr_line(5.0f, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 0.0f), NULL, 0u, 0.0f, dr_solid(20u, 60u, 200u, 180u), NULL);
    o_stroke(o, dr_square(), dr_line(3.0f, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 1.2f), NULL, 0u, 0.0f, dr_solid(20u, 140u, 40u, 255u), NULL);
    o_stroke(o, dr_star(), dr_line(2.0f, LNV_STROKE_CAP_SQUARE, LNV_STROKE_JOIN_BEVEL, 9.0f), NULL, 0u, 0.0f, dr_solid(0u, 0u, 0u, 255u), NULL);
}
static void sc_nonzero(DrOut *o) { o_fill(o, dr_square(), LNV_FILL_NONZERO, dr_solid(10u, 90u, 160u, 200u), NULL); }
static void sc_boxes(DrOut *o)
{
    LnvCornerRadii radii = {2.0f, 9.0f, 0.0f, 14.0f};
    o_rect(o, lnv_rect(4.25f, 5.0f, 40.0f, 30.5f), lnv_corner_radii(0.0f), dr_solid(200u, 60u, 20u, 255u), NULL);
    o_rect(o, lnv_rect(30.0f, 20.0f, 60.0f, 40.0f), radii, dr_solid(20u, 140u, 40u, 140u), NULL);
    o_ellipse(o, lnv_rect(60.0f, 30.0f, 50.0f, 44.0f), dr_solid(20u, 60u, 200u, 255u), NULL);
}
static void sc_nested(DrOut *o)
{
    o_transform(o, dr_matrix(0.9f, 0.2f, -0.3f, 0.8f, 20.0f, 4.0f));
    o_clip_rect(o, lnv_rect(10.0f, 8.0f, 70.0f, 60.0f));
    o_fill(o, dr_square(), LNV_FILL_NONZERO, dr_solid(200u, 60u, 20u, 255u), NULL);
    o_transform(o, dr_matrix(0.5f, 0.0f, 0.0f, -0.5f, 30.0f, 60.0f));
    o_stroke(o, dr_curve(), dr_line(4.0f, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 0.0f), NULL, 0u, 0.0f, dr_solid(20u, 60u, 200u, 255u), NULL);
    o_pop(o, 1);
    o_ellipse(o, lnv_rect(20.0f, 20.0f, 30.0f, 20.0f), dr_solid(255u, 220u, 20u, 255u), NULL);
    o_pop(o, 1);
    o_pop(o, 1);
    o_clip_path(o, dr_star(), LNV_FILL_EVEN_ODD);
    o_rect(o, lnv_rect(0.0f, 0.0f, 120.0f, 50.0f), lnv_corner_radii(0.0f), dr_solid(0u, 0u, 0u, 255u), NULL);
    o_pop(o, 1);
}
static void sc_layers(DrOut *o)
{
    o_layer(o, lnv_rect(10.0f, 10.0f, 90.0f, 62.0f), 0.5f);
    o_rect(o, lnv_rect(10.0f, 10.0f, 60.0f, 40.0f), lnv_corner_radii(6.0f), dr_solid(200u, 60u, 20u, 255u), NULL);
    o_ellipse(o, lnv_rect(50.0f, 22.0f, 50.0f, 50.0f), dr_solid(20u, 60u, 200u, 255u), NULL);
    o_pop(o, 1);
}
static void sc_masks(DrOut *o)
{
    o_masked(o, lnv_rect(6.0f, 6.0f, 100.0f, 68.0f));
    o_rect(o, lnv_rect(6.0f, 6.0f, 100.0f, 68.0f), lnv_corner_radii(0.0f), dr_solid(200u, 60u, 20u, 255u), NULL);
    o_mask(o, true);
    o_ellipse(o, lnv_rect(10.0f, 10.0f, 60.0f, 60.0f), dr_solid(255u, 255u, 255u, 255u), NULL);
    o_ellipse(o, lnv_rect(40.0f, 10.0f, 60.0f, 60.0f), dr_solid(120u, 90u, 200u, 200u), NULL);
    o_pop(o, 2);
    o_masked(o, lnv_rect(0.0f, 0.0f, 120.0f, 80.0f));
    o_stroke(o, dr_curve(), dr_line(9.0f, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_ROUND, 0.0f), NULL, 0u, 0.0f, dr_solid(20u, 60u, 200u, 255u), NULL);
    o_mask(o, false);
    o_masked(o, lnv_rect(20.0f, 0.0f, 90.0f, 80.0f));   /* a mask that has a mask */
    o_rect(o, lnv_rect(30.0f, 0.0f, 60.0f, 80.0f), lnv_corner_radii(0.0f), dr_solid(0u, 0u, 0u, 150u), NULL);
    o_mask(o, true);
    o_rect(o, lnv_rect(20.0f, 20.0f, 90.0f, 40.0f), lnv_corner_radii(12.0f), dr_solid(255u, 255u, 255u, 255u), NULL);
    o_pop(o, 2);
    o_pop(o, 2);
}
static void sc_gradients(DrOut *o)
{
    const LnvMat3 squash = dr_matrix(1.6f, 0.2f, -0.4f, 0.6f, -20.0f, 18.0f);
    o_rect(o, lnv_rect(2.0f, 2.0f, 50.0f, 30.0f), lnv_corner_radii(4.0f), dr_linear(lnv_vec2(10.0f, 5.0f), lnv_vec2(40.0f, 25.0f), k_stops, 3u), NULL);
    o_fill(o, dr_star(), LNV_FILL_EVEN_ODD, dr_radial(lnv_vec2(60.0f, 45.0f), 20.0f, k_stops, 3u), NULL);
    {
        LnvPaint again = dr_radial(lnv_vec2(60.0f, 45.0f), 9.0f, k_stops, 3u);
        LnvPaint back = dr_linear(lnv_vec2(70.0f, 5.0f), lnv_vec2(80.0f, 5.0f), k_stops, 2u);
        again.spread = LNV_GRADIENT_REPEAT;
        back.spread = LNV_GRADIENT_REFLECT;
        o_ellipse(o, lnv_rect(66.0f, 40.0f, 50.0f, 36.0f), again, &squash);
        o_rect(o, lnv_rect(60.0f, 2.0f, 56.0f, 14.0f), lnv_corner_radii(3.0f), back, NULL);
        o_rect(o, lnv_rect(2.0f, 50.0f, 36.0f, 28.0f), lnv_corner_radii(3.0f), again, &squash);
        o_stroke(o, dr_curve(), dr_line(6.0f, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 0.0f), NULL, 0u, 0.0f, back, NULL);
        o_stroke(o, dr_square(), dr_line(4.0f, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 0.0f), NULL, 0u, 0.0f, again, &squash);
    }
    o_fill(o, dr_square(), LNV_FILL_NONZERO, dr_radial(lnv_vec2(60.0f, 45.0f), 30.0f, k_stops, 3u), &squash);
}
static void sc_dashes(DrOut *o)
{
    static const float k_dashes[] = {7.0f, 4.0f, 0.0f, 5.0f};
    const LnvMat3 squash = dr_matrix(1.6f, 0.0f, 0.0f, 0.6f, -20.0f, 18.0f);
    o_stroke(o, dr_curve(), dr_line(3.0f, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_ROUND, 0.0f), k_dashes, 4u, 2.5f, dr_solid(200u, 60u, 20u, 255u), NULL);
    o_stroke(o, dr_square(), dr_line(2.0f, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 0.0f), k_dashes, 1u, -3.0f,
             dr_linear(lnv_vec2(20.0f, 5.0f), lnv_vec2(90.0f, 5.0f), k_stops, 3u), NULL);
    o_stroke(o, dr_star(), dr_line(2.0f, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 0.0f), k_dashes, 2u, 0.0f,
             dr_radial(lnv_vec2(60.0f, 45.0f), 40.0f, k_stops, 3u), &squash);
}

typedef struct DrScene {
    const char *name;
    void (*make)(DrOut *o);
} DrScene;
static const DrScene k_scenes[] = {
    {"paths", sc_paths}, {"nonzero", sc_nonzero}, {"boxes", sc_boxes}, {"nested", sc_nested}, {"layers", sc_layers},
    {"masks", sc_masks}, {"gradients", sc_gradients}, {"dashes", sc_dashes},
};
#define DR_SCENES (sizeof(k_scenes) / sizeof(k_scenes[0]))

static void dr_write(DwData *d, void (*make)(DrOut *o))
{
    DrOut o;
    memset(&o, 0, sizeof(o));
    o.d = d;
    dw_init(d, 120.0f, 80.0f);
    make(&o);
    dw_finish(d);
}

/* ==== Drawing ================================================================================= */

typedef struct DrShow {
    const LnvDrawing *drawing;               /* or */
    void (*make)(DrOut *o);
    LnvRect dst;
    const LnvDrawingDrawDesc *desc;
    LnvRender2DImage image;                  /* or */
    const LnvRect *src;
    LnvColor8 tint;
    const LnvMat3 *around;
    bool no_snapping;
} DrShow;

static void dr_show(LnvCanvas *c, void *user)
{
    const DrShow *s = (const DrShow *)user;
    LnvPaint behind = dr_solid(230u, 235u, 240u, 255u);
    int i;
    for (i = 0; i < 6; ++i) lnv_canvas_fill_rect(c, lnv_rect((float)(i * 30), 0.0f, 12.0f, 120.0f), &behind);
    if (s->around != NULL) lnv_canvas_push_transform(c, s->around);
    if (s->no_snapping) lnv_canvas_push_snapping(c, false);
    if (s->image.id != 0u) {
        lnv_canvas_draw_image(c, s->image, s->src, s->dst, s->tint, LNV_CANVAS_SAMPLING_LINEAR);
    } else if (s->drawing != NULL) {
        lnv_canvas_draw_drawing(c, s->drawing, s->dst, s->desc);
    } else if (s->make != NULL) {
        DrOut o;
        LnvMat3 m = dr_matrix(s->dst.w / 120.0f, 0.0f, 0.0f, s->dst.h / 80.0f, s->dst.x, s->dst.y);
        memset(&o, 0, sizeof(o));
        o.c = c;
        lnv_canvas_push_snapping(c, false);
        lnv_canvas_push_transform(c, &m);
        s->make(&o);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
    if (s->no_snapping) lnv_canvas_pop(c);
    if (s->around != NULL) lnv_canvas_pop(c);
}

static const LnvColor8 k_paper = {255u, 255u, 255u, 255u};

static void dr_render(SfFx *f, const DrShow *s)
{
    LNV_CHECK_OK(sf_render(f, 1.0f, k_paper, dr_show, (void *)(uintptr_t)s));
    sf_read(f);
}

/* A copy of the last picture; free it. */
static unsigned char *dr_keep(const SfFx *f)
{
    unsigned char *p = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    if (p == NULL) abort();
    memcpy(p, f->px, (size_t)SF_PITCH * SF_H);
    return p;
}

/* Every command has the pixels of the function it stands for, at several sizes. */
static void run_drawing_commands(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const LnvRect k_dst[] = {{20.0f, 20.0f, 120.0f, 80.0f}, {3.0f, 2.0f, 60.0f, 90.0f}, {-200.0f, -110.0f, 480.0f, 320.0f}};
    static DwData d;
    SfFx f;
    uint32_t i, j;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < DR_SCENES; ++i) {
        LnvDrawing *drawing = NULL;
        dr_write(&d, k_scenes[i].make);
        LNV_CHECK_OK(dw_create(f.ctx, d.bytes, d.size, (i & 1u) != 0u, &drawing));
        LNV_REQUIRE(drawing != NULL);
        LNV_CHECK(lnv_drawing_size(drawing).x == 120.0f && lnv_drawing_size(drawing).y == 80.0f && !lnv_drawing_uses_current_color(drawing));
        for (j = 0u; j < 3u; ++j) {
            DrShow s;
            unsigned char *want;
            char what[64];
            memset(&s, 0, sizeof(s));
            s.dst = k_dst[j];
            dr_render(&f, &s);          /* nothing: that the scene draws something */
            want = dr_keep(&f);
            s.make = k_scenes[i].make;
            dr_render(&f, &s);
            LNV_CHECK(memcmp(want, f.px, (size_t)SF_PITCH * SF_H) != 0);
            free(want);
            want = dr_keep(&f);
            s.make = NULL;
            s.drawing = drawing;
            dr_render(&f, &s);
            snprintf(what, sizeof(what), "%s, size %u", k_scenes[i].name, (unsigned)j);
            sf_expect_kept(&f, want, what);   /* the second time they are drawn from the atlas (kept.c) */
            free(want);
        }
        lnv_drawing_release(drawing);
        dw_free(&d);
    }
    sf_destroy(&f);
}

/* ==== Colors ================================================================================== */

/* Four boxes of 30 x 80: a color, currentColor half transparent, a gradient that is one flat color of its own and of currentColor,
 * and a box behind a mask whose colors are black and currentColor. That one comes first: the mask must not go on behind its end. */
static void dr_write_colors(DwData *d)
{
    static const LnvGradientStop k_flat[2] = {{0.0f, {100u, 150u, 200u, 128u}}, {1.0f, {100u, 150u, 200u, 128u}}};
    LnvPaint own = dr_solid(100u, 150u, 200u, 128u), white = dr_solid(255u, 255u, 255u, 255u), shade = dr_solid(0u, 0u, 0u, 255u);
    LnvPaint gradient = dr_linear(lnv_vec2(0.0f, 0.0f), lnv_vec2(0.0f, 80.0f), k_flat, 2u);
    dw_init(d, 120.0f, 80.0f);
    dw_masked(d, lnv_rect(90.0f, 0.0f, 30.0f, 80.0f));
    dw_fill_rect(d, lnv_rect(90.0f, 0.0f, 30.0f, 80.0f), lnv_corner_radii(0.0f), &own, 0u, NULL);
    dw_mask(d, true);
    dw_fill_rect(d, lnv_rect(90.0f, 0.0f, 30.0f, 80.0f), lnv_corner_radii(0.0f), &white, 0u, NULL);
    dw_fill_rect(d, lnv_rect(90.0f, 40.0f, 30.0f, 20.0f), lnv_corner_radii(0.0f), &shade, 0u, NULL);
    dw_fill_rect(d, lnv_rect(90.0f, 60.0f, 30.0f, 20.0f), lnv_corner_radii(0.0f), &white, 1u, NULL);
    dw_pop(d);
    dw_fill_rect(d, lnv_rect(0.0f, 0.0f, 30.0f, 80.0f), lnv_corner_radii(0.0f), &own, 0u, NULL);
    dw_fill_rect(d, lnv_rect(30.0f, 0.0f, 30.0f, 80.0f), lnv_corner_radii(0.0f), &own, 1u, NULL);
    dw_fill_rect(d, lnv_rect(60.0f, 0.0f, 15.0f, 80.0f), lnv_corner_radii(0.0f), &gradient, 0u, NULL);
    dw_fill_rect(d, lnv_rect(75.0f, 0.0f, 15.0f, 80.0f), lnv_corner_radii(0.0f), &gradient, 3u, NULL);
    dw_finish(d);
}

static double dr_over(double under, double c, double a) { return under + (c - under) * a / 255.0; }

/* `c` over `under`, both opaque in the end. */
static void dr_expect(const SfFx *f, int x, int y, const double under[3], const double c[3], double a, const char *what)
{
    const unsigned char *p = sf_at(f, x, y);
    int i;
    for (i = 0; i < 3; ++i) {
        double want = dr_over(under[i], c[i], a);
        if (fabs((double)p[i] - want) > 1.5) lnv_test_failf(__FILE__, __LINE__, "%s (%d, %d): %d, not %.1f, in component %d", what, x, y, (int)p[i], want, i);
    }
}

static void run_drawing_colors(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static DwData d;
    static const double k_white[3] = {255.0, 255.0, 255.0}, k_own[3] = {100.0, 150.0, 200.0}, k_black[3] = {0.0, 0.0, 0.0};
    SfFx f;
    LnvDrawing *drawing = NULL;
    LnvDrawingDrawDesc desc = lnv_drawing_draw_desc_default();
    DrShow s;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    dr_write_colors(&d);
    LNV_CHECK_OK(dw_create(f.ctx, d.bytes, d.size, false, &drawing));
    dw_free(&d);     /* it was copied */
    LNV_REQUIRE(drawing != NULL);
    LNV_CHECK(lnv_drawing_uses_current_color(drawing));
    memset(&s, 0, sizeof(s));
    s.drawing = drawing;
    s.dst = lnv_rect(20.0f, 20.0f, 120.0f, 80.0f);

    dr_render(&f, &s);            /* no desc: black */
    dr_expect(&f, 46, 60, k_white, k_own, 128.0, "own");    /* the paper is white between 42 and 60 */
    dr_expect(&f, 74, 60, k_white, k_black, 128.0, "current");
    dr_expect(&f, 82, 60, k_white, k_own, 128.0, "gradient");
    dr_expect(&f, 105, 60, k_white, k_black, 128.0, "gradient, current");
    dr_expect(&f, 114, 40, k_white, k_own, 128.0, "masked, white");
    dr_expect(&f, 114, 70, k_white, k_own, 0.0, "masked, black");
    dr_expect(&f, 114, 90, k_white, k_own, 0.0, "masked, current");

    s.desc = &desc;
    desc.current = lnv_color8(200u, 100u, 0u, 128u);
    {
        const double k_cur[3] = {200.0, 100.0, 0.0};
        dr_render(&f, &s);
        dr_expect(&f, 46, 60, k_white, k_own, 128.0, "own");
        dr_expect(&f, 74, 60, k_white, k_cur, 64.0, "current");
        dr_expect(&f, 82, 60, k_white, k_own, 128.0, "gradient");
        dr_expect(&f, 105, 60, k_white, k_cur, 64.0, "gradient, current");

        desc.flags = LNV_DRAWING_RECOLOR;
        dr_render(&f, &s);
        dr_expect(&f, 46, 60, k_white, k_cur, 64.0, "recolor: own");
        dr_expect(&f, 82, 60, k_white, k_cur, 64.0, "recolor: gradient");
        dr_expect(&f, 114, 40, k_white, k_cur, 64.0, "recolor: masked");   /* the white in the mask is still white */
        dr_expect(&f, 114, 70, k_white, k_cur, 0.0, "recolor: masked, black");
    }
    desc = lnv_drawing_draw_desc_default();
    desc.current = lnv_color8(255u, 255u, 255u, 255u);
    desc.tint = lnv_color8(128u, 255u, 0u, 128u);
    {
        const double k_own_tinted[3] = {50.0, 150.0, 0.0}, k_cur_tinted[3] = {128.0, 255.0, 0.0};
        dr_render(&f, &s);
        dr_expect(&f, 46, 60, k_white, k_own_tinted, 64.0, "tint: own");
        dr_expect(&f, 74, 60, k_white, k_cur_tinted, 64.0, "tint: current");
        dr_expect(&f, 82, 60, k_white, k_own_tinted, 64.0, "tint: gradient");
        dr_expect(&f, 114, 40, k_white, k_own_tinted, 64.0, "tint: masked");
        dr_expect(&f, 114, 90, k_white, k_own_tinted, 64.0, "tint: masked, current is white");
    }
    lnv_drawing_release(drawing);
    sf_destroy(&f);
}

/* ==== Where it goes, and what is wrong ========================================================= */

typedef struct DrDeep {
    const LnvDrawing *drawing;
    uint32_t places, layers;
    LnvResult seen;
    LnvContext *ctx;
    char text[200];
} DrDeep;

static void dr_show_deep(LnvCanvas *c, void *user)
{
    DrDeep *s = (DrDeep *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint after = dr_solid(1u, 2u, 3u, 255u);
    uint32_t i;
    for (i = 0u; i < s->places; ++i) lnv_canvas_push_opacity(c, 1.0f);
    for (i = 0u; i < s->layers; ++i) lnv_canvas_push_layer(c, &l);
    lnv_canvas_draw_drawing(c, s->drawing, lnv_rect(20.0f, 20.0f, 120.0f, 80.0f), NULL);
    for (i = 0u; i < s->places + s->layers; ++i) lnv_canvas_pop(c);
    s->seen = lnv_canvas_error(c);
    snprintf(s->text, sizeof(s->text), "%s", lnv_context_last_error(s->ctx));
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 10.0f, 10.0f), &after);
}

static void run_drawing_places(LnvGpuBackend backend)
{
    static DwData d;
    SfFx f;
    LnvDrawing *drawing = NULL;
    LnvDrawingDrawDesc desc = lnv_drawing_draw_desc_default();
    DrShow s;
    DrDeep deep;
    unsigned char *want, *blank;
    LnvMat3 half, turn = dr_matrix(0.0f, 1.0f, -1.0f, 0.0f, 130.0f, 0.0f);
    uint32_t i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    dr_write(&d, sc_paths);
    LNV_CHECK_OK(dw_create(f.ctx, d.bytes, d.size, true, &drawing));
    LNV_REQUIRE(drawing != NULL);
    memset(&s, 0, sizeof(s));
    s.drawing = drawing;
    dr_render(&f, &s);       /* `dst` is empty: nothing, and no error */
    blank = dr_keep(&f);
    s.drawing = NULL;
    dr_render(&f, &s);
    sf_expect_same(&f, blank, "an empty rectangle");
    s.drawing = drawing;
    s.dst = lnv_rect(20.0f, 20.0f, -5.0f, 80.0f);
    dr_render(&f, &s);
    sf_expect_same(&f, blank, "a negative width");

    /* The corner goes to the nearest pixel, all of it with it. */
    s.dst = lnv_rect(20.0f, 20.0f, 60.0f, 40.0f);
    dr_render(&f, &s);
    want = dr_keep(&f);
    s.dst = lnv_rect(20.4f, 19.6f, 60.0f, 40.0f);
    dr_render(&f, &s);
    sf_expect_kept(&f, want, "the corner between two pixels");
    half = dr_matrix(0.5f, 0.0f, 0.0f, 0.5f, 10.3f, 9.8f);    /* as 125 % and the like */
    s.around = &half;
    s.dst = lnv_rect(20.0f, 20.0f, 120.0f, 80.0f);
    dr_render(&f, &s);
    sf_expect_kept(&f, want, "the corner between two pixels, scaled");
    s.no_snapping = true;
    dr_render(&f, &s);
    LNV_CHECK(memcmp(want, f.px, (size_t)SF_PITCH * SF_H) != 0);   /* not while the canvas does not snap */
    s.no_snapping = false;
    free(want);
    s.around = &turn;                                              /* nor when it is turned */
    s.dst = lnv_rect(10.0f, 10.0f, 60.0f, 40.0f);
    dr_render(&f, &s);
    want = dr_keep(&f);
    s.dst = lnv_rect(10.4f, 10.0f, 60.0f, 40.0f);
    dr_render(&f, &s);
    LNV_CHECK(memcmp(want, f.px, (size_t)SF_PITCH * SF_H) != 0);
    free(want);
    s.around = NULL;

    /* Wrong arguments cost that one call. */
    s.dst = lnv_rect(20.0f, 20.0f, 60.0f, 40.0f);
    s.desc = &desc;
    desc.flags = 2u;
    LNV_CHECK(sf_render(&f, 1.0f, k_paper, dr_show, &s) == LNV_ERR_INVALID_ARGUMENT);
    desc.flags = 0u;
    desc.size = 4u;
    LNV_CHECK(sf_render(&f, 1.0f, k_paper, dr_show, &s) == LNV_ERR_INVALID_ARGUMENT);
    s.desc = NULL;
    s.dst.x = NAN;
    LNV_CHECK(sf_render(&f, 1.0f, k_paper, dr_show, &s) == LNV_ERR_INVALID_ARGUMENT);
    memset(&deep, 0, sizeof(deep));
    deep.ctx = f.ctx;
    LNV_CHECK(sf_render(&f, 1.0f, k_paper, dr_show_deep, &deep) == LNV_ERR_INVALID_ARGUMENT);   /* no drawing */
    lnv_drawing_release(drawing);
    dw_free(&d);

    /* As deep as it is allowed, in a stack that has just enough places left, and one less. */
    dw_init(&d, 120.0f, 80.0f);
    for (i = 0u; i < 24u; ++i) dw_transform(&d, dr_matrix(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f));
    for (i = 0u; i < 6u; ++i) dw_layer(&d, lnv_rect(0.0f, 0.0f, 120.0f, 80.0f), 1.0f);
    {
        LnvPaint red = dr_solid(255u, 0u, 0u, 255u);
        dw_fill_rect(&d, lnv_rect(0.0f, 0.0f, 120.0f, 80.0f), lnv_corner_radii(0.0f), &red, 0u, NULL);
    }
    for (i = 0u; i < 30u; ++i) dw_pop(&d);
    dw_finish(&d);
    LNV_CHECK_OK(dw_create(f.ctx, d.bytes, d.size, true, &drawing));
    deep.drawing = drawing;
    deep.places = 32u;
    deep.layers = 0u;
    LNV_CHECK_OK(sf_render(&f, 1.0f, k_paper, dr_show_deep, &deep));
    sf_read(&f);
    LNV_CHECK(sf_at(&f, 80, 60)[0] == 255u && sf_at(&f, 80, 60)[1] == 0u);
    deep.places = 30u;
    deep.layers = 2u;
    LNV_CHECK_OK(sf_render(&f, 1.0f, k_paper, dr_show_deep, &deep));
    sf_read(&f);
    LNV_CHECK(sf_at(&f, 80, 60)[0] == 255u && sf_at(&f, 80, 60)[1] == 0u);
    for (i = 0u; i < 2u; ++i) {
        deep.places = i == 0u ? 33u : 0u;
        deep.layers = i == 0u ? 0u : 3u;
        LNV_CHECK(sf_render(&f, 1.0f, k_paper, dr_show_deep, &deep) == LNV_ERR_LIMIT_EXCEEDED && deep.seen == LNV_ERR_LIMIT_EXCEEDED);
        sf_read(&f);
        LNV_CHECK(strstr(deep.text, "32 places") != NULL && strstr(deep.text, "6 layers") != NULL);   /* before anything is drawn */
        LNV_CHECK(sf_at(&f, 80, 60)[1] == 255u);                       /* nothing of it */
        LNV_CHECK(sf_at(&f, 5, 5)[0] == 1u && sf_at(&f, 5, 5)[1] == 2u);   /* and all that comes after it */
    }
    lnv_drawing_release(drawing);
    dw_free(&d);
    free(blank);
    sf_destroy(&f);
}

/* ==== Images that are drawings ================================================================ */

typedef struct DrMisuse {
    LnvRender2DImage image;
    int what;
    LnvContext *ctx;
    char text[200];
} DrMisuse;

static void dr_misuse(LnvCanvas *c, void *user)
{
    DrMisuse *s = (DrMisuse *)user;
    LnvInsets in = {4.0f, 4.0f, 4.0f, 4.0f};
    LnvRect r = lnv_rect(0.0f, 0.0f, 50.0f, 50.0f);
    if (s->what == 0) {
        lnv_canvas_draw_nine_patch(c, s->image, in, r, in, lnv_color8(255u, 255u, 255u, 255u));
    } else {
        LnvCanvasShape shape = lnv_canvas_shape_rect(r);
        LnvCanvasPaint p = lnv_canvas_paint_from(dr_solid(255u, 255u, 255u, 255u));
        p.paint.kind = LNV_PAINT_PATTERN;
        p.image = s->image;
        lnv_canvas_fill_shape(c, &shape, &p);
    }
    snprintf(s->text, sizeof(s->text), "%s", lnv_context_last_error(s->ctx));
}

static void run_drawing_images(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static DwData d;
    static const uint32_t k_pixel = 0xFFFFFFFFu;
    SfFx f;
    LnvDrawing *drawing = NULL;
    LnvDrawingDrawDesc desc = lnv_drawing_draw_desc_default();
    LnvRender2DImage image = {0u}, second = {0u}, none = {7u};
    LnvRect part = lnv_rect(30.0f, 20.0f, 60.0f, 40.0f);
    DrShow s;
    DrMisuse wrong;
    unsigned char *want;
    uint32_t w = 0u, h = 0u;
    uint64_t objects;
    int x, y;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    objects = lnv_context_live_objects(f.ctx);
    dr_write_colors(&d);
    d.w = 119.6f;                 /* rounded for the size of the image; still all of it is drawn */
    d.h = 80.4f;
    dw_finish(&d);
    LNV_CHECK_OK(dw_create(f.ctx, d.bytes, d.size, false, &drawing));
    LNV_REQUIRE(drawing != NULL);
    LNV_CHECK(lnv_context_live_objects(f.ctx) == objects + 1u);
    LNV_CHECK_OK(lnv_render2d_image_from_drawing(f.r2d, drawing, &image));
    LNV_CHECK_OK(lnv_render2d_image_from_drawing(f.r2d, drawing, &second));
    LNV_CHECK(lnv_render2d_image_from_drawing(f.r2d, NULL, &none) == LNV_ERR_INVALID_ARGUMENT && none.id == 0u);
    LNV_CHECK(lnv_render2d_image_from_drawing(NULL, drawing, &none) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_render2d_image_from_drawing(f.r2d, drawing, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_render2d_image_size(f.r2d, image, &w, &h));
    LNV_CHECK(w == 120u && h == 80u);

    memset(&s, 0, sizeof(s));
    s.dst = lnv_rect(20.0f, 20.0f, 120.0f, 80.0f);
    s.drawing = drawing;
    s.desc = &desc;
    desc.tint = lnv_color8(200u, 255u, 100u, 220u);
    dr_render(&f, &s);
    want = dr_keep(&f);
    lnv_drawing_release(drawing);      /* the images hold it */
    s.image = image;
    s.tint = desc.tint;
    dr_render(&f, &s);
    sf_expect_same(&f, want, "as an image");

    /* A part of it, twice as large: where the whole at that size would have it, and nothing outside. */
    s.src = &part;
    s.dst = lnv_rect(10.0f, 10.0f, 120.0f, 80.0f);
    dr_render(&f, &s);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    s.src = NULL;
    s.dst = lnv_rect(10.0f - 60.0f, 10.0f - 40.0f, 240.0f, 160.0f);
    dr_render(&f, &s);
    for (y = 12; y < 88; y += 5) {
        for (x = 12; x < 128; x += 5) {
            if (memcmp(sf_at(&f, x, y), want + (size_t)y * SF_PITCH + (size_t)x * 4u, 4u) != 0) {
                lnv_test_failf(__FILE__, __LINE__, "a part of an image differs at (%d, %d)", x, y);
            }
        }
    }
    LNV_CHECK(want[60u * SF_PITCH + 138u * 4u] == 255u && want[95u * SF_PITCH + 20u * 4u] == 255u && want[95u * SF_PITCH + 20u * 4u + 2u] == 255u);
    free(want);

    /* What needs pixels says that there are none. */
    wrong.image = image;
    wrong.ctx = f.ctx;
    for (wrong.what = 0; wrong.what < 2; ++wrong.what) {
        LNV_CHECK(sf_render(&f, 1.0f, k_paper, dr_misuse, &wrong) == LNV_ERR_UNSUPPORTED);
        LNV_CHECK(strstr(wrong.text, "is a drawing and has no pixels") != NULL);
    }
    LNV_CHECK(lnv_render2d_image_update(f.r2d, image, 0u, 0u, 1u, 1u, &k_pixel, 0u) == LNV_ERR_UNSUPPORTED);

    lnv_render2d_image_destroy(f.r2d, image);
    LNV_CHECK(lnv_context_live_objects(f.ctx) == objects + 1u);
    LNV_CHECK(lnv_render2d_image_size(f.r2d, image, &w, &h) == LNV_ERR_STALE_HANDLE);
    s.image = second;                 /* it still draws; lnv_render2d_destroy lets go of it */
    dr_render(&f, &s);
    dw_free(&d);
    sf_destroy(&f);
}

/* ==== Broken data ============================================================================= */

typedef struct DrCtx {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    int fail_at;                    /* the allocation that fails, counted down; 0: none */
    LnvAllocator iface;
} DrCtx;

static void *dr_alloc(void *user, size_t size, size_t align)
{
    DrCtx *c = (DrCtx *)user;
    if (c->fail_at > 0 && --c->fail_at == 0) return NULL;
    return lnv_alloc(&c->tracker.iface, size, align);
}
static void *dr_realloc(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    DrCtx *c = (DrCtx *)user;
    if (c->fail_at > 0 && --c->fail_at == 0) return NULL;
    return lnv_realloc(&c->tracker.iface, ptr, old_size, new_size, align);
}
static void dr_free(void *user, void *ptr, size_t size, size_t align) { lnv_free(&((DrCtx *)user)->tracker.iface, ptr, size, align); }

static bool dr_ctx_init(DrCtx *c)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(c, 0, sizeof(*c));
    lnv_tracking_allocator_init(&c->tracker, lnv_default_allocator());
    c->iface = c->tracker.iface;
    c->iface.user = c;
    c->iface.alloc = dr_alloc;
    c->iface.realloc = dr_realloc;
    c->iface.free = dr_free;
    cd.allocator = &c->iface;
    cd.log = NULL;
    return lnv_context_create(&cd, &c->ctx) == LNV_OK;
}

static void dr_ctx_destroy(DrCtx *c)
{
    LnvAllocStats st;
    LNV_CHECK(lnv_context_live_objects(c->ctx) == 0u);
    lnv_context_destroy(c->ctx);
    lnv_tracking_allocator_stats(&c->tracker, &st);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&c->tracker);
}

/* One command of each kind, and both kinds of gradient. */
static void sc_everything(DrOut *o)
{
    static const float k_dashes[] = {7.0f, 4.0f};
    const LnvMat3 squash = dr_matrix(1.6f, 0.2f, -0.4f, 0.6f, -20.0f, 18.0f);
    o_transform(o, dr_matrix(1.0f, 0.0f, 0.5f, 1.0f, 2.0f, 3.0f));
    o_clip_rect(o, lnv_rect(1.0f, 2.0f, 100.0f, 70.0f));
    o_clip_path(o, dr_star(), LNV_FILL_EVEN_ODD);
    o_layer(o, lnv_rect(0.0f, 0.0f, 120.0f, 80.0f), 0.5f);
    o_masked(o, lnv_rect(0.0f, 0.0f, 120.0f, 80.0f));
    o_fill(o, dr_square(), LNV_FILL_NONZERO, dr_linear(lnv_vec2(1.0f, 2.0f), lnv_vec2(3.0f, 4.0f), k_stops, 3u), NULL);
    o_rect(o, lnv_rect(1.0f, 2.0f, 30.0f, 40.0f), lnv_corner_radii(5.0f), dr_radial(lnv_vec2(5.0f, 6.0f), 7.0f, k_stops, 3u), &squash);
    o_mask(o, true);
    o_ellipse(o, lnv_rect(1.0f, 2.0f, 30.0f, 40.0f), dr_solid(1u, 2u, 3u, 4u), NULL);
    o_pop(o, 2);
    o_pop(o, 1);
    o_pop(o, 1);
    o_pop(o, 1);
    o_stroke(o, dr_curve(), dr_line(3.0f, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_BEVEL, 4.0f), NULL, 0u, 0.0f, dr_solid(1u, 2u, 3u, 4u), NULL);
    o_stroke(o, dr_curve(), dr_line(3.0f, LNV_STROKE_CAP_ROUND, LNV_STROKE_JOIN_BEVEL, 4.0f), k_dashes, 2u, 1.0f, dr_solid(1u, 2u, 3u, 4u), NULL);
    o_pop(o, 1);
}

#define F_NAN 0x7FC00000u
#define F_INF 0x7F800000u
#define F_MINUS 0xBF800000u      /* -1 */
#define F_FAR 0x4A000000u        /* 2097152 */
#define F_TWO 0x40000000u

typedef struct DrBad {
    uint32_t op, word;           /* op 0: a word of the header */
    uint32_t value;
    LnvResult err;
    const char *says;
} DrBad;

static const DrBad k_bad[] = {
    {0u, 0u, 0x44564E4Du, LNV_ERR_INVALID_DATA, "no drawing"},
    {0u, 1u, 0x00030000u, LNV_ERR_INVALID_DATA, "no drawing"},                          /* version 0 */
    {0u, 1u, 0x00030002u, LNV_ERR_UNSUPPORTED, "version 2"},
    {0u, 1u, 0x000F0001u, LNV_ERR_INVALID_DATA, "header"},
    {0u, 1u, 0x00050001u, LNV_ERR_INVALID_DATA, "header"},                              /* does not say that it needs masks */
    {0u, 1u, 0x00060001u, LNV_ERR_INVALID_DATA, "header"},                              /* ... or a stretched gradient in a shape */
    {0u, 1u, 0x00030001u, LNV_ERR_INVALID_DATA, "header"},                              /* ... or dashes */
    {0u, 2u, 64u, LNV_ERR_INVALID_DATA, "bytes"},
    {0u, 3u, 0u, LNV_ERR_INVALID_DATA, "size of the drawing"},
    {0u, 4u, 0x00000001u, LNV_ERR_INVALID_DATA, "size of the drawing"},                 /* 1.4e-45: one divided by it is infinite */
    {0u, 3u, F_NAN, LNV_ERR_INVALID_DATA, "size of the drawing"},
    {0u, 3u, F_FAR, LNV_ERR_INVALID_DATA, "size of the drawing"},
    {0u, 4u, F_MINUS, LNV_ERR_INVALID_DATA, "size of the drawing"},
    {0u, 5u, 1u, LNV_ERR_INVALID_DATA, "header"},                                       /* nothing is in currentColor */
    {0u, 5u, 2u, LNV_ERR_INVALID_DATA, "header"},
    {0u, 6u, 0xFFFFFFFFu, LNV_ERR_INVALID_DATA, "commands"},
    {0u, 6u, 0u, LNV_ERR_INVALID_DATA, "bytes"},
    {0u, 7u, 0xFFFFFFFFu, LNV_ERR_INVALID_DATA, "points"},
    {0u, 8u, 0xFFFFFFF0u, LNV_ERR_INVALID_DATA, "verbs"},
    {0u, 9u, 0x20000000u, LNV_ERR_INVALID_DATA, "gradient stops"},
    {0u, 10u, 0x40000000u, LNV_ERR_INVALID_DATA, "dashes"},
    {0u, 11u, 1u, LNV_ERR_INVALID_DATA, "header"},
    {0u, 15u, 1u, LNV_ERR_INVALID_DATA, "header"},

    {DW_TRANSFORM, 0u, 0x700u, LNV_ERR_INVALID_DATA, "nothing that is known"},
    {DW_TRANSFORM, 0u, 0x70Du, LNV_ERR_INVALID_DATA, "nothing that is known"},
    {DW_TRANSFORM, 0u, 0x001u, LNV_ERR_INVALID_DATA, "length"},                         /* would stay where it is */
    {DW_TRANSFORM, 0u, 0x601u, LNV_ERR_INVALID_DATA, "length"},
    {DW_TRANSFORM, 0u, 0xFFFFFF01u, LNV_ERR_INVALID_DATA, "length"},
    {DW_TRANSFORM, 1u, F_NAN, LNV_ERR_INVALID_DATA, "number"},
    {DW_TRANSFORM, 6u, F_INF, LNV_ERR_INVALID_DATA, "number"},
    {DW_TRANSFORM, 5u, F_FAR, LNV_ERR_INVALID_DATA, "number"},
    {DW_CLIP_RECT, 1u, F_NAN, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_CLIP_RECT, 3u, F_MINUS, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_CLIP_RECT, 4u, F_INF, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_CLIP_PATH, 1u, 0xFFFFFFFFu, LNV_ERR_INVALID_DATA, "path that is not there"},
    {DW_CLIP_PATH, 1u, 1u, LNV_ERR_INVALID_DATA, "no path"},                            /* begins with a line */
    {DW_CLIP_PATH, 2u, 0xFFFFFFFFu, LNV_ERR_INVALID_DATA, "path that is not there"},
    {DW_CLIP_PATH, 2u, 0u, LNV_ERR_INVALID_DATA, "path that is not there"},
    {DW_CLIP_PATH, 2u, 4u, LNV_ERR_INVALID_DATA, "no path"},                            /* a point is left over */
    {DW_CLIP_PATH, 3u, 0xFFFFFFFEu, LNV_ERR_INVALID_DATA, "path that is not there"},
    {DW_CLIP_PATH, 4u, 4u, LNV_ERR_INVALID_DATA, "no path"},
    {DW_CLIP_PATH, 4u, 0x7FFFFFFFu, LNV_ERR_INVALID_DATA, "path that is not there"},
    {DW_CLIP_PATH, 5u, 2u, LNV_ERR_INVALID_DATA, "fill rule"},
    {DW_LAYER, 3u, F_MINUS, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_LAYER, 5u, F_TWO, LNV_ERR_INVALID_DATA, "opacity"},
    {DW_LAYER, 5u, F_NAN, LNV_ERR_INVALID_DATA, "opacity"},
    {DW_LAYER, 5u, F_MINUS, LNV_ERR_INVALID_DATA, "opacity"},
    {DW_MASKED, 2u, F_NAN, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_MASK, 1u, 2u, LNV_ERR_INVALID_DATA, "mask"},
    {DW_FILL, 5u, 2u, LNV_ERR_INVALID_DATA, "fill rule"},
    {DW_FILL, 6u, 4u, LNV_ERR_INVALID_DATA, "length"},                                  /* no such paint */
    {DW_FILL, 6u, 3u, LNV_ERR_INVALID_DATA, "length"},                                  /* a radial gradient is longer */
    {DW_FILL, 7u, 4u, LNV_ERR_INVALID_DATA, "gradient"},                                /* three from the fourth of six */
    {DW_FILL, 7u, 0xFFFFFFFFu, LNV_ERR_INVALID_DATA, "gradient"},
    {DW_FILL, 7u, 1u, LNV_ERR_INVALID_DATA, "out of order"},
    {DW_FILL, 8u, 1u, LNV_ERR_INVALID_DATA, "gradient"},
    {DW_FILL, 8u, 17u, LNV_ERR_INVALID_DATA, "gradient"},
    {DW_FILL, 8u, 0x303u, LNV_ERR_INVALID_DATA, "gradient"},                            /* no such spread */
    {DW_FILL, 9u, 8u, LNV_ERR_INVALID_DATA, "gradient"},                                /* the fourth of three is currentColor */
    {DW_FILL, 9u, 1u, LNV_ERR_INVALID_DATA, "header"},                                  /* and the header does not say that */
    {DW_FILL, 10u, F_NAN, LNV_ERR_INVALID_DATA, "number"},
    {DW_FILL, 13u, F_INF, LNV_ERR_INVALID_DATA, "number"},
    {DW_RECT, 3u, F_MINUS, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_RECT, 5u, F_MINUS, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_RECT, 8u, F_NAN, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_RECT, 13u, F_NAN, LNV_ERR_INVALID_DATA, "number"},                              /* cx */
    {DW_RECT, 15u, F_MINUS, LNV_ERR_INVALID_DATA, "number"},                            /* radius */
    {DW_RECT, 15u, 0u, LNV_ERR_INVALID_DATA, "number"},                                 /* ... of nothing: the canvas has no such gradient */
    {DW_RECT, 15u, 0x80000000u, LNV_ERR_INVALID_DATA, "number"},                        /* -0 */
    {DW_RECT, 16u, F_NAN, LNV_ERR_INVALID_DATA, "number"},                              /* the transform of the gradient */
    {DW_RECT, 21u, F_FAR, LNV_ERR_INVALID_DATA, "number"},
    {DW_ELLIPSE, 4u, F_MINUS, LNV_ERR_INVALID_DATA, "rectangle"},
    {DW_ELLIPSE, 5u, 1u, LNV_ERR_INVALID_DATA, "color"},                                /* currentColor, and more than 255 opaque */
    {DW_STROKE, 1u, 0x80000000u, LNV_ERR_INVALID_DATA, "path that is not there"},
    {DW_STROKE, 5u, F_MINUS, LNV_ERR_INVALID_DATA, "line"},
    {DW_STROKE, 6u, 3u, LNV_ERR_INVALID_DATA, "line"},
    {DW_STROKE, 6u, 0x300u, LNV_ERR_INVALID_DATA, "line"},
    {DW_STROKE, 7u, F_NAN, LNV_ERR_INVALID_DATA, "line"},
    {DW_DASHED, 5u, F_FAR, LNV_ERR_INVALID_DATA, "line"},
    {DW_DASHED, 8u, 1u, LNV_ERR_INVALID_DATA, "dashes"},
    {DW_DASHED, 8u, 0xFFFFFFFFu, LNV_ERR_INVALID_DATA, "dashes"},
    {DW_DASHED, 9u, 0u, LNV_ERR_INVALID_DATA, "dashes"},
    {DW_DASHED, 9u, 65u, LNV_ERR_INVALID_DATA, "dashes"},
    {DW_DASHED, 10u, F_NAN, LNV_ERR_INVALID_DATA, "dashes"},
};

static void dr_expect_bad(DrCtx *c, const DwData *d, LnvResult err, const char *says, const char *what, uint32_t a, uint32_t b)
{
    LnvDrawing *drawing = NULL;
    uint8_t *own = (uint8_t *)malloc(d->size);      /* of exactly that size, for the sanitizer */
    LnvResult r;
    LNV_REQUIRE(own != NULL);
    memcpy(own, d->bytes, d->size);
    r = dw_create(c->ctx, own, d->size, true, &drawing);
    if (r != err || drawing != NULL || strstr(lnv_context_last_error(c->ctx), says) == NULL) {
        lnv_test_failf(__FILE__, __LINE__, "%s %u, %u: %s, \"%s\", not %s with \"%s\"", what, (unsigned)a, (unsigned)b, lnv_result_name(r),
                       lnv_context_last_error(c->ctx), lnv_result_name(err), says);
    }
    lnv_drawing_release(drawing);
    free(own);
}

static void dr_set_word(DwData *d, size_t at, uint32_t value) { memcpy(d->bytes + at, &value, 4u); }

static void test_drawing_check(void)
{
    static DwData d;
    DrCtx c;
    LnvDrawing *drawing = NULL;
    LnvDrawingDesc desc = lnv_drawing_desc_default();
    const LnvDrawingPart *parts[3], *hole[1] = {NULL};
    uint32_t i;
    size_t n;
    LNV_REQUIRE(dr_ctx_init(&c));
    dr_write(&d, sc_everything);
    LNV_CHECK_OK(dw_create(c.ctx, d.bytes, d.size, true, &drawing));
    LNV_REQUIRE(drawing != NULL);
    lnv_drawing_retain(drawing);
    lnv_drawing_release(drawing);
    LNV_CHECK(lnv_drawing_size(drawing).x == 120.0f);
    lnv_drawing_release(drawing);
    lnv_drawing_retain(NULL);
    lnv_drawing_release(NULL);
    LNV_CHECK(lnv_drawing_size(NULL).x == 0.0f && !lnv_drawing_uses_current_color(NULL));

    /* Every field, once */
    for (i = 0u; i < sizeof(k_bad) / sizeof(k_bad[0]); ++i) {
        const DrBad *b = &k_bad[i];
        size_t at = b->op == 0u ? b->word * 4u : dw_byte_of(&d, b->op, b->word);
        uint32_t was;
        memcpy(&was, d.bytes + at, 4u);
        LNV_CHECK(was != b->value);
        dr_set_word(&d, at, b->value);
        dr_expect_bad(&c, &d, b->err, b->says, b->op == 0u ? "header" : "command", b->op, b->word);
        dr_set_word(&d, at, was);
    }
    /* The tables */
    d.points[1].x = NAN;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "no path", "a point", 1u, 0u);
    d.points[1].x = 2.0e6f;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "too far away", "a point", 1u, 1u);
    d.points[1].x = 83.0f;
    d.stops[1].offset = 1.5f;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "out of order", "a stop", 1u, 0u);
    d.stops[1].offset = NAN;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "out of order", "a stop", 1u, 1u);
    d.stops[1].offset = 0.4f;
    d.dashes[1] = -1.0f;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "dashes", "a dash", 1u, 0u);
    d.dashes[0] = d.dashes[1] = 0.0f;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "dashes", "a dash", 0u, 1u);
    d.dashes[0] = 1.0f;
    d.verbs[2] = 9u;
    dw_finish(&d);
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "no path", "a verb", 2u, 0u);
    d.verbs[2] = LNV_PATH_LINE_TO;
    dw_finish(&d);
    LNV_REQUIRE(((64u + (size_t)d.n_points * 8u + (size_t)d.n_stops * 8u + (size_t)d.n_dashes * 4u + (size_t)d.n_words * 4u + d.n_verbs) & 3u) != 0u);
    d.bytes[d.size - 1u] = 1u;
    dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "behind the end", "the last byte", 0u, 0u);
    d.bytes[d.size - 1u] = 0u;

    /* Fewer words of commands and more verbs: the bytes are all there, but the last command is cut off, once in its paint */
    for (i = 1u; i <= 3u; ++i) {
        dw_free(&d);
        dw_init(&d, 120.0f, 80.0f);
        {
            LnvPaint black = dr_solid(0u, 0u, 0u, 255u);
            dw_fill_rect(&d, lnv_rect(0.0f, 0.0f, 9.0f, 9.0f), lnv_corner_radii(0.0f), &black, 0u, NULL);
        }
        dw_finish(&d);
        dr_set_word(&d, 24u, d.n_words - i);
        dr_set_word(&d, 32u, i * 4u);
        dr_expect_bad(&c, &d, LNV_ERR_INVALID_DATA, "length", "words that are missing:", i, 0u);
    }
    dw_free(&d);
    dr_write(&d, sc_everything);

    /* Cut off anywhere, with the size in the header as it was and as it is now */
    for (n = 0u; n < d.size; ++n) {
        uint8_t *cut = (uint8_t *)malloc(n != 0u ? n : 1u);
        uint32_t size = (uint32_t)n;
        int again;
        LNV_REQUIRE(cut != NULL);
        memcpy(cut, d.bytes, n);
        for (again = 0; again < 2; ++again) {
            if (again == 1 && n >= 12u) memcpy(cut + 8, &size, 4u);
            LNV_CHECK(dw_create(c.ctx, cut, n, true, &drawing) == LNV_ERR_INVALID_DATA && drawing == NULL);
        }
        free(cut);
    }
    /* Whatever is written into any word: an error or a drawing, and no reading outside */
    for (n = 0u; n < d.size; n += 4u) {
        static const uint32_t k_values[] = {0u, 1u, 0xFFu, 0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu, F_NAN, F_FAR, 0x00000101u};
        uint32_t was, j;
        memcpy(&was, d.bytes + n, 4u);
        for (j = 0u; j < sizeof(k_values) / sizeof(k_values[0]) + 2u; ++j) {
            LnvResult r;
            dr_set_word(&d, n, j < sizeof(k_values) / sizeof(k_values[0]) ? k_values[j] : j & 1u ? was + 1u : was - 1u);
            r = dw_create(c.ctx, d.bytes, d.size, (j & 1u) != 0u, &drawing);
            LNV_CHECK((r == LNV_OK) == (drawing != NULL));
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_INVALID_DATA || r == LNV_ERR_UNSUPPORTED || r == LNV_ERR_LIMIT_EXCEEDED);
            lnv_drawing_release(drawing);
        }
        dr_set_word(&d, n, was);
    }

    /* Arguments, and parts that are missing */
    parts[0] = lnv_drawing_part_fills();
    parts[1] = lnv_drawing_part_strokes();
    parts[2] = lnv_drawing_part_masks();
    LNV_CHECK(lnv_drawing_create(c.ctx, NULL, &drawing) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);   /* no data */
    desc.data = d.bytes;
    desc.data_size = d.size;
    LNV_CHECK(lnv_drawing_create(NULL, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, NULL) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_UNSUPPORTED && strstr(lnv_context_last_error(c.ctx), "lnv_drawing_part_fills()") != NULL);
    desc.parts = parts;
    desc.part_count = 1u;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_UNSUPPORTED && strstr(lnv_context_last_error(c.ctx), "lnv_drawing_part_strokes()") != NULL);
    desc.part_count = 2u;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_UNSUPPORTED && strstr(lnv_context_last_error(c.ctx), "lnv_drawing_part_masks()") != NULL);
    desc.part_count = 9u;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);
    desc.parts = hole;
    desc.part_count = 1u;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);
    desc.parts = NULL;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);
    desc.parts = parts;
    desc.part_count = 3u;
    desc.size = 8u;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);
    desc.size = (uint32_t)sizeof(desc);
    desc.data_size = 16u * 1024u * 1024u + 4u;
    LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_LIMIT_EXCEEDED);
    desc.data_size = d.size;
    {
        uint8_t *odd = (uint8_t *)malloc(d.size + 8u), *at;
        LNV_REQUIRE(odd != NULL);
        at = odd + 1u;
        memcpy(at, d.bytes, d.size);
        desc.data = at;
        desc.borrow = true;
        LNV_CHECK(lnv_drawing_create(c.ctx, &desc, &drawing) == LNV_ERR_INVALID_ARGUMENT);
        desc.borrow = false;
        LNV_CHECK_OK(lnv_drawing_create(c.ctx, &desc, &drawing));   /* a copy is aligned */
        lnv_drawing_release(drawing);
        free(odd);
    }
    for (i = 0u; i < 2u; ++i) {
        c.fail_at = 1;
        LNV_CHECK(dw_create(c.ctx, d.bytes, d.size, i != 0u, &drawing) == LNV_ERR_OUT_OF_MEMORY && drawing == NULL);
        c.fail_at = 0;
    }
    dw_free(&d);
    dr_ctx_destroy(&c);
}

/* Beginnings, ends and limits */
static void test_drawing_nesting(void)
{
    static DwData d;
    static const LnvRect k_all = {0.0f, 0.0f, 120.0f, 80.0f};
    const LnvMat3 one = dr_matrix(1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f);
    LnvPaint black = dr_solid(0u, 0u, 0u, 255u);
    LnvDrawing *drawing = NULL;
    DrCtx c;
    uint32_t i;
    LNV_REQUIRE(dr_ctx_init(&c));

    dw_init(&d, 1.0f, 1.0f);
    dw_finish(&d);
    LNV_CHECK_OK(dw_create(c.ctx, d.bytes, d.size, true, &drawing));     /* nothing at all is a drawing */
    lnv_drawing_release(drawing);
    dw_free(&d);

#define DR_CASE(err, says, ...)                                                  \
    do {                                                                         \
        dw_init(&d, 120.0f, 80.0f);                                              \
        __VA_ARGS__                                                              \
        dw_finish(&d);                                                           \
        dr_expect_bad(&c, &d, err, says, "nesting, line", (uint32_t)__LINE__, 0u); \
        dw_free(&d);                                                             \
    } while (0)
    DR_CASE(LNV_ERR_INVALID_DATA, "length", dw_u(&d, DW_RECT | 11u << 8););    /* and nothing behind it, not even its paint */
    DR_CASE(LNV_ERR_INVALID_DATA, "end without a beginning", dw_pop(&d););
    DR_CASE(LNV_ERR_INVALID_DATA, "end without a beginning", dw_transform(&d, one); dw_pop(&d); dw_pop(&d););
    DR_CASE(LNV_ERR_INVALID_DATA, "beginning without an end", dw_transform(&d, one););
    DR_CASE(LNV_ERR_INVALID_DATA, "end without a beginning", dw_masked(&d, k_all); dw_pop(&d););          /* no mask */
    DR_CASE(LNV_ERR_INVALID_DATA, "mask for nothing", d.needs = 2u; dw_mask(&d, true););
    DR_CASE(LNV_ERR_INVALID_DATA, "mask for nothing", dw_masked(&d, k_all); dw_mask(&d, true); dw_mask(&d, true););
    DR_CASE(LNV_ERR_INVALID_DATA, "mask for nothing", dw_masked(&d, k_all); dw_clip_rect(&d, k_all); dw_mask(&d, true););
    DR_CASE(LNV_ERR_LIMIT_EXCEEDED, "too deep", for (i = 0u; i < 31u; ++i) dw_transform(&d, one); for (i = 0u; i < 31u; ++i) dw_pop(&d););
    DR_CASE(LNV_ERR_LIMIT_EXCEEDED, "too deep", for (i = 0u; i < 7u; ++i) dw_layer(&d, k_all, 0.5f); for (i = 0u; i < 7u; ++i) dw_pop(&d););
    DR_CASE(LNV_ERR_LIMIT_EXCEEDED, "too deep", for (i = 0u; i < 5u; ++i) dw_layer(&d, k_all, 0.5f); dw_masked(&d, k_all); dw_mask(&d, false);
            for (i = 0u; i < 6u; ++i) dw_pop(&d););
    DR_CASE(LNV_ERR_LIMIT_EXCEEDED, "too deep", LnvPathData star = dr_star(); DwPath p = dw_path(&d, &star);
            for (i = 0u; i < 7u; ++i) dw_clip_path(&d, p, LNV_FILL_NONZERO); for (i = 0u; i < 7u; ++i) dw_pop(&d););
    /* One after the other they need no more places than one: three layers of each kind, forty times */
    dw_init(&d, 120.0f, 80.0f);
    {
        LnvPathData star = dr_star();
        DwPath p = dw_path(&d, &star);
        for (i = 0u; i < 40u; ++i) {
            dw_clip_path(&d, p, LNV_FILL_NONZERO);
            dw_layer(&d, k_all, 0.5f);
            dw_masked(&d, k_all);
            dw_mask(&d, false);
            dw_pop(&d);
            dw_pop(&d);
            dw_pop(&d);
        }
    }
    dw_finish(&d);
    LNV_CHECK_OK(dw_create(c.ctx, d.bytes, d.size, true, &drawing));
    lnv_drawing_release(drawing);
    dw_free(&d);
    /* 29 and a mask, which takes two places */
    DR_CASE(LNV_ERR_LIMIT_EXCEEDED, "too deep", for (i = 0u; i < 29u; ++i) dw_transform(&d, one); dw_masked(&d, k_all); dw_mask(&d, false);
            for (i = 0u; i < 30u; ++i) dw_pop(&d););

    /* One path that is drawn so often that it is too much: 2002 points and verbs each time, and 2^21 are allowed */
    for (i = 0u; i < 2u; ++i) {
        const uint32_t times = i == 0u ? 1047u : 1048u;
        DwPath p;
        uint32_t j;
        LnvResult r;
        dw_init(&d, 120.0f, 80.0f);
        for (j = 0u; j < 1001u; ++j) {
            d.verbs[j] = (uint8_t)(j == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            d.points[j].x = (float)(j % 100u);
            d.points[j].y = (float)(j % 70u);
        }
        d.n_verbs = d.n_points = 1001u;
        p.w[0] = p.w[2] = 0u;
        p.w[1] = p.w[3] = 1001u;
        for (j = 0u; j < DW_MAX / 8u && j < times; ++j) dw_fill(&d, p, LNV_FILL_NONZERO, &black, 0u, NULL);
        dw_finish(&d);
        {
            /* the rest of the commands by hand: more than DwData has room for */
            const size_t before = 64u + (size_t)d.n_points * 8u, words = (size_t)times * 8u, size = (before + words * 4u + d.n_verbs + 3u) & ~(size_t)3u;
            uint8_t *big = (uint8_t *)calloc(1u, size);
            uint32_t v;
            LNV_REQUIRE(big != NULL);
            memcpy(big, d.bytes, before);
            for (j = 0u; j < times; ++j) memcpy(big + before + (size_t)j * 32u, d.commands, 32u);
            memcpy(big + before + words * 4u, d.verbs, d.n_verbs);
            v = (uint32_t)size;
            memcpy(big + 8, &v, 4u);
            v = (uint32_t)words;
            memcpy(big + 24, &v, 4u);
            r = dw_create(c.ctx, big, size, true, &drawing);
            LNV_CHECK(r == (i == 0u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED));
            lnv_drawing_release(drawing);
            free(big);
        }
        dw_free(&d);
    }

    /* One path with as many verbs as the canvas takes, and with one more; CLOSE is a verb without a point */
    for (i = 0u; i < 2u; ++i) {
        const uint32_t verbs = (uint32_t)LNV_CANVAS_MAX_PATH_POINTS * 2u + i, size = (64u + 8u + 32u + verbs + 3u) & ~3u;
        uint8_t *big = (uint8_t *)calloc(1u, size);
        DwPath p = {{0u, 1u, 0u, 1u}};
        LNV_REQUIRE(big != NULL);
        dw_init(&d, 120.0f, 80.0f);
        d.verbs[0] = (uint8_t)LNV_PATH_MOVE_TO;
        d.points[0].x = d.points[0].y = 1.0f;
        d.n_verbs = d.n_points = 1u;
        dw_fill(&d, p, LNV_FILL_NONZERO, &black, 0u, NULL);
        dw_finish(&d);
        memcpy(big, d.bytes, 64u + 8u + 32u);
        memcpy(big + 8, &size, 4u);
        memcpy(big + 32, &verbs, 4u);
        memcpy(big + 64 + 8 + 8, &verbs, 4u);                       /* the second word of the path */
        memset(big + 64 + 8 + 32, LNV_PATH_CLOSE, verbs);
        big[64 + 8 + 32] = (uint8_t)LNV_PATH_MOVE_TO;
        LNV_CHECK_EQ_INT(dw_create(c.ctx, big, size, true, &drawing), i == 0u ? LNV_OK : LNV_ERR_LIMIT_EXCEEDED);
        lnv_drawing_release(drawing);
        drawing = NULL;
        free(big);
        dw_free(&d);
    }
    dr_ctx_destroy(&c);
}

/* ==== The files the fuzzer begins with ======================================================== */

#if defined(LNV_DRAWING_CORPUS_DIR)
/* fuzz_drawing.c plays them on a canvas of its own that only looks at what it is given. The real one has to take everything too: what
 * it refuses it would refuse again in every frame, and say so each time. */
static void run_drawing_corpus(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    static const char k_names[] = LNV_DRAWING_CORPUS_FILES;      /* "a.lnvd,b.lnvd," */
    static const LnvRect k_dst[] = {{20.0f, 20.0f, 120.0f, 80.0f}, {3.0f, 2.0f, 60.0f, 90.0f}, {-200.0f, -110.0f, 480.0f, 320.0f}};
    const char *name = k_names;
    uint32_t drawn = 0u;
    SfFx f;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    while (*name != '\0') {
        static uint8_t bytes[65536];
        const char *end = strchr(name, ',');
        LnvDrawing *drawing = NULL;
        char path[1024];
        FILE *file;
        size_t size;
        LNV_REQUIRE(end != NULL);
        snprintf(path, sizeof(path), "%s/%.*s", LNV_DRAWING_CORPUS_DIR, (int)(end - name), name);
        name = end + 1;
        file = fopen(path, "rb");
        LNV_REQUIRE(file != NULL);
        size = fread(bytes, 1u, sizeof(bytes), file);
        (void)fclose(file);
        if (dw_create(f.ctx, bytes, size, false, &drawing) == LNV_OK) {
            uint32_t j;
            for (j = 0u; j < 3u; ++j) {
                LnvRender2DStats stats = lnv_render2d_stats_init();
                DrShow s;
                LnvResult r;
                memset(&s, 0, sizeof(s));
                s.dst = k_dst[j];
                s.drawing = drawing;
                r = sf_render(&f, 1.0f, k_paper, dr_show, &s);
                lnv_render2d_stats(f.r2d, &stats);
                if (r != LNV_OK || stats.dropped_commands != 0u) {
                    lnv_test_failf(__FILE__, __LINE__, "%s, size %u: %s, %u commands dropped: %s", path, (unsigned)j, lnv_result_name(r),
                                   (unsigned)stats.dropped_commands, lnv_context_last_error(f.ctx));
                }
            }
            lnv_drawing_release(drawing);
            drawn++;
        }
    }
    LNV_CHECK(drawn >= 8u);         /* most of them are drawings */
    sf_destroy(&f);
}
#endif

/* ==== Suites ================================================================================== */

LNV_TEST_SUITE(render2d_drawing) = {
    {"render2d.drawing.check", test_drawing_check},
    {"render2d.drawing.nesting", test_drawing_nesting},
};
LNV_TEST_SUITE_COUNT(render2d_drawing);

#if defined(LNV_DRAWING_CORPUS_DIR)
#define DR_CORPUS(name, backend_enum) static void dr_##name##_corpus(void) { run_drawing_corpus(backend_enum); }
#define DR_CORPUS_CASE(name) {"render2d." #name ".drawing_corpus", dr_##name##_corpus},
#else
#define DR_CORPUS(name, backend_enum)
#define DR_CORPUS_CASE(name)
#endif

#define DEFINE_DRAWING_SUITE(name, backend_enum)                                   \
    static void dr_##name##_commands(void) { run_drawing_commands(backend_enum); } \
    static void dr_##name##_colors(void) { run_drawing_colors(backend_enum); }     \
    static void dr_##name##_places(void) { run_drawing_places(backend_enum); }     \
    static void dr_##name##_images(void) { run_drawing_images(backend_enum); }     \
    DR_CORPUS(name, backend_enum)                                                  \
    LNV_TEST_SUITE(render2d_drawing_##name) = {                                    \
        {"render2d." #name ".drawing_commands", dr_##name##_commands},             \
        {"render2d." #name ".drawing_colors", dr_##name##_colors},                 \
        {"render2d." #name ".drawing_places", dr_##name##_places},                 \
        {"render2d." #name ".drawing_images", dr_##name##_images},                 \
        DR_CORPUS_CASE(name)                                                       \
    };                                                                             \
    LNV_TEST_SUITE_COUNT(render2d_drawing_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_DRAWING_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_DRAWING_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_DRAWING_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_DRAWING_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_DRAWING_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
