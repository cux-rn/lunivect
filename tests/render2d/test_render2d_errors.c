/*
 * Lunivect Render2D tests - what a command costs that cannot be drawn: only itself (RFC-0029 §5.6; KI-2201). Also what does not fit:
 * pushes, gradients, long paths, uploads, coordinates.
 * SPDX-License-Identifier: MIT
 */
#include "styles_fixture.h"
#if defined(LNV_TEST_RENDER2D_INTERNAL)
#  include "render2d_internal.h"
#endif
#if defined(LNV_HAS_TEXT)
#  include "lunivect/text.h"
#  include "lunivect/render2d_text.h"
#  include "test_color_fonts.h"
#  include "test_synth_font.h"
#endif

#include <float.h>

#if defined(LNV_RENDER2D_HAS_FILTERS) && !LNV_RENDER2D_HAS_FILTERS
#  define ER_FILTERS 0
#else
#  define ER_FILTERS 1
#endif

static const LnvColor8 er_white = {255, 255, 255, 255};

typedef struct ErLog {
    LnvLogSink sink;
    int errors, warnings;
    char last[512];
} ErLog;

static void er_log(void *user, const LnvLogRecord *rec)
{
    ErLog *l = (ErLog *)user;
    if (rec->message == NULL) return;
    if (rec->level >= LNV_LOG_ERROR) l->errors++;
    else if (rec->level == LNV_LOG_WARN) l->warnings++;
    else return;
    snprintf(l->last, sizeof(l->last), "%s", rec->message);
}

/* The fixture with a log of its own: the messages are counted. */
static bool er_init(SfFx *f, ErLog *log, LnvGpuBackend backend)
{
    if (!sf_init(f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return false;
    memset(log, 0, sizeof(*log));
    f->sink.write = er_log;   /* the context has a pointer to it */
    f->sink.user = log;
    return true;
}

typedef struct ErFrame {
    void (*draw)(LnvCanvas *c, int which);
    int which;
    LnvResult seen, ended;
    LnvRender2DStats stats;
    char text[256];            /* the last error */
} ErFrame;

/* One frame with `draw`; what lnv_canvas_error, the end and the statistics say. */
static void er_frame(SfFx *f, ErFrame *e)
{
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f->rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = er_white;
    t.content_scale = 1.0f;
    e->stats = lnv_render2d_stats_init();
    lnv_context_clear_error(f->ctx);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_render2d_begin(f->r2d, &t, &c) == LNV_OK);
    e->draw(c, e->which);
    e->seen = lnv_canvas_error(c);
    snprintf(e->text, sizeof(e->text), "%s", lnv_context_last_error(f->ctx));
    e->ended = lnv_render2d_end(f->r2d, c, NULL);
    lnv_render2d_stats(f->r2d, &e->stats);
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
}

static bool er_is(const SfFx *f, int x, int y, int r, int g, int b)
{
    const unsigned char *p = sf_at(f, x, y);
    return abs(p[0] - r) <= 2 && abs(p[1] - g) <= 2 && abs(p[2] - b) <= 2;
}

static void er_rect(LnvCanvas *c, float x, LnvColor8 color)
{
    LnvPaint p = lnv_paint_solid(color);
    lnv_canvas_fill_rect(c, lnv_rect(x, 10.0f, 20.0f, 100.0f), &p);
}

static const LnvColor8 er_red = {255, 0, 0, 255}, er_green = {0, 160, 0, 255}, er_blue = {0, 0, 255, 255};

/* ---- One command ---------------------------------------------------------------------------------- */

static LnvVec2 er_points[LNV_CANVAS_MAX_PATH_POINTS + 2u];
static LnvPathVerb er_verbs[LNV_CANVAS_MAX_PATH_POINTS + 2u];

#define ER_BAD_COUNT 21

/* Draws one thing that cannot be drawn; returns what is expected for it. */
static LnvResult er_bad(LnvCanvas *c, int which)
{
    static const LnvPathVerb wrong[2] = {LNV_PATH_LINE_TO, LNV_PATH_CUBIC_TO};
    LnvPaint ink = lnv_paint_solid(er_red);
    LnvCanvasPaint any = lnv_canvas_paint_solid(er_red);
    LnvRect all = lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), nan_rect = lnv_rect(NAN, 0.0f, 50.0f, 50.0f);
    LnvStroke st;
    LnvPathData path;
    LnvVec2 pts[4] = {{0.0f, 0.0f}, {160.0f, 120.0f}, {0.0f, 120.0f}, {160.0f, 0.0f}};
    LnvGradientStop stops[3] = {{0.9f, {255, 0, 0, 255}}, {0.1f, {0, 0, 0, 255}}, {1.0f, {0, 0, 0, 255}}};
    LnvRender2DImage image;
    memset(&st, 0, sizeof(st));
    st.width = 200.0f;
    memset(&path, 0, sizeof(path));
    image.id = 12345u;
    switch (which) {
    case 0: lnv_canvas_fill_rect(c, nan_rect, &ink); return LNV_ERR_INVALID_ARGUMENT;
    case 1: lnv_canvas_fill_rect(c, all, NULL); return LNV_ERR_INVALID_ARGUMENT;
    case 2: lnv_canvas_fill_ellipse(c, nan_rect, &ink); return LNV_ERR_INVALID_ARGUMENT;
    case 3: st.width = INFINITY; lnv_canvas_stroke_rect(c, all, &st, &ink); return LNV_ERR_INVALID_ARGUMENT;
    case 4: st.cap = (LnvStrokeCap)9; lnv_canvas_stroke_line(c, pts[0], pts[1], &st, &ink); return LNV_ERR_INVALID_ARGUMENT;
    case 5: lnv_canvas_draw_image(c, image, NULL, all, er_white, LNV_CANVAS_SAMPLING_LINEAR); return LNV_ERR_STALE_HANDLE;
    case 6:
        ink.kind = LNV_PAINT_LINEAR_GRADIENT;
        ink.stops = stops;
        ink.stop_count = 3u;
        lnv_canvas_fill_rect(c, all, &ink);
        return LNV_ERR_INVALID_ARGUMENT;
    case 7:
        path.verbs = wrong;
        path.verb_count = 2u;
        path.points = pts;
        path.point_count = 3u;   /* one is missing */
        lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &ink);
        return LNV_ERR_INVALID_ARGUMENT;
    case 8:
        path.verbs = er_verbs;
        path.verb_count = path.point_count = LNV_CANVAS_MAX_PATH_POINTS + 1u;
        path.points = er_points;
        lnv_canvas_stroke_path(c, &path, &st, &ink);
        return LNV_ERR_LIMIT_EXCEEDED;
    case 9:
        pts[1].x = 3e9f;   /* pixels */
        path.verbs = er_verbs;
        path.verb_count = path.point_count = 3u;
        path.points = pts;
        lnv_canvas_stroke_path(c, &path, &st, &ink);
        return LNV_ERR_LIMIT_EXCEEDED;
    case 10: {
        LnvCanvasShape s = lnv_canvas_shape_line(pts[0], pts[1]);
        LnvCanvasStroke k = lnv_canvas_stroke_default(50.0f);
        k.stroke.align = LNV_STROKE_INSIDE;
        lnv_canvas_stroke_shape(c, &s, &k, &any);
        return LNV_ERR_UNSUPPORTED;
    }
    case 11: {
        LnvCanvasShape s = lnv_canvas_shape_rect(all);
        any.paint.kind = 77u;
        lnv_canvas_fill_shape(c, &s, &any);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    case 12: {
        LnvCanvasShape s = lnv_canvas_shape_rect(all);
        any = lnv_canvas_paint_pattern(image);
        lnv_canvas_fill_shape(c, &s, &any);
        return LNV_ERR_STALE_HANDLE;
    }
    case 13: {
        LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(all, 1u, 2u, &er_red);
        lnv_canvas_draw_mesh_gradient(c, &g);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    case 14: {
        LnvCanvasBorder b = lnv_canvas_border_default(all, lnv_insets(-1.0f, 2.0f, 3.0f, 4.0f), er_red);
        lnv_canvas_draw_border(c, &b);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    case 15: lnv_canvas_stroke_curves(c, NULL, 3u); return LNV_ERR_INVALID_ARGUMENT;
    case 16: {
        LnvCanvasCurve q;
        memset(&q, 0, sizeof(q));
        q.p[2].y = NAN;
        q.width = 100.0f;
        q.from = q.to = er_red;
        lnv_canvas_stroke_curves(c, &q, 1u);
        return LNV_ERR_INVALID_ARGUMENT;
    }
    case 17: {
        static LnvCanvasCurve q;
        lnv_canvas_stroke_curves(c, &q, LNV_CANVAS_MAX_CURVES + 1u);   /* not one of them is read */
        return LNV_ERR_LIMIT_EXCEEDED;
    }
    case 18: lnv_canvas_draw_backdrop(c, NULL); return LNV_ERR_INVALID_ARGUMENT;
    case 19: lnv_canvas_draw_glass(c, NULL); return LNV_ERR_INVALID_ARGUMENT;
    default: {
        LnvRender2DShader shader;
        LnvGpuTexture none;
        shader.id = 999u;
        none.id = 0u;
        lnv_canvas_draw_custom(c, all, shader, NULL, none, none);
        return LNV_ERR_STALE_HANDLE;
    }
    }
}

static LnvResult er_expected;

static void er_draw_bad(LnvCanvas *c, int which)
{
    er_rect(c, 10.0f, er_green);
    er_expected = er_bad(c, which);
    er_rect(c, 40.0f, er_blue);
    lnv_canvas_push_opacity(c, 0.5f);
    er_rect(c, 70.0f, er_blue);
    lnv_canvas_pop(c);
}

static void run_errors_command(LnvGpuBackend backend)
{
    SfFx f;
    ErLog log;
    ErFrame e;
    uint32_t i;
    for (i = 0u; i < LNV_CANVAS_MAX_PATH_POINTS + 2u; ++i) {
        er_verbs[i] = (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
        er_points[i] = lnv_vec2((float)(i % 160u), (float)(i % 119u));
    }
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_bad;
    for (e.which = 0; e.which < ER_BAD_COUNT; ++e.which) {
        er_frame(&f, &e);
        sf_read(&f);
        if (e.ended != LNV_OK || e.seen != er_expected || e.stats.dropped_commands != 1u) {
            lnv_test_failf(__FILE__, __LINE__, "command %d: end %d, error %d instead of %d, %u dropped", e.which, (int)e.ended, (int)e.seen,
                           (int)er_expected, (unsigned)e.stats.dropped_commands);
        }
        if (!er_is(&f, 20, 60, 0, 160, 0) || !er_is(&f, 50, 60, 0, 0, 255) || !er_is(&f, 80, 60, 127, 127, 255) || !er_is(&f, 5, 60, 255, 255, 255)) {
            lnv_test_failf(__FILE__, __LINE__, "command %d: the rest of the canvas is not there", e.which);
        }
        if (strncmp(e.text, "lnv_canvas_", 11) != 0 && strncmp(e.text, "render2d", 8) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "command %d: last error \"%s\"", e.which, e.text);
        }
        if (e.which == 8) LNV_CHECK(strstr(e.text, "65537") != NULL && strstr(e.text, "65536") != NULL);
    }
    LNV_CHECK_EQ_INT(log.warnings, 0);
    sf_destroy(&f);
}

/* ---- Pushes that fail ------------------------------------------------------------------------------ */

#define ER_PUSH_COUNT 13

static void er_bad_push(LnvCanvas *c, int which)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPathData path;
    LnvMat3 m = lnv_mat3_identity();
    memset(&path, 0, sizeof(path));
    m.m[4] = NAN;
    if (which == 0) lnv_canvas_push_transform(c, NULL);
    if (which == 1) lnv_canvas_push_transform(c, &m);
    if (which == 2) lnv_canvas_push_clip_rect(c, lnv_rect(0.0f, NAN, 1.0f, 1.0f));
    if (which == 3) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(0.0f, 0.0f, 90.0f, 90.0f), lnv_corner_radii(NAN));
    if (which == 4) lnv_canvas_push_opacity(c, -1.0f);
    if (which == 5) lnv_canvas_push_blend(c, 1000u);
    if (which == 6) lnv_canvas_push_clip_path(c, NULL, LNV_FILL_NONZERO);
    if (which == 7) { path.verb_count = path.point_count = LNV_CANVAS_MAX_PATH_POINTS + 1u; path.verbs = er_verbs; path.points = er_points; lnv_canvas_push_clip_path(c, &path, LNV_FILL_NONZERO); }
    if (which == 8) lnv_canvas_push_layer(c, NULL);
    if (which == 9) { l.opacity = 7.0f; lnv_canvas_push_blend_layer(c, &l); }
    if (which == 10) { l.blend = LNV_CANVAS_BLEND_SRC; l.bounds.w = INFINITY; lnv_canvas_push_blend_layer(c, &l); }
    if (which == 11) lnv_canvas_push_edge_fade(c, lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), lnv_insets(1.0f, -2.0f, 3.0f, 4.0f));
    if (which == 12) lnv_canvas_push_edge_fade(c, lnv_rect(NAN, 0.0f, 160.0f, 120.0f), lnv_insets(1.0f, 2.0f, 3.0f, 4.0f));
}

static void er_draw_push(LnvCanvas *c, int which)
{
    LnvMat3 m = lnv_mat3_translate(30.0f, 0.0f);
    er_rect(c, 10.0f, er_green);
    lnv_canvas_push_transform(c, &m);
    er_bad_push(c, which);
    er_rect(c, 0.0f, er_red);                       /* not to be seen: it was meant to be clipped, moved or faded */
    lnv_canvas_push_clip_rect(c, lnv_rect(0.0f, 0.0f, 100.0f, 100.0f));
    er_bad_push(c, which);
    er_rect(c, 0.0f, er_red);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    er_rect(c, 0.0f, er_red);
    lnv_canvas_pop(c);
    er_rect(c, 10.0f, er_blue);                     /* the transform is still there: at 40 */
    lnv_canvas_pop(c);
    er_rect(c, 70.0f, er_blue);                     /* and now it is not */
}

/* No layer is left for the second half of a fading edge: its first half, a clip, does not stay either. */
static void er_draw_half(LnvCanvas *c, int which)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    (void)which;
    l.bounds = lnv_rect(0.0f, 0.0f, 160.0f, 120.0f);
    for (i = 0; i < (int)LNV_CANVAS_MAX_LAYER_DEPTH; ++i) lnv_canvas_push_layer(c, &l);
    lnv_canvas_push_edge_fade(c, lnv_rect(100.0f, 0.0f, 20.0f, 120.0f), lnv_insets(5.0f, 5.0f, 5.0f, 5.0f));
    er_rect(c, 100.0f, er_red);
    lnv_canvas_pop(c);
    er_rect(c, 10.0f, er_green);
    for (i = 0; i < (int)LNV_CANVAS_MAX_LAYER_DEPTH; ++i) lnv_canvas_pop(c);
    er_rect(c, 40.0f, er_blue);
}

/* Without memory nothing is drawn, also what came before: half of a picture is worse than the last one. */
static LnvTrackingAllocator *er_tracker;

static void er_draw_without_memory(LnvCanvas *c, int which)
{
    LnvPathData path;
    LnvPaint p = lnv_paint_solid(er_red);
    er_rect(c, 40.0f, er_blue);
    if (which == 0) return;
    memset(&path, 0, sizeof(path));
    path.verbs = er_verbs;
    path.points = er_points;
    path.verb_count = path.point_count = 60000u;
    lnv_tracking_allocator_fail_after(er_tracker, 0);
    lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &p);
    lnv_tracking_allocator_fail_after(er_tracker, -1);
    er_rect(c, 10.0f, er_green);
}

/* Twice as many as there is room for. */
static void er_draw_deep(LnvCanvas *c, int which)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvMat3 one = lnv_mat3_translate(1.0f, 0.0f);
    int i, n = which == 0 ? 2 * (int)LNV_CANVAS_MAX_STACK_DEPTH : 2 * (int)LNV_CANVAS_MAX_LAYER_DEPTH;
    l.bounds = lnv_rect(0.0f, 0.0f, 160.0f, 120.0f);
    for (i = 0; i < n; ++i) {
        if (which == 0) lnv_canvas_push_transform(c, &one);
        else lnv_canvas_push_layer(c, &l);
    }
    er_rect(c, 0.0f, er_red);
    for (i = 0; i < n; ++i) lnv_canvas_pop(c);
    er_rect(c, 10.0f, er_green);
}

static void er_draw_unbalanced(LnvCanvas *c, int which)
{
    er_rect(c, 0.0f, er_red);
    if (which == 0) lnv_canvas_push_snapping(c, true);
    if (which == 1) lnv_canvas_pop(c);
    if (which == 2) er_bad_push(c, 0);
    if (which == 3) lnv_canvas_pop_guard(c);
    if (which == 4) lnv_canvas_push_guard(c, "Knob");
    er_rect(c, 40.0f, er_red);
}

static void run_errors_push(LnvGpuBackend backend)
{
    SfFx f;
    ErLog log;
    ErFrame e;
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_push;
    for (e.which = 0; e.which < ER_PUSH_COUNT; ++e.which) {
        er_frame(&f, &e);
        sf_read(&f);
        if (e.ended != LNV_OK || e.seen == LNV_OK) lnv_test_failf(__FILE__, __LINE__, "push %d: end %d, error %d", e.which, (int)e.ended, (int)e.seen);
        if (!er_is(&f, 20, 60, 0, 160, 0) || !er_is(&f, 50, 60, 0, 0, 255) || !er_is(&f, 80, 60, 0, 0, 255) || !er_is(&f, 35, 60, 255, 255, 255)) {
            lnv_test_failf(__FILE__, __LINE__, "push %d: the picture is wrong", e.which);
        }
    }
    e.draw = er_draw_deep;
    for (e.which = 0; e.which < 2; ++e.which) {
        er_frame(&f, &e);
        sf_read(&f);
        LNV_CHECK_EQ_INT(e.ended, LNV_OK);
        LNV_CHECK_EQ_INT(e.seen, LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(er_is(&f, 20, 60, 0, 160, 0) && er_is(&f, 5, 60, 255, 255, 255) && er_is(&f, 70, 60, 255, 255, 255));
    }
    e.draw = er_draw_half;
    er_frame(&f, &e);
    sf_read(&f);
    LNV_CHECK_EQ_INT(e.ended, LNV_OK);
    LNV_CHECK_EQ_INT(e.seen, LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK(er_is(&f, 20, 60, 0, 160, 0) && er_is(&f, 50, 60, 0, 0, 255) && er_is(&f, 110, 60, 255, 255, 255));
    e.draw = er_draw_deep;
    e.which = 1;
    er_frame(&f, &e);
    /* The whole canvas is lost if the pushes and pops do not fit: what the target had is still there. */
    e.draw = er_draw_unbalanced;
    for (e.which = 0; e.which < 5; ++e.which) {
        er_frame(&f, &e);
        sf_read(&f);
        LNV_CHECK_EQ_INT(e.ended, LNV_ERR_PRECONDITION);
        LNV_CHECK(er_is(&f, 20, 60, 0, 160, 0) && er_is(&f, 50, 60, 255, 255, 255));
    }
    /* Nor is there anything of it without memory. */
    lnv_render2d_destroy(f.r2d);
    f.r2d = NULL;
    LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
    for (e.which = 0; e.which < 65536; ++e.which) {
        er_verbs[e.which] = (LnvPathVerb)(e.which == 0 ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
        er_points[e.which] = lnv_vec2((float)(e.which % 160), (float)(e.which % 119));
    }
    e.draw = er_draw_without_memory;
    er_tracker = &f.tracker;
    for (e.which = 1; e.which >= 0; --e.which) {
        er_frame(&f, &e);
        sf_read(&f);
        LNV_CHECK_EQ_INT(e.seen, e.which == 1 ? LNV_ERR_OUT_OF_MEMORY : LNV_OK);
        LNV_CHECK_EQ_INT(e.ended, e.which == 1 ? LNV_ERR_OUT_OF_MEMORY : LNV_OK);
        LNV_CHECK(e.which == 1 ? er_is(&f, 20, 60, 0, 160, 0) && er_is(&f, 50, 60, 255, 255, 255) : er_is(&f, 50, 60, 0, 0, 255));
    }
    sf_destroy(&f);
}

/* ---- The log -------------------------------------------------------------------------------------- */

static void er_draw_two(LnvCanvas *c, int which)
{
    if (which == 0) return;
    (void)er_bad(c, 0);
    (void)er_bad(c, 1);
    (void)er_bad(c, 1);
}

static void run_errors_log(LnvGpuBackend backend)
{
    SfFx f;
    ErLog log;
    ErFrame e;
    int i;
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_two;
    e.which = 1;
    for (i = 0; i < 700; ++i) {
        er_frame(&f, &e);
        if (e.seen != LNV_ERR_INVALID_ARGUMENT || strstr(e.text, "lnv_canvas_fill_rect") == NULL || e.stats.dropped_commands != 3u) {
            lnv_test_failf(__FILE__, __LINE__, "frame %d: %d \"%s\", %u dropped", i, (int)e.seen, e.text, (unsigned)e.stats.dropped_commands);
            break;
        }
    }
    LNV_CHECK_EQ_INT(log.errors, 2);           /* two kinds, once each, however many frames they last */
    e.which = 0;
    for (i = 0; i < 601; ++i) er_frame(&f, &e);
    LNV_CHECK_EQ_INT(e.seen, LNV_OK);
    LNV_CHECK_EQ_INT(e.stats.dropped_commands, 0u);
    LNV_CHECK_EQ_INT(log.errors, 2);
    e.which = 1;
    er_frame(&f, &e);
    LNV_CHECK_EQ_INT(log.errors, 4);           /* it is back after ten seconds */
    /* KI-2232: after a canvas error, a non-canvas Render2D failure while the canvas is still open
     * must update lnv_context_last_error instead of keeping the canvas's first error text. */
    {
        LnvRender2DTarget t;
        LnvCanvas *c = NULL;
        LnvRender2DImage img;
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = f.rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = er_white;
        t.content_scale = 1.0f;
        memset(&img, 0, sizeof(img));
        lnv_context_clear_error(f.ctx);
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_REQUIRE(lnv_render2d_begin(f.r2d, &t, &c) == LNV_OK);
        int before = log.errors;
        (void)er_bad(c, 0);
        LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_canvas_fill_rect") != NULL);
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, NULL, &img), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_render2d_image_create") != NULL);
        /* A repeated failing call while the canvas is open still updates last_error even when deduped in log. */
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, NULL, &img), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_render2d_image_create") != NULL);
        LNV_CHECK_EQ_INT(log.errors, before + 1);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }
    sf_destroy(&f);
}

/* ---- Guards -------------------------------------------------------------------------------------- */

#define ER_GUARD_COUNT 11

static void er_draw_guard(LnvCanvas *c, int which)
{
    LnvMat3 m = lnv_mat3_translate(30.0f, 0.0f);
    int i, n = 0;
    lnv_canvas_push_transform(c, &m);
    if (which == 8) er_bad_push(c, 0);
    if (which == 9) for (n = (int)LNV_CANVAS_MAX_STACK_DEPTH - 1, i = 0; i < n; ++i) lnv_canvas_push_opacity(c, 1.0f);
    lnv_canvas_push_guard(c, "Knob");
    if (which < 7 || which > 8) er_rect(c, -20.0f, er_green);   /* at 10 */
    if (which == 0) { lnv_canvas_push_opacity(c, 0.2f); lnv_canvas_push_clip_rect(c, lnv_rect(0.0f, 0.0f, 1.0f, 1.0f)); }
    if (which == 1 || which == 8) { lnv_canvas_pop(c); lnv_canvas_pop(c); lnv_canvas_pop(c); }
    if (which == 2) { lnv_canvas_push_opacity(c, 1.0f); lnv_canvas_pop(c); }
    if (which == 3) er_bad_push(c, 0);
    if (which == 4) (void)er_bad(c, 0);
    if (which == 5) {
        lnv_canvas_push_guard(c, "Label");
        lnv_canvas_pop(c);
        lnv_canvas_push_opacity(c, 0.1f);
        lnv_canvas_pop_guard(c);
        lnv_canvas_push_opacity(c, 1.0f);
        lnv_canvas_pop(c);
    }
    if (which == 6) lnv_canvas_push_edge_fade(c, lnv_rect(-30.0f, 0.0f, 160.0f, 120.0f), lnv_insets(0.0f, 1.0f, 0.0f, 0.0f));
    if (which == 7) {   /* more than there are places for: hidden, and still in order */
        for (i = 0; i < 40; ++i) lnv_canvas_push_guard(c, "Many");
        er_rect(c, 0.0f, er_red);
        for (i = 0; i < 5; ++i) lnv_canvas_pop(c);
        lnv_canvas_push_opacity(c, 1.0f);
        er_rect(c, 0.0f, er_red);
        for (i = 0; i < 40; ++i) {
            if (i == 25) er_rect(c, -20.0f, er_green);   /* 15 of them had a place, as Knob has: there, it is seen again */
            lnv_canvas_pop_guard(c);
        }
    }
    if (which == 10) {   /* the guard has taken none of the places */
        for (i = 0; i < (int)LNV_CANVAS_MAX_STACK_DEPTH - 1; ++i) lnv_canvas_push_opacity(c, 1.0f);
        for (i = 0; i < (int)LNV_CANVAS_MAX_STACK_DEPTH - 1; ++i) lnv_canvas_pop(c);
    }
    if (which == 8) er_rect(c, 0.0f, er_red);       /* still hidden: the pops did not get at the push that failed before */
    lnv_canvas_pop_guard(c);
    if (which == 8) { er_rect(c, 0.0f, er_red); lnv_canvas_pop(c); er_rect(c, -20.0f, er_green); }
    for (i = 0; i < n; ++i) lnv_canvas_pop(c);
    er_rect(c, 10.0f, er_blue);                     /* at 40, if the transform is still there */
    lnv_canvas_pop(c);
    er_rect(c, 70.0f, er_blue);
}

static void run_errors_guard(LnvGpuBackend backend)
{
    static const LnvResult want[ER_GUARD_COUNT] = {LNV_ERR_PRECONDITION, LNV_ERR_PRECONDITION, LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION,
                                                   LNV_ERR_PRECONDITION, LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_INVALID_ARGUMENT, LNV_OK, LNV_OK};
    static const char *const text[ER_GUARD_COUNT] = {"Knob: 2 lnv_canvas_push_*", "Knob: 3 lnv_canvas_pop too many", "", "Knob: lnv_canvas_push_transform", "Knob: lnv_canvas_fill_rect",
                                                     "Label: 1 lnv_canvas_push_*", "Knob: 1 lnv_canvas_push_*", "Many: lnv_canvas_push_guard: more than 16", "lnv_canvas_push_transform", "", ""};
    SfFx f;
    ErLog log;
    ErFrame e;
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_guard;
    for (e.which = 0; e.which < ER_GUARD_COUNT; ++e.which) {
        er_frame(&f, &e);
        sf_read(&f);
        if (e.ended != LNV_OK || e.seen != want[e.which] || strncmp(e.text, text[e.which], strlen(text[e.which])) != 0) {
            lnv_test_failf(__FILE__, __LINE__, "guard %d: end %d, error %d, \"%s\"", e.which, (int)e.ended, (int)e.seen, e.text);
        }
        if (!er_is(&f, 20, 60, 0, 160, 0) || !er_is(&f, 50, 60, 0, 0, 255) || !er_is(&f, 80, 60, 0, 0, 255) || !er_is(&f, 35, 60, 255, 255, 255)) {
            lnv_test_failf(__FILE__, __LINE__, "guard %d: the picture is wrong", e.which);
        }
    }
    lnv_canvas_push_guard(NULL, "nobody");
    lnv_canvas_pop_guard(NULL);
    sf_destroy(&f);
}

/* ---- Gradients ------------------------------------------------------------------------------------ */

/* More than there are rows: with three colours in the first two lines of the canvas, with two everywhere else. */
static void er_draw_gradients(LnvCanvas *c, int which)
{
    int i;
    for (i = 0; i < 300; ++i) {
        LnvGradientStop s[3];
        LnvPaint p = lnv_paint_solid(er_white);
        s[0].offset = 0.0f;
        s[1].offset = which == 0 ? 0.25f : 1.0f;
        s[2].offset = 1.0f;
        s[0].color = lnv_color8((uint8_t)(i % 256), (uint8_t)(i / 4), 0, 255);
        s[1].color = lnv_color8(0, 200, (uint8_t)(i % 256), 255);
        s[2].color = lnv_color8(200, 0, 0, 255);
        p.kind = LNV_PAINT_LINEAR_GRADIENT;
        p.p0 = lnv_vec2(0.0f, 0.0f);
        p.p1 = lnv_vec2(160.0f, 0.0f);
        p.stops = s;
        p.stop_count = which == 0 ? 3u : 2u;
        lnv_canvas_fill_rect(c, lnv_rect((float)(i % 20) * 8.0f, (float)(i / 20) * 8.0f, 8.0f, 8.0f), &p);
    }
}


/* The colour of a gradient at t: premultiplied, over white. */
static void er_expect_gradient(const SfFx *f, int x, int y, LnvColor8 a, LnvColor8 b, double t, double limit, const char *what)
{
    double aa = a.a / 255.0, ba = b.a / 255.0, alpha = aa + (ba - aa) * t;
    double want[3];
    int i;
    want[0] = (a.r / 255.0 * aa) + (b.r / 255.0 * ba - a.r / 255.0 * aa) * t + 1.0 - alpha;
    want[1] = (a.g / 255.0 * aa) + (b.g / 255.0 * ba - a.g / 255.0 * aa) * t + 1.0 - alpha;
    want[2] = (a.b / 255.0 * aa) + (b.b / 255.0 * ba - a.b / 255.0 * aa) * t + 1.0 - alpha;
    for (i = 0; i < 3; ++i) {
        double d = fabs(sf_at(f, x, y)[i] - want[i] * 255.0);
        if (d > limit) {
            lnv_test_failf(__FILE__, __LINE__, "%s at (%d, %d): component %d is %d instead of %.1f", what, x, y, i, sf_at(f, x, y)[i], want[i] * 255.0);
            return;
        }
    }
}

typedef struct ErTwo {
    LnvPaint paint;
    LnvGradientStop stops[2];
    int shape;                 /* 0 = rectangle, 1 = path, 2 = line, 3 = polyline, 4 = stroked path, at an angle */
} ErTwo;

static void er_draw_two_colors(LnvCanvas *c, void *user)
{
    static const LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pts[4] = {{0.0f, 0.0f}, {160.0f, 0.0f}, {160.0f, 120.0f}, {0.0f, 120.0f}}, mid[3] = {{-10.0f, 60.0f}, {70.0f, 60.0f}, {170.0f, 60.0f}};
    static const LnvVec2 slope[3] = {{-40.0f, -30.0f}, {80.0f, 60.0f}, {220.0f, 165.0f}};
    const ErTwo *k = (const ErTwo *)user;
    LnvStroke st;
    LnvPathData path;
    memset(&st, 0, sizeof(st));
    memset(&path, 0, sizeof(path));
    st.width = k->shape == 4 ? 300.0f : 200.0f;
    st.join = LNV_STROKE_JOIN_MITER;   /* a polyline with ROUND ones draws each line for itself: they overlap */
    path.verbs = verbs;
    path.verb_count = k->shape == 4 ? 3u : 5u;
    path.points = k->shape == 4 ? slope : pts;
    path.point_count = k->shape == 4 ? 3u : 4u;
    if (k->shape == 0) lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), &k->paint);
    else if (k->shape == 1) lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &k->paint);
    else if (k->shape == 2) lnv_canvas_stroke_line(c, mid[0], mid[2], &st, &k->paint);
    else if (k->shape == 3) lnv_canvas_stroke_polyline(c, mid, 3u, &st, &k->paint);
    else lnv_canvas_stroke_path(c, &path, &st, &k->paint);
}

static void run_errors_gradients(LnvGpuBackend backend)
{
    SfFx f;
    ErLog log;
    ErFrame e;
    ErTwo k;
    uint32_t kind, spread;
    int x, y;
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_gradients;
    er_frame(&f, &e);
    er_frame(&f, &e);
    sf_read(&f);
    LNV_CHECK_EQ_INT(e.ended, LNV_OK);
    LNV_CHECK_EQ_INT(e.seen, LNV_OK);
    LNV_CHECK_EQ_INT(e.stats.dropped_commands, 0u);
    LNV_CHECK_EQ_INT(e.stats.gradients, 256u);
    LNV_CHECK_EQ_INT(e.stats.approximated_gradients, 44u);
    LNV_CHECK_EQ_INT(log.warnings, 1);
    LNV_CHECK_EQ_INT(log.errors, 0);
    /* Number 290: from 34, 72, 0 to 200, 0, 0, without what is between them. */
    LNV_CHECK(er_is(&f, 84, 116, (int)(34.0 + (200.0 - 34.0) * 84.5 / 160.0 + 0.5), (int)(72.0 - 72.0 * 84.5 / 160.0 + 0.5), 0));
    e.which = 1;
    er_frame(&f, &e);
    LNV_CHECK_EQ_INT(e.stats.gradients, 0u);
    LNV_CHECK_EQ_INT(e.stats.approximated_gradients, 0u);

    /* Two colours: against the formula, for each kind of gradient, each way to go on, and everything that can have a gradient. */
    memset(&k, 0, sizeof(k));
    k.stops[0].color = lnv_color8(250, 30, 100, 255);
    k.stops[1].color = lnv_color8(10, 220, 60, 90);
    k.stops[1].offset = 1.0f;
    for (kind = LNV_PAINT_LINEAR_GRADIENT; kind <= LNV_PAINT_CONIC_GRADIENT; ++kind) {
        for (spread = 0u; spread < 3u; ++spread) {
            for (k.shape = 0; k.shape < 5; ++k.shape) {
                char what[60];
                k.paint = lnv_paint_solid(er_white);
                k.paint.kind = kind;
                k.paint.spread = spread;
                k.paint.p0 = lnv_vec2(40.0f, 45.0f);
                k.paint.p1 = lnv_vec2(90.0f, 60.0f);
                k.paint.radius = 47.0f;
                k.paint.angle = 0.6f;
                k.paint.stops = k.stops;
                k.paint.stop_count = 2u;
                LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_two_colors, &k));
                sf_read(&f);
                snprintf(what, sizeof(what), "kind %u, spread %u, shape %d", (unsigned)kind, (unsigned)spread, k.shape);
                for (y = 7; y < 120; y += 13) {
                    for (x = 3; x < 160; x += 11) {
                        double dx = x + 0.5 - 40.0, dy = y + 0.5 - 45.0, t, w;
                        if (kind == LNV_PAINT_LINEAR_GRADIENT) t = (dx * 50.0 + dy * 15.0) / (50.0 * 50.0 + 15.0 * 15.0);
                        else if (kind == LNV_PAINT_RADIAL_GRADIENT) t = hypot(dx, dy) / 47.0;
                        else t = (atan2(dy, dx) - 0.6) / (2.0 * 3.14159265358979);
                        w = t - floor(t);
                        if (kind == LNV_PAINT_CONIC_GRADIENT || spread == LNV_GRADIENT_REPEAT) {
                            if (w < 0.01 || w > 0.99) continue;   /* the jump */
                            t = w;
                        } else if (spread == LNV_GRADIENT_REFLECT) {
                            t = fabs(t - 2.0 * floor(0.5 * t + 0.5));
                        }
                        t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
                        er_expect_gradient(&f, x, y, k.stops[0].color, k.stops[1].color, t, 1.6, what);
                    }
                }
            }
        }
    }
    /* Two colours that are not at 0 and 1: before the first and behind the last one nothing changes. */
    k.stops[0].offset = 0.3f;
    k.stops[1].offset = 0.8f;
    k.paint.kind = LNV_PAINT_LINEAR_GRADIENT;
    k.paint.spread = LNV_GRADIENT_PAD;
    k.paint.p0 = lnv_vec2(0.0f, 0.0f);
    k.paint.p1 = lnv_vec2(160.0f, 0.0f);
    for (k.shape = 0; k.shape < 5; ++k.shape) {
        LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_two_colors, &k));
        sf_read(&f);
        for (x = 3; x < 160; x += 11) {
            double t = ((x + 0.5) / 160.0 - 0.3) / 0.5;
            er_expect_gradient(&f, x, 60, k.stops[0].color, k.stops[1].color, t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t, 1.6, "from 0.3 to 0.8");
        }
    }
    sf_destroy(&f);
}

/* ---- Large things --------------------------------------------------------------------------------- */

#define ER_HUGE_COUNT 17

static float er_big;

/* Numbers that are finite, and what they lead to is not. With a corner at infinity WARP never ends: ctest runs this for itself, with
 * a short time limit. */
static void er_draw_huge(LnvCanvas *c, int which)
{
    static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
    LnvPaint ink = lnv_paint_solid(er_red);
    LnvCanvasPaint any = lnv_canvas_paint_solid(er_red);
    LnvRect r = lnv_rect(110.0f, 10.0f, er_big, er_big);
    LnvVec2 pts[5];
    LnvStroke st;
    LnvCanvasStroke ks = lnv_canvas_stroke_default(3.0f);
    LnvPathData path;
    LnvCanvasCurve q;
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(-110.0f, -10.0f), lnv_mat3_scale(2.0f, 2.0f));
    static const float dash[2] = {3.0f, 2.0f};
    memset(&st, 0, sizeof(st));
    st.width = 4.0f;
    pts[0] = lnv_vec2(110.0f, 10.0f);
    pts[1] = lnv_vec2(er_big, 10.0f);   /* only the end is far away */
    pts[2] = lnv_vec2(120.0f, er_big);
    pts[3] = lnv_vec2(130.0f, 50.0f);
    pts[4] = lnv_vec2(110.0f, 40.0f);
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 4u;
    path.points = pts;
    path.point_count = 5u;
    er_rect(c, 10.0f, er_green);
    lnv_canvas_push_clip_rect(c, lnv_rect(100.0f, 0.0f, 60.0f, 120.0f));   /* where it is does not matter: floats have only 24 bits */
    if (which & 1) lnv_canvas_push_transform(c, &m);
    switch (which / 2) {
    case 0: lnv_canvas_fill_rect(c, r, &ink); break;
    case 1: lnv_canvas_fill_rounded_rect(c, r, lnv_corner_radii(er_big), &ink); break;
    case 2: lnv_canvas_stroke_ellipse(c, r, &st, &ink); break;
    case 3: lnv_canvas_stroke_arc(c, lnv_vec2(er_big, er_big), er_big * 0.5f, 0.0f, 2.0f, &st, &ink); break;
    case 4: lnv_canvas_stroke_line(c, pts[0], pts[1], &st, &ink); break;
    case 5: lnv_canvas_stroke_polyline(c, pts, 3u, &st, &ink); break;
    case 6: lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &ink); break;
    case 7: lnv_canvas_stroke_path(c, &path, &st, &ink); break;
    case 8: { LnvCanvasShape s = lnv_canvas_shape_polyline(pts, 3u, false); ks.dashes = dash; ks.dash_count = 2u; lnv_canvas_stroke_shape(c, &s, &ks, &any); break; }
    case 9: { LnvCanvasShape s = lnv_canvas_shape_rect(r); ks.dashes = dash; ks.dash_count = 2u; lnv_canvas_stroke_shape(c, &s, &ks, &any); break; }
    case 10: { LnvBoxShadow sh; memset(&sh, 0, sizeof(sh)); sh.color = er_red; sh.blur = 5.0f; sh.offset = lnv_vec2(er_big, 0.0f); lnv_canvas_draw_box_shadow(c, r, lnv_corner_radii(3.0f), &sh); break; }
    case 11: { LnvCanvasBorder b = lnv_canvas_border_default(r, lnv_insets(3.0f, 3.0f, 3.0f, 3.0f), er_red); b.left = er_blue; lnv_canvas_draw_border(c, &b); break; }
    case 12: case 13: case 14: {   /* where it can be seen, and wider than everything */
        LnvVec2 zig[4] = {{110.0f, 20.0f}, {150.0f, 60.0f}, {110.0f, 61.0f}, {150.0f, 100.0f}};
        LnvCanvasShape s = lnv_canvas_shape_polyline(zig, 4u, which / 2 == 13);
        ks.stroke.width = er_big;
        ks.stroke.cap = which / 2 == 14 ? LNV_STROKE_CAP_SQUARE : LNV_STROKE_CAP_BUTT;
        ks.stroke.miter_limit = 100.0f;
        ks.dashes = dash;
        ks.dash_count = 2u;
        lnv_canvas_stroke_shape(c, &s, &ks, &any);
        break;
    }
    case 15: {
        LnvColor8 four[4] = {{255, 0, 0, 255}, {0, 0, 0, 255}, {255, 255, 0, 255}, {0, 255, 0, 255}};
        LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(lnv_rect(110.0f, 10.0f, er_big, er_big), 2u, 2u, four);
        lnv_canvas_draw_mesh_gradient(c, &g);
        break;
    }
    default:
        memcpy(q.p, pts, sizeof(q.p));
        q.from = q.to = er_red;
        q.width = 3.0f;
        lnv_canvas_stroke_curves(c, &q, 1u);
        break;
    }
    if (which & 1) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    er_rect(c, 40.0f, er_blue);
}

static void run_errors_huge(LnvGpuBackend backend)
{
    static const float bigs[4] = {1e8f, 1e18f, 1e33f, FLT_MAX};
    SfFx f;
    ErLog log;
    ErFrame e;
    int i;
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_huge;
    for (i = 0; i < 4; ++i) {
        er_big = bigs[i];
        for (e.which = 0; e.which < 2 * ER_HUGE_COUNT; ++e.which) {
            er_frame(&f, &e);
            sf_read(&f);   /* waits for the device: it must come to an end */
            if (e.ended != LNV_OK || !er_is(&f, 20, 60, 0, 160, 0) || !er_is(&f, 50, 60, 0, 0, 255)) {
                lnv_test_failf(__FILE__, __LINE__, "%g, drawing %d: end %d, error %d; the rest is not there", (double)er_big, e.which, (int)e.ended, (int)e.seen);
            }
        }
    }
    sf_destroy(&f);
}

/* As many points as the header promises. */
static void er_draw_long(LnvCanvas *c, int which)
{
    LnvPaint ink = lnv_paint_solid(er_blue);
    LnvStroke st;
    LnvPathData path;
    memset(&st, 0, sizeof(st));
    memset(&path, 0, sizeof(path));
    st.width = 1.0f;
    path.verbs = er_verbs;
    path.points = er_points;
    path.verb_count = path.point_count = LNV_CANVAS_MAX_PATH_POINTS;
    if (which >= 3) path.verb_count = LNV_CANVAS_MAX_PATH_POINTS / 3u;   /* cubic curves */
    if (which >= 3) path.point_count = 3u * (path.verb_count - 1u) + 1u;
    st.join = which == 1 ? LNV_STROKE_JOIN_BEVEL : which == 2 ? LNV_STROKE_JOIN_ROUND : LNV_STROKE_JOIN_MITER;
    lnv_canvas_stroke_path(c, &path, &st, &ink);
    er_rect(c, 40.0f, er_blue);
}

static void run_errors_long(LnvGpuBackend backend)
{
    SfFx f;
    ErLog log;
    ErFrame e;
    uint32_t i;
    if (!er_init(&f, &log, backend)) return;
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_long;
    for (e.which = 0; e.which < 5; ++e.which) {   /* separate lines; a zigzag with bevels, with round joins; curves, small and large ones */
        for (i = 0u; i < LNV_CANVAS_MAX_PATH_POINTS; ++i) {
            bool start = e.which == 0 ? i % 2u == 0u : i == 0u;
            er_verbs[i] = (LnvPathVerb)(start ? LNV_PATH_MOVE_TO : e.which >= 3 ? LNV_PATH_CUBIC_TO : LNV_PATH_LINE_TO);
            er_points[i] = lnv_vec2((float)(i % 150u) + 0.01f * (float)(i / 150u) + 200.0f, 5.0f + (float)(i % 2u) * (e.which == 4 ? 900.0f : 7.0f) + 0.2f * (float)(i / 150u));
        }
        er_frame(&f, &e);
        sf_read(&f);
        if (e.ended != LNV_OK || e.seen != LNV_OK || !er_is(&f, 50, 60, 0, 0, 255)) {
            lnv_test_failf(__FILE__, __LINE__, "path %d with %u points: end %d, error %d, %s", e.which, (unsigned)LNV_CANVAS_MAX_PATH_POINTS, (int)e.ended, (int)e.seen, e.text);
        }
    }
    sf_destroy(&f);
}

#if defined(LNV_TEST_RENDER2D_INTERNAL)
LNV_EXTERN_C_BEGIN
extern uint32_t lnv_r2d_part_for_test_;
LNV_EXTERN_C_END

/* Instances and vertices of several uploads: the same picture as from one. */
static void er_draw_parts(LnvCanvas *c, void *user)
{
    static const LnvPathVerb verbs[3] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    (void)user;
    for (i = 0; i < 90; ++i) {
        LnvPaint p = lnv_paint_solid(lnv_color8((uint8_t)(i * 37), (uint8_t)(i * 71), (uint8_t)(i * 13), (uint8_t)(i % 3 ? 255 : 130)));
        LnvVec2 t[3];
        LnvPathData path;
        float x = (float)(i % 15) * 10.0f, y = (float)(i / 15) * 18.0f;
        if (i == 30) lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(x, y, 8.0f, 9.0f), &p);
        if (i % 4 == 0) lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
        if (i % 2 == 0) {
            t[0] = lnv_vec2(x, y);
            t[1] = lnv_vec2(x + 17.0f, y + 3.0f);
            t[2] = lnv_vec2(x + 4.0f, y + 19.0f);
            memset(&path, 0, sizeof(path));
            path.verbs = verbs;
            path.verb_count = path.point_count = 3u;
            path.points = t;
            lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &p);
        }
        if (i % 4 == 0) lnv_canvas_pop(c);
        if (i == 60) lnv_canvas_pop(c);
    }
}

static void run_errors_parts(LnvGpuBackend backend)
{
    static const uint32_t sizes[4] = {1u, 7u, 30u, 1000u};
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    SfFx f;
    int i;
    if (want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(want); return; }
    LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_parts, NULL));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < 4; ++i) {
        lnv_r2d_part_for_test_ = sizes[i];
        LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_parts, NULL));
        lnv_r2d_part_for_test_ = 0u;
        sf_read(&f);
        sf_expect_near(&f, want, "in parts", 0);
    }
    sf_destroy(&f);
    free(want);
}

/* Large glyph outline meshes must split into chunks <= R2D_ITEM_VERTS (and <= test path_part) so
 * lnv_render2d_end never memcpy's past a transient GPU vertex buffer part. */
static void er_build_glyph_mesh(LnvR2dTessVert_ *verts, uint32_t tri_count)
{
    uint32_t i;
    for (i = 0u; i < tri_count; ++i) {
        float x = 10.0f + (float)(i % 120u);
        float y = 10.0f + (float)((i / 120u) % 90u);
        verts[i * 3u + 0u].px = x;
        verts[i * 3u + 0u].py = y;
        verts[i * 3u + 0u].cov = 1.0f;
        verts[i * 3u + 1u].px = x + 1.0f;
        verts[i * 3u + 1u].py = y;
        verts[i * 3u + 1u].cov = 1.0f;
        verts[i * 3u + 2u].px = x;
        verts[i * 3u + 2u].py = y + 1.0f;
        verts[i * 3u + 2u].cov = 1.0f;
    }
}

static void er_draw_glyph_mesh(LnvCanvas *c, void *user)
{
    const LnvR2dTessMesh_ *mesh = (const LnvR2dTessMesh_ *)user;
    lnv_r2d_canvas_emit_glyph_mesh_(c, mesh, 2.0f, 3.0f, er_red);
}

static void run_errors_glyph_mesh_parts(LnvGpuBackend backend)
{
    const uint32_t small_tris = 600u;     /* 1800 verts > 1024 test path_part */
    const uint32_t large_tris = 270000u;  /* 810000 verts > R2D_ITEM_VERTS (786432) */
    LnvR2dTessVert_ *verts = (LnvR2dTessVert_ *)malloc((size_t)large_tris * 3u * sizeof(LnvR2dTessVert_));
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    SfFx f;
    LnvR2dTessMesh_ mesh;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    uint32_t i;

    if (verts == NULL || want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(verts);
        free(want);
        return;
    }
    er_build_glyph_mesh(verts, large_tris);

    /* 1. Small forced part size (path_part = 1024): every emitted item must fit in one part and render identically. */
    mesh.verts = verts;
    mesh.tri_count = small_tris;
    LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_glyph_mesh, &mesh));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = er_white;
    t.content_scale = 1.0f;
    lnv_r2d_part_for_test_ = 1u;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_REQUIRE(lnv_render2d_begin(f.r2d, &t, &c) == LNV_OK);
    lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, 2.0f, 3.0f, er_red);
    LNV_CHECK(f.r2d->item_count >= 2u);
    for (i = 0u; i < f.r2d->item_count; ++i) {
        LNV_CHECK(f.r2d->items[i].path_vtx_count <= 1024u);
        LNV_CHECK_EQ_INT(f.r2d->items[i].path_vtx_count % 3u, 0u);
    }
    LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    lnv_r2d_part_for_test_ = 0u;
    sf_read(&f);
    sf_expect_near(&f, want, "glyph mesh split", 0);

    /* 2. Default production part size: > R2D_ITEM_VERTS (786432) vertices must split into multiple DRAW_PATH items. */
    mesh.tri_count = large_tris;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_REQUIRE(lnv_render2d_begin(f.r2d, &t, &c) == LNV_OK);
    lnv_r2d_canvas_emit_glyph_mesh_(c, &mesh, 2.0f, 3.0f, er_red);
    LNV_CHECK(f.r2d->item_count >= 2u);
    for (i = 0u; i < f.r2d->item_count; ++i) {
        LNV_CHECK(f.r2d->items[i].path_vtx_count <= (3u << 18));
        LNV_CHECK_EQ_INT(f.r2d->items[i].path_vtx_count % 3u, 0u);
    }
    LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    sf_destroy(&f);
    free(want);
    free(verts);
}
static void run_errors_clip_or_box_stack_limit(LnvGpuBackend backend)
{
    SfFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvCanvasLayer ly;
    LnvCanvasShape ell;
    LnvCanvasStroke st;
    LnvCanvasPaint paint;
    LnvGradientStop stops[2];
    uint32_t i;

    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = er_white;
    t.content_scale = 1.0f;

    ly = lnv_canvas_layer_default();
    ly.opacity = 0.9f;
    ell = lnv_canvas_shape_ellipse(lnv_rect(4.0f, 4.0f, 40.0f, 24.0f));
    st = lnv_canvas_stroke_default(30.0f);
    st.stroke.align = LNV_STROKE_INSIDE;
    stops[0].offset = 0.0f;
    stops[0].color = er_red;
    stops[1].offset = 1.0f;
    stops[1].color = er_blue;
    paint = lnv_canvas_paint_diamond(lnv_vec2(20.0f, 12.0f), 20.0f, stops, 2u);

    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_REQUIRE(lnv_render2d_begin(f.r2d, &t, &c) == LNV_OK);
    /* Fill layer_depth == 8, set has_analytical_clip == true, and fill stack_depth == 64. */
    for (i = 0u; i < LNV_CANVAS_MAX_LAYER_DEPTH; ++i) lnv_canvas_push_layer(c, &ly);
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(0.0f, 0.0f, 64.0f, 64.0f), lnv_corner_radii(4.0f));
    {
        const LnvMat3 id_m = lnv_mat3_identity();
        for (i = 0u; i < LNV_CANVAS_MAX_STACK_DEPTH - LNV_CANVAS_MAX_LAYER_DEPTH - 1u; ++i) {
            lnv_canvas_push_transform(c, &id_m);
        }
    }
    /* At stack_depth == 64, layer_depth == 8, inside-aligned ellipse calls push_clip_or_box_ + pop. */
    lnv_canvas_stroke_shape(c, &ell, &st, &paint);
    /* Popping our own 64 entries must stay balanced (stack_depth returns to 0 with no empty-stack error). */
    for (i = 0u; i < LNV_CANVAS_MAX_STACK_DEPTH; ++i) lnv_canvas_pop(c);
    LNV_CHECK_EQ_U64(c->stack_depth, 0u);
    LNV_CHECK_EQ_U64(c->lost_depth, 0u);
    LNV_CHECK_EQ_INT(c->error, LNV_OK);
    LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    sf_destroy(&f);
}
#else
static void run_errors_parts(LnvGpuBackend backend) { (void)backend; }
static void run_errors_glyph_mesh_parts(LnvGpuBackend backend) { (void)backend; }
static void run_errors_clip_or_box_stack_limit(LnvGpuBackend backend) { (void)backend; }
#endif

/* ---- KI-2242: primitives scaled near or to zero ------------------------------------------------ */

typedef struct ErThinCase {
    int kind;   /* 0=rect, 1=image_rgba, 2=image_a8, 3=rrect, 4=ellipse, 5=text */
    LnvRect rect;
    float radius;
    LnvMat3 transform;
    LnvRender2DImage img_rgba;
    LnvRender2DImage img_a8;
#if defined(LNV_HAS_TEXT)
    LnvTextLayout *text;
#endif
} ErThinCase;

static void er_draw_thin(LnvCanvas *c, void *user)
{
    const ErThinCase *k = (const ErThinCase *)user;
    LnvPaint black = lnv_paint_solid(lnv_color8(0, 0, 0, 255));
    LnvRect r = k->rect;
    lnv_canvas_push_snapping(c, false);
    lnv_canvas_push_transform(c, &k->transform);
    if (k->kind == 0) {
        lnv_canvas_fill_rect(c, r, &black);
    } else if (k->kind == 1) {
        lnv_canvas_draw_image(c, k->img_rgba, NULL, r, lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    } else if (k->kind == 2) {
        lnv_canvas_draw_image(c, k->img_a8, NULL, r, lnv_color8(0, 0, 0, 255), LNV_CANVAS_SAMPLING_LINEAR);
    } else if (k->kind == 3) {
        lnv_canvas_fill_rounded_rect(c, r, lnv_corner_radii(k->radius), &black);
    } else if (k->kind == 4) {
        lnv_canvas_fill_ellipse(c, r, &black);
    }
#if defined(LNV_HAS_TEXT)
    else if (k->kind == 5 && k->text != NULL) {
        lnv_canvas_draw_text_layout(c, k->text, lnv_vec2(r.x, r.y));
    }
#endif
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static double er_total_ink(const SfFx *f, int *out_nz, int *out_darkest)
{
    double ink = 0.0;
    int nz = 0, darkest = 255, x, y;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            int v = (int)sf_at(f, x, y)[0];
            if (v < darkest) darkest = v;
            if (v < 255) {
                ink += (255.0 - (double)v) / 255.0;
                nz++;
            }
        }
    }
    if (out_nz != NULL) *out_nz = nz;
    if (out_darkest != NULL) *out_darkest = darkest;
    return ink;
}

static void run_errors_thin_scale(LnvGpuBackend backend)
{
    static const char *const k_names[6] = {"rect", "image_rgba", "image_a8", "rrect", "ellipse", "text"};
    SfFx f;
    ErThinCase tc;
    LnvRender2DImageDesc id;
    uint8_t rgba_px[16u * 16u * 4u];
    uint8_t a8_px[16u * 16u];
    LnvMat3 xf[3];
    int kind, xi, x, y;
#if defined(LNV_HAS_TEXT)
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    uint8_t *ttf = NULL;
    size_t ttf_sz = 0u;
#endif
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&tc, 0, sizeof(tc));
    for (x = 0; x < 16 * 16; ++x) {
        rgba_px[x * 4 + 0] = 0u;
        rgba_px[x * 4 + 1] = 0u;
        rgba_px[x * 4 + 2] = 0u;
        rgba_px[x * 4 + 3] = 255u;
        a8_px[x] = 255u;
    }
    memset(&id, 0, sizeof(id));
    id.size = (uint32_t)sizeof(id);
    id.width = 16u;
    id.height = 16u;
    id.format = LNV_RENDER2D_IMAGE_RGBA8;
    id.pixels = rgba_px;
    LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &id, &tc.img_rgba) == LNV_OK);
    id.format = LNV_RENDER2D_IMAGE_A8;
    id.pixels = a8_px;
    LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &id, &tc.img_a8) == LNV_OK);

#if defined(LNV_HAS_TEXT)
    {
        TcfCmapPair_ pair = {'A', 1u};
        TcfBaseTables_ bt;
        TcfTable_ tbls[10];
        LnvFontSource src;
        LnvFontCollectionDesc fcd = lnv_font_collection_desc_default();
        LnvTextStyle st;
        LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
        LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng) == LNV_OK);
        /* Solid square glyph so sub-pixel bilinear sampling does not alias hollow letter interior. */
        tcf_build_base("ThinFont", 2u, &pair, 1u, true, &bt);
        memcpy(tbls[0].tag, "OS/2", 4u); tbls[0].data = bt.os2.data;  tbls[0].len = bt.os2.len;
        memcpy(tbls[1].tag, "cmap", 4u); tbls[1].data = bt.cmap.data; tbls[1].len = bt.cmap.len;
        memcpy(tbls[2].tag, "glyf", 4u); tbls[2].data = bt.glyf.data; tbls[2].len = bt.glyf.len;
        memcpy(tbls[3].tag, "head", 4u); tbls[3].data = bt.head.data; tbls[3].len = bt.head.len;
        memcpy(tbls[4].tag, "hhea", 4u); tbls[4].data = bt.hhea.data; tbls[4].len = bt.hhea.len;
        memcpy(tbls[5].tag, "hmtx", 4u); tbls[5].data = bt.hmtx.data; tbls[5].len = bt.hmtx.len;
        memcpy(tbls[6].tag, "loca", 4u); tbls[6].data = bt.loca.data; tbls[6].len = bt.loca.len;
        memcpy(tbls[7].tag, "maxp", 4u); tbls[7].data = bt.maxp.data; tbls[7].len = bt.maxp.len;
        memcpy(tbls[8].tag, "name", 4u); tbls[8].data = bt.name.data; tbls[8].len = bt.name.len;
        memcpy(tbls[9].tag, "post", 4u); tbls[9].data = bt.post.data; tbls[9].len = bt.post.len;
        ttf = tcf_assemble_sfnt(tbls, 10u, &ttf_sz);
        tcf_base_free(&bt);
        LNV_REQUIRE(ttf != NULL);
        memset(&src, 0, sizeof(src));
        src.data = ttf;
        src.data_size = ttf_sz;
        fcd.sources = &src;
        fcd.source_count = 1u;
        fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);
        memset(&st, 0, sizeof(st));
        st.font.family = "ThinFont";
        st.size = 48.0f;
        st.color = lnv_color8(0, 0, 0, 255);
        ld.fonts = col;
        ld.text = "A";
        ld.text_len = 1u;
        ld.styles = &st;
        ld.style_count = 1u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &tc.text) == LNV_OK);
    }
#endif

    /* Zero-area collapse check across all 5 primitive types. */
    tc.rect = lnv_rect(-40.0f, -40.0f, 80.0f, 80.0f);
    tc.radius = 8.0f;
    xf[0] = lnv_mat3_mul(lnv_mat3_translate(80.5f, 60.5f), lnv_mat3_scale(0.0f, 1.0f));
    xf[1] = lnv_mat3_mul(lnv_mat3_translate(80.5f, 60.5f), lnv_mat3_scale(1.0f, 0.0f));
    xf[2] = lnv_mat3_translate(80.5f, 60.5f);
    xf[2].m[3] = 1.0f;
    xf[2].m[4] = 0.0f;

    for (kind = 0; kind < 6; ++kind) {
#if !defined(LNV_HAS_TEXT)
        if (kind == 5) continue;
#endif
        tc.kind = kind;
        for (xi = 0; xi < 3; ++xi) {
            int darkest = 255;
            tc.transform = xf[xi];
            LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
            sf_read(&f);
            (void)er_total_ink(&f, NULL, &darkest);
            if (darkest != 255) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2242 %s zero[%d]: expected blank (255), darkest=%d",
                               k_names[kind], xi, darkest);
            }
        }
    }

    /* Total ink == area across heights 0.1..1.5, sub-pixel offsets (8-phase average including 0, 0.25, 0.5,
     * H & V) and rotated 0.4 rad across all 5 primitives (rect, image_rgba/a8, rrect, ellipse, text).
     * With saturate(0.5 - d) in the shader, a single fixed axis-aligned offset oscillates between h (off=0)
     * and 0.5 + h/2 (off=0.5); its integral over offset is (0.5 + h/2)^2, which f(h) = 4h / (1 + h)^2 cancels. */
    {
        static const float heights[7] = {0.1f, 0.25f, 0.5f, 0.75f, 0.9f, 1.0f, 1.5f};
        for (kind = 0; kind < 6; ++kind) {
            double unit_ink = 0.0;
            float base_h = 80.0f;
            int hi;
#if !defined(LNV_HAS_TEXT)
            if (kind == 5) continue;
#endif
            tc.kind = kind;
            if (kind == 5) {
                /* Measure exact unit-scale glyph ink & pixel height from a 1:1 render. */
                int min_y = SF_H, max_y = -1;
                tc.rect = lnv_rect(-20.0f, -20.0f, 40.0f, 40.0f);
                tc.transform = lnv_mat3_translate(80.0f, 60.0f);
                LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
                sf_read(&f);
                unit_ink = er_total_ink(&f, NULL, NULL);
                for (y = 0; y < SF_H; ++y) {
                    for (x = 0; x < SF_W; ++x) {
                        if (sf_at(&f, x, y)[0] < 255u) {
                            if (y < min_y) min_y = y;
                            if (y > max_y) max_y = y;
                        }
                    }
                }
                base_h = (float)(max_y - min_y + 1);
                LNV_REQUIRE(unit_ink > 100.0 && base_h > 4.0f);
            }

            for (hi = 0; hi < 7; ++hi) {
                float h = heights[hi];
                double expected;
                int ori, oi;
                if (kind == 5) {
                    expected = unit_ink * (double)(h / base_h);
                } else if (kind == 4) {
                    expected = 3.14159265358979323846 * 40.0 * ((double)h * 0.5);
                } else if (kind == 3) {
                    double r = 0.5 * (double)h;
                    if (r > 8.0) r = 8.0;
                    expected = 80.0 * (double)h - (4.0 - 3.14159265358979323846) * r * r;
                } else {
                    expected = 80.0 * (double)h;
                }

                for (ori = 0; ori < 2; ++ori) {
                    double sum_ink = 0.0;
                    int sum_nz = 0;
                    for (oi = 0; oi < 8; ++oi) {
                        float off = (float)oi * 0.125f;
                        int nz = 0;
                        if (kind == 5) {
                            float s = h / base_h;
                            tc.rect = lnv_rect(-20.0f, -20.0f, 40.0f, 40.0f);
                            tc.transform = ori == 0
                                ? lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f + off), lnv_mat3_scale(1.0f, s))
                                : lnv_mat3_mul(lnv_mat3_translate(80.0f + off, 60.0f), lnv_mat3_scale(s, 1.0f));
                        } else if (ori == 0) {
                            tc.rect = lnv_rect(-40.0f, -h * 0.5f, 80.0f, h);
                            tc.radius = 8.0f;
                            tc.transform = lnv_mat3_translate(80.0f, 60.0f + off);
                        } else {
                            tc.rect = lnv_rect(-h * 0.5f, -40.0f, h, 80.0f);
                            tc.radius = 8.0f;
                            tc.transform = lnv_mat3_translate(80.0f + off, 60.0f);
                        }
                        LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
                        sf_read(&f);
                        sum_ink += er_total_ink(&f, &nz, NULL);
                        sum_nz += nz;
                    }
                    {
                        double avg_ink = sum_ink * 0.125;
                        double q_margin = ((double)sum_nz * 0.125) * (0.5 / 255.0) + 0.05;
                        if (kind == 5) {
                            /* Glyph quads sit inside a 1-texel transparent atlas gutter, so outer AA samples
                             * clamped to v0/v1 blend 50% gutter alpha (up to ~40% drop at h=0.1, ~14% at h=1.0). */
                            LNV_CHECK(avg_ink >= expected * 0.55 - q_margin && avg_ink <= expected * 1.15 + q_margin);
                        } else {
                            /* Ellipse tapers to 0 at its tips so a uniform f(h) over-estimates thin tips by up to ~24%. */
                            double rel_limit = (kind == 4) ? (h < 1.0f ? 0.25 : 0.06) : 0.02;
                            double tol = expected * rel_limit + q_margin;
                            if (fabs(avg_ink - expected) > tol) {
                                lnv_test_failf(__FILE__, __LINE__,
                                               "KI-2242 %s %s h=%.2f: avg_ink=%.3f expected=%.3f (rel=%+.1f%%)",
                                               k_names[kind], ori == 0 ? "H" : "V", (double)h, avg_ink, expected,
                                               100.0 * (avg_ink - expected) / expected);
                            }
                        }
                    }
                }
                /* Rotated 0.4 rad: tolerance <= 10% (+ 8-bit rounding); ellipse tips up to ~20%;
                 * glyph quads also lose up to ~35% at h=0.1 from the 1-texel transparent atlas gutter. */
                {
                    int nz = 0;
                    double ink, q_margin;
                    if (kind == 5) {
                        float s = h / base_h;
                        tc.rect = lnv_rect(-20.0f, -20.0f, 40.0f, 40.0f);
                        tc.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f),
                                                    lnv_mat3_mul(lnv_mat3_rotate(0.4f), lnv_mat3_scale(1.0f, s)));
                    } else {
                        tc.rect = lnv_rect(-40.0f, -h * 0.5f, 80.0f, h);
                        tc.radius = 8.0f;
                        tc.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_rotate(0.4f));
                    }
                    LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
                    sf_read(&f);
                    ink = er_total_ink(&f, &nz, NULL);
                    q_margin = (double)nz * (0.5 / 255.0) + 0.05;
                    if (kind == 5) {
                        LNV_CHECK(ink >= expected * 0.55 - q_margin && ink <= expected * 1.15 + q_margin);
                    } else {
                        double rel_limit = (kind == 4 && h < 1.0f) ? 0.20 : 0.10;
                        double tol = expected * rel_limit + q_margin;
                        if (fabs(ink - expected) > tol) {
                            lnv_test_failf(__FILE__, __LINE__,
                                           "KI-2242 %s rot0.4 h=%.2f: ink=%.3f expected=%.3f (rel=%+.1f%%)",
                                           k_names[kind], (double)h, ink, expected, 100.0 * (ink - expected) / expected);
                        }
                    }
                }
            }
        }
#if defined(LNV_HAS_TEXT)
        /* Uniform tiny text (size_px < 0.25 -> uniform_pos path using ratio^2, disjoint from r2d_thin_scale). */
        {
            double ink_q, ink_h, ink_t;
            tc.kind = 5;
            tc.rect = lnv_rect(-20.0f, -20.0f, 40.0f, 40.0f);
            tc.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_scale(0.25f / 48.0f, 0.25f / 48.0f));
            LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
            sf_read(&f);
            ink_q = er_total_ink(&f, NULL, NULL);
            tc.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_scale(0.125f / 48.0f, 0.125f / 48.0f));
            LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
            sf_read(&f);
            ink_h = er_total_ink(&f, NULL, NULL);
            tc.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_scale(0.05f / 48.0f, 0.05f / 48.0f));
            LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_thin, &tc));
            sf_read(&f);
            ink_t = er_total_ink(&f, NULL, NULL);
            LNV_CHECK(ink_h <= ink_q * 0.35 + 0.01 && ink_t <= ink_q * 0.10 + 0.01);
        }
#endif
    }

#if defined(LNV_HAS_TEXT)
    lnv_text_layout_destroy(tc.text);
    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    free(ttf);
#endif
    lnv_render2d_image_destroy(f.r2d, tc.img_a8);
    lnv_render2d_image_destroy(f.r2d, tc.img_rgba);
    sf_destroy(&f);
}

/* KI-2233 / KI-2234: sub-pixel point merging (<= 0.1 px error), skipping useless coarser retries,
 * caching failed paths, and shrinking oversized reusable CPU buffers after idle frames. */
static void er_draw_dense_circle(LnvCanvas *c, void *user)
{
    const int mode = *(const int *)user;
    const int kind = mode >> 1;
    LnvPaint ink = lnv_paint_solid(er_blue);
    LnvPathData path;
    uint32_t n = (mode & 1) ? 20000u : 200u, i;
    /* kind==1 uses a half-circle (two sharp 90-deg corners) + BEVEL so r2d_stroke_pieces declines
     * and r2d_tessellate_stroke is directly exercised. */
    double sweep = (kind == 1) ? 3.14159265358979323846 : 6.28318530717958647692;
    for (i = 0u; i < n; ++i) {
        double a = sweep * (double)i / (double)(kind == 1 ? (n - 1u) : n);
        er_verbs[i] = (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
        er_points[i] = lnv_vec2((float)(80.0 + 40.0 * cos(a)), (float)(60.0 + 40.0 * sin(a)));
    }
    er_verbs[n] = LNV_PATH_CLOSE;
    memset(&path, 0, sizeof(path));
    path.verbs = er_verbs;
    path.verb_count = n + 1u;
    path.points = er_points;
    path.point_count = n;
    if (kind == 0) {
        lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &ink);
    } else {
        LnvStroke st;
        memset(&st, 0, sizeof(st));
        st.width = 6.0f;
        st.join = kind == 1 ? LNV_STROKE_JOIN_BEVEL : LNV_STROKE_JOIN_MITER;
        lnv_canvas_stroke_path(c, &path, &st, &ink);
    }
}

static void er_draw_spikes(LnvCanvas *c, int which)
{
    LnvPaint ink = lnv_paint_solid(er_blue);
    LnvStroke st;
    LnvPathData path;
    uint32_t n = (which == 0 || which == 3) ? LNV_CANVAS_MAX_PATH_POINTS : which == 1 ? 16384u : 8u;
    uint32_t i;
    memset(&st, 0, sizeof(st));
    memset(&path, 0, sizeof(path));
    st.width = (which == 0 || which == 3) ? 100.0f : 8.0f;
    st.join = LNV_STROKE_JOIN_ROUND;
    if (which == 3) {
        /* 65,532 LINE_TO spikes + 1 small QUAD_TO: has curves, yet coarsening cannot make it fit. */
        uint32_t vi = 0u, pi = 0u;
        er_verbs[vi++] = LNV_PATH_MOVE_TO;
        er_points[pi++] = lnv_vec2(10.0f, 10.0f);
        er_verbs[vi++] = LNV_PATH_QUAD_TO;
        er_points[pi++] = lnv_vec2(14.0f, 18.0f);
        er_points[pi++] = lnv_vec2(18.0f, 10.0f);
        for (i = 0u; i < n - 3u; ++i) {
            er_verbs[vi++] = LNV_PATH_LINE_TO;
            er_points[pi++] = lnv_vec2(10.0f + (float)(i % 120u), (i & 1u) ? 110.0f : 10.0f);
        }
        path.verbs = er_verbs;
        path.points = er_points;
        path.verb_count = vi;
        path.point_count = pi;
    } else {
        for (i = 0u; i < n; ++i) {
            er_verbs[i] = (LnvPathVerb)(i == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            er_points[i] = lnv_vec2(10.0f + (float)(i % 120u), (i & 1u) ? 110.0f : 10.0f);
        }
        path.verbs = er_verbs;
        path.points = er_points;
        path.verb_count = path.point_count = n;
    }
    lnv_canvas_stroke_path(c, &path, &st, &ink);
    er_rect(c, 40.0f, er_blue);
}

#if defined(LNV_TEST_RENDER2D_INTERNAL)
static void er_draw_simple_rect(LnvCanvas *c, void *user)
{
    (void)user;
    er_rect(c, 40.0f, er_blue);
}
#endif

static void run_errors_dense_path(LnvGpuBackend backend)
{
    SfFx f;
    ErLog log;
    ErFrame e;
    unsigned char *ref = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRender2DStats st;
    int kind;
    if (ref == NULL || !er_init(&f, &log, backend)) { free(ref); return; }

    /* 1. Sub-pixel merging: 20,000-point dense path matches 200-point reference and emits far fewer tris/instances. */
    for (kind = 0; kind < 3; ++kind) {
        int m_ref = kind * 2, m_dense = kind * 2 + 1;
        LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_dense_circle, &m_ref));
        sf_read(&f);
        memcpy(ref, f.px, (size_t)SF_PITCH * SF_H);
        LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_dense_circle, &m_dense));
        sf_read(&f);
        st = lnv_render2d_stats_init();
        lnv_render2d_stats(f.r2d, &st);
        sf_expect_near(&f, ref, kind == 0 ? "dense circle fill" : kind == 1 ? "dense half-circle bevel" : "dense circle pieces", 12);
        if (kind < 2) {
            if (st.path_triangles == 0u || st.path_triangles > 2000u) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2233 dense circle kind=%d emitted %u triangles (expected 1..2000)",
                               kind, (unsigned)st.path_triangles);
            }
        } else {
            if (st.instances == 0u || st.instances > 400u || st.path_triangles != 0u) {
                lnv_test_failf(__FILE__, __LINE__, "KI-2233 dense circle pieces emitted %u instances, %u tris (expected 1..400 inst, 0 tris)",
                               (unsigned)st.instances, (unsigned)st.path_triangles);
            }
        }
    }

    /* 2. KI-2234: failing LINE_TO (and mixed-curve) spike paths skip useless coarser retries and are cached. */
    memset(&e, 0, sizeof(e));
    e.draw = er_draw_spikes;
    e.which = 0;
    {
        uint64_t t0 = lnv_time_now_ns(), dt1, dt2;
        er_frame(&f, &e);
        dt1 = lnv_time_now_ns() - t0;
        LNV_CHECK_EQ_INT(e.ended, LNV_OK);
        LNV_CHECK_EQ_INT(e.seen, LNV_ERR_LIMIT_EXCEEDED);
        t0 = lnv_time_now_ns();
        er_frame(&f, &e);
        dt2 = lnv_time_now_ns() - t0;
        LNV_CHECK_EQ_INT(e.ended, LNV_OK);
        LNV_CHECK_EQ_INT(e.seen, LNV_ERR_LIMIT_EXCEEDED);
        /* Cached second frame must skip tessellation completely (< 1/4 of first frame, and < 20 ms). */
        if (dt2 * 4u > dt1 && dt2 > 20000000ULL) {
            lnv_test_failf(__FILE__, __LINE__, "KI-2234 failed path not cached: frame1=%.2f ms, frame2=%.2f ms",
                           (double)dt1 / 1e6, (double)dt2 / 1e6);
        }
        /* Mixed spikes + tiny curve must also skip retries and cache on second frame. */
        e.which = 3;
        er_frame(&f, &e);
        LNV_CHECK_EQ_INT(e.ended, LNV_OK);
        LNV_CHECK_EQ_INT(e.seen, LNV_ERR_LIMIT_EXCEEDED);
        t0 = lnv_time_now_ns();
        er_frame(&f, &e);
        dt2 = lnv_time_now_ns() - t0;
        LNV_CHECK_EQ_INT(e.ended, LNV_OK);
        LNV_CHECK_EQ_INT(e.seen, LNV_ERR_LIMIT_EXCEEDED);
        if (dt2 * 4u > dt1 && dt2 > 20000000ULL) {
            lnv_test_failf(__FILE__, __LINE__, "KI-2234 mixed-curve failed path not cached: frame2=%.2f ms",
                           (double)dt2 / 1e6);
        }
        /* Changing the path content must not stay stuck in failed state. */
        e.which = 2;
        er_frame(&f, &e);
        LNV_CHECK_EQ_INT(e.seen, LNV_OK);
    }

    /* 3. KI-2233: oversized reusable buffers shrink after consecutive idle GPU frames, NOT after
     *    many small canvases within a single frame that also draws a big canvas. */
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    {
        uint32_t peak_verts, after_verts;
        size_t peak_arena, after_arena;
        LnvR2dPathVertex_ *saved_verts;
        int fi, ci;
        e.which = 1;
        er_frame(&f, &e);
        LNV_CHECK_EQ_INT(e.ended, LNV_OK);
        peak_verts = f.r2d->path_vert_capacity;
        peak_arena = lnv_arena_reserved(&f.r2d->frame_arena);
        saved_verts = f.r2d->path_verts;
        LNV_CHECK(peak_verts > 65536u);
        LNV_CHECK(peak_arena > 4u * 1024u * 1024u);

        /* 5 frames, each with 80 small canvases followed by 1 big canvas: buffers must not shrink or reallocate. */
        for (fi = 0; fi < 5; ++fi) {
            LnvRender2DTarget t;
            memset(&t, 0, sizeof(t));
            t.size = (uint32_t)sizeof(t);
            t.texture = f.rt;
            t.load = LNV_GPU_LOAD_CLEAR;
            t.clear_color = er_white;
            t.content_scale = 1.0f;
            LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
            for (ci = 0; ci < 80; ++ci) {
                LnvCanvas *c = NULL;
                LNV_REQUIRE(lnv_render2d_begin(f.r2d, &t, &c) == LNV_OK);
                er_draw_simple_rect(c, NULL);
                LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            }
            LNV_CHECK(f.r2d->path_verts == saved_verts && f.r2d->path_vert_capacity == peak_verts);
            LNV_CHECK(lnv_arena_reserved(&f.r2d->frame_arena) == peak_arena);
            {
                LnvCanvas *c = NULL;
                LNV_REQUIRE(lnv_render2d_begin(f.r2d, &t, &c) == LNV_OK);
                er_draw_spikes(c, 1);
                LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            }
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_CHECK(f.r2d->path_verts == saved_verts && f.r2d->path_vert_capacity == peak_verts);
            LNV_CHECK(lnv_arena_reserved(&f.r2d->frame_arena) == peak_arena);
        }

        for (fi = 0; fi < 75; ++fi) {
            LNV_CHECK_OK(sf_render(&f, 1.0f, er_white, er_draw_simple_rect, NULL));
        }
        after_verts = f.r2d->path_vert_capacity;
        after_arena = lnv_arena_reserved(&f.r2d->frame_arena);
        if (after_verts > peak_verts / 4u) {
            lnv_test_failf(__FILE__, __LINE__, "KI-2233 path_verts did not shrink: peak=%u after=%u",
                           (unsigned)peak_verts, (unsigned)after_verts);
        }
        if (after_arena > peak_arena / 4u) {
            lnv_test_failf(__FILE__, __LINE__, "KI-2233 frame_arena did not shrink: peak=%zu after=%zu",
                           peak_arena, after_arena);
        }
    }
#endif

    free(ref);
    sf_destroy(&f);
}

#define DEFINE_ERRORS_SUITE(name, backend_enum)                                                      \
    static void er_##name##_command(void) { run_errors_command(backend_enum); }                      \
    static void er_##name##_push(void) { run_errors_push(backend_enum); }                            \
    static void er_##name##_log(void) { run_errors_log(backend_enum); }                              \
    static void er_##name##_guard(void) { run_errors_guard(backend_enum); }                          \
    static void er_##name##_gradients(void) { run_errors_gradients(backend_enum); }                  \
    static void er_##name##_huge(void) { run_errors_huge(backend_enum); }                            \
    static void er_##name##_long(void) { run_errors_long(backend_enum); }                            \
    static void er_##name##_parts(void) { run_errors_parts(backend_enum); }                          \
    static void er_##name##_glyph_mesh_parts(void) { run_errors_glyph_mesh_parts(backend_enum); }    \
    static void er_##name##_clip_or_box_stack_limit(void) { run_errors_clip_or_box_stack_limit(backend_enum); } \
    static void er_##name##_thin_scale(void) { run_errors_thin_scale(backend_enum); }                \
    static void er_##name##_dense_path(void) { run_errors_dense_path(backend_enum); }                \
    LNV_TEST_SUITE(render2d_errors_##name) = {                                                       \
        {"render2d." #name ".errors_command", er_##name##_command},                                  \
        {"render2d." #name ".errors_push", er_##name##_push},                                        \
        {"render2d." #name ".errors_log", er_##name##_log},                                          \
        {"render2d." #name ".errors_guard", er_##name##_guard},                                      \
        {"render2d." #name ".errors_gradients", er_##name##_gradients},                              \
        {"render2d." #name ".far_corners", er_##name##_huge},                                        \
        {"render2d." #name ".errors_long", er_##name##_long},                                        \
        {"render2d." #name ".errors_parts", er_##name##_parts},                                      \
        {"render2d." #name ".errors_glyph_mesh_parts", er_##name##_glyph_mesh_parts},                \
        {"render2d." #name ".errors_clip_or_box_stack_limit", er_##name##_clip_or_box_stack_limit},  \
        {"render2d." #name ".errors_thin_scale", er_##name##_thin_scale},                            \
        {"render2d." #name ".errors_dense_path", er_##name##_dense_path},                            \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_errors_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_ERRORS_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_ERRORS_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_ERRORS_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_ERRORS_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_ERRORS_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
