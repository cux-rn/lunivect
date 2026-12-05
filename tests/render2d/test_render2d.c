/*
 * Lunivect Render2D tests - validation, SDF primitives, gradients, shadows, pixel snapping,
 * clipping, blend modes, batching, steady-state zero allocation and device-loss recovery.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define R2D_SZ 128u
#define R2D_PITCH 512u   /* 128 * 4 = 512, multiple of LNV_GPU_COPY_PITCH_ALIGNMENT (256) */

typedef struct R2dLog {
    int warnings;
    char last[512];
} R2dLog;

typedef struct R2dFx {
    LnvTrackingAllocator tracker;
    bool use_tracker;
    LnvContext *ctx;
    LnvLogSink sink;
    R2dLog log;
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
    LnvGpuFormat rt_fmt;
} R2dFx;

static void r2d_log_cb(void *user, const LnvLogRecord *rec)
{
    R2dLog *l = (R2dLog *)user;
    if (rec->message != NULL && strncmp(rec->message, "LNV_ERR_", 8) == 0) return;
    if (rec->level >= LNV_LOG_WARN) {
        l->warnings++;
        snprintf(l->last, sizeof(l->last), "%s", rec->message ? rec->message : "");
    }
}

static bool r2d_env_set(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t r2d_device_flags(LnvGpuBackend backend)
{
    uint32_t f = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11) {
        if (!r2d_env_set("LNV_TEST_D3D11_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!r2d_env_set("LNV_TEST_VK_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
        if (!r2d_env_set("LNV_TEST_VK_VALIDATION")) f &= ~LNV_GPU_DEVICE_DEBUG;
    } else if (backend == LNV_GPU_BACKEND_METAL) {
        /* Metal has no software device (RFC-0006). */
    }
    return f;
}

static bool r2d_fx_init_ex(R2dFx *f, LnvGpuBackend backend, LnvGpuFormat rt_fmt,
                           const LnvRender2DDesc *rdesc, bool use_tracker)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvResult r;

    memset(f, 0, sizeof(*f));
    f->use_tracker = use_tracker;
    f->rt_fmt = rt_fmt;
    f->sink.write = r2d_log_cb;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    if (use_tracker) {
        lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
        cd.allocator = &f->tracker.iface;
    }
    r = lnv_context_create(&cd, &f->ctx);
    if (r != LNV_OK) {
        LNV_CHECK_EQ_INT(r, LNV_OK);
        return false;
    }
    dd.backend = backend;
    dd.flags = r2d_device_flags(backend);
    r = lnv_gpu_device_create(f->ctx, &dd, &f->dev);
    if (r != LNV_OK) {
        if (backend == LNV_GPU_BACKEND_VULKAN && r2d_env_set("LNV_TEST_VK_OPTIONAL")) {
            printf("  SKIP render2d.vulkan: %s\n", lnv_context_last_error(f->ctx));
            lnv_context_destroy(f->ctx);
            f->ctx = NULL;
            return false;
        }
        lnv_test_failf(__FILE__, __LINE__, "lnv_gpu_device_create(%s) failed: %s (%s)",
                       lnv_gpu_backend_name(backend), lnv_result_name(r), lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        f->ctx = NULL;
        return false;
    }

    r = lnv_render2d_create(f->dev, rdesc, &f->r2d);
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_render2d_create failed: %s (%s)",
                       lnv_result_name(r), lnv_context_last_error(f->ctx));
        lnv_gpu_device_destroy(f->dev);
        lnv_context_destroy(f->ctx);
        f->dev = NULL; f->ctx = NULL;
        return false;
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = rt_fmt;
    td.width = R2D_SZ;
    td.height = R2D_SZ;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "test.r2d.rt";
    r = lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt);
    LNV_CHECK_EQ_INT(r, LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)R2D_PITCH * R2D_SZ;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "test.r2d.rb";
    r = lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb);
    LNV_CHECK_EQ_INT(r, LNV_OK);
    return r == LNV_OK;
}

static bool r2d_fx_init(R2dFx *f, LnvGpuBackend backend)
{
    return r2d_fx_init_ex(f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, false);
}

static void r2d_fx_destroy(R2dFx *f)
{
    if (f->dev != NULL) {
        (void)lnv_gpu_wait_idle(f->dev);
        if (f->rb.id != 0u) lnv_gpu_buffer_destroy(f->dev, f->rb);
        if (f->rt.id != 0u) lnv_gpu_texture_destroy(f->dev, f->rt);
        if (f->r2d != NULL) lnv_render2d_destroy(f->r2d);
        lnv_gpu_device_destroy(f->dev);
    }
    if (f->log.warnings != 0) {
        lnv_test_failf(__FILE__, __LINE__, "expected 0 warnings, got %d (last: %s)", f->log.warnings, f->log.last);
    }
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    if (f->use_tracker) {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&f->tracker, &st);
        LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
        LNV_CHECK_EQ_INT(st.live_count, (uint64_t)0);
        lnv_tracking_allocator_destroy(&f->tracker);
    }
    memset(f, 0, sizeof(*f));
}

static bool r2d_readback(R2dFx *f, unsigned char *px)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvResult r;
    r = lnv_gpu_begin_frame(f->dev, NULL);
    if (r != LNV_OK) { LNV_CHECK_EQ_INT(r, LNV_OK); return false; }
    r = lnv_gpu_acquire_command_buffer(f->dev, &cmd);
    if (r != LNV_OK) { LNV_CHECK_EQ_INT(r, LNV_OK); return false; }
    memset(&reg, 0, sizeof(reg));
    reg.width = R2D_SZ;
    reg.height = R2D_SZ;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, &reg, f->rb, 0u, R2D_PITCH);
    r = lnv_gpu_submit(f->dev, cmd);
    LNV_CHECK_EQ_INT(r, LNV_OK);
    r = lnv_gpu_end_frame(f->dev);
    LNV_CHECK_EQ_INT(r, LNV_OK);
    r = lnv_gpu_wait_idle(f->dev);
    LNV_CHECK_EQ_INT(r, LNV_OK);
    r = lnv_gpu_buffer_read(f->dev, f->rb, 0u, px, (uint64_t)R2D_PITCH * R2D_SZ);
    LNV_CHECK_EQ_INT(r, LNV_OK);
    return r == LNV_OK;
}

static LnvRender2DTarget r2d_target(R2dFx *f, LnvColor8 clear_col, float scale)
{
    LnvRender2DTarget t;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f->rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = clear_col;
    t.content_scale = scale;
    return t;
}

static bool px_near(const unsigned char *px, uint32_t x, uint32_t y, int r, int g, int b, int a, int tol)
{
    const unsigned char *p = px + (y * R2D_SZ + x) * 4u;
    return abs((int)p[0] - r) <= tol && abs((int)p[1] - g) <= tol &&
           abs((int)p[2] - b) <= tol && abs((int)p[3] - a) <= tol;
}

#define CHECK_PX_TOL(px, x, y, r, g, b, a, tol)                                                                     \
    do {                                                                                                            \
        if (!px_near((px), (x), (y), (r), (g), (b), (a), (tol))) {                                                  \
            const unsigned char *p_ = (px) + ((y) * R2D_SZ + (x)) * 4u;                                             \
            lnv_test_failf(__FILE__, __LINE__, "pixel (%u,%u) = (%d,%d,%d,%d), expected (%d,%d,%d,%d) +/- %d",      \
                           (unsigned)(x), (unsigned)(y), p_[0], p_[1], p_[2], p_[3], (r), (g), (b), (a), (tol));    \
        }                                                                                                           \
    } while (0)

/* ---- 1. Validation & sticky error model ------------------------------------------------------ */

static void run_validate(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DDesc bad_desc;
    LnvRender2D *tmp = NULL;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvPaint red = lnv_paint_solid(lnv_color8(255, 0, 0, 255));
    LnvPaint green = lnv_paint_solid(lnv_color8(0, 255, 0, 255));
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    float nan_v = strtof("NAN", NULL);
    uint32_t i;

    if (!r2d_fx_init(&f, backend)) return;

    /* Create validation */
    memset(&bad_desc, 0, sizeof(bad_desc));
    bad_desc.size = 4u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);
    bad_desc.size = (uint32_t)sizeof(bad_desc);
    bad_desc.flags = 1u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);
    bad_desc.flags = 0u;
    bad_desc.atlas_page_size = 300u; /* not power of two */
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);
    bad_desc.atlas_page_size = 1024u;
    bad_desc.atlas_max_arrays = 3u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);

    /* begin outside GPU frame -> PRECONDITION */
    t = r2d_target(&f, lnv_color8(10, 20, 30, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_ERR_PRECONDITION);

    /* First render a known blue background */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 200, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    LNV_CHECK_NEAR(lnv_canvas_content_scale(c), 1.0f, 1e-6);
    LNV_CHECK_NEAR(lnv_canvas_size(c).x, (float)R2D_SZ, 1e-4);
    LNV_CHECK_NEAR(lnv_canvas_size(c).y, (float)R2D_SZ, 1e-4);
    /* Double begin while open -> PRECONDITION */
    {
        LnvCanvas *c2 = NULL;
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c2), LNV_ERR_PRECONDITION);
    }
    /* Zero/negative rect is no-op, not error */
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 0, 10), &red);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, -5, 10), &red);
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);

    /* Sticky error: NaN rect -> draws nothing (background stays blue, NOT cleared to red) */
    t = r2d_target(&f, lnv_color8(200, 0, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_fill_rect(c, lnv_rect(nan_v, 0, 50, 50), &red);
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &green); /* ignored */
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Unpopped stack at end -> PRECONDITION */
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_push_opacity(c, 0.5f);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_PRECONDITION);

    /* Stack overflow (> 64) -> LIMIT_EXCEEDED */
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    for (i = 0u; i <= LNV_CANVAS_MAX_STACK_DEPTH; ++i) {
        lnv_canvas_push_snapping(c, true);
    }
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_LIMIT_EXCEEDED);

    /* Bad gradient stops -> INVALID_ARGUMENT */
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    {
        LnvGradientStop bad_stops[2] = {{0.8f, lnv_color8(255, 0, 0, 255)}, {0.2f, lnv_color8(0, 0, 255, 255)}};
        LnvPaint gp;
        memset(&gp, 0, sizeof(gp));
        gp.kind = LNV_PAINT_LINEAR_GRADIENT;
        gp.p1 = lnv_vec2(100, 0);
        gp.stops = bad_stops;
        gp.stop_count = 2u;
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 64, 64), &gp);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_INVALID_ARGUMENT);

    /* Nested rounded-rect clip -> LNV_ERR_NOT_IMPLEMENTED (RFC-0007 §3, until T2-R2D-02) */
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(0, 0, 100, 100), lnv_corner_radii(12.0f));
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_OK);
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(10, 10, 80, 80), lnv_corner_radii(8.0f));
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_NOT_IMPLEMENTED);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_NOT_IMPLEMENTED);

    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    /* Verify failed passes did NOT overwrite the blue target */
    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 64, 64, 0, 0, 200, 255, 1);
    }

    /* Gradient cache full in a single frame -> LIMIT_EXCEEDED (with small cache size = 4) */
    {
        LnvRender2DDesc small_d;
        LnvRender2D *r_small = NULL;
        memset(&small_d, 0, sizeof(small_d));
        small_d.size = (uint32_t)sizeof(small_d);
        small_d.gradient_cache_size = 4u;
        LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &small_d, &r_small), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(r_small, &t, &c), LNV_OK);
        for (i = 0u; i < 5u; ++i) {
            LnvGradientStop st[2] = {
                {0.0f, lnv_color8((uint8_t)(i * 40u), 0, 0, 255)},
                {1.0f, lnv_color8(0, 0, 255, 255)},
            };
            LnvPaint gp;
            memset(&gp, 0, sizeof(gp));
            gp.kind = LNV_PAINT_LINEAR_GRADIENT;
            gp.p1 = lnv_vec2(100, 0);
            gp.stops = st;
            gp.stop_count = 2u;
            lnv_canvas_fill_rect(c, lnv_rect(0, 0, 10, 10), &gp);
        }
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_render2d_end(r_small, c, NULL), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_destroy(r_small);
    }

    r2d_fx_destroy(&f);
}

/* ---- 2. SDF primitives & box shadow ---------------------------------------------------------- */

static void run_primitives(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
    LnvPaint red = lnv_paint_solid(lnv_color8(255, 0, 0, 255));
    LnvPaint green = lnv_paint_solid(lnv_color8(0, 255, 0, 255));
    LnvPaint blue = lnv_paint_solid(lnv_color8(0, 0, 255, 255));
    LnvPaint yellow = lnv_paint_solid(lnv_color8(255, 255, 0, 255));
    LnvStroke st;
    LnvBoxShadow sh;
    unsigned char px[R2D_SZ * R2D_SZ * 4u];

    if (!r2d_fx_init(&f, backend)) return;

    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);

    /* Top-left: rounded rect [4,4,40,40] with top-left radius 16, others 0 */
    {
        LnvCornerRadii r = {16.0f, 0.0f, 0.0f, 0.0f};
        lnv_canvas_fill_rounded_rect(c, lnv_rect(4, 4, 40, 40), r, &red);
    }

    /* Top-right: filled ellipse [68,4,50,40] */
    lnv_canvas_fill_ellipse(c, lnv_rect(68, 4, 50, 40), &green);

    /* Bottom-left: stroked quarter arc centered at (32, 92), r=20, 0..pi/2, width=6 */
    memset(&st, 0, sizeof(st));
    st.width = 6.0f;
    st.cap = LNV_STROKE_CAP_ROUND;
    lnv_canvas_stroke_arc(c, lnv_vec2(32.0f, 92.0f), 20.0f, 0.0f, 1.5707963f, &st, &blue);

    /* Bottom-right: box shadow around [76,76,36,36] (outer only: interior must remain black!) */
    memset(&sh, 0, sizeof(sh));
    sh.offset = lnv_vec2(0.0f, 0.0f);
    sh.blur = 10.0f;
    sh.spread = 2.0f;
    sh.color = lnv_color8(255, 255, 255, 255);
    lnv_canvas_draw_box_shadow(c, lnv_rect(76, 76, 36, 36), lnv_corner_radii(4.0f), &sh);

    /* Horizontal polyline across middle y=56 */
    {
        LnvVec2 pts[3] = {{8.0f, 56.0f}, {60.0f, 56.0f}, {110.0f, 56.0f}};
        st.width = 4.0f;
        lnv_canvas_stroke_polyline(c, pts, 3u, &st, &yellow);
    }

    (void)white;
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    if (r2d_readback(&f, px)) {
        /* Rounded rect: top-left corner (5,5) is cut off (black), top-right corner (42,5) is red, center (24,24) is red */
        CHECK_PX_TOL(px, 5, 5, 0, 0, 0, 255, 2);
        CHECK_PX_TOL(px, 42, 5, 255, 0, 0, 255, 2);
        CHECK_PX_TOL(px, 24, 24, 255, 0, 0, 255, 2);
        /* Ellipse: center (93,24) green, corner of bounding box (69,5) black */
        CHECK_PX_TOL(px, 93, 24, 0, 255, 0, 255, 2);
        CHECK_PX_TOL(px, 69, 5, 0, 0, 0, 255, 2);
        /* Quarter arc (0..pi/2, +x to +y): midpoint (32+14, 92+14) = (46,106) blue, opposite (32-14, 92-14) = (18,78) black */
        CHECK_PX_TOL(px, 46, 106, 0, 0, 255, 255, 2);
        CHECK_PX_TOL(px, 18, 78, 0, 0, 0, 255, 2);
        /* Polyline at y=56 */
        CHECK_PX_TOL(px, 60, 56, 255, 255, 0, 255, 2);
        /* Outer box shadow: interior (94,94) MUST be black (cutout), just outside (73,94) MUST be bright gray */
        CHECK_PX_TOL(px, 94, 94, 0, 0, 0, 255, 2);
        {
            const unsigned char *p = px + (94u * R2D_SZ + 73u) * 4u;
            LNV_CHECK(p[0] > 60 && p[0] < 245);
        }
    }

    r2d_fx_destroy(&f);
}

/* ---- 3. Pixel snapping at 1.25 and 1.5 DPI (RFC-0007 §Test plan) ----------------------------- */

static void check_snapping_at_dpi(R2dFx *f, float dpi)
{
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
    LnvStroke st;
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    uint32_t i, fringe = 0u, lit = 0u;

    memset(&st, 0, sizeof(st));
    st.width = 1.0f;
    st.align = LNV_STROKE_INSIDE;

    /* Snapping ON: fractional DIP rect with 1 DIP stroke + 1 DIP axis-aligned lines -> ZERO fringe */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f->dev, NULL), LNV_OK);
    t = r2d_target(f, lnv_color8(0, 0, 0, 255), dpi);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f->r2d, &t, &c), LNV_OK);
    lnv_canvas_stroke_rect(c, lnv_rect(10.3f, 10.7f, 40.2f, 25.4f), &st, &white);
    st.align = LNV_STROKE_CENTER;
    lnv_canvas_stroke_rect(c, lnv_rect(10.3f, 45.2f, 40.6f, 20.3f), &st, &white);
    lnv_canvas_stroke_line(c, lnv_vec2(10.2f, 75.3f), lnv_vec2(60.7f, 75.3f), &st, &white);
    lnv_canvas_stroke_line(c, lnv_vec2(72.4f, 10.1f), lnv_vec2(72.4f, 70.6f), &st, &white);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f->r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f->dev), LNV_OK);

    if (r2d_readback(f, px)) {
        for (i = 0u; i < R2D_SZ * R2D_SZ; ++i) {
            unsigned char r = px[i * 4u];
            if (r > 0u && r < 255u) fringe++;
            if (r == 255u) lit++;
        }
        LNV_CHECK_EQ_INT(fringe, 0u);
        LNV_CHECK(lit > 100u);
    }

    /* Snapping OFF at fractional DIP coords -> AA produces intermediate fringe pixels */
    fringe = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f->dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f->r2d, &t, &c), LNV_OK);
    lnv_canvas_push_snapping(c, false);
    st.align = LNV_STROKE_INSIDE;
    lnv_canvas_stroke_rect(c, lnv_rect(10.3f, 10.7f, 40.2f, 25.4f), &st, &white);
    lnv_canvas_pop(c);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f->r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f->dev), LNV_OK);

    if (r2d_readback(f, px)) {
        for (i = 0u; i < R2D_SZ * R2D_SZ; ++i) {
            unsigned char r = px[i * 4u];
            if (r > 5u && r < 250u) fringe++;
        }
        LNV_CHECK(fringe > 20u);
    }
}

static void run_pixel_snapping(LnvGpuBackend backend)
{
    R2dFx f;
    if (!r2d_fx_init(&f, backend)) return;
    check_snapping_at_dpi(&f, 1.25f);
    check_snapping_at_dpi(&f, 1.5f);
    r2d_fx_destroy(&f);
}

/* ---- 4. Gradients (linear, radial, conic) ---------------------------------------------------- */

static void run_gradients(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvGradientStop stops[2] = {
        {0.0f, lnv_color8(255, 0, 0, 255)},
        {1.0f, lnv_color8(0, 0, 255, 255)},
    };
    LnvPaint gp;
    unsigned char px[R2D_SZ * R2D_SZ * 4u];

    if (!r2d_fx_init(&f, backend)) return;

    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);

    /* Top half: linear gradient red (x=0) -> blue (x=128) */
    memset(&gp, 0, sizeof(gp));
    gp.kind = LNV_PAINT_LINEAR_GRADIENT;
    gp.p0 = lnv_vec2(0.0f, 0.0f);
    gp.p1 = lnv_vec2(128.0f, 0.0f);
    gp.stops = stops;
    gp.stop_count = 2u;
    gp.spread = LNV_GRADIENT_PAD;
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 60), &gp);

    /* Bottom-left: radial gradient centered at pixel center (32.5, 96.5), r=30 */
    gp.kind = LNV_PAINT_RADIAL_GRADIENT;
    gp.p0 = lnv_vec2(32.5f, 96.5f);
    gp.radius = 30.0f;
    lnv_canvas_fill_rect(c, lnv_rect(0, 64, 64, 64), &gp);

    /* Bottom-right: conic gradient centered at pixel center (96.5, 96.5), angle=0 */
    gp.kind = LNV_PAINT_CONIC_GRADIENT;
    gp.p0 = lnv_vec2(96.5f, 96.5f);
    gp.angle = 0.0f;
    lnv_canvas_fill_rect(c, lnv_rect(64, 64, 64, 64), &gp);

    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    if (r2d_readback(&f, px)) {
        /* Linear: left ~red, mid ~(128,0,128), right ~blue */
        CHECK_PX_TOL(px, 1, 30, 253, 0, 2, 255, 5);
        CHECK_PX_TOL(px, 64, 30, 127, 0, 128, 255, 5);
        CHECK_PX_TOL(px, 126, 30, 3, 0, 252, 255, 5);
        /* Radial: center red, outside radius blue */
        CHECK_PX_TOL(px, 32, 96, 255, 0, 0, 255, 5);
        CHECK_PX_TOL(px, 2, 96, 0, 0, 255, 255, 5);
        /* Conic: +x (120,96) ~red, -x (72,96) ~mid purple */
        CHECK_PX_TOL(px, 120, 96, 255, 0, 0, 255, 6);
        CHECK_PX_TOL(px, 72, 96, 128, 0, 128, 255, 6);
    }

    r2d_fx_destroy(&f);
}

/* ---- 5. Clipping & blend modes --------------------------------------------------------------- */

static void run_clip_and_blend(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvPaint dst_col = lnv_paint_solid(lnv_color8(100, 100, 100, 255));
    LnvPaint src_col = lnv_paint_solid(lnv_color8(100, 200, 50, 255));
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
    unsigned char px[R2D_SZ * R2D_SZ * 4u];

    if (!r2d_fx_init(&f, backend)) return;

    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);

    /* Top-left: scissor clip [10,10,20,20] */
    lnv_canvas_push_clip_rect(c, lnv_rect(10, 10, 20, 20));
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 64, 64), &white);
    lnv_canvas_pop(c);

    /* Top-right: 1-level analytical rounded-rect clip [68,8,52,52] r=20 */
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(68, 8, 52, 52), lnv_corner_radii(20.0f));
    lnv_canvas_fill_rect(c, lnv_rect(64, 0, 64, 64), &white);
    lnv_canvas_pop(c);

    /* Bottom row: blend modes over (100,100,100,255) */
    lnv_canvas_fill_rect(c, lnv_rect(0, 64, 128, 64), &dst_col);

    /* ADD: (100+100, 100+200->255, 100+50) = (200, 255, 150) */
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_ADD);
    lnv_canvas_fill_rect(c, lnv_rect(0, 64, 40, 64), &src_col);
    lnv_canvas_pop(c);

    /* SCREEN: s + d*(1-s): r=100+100*(1-100/255)=161, g=200+100*(1-200/255)=222, b=50+100*(1-50/255)=130 */
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_SCREEN);
    lnv_canvas_fill_rect(c, lnv_rect(44, 64, 40, 64), &src_col);
    lnv_canvas_pop(c);

    /* MULTIPLY: s*d: r=39, g=78, b=20 */
    lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
    lnv_canvas_fill_rect(c, lnv_rect(88, 64, 40, 64), &src_col);
    lnv_canvas_pop(c);

    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 20, 20, 255, 255, 255, 255, 2);
        CHECK_PX_TOL(px, 5, 5, 0, 0, 0, 255, 2);
        /* Analytical rounded clip: center white, clipped corner (70,10) black */
        CHECK_PX_TOL(px, 94, 34, 255, 255, 255, 255, 2);
        CHECK_PX_TOL(px, 70, 10, 0, 0, 0, 255, 2);
        /* Blend modes */
        CHECK_PX_TOL(px, 20, 96, 200, 255, 150, 255, 3);
        CHECK_PX_TOL(px, 64, 96, 161, 222, 130, 255, 3);
        CHECK_PX_TOL(px, 108, 96, 39, 78, 20, 255, 3);
    }

    r2d_fx_destroy(&f);
}

/* ---- 6. Batching limit, steady-state zero heap allocation & external cmd --------------------- */

static void run_batch_and_zero_alloc(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvPaint red = lnv_paint_solid(lnv_color8(220, 50, 50, 255));
    LnvGradientStop stops[2] = {{0.0f, lnv_color8(255, 0, 0, 255)}, {1.0f, lnv_color8(0, 255, 0, 255)}};
    LnvPaint grad;
    LnvStroke st;
    LnvBoxShadow sh;
    LnvRender2DStats stats;
    LnvAllocStats before, after;
    uint32_t frame, i;

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    memset(&grad, 0, sizeof(grad));
    grad.kind = LNV_PAINT_LINEAR_GRADIENT;
    grad.p1 = lnv_vec2(128.0f, 128.0f);
    grad.stops = stops;
    grad.stop_count = 2u;
    memset(&st, 0, sizeof(st));
    st.width = 2.0f;
    memset(&sh, 0, sizeof(sh));
    sh.blur = 6.0f;
    sh.color = lnv_color8(0, 0, 0, 128);

    memset(&before, 0, sizeof(before));
    memset(&after, 0, sizeof(after));
    t = r2d_target(&f, lnv_color8(20, 20, 20, 255), 1.0f);

    /* Warm up 4 frames so lazy pipelines, frame arena, display list and gradient cache stabilize. */
    for (frame = 0u; frame < 14u; ++frame) {
        LnvGpuCommandBuffer *ext_cmd = NULL;
        if (frame == 4u) {
            lnv_tracking_allocator_stats(&f.tracker, &before);
        }
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);

        /* 200 mixed primitives (rects, rrects, ellipses, lines, arcs, shadows, gradients) -> 1 batch! */
        for (i = 0u; i < 40u; ++i) {
            float x = (float)((i * 7u) % 100u);
            float y = (float)((i * 11u) % 100u);
            lnv_canvas_fill_rect(c, lnv_rect(x, y, 16, 12), &red);
            lnv_canvas_fill_rounded_rect(c, lnv_rect(x + 2, y + 2, 16, 12), lnv_corner_radii(4.0f), &grad);
            lnv_canvas_fill_ellipse(c, lnv_rect(x, y, 10, 10), &red);
            lnv_canvas_stroke_line(c, lnv_vec2(x, y), lnv_vec2(x + 12, y + 8), &st, &grad);
            lnv_canvas_draw_box_shadow(c, lnv_rect(x, y, 16, 12), lnv_corner_radii(3.0f), &sh);
        }

        if (frame == 13u) {
            /* Also exercise external command buffer path on final frame. */
            LNV_CHECK_EQ_INT(lnv_gpu_acquire_command_buffer(f.dev, &ext_cmd), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, ext_cmd), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, ext_cmd), LNV_OK);
        } else {
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        }
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.instances, 200u);
        LNV_CHECK_EQ_INT(stats.batches, 1u);
        LNV_CHECK_EQ_INT(stats.texture_binds, 1u);
        LNV_CHECK_EQ_INT(stats.gradients, 1u);
    }

    lnv_tracking_allocator_stats(&f.tracker, &after);
    LNV_CHECK_EQ_INT(after.total_count, before.total_count);
    LNV_CHECK_EQ_INT(after.live_bytes, before.live_bytes);

    r2d_fx_destroy(&f);
}

/* ---- 7. Device-loss recovery ----------------------------------------------------------------- */

static void run_device_loss(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvGradientStop stops[2] = {{0.0f, lnv_color8(255, 0, 0, 255)}, {1.0f, lnv_color8(0, 0, 255, 255)}};
    LnvPaint gp;
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    uint64_t gen0;

    if (!r2d_fx_init(&f, backend)) return;

    memset(&gp, 0, sizeof(gp));
    gp.kind = LNV_PAINT_LINEAR_GRADIENT;
    gp.p1 = lnv_vec2(128.0f, 0.0f);
    gp.stops = stops;
    gp.stop_count = 2u;

    /* Draw once before loss */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &gp);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    /* Simulate loss and recover */
    gen0 = lnv_gpu_device_generation(f.dev);
    LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_OK);
    LNV_CHECK(lnv_gpu_device_generation(f.dev) > gen0);

    /* Render again after recovery: gradient cache must invalidate and re-upload */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &gp);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 2, 64, 251, 0, 4, 255, 6);
        CHECK_PX_TOL(px, 64, 64, 127, 0, 128, 255, 6);
        CHECK_PX_TOL(px, 126, 64, 3, 0, 252, 255, 6);
    }

    r2d_fx_destroy(&f);
}

/* ---- Suite registration per compiled backend ------------------------------------------------- */

#define DEFINE_R2D_SUITE(name, backend_enum)                                          \
    static void r2d_##name##_validate(void) { run_validate(backend_enum); }           \
    static void r2d_##name##_primitives(void) { run_primitives(backend_enum); }       \
    static void r2d_##name##_snapping(void) { run_pixel_snapping(backend_enum); }     \
    static void r2d_##name##_gradients(void) { run_gradients(backend_enum); }         \
    static void r2d_##name##_clip_blend(void) { run_clip_and_blend(backend_enum); }   \
    static void r2d_##name##_batch_alloc(void) { run_batch_and_zero_alloc(backend_enum); } \
    static void r2d_##name##_device_loss(void) { run_device_loss(backend_enum); }     \
    LNV_TEST_SUITE(render2d_##name) = {                                               \
        {"render2d." #name ".validate", r2d_##name##_validate},                       \
        {"render2d." #name ".primitives", r2d_##name##_primitives},                   \
        {"render2d." #name ".pixel_snapping", r2d_##name##_snapping},                 \
        {"render2d." #name ".gradients", r2d_##name##_gradients},                     \
        {"render2d." #name ".clip_and_blend", r2d_##name##_clip_blend},               \
        {"render2d." #name ".batch_and_zero_alloc", r2d_##name##_batch_alloc},        \
        {"render2d." #name ".device_loss", r2d_##name##_device_loss},                 \
    };                                                                                \
    LNV_TEST_SUITE_COUNT(render2d_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_R2D_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_R2D_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_R2D_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
