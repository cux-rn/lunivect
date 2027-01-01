/*
 * Lunivect Render2D tests - lnv_canvas_push_warp_layer, lnv_mat4_tilt, lnv_mat4_from_corners (T6-FX-08, RFC-0053 §2).
 * SPDX-License-Identifier: MIT
 *
 * What the renderer draws is compared with a slow way: the flat picture is read back, and for every pixel of the result many places in
 * it are taken back to that picture.
 */
#include "styles_fixture.h"
#include "lunivect/render2d_effects.h"

#if defined(LNV_TEST_RENDER2D_INTERNAL)
#include "render2d_internal.h"
#  define WP_IF_INTERNAL(...) __VA_ARGS__
#else
#  define WP_IF_INTERNAL(...)
#endif

typedef struct WpScene {
    LnvRect box;
    LnvCanvasWarp warp;
    LnvMat4 matrix;
    LnvFilterOp filter;
    bool has_filter;
    float opacity;
    LnvCanvasBlend blend;
    LnvMat3 around;                        /* of the canvas */
    bool clip;
    bool flat;                             /* the ordinary layer instead */
    int content;                           /* 0: large shapes, 1: edges on whole pixels, 2: sharp shapes at any place */
    bool exact;                            /* no edge is moved onto a whole pixel */
    bool after;                            /* a rectangle that is drawn after the layer */
    bool glass;                            /* and a backdrop over a part of it all */
} WpScene;

/* 0..1. Two of these in the arguments of one call would come in the order that the compiler likes: no two are, so that every compiler draws
 * the same. */
static float wp_rand(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return (float)(*state >> 8) / 16777216.0f;
}

static const LnvRect wp_clip = {30.0f, 22.0f, 90.0f, 71.0f};

static WpScene wp_scene(LnvRect box)
{
    WpScene s;
    memset(&s, 0, sizeof(s));
    s.box = box;
    s.warp = lnv_canvas_warp_default();
    s.matrix = lnv_mat4_identity();
    s.opacity = 1.0f;
    s.around = lnv_mat3_identity();
    return s;
}

static void wp_content(LnvCanvas *c, const WpScene *s)
{
    LnvRect b = s->box;
    LnvPaint p = lnv_paint_solid(lnv_color8(250u, 180u, 60u, 255u));
    int i;
    lnv_canvas_fill_rect(c, b, &p);
    if (s->content == 0) {
        LnvGradientStop stops[2] = {{0.0f, {20u, 60u, 200u, 255u}}, {1.0f, {240u, 230u, 90u, 255u}}};
        LnvPaint g;
        memset(&g, 0, sizeof(g));
        g.kind = LNV_PAINT_LINEAR_GRADIENT;
        g.p0 = lnv_vec2(b.x, b.y);
        g.p1 = lnv_vec2(b.x + b.w, b.y + b.h);
        g.stops = stops;
        g.stop_count = 2u;
        lnv_canvas_fill_rect(c, b, &g);
        p.color = lnv_color8(200u, 30u, 60u, 255u);
        lnv_canvas_fill_ellipse(c, lnv_rect(b.x + 0.1f * b.w, b.y + 0.15f * b.h, 0.4f * b.w, 0.6f * b.h), &p);
        p.color = lnv_color8(255u, 255u, 255u, 120u);
        lnv_canvas_fill_rect(c, lnv_rect(b.x + 0.55f * b.w, b.y + 0.3f * b.h, 0.35f * b.w, 0.55f * b.h), &p);
    } else {
        p.color = lnv_color8(10u, 90u, 200u, 255u);
        lnv_canvas_fill_rect(c, lnv_rect(b.x + 4.0f, b.y + 3.0f, 11.0f, 9.0f), &p);
        p.color = lnv_color8(200u, 20u, 90u, 200u);
        lnv_canvas_fill_rect(c, lnv_rect(b.x + b.w - 20.0f, b.y + b.h - 13.0f, 17.0f, 5.0f), &p);
        for (i = 0; s->content == 2 && i < 12; ++i) lnv_canvas_fill_rect(c, lnv_rect(b.x + 20.0f + 3.0f * (float)i, b.y + 16.4f, 1.3f, 20.0f), &p);
    }
}

static void wp_draw(LnvCanvas *c, void *user)
{
    WpScene *s = (WpScene *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.bounds = s->box;
    l.opacity = s->opacity;
    l.blend = s->blend;
    if (s->has_filter) {
        l.filters = &s->filter;
        l.filter_count = 1u;
    }
    if (s->clip) lnv_canvas_push_clip_rounded_rect(c, wp_clip, lnv_corner_radii(14.0f));
    lnv_canvas_push_snapping(c, !s->exact);
    lnv_canvas_push_transform(c, &s->around);
    if (s->flat) {
        lnv_canvas_push_layer(c, &l);
    } else {
        s->warp.matrix = &s->matrix;
        lnv_canvas_push_warp_layer(c, &l, &s->warp);
    }
    wp_content(c, s);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    if (s->after) {
        const LnvPaint after = lnv_paint_solid(lnv_color8(40u, 160u, 90u, 255u));
        lnv_canvas_fill_rect(c, lnv_rect(100.0f, 70.0f, 30.0f, 15.0f), &after);
    }
    if (s->glass) {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        const LnvFilterOp blur = lnv_filter_blur(3.0f);
        b.rect = lnv_rect(50.0f, 30.0f, 60.0f, 50.0f);
        b.filters = &blur;
        b.filter_count = 1u;
        lnv_canvas_draw_backdrop(c, &b);
    }
    if (s->clip) lnv_canvas_pop(c);
}

/* Stripes, a warped layer with little in it, and perhaps glass in the layer, over a place where only the stripes are. */
static void wp_draw_inside(LnvCanvas *c, void *user)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvCanvasWarp w = lnv_canvas_warp_default();
    LnvMat4 m = lnv_mat4_tilt(lnv_vec2(80.0f, 55.0f), 0.2f, 0.3f, 400.0f);
    LnvPaint p = lnv_paint_solid(lnv_color8(20u, 60u, 200u, 255u));
    int i;
    for (i = 0; i < 20; ++i) lnv_canvas_fill_rect(c, lnv_rect(8.0f * (float)i, 0.0f, 4.0f, 120.0f), &p);
    l.bounds = lnv_rect(20.0f, 15.0f, 120.0f, 80.0f);
    w.matrix = &m;
    lnv_canvas_push_warp_layer(c, &l, &w);
    p.color = lnv_color8(250u, 180u, 60u, 255u);
    lnv_canvas_fill_rect(c, lnv_rect(20.0f, 15.0f, 20.0f, 80.0f), &p);
    if (*(const bool *)user) {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        const LnvFilterOp blur = lnv_filter_blur(3.0f);
        b.rect = lnv_rect(70.0f, 25.0f, 50.0f, 50.0f);
        b.filters = &blur;
        b.filter_count = 1u;
        lnv_canvas_draw_backdrop(c, &b);
    }
    lnv_canvas_pop(c);
}

static unsigned char *wp_copy(const SfFx *f)
{
    unsigned char *p = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    if (p != NULL) memcpy(p, f->px, (size_t)SF_PITCH * SF_H);
    return p;
}

/* Glass in a layer sees the layer: what is behind that is not bent with it. */
static void run_warp_inside(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    bool glass = false;
    unsigned char *want;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(230u, 240u, 200u, 255u), wp_draw_inside, &glass));
    sf_read(&f);
    want = wp_copy(&f);
    LNV_REQUIRE(want != NULL);
    glass = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(230u, 240u, 200u, 255u), wp_draw_inside, &glass));
    sf_read(&f);
    sf_expect_near(&f, want, "glass in a layer that is bent", 1);
    free(want);
    sf_destroy(&f);
}

/* Nothing is bent: the same as an ordinary layer, also with a clip, a filter that goes beyond the bounds, opacity and a blend mode. */
static void run_warp_flat(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    int i;
    LnvVec2 grid[12];
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 17; ++i) {
        WpScene s = wp_scene(lnv_rect(33.0f, 25.0f, 88.0f, 64.0f));
        unsigned char *want;
        int k;
        s.content = i & 1;
        s.after = true;
        s.clip = i == 2 || i == 5;
        s.around = i == 3 ? lnv_mat3_translate(-50.0f, 7.0f) : lnv_mat3_identity();
        if (i == 4 || i == 5) {
            s.filter = lnv_filter_drop_shadow(lnv_vec2(9.0f, -6.0f), 4.0f, lnv_color8(0u, 0u, 90u, 200u));
            s.has_filter = true;
        }
        if (i == 6) {
            s.opacity = 0.6f;
            s.blend = LNV_CANVAS_BLEND_MULTIPLY;
        }
        if (i == 7) {   /* a grid that bends nothing, either */
            for (k = 0; k < 12; ++k) grid[k] = lnv_vec2(33.0f + 88.0f * (float)(k % 4) / 3.0f, 25.0f + 32.0f * (float)(k / 4));
            s.warp.points = grid;
            s.warp.columns = 4u;
            s.warp.rows = 3u;
        }
        if (i == 8) s.glass = true;
        if (i >= 9) {   /* not on whole pixels: as sharp as the ordinary layer all the same */
            const float u = 0.13f * (float)(i - 8);
            s.content = 2;
            s.box = lnv_rect(33.0f + u, 25.0f + 0.7f * u, 80.0f + 0.4f * u, 60.0f + 0.9f * u);
            s.exact = i >= 13;   /* the canvas does that only where nothing is mirrored */
            if (i == 12) s.around = lnv_mat3_translate(-3.4f, 2.7f);
            if (i == 13) s.opacity = 0.5f;
            if (i == 14) {
                s.filter = lnv_filter_drop_shadow(lnv_vec2(9.0f, -6.0f), 4.0f, lnv_color8(0u, 0u, 90u, 200u));
                s.has_filter = true;
            }
            if (i >= 15) {   /* mirrored by the canvas: that is still the front */
                s.around = lnv_mat3_identity();
                s.around.m[0] = -1.0f;
                s.around.m[6] = 160.2f;
                s.warp.flags = LNV_CANVAS_WARP_HIDE_BACK;
            }
            if (i == 16) {
                s.around.m[4] = 1.0f;
                s.around.m[7] = 0.4f;
            }
        }
        s.flat = true;
        LNV_CHECK_OK(sf_render(&f, i == 11 ? 1.25f : 1.0f, lnv_color8(230u, 240u, 200u, 255u), wp_draw, &s));
        sf_read(&f);
        want = wp_copy(&f);
        LNV_REQUIRE(want != NULL);
        s.flat = false;
        LNV_CHECK_OK(sf_render(&f, i == 11 ? 1.25f : 1.0f, lnv_color8(230u, 240u, 200u, 255u), wp_draw, &s));
        sf_read(&f);
        if (!sf_expect_near(&f, want, "flat", 2)) printf("  scene %d\n", i);
        free(want);
    }
    sf_destroy(&f);
}

/* Quarter turns and mirrors put pixels on pixels. */
static void run_warp_turned(LnvGpuBackend backend)
{
    SfFx f;
    int i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 6; ++i) {
        const float cx = 80.0f, cy = 60.0f;
        static const float k[6][4] = {{-1, 0, 0, 1}, {1, 0, 0, -1}, {-1, 0, 0, -1}, {0, 1, -1, 0}, {0, -1, 1, 0}, {0, 1, 1, 0}};
        WpScene s = wp_scene(lnv_rect(44.0f, 32.0f, 72.0f, 56.0f));
        unsigned char *flat, *want;
        int x, y;
        s.content = 1;
        s.flat = true;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
        sf_read(&f);
        flat = wp_copy(&f);
        want = (unsigned char *)calloc(SF_PITCH, SF_H);
        LNV_REQUIRE(flat != NULL && want != NULL);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {   /* where the pixel (x, y) of the flat picture goes */
                float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy;
                int tx = (int)floorf(cx + k[i][0] * dx + k[i][2] * dy), ty = (int)floorf(cy + k[i][1] * dx + k[i][3] * dy);
                if (tx < 0 || ty < 0 || tx >= SF_W || ty >= SF_H) continue;
                memcpy(want + (size_t)ty * SF_PITCH + (size_t)tx * 4u, flat + (size_t)y * SF_PITCH + (size_t)x * 4u, 4u);
            }
        }
        s.flat = false;
        s.matrix.m[0] = k[i][0];
        s.matrix.m[1] = k[i][1];
        s.matrix.m[4] = k[i][2];
        s.matrix.m[5] = k[i][3];
        s.matrix.m[12] = cx - k[i][0] * cx - k[i][2] * cy;
        s.matrix.m[13] = cy - k[i][1] * cx - k[i][3] * cy;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
        sf_read(&f);
        if (!sf_expect_near(&f, want, "turned", 1)) printf("  turn %d\n", i);
        s.warp.flags = LNV_CANVAS_WARP_HIDE_BACK;   /* mirrors show the back, turns do not */
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
        sf_read(&f);
        LNV_CHECK_EQ_U64(sf_at(&f, 80, 60)[3], i == 0 || i == 1 || i == 5 ? 0u : 255u);
        free(flat);
        free(want);
    }
    sf_destroy(&f);
}

/* (u, v) in 0..1 of the sheet for a pixel, by Newton's method on the bilinear surface behind the matrix. */
static bool wp_back(const WpScene *s, const LnvVec2 q[4], double px, double py, double *u, double *v)
{
    double a = 0.5, b = 0.5;
    int i;
    for (i = 0; i < 40; ++i) {
        double top[2], bot[2], p[2], du[2], dv[2], w, X, Y, wu, wv, j00, j01, j10, j11, det, ex, ey;
        const float *m = s->matrix.m;
        top[0] = q[0].x + a * ((double)q[1].x - q[0].x);
        top[1] = q[0].y + a * ((double)q[1].y - q[0].y);
        bot[0] = q[3].x + a * ((double)q[2].x - q[3].x);
        bot[1] = q[3].y + a * ((double)q[2].y - q[3].y);
        p[0] = top[0] + b * (bot[0] - top[0]);
        p[1] = top[1] + b * (bot[1] - top[1]);
        du[0] = (1.0 - b) * ((double)q[1].x - q[0].x) + b * ((double)q[2].x - q[3].x);
        du[1] = (1.0 - b) * ((double)q[1].y - q[0].y) + b * ((double)q[2].y - q[3].y);
        dv[0] = bot[0] - top[0];
        dv[1] = bot[1] - top[1];
        w = m[3] * p[0] + m[7] * p[1] + m[15];
        X = m[0] * p[0] + m[4] * p[1] + m[12];
        Y = m[1] * p[0] + m[5] * p[1] + m[13];
        wu = m[3] * du[0] + m[7] * du[1];
        wv = m[3] * dv[0] + m[7] * dv[1];
        j00 = (m[0] * du[0] + m[4] * du[1] - X / w * wu) / w;
        j01 = (m[0] * dv[0] + m[4] * dv[1] - X / w * wv) / w;
        j10 = (m[1] * du[0] + m[5] * du[1] - Y / w * wu) / w;
        j11 = (m[1] * dv[0] + m[5] * dv[1] - Y / w * wv) / w;
        det = j00 * j11 - j01 * j10;
        ex = px - X / w;
        ey = py - Y / w;
        if (!(fabs(det) > 1e-9) || !(w > 0.0)) return false;
        du[0] = (j11 * ex - j01 * ey) / det;
        dv[0] = (j00 * ey - j10 * ex) / det;
        w = 0.3 / fmax(0.3, fmax(fabs(du[0]), fabs(dv[0])));   /* not too far at once, or it ends up behind the eye */
        a += w * du[0];
        b += w * dv[0];
        if (fabs(ex) + fabs(ey) < 1e-7) break;
    }
    *u = a;
    *v = b;
    return i < 40 && a >= 0.0 && a <= 1.0 && b >= 0.0 && b <= 1.0;
}

static void wp_sample(const unsigned char *px, int w, int h, double x, double y, double out[4])
{
    int x0, y0, c, k;
    x = x - 0.5 < 0.0 ? 0.0 : x - 0.5;
    y = y - 0.5 < 0.0 ? 0.0 : y - 0.5;
    x0 = (int)x < w - 1 ? (int)x : w - 1;
    y0 = (int)y < h - 1 ? (int)y : h - 1;
    x = x - x0 > 1.0 ? 1.0 : x - x0;
    y = y - y0 > 1.0 ? 1.0 : y - y0;
    for (k = 0; k < 4; ++k) {
        int tx = x0 + (k & 1) < w ? x0 + (k & 1) : w - 1, ty = y0 + (k >> 1) < h ? y0 + (k >> 1) : h - 1;
        double part = ((k & 1) != 0 ? x : 1.0 - x) * ((k >> 1) != 0 ? y : 1.0 - y);
        for (c = 0; c < 4; ++c) out[c] += part * px[(size_t)ty * SF_PITCH + (size_t)tx * 4u + (size_t)c];
    }
}

/* Tilted and pulled apart, against the slow way. */
static void run_warp_slow(LnvGpuBackend backend)
{
    static const float k_tilt[7][3] = {{0.0f, 0.7f, 200.0f}, {0.6f, 0.0f, 150.0f}, {-0.5f, -0.9f, 220.0f}, {0.4f, 2.6f, 180.0f}, {0.0f, 1.35f, 300.0f}, {0.3f, 0.3f, 0.0f}, {0.0f, 0.0f, 200.0f}};
    SfFx f;
    WpScene s = wp_scene(lnv_rect(0.0f, 0.0f, 100.0f, 70.0f));
    unsigned char *flat;
    int i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    s.flat = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
    sf_read(&f);
    flat = wp_copy(&f);
    LNV_REQUIRE(flat != NULL);
    s.flat = false;
    for (i = 0; i < 12; ++i) {
        LnvVec2 q[4], grid[4];
        int x, y, c, wrong = 0, far_off = 0, seen = 0;
        q[0] = lnv_vec2(0.0f, 0.0f);
        q[1] = lnv_vec2(100.0f, 0.0f);
        q[2] = lnv_vec2(100.0f, 70.0f);
        q[3] = lnv_vec2(0.0f, 70.0f);
        s.matrix = lnv_mat4_identity();
        s.warp = lnv_canvas_warp_default();
        s.around = lnv_mat3_translate(29.0f, 24.0f);
        if (i < 7) {
            s.matrix = lnv_mat4_tilt(lnv_vec2(50.0f, 35.0f), k_tilt[i][0], k_tilt[i][1], k_tilt[i][2]);
        } else {   /* corners at other places: with a matrix, bilinear, and both */
            q[0] = lnv_vec2(12.0f, 5.0f);
            q[1] = lnv_vec2(90.0f, i == 7 ? 14.0f : -9.0f);
            q[2] = lnv_vec2(107.0f, 64.0f);
            q[3] = lnv_vec2(i == 9 ? 30.0f : -8.0f, 74.0f);
            if (i < 9) {
                LNV_CHECK(lnv_mat4_from_corners(s.box, q, &s.matrix));
                q[0] = lnv_vec2(0.0f, 0.0f);
                q[1] = lnv_vec2(100.0f, 0.0f);
                q[2] = lnv_vec2(100.0f, 70.0f);
                q[3] = lnv_vec2(0.0f, 70.0f);
            } else {
                grid[0] = q[0];
                grid[1] = q[1];
                grid[2] = q[3];
                grid[3] = q[2];
                s.warp.points = grid;
                if (i == 11) s.matrix = lnv_mat4_tilt(lnv_vec2(50.0f, 35.0f), 0.2f, 0.5f, 200.0f);
            }
        }
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                double sum[4] = {0.0, 0.0, 0.0, 0.0};
                int k, worst = 0;
                for (k = 0; k < 64; ++k) {
                    double u, v;
                    if (!wp_back(&s, q, x + ((k & 7) + 0.5) / 8.0 - 29.0, y + ((k >> 3) + 0.5) / 8.0 - 24.0, &u, &v)) continue;
                    wp_sample(flat, 100, 70, u * 100.0, v * 70.0, sum);
                }
                for (c = 0; c < 4; ++c) {
                    int d = abs((int)(sum[c] / 64.0 + 0.5) - (int)sf_at(&f, x, y)[c]);
                    worst = d > worst ? d : worst;
                }
                seen += sum[3] > 0.0;
                wrong += worst > 10;
                far_off += worst > 60;
            }
        }
        /* What differs lies at the edges of the shapes, which the flat picture has already blurred once. */
        LNV_CHECK(seen > 500);
        if (wrong * 10 > seen || far_off * 400 > seen) lnv_test_failf(__FILE__, __LINE__, "scene %d: %d of %d pixels differ, %d by much", i, wrong, seen, far_off);
    }
    free(flat);
    sf_destroy(&f);
}

/* Any numbers: no error, and nothing where no part of the sheet can be. */
static void run_warp_random(LnvGpuBackend backend)
{
    SfFx f;
    uint32_t rng;
    int i, k, drawn = 0;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    rng = 4711u;
    for (i = 0; i < SF_ROUNDS(300, 60); ++i) {
        const float wide = 20.0f + 200.0f * wp_rand(&rng), high = 20.0f + 100.0f * wp_rand(&rng);
        const float yaw = 7.0f * wp_rand(&rng), pitch = 7.0f * wp_rand(&rng), eye = 5.0f + 300.0f * wp_rand(&rng);
        const float dx = 100.0f * wp_rand(&rng) - 50.0f, dy = 60.0f * wp_rand(&rng) - 30.0f;
        WpScene s = wp_scene(lnv_rect(0.0f, 0.0f, wide, high));
        static LnvVec2 grid[LNV_CANVAS_MAX_WARP_POINTS * LNV_CANVAS_MAX_WARP_POINTS];
        float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, scale = i % 5 == 0 ? 2.0f : 1.0f;
        bool near_eye = false;
        LnvVec2 sheet[4];
        uint32_t cols, rows;
        int x, y, out = 0;
        s.matrix = lnv_mat4_tilt(lnv_vec2(0.5f * s.box.w, 0.5f * s.box.h), yaw, pitch, eye);
        s.around = lnv_mat3_translate(dx, dy);
        s.clip = i % 3 == 0;
        s.opacity = 0.2f + 0.8f * wp_rand(&rng);
        s.warp.flags = i % 4 == 0 ? LNV_CANVAS_WARP_HIDE_BACK : 0u;
        if (i % 2 == 0) {
            s.warp.columns = 2u + (uint32_t)(wp_rand(&rng) * 31.9f);
            s.warp.rows = 2u + (uint32_t)(wp_rand(&rng) * 31.9f);
            for (k = 0; k < (int)(s.warp.columns * s.warp.rows); ++k) {
                const float gx = 9.0f * wp_rand(&rng), gy = 9.0f * wp_rand(&rng);
                grid[k] = lnv_vec2(s.box.w * (float)((uint32_t)k % s.warp.columns) / (float)(s.warp.columns - 1u) + gx,
                                   s.box.h * (float)((uint32_t)k / s.warp.columns) / (float)(s.warp.rows - 1u) + gy);
            }
            s.warp.points = grid;
        }
        cols = s.warp.points != NULL ? s.warp.columns : 2u;
        rows = s.warp.points != NULL ? s.warp.rows : 2u;
        sheet[0] = lnv_vec2(0.0f, 0.0f);
        sheet[1] = lnv_vec2(s.box.w, 0.0f);
        sheet[2] = lnv_vec2(0.0f, s.box.h);
        sheet[3] = lnv_vec2(s.box.w, s.box.h);
        LNV_CHECK_OK(sf_render(&f, scale, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
        sf_read(&f);
        /* The corners of every cell. The layer has whole pixels, so its last ones go on beyond the sheet: far, where a cell is stretched. */
        for (k = 0; k < 4 * (int)((cols - 1u) * (rows - 1u)); ++k) {
            const uint32_t cx = (uint32_t)(k / 4) % (cols - 1u), cy = (uint32_t)(k / 4) / (cols - 1u);
            const float more_x = (float)(cols - 1u) / (s.box.w * scale), more_y = (float)(rows - 1u) / (s.box.h * scale);
            const float tx = (k & 1) == 0 ? (cx == 0u ? -more_x : 0.0f) : (cx == cols - 2u ? 1.0f + more_x : 1.0f);
            const float ty = (k & 2) == 0 ? (cy == 0u ? -more_y : 0.0f) : (cy == rows - 2u ? 1.0f + more_y : 1.0f);
            const LnvVec2 *g = s.warp.points != NULL ? &grid[cy * cols + cx] : sheet;
            const float *m = s.matrix.m;
            LnvVec2 p;
            float w;
            p.x = (g[0].x * (1.0f - tx) + g[1].x * tx) * (1.0f - ty) + (g[cols].x * (1.0f - tx) + g[cols + 1u].x * tx) * ty;
            p.y = (g[0].y * (1.0f - tx) + g[1].y * tx) * (1.0f - ty) + (g[cols].y * (1.0f - tx) + g[cols + 1u].y * tx) * ty;
            w = m[3] * p.x + m[7] * p.y + m[15];
            near_eye = near_eye || w < 0.02f;
            p = lnv_vec2(((m[0] * p.x + m[4] * p.y + m[12]) / w + s.around.m[6]) * scale, ((m[1] * p.x + m[5] * p.y + m[13]) / w + s.around.m[7]) * scale);
            x0 = fminf(x0, p.x);
            y0 = fminf(y0, p.y);
            x1 = fmaxf(x1, p.x);
            y1 = fmaxf(y1, p.y);
        }
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                bool can = near_eye || ((float)x + 3.0f >= x0 && (float)x - 2.0f <= x1 && (float)y + 3.0f >= y0 && (float)y - 2.0f <= y1);
                if (s.clip) can = can && (float)x >= wp_clip.x * scale - 1.0f && (float)x <= (wp_clip.x + wp_clip.w) * scale && (float)y >= wp_clip.y * scale - 1.0f && (float)y <= (wp_clip.y + wp_clip.h) * scale;
                out += !can && sf_at(&f, x, y)[3] != 0u;
                drawn += sf_at(&f, x, y)[3] != 0u;
                if (sf_at(&f, x, y)[3] > 1u + (unsigned)(255.0f * s.opacity + 0.5f) && s.warp.points == NULL) out += 1000;   /* twice in one place */
            }
        }
        if (out != 0) lnv_test_failf(__FILE__, __LINE__, "round %d: %d pixels where nothing should be", i, out);
    }
    if (drawn < SF_ROUNDS(300, 60) * 500) lnv_test_failf(__FILE__, __LINE__, "only %d pixels were drawn", drawn);
    sf_destroy(&f);
}

/* A sheet that is bent, but nowhere folded, has no holes, and no pixel of it is drawn twice: cells that share an edge share it exactly.
 * Far down in a long page, where float has few digits left, that is seen in every picture. */
static void run_warp_seams(LnvGpuBackend backend)
{
    static LnvVec2 grid[LNV_CANVAS_MAX_WARP_POINTS * LNV_CANVAS_MAX_WARP_POINTS];
    SfFx f;
    uint32_t rng = 11u;
    int i, k, wrong = 0;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < SF_ROUNDS(60, 20); ++i) {
        WpScene s = wp_scene(lnv_rect(0.0f, i % 4 < 2 ? 0.0f : 20000.0f, 150.0f, 110.0f));
        const uint32_t cols = 9u + (uint32_t)(wp_rand(&rng) * 24.9f), rows = 9u + (uint32_t)(wp_rand(&rng) * 24.9f);
        const float a = 0.1f * wp_rand(&rng), b = 0.1f * wp_rand(&rng), at = 6.0f * wp_rand(&rng);
        const float yaw = 0.8f * wp_rand(&rng) - 0.4f, pitch = 0.8f * wp_rand(&rng) - 0.4f;
        int x, y, full;
        for (k = 0; k < (int)(cols * rows); ++k) {
            float u = (float)((uint32_t)k % cols) / (float)(cols - 1u), v = (float)((uint32_t)k / cols) / (float)(rows - 1u);
            grid[k] = lnv_vec2(150.0f * (u + a * sinf(4.0f * v + at)), s.box.y + 110.0f * (v + b * sinf(5.0f * u + at)));
        }
        s.warp.points = grid;
        s.warp.columns = cols;
        s.warp.rows = rows;
        s.matrix = lnv_mat4_tilt(lnv_vec2(75.0f, s.box.y + 55.0f), yaw, pitch, 400.0f);
        s.around = lnv_mat3_translate(5.3f, 5.7f - s.box.y);
        s.opacity = i % 2 == 0 ? 0.5f : 1.0f;
        s.content = 1;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw, &s));
        sf_read(&f);
        full = i % 2 == 0 ? 128 : 255;
        for (y = 2; y < SF_H - 2; ++y) {
            for (x = 2; x < SF_W - 2; ++x) {
                int dx, dy, whole = 0;
                if (abs((int)sf_at(&f, x, y)[3] - full) <= 2) continue;
                for (dy = -2; dy <= 2; ++dy) {
                    for (dx = -2; dx <= 2; ++dx) whole += abs((int)sf_at(&f, x + dx, y + dy)[3] - full) <= 2;
                }
                wrong += whole >= 20;   /* the pixels around it are whole */
            }
        }
    }
    if (wrong != 0) lnv_test_failf(__FILE__, __LINE__, "%d pixels in the middle of a sheet are missing or drawn twice", wrong);
    sf_destroy(&f);
}

#if defined(LNV_TEST_RENDER2D_INTERNAL)
static void wp_draw_huge(LnvCanvas *c, void *user)
{
    const int which = *(const int *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvCanvasWarp w = lnv_canvas_warp_default();
    LnvMat4 m = lnv_mat4_tilt(lnv_vec2(80.0f, 60.0f), 0.0f, 0.02f, 90000.0f);
    LnvFilterOp op = lnv_effect_swirl(lnv_vec2(80.0f, 60.0f), 60.0f, 0.5f);
    LnvPaint p = lnv_paint_solid(lnv_color8(20u, 200u, 90u, 255u));
    l.bounds = lnv_rect(-3900.0f, -3900.0f, 8000.0f, 8000.0f);
    w.matrix = &m;
    if (which == 0) {
        lnv_canvas_push_warp_layer(c, &l, &w);
    } else {
        l.filters = &op;
        l.filter_count = 1u;
        lnv_canvas_push_layer(c, &l);
    }
    lnv_canvas_fill_rect(c, lnv_rect(-3900.0f, -3900.0f, 8000.0f, 8000.0f), &p);
    lnv_canvas_pop(c);
}

/* A picture that is shown much larger than the canvas does not take memory for all of it. */
static void run_warp_memory(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    int which;
    for (which = 0; which < 2; ++which) {
        SfFx f;
        uint64_t bytes = 0u;
        uint32_t i;
        if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw_huge, &which));
        for (i = 0u; i < f.r2d->layer_pool_count; ++i) bytes += (uint64_t)f.r2d->layer_pool[i].width * f.r2d->layer_pool[i].height * 4u;
        if (bytes > 100u * 1024u * 1024u) lnv_test_failf(__FILE__, __LINE__, "%s: %u MB", which == 0 ? "bent" : "whole", (unsigned)(bytes >> 20));
        sf_read(&f);
        LNV_CHECK(sf_at(&f, 80, 60)[1] == 200u && sf_at(&f, 2, 2)[1] == 200u && sf_at(&f, 157, 117)[1] == 200u);
        sf_destroy(&f);
    }
}
#endif

/* What is wrong costs the layer, its pop is still needed, and the rest is drawn. */
static void wp_draw_bad(LnvCanvas *c, void *user)
{
    const int which = *(const int *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvCanvasWarp w = lnv_canvas_warp_default();
    LnvMat4 m = lnv_mat4_identity();
    LnvVec2 grid[4] = {{0.0f, 0.0f}, {90.0f, 0.0f}, {0.0f, 90.0f}, {90.0f, 90.0f}};
    LnvPaint p = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u));
    l.bounds = lnv_rect(10.0f, 10.0f, 90.0f, 90.0f);
    w.matrix = &m;
    if (which >= 5) w.points = grid;
    if (which == 1) l.bounds.w = 0.0f;
    if (which == 2) w.size = 8u;
    if (which == 3) m.m[3] = NAN;
    if (which == 4) w.flags = 2u;
    if (which == 5) w.columns = 1u;
    if (which == 6) w.rows = LNV_CANVAS_MAX_WARP_POINTS + 1u;
    if (which == 7) grid[3].x = INFINITY;
    if (which == 8) l.opacity = 1.5f;
    lnv_canvas_push_warp_layer(c, which == 0 ? NULL : &l, which == 9 ? NULL : &w);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 200.0f, 200.0f), &p);
    lnv_canvas_pop(c);
    p.color = lnv_color8(0u, 0u, 255u, 255u);
    lnv_canvas_fill_rect(c, lnv_rect(20.0f, 20.0f, 10.0f, 10.0f), &p);
}

typedef struct WpDeep {
    int depth;
    bool behind;
} WpDeep;

static void wp_draw_deep(LnvCanvas *c, void *user)
{
    const WpDeep *d = (const WpDeep *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvCanvasWarp w = lnv_canvas_warp_default();
    LnvMat4 m = lnv_mat4_tilt(lnv_vec2(80.0f, 60.0f), 0.0f, 0.2f, 400.0f);
    LnvPaint p = lnv_paint_solid(lnv_color8(20u, 200u, 90u, 255u)), dark = lnv_paint_solid(lnv_color8(0u, 0u, 0u, 255u));
    LnvCanvasBackdrop glass = lnv_canvas_backdrop_default();
    int i;
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 160.0f, 120.0f), &dark);
    if (d->behind) m.m[15] = -5.0f;
    l.bounds = lnv_rect(20.0f, 15.0f, 120.0f, 90.0f);
    w.matrix = &m;
    for (i = 0; i < d->depth; ++i) lnv_canvas_push_warp_layer(c, &l, &w);
    lnv_canvas_fill_rect(c, l.bounds, &p);
    glass.rect = lnv_rect(60.0f, 40.0f, 30.0f, 30.0f);
    lnv_canvas_draw_backdrop(c, &glass);   /* sees the green, not the black behind it */
    for (i = 0; i < d->depth; ++i) lnv_canvas_pop(c);
}

static void run_warp_errors(LnvGpuBackend backend)
{
    if (!sf_has_filters()) return;
    SfFx f;
    int i;
    WpDeep deep;
    unsigned char *want;
    WpScene s = wp_scene(lnv_rect(33.0f, 25.0f, 88.0f, 64.0f));
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 10; ++i) {
        LNV_CHECK_EQ_INT(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw_bad, &i), LNV_ERR_INVALID_ARGUMENT);
        sf_read(&f);
        LNV_CHECK_EQ_U64(sf_at(&f, 50, 50)[3], 0u);
        LNV_CHECK_EQ_U64(sf_at(&f, 25, 25)[2], 255u);
    }
    for (i = 1; i < 5; ++i) {
        deep.depth = i;
        deep.behind = false;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw_deep, &deep));
        sf_read(&f);
        LNV_CHECK(sf_at(&f, 80, 60)[1] == 200u && sf_at(&f, 75, 55)[1] == 200u);
        LNV_CHECK_EQ_U64(sf_at(&f, 5, 60)[1], 0u);
    }
    deep.depth = 1;
    deep.behind = true;   /* the eye is in front of nothing */
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), wp_draw_deep, &deep));
    sf_read(&f);
    LNV_CHECK_EQ_U64(sf_at(&f, 80, 60)[1], 0u);

    s.matrix = lnv_mat4_tilt(lnv_vec2(77.0f, 57.0f), 0.3f, 0.6f, 200.0f);
    s.filter = lnv_filter_blur(2.0f);
    s.has_filter = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), wp_draw, &s));
    sf_read(&f);
    want = wp_copy(&f);
    LNV_REQUIRE(want != NULL);
    for (i = 0; i < 300; i += sf_failure_step(backend, 17)) {
        LnvResult r;
        bool whole;
        lnv_render2d_destroy(f.r2d);
        f.r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), wp_draw, &s);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        whole = sf_whole(&f, r);
        if (r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY) lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d", i, (int)r);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), wp_draw, &s));
        sf_read(&f);
        sf_expect_same(&f, want, "after allocation");
        if (whole) break;
    }
    LNV_CHECK(i > 3 && i < 300);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255u, 255u, 255u, 255u), wp_draw, &s));
    sf_read(&f);
    sf_expect_same(&f, want, "after the loss of the device");
    free(want);
    sf_destroy(&f);
}

static LnvVec2 wp_apply(const LnvMat4 *m, float x, float y)
{
    float w = m->m[3] * x + m->m[7] * y + m->m[15];
    return lnv_vec2((m->m[0] * x + m->m[4] * y + m->m[12]) / w, (m->m[1] * x + m->m[5] * y + m->m[13]) / w);
}

static void test_warp_matrices(void)
{
    uint32_t rng;
    LnvMat4 m;
    LnvVec2 p, q[4];
    int i, k, convex = 0;
    rng = 99u;
    for (i = 0; i < 20000; ++i) {
        const float left = 100.0f * wp_rand(&rng) - 50.0f, top = 100.0f * wp_rand(&rng);
        const float wide = 1.0f + 200.0f * wp_rand(&rng), high = 1.0f + 90.0f * wp_rand(&rng);
        LnvRect r = lnv_rect(left, top, wide, high);
        float turn[4], least = 1e9f, most = -1e9f;
        bool ok;
        for (k = 0; k < 4; ++k) {
            const float x = 300.0f * wp_rand(&rng), y = 300.0f * wp_rand(&rng);
            q[k] = lnv_vec2(x, y);
        }
        for (k = 0; k < 4; ++k) {
            LnvVec2 a = q[k], b = q[(k + 1) & 3], c = q[(k + 2) & 3];
            turn[k] = (b.x - a.x) * (c.y - b.y) - (b.y - a.y) * (c.x - b.x);
            least = fminf(least, turn[k]);
            most = fmaxf(most, turn[k]);
        }
        ok = lnv_mat4_from_corners(r, q, &m);
        if (least > 10.0f || most < -10.0f) LNV_CHECK(ok);
        if (least < -10.0f && most > 10.0f) LNV_CHECK(!ok);
        if (!ok) {
            LNV_CHECK(m.m[0] == 1.0f && m.m[12] == 0.0f && m.m[15] == 1.0f);
            continue;
        }
        convex++;
        for (k = 0; k < 4; ++k) {
            p = wp_apply(&m, r.x + (k == 1 || k == 2 ? r.w : 0.0f), r.y + (k > 1 ? r.h : 0.0f));
            if (least > 1000.0f || most < -1000.0f) LNV_CHECK(fabsf(p.x - q[k].x) < 0.1f && fabsf(p.y - q[k].y) < 0.1f);
        }
    }
    LNV_CHECK(convex > 2000);
    q[0] = lnv_vec2(0.0f, 0.0f);
    q[1] = lnv_vec2(1.0f, 0.0f);
    q[2] = lnv_vec2(2.0f, 0.0f);
    q[3] = lnv_vec2(0.0f, 2.0f);
    LNV_CHECK(!lnv_mat4_from_corners(lnv_rect(0.0f, 0.0f, 1.0f, 1.0f), q, &m));
    q[2] = lnv_vec2(2.0f, 1.0f);
    LNV_CHECK(lnv_mat4_from_corners(lnv_rect(0.0f, 0.0f, 1.0f, 1.0f), q, &m));
    LNV_CHECK(!lnv_mat4_from_corners(lnv_rect(0.0f, 0.0f, 0.0f, 1.0f), q, &m) && !lnv_mat4_from_corners(lnv_rect(0.0f, 0.0f, 1.0f, 1.0f), NULL, &m));
    LNV_CHECK(!lnv_mat4_from_corners(lnv_rect(0.0f, 0.0f, 1.0f, 1.0f), q, NULL));

    /* The right side goes away with y, the upper side with x; the middle stays; half a turn shows the back, mirrored. */
    m = lnv_mat4_tilt(lnv_vec2(50.0f, 30.0f), 0.0f, 0.5f, 400.0f);
    p = wp_apply(&m, 50.0f, 30.0f);
    LNV_CHECK_NEAR(p.x, 50.0f, 1e-4f);
    LNV_CHECK_NEAR(p.y, 30.0f, 1e-4f);
    LNV_CHECK(wp_apply(&m, 100.0f, 0.0f).y > 0.5f && wp_apply(&m, 0.0f, 0.0f).y < -0.5f);
    m = lnv_mat4_tilt(lnv_vec2(50.0f, 30.0f), 0.5f, 0.0f, 400.0f);
    LNV_CHECK(wp_apply(&m, 0.0f, 0.0f).x > 0.5f && wp_apply(&m, 0.0f, 60.0f).x < -0.5f);
    m = lnv_mat4_tilt(lnv_vec2(50.0f, 30.0f), 0.0f, 3.14159265f, 400.0f);
    p = wp_apply(&m, 0.0f, 10.0f);
    LNV_CHECK_NEAR(p.x, 100.0f, 1e-3f);
    LNV_CHECK_NEAR(p.y, 10.0f, 1e-3f);
    m = lnv_mat4_tilt(lnv_vec2(50.0f, 30.0f), 0.3f, 0.4f, 0.0f);   /* no perspective */
    LNV_CHECK(m.m[3] == 0.0f && m.m[7] == 0.0f && m.m[15] == 1.0f);
}

#define DEFINE_WARP_SUITE(name, backend_enum)                                                        \
    static void wp_##name##_flat(void) { run_warp_flat(backend_enum); }                              \
    static void wp_##name##_inside(void) { run_warp_inside(backend_enum); }                          \
    static void wp_##name##_turned(void) { run_warp_turned(backend_enum); }                          \
    static void wp_##name##_slow(void) { run_warp_slow(backend_enum); }                              \
    static void wp_##name##_random(void) { run_warp_random(backend_enum); }                          \
    static void wp_##name##_errors(void) { run_warp_errors(backend_enum); }                          \
    static void wp_##name##_seams(void) { run_warp_seams(backend_enum); }                            \
    WP_IF_INTERNAL(static void wp_##name##_memory(void) { run_warp_memory(backend_enum); })          \
    LNV_TEST_SUITE(render2d_warp_##name) = {                                                         \
        {"render2d." #name ".warp_flat", wp_##name##_flat},                                          \
        {"render2d." #name ".warp_inside", wp_##name##_inside},                                      \
        {"render2d." #name ".warp_turned", wp_##name##_turned},                                      \
        {"render2d." #name ".warp_slow_way", wp_##name##_slow},                                      \
        {"render2d." #name ".warp_random", wp_##name##_random},                                      \
        {"render2d." #name ".warp_errors", wp_##name##_errors},                                      \
        {"render2d." #name ".warp_seams", wp_##name##_seams},                                        \
        WP_IF_INTERNAL({"render2d." #name ".warp_memory", wp_##name##_memory},)                      \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_warp_##name);

LNV_TEST_SUITE(render2d_warp) = {
    {"render2d.warp.matrices", test_warp_matrices},
};
LNV_TEST_SUITE_COUNT(render2d_warp);

#if defined(LNV_TEST_D3D11)
DEFINE_WARP_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_WARP_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_WARP_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_WARP_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_WARP_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
