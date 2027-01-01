/*
 * Lunivect Render2D tests - lnv_canvas_fill_shape: patterns, gradients with a transform, dithering (T6-FX-06, RFC-0029 §5.3).
 * SPDX-License-Identifier: MIT
 *
 * The colours are calculated here again, in double precision and in the plain way, from the text of the RFC and not from the shader.
 */
#include "styles_fixture.h"

#define PF_PI 3.14159265358979323846
#define PF_IW 5
#define PF_IH 4

typedef struct PfColor {
    double c[4];               /* premultiplied, 0..255 */
} PfColor;

static PfColor pf_premul(LnvColor8 col)
{
    PfColor o;
    o.c[3] = col.a;
    o.c[0] = col.r * (col.a / 255.0);
    o.c[1] = col.g * (col.a / 255.0);
    o.c[2] = col.b * (col.a / 255.0);
    return o;
}

static PfColor pf_mix(PfColor a, PfColor b, double t)
{
    int i;
    for (i = 0; i < 4; ++i) a.c[i] += (b.c[i] - a.c[i]) * t;
    return a;
}

typedef struct PfCase {
    LnvCanvasShape shape;
    LnvCanvasPaint paint;
    LnvMat3 transform;
    float opacity;
    float scale;
    bool snapping;
    bool clip;
    bool old;                  /* with the functions for LnvPaint */
    double off_x, off_y;       /* pixels of the image, added to where pf_pattern looks */
} PfCase;

static PfCase pf_case(LnvCanvasShape shape, LnvCanvasPaint paint)
{
    PfCase k;
    memset(&k, 0, sizeof(k));
    k.shape = shape;
    k.paint = paint;
    k.transform = lnv_mat3_identity();
    k.opacity = 1.0f;
    k.scale = 1.0f;
    return k;
}

static void pf_draw(LnvCanvas *c, void *user)
{
    const PfCase *k = (const PfCase *)user;
    const LnvCanvasShape *s = &k->shape;
    lnv_canvas_push_snapping(c, k->snapping);
    lnv_canvas_push_opacity(c, k->opacity);
    if (k->clip) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(30.0f, 25.0f, 90.0f, 70.0f), lnv_corner_radii(20.0f));
    lnv_canvas_push_transform(c, &k->transform);
    if (!k->old) lnv_canvas_fill_shape(c, s, &k->paint);
    else if (s->kind == LNV_CANVAS_SHAPE_RECT) lnv_canvas_fill_rect(c, s->rect, &k->paint.paint);
    else if (s->kind == LNV_CANVAS_SHAPE_ROUNDED_RECT) lnv_canvas_fill_rounded_rect(c, s->rect, s->radii, &k->paint.paint);
    else if (s->kind == LNV_CANVAS_SHAPE_ELLIPSE) lnv_canvas_fill_ellipse(c, s->rect, &k->paint.paint);
    else lnv_canvas_fill_path(c, s->path, s->fill_rule, &k->paint.paint);
    lnv_canvas_pop(c);
    if (k->clip) lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static LnvCanvasShape pf_all(void) { return lnv_canvas_shape_rect(lnv_rect(-2000.0f, -2000.0f, 4000.0f, 4000.0f)); }

/* The point of the paint that is at the middle of a pixel. */
static LnvVec2 pf_point(const PfCase *k, int x, int y)
{
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_scale(k->scale, k->scale), lnv_mat3_mul(k->transform, k->paint.transform)), inv = m;
    if (!lnv_mat3_invert(m, &inv)) lnv_test_failf(__FILE__, __LINE__, "no inverse");
    return lnv_mat3_transform_point(inv, lnv_vec2((float)x + 0.5f, (float)y + 0.5f));
}

typedef PfColor (*PfRef)(const PfCase *k, LnvVec2 p);

/* The components of a pixel that are not as `ref` has them. */
static int pf_count_off(const SfFx *f, const PfCase *k, PfRef ref, int x, int y, int tolerance, int *out_max)
{
    PfColor want = ref(k, pf_point(k, x, y));
    int i, n = 0;
    *out_max = 0;
    for (i = 0; i < 4; ++i) {
        int d = abs((int)sf_at(f, x, y)[i] - (int)floor(want.c[i] * (double)k->opacity + 0.5));
        if (d > tolerance) n++;
        if (d > *out_max) *out_max = d;
    }
    return n;
}

/* Whether the pixel is that of the image right beside: the point is so near to the edge between the two that the rounding of a float
 * decides. */
static bool pf_on_the_edge(const SfFx *f, const PfCase *k, PfRef ref, int x, int y, int tolerance)
{
    PfCase beside = *k;
    int i, max;
    if (k->paint.paint.kind != LNV_PAINT_PATTERN || k->paint.sampling != LNV_CANVAS_SAMPLING_NEAREST) return false;
    for (i = 0; i < 9; ++i) {
        beside.off_x = 1e-4 * (double)(i % 3 - 1);
        beside.off_y = 1e-4 * (double)(i / 3 - 1);
        if (pf_count_off(f, &beside, ref, x, y, tolerance, &max) == 0) return true;
    }
    return false;
}

/* Every pixel against `ref`, over black without alpha. `jumps`: so many components may lie on the other side of a jump. */
static void pf_expect(SfFx *f, PfCase *k, PfRef ref, const char *what, int tolerance, int jumps)
{
    int x, y, n = 0, max = 0, at_x = 0, at_y = 0;
    LnvResult r = sf_render(f, k->scale, lnv_color8(0, 0, 0, 0), pf_draw, k);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "%s: %d %s", what, (int)r, lnv_context_last_error(f->ctx));
        return;
    }
    sf_read(f);
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W; ++x) {
            int d, off = pf_count_off(f, k, ref, x, y, tolerance, &d);
            if (off != 0 && pf_on_the_edge(f, k, ref, x, y, tolerance)) continue;
            n += off;
            if (d <= max) continue;
            max = d;
            at_x = x;
            at_y = y;
        }
    }
    if (n > jumps) {
        const unsigned char *g = sf_at(f, at_x, at_y);
        PfColor w = ref(k, pf_point(k, at_x, at_y));
        lnv_test_failf(__FILE__, __LINE__, "%s: %d components off, up to %d at (%d, %d): %d %d %d %d instead of %.1f %.1f %.1f %.1f", what, n,
                       max, at_x, at_y, g[0], g[1], g[2], g[3], w.c[0], w.c[1], w.c[2], w.c[3]);
    }
}

/* ---- Gradients ------------------------------------------------------------------------------------- */

static PfColor pf_gradient(const PfCase *k, LnvVec2 p)
{
    const LnvPaint *g = &k->paint.paint;
    double dx = (double)p.x - g->p0.x, dy = (double)p.y - g->p0.y, t = 0.0;
    uint32_t i;
    if (g->kind == LNV_PAINT_LINEAR_GRADIENT) {
        double ax = (double)g->p1.x - g->p0.x, ay = (double)g->p1.y - g->p0.y;
        t = (dx * ax + dy * ay) / (ax * ax + ay * ay);
    } else if (g->kind == LNV_PAINT_RADIAL_GRADIENT) {
        t = hypot(dx, dy) / g->radius;
    } else if (g->kind == LNV_PAINT_DIAMOND_GRADIENT) {
        double c = cos(-(double)g->angle), s = sin(-(double)g->angle);
        t = (fabs(c * dx - s * dy) + fabs(s * dx + c * dy)) / g->radius;
    } else {
        t = (atan2(dy, dx) - (double)g->angle) / (2.0 * PF_PI);
        t -= floor(t);
    }
    if (g->kind != LNV_PAINT_CONIC_GRADIENT) {
        if (g->spread == LNV_GRADIENT_REPEAT) t -= floor(t);
        else if (g->spread == LNV_GRADIENT_REFLECT) { t = fabs(fmod(t, 2.0)); t = t > 1.0 ? 2.0 - t : t; }
    }
    if (t <= (double)g->stops[0].offset) return pf_premul(g->stops[0].color);
    for (i = 1u; i < g->stop_count; ++i) {
        double a = g->stops[i - 1u].offset, b = g->stops[i].offset;
        if (t < b) return pf_mix(pf_premul(g->stops[i - 1u].color), pf_premul(g->stops[i].color), (t - a) / (b - a));
    }
    return pf_premul(g->stops[g->stop_count - 1u].color);
}

static const LnvGradientStop pf_stops[4] = {{0.0f, {250, 20, 40, 255}}, {0.35f, {30, 200, 90, 90}}, {0.7f, {10, 60, 240, 255}}, {1.0f, {240, 230, 20, 180}}};

static LnvCanvasPaint pf_paint(LnvPaintKind kind, uint32_t spread)
{
    LnvCanvasPaint p = lnv_canvas_paint_from(lnv_paint_solid(lnv_color8(255, 255, 255, 255)));
    p.flags = LNV_CANVAS_PAINT_NO_DITHER;
    p.paint.kind = kind;
    p.paint.p0 = lnv_vec2(61.0f, 47.0f);
    p.paint.p1 = lnv_vec2(110.0f, 73.0f);
    p.paint.radius = 40.0f;
    p.paint.angle = 0.6f;
    p.paint.stops = pf_stops;
    p.paint.stop_count = 4u;
    p.paint.spread = spread;
    return p;
}

static void run_fill_gradients(LnvGpuBackend backend)
{
    static const LnvPaintKind kinds[4] = {LNV_PAINT_LINEAR_GRADIENT, LNV_PAINT_RADIAL_GRADIENT, LNV_PAINT_DIAMOND_GRADIENT, LNV_PAINT_CONIC_GRADIENT};
    static const char *const names[4] = {"linear", "radial", "diamond", "conic"};
    SfFx f;
    int kind, spread, m;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (kind = 0; kind < 4; ++kind) {
        for (spread = 0; spread < 3; ++spread) {
            for (m = 0; m < 4; ++m) {
                char what[64];
                PfCase k = pf_case(pf_all(), pf_paint(kinds[kind], (uint32_t)spread));
                if (m == 1) k.paint.transform = lnv_mat3_mul(lnv_mat3_translate(7.0f, -9.0f), lnv_mat3_scale(1.3f, 0.6f));
                if (m == 2) k.paint.transform = lnv_mat3_rotate(0.4f);
                if (m == 3) {
                    k.paint.transform = lnv_mat3_scale(0.7f, 1.2f);
                    k.transform = lnv_mat3_rotate(-0.2f);
                    k.scale = 1.5f;
                    k.opacity = 0.6f;
                }
                snprintf(what, sizeof(what), "%s, spread %d, matrix %d", names[kind], spread, m);
                pf_expect(&f, &k, pf_gradient, what, 2, kinds[kind] == LNV_PAINT_CONIC_GRADIENT || spread == 1 ? 8 : 0);
            }
        }
    }
    sf_destroy(&f);
}

/* Dithering hides steps: the mean of a small area is the true colour, though every pixel has one of the two next to it. */
/* A target with floats has steps that nobody sees: no noise is added there, so that the columns of a horizontal gradient are even. */
static void pf_expect_no_dither(SfFx *f)
{
    static const LnvGradientStop stops[2] = {{0.0f, {20, 24, 30, 255}}, {1.0f, {26, 30, 34, 255}}};
    const uint32_t need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    const int width = (int)(SF_PITCH / 8u);   /* as much of a row as fits */
    LnvGpuTexture before = f->rt, wide;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvGpuTextureDesc td;
    PfCase k = pf_case(pf_all(), pf_paint(LNV_PAINT_LINEAR_GRADIENT, 0u));
    int x, y, uneven = 0, steps = 0;
    if ((lnv_gpu_device_format_features(f->dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & need) != need) {
        printf("  SKIP: this device cannot blend into RGBA16_FLOAT\n");
        return;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = SF_W;
    td.height = SF_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f->dev, &td, NULL, &wide) == LNV_OK);
    k.paint.paint.p0 = lnv_vec2(0.0f, 0.0f);
    k.paint.paint.p1 = lnv_vec2((float)SF_W, 0.0f);
    k.paint.paint.stops = stops;
    k.paint.paint.stop_count = 2u;
    k.paint.flags = 0u;
    f->rt = wide;
    LNV_CHECK_OK(sf_render(f, 1.0f, lnv_color8(0, 0, 0, 0), pf_draw, &k));
    f->rt = before;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = (uint32_t)width;
    reg.height = SF_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, wide, &reg, f->rb, 0u, SF_PITCH);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)SF_PITCH * SF_H));
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < width; ++x) {
            uint16_t top, here, left;
            memcpy(&top, f->px + (size_t)x * 8u, 2u);
            memcpy(&here, f->px + (size_t)y * SF_PITCH + (size_t)x * 8u, 2u);
            memcpy(&left, f->px + (size_t)(x > 0 ? x - 1 : 0) * 8u, 2u);
            uneven += abs((int)here - (int)top) > 1;
            steps += y == 0 && here != left;
        }
    }
    if (uneven != 0 || steps < width / 2) lnv_test_failf(__FILE__, __LINE__, "a float target: %d pixels are not as their column, %d steps", uneven, steps);
    lnv_gpu_texture_destroy(f->dev, wide);
}

static void run_fill_dither(LnvGpuBackend backend)
{
    static const LnvGradientStop stops[2] = {{0.0f, {20, 24, 30, 255}}, {1.0f, {26, 30, 34, 255}}};
    static const LnvGradientStop same[2] = {{0.0f, {77, 88, 99, 255}}, {1.0f, {77, 88, 99, 255}}};
    SfFx f;
    int pass, x, y, i, j;
    unsigned char *first = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    if (first == NULL || !sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) { free(first); return; }
    for (pass = 0; pass < 2; ++pass) {
        PfCase k = pf_case(pf_all(), pf_paint(LNV_PAINT_LINEAR_GRADIENT, 0u));
        double worst = 0.0;
        int off = 0;
        k.paint.flags = pass == 0 ? 0u : LNV_CANVAS_PAINT_NO_DITHER;
        k.paint.paint.p0 = lnv_vec2(0.0f, 0.0f);
        k.paint.paint.p1 = lnv_vec2((float)SF_W, 0.0f);
        k.paint.paint.stops = stops;
        k.paint.paint.stop_count = 2u;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), pf_draw, &k));
        sf_read(&f);
        memcpy(first, f.px, (size_t)SF_PITCH * SF_H);
        for (y = 0; y + 8 <= SF_H; y += 8) {
            for (x = 0; x + 8 <= SF_W; x += 8) {
                double sum = 0.0, want = 0.0;
                for (j = 0; j < 8; ++j) {
                    for (i = 0; i < 8; ++i) {
                        const unsigned char *g = sf_at(&f, x + i, y + j);
                        double w = 20.0 + 6.0 * (x + i + 0.5) / SF_W;
                        sum += g[0];
                        want += w;
                        if (fabs(g[0] - w) > 1.01 || g[3] != 255) off++;
                    }
                }
                if (fabs(sum - want) / 64.0 > worst) worst = fabs(sum - want) / 64.0;
            }
        }
        if (off != 0 || (pass == 0 ? worst > 0.15 : worst < 0.3)) {
            lnv_test_failf(__FILE__, __LINE__, "%s: %d pixels off, a mean by %.3f", pass == 0 ? "dithered" : "not dithered", off, worst);
        }
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), pf_draw, &k));   /* nothing moves from frame to frame */
        sf_read(&f);
        sf_expect_same(&f, first, "a second frame");
        k.paint.flags = 0u;
        k.paint.paint.stops = same;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), pf_draw, &k));
        sf_read(&f);
        for (y = 0; y < SF_H; ++y) {
            for (x = 0; x < SF_W; ++x) {
                const unsigned char *g = sf_at(&f, x, y);
                if (g[0] != 77 || g[1] != 88 || g[2] != 99 || g[3] != 255) {
                    lnv_test_failf(__FILE__, __LINE__, "one colour: %d %d %d %d at (%d, %d)", g[0], g[1], g[2], g[3], x, y);
                    x = SF_W;
                    y = SF_H;
                }
            }
        }
    }
    pf_expect_no_dither(&f);
    sf_destroy(&f);
    free(first);
}

/* ---- Patterns --------------------------------------------------------------------------------------- */

static LnvColor8 pf_image[PF_IH][PF_IW];

static void pf_make_image(void)
{
    uint32_t seed = 12345u;
    int x, y, i;
    for (y = 0; y < PF_IH; ++y) {
        for (x = 0; x < PF_IW; ++x) {
            uint8_t v[4];
            for (i = 0; i < 4; ++i) {
                seed = seed * 1664525u + 1013904223u;
                v[i] = (uint8_t)(seed >> 24);
            }
            pf_image[y][x] = lnv_color8(v[0], v[1], v[2], (x + y) % 3 == 0 ? 255 : v[3]);
        }
    }
}

static int pf_wrap(long i, int n, LnvFilterTileMode mode)
{
    long m;
    if (mode == LNV_FILTER_TILE_DECAL) return i < 0 || i >= n ? -1 : (int)i;
    if (mode == LNV_FILTER_TILE_CLAMP) return i < 0 ? 0 : i >= n ? n - 1 : (int)i;
    if (mode == LNV_FILTER_TILE_REPEAT) {
        m = i % n;
        return (int)(m < 0 ? m + n : m);
    }
    m = i % (2 * n);
    if (m < 0) m += 2 * n;
    return (int)(m < n ? m : 2 * n - 1 - m);
}

static PfColor pf_pixel(const PfCase *k, long x, long y)
{
    PfColor none = {{0.0, 0.0, 0.0, 0.0}};
    int ix = pf_wrap(x, PF_IW, k->paint.tile_x), iy = pf_wrap(y, PF_IH, k->paint.tile_y);
    return ix < 0 || iy < 0 ? none : pf_premul(pf_image[iy][ix]);
}

static PfColor pf_pattern(const PfCase *k, LnvVec2 p)
{
    LnvRect t = k->paint.tile;
    double w = t.w > 0.0f && t.h > 0.0f ? t.w : PF_IW, h = t.w > 0.0f && t.h > 0.0f ? t.h : PF_IH;
    double x = ((double)p.x - t.x) * PF_IW / w + k->off_x, y = ((double)p.y - t.y) * PF_IH / h + k->off_y;
    PfColor o, tint = pf_premul(k->paint.paint.color);
    int i;
    if (k->paint.sampling == LNV_CANVAS_SAMPLING_NEAREST) {
        o = pf_pixel(k, (long)floor(x), (long)floor(y));
    } else {
        double fx = floor(x - 0.5), fy = floor(y - 0.5), tx = x - 0.5 - fx, ty = y - 0.5 - fy;
        o = pf_mix(pf_mix(pf_pixel(k, (long)fx, (long)fy), pf_pixel(k, (long)fx + 1, (long)fy), tx),
                   pf_mix(pf_pixel(k, (long)fx, (long)fy + 1), pf_pixel(k, (long)fx + 1, (long)fy + 1), tx), ty);
    }
    for (i = 0; i < 4; ++i) o.c[i] *= tint.c[i] / 255.0;
    return o;
}

static LnvRender2DImage pf_upload(SfFx *f, uint32_t flags)
{
    LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
    LnvRender2DImage image;
    image.id = 0u;
    d.width = PF_IW;
    d.height = PF_IH;
    d.pixels = pf_image;
    d.flags = flags;
    LNV_CHECK_OK(lnv_render2d_image_create(f->r2d, &d, &image));
    return image;
}

static void run_fill_patterns(LnvGpuBackend backend)
{
    SfFx f;
    int own, tx, ty, near_, m;
    pf_make_image();
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (own = 0; own < 2; ++own) {
        LnvRender2DImage image = pf_upload(&f, own ? LNV_RENDER2D_IMAGE_DEDICATED : 0u);
        for (tx = 0; tx < 4; ++tx) {
            for (ty = 0; ty < 4; ++ty) {
                if (tx != ty && (tx + ty) % 3 != 1) continue;
                for (near_ = 0; near_ < 2; ++near_) {
                    for (m = 0; m < 3; ++m) {
                        char what[80];
                        PfCase k = pf_case(pf_all(), lnv_canvas_paint_pattern(image));
                        k.paint.tile_x = (LnvFilterTileMode)tx;
                        k.paint.tile_y = (LnvFilterTileMode)ty;
                        k.paint.sampling = near_ ? LNV_CANVAS_SAMPLING_NEAREST : LNV_CANVAS_SAMPLING_LINEAR;
                        /* Not where two pixels of the image meet exactly on the middle of a pixel. */
                        k.paint.tile = lnv_rect(40.27f, 30.13f, 47.0f, 31.0f);
                        if (m == 1) k.paint.tile = lnv_rect(3.27f, 2.13f, 0.0f, 0.0f);
                        if (m == 2) {
                            k.paint.transform = lnv_mat3_mul(lnv_mat3_rotate(0.31f), lnv_mat3_scale(0.8f, 1.1f));
                            k.paint.paint.color = lnv_color8(200, 90, 255, 170);
                            k.scale = 1.25f;
                            k.opacity = 0.7f;
                        }
                        snprintf(what, sizeof(what), "%s, tile %d/%d, %s, matrix %d", own ? "own texture" : "atlas", tx, ty,
                                 near_ ? "nearest" : "linear", m);
                        pf_expect(&f, &k, pf_pattern, what, 2, 0);
                    }
                }
            }
        }
        lnv_render2d_image_destroy(f.r2d, image);
    }
    sf_destroy(&f);
}

typedef struct PfTiles {
    LnvRender2DImage image;
    int n;
    LnvFilterTileMode mode;
} PfTiles;

static void pf_draw_tiles(LnvCanvas *c, void *user)
{
    const PfTiles *t = (const PfTiles *)user;
    LnvCanvasPaint paint = lnv_canvas_paint_pattern(t->image);
    LnvCanvasShape row = lnv_canvas_shape_rect(lnv_rect(0.0f, 0.0f, (float)SF_W, 4.0f));
    int y;
    paint.tile_x = t->mode;
    paint.sampling = LNV_CANVAS_SAMPLING_NEAREST;
    for (y = 0; y < SF_H / 4; ++y) {   /* each row begins one row further along the pattern: together they are 4800 pixels */
        row.rect.y = 4.0f * (float)y;
        paint.tile = lnv_rect(-(float)SF_W * (float)y, 0.0f, (float)t->n, 4.0f);
        lnv_canvas_fill_shape(c, &row, &paint);
    }
}

/* Images of all sizes, one to one: not one column is missing where the next image begins. GPUs divide with an error: on an NVIDIA
 * RTX 4070 (D3D11, D3D12, Vulkan, OpenGL) 148 / 148 is less than 1. WARP and lavapipe divide exactly. */
static void run_fill_tiles(LnvGpuBackend backend)
{
    LnvColor8 pixels[128];
    PfTiles t;
    SfFx f;
    int i, x, y, bad = 0;
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 128; ++i) pixels[i] = lnv_color8((uint8_t)(2 * i), (uint8_t)(255 - i), 7, 255);
    for (t.n = 1; t.n <= 128; ++t.n) {
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        d.width = (uint32_t)t.n;
        d.height = 1u;
        d.pixels = pixels;
        LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &d, &t.image) == LNV_OK);
        for (t.mode = LNV_FILTER_TILE_MIRROR; t.mode <= LNV_FILTER_TILE_REPEAT; ++t.mode) {
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(0, 0, 0, 0), pf_draw_tiles, &t));
            sf_read(&f);
            for (y = 0; y < SF_H / 4; ++y) {
                for (x = 0; x < SF_W; ++x) {
                    const LnvColor8 *want = &pixels[pf_wrap((long)y * SF_W + x, t.n, t.mode)];
                    const unsigned char *g = sf_at(&f, x, 4 * y + 1);
                    if (abs(g[0] - want->r) <= 1 && abs(g[1] - want->g) <= 1 && g[3] == 255) continue;
                    if (bad++ == 0) lnv_test_failf(__FILE__, __LINE__, "%d pixels wide, mode %u: column %d is %d %d %d %d", t.n, (unsigned)t.mode, y * SF_W + x, g[0], g[1], g[2], g[3]);
                }
            }
        }
        lnv_render2d_image_destroy(f.r2d, t.image);
    }
    LNV_CHECK_EQ_INT(bad, 0);
    sf_destroy(&f);
}

/* ---- Shapes ----------------------------------------------------------------------------------------- */

static LnvCanvasShape pf_shape(int i)
{
    static const LnvPathVerb verbs[5] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pts[6] = {{12.0f, 60.0f}, {40.0f, -10.0f}, {60.0f, 150.0f}, {130.0f, 60.0f}, {30.0f, 100.0f}, {100.0f, 14.0f}};
    static LnvPathData path;
    LnvCanvasShape s;
    LnvCornerRadii radii;
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 5u;
    path.points = pts;
    path.point_count = 6u;
    radii.top_left = 5.0f;
    radii.top_right = 0.0f;
    radii.bottom_right = 24.0f;
    radii.bottom_left = 40.0f;
    switch (i) {
    case 0: return lnv_canvas_shape_rect(lnv_rect(20.4f, 15.3f, 100.0f, 80.0f));
    case 1: return lnv_canvas_shape_rounded_rect(lnv_rect(20.4f, 15.3f, 100.0f, 80.0f), radii);
    case 2: return lnv_canvas_shape_ellipse(lnv_rect(20.0f, 15.0f, 110.0f, 80.0f));
    default:
        s = lnv_canvas_shape_path(&path);
        s.fill_rule = i == 3 ? LNV_FILL_NONZERO : LNV_FILL_EVEN_ODD;
        return s;
    }
}

/* Whatever the paint, the edges of a shape are those of the functions for LnvPaint; and where they know the paint, all is the same. */
static void run_fill_shapes(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    const uint32_t blue = 0xFFE08040u;
    SfFx f;
    int i, m, x, y, c;
    LNV_REQUIRE(want != NULL);
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
        LnvRender2DImage one;
        one.id = 0u;
        d.width = d.height = 1u;
        d.pixels = &blue;
        LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &one));
        for (i = 0; i < 5; ++i) {
            for (m = 0; m < 4; ++m) {
                PfCase k = pf_case(pf_shape(i), lnv_canvas_paint_solid(lnv_color8(0x40, 0x80, 0xE0, 0xFF)));
                char what[48];
                int off = 0;
                k.snapping = m == 1;
                k.scale = m == 1 ? 1.5f : 1.0f;
                k.clip = m == 2;
                k.opacity = m == 2 ? 0.5f : 1.0f;
                if (m == 3) k.transform = lnv_mat3_mul(lnv_mat3_translate(40.0f, -10.0f), lnv_mat3_mul(lnv_mat3_rotate(0.3f), lnv_mat3_scale(0.8f, 1.1f)));
                snprintf(what, sizeof(what), "shape %d, matrix %d", i, m);
                k.old = true;
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), pf_draw, &k));
                sf_read(&f);
                memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
                k.old = false;
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), pf_draw, &k));
                sf_read(&f);
                sf_expect_same(&f, want, what);
                k.paint = lnv_canvas_paint_pattern(one);
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), pf_draw, &k));
                sf_read(&f);
                for (y = 0; y < SF_H; ++y) {
                    for (x = 0; x < SF_W; ++x) {
                        for (c = 0; c < 4; ++c) {
                            if (abs((int)sf_at(&f, x, y)[c] - (int)want[(size_t)y * SF_PITCH + (size_t)x * 4u + (size_t)c]) > 1) off++;
                        }
                    }
                }
                if (off != 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d components of the pattern off", what, off);
                k.paint = pf_paint(LNV_PAINT_LINEAR_GRADIENT, 1u);
                k.old = true;
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), pf_draw, &k));
                sf_read(&f);
                memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
                k.old = false;
                LNV_CHECK_OK(sf_render(&f, k.scale, lnv_color8(255, 255, 255, 255), pf_draw, &k));
                sf_read(&f);
                sf_expect_same(&f, want, what);
            }
        }
        sf_destroy(&f);
    }
    free(want);
}

/* ---- Many of them, errors, memory ------------------------------------------------------------------- */

typedef struct PfMany {
    int count, styles;
    LnvRender2DImage image;
    bool mixed;
} PfMany;

static void pf_draw_many(LnvCanvas *c, void *user)
{
    const PfMany *m = (const PfMany *)user;
    int i;
    for (i = 0; i < m->count; ++i) {
        LnvCanvasShape s = lnv_canvas_shape_rect(lnv_rect((float)(i % 16) * 10.0f, (float)(i / 16 % 12) * 10.0f, 10.0f, 10.0f));
        LnvCanvasPaint p = pf_paint(LNV_PAINT_DIAMOND_GRADIENT, 2u);
        LnvPaint plain = lnv_paint_solid(lnv_color8((uint8_t)i, 100, 20, 255));
        p.paint.radius = 40.0f + (float)(i % m->styles);
        if (m->mixed && i % 5 == 1) p = lnv_canvas_paint_pattern(m->image);
        if (m->mixed && i % 40 == 2) s = pf_shape(3);   /* it crosses itself: a rectangle for every run of pixels */
        if (m->mixed && i % 5 == 3) lnv_canvas_fill_rect(c, s.rect, &plain);
        else lnv_canvas_fill_shape(c, &s, &p);
    }
}

static void run_fill_many(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRender2DStats st = lnv_render2d_stats_init();
    PfMany m;
    SfFx f;
    int i;
    memset(&m, 0, sizeof(m));
    LNV_REQUIRE(want != NULL);
    pf_make_image();
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        m.image = pf_upload(&f, LNV_RENDER2D_IMAGE_DEDICATED);
        m.count = 192;
        m.styles = 1;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_many, &m));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.batches, 1u);
        /* More styles than a table holds. A shape alone looks as it does among the others. */
        m.styles = 192;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_many, &m));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK(st.batches >= 3u && st.batches <= 8u);
        sf_read(&f);
        for (i = 0; i < 192; i += 7) {
            PfCase k = pf_case(lnv_canvas_shape_rect(lnv_rect((float)(i % 16) * 10.0f, (float)(i / 16) * 10.0f, 10.0f, 10.0f)),
                               pf_paint(LNV_PAINT_DIAMOND_GRADIENT, 2u));
            int x = i % 16 * 10 + 5, y = i / 16 * 10 + 5, c;
            PfColor w;
            k.paint.paint.radius = 40.0f + (float)i;
            w = pf_gradient(&k, lnv_vec2((float)x + 0.5f, (float)y + 0.5f));
            for (c = 0; c < 3; ++c) {
                double over = w.c[c] + 255.0 - w.c[3];
                if (fabs(over - sf_at(&f, x, y)[c]) > 2.5) lnv_test_failf(__FILE__, __LINE__, "style %d: %d instead of %.1f", i, sf_at(&f, x, y)[c], over);
            }
        }
        /* Everything mixed is drawn in its order: twice the same, and after the loss of the device, too. */
        m.mixed = true;
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_many, &m));
        sf_read(&f);
        memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
        for (i = 0; i < 100; i += sf_failure_step(backend, 9)) {
            LnvResult r;
            bool whole;
            lnv_render2d_destroy(f.r2d);
            f.r2d = NULL;
            LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
            m.image = pf_upload(&f, LNV_RENDER2D_IMAGE_DEDICATED);
            lnv_tracking_allocator_fail_after(&f.tracker, i);
            r = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_many, &m);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            whole = sf_whole(&f, r);
            if (r != LNV_OK && r != LNV_ERR_OUT_OF_MEMORY) lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d %s", i, (int)r, lnv_context_last_error(f.ctx));
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_many, &m));
            sf_read(&f);
            sf_expect_same(&f, want, "after allocation");
            if (whole) break;
        }
        LNV_CHECK(i > 3 && i < 100);
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_OK(lnv_render2d_image_update(f.r2d, m.image, 0u, 0u, PF_IW, PF_IH, pf_image, 0u));   /* the application's part */
        LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_many, &m));
        sf_read(&f);
        sf_expect_same(&f, want, "after the loss of the device");
        sf_destroy(&f);
    }
    free(want);
}

typedef struct PfKept {
    LnvRender2DImage big, little;
} PfKept;

static void pf_draw_kept(LnvCanvas *c, void *user)
{
    const PfKept *k = (const PfKept *)user;
    lnv_canvas_draw_image(c, k->big, NULL, lnv_rect(0.0f, 0.0f, 40.0f, 40.0f), lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    lnv_canvas_draw_image(c, k->little, NULL, lnv_rect(40.0f, 0.0f, 40.0f, 40.0f), lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
}

/* KI-2249: a frame there was no memory for keeps the pictures that wait to be sent. */
static void run_fill_upload_kept(LnvGpuBackend backend)
{
    enum { SIDE = 640 };   /* larger than the ring of a frame: it has to be allocated for */
    LnvColor8 *px = (LnvColor8 *)malloc((size_t)SIDE * SIDE * sizeof(LnvColor8));
    LnvColor8 dot = lnv_color8(20, 200, 40, 255);
    LnvRender2DImageDesc d = lnv_render2d_image_desc_default();
    PfKept k;
    SfFx f;
    int i, failed = 0;
    LNV_REQUIRE(px != NULL);
    for (i = 0; i < SIDE * SIDE; ++i) px[i] = lnv_color8(200, 30, 60, 255);
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        for (i = 0; i < 40; ++i) {
            LnvResult r;
            bool whole;
            lnv_render2d_destroy(f.r2d);
            f.r2d = NULL;
            LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
            d.width = d.height = SIDE;
            d.pixels = px;
            d.flags = LNV_RENDER2D_IMAGE_DEDICATED;
            LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &k.big));
            d.width = d.height = 1u;
            d.pixels = &dot;
            d.flags = 0u;
            LNV_CHECK_OK(lnv_render2d_image_create(f.r2d, &d, &k.little));
            lnv_tracking_allocator_fail_after(&f.tracker, i);
            r = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_kept, &k);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            whole = sf_whole(&f, r);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
            failed += r != LNV_OK;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_kept, &k));
            sf_read(&f);
            if (sf_at(&f, 20, 20)[0] != 200u || sf_at(&f, 60, 20)[1] != 200u) {
                lnv_test_failf(__FILE__, __LINE__, "allocation %d: %d and %d instead of 200", i, sf_at(&f, 20, 20)[0], sf_at(&f, 60, 20)[1]);
            }
            if (whole) break;
        }
        LNV_CHECK(failed > 0 && i < 40);
        sf_destroy(&f);
    }
    free(px);
}

static void run_fill_validation(LnvGpuBackend backend)
{
    static const LnvGradientStop down[2] = {{0.6f, {1, 2, 3, 255}}, {0.2f, {1, 2, 3, 255}}};
    LnvRender2DImage image;
    SfFx f;
    int i;
    pf_make_image();
    if (!sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    image = pf_upload(&f, 0u);
    for (i = 0; i < 24; ++i) {
        PfCase k = pf_case(pf_shape(0), i < 12 ? pf_paint(LNV_PAINT_DIAMOND_GRADIENT, 0u) : lnv_canvas_paint_pattern(image));
        LnvResult want = LNV_ERR_INVALID_ARGUMENT, got;
        switch (i) {
        case 0: k.shape = lnv_canvas_shape_line(lnv_vec2(0, 0), lnv_vec2(9, 9)); break;
        case 1: k.shape = lnv_canvas_shape_arc(lnv_vec2(50, 50), 9.0f, 0.0f, 1.0f); break;
        case 2: k.shape = pf_shape(3); k.shape.fill_rule = 2u; break;
        case 3: k.paint.paint.stops = down; k.paint.paint.stop_count = 2u; break;
        case 4: k.paint.paint.radius = NAN; break;
        case 5: k.paint.paint.angle = INFINITY; break;
        case 6: k.paint.paint.stop_count = 1u; break;
        case 7: k.paint.paint.spread = 9u; break;
        case 8: k.paint.paint.radius = 0.0f; break;
        case 9: k.paint.transform = lnv_mat3_scale(0.0f, 1.0f); want = LNV_OK; break;
        case 10: k.paint.transform = lnv_mat3_scale(1e-20f, 1e-20f); want = LNV_OK; break;
        case 11: k.paint.transform = lnv_mat3_scale(1e30f, 1e30f); want = LNV_OK; break;
        case 12: k.paint.tile_x = 4u; break;
        case 13: k.paint.sampling = 2u; break;
        case 14: k.paint.tile = lnv_rect(0.0f, 0.0f, -1.0f, 1.0f); break;
        case 15: k.paint.tile.x = NAN; break;
        case 16: lnv_render2d_image_destroy(f.r2d, image); want = LNV_ERR_STALE_HANDLE; break;
        case 17: image = pf_upload(&f, 0u); k.paint.image = image; k.paint.tile = lnv_rect(0, 0, 1e-30f, 1e-30f); want = LNV_OK; break;
        case 18: k.paint.tile = lnv_rect(1e30f, -1e30f, 1e30f, 1e30f); want = LNV_OK; break;
        case 19: k.paint.tile = lnv_rect(0, 0, 3.0f, 0.0f); want = LNV_OK; break;
        case 20: k.shape.rect.w = 0.0f; want = LNV_OK; break;
        case 21: k.shape.rect = lnv_rect(500.0f, 500.0f, 10.0f, 10.0f); want = LNV_OK; break;
        case 22: k.opacity = 0.0f; want = LNV_OK; break;
        default: k.shape = pf_shape(3); k.transform = lnv_mat3_scale(1e-30f, 1.0f); want = LNV_OK; break;
        }
        got = sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw, &k);
        if (got != want) lnv_test_failf(__FILE__, __LINE__, "case %d: %d instead of %d: %s", i, (int)got, (int)want, lnv_context_last_error(f.ctx));
    }
    sf_destroy(&f);
}

/* A stroke has the same paints: inside of a line its colour is that of a filled area. */
static void pf_draw_wide(LnvCanvas *c, void *user)
{
    const PfCase *k = (const PfCase *)user;
    LnvCanvasStroke s = lnv_canvas_stroke_default(400.0f);
    LnvCanvasShape line = lnv_canvas_shape_line(lnv_vec2(-300.0f, 60.0f), lnv_vec2(400.0f, 60.0f));
    lnv_canvas_push_opacity(c, k->opacity);
    lnv_canvas_push_transform(c, &k->transform);
    lnv_canvas_stroke_shape(c, &line, &s, &k->paint);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static void run_fill_like_stroke(LnvGpuBackend backend)
{
    unsigned char *want = (unsigned char *)malloc((size_t)SF_PITCH * SF_H);
    LnvRender2DImage image;
    SfFx f;
    int i;
    LNV_REQUIRE(want != NULL);
    pf_make_image();
    if (sf_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        image = pf_upload(&f, 0u);
        for (i = 0; i < 6; ++i) {
            PfCase k = pf_case(pf_all(), i == 0 ? lnv_canvas_paint_pattern(image) : pf_paint((LnvPaintKind)(i < 5 ? i : 1), 2u));
            char what[32];
            if (i == 0) k.paint.tile = lnv_rect(3.3f, 2.2f, 40.0f, 30.0f);
            k.paint.flags = 0u;
            k.paint.transform = lnv_mat3_rotate(0.3f);
            k.transform = lnv_mat3_scale(1.2f, 0.9f);
            k.opacity = 0.8f;
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw, &k));
            sf_read(&f);
            memcpy(want, f.px, (size_t)SF_PITCH * SF_H);
            LNV_CHECK_OK(sf_render(&f, 1.0f, lnv_color8(255, 255, 255, 255), pf_draw_wide, &k));
            sf_read(&f);
            snprintf(what, sizeof(what), "stroke with paint %d", i);
            sf_expect_near(&f, want, what, 2);
        }
        sf_destroy(&f);
    }
    free(want);
}

#define DEFINE_FILL_SUITE(name, backend_enum)                                                        \
    static void pf_##name##_gradients(void) { run_fill_gradients(backend_enum); }                    \
    static void pf_##name##_dither(void) { run_fill_dither(backend_enum); }                          \
    static void pf_##name##_tiles(void) { run_fill_tiles(backend_enum); }                            \
    static void pf_##name##_patterns(void) { run_fill_patterns(backend_enum); }                      \
    static void pf_##name##_shapes(void) { run_fill_shapes(backend_enum); }                          \
    static void pf_##name##_many(void) { run_fill_many(backend_enum); }                              \
    static void pf_##name##_kept(void) { run_fill_upload_kept(backend_enum); }                       \
    static void pf_##name##_validation(void) { run_fill_validation(backend_enum); }                  \
    static void pf_##name##_like_stroke(void) { run_fill_like_stroke(backend_enum); }                \
    LNV_TEST_SUITE(render2d_fills_##name) = {                                                        \
        {"render2d." #name ".style_fill_gradients", pf_##name##_gradients},                          \
        {"render2d." #name ".style_fill_dither", pf_##name##_dither},                                \
        {"render2d." #name ".style_fill_patterns", pf_##name##_patterns},                            \
        {"render2d." #name ".style_fill_tiles", pf_##name##_tiles},                                  \
        {"render2d." #name ".style_fill_shapes", pf_##name##_shapes},                                \
        {"render2d." #name ".style_fill_many", pf_##name##_many},                                    \
        {"render2d." #name ".image_upload_kept", pf_##name##_kept},                                  \
        {"render2d." #name ".style_fill_validation", pf_##name##_validation},                        \
        {"render2d." #name ".style_fill_like_stroke", pf_##name##_like_stroke},                      \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_fills_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_FILL_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_FILL_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_FILL_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_FILL_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_FILL_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
