/*
 * Lunivect Render2D tests - lnv_canvas_draw_mesh_gradient (T6-FX-06, RFC-0029 §5.3).
 * SPDX-License-Identifier: MIT
 *
 * The reference goes the other way round: for each pixel it looks for the place on the surface that is there (Newton's method), and
 * calculates its colour in double precision from the text of the RFC.
 */
#include "styles_fixture.h"

typedef struct MgCase {
    LnvCanvasMeshGradient mesh;
    LnvMat3 transform;
    float opacity;
    bool clip, snap;
} MgCase;

static void mg_draw(LnvCanvas *c, void *user)
{
    const MgCase *k = (const MgCase *)user;
    lnv_canvas_push_snapping(c, k->snap);
    lnv_canvas_push_opacity(c, k->opacity);
    if (k->clip) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(20.0f, 20.0f, 110.0f, 80.0f), lnv_corner_radii(30.0f));
    lnv_canvas_push_transform(c, &k->transform);
    lnv_canvas_draw_mesh_gradient(c, &k->mesh);
    lnv_canvas_pop(c);
    if (k->clip) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* A value of row `i`, which goes on straight beyond both ends. */
static double mg_at(const double *v, int n, int i)
{
    if (i < 0) return 2.0 * v[0] - v[1];
    if (i >= n) return 2.0 * v[n - 1] - v[n - 2];
    return v[i];
}

static double mg_spline(const double *v, int n, double at)
{
    int i = at >= n - 1 ? n - 2 : at < 0.0 ? 0 : (int)at;
    double t = at - i, p0 = mg_at(v, n, i - 1), p1 = v[i], p2 = v[i + 1], p3 = mg_at(v, n, i + 2);
    double m1 = 0.5 * (p2 - p0), m2 = 0.5 * (p3 - p1), t2 = t * t, t3 = t2 * t;
    return (2.0 * t3 - 3.0 * t2 + 1.0) * p1 + (t3 - 2.0 * t2 + t) * m1 + (3.0 * t2 - 2.0 * t3) * p2 + (t3 - t2) * m2;
}

static double mg_slope(double a, double b) { return a * b > 0.0 ? 2.0 * a * b / (a + b) : 0.0; }

static double mg_monotone(const double *v, int n, double at)
{
    int i = at >= n - 1 ? n - 2 : at < 0.0 ? 0 : (int)at;
    double t = at - i, p0 = mg_at(v, n, i - 1), p1 = v[i], p2 = v[i + 1], p3 = mg_at(v, n, i + 2);
    double m1 = mg_slope(p1 - p0, p2 - p1), m2 = mg_slope(p2 - p1, p3 - p2), t2 = t * t, t3 = t2 * t;
    return (2.0 * t3 - 3.0 * t2 + 1.0) * p1 + (t3 - 2.0 * t2 + t) * m1 + (3.0 * t2 - 2.0 * t3) * p2 + (t3 - t2) * m2;
}

static double mg_surface(const LnvCanvasMeshGradient *g, bool color, int part, double u, double v)
{
    double row[LNV_CANVAS_MAX_MESH_SIZE], col[LNV_CANVAS_MAX_MESH_SIZE];
    int x, y, w = (int)g->columns, h = (int)g->rows;
    for (y = 0; y < h; ++y) {
        for (x = 0; x < w; ++x) {
            const LnvVec2 *p = &g->points[y * w + x];
            const LnvColor8 *c = &g->colors[y * w + x];
            if (!color) row[x] = part == 0 ? p->x : p->y;
            else row[x] = part == 3 ? c->a : (part == 0 ? c->r : part == 1 ? c->g : c->b) * (c->a / 255.0);
        }
        col[y] = color ? mg_monotone(row, w, u) : mg_spline(row, w, u);
    }
    return color ? mg_monotone(col, h, v) : mg_spline(col, h, v);
}

/* Where on the surface (0..columns-1, 0..rows-1) is this point? It may be a little outside. False: far away. */
static bool mg_find(const LnvCanvasMeshGradient *g, double x, double y, double *u, double *v)
{
    double best = 1e30, a, b, w = g->columns - 1.0, h = g->rows - 1.0;
    int i, j;
    for (j = 0; j <= 24; ++j) {
        for (i = 0; i <= 24; ++i) {
            double d = hypot(mg_surface(g, false, 0, w * i / 24.0, h * j / 24.0) - x, mg_surface(g, false, 1, w * i / 24.0, h * j / 24.0) - y);
            if (d >= best) continue;
            best = d;
            *u = w * i / 24.0;
            *v = h * j / 24.0;
        }
    }
    if (best > 25.0) return false;
    for (i = 0; i < 30; ++i) {
        const double e = 1e-5;
        double px = mg_surface(g, false, 0, *u, *v), py = mg_surface(g, false, 1, *u, *v);
        double ux = (mg_surface(g, false, 0, *u + e, *v) - px) / e, uy = (mg_surface(g, false, 1, *u + e, *v) - py) / e;
        double vx = (mg_surface(g, false, 0, *u, *v + e) - px) / e, vy = (mg_surface(g, false, 1, *u, *v + e) - py) / e;
        double det = ux * vy - uy * vx;
        if (fabs(det) < 1e-9) return false;
        a = ((x - px) * vy - (y - py) * vx) / det;
        b = ((y - py) * ux - (x - px) * uy) / det;
        *u += a;
        *v += b;
        if (fabs(*u) > 50.0 || fabs(*v) > 50.0) return false;
        if (fabs(a) + fabs(b) < 1e-7) return true;
    }
    return false;
}

static void mg_make(MgCase *k, uint32_t w, uint32_t h, LnvVec2 *points, LnvColor8 *colors, float move, bool translucent, uint32_t seed)
{
    uint32_t x, y;
    memset(k, 0, sizeof(*k));
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w; ++x) {
            float r[6];
            int i;
            for (i = 0; i < 6; ++i) {
                seed = seed * 1664525u + 1013904223u;
                r[i] = (float)(seed >> 16) / 65535.0f;
            }
            points[y * w + x] = lnv_vec2(18.0f + 124.0f * (float)x / (float)(w - 1u) + (r[0] - 0.5f) * move, 14.0f + 92.0f * (float)y / (float)(h - 1u) + (r[1] - 0.5f) * move);
            colors[y * w + x] = lnv_color8((uint8_t)(r[2] * 255.0f), (uint8_t)(r[3] * 255.0f), (uint8_t)(r[4] * 255.0f), translucent ? (uint8_t)(60.0f + r[5] * 195.0f) : 255u);
        }
    }
    k->mesh = lnv_canvas_mesh_gradient_default(lnv_rect(0, 0, 0, 0), w, h, colors);
    k->mesh.points = points;
    k->mesh.flags = LNV_CANVAS_PAINT_NO_DITHER;
    k->transform = lnv_mat3_identity();
    k->opacity = 1.0f;
}

static void run_mesh_surface(LnvGpuBackend backend)
{
    static const uint32_t sizes[5][2] = {{2u, 2u}, {3u, 3u}, {4u, 3u}, {2u, 5u}, {8u, 8u}};
    LnvVec2 points[64];
    LnvColor8 colors[64];
    SfFx f;
    int s, t, x, y, i;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (s = 0; s < 5; ++s) {
        for (t = 0; t < 3; ++t) {
            MgCase k;
            float cell = 110.0f / (float)(sizes[s][0] > sizes[s][1] ? sizes[s][0] : sizes[s][1]);
            int off = 0, missing = 0, outside = 0, max = 0, at_x = 0, at_y = 0, inside = 0;
            mg_make(&k, sizes[s][0], sizes[s][1], points, colors, t == 0 ? 0.0f : 0.6f * cell, t == 2, 77u * (uint32_t)(s + 1));
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), mg_draw, &k));
            sf_read(&f);
            for (y = 0; y < SF_H; y += 2) {
                for (x = 0; x < SF_W; x += 2) {
                    double u = 0.0, v = 0.0, w = sizes[s][0] - 1.0, h = sizes[s][1] - 1.0, m = 0.06;
                    const unsigned char *g = sf_at(&f, x, y);
                    bool found = mg_find(&k.mesh, x + 0.5, y + 0.5, &u, &v);
                    if (!found) continue;
                    if (u > m && v > m && u < w - m && v < h - m) {
                        inside++;
                        if (g[3] == 0) missing++;
                        for (i = 0; i < 4; ++i) {
                            int d = abs((int)g[i] - (int)floor(mg_surface(&k.mesh, true, i, u, v) + 0.5));
                            if (d > 4) off++;
                            if (d > max) { max = d; at_x = x; at_y = y; }
                        }
                    } else if (u < -m || v < -m || u > w + m || v > h + m) {
                        if (g[3] != 0) outside++;
                    }
                }
            }
            if (off > 3 || missing != 0 || outside > 2 || inside < 1200) {
                lnv_test_failf(__FILE__, __LINE__, "size %d, %d: %d components off, up to %d at (%d, %d); %d missing, %d outside, %d inside", s, t,
                               off, max, at_x, at_y, missing, outside, inside);
            }
        }
    }
    sf_destroy(&f);
}

/* The edges: on whole pixels they are sharp, elsewhere the area is right. Cells meet without a gap and without being drawn twice. */
static void run_mesh_edges(LnvGpuBackend backend)
{
    LnvVec2 points[64];
    LnvColor8 colors[64];
    MgCase k;
    SfFx f;
    int x, y, i, n;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 64; ++i) colors[i] = lnv_color8(255, 255, 255, 128);
    for (n = 0; n < 4; ++n) {
        double area = 0.0, want = 100.0 * 80.0;
        int bad = 0;
        memset(&k, 0, sizeof(k));
        k.mesh = lnv_canvas_mesh_gradient_default(lnv_rect(30.0f, 20.0f, 100.0f, 80.0f), 5u, 4u, colors);
        k.transform = lnv_mat3_identity();
        k.snap = n == 3;
        if (n == 3) k.transform = lnv_mat3_translate(0.3f, -0.4f);
        if (n == 1) k.transform = lnv_mat3_translate(0.5f, 0.25f);
        if (n == 2) k.transform = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_mul(lnv_mat3_rotate(0.3f), lnv_mat3_translate(-80.0f, -60.0f)));
        k.opacity = 1.0f;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), mg_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                int a = sf_at(&f, x, y)[3];
                area += a / 128.0;
                if (a > 129) bad++;
                if (n % 3 == 0 && abs(a - (x >= 30 && x < 130 && y >= 20 && y < 100 ? 128 : 0)) > 1) bad++;
                if (n == 2 && hypot(x - 80.0, y - 60.0) < 35.0 && abs(a - 128) > 1) bad++;
            }
        }
        if (bad != 0 || fabs(area - want) > 40.0) lnv_test_failf(__FILE__, __LINE__, "edges %d: %d pixels wrong, area %.1f instead of %.1f", n, bad, area, want);
    }
    /* Points that move make no gaps; every pixel far inside is drawn once. */
    for (n = 0; n < 6; ++n) {
        int bad = 0;
        mg_make(&k, 8u, 8u, points, colors, 9.0f, false, 1000u + (uint32_t)n);
        for (i = 0; i < 64; ++i) colors[i] = lnv_color8(255, 255, 255, 128);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), mg_draw, &k));
        sf_read(&f);
        for (y = 24; y < 96; ++y) {
            for (x = 28; x < 132; ++x) {
                if (abs((int)sf_at(&f, x, y)[3] - 128) > 1) bad++;
            }
        }
        if (bad != 0) lnv_test_failf(__FILE__, __LINE__, "moved points %d: %d pixels drawn twice or not at all", n, bad);
    }
    sf_destroy(&f);
}

/* Colours: at the points exact, in between never a third one, dithered around the right value, with opacity and clip. */
static void run_mesh_colors(LnvGpuBackend backend)
{
    static const LnvColor8 two[9] = {{200, 40, 90, 255}, {200, 40, 90, 255}, {60, 140, 220, 255}, {60, 140, 220, 255}, {200, 40, 90, 255},
                                     {200, 40, 90, 255}, {200, 40, 90, 255}, {60, 140, 220, 255}, {200, 40, 90, 255}};
    MgCase k;
    SfFx f;
    int x, y, i, bad = 0;
    unsigned char *plain = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    if (plain == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(plain); return; }
    memset(&k, 0, sizeof(k));
    /* Its points are in the middle of pixels. */
    k.mesh = lnv_canvas_mesh_gradient_default(lnv_rect(20.5f, 10.5f, 100.0f, 80.0f), 3u, 3u, two);
    k.mesh.flags = LNV_CANVAS_PAINT_NO_DITHER;
    k.transform = lnv_mat3_identity();
    k.opacity = 1.0f;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), mg_draw, &k));
    sf_read(&f);
    memcpy(plain, f.px, (size_t)SF_PITCH * SF_H);
    for (y = 11; y < 90; ++y) {
        for (x = 21; x < 120; ++x) {
            const unsigned char *g = sf_at(&f, x, y);
            if (g[0] > 200 || g[0] < 60 || g[1] < 40 || g[1] > 140 || g[2] < 90 || g[2] > 220 || g[3] != 255) bad++;
        }
    }
    LNV_CHECK_EQ_INT(bad, 0);
    for (i = 0; i < 9; ++i) {
        const unsigned char *g = sf_at(&f, 20 + i % 3 * 50, 10 + i / 3 * 40);
        int cover = (i % 3 == 1 ? 2 : 1) * (i / 3 == 1 ? 2 : 1);   /* on the edge, half of a pixel */
        if (abs(g[0] * 4 - two[i].r * cover) > 12 || abs(g[2] * 4 - two[i].b * cover) > 12) {
            lnv_test_failf(__FILE__, __LINE__, "point %d: %d %d %d %d", i, g[0], g[1], g[2], g[3]);
        }
    }
    k.mesh.flags = 0u;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), mg_draw, &k));
    sf_read(&f);
    LNV_CHECK(memcmp(plain, f.px, (size_t)SF_PITCH * SF_H) != 0);
    sf_expect_near(&f, plain, "dithered", 1);
    k.mesh.flags = LNV_CANVAS_PAINT_NO_DITHER;
    k.opacity = 0.5f;
    k.clip = true;
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), mg_draw, &k));
    sf_read(&f);
    for (i = 0; i < 4; ++i) {
        LNV_CHECK(abs((int)sf_at(&f, 75, 60)[i] * 2 - (int)plain[60 * SF_PITCH + 75 * 4 + i]) <= 3);
        LNV_CHECK_EQ_INT(sf_at(&f, 24, 24)[i], 0);   /* outside of the round corner */
    }
    sf_destroy(&f);
    free(plain);
}

static void mg_draw_some(LnvCanvas *c, void *user)
{
    static const LnvColor8 colors[6] = {{200, 40, 90, 255}, {20, 240, 90, 200}, {60, 140, 220, 255}, {0, 0, 0, 0}, {200, 140, 9, 255}, {20, 40, 90, 255}};
    LnvVec2 points[6];
    LnvCanvasMeshGradient g = lnv_canvas_mesh_gradient_default(lnv_rect(5.0f, 5.0f, 60.0f, 50.0f), 3u, 2u, colors);
    LnvPaint paint = lnv_paint_solid(lnv_color8(0, 90, 30, 100));
    int i;
    (void)user;
    lnv_canvas_draw_mesh_gradient(c, &g);
    lnv_canvas_fill_rect(c, lnv_rect(30.0f, 30.0f, 60.0f, 60.0f), &paint);
    for (i = 0; i < 6; ++i) points[i] = lnv_vec2(60.0f + 40.0f * (float)(i % 3), 50.0f + 50.0f * (float)(i / 3) + 9.0f * (float)(i % 2));
    g.points = points;
    lnv_canvas_draw_mesh_gradient(c, &g);
    lnv_canvas_fill_ellipse(c, lnv_rect(80.0f, 60.0f, 40.0f, 40.0f), &paint);
}

static void run_mesh_errors(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvVec2 points[64];
    LnvColor8 colors[64];
    SfFx f;
    int i;
    if (want == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(want); return; }
    for (i = 0; i < 17; ++i) {
        MgCase k;
        LnvResult expected = LNV_ERR_INVALID_ARGUMENT, got;
        mg_make(&k, 3u, 3u, points, colors, 0.0f, false, 5u);
        switch (i) {
        case 0: k.mesh.size = 8u; break;
        case 1: k.mesh.colors = NULL; break;
        case 2: k.mesh.columns = 1u; break;
        case 3: k.mesh.rows = 9u; break;
        case 4: k.mesh.columns = 0xFFFFFFFFu; break;
        case 5: k.mesh.flags = 2u; break;
        case 6: points[4].x = NAN; break;
        case 7: k.mesh.rect.h = INFINITY; break;
        case 8: points[4].x = 3e38f; expected = LNV_OK; break;
        case 9: points[4] = points[0]; points[5] = points[0]; expected = LNV_OK; break;   /* folded */
        case 10: k.mesh.points = NULL; expected = LNV_OK; break;                       /* an empty rectangle */
        case 11: k.transform = lnv_mat3_scale(0.0f, 0.0f); expected = LNV_OK; break;
        case 12: k.transform = lnv_mat3_scale(1e20f, 1e20f); expected = LNV_OK; break;
        case 13: k.opacity = 0.0f; expected = LNV_OK; break;
        case 14: memset(points, 0, sizeof(points)); expected = LNV_OK; break;
        case 15: k.mesh.points = NULL; k.mesh.rect = lnv_rect(0.0f, 0.0f, -5.0f, 5.0f); expected = LNV_OK; break;
        default: k.transform = lnv_mat3_scale(5000.0f, 5000.0f); expected = LNV_OK; break;
        }
        got = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), mg_draw, &k);
        if (got != expected) lnv_test_failf(__FILE__, __LINE__, "case %d: %d instead of %d", i, (int)got, (int)expected);
    }
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), mg_draw_some, NULL));
    sf_read(&f);
    memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
    for (i = 0; i < 60; i += sf_failure_step(backend, 7)) {
        LnvResult r;
        bool whole;
        lnv_render2d_destroy(f.r2d);
        f.r2d = NULL;
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), mg_draw_some, NULL);
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        whole = sf_whole(&f, r);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), mg_draw_some, NULL));
        sf_read(&f);
        sf_expect_same(&f, want, "after allocation");
        if (whole) break;
    }
    LNV_CHECK(i > 3 && i < 60);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), mg_draw_some, NULL));
    sf_read(&f);
    sf_expect_same(&f, want, "after the loss of the device");
    sf_destroy(&f);
    free(want);
}

#define DEFINE_MESH_SUITE(name, backend_enum)                                                        \
    static void mg_##name##_surface(void) { run_mesh_surface(backend_enum); }                        \
    static void mg_##name##_edges(void) { run_mesh_edges(backend_enum); }                            \
    static void mg_##name##_colors(void) { run_mesh_colors(backend_enum); }                          \
    static void mg_##name##_errors(void) { run_mesh_errors(backend_enum); }                          \
    LNV_TEST_SUITE(render2d_mesh_##name) = {                                                         \
        {"render2d." #name ".style_mesh_surface", mg_##name##_surface},                              \
        {"render2d." #name ".style_mesh_edges", mg_##name##_edges},                                  \
        {"render2d." #name ".style_mesh_colors", mg_##name##_colors},                                \
        {"render2d." #name ".style_mesh_errors", mg_##name##_errors},                                \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_mesh_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_MESH_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_MESH_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_MESH_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_MESH_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_MESH_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
