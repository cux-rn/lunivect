/*
 * Lunivect Render2D tests - layer filter chains and backdrops (T6-FX-03, T6-FX-05, RFC-0029 §3.2 and §4).
 * SPDX-License-Identifier: MIT
 *
 * Results are compared pixel by pixel with a slow reference computed here in floating point: a full
 * Gaussian convolution, a direct maximum over the structuring element, and so on. The reference knows
 * nothing about grids, regions or texture reuse, which is where the GPU implementation can go wrong.
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#if defined(LNV_TEST_RENDER2D_INTERNAL)
#  include "render2d_internal.h"
#endif

#include "shaders/generated/r2d_test_custom.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FT_W 160
#define FT_H 120
#define FT_PITCH 768u     /* 160 * 4 rounded up to LNV_GPU_COPY_PITCH_ALIGNMENT (256) */
#define FT_PAD 180        /* reference border: the reach of the largest sigma tested, plus offsets */
#define FT_RW (FT_W + 2 * FT_PAD)
#define FT_RH (FT_H + 2 * FT_PAD)

typedef struct FtFx {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvLogSink sink;
    int warnings;
    char last[256];
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
    unsigned char *px;    /* FT_PITCH * FT_H, the last read-back */
} FtFx;

static void ft_log(void *user, const LnvLogRecord *rec)
{
    FtFx *f = (FtFx *)user;
    if (rec->message == NULL || strncmp(rec->message, "LNV_ERR_", 8) == 0 || rec->level < LNV_LOG_WARN) return;
    f->warnings++;
    snprintf(f->last, sizeof(f->last), "%s", rec->message);
}

static bool ft_env(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t ft_flags(LnvGpuBackend b)
{
    uint32_t f = LNV_GPU_DEVICE_DEBUG;
    if (b == LNV_GPU_BACKEND_D3D11 && !ft_env("LNV_TEST_D3D11_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
    if (b == LNV_GPU_BACKEND_D3D12 && !ft_env("LNV_TEST_D3D12_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
    if (b == LNV_GPU_BACKEND_VULKAN) {
        if (!ft_env("LNV_TEST_VK_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
        if (!ft_env("LNV_TEST_VK_VALIDATION")) f &= ~LNV_GPU_DEVICE_DEBUG;
    }
    return f;
}

static void ft_destroy(FtFx *f)
{
    if (f->dev != NULL) {
        (void)lnv_gpu_wait_idle(f->dev);
        if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
        if (f->rt.id != 0u) lnv_gpu_texture_destroy(f->dev, f->rt);
        if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
        lnv_gpu_device_destroy(f->dev);
    }
    if (f->warnings != 0) lnv_test_failf(__FILE__, __LINE__, "%d unexpected warnings (last: %s)", f->warnings, f->last);
    if (f->ctx != NULL) {
        LnvAllocStats st;
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_stats(&f->tracker, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&f->tracker);
    }
    free(f->px);
    memset(f, 0, sizeof(*f));
}

static bool ft_init(FtFx *f, LnvGpuBackend backend, LnvGpuFormat fmt)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvResult r;
    memset(f, 0, sizeof(*f));
    f->px = (unsigned char *)calloc(FT_PITCH, FT_H);
    if (f->px == NULL) return false;
    f->sink = lnv_log_sink_init();
    f->sink.write = ft_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.log = &f->sink;
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    dd.backend = backend;
    dd.flags = ft_flags(backend);
    r = lnv_gpu_device_create(f->ctx, &dd, &f->dev);
    if (r != LNV_OK) {
        if (backend == LNV_GPU_BACKEND_VULKAN && ft_env("LNV_TEST_VK_OPTIONAL")) {
            printf("  SKIP render2d.vulkan filters: %s\n", lnv_context_last_error(f->ctx));
        } else if (backend == LNV_GPU_BACKEND_GLES3 && r == LNV_ERR_UNSUPPORTED && !ft_env("LNV_TEST_GLES3_REQUIRED")) {
            printf("  SKIP render2d.gles3 filters (GL 3.3 unavailable; LNV_TEST_GLES3_REQUIRED=1 makes this fail): %s\n",
                   lnv_context_last_error(f->ctx));
        } else {
            lnv_test_failf(__FILE__, __LINE__, "device: %s", lnv_context_last_error(f->ctx));
        }
        ft_destroy(f);
        return false;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = fmt;
    td.width = FT_W;
    td.height = FT_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "test.filters.rt";
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)FT_PITCH * FT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "test.filters.rb";
    if (lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK || lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt) != LNV_OK ||
        lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "setup: %s", lnv_context_last_error(f->ctx));
        ft_destroy(f);
        return false;
    }
    return true;
}

typedef void (*FtDraw)(LnvCanvas *c, void *user);

static LnvResult ft_render(FtFx *f, float scale, LnvColor8 clear, FtDraw draw, void *user)
{
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvResult r;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f->rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = clear;
    t.content_scale = scale;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(f->r2d, &t, &c));
    draw(c, user);
    {
        LnvResult err = lnv_canvas_error(c);   /* also of a single command, although the rest is drawn */
        r = lnv_render2d_end(f->r2d, c, NULL);
        if (err != LNV_OK) r = err;
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    return r;
}

#if defined(LNV_RENDER2D_HAS_FILTERS) && !LNV_RENDER2D_HAS_FILTERS

/* ---- Built with LNV_RENDER2D_FILTERS=OFF ------------------------------------------------------------ */

typedef struct FtDisabled {
    LnvContext *ctx;
    uint32_t count;
    int call;                    /* 0 = push_layer, 1 = draw_backdrop, 2 = draw_glass */
} FtDisabled;

static void ft_draw_disabled(LnvCanvas *c, void *user)
{
    const FtDisabled *d = (const FtDisabled *)user;
    LnvPaint ink = lnv_paint_solid(lnv_color8(200u, 40u, 30u, 255u));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp op = lnv_filter_blur(4.0f);
    l.filters = &op;
    l.filter_count = d->count;
    if (d->call == 1) {
        LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
        b.rect = lnv_rect(10, 10, 40, 40);
        b.filters = &op;
        b.filter_count = d->count;
        lnv_canvas_draw_backdrop(c, &b);
    } else if (d->call == 2) {
        LnvGlassShape sh;
        LnvCanvasGlass g = lnv_canvas_glass_default();
        memset(&sh, 0, sizeof(sh));
        sh.rect = lnv_rect(10, 10, 40, 40);
        g.shapes = &sh;
        g.shape_count = 1u;
        lnv_canvas_draw_glass(c, &g);
    } else {
        lnv_canvas_push_layer(c, &l);
    }
    if (lnv_canvas_error(c) != LNV_OK) {   /* the message says which option to turn on */
        LNV_CHECK(strstr(lnv_context_last_error(d->ctx), "LNV_RENDER2D_FILTERS") != NULL);
        return;
    }
    lnv_canvas_fill_rect(c, lnv_rect(20, 20, 40, 40), &ink);
    if (d->call == 0) lnv_canvas_pop(c);
}

/* A filter is refused, never ignored; layers without filters keep working. */
static void run_filter_disabled(LnvGpuBackend backend)
{
    FtFx f;
    FtDisabled d;
    LnvColor8 clear = {255u, 255u, 255u, 255u};
    int i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    d.ctx = f.ctx;
    for (i = 0; i < 3; ++i) {
        d.call = i;
        d.count = 1u;
        LNV_CHECK(ft_render(&f, 1.0f, clear, ft_draw_disabled, &d) == LNV_ERR_UNSUPPORTED);
        if (d.call != 0) continue;
        d.count = 0u;
        LNV_CHECK_OK(ft_render(&f, 1.0f, clear, ft_draw_disabled, &d));
    }
    ft_destroy(&f);
}

#define DEFINE_FILTER_SUITE(name, backend_enum)                                                      \
    static void ft_##name##_disabled(void) { run_filter_disabled(backend_enum); }                    \
    LNV_TEST_SUITE(render2d_filters_##name) = {                                                      \
        {"render2d." #name ".filter_disabled", ft_##name##_disabled},                                \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_filters_##name);

#else

static void ft_read(FtFx *f)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = FT_W;
    reg.height = FT_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, &reg, f->rb, 0u, FT_PITCH);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)FT_PITCH * FT_H));
}

/* ---- Reference images: premultiplied floats, pixel (0, 0) of the target at (FT_PAD, FT_PAD) ------- */

typedef struct Ref {
    float *p;   /* FT_RW * FT_RH * 4 */
} Ref;

static Ref ref_new(void)
{
    Ref r;
    r.p = (float *)calloc((size_t)FT_RW * FT_RH * 4u, sizeof(float));
    if (r.p == NULL) {
        fprintf(stderr, "out of memory for a reference image\n");
        exit(2);
    }
    return r;
}

static float *ref_at(Ref r, int x, int y) { return r.p + ((size_t)y * FT_RW + (size_t)x) * 4u; }

/* Source-over a solid rectangle given in target pixels; it may reach outside the target. */
static void ref_rect(Ref r, int x, int y, int w, int h, LnvColor8 c)
{
    int i, j, k;
    float a = (float)c.a / 255.0f, s[4];
    s[0] = (float)c.r / 255.0f * a;
    s[1] = (float)c.g / 255.0f * a;
    s[2] = (float)c.b / 255.0f * a;
    s[3] = a;
    for (j = y; j < y + h; ++j) {
        for (i = x; i < x + w; ++i) {
            float *d;
            if (i < -FT_PAD || j < -FT_PAD || i >= FT_W + FT_PAD || j >= FT_H + FT_PAD) continue;
            d = ref_at(r, i + FT_PAD, j + FT_PAD);
            for (k = 0; k < 4; ++k) d[k] = s[k] + d[k] * (1.0f - a);
        }
    }
}

static void ref_blur_to(Ref r, float sigma_x, float sigma_y, int margin)
{
    int axis;
    float *line = (float *)malloc((size_t)(FT_RW > FT_RH ? FT_RW : FT_RH) * 4u * sizeof(float));
    LNV_REQUIRE(line != NULL);
    for (axis = 0; axis < 2; ++axis) {
        float s = axis == 0 ? sigma_x : sigma_y, w[400], sum = 1.0f;
        int n = axis == 0 ? FT_RW : FT_RH, lines = axis == 0 ? FT_RH : FT_RW, rad = (int)ceilf(4.0f * s), i, j, k, m;
        int skip = FT_PAD - margin, more = axis == 0 ? (int)ceilf(4.0f * sigma_y) : 0;   /* rows that the second axis reads */
        int j0 = skip > more ? skip - more : 0;
        if (s <= 0.0f) continue;
        w[0] = 1.0f;
        for (i = 1; i <= rad; ++i) {
            w[i] = expf(-0.5f * (float)(i * i) / (s * s));
            sum += 2.0f * w[i];
        }
        for (j = j0; j < lines - j0; ++j) {
            for (i = skip; i < n - skip; ++i) {
                float acc[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                for (m = -rad; m <= rad; ++m) {
                    const float *q;
                    if (i + m < 0 || i + m >= n) continue;
                    q = axis == 0 ? ref_at(r, i + m, j) : ref_at(r, j, i + m);
                    if (q[3] == 0.0f) continue;
                    for (k = 0; k < 4; ++k) acc[k] += q[k] * w[m < 0 ? -m : m];
                }
                for (k = 0; k < 4; ++k) line[i * 4 + k] = acc[k] / sum;
            }
            for (i = skip; i < n - skip; ++i) memcpy(axis == 0 ? ref_at(r, i, j) : ref_at(r, j, i), line + i * 4, 4u * sizeof(float));
        }
    }
    free(line);
}

static void ref_blur(Ref r, float sigma_x, float sigma_y) { ref_blur_to(r, sigma_x, sigma_y, FT_PAD); }

static void ref_morph(Ref r, int rx, int ry, bool erode)
{
    Ref src = ref_new();
    int x, y, i, j, k;
    memcpy(src.p, r.p, (size_t)FT_RW * FT_RH * 4u * sizeof(float));
    for (y = ry; y < FT_RH - ry; ++y) {
        for (x = rx; x < FT_RW - rx; ++x) {
            float *d = ref_at(r, x, y);
            for (j = -ry; j <= ry; ++j) {
                for (i = -rx; i <= rx; ++i) {
                    const float *q = ref_at(src, x + i, y + j);
                    for (k = 0; k < 4; ++k) {
                        if (erode ? q[k] < d[k] : q[k] > d[k]) d[k] = q[k];
                    }
                }
            }
        }
    }
    free(src.p);
}

/* Shadow of `img`, combined with it as filter `kind` does. */
static void ref_shadow(Ref img, LnvFilterKind kind, int dx, int dy, float sigma, int spread, LnvColor8 col, bool only)
{
    Ref cov = ref_new();
    bool inner = kind == LNV_FILTER_INNER_SHADOW;
    float a = (float)col.a / 255.0f, rgb[3];
    int x, y, k;
    rgb[0] = (float)col.r / 255.0f;
    rgb[1] = (float)col.g / 255.0f;
    rgb[2] = (float)col.b / 255.0f;
    for (y = 0; y < FT_RH; ++y) {
        for (x = 0; x < FT_RW; ++x) {
            int sx = x - dx, sy = y - dy;
            if (sx >= 0 && sy >= 0 && sx < FT_RW && sy < FT_RH) ref_at(cov, x, y)[3] = ref_at(img, sx, sy)[3];
        }
    }
    if (spread != 0) ref_morph(cov, abs(spread), abs(spread), (spread < 0) != inner);
    ref_blur(cov, sigma, sigma);
    for (y = 0; y < FT_RH; ++y) {
        for (x = 0; x < FT_RW; ++x) {
            float *d = ref_at(img, x, y), c = ref_at(cov, x, y)[3];
            float sa = a * (inner ? 1.0f - c : c);
            if (inner) {
                for (k = 0; k < 3; ++k) d[k] = d[k] * (1.0f - sa) + rgb[k] * sa * d[3];
            } else {
                float keep = only ? 0.0f : 1.0f, under = only ? 1.0f : 1.0f - d[3];
                for (k = 0; k < 3; ++k) d[k] = d[k] * keep + rgb[k] * sa * under;
                d[3] = d[3] * keep + sa * under;
            }
        }
    }
    free(cov.p);
}

/* Largest channel difference between the read-back and `img` over an opaque background. */
static int ref_compare(const FtFx *f, Ref img, LnvColor8 bg, int x0, int y0, int x1, int y1, int *out_x, int *out_y)
{
    int x, y, k, worst = 0;
    float b[3];
    b[0] = (float)bg.r / 255.0f;
    b[1] = (float)bg.g / 255.0f;
    b[2] = (float)bg.b / 255.0f;
    for (y = y0; y < y1; ++y) {
        for (x = x0; x < x1; ++x) {
            const unsigned char *g = f->px + (size_t)y * FT_PITCH + (size_t)x * 4u;
            const float *s = ref_at(img, x + FT_PAD, y + FT_PAD);
            for (k = 0; k < 3; ++k) {
                float v = s[k] + b[k] * (1.0f - s[3]);
                int d = abs((int)g[k] - (int)(255.0f * (v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v)) + 0.5f));
                if (d > worst) {
                    worst = d;
                    *out_x = x;
                    *out_y = y;
                }
            }
        }
    }
    return worst;
}

#define FT_COMPARE(f, img, tol, what)                                                                                \
    do {                                                                                                             \
        int ex_ = 0, ey_ = 0, e_ = ref_compare((f), (img), ft_bg, 0, 0, FT_W, FT_H, &ex_, &ey_);                      \
        if (e_ > (tol)) {                                                                                            \
            const unsigned char *g_ = (f)->px + (size_t)ey_ * FT_PITCH + (size_t)ex_ * 4u;                            \
            const float *s_ = ref_at((img), ex_ + FT_PAD, ey_ + FT_PAD);                                             \
            lnv_test_failf(__FILE__, __LINE__, "%s: off by %d at (%d,%d): got (%d,%d,%d), layer (%.3f,%.3f,%.3f,%.3f)", \
                           (what), e_, ex_, ey_, g_[0], g_[1], g_[2], (double)s_[0], (double)s_[1], (double)s_[2],     \
                           (double)s_[3]);                                                                           \
        }                                                                                                            \
    } while (0)

/* ---- Scenes ---------------------------------------------------------------------------------------- */

static const LnvColor8 ft_bg = {230u, 236u, 240u, 255u};

/* Three overlapping rectangles: one opaque, one translucent, one reaching out of the target on the left. */
static void ft_content(LnvCanvas *c, void *user)
{
    LnvPaint a = lnv_paint_solid(lnv_color8(200u, 40u, 30u, 255u));
    LnvPaint b = lnv_paint_solid(lnv_color8(20u, 90u, 210u, 160u));
    LnvPaint d = lnv_paint_solid(lnv_color8(10u, 150u, 60u, 255u));
    LNV_UNUSED(user);
    lnv_canvas_fill_rect(c, lnv_rect(50, 30, 50, 40), &a);
    lnv_canvas_fill_rect(c, lnv_rect(80, 50, 44, 34), &b);
    lnv_canvas_fill_rect(c, lnv_rect(-60, 40, 72, 50), &d);
}

static void ref_content(Ref r)
{
    ref_rect(r, 50, 30, 50, 40, lnv_color8(200u, 40u, 30u, 255u));
    ref_rect(r, 80, 50, 44, 34, lnv_color8(20u, 90u, 210u, 160u));
    ref_rect(r, -60, 40, 72, 50, lnv_color8(10u, 150u, 60u, 255u));
}

static Ref ft_content_ref(void)
{
    Ref r = ref_new();
    ref_content(r);
    return r;
}

typedef struct FtLayer {
    const LnvFilterOp *ops;
    uint32_t count;
    LnvRect bounds;
    float opacity;
    float parent_opacity;     /* 0 = none pushed */
    LnvCanvasBlend blend;
    LnvRect clip;             /* w = 0: none pushed */
} FtLayer;

static void ft_draw_layer(LnvCanvas *c, void *user)
{
    const FtLayer *l = (const FtLayer *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    d.bounds = l->bounds;
    d.opacity = l->opacity;
    d.filters = l->ops;
    d.filter_count = l->count;
    d.blend = l->blend;
    if (l->clip.w > 0.0f) lnv_canvas_push_clip_rect(c, l->clip);
    if (l->parent_opacity > 0.0f) lnv_canvas_push_opacity(c, l->parent_opacity);
    lnv_canvas_push_layer(c, &d);
    ft_content(c, NULL);
    lnv_canvas_pop(c);
    if (l->clip.w > 0.0f) lnv_canvas_pop(c);
    if (l->parent_opacity > 0.0f) lnv_canvas_pop(c);
}

static void ft_run_layer(FtFx *f, const LnvFilterOp *ops, uint32_t count, LnvRect bounds)
{
    FtLayer l;
    memset(&l, 0, sizeof(l));
    l.ops = ops;
    l.count = count;
    l.bounds = bounds;
    l.opacity = 1.0f;
    LNV_CHECK_OK(ft_render(f, 1.0f, ft_bg, ft_draw_layer, &l));
    ft_read(f);
}

/* ---- Tests ----------------------------------------------------------------------------------------- */

static void run_filter_blur(LnvGpuBackend backend)
{
    /* On both sides of every change of grid (5, 10, 20, 40), where a coarser one starts. */
    static const float sigmas[] = {0.3f, 0.5f, 1.0f, 2.0f, 3.0f, 5.0f, 5.1f, 7.0f, 10.0f, 10.1f, 14.0f, 20.0f, 20.1f, 40.0f, 40.1f};
    FtFx f;
    uint32_t i;
    LnvRect none = lnv_rect(0, 0, 0, 0);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < sizeof(sigmas) / sizeof(sigmas[0]); ++i) {
        LnvFilterOp op = lnv_filter_blur(sigmas[i]);
        Ref want = ft_content_ref();
        char what[64];
        snprintf(what, sizeof(what), "sigma %.1f", (double)sigmas[i]);
        ref_blur_to(want, sigmas[i], sigmas[i], 0);
        ft_run_layer(&f, &op, 1u, none);
        FT_COMPARE(&f, want, 3, what);
        ft_run_layer(&f, &op, 1u, lnv_rect(-60, 30, 184, 60));   /* the content's exact bounds: same picture */
        FT_COMPARE(&f, want, 3, what);
        free(want.p);
    }
    {   /* different and one-sided sigmas */
        static const float xy[4][2] = {{5.0f, 0.0f}, {0.0f, 9.0f}, {14.0f, 2.0f}, {1.5f, 30.0f}};
        for (i = 0u; i < 4u; ++i) {
            LnvFilterOp op = lnv_filter_blur(0.0f);
            Ref want = ft_content_ref();
            op.u.blur.sigma_x = xy[i][0];
            op.u.blur.sigma_y = xy[i][1];
            ref_blur_to(want, xy[i][0], xy[i][1], 0);
            ft_run_layer(&f, &op, 1u, none);
            FT_COMPARE(&f, want, 3, "sigma x != y");
            free(want.p);
        }
    }
    ft_destroy(&f);
}

/* Fill the border around the image (x, y, w, h) as tile mode `mode` continues it. */
static void ref_tile(Ref r, LnvFilterTileMode mode, int x, int y, int w, int h)
{
    int i, j;
    for (j = 0; j < FT_RH; ++j) {
        for (i = 0; i < FT_RW; ++i) {
            int u = i - FT_PAD - x, v = j - FT_PAD - y;
            if (mode == LNV_FILTER_TILE_CLAMP) {
                u = u < 0 ? 0 : (u >= w ? w - 1 : u);
                v = v < 0 ? 0 : (v >= h ? h - 1 : v);
            } else if (mode == LNV_FILTER_TILE_REPEAT) {
                u = ((u % w) + w) % w;
                v = ((v % h) + h) % h;
            } else {
                u = ((u % (2 * w)) + 2 * w) % (2 * w);
                v = ((v % (2 * h)) + 2 * h) % (2 * h);
                if (u >= w) u = 2 * w - 1 - u;
                if (v >= h) v = 2 * h - 1 - v;
            }
            if (u == i - FT_PAD - x && v == j - FT_PAD - y) continue;
            memcpy(ref_at(r, i, j), ref_at(r, u + x + FT_PAD, v + y + FT_PAD), 4u * sizeof(float));
        }
    }
}

/* Set everything outside (x, y, w, h) to transparent. */
static void ref_crop(Ref r, int x, int y, int w, int h)
{
    int i, j;
    for (j = 0; j < FT_RH; ++j) {
        for (i = 0; i < FT_RW; ++i) {
            int u = i - FT_PAD, v = j - FT_PAD;
            if (u < x || v < y || u >= x + w || v >= y + h) memset(ref_at(r, i, j), 0, 4u * sizeof(float));
        }
    }
}

static void run_filter_tile_modes(LnvGpuBackend backend)
{
    static const float sigmas[] = {2.0f, 7.0f, 16.0f};
    FtFx f;
    LnvFilterTileMode mode;
    uint32_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (mode = LNV_FILTER_TILE_CLAMP; mode <= LNV_FILTER_TILE_REPEAT; ++mode) {
        for (i = 0u; i < 3u; ++i) {
            LnvFilterOp op = lnv_filter_blur(sigmas[i]);
            Ref want = ft_content_ref();
            char what[64];
            snprintf(what, sizeof(what), "tile mode %u sigma %.0f", (unsigned)mode, (double)sigmas[i]);
            op.u.blur.tile_mode = mode;
            ref_crop(want, 56, 34, 62, 44);
            ref_tile(want, mode, 56, 34, 62, 44);
            ref_blur_to(want, sigmas[i], sigmas[i], 0);
            ref_crop(want, 56, 34, 62, 44);   /* the result keeps the image's size */
            ft_run_layer(&f, &op, 1u, lnv_rect(56, 34, 62, 44));
            FT_COMPARE(&f, want, 3, what);
            {   /* Only the left edge is visible: REPEAT still needs the pixels at the right one. */
                FtLayer l;
                memset(&l, 0, sizeof(l));
                l.ops = &op;
                l.count = 1u;
                l.bounds = lnv_rect(56, 34, 62, 44);
                l.clip = lnv_rect(56, 34, 6, 44);
                l.opacity = 1.0f;
                LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_layer, &l));
                ft_read(&f);
                ref_crop(want, 56, 34, 6, 44);
                FT_COMPARE(&f, want, 3, what);
            }
            free(want.p);
        }
    }
    ft_destroy(&f);
}

static void run_filter_shadows(LnvGpuBackend backend)
{
    static const struct {
        LnvFilterKind kind;
        int dx, dy, spread;
        float sigma;
        bool only;
    } cases[] = {
        {LNV_FILTER_DROP_SHADOW, 6, 9, 0, 0.0f, false},     {LNV_FILTER_DROP_SHADOW, 0, 0, 0, 4.0f, false},
        {LNV_FILTER_DROP_SHADOW, -7, 12, 0, 10.0f, false},  {LNV_FILTER_DROP_SHADOW, 40, -20, 0, 20.0f, false},
        {LNV_FILTER_DROP_SHADOW, 5, 5, 6, 3.0f, false},     {LNV_FILTER_DROP_SHADOW, 0, 0, 20, 8.0f, false},
        {LNV_FILTER_DROP_SHADOW, 3, 4, -5, 2.0f, false},    {LNV_FILTER_DROP_SHADOW, 4, 4, 0, 3.0f, true},
        {LNV_FILTER_INNER_SHADOW, 0, 0, 0, 4.0f, false},    {LNV_FILTER_INNER_SHADOW, 5, 3, 0, 0.0f, false},
        {LNV_FILTER_INNER_SHADOW, -4, 6, 0, 9.0f, false},   {LNV_FILTER_INNER_SHADOW, 2, 2, 5, 3.0f, false},
    };
    FtFx f;
    uint32_t i;
    LnvColor8 col = lnv_color8(20u, 10u, 60u, 200u);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvFilterOp op = lnv_filter_drop_shadow(lnv_vec2((float)cases[i].dx, (float)cases[i].dy), cases[i].sigma, col);
        Ref want = ft_content_ref();
        char what[48];
        snprintf(what, sizeof(what), "shadow case %u", (unsigned)i);
        op.kind = cases[i].kind;
        op.u.shadow.spread = (float)cases[i].spread;
        op.u.shadow.flags = cases[i].only ? LNV_FILTER_SHADOW_ONLY : 0u;
        ref_shadow(want, cases[i].kind, cases[i].dx, cases[i].dy, cases[i].sigma, cases[i].spread, col, cases[i].only);
        ft_run_layer(&f, &op, 1u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 3, what);
        free(want.p);
    }
    {   /* intensity brightens the colour without making the shadow more opaque */
        LnvFilterOp op = lnv_filter_drop_shadow(lnv_vec2(0, 0), 0.0f, lnv_color8(100u, 60u, 20u, 128u));
        const unsigned char *g;
        op.u.shadow.offset = lnv_vec2(0.0f, 50.0f);
        op.u.shadow.intensity = 1.5f;
        ft_run_layer(&f, &op, 1u, lnv_rect(50, 30, 28, 18));
        g = f.px + 85u * FT_PITCH + 60u * 4u;   /* shadow only: 1.5 * colour * a + background * (1 - a) */
        LNV_CHECK(abs((int)g[0] - 190) <= 2 && abs((int)g[1] - 163) <= 2 && abs((int)g[2] - 135) <= 2);
    }
    ft_destroy(&f);
}

static void run_filter_morphology(LnvGpuBackend backend)
{
    static const int cases[][2] = {{3, 3}, {0, 6}, {20, 4}, {-3, -3}, {-7, 0}, {-18, -2}};
    FtFx f;
    uint32_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        LnvFilterOp op = lnv_filter_blur(0.0f);
        Ref want = ft_content_ref();
        char what[48];
        snprintf(what, sizeof(what), "morphology %d,%d", cases[i][0], cases[i][1]);
        op.kind = LNV_FILTER_MORPHOLOGY;
        op.u.morphology.radius_x = (float)cases[i][0];
        op.u.morphology.radius_y = (float)cases[i][1];
        ref_morph(want, abs(cases[i][0]), abs(cases[i][1]), cases[i][0] < 0 || cases[i][1] < 0);
        ft_run_layer(&f, &op, 1u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 2, what);
        free(want.p);
    }
    {   /* a fractional radius lies between its neighbours */
        LnvFilterOp op = lnv_filter_blur(0.0f);
        int v[3], k;
        op.kind = LNV_FILTER_MORPHOLOGY;
        for (k = 0; k < 3; ++k) {
            op.u.morphology.radius_x = 2.0f + 0.5f * (float)k;
            ft_run_layer(&f, &op, 1u, lnv_rect(50, 30, 50, 40));
            v[k] = f.px[40u * FT_PITCH + 47u * 4u + 1u];   /* green, 3 px left of the red rectangle */
        }
        LNV_CHECK(v[0] == ft_bg.g && v[2] < 60 && abs(v[1] - (v[0] + v[2]) / 2) <= 3);
    }
    ft_destroy(&f);
}

static void ref_matrix(Ref r, const float m[20])
{
    int i, k, j;
    for (i = 0; i < FT_RW * FT_RH; ++i) {
        float *d = r.p + (size_t)i * 4u, v[4], o[4];
        if (d[3] <= 0.0f) continue;   /* an empty pixel stays empty only without offsets: not used in this test */
        for (k = 0; k < 3; ++k) v[k] = d[k] / d[3];
        v[3] = d[3];
        for (k = 0; k < 4; ++k) {
            o[k] = m[k * 5 + 4];
            for (j = 0; j < 4; ++j) o[k] += m[k * 5 + j] * v[j];
            o[k] = o[k] < 0.0f ? 0.0f : (o[k] > 1.0f ? 1.0f : o[k]);
        }
        for (k = 0; k < 3; ++k) d[k] = o[k] * o[3];
        d[3] = o[3];
    }
}

static void run_filter_color(LnvGpuBackend backend)
{
    static const float swap[20] = {0, 1, 0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0.5f, 0};
    FtFx f;
    LnvFilterOp ops[6];
    uint32_t i, n = 0u;
    ops[n++] = lnv_filter_color_matrix(swap);
    ops[n++] = lnv_filter_saturate(0.0f);
    ops[n++] = lnv_filter_saturate(1.8f);
    ops[n++] = lnv_filter_gain_offset(-1.0f, 1.0f);
    ops[n++] = lnv_filter_gain_offset(1.6f, -0.3f);
    ops[n++] = lnv_filter_gain_offset(0.4f, 0.1f);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < n; ++i) {
        Ref want = ft_content_ref();
        char what[32];
        snprintf(what, sizeof(what), "matrix %u", (unsigned)i);
        ref_matrix(want, ops[i].u.matrix.m);
        ft_run_layer(&f, &ops[i], 1u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 2, what);
        free(want.p);
    }
    ft_destroy(&f);
}

/* ---- Colour tables, outline, fade, noise -------------------------------------------------------------- */

static float ft_unit(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

/* Entry of an 8-bit RGBA table, interpolated between texels; `v` in 0..1 spans the w texels from `x0`. */
static float ft_table(const unsigned char *t, int x0, int w, float v, int channel)
{
    float x = ft_unit(v) * (float)(w - 1);
    int i = (int)x;
    float a, b;
    if (i > w - 2) i = w - 2;
    a = (float)t[(x0 + i) * 4 + channel] / 255.0f;
    b = (float)t[(x0 + i + 1) * 4 + channel] / 255.0f;
    return a + (b - a) * (x - (float)i);
}

static LnvGpuTexture ft_table_texture(FtFx *f, const unsigned char *texels, uint32_t w, uint32_t h)
{
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData init;
    LnvGpuTexture tex = {0u};
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = w;
    td.height = h;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    init.data = texels;
    init.row_pitch = w * 4u;
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, &init, &tex));
    return tex;
}

#define FT_CUBE 17

/* The colour a cube entry holds: not separable by channel, so a mix-up of axes or slices shows. */
static void ft_cube_color(float r, float g, float b, float out[3])
{
    out[0] = ft_unit(0.7f * b + 0.3f * r * g);
    out[1] = ft_unit(1.0f - r * 0.8f);
    out[2] = ft_unit(g * g);
}

static void ref_lut(Ref r, const unsigned char *t, int w, LnvFilterLutMode mode, float amount)
{
    int i, k;
    for (i = 0; i < FT_RW * FT_RH; ++i) {
        float *d = r.p + (size_t)i * 4u, v[4], o[4];
        if (d[3] <= 0.0f) continue;
        for (k = 0; k < 3; ++k) v[k] = o[k] = d[k] / d[3];
        v[3] = o[3] = d[3];
        if (mode == LNV_FILTER_LUT_CURVES) {
            for (k = 0; k < 4; ++k) o[k] = ft_table(t, 0, w, v[k], k);
        } else if (mode == LNV_FILTER_LUT_GRADIENT) {
            float l = 0.213f * v[0] + 0.715f * v[1] + 0.072f * v[2];
            for (k = 0; k < 3; ++k) o[k] = ft_table(t, 0, w, l, k);
        } else {
            float c[8][3], p[3];
            int q[3], j, n;
            for (k = 0; k < 3; ++k) {
                p[k] = v[k] * (float)(FT_CUBE - 1);
                q[k] = (int)p[k] > FT_CUBE - 2 ? FT_CUBE - 2 : (int)p[k];
                p[k] -= (float)q[k];
            }
            for (j = 0; j < 8; ++j) {
                int cr = q[0] + (j & 1), cg = q[1] + ((j >> 1) & 1), cb = q[2] + ((j >> 2) & 1);
                for (n = 0; n < 3; ++n) c[j][n] = (float)t[(cg * FT_CUBE * FT_CUBE + cb * FT_CUBE + cr) * 4 + n] / 255.0f;
            }
            for (n = 0; n < 3; ++n) {
                o[n] = 0.0f;
                for (j = 0; j < 8; ++j) {
                    o[n] += c[j][n] * ((j & 1) != 0 ? p[0] : 1.0f - p[0]) * ((j & 2) != 0 ? p[1] : 1.0f - p[1]) *
                            ((j & 4) != 0 ? p[2] : 1.0f - p[2]);
                }
            }
        }
        for (k = 0; k < 4; ++k) o[k] = v[k] + (o[k] - v[k]) * amount;
        for (k = 0; k < 3; ++k) d[k] = o[k] * o[3];
        d[3] = o[3];
    }
}

static void run_filter_lut(LnvGpuBackend backend)
{
    static unsigned char curves[256 * 4], ramp[64 * 4], cube[FT_CUBE * FT_CUBE * FT_CUBE * 4];
    static const unsigned char few[3 * 4] = {250u, 10u, 0u, 0u, 20u, 200u, 90u, 60u, 180u, 40u, 255u, 255u};
    FtFx f;
    LnvGpuTexture tex[3];
    int i, g, s;
    for (i = 0; i < 256; ++i) {
        curves[i * 4 + 0] = (unsigned char)(255 - i);
        curves[i * 4 + 1] = (unsigned char)(255.0f * powf((float)i / 255.0f, 0.5f) + 0.5f);
        curves[i * 4 + 2] = (unsigned char)(i / 64 * 85);
        curves[i * 4 + 3] = (unsigned char)(i / 2);
    }
    for (i = 0; i < 64; ++i) {
        ramp[i * 4 + 0] = (unsigned char)(i < 32 ? i * 8 : 255);
        ramp[i * 4 + 1] = (unsigned char)(i < 32 ? 20 : (i - 32) * 8);
        ramp[i * 4 + 2] = (unsigned char)(200 - i * 3);
        ramp[i * 4 + 3] = 255u;
    }
    for (s = 0; s < FT_CUBE; ++s) {
        for (g = 0; g < FT_CUBE; ++g) {
            for (i = 0; i < FT_CUBE; ++i) {
                unsigned char *d = &cube[(g * FT_CUBE * FT_CUBE + s * FT_CUBE + i) * 4];
                float o[3], n = (float)(FT_CUBE - 1);
                ft_cube_color((float)i / n, (float)g / n, (float)s / n, o);
                d[0] = (unsigned char)(o[0] * 255.0f + 0.5f);
                d[1] = (unsigned char)(o[1] * 255.0f + 0.5f);
                d[2] = (unsigned char)(o[2] * 255.0f + 0.5f);
                d[3] = 255u;
            }
        }
    }
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    tex[LNV_FILTER_LUT_CURVES] = ft_table_texture(&f, curves, 256u, 1u);
    tex[LNV_FILTER_LUT_GRADIENT] = ft_table_texture(&f, ramp, 64u, 1u);
    tex[LNV_FILTER_LUT_CUBE] = ft_table_texture(&f, cube, FT_CUBE * FT_CUBE, FT_CUBE);
    for (i = 0; i < 6; ++i) {
        LnvFilterLutMode mode = (LnvFilterLutMode)(i / 2);
        LnvFilterOp op = lnv_filter_color_lut(tex[mode], mode);
        Ref want = ft_content_ref();
        char what[32];
        if ((i & 1) != 0) op.u.lut.amount = i == 5 ? 1.5f : 0.35f;   /* 1.5 counts as 1 */
        snprintf(what, sizeof(what), "table %u amount %.2f", (unsigned)mode, (double)op.u.lut.amount);
        ref_lut(want, mode == LNV_FILTER_LUT_CURVES ? curves : (mode == LNV_FILTER_LUT_GRADIENT ? ramp : cube),
                mode == LNV_FILTER_LUT_CURVES ? 256 : 64, mode, ft_unit(op.u.lut.amount));
        ft_run_layer(&f, &op, 1u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 3, what);
        free(want.p);
    }
    for (i = 0; i < 2; ++i) {   /* with few entries, half a texel matters */
        LnvFilterLutMode mode = i == 0 ? LNV_FILTER_LUT_CURVES : LNV_FILTER_LUT_GRADIENT;
        LnvGpuTexture small = ft_table_texture(&f, few, 3u, 1u);
        LnvFilterOp op = lnv_filter_color_lut(small, mode);
        Ref want = ft_content_ref();
        ref_lut(want, few, 3, mode, 1.0f);
        ft_run_layer(&f, &op, 1u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 3, i == 0 ? "curves of 3 entries" : "gradient of 3 entries");
        free(want.p);
        lnv_gpu_texture_destroy(f.dev, small);
    }
    {   /* a duotone is a two-entry gradient, computed without a texture */
        static const unsigned char two[8] = {40u, 10u, 90u, 255u, 250u, 230u, 120u, 255u};
        LnvFilterOp op = lnv_filter_duotone(lnv_color8(40u, 10u, 90u, 255u), lnv_color8(250u, 230u, 120u, 255u));
        Ref want = ft_content_ref();
        ref_lut(want, two, 2, LNV_FILTER_LUT_GRADIENT, 1.0f);
        ft_run_layer(&f, &op, 1u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 2, "duotone");
        free(want.p);
    }
    for (i = 0; i < 3; ++i) lnv_gpu_texture_destroy(f.dev, tex[i]);
    ft_destroy(&f);
}

/*
 * The definition of the outline, by looking at every pixel in reach: distance to the pixel `d` away that has
 * coverage a is |d| + (1 - 2a) h with h = 0.5 along an axis and up to 0.6 along a diagonal, the edge is at the
 * least of them, and a line of width w covers w + 0.5 minus that.
 */
static void ref_outline(Ref r, float outer, float inner, LnvColor8 col, bool only)
{
    Ref src = ref_new();
    float ca = (float)col.a / 255.0f, c[4];
    int reach = (int)ceilf(outer > inner ? outer : inner), x, y, i, j, k;
    memcpy(src.p, r.p, (size_t)FT_RW * FT_RH * 4u * sizeof(float));
    c[0] = (float)col.r / 255.0f * ca;
    c[1] = (float)col.g / 255.0f * ca;
    c[2] = (float)col.b / 255.0f * ca;
    c[3] = ca;
    for (y = FT_PAD; y < FT_PAD + FT_H; ++y) {   /* the visible part is enough: nothing reads the rest */
        for (x = FT_PAD; x < FT_PAD + FT_W; ++x) {
            float out_d = 1000.0f, in_d = 1000.0f, a = ref_at(src, x, y)[3], out_cov, in_cov;
            float *d = ref_at(r, x, y);
            for (j = -reach; j <= reach; ++j) {
                for (i = -reach; i <= reach; ++i) {
                    float q = ref_at(src, x + i, y + j)[3], len = sqrtf((float)(i * i + j * j));
                    float h = len > 0.0f ? 0.25f + 0.25f * (float)(abs(i) + abs(j)) / len : 0.5f;
                    float dq = len + (1.0f - 2.0f * q) * h - 0.5f, di = len + (2.0f * q - 1.0f) * h - 0.5f;
                    if (q > 0.0f && dq < out_d) out_d = dq;
                    if (q < 1.0f && di < in_d) in_d = di;
                }
            }
            out_cov = outer > 0.0f ? ft_unit(outer - out_d) - a : 0.0f;
            in_cov = inner > 0.0f ? a + ft_unit(inner - in_d) - 1.0f : 0.0f;
            if (out_cov < 0.0f) out_cov = 0.0f;
            if (in_cov < 0.0f) in_cov = 0.0f;
            for (k = 0; k < 4; ++k) {
                float image = only ? 0.0f : d[k] * (1.0f - (a > 0.0f ? ca * in_cov / a : 0.0f));
                d[k] = image + c[k] * (out_cov + in_cov);
            }
        }
    }
    free(src.p);
}

typedef struct FtShapes {
    LnvFilterOp op;
    LnvRect bounds;       /* of the layer */
    unsigned char alpha;  /* of the shapes */
} FtShapes;

static void ft_draw_shapes(LnvCanvas *c, void *user)
{
    const FtShapes *k = (const FtShapes *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    LnvPaint a = lnv_paint_solid(lnv_color8(200u, 40u, 30u, k->alpha));
    d.bounds = k->bounds;
    d.filters = &k->op;
    d.filter_count = 1u;
    lnv_canvas_push_layer(c, &d);
    lnv_canvas_fill_rect(c, lnv_rect(50, 30, 50, 40), &a);
    lnv_canvas_fill_rect(c, lnv_rect(120, 20, 1, 60), &a);
    lnv_canvas_fill_rect(c, lnv_rect(60, 90, 1, 1), &a);
    lnv_canvas_pop(c);
}

/* Images whose alpha varies: a gradient, the grain of a photo, opaque things on a pale card. */
typedef struct FtVaried {
    float inner;
    int kind;
    unsigned char from, to;
} FtVaried;

static void ft_draw_varied(LnvCanvas *c, void *user)
{
    const FtVaried *k = (const FtVaried *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    LnvFilterOp op = lnv_filter_outline(0.0f, lnv_color8(20u, 60u, 220u, 255u));
    LnvPaint a;
    int i;
    op.u.outline.inner = k->inner;
    d.filters = &op;
    d.filter_count = k->inner > 0.0f ? 1u : 0u;
    lnv_canvas_push_layer(c, &d);
    for (i = 0; i < 140; ++i) {   /* columns: every alpha is known exactly */
        int v = k->kind == 0 ? k->from + (k->to - k->from) * i / 139 : k->from + ((i * 7) % 5 - 2) * k->to;
        a = lnv_paint_solid(lnv_color8(200u, 40u, 30u, (unsigned char)(k->kind == 2 ? k->from : v)));
        lnv_canvas_fill_rect(c, lnv_rect((float)(10 + i), 10, 1, 100), &a);
    }
    if (k->kind == 2) {
        a = lnv_paint_solid(lnv_color8(30u, 40u, 50u, 255u));
        lnv_canvas_fill_rect(c, lnv_rect(40, 30, 30, 40), &a);
        lnv_canvas_fill_ellipse(c, lnv_rect(90.3f, 40.6f, 41, 33), &a);
    }
    lnv_canvas_pop(c);
}

/* An inner outline runs along the edge of the image, not along changes of its alpha. */
static void outline_varied(FtFx *f)
{
    static const FtVaried cases[] = {{2, 0, 77u, 26u}, {2, 0, 128u, 64u}, {5, 0, 255u, 12u}, {1, 1, 128u, 1u}, {3, 1, 77u, 2u},
                                     {2, 1, 230u, 2u}, {2, 2, 128u, 0u}, {1, 2, 26u, 0u}, {2, 2, 13u, 0u}};
    unsigned char *plain = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    uint32_t i;
    LNV_REQUIRE(plain != NULL);
    for (i = 0u; i < (uint32_t)(sizeof(cases) / sizeof(cases[0])); ++i) {
        FtVaried k = cases[i];
        int x, y, n, w = (int)k.inner, inside = 0, missing = 0;
        k.inner = 0.0f;
        LNV_CHECK_OK(ft_render(f, 1.0f, ft_bg, ft_draw_varied, &k));
        ft_read(f);
        memcpy(plain, f->px, (size_t)FT_PITCH * FT_H);
        k.inner = cases[i].inner;
        LNV_CHECK_OK(ft_render(f, 1.0f, ft_bg, ft_draw_varied, &k));
        ft_read(f);
        for (y = 10; y < 110; ++y) {
            for (x = 10; x < 150; ++x) {
                size_t o = (size_t)y * FT_PITCH + (size_t)x * 4u;
                int in = x - 10, d = 0;   /* pixels to the nearest edge */
                if (149 - x < in) in = 149 - x;
                if (y - 10 < in) in = y - 10;
                if (109 - y < in) in = 109 - y;
                for (n = 0; n < 3; ++n) {
                    int e = abs((int)f->px[o + (size_t)n] - (int)plain[o + (size_t)n]);
                    if (e > d) d = e;
                }
                if (in < w && d < 4) missing++;
                /* Grain or a slope at the edge looks like a pixel that is not quite covered: there the line may reach a
                 * fraction of a pixel further. */
                if (in >= w && d > (in > w ? 1 : (k.kind == 1 ? 10 : 2))) inside++;
            }
        }
        if (inside != 0 || missing != 0) {
            lnv_test_failf(__FILE__, __LINE__, "varied image %d: the inner line covers %d pixels inside and misses %d of the edge", (int)i, inside, missing);
        }
    }
    free(plain);
}

/* Shapes given pixel by pixel, so that every partly covered pixel of an edge is known exactly. */
typedef struct FtPixels {
    LnvFilterOp op;
    const short (*rects)[5];   /* x, y, width, height, alpha */
    int count;
} FtPixels;

static void ft_draw_pixels(LnvCanvas *c, void *user)
{
    const FtPixels *k = (const FtPixels *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    int i;
    d.filters = &k->op;
    d.filter_count = 1u;
    lnv_canvas_push_layer(c, &d);
    for (i = 0; i < k->count; ++i) {
        const short *r = k->rects[i];
        LnvPaint a = lnv_paint_solid(lnv_color8(200u, 40u, 30u, (unsigned char)r[4]));
        lnv_canvas_fill_rect(c, lnv_rect(r[0], r[1], r[2], r[3]), &a);
    }
    lnv_canvas_pop(c);
}

static void outline_edges(FtFx *f)
{
    /* An L whose inner corner lies in the middle of a pixel: only the diagonal neighbour of that pixel is empty. */
    static const short corner[][5] = {{30, 20, 50, 70, 255}, {80, 20, 1, 30, 128}, {80, 50, 1, 1, 191}, {81, 50, 29, 1, 128}, {80, 51, 30, 39, 255}};
    /* Alpha 2 of 255 is a remainder of 8-bit arithmetic, not an image: the edge of what stands on it stays an edge. */
    static const short remainder[][5] = {{40, 30, 60, 60, 2}, {55, 45, 1, 30, 128}, {56, 45, 30, 30, 255}};
    static const short faint[][5] = {{50, 30, 50, 40, 8}};
    static const struct {
        const short (*rects)[5];
        int count;
        float outer, inner;
    } cases[] = {{corner, 5, 0, 1}, {corner, 5, 0, 2.5f}, {corner, 5, 0.4f, 0}, {corner, 5, 3, 0},
                 {remainder, 3, 0, 1}, {remainder, 3, 0, 2}, {faint, 1, 3, 0}};
    int i, n;
    for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); ++i) {
        const LnvColor8 col = lnv_color8(20u, 60u, 220u, 200u);
        Ref want = ref_new();
        FtPixels k;
        char what[48];
        k.op = lnv_filter_outline(cases[i].outer, col);
        k.op.u.outline.inner = cases[i].inner;
        k.rects = cases[i].rects;
        k.count = cases[i].count;
        for (n = 0; n < k.count; ++n) {
            const short *r = k.rects[n];
            ref_rect(want, r[0], r[1], r[2], r[3], lnv_color8(200u, 40u, 30u, (unsigned char)r[4]));
        }
        ref_outline(want, cases[i].outer, cases[i].inner, col, false);
        snprintf(what, sizeof(what), "edges %d, outline %.1f / %.1f", i, (double)cases[i].outer, (double)cases[i].inner);
        LNV_CHECK_OK(ft_render(f, 1.0f, ft_bg, ft_draw_pixels, &k));
        ft_read(f);
        FT_COMPARE(f, want, 3, what);
        free(want.p);
    }
}

typedef struct FtDisc {
    float radius, outline;
} FtDisc;

static void ft_draw_disc(LnvCanvas *c, void *user)
{
    const FtDisc *k = (const FtDisc *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    LnvPaint a = lnv_paint_solid(lnv_color8(10u, 10u, 10u, 255u));
    LnvFilterOp op = lnv_filter_outline(k->outline, lnv_color8(10u, 10u, 10u, 255u));
    d.filters = &op;
    d.filter_count = 1u;
    lnv_canvas_push_layer(c, &d);
    lnv_canvas_fill_ellipse(c, lnv_rect(80.3f - k->radius, 60.6f - k->radius, 2.0f * k->radius, 2.0f * k->radius), &a);
    lnv_canvas_pop(c);
}

typedef struct FtXformed {
    LnvMat3 m;
    LnvFilterOp op;
    LnvRect rect;
    LnvColor8 color;
} FtXformed;

static void ft_draw_xformed(LnvCanvas *c, void *user)
{
    const FtXformed *k = (const FtXformed *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    LnvPaint p = lnv_paint_solid(k->color);
    d.filters = &k->op;
    d.filter_count = 1u;
    lnv_canvas_push_transform(c, &k->m);
    lnv_canvas_push_layer(c, &d);
    lnv_canvas_fill_rect(c, k->rect, &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static const LnvVec2 ft_corners[3] = {{80.0f, 25.0f}, {104.0f, 85.0f}, {48.0f, 85.0f}};

static void ft_draw_triangle(LnvCanvas *c, void *user)
{
    static const LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    LnvCanvasLayer d = lnv_canvas_layer_default();
    LnvPaint a = lnv_paint_solid(lnv_color8(10u, 10u, 10u, 255u));
    LnvPathData path;
    memset(&path, 0, sizeof(path));
    path.verbs = verbs;
    path.verb_count = 4u;
    path.points = ft_corners;
    path.point_count = 3u;
    d.filters = (const LnvFilterOp *)user;
    d.filter_count = 1u;
    lnv_canvas_push_layer(c, &d);
    lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &a);
    lnv_canvas_pop(c);
}

/* Distance from the triangle, negative inside. */
static float ft_triangle_distance(float x, float y)
{
    float best = 1.0e9f;
    bool in = true;
    int i;
    for (i = 0; i < 3; ++i) {
        LnvVec2 a = ft_corners[i], b = ft_corners[(i + 1) % 3];
        float ex = b.x - a.x, ey = b.y - a.y, px = x - a.x, py = y - a.y, d;
        float t = ft_unit((px * ex + py * ey) / (ex * ex + ey * ey));
        d = sqrtf((px - t * ex) * (px - t * ex) + (py - t * ey) * (py - t * ey));
        if (d < best) best = d;
        if (ex * py - ey * px < 0.0f) in = false;
    }
    return in ? -best : best;
}

static void run_filter_outline(LnvGpuBackend backend)
{
    static const float widths[][2] = {{1, 0}, {2.5f, 0}, {7, 0}, {0, 1}, {0, 4.5f}, {3, 2}, {19, 6}};
    const LnvColor8 col = lnv_color8(20u, 60u, 220u, 200u);
    unsigned char *disc = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    FtFx f;
    uint32_t i;
    int only, x, y;
    LNV_REQUIRE(disc != NULL);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(disc);
        return;
    }
    for (i = 0u; i < (uint32_t)(sizeof(widths) / sizeof(widths[0])); ++i) {
        for (only = 0; only < 2; ++only) {
            FtShapes k;
            Ref want = ref_new();
            char what[64];
            k.op = lnv_filter_outline(widths[i][0], col);
            k.op.u.outline.inner = widths[i][1];
            k.op.u.outline.flags = only != 0 ? LNV_FILTER_OUTLINE_ONLY : 0u;
            k.bounds = lnv_rect(0, 0, 0, 0);
            k.alpha = 255u;
            snprintf(what, sizeof(what), "outline %.1f / %.1f%s", (double)widths[i][0], (double)widths[i][1], only != 0 ? " only" : "");
            ref_rect(want, 50, 30, 50, 40, lnv_color8(200u, 40u, 30u, 255u));
            ref_rect(want, 120, 20, 1, 60, lnv_color8(200u, 40u, 30u, 255u));
            ref_rect(want, 60, 90, 1, 1, lnv_color8(200u, 40u, 30u, 255u));
            ref_outline(want, widths[i][0], widths[i][1], col, only != 0);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_shapes, &k));
            ft_read(&f);
            FT_COMPARE(&f, want, 3, what);
            if (widths[i][0] <= 0.0f) {   /* an evenly translucent image has the same edges: all of it gets paler */
                static const unsigned char alphas[3] = {251u, 128u, 26u};
                int a, n;
                for (a = 0; a < 3; ++a) {
                    Ref pale = ref_new();
                    k.alpha = alphas[a];
                    for (n = 0; n < FT_RW * FT_RH * 4; ++n) pale.p[n] = want.p[n] * (float)alphas[a] / 255.0f;
                    snprintf(what, sizeof(what), "outline inside %.1f%s, alpha %d", (double)widths[i][1], only != 0 ? " only" : "", (int)alphas[a]);
                    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_shapes, &k));
                    ft_read(&f);
                    FT_COMPARE(&f, pale, 3, what);
                    free(pale.p);
                }
            }
            free(want.p);
        }
    }
    outline_varied(&f);
    outline_edges(&f);
    /* Sharp corners and slopes: the outer edge of the line is off by up to 0.74 pixels (0.16 on average), most at corners. */
    for (i = 0u; i < 3u; ++i) {
        static const float grow[3] = {1.0f, 4.0f, 11.5f};
        LnvFilterOp op = lnv_filter_outline(grow[i], lnv_color8(10u, 10u, 10u, 255u));
        float worst = 0.0f;
        double sum = 0.0;
        int edge = 0;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_triangle, &op));
        ft_read(&f);
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                float want = ft_unit(grow[i] - ft_triangle_distance((float)x + 0.5f, (float)y + 0.5f) + 0.5f);
                float got = (230.0f - (float)f.px[(size_t)y * FT_PITCH + (size_t)x * 4u]) / 220.0f, d = fabsf(want - got);
                if (d > worst) worst = d;
                if (want > 0.0f && want < 1.0f) {
                    edge++;
                    sum += (double)d * d;
                }
            }
        }
        sum = edge > 0 ? sqrt(sum / edge) : 1.0;
        if (worst > 0.8f || sum > 0.18) {
            lnv_test_failf(__FILE__, __LINE__, "triangle outlined by %.1f is off by %.2f pixels, %.2f on average", (double)grow[i], (double)worst, sum);
        }
    }
    {   /* the line lies outside of bounds that fit the content; widths are DIP */
        FtShapes k;
        Ref want = ref_new();
        FtXformed z;
        k.op = lnv_filter_outline(3.0f, col);
        k.op.u.outline.inner = 1.0f;
        k.bounds = lnv_rect(50, 30, 50, 40);
        k.alpha = 255u;
        ref_rect(want, 50, 30, 50, 40, lnv_color8(200u, 40u, 30u, 255u));
        ref_outline(want, 3.0f, 1.0f, col, false);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_shapes, &k));
        ft_read(&f);
        FT_COMPARE(&f, want, 3, "outline outside of the bounds");
        free(want.p);

        want = ref_new();
        z.m = lnv_mat3_identity();
        z.op = lnv_filter_outline(2.5f, col);
        z.op.u.outline.inner = 1.5f;
        z.rect = lnv_rect(25, 15, 25, 20);
        z.color = lnv_color8(200u, 40u, 30u, 255u);
        ref_rect(want, 50, 30, 50, 40, z.color);
        ref_outline(want, 5.0f, 3.0f, col, false);
        LNV_CHECK_OK(ft_render(&f, 2.0f, ft_bg, ft_draw_xformed, &z));
        ft_read(&f);
        FT_COMPARE(&f, want, 3, "outline at 200%");
        free(want.p);

        z.op = lnv_filter_outline(200.0f, col);   /* counts as LNV_FILTER_MAX_RADIUS_PX */
        z.rect = lnv_rect(10, 50, 10, 10);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xformed, &z));
        ft_read(&f);
        LNV_CHECK(abs((int)f.px[55u * FT_PITCH + 83u * 4u] - 65) <= 2);
        LNV_CHECK(memcmp(f.px + 55u * FT_PITCH + 84u * 4u, &ft_bg, 3u) == 0);
    }
    /* Against geometry, also at slopes and with partly covered edges: a disc grown by its outline is a larger disc. */
    for (i = 0u; i < 4u; ++i) {
        static const float grow[4] = {0.5f, 1.0f, 3.3f, 12.0f};
        FtDisc k;
        int worst = 0, edge = 0;
        double sum = 0.0;
        k.radius = 20.0f + grow[i];
        k.outline = 0.0f;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_disc, &k));
        ft_read(&f);
        memcpy(disc, f.px, (size_t)FT_PITCH * FT_H);
        k.radius = 20.0f;
        k.outline = grow[i];
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_disc, &k));
        ft_read(&f);
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                size_t o = (size_t)y * FT_PITCH + (size_t)x * 4u;
                int d = abs((int)disc[o] - (int)f.px[o]);
                if (d > worst) worst = d;
                if (d > 0) {
                    edge++;
                    sum += (double)d * d;
                }
            }
        }
        /* 220 levels between disc and background: the edge is within 0.3 pixels of the true circle everywhere and
         * within 0.1 on average. Coverage alone does not say where in a pixel the edge runs, so 0 is out of reach. */
        sum = edge > 0 ? sqrt(sum / edge) : 0.0;
        if (worst > 66 || sum > 22.0) {
            lnv_test_failf(__FILE__, __LINE__, "disc outlined by %.1f is off by %d, %.1f on average", (double)grow[i], worst, sum);
        }
    }
    free(disc);
    ft_destroy(&f);
}

static void run_filter_fade(LnvGpuBackend backend)
{
    FtFx f;
    FtXformed k;
    Ref want;
    int pass, x, y, n;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (pass = 0; pass < 4; ++pass) {
        LnvVec2 from = lnv_vec2(30, 10), to = lnv_vec2(90, 40);
        float lo = pass == 2 ? 1.0f : 0.1f, hi = pass == 2 ? 0.0f : 0.9f, det;
        k.m = lnv_mat3_identity();
        if (pass == 1) {   /* sheared and scaled unevenly: lines of equal opacity follow the transform */
            k.m.m[0] = 1.3f;
            k.m.m[1] = 0.4f;
            k.m.m[3] = -0.3f;
            k.m.m[4] = 0.8f;
            k.m.m[6] = 12.0f;
            k.m.m[7] = -7.0f;
        }
        if (pass == 3) to = from;
        k.op = lnv_filter_fade(from, to);
        k.op.u.fade.from_opacity = pass == 2 ? 1.7f : lo;   /* beyond 0..1 counts as the end of that range */
        k.op.u.fade.to_opacity = pass == 2 ? -0.5f : hi;
        k.rect = lnv_rect(-900, -900, 1800, 1800);
        k.color = lnv_color8(200u, 40u, 30u, 255u);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xformed, &k));
        ft_read(&f);
        want = ref_new();
        ref_rect(want, 0, 0, FT_W, FT_H, k.color);
        det = k.m.m[0] * k.m.m[4] - k.m.m[3] * k.m.m[1];
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                float px = (float)x + 0.5f - k.m.m[6], py = (float)y + 0.5f - k.m.m[7];
                float lx = (k.m.m[4] * px - k.m.m[3] * py) / det, ly = (k.m.m[0] * py - k.m.m[1] * px) / det;
                float dx = to.x - from.x, dy = to.y - from.y, len2 = dx * dx + dy * dy;
                float t = len2 > 0.0f ? ft_unit(((lx - from.x) * dx + (ly - from.y) * dy) / len2) : 1.0f;
                for (n = 0; n < 4; ++n) ref_at(want, x + FT_PAD, y + FT_PAD)[n] *= lo + (hi - lo) * t;
            }
        }
        FT_COMPARE(&f, want, 2, pass == 0 ? "fade" : (pass == 1 ? "fade, sheared" : (pass == 2 ? "fade out" : "fade, one point")));
        free(want.p);
    }
    ft_destroy(&f);
}

static void ft_noise_hash(uint32_t v[3])
{
    int i;
    for (i = 0; i < 3; ++i) v[i] = v[i] * 1664525u + 1013904223u;
    v[0] += v[1] * v[2];
    v[1] += v[2] * v[0];
    v[2] += v[0] * v[1];
    for (i = 0; i < 3; ++i) v[i] ^= v[i] >> 16;
    v[0] += v[1] * v[2];
    v[1] += v[2] * v[0];
    v[2] += v[0] * v[1];
}

typedef struct FtNoise {
    LnvVec2 origin;   /* of the transform, DIP */
    LnvRect clip;     /* DIP */
    LnvFilterOp op;
} FtNoise;

static void ft_draw_noise(LnvCanvas *c, void *user)
{
    const FtNoise *k = (const FtNoise *)user;
    LnvCanvasLayer d = lnv_canvas_layer_default();
    LnvPaint p = lnv_paint_solid(lnv_color8(128u, 128u, 128u, 255u));
    LnvMat3 m = lnv_mat3_identity();
    m.m[6] = k->origin.x;
    m.m[7] = k->origin.y;
    d.filters = &k->op;
    d.filter_count = 1u;
    lnv_canvas_push_clip_rect(c, k->clip);
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_push_layer(c, &d);
    lnv_canvas_fill_rect(c, lnv_rect(-900, -900, 1800, 1800), &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/*
 * Grains are 1.25, 1.5 or 1.75 pixels wide at common scale factors, so their borders often fall exactly on the
 * centre of a pixel. Which side it belongs to must not depend on the region being drawn: a list that scrolls by
 * whole pixels would flicker, and so would a layer whose clip changes.
 */
static void ft_noise_scrolled(FtFx *f)
{
    static const float scales[3] = {1.25f, 1.5f, 1.75f};
    int s, step, x, y;
    for (s = 0; s < 3; ++s) {
        for (step = 0; step < 6; ++step) {
            FtNoise k;
            int ox = 37 * step, oy = -53 * step, x0 = 4 + 2 * step, y0 = 3 + step, bad = 0;
            k.origin = lnv_vec2((float)ox / scales[s], (float)oy / scales[s]);
            k.clip = lnv_rect((float)x0 / scales[s], (float)y0 / scales[s], 900.0f, 900.0f);
            k.op = lnv_filter_noise(1.0f);
            LNV_CHECK_OK(ft_render(f, scales[s], ft_bg, ft_draw_noise, &k));
            ft_read(f);
            for (y = y0; y < FT_H; ++y) {
                for (x = x0; x < FT_W; ++x) {
                    uint32_t h[3];
                    float v;
                    h[0] = (uint32_t)(int32_t)floor(((double)(x - ox) + 0.5) / (double)scales[s] + 1.0e-3);
                    h[1] = (uint32_t)(int32_t)floor(((double)(y - oy) + 0.5) / (double)scales[s] + 1.0e-3);
                    h[2] = 0u;
                    ft_noise_hash(h);
                    v = ft_unit(128.0f / 255.0f + ((float)(h[0] >> 16) / 65535.0f - 0.5f)) * 255.0f;
                    if (fabsf(v - (float)f->px[(size_t)y * FT_PITCH + (size_t)x * 4u]) > 2.0f) bad++;
                }
            }
            if (bad != 0) {
                lnv_test_failf(__FILE__, __LINE__, "noise at %.0f%% scrolled by (%d,%d): %d pixels belong to another grain",
                               (double)scales[s] * 100.0, ox, oy, bad);
            }
        }
    }
}

static void run_filter_noise(LnvGpuBackend backend)
{
    FtFx f;
    int pass, x, y, n;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    ft_noise_scrolled(&f);
    for (pass = 0; pass < 3; ++pass) {
        float cell = pass == 1 ? 3.0f : 1.0f, amount = pass == 2 ? 1.0f : 0.25f, ox = pass == 0 ? 0.0f : 21.0f, oy = pass == 0 ? 0.0f : 34.0f;
        FtXformed k;
        Ref want = ref_new();
        k.m = lnv_mat3_identity();
        k.m.m[6] = ox;
        k.m.m[7] = oy;
        k.op = lnv_filter_noise(pass == 2 ? 4.0f : amount);   /* 4 counts as 1 */
        k.op.u.noise.size = cell;
        k.op.u.noise.seed = pass == 0 ? 0u : 0x89ABCDEFu;
        k.op.u.noise.flags = pass == 0 ? 0u : LNV_FILTER_NOISE_COLOR;
        k.rect = lnv_rect(-900, -900, 1800, 1800);
        k.color = lnv_color8(120u, 100u, 200u, 180u);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xformed, &k));
        ft_read(&f);
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                float *d = ref_at(want, x + FT_PAD, y + FT_PAD), base[3];
                uint32_t h[3];
                h[0] = (uint32_t)(int32_t)floorf(((float)x + 0.5f - ox) / cell);
                h[1] = (uint32_t)(int32_t)floorf(((float)y + 0.5f - oy) / cell);
                h[2] = k.op.u.noise.seed;
                ft_noise_hash(h);
                base[0] = 120.0f / 255.0f;
                base[1] = 100.0f / 255.0f;
                base[2] = 200.0f / 255.0f;
                d[3] = 180.0f / 255.0f;
                for (n = 0; n < 3; ++n) {
                    uint32_t bits = h[pass == 0 ? 0 : n] >> 16;
                    d[n] = ft_unit(base[n] + ((float)bits / 65535.0f - 0.5f) * amount) * d[3];
                }
            }
        }
        FT_COMPARE(&f, want, 2, pass == 0 ? "grey noise" : (pass == 1 ? "coarse colour noise" : "full noise"));
        free(want.p);
    }
    ft_destroy(&f);
}

/* Colour filters mean the same whether the target stores sRGB values or linear light. */
static void run_filter_linear_target(LnvGpuBackend backend)
{
    static const unsigned char two[8] = {255u, 20u, 0u, 0u, 0u, 200u, 90u, 255u};
    unsigned char *enc = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    LnvFilterOp ops[5];
    FtFx f;
    int pass, k;
    LNV_REQUIRE(enc != NULL);
    for (pass = 0; pass < 2; ++pass) {
        LnvGpuTexture tex;
        if (!ft_init(&f, backend, pass == 0 ? LNV_GPU_FORMAT_RGBA8_UNORM : LNV_GPU_FORMAT_RGBA8_UNORM_SRGB)) break;
        tex = ft_table_texture(&f, two, 2u, 1u);
        ops[0] = lnv_filter_gain_offset(0.5f, 0.2f);
        ops[1] = lnv_filter_color_lut(tex, LNV_FILTER_LUT_CURVES);
        ops[2] = lnv_filter_noise(0.1f);
        ops[3] = lnv_filter_drop_shadow(lnv_vec2(0, 45), 0.0f, lnv_color8(130u, 60u, 190u, 255u));   /* a mid tone */
        ops[4] = lnv_filter_outline(8.0f, lnv_color8(30u, 180u, 90u, 255u));
        ft_run_layer(&f, ops, 5u, lnv_rect(0, 0, 0, 0));
        lnv_gpu_texture_destroy(f.dev, tex);
        if (pass == 0) {
            memcpy(enc, f.px, (size_t)FT_PITCH * FT_H);
        } else {
            static const size_t at[4] = {35u * FT_PITCH + 60u * 4u, 60u * FT_PITCH + 5u * 4u, 100u * FT_PITCH + 60u * 4u,
                                         26u * FT_PITCH + 60u * 4u};
            /* Inside the opaque rectangles, the shadow and the outline; blending elsewhere differs by design. The passes round to
             * 8 bits here, and the GL driver of an Adreno 750 is one level off in an sRGB target even without filters. */
            for (k = 0; k < 12; ++k) {
                int e = (int)enc[at[k / 3] + (size_t)(k % 3)], g = (int)f.px[at[k / 3] + (size_t)(k % 3)];
                if (abs(e - g) > 3) lnv_test_failf(__FILE__, __LINE__, "pixel %d channel %d: %d, linear target %d", k / 3, k % 3, e, g);
            }
        }
        ft_destroy(&f);
    }
    free(enc);
}

static void run_filter_chain(LnvGpuBackend backend)
{
    FtFx f;
    LnvFilterOp ops[4];
    Ref want;
    LnvColor8 dark = lnv_color8(0u, 0u, 0u, 140u), glow = lnv_color8(250u, 180u, 20u, 255u);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    /* Every step works on the result of the one before: the second shadow also falls from the first. */
    ops[0] = lnv_filter_saturate(0.3f);
    ops[1] = lnv_filter_blur(1.5f);
    ops[2] = lnv_filter_drop_shadow(lnv_vec2(4, 6), 5.0f, dark);
    ops[3] = lnv_filter_drop_shadow(lnv_vec2(0, 0), 7.0f, glow);
    want = ft_content_ref();
    ref_matrix(want, ops[0].u.matrix.m);
    ref_blur(want, 1.5f, 1.5f);
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 4, 6, 5.0f, 0, dark, false);
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 0, 0, 7.0f, 0, glow, false);
    ft_run_layer(&f, ops, 4u, lnv_rect(0, 0, 0, 0));
    FT_COMPARE(&f, want, 4, "chain of four");
    free(want.p);
    /* Steps that change nothing are dropped; a chain of them is an ordinary layer. */
    {
        LnvRender2DStats st = lnv_render2d_stats_init();
        LnvFilterOp idle[4];
        idle[0] = lnv_filter_blur(0.0f);
        idle[1] = lnv_filter_saturate(1.0f);
        idle[2] = lnv_filter_drop_shadow(lnv_vec2(3, 3), 2.0f, lnv_color8(0u, 0u, 0u, 0u));
        idle[3] = lnv_filter_blur(0.0f);
        idle[3].kind = LNV_FILTER_NONE;
        want = ft_content_ref();
        ft_run_layer(&f, idle, 4u, lnv_rect(0, 0, 0, 0));
        FT_COMPARE(&f, want, 2, "idle chain");
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.filter_passes, 0u);
        LNV_CHECK_EQ_U64(st.layers, 1u);
        free(want.p);
    }
    ft_destroy(&f);
}

typedef struct FtClip {
    const LnvFilterOp *ops;
    uint32_t count;
    int mode;   /* 0 = no clip, 1 = rectangle, 2 = rounded rectangle, 3 = inside a plain layer */
} FtClip;

static void ft_draw_clipped(LnvCanvas *c, void *user)
{
    const FtClip *k = (const FtClip *)user;
    LnvCanvasLayer outer = lnv_canvas_layer_default();
    FtLayer l;
    memset(&l, 0, sizeof(l));
    l.ops = k->ops;
    l.count = k->count;
    l.bounds = lnv_rect(0, 0, 0, 0);
    l.opacity = 1.0f;
    outer.bounds = lnv_rect(44, 26, 50, 38);
    if (k->mode == 1) lnv_canvas_push_clip_rect(c, lnv_rect(44, 26, 50, 38));
    if (k->mode == 2) lnv_canvas_push_clip_rounded_rect(c, lnv_rect(44, 26, 50, 38), lnv_corner_radii(6.0f));
    if (k->mode == 3) lnv_canvas_push_layer(c, &outer);
    ft_draw_layer(c, &l);
    if (k->mode != 0) lnv_canvas_pop(c);
}

/* What lies outside the clip still contributes inside of it: clipping must not change visible pixels. */
static void run_filter_clip(LnvGpuBackend backend)
{
    unsigned char *open = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    LnvFilterOp sets[8][2];
    FtFx f;
    int s, mode, x, y, k;
    LNV_REQUIRE(open != NULL);
    sets[0][0] = lnv_filter_blur(5.0f);
    sets[0][1] = lnv_filter_saturate(0.5f);
    sets[1][0] = lnv_filter_blur(14.0f);
    sets[1][1] = lnv_filter_drop_shadow(lnv_vec2(8, 8), 3.0f, lnv_color8(0u, 0u, 0u, 200u));
    sets[2][0] = lnv_filter_drop_shadow(lnv_vec2(-30, 25), 6.0f, lnv_color8(0u, 0u, 0u, 200u));
    sets[2][0].u.shadow.spread = 4.0f;
    sets[2][1] = lnv_filter_inner_shadow(lnv_vec2(3, 3), 4.0f, lnv_color8(255u, 255u, 255u, 180u));
    sets[3][0] = lnv_filter_blur(0.0f);
    sets[3][0].kind = LNV_FILTER_MORPHOLOGY;
    sets[3][0].u.morphology.radius_x = 18.0f;
    sets[3][0].u.morphology.radius_y = 5.0f;
    sets[3][1] = lnv_filter_blur(8.0f);
    sets[4][0] = lnv_filter_outline(9.0f, lnv_color8(20u, 200u, 220u, 255u));
    sets[4][0].u.outline.inner = 3.0f;
    sets[4][1] = lnv_filter_drop_shadow(lnv_vec2(6, 9), 4.0f, lnv_color8(0u, 0u, 0u, 200u));
    sets[5][0] = lnv_filter_fade(lnv_vec2(40, 20), lnv_vec2(100, 80));
    sets[5][1] = lnv_filter_noise(0.4f);
    sets[6][0] = lnv_filter_outline(1.0f, lnv_color8(20u, 200u, 220u, 255u));
    sets[6][0].u.outline.inner = 7.0f;   /* the last visible column needs exactly the first one outside of the shape */
    sets[6][1] = lnv_filter_saturate(0.5f);
    sets[7][0] = lnv_filter_saturate(0.5f);
    sets[7][1] = lnv_filter_bloom(9.0f, 0.4f);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        for (s = 0; s < 8; ++s) {
            FtClip c;
            c.ops = sets[s];
            c.count = 2u;
            for (mode = 0; mode <= 3; ++mode) {
                int worst = 0;
                c.mode = mode;
                LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_clipped, &c));
                ft_read(&f);
                if (mode == 0) {
                    memcpy(open, f.px, (size_t)FT_PITCH * FT_H);
                    continue;
                }
                for (y = 26; y < 64; ++y) {
                    for (x = 44; x < 94; ++x) {
                        if (mode == 2 && (x < 51 || x > 86) && (y < 33 || y > 56)) continue;   /* rounded corners */
                        for (k = 0; k < 3; ++k) {
                            size_t o = (size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k;
                            int d = abs((int)open[o] - (int)f.px[o]);
                            if (d > worst) worst = d;
                        }
                    }
                }
                /* WARP samples with 8 bits between texels: over the three passes of set 6 that adds up to 3 levels. */
                if (worst > (s == 6 ? 3 : 2)) lnv_test_failf(__FILE__, __LINE__, "set %d clip mode %d changes visible pixels by %d", s, mode, worst);
                LNV_CHECK(memcmp(f.px + 90u * FT_PITCH + 60u * 4u, &ft_bg, 3u) == 0);   /* nothing outside the clip */
            }
        }
        ft_destroy(&f);
    }
    free(open);
}

/* A row of cards; `filtered` uses one filtered layer per card and, inside every second one, another. */
static void ft_draw_cards(LnvCanvas *c, void *user)
{
    int which = *(const int *)user, i;
    LnvFilterOp glow = lnv_filter_drop_shadow(lnv_vec2(1, 2), 2.0f, lnv_color8(0u, 0u, 0u, 220u));
    LnvFilterOp blur = lnv_filter_blur(1.5f);
    for (i = 0; i < 24; ++i) {
        float x = 6.0f + 25.0f * (float)(i % 6), y = 6.0f + 28.0f * (float)(i / 6);
        LnvPaint card = lnv_paint_solid(lnv_color8((uint8_t)(40 + i * 8), 120u, (uint8_t)(230 - i * 8), 255u));
        LnvPaint dot = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
        LnvCanvasLayer l = lnv_canvas_layer_default();
        if (which >= 0 && which != i) continue;
        l.bounds = lnv_rect(x, y, 16, 18);
        l.filters = &glow;
        l.filter_count = 1u;
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(x, y, 16, 18), &card);
        if (i % 2 == 1) {
            LnvCanvasLayer in = lnv_canvas_layer_default();
            in.bounds = lnv_rect(x + 5, y + 6, 6, 6);
            in.filters = &blur;
            in.filter_count = 1u;
            lnv_canvas_push_layer(c, &in);
            lnv_canvas_fill_rect(c, lnv_rect(x + 5, y + 6, 6, 6), &dot);
            lnv_canvas_pop(c);
        }
        lnv_canvas_pop(c);
    }
}

/* Passes share pooled textures within a frame. Nested layers run before their siblings' filters although
 * they are recorded later: a texture taken in the wrong order would show another card's pixels. */
static void run_filter_texture_reuse(LnvGpuBackend backend)
{
    unsigned char *all = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    FtFx f;
    int which, x, y, k;
    LNV_REQUIRE(all != NULL);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        which = -1;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_cards, &which));
        ft_read(&f);
        memcpy(all, f.px, (size_t)FT_PITCH * FT_H);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        /* The 24 results wait for the main pass and the 12 inner ones for their card; everything in between
         * (about 140 more passes) shares a few textures. */
        if (f.r2d->layer_pool_count > 42u) {
            lnv_test_failf(__FILE__, __LINE__, "24 cards need %u pooled textures", (unsigned)f.r2d->layer_pool_count);
        }
#endif
        for (which = 0; which < 24; ++which) {   /* each card alone, compared inside its own cell */
            int cx = 6 + 25 * (which % 6), cy = 6 + 28 * (which / 6), worst = 0;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_cards, &which));
            ft_read(&f);
            for (y = cy; y < cy + 18; ++y) {
                for (x = cx; x < cx + 16; ++x) {
                    for (k = 0; k < 3; ++k) {
                        size_t o = (size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k;
                        int d = abs((int)all[o] - (int)f.px[o]);
                        if (d > worst) worst = d;
                    }
                }
            }
            if (worst > 1) lnv_test_failf(__FILE__, __LINE__, "card %d differs by %d when drawn with the others", which, worst);
        }
        ft_destroy(&f);
    }
    free(all);
}

/* A filtered square, then a layer inside a layer with a square of the same size. `which`: -1 = both.
 * The inner layer is recorded after the first square released its texture, but runs before it: if it took
 * that texture, the first square would paint over it before it is shown. */
static void ft_draw_deeper(LnvCanvas *c, void *user)
{
    int which = *(const int *)user;
    LnvFilterOp op = lnv_filter_saturate(0.5f);
    LnvPaint red = lnv_paint_solid(lnv_color8(220u, 40u, 30u, 255u)), blue = lnv_paint_solid(lnv_color8(20u, 60u, 220u, 255u));
    LnvCanvasLayer l = lnv_canvas_layer_default(), outer = lnv_canvas_layer_default();
    if (which != 1) {
        l.filters = &op;
        l.filter_count = 1u;
        l.bounds = lnv_rect(10, 20, 40, 40);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, l.bounds, &red);
        lnv_canvas_pop(c);
        l.filter_count = 0u;   /* takes the texture just released, stays empty and gives it back */
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_pop(c);
    }
    if (which != 0) {
        outer.bounds = lnv_rect(80, 10, 70, 70);
        l.bounds = lnv_rect(90, 20, 40, 40);
        l.filter_count = 0u;
        lnv_canvas_push_layer(c, &outer);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, l.bounds, &blue);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
    }
}

/* A filtered square, then `user` filtered layers of the same size without content. */
static void ft_draw_many_empty(LnvCanvas *c, void *user)
{
    LnvFilterOp op = lnv_filter_saturate(0.5f);
    LnvPaint red = lnv_paint_solid(lnv_color8(220u, 40u, 30u, 255u));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    l.bounds = lnv_rect(10, 20, 40, 40);
    l.filters = &op;
    l.filter_count = 1u;
    for (i = 0; i < *(const int *)user; ++i) {   /* these share one texture, which the square then takes */
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_pop(c);
    }
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, l.bounds, &red);
    lnv_canvas_pop(c);
    for (i = 0; i < *(const int *)user; ++i) {
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_pop(c);
    }
}

static void run_filter_texture_order(LnvGpuBackend backend)
{
    unsigned char *both = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    FtFx f;
    int which = -1, x, y, k;
    LNV_REQUIRE(both != NULL);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_deeper, &which));
        ft_read(&f);
        memcpy(both, f.px, (size_t)FT_PITCH * FT_H);
        for (which = 0; which < 2; ++which) {
            int worst = 0;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_deeper, &which));
            ft_read(&f);
            for (y = 0; y < FT_H; ++y) {
                for (x = which * 80; x < which * 80 + 80; ++x) {
                    for (k = 0; k < 3; ++k) {
                        size_t o = (size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k;
                        int d = abs((int)both[o] - (int)f.px[o]);
                        if (d > worst) worst = d;
                    }
                }
            }
            if (worst > 0) lnv_test_failf(__FILE__, __LINE__, "square %d differs by %d when drawn with the other", which, worst);
        }
        ft_destroy(&f);
    }
    free(both);
    {   /* A layer in which nothing was drawn gives its texture back at once. These take the one the square has
         * released, one after the other: no more textures than for the square alone. */
        uint32_t pool[2] = {0u, 0u};
        for (which = 0; which < 2; ++which) {
            int empty = which * 32;
            if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;   /* each with an empty pool */
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_many_empty, &empty));
#if defined(LNV_TEST_RENDER2D_INTERNAL)
            pool[which] = f.r2d->layer_pool_count;
            LNV_CHECK(pool[which] > 0u);
#endif
            ft_destroy(&f);
        }
        LNV_CHECK(pool[0] == pool[1]);
    }
}

#define FT_PITCH16 1280u   /* 160 * 8 */

static void ft_draw_float(LnvCanvas *c, void *user)
{
    LnvFilterOp ops[2];
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LNV_UNUSED(user);
    ops[0] = lnv_filter_blur(6.0f);
    ops[1] = lnv_filter_drop_shadow(lnv_vec2(0, 4), 3.0f, lnv_color8(0u, 0u, 0u, 200u));
    l.bounds = lnv_rect(34, 26, 60, 44);
    l.filters = ops;
    l.filter_count = 2u;
    lnv_canvas_push_layer(c, &l);
    ft_content(c, NULL);
    lnv_canvas_pop(c);
    ops[0] = lnv_filter_outline(3.0f, lnv_color8(20u, 60u, 220u, 200u));
    ops[0].u.outline.inner = 2.0f;
    ops[1] = lnv_filter_noise(0.2f);
    l.bounds = lnv_rect(50, 60, 90, 50);
    lnv_canvas_push_layer(c, &l);
    ft_content(c, NULL);
    lnv_canvas_pop(c);
    ops[0] = lnv_filter_bloom(10.0f, 2.0f);
    l.bounds = lnv_rect(70, 30, 60, 60);
    l.filter_count = 1u;
    lnv_canvas_push_layer(c, &l);
    ft_content(c, NULL);
    lnv_canvas_pop(c);
}

/* Copy the half-float render target of `f` to `out` (FT_PITCH16 * FT_H bytes) through `rb`. */
static void ft_read16(FtFx *f, LnvGpuBuffer rb, uint16_t *out)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = FT_W;
    reg.height = FT_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, &reg, rb, 0u, FT_PITCH16);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, rb, 0u, out, (uint64_t)FT_PITCH16 * FT_H));
}

/* Half floats: recycled texture memory may hold NaN. None of it may reach the picture, although bilinear
 * samples at the edge of a region read the texels next to it (with weight 0). */
static void run_filter_float_target(LnvGpuBackend backend)
{
    const LnvGpuFormatFeatures want = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                      LNV_GPU_FORMAT_FEATURE_FILTERABLE | LNV_GPU_FORMAT_FEATURE_SAMPLED;
    const size_t bytes = (size_t)FT_PITCH16 * FT_H;
    uint16_t *img[2];
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture rt8, rt16;
    LnvGpuBuffer rb16;
    FtFx f;
    int pass;
    size_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    if ((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & want) != want) {
        printf("  SKIP: this device cannot blend into RGBA16_FLOAT\n");
        ft_destroy(&f);
        return;
    }
    img[0] = (uint16_t *)malloc(bytes);
    img[1] = (uint16_t *)malloc(bytes);
    LNV_REQUIRE(img[0] != NULL && img[1] != NULL);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = FT_W;
    td.height = FT_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt16) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb16) == LNV_OK);
    rt8 = f.rt;
    f.rt = rt16;
    for (pass = 0; pass < 2; ++pass) {
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        if (pass == 1) {   /* the same textures again, but full of NaN */
            uint32_t k;
            LNV_CHECK(f.r2d->layer_pool_count > 0u);
            for (k = 0u; k < f.r2d->layer_pool_count; ++k) {
                LnvR2dLayerTex_ *lt = &f.r2d->layer_pool[k];
                LnvGpuTextureData init;
                size_t n = (size_t)lt->width * lt->height * 8u;
                void *nan;
                if (lt->format != LNV_GPU_FORMAT_RGBA16_FLOAT) continue;
                nan = malloc(n);
                LNV_REQUIRE(nan != NULL);
                memset(nan, 0xFF, n);
                init.data = nan;
                init.row_pitch = lt->width * 8u;
                td.width = lt->width;
                td.height = lt->height;
                td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
                lnv_gpu_texture_destroy(f.dev, lt->tex);
                LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &lt->tex) == LNV_OK);
                free(nan);
            }
        }
#endif
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_float, NULL));
        ft_read16(&f, rb16, img[pass]);
    }
    {
        size_t bad = 0u, differ = 0u;
        for (i = 0u; i < bytes / 2u; ++i) {
            if ((img[1][i] & 0x7C00u) == 0x7C00u) bad++;
            if (img[0][i] != img[1][i]) differ++;
        }
        if (bad != 0u || differ != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "%u components are NaN or infinite, %u differ from the first picture", (unsigned)bad,
                           (unsigned)differ);
        }
    }
    f.rt = rt8;
    lnv_gpu_texture_destroy(f.dev, rt16);
    lnv_gpu_buffer_destroy(f.dev, rb16);
    free(img[0]);
    free(img[1]);
    ft_destroy(&f);
}

/* Pooled textures and pipelines are made again after a device loss. */
static float ft_half(uint16_t h)
{
    int e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : (e == 31 ? 1.0e30f : ldexpf((float)(m + 1024), e - 25));
    return (h & 0x8000u) != 0u ? -v : v;
}

typedef struct FtBright {
    const LnvFilterOp *ops;
    uint32_t count;
} FtBright;

/* Two opaque rectangles added up: alpha 2 in a float target. */
static void ft_draw_bright(LnvCanvas *c, void *user)
{
    const FtBright *k = (const FtBright *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint p = lnv_paint_solid(lnv_color8(188u, 188u, 188u, 255u));   /* 0.503 in linear light */
    int i;
    l.bounds = lnv_rect(40, 30, 60, 50);
    l.filters = k->ops;
    l.filter_count = k->count;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
    for (i = 0; i < 2; ++i) lnv_canvas_fill_rect(c, l.bounds, &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* A shadow behind something whose alpha exceeds 1 is hidden, not taken away; compositing clamps
 * the resulting alpha to 1 (KI-309) while preserving the RGB value; the intensity stops at 1000. */
static void run_filter_float_alpha(LnvGpuBackend backend)
{
    const LnvGpuFormatFeatures want = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                      LNV_GPU_FORMAT_FEATURE_FILTERABLE | LNV_GPU_FORMAT_FEATURE_SAMPLED;
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u), black = lnv_color8(0u, 0u, 0u, 255u);
    uint16_t *img = (uint16_t *)malloc((size_t)FT_PITCH16 * FT_H);
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture rt8;
    LnvGpuBuffer rb;
    FtFx f;
    int i;
    LNV_REQUIRE(img != NULL);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(img);
        return;
    }
    if ((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & want) != want) {
        printf("  SKIP: this device cannot blend into RGBA16_FLOAT\n");
        ft_destroy(&f);
        free(img);
        return;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = FT_W;
    td.height = FT_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)FT_PITCH16 * FT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    rt8 = f.rt;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &f.rt) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);
    for (i = 0; i < 5; ++i) {
        LnvFilterOp ops[2];
        FtBright k;
        const uint16_t *mid = img + (55 * FT_W + 70) * 4, *beside = img + (55 * FT_W + 43) * 4, *below = img + (84 * FT_W + 70) * 4;
        const float limit = i == 4 ? 1002.0f : 65504.0f;
        int n, bad = 0;
        ops[0] = lnv_filter_drop_shadow(lnv_vec2(0, 8), i == 1 ? 3.0f : 0.0f, white);
        ops[1] = lnv_filter_blur(4.0f);
        if (i == 2 || i == 3) ops[0] = lnv_filter_inner_shadow(lnv_vec2(8, 0), i == 3 ? 1.0f : 0.0f, black);
        if (i == 4) ops[0].u.shadow.intensity = 1.0e30f;
        k.ops = ops;
        k.count = i == 4 ? 2u : 1u;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), ft_draw_bright, &k));
        ft_read16(&f, rb, img);
        for (n = 0; n < FT_W * FT_H * 4; ++n) {   /* neither negative nor infinite nor NaN */
            if (!(ft_half(img[n]) >= 0.0f) || ft_half(img[n]) > limit) bad++;
        }
        LNV_CHECK_EQ_U64((uint64_t)bad, 0u);
        if (i < 4 && (fabsf(ft_half(mid[0]) - 1.006f) > 0.01f || fabsf(ft_half(mid[3]) - 1.0f) > 0.01f)) {
            lnv_test_failf(__FILE__, __LINE__, "shadow %d: the image is (%.3f, alpha %.3f), not (1.006, alpha 1)", i, (double)ft_half(mid[0]),
                           (double)ft_half(mid[3]));
        }
        if (i == 0 && fabsf(ft_half(below[0]) - 1.0f) > 0.01f) {   /* and the shadow is as bright as its colour, not twice */
            lnv_test_failf(__FILE__, __LINE__, "the shadow is %.3f, not 1", (double)ft_half(below[0]));
        }
        if (i == 2 && ft_half(beside[0]) > 0.01f) {
            lnv_test_failf(__FILE__, __LINE__, "the inner shadow is %.3f, not black", (double)ft_half(beside[0]));
        }
    }
    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, f.rt);
    f.rt = rt8;
    ft_destroy(&f);
    free(img);
}

static void run_filter_device_loss(LnvGpuBackend backend)
{
    unsigned char *before = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    LnvFilterOp ops[7];
    FtFx f;
    size_t y, rows = 0u;
    LNV_REQUIRE(before != NULL);
    ops[0] = lnv_filter_blur(3.0f);
    ops[1] = lnv_filter_saturate(0.4f);
    ops[2] = lnv_filter_drop_shadow(lnv_vec2(4, 6), 5.0f, lnv_color8(0u, 0u, 0u, 160u));
    ops[3] = lnv_filter_outline(3.0f, lnv_color8(20u, 60u, 220u, 200u));
    ops[3].u.outline.inner = 2.0f;
    ops[4] = lnv_filter_fade(lnv_vec2(40, 20), lnv_vec2(100, 80));
    ops[5] = lnv_filter_noise(0.2f);
    ops[6] = lnv_filter_bloom(12.0f, 0.5f);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        ft_run_layer(&f, ops, 7u, lnv_rect(0, 0, 0, 0));
        memcpy(before, f.px, (size_t)FT_PITCH * FT_H);
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        ft_run_layer(&f, ops, 7u, lnv_rect(0, 0, 0, 0));
        for (y = 0u; y < FT_H; ++y) {   /* not the padding between rows */
            if (memcmp(before + y * FT_PITCH, f.px + y * FT_PITCH, FT_W * 4u) != 0) rows++;
        }
        LNV_CHECK_EQ_U64(rows, 0u);
        ft_destroy(&f);
    }
    free(before);
}

typedef struct FtXform {
    LnvMat3 m;
    LnvFilterOp op;
} FtXform;

static void ft_draw_xform(LnvCanvas *c, void *user)
{
    const FtXform *t = (const FtXform *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint p = lnv_paint_solid(lnv_color8(30u, 60u, 160u, 255u));
    l.filters = &t->op;
    l.filter_count = 1u;
    lnv_canvas_push_transform(c, &t->m);
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, lnv_rect(-10, -8, 20, 16), &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static void ft_draw_overflow(LnvCanvas *c, void *user)
{
    LnvMat3 huge = lnv_mat3_scale(1e30f, 1e30f);
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint p = lnv_paint_solid(lnv_color8(30u, 60u, 160u, 255u));
    int i;
    l.filters = (const LnvFilterOp *)user;
    l.filter_count = 1u;
    lnv_canvas_push_transform(c, &huge);
    lnv_canvas_push_transform(c, &huge);
    for (i = 0; i < 2; ++i) {   /* without bounds, then with */
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(-1, -1, 2, 2), &p);
        lnv_canvas_pop(c);
        l.bounds = lnv_rect(-1, -1, 2, 2);
    }
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* Lengths and offsets follow the transform and the content scale. */
static void run_filter_transform(LnvGpuBackend backend)
{
    FtFx f;
    FtXform t;
    Ref want;
    LnvColor8 blue = lnv_color8(30u, 60u, 160u, 255u), dark = lnv_color8(0u, 0u, 0u, 255u);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    /* scale 2 x 3 */
    t.m = lnv_mat3_mul(lnv_mat3_translate(80, 60), lnv_mat3_scale(2.0f, 3.0f));
    t.op = lnv_filter_blur(2.5f);
    want = ref_new();
    ref_rect(want, 60, 36, 40, 48, blue);
    ref_blur(want, 5.0f, 7.5f);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xform, &t));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "scaled");
    free(want.p);
    /* quarter turn: the offset turns with the content, unequal sigmas swap */
    t.m = lnv_mat3_mul(lnv_mat3_translate(80, 60), lnv_mat3_rotate(1.57079632679f));
    t.op = lnv_filter_drop_shadow(lnv_vec2(12, 0), 0.0f, dark);
    want = ref_new();
    ref_rect(want, 72, 50, 16, 20, blue);
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 0, 12, 0.0f, 0, dark, false);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xform, &t));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "rotated shadow");
    free(want.p);
    t.op = lnv_filter_blur(0.0f);
    t.op.u.blur.sigma_x = 6.0f;
    want = ref_new();
    ref_rect(want, 72, 50, 16, 20, blue);
    ref_blur(want, 0.0f, 6.0f);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xform, &t));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "rotated blur");
    free(want.p);
    /* content scale 2 */
    t.m = lnv_mat3_translate(40, 30);
    t.op = lnv_filter_drop_shadow(lnv_vec2(2, 3), 2.0f, dark);
    want = ref_new();
    ref_rect(want, 60, 44, 40, 32, blue);
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 4, 6, 4.0f, 0, dark, false);
    LNV_CHECK_OK(ft_render(&f, 2.0f, ft_bg, ft_draw_xform, &t));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "content scale 2");
    free(want.p);
    t.m = lnv_mat3_translate(38, 32);
    t.op = lnv_filter_drop_shadow(lnv_vec2(4, 8), 4.0f, dark);
    want = ref_new();
    ref_rect(want, 35, 30, 25, 20, blue);
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 5, 10, 5.0f, 0, dark, false);
    LNV_CHECK_OK(ft_render(&f, 1.25f, ft_bg, ft_draw_xform, &t));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "content scale 1.25");
    free(want.p);
    /* An offset larger than any texture loses the shadow, which is far outside, but not the content. */
    t.m = lnv_mat3_translate(80, 60);
    want = ref_new();
    ref_rect(want, 70, 52, 20, 16, blue);
    {
        static const float away[4][2] = {{60000.0f, 0.0f}, {-60000.0f, 0.0f}, {0.0f, 60000.0f}, {0.0f, -60000.0f}};
        int i;
        for (i = 0; i < 4; ++i) {
            t.op = lnv_filter_drop_shadow(lnv_vec2(away[i][0], away[i][1]), 0.0f, dark);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_xform, &t));
            ft_read(&f);
            FT_COMPARE(&f, want, 3, "far shadow");
        }
    }
    free(want.p);
    /* Two scales that overflow together: nothing is visible, and the frame is not lost. */
    want = ref_new();
    {
        LnvFilterOp ops[3];
        int i;
        ops[0] = lnv_filter_drop_shadow(lnv_vec2(0, 4), 2.0f, dark);   /* infinity * 0 is NaN */
        ops[1] = lnv_filter_inner_shadow(lnv_vec2(0, 4), 2.0f, dark);
        ops[2] = lnv_filter_blur(2.0f);
        for (i = 0; i < 3; ++i) {
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_overflow, &ops[i]));
            ft_read(&f);
            FT_COMPARE(&f, want, 0, "overflowing transform");
        }
    }
    free(want.p);
    ft_destroy(&f);
}

static void ft_draw_one(LnvCanvas *c, void *user) { lnv_canvas_push_layer(c, (const LnvCanvasLayer *)user); if (lnv_canvas_error(c) == LNV_OK) { ft_content(c, NULL); lnv_canvas_pop(c); } }

static void ft_draw_empty(LnvCanvas *c, void *user)
{
    lnv_canvas_push_layer(c, (const LnvCanvasLayer *)user);
    lnv_canvas_pop(c);
}

typedef struct FtTold {
    LnvContext *ctx;
    const LnvCanvasLayer *layer;
    char text[256];              /* what lnv_canvas_push_layer said */
} FtTold;

static void ft_draw_told(LnvCanvas *c, void *user)
{
    FtTold *t = (FtTold *)user;
    lnv_canvas_push_layer(c, t->layer);
    (void)snprintf(t->text, sizeof(t->text), "%s", lnv_context_last_error(t->ctx));
    lnv_canvas_pop(c);
}

static void run_filter_validation(LnvGpuBackend backend)
{
    FtFx f;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp ops[LNV_CANVAS_MAX_LAYER_FILTERS + 1u];
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvAllocStats a0, a1;
    LnvFilterOp good = lnv_filter_blur(3.0f);
    static const unsigned char texels[8 * 4] = {0u};
    LnvGpuTexture row, block, dot, tall, none = {0u};
    float nan_v = strtof("NAN", NULL), inf_v = strtof("INF", NULL);
    uint32_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    lnv_tracking_allocator_stats(&f.tracker, &a0);

    /* Nothing is created for applications that use no filters. */
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_content, NULL));
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_U64(f.r2d->filter_vs.id, 0u);
#endif
    l.filters = &ops[0];
    l.filter_count = 1u;
#define FT_BAD(stmt)                                                                            \
    do {                                                                                        \
        ops[0] = good;                                                                          \
        stmt;                                                                                   \
        LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l), LNV_ERR_INVALID_ARGUMENT); \
    } while (0)
    FT_BAD(ops[0].kind = 11u);
    FT_BAD(ops[0].flags = 1u);
    FT_BAD(ops[0].u.blur.sigma_x = -1.0f);
    FT_BAD(ops[0].u.blur.sigma_y = nan_v);
    FT_BAD(ops[0].u.blur.tile_mode = 4u);
    FT_BAD(ops[0] = lnv_filter_drop_shadow(lnv_vec2(inf_v, 0), 1.0f, ft_bg));
    FT_BAD(ops[0] = lnv_filter_drop_shadow(lnv_vec2(0, 0), -1.0f, ft_bg));
    FT_BAD(ops[0] = lnv_filter_drop_shadow(lnv_vec2(0, 0), 1.0f, ft_bg); ops[0].u.shadow.flags = 2u);
    FT_BAD(ops[0] = lnv_filter_drop_shadow(lnv_vec2(0, 0), 1.0f, ft_bg); ops[0].u.shadow.intensity = -0.1f);
    FT_BAD(ops[0] = lnv_filter_inner_shadow(lnv_vec2(0, 0), 1.0f, ft_bg); ops[0].u.shadow.flags = LNV_FILTER_SHADOW_ONLY);
    FT_BAD(ops[0] = lnv_filter_saturate(nan_v));
    FT_BAD(ops[0].kind = LNV_FILTER_MORPHOLOGY; ops[0].u.morphology.radius_x = 1.0f; ops[0].u.morphology.radius_y = -1.0f);
    row = ft_table_texture(&f, texels, 8u, 1u);
    block = ft_table_texture(&f, texels, 4u, 2u);
    FT_BAD(ops[0] = lnv_filter_color_lut(none, LNV_FILTER_LUT_CURVES));
    FT_BAD(ops[0] = lnv_filter_color_lut(row, 3u));
    FT_BAD(ops[0] = lnv_filter_color_lut(row, LNV_FILTER_LUT_CUBE));
    FT_BAD(ops[0] = lnv_filter_color_lut(row, LNV_FILTER_LUT_CURVES); ops[0].u.lut.amount = nan_v);
    FT_BAD(ops[0] = lnv_filter_color_lut(f.rt, LNV_FILTER_LUT_CURVES));   /* not SAMPLED */
    dot = ft_table_texture(&f, texels, 1u, 1u);
    FT_BAD(ops[0] = lnv_filter_color_lut(dot, LNV_FILTER_LUT_CURVES));
    FT_BAD(ops[0] = lnv_filter_color_lut(block, LNV_FILTER_LUT_CURVES));   /* two rows */
    FT_BAD(ops[0] = lnv_filter_color_lut(block, LNV_FILTER_LUT_GRADIENT));
    /* Written by hand and without what draws it, or with that of another filter (LnvFilterCode). */
#define FT_NO_CODE(stmt, by)                                                                                       \
    do {                                                                                                           \
        FtTold told;                                                                                               \
        told.ctx = f.ctx;                                                                                          \
        told.layer = &l;                                                                                           \
        stmt;                                                                                                      \
        LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, ft_draw_told, &told), LNV_ERR_INVALID_ARGUMENT);               \
        LNV_CHECK(strstr(told.text, "filter 0") != NULL && strstr(told.text, "not made with lnv_filter_" by "()") != NULL); \
    } while (0)
    FT_NO_CODE(ops[0] = lnv_filter_color_lut(row, LNV_FILTER_LUT_CURVES); ops[0].u.lut.code = NULL, "color_lut");
    FT_NO_CODE(ops[0] = lnv_filter_color_lut(row, LNV_FILTER_LUT_CURVES); ops[0].u.lut.code = lnv_filter_bloom_code, "color_lut");
    FT_NO_CODE(ops[0] = lnv_filter_outline(2.0f, ft_bg); ops[0].u.outline.code = NULL, "outline");
    FT_NO_CODE(ops[0] = lnv_filter_outline(2.0f, ft_bg); ops[0].u.outline.code = lnv_filter_color_lut_code, "outline");
    FT_NO_CODE(ops[0] = lnv_filter_bloom(4.0f, 1.0f); ops[0].u.bloom.code = NULL, "bloom");
    FT_NO_CODE(ops[0] = lnv_filter_bloom(4.0f, 1.0f); ops[0].u.bloom.code = lnv_filter_outline_code, "bloom");
#undef FT_NO_CODE
    lnv_gpu_texture_destroy(f.dev, dot);
    for (i = 0u; i < 4u; ++i) {
        /* sRGB would be decoded on the way in, integers cannot be interpolated, and 66 is one more than a cube may have. */
        static const LnvGpuFormat formats[4] = {LNV_GPU_FORMAT_RGBA8_UNORM_SRGB, LNV_GPU_FORMAT_R32_UINT, LNV_GPU_FORMAT_R8_UNORM,
                                                LNV_GPU_FORMAT_BGRA8_UNORM_SRGB};
        LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
        LnvGpuTextureData init;
        if ((lnv_gpu_device_format_features(f.dev, formats[i]) & LNV_GPU_FORMAT_FEATURE_SAMPLED) == 0u) continue;
        td.format = formats[i];
        td.width = i == 2u ? 66u * 66u : 8u;
        td.height = i == 2u ? 66u : 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED;
        init.data = texels;
        init.row_pitch = i == 2u ? 66u * 66u : 32u;
        if (i == 2u) {
            unsigned char *zeros = (unsigned char *)calloc(66u * 66u, 66u);
            LNV_REQUIRE(zeros != NULL);
            init.data = zeros;
            LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, &init, &tall));
            free(zeros);
        } else {
            LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, &init, &tall));
        }
        FT_BAD(ops[0] = lnv_filter_color_lut(tall, i == 2u ? LNV_FILTER_LUT_CUBE : LNV_FILTER_LUT_CURVES));
        lnv_gpu_texture_destroy(f.dev, tall);
    }
    FT_BAD(ops[0] = lnv_filter_outline(-1.0f, ft_bg));
    FT_BAD(ops[0] = lnv_filter_outline(1.0f, ft_bg); ops[0].u.outline.inner = inf_v);
    FT_BAD(ops[0] = lnv_filter_outline(1.0f, ft_bg); ops[0].u.outline.flags = 2u);
    FT_BAD(ops[0] = lnv_filter_fade(lnv_vec2(0, nan_v), lnv_vec2(1, 1)));
    FT_BAD(ops[0] = lnv_filter_fade(lnv_vec2(0, 0), lnv_vec2(1, 1)); ops[0].u.fade.to_opacity = inf_v);
    FT_BAD(ops[0] = lnv_filter_noise(nan_v));
    FT_BAD(ops[0] = lnv_filter_noise(0.5f); ops[0].u.noise.size = -1.0f);
    FT_BAD(ops[0] = lnv_filter_noise(0.5f); ops[0].u.noise.flags = 2u);
    FT_BAD(ops[0] = lnv_filter_bloom(-1.0f, 1.0f));
    FT_BAD(ops[0] = lnv_filter_bloom(inf_v, 1.0f));
    FT_BAD(ops[0] = lnv_filter_bloom(1.0f, -0.1f));
    FT_BAD(ops[0] = lnv_filter_bloom(1.0f, nan_v));
    FT_BAD(ops[0] = lnv_filter_bloom(1.0f, 1.0f); ops[0].u.bloom.threshold = nan_v);
    FT_BAD(ops[0] = lnv_filter_bloom(1.0f, 1.0f); ops[0].u.bloom.soft_knee = inf_v);
    FT_BAD(ops[0] = lnv_filter_bloom(1.0f, 1.0f); ops[0].u.bloom.flags = 2u);
#undef FT_BAD
    ops[0] = lnv_filter_color_lut(block, LNV_FILTER_LUT_CUBE);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l));
    lnv_gpu_texture_destroy(f.dev, block);
    LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l), LNV_ERR_STALE_HANDLE);
    lnv_gpu_texture_destroy(f.dev, row);
    l.filters = NULL;
    LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l), LNV_ERR_INVALID_ARGUMENT);
    for (i = 0u; i <= LNV_CANVAS_MAX_LAYER_FILTERS; ++i) ops[i] = lnv_filter_gain_offset(0.99f, 0.0f);
    l.filters = ops;
    l.filter_count = LNV_CANVAS_MAX_LAYER_FILTERS + 1u;
    LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l), LNV_ERR_LIMIT_EXCEEDED);
    l.filter_count = LNV_CANVAS_MAX_LAYER_FILTERS;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_U64(st.filter_passes, LNV_CANVAS_MAX_LAYER_FILTERS);

    /* A shadow far outside of the canvas costs the pass that keeps the image, but no blur. */
    ops[0] = lnv_filter_drop_shadow(lnv_vec2(2000, 0), 20.0f, ft_bg);
    l.bounds = lnv_rect(20, 20, 60, 60);
    l.filter_count = 1u;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_U64(st.filter_passes, 1u);
    l.bounds = lnv_rect(0, 0, 0, 0);

    /* Extreme lengths are clamped, not an error, and leave no gaps in the frame. */
    ops[0] = lnv_filter_blur(1.0e30f);
    ops[1] = lnv_filter_drop_shadow(lnv_vec2(1.0e30f, -1.0e30f), 1.0e30f, ft_bg);
    ops[1].u.shadow.spread = 1.0e30f;
    ops[2] = lnv_filter_bloom(1.0e30f, 1.0e30f);
    ops[2].u.bloom.threshold = -1.0e30f;
    ops[2].u.bloom.soft_knee = 1.0e30f;
    l.filter_count = 3u;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l));

    /* A caller built against the older, shorter struct gets a plain layer; its garbage is not read. */
    l.size = (uint32_t)offsetof(LnvCanvasLayer, filters);
    l.filters = (const LnvFilterOp *)(uintptr_t)1u;
    l.filter_count = 99u;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_U64(st.filter_passes, 0u);

    /* An empty layer costs nothing. */
    l = lnv_canvas_layer_default();
    l.filters = &good;
    l.filter_count = 1u;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_empty, &l));
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_U64(st.filter_passes + st.layers, 0u);

    /* After the first frames, filters allocate nothing. Waiting makes the pool see every frame finished:
     * how many textures it needs otherwise depends on how far the GPU lags behind. */
    for (i = 0u; i < 12u; ++i) {
        if (i == 6u) lnv_tracking_allocator_stats(&f.tracker, &a0);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_one, &l));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    }
    lnv_tracking_allocator_stats(&f.tracker, &a1);
    LNV_CHECK_EQ_U64(a1.total_count, a0.total_count);
    ft_destroy(&f);
}

/* Opacity (the layer's and its parent's) and blend mode apply to the filtered result; bounds snap to pixels
 * like those of a layer without filters. */
static void run_filter_composite(LnvGpuBackend backend)
{
    FtFx f;
    LnvFilterOp op = lnv_filter_drop_shadow(lnv_vec2(5, 5), 3.0f, lnv_color8(0u, 0u, 0u, 255u));
    FtLayer l;
    Ref want;
    int i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&l, 0, sizeof(l));
    l.ops = &op;
    l.count = 1u;
    l.bounds = lnv_rect(0, 0, 0, 0);
    l.opacity = 0.4f;
    want = ft_content_ref();
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 5, 5, 3.0f, 0, lnv_color8(0u, 0u, 0u, 255u), false);
    for (i = 0; i < FT_RW * FT_RH * 4; ++i) want.p[i] *= 0.4f;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_layer, &l));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "opacity");
    l.opacity = 0.5f;
    l.parent_opacity = 0.8f;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_layer, &l));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "opacity inside a parent's");
    for (i = 0; i < FT_RW * FT_RH; ++i) want.p[i * 4 + 3] = 0.0f;   /* src + dst instead of src + dst * (1 - a) */
    l.blend = LNV_CANVAS_BLEND_ADD;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_layer, &l));
    ft_read(&f);
    FT_COMPARE(&f, want, 3, "add");
    free(want.p);
    op = lnv_filter_drop_shadow(lnv_vec2(5, 5), 0.0f, lnv_color8(0u, 0u, 0u, 255u));
    want = ft_content_ref();
    ref_crop(want, 60, 40, 40, 33);
    ref_shadow(want, LNV_FILTER_DROP_SHADOW, 5, 5, 0.0f, 0, lnv_color8(0u, 0u, 0u, 255u), false);
    ft_run_layer(&f, &op, 1u, lnv_rect(60.3f, 39.6f, 39.9f, 33.2f));   /* x 60.3..100.2, y 39.6..72.8 */
    FT_COMPARE(&f, want, 3, "snapped bounds");
    free(want.p);
    ft_destroy(&f);
}

/* ---- Backdrops (RFC-0029 §4) --------------------------------------------------------------------------- */

/* The canvas as an opaque picture: the background with ft_content over it. */
static Ref bd_scene(void)
{
    Ref r = ref_new();
    ref_rect(r, -FT_PAD, -FT_PAD, FT_RW, FT_RH, ft_bg);
    ref_content(r);
    return r;
}

static Ref bd_copy(Ref r)
{
    Ref c = ref_new();
    memcpy(c.p, r.p, (size_t)FT_RW * FT_RH * 4u * sizeof(float));
    return c;
}

/* Distance to the outline of a rounded rectangle, negative inside. */
static float bd_distance(LnvRect r, float radius, float x, float y)
{
    float qx = fabsf(x - (r.x + r.w * 0.5f)) - r.w * 0.5f + radius, qy = fabsf(y - (r.y + r.h * 0.5f)) - r.h * 0.5f + radius;
    float ax = qx > 0.0f ? qx : 0.0f, ay = qy > 0.0f ? qy : 0.0f, in = qx > qy ? qx : qy;
    return sqrtf(ax * ax + ay * ay) + (in < 0.0f ? in : 0.0f) - radius;
}

/* Replace `img` by `glass` inside the shape. */
static void bd_apply(Ref img, Ref glass, LnvRect rect, float radius, float opacity)
{
    int x, y, k;
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            float *d = ref_at(img, x + FT_PAD, y + FT_PAD);
            float cov = ft_unit(0.5f - bd_distance(rect, radius, (float)x + 0.5f, (float)y + 0.5f));
            const float *s = ref_at(glass, x + FT_PAD, y + FT_PAD);
            for (k = 0; k < 4; ++k) d[k] += (s[k] - d[k]) * cov * opacity;
        }
    }
}

/* What a blur without a tile mode makes of the canvas: its last pixels continue outside. */
static Ref bd_blurred(Ref img, float sigma)
{
    Ref g = bd_copy(img);
    ref_tile(g, LNV_FILTER_TILE_CLAMP, 0, 0, FT_W, FT_H);
    ref_blur_to(g, sigma, sigma, 0);
    return g;
}

/* All four channels as they are stored: premultiplied. */
static void bd_compare(const FtFx *f, Ref img, int tol, const char *what)
{
    int x, y, k, worst = 0, wx = 0, wy = 0, wk = 0, count = 0;
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            for (k = 0; k < 4; ++k) {
                int g = f->px[(size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k];
                int d = abs(g - (int)(255.0f * ft_unit(ref_at(img, x + FT_PAD, y + FT_PAD)[k]) + 0.5f));
                if (d > tol) {
                    count++;
                    if (getenv("BD_DUMP") != NULL && count < 60) printf("  (%d,%d,%d)%+d", x, y, k, d);
                }
                if (d > worst) {
                    worst = d;
                    wx = x;
                    wy = y;
                    wk = k;
                }
            }
        }
    }
    if (worst > tol) {
        lnv_test_failf(__FILE__, __LINE__, "%s: off by %d at (%d,%d) channel %d: got %d, expected %.1f; %d values are off by more than %d", what, worst, wx, wy, wk,
                       f->px[(size_t)wy * FT_PITCH + (size_t)wx * 4u + (size_t)wk],
                       (double)(255.0f * ref_at(img, wx + FT_PAD, wy + FT_PAD)[wk]), count, tol);
    }
}

/* Largest difference between two pictures, colour and alpha. */
static int bd_difference(const unsigned char *a, const unsigned char *b, int *out_x, int *out_y)
{
    int x, y, worst = 0;
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W * 4; ++x) {
            int d = abs((int)a[(size_t)y * FT_PITCH + (size_t)x] - (int)b[(size_t)y * FT_PITCH + (size_t)x]);
            if (d > worst) {
                worst = d;
                *out_x = x / 4;
                *out_y = y;
            }
        }
    }
    return worst;
}

static LnvCanvasBackdrop bd_glass(LnvRect rect, const LnvFilterOp *ops, uint32_t count)
{
    LnvCanvasBackdrop b = lnv_canvas_backdrop_default();
    b.rect = rect;
    b.filters = ops;
    b.filter_count = count;
    return b;
}

static void bd_draw_simple(LnvCanvas *c, void *user)
{
    ft_content(c, NULL);
    lnv_canvas_draw_backdrop(c, (const LnvCanvasBackdrop *)user);
}

static void run_backdrop_blur(LnvGpuBackend backend)
{
    static const float sigmas[] = {1.5f, 5.0f, 7.0f, 14.0f, 22.0f, 40.0f};
    LnvRect rects[4];
    FtFx f;
    uint32_t i, j;
    rects[0] = lnv_rect(40, 24, 70, 60);
    rects[1] = lnv_rect(-10, 50, 60, 90);   /* reaches out of the canvas at the corner */
    rects[2] = lnv_rect(0, 0, FT_W, FT_H);
    rects[3] = lnv_rect(100, 0, 60, 9);     /* a bar at the border, thinner than the blur */
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < sizeof(sigmas) / sizeof(sigmas[0]); ++i) {
        LnvFilterOp ops[2];
        Ref scene = bd_scene(), glass = bd_blurred(scene, sigmas[i]);
        ops[0] = lnv_filter_blur(sigmas[i]);
        ops[1] = lnv_filter_saturate(1.6f);
        ref_matrix(glass, ops[1].u.matrix.m);
        for (j = 0u; j < 4u; ++j) {
            LnvCanvasBackdrop b = bd_glass(rects[j], ops, 2u);
            Ref want = bd_copy(scene);
            char what[64];
            snprintf(what, sizeof(what), "sigma %.1f rect %u", (double)sigmas[i], (unsigned)j);
            bd_apply(want, glass, rects[j], 0.0f, 1.0f);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b));
            ft_read(&f);
            bd_compare(&f, want, 4, what);
            free(want.p);
        }
        free(glass.p);
        free(scene.p);
    }
    ft_destroy(&f);
}

/* A tile mode makes the blur repeat the rectangle's own edge: what is outside does not shine in. */
static void run_backdrop_tile_modes(LnvGpuBackend backend)
{
    static const float sigmas[] = {2.0f, 7.0f, 16.0f};
    LnvRect rect = lnv_rect(56, 34, 62, 44);
    FtFx f;
    LnvFilterTileMode mode;
    uint32_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (mode = LNV_FILTER_TILE_CLAMP; mode <= LNV_FILTER_TILE_REPEAT; ++mode) {
        for (i = 0u; i < 3u; ++i) {
            LnvFilterOp op = lnv_filter_blur(sigmas[i]);
            LnvCanvasBackdrop b = bd_glass(rect, &op, 1u);
            Ref want = bd_scene(), glass = bd_copy(want);
            char what[64];
            snprintf(what, sizeof(what), "tile mode %u sigma %.0f", (unsigned)mode, (double)sigmas[i]);
            op.u.blur.tile_mode = mode;
            ref_tile(glass, mode, 56, 34, 62, 44);
            ref_blur_to(glass, sigmas[i], sigmas[i], 0);
            bd_apply(want, glass, rect, 0.0f, 1.0f);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b));
            ft_read(&f);
            bd_compare(&f, want, 3, what);
            free(glass.p);
            free(want.p);
        }
    }
    ft_destroy(&f);
}

/* Two panes that overlap, with something drawn between them: the upper one shows the lower one blurred. */
static void bd_draw_stacked(LnvCanvas *c, void *user)
{
    const LnvCanvasBackdrop *b = (const LnvCanvasBackdrop *)user;
    LnvPaint ink = lnv_paint_solid(lnv_color8(250u, 220u, 40u, 255u));
    ft_content(c, NULL);
    lnv_canvas_draw_backdrop(c, &b[0]);
    lnv_canvas_fill_rect(c, lnv_rect(70, 44, 12, 40), &ink);
    lnv_canvas_push_opacity(c, 0.5f);
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);   /* does not apply to a backdrop */
    lnv_canvas_draw_backdrop(c, &b[1]);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static void run_backdrop_stacked(LnvGpuBackend backend)
{
    LnvFilterOp ops[2];
    LnvCanvasBackdrop b[2];
    Ref want, glass;
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    ops[0] = lnv_filter_blur(6.0f);
    ops[1] = lnv_filter_blur(3.0f);
    b[0] = bd_glass(lnv_rect(30, 20, 60, 50), &ops[0], 1u);
    b[0].radii = lnv_corner_radii(14.0f);
    b[1] = bd_glass(lnv_rect(60, 40, 70, 60), &ops[1], 1u);
    b[1].radii = lnv_corner_radii(9.0f);
    b[1].opacity = 0.8f;
    want = bd_scene();
    glass = bd_blurred(want, 6.0f);
    bd_apply(want, glass, b[0].rect, 14.0f, 1.0f);
    free(glass.p);
    ref_rect(want, 70, 44, 12, 40, lnv_color8(250u, 220u, 40u, 255u));
    glass = bd_blurred(want, 3.0f);
    bd_apply(want, glass, b[1].rect, 9.0f, 0.4f);
    free(glass.p);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_stacked, b));
    ft_read(&f);
    bd_compare(&f, want, 4, "stacked");
    free(want.p);
    ft_destroy(&f);
}

/* What is around the second half of the scene and the glass. */
enum {
    BD_DIRECT, BD_PLAIN, BD_PLAIN_TWICE, BD_CLIP_NESTED,   /* the glass sees the whole canvas */
    BD_OPACITY, BD_FILTERED, BD_BLEND,                     /* it sees only the layer it is in */
    BD_SIBLING_DIRECT, BD_SIBLING,                         /* after another layer; directly, or in a plain layer */
    BD_BLENDS_OUTSIDE, BD_BLENDS   /* items blend with the plain layer they are in; the glass after it, or inside */
};

typedef struct BdNest {
    int mode;
    LnvCanvasBlend blend;     /* BD_BLENDS */
    LnvCanvasBackdrop glass;
} BdNest;

static LnvPathData bd_polygon(const LnvVec2 *points)   /* four corners */
{
    static const LnvPathVerb v[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    LnvPathData d;
    memset(&d, 0, sizeof(d));
    d.verbs = v;
    d.verb_count = 5u;
    d.points = points;
    d.point_count = 4u;
    return d;
}

static void bd_draw_nested(LnvCanvas *c, void *user)
{
    static const LnvVec2 p1[4] = {{4, 3}, {156, 3}, {156, 117}, {4, 117}}, p2[4] = {{20, 10}, {150, 10}, {150, 110}, {20, 110}};
    const BdNest *n = (const BdNest *)user;
    LnvFilterOp grey = lnv_filter_saturate(0.0f);
    LnvPaint a = lnv_paint_solid(lnv_color8(20u, 90u, 210u, 255u)), b = lnv_paint_solid(lnv_color8(250u, 160u, 20u, 200u));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int pops = 0;
    ft_content(c, NULL);
    if (n->mode == BD_SIBLING || n->mode == BD_SIBLING_DIRECT) {   /* its texture is part of what the glass shows */
        l.opacity = 0.6f;
        l.bounds = lnv_rect(60, 20, 60, 70);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(64, 24, 30, 60), &a);
        lnv_canvas_pop(c);
        l = lnv_canvas_layer_default();
    }
    if (n->mode == BD_PLAIN_TWICE) {
        l.bounds = lnv_rect(10, 6, 140, 108);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(40, 80, 60, 9), &a);
        ++pops;
    }
    if (n->mode == BD_BLENDS || n->mode == BD_BLENDS_OUTSIDE) {
        l.bounds = lnv_rect(10, 6, 140, 108);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, lnv_rect(40, 60, 60, 20), &a);
        lnv_canvas_push_blend(c, n->blend);
        lnv_canvas_fill_rect(c, lnv_rect(72, 34, 24, 50), &b);
        l.bounds = lnv_rect(30, 10, 100, 90);
        lnv_canvas_pop(c);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_push_blend(c, n->blend);
        lnv_canvas_fill_rect(c, lnv_rect(54, 40, 50, 14), &b);
        lnv_canvas_pop(c);
        if (n->mode == BD_BLENDS) lnv_canvas_draw_backdrop(c, &n->glass);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);
        if (n->mode == BD_BLENDS_OUTSIDE) lnv_canvas_draw_backdrop(c, &n->glass);
        return;
    }
    if (n->mode == BD_CLIP_NESTED) {
        LnvPathData d1 = bd_polygon(p1), d2 = bd_polygon(p2);
        lnv_canvas_push_clip_path(c, &d1, LNV_FILL_NONZERO);
        lnv_canvas_push_clip_path(c, &d2, LNV_FILL_NONZERO);
        pops = 2;
    } else if (n->mode != BD_DIRECT && n->mode != BD_SIBLING_DIRECT) {
        l.bounds = lnv_rect(22, 14, 120, 94);
        if (n->mode == BD_OPACITY) l.opacity = 0.5f;
        if (n->mode == BD_BLEND) l.blend = LNV_CANVAS_BLEND_ADD;
        if (n->mode == BD_FILTERED) {
            l.filters = &grey;
            l.filter_count = 1u;
        }
        lnv_canvas_push_layer(c, &l);
        ++pops;
    }
    lnv_canvas_fill_rect(c, lnv_rect(72, 34, 24, 50), &b);
    lnv_canvas_draw_backdrop(c, &n->glass);
    while (pops-- > 0) lnv_canvas_pop(c);
}

static void run_backdrop_root(LnvGpuBackend backend)
{
    static const int same[6][2] = {{BD_DIRECT, BD_PLAIN}, {BD_DIRECT, BD_CLIP_NESTED}, {BD_SIBLING_DIRECT, BD_SIBLING},
                                   {BD_BLENDS_OUTSIDE, BD_BLENDS}, {BD_BLENDS_OUTSIDE, BD_BLENDS}, {BD_BLENDS_OUTSIDE, BD_BLENDS}};
    static const LnvCanvasBlend blends[3] = {LNV_CANVAS_BLEND_ADD, LNV_CANVAS_BLEND_SCREEN, LNV_CANVAS_BLEND_MULTIPLY};
    unsigned char *direct = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    LnvFilterOp op = lnv_filter_blur(6.0f), grey = lnv_filter_saturate(0.0f);
    LnvRect rect = lnv_rect(50, 28, 64, 60);
    BdNest n;
    FtFx f;
    int i, j, k, x = 0, y = 0;
    LNV_REQUIRE(direct != NULL);
    memset(&n, 0, sizeof(n));
    n.glass = bd_glass(rect, &op, 1u);
    n.glass.radii = lnv_corner_radii(8.0f);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        /* Seen through: a layer that only groups, and the ones that nested path clips make. */
        for (i = 0; i < 6; ++i) {
            int d;
            n.blend = i < 3 ? LNV_CANVAS_BLEND_NORMAL : blends[i - 3];
            n.mode = same[i][0];
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_nested, &n));
            ft_read(&f);
            memcpy(direct, f.px, (size_t)FT_PITCH * FT_H);
            n.mode = same[i][1];
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_nested, &n));
            ft_read(&f);
            d = bd_difference(direct, f.px, &x, &y);
            if (d > 2) lnv_test_failf(__FILE__, __LINE__, "nesting %d (blend %u) differs by %d at (%d,%d)", same[i][1], (unsigned)n.blend, d, x, y);
        }
        {   /* two plain layers, each with content of its own */
            Ref want = bd_scene(), glass;
            ref_rect(want, 40, 80, 60, 9, lnv_color8(20u, 90u, 210u, 255u));
            ref_rect(want, 72, 34, 24, 50, lnv_color8(250u, 160u, 20u, 200u));
            glass = bd_blurred(want, 6.0f);
            bd_apply(want, glass, rect, 8.0f, 1.0f);
            n.mode = BD_PLAIN_TWICE;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_nested, &n));
            ft_read(&f);
            bd_compare(&f, want, 4, "two plain layers");
            free(glass.p);
            free(want.p);
        }
        /* A layer with an effect of its own is all the glass sees. Its content is replaced, not covered: the sharp
         * original must not show through the translucent result. Blurs end at the layer's edge like at the canvas'. */
        for (i = BD_OPACITY; i <= BD_BLEND; ++i) {
            Ref want = bd_scene(), layer = ref_new(), glass;
            float keep_all = i == BD_BLEND ? 1.0f : 0.0f, op_l = i == BD_OPACITY ? 0.5f : 1.0f;
            char what[32];
            snprintf(what, sizeof(what), "root %d", i);
            ref_rect(layer, 72, 34, 24, 50, lnv_color8(250u, 160u, 20u, 200u));
            glass = bd_copy(layer);
            ref_tile(glass, LNV_FILTER_TILE_CLAMP, 22, 14, 120, 94);
            ref_blur_to(glass, 6.0f, 6.0f, 0);
            bd_apply(layer, glass, rect, 8.0f, 1.0f);
            if (i == BD_FILTERED) ref_matrix(layer, grey.u.matrix.m);
            for (k = 0; k < FT_RW * FT_RH; ++k) {
                const float *s = layer.p + (size_t)k * 4u;
                float *d = want.p + (size_t)k * 4u, keep = keep_all > 0.0f ? 1.0f : 1.0f - s[3] * op_l;
                for (j = 0; j < 4; ++j) d[j] = ft_unit(s[j] * op_l + d[j] * keep);
            }
            n.mode = i;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_nested, &n));
            ft_read(&f);
            bd_compare(&f, want, 4, what);
            free(glass.p);
            free(layer.p);
            free(want.p);
        }
        ft_destroy(&f);
    }
    free(direct);
}

typedef struct BdClip {
    int mode;   /* 0 = none, 1 = rectangle, 2 = rounded rectangle, 3 = path, 4 = path inside a rounded rectangle,
                 * 5 = rounded rectangle inside a larger one, which takes a texture of its own */
    LnvCanvasBackdrop glass;
} BdClip;

static void bd_draw_clipped(LnvCanvas *c, void *user)
{
    static const LnvVec2 pts[4] = {{44, 26}, {94, 26}, {94, 64}, {44, 64}};
    const BdClip *k = (const BdClip *)user;
    LnvPathData d = bd_polygon(pts);
    int pops = 0;
    ft_content(c, NULL);
    if (k->mode == 1) {
        lnv_canvas_push_clip_rect(c, lnv_rect(44, 26, 50, 38));
        ++pops;
    }
    if (k->mode == 5) {
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(36, 18, 70, 56), lnv_corner_radii(9.0f));
        ++pops;
    }
    if (k->mode == 2 || k->mode >= 4) {
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(44, 26, 50, 38), lnv_corner_radii(6.0f));
        ++pops;
    }
    if (k->mode == 3 || k->mode == 4) {
        lnv_canvas_push_clip_path(c, &d, LNV_FILL_NONZERO);
        ++pops;
    }
    lnv_canvas_draw_backdrop(c, &k->glass);
    while (pops-- > 0) lnv_canvas_pop(c);
}

/* A clip limits where the glass shows, not what it shows. */
static void run_backdrop_clip(LnvGpuBackend backend)
{
    LnvFilterOp op;
    Ref scene, glass;
    BdClip k;
    FtFx f;
    int i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    scene = bd_scene();
    glass = bd_blurred(scene, 8.0f);
    op = lnv_filter_blur(8.0f);
    k.glass = bd_glass(lnv_rect(30, 30, 100, 70), &op, 1u);
    for (i = 0; i <= 5; ++i) {
        Ref want = bd_copy(scene);
        char what[32];
        snprintf(what, sizeof(what), "clip %d", i);
        if (i == 0) {
            bd_apply(want, glass, k.glass.rect, 0.0f, 1.0f);
        } else {   /* the rounded corners are those of the clip; the glass begins at y = 30 */
            Ref cut = bd_copy(scene);
            bd_apply(cut, glass, k.glass.rect, 0.0f, 1.0f);
            bd_apply(want, cut, lnv_rect(44, 26, 50, 38), i == 2 || i >= 4 ? 6.0f : 0.0f, 1.0f);
            free(cut.p);
        }
        k.mode = i;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_clipped, &k));
        ft_read(&f);
        bd_compare(&f, want, 4, what);
        free(want.p);
    }
    free(glass.p);
    free(scene.p);
    ft_destroy(&f);
}

typedef struct BdXform {
    LnvMat3 m;
    LnvCanvasBackdrop glass;
    float scale;
} BdXform;

static void bd_draw_xform(LnvCanvas *c, void *user)
{
    const BdXform *t = (const BdXform *)user;
    LnvMat3 back = lnv_mat3_scale(1.0f / t->scale, 1.0f / t->scale);
    lnv_canvas_push_transform(c, &back);   /* the scene in pixels, whatever the content scale */
    ft_content(c, NULL);
    lnv_canvas_pop(c);
    lnv_canvas_push_transform(c, &t->m);
    lnv_canvas_draw_backdrop(c, &t->glass);
    lnv_canvas_pop(c);
}

/* The rectangle, its corners and the lengths of the filters follow the transform and the content scale. */
static void run_backdrop_transform(LnvGpuBackend backend)
{
    LnvFilterOp op = lnv_filter_blur(4.0f);
    Ref scene, glass, want;
    BdXform t;
    FtFx f;
    int x, y, k, worst = 0;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    scene = bd_scene();
    t.scale = 1.0f;
    t.m = lnv_mat3_mul(lnv_mat3_translate(30, 10), lnv_mat3_scale(2.0f, 2.0f));
    t.glass = bd_glass(lnv_rect(5, 5, 40, 30), &op, 1u);
    t.glass.radii = lnv_corner_radii(6.0f);
    glass = bd_blurred(scene, 8.0f);
    want = bd_copy(scene);
    bd_apply(want, glass, lnv_rect(40, 20, 80, 60), 12.0f, 1.0f);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_xform, &t));
    ft_read(&f);
    bd_compare(&f, want, 4, "scaled");
    t.scale = 2.0f;
    t.m = lnv_mat3_translate(15, 5);
    LNV_CHECK_OK(ft_render(&f, 2.0f, ft_bg, bd_draw_xform, &t));
    ft_read(&f);
    bd_compare(&f, want, 4, "content scale 2");
    free(want.p);
    free(glass.p);
    t.scale = 1.25f;
    t.m = lnv_mat3_translate(12, 4);
    t.glass.rect = lnv_rect(20, 12, 48, 40);   /* 40, 20, 60, 50 */
    glass = bd_blurred(scene, 5.0f);
    want = bd_copy(scene);
    bd_apply(want, glass, lnv_rect(40, 20, 60, 50), 7.5f, 1.0f);
    LNV_CHECK_OK(ft_render(&f, 1.25f, ft_bg, bd_draw_xform, &t));
    ft_read(&f);
    bd_compare(&f, want, 4, "content scale 1.25");
    free(want.p);
    free(glass.p);
    /* A quarter turn swaps the sigmas. */
    t.scale = 1.0f;
    t.m = lnv_mat3_mul(lnv_mat3_translate(80, 60), lnv_mat3_rotate(1.57079632679f));
    t.glass.rect = lnv_rect(-30, -40, 60, 80);
    t.glass.radii = lnv_corner_radii(0.0f);
    op.u.blur.sigma_x = 7.0f;
    op.u.blur.sigma_y = 0.0f;
    glass = bd_copy(scene);
    ref_tile(glass, LNV_FILTER_TILE_CLAMP, 0, 0, FT_W, FT_H);
    ref_blur_to(glass, 0.0f, 7.0f, 0);
    want = bd_copy(scene);
    bd_apply(want, glass, lnv_rect(40, 30, 80, 60), 0.0f, 1.0f);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_xform, &t));
    ft_read(&f);
    bd_compare(&f, want, 4, "quarter turn");
    free(want.p);
    free(glass.p);
    /* Turned by 30 degrees: the shape turns, the picture in it does not. */
    t.m = lnv_mat3_mul(lnv_mat3_translate(80, 60), lnv_mat3_rotate(0.5235987756f));
    t.glass.rect = lnv_rect(-35, -25, 70, 50);
    t.glass.radii = lnv_corner_radii(10.0f);
    op = lnv_filter_blur(5.0f);
    glass = bd_blurred(scene, 5.0f);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_xform, &t));
    ft_read(&f);
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            float px = (float)x + 0.5f - 80.0f, py = (float)y + 0.5f - 60.0f, cs = 0.8660254f, sn = 0.5f;
            float d = bd_distance(t.glass.rect, 10.0f, px * cs + py * sn, py * cs - px * sn);
            const float *s = ref_at(d < 0.0f ? glass : scene, x + FT_PAD, y + FT_PAD);
            if (fabsf(d) < 1.0f) continue;   /* the smoothed edge */
            for (k = 0; k < 3; ++k) {
                int e = abs((int)f.px[(size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k] - (int)(255.0f * ft_unit(s[k]) + 0.5f));
                if (e > worst) worst = e;
            }
        }
    }
    if (worst > 4) lnv_test_failf(__FILE__, __LINE__, "turned glass is off by %d", worst);
    free(glass.p);
    free(scene.p);
    ft_destroy(&f);
}

/* Every kind of item, some under clips or in layers, then panes with a filter that changes next to nothing: the
 * picture must stay the same. */
typedef struct BdItems {
    LnvRender2DShader shader;
    LnvGpuTexture tex;
    LnvGpuYuvFrame yuv;
    LnvFilterOp op;
    int glass;        /* panes of a 3 x 2 grid to draw: -1 = none, 0..5 = this one, 6 = all; from 7 on a small one */
    bool layer;       /* all of it in a translucent layer that begins away from the corner of the canvas */
    LnvMat3 m;
} BdItems;

static void bd_draw_items(LnvCanvas *c, void *user)
{
    static const LnvPathVerb v[4] = {LNV_PATH_MOVE_TO, LNV_PATH_QUAD_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    static const LnvVec2 pts[4] = {{60, 8}, {110, 20}, {96, 52}, {58, 50}}, clip_pts[4] = {{12, 66}, {80, 58}, {76, 112}, {8, 108}};
    static const float params[8] = {0.9f, 0.25f, 0.1f, 1.0f, 0.5f, 2.0f, 1.8f, 1.0f};
    const BdItems *t = (const BdItems *)user;
    LnvPaint ink = lnv_paint_solid(lnv_color8(200u, 40u, 30u, 255u)), soft = lnv_paint_solid(lnv_color8(20u, 90u, 210u, 150u)), grad;
    LnvGradientStop stops[2];
    LnvStroke stroke;
    LnvBoxShadow far_shadow;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvFilterOp shadow = lnv_filter_drop_shadow(lnv_vec2(3, 4), 3.0f, lnv_color8(0u, 0u, 0u, 200u));
    LnvPathData path, clip = bd_polygon(clip_pts);
    int i;
    memset(&path, 0, sizeof(path));
    path.verbs = v;
    path.verb_count = 4u;
    path.points = pts;
    path.point_count = 4u;
    stops[0].offset = 0.0f;
    stops[0].color = lnv_color8(250u, 200u, 20u, 255u);
    stops[1].offset = 1.0f;
    stops[1].color = lnv_color8(30u, 10u, 120u, 255u);
    memset(&grad, 0, sizeof(grad));
    grad.kind = LNV_PAINT_LINEAR_GRADIENT;
    grad.p0 = lnv_vec2(4, 4);
    grad.p1 = lnv_vec2(54, 44);
    grad.stops = stops;
    grad.stop_count = 2u;
    memset(&stroke, 0, sizeof(stroke));
    stroke.width = 3.0f;
    if (t->layer) {
        LnvCanvasLayer all = lnv_canvas_layer_default();
        all.bounds = lnv_rect(9, 13, 143, 101);
        all.opacity = 0.7f;
        lnv_canvas_push_layer(c, &all);
    }
    lnv_canvas_push_transform(c, &t->m);
    lnv_canvas_fill_rounded_rect(c, lnv_rect(4, 4, 50, 40), lnv_corner_radii(9.0f), &grad);
    lnv_canvas_fill_path(c, &path, LNV_FILL_NONZERO, &soft);
    lnv_canvas_stroke_ellipse(c, lnv_rect(20, 20, 60, 30), &stroke, &ink);
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(112, 6, 44, 46), lnv_corner_radii(12.0f));
    lnv_canvas_draw_custom(c, lnv_rect(108, 2, 50, 54), t->shader, params, t->tex, t->tex);
    lnv_canvas_pop(c);
    lnv_canvas_push_clip_path(c, &clip, LNV_FILL_NONZERO);
    /* 5 x 8 pixels per texel: no pixel centre lies on the border of two, where nearest sampling may go either way. */
    lnv_canvas_draw_yuv(c, &t->yuv, lnv_rect(4, 54, 40, 64), lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_NEAREST);
    lnv_canvas_draw_texture(c, t->tex, NULL, lnv_rect(44, 54, 40, 62), lnv_color8(255u, 230u, 200u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
    lnv_canvas_pop(c);
    l.bounds = lnv_rect(84, 60, 66, 50);
    l.opacity = 0.8f;
    l.filters = &shadow;
    l.filter_count = 1u;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_ellipse(c, lnv_rect(90, 66, 50, 36), &ink);
    lnv_canvas_pop(c);
    memset(&far_shadow, 0, sizeof(far_shadow));
    far_shadow.offset = lnv_vec2(118, -40);   /* far from the rectangle that casts it */
    far_shadow.blur = 5.0f;
    far_shadow.color = lnv_color8(90u, 0u, 60u, 220u);
    lnv_canvas_draw_box_shadow(c, lnv_rect(14, 92, 16, 12), lnv_corner_radii(3.0f), &far_shadow);
    lnv_canvas_push_clip_rect(c, lnv_rect(72, 40, 60, 30));
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
    lnv_canvas_fill_rect(c, lnv_rect(60, 30, 100, 60), &soft);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
    for (i = 0; i < 6; ++i) {
        LnvCanvasBackdrop b = bd_glass(lnv_rect((float)(3 + 53 * (i % 3)), (float)(5 + 57 * (i / 3)), 49, 51), &t->op, 1u);
        b.radii = lnv_corner_radii(7.0f);
        if (t->glass == i || t->glass == 6) lnv_canvas_draw_backdrop(c, &b);
    }
    if (t->glass > 6) {
        LnvCanvasBackdrop b = bd_glass(lnv_rect((float)((t->glass * 23) % 146), (float)((t->glass * 37) % 107), 13, 12), &t->op, 1u);
        if (t->glass == 61) b.rect = lnv_rect(9, 72, 13, 12);   /* the left and the right side of the video */
        if (t->glass == 62) b.rect = lnv_rect(29, 94, 13, 12);
        lnv_canvas_draw_backdrop(c, &b);
    }
    if (t->layer) lnv_canvas_pop(c);
}

static void run_backdrop_items(LnvGpuBackend backend)
{
    static const LnvGpuFormat formats[2] = {LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB};
    unsigned char *plain = (unsigned char *)malloc((size_t)FT_PITCH * FT_H), texels[8 * 8 * 4];
    int fi, turn, i, x = 0, y = 0;
    LNV_REQUIRE(plain != NULL);
    for (i = 0; i < 64; ++i) {
        texels[i * 4 + 0] = (unsigned char)(i * 4);
        texels[i * 4 + 1] = (unsigned char)(255 - i * 3);
        texels[i * 4 + 2] = (unsigned char)((i & 1) * 200);
        texels[i * 4 + 3] = 255u;
    }
    for (fi = 0; fi < 2; ++fi) {
        LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS];
        LnvRender2DShaderDesc sd;
        BdItems t;
        FtFx f;
        if (!ft_init(&f, backend, formats[fi])) break;
        memset(&t, 0, sizeof(t));
        lnv_r2d_custom_shader_r2d_test_custom(frags, &sd);
        LNV_CHECK_OK(lnv_render2d_shader_create(f.r2d, &sd, &t.shader));
        t.tex = ft_table_texture(&f, texels, 8u, 8u);
        t.yuv.size = (uint32_t)sizeof(t.yuv);
        t.yuv.planes[0] = t.tex;
        t.yuv.plane_count = 1u;
        t.yuv.layout = LNV_YUV_LAYOUT_RGBA8;
        t.yuv.width = 8u;
        t.yuv.height = 8u;
        t.op = lnv_filter_gain_offset(1.0f, 0.0002f);   /* exactly nothing would be skipped */
        for (turn = 0; turn < 3; ++turn) {
            t.layer = turn == 2;
            t.m = turn != 1 ? lnv_mat3_identity() : lnv_mat3_mul(lnv_mat3_translate(14, -8), lnv_mat3_rotate(0.12f));
            t.glass = -1;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_items, &t));
            ft_read(&f);
            memcpy(plain, f.px, (size_t)FT_PITCH * FT_H);
            for (i = 0; i <= (fi == 0 ? 62 : 6); ++i) {   /* small panes: most items lie outside, some only just */
                LnvRender2DStats st = lnv_render2d_stats_init();
                int d;
                t.glass = i;
                LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_items, &t));
                lnv_render2d_stats(f.r2d, &st);
                LNV_CHECK(st.filter_passes >= (i == 6 ? 12u : 2u));
                ft_read(&f);
                d = bd_difference(plain, f.px, &x, &y);
                if (d > (fi == 0 ? 2 : 5)) {   /* some GL drivers write sRGB one level off, in every pass and blend */
                    lnv_test_failf(__FILE__, __LINE__, "format %d turn %d pane %d changes the picture by %d at (%d,%d)", fi, turn, i, d, x, y);
                }
            }
        }
        lnv_gpu_texture_destroy(f.dev, t.tex);
        lnv_render2d_shader_destroy(f.r2d, t.shader);
        ft_destroy(&f);
    }
    free(plain);
}

/* A canvas that is itself translucent (a window without a background): the glass replaces what is there. */
static void run_backdrop_translucent(LnvGpuBackend backend)
{
    static const unsigned char alphas[3] = {0u, 128u, 255u};
    LnvRect rect = lnv_rect(40, 24, 70, 60);
    LnvColor8 dark = lnv_color8(0u, 0u, 0u, 200u);
    unsigned char same[256 * 4];
    LnvGpuTexture curves;
    FtFx f;
    int i, k, x, y;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 256 * 4; ++i) same[i] = (unsigned char)(i / 4);
    curves = ft_table_texture(&f, same, 256u, 1u);
    for (i = 0; i < 3; ++i) {
        LnvColor8 clear = lnv_color8(230u, 180u, 90u, alphas[i]);
        LnvFilterOp ops[2];
        LnvCanvasBackdrop b;
        Ref scene = ref_new(), glass, want;
        char what[48];
        ref_rect(scene, 0, 0, FT_W, FT_H, clear);
        ref_content(scene);
        ops[0] = lnv_filter_blur(6.0f);
        ops[1] = lnv_filter_drop_shadow(lnv_vec2(4, 4), 3.0f, dark);
        b = bd_glass(rect, ops, 1u);
        b.radii = lnv_corner_radii(10.0f);
        b.opacity = 0.75f;
        glass = bd_blurred(scene, 6.0f);
        want = bd_copy(scene);
        bd_apply(want, glass, rect, 10.0f, 0.75f);
        for (k = 0; k < 2; ++k) {   /* a table that changes nothing does not turn it into an overlay */
            snprintf(what, sizeof(what), "clear alpha %d%s", (int)alphas[i], k == 0 ? "" : ", curves");
            LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bd_draw_simple, &b));
            ft_read(&f);
            bd_compare(&f, want, 4, what);
            ops[1] = lnv_filter_color_lut(curves, LNV_FILTER_LUT_CURVES);
            b.filter_count = 2u;
        }
        ops[1] = lnv_filter_drop_shadow(lnv_vec2(4, 4), 3.0f, dark);
        free(want.p);
        /* A chain that makes the backdrop translucent on purpose is drawn over the original. */
        ref_shadow(glass, LNV_FILTER_DROP_SHADOW, 4, 4, 3.0f, 0, dark, false);
        want = bd_copy(scene);
        b.filter_count = 2u;
        b.opacity = 1.0f;
        b.radii = lnv_corner_radii(0.0f);
        for (y = 24; y < 84; ++y) {
            for (x = 40; x < 110; ++x) {
                const float *s = ref_at(glass, x + FT_PAD, y + FT_PAD);
                float *d = ref_at(want, x + FT_PAD, y + FT_PAD), keep = 1.0f - s[3];
                for (k = 0; k < 4; ++k) d[k] = s[k] + d[k] * keep;
            }
        }
        snprintf(what, sizeof(what), "clear alpha %d, shadow", (int)alphas[i]);
        LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bd_draw_simple, &b));
        ft_read(&f);
        bd_compare(&f, want, 4, what);
        free(want.p);
        free(glass.p);
        free(scene.p);
    }
    lnv_gpu_texture_destroy(f.dev, curves);
    ft_destroy(&f);
}

/* A second canvas on a target that already has a picture: only what it draws itself is behind its glass. */
static void bd_draw_glass_only(LnvCanvas *c, void *user) { lnv_canvas_draw_backdrop(c, (const LnvCanvasBackdrop *)user); }

typedef struct BdAdd {
    LnvCanvasBackdrop glass, blur;
    LnvCanvasGlass thick;
    LnvGpuTexture picture;    /* second frame: show this instead */
} BdAdd;

static void bd_draw_add(LnvCanvas *c, void *user)
{
    const BdAdd *a = (const BdAdd *)user;
    LnvPaint p = lnv_paint_solid(lnv_color8(50u, 60u, 70u, 255u));
    if (a->picture.id != 0u) {
        lnv_canvas_draw_texture(c, a->picture, NULL, lnv_rect(0, 0, FT_W, FT_H), lnv_color8(255u, 255u, 255u, 255u),
                                LNV_CANVAS_SAMPLING_NEAREST);
        return;
    }
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, FT_W, FT_H), &p);
    lnv_canvas_pop(c);
    lnv_canvas_draw_backdrop(c, &a->glass);
    lnv_canvas_draw_backdrop(c, &a->blur);
    lnv_canvas_draw_glass(c, &a->thick);
}

/* The two places where a backdrop must not take the numbers in the canvas as they are. */
static void run_backdrop_alpha(LnvGpuBackend backend)
{
    const LnvGpuFormatFeatures need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                      LNV_GPU_FORMAT_FEATURE_FILTERABLE | LNV_GPU_FORMAT_FEATURE_SAMPLED;
    LnvColor8 clear = lnv_color8(230u, 180u, 90u, 128u);
    LnvFilterOp ops[2];
    LnvCanvasBackdrop b;
    Ref want = ref_new();
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(want.p);
        return;
    }
    /* Shrinking shapes takes the least alpha around: beyond the border of a translucent canvas that is not 0. */
    ops[0] = lnv_filter_blur(0.0f);
    ops[0].kind = LNV_FILTER_MORPHOLOGY;
    ops[0].u.morphology.radius_x = -5.0f;
    ops[0].u.morphology.radius_y = -3.0f;
    b = bd_glass(lnv_rect(-4, -4, FT_W + 8, FT_H + 8), ops, 1u);
    LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bd_draw_glass_only, &b));
    ft_read(&f);
    ref_rect(want, 0, 0, FT_W, FT_H, clear);
    bd_compare(&f, want, 1, "eroded border");
    free(want.p);
    /* In a float canvas, adding opaque colours makes an alpha of 2. */
    if ((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & need) == need) {
        LnvGpuTextureDesc td;
        LnvGpuTexture rt8 = f.rt, rt16;
        BdAdd a;
        LnvGlassShape shape;
        memset(&a, 0, sizeof(a));
        shape.rect = lnv_rect(20, 95, 120, 20);   /* liquid glass that adds nothing of its own: also no change */
        shape.radii = lnv_corner_radii(6.0f);
        a.thick = lnv_canvas_glass_default();
        a.thick.shapes = &shape;
        a.thick.shape_count = 1u;
        a.thick.bevel = 6.0f;
        a.thick.tint.a = a.thick.highlight.a = a.thick.shadow.a = 0u;
        ops[0] = lnv_filter_blur(4.0f);
        ops[1] = lnv_filter_gain_offset(1.0f, 0.1f);
        a.glass = bd_glass(lnv_rect(20, 20, 50, 70), ops, 2u);
        a.blur = bd_glass(lnv_rect(90, 20, 50, 70), ops, 1u);   /* changes nothing: the canvas has one colour */
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
        td.width = FT_W;
        td.height = FT_H;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt16) == LNV_OK);
        f.rt = rt16;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(100u, 100u, 100u, 255u), bd_draw_add, &a));
        f.rt = rt8;
        a.picture = rt16;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), bd_draw_add, &a));
        ft_read(&f);
        want = ref_new();
        /* A float canvas holds linear light, and the filter adds 0.1 to the sRGB values: encode(linear(100) + linear(50))
         * is 0.436, 0.536 is 0.249 in linear light, which the second frame shows as it is. */
        ref_rect(want, 0, 0, FT_W, FT_H, lnv_color8(41u, 44u, 48u, 255u));
        ref_rect(want, 20, 20, 50, 70, lnv_color8(64u, 68u, 73u, 255u));
        bd_compare(&f, want, 2, "alpha beyond 1");
        free(want.p);
        lnv_gpu_texture_destroy(f.dev, rt16);
    }
    ft_destroy(&f);
}

static void run_backdrop_load(LnvGpuBackend backend)
{
    LnvFilterOp op = lnv_filter_blur(5.0f);
    LnvCanvasBackdrop b = bd_glass(lnv_rect(40, 24, 70, 60), &op, 1u);
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    Ref own, want;
    FtShapes shapes;
    FtFx f;
    int x, y, k;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    shapes.op = op;
    shapes.bounds = lnv_rect(0, 0, 0, 0);
    shapes.alpha = 255u;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_draw_shapes, &shapes));
    ft_read(&f);
    want = ref_new();
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            for (k = 0; k < 4; ++k) {
                ref_at(want, x + FT_PAD, y + FT_PAD)[k] = (float)f.px[(size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k] / 255.0f;
            }
        }
    }
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_LOAD;
    t.clear_color = lnv_color8(250u, 10u, 60u, 128u);   /* unused: neither shown nor taken for a translucent canvas */
    t.content_scale = 1.0f;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_render2d_begin(f.r2d, &t, &c));
    bd_draw_simple(c, &b);
    LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    ft_read(&f);
    ref_content(want);
    own = ref_new();
    ref_content(own);
    ref_tile(own, LNV_FILTER_TILE_CLAMP, 0, 0, FT_W, FT_H);
    ref_blur(own, 5.0f, 5.0f);
    for (y = 24; y < 84; ++y) {
        for (x = 40; x < 110; ++x) {
            const float *s = ref_at(own, x + FT_PAD, y + FT_PAD);
            float *d = ref_at(want, x + FT_PAD, y + FT_PAD), keep = 1.0f - s[3];
            for (k = 0; k < 4; ++k) d[k] = s[k] + d[k] * keep;
        }
    }
    bd_compare(&f, want, 4, "over an earlier picture");
    free(own.p);
    free(want.p);
    ft_destroy(&f);
}

static LnvRect bd_grid_cell(int i) { return lnv_rect((float)(2 + 20 * (i % 8)), (float)(1 + 24 * (i / 8)), 12, 14); }

static void bd_draw_grid(LnvCanvas *c, void *user)
{
    LnvFilterOp op = lnv_filter_blur(3.0f);
    int i;
    LNV_UNUSED(user);
    ft_content(c, NULL);
    for (i = 0; i < 40; ++i) {
        LnvCanvasBackdrop b = bd_glass(bd_grid_cell(i), &op, 1u);
        lnv_canvas_draw_backdrop(c, &b);
    }
}

static void bd_draw_resize(LnvCanvas *c, void *user)
{
    int step = *(const int *)user;
    LnvFilterOp op = lnv_filter_blur(8.0f);
    LnvCanvasBackdrop b = bd_glass(lnv_rect(10, 10, (float)(20 + step), (float)(90 - step / 2)), &op, 1u);
    ft_content(c, NULL);
    lnv_canvas_draw_backdrop(c, &b);
}

/* Many panes, a pane that changes its size all the time, steady state, device loss, out of memory. */
typedef struct BdMany {
    LnvCanvasBackdrop glass;
    bool with_glass;
} BdMany;

/* Eighty batches, all in the left half: rectangles and paths take turns. */
static void bd_draw_many(LnvCanvas *c, void *user)
{
    const BdMany *k = (const BdMany *)user;
    LnvPaint a = lnv_paint_solid(lnv_color8(200u, 40u, 30u, 255u));
    LnvVec2 pts[4];
    int i;
    for (i = 0; i < 40; ++i) {
        float x = (float)(4 + 8 * (i % 8)), y = (float)(4 + 12 * (i / 8));
        LnvPathData d;
        pts[0] = lnv_vec2(x, y + 5);
        pts[1] = lnv_vec2(x + 6, y + 6);
        pts[2] = lnv_vec2(x + 5, y + 10);
        pts[3] = lnv_vec2(x + 1, y + 9);
        d = bd_polygon(pts);
        lnv_canvas_fill_rect(c, lnv_rect(x, y, 6, 4), &a);
        lnv_canvas_fill_path(c, &d, LNV_FILL_NONZERO, &a);
    }
    if (k->with_glass) lnv_canvas_draw_backdrop(c, &k->glass);
}

/* Nothing was left out of the last frame because there was no memory for the texture that it needs. */
static bool ft_nothing_lost(const LnvRender2D *r2d)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    lnv_render2d_stats(r2d, &st);
    return st.dropped_commands == 0u;
}

static void run_backdrop_resources(LnvGpuBackend backend)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvAllocStats a0, a1;
    LnvFilterOp ops[2];
    LnvCanvasBackdrop b;
    Ref want, glass, scene;
    FtFx f;
    int i;
    uint32_t pool = 0u;
    unsigned char *before = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    LNV_REQUIRE(before != NULL);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(before);
        return;
    }
    scene = bd_scene();
    want = bd_copy(scene);
    for (i = 0; i < 40; ++i) {   /* a pane sees the ones before it */
        glass = bd_blurred(want, 3.0f);
        bd_apply(want, glass, bd_grid_cell(i), 0.0f, 1.0f);
        free(glass.p);
    }
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_grid, NULL));
    ft_read(&f);
    bd_compare(&f, want, 4, "forty panes");
    free(want.p);
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK(st.filter_passes >= 80u);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    /* The 40 results wait for the main pass; everything before them is shared. */
    if (f.r2d->layer_pool_count > 46u) {
        lnv_test_failf(__FILE__, __LINE__, "40 panes need %u pooled textures", (unsigned)f.r2d->layer_pool_count);
    }
#endif
    for (i = 0; i < 120; ++i) {
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_resize, &i));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        if (i == 60) pool = f.r2d->layer_pool_count;
        if (i > 60 && f.r2d->layer_pool_count > pool + 4u) {
            lnv_test_failf(__FILE__, __LINE__, "resizing: %u pooled textures at step %d, %u at step 60",
                           (unsigned)f.r2d->layer_pool_count, i, (unsigned)pool);
            break;
        }
#endif
    }
    LNV_UNUSED(pool);

    {   /* what a pane cannot show is not drawn again for it */
        BdMany m;
        uint32_t plain;
        m.with_glass = false;
        ops[0] = lnv_filter_blur(3.0f);
        m.glass = bd_glass(lnv_rect(100, 20, 50, 60), ops, 1u);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_many, &m));
        lnv_render2d_stats(f.r2d, &st);
        plain = st.batches;
        LNV_CHECK(plain >= 80u);
        m.with_glass = true;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_many, &m));
        lnv_render2d_stats(f.r2d, &st);
        if (st.batches > plain + 8u) {
            lnv_test_failf(__FILE__, __LINE__, "a pane next to %u batches adds %u", (unsigned)plain, (unsigned)(st.batches - plain));
        }
        /* and nothing that it can show is missing: its borders move across those of the shapes */
        ops[0] = lnv_filter_gain_offset(1.0f, 0.0002f);
        for (i = -1; i < 8; ++i) {
            int x = 0, y = 0, d;
            m.with_glass = i >= 0;
            m.glass.rect = lnv_rect((float)(12 + i), (float)(9 + i), 30, 27);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_many, &m));
            ft_read(&f);
            if (i < 0) {
                memcpy(before, f.px, (size_t)FT_PITCH * FT_H);
                continue;
            }
            d = bd_difference(before, f.px, &x, &y);
            if (d > 2) lnv_test_failf(__FILE__, __LINE__, "pane %d changes the picture by %d at (%d,%d)", i, d, x, y);
        }
    }

    ops[0] = lnv_filter_blur(9.0f);
    ops[1] = lnv_filter_saturate(1.4f);
    b = bd_glass(lnv_rect(40, 24, 70, 60), ops, 2u);
    lnv_tracking_allocator_stats(&f.tracker, &a0);
    for (i = 0; i < 12; ++i) {
        if (i == 6) lnv_tracking_allocator_stats(&f.tracker, &a0);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    }
    lnv_tracking_allocator_stats(&f.tracker, &a1);
    LNV_CHECK_EQ_U64(a1.total_count, a0.total_count);

    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b));
    ft_read(&f);
    glass = bd_blurred(scene, 9.0f);
    ref_matrix(glass, ops[1].u.matrix.m);
    want = bd_copy(scene);
    bd_apply(want, glass, b.rect, 0.0f, 1.0f);
    bd_compare(&f, want, 4, "after a device loss");

    /* An error or the right picture, never a crash or a leak. */
    for (i = 0; i < 200; ++i) {
        LnvRender2DTarget t;
        LnvCanvas *c = NULL;
        LnvResult r;
        bool whole;
        lnv_render2d_destroy(f.r2d);   /* its pipelines and textures are made on the way; a new device each time is slow */
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = f.rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = ft_bg;
        t.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = lnv_render2d_begin(f.r2d, &t, &c);
        if (r == LNV_OK) {
            bd_draw_simple(c, &b);
            r = lnv_render2d_end(f.r2d, c, NULL);
        }
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        whole = r == LNV_OK && ft_nothing_lost(f.r2d);
        if (whole) {
            ft_read(&f);
            bd_compare(&f, want, 4, "with enough memory");
        }
        if (whole) break;
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
    }
    LNV_CHECK(i > 0 && i < 200);
    f.warnings = 0;
    ft_destroy(&f);
    free(want.p);
    free(glass.p);
    free(scene.p);
    free(before);
}


static void run_backdrop_validation(LnvGpuBackend backend)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvFilterOp op = lnv_filter_blur(4.0f), none = lnv_filter_blur(0.0f);
    LnvCanvasBackdrop good = bd_glass(lnv_rect(40, 24, 70, 60), &op, 1u), b;
    float nan_v = strtof("NAN", NULL), inf_v = strtof("INF", NULL);
    Ref scene;
    FtFx f;
    int i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    /* Nothing is created for applications that do not use it. */
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_content, NULL));
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_U64(f.r2d->backdrop_shader.ps.id, 0u);
#endif
#define BD_BAD(stmt)                                                                              \
    do {                                                                                          \
        b = good;                                                                                 \
        op = lnv_filter_blur(4.0f);                                                               \
        stmt;                                                                                     \
        LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b), LNV_ERR_INVALID_ARGUMENT); \
    } while (0)
    LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, NULL), LNV_ERR_INVALID_ARGUMENT);
    BD_BAD(b.size = 8u);
    BD_BAD(b.rect.x = nan_v);
    BD_BAD(b.rect.w = inf_v);
    BD_BAD(b.radii.top_left = nan_v);
    BD_BAD(b.opacity = nan_v);
    BD_BAD(b.opacity = 1.5f);
    BD_BAD(b.opacity = -0.5f);
    BD_BAD(b.filters = NULL);
    BD_BAD(op.kind = 99u);
    BD_BAD(op.u.blur.sigma_x = -1.0f);
#undef BD_BAD
    op = lnv_filter_blur(4.0f);
    b = good;
    b.filter_count = LNV_CANVAS_MAX_LAYER_FILTERS + 1u;
    LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b), LNV_ERR_LIMIT_EXCEEDED);

    /* Nothing to do: no pass, and the canvas stays as it is. */
    scene = bd_scene();
    for (i = 0; i < 8; ++i) {
        b = good;
        if (i == 0) b.filter_count = 0u;
        if (i == 1) b.opacity = 0.0f;
        if (i == 2) b.rect.w = 0.0f;
        if (i == 3) b.rect.h = -5.0f;
        if (i == 4) b.rect.x = 500.0f;
        if (i == 5) b.rect.y = -400.0f;
        if (i == 6) b.filters = &none;
        if (i == 7) b.rect = lnv_rect(1.0e30f, 0, 1.0e30f, 10);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_simple, &b));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.filter_passes, 0u);
        ft_read(&f);
        bd_compare(&f, scene, 1, "nothing to do");
    }
    free(scene.p);
    /* Over an empty canvas there is only its colour; a huge rectangle is no problem. */
    b = good;
    b.rect = lnv_rect(-1.0e6f, -1.0e6f, 2.0e6f, 2.0e6f);
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, bd_draw_glass_only, &b));
    ft_read(&f);
    scene = ref_new();
    ref_rect(scene, 0, 0, FT_W, FT_H, ft_bg);
    bd_compare(&f, scene, 1, "empty canvas");
    free(scene.p);
    ft_destroy(&f);
}

/* ---- lnv_canvas_draw_glass ---------------------------------------------------------------------------------- */

/* Where the glass is: DIP to pixels by turning, scaling, then moving. */
typedef struct GlPlace {
    float angle, scale, tx, ty;
    bool snapped;
} GlPlace;

static LnvVec2 gl_turn(float angle, float x, float y)
{
    float cs = cosf(angle), sn = sinf(angle);
    return lnv_vec2(x * cs - y * sn, x * sn + y * cs);
}

static LnvRect gl_snap(LnvRect r, const GlPlace *at)
{
    float x0, y0, x1, y1;
    if (!at->snapped) return r;
    x0 = floorf(r.x * at->scale + at->tx + 0.5f);
    y0 = floorf(r.y * at->scale + at->ty + 0.5f);
    x1 = floorf((r.x + r.w) * at->scale + at->tx + 0.5f);
    y1 = floorf((r.y + r.h) * at->scale + at->ty + 0.5f);
    return lnv_rect((x0 - at->tx) / at->scale, (y0 - at->ty) / at->scale, (x1 - x0) / at->scale, (y1 - y0) / at->scale);
}

/* Distance to one shape, and the direction in which it grows. Tests each corner box against its own
 * radius rather than quadrant sign so radii larger than half the shorter side stay continuous (KI-307). */
static float gl_shape(const LnvGlassShape *s, float x, float y, LnvVec2 *dir)
{
    float hw = s->rect.w * 0.5f, hh = s->rect.h * 0.5f;
    float cx = x - (s->rect.x + hw), cy = y - (s->rect.y + hh);
    float tl = s->radii.top_left < 0.0f ? 0.0f : s->radii.top_left;
    float tr = s->radii.top_right < 0.0f ? 0.0f : s->radii.top_right;
    float br = s->radii.bottom_right < 0.0f ? 0.0f : s->radii.bottom_right;
    float bl = s->radii.bottom_left < 0.0f ? 0.0f : s->radii.bottom_left;
    float scale = 1.0f, r = 0.0f, sx, sy, qx, qy;
    if (tl + tr > s->rect.w && s->rect.w / (tl + tr) < scale) scale = s->rect.w / (tl + tr);
    if (bl + br > s->rect.w && s->rect.w / (bl + br) < scale) scale = s->rect.w / (bl + br);
    if (tl + bl > s->rect.h && s->rect.h / (tl + bl) < scale) scale = s->rect.h / (tl + bl);
    if (tr + br > s->rect.h && s->rect.h / (tr + br) < scale) scale = s->rect.h / (tr + br);
    tl *= scale; tr *= scale; br *= scale; bl *= scale;
    sx = cx < 0.0f ? -1.0f : 1.0f;
    sy = cy < 0.0f ? -1.0f : 1.0f;
    if      (-cx > hw - tl && -cy > hh - tl) { r = tl; sx = -1.0f; sy = -1.0f; }
    else if ( cx > hw - tr && -cy > hh - tr) { r = tr; sx =  1.0f; sy = -1.0f; }
    else if ( cx > hw - br &&  cy > hh - br) { r = br; sx =  1.0f; sy =  1.0f; }
    else if (-cx > hw - bl &&  cy > hh - bl) { r = bl; sx = -1.0f; sy =  1.0f; }
    qx = cx * sx - hw + r;
    qy = cy * sy - hh + r;
    if (qx > 0.0f && qy > 0.0f) {
        float len = sqrtf(qx * qx + qy * qy);
        *dir = len > 1e-6f ? lnv_vec2(qx * sx / len, qy * sy / len) : lnv_vec2(sx * 0.70710678f, sy * 0.70710678f);
        return len - r;
    }
    if (qx > qy) {
        *dir = lnv_vec2(sx, 0.0f);
        return qx - r;
    }
    *dir = lnv_vec2(0.0f, sy);
    return qy - r;
}

static float gl_distance(const LnvCanvasGlass *g, const LnvGlassShape *shapes, float x, float y, LnvVec2 *dir, float *rim)
{
    float d = 0.0f;
    uint32_t i;
    for (i = 0u; i < g->shape_count; ++i) {
        const LnvGlassShape *s = &shapes[i];
        float half = 0.5f * (s->rect.w < s->rect.h ? s->rect.w : s->rect.h), own = g->bevel < half ? g->bevel : half;
        LnvVec2 n;
        float e = gl_shape(s, x, y, &n), k, h, t;
        if (i == 0u) {
            d = e;
            *dir = n;
            *rim = own;
            continue;
        }
        k = 3.0f * g->merge * ft_unit(0.5f - 0.5f * (n.x * dir->x + n.y * dir->y));
        h = k > 1e-6f ? ft_unit(1.0f - fabsf(d - e) / k) : 0.0f;
        t = e < d ? 1.0f - 0.5f * h * h : 0.5f * h * h;
        d = (e < d ? e : d) - h * h * h * k / 6.0f;
        dir->x += (n.x - dir->x) * t;
        dir->y += (n.y - dir->y) * t;
        *rim += (own - *rim) * t;
    }
    return d;
}

static void gl_sample(Ref img, const float box[4], float x, float y, float out[4])
{
    int ix, iy, k;
    float fx, fy;
    x = x < box[0] + 0.5f ? box[0] + 0.5f : x > box[2] - 0.5f ? box[2] - 0.5f : x;
    y = y < box[1] + 0.5f ? box[1] + 0.5f : y > box[3] - 0.5f ? box[3] - 0.5f : y;
    ix = (int)floorf(x - 0.5f);
    iy = (int)floorf(y - 0.5f);
    fx = x - 0.5f - (float)ix;
    fy = y - 0.5f - (float)iy;
    for (k = 0; k < 4; ++k) {
        float a = ref_at(img, ix + FT_PAD, iy + FT_PAD)[k], b = ref_at(img, ix + 1 + FT_PAD, iy + FT_PAD)[k];
        float c = ref_at(img, ix + FT_PAD, iy + 1 + FT_PAD)[k], e = ref_at(img, ix + 1 + FT_PAD, iy + 1 + FT_PAD)[k];
        out[k] = (a * (1.0f - fx) + b * fx) * (1.0f - fy) + (c * (1.0f - fx) + e * fx) * fy;
    }
}

static void gl_lay(float under[4], LnvColor8 col, float amount)
{
    float a = (float)col.a / 255.0f * amount;
    under[0] = under[0] * (1.0f - a) + (float)col.r / 255.0f * a;
    under[1] = under[1] * (1.0f - a) + (float)col.g / 255.0f * a;
    under[2] = under[2] * (1.0f - a) + (float)col.b / 255.0f * a;
    under[3] = under[3] * (1.0f - a) + a;
}

/* Draw the glass over `img`; `behind` is what shines through it, filtered already. */
static void gl_apply(Ref img, Ref behind, const LnvCanvasGlass *g, const GlPlace *at)
{
    LnvGlassShape s[LNV_CANVAS_MAX_GLASS_SHAPES];
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f, box[4] = {1e9f, 1e9f, -1e9f, -1e9f}, grow, ll;
    LnvVec2 light = g->light;
    uint32_t i;
    int x, y, k;
    for (i = 0u; i < g->shape_count; ++i) {
        LnvRect r = g->shapes[i].rect;
        s[i].radii = g->shapes[i].radii;
        s[i].rect = gl_snap(r, at);
        if (r.x < x0) x0 = r.x;
        if (r.y < y0) y0 = r.y;
        if (r.x + r.w > x1) x1 = r.x + r.w;
        if (r.y + r.h > y1) y1 = r.y + r.h;
    }
    grow = g->shape_count > 1u ? 0.3f * g->merge : 0.0f;
    if (grow == 0.0f) {
        LnvRect all = gl_snap(lnv_rect(x0, y0, x1 - x0, y1 - y0), at);
        x0 = all.x;
        y0 = all.y;
        x1 = all.x + all.w;
        y1 = all.y + all.h;
    }
    for (i = 0u; i < 4u; ++i) {
        LnvVec2 c = gl_turn(at->angle, at->scale * ((i & 1u) != 0u ? x1 + grow : x0 - grow), at->scale * ((i & 2u) != 0u ? y1 + grow : y0 - grow));
        if (c.x + at->tx < box[0]) box[0] = c.x + at->tx;
        if (c.y + at->ty < box[1]) box[1] = c.y + at->ty;
        if (c.x + at->tx > box[2]) box[2] = c.x + at->tx;
        if (c.y + at->ty > box[3]) box[3] = c.y + at->ty;
    }
    box[0] = floorf(box[0] + 1e-3f) < 0.0f ? 0.0f : floorf(box[0] + 1e-3f);
    box[1] = floorf(box[1] + 1e-3f) < 0.0f ? 0.0f : floorf(box[1] + 1e-3f);
    box[2] = ceilf(box[2] - 1e-3f) > (float)FT_W ? (float)FT_W : ceilf(box[2] - 1e-3f);
    box[3] = ceilf(box[3] - 1e-3f) > (float)FT_H ? (float)FT_H : ceilf(box[3] - 1e-3f);
    ll = sqrtf(light.x * light.x + light.y * light.y);
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            float px = (float)x + 0.5f, py = (float)y + 0.5f, d, rim, cov, shade = 0.0f, col[4], *dst = ref_at(img, x + FT_PAD, y + FT_PAD);
            LnvVec2 p = gl_turn(-at->angle, px - at->tx, py - at->ty), n, n2;
            float len, sh[4] = {0.0f, 0.0f, 0.0f, 0.0f}, rim2;
            p.x /= at->scale;
            p.y /= at->scale;
            d = gl_distance(g, s, p.x, p.y, &n, &rim);
            len = sqrtf(n.x * n.x + n.y * n.y);
            cov = ft_unit(0.5f - d * at->scale / (len > 1e-6f ? len : 1e-6f));
            if (g->shadow.a != 0u) {
                float t = gl_distance(g, s, p.x - g->shadow_offset.x, p.y - g->shadow_offset.y, &n2, &rim2);
                t = ft_unit((t + 2.0f * g->shadow_sigma) / (4.0f * g->shadow_sigma));
                shade = 1.0f - t * t * (3.0f - 2.0f * t);
            }
            gl_lay(sh, g->shadow, shade * (1.0f - cov));
            memset(col, 0, sizeof(col));
            if (cov > 0.0f) {
                /* Snell: the ray turns by the difference of the angles to the normal. */
                float u = 1.0f - ft_unit(-d / rim), height = powf(1.0f - u * u * u * u, 0.25f);
                float in = atan2f(u * u * u, height * height * height), out = asinf(sinf(in) / g->refraction);
                float shift = -tanf(in - out) * (g->depth + rim * height) * at->scale, facing, line;
                LnvVec2 to = gl_turn(at->angle, n.x * shift, n.y * shift);
                float red[4], blue[4];
                gl_sample(behind, box, px + to.x, py + to.y, col);
                gl_sample(behind, box, px + to.x * (1.0f - g->dispersion), py + to.y * (1.0f - g->dispersion), red);
                gl_sample(behind, box, px + to.x * (1.0f + g->dispersion), py + to.y * (1.0f + g->dispersion), blue);
                col[0] = red[0];
                col[2] = blue[2];
                if (red[3] > col[3]) col[3] = red[3];
                if (blue[3] > col[3]) col[3] = blue[3];
                gl_lay(col, g->tint, 1.0f);
                if (ll > 0.0f) {
                    facing = (n.x * light.x + n.y * light.y) / ll;
                    facing = facing > 0.0f ? facing : -0.6f * facing;
                    line = (d < 0.0f ? -d : 0.0f) / 0.9f;
                    gl_lay(col, g->highlight,
                           ft_unit(expf(-0.5f * line * line) * (0.25f + 0.75f * facing) + 0.3f * facing * sinf(in) * sinf(in)));
                }
            }
            for (k = 0; k < 4; ++k) dst[k] += ((col[k] * cov + sh[k]) - dst[k] * (cov + sh[3])) * g->opacity;
        }
    }
}

typedef struct GlDraw {
    LnvCanvasGlass glass;
    GlPlace at;
    int in_layer;      /* 1: inside a plain layer with an offset of its own */
} GlDraw;

static void gl_draw(LnvCanvas *c, void *user)
{
    const GlDraw *t = (const GlDraw *)user;
    LnvMat3 back = lnv_mat3_scale(1.0f / t->at.scale, 1.0f / t->at.scale);
    LnvMat3 m = lnv_mat3_mul(lnv_mat3_translate(t->at.tx / t->at.scale, t->at.ty / t->at.scale), lnv_mat3_rotate(t->at.angle));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    lnv_canvas_push_transform(c, &back);
    ft_content(c, NULL);
    lnv_canvas_pop(c);
    l.bounds = lnv_rect(7.0f, 3.0f, 150.0f, 115.0f);   /* room for the shadow */
    if (t->in_layer) lnv_canvas_push_layer(c, &l);
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_draw_glass(c, &t->glass);
    lnv_canvas_pop(c);
    if (t->in_layer) lnv_canvas_pop(c);
}

static LnvGlassShape gl_piece(float x, float y, float w, float h, float radius)
{
    LnvGlassShape s;
    s.rect = lnv_rect(x, y, w, h);
    s.radii = lnv_corner_radii(radius);
    return s;
}

static void gl_check(FtFx *f, const GlDraw *t, LnvColor8 clear, float sigma, const char *what)
{
    Ref scene = ref_new(), behind;
    ref_rect(scene, 0, 0, FT_W, FT_H, clear);
    ref_content(scene);
    behind = sigma > 0.0f ? bd_blurred(scene, sigma) : bd_copy(scene);
    gl_apply(scene, behind, &t->glass, &t->at);
    LNV_CHECK_OK(ft_render(f, t->at.scale, clear, gl_draw, (void *)(uintptr_t)t));
    ft_read(f);
    bd_compare(f, scene, 4, what);
    free(behind.p);
    free(scene.p);
}

static GlDraw gl_default(const LnvGlassShape *shapes, uint32_t count)
{
    GlDraw t;
    memset(&t, 0, sizeof(t));
    t.glass = lnv_canvas_glass_default();
    t.glass.shapes = shapes;
    t.glass.shape_count = count;
    t.at.scale = 1.0f;
    t.at.snapped = true;
    return t;
}

static void run_glass_optics(LnvGpuBackend backend)
{
    LnvFilterOp blur = lnv_filter_blur(3.0f);
    LnvGlassShape s = gl_piece(30, 20, 90, 60, 20);
    GlDraw base = gl_default(&s, 1u), t;
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    gl_check(&f, &base, ft_bg, 0.0f, "default");
    t = base;
    t.in_layer = 1;
    gl_check(&f, &t, ft_bg, 0.0f, "in a plain layer");
    t = base;
    t.glass.filters = &blur;
    t.glass.filter_count = 1u;
    gl_check(&f, &t, ft_bg, 3.0f, "blurred");
    t = base;
    t.glass.refraction = 1.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "no refraction");
    t = base;
    t.glass.refraction = 2.4f;
    t.glass.depth = 30.0f;
    t.glass.bevel = 500.0f;   /* the whole shape is rim */
    t.glass.dispersion = 0.0f;
    s.radii = lnv_corner_radii(500.0f);
    gl_check(&f, &t, ft_bg, 0.0f, "lens");
    t.glass.dispersion = 0.5f;
    gl_check(&f, &t, ft_bg, 0.0f, "lens with dispersion");
    s.radii = lnv_corner_radii(20.0f);
    t = base;
    t.glass.bevel = 0.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "no rim");
    t = base;
    t.glass.light = lnv_vec2(3.0f, 4.0f);
    t.glass.highlight = lnv_color8(255u, 220u, 120u, 255u);
    gl_check(&f, &t, ft_bg, 0.0f, "light from the bottom right");
    t.glass.light = lnv_vec2(0.0f, 0.0f);
    gl_check(&f, &t, ft_bg, 0.0f, "no light");
    t = base;
    t.glass.tint = lnv_color8(20u, 30u, 90u, 160u);
    t.glass.opacity = 0.6f;
    gl_check(&f, &t, ft_bg, 0.0f, "tinted, 60 %");
    t = base;
    t.glass.shadow = lnv_color8(90u, 0u, 60u, 200u);
    t.glass.shadow_sigma = 5.0f;
    t.glass.shadow_offset = lnv_vec2(9.0f, -6.0f);
    gl_check(&f, &t, ft_bg, 0.0f, "coloured shadow");
    s.radii.top_left = 13.0f;
    s.radii.top_right = 30.0f;
    s.radii.bottom_right = 22.0f;
    s.radii.bottom_left = 17.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "four radii");
    s = gl_piece(-25, 70, 80, 70, 25);
    gl_check(&f, &t, ft_bg, 0.0f, "over the corner of the canvas");
    s = gl_piece(20, 121, 80, 30, 14);
    gl_check(&f, &t, ft_bg, 0.0f, "only the shadow is on the canvas");
    ft_destroy(&f);
}

static void run_glass_merge(LnvGpuBackend backend)
{
    LnvGlassShape s[LNV_CANVAS_MAX_GLASS_SHAPES] = {{{0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}}};
    GlDraw t = gl_default(s, 3u);
    FtFx f;
    int gap;
    uint32_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    t.glass.bevel = 9.0f;
    for (gap = -10; gap <= 26; gap += 9) {
        char what[48];
        snprintf(what, sizeof(what), "gap %d", gap);
        s[0] = gl_piece(12, 30, 70, 40, 20);
        s[1] = gl_piece((float)(82 + gap), 30, 34, 40, 17);
        s[2] = gl_piece(50, (float)(76 + gap), 26, 26, 13);
        t.glass.merge = 18.0f;
        gl_check(&f, &t, ft_bg, 0.0f, what);
        t.glass.merge = 0.0f;
        snprintf(what, sizeof(what), "gap %d, not merged", gap);
        gl_check(&f, &t, ft_bg, 0.0f, what);
    }
    for (i = 0u; i < LNV_CANVAS_MAX_GLASS_SHAPES; ++i) {
        s[i] = gl_piece(12.0f + 36.0f * (float)(i % 4u), 20.0f + 42.0f * (float)(i / 4u), 28, 30, 12);
    }
    t.glass.shape_count = LNV_CANVAS_MAX_GLASS_SHAPES;
    t.glass.merge = 10.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "eight shapes");
    s[0] = gl_piece(12, 30, 70, 40, 20);
    s[1] = gl_piece(88, 34, 26, 26, 13);
    t.glass.shape_count = 2u;
    t.glass.merge = 18.0f;
    t.glass.bevel = 19.0f;   /* more than the small one has room for */
    gl_check(&f, &t, ft_bg, 0.0f, "rims of different width");
    s[0] = gl_piece(35, 23, 22, 28, 11);
    s[1] = gl_piece(68, 24, 16, 40, 8);
    t.glass.merge = 65.0f;
    t.glass.bevel = 8.0f;
    t.glass.shadow.a = 0u;   /* it would make room, too */
    gl_check(&f, &t, ft_bg, 0.0f, "an outline that leaves the common rectangle");
    ft_destroy(&f);
}

static void run_glass_transform(LnvGpuBackend backend)
{
    LnvGlassShape s[2] = {{{0.0f, 0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 0.0f}}};
    GlDraw t = gl_default(s, 1u);
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    s[0] = gl_piece(12.3f, 9.1f, 52.4f, 40.2f, 13);
    s[1] = gl_piece(70.0f, 20.0f, 30.0f, 30.0f, 13);
    t.at.scale = 2.0f;
    t.at.tx = 7.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "content scale 2");
    t.at.scale = 1.25f;
    t.at.ty = 10.0f;
    t.glass.shape_count = 2u;
    gl_check(&f, &t, ft_bg, 0.0f, "content scale 1.25, two shapes");
    t.glass.merge = 12.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "content scale 1.25, merged");
    t.at.scale = 1.0f;
    t.at.snapped = false;
    t.at.angle = 0.5f;
    t.at.tx = 50.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "turned");
    t.at.scale = 1.5f;
    t.at.angle = -2.2f;
    t.at.tx = 120.0f;
    t.at.ty = 110.0f;
    gl_check(&f, &t, ft_bg, 0.0f, "turned, content scale 1.5");
    ft_destroy(&f);
}

/* The canvas is a transparent window: the picture without the glass must not show through it. */
static void run_glass_translucent(LnvGpuBackend backend)
{
    static const unsigned char alphas[2] = {0u, 128u};
    LnvFilterOp blur = lnv_filter_blur(3.0f);
    LnvGlassShape s = gl_piece(30, 20, 90, 60, 20);
    GlDraw t = gl_default(&s, 1u);
    FtFx f;
    int i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0; i < 2; ++i) {
        LnvColor8 clear = lnv_color8(230u, 180u, 90u, alphas[i]);
        t.glass.filter_count = 0u;
        t.glass.opacity = 1.0f;
        gl_check(&f, &t, clear, 0.0f, i == 0 ? "transparent" : "translucent");
        t.glass.filters = &blur;
        t.glass.filter_count = 1u;
        t.glass.opacity = 0.7f;
        gl_check(&f, &t, clear, 3.0f, i == 0 ? "transparent, blurred" : "translucent, blurred");
    }
    ft_destroy(&f);
}

static void gl_draw_plain(LnvCanvas *c, void *user)
{
    const LnvCanvasGlass *g = (const LnvCanvasGlass *)user;
    LnvFilterOp blur = lnv_filter_blur(4.0f);
    ft_content(c, NULL);
    if (g != NULL) {
        lnv_canvas_draw_glass(c, g);
    } else {   /* the same from other calls */
        LnvCanvasBackdrop b = bd_glass(lnv_rect(30, 20, 90, 60), &blur, 1u);
        LnvPaint tint = lnv_paint_solid(lnv_color8(20u, 60u, 200u, 128u));
        lnv_canvas_draw_backdrop(c, &b);
        lnv_canvas_fill_rect(c, b.rect, &tint);
    }
}

/* Flat glass is a filtered backdrop with a tint over it, also on a target that blends in linear light. */
static void run_glass_flat(LnvGpuBackend backend)
{
    static const LnvGpuFormat formats[2] = {LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB};
    unsigned char *want = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    LnvFilterOp blur = lnv_filter_blur(4.0f);
    LnvGlassShape s = gl_piece(30, 20, 90, 60, 0);
    LnvCanvasGlass g = lnv_canvas_glass_default();
    FtFx f;
    int i;
    LNV_REQUIRE(want != NULL);
    g.shapes = &s;
    g.shape_count = 1u;
    g.filters = &blur;
    g.filter_count = 1u;
    g.refraction = 1.0f;
    g.light = lnv_vec2(0.0f, 0.0f);
    g.shadow.a = 0u;
    g.tint = lnv_color8(20u, 60u, 200u, 128u);
    for (i = 0; i < 2; ++i) {
        int d, x = 0, y = 0;
        if (!ft_init(&f, backend, formats[i])) break;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, NULL));
        ft_read(&f);
        memcpy(want, f.px, (size_t)FT_PITCH * FT_H);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g));
        ft_read(&f);
        d = bd_difference(f.px, want, &x, &y);
        if (d > 3) lnv_test_failf(__FILE__, __LINE__, "format %d: off by %d at (%d,%d)", i, d, x, y);
        ft_destroy(&f);
    }
    free(want);
}

static void gl_draw_two(LnvCanvas *c, void *user)
{
    const LnvCanvasGlass *g = (const LnvCanvasGlass *)user;
    ft_content(c, NULL);
    lnv_canvas_draw_glass(c, &g[0]);
    lnv_canvas_draw_glass(c, &g[1]);
}

/* A later call shows the glass drawn before it, bent like everything else. */
static void run_glass_stacked(LnvGpuBackend backend)
{
    LnvGlassShape s[2];
    LnvCanvasGlass g[2];
    GlPlace at;
    Ref want = bd_scene(), behind;
    FtFx f;
    memset(&at, 0, sizeof(at));
    at.scale = 1.0f;
    at.snapped = true;
    s[0] = gl_piece(20, 20, 80, 60, 20);
    s[1] = gl_piece(60, 40, 80, 60, 20);
    g[0] = lnv_canvas_glass_default();
    g[0].tint = lnv_color8(200u, 30u, 30u, 120u);
    g[0].shapes = &s[0];
    g[0].shape_count = 1u;
    g[1] = g[0];
    g[1].tint = lnv_color8(30u, 200u, 60u, 90u);
    g[1].shapes = &s[1];
    behind = bd_copy(want);
    gl_apply(want, behind, &g[0], &at);
    free(behind.p);
    behind = bd_copy(want);
    gl_apply(want, behind, &g[1], &at);
    free(behind.p);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_two, g));
        ft_read(&f);
        bd_compare(&f, want, 5, "two pieces");
        ft_destroy(&f);
    }
    free(want.p);
}

static void run_glass_resources(LnvGpuBackend backend)
{
    LnvFilterOp ops[2];
    LnvGlassShape s = gl_piece(30, 20, 90, 60, 20);
    LnvCanvasGlass g = lnv_canvas_glass_default();
    LnvAllocStats a0, a1;
    GlPlace at;
    Ref want = bd_scene(), behind = bd_blurred(want, 3.0f);
    FtFx f;
    int i;
    memset(&at, 0, sizeof(at));
    at.scale = 1.0f;
    at.snapped = true;
    ops[0] = lnv_filter_blur(3.0f);
    ops[1] = lnv_filter_saturate(1.4f);
    ref_matrix(behind, ops[1].u.matrix.m);
    g.shapes = &s;
    g.shape_count = 1u;
    g.filters = ops;
    g.filter_count = 2u;
    gl_apply(want, behind, &g, &at);
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        lnv_tracking_allocator_stats(&f.tracker, &a0);
        for (i = 0; i < 12; ++i) {
            if (i == 6) lnv_tracking_allocator_stats(&f.tracker, &a0);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g));
            LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        }
        lnv_tracking_allocator_stats(&f.tracker, &a1);
        LNV_CHECK_EQ_U64(a1.total_count, a0.total_count);   /* no allocation per frame */
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g));
        ft_read(&f);
        bd_compare(&f, want, 4, "after a device loss");
        ft_destroy(&f);
    }
    for (i = 0; i < 200; ++i) {   /* an error or the right picture, never a crash or a leak */
        LnvRender2DTarget t;
        LnvCanvas *c = NULL;
        LnvResult r;
        bool whole;
        if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {   /* no such device here */
            i = 1;
            break;
        }
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = f.rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = ft_bg;
        t.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        lnv_tracking_allocator_fail_after(&f.tracker, i);
        r = lnv_render2d_begin(f.r2d, &t, &c);
        if (r == LNV_OK) {
            gl_draw_plain(c, &g);
            r = lnv_render2d_end(f.r2d, c, NULL);
        }
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        whole = r == LNV_OK && ft_nothing_lost(f.r2d);
        if (whole) {
            ft_read(&f);
            bd_compare(&f, want, 4, "with enough memory");
        }
        f.warnings = 0;
        ft_destroy(&f);
        if (whole) break;
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
    }
    LNV_CHECK(i > 0 && i < 200);
    free(want.p);
    free(behind.p);
}

static void gl_draw_null(LnvCanvas *c, void *user)
{
    LNV_UNUSED(user);
    lnv_canvas_draw_glass(c, NULL);
}

static void run_glass_validation(LnvGpuBackend backend)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    LnvFilterOp op = lnv_filter_blur(4.0f);
    LnvGlassShape s[2];
    LnvCanvasGlass good = lnv_canvas_glass_default(), g;
    float nan_v = strtof("NAN", NULL), inf_v = strtof("INF", NULL);
    Ref scene;
    FtFx f;
    int i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    s[0] = s[1] = gl_piece(30, 20, 90, 60, 20);
    good.shapes = s;
    good.shape_count = 2u;
    good.filters = &op;
    good.filter_count = 1u;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, ft_content, NULL));
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_U64(f.r2d->glass_shader.ps.id, 0u);   /* nothing for applications that do not use it */
#endif
#define GL_BAD(stmt, error)                                                             \
    do {                                                                                \
        g = good;                                                                       \
        op = lnv_filter_blur(4.0f);                                                     \
        s[1] = s[0];                                                                    \
        stmt;                                                                           \
        LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g), error);         \
    } while (0)
    LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, gl_draw_null, NULL), LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.size = 8u, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.shapes = NULL, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.shape_count = 0u, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.shape_count = LNV_CANVAS_MAX_GLASS_SHAPES + 1u, LNV_ERR_LIMIT_EXCEEDED);
    GL_BAD(s[1].rect.x = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(s[1].rect.w = inf_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(s[1].radii.top_left = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.merge = -1.0f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.bevel = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.depth = inf_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.refraction = 0.9f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.refraction = 3.1f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.refraction = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.dispersion = -0.1f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.dispersion = 1.1f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.light.x = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.light.y = inf_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.shadow_sigma = -1.0f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.shadow_offset.x = inf_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.shadow_offset.y = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.opacity = nan_v, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.opacity = 1.5f, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.filters = NULL, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(op.kind = 99u, LNV_ERR_INVALID_ARGUMENT);
    GL_BAD(g.filter_count = LNV_CANVAS_MAX_LAYER_FILTERS + 1u, LNV_ERR_LIMIT_EXCEEDED);
#undef GL_BAD
    op = lnv_filter_blur(4.0f);
    s[1] = s[0];

    /* Nothing to draw: no pass, and the canvas stays as it is. */
    scene = bd_scene();
    for (i = 0; i < 4; ++i) {
        g = good;
        s[0] = s[1] = gl_piece(30, 20, 90, 60, 20);
        if (i == 0) g.opacity = 0.0f;
        if (i == 1) s[0].rect.w = s[1].rect.h = 0.0f;
        if (i == 2) s[0].rect.x = s[1].rect.x = 900.0f;
        if (i == 3) s[0].rect = s[1].rect = lnv_rect(1.0e30f, 0, 1.0e30f, 10);
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g));
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.filter_passes, 0u);
        ft_read(&f);
        bd_compare(&f, scene, 1, "nothing to do");
    }
    free(scene.p);
    /* Huge values are no problem, whatever they look like. */
    s[0] = s[1] = gl_piece(-1.0e6f, -1.0e6f, 2.0e6f, 2.0e6f, 1.0e6f);
    g = good;
    g.merge = g.bevel = g.depth = 1.0e6f;
    g.light = lnv_vec2(1.0e30f, 1.0e30f);
    g.shadow_sigma = 1.0e6f;
    LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g));
    ft_destroy(&f);
}

/* ---- KI-307: asymmetric rounded rect with radius > half shorter side must stay continuous --------- */

static void ki307_draw_fill_(LnvCanvas *c, void *user)
{
    LnvPaint red = lnv_paint_solid(lnv_color8(255u, 40u, 40u, 255u));
    LnvCornerRadii r;
    LNV_UNUSED(user);
    r.top_left = 70.0f;
    r.top_right = 20.0f;
    r.bottom_right = 70.0f;
    r.bottom_left = 20.0f;
    lnv_canvas_fill_rounded_rect(c, lnv_rect(5.0f, 15.0f, 150.0f, 90.0f), r, &red);
}

static void ki307_draw_clip_(LnvCanvas *c, void *user)
{
    LnvPaint red = lnv_paint_solid(lnv_color8(255u, 40u, 40u, 255u));
    LnvCornerRadii r;
    LNV_UNUSED(user);
    r.top_left = 70.0f;
    r.top_right = 20.0f;
    r.bottom_right = 70.0f;
    r.bottom_left = 20.0f;
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(5.0f, 15.0f, 150.0f, 90.0f), r);
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)FT_W, (float)FT_H), &red);
    lnv_canvas_pop(c);
}

static void ki307_draw_three_sharp_(LnvCanvas *c, void *user)
{
    LnvPaint red = lnv_paint_solid(lnv_color8(255u, 40u, 40u, 255u));
    LnvCornerRadii r;
    LNV_UNUSED(user);
    r.top_left = 70.0f;
    r.top_right = 0.0f;
    r.bottom_right = 0.0f;
    r.bottom_left = 0.0f;
    lnv_canvas_fill_rounded_rect(c, lnv_rect(5.0f, 15.0f, 150.0f, 90.0f), r, &red);
}

/* The shape itself: in the rectangle, and at no corner outside of its arc. */
static bool rr_inside_(float x, float y, LnvRect r, const float radii[4])
{
    int i;
    if (x < r.x || y < r.y || x > r.x + r.w || y > r.y + r.h) return false;
    for (i = 0; i < 4; ++i) {
        const float dx = i == 1 || i == 2 ? x - (r.x + r.w - radii[i]) : r.x + radii[i] - x;
        const float dy = i >= 2 ? y - (r.y + r.h - radii[i]) : r.y + radii[i] - y;
        if (dx > 0.0f && dy > 0.0f && dx * dx + dy * dy > radii[i] * radii[i]) return false;
    }
    return true;
}

typedef struct RrDraw_ {
    LnvRect rect;
    float   radii[4];
    int     mode; /* 0: filled, 1: as a clip, 2: a border of 8, 3: its shadow, blurred a little, 4: as glass that is
                   * tinted all over, 5: as a backdrop that is made red */
} RrDraw_;

static void rr_draw_(LnvCanvas *c, void *user)
{
    const RrDraw_ *t = (const RrDraw_ *)user;
    LnvPaint red = lnv_paint_solid(lnv_color8(255u, 40u, 40u, 255u));
    LnvCornerRadii r;
    r.top_left = t->radii[0];
    r.top_right = t->radii[1];
    r.bottom_right = t->radii[2];
    r.bottom_left = t->radii[3];
    if (t->mode == 0) {
        lnv_canvas_fill_rounded_rect(c, t->rect, r, &red);
    } else if (t->mode == 1) {
        lnv_canvas_push_clip_rounded_rect(c, t->rect, r);
        lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)FT_W, (float)FT_H), &red);
        lnv_canvas_pop(c);
    } else if (t->mode == 3) {   /* from outside of the canvas: a shadow is not drawn under its shape */
        LnvBoxShadow sh = {{400.0f, 0.0f}, 0.5f, 0.0f, {255u, 40u, 40u, 255u}};
        lnv_canvas_draw_box_shadow(c, lnv_rect(t->rect.x - 400.0f, t->rect.y, t->rect.w, t->rect.h), r, &sh);
    } else if (t->mode == 4) {
        LnvCanvasGlass g = lnv_canvas_glass_default();
        LnvGlassShape s;
        s.rect = t->rect;
        s.radii = r;
        g.shapes = &s;
        g.shape_count = 1u;
        g.tint = lnv_color8(255u, 40u, 40u, 255u);
        g.highlight.a = 0u;
        g.shadow.a = 0u;
        lnv_canvas_draw_glass(c, &g);
    } else if (t->mode == 5) {
        static const float k_red[20] = {0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0};
        LnvFilterOp op = lnv_filter_color_matrix(k_red);
        LnvCanvasBackdrop b = bd_glass(t->rect, &op, 1u);
        b.radii = r;
        lnv_canvas_draw_backdrop(c, &b);
    } else {
        LnvStroke st = {8.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 4.0f};
        lnv_canvas_stroke_rounded_rect(c, t->rect, r, &st, &red);
    }
}

static bool rr_covers_(const RrDraw_ *t, float x, float y)
{
    float out[4], in[4];
    int i;
    if (t->mode != 2) return rr_inside_(x, y, t->rect, t->radii);
    for (i = 0; i < 4; ++i) {
        out[i] = t->radii[i] > 0.0f ? t->radii[i] + 4.0f : 0.0f;
        in[i] = fmaxf(t->radii[i] - 4.0f, 0.0f);
    }
    return rr_inside_(x, y, lnv_rect(t->rect.x - 4.0f, t->rect.y - 4.0f, t->rect.w + 8.0f, t->rect.h + 8.0f), out) &&
           !rr_inside_(x, y, lnv_rect(t->rect.x + 4.0f, t->rect.y + 4.0f, t->rect.w - 8.0f, t->rect.h - 8.0f), in);
}

/* Corners that reach over the centre lines, and over the one opposite (a leaf): every pixel that is all inside or all
 * outside of the shape. */
static void run_ki307_large_corners(LnvGpuBackend backend)
{
    static const struct { float w, h, radii[4]; } shapes[] = {
        {130.0f, 90.0f, {20.0f, 20.0f, 20.0f, 20.0f}}, {130.0f, 90.0f, {70.0f, 20.0f, 70.0f, 20.0f}},
        {130.0f, 90.0f, {90.0f, 0.0f, 90.0f, 0.0f}},   {130.0f, 90.0f, {0.0f, 90.0f, 0.0f, 90.0f}},
        {90.0f, 90.0f, {90.0f, 0.0f, 90.0f, 0.0f}},    {90.0f, 90.0f, {90.0f, 0.0f, 0.0f, 0.0f}},
        {130.0f, 90.0f, {0.0f, 0.0f, 90.0f, 0.0f}},    {130.0f, 90.0f, {10.0f, 60.0f, 30.0f, 80.0f}},
    };
    LnvColor8 bg = lnv_color8(10u, 10u, 30u, 255u);
    FtFx f;
    uint32_t k;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (k = 0u; k < 6u * (uint32_t)(sizeof(shapes) / sizeof(shapes[0])); ++k) {
        RrDraw_ t;
        uint32_t wrong = 0u, checked = 0u, x, y, wx = 0u, wy = 0u;
        t.rect = lnv_rect(15.0f, 15.0f, shapes[k / 6u].w, shapes[k / 6u].h);
        memcpy(t.radii, shapes[k / 6u].radii, sizeof(t.radii));
        t.mode = (int)(k % 6u);
        LNV_CHECK_OK(ft_render(&f, 1.0f, bg, rr_draw_, &t));
        ft_read(&f);
        for (y = 1u; y + 1u < FT_H; ++y) {
            for (x = 1u; x + 1u < FT_W; ++x) {
                const unsigned char red = f.px[(size_t)y * FT_PITCH + (size_t)x * 4u];
                uint32_t in = 0u, i;
                for (i = 0u; i < 49u; ++i) { /* two pixels around the middle */
                    if (rr_covers_(&t, (float)x - 0.5f + (float)(i % 7u) / 3.0f, (float)y - 0.5f + (float)(i / 7u) / 3.0f)) in++;
                }
                if (in != 0u && in != 49u) continue;
                checked++;
                if (in == 0u ? red > 12u : red < 250u) {
                    if (wrong++ == 0u) { wx = x; wy = y; }
                }
            }
        }
        LNV_CHECK(checked > FT_W * FT_H / 2u);
        if (wrong != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "shape %u, mode %d: %u of %u pixels are wrong, the first at (%u, %u)",
                           (unsigned)(k / 6u), t.mode, (unsigned)wrong, (unsigned)checked, (unsigned)wx, (unsigned)wy);
        }
    }
    ft_destroy(&f);
}

static void run_ki307_asymmetric_rrect(LnvGpuBackend backend)
{
    LnvColor8 bg = lnv_color8(10u, 10u, 30u, 255u);
    FtFx f;
    int mode;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    /* Rect (5,15,150,90) with radii (70,20,70,20): TL corner centre is at (75,85) with r=70, so on
     * BOTH sides of the horizontal midline (y=59 and y=60, i.e. p.y=-0.5 and +0.5) the left edge is
     * at x = 75 - sqrt(70^2 - 25^2) ≈ 9.6. Old quadrant selection snapped y=60 to BL radius 20 (x=5),
     * leaving red pixels at (6..8, 60). */
    for (mode = 0; mode < 2; ++mode) {
        const unsigned char *p_above, *p_below;
        LNV_CHECK_OK(ft_render(&f, 1.0f, bg, mode == 0 ? ki307_draw_fill_ : ki307_draw_clip_, NULL));
        ft_read(&f);
        p_above = f.px + (size_t)59 * FT_PITCH + (size_t)7 * 4u;
        p_below = f.px + (size_t)60 * FT_PITCH + (size_t)7 * 4u;
        if (p_above[0] != 10u || p_below[0] != 10u) {
            lnv_test_failf(__FILE__, __LINE__,
                           "ki307 mode %d left edge step at (7,59..60): above R=%u below R=%u (want 10,10)",
                           mode, (unsigned)p_above[0], (unsigned)p_below[0]);
        }
        /* Symmetric right side around midline (y=59..60, x=152): BR corner r=70 pulls edge inward to ~150.4. */
        p_above = f.px + (size_t)59 * FT_PITCH + (size_t)152 * 4u;
        p_below = f.px + (size_t)60 * FT_PITCH + (size_t)152 * 4u;
        if (p_above[0] != 10u || p_below[0] != 10u) {
            lnv_test_failf(__FILE__, __LINE__,
                           "ki307 mode %d right edge step at (152,59..60): above R=%u below R=%u (want 10,10)",
                           mode, (unsigned)p_above[0], (unsigned)p_below[0]);
        }
    }
    /* Three sharp corners + one large rounded corner: radii (70, 0, 0, 0) on (5,15,150,90).
     * TL must remain continuous across the midline (7,59..60 == bg), while TR/BR/BL corners fill
     * right up to the sharp corner pixels (154,15), (154,104), (5,104). */
    {
        const unsigned char *p_above, *p_below, *p_tr, *p_br, *p_bl, *p_tl;
        LNV_CHECK_OK(ft_render(&f, 1.0f, bg, ki307_draw_three_sharp_, NULL));
        ft_read(&f);
        p_above = f.px + (size_t)59 * FT_PITCH + (size_t)7 * 4u;
        p_below = f.px + (size_t)60 * FT_PITCH + (size_t)7 * 4u;
        p_tl = f.px + (size_t)15 * FT_PITCH + (size_t)5 * 4u;
        p_tr = f.px + (size_t)15 * FT_PITCH + (size_t)154 * 4u;
        p_br = f.px + (size_t)104 * FT_PITCH + (size_t)154 * 4u;
        p_bl = f.px + (size_t)104 * FT_PITCH + (size_t)5 * 4u;
        if (p_above[0] != 10u || p_below[0] != 10u || p_tl[0] != 10u) {
            lnv_test_failf(__FILE__, __LINE__,
                           "ki307 three-sharp TL rounded check failed: (7,59)=%u (7,60)=%u (5,15)=%u (want 10,10,10)",
                           (unsigned)p_above[0], (unsigned)p_below[0], (unsigned)p_tl[0]);
        }
        if (p_tr[0] < 250u || p_br[0] < 250u || p_bl[0] < 250u) {
            lnv_test_failf(__FILE__, __LINE__,
                           "ki307 three-sharp corner fill failed: TR=%u BR=%u BL=%u (want >= 250)",
                           (unsigned)p_tr[0], (unsigned)p_br[0], (unsigned)p_bl[0]);
        }
        /* Outside each sharp corner stays background. */
        if (f.px[(size_t)14 * FT_PITCH + (size_t)154 * 4u + 0u] != 10u ||
            f.px[(size_t)15 * FT_PITCH + (size_t)155 * 4u + 0u] != 10u ||
            f.px[(size_t)105 * FT_PITCH + (size_t)154 * 4u + 0u] != 10u ||
            f.px[(size_t)105 * FT_PITCH + (size_t)5 * 4u + 0u] != 10u) {
            lnv_test_failf(__FILE__, __LINE__, "ki307 three-sharp outside corners bled into background");
        }
    }
    /* Liquid glass with radii (70,20,70,20) must match CPU reference gl_shape across the midline. */
    {
        LnvGlassShape s;
        GlDraw t;
        s.rect = lnv_rect(5.0f, 15.0f, 150.0f, 90.0f);
        s.radii.top_left = 70.0f;
        s.radii.top_right = 20.0f;
        s.radii.bottom_right = 70.0f;
        s.radii.bottom_left = 20.0f;
        t = gl_default(&s, 1u);
        t.glass.tint = lnv_color8(255u, 40u, 40u, 220u);
        t.glass.shadow.a = 0u;
        t.glass.light = lnv_vec2(0.0f, 0.0f);
        t.glass.refraction = 1.0f;
        LNV_CHECK_OK(ft_render(&f, 1.0f, bg, gl_draw, &t));
        ft_read(&f);
        if (f.px[(size_t)60 * FT_PITCH + (size_t)7 * 4u + 0u] != 10u ||
            f.px[(size_t)59 * FT_PITCH + (size_t)152 * 4u + 0u] != 10u) {
            lnv_test_failf(__FILE__, __LINE__, "ki307 glass edge step: (7,60) R=%u (152,59) R=%u (want 10)",
                           (unsigned)f.px[(size_t)60 * FT_PITCH + (size_t)7 * 4u + 0u],
                           (unsigned)f.px[(size_t)59 * FT_PITCH + (size_t)152 * 4u + 0u]);
        }
    }
    ft_destroy(&f);
}

/* ---- KI-309: float canvas NORMAL layer composite must clamp (1 - src.a) at 0 without clamping color ---- */

static void ki309_draw_alpha_gt1_(LnvCanvas *c, void *user)
{
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint red = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u));
    int i;
    l.bounds = lnv_rect(10.0f, 10.0f, 60.0f, 50.0f);
    l.opacity = *(const float *)user;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
    for (i = 0; i < 3; ++i) {
        lnv_canvas_fill_rect(c, lnv_rect(10.0f, 10.0f, 60.0f, 50.0f), &red);
    }
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

static void run_ki309_float_layer_alpha_gt1(LnvGpuBackend backend)
{
    LnvGpuFormatFeatures need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                LNV_GPU_FORMAT_FEATURE_SAMPLED;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt8, rt16;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb16 = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint16_t *px;
    const uint16_t *mid;
    float r, g, b, a;
    uint32_t i;
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    if ((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & need) != need) {
        printf("  SKIP: device lacks blendable RGBA16_FLOAT\n");
        ft_destroy(&f);
        return;
    }
    rt8 = f.rt;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = FT_W;
    td.height = FT_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt16) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)FT_PITCH16 * FT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb16) == LNV_OK);
    px = (uint16_t *)malloc((size_t)FT_PITCH16 * FT_H);
    LNV_REQUIRE(px != NULL);

    f.rt = rt16;
    /* A layer of (3, 0, 0, 3) over mid-grey (sRGB 188 is linear 0.503). Its alpha counts as 1, before the opacity:
     * all of the grey goes at opacity 1 and half of it at 0.5. */
    for (i = 0u; i < 2u; ++i) {
        float opacity = i == 0u ? 1.0f : 0.5f, want_r = i == 0u ? 3.0f : 1.7515f, want_g = i == 0u ? 0.0f : 0.2515f;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(188u, 188u, 188u, 255u), ki309_draw_alpha_gt1_, &opacity));
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = FT_W;
        reg.height = FT_H;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt16, &reg, rb16, 0u, FT_PITCH16);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb16, 0u, px, (uint64_t)FT_PITCH16 * FT_H));

        mid = (const uint16_t *)((const unsigned char *)px + (size_t)30 * FT_PITCH16 + (size_t)30 * 8u);
        r = ft_half(mid[0]);
        g = ft_half(mid[1]);
        b = ft_half(mid[2]);
        a = ft_half(mid[3]);
        if (fabsf(r - want_r) > 0.02f || fabsf(g - want_g) > 0.005f || fabsf(b - want_g) > 0.005f ||
            fabsf(a - 1.0f) > 0.01f) {
            lnv_test_failf(__FILE__, __LINE__, "ki309 opacity %.1f: got (%.3f, %.3f, %.3f, %.3f), want (%.3f, %.3f, %.3f, 1)",
                           (double)opacity, (double)r, (double)g, (double)b, (double)a, (double)want_r, (double)want_g,
                           (double)want_g);
        }
    }

    free(px);
    lnv_gpu_buffer_destroy(f.dev, rb16);
    lnv_gpu_texture_destroy(f.dev, rt16);
    f.rt = rt8;
    ft_destroy(&f);
}

/* ---- KI-308: huge shadow offsets must not allocate multi-GB bounding-union layer textures ---- */

/* Both tests lower a limit of the device, so they need the internals. */
#if defined(LNV_TEST_RENDER2D_INTERNAL)
typedef struct Ki308Case_ {
    LnvFilterOp op;
    LnvRect rect;
} Ki308Case_;

static void ki308_draw_(LnvCanvas *c, void *user)
{
    const Ki308Case_ *k = (const Ki308Case_ *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint green = lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u));
    l.filters = &k->op;
    l.filter_count = 1u;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, k->rect, &green);
    lnv_canvas_pop(c);
}

static void run_ki308_huge_shadow_offset(LnvGpuBackend backend)
{
    Ki308Case_ k;
    uint32_t i, max_w = 0u, max_h = 0u;
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;

    {
        uint32_t saved_max = f.r2d->caps.max_texture_2d;
        /* Cap max_texture_2d so unfixed code fails fast (~32 MB) instead of allocating 6.7 GB. */
        if (f.r2d->caps.max_texture_2d > 2048u) f.r2d->caps.max_texture_2d = 2048u;

        /* Case 1: inner shadow far off-canvas diagonally: the gap between it and the canvas would take gigabytes. */
        k.op = lnv_filter_inner_shadow(lnv_vec2(17000.0f, 17000.0f), 8.0f, lnv_color8(255u, 0u, 0u, 255u));
        k.rect = lnv_rect(32.0f, 24.0f, 64.0f, 48.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 255u, 255u), ki308_draw_, &k));
        ft_read(&f);
        {
            const unsigned char *bg = f.px + (size_t)8 * FT_PITCH + (size_t)8 * 4u;
            const unsigned char *fg = f.px + (size_t)48 * FT_PITCH + (size_t)64 * 4u;
            LNV_CHECK(bg[0] == 0u && bg[1] == 0u && bg[2] == 255u);
            LNV_CHECK(fg[0] == 255u && fg[1] == 0u && fg[2] == 0u);
        }

        for (i = 0u; i < f.r2d->layer_pool_count; ++i) {
            if (f.r2d->layer_pool[i].width > max_w) max_w = f.r2d->layer_pool[i].width;
            if (f.r2d->layer_pool[i].height > max_h) max_h = f.r2d->layer_pool[i].height;
        }
        if (max_w > 512u || max_h > 512u) {
            lnv_test_failf(__FILE__, __LINE__, "ki308 pooled layer too large: %ux%u (want <= 512x512)",
                           (unsigned)max_w, (unsigned)max_h);
        }

        /* Case 2: drop shadow far off-canvas to the right: no higher than the canvas, so that the gap costs little. */
        k.op = lnv_filter_drop_shadow(lnv_vec2(20000.0f, 0.0f), 8.0f, lnv_color8(255u, 0u, 0u, 255u));
        k.rect = lnv_rect(32.0f, 24.0f, 64.0f, 48.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 255u, 255u), ki308_draw_, &k));
        ft_read(&f);
        {
            const unsigned char *bg = f.px + (size_t)8 * FT_PITCH + (size_t)8 * 4u;
            const unsigned char *fg = f.px + (size_t)48 * FT_PITCH + (size_t)64 * 4u;
            LNV_CHECK(bg[0] == 0u && bg[1] == 0u && bg[2] == 255u);
            LNV_CHECK(fg[0] == 0u && fg[1] == 255u && fg[2] == 0u);
        }

        /* Case 3: small canvas (160x120), casters far off the canvas, also diagonally, must still cast their red shadow
         * onto it at (40..120, 30..90). */
        for (i = 0u; i < 4u; ++i) {
            const float away = i == 0u ? 600.0f : (i == 1u ? 3040.0f : (i == 2u ? 1000.0f : 2500.0f));
            const float up = i < 2u ? 0.0f : away;
            const unsigned char *bg, *sh;
            k.op = lnv_filter_drop_shadow(lnv_vec2(away, up), 4.0f, lnv_color8(255u, 0u, 0u, 255u));
            k.rect = lnv_rect(40.0f - away, 30.0f - up, 80.0f, 60.0f);
            f.r2d->caps.max_texture_2d = saved_max;
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 255u, 255u), ki308_draw_, &k));
            ft_read(&f);
            bg = f.px + (size_t)8 * FT_PITCH + (size_t)8 * 4u;
            sh = f.px + (size_t)60 * FT_PITCH + (size_t)80 * 4u;
            LNV_CHECK(bg[0] == 0u && bg[1] == 0u && bg[2] == 255u);
            if (sh[0] < 200u || sh[1] > 20u || sh[2] > 20u) {
                lnv_test_failf(__FILE__, __LINE__, "ki308 shadow from %.0f DIP away missing at (80,60): RGB=(%u,%u,%u) (want red)",
                               (double)away, (unsigned)sh[0], (unsigned)sh[1], (unsigned)sh[2]);
            }
        }
        f.r2d->caps.max_texture_2d = saved_max;
    }

    ft_destroy(&f);
}

/* ---- KI-304: inner outline must not draw a spurious line along a max_texture_2d clip edge ---- */

static void ki304_draw_(LnvCanvas *c, void *user)
{
    LnvFilterOp op = *(const LnvFilterOp *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint green = lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u));
    l.filters = &op;
    l.filter_count = 1u;
    lnv_canvas_push_layer(c, &l);
    /* Extends past left/right edges (x = -40..600) while top/bottom (y = 20..108) stay inside the 512x128 target. */
    lnv_canvas_fill_rect(c, lnv_rect(-40.0f, 20.0f, 640.0f, 88.0f), &green);
    lnv_canvas_pop(c);
}

static void run_ki304_inner_outline_at_max_tex(LnvGpuBackend backend)
{
    const uint32_t w = 512u, h = 128u, pitch = 512u * 4u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt_old, rt;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvFilterOp op;
    unsigned char *px;
    FtFx f;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    rt_old = f.rt;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);
    px = (unsigned char *)calloc(pitch, h);
    LNV_REQUIRE(px != NULL);
    f.rt = rt;

    op = lnv_filter_outline(0.0f, lnv_color8(255u, 0u, 0u, 255u));
    op.u.outline.inner = 4.0f;

    {
        uint32_t saved_max = f.r2d->caps.max_texture_2d;
        f.r2d->caps.max_texture_2d = w;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 255u, 255u), ki304_draw_, &op));
        f.r2d->caps.max_texture_2d = saved_max;

        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = w;
        reg.height = h;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, px, (uint64_t)pitch * h));

        {
            const unsigned char *left = px + (size_t)64 * pitch + (size_t)0 * 4u;
            const unsigned char *right = px + (size_t)64 * pitch + (size_t)(w - 1u) * 4u;
            const unsigned char *top_edge = px + (size_t)21 * pitch + (size_t)256 * 4u;
            if (left[0] != 0u || left[1] != 255u || left[2] != 0u) {
                lnv_test_failf(__FILE__, __LINE__, "ki304 left edge (0,64) got (%u,%u,%u), want green (0,255,0)",
                               (unsigned)left[0], (unsigned)left[1], (unsigned)left[2]);
            }
            if (right[0] != 0u || right[1] != 255u || right[2] != 0u) {
                lnv_test_failf(__FILE__, __LINE__, "ki304 right edge (511,64) got (%u,%u,%u), want green (0,255,0)",
                               (unsigned)right[0], (unsigned)right[1], (unsigned)right[2]);
            }
            if (top_edge[0] < 200u || top_edge[1] > 40u) {
                lnv_test_failf(__FILE__, __LINE__, "ki304 real top inner outline (256,21) got (%u,%u,%u), want red",
                               (unsigned)top_edge[0], (unsigned)top_edge[1], (unsigned)top_edge[2]);
            }
        }
    }

    free(px);
    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, rt);
    f.rt = rt_old;
    ft_destroy(&f);
}

/* ---- KI-2243: huge zoomed layer with REPEAT Gaussian blur must not allocate the whole extent ---- */

typedef struct Ki2243Case_ {
    LnvRect bounds;
    LnvFilterOp ops[2];
    uint32_t op_count;
} Ki2243Case_;

static void ki2243_draw_(LnvCanvas *c, void *user)
{
    const Ki2243Case_ *k = (const Ki2243Case_ *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint base = lnv_paint_solid(lnv_color8(20u, 40u, 200u, 255u));
    LnvPaint right_edge = lnv_paint_solid(lnv_color8(240u, 20u, 20u, 255u));
    LnvPaint bot_edge = lnv_paint_solid(lnv_color8(20u, 240u, 20u, 255u));
    LnvPaint corner = lnv_paint_solid(lnv_color8(240u, 240u, 20u, 255u));
    LnvPaint left_edge = lnv_paint_solid(lnv_color8(240u, 20u, 240u, 255u));
    LnvPaint top_edge = lnv_paint_solid(lnv_color8(20u, 240u, 240u, 255u));
    const float bx = k->bounds.x, by = k->bounds.y, bw = k->bounds.w, bh = k->bounds.h;
    l.bounds = k->bounds;
    l.filters = k->ops;
    l.filter_count = k->op_count;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, k->bounds, &base);
    lnv_canvas_fill_rect(c, lnv_rect(bx, by, 100.0f, bh), &left_edge);
    lnv_canvas_fill_rect(c, lnv_rect(bx, by, bw, 100.0f), &top_edge);
    lnv_canvas_fill_rect(c, lnv_rect(bx + bw - 100.0f, by, 100.0f, bh), &right_edge);
    lnv_canvas_fill_rect(c, lnv_rect(bx, by + bh - 100.0f, bw, 100.0f), &bot_edge);
    lnv_canvas_fill_rect(c, lnv_rect(bx + bw - 100.0f, by + bh - 100.0f, 100.0f, 100.0f), &corner);
    lnv_canvas_pop(c);
}

static void ki2243_draw_interior_(LnvCanvas *c, void *user)
{
    const Ki2243Case_ *k = (const Ki2243Case_ *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint green = lnv_paint_solid(lnv_color8(20u, 200u, 60u, 255u));
    LnvPaint red = lnv_paint_solid(lnv_color8(240u, 20u, 20u, 255u));
    l.bounds = k->bounds;
    l.filters = k->ops;
    l.filter_count = k->op_count;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, k->bounds, &green);
    lnv_canvas_fill_rect(c, lnv_rect(k->bounds.x + k->bounds.w - 60.0f, k->bounds.y, 60.0f, k->bounds.h), &red);
    lnv_canvas_pop(c);
}

static uint64_t ki2243_pool_bytes_(const LnvRender2D *r)
{
    uint64_t bytes = 0u;
    uint32_t i;
    for (i = 0u; i < r->layer_pool_count; ++i) {
        bytes += (uint64_t)r->layer_pool[i].width * r->layer_pool[i].height * 4u;
    }
    return bytes;
}

static void run_ki2243_blur_repeat_memory(LnvGpuBackend backend)
{
    int sub;
    for (sub = 0; sub < 5; ++sub) {
        FtFx f;
        Ki2243Case_ k;
        uint64_t bytes;
        uint32_t saved_max;
        if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
        saved_max = f.r2d->caps.max_texture_2d;
        /* Cap max_texture_2d to 4096 so unfixed code stays fast (~64 MiB) instead of allocating 256 MiB. */
        if (f.r2d->caps.max_texture_2d > 4096u) f.r2d->caps.max_texture_2d = 4096u;
        memset(&k, 0, sizeof(k));
        k.ops[0] = lnv_filter_blur(12.0f);
        k.ops[0].u.blur.tile_mode = LNV_FILTER_TILE_REPEAT;
        k.op_count = 1u;

        if (sub == 0) {
            /* Subcase 0: interior of a huge 6000x6000 layer, far from all 4 edges. */
            k.bounds = lnv_rect(-3000.0f, -3000.0f, 6000.0f, 6000.0f);
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki2243_draw_interior_, &k));
            bytes = ki2243_pool_bytes_(f.r2d);
            if (bytes > 4u * 1024u * 1024u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 interior pool bytes=%u KiB (want <= 4096 KiB)",
                               (unsigned)(bytes >> 10));
            }
            ft_read(&f);
            {
                const unsigned char *mid = f.px + (size_t)60 * FT_PITCH + (size_t)80 * 4u;
                const unsigned char *tl = f.px + (size_t)2 * FT_PITCH + (size_t)2 * 4u;
                LNV_CHECK(mid[0] == 20u && mid[1] == 200u && mid[2] == 60u);
                LNV_CHECK(tl[0] == 20u && tl[1] == 200u && tl[2] == 60u);
            }
        } else if (sub == 1) {
            /* Subcase 1: top-left corner of 6000x6000 layer; left edge wraps to far-right RED, top wraps to far-bottom GREEN. */
            const unsigned char *left_px, *top_px, *inside_px;
            k.bounds = lnv_rect(0.0f, 0.0f, 6000.0f, 6000.0f);
            /* Use base blue + distinct far-right red and far-bottom green (left/top edge stay blue at y=110/x=140). */
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki2243_draw_, &k));
            bytes = ki2243_pool_bytes_(f.r2d);
            if (bytes > 4u * 1024u * 1024u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 top-left pool bytes=%u KiB (want <= 4096 KiB)",
                               (unsigned)(bytes >> 10));
            }
            ft_read(&f);
            /* At (0, 110): right side x>=0 is left_edge (240,20,240), wrapped x<0 is right_edge (240,20,20):
             * B drops from 240 to ~130 (unfixed without right edge would read blue/missing).
             * At (140, 0): below y>=0 is top_edge (20,240,240), wrapped y<0 is bot_edge (20,240,20):
             * B drops from 240 to ~130! */
            left_px = f.px + (size_t)110 * FT_PITCH + (size_t)0 * 4u;
            top_px = f.px + (size_t)0 * FT_PITCH + (size_t)140 * 4u;
            inside_px = f.px + (size_t)115 * FT_PITCH + (size_t)150 * 4u;
            if (left_px[0] < 200u || left_px[2] > 180u || left_px[2] < 80u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 top-left x=0 wrap got (%u,%u,%u), want R~240 B~130",
                               (unsigned)left_px[0], (unsigned)left_px[1], (unsigned)left_px[2]);
            }
            if (top_px[1] < 200u || top_px[2] > 180u || top_px[2] < 80u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 top-left y=0 wrap got (%u,%u,%u), want G~240 B~130",
                               (unsigned)top_px[0], (unsigned)top_px[1], (unsigned)top_px[2]);
            }
            LNV_CHECK(inside_px[2] >= 180u);
        } else if (sub == 2) {
            /* Subcase 2: bottom-right corner of 6000x6000 layer (bounds at -5840, -5880). */
            const unsigned char *right_px, *bot_px;
            k.bounds = lnv_rect(-5840.0f, -5880.0f, 6000.0f, 6000.0f);
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki2243_draw_, &k));
            bytes = ki2243_pool_bytes_(f.r2d);
            if (bytes > 4u * 1024u * 1024u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 bottom-right pool bytes=%u KiB (want <= 4096 KiB)",
                               (unsigned)(bytes >> 10));
            }
            ft_read(&f);
            /* At (159, 5): x<160 is right_edge (240,20,20), wrapped x>=160 is left_edge (240,20,240) -> B~130. */
            right_px = f.px + (size_t)5 * FT_PITCH + (size_t)159 * 4u;
            /* At (5, 119): y<120 is bot_edge (20,240,20), wrapped y>=120 is top_edge (20,240,240) -> B~130. */
            bot_px = f.px + (size_t)119 * FT_PITCH + (size_t)5 * 4u;
            if (right_px[0] < 200u || right_px[2] < 80u || right_px[2] > 180u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 bottom-right x=159 wrap got (%u,%u,%u), want R~240 B~130",
                               (unsigned)right_px[0], (unsigned)right_px[1], (unsigned)right_px[2]);
            }
            if (bot_px[1] < 200u || bot_px[2] < 80u || bot_px[2] > 180u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 bottom-right y=119 wrap got (%u,%u,%u), want G~240 B~130",
                               (unsigned)bot_px[0], (unsigned)bot_px[1], (unsigned)bot_px[2]);
            }
        } else if (sub == 3) {
            /* Subcase 3: exact pixel-for-pixel match between a 6000x6000 strip-wrapped layer and a 320x240 reference
             * layer that has the exact same border bands within reach of the top-left corner. */
            unsigned char *ref_px = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
            LNV_REQUIRE(ref_px != NULL);
            k.bounds = lnv_rect(0.0f, 0.0f, 320.0f, 240.0f);
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki2243_draw_, &k));
            ft_read(&f);
            memcpy(ref_px, f.px, (size_t)FT_PITCH * FT_H);

            k.bounds = lnv_rect(0.0f, 0.0f, 6000.0f, 6000.0f);
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki2243_draw_, &k));
            ft_read(&f);
            {
                int x, y, worst = 0;
                for (y = 0; y < 80; ++y) {
                    for (x = 0; x < 80; ++x) {
                        int ch;
                        const unsigned char *a = f.px + (size_t)y * FT_PITCH + (size_t)x * 4u;
                        const unsigned char *b = ref_px + (size_t)y * FT_PITCH + (size_t)x * 4u;
                        for (ch = 0; ch < 4; ++ch) {
                            int d = (int)a[ch] - (int)b[ch];
                            if (d < 0) d = -d;
                            if (d > worst) worst = d;
                        }
                    }
                }
                if (worst > 2) {
                    lnv_test_failf(__FILE__, __LINE__, "ki2243 6000x6000 vs 320x240 corner max diff=%d (want <= 2)", worst);
                }
            }
            free(ref_px);
        } else {
            /* Subcase 4: multi-step [COLOR_MATRIX(swap R<->G), BLUR(REPEAT)] on 6000x6000 stays low-memory and wraps. */
            static const float swap_rg[20] = {
                0, 1, 0, 0, 0,
                1, 0, 0, 0, 0,
                0, 0, 1, 0, 0,
                0, 0, 0, 1, 0
            };
            const unsigned char *left_px;
            k.bounds = lnv_rect(0.0f, 0.0f, 6000.0f, 6000.0f);
            k.ops[0] = lnv_filter_color_matrix(swap_rg);
            k.ops[1] = lnv_filter_blur(12.0f);
            k.ops[1].u.blur.tile_mode = LNV_FILTER_TILE_REPEAT;
            k.op_count = 2u;
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki2243_draw_, &k));
            bytes = ki2243_pool_bytes_(f.r2d);
            if (bytes > 4u * 1024u * 1024u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 chain pool bytes=%u KiB (want <= 4096 KiB)",
                               (unsigned)(bytes >> 10));
            }
            ft_read(&f);
            left_px = f.px + (size_t)110 * FT_PITCH + (size_t)0 * 4u;
            if (left_px[1] < 200u || left_px[2] > 180u || left_px[2] < 80u) {
                lnv_test_failf(__FILE__, __LINE__, "ki2243 chain x=0 wrap got (%u,%u,%u), want G~240 B~130",
                               (unsigned)left_px[0], (unsigned)left_px[1], (unsigned)left_px[2]);
            }
        }
        f.r2d->caps.max_texture_2d = saved_max;
        ft_destroy(&f);
    }
}

/* ---- KI-306: CLAMP/MIRROR/REPEAT blur must not darken edges when width + 2*reach > max_texture_2d ---- */

typedef struct Ki306Case_ {
    LnvFilterOp op;
    uint32_t w, h;
    bool split_colors;
    bool backdrop;
} Ki306Case_;

static void ki306_draw_(LnvCanvas *c, void *user)
{
    const Ki306Case_ *k = (const Ki306Case_ *)user;
    LnvPaint green = lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u));
    LnvPaint red = lnv_paint_solid(lnv_color8(240u, 0u, 0u, 255u));
    LnvPaint blue = lnv_paint_solid(lnv_color8(0u, 0u, 240u, 255u));
    if (k->backdrop) {
        LnvCanvasBackdrop bd = lnv_canvas_backdrop_default();
        if (k->split_colors) {
            lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)k->w * 0.5f, (float)k->h), &red);
            lnv_canvas_fill_rect(c, lnv_rect((float)k->w * 0.5f, 0.0f, (float)k->w * 0.5f, (float)k->h), &blue);
        } else {
            lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)k->w, (float)k->h), &green);
        }
        bd.rect = lnv_rect(0.0f, 0.0f, (float)k->w, (float)k->h);
        bd.filters = &k->op;
        bd.filter_count = 1u;
        lnv_canvas_draw_backdrop(c, &bd);
    } else {
        LnvCanvasLayer l = lnv_canvas_layer_default();
        l.bounds = lnv_rect(0.0f, 0.0f, (float)k->w, (float)k->h);
        l.filters = &k->op;
        l.filter_count = 1u;
        lnv_canvas_push_layer(c, &l);
        if (k->split_colors) {
            lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)k->w * 0.5f, (float)k->h), &red);
            lnv_canvas_fill_rect(c, lnv_rect((float)k->w * 0.5f, 0.0f, (float)k->w * 0.5f, (float)k->h), &blue);
        } else {
            lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)k->w, (float)k->h), &green);
        }
        lnv_canvas_pop(c);
    }
}

static void ki306_readback_(FtFx *f, LnvGpuTexture rt, LnvGpuBuffer rb, uint32_t w, uint32_t h, uint32_t pitch,
                            unsigned char *px)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = w;
    reg.height = h;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, rb, 0u, px, (uint64_t)pitch * h));
}

static void run_ki306_blur_edge_at_max_tex(LnvGpuBackend backend)
{
    static const float sigmas[3] = {4.0f, 32.0f, 64.0f};
    const uint32_t w = 512u, h = 128u, pitch = 512u * 4u;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt_old, rt;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    unsigned char *px, *ref_px;
    FtFx f;
    uint32_t saved_max, si, bi;
    LnvFilterTileMode mode;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    rt_old = f.rt;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);
    px = (unsigned char *)calloc(pitch, h);
    ref_px = (unsigned char *)calloc(pitch, h);
    LNV_REQUIRE(px != NULL && ref_px != NULL);
    f.rt = rt;
    saved_max = f.r2d->caps.max_texture_2d;

    for (bi = 0u; bi < 2u; ++bi) {
        for (mode = LNV_FILTER_TILE_CLAMP; mode <= LNV_FILTER_TILE_REPEAT; ++mode) {
            for (si = 0u; si < 3u; ++si) {
                Ki306Case_ k;
                const unsigned char *left, *right, *top, *bot;
                memset(&k, 0, sizeof(k));
                k.op = lnv_filter_blur(sigmas[si]);
                k.op.u.blur.tile_mode = mode;
                k.w = w;
                k.h = h;
                k.backdrop = bi != 0u;

                /* Part A: solid opaque green must stay (0, 255, 0, 255) at all four edges when capped at max_texture_2d = w. */
                k.split_colors = false;
                f.r2d->caps.max_texture_2d = w;
                LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki306_draw_, &k));
                f.r2d->caps.max_texture_2d = saved_max;
                ki306_readback_(&f, rt, rb, w, h, pitch, px);
                left = px + (size_t)64 * pitch + (size_t)0 * 4u;
                right = px + (size_t)64 * pitch + (size_t)(w - 1u) * 4u;
                top = px + (size_t)0 * pitch + (size_t)256 * 4u;
                bot = px + (size_t)(h - 1u) * pitch + (size_t)256 * 4u;
                if (left[1] < 252u || right[1] < 252u || top[1] < 252u || bot[1] < 252u) {
                    lnv_test_failf(__FILE__, __LINE__,
                                   "ki306 %s mode=%u sigma=%.0f darkened edge: L=%u R=%u T=%u B=%u (want >= 252)",
                                   k.backdrop ? "backdrop" : "layer", (unsigned)mode, (double)sigmas[si],
                                   (unsigned)left[1], (unsigned)right[1], (unsigned)top[1], (unsigned)bot[1]);
                }

                /* Part B: split red/blue must match the uncapped max_texture_2d reference across the entire canvas. */
                k.split_colors = true;
                f.r2d->caps.max_texture_2d = saved_max;
                LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki306_draw_, &k));
                ki306_readback_(&f, rt, rb, w, h, pitch, ref_px);

                f.r2d->caps.max_texture_2d = w;
                LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), ki306_draw_, &k));
                f.r2d->caps.max_texture_2d = saved_max;
                ki306_readback_(&f, rt, rb, w, h, pitch, px);
                {
                    uint32_t x, y;
                    int worst = 0;
                    for (y = 0u; y < h; ++y) {
                        for (x = 0u; x < w; ++x) {
                            int ch;
                            const unsigned char *a = px + (size_t)y * pitch + (size_t)x * 4u;
                            const unsigned char *b = ref_px + (size_t)y * pitch + (size_t)x * 4u;
                            for (ch = 0; ch < 4; ++ch) {
                                int d = (int)a[ch] - (int)b[ch];
                                if (d < 0) d = -d;
                                if (d > worst) worst = d;
                            }
                        }
                    }
                    if (worst > 2) {
                        lnv_test_failf(__FILE__, __LINE__,
                                       "ki306 %s mode=%u sigma=%.0f capped vs uncapped max diff=%d (want <= 2)",
                                       k.backdrop ? "backdrop" : "layer", (unsigned)mode, (double)sigmas[si], worst);
                    }
                }
            }
        }
    }

    free(ref_px);
    free(px);
    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, rt);
    f.rt = rt_old;
    ft_destroy(&f);
}
#else
static void run_ki308_huge_shadow_offset(LnvGpuBackend backend) { LNV_UNUSED(backend); }
static void run_ki304_inner_outline_at_max_tex(LnvGpuBackend backend) { LNV_UNUSED(backend); }
static void run_ki2243_blur_repeat_memory(LnvGpuBackend backend) { LNV_UNUSED(backend); }
static void run_ki306_blur_edge_at_max_tex(LnvGpuBackend backend) { LNV_UNUSED(backend); }
#endif

/* ---- rv425 & rv418b missing regression coverage ----------------------------------------------------- */

static float rv_srgb_to_lin_(float s)
{
    return (s <= 0.04045f) ? (s / 12.92f) : powf((s + 0.055f) / 1.055f, 2.4f);
}

static float rv_lin_to_srgb_(float l)
{
    float c = l < 0.0f ? 0.0f : (l > 1.0f ? 1.0f : l);
    return (c <= 0.0031308f) ? (12.92f * c) : (1.055f * powf(c, 1.0f / 2.4f) - 0.055f);
}

typedef struct Rv425ClipCtx_ {
    LnvCanvasGlass glass;
    int mode; /* 0 = none, 1 = rounded rect clip, 2 = path clip, 3 = smaller rect clip */
    bool push_opacity;
    float pushed_opacity;
    bool push_add_blend;
} Rv425ClipCtx_;

static void rv425_draw_ctx_(LnvCanvas *c, void *user)
{
    const Rv425ClipCtx_ *k = (const Rv425ClipCtx_ *)user;
    LnvPathData diamond;
    LnvPathVerb verbs[5];
    LnvVec2 pts[4];
    ft_content(c, NULL);
    if (k->mode == 1) {
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(36.0f, 26.0f, 64.0f, 54.0f), lnv_corner_radii(18.0f));
    } else if (k->mode == 2) {
        pts[0] = lnv_vec2(68.0f, 16.0f);
        pts[1] = lnv_vec2(114.0f, 52.0f);
        pts[2] = lnv_vec2(68.0f, 88.0f);
        pts[3] = lnv_vec2(22.0f, 52.0f);
        verbs[0] = LNV_PATH_MOVE_TO;
        verbs[1] = LNV_PATH_LINE_TO;
        verbs[2] = LNV_PATH_LINE_TO;
        verbs[3] = LNV_PATH_LINE_TO;
        verbs[4] = LNV_PATH_CLOSE;
        memset(&diamond, 0, sizeof(diamond));
        diamond.verbs = verbs;
        diamond.verb_count = 5u;
        diamond.points = pts;
        diamond.point_count = 4u;
        lnv_canvas_push_clip_path(c, &diamond, LNV_FILL_NONZERO);
    } else if (k->mode == 3) {
        lnv_canvas_push_clip_rect(c, lnv_rect(26.0f, 24.0f, 34.0f, 48.0f));
    }
    if (k->push_opacity) lnv_canvas_push_opacity(c, k->pushed_opacity);
    if (k->push_add_blend) lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
    lnv_canvas_draw_glass(c, &k->glass);
    if (k->push_add_blend) lnv_canvas_pop(c);
    if (k->push_opacity) lnv_canvas_pop(c);
    if (k->mode != 0) lnv_canvas_pop(c);
}

static void rv425_draw_srgb_lit_(LnvCanvas *c, void *user)
{
    const LnvCanvasGlass *g = (const LnvCanvasGlass *)user;
    LnvPaint bg = lnv_paint_solid(lnv_color8(40u, 80u, 120u, 255u));
    lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)FT_W, (float)FT_H), &bg);
    lnv_canvas_draw_glass(c, g);
}

/* Covers all 8 gaps from rv425-agent.md ("没有测试的行为"). */
static void run_glass_rv425(LnvGpuBackend backend)
{
    LnvGlassShape s[3];
    LnvCanvasGlass g;
    Rv425ClipCtx_ k;
    GlPlace at;
    unsigned char *ref_px = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    FtFx f;
    int x, y, d, bx = 0, by = 0;

    LNV_REQUIRE(ref_px != NULL);
    memset(&at, 0, sizeof(at));
    at.scale = 1.0f;
    at.snapped = true;

    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        /* 1. Rounded-rect clip and path clip applied in shader (compare against masked unclipped glass). */
        {
            Ref scene = bd_scene(), behind = bd_copy(scene), full = bd_copy(scene), want;
            LnvGlassShape cs = gl_piece(20.0f, 20.0f, 100.0f, 70.0f, 10.0f);
            memset(&k, 0, sizeof(k));
            k.glass = lnv_canvas_glass_default();
            k.glass.shapes = &cs;
            k.glass.shape_count = 1u;
            k.glass.shadow = lnv_color8(80u, 0u, 40u, 200u);
            k.glass.shadow_sigma = 4.0f;
            k.glass.shadow_offset = lnv_vec2(8.0f, 6.0f);
            gl_apply(full, behind, &k.glass, &at);

            /* 1a: rounded-rect clip (36,26,64,54,r=18). */
            want = bd_copy(scene);
            bd_apply(want, full, lnv_rect(36.0f, 26.0f, 64.0f, 54.0f), 18.0f, 1.0f);
            k.mode = 1;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            bd_compare(&f, want, 5, "rv425 rounded-rect clip");
            free(want.p);

            /* 1b: diamond path clip (68,16)-(114,52)-(68,88)-(22,52). */
            k.mode = 2;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            for (y = 0; y < FT_H; ++y) {
                for (x = 0; x < FT_W; ++x) {
                    float dx = fabsf(((float)x + 0.5f) - 68.0f) / 46.0f;
                    float dy = fabsf(((float)y + 0.5f) - 52.0f) / 36.0f;
                    float dist = dx + dy;
                    if (dist < 0.90f || dist > 1.10f) {
                        const float *exp_p = (dist < 1.0f) ? ref_at(full, x + FT_PAD, y + FT_PAD)
                                                           : ref_at(scene, x + FT_PAD, y + FT_PAD);
                        const unsigned char *got_p = f.px + (size_t)y * FT_PITCH + (size_t)x * 4u;
                        int c;
                        for (c = 0; c < 4; ++c) {
                            int e = (int)floorf(exp_p[c] * 255.0f + 0.5f);
                            int diff = abs((int)got_p[c] - e);
                            if (diff > 5) {
                                lnv_test_failf(__FILE__, __LINE__, "rv425 path clip off by %d at (%d,%d) ch %d", diff, x, y, c);
                            }
                        }
                    }
                }
            }
            free(full.p);
            free(behind.p);
            free(scene.p);
        }

        /* 2. Smaller rect clip still samples backdrop outside clip (refraction matches unclipped inside clip). */
        {
            LnvGlassShape cs = gl_piece(20.0f, 16.0f, 100.0f, 70.0f, 16.0f);
            memset(&k, 0, sizeof(k));
            k.glass = lnv_canvas_glass_default();
            k.glass.shapes = &cs;
            k.glass.shape_count = 1u;
            k.glass.refraction = 2.2f;
            k.glass.bevel = 20.0f;
            k.glass.depth = 20.0f;
            k.mode = 0;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            memcpy(ref_px, f.px, (size_t)FT_PITCH * FT_H);
            k.mode = 3;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            for (y = 26; y < 70; ++y) {
                for (x = 28; x < 58; ++x) {
                    const unsigned char *a = ref_px + (size_t)y * FT_PITCH + (size_t)x * 4u;
                    const unsigned char *b = f.px + (size_t)y * FT_PITCH + (size_t)x * 4u;
                    int c;
                    for (c = 0; c < 4; ++c) {
                        if (abs((int)a[c] - (int)b[c]) > 1) {
                            lnv_test_failf(__FILE__, __LINE__, "rv425 clip-backdrop mismatch at (%d,%d) ch %d (%u vs %u)",
                                           x, y, c, (unsigned)a[c], (unsigned)b[c]);
                        }
                    }
                }
            }
        }

        /* 3. lnv_canvas_push_opacity matches glass.opacity. */
        {
            LnvGlassShape cs = gl_piece(30.0f, 20.0f, 90.0f, 60.0f, 18.0f);
            memset(&k, 0, sizeof(k));
            k.glass = lnv_canvas_glass_default();
            k.glass.shapes = &cs;
            k.glass.shape_count = 1u;
            k.glass.tint = lnv_color8(20u, 80u, 220u, 180u);
            k.glass.opacity = 0.55f;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            memcpy(ref_px, f.px, (size_t)FT_PITCH * FT_H);
            k.glass.opacity = 1.0f;
            k.push_opacity = true;
            k.pushed_opacity = 0.55f;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            d = bd_difference(f.px, ref_px, &bx, &by);
            if (d > 1) lnv_test_failf(__FILE__, __LINE__, "rv425 push_opacity off by %d at (%d,%d)", d, bx, by);
        }

        /* 5. Empty shape in the middle does not shift count/indexing. */
        {
            LnvGlassShape s2[2], s3[3];
            s2[0] = gl_piece(18.0f, 26.0f, 52.0f, 44.0f, 14.0f);
            s2[1] = gl_piece(80.0f, 34.0f, 48.0f, 42.0f, 14.0f);
            s3[0] = s2[0];
            s3[1] = gl_piece(50.0f, 30.0f, 0.0f, 24.0f, 5.0f);
            s3[2] = s2[1];
            memset(&k, 0, sizeof(k));
            k.glass = lnv_canvas_glass_default();
            k.glass.shapes = s2;
            k.glass.shape_count = 2u;
            k.glass.merge = 10.0f;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            memcpy(ref_px, f.px, (size_t)FT_PITCH * FT_H);
            k.glass.shapes = s3;
            k.glass.shape_count = 3u;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            d = bd_difference(f.px, ref_px, &bx, &by);
            if (d > 0) lnv_test_failf(__FILE__, __LINE__, "rv425 empty-middle shape off by %d at (%d,%d)", d, bx, by);
        }

        /* 6. Non-zero horizontal shadow offset scales with content scale. */
        {
            GlDraw t;
            s[0] = gl_piece(12.0f, 10.0f, 44.0f, 30.0f, 10.0f);
            t = gl_default(s, 1u);
            t.at.scale = 2.0f;
            t.glass.shadow = lnv_color8(120u, 0u, 40u, 220u);
            t.glass.shadow_sigma = 2.0f;
            t.glass.shadow_offset = lnv_vec2(12.0f, 0.0f);
            gl_check(&f, &t, ft_bg, 0.0f, "rv425 scaled horizontal shadow offset");
        }

        /* 7. Struct size short of the last field (`opacity`) is rejected. (sizeof=88 includes 4B tail pad.) */
        {
            s[0] = gl_piece(30.0f, 20.0f, 90.0f, 60.0f, 20.0f);
            g = lnv_canvas_glass_default();
            g.shapes = s;
            g.shape_count = 1u;
            g.size = (uint32_t)offsetof(LnvCanvasGlass, opacity);
            LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g), LNV_ERR_INVALID_ARGUMENT);
            g.size = (uint32_t)offsetof(LnvCanvasGlass, opacity) + (uint32_t)sizeof(g.opacity) - 1u;
            LNV_CHECK_EQ_INT(ft_render(&f, 1.0f, ft_bg, gl_draw_plain, &g), LNV_ERR_INVALID_ARGUMENT);
        }

        /* 8. Glass ignores canvas blend mode (ADD matches NORMAL). */
        {
            LnvGlassShape cs = gl_piece(30.0f, 20.0f, 90.0f, 60.0f, 18.0f);
            memset(&k, 0, sizeof(k));
            k.glass = lnv_canvas_glass_default();
            k.glass.shapes = &cs;
            k.glass.shape_count = 1u;
            k.glass.tint = lnv_color8(180u, 60u, 30u, 150u);
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            memcpy(ref_px, f.px, (size_t)FT_PITCH * FT_H);
            k.push_add_blend = true;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv425_draw_ctx_, &k));
            ft_read(&f);
            d = bd_difference(f.px, ref_px, &bx, &by);
            if (d > 0) lnv_test_failf(__FILE__, __LINE__, "rv425 canvas blend mode leaked by %d at (%d,%d)", d, bx, by);
        }
        ft_destroy(&f);
    }

    /* 4. sRGB target converts highlight AND shadow colors to linear light (two separate shader paths). */
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB)) {
        LnvGlassShape cs = gl_piece(30.0f, 20.0f, 80.0f, 60.0f, 16.0f);
        LnvCanvasGlass sg = lnv_canvas_glass_default();
        const unsigned char *sp, *hp;
        float bg_r = rv_srgb_to_lin_(40.0f / 255.0f), bg_g = rv_srgb_to_lin_(80.0f / 255.0f), bg_b = rv_srgb_to_lin_(120.0f / 255.0f);
        float sh_a = 180.0f / 255.0f;
        float exp_sh_r = rv_lin_to_srgb_(rv_srgb_to_lin_(200.0f / 255.0f) * sh_a + bg_r * (1.0f - sh_a)) * 255.0f;
        float exp_sh_g = rv_lin_to_srgb_(rv_srgb_to_lin_(100.0f / 255.0f) * sh_a + bg_g * (1.0f - sh_a)) * 255.0f;
        float exp_sh_b = rv_lin_to_srgb_(rv_srgb_to_lin_(40.0f / 255.0f) * sh_a + bg_b * (1.0f - sh_a)) * 255.0f;
        int best_hi_diff = 999;

        sg.shapes = &cs;
        sg.shape_count = 1u;
        sg.refraction = 1.0f;
        sg.bevel = 0.0f;
        sg.tint = lnv_color8(0u, 0u, 0u, 0u);
        sg.light = lnv_vec2(0.0f, -1.0f);
        sg.highlight = lnv_color8(255u, 140u, 40u, 180u);
        sg.shadow = lnv_color8(200u, 100u, 40u, 180u);
        sg.shadow_sigma = 1.0f;
        sg.shadow_offset = lnv_vec2(0.0f, 16.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(40u, 80u, 120u, 255u), rv425_draw_srgb_lit_, &sg));
        ft_read(&f);

        /* Pure shadow interior below glass (x=70, y=88): solidly inside shifted shadow, outside glass. */
        sp = f.px + (size_t)88 * FT_PITCH + (size_t)70 * 4u;
        if (fabsf((float)sp[0] - exp_sh_r) > 4.0f || fabsf((float)sp[1] - exp_sh_g) > 4.0f ||
            fabsf((float)sp[2] - exp_sh_b) > 4.0f) {
            lnv_test_failf(__FILE__, __LINE__, "rv425 sRGB shadow got (%u,%u,%u), want (%.0f,%.0f,%.0f)",
                           (unsigned)sp[0], (unsigned)sp[1], (unsigned)sp[2],
                           (double)exp_sh_r, (double)exp_sh_g, (double)exp_sh_b);
        }

        /* Top rim highlight (x=70, y=20..22): exact gleam on top edge uses sRGB->linear highlight color. */
        for (y = 20; y <= 22; ++y) {
            float d_in = ((float)y + 0.5f) - 20.0f;
            float lp = d_in / 0.9f;
            float gl = expf(-0.5f * lp * lp) * (180.0f / 255.0f);
            float er = rv_lin_to_srgb_(rv_srgb_to_lin_(1.0f) * gl + bg_r * (1.0f - gl)) * 255.0f;
            float eg = rv_lin_to_srgb_(rv_srgb_to_lin_(140.0f / 255.0f) * gl + bg_g * (1.0f - gl)) * 255.0f;
            float eb = rv_lin_to_srgb_(rv_srgb_to_lin_(40.0f / 255.0f) * gl + bg_b * (1.0f - gl)) * 255.0f;
            int mx;
            hp = f.px + (size_t)y * FT_PITCH + (size_t)70 * 4u;
            mx = (int)fmaxf(fmaxf(fabsf((float)hp[0] - er), fabsf((float)hp[1] - eg)), fabsf((float)hp[2] - eb));
            if (y == 20 && mx > 6) {
                lnv_test_failf(__FILE__, __LINE__, "rv425 sRGB highlight got (%u,%u,%u), want (%.0f,%.0f,%.0f)",
                               (unsigned)hp[0], (unsigned)hp[1], (unsigned)hp[2],
                               (double)er, (double)eg, (double)eb);
            }
            if (mx < best_hi_diff) best_hi_diff = mx;
        }
        LNV_CHECK(best_hi_diff <= 6);
        ft_destroy(&f);
    }
    free(ref_px);
}

typedef struct Rv418bCtx_ {
    LnvFilterOp blur;
    LnvRender2DShader shader;
    LnvGpuTexture tex;
    LnvGpuYuvFrame yuv;
    int kind;
} Rv418bCtx_;

static void rv418b_draw_linear_replay_(LnvCanvas *c, void *user)
{
    const Rv418bCtx_ *k = (const Rv418bCtx_ *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint r1 = lnv_paint_solid(lnv_color8(200u, 120u, 60u, 255u));
    LnvPaint r2 = lnv_paint_solid(lnv_color8(128u, 180u, 220u, 180u));
    LnvCanvasBackdrop b = bd_glass(lnv_rect(20.0f, 20.0f, 80.0f, 60.0f), &k->blur, 1u);
    l.bounds = lnv_rect(10.0f, 10.0f, 120.0f, 90.0f);
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, lnv_rect(10.0f, 10.0f, 120.0f, 90.0f), &r1);
    /* Force p->blends = true so outer backdrop replays inner layer separately and composites via r2d_replay_composite. */
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
    lnv_canvas_fill_rect(c, lnv_rect(10.0f, 10.0f, 120.0f, 90.0f), &r2);
    lnv_canvas_pop(c);
    if (k->kind == 1) lnv_canvas_draw_backdrop(c, &b);
    lnv_canvas_pop(c);
}

static void rv418b_draw_two_glass_layer_(LnvCanvas *c, void *user)
{
    const Rv418bCtx_ *k = (const Rv418bCtx_ *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvCanvasBackdrop b1 = bd_glass(lnv_rect(20.0f, 20.0f, 90.0f, 60.0f), &k->blur, 1u);
    LnvCanvasBackdrop b2 = bd_glass(lnv_rect(45.0f, 20.0f, 90.0f, 60.0f), &k->blur, 1u);
    LnvCanvasBackdrop b3 = bd_glass(lnv_rect(70.0f, 20.0f, 70.0f, 60.0f), &k->blur, 1u);
    l.bounds = lnv_rect(10.0f, 10.0f, 140.0f, 80.0f);
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_draw_backdrop(c, &b1);
    lnv_canvas_draw_backdrop(c, &b2);
    lnv_canvas_draw_backdrop(c, &b3);
    lnv_canvas_pop(c);
}

static void rv418b_draw_skip_case_(LnvCanvas *c, void *user)
{
    const Rv418bCtx_ *k = (const Rv418bCtx_ *)user;
    LnvPaint red = lnv_paint_solid(lnv_color8(240u, 30u, 30u, 255u));
    LnvCanvasBackdrop b = bd_glass(lnv_rect(0.0f, 0.0f, 20.0f, 20.0f), &k->blur, 1u);
    LnvMat3 m;
    /* LnvCustomUniforms of r2d_test_custom.hlsl: the tint, then tex_mix, wave_amp, aspect_scale and alpha_mul */
    float params[8] = {0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 1.0f, 1.0f, 1.0f};
    if (k->kind == 0) {
        /* YUV video frame at (40,40,30,30) (right edge x=70, center x=55); glass overlaps only the right rim (x=66..84). */
        lnv_canvas_draw_yuv(c, &k->yuv, lnv_rect(40.0f, 40.0f, 30.0f, 30.0f),
                            lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_NEAREST);
        b.rect = lnv_rect(66.0f, 46.0f, 18.0f, 18.0f);
    } else if (k->kind == 1) {
        /* Thin horizontal bar rotated 45 deg around (80,60): unrotated y in [56,64], rotated corner reaches (112,92). */
        m = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_rotate(0.785398f));
        lnv_canvas_push_transform(c, &m);
        lnv_canvas_fill_rect(c, lnv_rect(-50.0f, -4.0f, 100.0f, 8.0f), &red);
        lnv_canvas_pop(c);
        b.rect = lnv_rect(100.0f, 80.0f, 24.0f, 24.0f);
    } else {
        /* Custom shader with big stroke/AA margin placed just beside glass. */
        m = lnv_mat3_translate(0.0f, 0.0f);
        lnv_canvas_push_transform(c, &m);
        lnv_canvas_draw_custom(c, lnv_rect(38.0f, 38.0f, 32.0f, 32.0f), k->shader, params, k->tex, k->tex);
        lnv_canvas_pop(c);
        b.rect = lnv_rect(39.0f, 39.0f, 12.0f, 12.0f);
    }
    lnv_canvas_draw_backdrop(c, &b);
}

static void rv418b_draw_snap_(LnvCanvas *c, void *user)
{
    const Rv418bCtx_ *k = (const Rv418bCtx_ *)user;
    LnvFilterOp lift = lnv_filter_gain_offset(1.0f, 0.5f);
    LnvCanvasBackdrop b = bd_glass(lnv_rect(30.3f, 20.4f, 50.2f, 40.2f), &lift, 1u);
    (void)k;
    lnv_canvas_draw_backdrop(c, &b);
}

static void rv418b_draw_rot_and_edge_(LnvCanvas *c, void *user)
{
    const Rv418bCtx_ *k = (const Rv418bCtx_ *)user;
    LnvFilterOp lift = lnv_filter_gain_offset(1.0f, 0.6f);
    LnvCanvasBackdrop b = bd_glass(lnv_rect(-40.0f, -2.0f, 80.0f, 4.0f), &lift, 1u);
    LnvMat3 m;
    if (k->kind == 0) {
        m = lnv_mat3_mul(lnv_mat3_translate(80.0f, 60.0f), lnv_mat3_rotate(0.6f));
        lnv_canvas_push_transform(c, &m);
        lnv_canvas_draw_backdrop(c, &b);
        lnv_canvas_pop(c);
    } else {
        /* Solid white canvas + thick refracting glass whose LEFT rim is inside the canvas at x=FT_W-14..FT_W,
         * so its surface normal points -X and Snell bends rays +X past the right edge of the result texture. */
        LnvPaint white = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
        LnvGlassShape es = gl_piece((float)FT_W - 14.0f, 36.0f, 44.0f, 48.0f, 12.0f);
        LnvCanvasGlass eg = lnv_canvas_glass_default();
        eg.shapes = &es;
        eg.shape_count = 1u;
        eg.refraction = 2.6f;
        eg.depth = 30.0f;
        eg.bevel = 20.0f;
        eg.light = lnv_vec2(0.0f, 0.0f);
        eg.tint = lnv_color8(0u, 0u, 0u, 0u);
        eg.shadow.a = 0u;
        lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, (float)FT_W, (float)FT_H), &white);
        lnv_canvas_draw_glass(c, &eg);
    }
}

/* Covers all 5 gaps from rv418b-agent.md section "不阻塞" #4. */
static void run_backdrop_rv418b(LnvGpuBackend backend)
{
    FtFx f;
    Rv418bCtx_ k;
    unsigned char *ref_px = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    unsigned char texels[8 * 8 * 4];
    int i, bx = 0, by = 0, d;

    LNV_REQUIRE(ref_px != NULL);
    memset(&k, 0, sizeof(k));
    k.blur = lnv_filter_gain_offset(1.0f, 0.0002f);
    for (i = 0; i < 64; ++i) {
        texels[i * 4 + 0] = 20u;
        texels[i * 4 + 1] = 230u;
        texels[i * 4 + 2] = 40u;
        texels[i * 4 + 3] = 255u;
    }

    /* 4.1a: sRGB target replay composite keeps linear flag (no double-gamma). */
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB)) {
        k.kind = 0;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv418b_draw_linear_replay_, &k));
        ft_read(&f);
        memcpy(ref_px, f.px, (size_t)FT_PITCH * FT_H);
        k.kind = 1;
        LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv418b_draw_linear_replay_, &k));
        ft_read(&f);
        d = bd_difference(f.px, ref_px, &bx, &by);
        if (d > 4) lnv_test_failf(__FILE__, __LINE__, "rv418b sRGB replay linear flag off by %d at (%d,%d)", d, bx, by);
        ft_destroy(&f);
    }

    /* 4.1b: RGBA16_FLOAT target replay composite keeps linear flag. */
    if (ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        LnvGpuFormatFeatures need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                    LNV_GPU_FORMAT_FEATURE_SAMPLED;
        if ((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & need) == need) {
            LnvGpuTextureDesc td;
            LnvGpuTexture rt8 = f.rt, rt16;
            LnvGpuBufferDesc bd;
            LnvGpuBuffer rb16 = {0u};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuTextureRegion reg;
            uint16_t *p0 = (uint16_t *)malloc((size_t)FT_PITCH16 * FT_H);
            uint16_t *p1 = (uint16_t *)malloc((size_t)FT_PITCH16 * FT_H);
            int x, y;
            LNV_REQUIRE(p0 != NULL && p1 != NULL);
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
            td.width = FT_W;
            td.height = FT_H;
            td.mip_levels = 1u;
            td.sample_count = 1u;
            td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
            LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt16) == LNV_OK);
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = (uint64_t)FT_PITCH16 * FT_H;
            bd.usage = LNV_GPU_BUFFER_COPY_DST;
            bd.memory = LNV_GPU_MEMORY_READBACK;
            LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb16) == LNV_OK);
            f.rt = rt16;
            k.kind = 0;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv418b_draw_linear_replay_, &k));
            LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
            memset(&reg, 0, sizeof(reg)); reg.width = FT_W; reg.height = FT_H;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt16, &reg, rb16, 0u, FT_PITCH16);
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
            LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb16, 0u, p0, (uint64_t)FT_PITCH16 * FT_H));

            k.kind = 1;
            LNV_CHECK_OK(ft_render(&f, 1.0f, ft_bg, rv418b_draw_linear_replay_, &k));
            LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt16, &reg, rb16, 0u, FT_PITCH16);
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
            LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb16, 0u, p1, (uint64_t)FT_PITCH16 * FT_H));
            for (y = 25; y < 75; ++y) {
                for (x = 25; x < 95; ++x) {
                    const uint16_t *a = (const uint16_t *)((const unsigned char *)p0 + (size_t)y * FT_PITCH16 + (size_t)x * 8u);
                    const uint16_t *b = (const uint16_t *)((const unsigned char *)p1 + (size_t)y * FT_PITCH16 + (size_t)x * 8u);
                    int c;
                    for (c = 0; c < 4; ++c) {
                        float diff = fabsf(ft_half(a[c]) - ft_half(b[c]));
                        if (diff > 0.02f) {
                            lnv_test_failf(__FILE__, __LINE__, "rv418b float replay linear flag off by %.4f at (%d,%d) ch %d",
                                           (double)diff, x, y, c);
                        }
                    }
                }
            }
            free(p0);
            free(p1);
            lnv_gpu_buffer_destroy(f.dev, rb16);
            lnv_gpu_texture_destroy(f.dev, rt16);
            f.rt = rt8;
        }

        /* 4.2: Three overlapping backdrops inside a plain layer over alpha=128 canvas (erase != blend).
         * Expect canvas=128, 1 glass=192, 2 overlapping=224, 3 overlapping=240 (per rv418b-agent.md #4). */
        {
            unsigned char a_bg, a_b1, a_b2, a_b3;
            LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(200u, 100u, 50u, 128u), rv418b_draw_two_glass_layer_, &k));
            ft_read(&f);
            a_bg = f.px[(size_t)5 * FT_PITCH + (size_t)5 * 4u + 3u];
            a_b1 = f.px[(size_t)50 * FT_PITCH + (size_t)30 * 4u + 3u];
            a_b2 = f.px[(size_t)50 * FT_PITCH + (size_t)55 * 4u + 3u];
            a_b3 = f.px[(size_t)50 * FT_PITCH + (size_t)90 * 4u + 3u];
            LNV_CHECK_EQ_U64(a_bg, 128u);
            LNV_CHECK(a_b1 >= 190u && a_b1 <= 194u);
            LNV_CHECK(a_b2 >= 222u && a_b2 <= 226u);
            LNV_CHECK(a_b3 >= 238u && a_b3 <= 242u);
        }

        /* 4.3: Replay culling handles YUV fields, rotated rects, and custom shader margins. */
        {
            LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS];
            LnvRender2DShaderDesc sd;
            LnvColor8 blue = lnv_color8(20u, 30u, 220u, 255u);
            lnv_r2d_custom_shader_r2d_test_custom(frags, &sd);
            LNV_CHECK_OK(lnv_render2d_shader_create(f.r2d, &sd, &k.shader));
            k.tex = ft_table_texture(&f, texels, 8u, 8u);
            k.yuv.size = (uint32_t)sizeof(k.yuv);
            k.yuv.planes[0] = k.tex;
            k.yuv.plane_count = 1u;
            k.yuv.layout = LNV_YUV_LAYOUT_RGBA8;
            k.yuv.width = 8u;
            k.yuv.height = 8u;
            for (i = 0; i < 3; ++i) {
                const unsigned char *p;
                k.kind = i;
                LNV_CHECK_OK(ft_render(&f, 1.0f, blue, rv418b_draw_skip_case_, &k));
                ft_read(&f);
                if (i == 0) {
                    p = f.px + (size_t)55 * FT_PITCH + (size_t)68 * 4u;
                    LNV_CHECK(p[1] > 180u && p[2] < 80u); /* green YUV right edge sampled, not skipped to blue */
                } else if (i == 1) {
                    p = f.px + (size_t)92 * FT_PITCH + (size_t)112 * 4u;
                    LNV_CHECK(p[0] > 180u && p[2] < 80u); /* rotated red bar sampled, not skipped to blue */
                } else {
                    p = f.px + (size_t)44 * FT_PITCH + (size_t)44 * 4u;
                    LNV_CHECK(p[1] > 100u || p[0] > 100u); /* custom shader visible, not skipped to blue */
                }
            }
            lnv_gpu_texture_destroy(f.dev, k.tex);
            lnv_render2d_shader_destroy(f.r2d, k.shader);
        }

        /* 4.4: Snapped glass edges align exactly to integer pixels (30.3 -> 30, 20.4 -> 20, 80.5 -> 81). */
        {
            LnvColor8 dark = lnv_color8(10u, 10u, 20u, 255u);
            const unsigned char *p_in, *p_out;
            k.kind = 1;
            LNV_CHECK_OK(ft_render(&f, 1.0f, dark, rv418b_draw_snap_, &k));
            ft_read(&f);
            p_in = f.px + (size_t)40 * FT_PITCH + (size_t)30 * 4u;
            p_out = f.px + (size_t)40 * FT_PITCH + (size_t)29 * 4u;
            /* Pixel x=30 must be fully inside (bright lifted), pixel x=29 fully outside (exact dark bg). */
            LNV_CHECK(p_in[0] > 120u);
            LNV_CHECK(p_out[0] == 10u);
        }

        /* 4.5: Rotated glass AA margin and result-texture edge clamping. */
        {
            LnvColor8 dark = lnv_color8(10u, 10u, 20u, 255u);
            int rx, ry, aa_lit = 0;
            k.kind = 0;
            LNV_CHECK_OK(ft_render(&f, 1.0f, dark, rv418b_draw_rot_and_edge_, &k));
            ft_read(&f);
            /* Every pixel just outside the rotated 80x4 rect (in [0.05, 0.45] px outside its long side)
             * gets anti-aliased coverage ONLY if r2d_aa_margin expanded the quad beyond exact rect edges. */
            for (ry = 40; ry <= 86; ++ry) {
                for (rx = 44; rx <= 116; ++rx) {
                    float dx = ((float)rx + 0.5f) - 80.0f;
                    float dy = ((float)ry + 0.5f) - 60.0f;
                    float c = cosf(-0.6f), s = sinf(-0.6f);
                    float lx = fabsf(dx * c - dy * s) - 40.0f;
                    float ly = fabsf(dx * s + dy * c) - 2.0f;
                    if (lx < 0.0f && ly > 0.05f && ly < 0.45f) {
                        if (f.px[(size_t)ry * FT_PITCH + (size_t)rx * 4u + 0u] > 12u) aa_lit++;
                    }
                }
            }
            LNV_CHECK(aa_lit > 10);

            k.kind = 1;
            LNV_CHECK_OK(ft_render(&f, 1.0f, dark, rv418b_draw_rot_and_edge_, &k));
            ft_read(&f);
            /* Rays bending +X off the right edge of the canvas must clamp to white, never read texture padding. */
            for (ry = 52; ry <= 68; ++ry) {
                const unsigned char *p = f.px + (size_t)ry * FT_PITCH + (size_t)(FT_W - 2) * 4u;
                LNV_CHECK(p[0] >= 250u && p[1] >= 250u && p[2] >= 250u && p[3] == 255u);
            }
        }

        ft_destroy(&f);
    }
    free(ref_px);
}

/* ---- Bloom (RFC-0029 §3.4) ------------------------------------------------------------------------------- */

/* The reference is the published filter (Jimenez 2014) written down directly: whole grids of cells, thirteen
 * averages of 2 x 2 cells on the way down, nine bilinear samples on the way up. It knows nothing about which part of
 * a grid is needed, how far the light can be seen, or which texture holds what. */

static const LnvColor8 bl_bg = {18u, 20u, 28u, 255u};

/* Cells (x0, y0) to (x0 + w, y0 + h) of a grid; everything else is empty. */
typedef struct BlGrid {
    int x0, y0, w, h;
    float *p;
} BlGrid;

/* Cells of 2^k pixels that cover the reference plane, the grid beginning at pixel (ax, ay) of the target. */
static BlGrid bl_grid(int k, int ax, int ay)
{
    float n = (float)(1 << k);
    BlGrid g;
    g.x0 = (int)floorf((float)(-FT_PAD - ax) / n) - 4;
    g.y0 = (int)floorf((float)(-FT_PAD - ay) / n) - 4;
    g.w = (int)ceilf((float)(FT_W + FT_PAD - ax) / n) + 4 - g.x0;
    g.h = (int)ceilf((float)(FT_H + FT_PAD - ay) / n) + 4 - g.y0;
    g.p = (float *)calloc((size_t)g.w * (size_t)g.h * 4u, sizeof(float));
    if (g.p == NULL) {
        fprintf(stderr, "out of memory for a reference grid\n");
        exit(2);
    }
    return g;
}

static const float *bl_cell(const BlGrid *g, int x, int y)
{
    static const float none[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    if (x < g->x0 || y < g->y0 || x >= g->x0 + g->w || y >= g->y0 + g->h) return none;
    return g->p + ((size_t)(y - g->y0) * (size_t)g->w + (size_t)(x - g->x0)) * 4u;
}

/* The light that a stored colour gives. */
static void bl_light(const float c[4], const LnvFilterBloom *b, bool linear, float out[3])
{
    float m = 0.0f, a = c[3], knee = b->threshold * b->soft_knee, soft, over, share;
    int k;
    for (k = 0; k < 3; ++k) m = c[k] > m ? c[k] : m;
    if (a < (m < 1.0f ? m : 1.0f)) a = m < 1.0f ? m : 1.0f;   /* light without coverage counts as if it had some */
    if (a > 1.0f) a = 1.0f;
    m = a > 0.0f ? m / a : 0.0f;
    if (linear) m = m <= 0.0031308f ? 12.92f * m : 1.055f * powf(m, 1.0f / 2.4f) - 0.055f;
    over = m - b->threshold;
    soft = over + knee;
    soft = soft < 0.0f ? 0.0f : (soft > 2.0f * knee ? 2.0f * knee : soft);
    soft = knee > 0.0f ? soft * soft / (4.0f * knee) : 0.0f;
    share = m > 0.0f ? (soft > over ? soft : over) / m : 0.0f;
    if (share < 0.0f) share = 0.0f;
    for (k = 0; k < 3; ++k) out[k] = c[k] * share;
}

/* Bilinear sample; the middle of cell i is at i + 0.5. */
static void bl_sample(const BlGrid *g, float x, float y, float out[3])
{
    int x0 = (int)floorf(x - 0.5f), y0 = (int)floorf(y - 0.5f), i, k;
    float fx = x - 0.5f - (float)x0, fy = y - 0.5f - (float)y0;
    out[0] = out[1] = out[2] = 0.0f;
    for (i = 0; i < 4; ++i) {
        const float *c = bl_cell(g, x0 + (i & 1), y0 + (i >> 1));
        float w = ((i & 1) != 0 ? fx : 1.0f - fx) * ((i >> 1) != 0 ? fy : 1.0f - fy);
        for (k = 0; k < 3; ++k) out[k] += c[k] * w;
    }
}

/* Enlarge by two with a tent of 3 x 3 cells: the light at cell (x, y) of the finer grid. */
static void bl_tent(const BlGrid *g, int x, int y, float out[3])
{
    int i, k;
    out[0] = out[1] = out[2] = 0.0f;
    for (i = 0; i < 9; ++i) {
        int dx = i % 3 - 1, dy = i / 3 - 1;
        float s[3], w = (dx == 0 ? 0.5f : 0.25f) * (dy == 0 ? 0.5f : 0.25f);
        bl_sample(g, ((float)x + 0.5f) * 0.5f + (float)dx, ((float)y + 0.5f) * 0.5f + (float)dy, s);
        for (k = 0; k < 3; ++k) out[k] += s[k] * w;
    }
}

static BlGrid bl_reduce(const BlGrid *from, int k, int ax, int ay, const LnvFilterBloom *b, bool linear)
{
    BlGrid to = bl_grid(k, ax, ay);
    int x, y, tap, i, n, lit[4] = {1 << 20, 1 << 20, -(1 << 20), -(1 << 20)};
    for (y = from->y0; y < from->y0 + from->h; ++y) {   /* what is not empty; elsewhere there is nothing to add up */
        for (x = from->x0; x < from->x0 + from->w; ++x) {
            const float *c = bl_cell(from, x, y);
            if (c[0] == 0.0f && c[1] == 0.0f && c[2] == 0.0f) continue;
            if (x < lit[0]) lit[0] = x;
            if (y < lit[1]) lit[1] = y;
            if (x > lit[2]) lit[2] = x;
            if (y > lit[3]) lit[3] = y;
        }
    }
    for (y = to.y0; y < to.y0 + to.h; ++y) {
        for (x = to.x0; x < to.x0 + to.w; ++x) {
            float sum[3] = {0.0f, 0.0f, 0.0f}, all = 0.0f, *d;
            if (2 * x + 4 < lit[0] || 2 * x - 3 > lit[2] || 2 * y + 4 < lit[1] || 2 * y - 3 > lit[3]) continue;
            for (tap = 0; tap < 13; ++tap) {
                /* nine averages two cells apart, and four in between that count for half of it all */
                int ox = tap < 9 ? 2 * (tap % 3 - 1) : ((tap - 9) & 1) * 2 - 1;
                int oy = tap < 9 ? 2 * (tap / 3 - 1) : ((tap - 9) >> 1) * 2 - 1;
                float w = tap < 9 ? (float)((ox == 0 ? 2 : 1) * (oy == 0 ? 2 : 1)) / 32.0f : 0.125f;
                float avg[4] = {0.0f, 0.0f, 0.0f, 0.0f}, l[3], most = 1.0f;
                for (i = 0; i < 4; ++i) {
                    const float *c = bl_cell(from, 2 * x + ox + (i & 1), 2 * y + oy + (i >> 1));
                    for (n = 0; n < 4; ++n) avg[n] += 0.25f * c[n];
                }
                memcpy(l, avg, sizeof(l));
                if (k == 1) {
                    bl_light(avg, b, linear, l);
                    for (n = 0; n < 3; ++n) most = l[n] > most ? l[n] : most;
                    w /= most;   /* one very bright pixel must not decide alone (Karis) */
                }
                for (n = 0; n < 3; ++n) sum[n] += l[n] * w;
                all += w;
            }
            d = to.p + ((size_t)(y - to.y0) * (size_t)to.w + (size_t)(x - to.x0)) * 4u;
            for (n = 0; n < 3; ++n) d[n] = sum[n] / all;
        }
    }
    return to;
}

/* Add the light of `img` to it, `b->radius` in pixels, for the pixels of the target and `margin` around it. The grids
 * begin at pixel (ax, ay). Values end at `limit`. */
static void ref_bloom(Ref img, const LnvFilterBloom *b, int ax, int ay, bool linear, float limit, int margin)
{
    BlGrid g[9];
    float radius = b->radius < 256.0f ? b->radius : 256.0f, x = log2f(1.0f + 0.5f * radius), top, sum, tint[3];
    float *res = (float *)malloc((size_t)FT_RW * FT_RH * 4u * sizeof(float));
    int n = (int)ceilf(x), k, i, px, py;
    LNV_REQUIRE(res != NULL);
    if (n > 7) n = 7;
    top = n > 0 ? x - (float)(n - 1) : 0.0f;
    if (top > 1.0f) top = 1.0f;
    sum = n > 1 ? (float)(n - 1) + top : 1.0f / (n == 1 ? top : 1.0f);   /* below two pixels there is less light */
    tint[0] = (float)b->tint.r / 255.0f;
    tint[1] = (float)b->tint.g / 255.0f;
    tint[2] = (float)b->tint.b / 255.0f;
    for (k = 0; k < 3; ++k) {
        if (linear) tint[k] = lnv_srgb_to_linear(tint[k]);
        tint[k] *= (float)b->tint.a / 255.0f * b->intensity / sum;
    }
    g[0] = bl_grid(0, ax, ay);
    for (py = 0; py < FT_RH; ++py) {
        for (px = 0; px < FT_RW; ++px) {
            size_t to = ((size_t)(py - FT_PAD - ay - g[0].y0) * (size_t)g[0].w + (size_t)(px - FT_PAD - ax - g[0].x0)) * 4u;
            memcpy(g[0].p + to, ref_at(img, px, py), 4u * sizeof(float));
        }
    }
    for (k = 1; k <= n; ++k) g[k] = bl_reduce(&g[k - 1], k, ax, ay, b, linear);
    for (k = n - 1; k >= 1; --k) {   /* each grid takes in the light of the coarser one; the coarsest counts less */
        int cell = 1 << k, far = margin + 5 * cell;   /* farther away nothing asks for it */
        for (py = g[k].y0; py < g[k].y0 + g[k].h; ++py) {
            for (px = g[k].x0; px < g[k].x0 + g[k].w; ++px) {
                float up[3], *d = g[k].p + ((size_t)(py - g[k].y0) * (size_t)g[k].w + (size_t)(px - g[k].x0)) * 4u;
                if (px * cell + ax < -far || px * cell + ax > FT_W + far || py * cell + ay < -far || py * cell + ay > FT_H + far) continue;
                bl_tent(&g[k + 1], px, py, up);
                for (i = 0; i < 3; ++i) d[i] += up[i] * (k + 1 == n ? top : 1.0f);
            }
        }
    }
    memcpy(res, img.p, (size_t)FT_RW * FT_RH * 4u * sizeof(float));
    for (py = -margin; py < FT_H + margin; ++py) {
        for (px = -margin; px < FT_W + margin; ++px) {
            float *d = res + ((size_t)(py + FT_PAD) * FT_RW + (size_t)(px + FT_PAD)) * 4u, l[3] = {0.0f, 0.0f, 0.0f};
            if (n >= 1) bl_tent(&g[1], px - ax, py - ay, l);
            if ((b->flags & LNV_FILTER_BLOOM_ONLY) != 0u) d[0] = d[1] = d[2] = d[3] = 0.0f;
            for (i = 0; i < 3; ++i) {
                d[i] += l[i] * tint[i];
                if (d[i] > limit) d[i] = limit;
            }
        }
    }
    memcpy(img.p, res, (size_t)FT_RW * FT_RH * 4u * sizeof(float));
    for (k = 0; k <= n; ++k) free(g[k].p);
    free(res);
}

/* All four channels of the read-back against `img` over `bg`. */
static void bl_compare(const FtFx *f, Ref img, LnvColor8 bg, bool linear, int tol, const char *what)
{
    float b[4];
    int x, y, k, worst = 0, wx = 0, wy = 0, wk = 0, want = 0;
    b[3] = (float)bg.a / 255.0f;
    b[0] = (float)bg.r / 255.0f;
    b[1] = (float)bg.g / 255.0f;
    b[2] = (float)bg.b / 255.0f;
    for (k = 0; k < 3; ++k) b[k] = (linear ? lnv_srgb_to_linear(b[k]) : b[k]) * b[3];
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            const unsigned char *g = f->px + (size_t)y * FT_PITCH + (size_t)x * 4u;
            const float *s = ref_at(img, x + FT_PAD, y + FT_PAD);
            for (k = 0; k < 4; ++k) {
                float v = ft_unit(s[k] + b[k] * (1.0f - s[3]));
                int w = (int)(255.0f * (linear && k < 3 ? lnv_linear_to_srgb(v) : v) + 0.5f), d = abs((int)g[k] - w);
                if (d > worst) {
                    worst = d;
                    wx = x;
                    wy = y;
                    wk = k;
                    want = w;
                }
            }
        }
    }
    if (ft_env("LNV_TEST_VERBOSE")) printf("  %-28s off by %d\n", what, worst);
    if (worst > tol) {
        lnv_test_failf(__FILE__, __LINE__, "%s: off by %d at (%d,%d), channel %d: got %d, expected %d", what, worst, wx, wy, wk,
                       (int)f->px[(size_t)wy * FT_PITCH + (size_t)wx * 4u + (size_t)wk], want);
    }
}

static LnvFilterOp bl_op(float radius, float intensity, float threshold, float knee, LnvColor8 tint, uint32_t flags)
{
    LnvFilterOp op = lnv_filter_bloom(radius, intensity);
    op.u.bloom.threshold = threshold;
    op.u.bloom.soft_knee = knee;
    op.u.bloom.tint = tint;
    op.u.bloom.flags = flags;
    return op;
}

static void bl_run(FtFx *f, LnvColor8 bg, const LnvFilterOp *ops, uint32_t count, LnvRect bounds, LnvRect clip)
{
    FtLayer l;
    memset(&l, 0, sizeof(l));
    l.ops = ops;
    l.count = count;
    l.bounds = bounds;
    l.clip = clip;
    l.opacity = 1.0f;
    LNV_CHECK_OK(ft_render(f, 1.0f, bg, ft_draw_layer, &l));
    ft_read(f);
}

/* What `draw` puts on a transparent target. Everything must lie inside of it. */
static Ref bl_capture(FtFx *f, float scale, FtDraw draw, void *user)
{
    Ref r = ref_new();
    int x, y, k;
    LNV_CHECK_OK(ft_render(f, scale, lnv_color8(0u, 0u, 0u, 0u), draw, user));
    ft_read(f);
    for (y = 0; y < FT_H; ++y) {
        for (x = 0; x < FT_W; ++x) {
            for (k = 0; k < 4; ++k) {
                ref_at(r, x + FT_PAD, y + FT_PAD)[k] = (float)f->px[(size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k] / 255.0f;
            }
        }
    }
    return r;
}

/* ft_content as an 8-bit layer stores it: `intensity` multiplies the rounding too. */
static Ref bl_content(FtFx *f)
{
    Ref r = bl_capture(f, 1.0f, ft_content, NULL);
    ref_rect(r, -60, 40, 60, 50, lnv_color8(10u, 150u, 60u, 255u));   /* the part to the left of the target */
    return r;
}

static void run_filter_bloom(LnvGpuBackend backend)
{
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u), clear = lnv_color8(0u, 0u, 0u, 0u);
    const LnvRect none = lnv_rect(0, 0, 0, 0), tight = lnv_rect(-60, 30, 184, 60);
    static const float radii[] = {0.0f, 0.5f, 1.5f, 2.0f, 2.1f, 5.0f, 6.0f, 6.1f, 12.0f, 14.5f, 26.0f, 40.0f, 90.0f, 200.0f, 1.0e30f};
    LnvFilterOp ops[8];
    LnvRender2DStats st = lnv_render2d_stats_init();
    FtFx f;
    Ref want;
    char what[64];
    uint32_t i;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    /* On both sides of where another width starts to count (2, 6, 14 pixels, ...); 0 gives no light. */
    for (i = 0u; i < sizeof(radii) / sizeof(radii[0]); ++i) {
        ops[0] = lnv_filter_bloom(radii[i], 1.0f);
        want = bl_content(&f);
        ref_bloom(want, &ops[0].u.bloom, 0, 0, false, 1.0f, 0);
        snprintf(what, sizeof(what), "radius %.1f", (double)radii[i]);
        bl_run(&f, bl_bg, ops, 1u, none, none);
        bl_compare(&f, want, bl_bg, false, 2, what);
        bl_run(&f, bl_bg, ops, 1u, tight, none);   /* the content touches the edges of the layer: the light still leaves it */
        bl_compare(&f, want, bl_bg, false, 2, what);
        if (radii[i] == 0.5f || radii[i] == 12.0f) {   /* three widths: down, down, down, up, up, and onto the image */
            lnv_render2d_stats(f.r2d, &st);
            LNV_CHECK_EQ_U64(st.filter_passes, radii[i] == 12.0f ? 6u : 2u);
        }
        free(want.p);
    }
    /* What gives light, how much, in which colour, with and without the image. */
    ops[0] = bl_op(10.0f, 4.0f, 0.0f, 0.5f, white, 0u);
    ops[1] = bl_op(8.0f, 2.0f, 0.6f, 0.0f, white, 0u);
    ops[2] = bl_op(8.0f, 2.0f, 0.75f, 0.5f, white, 0u);
    ops[3] = bl_op(16.0f, 3.0f, 0.8f, 1.0f, white, 0u);
    ops[4] = bl_op(12.0f, 1.5f, 0.0f, 0.0f, lnv_color8(255u, 140u, 30u, 200u), 0u);
    ops[5] = bl_op(12.0f, 1.0f, 0.0f, 0.0f, white, LNV_FILTER_BLOOM_ONLY);
    ops[6] = bl_op(0.7f, 2.0f, 0.5f, 0.3f, lnv_color8(90u, 140u, 255u, 255u), LNV_FILTER_BLOOM_ONLY);
    ops[7] = bl_op(9.0f, 60.0f, 0.0f, 0.0f, white, 0u);
    for (i = 0u; i < 8u; ++i) {
        LnvColor8 bg = i < 7u ? bl_bg : clear;
        want = bl_content(&f);
        ref_bloom(want, &ops[i].u.bloom, 0, 0, false, 1.0f, 0);
        snprintf(what, sizeof(what), "bloom %u", (unsigned)i);
        bl_run(&f, bg, &ops[i], 1u, none, none);
        bl_compare(&f, want, bg, false, i == 7u ? 4 : 2, what);
        bl_run(&f, bg, &ops[i], 1u, tight, none);   /* the stronger the light, the farther out it must not be cut off */
        bl_compare(&f, want, bg, false, i == 7u ? 4 : 2, what);
        free(want.p);
    }
    /* Alpha stays, so the light is added to what is behind the layer and never covers it. */
    for (i = 0u; i < 2u; ++i) {
        LnvColor8 bg = i == 0u ? clear : lnv_color8(120u, 40u, 90u, 90u);
        ops[0] = bl_op(12.0f, 1.5f, 0.0f, 0.5f, white, 0u);
        want = bl_content(&f);
        ref_bloom(want, &ops[0].u.bloom, 0, 0, false, 1.0f, 0);
        bl_run(&f, bg, ops, 1u, tight, none);
        bl_compare(&f, want, bg, false, 2, i == 0u ? "transparent" : "translucent");
        free(want.p);
    }
    /* A clip changes nothing inside of it, wherever it is: over the content, beside it, a single pixel. */
    {
        static const float clips[5][4] = {{60, 40, 30, 20}, {104, 88, 40, 20}, {130, 10, 9, 100}, {20, 60, 1, 1}, {0, 0, 7, 3}};
        ops[0] = bl_op(26.0f, 2.0f, 0.0f, 0.5f, white, 0u);
        for (i = 0u; i < 5u; ++i) {
            LnvRect clip = lnv_rect(clips[i][0], clips[i][1], clips[i][2], clips[i][3]);
            want = bl_content(&f);
            ref_bloom(want, &ops[0].u.bloom, 0, 0, false, 1.0f, 0);
            ref_crop(want, (int)clip.x, (int)clip.y, (int)clip.w, (int)clip.h);
            snprintf(what, sizeof(what), "clip %u", (unsigned)i);
            bl_run(&f, bl_bg, ops, 1u, i % 2u == 0u ? none : tight, clip);
            bl_compare(&f, want, bl_bg, false, 2, what);
            free(want.p);
        }
    }
    /* In a chain: after a shadow, before one, before a blur, twice. */
    {
        LnvColor8 dark = lnv_color8(40u, 60u, 160u, 180u);
        ops[0] = lnv_filter_drop_shadow(lnv_vec2(4, 6), 3.0f, dark);
        ops[1] = bl_op(9.0f, 1.2f, 0.4f, 0.5f, white, 0u);
        ops[2] = lnv_filter_drop_shadow(lnv_vec2(-5, 3), 2.0f, dark);
        ops[3] = lnv_filter_blur(1.5f);
        ops[4] = bl_op(4.0f, 0.5f, 0.0f, 0.5f, white, 0u);
        want = bl_content(&f);
        ref_shadow(want, LNV_FILTER_DROP_SHADOW, 4, 6, 3.0f, 0, dark, false);
        ref_bloom(want, &ops[1].u.bloom, 0, 0, false, 1.0f, 60);
        ref_shadow(want, LNV_FILTER_DROP_SHADOW, -5, 3, 2.0f, 0, dark, false);
        ref_blur(want, 1.5f, 1.5f);
        ref_bloom(want, &ops[4].u.bloom, 0, 0, false, 1.0f, 0);
        bl_run(&f, bl_bg, ops, 5u, none, none);
        bl_compare(&f, want, bl_bg, false, 4, "chain");
        free(want.p);
    }
    /* No light: the step is dropped, unless the image has to go. */
    for (i = 0u; i < 3u; ++i) {
        ops[0] = bl_op(i == 1u ? 0.0f : 10.0f, i == 0u ? 0.0f : 1.0f, 0.0f, 0.0f, lnv_color8(255u, 255u, 255u, i == 2u ? 0u : 255u),
                       i == 2u ? LNV_FILTER_BLOOM_ONLY : 0u);
        want = bl_content(&f);
        if (i == 2u) ref_crop(want, 0, 0, 0, 0);
        bl_run(&f, bl_bg, ops, 1u, none, none);
        bl_compare(&f, want, bl_bg, false, 1, "no light");
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_U64(st.filter_passes, i == 2u ? 1u : 0u);
        free(want.p);
    }
    ft_destroy(&f);
}

/* Content with curved edges, thin lines and dots, about 60 x 40 around the origin. */
typedef struct BlShapes {
    LnvMat3 m;
    LnvFilterOp op;
    float dx, dy;    /* moves the content inside of the layer */
    LnvRect bounds;  /* w = 0: none */
} BlShapes;

static void bl_draw_shapes(LnvCanvas *c, void *user)
{
    const BlShapes *t = (const BlShapes *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvPaint a = lnv_paint_solid(lnv_color8(70u, 160u, 255u, 255u)), b = lnv_paint_solid(lnv_color8(255u, 235u, 180u, 255u));
    LnvPaint d = lnv_paint_solid(lnv_color8(230u, 60u, 120u, 150u));
    l.filters = &t->op;
    l.filter_count = 1u;
    l.bounds = t->bounds;
    lnv_canvas_push_transform(c, &t->m);
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rounded_rect(c, lnv_rect(t->dx - 28, t->dy - 16, 24, 18), lnv_corner_radii(6.0f), &a);
    lnv_canvas_fill_ellipse(c, lnv_rect(t->dx - 6, t->dy - 6, 20, 20), &d);
    lnv_canvas_fill_rect(c, lnv_rect(t->dx + 20, t->dy - 14, 1, 24), &b);
    lnv_canvas_fill_rect(c, lnv_rect(t->dx + 24, t->dy + 2, 2, 2), &b);
    lnv_canvas_fill_rect(c, lnv_rect(t->dx - 20, t->dy + 12, 30, 1), &b);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* The radius follows the transform and the content scale, and the light the layer. */
static void run_filter_bloom_transform(LnvGpuBackend backend)
{
    static const struct {
        float angle, sx, sy, scale, x, y;   /* x, y in DIP */
    } cases[] = {
        {0.0f, 1.0f, 1.0f, 1.0f, 80.0f, 60.0f},   {0.0f, 1.0f, 1.0f, 2.0f, 40.0f, 30.0f},   {0.0f, 1.0f, 1.0f, 1.25f, 63.2f, 48.0f},
        {0.0f, 1.0f, 1.0f, 1.5f, 53.0f, 41.0f},   {0.5f, 1.0f, 1.0f, 1.0f, 77.0f, 59.0f},   {1.57079632679f, 1.0f, 1.0f, 1.0f, 81.0f, 57.0f},
        {0.0f, 1.8f, 1.2f, 1.0f, 75.0f, 60.0f},   {-0.4f, 0.5f, 1.6f, 1.25f, 65.0f, 50.0f}, {0.0f, -1.0f, 1.0f, 1.0f, 85.0f, 60.0f},
    };
    FtFx f;
    uint32_t i, k;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        for (k = 0u; k < 2u; ++k) {
            float s = cases[i].scale;
            LnvFilterBloom px;
            BlShapes t;
            Ref want;
            char what[48];
            memset(&t, 0, sizeof(t));
            t.m = lnv_mat3_mul(lnv_mat3_translate(cases[i].x, cases[i].y),
                               lnv_mat3_mul(lnv_mat3_rotate(cases[i].angle), lnv_mat3_scale(cases[i].sx, cases[i].sy)));
            t.op = lnv_filter_blur(0.0f);
            t.op.kind = LNV_FILTER_NONE;
            want = bl_capture(&f, s, bl_draw_shapes, &t);
            t.op = lnv_filter_bloom(k == 0u ? 5.0f : 18.0f, 1.5f);
            px = t.op.u.bloom;
            px.radius *= s * sqrtf(fabsf(cases[i].sx * cases[i].sy));
            ref_bloom(want, &px, (int)floorf(cases[i].x * s + 0.5f), (int)floorf(cases[i].y * s + 0.5f), false, 1.0f, 0);
            LNV_CHECK_OK(ft_render(&f, s, bl_bg, bl_draw_shapes, &t));
            ft_read(&f);
            snprintf(what, sizeof(what), "transform %u, radius %.0f", (unsigned)i, (double)t.op.u.bloom.radius);
            bl_compare(&f, want, bl_bg, false, 2, what);
            free(want.p);
        }
    }
    {   /* A transform that overflows leaves nothing, and the frame is not lost. */
        LnvFilterOp op = lnv_filter_bloom(4.0f, 1.0f);
        Ref want = ref_new();
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, ft_draw_overflow, &op));
        ft_read(&f);
        bl_compare(&f, want, bl_bg, false, 0, "overflowing transform");
        free(want.p);
    }
    ft_destroy(&f);
}

/* Largest difference between the last read-back, moved back by (dx, dy), and `before`. */
static int bl_moved(const FtFx *f, const unsigned char *before, int dx, int dy)
{
    int x, y, k, worst = 0;
    for (y = 0; y + dy < FT_H; ++y) {
        for (x = 0; x + dx < FT_W; ++x) {
            for (k = 0; k < 3; ++k) {
                int d = abs((int)before[(size_t)y * FT_PITCH + (size_t)x * 4u + (size_t)k] -
                            (int)f->px[(size_t)(y + dy) * FT_PITCH + (size_t)(x + dx) * 4u + (size_t)k]);
                if (d > worst) worst = d;
            }
        }
    }
    return worst;
}

/* The light moves with what gives it: nothing flickers when a layer scrolls, or something moves inside of one. */
static void run_filter_bloom_motion(LnvGpuBackend backend)
{
    static const float radii[4] = {3.0f, 8.0f, 20.0f, 40.0f};
    static const int limits[4] = {7, 4, 3, 3};   /* measured on four backends, and one more */
    unsigned char *before = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    FtFx f;
    int i, step, layer = 0, inside[4] = {0, 0, 0, 0};
    LNV_REQUIRE(before != NULL);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(before);
        return;
    }
    for (i = 0; i < 4; ++i) {
        BlShapes t;
        memset(&t, 0, sizeof(t));
        t.op = lnv_filter_bloom(radii[i], 2.0f);
        for (step = 0; step <= 16; ++step) {   /* the layer moves */
            int d;
            t.m = lnv_mat3_translate(70.0f + (float)step, 50.0f + (float)(step / 2));
            LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_shapes, &t));
            ft_read(&f);
            if (step == 0) memcpy(before, f.px, (size_t)FT_PITCH * FT_H);
            d = bl_moved(&f, before, step, step / 2);
            if (d > layer) layer = d;
        }
        t.m = lnv_mat3_translate(70.0f, 50.0f);
        for (step = 0; step <= 16; ++step) {   /* its content does, one pixel at a time */
            int d;
            t.dx = (float)step;
            t.dy = (float)(step / 2);
            LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_shapes, &t));
            ft_read(&f);
            if (step > 0) {
                d = bl_moved(&f, before, 1, step / 2 - (step - 1) / 2);
                if (d > inside[i]) inside[i] = d;
            }
            memcpy(before, f.px, (size_t)FT_PITCH * FT_H);
        }
    }
    if (ft_env("LNV_TEST_VERBOSE")) {
        printf("  moved layer: %d; content moved inside, radius 3/8/20/40: %d %d %d %d\n", layer, inside[0], inside[1], inside[2], inside[3]);
    }
    if (layer > 1) lnv_test_failf(__FILE__, __LINE__, "the light changes by %d when the layer moves", layer);
    for (i = 0; i < 4; ++i) {
        if (inside[i] > limits[i]) lnv_test_failf(__FILE__, __LINE__, "radius %.0f: the light changes by %d when its content moves by a pixel", (double)radii[i], inside[i]);
    }
    ft_destroy(&f);
    free(before);
}

/* A white block at the left edge of the canvas, in a layer that ends where it does: what is beside it is light alone. */
typedef struct BlRange {
    LnvFilterOp ops[2];
    uint32_t count;
    float x0, x1;   /* the block, in pixels */
    float origin;   /* the layer is moved here first */
} BlRange;

static void bl_draw_columns(LnvCanvas *c, void *user)
{
    const BlRange *t = (const BlRange *)user;
    LnvPaint p = lnv_paint_solid(lnv_color8(255u, 255u, 255u, 255u));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    LnvMat3 m = lnv_mat3_translate(t->origin, 0.0f);
    l.filters = t->ops;
    l.filter_count = t->count;
    l.bounds = lnv_rect(t->x0 - t->origin, 0.0f, t->x1 - t->x0, (float)FT_H);
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_fill_rect(c, l.bounds, &p);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);
}

/* However strong the light is, it ends where its widest blur does (6 * (2^levels - 1) pixels, at most 762), it is not
 * cut off before that, and no texture becomes larger than the device can have. */
static void run_filter_bloom_range(LnvGpuBackend backend)
{
    static const float cases[6][2] = {{5.0f, 20.0f}, {20.0f, 20.0f}, {14.0f, 1000.0f}, {20.0f, 1000.0f}, {30.0f, 60.0f}, {256.0f, 20.0f}};
    FtFx f;
    BlRange t;
    uint32_t i, k;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    memset(&t, 0, sizeof(t));
    t.x1 = 16.0f;
    for (i = 0u; i < 6u; ++i) {
        Ref want = ref_new();
        char what[48];
        int x, last = 0, levels = (int)ceilf(log2f(1.0f + 0.5f * cases[i][0]));
        int end = 6 * ((1 << (levels < 7 ? levels : 7)) - 1);
        t.ops[0] = lnv_filter_bloom(cases[i][0], cases[i][1]);
        t.count = 1u;
        ref_rect(want, 0, 0, 16, FT_H, lnv_color8(255u, 255u, 255u, 255u));
        ref_bloom(want, &t.ops[0].u.bloom, 0, 0, false, 1.0f, 0);
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), bl_draw_columns, &t));
        ft_read(&f);
        snprintf(what, sizeof(what), "radius %.0f, intensity %.0f", (double)cases[i][0], (double)cases[i][1]);
        bl_compare(&f, want, lnv_color8(0u, 0u, 0u, 255u), false, 2, what);
        for (x = 16; x < FT_W; ++x) {
            if (f.px[60u * FT_PITCH + (size_t)x * 4u] != 0u) last = x - 15;
        }
        if (ft_env("LNV_TEST_VERBOSE")) printf("  seen up to %d pixels away, the end is at %d\n", last, end);
        LNV_CHECK(last <= end);
        free(want.p);
    }
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    /* A second bloom reads up to 762 pixels around the canvas. Textures end at the limit; the light nearby stays. */
    for (k = 0u; k < 2u; ++k) {
        const uint32_t limit = k == 0u ? f.r2d->caps.max_texture_2d : 256u;
        uint32_t most = 0u;
        lnv_render2d_destroy(f.r2d);
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        f.r2d->caps.max_texture_2d = limit;
        t.ops[0] = t.ops[1] = lnv_filter_bloom(256.0f, 20.0f);
        t.count = 2u;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), bl_draw_columns, &t));
        ft_read(&f);
        for (i = 0u; i < f.r2d->layer_pool_count; ++i) {
            const LnvR2dLayerTex_ *p = &f.r2d->layer_pool[i];
            if (p->width > most) most = p->width;
            if (p->height > most) most = p->height;
        }
        if (ft_env("LNV_TEST_VERBOSE")) printf("  two of radius 256: the largest texture is %u, the limit %u\n", (unsigned)most, (unsigned)limit);
        LNV_CHECK(most <= limit && most <= 2048u);   /* FT_W + 2 * 762 = 1684; the pool rounds sizes up */
        LNV_CHECK_EQ_INT(f.px[60u * FT_PITCH + 40u * 4u], 255);
    }
    /* A shadow 300 pixels away asks for more of the bloom than a texture holds: the part on the canvas stays. */
    lnv_render2d_destroy(f.r2d);
    LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
    f.r2d->caps.max_texture_2d = 256u;
    t.ops[0] = lnv_filter_bloom(20.0f, 1.0f);
    t.ops[1] = lnv_filter_drop_shadow(lnv_vec2(300.0f, 0.0f), 0.0f, lnv_color8(0u, 0u, 0u, 255u));
    t.x0 = -300.0f;
    t.x1 = 158.0f;
    t.origin = 150.0f;
    LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), bl_draw_columns, &t));
    ft_read(&f);
    LNV_CHECK_EQ_INT(f.px[60u * FT_PITCH + 5u * 4u], 255);
    LNV_CHECK_EQ_INT(f.px[60u * FT_PITCH + 150u * 4u], 255);
#else
    (void)k;
#endif
    LNV_CHECK_EQ_INT(f.warnings, 0);
    ft_destroy(&f);
}

/* The radius grows from 0 to 20 in 160 frames: no step sticks out from the ones beside it. And where one more blur sets
 * in (at 2, 6, 14, ... pixels), what comes right before it and right after it is the same picture, also with much light. */
static void run_filter_bloom_radius(LnvGpuBackend backend)
{
    enum { STEPS = 160 };
    unsigned char *before = (unsigned char *)malloc((size_t)FT_PITCH * FT_H);
    int d[STEPS + 1], i, worst = 0, rough = 0, at = 0;
    BlShapes t;
    FtFx f;
    LNV_REQUIRE(before != NULL);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(before);
        return;
    }
    memset(&t, 0, sizeof(t));
    t.m = lnv_mat3_translate(80.0f, 60.0f);
    t.bounds = lnv_rect(-28.0f, -16.0f, 54.0f, 30.0f);   /* the light has to leave the layer from the first frame on */
    for (i = 0; i <= STEPS; ++i) {
        t.op = lnv_filter_bloom(20.0f * (float)i / (float)STEPS, 1.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_shapes, &t));
        ft_read(&f);
        d[i] = i > 0 ? bl_moved(&f, before, 0, 0) : 0;
        memcpy(before, f.px, (size_t)FT_PITCH * FT_H);
    }
    for (i = 2; i < STEPS; ++i) {
        int beside = d[i - 1] > d[i + 1] ? d[i - 1] : d[i + 1];
        if (d[i] - beside > rough) {
            rough = d[i] - beside;
            at = i;
        }
        if (i > 16 && d[i] > worst) worst = d[i];
    }
    if (ft_env("LNV_TEST_VERBOSE")) {
        printf("  per frame up to 2 pixels at most %d, after that %d; the roughest frame sticks out by %d\n", d[1], worst, rough);
    }
    if (rough > 1) lnv_test_failf(__FILE__, __LINE__, "at radius %.2f the light jumps by %d", (double)at / 8.0, rough);
    for (i = 1; i < 7; ++i) {
        const float edge = (float)((2 << i) - 2);
        int diff;
        t.op = lnv_filter_bloom(edge - 0.0001f, 20.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_shapes, &t));
        ft_read(&f);
        memcpy(before, f.px, (size_t)FT_PITCH * FT_H);
        t.op = lnv_filter_bloom(edge + 0.0001f, 20.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_shapes, &t));
        ft_read(&f);
        diff = bl_moved(&f, before, 0, 0);
        if (ft_env("LNV_TEST_VERBOSE")) printf("  level %d sets in at %.0f pixels: %d\n", i + 1, (double)edge, diff);
        /* WARP filters textures so coarsely that other bounds alone, with the same radius, make a difference of 2. */
        if (diff > 2) lnv_test_failf(__FILE__, __LINE__, "at radius %.0f, where a level sets in, the light jumps by %d", (double)edge, diff);
    }
    ft_destroy(&f);
    free(before);
}

/* Swap in a half-float target and a buffer for ft_read16; false: the device cannot draw into one. */
static bool bl_target16(FtFx *f, LnvGpuTexture *rt8, LnvGpuBuffer *rb)
{
    const LnvGpuFormatFeatures want = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                      LNV_GPU_FORMAT_FEATURE_FILTERABLE | LNV_GPU_FORMAT_FEATURE_SAMPLED;
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuBufferDesc bd;
    if ((lnv_gpu_device_format_features(f->dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & want) != want) {
        printf("  SKIP: this device cannot blend into RGBA16_FLOAT\n");
        return false;
    }
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = FT_W;
    td.height = FT_H;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)FT_PITCH16 * FT_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    *rt8 = f->rt;
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt));
    LNV_CHECK_OK(lnv_gpu_buffer_create(f->dev, &bd, NULL, rb));
    return true;
}

typedef struct BlHdr {
    LnvGpuTexture tex;
    LnvFilterOp op;
} BlHdr;

static void bl_draw_hdr(LnvCanvas *c, void *user)
{
    const BlHdr *t = (const BlHdr *)user;
    LnvCanvasLayer l = lnv_canvas_layer_default();
    l.filters = &t->op;
    l.filter_count = 1u;
    lnv_canvas_push_layer(c, &l);
    lnv_canvas_draw_texture(c, t->tex, NULL, lnv_rect(56, 42, 48, 36), lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_NEAREST);
    lnv_canvas_pop(c);
}

/* 48 x 36: a dim block, a strip four times as bright as white, one very bright pixel; `wild` replaces another one. */
static LnvGpuTexture bl_hdr_texture(FtFx *f, int bright, uint16_t wild)
{
    uint16_t *px = (uint16_t *)calloc(48u * 36u, 8u);
    LnvGpuTextureDesc td = lnv_gpu_texture_desc_default();
    LnvGpuTextureData init;
    LnvGpuTexture tex = {0u};
    int x, y, k;
    if (px == NULL) return tex;
    for (y = 0; y < 36; ++y) {
        for (x = 0; x < 48; ++x) {
            uint16_t *d = px + (y * 48 + x) * 4;
            static const uint16_t dim[4] = {0x3800u, 0x3400u, 0x2E66u, 0x3C00u}, strip[4] = {0x4400u, 0x4200u, 0x3C00u, 0x3C00u};
            if (x >= 4 && x < 24 && y >= 5 && y < 25) {
                memcpy(d, dim, 8u);
                if (bright > 1) d[0] = d[1] = d[2] = 0x5640u;
            }
            if (bright != 0 && x >= 30 && x < 33 && y >= 3 && y < 30) memcpy(d, strip, 8u);
            if (bright != 0 && x == 41 && y == 17) {
                for (k = 0; k < 3; ++k) d[k] = 0x5640u;   /* 100 */
                d[3] = 0x3C00u;
            }
            if (wild != 0u && x == 14 && y == 14) d[1] = wild;
        }
    }
    td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    td.width = 48u;
    td.height = 36u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    init.data = px;
    init.row_pitch = 48u * 8u;
    LNV_CHECK_OK(lnv_gpu_texture_create(f->dev, &td, &init, &tex));
    free(px);
    return tex;
}

/* Linear targets: the light adds up in linear light, and the threshold means the same as elsewhere. */
static void run_filter_bloom_linear(LnvGpuBackend backend)
{
    static const float params[5][4] = {
        {6.0f, 1.0f, 0.0f, 0.5f}, {15.0f, 3.0f, 0.0f, 0.5f}, {9.0f, 2.0f, 0.7f, 0.4f}, {0.8f, 1.0f, 0.3f, 1.0f}, {40.0f, 60.0f, 0.0f, 0.5f},
    };
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    const LnvGpuFormatFeatures need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_FILTERABLE | LNV_GPU_FORMAT_FEATURE_SAMPLED;
#endif
    FtFx f;
    uint32_t i;
    int x, y, k;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB)) return;
    for (i = 0u; i < 5u; ++i) {
        BlShapes t;
        Ref want;
        char what[48];
        memset(&t, 0, sizeof(t));
        t.m = lnv_mat3_translate(83.0f, 58.0f);
        t.op = lnv_filter_blur(0.0f);
        t.op.kind = LNV_FILTER_NONE;
        want = bl_capture(&f, 1.0f, bl_draw_shapes, &t);
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                float *d = ref_at(want, x + FT_PAD, y + FT_PAD);
                for (k = 0; k < 3; ++k) d[k] = lnv_srgb_to_linear(d[k]);
            }
        }
        t.op = bl_op(params[i][0], params[i][1], params[i][2], params[i][3], lnv_color8(255u, 200u, 160u, 255u), 0u);
        ref_bloom(want, &t.op.u.bloom, 83, 58, true, 1.0f, 0);
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), bl_draw_shapes, &t));
        ft_read(&f);
        snprintf(what, sizeof(what), "linear target %u", (unsigned)i);
        bl_compare(&f, want, lnv_color8(0u, 0u, 0u, 255u), true, 3, what);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        /* Without half floats, too: 8 bits of linear light would have hardly any steps where it is dark. */
        f.r2d->bloom_8bit = true;
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 255u), bl_draw_shapes, &t));
        ft_read(&f);
        f.r2d->bloom_8bit = false;
        LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB) & need) == need);
        snprintf(what, sizeof(what), "linear target %u, 8-bit light", (unsigned)i);
        bl_compare(&f, want, lnv_color8(0u, 0u, 0u, 255u), true, i == 4u ? 24 : 4, what);   /* the last one: intensity 60 */
#endif
        free(want.p);
    }
    ft_destroy(&f);
}

/* Float targets keep what is brighter than white. Nothing gets out of hand: not one pixel a hundred times as bright,
 * not an intensity of 1000, not NaN or infinity in the content. */
static void run_filter_bloom_float(LnvGpuBackend backend)
{
    const LnvColor8 clear = lnv_color8(0u, 0u, 0u, 0u), white = lnv_color8(255u, 255u, 255u, 255u);
    static const uint16_t wild[4] = {0u, 0x7E00u, 0x7C00u, 0xC900u};   /* nothing, NaN, infinity, -10 */
    uint16_t *img = (uint16_t *)malloc((size_t)FT_PITCH16 * FT_H);
    LnvGpuTexture rt8;
    LnvGpuBuffer rb;
    FtFx f;
    int i, x, y, k;
    LNV_REQUIRE(img != NULL);
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) {
        free(img);
        return;
    }
    if (!bl_target16(&f, &rt8, &rb)) {
        ft_destroy(&f);
        free(img);
        return;
    }
    for (i = 0; i < 5; ++i) {
        BlHdr t;
        Ref want = ref_new();
        double got_sum = 0.0, had_sum = 0.0;
        float worst = 0.0f;
        int wx = 0, wy = 0;
        t.tex = bl_hdr_texture(&f, i > 0, 0u);
        t.op = lnv_filter_blur(0.0f);
        t.op.kind = LNV_FILTER_NONE;
        LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bl_draw_hdr, &t));
        ft_read16(&f, rb, img);
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                for (k = 0; k < 4; ++k) ref_at(want, x + FT_PAD, y + FT_PAD)[k] = ft_half(img[(y * FT_W + x) * 4 + k]);
                for (k = 0; k < 3; ++k) had_sum += (double)ref_at(want, x + FT_PAD, y + FT_PAD)[k];
            }
        }
        t.op = bl_op(i == 3 ? 30.0f : 7.0f, i == 4 ? 1000.0f : (i == 0 ? 1.0f : 0.8f), i == 2 ? 1.0f : 0.0f, 0.5f, white,
                     i == 0 ? LNV_FILTER_BLOOM_ONLY : 0u);
        ref_bloom(want, &t.op.u.bloom, 0, 0, true, 65504.0f, 0);
        if (i == 4) t.op.u.bloom.intensity = 1.0e7f;   /* counts as 1000 */
        LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bl_draw_hdr, &t));
        ft_read16(&f, rb, img);
        for (y = 0; y < FT_H; ++y) {
            for (x = 0; x < FT_W; ++x) {
                for (k = 0; k < 4; ++k) {
                    float g = ft_half(img[(y * FT_W + x) * 4 + k]), w = ref_at(want, x + FT_PAD, y + FT_PAD)[k];
                    float d = fabsf(g - w) / (0.05f + w);   /* one percent of what is there, and 0.0005 */
                    if (k < 3) got_sum += (double)g;
                    if (d > worst) {
                        worst = d;
                        wx = x;
                        wy = y;
                    }
                }
            }
        }
        if (ft_env("LNV_TEST_VERBOSE")) printf("  float target %d: off by %.5f\n", i, (double)worst);
        if (worst > (i == 4 ? 0.03f : 0.01f)) {
            lnv_test_failf(__FILE__, __LINE__, "float target %d: off by %.4f at (%d,%d): %.4f, not %.4f", i, (double)worst, wx, wy,
                           (double)ft_half(img[(wy * FT_W + wx) * 4]), (double)ref_at(want, wx + FT_PAD, wy + FT_PAD)[0]);
        }
        /* Intensity 1 is as much light as the image has: no more, no less. Not computed the way the reference is. */
        if (i == 0 && fabs(got_sum / had_sum - 1.0) > 0.005) {
            lnv_test_failf(__FILE__, __LINE__, "%.4f of the light has arrived", got_sum / had_sum);
        }
        lnv_gpu_texture_destroy(f.dev, t.tex);
        free(want.p);
    }
    for (i = 0; i < 5; ++i) {   /* the last one: a large area that is a hundred times as bright as white */
        BlHdr t;
        int bad = 0;
        t.tex = bl_hdr_texture(&f, i == 4 ? 2 : 0, i == 4 ? (uint16_t)0u : wild[i]);
        t.op = bl_op(i == 4 ? 3.0f : 20.0f, 1000.0f, 0.2f, 0.5f, white, LNV_FILTER_BLOOM_ONLY);
        LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bl_draw_hdr, &t));
        ft_read16(&f, rb, img);
        for (k = 0; k < FT_W * FT_H * 4; ++k) {
            /* The brightest thing there is 0.5, which gives at most 500; infinity counts as the brightest colour. */
            if (!(ft_half(img[k]) >= 0.0f) || ft_half(img[k]) > (i == 2 || i == 4 ? 65504.0f : 500.0f)) bad++;
        }
        if (bad != 0) lnv_test_failf(__FILE__, __LINE__, "wild pixel %d: %d components are out of range", i, bad);
        lnv_gpu_texture_destroy(f.dev, t.tex);
    }
    for (i = 0; i < 8; ++i) {   /* the light alone, and there is none: nothing at all, whatever the image holds */
        BlHdr t;
        int bad = 0;
        t.tex = bl_hdr_texture(&f, 1, wild[i % 4]);
        t.op = bl_op(i < 4 ? 20.0f : 0.0f, i < 4 ? 0.0f : 1000.0f, 0.0f, 0.5f, white, LNV_FILTER_BLOOM_ONLY);
        LNV_CHECK_OK(ft_render(&f, 1.0f, clear, bl_draw_hdr, &t));
        ft_read16(&f, rb, img);
        for (k = 0; k < FT_W * FT_H * 4; ++k) bad += (img[k] & 0x7FFFu) != 0u;
        if (bad != 0) {
            lnv_test_failf(__FILE__, __LINE__, "no light, %s 0, wild pixel %d: %d components are not 0", i < 4 ? "intensity" : "radius", i % 4, bad);
        }
        lnv_gpu_texture_destroy(f.dev, t.tex);
    }
    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_texture_destroy(f.dev, f.rt);
    f.rt = rt8;
    ft_destroy(&f);
    free(img);
}

#if defined(LNV_TEST_RENDER2D_INTERNAL)
/* *user glowing cards of the same size. */
static void bl_draw_cards(LnvCanvas *c, void *user)
{
    LnvFilterOp glow = lnv_filter_bloom(8.0f, 1.0f);
    LnvPaint p = lnv_paint_solid(lnv_color8(255u, 200u, 90u, 255u));
    LnvCanvasLayer l = lnv_canvas_layer_default();
    int i;
    l.filters = &glow;
    l.filter_count = 1u;
    for (i = 0; i < *(const int *)user; ++i) {
        l.bounds = lnv_rect(64.0f, 48.0f, 32.0f, 24.0f);
        lnv_canvas_push_layer(c, &l);
        lnv_canvas_fill_rect(c, l.bounds, &p);
        lnv_canvas_pop(c);
    }
}
#endif

/* The backdrop `user` points to, with the transform moved by (13, 7) and its rectangle back again. */
static void bl_draw_moved_backdrop(LnvCanvas *c, void *user)
{
    LnvCanvasBackdrop b = *(const LnvCanvasBackdrop *)user;
    LnvMat3 m = lnv_mat3_translate(13.0f, 7.0f);
    ft_content(c, NULL);
    b.rect.x -= 13.0f;
    b.rect.y -= 7.0f;
    lnv_canvas_push_transform(c, &m);
    lnv_canvas_draw_backdrop(c, &b);
    lnv_canvas_pop(c);
}

/* A bloom of what is behind a shape; and the pictures, passes and memory of many of them. */
static void run_filter_bloom_resources(LnvGpuBackend backend)
{
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u);
    const LnvRect none = lnv_rect(0, 0, 0, 0);
    LnvFilterOp op = lnv_filter_bloom(26.0f, 1.5f);
    static unsigned char before[FT_PITCH * FT_H];
    LnvAllocStats a0, a1;
    FtFx f;
    Ref want;
    uint32_t i;
    int x, y, k;
    if (!ft_init(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM)) return;
    {
        LnvFilterOp glass = bl_op(11.0f, 2.0f, 0.5f, 0.5f, white, 0u);
        LnvCanvasBackdrop b = bd_glass(lnv_rect(40, 20, 90, 60), &glass, 1u);
        Ref scene = ref_new(), lit;
        ref_rect(scene, 0, 0, FT_W, FT_H, bl_bg);
        ref_content(scene);
        ref_crop(scene, 0, 0, FT_W, FT_H);
        lit = bd_copy(scene);
        ref_bloom(lit, &glass.u.bloom, 0, 0, false, 1.0f, 0);
        want = bd_copy(scene);
        bd_apply(want, lit, b.rect, 0.0f, 1.0f);
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bd_draw_simple, &b));
        ft_read(&f);
        bl_compare(&f, want, bl_bg, false, 2, "backdrop");
        memcpy(before, f.px, sizeof(before));
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_moved_backdrop, &b));   /* what is behind does not move */
        ft_read(&f);
        LNV_CHECK_EQ_INT(bl_moved(&f, before, 0, 0), 0);
        /* The light alone, on a canvas that is not opaque: what is there stays under it. */
        glass.u.bloom.flags = LNV_FILTER_BLOOM_ONLY;
        free(want.p);
        free(lit.p);
        free(scene.p);
        scene = bl_capture(&f, 1.0f, ft_content, NULL);
        lit = bd_copy(scene);
        want = bd_copy(scene);
        ref_bloom(lit, &glass.u.bloom, 0, 0, false, 1.0f, 0);
        for (y = 20; y < 80; ++y) {
            for (x = 40; x < 130; ++x) {
                float *d = ref_at(want, x + FT_PAD, y + FT_PAD);
                for (k = 0; k < 3; ++k) d[k] = ft_unit(d[k] + ref_at(lit, x + FT_PAD, y + FT_PAD)[k]);
            }
        }
        LNV_CHECK_OK(ft_render(&f, 1.0f, lnv_color8(0u, 0u, 0u, 0u), bd_draw_simple, &b));
        ft_read(&f);
        bl_compare(&f, want, lnv_color8(0u, 0u, 0u, 0u), false, 2, "backdrop, light only");
        free(want.p);
        free(lit.p);
        free(scene.p);
    }
    want = bl_content(&f);
    ref_bloom(want, &op.u.bloom, 0, 0, false, 1.0f, 0);
    /* After the first frames nothing is allocated. */
    lnv_tracking_allocator_stats(&f.tracker, &a0);
    for (i = 0u; i < 12u; ++i) {
        FtLayer l;
        memset(&l, 0, sizeof(l));
        l.ops = &op;
        l.count = 1u;
        l.opacity = 1.0f;
        if (i == 6u) lnv_tracking_allocator_stats(&f.tracker, &a0);
        LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, ft_draw_layer, &l));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    }
    lnv_tracking_allocator_stats(&f.tracker, &a1);
    LNV_CHECK_EQ_U64(a1.total_count, a0.total_count);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    bl_run(&f, bl_bg, &op, 1u, none, none);
    bl_compare(&f, want, bl_bg, false, 2, "after a device loss");
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    /* Every card more holds on to its result; the textures of the levels go from one to the next. */
    {
        uint32_t held[2];
        for (i = 0u; i < 2u; ++i) {
            int cards = i == 0u ? 1 : 9;
            lnv_render2d_destroy(f.r2d);
            LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
            LNV_CHECK_OK(ft_render(&f, 1.0f, bl_bg, bl_draw_cards, &cards));
            held[i] = f.r2d->layer_pool_count;
        }
        if (held[1] > held[0] + 8u) {
            lnv_test_failf(__FILE__, __LINE__, "%u textures for one card, %u for nine", (unsigned)held[0], (unsigned)held[1]);
        }
    }
    /* Without half floats the light is kept in 8 bits. Each of the passes rounds, and intensity multiplies that. */
    f.r2d->bloom_8bit = true;
    bl_run(&f, bl_bg, &op, 1u, none, none);
    bl_compare(&f, want, bl_bg, false, 5, "8-bit light");
    for (i = 0u; i < 2u; ++i) {   /* one step of 8 bits, 60 times as strong, is a step of 60; several roundings add up */
        LnvFilterOp strong = lnv_filter_bloom(40.0f, i == 0u ? 3.0f : 60.0f);
        Ref much = bl_content(&f);
        ref_bloom(much, &strong.u.bloom, 0, 0, false, 1.0f, 0);
        bl_run(&f, bl_bg, &strong, 1u, none, none);
        bl_compare(&f, much, bl_bg, false, i == 0u ? 5 : 90, i == 0u ? "8-bit light, intensity 3" : "8-bit light, intensity 60");
        free(much.p);
    }
    f.r2d->bloom_8bit = false;
#endif
    /* An error or the right picture, never a crash or a leak. */
    for (i = 0u; i < 200u; ++i) {
        LnvRender2DTarget t;
        LnvCanvas *c = NULL;
        LnvResult r;
        bool whole;
        FtLayer l;
        memset(&l, 0, sizeof(l));
        l.ops = &op;
        l.count = 1u;
        l.opacity = 1.0f;
        lnv_render2d_destroy(f.r2d);
        LNV_REQUIRE(lnv_render2d_create(f.dev, NULL, &f.r2d) == LNV_OK);
        memset(&t, 0, sizeof(t));
        t.size = (uint32_t)sizeof(t);
        t.texture = f.rt;
        t.load = LNV_GPU_LOAD_CLEAR;
        t.clear_color = bl_bg;
        t.content_scale = 1.0f;
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        lnv_tracking_allocator_fail_after(&f.tracker, (int64_t)i);
        r = lnv_render2d_begin(f.r2d, &t, &c);
        if (r == LNV_OK) {
            ft_draw_layer(c, &l);
            r = lnv_render2d_end(f.r2d, c, NULL);
        }
        lnv_tracking_allocator_fail_after(&f.tracker, -1);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        whole = r == LNV_OK && ft_nothing_lost(f.r2d);
        if (whole) {
            ft_read(&f);
            bl_compare(&f, want, bl_bg, false, 2, "with enough memory");
            break;
        }
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY);
    }
    LNV_CHECK(i > 0u && i < 200u);
    f.warnings = 0;
    ft_destroy(&f);
    free(want.p);
}

#define DEFINE_FILTER_SUITE(name, backend_enum)                                                      \
    static void ft_##name##_blur(void) { run_filter_blur(backend_enum); }                            \
    static void ft_##name##_tile(void) { run_filter_tile_modes(backend_enum); }                      \
    static void ft_##name##_shadows(void) { run_filter_shadows(backend_enum); }                      \
    static void ft_##name##_morph(void) { run_filter_morphology(backend_enum); }                     \
    static void ft_##name##_color(void) { run_filter_color(backend_enum); }                          \
    static void ft_##name##_lut(void) { run_filter_lut(backend_enum); }                              \
    static void ft_##name##_outline(void) { run_filter_outline(backend_enum); }                      \
    static void ft_##name##_fade(void) { run_filter_fade(backend_enum); }                            \
    static void ft_##name##_noise(void) { run_filter_noise(backend_enum); }                          \
    static void ft_##name##_linear(void) { run_filter_linear_target(backend_enum); }                 \
    static void ft_##name##_chain(void) { run_filter_chain(backend_enum); }                          \
    static void ft_##name##_clip(void) { run_filter_clip(backend_enum); }                            \
    static void ft_##name##_reuse(void) { run_filter_texture_reuse(backend_enum); }                  \
    static void ft_##name##_order(void) { run_filter_texture_order(backend_enum); }                  \
    static void ft_##name##_float(void) { run_filter_float_target(backend_enum); }                   \
    static void ft_##name##_falpha(void) { run_filter_float_alpha(backend_enum); }                   \
    static void ft_##name##_loss(void) { run_filter_device_loss(backend_enum); }                     \
    static void ft_##name##_xform(void) { run_filter_transform(backend_enum); }                      \
    static void ft_##name##_valid(void) { run_filter_validation(backend_enum); }                     \
    static void ft_##name##_composite(void) { run_filter_composite(backend_enum); }                  \
    static void ft_##name##_bloom(void) { run_filter_bloom(backend_enum); }                          \
    static void ft_##name##_bl_xform(void) { run_filter_bloom_transform(backend_enum); }             \
    static void ft_##name##_bl_motion(void) { run_filter_bloom_motion(backend_enum); }               \
    static void ft_##name##_bl_range(void) { run_filter_bloom_range(backend_enum); }                 \
    static void ft_##name##_bl_radius(void) { run_filter_bloom_radius(backend_enum); }               \
    static void ft_##name##_bl_linear(void) { run_filter_bloom_linear(backend_enum); }               \
    static void ft_##name##_bl_float(void) { run_filter_bloom_float(backend_enum); }                 \
    static void ft_##name##_bl_res(void) { run_filter_bloom_resources(backend_enum); }               \
    static void ft_##name##_bd_blur(void) { run_backdrop_blur(backend_enum); }                       \
    static void ft_##name##_bd_tile(void) { run_backdrop_tile_modes(backend_enum); }                 \
    static void ft_##name##_bd_stacked(void) { run_backdrop_stacked(backend_enum); }                 \
    static void ft_##name##_bd_root(void) { run_backdrop_root(backend_enum); }                       \
    static void ft_##name##_bd_clip(void) { run_backdrop_clip(backend_enum); }                       \
    static void ft_##name##_bd_xform(void) { run_backdrop_transform(backend_enum); }                 \
    static void ft_##name##_bd_items(void) { run_backdrop_items(backend_enum); }                     \
    static void ft_##name##_bd_transl(void) { run_backdrop_translucent(backend_enum); }              \
    static void ft_##name##_bd_load(void) { run_backdrop_load(backend_enum); }                       \
    static void ft_##name##_bd_alpha(void) { run_backdrop_alpha(backend_enum); }                     \
    static void ft_##name##_bd_res(void) { run_backdrop_resources(backend_enum); }                   \
    static void ft_##name##_bd_valid(void) { run_backdrop_validation(backend_enum); }                \
    static void ft_##name##_gl_optics(void) { run_glass_optics(backend_enum); }                      \
    static void ft_##name##_gl_merge(void) { run_glass_merge(backend_enum); }                        \
    static void ft_##name##_gl_xform(void) { run_glass_transform(backend_enum); }                    \
    static void ft_##name##_gl_transl(void) { run_glass_translucent(backend_enum); }                 \
    static void ft_##name##_gl_flat(void) { run_glass_flat(backend_enum); }                          \
    static void ft_##name##_gl_stacked(void) { run_glass_stacked(backend_enum); }                    \
    static void ft_##name##_gl_res(void) { run_glass_resources(backend_enum); }                      \
    static void ft_##name##_gl_valid(void) { run_glass_validation(backend_enum); }                   \
    static void ft_##name##_ki307(void) { run_ki307_asymmetric_rrect(backend_enum); }                \
    static void ft_##name##_ki307b(void) { run_ki307_large_corners(backend_enum); }                \
    static void ft_##name##_ki309(void) { run_ki309_float_layer_alpha_gt1(backend_enum); }           \
    static void ft_##name##_ki308(void) { run_ki308_huge_shadow_offset(backend_enum); }              \
    static void ft_##name##_ki304(void) { run_ki304_inner_outline_at_max_tex(backend_enum); }        \
    static void ft_##name##_ki2243(void) { run_ki2243_blur_repeat_memory(backend_enum); }            \
    static void ft_##name##_ki306(void) { run_ki306_blur_edge_at_max_tex(backend_enum); }            \
    static void ft_##name##_gl_rv425(void) { run_glass_rv425(backend_enum); }                        \
    static void ft_##name##_bd_rv418b(void) { run_backdrop_rv418b(backend_enum); }                   \
    LNV_TEST_SUITE(render2d_filters_##name) = {                                                      \
        {"render2d." #name ".filter_blur", ft_##name##_blur},                                        \
        {"render2d." #name ".filter_tile_modes", ft_##name##_tile},                                  \
        {"render2d." #name ".filter_shadows", ft_##name##_shadows},                                  \
        {"render2d." #name ".filter_morphology", ft_##name##_morph},                                 \
        {"render2d." #name ".filter_color", ft_##name##_color},                                      \
        {"render2d." #name ".filter_lut", ft_##name##_lut},                                          \
        {"render2d." #name ".filter_outline", ft_##name##_outline},                                  \
        {"render2d." #name ".filter_fade", ft_##name##_fade},                                        \
        {"render2d." #name ".filter_noise", ft_##name##_noise},                                      \
        {"render2d." #name ".filter_linear_target", ft_##name##_linear},                             \
        {"render2d." #name ".filter_chain", ft_##name##_chain},                                      \
        {"render2d." #name ".filter_clip", ft_##name##_clip},                                        \
        {"render2d." #name ".filter_texture_reuse", ft_##name##_reuse},                              \
        {"render2d." #name ".filter_texture_order", ft_##name##_order},                              \
        {"render2d." #name ".filter_float_target", ft_##name##_float},                               \
        {"render2d." #name ".filter_float_alpha", ft_##name##_falpha},                               \
        {"render2d." #name ".filter_device_loss", ft_##name##_loss},                                 \
        {"render2d." #name ".filter_transform", ft_##name##_xform},                                  \
        {"render2d." #name ".filter_validation", ft_##name##_valid},                                 \
        {"render2d." #name ".filter_composite", ft_##name##_composite},                              \
        {"render2d." #name ".filter_bloom", ft_##name##_bloom},                                      \
        {"render2d." #name ".filter_bloom_transform", ft_##name##_bl_xform},                         \
        {"render2d." #name ".filter_bloom_motion", ft_##name##_bl_motion},                           \
        {"render2d." #name ".filter_bloom_range", ft_##name##_bl_range},                             \
        {"render2d." #name ".filter_bloom_radius", ft_##name##_bl_radius},                           \
        {"render2d." #name ".filter_bloom_linear", ft_##name##_bl_linear},                           \
        {"render2d." #name ".filter_bloom_float", ft_##name##_bl_float},                             \
        {"render2d." #name ".filter_bloom_resources", ft_##name##_bl_res},                           \
        {"render2d." #name ".backdrop_blur", ft_##name##_bd_blur},                                   \
        {"render2d." #name ".backdrop_tile_modes", ft_##name##_bd_tile},                             \
        {"render2d." #name ".backdrop_stacked", ft_##name##_bd_stacked},                             \
        {"render2d." #name ".backdrop_root", ft_##name##_bd_root},                                   \
        {"render2d." #name ".backdrop_clip", ft_##name##_bd_clip},                                   \
        {"render2d." #name ".backdrop_transform", ft_##name##_bd_xform},                             \
        {"render2d." #name ".backdrop_items", ft_##name##_bd_items},                                 \
        {"render2d." #name ".backdrop_translucent", ft_##name##_bd_transl},                          \
        {"render2d." #name ".backdrop_load", ft_##name##_bd_load},                                   \
        {"render2d." #name ".backdrop_alpha", ft_##name##_bd_alpha},                                 \
        {"render2d." #name ".backdrop_resources", ft_##name##_bd_res},                               \
        {"render2d." #name ".backdrop_validation", ft_##name##_bd_valid},                            \
        {"render2d." #name ".glass_optics", ft_##name##_gl_optics},                                  \
        {"render2d." #name ".glass_merge", ft_##name##_gl_merge},                                    \
        {"render2d." #name ".glass_transform", ft_##name##_gl_xform},                                \
        {"render2d." #name ".glass_translucent", ft_##name##_gl_transl},                             \
        {"render2d." #name ".glass_flat", ft_##name##_gl_flat},                                      \
        {"render2d." #name ".glass_stacked", ft_##name##_gl_stacked},                                \
        {"render2d." #name ".glass_resources", ft_##name##_gl_res},                                  \
        {"render2d." #name ".glass_validation", ft_##name##_gl_valid},                               \
        {"render2d." #name ".ki307_asymmetric_rrect", ft_##name##_ki307},                            \
        {"render2d." #name ".ki307_large_corners", ft_##name##_ki307b},                            \
        {"render2d." #name ".ki309_float_layer_alpha_gt1", ft_##name##_ki309},                       \
        {"render2d." #name ".ki308_huge_shadow_offset", ft_##name##_ki308},                          \
        {"render2d." #name ".ki304_inner_outline_at_max_tex", ft_##name##_ki304},                    \
        {"render2d." #name ".ki2243_blur_repeat_memory", ft_##name##_ki2243},                        \
        {"render2d." #name ".ki306_blur_edge_at_max_tex", ft_##name##_ki306},                        \
        {"render2d." #name ".glass_rv425", ft_##name##_gl_rv425},                                    \
        {"render2d." #name ".backdrop_rv418b", ft_##name##_bd_rv418b},                               \
    };                                                                                               \
    LNV_TEST_SUITE_COUNT(render2d_filters_##name);

#endif /* LNV_RENDER2D_HAS_FILTERS */

#if defined(LNV_TEST_D3D11)
DEFINE_FILTER_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_FILTER_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_FILTER_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_FILTER_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
#if defined(LNV_TEST_GLES3)
DEFINE_FILTER_SUITE(gles3, LNV_GPU_BACKEND_GLES3)
#endif
