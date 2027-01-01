/*
 * Lunivect Render2D tests - lnv_canvas_push_edge_fade and lnv_canvas_draw_border (T6-FX-06, RFC-0029 §5.4, §5.2).
 * SPDX-License-Identifier: MIT
 */
#include "styles_fixture.h"

typedef struct EfCase {
    LnvRect rect;
    LnvInsets widths;
    LnvMat3 transform;
    float scale, opacity;
    bool snap, clip, only_clip;
} EfCase;

static EfCase ef_case(LnvRect rect, float left, float top, float right, float bottom)
{
    EfCase k;
    memset(&k, 0, sizeof(k));
    k.rect = rect;
    k.widths.left = left;
    k.widths.top = top;
    k.widths.right = right;
    k.widths.bottom = bottom;
    k.transform = lnv_mat3_identity();
    k.scale = k.opacity = 1.0f;
    return k;
}

static void ef_draw(LnvCanvas *c, void *user)
{
    const EfCase *k = (const EfCase *)user;
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255)), blue = lnv_paint_solid(lnv_color8(0, 0, 255, 255));
    lnv_canvas_push_snapping(c, k->snap);
    lnv_canvas_push_opacity(c, k->opacity);
    lnv_canvas_push_transform(c, &k->transform);
    if (k->only_clip) lnv_canvas_push_clip_rect(c, k->rect);
    else lnv_canvas_push_edge_fade(c, k->rect, k->widths);
    if (k->clip) lnv_canvas_push_clip_rounded_rect(c, k->rect, lnv_corner_radii(20.0f));
    lnv_canvas_fill_rect(c, lnv_rect(-500.0f, -500.0f, 1000.0f, 1000.0f), &white);
    if (k->clip) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 4.0f, 4.0f), &blue);   /* nothing of it is left */
}

static double ef_side(double at, double width) { return width <= 0.0 ? 1.0 : at <= 0.0 ? 0.0 : at >= width ? 1.0 : at / width; }

static void ef_expect(SfFx *f, EfCase *k, const char *what, double tolerance)
{
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_scale(k->scale, k->scale), k->transform), inv = m;
    double l = k->widths.left, r = k->widths.right, t = k->widths.top, b = k->widths.bottom, w = k->rect.w, h = k->rect.h;
    int x, y, n = 0, max = 0, at_x = 0, at_y = 0;
    LNV_REQUIRE(lnv_mat3_invert(m, &inv));
    LNV_CHECK_OK(sf_render(f, k->scale, lnv_color8(0, 0, 0, 0), ef_draw, k));
    sf_read(f);
    if (l + r > w) { l *= w / (k->widths.left + r); r = w - l; }
    if (t + b > h) { t *= h / (k->widths.top + b); b = h - t; }
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            LnvVec2 p = lnv_mat3_transform_point(inv, lnv_vec2((float)x + 0.5f, (float)y + 0.5f));
            double px = (double)p.x - k->rect.x, py = (double)p.y - k->rect.y, v, edge = 0.75 / k->scale, d;
            const unsigned char *g = sf_at(f, x, y);
            if (x < 6 && y < 6) continue;
            if (fabs(px) < edge || fabs(py) < edge || fabs(px - w) < edge || fabs(py - h) < edge) continue;   /* the edge of the clip */
            v = px < 0.0 || py < 0.0 || px > w || py > h ? 0.0 : ef_side(px, l) * ef_side(w - px, r) * ef_side(py, t) * ef_side(h - py, b);
            if (k->clip && v > 0.0) continue;
            d = fabs(255.0 * v * k->opacity - g[3]);
            if (d > tolerance || g[0] != g[3] || g[2] != g[3]) n++;
            if (d <= max) continue;
            max = (int)ceil(d);
            at_x = x;
            at_y = y;
        }
    }
    if (n != 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d pixels off, up to %d at (%d, %d): %d", what, n, max, at_x, at_y, sf_at(f, at_x, at_y)[3]);
    LNV_CHECK(sf_at(f, 1, 1)[2] == 255 && sf_at(f, 1, 1)[0] == 0);
}

static void run_edge_fade(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRect rect = lnv_rect(20.0f, 15.0f, 110.0f, 80.0f);
    LnvRender2DStats st = lnv_render2d_stats_init();
    SfFx f;
    EfCase k;
    int i;
    if (want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(want); return; }
    k = ef_case(rect, 0.0f, 24.0f, 0.0f, 0.0f);
    ef_expect(&f, &k, "top", 2.5);
    k = ef_case(rect, 30.0f, 0.0f, 12.5f, 0.0f);
    ef_expect(&f, &k, "left and right", 2.5);
    k = ef_case(rect, 30.0f, 10.0f, 12.5f, 40.0f);
    ef_expect(&f, &k, "all four", 2.5);
    k.scale = 1.5f;
    k.rect = lnv_rect(10.3f, 9.2f, 80.0f, 60.0f);
    ef_expect(&f, &k, "scaled", 2.5);
    k.snap = true;
    ef_expect(&f, &k, "scaled and snapped", 2.5);
    k = ef_case(rect, 100.0f, 10.0f, 50.0f, 300.0f);
    ef_expect(&f, &k, "wider than the rectangle", 4.5);   /* 2.6 DIP: steep, and a gradient has 256 steps */
    k = ef_case(rect, 20.0f, 20.0f, 20.0f, 20.0f);
    k.opacity = 0.5f;
    k.transform = lnv_mat3_mul(lnv_mat3_translate(60.0f, -20.0f), lnv_mat3_rotate(0.5f));
    ef_expect(&f, &k, "turned", 2.5);
    k.clip = true;
    ef_expect(&f, &k, "with a round clip inside", 2.5);
    /* Without widths it is a clip, and no layer. */
    k = ef_case(rect, 0.0f, 0.0f, 0.0f, 0.0f);
    k.transform = lnv_mat3_rotate(0.1f);
    k.only_clip = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    k.only_clip = false;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_U64(st.layers, 0u);
    sf_read(&f);
    sf_expect_same(&f, want, "no widths");
    /* Off the canvas, empty, and wrong. */
    k = ef_case(lnv_rect(1000.0f, 0.0f, 10.0f, 10.0f), 5.0f, 5.0f, 5.0f, 5.0f);
    ef_expect(&f, &k, "off the canvas", 2.5);
    k = ef_case(lnv_rect(50.0f, 50.0f, 0.0f, 10.0f), 5.0f, 5.0f, 5.0f, 5.0f);
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k));
    for (i = 0; i < 4; ++i) {
        k = ef_case(rect, 5.0f, 5.0f, 5.0f, 5.0f);
        if (i == 0) k.widths.left = -1.0f;
        if (i == 1) k.widths.bottom = NAN;
        if (i == 2) k.widths.top = INFINITY;
        if (i == 3) k.rect.w = NAN;
        LNV_CHECK_EQ_INT(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k), LNV_ERR_INVALID_ARGUMENT);
    }
    k = ef_case(rect, 5.0f, 15.0f, 25.0f, 35.0f);
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < 60; i += sf_failure_step(backend, 5)) {
        LnvResult r;
        bool whole;
        lnv_render2d_destroy(f.r2d);
        f.r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        whole = sf_whole(&f, r);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k));
        sf_read(&f);
        sf_expect_same(&f, want, "after allocation");
        if (whole) break;
    }
    LNV_CHECK(i > 3 && i < 60);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), ef_draw, &k));
    sf_read(&f);
    sf_expect_same(&f, want, "after the loss of the device");
    sf_destroy(&f);
    free(want);
}

/* ---- Borders ------------------------------------------------------------------------------------------- */

typedef struct EbCase {
    LnvCanvasBorder b;
    LnvMat3 transform;
    float scale, opacity;
    bool snap, stroke, clip;
} EbCase;

static EbCase eb_case(float left, float top, float right, float bottom, float tl, float tr, float br, float bl)
{
    LnvInsets w;
    EbCase k;
    memset(&k, 0, sizeof(k));
    w.left = left;
    w.top = top;
    w.right = right;
    w.bottom = bottom;
    k.b = lnv_canvas_border_default(lnv_rect(20.0f, 15.0f, 110.0f, 80.0f), w, lnv_color8(200, 30, 40, 255));
    k.b.radii.top_left = tl;
    k.b.radii.top_right = tr;
    k.b.radii.bottom_right = br;
    k.b.radii.bottom_left = bl;
    k.b.top = lnv_color8(30, 200, 60, 255);
    k.b.right = lnv_color8(20, 90, 240, 255);
    k.b.bottom = lnv_color8(240, 220, 30, 255);
    k.transform = lnv_mat3_identity();
    k.scale = k.opacity = 1.0f;
    return k;
}

static void eb_draw(LnvCanvas *c, void *user)
{
    const EbCase *k = (const EbCase *)user;
    LnvPaint p = lnv_paint_solid(k->b.left);
    LnvStroke s;
    memset(&s, 0, sizeof(s));
    s.width = k->b.widths.left;
    s.align = LNV_STROKE_INSIDE;
    lnv_canvas_push_snapping(c, k->snap);
    lnv_canvas_push_opacity(c, k->opacity);
    if (k->clip) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(30.0f, 20.0f, 80.0f, 60.0f), lnv_corner_radii(9.0f));
    lnv_canvas_push_transform(c, &k->transform);
    if (k->stroke) lnv_canvas_stroke_rounded_rect(c, k->b.rect, k->b.radii, &s, &p);
    else lnv_canvas_draw_border(c, &k->b);
    lnv_canvas_pop(c);
    if (k->clip) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* Is the point inside of a rectangle whose corners are quarters of ellipses? r: x and y for the corners, clockwise from top left. */
static bool eb_inside(double x, double y, double w, double h, double r[4][2])
{
    int i;
    if (x < 0.0 || y < 0.0 || x > w || y > h) return false;
    for (i = 0; i < 4; ++i) {
        double cx = i == 1 || i == 2 ? w - x : x, cy = i >= 2 ? h - y : y;
        if (r[i][0] > 0.0 && r[i][1] > 0.0 && cx < r[i][0] && cy < r[i][1]) {
            double u = 1.0 - cx / r[i][0], v = 1.0 - cy / r[i][1];
            if (u * u + v * v > 1.0) return false;
        }
    }
    return true;
}

/* 12 x 12 points in each pixel; each belongs to the side in which it is least deep. */
static void eb_expect(SfFx *f, EbCase *k, const char *what, double tolerance, int most)
{
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_scale(k->scale, k->scale), k->transform), inv = m;
    double w[4], size[2], outer[4][2], inner[4][2], area = 0.0, want_area = 0.0, max = 0.0;
    const LnvColor8 *colors[4];
    int x, y, i, j, s, n = 0, at_x = 0, at_y = 0;
    colors[0] = &k->b.left;
    colors[1] = &k->b.top;
    colors[2] = &k->b.right;
    colors[3] = &k->b.bottom;
    w[0] = k->b.widths.left;
    w[1] = k->b.widths.top;
    w[2] = k->b.widths.right;
    w[3] = k->b.widths.bottom;
    size[0] = k->b.rect.w;
    size[1] = k->b.rect.h;
    for (i = 0; i < 2; ++i) {
        double sum = w[i] + w[i + 2];
        if (sum > size[i]) { w[i] *= size[i] / sum; w[i + 2] *= size[i] / sum; }
    }
    outer[0][0] = outer[0][1] = k->b.radii.top_left;
    outer[1][0] = outer[1][1] = k->b.radii.top_right;
    outer[2][0] = outer[2][1] = k->b.radii.bottom_right;
    outer[3][0] = outer[3][1] = k->b.radii.bottom_left;
    for (i = 0; i < 4; ++i) {
        inner[i][0] = outer[i][0] - (i == 1 || i == 2 ? w[2] : w[0]);
        inner[i][1] = outer[i][1] - (i >= 2 ? w[3] : w[1]);
    }
    LNV_REQUIRE(lnv_mat3_invert(m, &inv));
    LNV_CHECK_OK(sf_render(f, k->scale, lnv_color8(0, 0, 0, 0), eb_draw, k));
    sf_read(f);
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            double sum[4] = {0.0, 0.0, 0.0, 0.0};
            const unsigned char *g = sf_at(f, x, y);
            for (j = 0; j < 144; ++j) {
                LnvVec2 p = lnv_mat3_transform_point(inv, lnv_vec2((float)(x + (j % 12 + 0.5) / 12.0), (float)(y + (j / 12 + 0.5) / 12.0)));
                double px = (double)p.x - k->b.rect.x, py = (double)p.y - k->b.rect.y, depth[4], best = 1e30;
                int side = -1;
                if (!eb_inside(px, py, size[0], size[1], outer)) continue;
                if (size[0] - w[0] - w[2] > 1e-6 && size[1] - w[1] - w[3] > 1e-6 && eb_inside(px - w[0], py - w[1], size[0] - w[0] - w[2], size[1] - w[1] - w[3], inner)) continue;
                depth[0] = px;
                depth[1] = py;
                depth[2] = size[0] - px;
                depth[3] = size[1] - py;
                for (s = 0; s < 4; ++s) {
                    if (w[s] > 0.0 && depth[s] / w[s] < best) { best = depth[s] / w[s]; side = s; }
                }
                if (side < 0) continue;
                sum[0] += colors[side]->r * (colors[side]->a / 255.0);
                sum[1] += colors[side]->g * (colors[side]->a / 255.0);
                sum[2] += colors[side]->b * (colors[side]->a / 255.0);
                sum[3] += colors[side]->a;
            }
            area += g[3] / 255.0;
            want_area += sum[3] / 144.0 / 255.0 * k->opacity;
            for (i = 0; i < 4; ++i) {
                double d = fabs(sum[i] / 144.0 * k->opacity - g[i]);
                if (d > 34.0) n++;
                if (d <= max) continue;
                max = d;
                at_x = x;
                at_y = y;
            }
        }
    }
    if (max > tolerance || n > most || fabs(area - want_area) > 0.01 * want_area + 1.0) {
        lnv_test_failf(__FILE__, __LINE__, "%s: up to %.1f at (%d, %d), %d components by more than 34, area %.1f instead of %.1f", what, max, at_x, at_y, n, area, want_area);
    }
}

static void run_edge_border(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRender2DStats st = lnv_render2d_stats_init();
    SfFx f;
    EbCase k;
    int i;
    if (want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(want); return; }
    k = eb_case(4.0f, 9.0f, 14.0f, 2.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    eb_expect(&f, &k, "square corners", 34.0, 0);
    k = eb_case(4.0f, 9.0f, 14.0f, 2.0f, 30.0f, 12.0f, 24.0f, 5.0f);
    eb_expect(&f, &k, "round corners", 50.0, 14);
    k = eb_case(10.0f, 0.0f, 0.0f, 6.0f, 20.0f, 20.0f, 20.0f, 20.0f);
    eb_expect(&f, &k, "two sides", 60.0, 14);
    k = eb_case(0.0f, 7.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    eb_expect(&f, &k, "one side", 2.0, 0);
    k = eb_case(80.0f, 30.0f, 80.0f, 90.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    eb_expect(&f, &k, "nothing left inside", 40.0, 6);
    k = eb_case(4.0f, 9.0f, 14.0f, 5.0f, 30.0f, 12.0f, 24.0f, 5.0f);
    k.opacity = 0.6f;
    k.b.top.a = 120u;
    k.transform = lnv_mat3_mul(lnv_mat3_translate(50.0f, -15.0f), lnv_mat3_mul(lnv_mat3_rotate(0.4f), lnv_mat3_scale(0.9f, 0.8f)));
    eb_expect(&f, &k, "turned", 50.0, 14);
    k = eb_case(1.0f, 1.0f, 1.0f, 1.0f, 40.0f, 40.0f, 40.0f, 40.0f);
    eb_expect(&f, &k, "thin and round", 62.0, 200);
    /* A round corner that reaches over the inner edge of the other side. */
    k = eb_case(30.0f, 12.0f, 60.0f, 9.0f, 0.0f, 8.0f, 0.0f, 70.0f);
    eb_expect(&f, &k, "a corner over the side opposite", 60.0, 30);
    k = eb_case(0.0f, 6.0f, 50.0f, 0.0f, 3.0f, 3.0f, 3.0f, 75.0f);
    eb_expect(&f, &k, "a corner over the side opposite, two sides", 60.0, 30);
    k = eb_case(7.0f, 7.0f, 7.0f, 7.0f, 72.0f, 3.0f, 75.0f, 3.0f);
    k.transform = lnv_mat3_mul(lnv_mat3_translate(50.0f, -15.0f), lnv_mat3_mul(lnv_mat3_rotate(0.4f), lnv_mat3_scale(0.9f, 0.8f)));
    eb_expect(&f, &k, "a leaf, turned", 60.0, 60);
    /* However thin: with snapping it is one pixel. */
    k = eb_case(1.0f, 1.0f, 1.0f, 1.0f, 6.0f, 6.0f, 6.0f, 6.0f);
    k.snap = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), eb_draw, &k));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    k = eb_case(0.3f, 0.01f, 0.49f, 0.7f, 6.0f, 6.0f, 6.0f, 6.0f);
    k.snap = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), eb_draw, &k));
    sf_read(&f);
    sf_expect_same(&f, want, "thinner than a pixel");
    /* Four equal sides are a stroke that lies inside: with snapping, scaled, and with a clip. */
    for (i = 0; i < 4; ++i) {
        k = eb_case(3.0f, 3.0f, 3.0f, 3.0f, i == 1 ? 0.0f : 12.0f, i == 1 ? 0.0f : 12.0f, i == 1 ? 0.0f : 12.0f, i == 1 ? 0.0f : 12.0f);
        k.b.top = k.b.right = k.b.bottom = k.b.left = lnv_color8(20, 60, 240, 150);
        k.snap = i != 3;
        k.scale = i == 2 ? 1.25f : 1.0f;
        k.clip = i == 0;
        k.b.rect.x = 20.3f;
        k.stroke = true;
        LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), eb_draw, &k));
        sf_read(&f);
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        k.stroke = false;
        LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), eb_draw, &k));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.instances, 1u);
        sf_read(&f);
        sf_expect_near(&f, want, i == 0 ? "with a clip" : i == 1 ? "square" : i == 2 ? "scaled" : "between pixels", 1);
    }
    for (i = 0; i < 9; ++i) {
        LnvResult expected = i < 6 ? LNV_ERR_INVALID_ARGUMENT : LNV_OK;
        k = eb_case(3.0f, 4.0f, 5.0f, 6.0f, 9.0f, 9.0f, 9.0f, 9.0f);
        if (i == 0) k.b.size = 12u;
        if (i == 1) k.b.widths.top = -1.0f;
        if (i == 2) k.b.widths.right = NAN;
        if (i == 3) k.b.rect.w = INFINITY;
        if (i == 4) k.b.radii.bottom_left = NAN;
        if (i == 5) k.opacity = 2.0f;
        if (i == 6) memset(&k.b.widths, 0, sizeof(k.b.widths));
        if (i == 7) k.b.rect.w = -4.0f;
        if (i == 8) k.b.radii.top_left = -5.0f;
        LNV_CHECK_EQ_INT(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), eb_draw, &k), expected);
    }
    sf_destroy(&f);
    free(want);
}

#define DEFINE_EDGE_SUITE(name, backend_enum)                                                        \
    static void ef_##name##_fade(void) { run_edge_fade(backend_enum); }                              \
    static void ef_##name##_border(void) { run_edge_border(backend_enum); }                          \
    LNV_TEST_SUITE(render2d_edges_##name) = {                                                        \
        {"render2d." #name ".style_edge_fade", ef_##name##_fade},                                    \
        {"render2d." #name ".style_edge_border", ef_##name##_border},                                \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_edges_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_EDGE_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_EDGE_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_EDGE_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_EDGE_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_EDGE_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
