/*
 * Lunivect Render2D tests - validation, SDF primitives, gradients, shadows, pixel snapping,
 * clipping, blend modes, batching, steady-state zero allocation and device-loss recovery.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"
#if defined(LNV_HAS_TEXT)
#  include "lunivect/text.h"
#  include "lunivect/render2d_text.h"
#  include "test_synth_font.h"
#  include "test_color_fonts.h"
#endif
#include "shaders/generated/r2d_test_custom.h"
#if defined(LNV_TEST_RENDER2D_INTERNAL)
#  include "render2d_internal.h"
#endif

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
    } else if (backend == LNV_GPU_BACKEND_D3D12) {
        if (!r2d_env_set("LNV_TEST_D3D12_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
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
    f->sink = lnv_log_sink_init();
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

/* The first error of the canvas, or what the end returns. */
static LnvResult r2d_end(LnvRender2D *r2d, LnvCanvas *c)
{
    LnvResult err = lnv_canvas_error(c), res = lnv_render2d_end(r2d, c, NULL);
    return err != LNV_OK ? err : res;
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

    /* Create validation (API §2.1: LNV_DESC_HAS accepts larger future structs, rejects smaller) */
    memset(&bad_desc, 0, sizeof(bad_desc));
    bad_desc.size = 4u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);
    {
        LnvRender2DDesc future_desc;
        LnvRender2D *future_r2d = NULL;
        memset(&future_desc, 0, sizeof(future_desc));
        future_desc.size = (uint32_t)sizeof(future_desc) + 64u;
        LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &future_desc, &future_r2d), LNV_OK);
        LNV_CHECK(future_r2d != NULL);
        lnv_render2d_destroy(future_r2d);
    }
    bad_desc.size = (uint32_t)sizeof(bad_desc);
    bad_desc.flags = 1u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);
    bad_desc.flags = 0u;
    bad_desc.atlas_page_size = 300u; /* not power of two */
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);
    bad_desc.atlas_page_size = 1024u;
    bad_desc.atlas_max_arrays = 3u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(f.dev, &bad_desc, &tmp), LNV_ERR_INVALID_ARGUMENT);

    /* Image desc forward-compatible size validation */
    {
        unsigned char px4[4] = {255u, 0u, 0u, 255u};
        LnvRender2DImageDesc idesc;
        LnvRender2DImage img = {0};
        memset(&idesc, 0, sizeof(idesc));
        idesc.size = 4u;
        idesc.width = 1u;
        idesc.height = 1u;
        idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
        idesc.pixels = px4;
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img), LNV_ERR_INVALID_ARGUMENT);
        idesc.size = (uint32_t)sizeof(idesc) + 32u;
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img), LNV_OK);
        LNV_CHECK(img.id != 0u);
        lnv_render2d_image_destroy(f.r2d, img);
    }

    /* begin outside GPU frame -> PRECONDITION */
    t = r2d_target(&f, lnv_color8(10, 20, 30, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_ERR_PRECONDITION);

    /* First render a known blue background; also verify Target forward-compatible size */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 200, 255), 1.0f);
    t.size = 4u;
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_ERR_INVALID_ARGUMENT);
    t.size = (uint32_t)sizeof(t) + 32u;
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

    /* A NaN rect is not drawn, and the error stays; what comes after it is drawn (RFC-0029 §5.6). */
    t = r2d_target(&f, lnv_color8(0, 0, 200, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_fill_rect(c, lnv_rect(nan_v, 0, 50, 50), &red);
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 50, 50), &green);
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 20, 20, 0, 255, 0, 255, 1);
        CHECK_PX_TOL(px, 64, 64, 0, 0, 200, 255, 1);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(200, 0, 0, 255), 1.0f);   /* of the canvases that are lost: it must not be seen */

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
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_PRECONDITION);   /* there are no pops */

    /* Bad gradient stops -> INVALID_ARGUMENT */
    t.clear_color = lnv_color8(0, 0, 200, 255);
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
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    t.clear_color = lnv_color8(200, 0, 0, 255);

    /* Layer validation: size too small -> INVALID_ARGUMENT, larger -> OK, bad opacity/blend -> INVALID_ARGUMENT,
     * depth > LNV_CANVAS_MAX_LAYER_DEPTH -> LIMIT_EXCEEDED (RFC-0007 §6). */
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    {
        LnvCanvasLayer bad_ly;
        memset(&bad_ly, 0, sizeof(bad_ly));
        bad_ly.size = 4u;
        lnv_canvas_push_layer(c, &bad_ly);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_PRECONDITION);

    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    {
        LnvCanvasLayer bad_ly;
        memset(&bad_ly, 0, sizeof(bad_ly));
        bad_ly.size = (uint32_t)sizeof(bad_ly);
        bad_ly.opacity = 1.5f;
        lnv_canvas_push_layer(c, &bad_ly);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_PRECONDITION);

    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    {
        LnvCanvasLayer ly;
        memset(&ly, 0, sizeof(ly));
        ly.size = (uint32_t)sizeof(ly) + 16u; /* forward-compatible larger size accepted */
        ly.bounds = lnv_rect(0, 0, 64, 64);
        ly.opacity = 1.0f;
        ly.blend = LNV_CANVAS_BLEND_NORMAL;
        for (i = 0u; i <= LNV_CANVAS_MAX_LAYER_DEPTH; ++i) {
            lnv_canvas_push_layer(c, &ly);
        }
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_LIMIT_EXCEEDED);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_ERR_PRECONDITION);

    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    /* Verify failed passes did NOT overwrite the blue target */
    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 64, 64, 0, 0, 200, 255, 1);
    }

    /* Gradient cache full in a single frame: the fifth is drawn without the colour in its middle (with small cache size = 4) */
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
            LnvGradientStop st[3] = {
                {0.0f, lnv_color8((uint8_t)(i * 40u), 0, 0, 255)},
                {0.5f, lnv_color8(0, 200, 0, 255)},
                {1.0f, lnv_color8(0, 0, 255, 255)},
            };
            LnvPaint gp;
            memset(&gp, 0, sizeof(gp));
            gp.kind = LNV_PAINT_LINEAR_GRADIENT;
            gp.p1 = lnv_vec2(100, 0);
            gp.stops = st;
            gp.stop_count = 3u;
            lnv_canvas_fill_rect(c, lnv_rect((float)i * 10.0f, 0, 10, 10), &gp);
        }
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_end(r_small, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        if (r2d_readback(&f, px)) CHECK_PX_TOL(px, 45, 5, 87, 0, 116, 255, 1);   /* 160, 0, 0 to 0, 0, 255 */
        lnv_render2d_destroy(r_small);
        LNV_CHECK_EQ_INT(f.log.warnings, 1);
        f.log.warnings = 0;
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

/* ---- 2b. Shadows inside a shape (T6-FX-10a, RFC-0029 §6.4.3) ---------------------------------- */

/* Red channel of `shadow` (white) drawn inside `rect` on black. */
static bool r2d_inset_px(R2dFx *f, float scale, LnvRect rect, LnvCornerRadii radii, const LnvBoxShadow *shadow,
                         float opacity, unsigned char *px)
{
    LnvRender2DTarget t = r2d_target(f, lnv_color8(0, 0, 0, 255), scale);
    LnvCanvas *c = NULL;
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f->dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f->r2d, &t, &c), LNV_OK);
    lnv_canvas_push_opacity(c, opacity);
    lnv_canvas_draw_inset_shadow(c, rect, radii, shadow);
    lnv_canvas_pop(c);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f->r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f->dev), LNV_OK);
    return r2d_readback(f, px);
}

static int r2d_red(const unsigned char *px, uint32_t x, uint32_t y) { return (int)px[(y * R2D_SZ + x) * 4u]; }

static void run_inset_shadow(LnvGpuBackend backend)
{
    static unsigned char px[R2D_SZ * R2D_SZ * 4u];
    const LnvRect rect = {16.0f, 24.0f, 96.0f, 64.0f};   /* x 16..111, y 24..87 */
    const LnvCornerRadii square = {0.0f, 0.0f, 0.0f, 0.0f};
    const LnvCornerRadii round = {16.0f, 16.0f, 16.0f, 16.0f};
    LnvBoxShadow sh;
    R2dFx f;
    uint32_t x, y, outside;

    if (!r2d_fx_init(&f, backend)) return;
    memset(&sh, 0, sizeof(sh));
    sh.color = lnv_color8(255, 255, 255, 255);

    /* Spread narrows the opening: a hard ring 6 pixels wide, and nothing outside. */
    sh.spread = 6.0f;
    if (r2d_inset_px(&f, 1.0f, rect, square, &sh, 1.0f, px)) {
        CHECK_PX_TOL(px, 16, 24, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 21, 50, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 22, 50, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 105, 50, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 106, 50, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 21, 29, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 22, 30, 0, 0, 0, 255, 0);       /* square corners stay square */
        outside = 0u;
        for (y = 0u; y < R2D_SZ; ++y) {
            for (x = 0u; x < R2D_SZ; ++x) {
                if ((x < 16u || x > 111u || y < 24u || y > 87u) && r2d_red(px, x, y) != 0) outside++;
            }
        }
        LNV_CHECK_EQ_INT(outside, 0u);
    }

    /* An offset shifts the opening: a strip on the left and at the top. A negative spread takes the rest of it. */
    sh.spread = 0.0f;
    sh.offset = lnv_vec2(8.0f, 4.0f);
    if (r2d_inset_px(&f, 1.0f, rect, square, &sh, 1.0f, px)) {
        CHECK_PX_TOL(px, 23, 60, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 24, 60, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 60, 27, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 60, 28, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 111, 87, 0, 0, 0, 255, 0);
    }
    sh.spread = -5.0f;
    if (r2d_inset_px(&f, 1.0f, rect, square, &sh, 1.0f, px)) {
        CHECK_PX_TOL(px, 18, 60, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 19, 60, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 19, 24, 0, 0, 0, 255, 0);       /* the opening is above the top edge, corner included */
        CHECK_PX_TOL(px, 60, 24, 0, 0, 0, 255, 0);
    }

    /* Blurred: half at the edge, falling to exactly nothing inside, for square and for round corners. */
    sh.offset = lnv_vec2(0.0f, 0.0f);
    sh.spread = 0.0f;
    sh.blur = 12.0f;
    {
        int k, r;
        for (k = 0; k < 2; ++k) {
            if (!r2d_inset_px(&f, 1.0f, rect, k == 0 ? square : round, &sh, 1.0f, px)) continue;
            r = r2d_red(px, 16, 56);
            if (r <= 105 || r >= 130) lnv_test_failf(__FILE__, __LINE__, "edge %d", r);
            for (x = 17u; x < 40u; ++x) LNV_CHECK(r2d_red(px, x, 56) <= r2d_red(px, x - 1u, 56));
            LNV_CHECK_EQ_INT(r2d_red(px, 24, 56), r2d_red(px, 103, 56));
            for (x = 36u; x < 92u; ++x) LNV_CHECK_EQ_INT(r2d_red(px, x, 56), 0);
            LNV_CHECK_EQ_INT(r2d_red(px, 15, 56), 0);
            LNV_CHECK_EQ_INT(r2d_red(px, 60, 23), 0);
            r = r2d_red(px, 17, 25);
            if (k == 0 ? r <= 150 : r != 0) lnv_test_failf(__FILE__, __LINE__, "corner %d", r);   /* outside of the round one */
        }
    }

    /* Round corners of the opening shrink with it: radius 16 less 6 is 10, around (32, 40). */
    sh.blur = 0.0f;
    sh.spread = 6.0f;
    if (r2d_inset_px(&f, 1.0f, rect, round, &sh, 1.0f, px)) {
        CHECK_PX_TOL(px, 24, 32, 255, 255, 255, 255, 1);     /* 10.6 from (32, 40): in the ring */
        CHECK_PX_TOL(px, 26, 34, 0, 0, 0, 255, 1);           /* 7.8 from it: in the opening */
        CHECK_PX_TOL(px, 17, 25, 0, 0, 0, 255, 0);           /* outside of the shape */
    }

    /* No opening left: the whole shape, and only it. */
    sh.spread = 40.0f;
    sh.blur = 8.0f;
    if (r2d_inset_px(&f, 1.0f, rect, round, &sh, 1.0f, px)) {
        CHECK_PX_TOL(px, 64, 56, 255, 255, 255, 255, 0);
        CHECK_PX_TOL(px, 17, 25, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 113, 56, 0, 0, 0, 255, 0);
    }

    /* DIP: the same at 150 %, and the canvas' opacity applies. */
    sh.spread = 6.0f;
    sh.blur = 0.0f;
    if (r2d_inset_px(&f, 1.5f, lnv_rect(8.0f, 8.0f, 60.0f, 40.0f), square, &sh, 0.5f, px)) {
        CHECK_PX_TOL(px, 12, 40, 128, 128, 128, 255, 1);     /* 12..101 x 12..71, the ring is 9 wide */
        CHECK_PX_TOL(px, 20, 40, 128, 128, 128, 255, 1);
        CHECK_PX_TOL(px, 21, 40, 0, 0, 0, 255, 0);
        CHECK_PX_TOL(px, 11, 40, 0, 0, 0, 255, 0);
    }

    /* One batch with the shapes around it, and no extra pass. */
    {
        LnvRender2DTarget t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
        LnvPaint blue = lnv_paint_solid(lnv_color8(0, 0, 255, 255));
        LnvRender2DStats st;
        LnvCanvas *c = NULL;
        memset(&st, 0, sizeof(st));
        st.size = (uint32_t)sizeof(st);
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_box_shadow(c, rect, round, &sh);
        lnv_canvas_fill_rounded_rect(c, rect, round, &blue);
        lnv_canvas_draw_inset_shadow(c, rect, round, &sh);
        lnv_canvas_fill_rect(c, lnv_rect(40.0f, 40.0f, 8.0f, 8.0f), &blue);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &st);
        LNV_CHECK_EQ_INT(st.batches, 1u);
        LNV_CHECK_EQ_INT(st.layers, 0u);
    }

    /* The errors of lnv_canvas_draw_box_shadow. */
    {
        LnvRender2DTarget t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
        int k;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        for (k = 0; k < 6; ++k) {
            LnvCanvas *c = NULL;
            LnvBoxShadow bad = sh;
            LnvRect r = rect;
            const LnvBoxShadow *arg = &bad;
            if (k == 0) arg = NULL;
            if (k == 1) bad.blur = -1.0f;
            if (k == 2) bad.offset.y = (float)NAN;
            if (k == 3) bad.spread = (float)INFINITY;
            if (k == 4) r.w = (float)NAN;
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_inset_shadow(c, r, square, arg);
            LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), k < 5 ? LNV_ERR_INVALID_ARGUMENT : LNV_OK);
        }
        lnv_canvas_draw_inset_shadow(NULL, rect, square, &sh);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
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
    LnvGradientStop stops[3] = {{0.0f, lnv_color8(255, 0, 0, 255)}, {1.0f, lnv_color8(0, 255, 0, 255)}, {1.0f, lnv_color8(0, 0, 255, 255)}};
    LnvPaint grad;
    LnvStroke st;
    LnvBoxShadow sh;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    LnvAllocStats before = {0}, after = {0};
    uint32_t frame, i;

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    memset(&grad, 0, sizeof(grad));
    grad.kind = LNV_PAINT_LINEAR_GRADIENT;
    grad.p1 = lnv_vec2(128.0f, 128.0f);
    grad.stops = stops;
    grad.stop_count = 3u;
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
            grad.stop_count = 2u;   /* two colours need no row of the table */
            lnv_canvas_stroke_line(c, lnv_vec2(x, y), lnv_vec2(x + 12, y + 8), &st, &grad);
            grad.stop_count = 3u;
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

/* ---- 8. Atlas images, 1-px bleed border, partial update, 9-patch, draw_texture --------------- */

static void fill_rgba(unsigned char *buf, uint32_t w, uint32_t h,
                      unsigned char r, unsigned char g, unsigned char b, unsigned char a)
{
    uint32_t i, n = w * h;
    for (i = 0u; i < n; ++i) {
        buf[i * 4u + 0u] = r;
        buf[i * 4u + 1u] = g;
        buf[i * 4u + 2u] = b;
        buf[i * 4u + 3u] = a;
    }
}

static void run_images(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    unsigned char red8[8u * 8u * 4u];
    unsigned char blue8[8u * 8u * 4u];
    unsigned char green8[8u * 8u * 4u];
    unsigned char a8_mask[8u * 8u];
    unsigned char nine9[9u * 9u * 4u];
    unsigned char ded16[16u * 16u * 4u];
    LnvRender2DImage img_red = {0}, img_blue = {0}, img_a8 = {0}, img_nine = {0}, img_ded = {0};
    LnvRender2DImageDesc idesc;
    uint32_t x, y;

    if (!r2d_fx_init(&f, backend)) return;

    fill_rgba(red8, 8u, 8u, 255u, 0u, 0u, 255u);
    fill_rgba(blue8, 8u, 8u, 0u, 0u, 255u, 255u);
    fill_rgba(green8, 8u, 8u, 0u, 255u, 0u, 255u);
    for (y = 0u; y < 8u; ++y) {
        for (x = 0u; x < 8u; ++x) {
            a8_mask[y * 8u + x] = (x < 4u) ? 255u : 0u;
        }
    }
    /* 9x9 nine-patch: 3px red corners, 3px green edges, 3px blue center */
    for (y = 0u; y < 9u; ++y) {
        for (x = 0u; x < 9u; ++x) {
            int cx = (x < 3u || x >= 6u);
            int cy = (y < 3u || y >= 6u);
            unsigned char *p = &nine9[(y * 9u + x) * 4u];
            if (cx && cy) {
                p[0] = 255u; p[1] = 0u; p[2] = 0u; p[3] = 255u;
            } else if (cx || cy) {
                p[0] = 0u; p[1] = 255u; p[2] = 0u; p[3] = 255u;
            } else {
                p[0] = 0u; p[1] = 0u; p[2] = 255u; p[3] = 255u;
            }
        }
    }
    fill_rgba(ded16, 16u, 16u, 240u, 200u, 20u, 255u);

    /* Create atlas images outside GPU frame (deferred upload flushed in render2d_begin) */
    memset(&idesc, 0, sizeof(idesc));
    idesc.size = (uint32_t)sizeof(idesc);
    idesc.width = 8u;
    idesc.height = 8u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = red8;
    idesc.debug_name = "red8";
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img_red), LNV_OK);

    idesc.pixels = blue8;
    idesc.debug_name = "blue8";
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img_blue), LNV_OK);

    idesc.format = LNV_RENDER2D_IMAGE_A8;
    idesc.pixels = a8_mask;
    idesc.debug_name = "a8_mask";
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img_a8), LNV_OK);

    idesc.width = 9u;
    idesc.height = 9u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = nine9;
    idesc.debug_name = "nine9";
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img_nine), LNV_OK);

    idesc.width = 16u;
    idesc.height = 16u;
    idesc.flags = LNV_RENDER2D_IMAGE_DEDICATED;
    idesc.pixels = ded16;
    idesc.debug_name = "ded16";
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &img_ded), LNV_OK);

    /* Frame 1: RGBA8 + A8 + nine-patch must all merge into 1 batch; 1-px border prevents bleed */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(20, 20, 20, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    /* Stretch 8x8 red and blue to 32x32 with bilinear filtering */
    lnv_canvas_draw_image(c, img_red, NULL, lnv_rect(4, 4, 32, 32),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    lnv_canvas_draw_image(c, img_blue, NULL, lnv_rect(40, 4, 32, 32),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    /* A8 mask tinted green: left half green, right half background */
    lnv_canvas_draw_image(c, img_a8, NULL, lnv_rect(80, 4, 32, 32),
                          lnv_color8(0, 255, 0, 255), LNV_CANVAS_SAMPLING_NEAREST);
    /* Nine-patch: 3px corners/edges around 54x54 blue interior */
    {
        LnvInsets ins = {3.0f, 3.0f, 3.0f, 3.0f};
        lnv_canvas_draw_nine_patch(c, img_nine, ins, lnv_rect(4, 44, 60, 60), ins,
                                   lnv_color8(255, 255, 255, 255));
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    lnv_render2d_stats(f.r2d, &stats);
    LNV_CHECK_EQ_INT(stats.batches, 1u);
    LNV_CHECK(stats.atlas_layers_used[0] >= 1u);
    LNV_CHECK(stats.atlas_layers_used[1] >= 1u);
    LNV_CHECK(stats.upload_bytes > 0u);

    if (r2d_readback(&f, px)) {
        /* Stretched red edges: zero blue bleed from neighbor slot */
        CHECK_PX_TOL(px, 5, 20, 255, 0, 0, 255, 2);
        CHECK_PX_TOL(px, 34, 20, 255, 0, 0, 255, 2);
        /* Stretched blue edges: zero red bleed */
        CHECK_PX_TOL(px, 41, 20, 0, 0, 255, 255, 2);
        CHECK_PX_TOL(px, 70, 20, 0, 0, 255, 255, 2);
        /* A8 mask left=green, right=bg(20,20,20) */
        CHECK_PX_TOL(px, 88, 20, 0, 255, 0, 255, 2);
        CHECK_PX_TOL(px, 104, 20, 20, 20, 20, 255, 2);
        /* Nine-patch corners (red), edges (green), center (blue) */
        CHECK_PX_TOL(px, 5, 45, 255, 0, 0, 255, 2);
        CHECK_PX_TOL(px, 62, 102, 255, 0, 0, 255, 2);
        CHECK_PX_TOL(px, 34, 45, 0, 255, 0, 255, 2);
        CHECK_PX_TOL(px, 5, 74, 0, 255, 0, 255, 2);
        CHECK_PX_TOL(px, 34, 74, 0, 0, 255, 255, 2);
    }

    /* Frame 2: partial sub-rect update touching edge of img_red (with custom row_pitch)
     * + straight-alpha RGBA8 premul + NULL-pixel transparent + dedicated RGBA8 & A8 + src crop + draw_texture */
    {
        unsigned char sub_padded[8u * 24u]; /* 4px wide = 16B, padded row_pitch = 24B */
        unsigned char semi4[4u * 4u * 4u];
        unsigned char a8_ded_px[8u * 8u];
        LnvRender2DImage img_semi = {0}, img_null = {0}, img_a8_ded = {0};
        LnvRender2DImageDesc ed;
        LnvGpuTextureDesc otd;
        LnvGpuTexture off_tex = {0};
        LnvRender2DTarget off_t;
        LnvPaint magenta = lnv_paint_solid(lnv_color8(240, 20, 220, 255));
        LnvRect src_right = lnv_rect(4.0f, 0.0f, 4.0f, 8.0f);

        memset(sub_padded, 0xCC, sizeof(sub_padded));
        for (y = 0u; y < 8u; ++y) {
            fill_rgba(sub_padded + y * 24u, 4u, 1u, 0u, 255u, 0u, 255u);
        }
        LNV_CHECK_EQ_INT(lnv_render2d_image_update(f.r2d, img_red, 0u, 0u, 4u, 8u, sub_padded, 24u), LNV_OK);

        fill_rgba(semi4, 4u, 4u, 255u, 100u, 0u, 128u);
        memset(&ed, 0, sizeof(ed));
        ed.size = (uint32_t)sizeof(ed);
        ed.width = 4u;
        ed.height = 4u;
        ed.format = LNV_RENDER2D_IMAGE_RGBA8;
        ed.pixels = semi4;
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &ed, &img_semi), LNV_OK);

        /* NULL pixels -> transparent */
        ed.pixels = NULL;
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &ed, &img_null), LNV_OK);

        /* Dedicated A8 image */
        memset(a8_ded_px, 255, sizeof(a8_ded_px));
        ed.width = 8u;
        ed.height = 8u;
        ed.format = LNV_RENDER2D_IMAGE_A8;
        ed.flags = LNV_RENDER2D_IMAGE_DEDICATED;
        ed.pixels = a8_ded_px;
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &ed, &img_a8_ded), LNV_OK);

        memset(&otd, 0, sizeof(otd));
        otd.size = (uint32_t)sizeof(otd);
        otd.width = 32u;
        otd.height = 32u;
        otd.mip_levels = 1u;
        otd.sample_count = 1u;
        otd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        otd.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        otd.debug_name = "r2d_offscreen";
        LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f.dev, &otd, NULL, &off_tex), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        /* Render magenta into offscreen texture */
        memset(&off_t, 0, sizeof(off_t));
        off_t.size = (uint32_t)sizeof(off_t);
        off_t.texture = off_tex;
        off_t.load = LNV_GPU_LOAD_CLEAR;
        off_t.clear_color = lnv_color8(0, 0, 0, 255);
        off_t.content_scale = 1.0f;
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &off_t, &c), LNV_OK);
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 32, 32), &magenta);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);

        /* Draw updated img_red, dedicated img_ded, offscreen texture, straight-alpha, NULL, src-crop, A8 ded */
        t = r2d_target(&f, lnv_color8(0, 0, 200, 255), 1.0f);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_image(c, img_red, NULL, lnv_rect(4, 4, 32, 32),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_draw_image(c, img_ded, NULL, lnv_rect(44, 4, 32, 32),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_draw_texture(c, off_tex, NULL, lnv_rect(84, 4, 32, 32),
                                lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        /* Straight-alpha (255,100,0,128) over blue (0,0,200,255) -> ~(128,50,100,255) */
        lnv_canvas_draw_image(c, img_semi, NULL, lnv_rect(4, 44, 24, 24),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        /* NULL-pixel image stays transparent over blue (0,0,200,255) */
        lnv_canvas_draw_image(c, img_null, NULL, lnv_rect(36, 44, 24, 24),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        /* src sub-rect = right half of img_red (pure red) */
        lnv_canvas_draw_image(c, img_red, &src_right, lnv_rect(68, 44, 24, 24),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        /* Dedicated A8 tinted cyan */
        lnv_canvas_draw_image(c, img_a8_ded, NULL, lnv_rect(98, 44, 24, 24),
                              lnv_color8(0, 220, 220, 255), LNV_CANVAS_SAMPLING_NEAREST);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        if (r2d_readback(&f, px)) {
            /* Left edge of img_red is now green (border refreshed), right half stays red */
            CHECK_PX_TOL(px, 5, 20, 0, 255, 0, 255, 2);
            CHECK_PX_TOL(px, 34, 20, 255, 0, 0, 255, 2);
            /* Dedicated image yellow */
            CHECK_PX_TOL(px, 60, 20, 240, 200, 20, 255, 2);
            /* Offscreen texture magenta */
            CHECK_PX_TOL(px, 100, 20, 240, 20, 220, 255, 2);
            /* Straight-alpha premul over (0,0,200): r~128, g~50, b~100 */
            CHECK_PX_TOL(px, 16, 56, 128, 50, 100, 255, 4);
            /* NULL-pixel image transparent -> background blue */
            CHECK_PX_TOL(px, 48, 56, 0, 0, 200, 255, 2);
            /* src sub-rect crop of right half of img_red -> pure red */
            CHECK_PX_TOL(px, 80, 56, 255, 0, 0, 255, 2);
            /* Dedicated A8 tinted cyan */
            CHECK_PX_TOL(px, 110, 56, 0, 220, 220, 255, 2);
        }

        LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        lnv_render2d_image_destroy(f.r2d, img_semi);
        lnv_render2d_image_destroy(f.r2d, img_null);
        lnv_render2d_image_destroy(f.r2d, img_a8_ded);
        lnv_gpu_texture_destroy(f.dev, off_tex);
    }

    /* Stale handle rejected on update and draw */
    lnv_render2d_image_destroy(f.r2d, img_blue);
    LNV_CHECK_EQ_INT(lnv_render2d_image_update(f.r2d, img_blue, 0, 0, 8, 8, green8, 0),
                     LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_image(c, img_blue, NULL, lnv_rect(0, 0, 16, 16),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    lnv_render2d_image_destroy(f.r2d, img_red);
    lnv_render2d_image_destroy(f.r2d, img_a8);
    lnv_render2d_image_destroy(f.r2d, img_nine);
    lnv_render2d_image_destroy(f.r2d, img_ded);
    r2d_fx_destroy(&f);
}

/* ---- 9. Atlas capacity, slot reuse, device-loss transparent recovery, steady-state 0-alloc --- */

static void run_atlas_limits_and_recovery(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DDesc rd;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    unsigned char *tile = NULL;
    unsigned char ded_px[16u * 16u * 4u];
    LnvRender2DImage imgs[4] = {{0}, {0}, {0}, {0}};
    LnvRender2DImage extra = {0}, ded = {0};
    LnvRender2DImageDesc idesc;
    LnvAllocStats before = {0}, after = {0};
    uint32_t i, frame;

    /* Small 256x256 x 1-layer x 1-array atlas using the tracking allocator */
    memset(&rd, 0, sizeof(rd));
    rd.size = (uint32_t)sizeof(rd);
    rd.atlas_page_size = 256u;
    rd.atlas_layers = 1u;
    rd.atlas_max_arrays = 1u;
    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rd, true)) return;

    tile = (unsigned char *)malloc(126u * 126u * 4u);
    LNV_CHECK(tile != NULL);
    fill_rgba(tile, 126u, 126u, 220u, 40u, 40u, 255u);
    fill_rgba(ded_px, 16u, 16u, 220u, 40u, 220u, 255u);

    /* Four 126x126 images (+1px border = 128x128 each) fill the 256x256x1 atlas exactly */
    memset(&idesc, 0, sizeof(idesc));
    idesc.size = (uint32_t)sizeof(idesc);
    idesc.width = 126u;
    idesc.height = 126u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = tile;
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[i]), LNV_OK);
    }
    /* 5th image must fail with LNV_ERR_LIMIT_EXCEEDED */
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &extra), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(extra.id, 0u);

    /* Dedicated image still succeeds even when atlas is full */
    idesc.width = 16u;
    idesc.height = 16u;
    idesc.flags = LNV_RENDER2D_IMAGE_DEDICATED;
    idesc.pixels = ded_px;
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &ded), LNV_OK);

    /* Draw once so the 4 atlas slots are in-flight */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 180, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_image(c, imgs[0], NULL, lnv_rect(4, 4, 48, 48),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    lnv_canvas_draw_image(c, ded, NULL, lnv_rect(64, 4, 48, 48),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 28, 28, 220, 40, 40, 255, 3);
        CHECK_PX_TOL(px, 88, 28, 220, 40, 220, 255, 3);
    }

    /* Destroy 2 atlas images and recreate 2: verifies deferred retirement + slot reuse */
    lnv_render2d_image_destroy(f.r2d, imgs[2]);
    lnv_render2d_image_destroy(f.r2d, imgs[3]);
    imgs[2].id = 0u;
    imgs[3].id = 0u;
    idesc.width = 126u;
    idesc.height = 126u;
    idesc.flags = 0u;
    idesc.pixels = tile;
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[2]), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[3]), LNV_OK);

    /* Device loss: handles stay valid and draw transparent until owner calls image_update */
    LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    t = r2d_target(&f, lnv_color8(0, 180, 0, 255), 1.0f);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_image(c, imgs[0], NULL, lnv_rect(4, 4, 48, 48),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    lnv_canvas_draw_image(c, ded, NULL, lnv_rect(64, 4, 48, 48),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    if (r2d_readback(&f, px)) {
        /* Both must be transparent over green (0, 180, 0) */
        CHECK_PX_TOL(px, 28, 28, 0, 180, 0, 255, 2);
        CHECK_PX_TOL(px, 88, 28, 0, 180, 0, 255, 2);
    }

    /* Owner re-uploads with the same handles */
    fill_rgba(tile, 126u, 126u, 30u, 80u, 240u, 255u);
    fill_rgba(ded_px, 16u, 16u, 240u, 220u, 30u, 255u);
    LNV_CHECK_EQ_INT(lnv_render2d_image_update(f.r2d, imgs[0], 0u, 0u, 126u, 126u, tile, 0u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_image_update(f.r2d, ded, 0u, 0u, 16u, 16u, ded_px, 0u), LNV_OK);

    /* Warmup + 10 steady-state frames: zero heap allocations while drawing atlas + dedicated images */
    for (frame = 0u; frame < 14u; ++frame) {
        if (frame == 4u) {
            lnv_tracking_allocator_stats(&f.tracker, &before);
        }
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        t = r2d_target(&f, lnv_color8(0, 180, 0, 255), 1.0f);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_image(c, imgs[0], NULL, lnv_rect(4, 4, 48, 48),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_draw_image(c, ded, NULL, lnv_rect(64, 4, 48, 48),
                              lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }
    lnv_tracking_allocator_stats(&f.tracker, &after);
    LNV_CHECK_EQ_INT(after.total_count, before.total_count);
    LNV_CHECK_EQ_INT(after.live_bytes, before.live_bytes);

    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 28, 28, 30, 80, 240, 255, 3);
        CHECK_PX_TOL(px, 88, 28, 240, 220, 30, 255, 3);
    }

    for (i = 0u; i < 4u; ++i) {
        lnv_render2d_image_destroy(f.r2d, imgs[i]);
    }
    lnv_render2d_image_destroy(f.r2d, ded);
    free(tile);
    r2d_fx_destroy(&f);
}

/* ---- 10. KI-040 regression: multi-begin exceeding upload ring in one GPU frame --------------- */

static void run_frame_reclaim_ki040(LnvGpuBackend backend)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvRender2DDesc rd;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvRender2DImageDesc idesc;
    LnvRender2DTarget t;
    R2dLog log;
    LnvLogSink sink;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTexture rt = {0};
    LnvGpuBuffer rb = {0};
    LnvCanvas *c = NULL;
    LnvRender2DImage imgs[4] = {{0}, {0}, {0}, {0}};
    LnvRender2DImage replacement = {0};
    unsigned char *red_tile = NULL;
    unsigned char *blue_tile = NULL;
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    LnvPaint corner = lnv_paint_solid(lnv_color8(0, 200, 0, 255));
    LnvResult r;
    uint32_t i, pass, k;

    memset(&log, 0, sizeof(log));
    memset(&sink, 0, sizeof(sink));
    sink = lnv_log_sink_init();
    sink.write = r2d_log_cb;
    sink.user = &log;
    sink.min_level = LNV_LOG_WARN;
    cd.log = &sink;
    LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_OK);

    /* Use a small 64 KiB upload ring chunk so multi-begin passes force chunk switches in one frame. */
    dd.backend = backend;
    dd.flags = r2d_device_flags(backend);
    dd.upload_ring_size = 64u * 1024u;
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (r != LNV_OK) {
        if (backend == LNV_GPU_BACKEND_VULKAN && r2d_env_set("LNV_TEST_VK_OPTIONAL")) {
            lnv_context_destroy(ctx);
            return;
        }
        LNV_CHECK_EQ_INT(r, LNV_OK);
        lnv_context_destroy(ctx);
        return;
    }

    memset(&rd, 0, sizeof(rd));
    rd.size = (uint32_t)sizeof(rd);
    rd.atlas_page_size = 256u;
    rd.atlas_layers = 1u;
    rd.atlas_max_arrays = 1u;
    LNV_CHECK_EQ_INT(lnv_render2d_create(dev, &rd, &r2d), LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = R2D_SZ;
    td.height = R2D_SZ;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "test.ki040.rt";
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &rt), LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)R2D_PITCH * R2D_SZ;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "test.ki040.rb";
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_create(dev, &bd, NULL, &rb), LNV_OK);

    red_tile = (unsigned char *)malloc(126u * 126u * 4u);
    blue_tile = (unsigned char *)malloc(126u * 126u * 4u);
    LNV_CHECK(red_tile != NULL && blue_tile != NULL);
    fill_rgba(red_tile, 126u, 126u, 230u, 30u, 30u, 255u);
    fill_rgba(blue_tile, 126u, 126u, 30u, 60u, 240u, 255u);

    /* Fill the 256x256x1 atlas with 4 x 126x126 red images. */
    memset(&idesc, 0, sizeof(idesc));
    idesc.size = (uint32_t)sizeof(idesc);
    idesc.width = 126u;
    idesc.height = 126u;
    idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
    idesc.pixels = red_tile;
    for (i = 0u; i < 4u; ++i) {
        LNV_CHECK_EQ_INT(lnv_render2d_image_create(r2d, &idesc, &imgs[i]), LNV_OK);
    }

    /* Single GPU frame: draw imgs[0], destroy it, then run 5 more passes exceeding 64 KiB each. */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(dev, NULL), LNV_OK);
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0, 0, 0, 255);
    t.content_scale = 1.0f;
    LNV_CHECK_EQ_INT(lnv_render2d_begin(r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_image(c, imgs[0], NULL, lnv_rect(0, 0, 64, 128),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, c, NULL), LNV_OK);

    /* Destroy imgs[0] while its GPU frame is still open and in flight. */
    lnv_render2d_image_destroy(r2d, imgs[0]);
    imgs[0].id = 0u;

    /* 5 more begin/end passes in the SAME GPU frame, each > 64 KiB of instance data (76.8 KiB). */
    t.load = LNV_GPU_LOAD_LOAD;
    for (pass = 0u; pass < 5u; ++pass) {
        LNV_CHECK_EQ_INT(lnv_render2d_begin(r2d, &t, &c), LNV_OK);
        for (k = 0u; k < 600u; ++k) {
            lnv_canvas_fill_rect(c, lnv_rect(120.0f, 120.0f, 4.0f, 4.0f), &corner);
        }
        LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, c, NULL), LNV_OK);
    }

    /* Still in the same GPU frame: imgs[0]'s slot must NOT be reclaimed yet (KI-040). */
    idesc.pixels = blue_tile;
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(r2d, &idesc, &replacement), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(replacement.id, 0u);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(dev), LNV_OK);

    /* Read back frame 1: left half must still show red (uncorrupted). */
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = R2D_SZ;
        reg.height = R2D_SZ;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_acquire_command_buffer(dev, &cmd), LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, R2D_PITCH);
        LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(dev), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(dev), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(dev, rb, 0u, px, (uint64_t)R2D_PITCH * R2D_SZ), LNV_OK);
        CHECK_PX_TOL(px, 32, 64, 230, 30, 30, 255, 2);
        CHECK_PX_TOL(px, 122, 122, 0, 200, 0, 255, 2);
    }

    /* Now frame 1 has completed on GPU: slot must be reclaimed and reusable for the blue image. */
    LNV_CHECK_EQ_INT(lnv_render2d_image_create(r2d, &idesc, &replacement), LNV_OK);
    LNV_CHECK(replacement.id != 0u);

    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(dev, NULL), LNV_OK);
    t.load = LNV_GPU_LOAD_CLEAR;
    LNV_CHECK_EQ_INT(lnv_render2d_begin(r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_image(c, replacement, NULL, lnv_rect(0, 0, 64, 128),
                          lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, c, NULL), LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = R2D_SZ;
        reg.height = R2D_SZ;
        LNV_CHECK_EQ_INT(lnv_gpu_acquire_command_buffer(dev, &cmd), LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, R2D_PITCH);
        LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(dev, rb, 0u, px, (uint64_t)R2D_PITCH * R2D_SZ), LNV_OK);
    CHECK_PX_TOL(px, 32, 64, 30, 60, 240, 255, 2);

    lnv_render2d_image_destroy(r2d, replacement);
    for (i = 1u; i < 4u; ++i) {
        lnv_render2d_image_destroy(r2d, imgs[i]);
    }
    free(red_tile);
    free(blue_tile);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_INT(log.warnings, 0);
    lnv_context_destroy(ctx);
}

/* ---- 11. Nested rounded/rotated clips, layers (opacity/blend/pool) & offscreen parity -------- */

static void draw_offscreen_parity_scene(LnvCanvas *c)
{
    LnvPaint bg_grad;
    LnvGradientStop stops[2] = {{0.0f, lnv_color8(40, 80, 180, 255)}, {1.0f, lnv_color8(200, 90, 60, 255)}};
    LnvPaint red = lnv_paint_solid(lnv_color8(230, 40, 40, 255));
    LnvPaint green = lnv_paint_solid(lnv_color8(40, 210, 80, 255));
    LnvPaint yellow = lnv_paint_solid(lnv_color8(240, 220, 40, 255));
    LnvCanvasLayer ly;

    memset(&bg_grad, 0, sizeof(bg_grad));
    bg_grad.kind = LNV_PAINT_LINEAR_GRADIENT;
    bg_grad.p0 = lnv_vec2(0, 0);
    bg_grad.p1 = lnv_vec2(128, 128);
    bg_grad.stops = stops;
    bg_grad.stop_count = 2u;
    lnv_canvas_fill_rounded_rect(c, lnv_rect(8, 8, 112, 112), lnv_corner_radii(16.0f), &bg_grad);

    /* Nested rounded-rect clips */
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(16, 16, 80, 80), lnv_corner_radii(20.0f));
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(36, 36, 72, 72), lnv_corner_radii(18.0f));
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &yellow);
    lnv_canvas_pop(c);
    lnv_canvas_pop(c);

    /* Group opacity layer */
    memset(&ly, 0, sizeof(ly));
    ly.size = (uint32_t)sizeof(ly);
    ly.bounds = lnv_rect(20, 20, 88, 88);
    ly.opacity = 0.5f;
    ly.blend = LNV_CANVAS_BLEND_NORMAL;
    lnv_canvas_push_layer(c, &ly);
    lnv_canvas_fill_rect(c, lnv_rect(24, 24, 52, 52), &red);
    lnv_canvas_fill_rect(c, lnv_rect(44, 44, 52, 52), &green);
    lnv_canvas_pop(c);
}

static void run_layers_and_nested_clips(LnvGpuBackend backend)
{
    R2dFx f;
    LnvCanvas *c = NULL;
    LnvRender2DTarget t;
    LnvRender2DStats st = lnv_render2d_stats_init();
    unsigned char px[R2D_SZ * R2D_PITCH];
    unsigned char px_direct[R2D_SZ * R2D_PITCH];
    unsigned char px_off[R2D_SZ * R2D_PITCH];
    LnvPaint red = lnv_paint_solid(lnv_color8(240, 20, 20, 255));
    LnvPaint blue = lnv_paint_solid(lnv_color8(20, 40, 240, 255));
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));
    LnvPaint green = lnv_paint_solid(lnv_color8(0, 200, 0, 255));
    LnvPaint half_red = lnv_paint_solid(lnv_color8(200, 0, 0, 255));
    LnvPaint half_blue = lnv_paint_solid(lnv_color8(0, 0, 200, 255));

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0, 0, 0, 255);
    t.content_scale = 1.0f;

    /* 1. 2-level & 3-level nested rounded/rotated clips */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(10, 10, 80, 80), lnv_corner_radii(24.0f));
    lnv_canvas_push_clip_rounded_rect(c, lnv_rect(40, 40, 80, 80), lnv_corner_radii(24.0f));
    {
        /* 3rd level: rotated clip centered at (64, 64) */
        LnvMat3 rot = lnv_mat3_mul(lnv_mat3_translate(64.0f, 64.0f), lnv_mat3_rotate(0.785398f));
        lnv_canvas_push_transform(c, &rot);
        lnv_canvas_push_clip_rect(c, lnv_rect(-28.0f, -28.0f, 56.0f, 56.0f));
        lnv_canvas_fill_rect(c, lnv_rect(-64.0f, -64.0f, 128.0f, 128.0f), &green);
        lnv_canvas_pop(c); /* clip 3 */
        lnv_canvas_pop(c); /* transform */
    }
    lnv_canvas_pop(c); /* clip 2 */
    lnv_canvas_pop(c); /* clip 1 */
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_INT(st.layers, 2u); /* level 2 + level 3 promoted to offscreen clip layers */
    LNV_CHECK_EQ_INT(st.layer_textures, 2u);
    LNV_CHECK(st.end_ns > 0 && st.end_ns < 60 * LNV_NS_PER_SEC);
    LNV_CHECK(st.layer_bytes >= 2u * 56u * 56u && st.layer_bytes <= 2u * R2D_SZ * R2D_SZ * 4u);
    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 64, 64, 0, 200, 0, 255, 2);   /* inside all 3 clips */
        CHECK_PX_TOL(px, 24, 24, 0, 0, 0, 255, 2);     /* inside clip 1 only */
        CHECK_PX_TOL(px, 104, 104, 0, 0, 0, 255, 2);   /* inside clip 2 only */
        CHECK_PX_TOL(px, 42, 42, 0, 0, 0, 255, 2);     /* outside clip 2 rounded corner (r=24 at (40,40)) */
        CHECK_PX_TOL(px, 88, 42, 0, 0, 0, 255, 2);     /* outside clip 1 rounded corner (r=24 at (90,10)) */
    }

    /* 2. Group opacity (push_layer 0.5) vs overlapping shapes: top shape fully occludes bottom inside layer! */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    {
        LnvCanvasLayer ly;
        memset(&ly, 0, sizeof(ly));
        ly.size = (uint32_t)sizeof(ly);
        ly.bounds = lnv_rect(10, 10, 108, 108);
        ly.opacity = 0.5f;
        ly.blend = LNV_CANVAS_BLEND_NORMAL;
        lnv_canvas_push_layer(c, &ly);
        lnv_canvas_fill_rect(c, lnv_rect(16, 16, 64, 64), &red);   /* [16..80) */
        lnv_canvas_fill_rect(c, lnv_rect(48, 48, 64, 64), &blue);  /* [48..112), overlaps [48..80) */
        lnv_canvas_pop(c);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_INT(st.layers, 1u);
    LNV_CHECK_EQ_INT(st.layer_textures, 1u);
    LNV_CHECK_EQ_U64(st.layer_bytes, 128u * 128u * 4u);     /* 108 pixels need a texture of 128 */
    if (r2d_readback(&f, px)) {
        /* Red-only region at (24,24): 0.5 * (240, 20, 20) over black = (120, 10, 10) */
        CHECK_PX_TOL(px, 24, 24, 120, 10, 10, 255, 3);
        /* Overlap region at (64,64): blue completely occluded red inside layer -> 0.5 * (20, 40, 240) = (10, 20, 120)!
         * (With push_opacity instead of push_layer, red would bleed through giving R ~ 65!) */
        CHECK_PX_TOL(px, 64, 64, 10, 20, 120, 255, 3);
        /* Blue-only region at (100,100): identical to overlap (10, 20, 120) */
        CHECK_PX_TOL(px, 100, 100, 10, 20, 120, 255, 3);
    }

    /* 3. Layer blend modes (ADD, MULTIPLY), nested layers, empty-bounds & empty-content culling */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 64, 128), &half_red);
    lnv_canvas_fill_rect(c, lnv_rect(64, 0, 64, 128), &white);
    {
        /* Left half: ADD layer with blue -> (200, 0, 200) */
        LnvCanvasLayer ly_add;
        memset(&ly_add, 0, sizeof(ly_add));
        ly_add.size = (uint32_t)sizeof(ly_add);
        ly_add.bounds = lnv_rect(0, 0, 0, 0); /* empty -> inherits current clip bounds */
        ly_add.opacity = 1.0f;
        ly_add.blend = LNV_CANVAS_BLEND_ADD;
        lnv_canvas_push_clip_rect(c, lnv_rect(8, 8, 48, 48));
        lnv_canvas_push_layer(c, &ly_add);
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 64, 64), &half_blue);
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);

        /* Right half: nested layer inside layer (0.5 * 0.5 = 0.25 opacity) with MULTIPLY blend */
        LnvCanvasLayer ly_outer, ly_inner, ly_empty;
        memset(&ly_outer, 0, sizeof(ly_outer));
        ly_outer.size = (uint32_t)sizeof(ly_outer);
        ly_outer.bounds = lnv_rect(72, 8, 48, 48);
        ly_outer.opacity = 0.5f;
        ly_outer.blend = LNV_CANVAS_BLEND_MULTIPLY;
        lnv_canvas_push_layer(c, &ly_outer);
        memset(&ly_inner, 0, sizeof(ly_inner));
        ly_inner.size = (uint32_t)sizeof(ly_inner);
        ly_inner.bounds = lnv_rect(72, 8, 48, 48);
        ly_inner.opacity = 0.5f;
        ly_inner.blend = LNV_CANVAS_BLEND_NORMAL;
        lnv_canvas_push_layer(c, &ly_inner);
        lnv_canvas_fill_rect(c, lnv_rect(72, 8, 48, 48), &red); /* inner premul red * 0.25 over white with MULTIPLY */
        lnv_canvas_pop(c);
        lnv_canvas_pop(c);

        /* Empty-content layer must be culled cleanly (0 extra GPU pass) */
        memset(&ly_empty, 0, sizeof(ly_empty));
        ly_empty.size = (uint32_t)sizeof(ly_empty);
        ly_empty.bounds = lnv_rect(0, 64, 64, 64);
        ly_empty.opacity = 0.8f;
        ly_empty.blend = LNV_CANVAS_BLEND_NORMAL;
        lnv_canvas_push_layer(c, &ly_empty);
        lnv_canvas_pop(c);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    lnv_render2d_stats(f.r2d, &st);
    LNV_CHECK_EQ_INT(st.layers, 3u); /* ly_add + ly_outer + ly_inner; ly_empty culled */
    if (r2d_readback(&f, px)) {
        CHECK_PX_TOL(px, 32, 32, 200, 0, 200, 255, 3); /* ADD */
        /* MULTIPLY on opaque white: src*dst + dst*(1-src.a) = (0.25*240 + 0.75*255, 0.25*20 + 0.75*255, 0.25*20 + 0.75*255)
         * = (251, 196, 196) */
        CHECK_PX_TOL(px, 96, 32, 251, 196, 196, 255, 4);
    }

    /* 4. Offscreen render-to-arbitrary-texture pixel-exact parity vs on-screen direct render */
    {
        LnvGpuTextureDesc otd;
        LnvGpuTexture off_tex;
        LnvRender2DTarget ot;
        uint32_t y, x, max_diff = 0u;
        memset(&otd, 0, sizeof(otd));
        otd.size = (uint32_t)sizeof(otd);
        otd.width = R2D_SZ;
        otd.height = R2D_SZ;
        otd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        otd.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        otd.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        otd.array_layers = 1u;
        otd.mip_levels = 1u;
        otd.sample_count = 1u;
        otd.debug_name = "test.r2d.offscreen_parity";
        LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f.dev, &otd, NULL, &off_tex), LNV_OK);

        /* Direct on-screen render */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        draw_offscreen_parity_scene(c);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px_direct));

        /* Offscreen render into off_tex, then draw_texture onto f.rt in the SAME GPU frame */
        ot = t;
        ot.texture = off_tex;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &ot, &c), LNV_OK);
        draw_offscreen_parity_scene(c);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_texture(c, off_tex, NULL, lnv_rect(0, 0, (float)R2D_SZ, (float)R2D_SZ),
                                lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px_off));

        for (y = 0u; y < R2D_SZ; ++y) {
            for (x = 0u; x < R2D_SZ * 4u; ++x) {
                int d = (int)px_direct[y * R2D_PITCH + x] - (int)px_off[y * R2D_PITCH + x];
                if (d < 0) d = -d;
                if ((uint32_t)d > max_diff) max_diff = (uint32_t)d;
            }
        }
        LNV_CHECK_EQ_INT(max_diff, 0u);
        lnv_gpu_texture_destroy(f.dev, off_tex);
    }

    /* 5. Steady-state zero heap allocations with layers + nested clips across repeated frames */
    {
        LnvAllocStats before, after;
        uint32_t frame;
        /* Warm up pool for in-flight frames */
        for (frame = 0u; frame < 4u; ++frame) {
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            draw_offscreen_parity_scene(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        }
        lnv_tracking_allocator_stats(&f.tracker, &before);
        for (frame = 0u; frame < 8u; ++frame) {
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            draw_offscreen_parity_scene(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        }
        lnv_tracking_allocator_stats(&f.tracker, &after);
        LNV_CHECK_EQ_INT(after.total_count, before.total_count);
    }

    /* 6. Device loss + recovery with pooled layer textures */
    LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    draw_offscreen_parity_scene(c);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    if (r2d_readback(&f, px)) {
        uint32_t y, x, max_diff = 0u;
        for (y = 0u; y < R2D_SZ; ++y) {
            for (x = 0u; x < R2D_SZ * 4u; ++x) {
                int d = (int)px_direct[y * R2D_PITCH + x] - (int)px[y * R2D_PITCH + x];
                if (d < 0) d = -d;
                if ((uint32_t)d > max_diff) max_diff = (uint32_t)d;
            }
        }
        LNV_CHECK_EQ_INT(max_diff, 0u);
    }

    r2d_fx_destroy(&f);
}

/* ---- 12. CPU path tessellation property tests (area conservation, non-flipped, determinism) -- */

#if defined(LNV_TEST_RENDER2D_INTERNAL)
static double r2d_mesh_interior_area_and_check(const LnvR2dTessMesh_ *m, uint32_t *out_interior_tris)
{
    uint32_t t, interior = 0u;
    double area_sum = 0.0;
    for (t = 0u; t < m->tri_count; ++t) {
        const LnvR2dTessVert_ *v0 = &m->verts[t * 3u + 0u];
        const LnvR2dTessVert_ *v1 = &m->verts[t * 3u + 1u];
        const LnvR2dTessVert_ *v2 = &m->verts[t * 3u + 2u];
        LNV_CHECK(isfinite(v0->px) && isfinite(v0->py));
        LNV_CHECK(isfinite(v1->px) && isfinite(v1->py));
        LNV_CHECK(isfinite(v2->px) && isfinite(v2->py));
        if (v0->cov >= 1.0f && v1->cov >= 1.0f && v2->cov >= 1.0f) {
            double c2 = ((double)v1->px - (double)v0->px) * ((double)v2->py - (double)v0->py) -
                        ((double)v1->py - (double)v0->py) * ((double)v2->px - (double)v0->px);
            LNV_CHECK(c2 >= -1e-4); /* no flipped interior triangles */
            area_sum += 0.5 * c2;
            interior++;
        }
    }
    if (out_interior_tris != NULL) *out_interior_tris = interior;
    return area_sum;
}

/* In square pixels; what is covered twice counts twice. */
static double r2d_mesh_coverage(const LnvR2dTessMesh_ *m)
{
    double sum = 0.0;
    uint32_t t;
    for (t = 0u; t < m->tri_count; ++t) {
        const LnvR2dTessVert_ *v = &m->verts[t * 3u];
        const double c2 = ((double)v[1].px - (double)v[0].px) * ((double)v[2].py - (double)v[0].py) -
                          ((double)v[1].py - (double)v[0].py) * ((double)v[2].px - (double)v[0].px);
        sum += fabs(c2) / 6.0 * ((double)v[0].cov + (double)v[1].cov + (double)v[2].cov);
    }
    return sum;
}

static void run_path_tessellation_properties(void)
{
    LnvArena arena, arena2;
    LnvMat3 id = lnv_mat3_identity();
    LnvR2dTessMesh_ m, m2;
    uint32_t itris = 0u;
    double area;

    lnv_arena_init(&arena, lnv_default_allocator(), 65536u, 0u);
    lnv_arena_init(&arena2, lnv_default_allocator(), 65536u, 0u);

    /* 1. Concave L-shape: 100x100 minus 60x60 = 6400.0 */
    {
        LnvPathVerb verbs[7] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO,
                                LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 pts[6] = {{0, 0}, {100, 0}, {100, 40}, {40, 40}, {40, 100}, {0, 100}};
        LnvPathData p = {verbs, 7u, pts, 6u};
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK_EQ_INT(itris, 4u);
        LNV_CHECK(fabs(area - 6400.0) < 1e-2);
        /* Also verify centered AA mode produces non-flipped inset triangles + AA fringe. */
        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &id, true, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK_EQ_INT(itris, 4u);
        LNV_CHECK(area > 6000.0 && area < 6400.0);
    }

    /* 2. Frame with 1 hole (100^2 - 40^2 = 8400): opposite winding NONZERO vs same winding NONZERO & EVEN_ODD */
    {
        LnvPathVerb verbs[10] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        LnvVec2 pts_opp[8] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100}, /* CW */
            {30, 30}, {30, 70}, {70, 70}, {70, 30}  /* CCW hole */
        };
        LnvVec2 pts_same[8] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100}, /* CW */
            {30, 30}, {70, 30}, {70, 70}, {30, 70}  /* CW */
        };
        LnvPathData p_opp = {verbs, 10u, pts_opp, 8u};
        LnvPathData p_same = {verbs, 10u, pts_same, 8u};

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p_opp, LNV_FILL_NONZERO, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK(fabs(area - 8400.0) < 1e-2);

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p_same, LNV_FILL_NONZERO, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK(fabs(area - 10000.0) < 1e-2); /* CW+CW under NONZERO fills solid */

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p_same, LNV_FILL_EVEN_ODD, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK(fabs(area - 8400.0) < 1e-2); /* CW+CW under EVEN_ODD cuts hole */
    }

    /* 3. Two disjoint holes ('B'/'8' style: 100^2 - 20^2 - 20^2 = 9200) & 3-ring bull's-eye (100^2 - 60^2 + 20^2 = 6800) */
    {
        LnvPathVerb verbs[15] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        LnvVec2 pts_two_holes[12] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100},
            {15, 40}, {15, 60}, {35, 60}, {35, 40},
            {65, 40}, {65, 60}, {85, 60}, {85, 40}
        };
        LnvVec2 pts_bullseye[12] = {
            {0, 0}, {100, 0}, {100, 100}, {0, 100},
            {20, 20}, {20, 80}, {80, 80}, {80, 20},
            {40, 40}, {60, 40}, {60, 60}, {40, 60}
        };
        LnvPathData p2 = {verbs, 15u, pts_two_holes, 12u};
        LnvPathData p3 = {verbs, 15u, pts_bullseye, 12u};

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p2, LNV_FILL_NONZERO, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK(fabs(area - 9200.0) < 1e-2);

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p3, LNV_FILL_NONZERO, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK(fabs(area - 6800.0) < 1e-2);
    }

    /* 4. Scale-adaptive cubic Bezier circle (R = 50 -> pi * 50^2 ~= 7853.98; 2x scale increases tessellation) */
    {
        float k = 0.5522847498f * 50.0f;
        LnvPathVerb verbs[6] = {LNV_PATH_MOVE_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO,
                                LNV_PATH_CUBIC_TO, LNV_PATH_CUBIC_TO, LNV_PATH_CLOSE};
        LnvVec2 pts[13] = {
            {50, 0},
            {50, k}, {k, 50}, {0, 50},
            {-k, 50}, {-50, k}, {-50, 0},
            {-50, -k}, {-k, -50}, {0, -50},
            {k, -50}, {50, -k}, {50, 0}
        };
        LnvPathData p = {verbs, 6u, pts, 13u};
        uint32_t itris_1x = 0u, itris_2x = 0u;
        LnvMat3 s2 = lnv_mat3_scale(2.0f, 2.0f);

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &id, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris_1x);
        LNV_CHECK(fabs(area - (LNV_R2D_PI * 2500.0)) < 40.0);

        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &s2, false, &m), LNV_OK);
        area = r2d_mesh_interior_area_and_check(&m, &itris_2x);
        LNV_CHECK(itris_2x > itris_1x);
        /* Inscribed polygon with <= 0.25 px chord error on R=100 has area within 0.5% (~157 px^2) of pi*R^2. */
        LNV_CHECK(fabs(area - (LNV_R2D_PI * 10000.0)) < 160.0);
    }

    /* 5. Self-intersecting inputs (bow-tie & 5-point pentagram): no crash, non-flipped, bit-exact deterministic */
    {
        LnvPathVerb verbs[6] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO,
                                LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 pentagram[5] = {{50, 0}, {80, 95}, {2, 36}, {98, 36}, {20, 95}};
        LnvPathData p = {verbs, 6u, pentagram, 5u};

        lnv_arena_reset(&arena);
        lnv_arena_reset(&arena2);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &id, true, &m), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena2, &p, LNV_FILL_NONZERO, &id, true, &m2), LNV_OK);
        (void)r2d_mesh_interior_area_and_check(&m, &itris);
        LNV_CHECK_EQ_INT(m.tri_count, m2.tri_count);
        LNV_CHECK(m.tri_count > 0u);
        LNV_CHECK_EQ_INT(memcmp(m.verts, m2.verts, (size_t)m.tri_count * 3u * sizeof(LnvR2dTessVert_)), 0);
    }

    /* 6. Stroke expansion invariants: caps, joins, miter limit fallback & zero-length dot */
    {
        LnvPathVerb verbs[3] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO};
        LnvVec2 spike[3] = {{10, 50}, {80, 50}, {12, 54}}; /* very acute hairpin turn */
        LnvPathData p = {verbs, 3u, spike, 3u};
        LnvStroke st;
        LnvR2dTessMesh_ m_miter, m_bevel;

        memset(&st, 0, sizeof(st));
        st.width = 10.0f;
        st.cap = LNV_STROKE_CAP_SQUARE;
        st.join = LNV_STROKE_JOIN_MITER;
        st.miter_limit = 2.0f; /* acute angle exceeds 2.0 -> must clamp back to bevel */
        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_stroke_(&arena, &p, &st, &id, true, &m_miter), LNV_OK);
        (void)r2d_mesh_interior_area_and_check(&m_miter, &itris);
        LNV_CHECK(m_miter.max_px < 105.0f); /* bounded, no huge miter spike */

        st.join = LNV_STROKE_JOIN_BEVEL;
        lnv_arena_reset(&arena2);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_stroke_(&arena2, &p, &st, &id, true, &m_bevel), LNV_OK);
        (void)r2d_mesh_interior_area_and_check(&m_bevel, &itris);
        LNV_CHECK(fabsf(m_miter.max_px - m_bevel.max_px) < 1e-3f);
    }

    /* 7. A line that goes back on itself: its two edges are parallel but for the last bit, and cross nowhere, or 1e16 pixels away. ARM
     * computes a * b - c * d with one rounding less, so there it is never quite 0 (fuzz.r2d_path.replay on macOS). */
    {
        static const LnvStrokeJoin joins[3] = {LNV_STROKE_JOIN_MITER, LNV_STROKE_JOIN_ROUND, LNV_STROKE_JOIN_BEVEL};
        LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvMat3 maps[3];
        uint32_t seed = 1u, far_away = 0u, i;
        maps[0] = id;
        maps[1] = lnv_mat3_scale(2.5f, 1.75f);
        maps[2] = lnv_mat3_rotate(0.73f);
        for (i = 0u; i < 6000u; ++i) {
            LnvVec2 pts[3];
            LnvPathData p = {verbs, 3u + i % 2u, pts, 3u};
            LnvStroke st;
            float n[4];
            uint32_t k;
            for (k = 0u; k < 4u; ++k) {
                seed = seed * 1664525u + 1013904223u;
                n[k] = (float)((seed >> 16) % 23u) + 1.0f;
            }
            pts[0] = lnv_vec2(0.0f, 0.0f);
            pts[1] = lnv_vec2(n[0] * n[2], n[1] * n[2]);
            pts[2] = lnv_vec2(n[0] * n[3], n[1] * n[3]);    /* back, or on beyond it */
            memset(&st, 0, sizeof(st));
            st.width = 5.0f;
            st.join = joins[i / 2u % 3u];
            st.miter_limit = 4.0f;
            lnv_arena_reset(&arena);
            LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_stroke_(&arena, &p, &st, &maps[i / 6u % 3u], true, &m), LNV_OK);
            if (!(fabsf(m.min_px) < 2500.0f && fabsf(m.max_px) < 2500.0f && fabsf(m.min_py) < 2500.0f && fabsf(m.max_py) < 2500.0f)) ++far_away;
        }
        LNV_CHECK_EQ_INT(far_away, 0u);
    }

    /* 8. [KI-2246] A corner of less than 90 degrees made its two edges bolder, up to 0.4 pixels at the corner. All of the coverage together
     * is the area of the shape. */
    {
        static const LnvVec2 shapes[][10] = {
            {{50, 5}, {60.9556f, 39}, {97, 39}, {67.8715f, 60.4631f}, {79, 95}, {50, 73.6316f}, {21, 95}, {32.1285f, 60.4631f}, {3, 39}, {39.0444f, 39}},
            {{9, 41}, {25, 9}, {41, 41}},
            {{10, 10}, {90, 13}, {10, 16}},                    /* a needle */
            {{10, 10}, {90, 10}, {50, 14}},                    /* sharp at both ends of one edge */
            {{10, 10}, {18, 10}, {14, 24}, {13, 24}},          /* and at the ends of a short one */
            {{10, 10}, {40, 10}, {40, 50}, {25, 20}, {10, 50}},/* a sharp notch between two of them */
            {{10.3f, 10.2f}, {13.1f, 16.9f}, {8.2f, 16.4f}},   /* small */
            {{10, 10}, {40, 10}, {40, 40}, {25.01f, 40}, {70, 80}, {25, 40}, {10, 40}},   /* a spike with no width */
        };
        static const uint32_t counts[] = {10u, 3u, 3u, 3u, 4u, 5u, 3u, 7u};
        LnvPathVerb verbs[11];
        size_t i;
        uint32_t k;
        verbs[0] = LNV_PATH_MOVE_TO;
        for (k = 1u; k < 10u; ++k) verbs[k] = LNV_PATH_LINE_TO;
        for (i = 0u; i < LNV_ARRAY_COUNT(shapes); ++i) {
            const LnvPathData p = {verbs, counts[i], shapes[i], counts[i]};
            double exact = 0.0, around = 0.0, covered;
            for (k = 0u; k < counts[i]; ++k) {
                const LnvVec2 a = shapes[i][k], b = shapes[i][(k + 1u) % counts[i]];
                exact += 0.5 * ((double)a.x * (double)b.y - (double)a.y * (double)b.x);
                around += hypot((double)b.x - (double)a.x, (double)b.y - (double)a.y);
            }
            lnv_arena_reset(&arena);
            LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &id, true, &m), LNV_OK);
            (void)r2d_mesh_interior_area_and_check(&m, &itris);
            covered = r2d_mesh_coverage(&m);
            for (k = 0u; k < m.tri_count * 3u; ++k) LNV_CHECK(m.verts[k].px > 0.0f && m.verts[k].px < 100.0f && m.verts[k].py > 0.0f && m.verts[k].py < 100.0f);
            if (i + 1u < LNV_ARRAY_COUNT(shapes) && fabs(covered - fabs(exact)) > 0.02 * around) {   /* the spike: a mesh cannot do better (10.) */
                lnv_test_failf(__FILE__, __LINE__, "shape %u: %.2f square pixels instead of %.2f, %+.3f pixels at each edge", (unsigned)i, covered, fabs(exact),
                               (covered - fabs(exact)) / around);
            }
        }
    }

    /* 9. [KI-2247] Holes with the same right edge, as the line and the dot of an exclamation mark: up to nine rectangles and diamonds on whole
     * pixels, in a triangle or a rectangle. All of the coverage together is the area. */
    {
        LnvPathVerb verbs[64];
        LnvVec2 pts[64];
        uint32_t seed = 1u, i, wrong = 0u, first = 0u;
        for (i = 0u; i < 3000u; ++i) {
            uint32_t n = 0u, v = 0u, k, cell;
            double exact, covered;
            LnvPathData p;
            if ((i & 1u) != 0u) {
                pts[n++] = lnv_vec2(-60, 100), pts[n++] = lnv_vec2(50, -90), pts[n++] = lnv_vec2(160, 100);
                exact = 0.5 * 220.0 * 190.0;
            } else {
                pts[n++] = lnv_vec2(0, 0), pts[n++] = lnv_vec2(100, 0), pts[n++] = lnv_vec2(100, 100), pts[n++] = lnv_vec2(0, 100);
                exact = 10000.0;
            }
            for (k = 0u; k < n; ++k) verbs[v++] = (LnvPathVerb)(k == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            verbs[v++] = LNV_PATH_CLOSE;
            for (cell = 0u; cell < 9u; ++cell) {       /* 3 x 3 cells of 26 x 26, each with at most one hole */
                uint32_t r[5];
                float x0, y0, x1, y1;
                for (k = 0u; k < 5u; ++k) {
                    seed = seed * 1664525u + 1013904223u;
                    r[k] = seed >> 16;
                }
                if (r[4] % 3u == 0u) continue;
                x0 = 12.0f + 26.0f * (float)(cell % 3u) + (float)(r[0] % 3u) * 4.0f;
                y0 = 12.0f + 26.0f * (float)(cell / 3u) + (float)(r[1] % 3u) * 4.0f;
                x1 = 12.0f + 26.0f * (float)(cell % 3u) + 24.0f - (float)(r[2] % 3u) * 4.0f;
                y1 = 12.0f + 26.0f * (float)(cell / 3u) + 24.0f - (float)(r[3] % 3u) * 4.0f;
                k = n;
                if (r[4] % 3u == 1u) {
                    pts[n++] = lnv_vec2(x0, y0), pts[n++] = lnv_vec2(x0, y1), pts[n++] = lnv_vec2(x1, y1), pts[n++] = lnv_vec2(x1, y0);
                    exact -= ((double)x1 - (double)x0) * ((double)y1 - (double)y0);
                } else {
                    const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
                    pts[n++] = lnv_vec2(mx, y0), pts[n++] = lnv_vec2(x0, my), pts[n++] = lnv_vec2(mx, y1), pts[n++] = lnv_vec2(x1, my);
                    exact -= 0.5 * ((double)x1 - (double)x0) * ((double)y1 - (double)y0);
                }
                for (; k < n; ++k) verbs[v++] = (LnvPathVerb)((n - k) == 4u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
                verbs[v++] = LNV_PATH_CLOSE;
            }
            memset(&p, 0, sizeof(p));
            p.verbs = verbs;
            p.verb_count = v;
            p.points = pts;
            p.point_count = n;
            lnv_arena_reset(&arena);
            LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &id, true, &m), LNV_OK);
            covered = r2d_mesh_coverage(&m);
            if (fabs(covered - exact) > 5.0 && wrong++ == 0u) first = i;      /* up to half a square pixel for each outline is right */
        }
        if (wrong != 0u) lnv_test_failf(__FILE__, __LINE__, "%u of 3000 shapes with holes have another area, the first is %u", wrong, first);
    }

    /* 10. [KI-2248] What is thinner than a pixel, drawn by coverage: no pixel twice, and the area is right however thin and crossed it is. */
    {
        static const struct {
            LnvVec2 pts[12];
            uint32_t starts, count, rule;      /* a bit for each point that begins an outline */
            double area;
        } rows[] = {
            {{{10.3f, 10}, {10.4f, 10}, {10.4f, 60}, {10.3f, 60}}, 1u, 4u, LNV_FILL_NONZERO, 5.0},                                       /* a tenth of a pixel wide */
            {{{10, 10}, {60, 40}, {60, 40.2f}}, 1u, 3u, LNV_FILL_NONZERO, 5.0},                                                       /* a needle */
            {{{10, 10}, {60, 40}, {10, 10}}, 1u, 3u, LNV_FILL_NONZERO, 0.0},                                                          /* there and back */
            {{{10, 10}, {40, 10}, {40, 40}, {25, 40}, {50, 60}, {25, 40}, {10, 40}}, 1u, 7u, LNV_FILL_NONZERO, 900.0},                 /* a square with a spike */
            {{{5, 5}, {25, 5}, {25, 25}, {15.05f, 25}, {15.05f, 6}, {14.95f, 6}, {14.95f, 25}, {5, 25}}, 1u, 8u, LNV_FILL_NONZERO, 398.1},  /* a thin gap */
            {{{5, 5}, {25, 5}, {25, 25}, {5, 25}, {5.1f, 5.1f}, {5.1f, 24.9f}, {24.9f, 24.9f}, {24.9f, 5.1f}}, 0x11u, 8u, LNV_FILL_NONZERO, 7.96},  /* a thin frame */
            {{{5, 5}, {25, 25}, {25, 5}, {5, 25}}, 1u, 4u, LNV_FILL_NONZERO, 200.0},                                                  /* a bow tie: its two halves turn in opposite directions */
            {{{5, 5}, {25, 5}, {25, 25}, {5, 25}, {15, 15}, {35, 15}, {35, 35}, {15, 35}}, 0x11u, 8u, LNV_FILL_NONZERO, 700.0},       /* two squares: together, */
            {{{5, 5}, {25, 5}, {25, 25}, {5, 25}, {15, 15}, {35, 15}, {35, 35}, {15, 35}}, 0x11u, 8u, LNV_FILL_EVEN_ODD, 600.0},      /* and without what they share */
            {{{5, 5}, {25.5f, 5}, {25.5f, 25}, {5, 25}, {25, 5}, {40, 5}, {40, 25}, {25, 25}}, 0x11u, 8u, LNV_FILL_EVEN_ODD, 690.0},  /* they share half a pixel */
            {{{5, 5}, {25, 5}, {25, 25}, {5, 25}, {5, 5}, {25, 5}, {25, 25}, {5, 25}, {5, 5}, {25, 5}, {25, 25}, {5, 25}}, 0x111u, 12u, LNV_FILL_EVEN_ODD, 400.0},  /* three times the same */
            {{{5.5f, 5.5f}, {15.5f, 5.5f}, {15.5f, 15.5f}, {5.5f, 15.5f}}, 1u, 4u, LNV_FILL_NONZERO, 100.0},
            {{{-9.5f, -8}, {10.5f, -8}, {10.5f, 12}, {-9.5f, 12}}, 1u, 4u, LNV_FILL_NONZERO, 400.0},                                  /* left of 0 */
            {{{3, 2}, {4, 2}, {4, 3}, {3, 3}}, 1u, 4u, LNV_FILL_NONZERO, 1.0},                                                        /* one pixel */
        };
        static unsigned char seen[80][80];
        size_t i;
        uint32_t k;
        for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
            const LnvMat3 at = lnv_mat3_mul(lnv_mat3_translate(1.0f, 3.0f), lnv_mat3_scale(1.0f, 1.0f));
            LnvPathVerb verbs[12];
            LnvPathData p = {verbs, rows[i].count, rows[i].pts, rows[i].count};
            double covered = 0.0;
            uint32_t twice = 0u;
            for (k = 0u; k < rows[i].count; ++k) verbs[k] = (LnvPathVerb)((rows[i].starts >> k & 1u) != 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            memset(seen, 0, sizeof(seen));
            lnv_arena_reset(&arena);
            LNV_CHECK_EQ_INT(lnv_r2d_path_fill_here_(&arena, &p, rows[i].rule, &at, &m), LNV_OK);
            LNV_CHECK(m.tri_count % 2u == 0u);
            for (k = 0u; k + 1u < m.tri_count; k += 2u) {      /* rectangles of whole pixels */
                const LnvR2dTessVert_ a = m.verts[k * 3u], b = m.verts[k * 3u + 2u];
                int x, y;
                LNV_CHECK(a.px == floorf(a.px) && a.py == floorf(a.py) && b.px == floorf(b.px) && b.py == floorf(b.py) && a.px < b.px && a.py < b.py);
                LNV_CHECK(a.cov > 0.0f && a.cov <= 1.0f && a.cov == b.cov);
                LNV_CHECK(fabsf(a.dx - (a.px - 1.0f)) < 1e-4f && fabsf(b.dy - (b.py - 3.0f)) < 1e-4f);
                covered += ((double)b.px - (double)a.px) * ((double)b.py - (double)a.py) * (double)a.cov;
                for (y = (int)a.py; y < (int)b.py; ++y) {
                    for (x = (int)a.px; x < (int)b.px; ++x) {
                        LNV_REQUIRE(x >= -16 && x < 64 && y >= -8 && y < 72);
                        if (seen[y + 8][x + 16]++ != 0u) ++twice;
                    }
                }
            }
            if (fabs(covered - rows[i].area) > 0.25 || twice != 0u) {
                lnv_test_failf(__FILE__, __LINE__, "shape %u: %.2f square pixels instead of %.2f, %u pixels more than once", (unsigned)i, covered, rows[i].area, twice);
            }
        }
    }

    /* 11. Outlines that nobody has begun start at 0, 0: with it they are large, however small the box around the points is. Drawn by coverage
     * they took minutes when the points were far away (fuzzing). */
    {
        static const LnvPathVerb verbs[2][5] = {{LNV_PATH_LINE_TO, LNV_PATH_LINE_TO},
                                                {LNV_PATH_MOVE_TO, LNV_PATH_CLOSE, LNV_PATH_CLOSE, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO}};
        static const LnvVec2 pts[3] = {{2000, 2000}, {2000, 2000}, {2004, 2000}};
        const LnvMat3 at = lnv_mat3_translate(7.0f, 0.0f);
        const LnvPathData paths[2] = {{verbs[0], 2u, pts + 1, 2u}, {verbs[1], 5u, pts, 3u}};
        uint32_t i;
        for (i = 0u; i < 2u; ++i) {
            lnv_arena_reset(&arena);
            LNV_CHECK_EQ_INT(lnv_r2d_path_fill_here_(&arena, &paths[i], LNV_FILL_NONZERO, &at, &m), LNV_OK);
            LNV_CHECK(m.tri_count != 0u && m.tri_count < 32u);
        }
    }

    /* 12. [KI-2250] Lines that cross each other thousands of times end soon, too: by coverage only where that is quicker, and the choice of
     * triangles stops looking for the best ones. Without that the last two take a minute and more. */
    {
        static LnvVec2 pts[16000];
        static LnvPathVerb verbs[16000];
        static const struct { uint32_t count; float height; bool covered; } rows[] = {
            {4000u, 32000.0f, false}, {4u, 32000.0f, true}, {100u, 500.0f, true}, {4000u, 30.0f, true}, {16000u, 70000.0f, false}, {16000u, 0.0f, false}};
        const LnvMat3 at = lnv_mat3_identity();
        uint32_t i, k, seed = 7u;
        for (i = 0u; i < LNV_ARRAY_COUNT(rows); ++i) {
            const uint32_t n = rows[i].count;
            const LnvPathData p = {verbs, n, pts, n};
            bool whole = true;
            for (k = 0u; k < n; ++k) {
                verbs[k] = (LnvPathVerb)(k == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
                pts[k] = lnv_vec2(k == 0u || k == n - 1u ? 0.0f : 0.5f + (float)(k & 1u) * 0.4f, (k & 2u) != 0u ? rows[i].height : 0.0f);
                seed = seed * 1664525u + 1013904223u;
                if (rows[i].height == 0.0f) pts[k] = lnv_vec2((float)(seed >> 21), (float)(seed >> 10 & 2047u));      /* anywhere */
            }
            lnv_arena_reset(&arena);
            LNV_CHECK_EQ_INT(lnv_r2d_path_fill_here_(&arena, &p, LNV_FILL_NONZERO, &at, &m), LNV_OK);
            for (k = 0u; k < m.tri_count * 3u && whole; ++k) whole = m.verts[k].px == floorf(m.verts[k].px) && m.verts[k].py == floorf(m.verts[k].py);
            if (whole != rows[i].covered || m.tri_count == 0u) lnv_test_failf(__FILE__, __LINE__, "shape %u: %u triangles, %s", (unsigned)i, m.tri_count, whole ? "whole pixels" : "a mesh");
        }
    }

    /* 13. A spiral does not cross itself, but nearly every point has to be looked at hundreds of times until it is an ear. Its triangles lie side
     * by side: their areas add up to that of the shape. */
    {
        static LnvVec2 pts[4000];
        static LnvPathVerb verbs[4000];
        const LnvPathData p = {verbs, 4000u, pts, 4000u};
        const LnvMat3 at = lnv_mat3_identity();
        double exact = 0.0, sum = 0.0;
        uint32_t k;
        for (k = 0u; k < 4000u; ++k) {
            const double turn = (double)(k < 2000u ? k : 3999u - k), r = 100.0 + turn * 0.05 + (k < 2000u ? 0.0 : 3.0);
            verbs[k] = (LnvPathVerb)(k == 0u ? LNV_PATH_MOVE_TO : LNV_PATH_LINE_TO);
            pts[k] = lnv_vec2((float)(cos(turn * 0.05) * r), (float)(sin(turn * 0.05) * r));
        }
        for (k = 0u; k < 4000u; ++k) {
            const LnvVec2 a = pts[k], b = pts[(k + 1u) % 4000u];
            exact += 0.5 * ((double)a.x * (double)b.y - (double)b.x * (double)a.y);
        }
        lnv_arena_reset(&arena);
        LNV_CHECK_EQ_INT(lnv_r2d_path_tessellate_fill_(&arena, &p, LNV_FILL_NONZERO, &at, false, &m), LNV_OK);
        for (k = 0u; k < m.tri_count; ++k) {
            const LnvR2dTessVert_ *v = &m.verts[k * 3u];
            sum += 0.5 * fabs(((double)v[1].px - (double)v[0].px) * ((double)v[2].py - (double)v[0].py) - ((double)v[2].px - (double)v[0].px) * ((double)v[1].py - (double)v[0].py));
        }
        LNV_CHECK(fabs(sum - fabs(exact)) < 1.0);
    }

    lnv_arena_destroy(&arena2);
    lnv_arena_destroy(&arena);
}
#else
static void run_path_tessellation_properties(void)
{
    /* Direct internal tessellator property tests run in lnv_render2d_tests; amalgamation tests
     * exercise public Render2D APIs through paths_and_clip_path and layer_pool_reclaim. */
}
#endif

/* ---- 13. GPU paths (fill, stroke, polyline miter/bevel, R8 clip path, zero alloc) ------------ */

static void draw_paths_steady_scene(LnvCanvas *c)
{
    LnvPathVerb tri_v[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
    LnvVec2 tri_p[3] = {{64, 12}, {116, 112}, {12, 112}};
    LnvPathData tri = {tri_v, 4u, tri_p, 3u};
    LnvPathVerb wave_v[3] = {LNV_PATH_MOVE_TO, LNV_PATH_QUAD_TO, LNV_PATH_LINE_TO};
    LnvVec2 wave_p[4] = {{16, 80}, {64, 24}, {112, 80}, {112, 108}};
    LnvPathData wave = {wave_v, 3u, wave_p, 4u};
    LnvPaint blue = lnv_paint_solid(lnv_color8(40, 120, 240, 255));
    LnvPaint gold = lnv_paint_solid(lnv_color8(240, 200, 40, 255));
    LnvStroke st;

    memset(&st, 0, sizeof(st));
    st.width = 6.0f;
    st.cap = LNV_STROKE_CAP_ROUND;
    st.join = LNV_STROKE_JOIN_MITER;

    lnv_canvas_push_clip_path(c, &tri, LNV_FILL_NONZERO);
    lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &blue);
    lnv_canvas_stroke_path(c, &wave, &st, &gold);
    lnv_canvas_pop(c);
}

static void run_paths_and_clip_path(LnvGpuBackend backend)
{
    R2dFx f;
    LnvCanvas *c = NULL;
    LnvRender2DTarget t;
    LnvRender2DStats st_stats = lnv_render2d_stats_init();
    unsigned char px[R2D_SZ * R2D_PITCH];
    LnvPaint red = lnv_paint_solid(lnv_color8(240, 30, 30, 255));
    LnvPaint green = lnv_paint_solid(lnv_color8(30, 220, 60, 255));
    LnvPaint blue = lnv_paint_solid(lnv_color8(30, 60, 240, 255));
    LnvPaint white = lnv_paint_solid(lnv_color8(255, 255, 255, 255));

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0, 0, 0, 255);
    t.content_scale = 1.0f;

    /* 1. Fill path with hole (EVEN_ODD vs NONZERO) + linear gradient + diagonal AA fringe */
    {
        LnvPathVerb donut_v[10] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE
        };
        LnvVec2 donut_same[8] = {
            {8, 8}, {56, 8}, {56, 56}, {8, 56},
            {22, 22}, {42, 22}, {42, 42}, {22, 42}
        };
        LnvPathData donut = {donut_v, 10u, donut_same, 8u};
        LnvPathVerb dia_v[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 dia_p[4] = {{96, 68}, {122, 94}, {96, 120}, {70, 94}};
        LnvPathData diamond = {dia_v, 5u, dia_p, 4u};
        LnvGradientStop stops[2] = {{0.0f, lnv_color8(255, 0, 0, 255)}, {1.0f, lnv_color8(0, 0, 255, 255)}};
        LnvPaint grad;
        LnvMat3 shift_x = lnv_mat3_translate(64.0f, 0.0f);

        memset(&grad, 0, sizeof(grad));
        grad.kind = LNV_PAINT_LINEAR_GRADIENT;
        grad.p0 = lnv_vec2(70, 94);
        grad.p1 = lnv_vec2(122, 94);
        grad.stops = stops;
        grad.stop_count = 2u;

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        /* Top-left: same-winding donut under EVEN_ODD -> center (32, 32) is transparent hole */
        lnv_canvas_fill_path(c, &donut, LNV_FILL_EVEN_ODD, &red);
        /* Top-right: same-winding donut under NONZERO -> center (96, 32) is solid green */
        lnv_canvas_push_transform(c, &shift_x);
        lnv_canvas_fill_path(c, &donut, LNV_FILL_NONZERO, &green);
        lnv_canvas_pop(c);
        /* Bottom-right: gradient-filled diamond with diagonal AA edges */
        lnv_canvas_fill_path(c, &diamond, LNV_FILL_NONZERO, &grad);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        lnv_render2d_stats(f.r2d, &st_stats);
        LNV_CHECK(st_stats.path_triangles > 0u);
        if (r2d_readback(&f, px)) {
            CHECK_PX_TOL(px, 14, 14, 240, 30, 30, 255, 3);  /* EVEN_ODD ring */
            CHECK_PX_TOL(px, 32, 32, 0, 0, 0, 255, 2);      /* EVEN_ODD hole */
            CHECK_PX_TOL(px, 96, 32, 30, 220, 60, 255, 3);  /* NONZERO solid center */
            CHECK_PX_TOL(px, 96, 94, 128, 0, 128, 255, 8);  /* diamond gradient midpoint */
            /* Verify diagonal AA fringe produces intermediate coverage on the diamond boundary */
            {
                bool found_aa = false;
                uint32_t x;
                for (x = 70u; x < 96u; ++x) {
                    /* Upper-left diagonal edge passes near y = 94 - (x - 70) */
                    uint32_t y = 94u - (x - 70u);
                    unsigned char rch = px[y * R2D_PITCH + x * 4u + 0u];
                    unsigned char bch = px[y * R2D_PITCH + x * 4u + 2u];
                    unsigned char peak = rch > bch ? rch : bch;
                    if (peak > 10u && peak < 235u) found_aa = true;
                }
                LNV_CHECK(found_aa);
            }
        }
    }

    /* 2. Stroke path & stroke_polyline: MITER vs BEVEL corner + SQUARE vs BUTT cap */
    {
        LnvVec2 corner_pts[3] = {{20, 50}, {50, 20}, {80, 50}};
        LnvStroke st_miter, st_bevel;
        memset(&st_miter, 0, sizeof(st_miter));
        st_miter.width = 14.0f;
        st_miter.cap = LNV_STROKE_CAP_BUTT;
        st_miter.join = LNV_STROKE_JOIN_MITER;
        st_miter.miter_limit = 4.0f;
        st_bevel = st_miter;
        st_bevel.join = LNV_STROKE_JOIN_BEVEL;

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        /* Top: MITER polyline -> tip extends upward to y = 20 - 7*sqrt(2) ~= 10.1 */
        lnv_canvas_stroke_polyline(c, corner_pts, 3u, &st_miter, &red);
        /* Bottom (shifted +60 in y): BEVEL polyline -> corner flat at y = 80 - 7/sqrt(2) ~= 75.05 */
        {
            LnvMat3 dy = lnv_mat3_translate(0.0f, 60.0f);
            lnv_canvas_push_transform(c, &dy);
            lnv_canvas_stroke_polyline(c, corner_pts, 3u, &st_bevel, &blue);
            lnv_canvas_pop(c);
        }
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        if (r2d_readback(&f, px)) {
            CHECK_PX_TOL(px, 50, 13, 240, 30, 30, 255, 4);  /* inside MITER peak */
            CHECK_PX_TOL(px, 50, 73, 0, 0, 0, 255, 2);      /* above BEVEL flat cut */
            CHECK_PX_TOL(px, 50, 80, 30, 60, 240, 255, 4);  /* inside BEVEL body */
        }
    }

    /* 3. R8 path clip mask: single, nested R8 x R8, R8 x analytical SDF, MULTIPLY blend, unused cull */
    {
        LnvPathVerb dia_v[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 big_dia[4] = {{64, 8}, {120, 64}, {64, 120}, {8, 64}};
        LnvVec2 shifted_dia[4] = {{84, 8}, {128, 64}, {84, 120}, {28, 64}};
        LnvPathData p_outer = {dia_v, 5u, big_dia, 4u};
        LnvPathData p_inner = {dia_v, 5u, shifted_dia, 4u};

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &white);

        /* Unused path clip must be culled cleanly (0 R8 mask passes) */
        lnv_canvas_push_clip_path(c, &p_outer, LNV_FILL_NONZERO);
        lnv_canvas_pop(c);

        /* Nested R8 x R8 + inner analytical rounded-rect clip + overlapping MULTIPLY draws */
        lnv_canvas_push_clip_path(c, &p_outer, LNV_FILL_NONZERO);
        lnv_canvas_push_clip_path(c, &p_inner, LNV_FILL_NONZERO);
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(36, 20, 76, 88), lnv_corner_radii(18.0f));
        lnv_canvas_push_blend(c, LNV_CANVAS_BLEND_MULTIPLY);
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &red);
        lnv_canvas_fill_rect(c, lnv_rect(64, 0, 64, 128), &green); /* overlaps right half with MULTIPLY */
        lnv_canvas_pop(c); /* blend */
        lnv_canvas_pop(c); /* rounded clip */
        lnv_canvas_pop(c); /* inner path clip */
        lnv_canvas_pop(c); /* outer path clip */

        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        lnv_render2d_stats(f.r2d, &st_stats);
        LNV_CHECK_EQ_INT(st_stats.layers, 2u); /* 2 active R8 masks (unused one culled, SDF combined in-shader) */
        if (r2d_readback(&f, px)) {
            /* Inside intersection, left half (x=54, y=64): white * red = (240, 30, 30) */
            CHECK_PX_TOL(px, 54, 64, 240, 30, 30, 255, 4);
            /* Inside intersection, right half (x=76, y=64): white * red * green = (28, 26, 7) */
            CHECK_PX_TOL(px, 76, 64, 28, 26, 7, 255, 4);
            /* Outside inner path clip (x=20, y=64): still white */
            CHECK_PX_TOL(px, 20, 64, 255, 255, 255, 255, 2);
            /* Outside rounded corner of inner SDF clip (x=40, y=24): still white */
            CHECK_PX_TOL(px, 40, 24, 255, 255, 255, 255, 2);
        }
    }

    /* 4. Validation error checks (NULL, limit exceeded, bad rule, mismatched path, layer depth) */
    {
        LnvPathVerb bad_v[1] = {LNV_PATH_LINE_TO};
        LnvPathData bad_p = {bad_v, 1u, NULL, 0u};
        LnvPathData over_p = {bad_v, 1u, NULL, LNV_CANVAS_MAX_PATH_POINTS + 1u};
        LnvPathVerb ok_v[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 ok_pts[3] = {{10, 10}, {50, 10}, {30, 50}};
        LnvPathData ok_p = {ok_v, 4u, ok_pts, 3u};

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, NULL, LNV_FILL_NONZERO, &red);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, &over_p, LNV_FILL_NONZERO, &red);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_LIMIT_EXCEEDED);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, &bad_p, LNV_FILL_NONZERO, &red);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, &ok_p, 99u, &red);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        {
            uint32_t d;
            for (d = 0u; d < LNV_CANVAS_MAX_LAYER_DEPTH + 1u; ++d) {
                lnv_canvas_push_clip_path(c, &ok_p, LNV_FILL_NONZERO);
            }
        }
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }

    /* 5. Steady-state zero heap allocations across 8 frames with fill_path + stroke_path + R8 clip */
    {
        LnvAllocStats before, after;
        uint32_t frame;
        for (frame = 0u; frame < 4u; ++frame) {
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            draw_paths_steady_scene(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        }
        lnv_tracking_allocator_stats(&f.tracker, &before);
        for (frame = 0u; frame < 8u; ++frame) {
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            draw_paths_steady_scene(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        }
        lnv_tracking_allocator_stats(&f.tracker, &after);
        LNV_CHECK_EQ_INT(after.total_count, before.total_count);
    }

    r2d_fx_destroy(&f);
}

/* ---- 14. Offscreen layer pool idle eviction after 180 unused frames (PR #60 followup) -------- */

#ifndef LNV_R2D_LAYER_POOL_IDLE_FRAMES
#  define LNV_R2D_LAYER_POOL_IDLE_FRAMES 180u
#endif

static void run_layer_pool_reclaim(LnvGpuBackend backend)
{
    R2dFx f;
    LnvGpuTextureDesc btd;
    LnvGpuTexture big_rt;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvCanvasLayer ly;
    LnvPaint red = lnv_paint_solid(lnv_color8(220, 40, 40, 255));
    LnvAllocStats base_stats, peak_stats, after_stats;
    uint32_t frame;

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    memset(&btd, 0, sizeof(btd));
    btd.size = (uint32_t)sizeof(btd);
    btd.width = 512u;
    btd.height = 512u;
    btd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    btd.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    btd.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    btd.array_layers = 1u;
    btd.mip_levels = 1u;
    btd.sample_count = 1u;
    btd.debug_name = "test.r2d.big_rt";
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f.dev, &btd, NULL, &big_rt), LNV_OK);

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = big_rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0, 0, 0, 255);
    t.content_scale = 1.0f;

    /* Warm up an empty frame + small pool array slot so steady-state host structures are allocated. */
    memset(&ly, 0, sizeof(ly));
    ly.size = (uint32_t)sizeof(ly);
    ly.bounds = lnv_rect(0, 0, 512, 512);
    ly.opacity = 0.5f;
    ly.blend = LNV_CANVAS_BLEND_NORMAL;

    /* First cycle warms up uber pipelines & pool metadata array; then empty frames reclaim it to establish baseline. */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_push_layer(c, &ly);
    lnv_canvas_fill_rect(c, lnv_rect(10, 10, 400, 400), &red);
    lnv_canvas_pop(c);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);

    for (frame = 0u; frame < LNV_R2D_LAYER_POOL_IDLE_FRAMES + 1u; ++frame) {
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_INT(f.r2d->layer_pool_count, 0u);
#endif
    lnv_tracking_allocator_stats(&f.tracker, &base_stats);

    /* Draw 1 frame with a big 512x512 layer -> pool allocates a 512x512 GPU texture. */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_push_layer(c, &ly);
    lnv_canvas_fill_rect(c, lnv_rect(10, 10, 400, 400), &red);
    lnv_canvas_pop(c);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_INT(f.r2d->layer_pool_count, 1u);
#endif
    lnv_tracking_allocator_stats(&f.tracker, &peak_stats);
    /* Metal reuses LnvMetalTexture wrapper structs from an internal free list after the warm-up
     * destroy (RFC-0006 steady-state zero-alloc), so live_count stays equal on Metal while
     * layer_pool_count above still verifies the 0 -> 1 -> 1 -> 0 pool lifecycle. */
    if (backend != LNV_GPU_BACKEND_METAL) {
        LNV_CHECK(peak_stats.live_count > base_stats.live_count);
    } else {
        LNV_CHECK(peak_stats.live_count >= base_stats.live_count);
    }

    /* Run 179 empty frames: texture is still retained in pool (not yet idle for 180 frames). */
    for (frame = 0u; frame < LNV_R2D_LAYER_POOL_IDLE_FRAMES - 1u; ++frame) {
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }
#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_INT(f.r2d->layer_pool_count, 1u);
#endif

    /* Run 2 more empty frames (total 181 empty frames) + wait_idle: pooled texture destroyed & retired. */
    for (frame = 0u; frame < 2u; ++frame) {
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
    /* One extra begin/end flushes GPU retire queue after wait_idle completes the destroy frame. */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);

#if defined(LNV_TEST_RENDER2D_INTERNAL)
    LNV_CHECK_EQ_INT(f.r2d->layer_pool_count, 0u);
#endif
    lnv_tracking_allocator_stats(&f.tracker, &after_stats);
    LNV_CHECK_EQ_INT(after_stats.live_count, base_stats.live_count);
    LNV_CHECK_EQ_INT(after_stats.live_bytes, base_stats.live_bytes);

    lnv_gpu_texture_destroy(f.dev, big_rt);
    r2d_fx_destroy(&f);
}

/* ---- 15. Custom fragment shaders (T2-R2D-02 PR 3, RFC-0007 §7) ------------------------------- */

typedef struct R2dCustomUbuf {
    float tint[4];
    float params[4];
} R2dCustomUbuf;

static void run_custom_shaders(LnvGpuBackend backend)
{
    R2dFx f;
    LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS];
    LnvRender2DShaderDesc sd;
    LnvRender2DShader sh = {0};
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvGpuTexture tex0 = {0};
    LnvGpuTexture zero_tex = {0};
    unsigned char px[R2D_SZ * R2D_PITCH];
    unsigned char px_before[R2D_SZ * R2D_PITCH];
    R2dCustomUbuf u;

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    lnv_r2d_custom_shader_r2d_test_custom(frags, &sd);

    /* 1. Creation validation (small size, forward-compat larger size, oversized uniform, missing format) */
    {
        struct { LnvRender2DShaderDesc base; uint32_t future_field; } big_sd;
        LnvRender2DShader bad_sh = {0}, big_sh = {0};
        LnvRender2DShaderDesc small_sd = sd;
        LnvRender2DShaderDesc over_sd = sd;
        LnvRender2DShaderDesc wrong_fmt_sd = sd;
        LnvGpuShaderDesc dummy_frag = frags[0];

        small_sd.size = 4u;
        LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &small_sd, &bad_sh), LNV_ERR_INVALID_ARGUMENT);
        over_sd.uniform_size = LNV_CANVAS_MAX_CUSTOM_UNIFORM_SIZE + 1u;
        LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &over_sd, &bad_sh), LNV_ERR_INVALID_ARGUMENT);
        dummy_frag.format = 99u;
        wrong_fmt_sd.fragment = &dummy_frag;
        wrong_fmt_sd.fragment_count = 1u;
        LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &wrong_fmt_sd, &bad_sh), LNV_ERR_UNSUPPORTED);

        /* Reject stale custom shaders whose FrameParams or ClipTable binding size mismatches RFC-0022. */
        {
            LnvGpuCaps dcaps = lnv_gpu_caps_init();
            LnvGpuBindingDecl bad_binds[8];
            LnvGpuShaderDesc stale_frag;
            LnvRender2DShaderDesc stale_sd = sd;
            uint32_t k, match_idx = UINT32_MAX, found_idx = UINT32_MAX;
            LNV_REQUIRE(lnv_gpu_device_caps(f.dev, &dcaps) == LNV_OK);
            for (k = 0u; k < sd.fragment_count; ++k) {
                if (frags[k].format == dcaps.shader_format) { match_idx = k; break; }
            }
            LNV_REQUIRE(match_idx != UINT32_MAX);
            stale_frag = frags[match_idx];
            LNV_REQUIRE(stale_frag.binding_count <= 8u);
            for (k = 0u; k < stale_frag.binding_count; ++k) {
                bad_binds[k] = stale_frag.bindings[k];
                if (bad_binds[k].group == 0u && bad_binds[k].binding == 1u) found_idx = k;
            }
            LNV_REQUIRE(found_idx != UINT32_MAX);
            LNV_CHECK_EQ_INT((int)bad_binds[found_idx].min_size, 16320);
            stale_frag.bindings = bad_binds;
            stale_sd.fragment = &stale_frag;
            stale_sd.fragment_count = 1u;
            bad_binds[found_idx].min_size = 15360u;
            LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &stale_sd, &bad_sh), LNV_ERR_INVALID_ARGUMENT);
            bad_binds[found_idx].min_size = 20480u;
            LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &stale_sd, &bad_sh), LNV_ERR_INVALID_ARGUMENT);
            bad_binds[found_idx].min_size = 16320u;
            for (k = 0u; k < stale_frag.binding_count; ++k) {
                if (bad_binds[k].group == 0u && bad_binds[k].binding == 0u) {
                    bad_binds[k].min_size = 16u;
                    LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &stale_sd, &bad_sh), LNV_ERR_INVALID_ARGUMENT);
                    bad_binds[k].min_size = 32u;
                }
            }
        }

        memset(&big_sd, 0, sizeof(big_sd));
        big_sd.base = sd;
        big_sd.base.size = (uint32_t)sizeof(big_sd);
        LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &big_sd.base, &big_sh), LNV_OK);
        LNV_CHECK(big_sh.id != 0u);
        lnv_render2d_shader_destroy(f.r2d, big_sh);
    }

    LNV_CHECK_EQ_INT(lnv_render2d_shader_create(f.r2d, &sd, &sh), LNV_OK);
    LNV_CHECK(sh.id != 0u);

    /* Create a 4x4 solid cyan test texture for lnv_tex0 sampling. */
    {
        unsigned char cyan[4 * 4 * 4];
        LnvGpuTextureDesc td;
        LnvGpuTextureData tdata;
        uint32_t k;
        for (k = 0u; k < 16u; ++k) {
            cyan[k * 4u + 0u] = 20u;
            cyan[k * 4u + 1u] = 220u;
            cyan[k * 4u + 2u] = 200u;
            cyan[k * 4u + 3u] = 255u;
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 4u;
        td.height = 4u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.array_layers = 1u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.debug_name = "test.r2d.custom_tex0";
        tdata.data = cyan;
        tdata.row_pitch = 16u;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f.dev, &td, &tdata, &tex0), LNV_OK);
    }

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0, 0, 0, 255);
    t.content_scale = 1.0f;
    t.time_ns = 1500000000LL; /* 1.5 s */

    /* 2. Draw custom shader: left half samples tex0, right half procedural inside R8 path clip + rounded clip */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    {
        LnvPathVerb dia_v[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
        LnvVec2 dia_p[4] = {{96, 16}, {122, 64}, {96, 112}, {70, 64}};
        LnvPathData dia = {dia_v, 5u, dia_p, 4u};

        /* Left half: tex_mix = 1.0 -> pure cyan tex0 inside rounded clip */
        memset(&u, 0, sizeof(u));
        u.tint[0] = 1.0f; u.tint[3] = 1.0f;
        u.params[0] = 1.0f; /* tex_mix */
        u.params[1] = 1.0f; /* wave_amp */
        u.params[2] = 1.0f; /* aspect_scale */
        u.params[3] = 1.0f; /* alpha_mul */
        lnv_canvas_push_clip_rounded_rect(c, lnv_rect(8, 8, 52, 112), lnv_corner_radii(14.0f));
        lnv_canvas_draw_custom(c, lnv_rect(8, 8, 52, 112), sh, &u, tex0, zero_tex);
        lnv_canvas_pop(c);

        /* Right half: procedural orange/ring clipped to diamond R8 mask */
        u.tint[0] = 0.9f; u.tint[1] = 0.25f; u.tint[2] = 0.1f; u.tint[3] = 1.0f;
        u.params[0] = 0.0f; /* procedural only */
        u.params[1] = 2.0f;
        u.params[2] = 1.8f;
        u.params[3] = 1.0f;
        lnv_canvas_push_clip_path(c, &dia, LNV_FILL_NONZERO);
        lnv_canvas_draw_custom(c, lnv_rect(64, 8, 60, 112), sh, &u, zero_tex, zero_tex);
        lnv_canvas_pop(c);
    }
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    LNV_REQUIRE(r2d_readback(&f, px_before));
    CHECK_PX_TOL(px_before, 34, 64, 20, 220, 200, 255, 3); /* tex0 cyan */
    CHECK_PX_TOL(px_before, 9, 9, 0, 0, 0, 255, 2);        /* outside rounded clip corner */
    CHECK_PX_TOL(px_before, 72, 18, 0, 0, 0, 255, 2);      /* outside R8 diamond clip */
    LNV_CHECK(px_before[64 * R2D_PITCH + 96 * 4 + 0] > 80u); /* procedural center lit */

    /* 3. Recording validation: NULL uniforms when uniform_size > 0, stale handle */
    {
        LnvRender2DShader stale = {0x12345678u};
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_custom(c, lnv_rect(0, 0, 32, 32), sh, NULL, zero_tex, zero_tex);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_custom(c, lnv_rect(0, 0, 32, 32), stale, &u, zero_tex, zero_tex);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }

    /* 4. Steady-state zero heap allocations across 8 frames with custom shader */
    {
        LnvAllocStats before, after;
        uint32_t frame;
        for (frame = 0u; frame < 4u; ++frame) {
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_custom(c, lnv_rect(8, 8, 52, 112), sh, &u, tex0, zero_tex);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        }
        lnv_tracking_allocator_stats(&f.tracker, &before);
        for (frame = 0u; frame < 8u; ++frame) {
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_custom(c, lnv_rect(8, 8, 52, 112), sh, &u, tex0, zero_tex);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        }
        lnv_tracking_allocator_stats(&f.tracker, &after);
        LNV_CHECK_EQ_INT(after.total_count, before.total_count);
    }

    /* 5. Device loss + recovery preserves custom shader & pipeline automatically */
    LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(f.dev), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_OK);
    /* Re-upload tex0 content after recovery (RFC-0001: owner re-uploads texture contents). */
    {
        unsigned char cyan[4 * 4 * 4];
        LnvGpuTextureRegion reg;
        uint32_t k;
        for (k = 0u; k < 16u; ++k) {
            cyan[k * 4u + 0u] = 20u; cyan[k * 4u + 1u] = 220u; cyan[k * 4u + 2u] = 200u; cyan[k * 4u + 3u] = 255u;
        }
        memset(&reg, 0, sizeof(reg));
        reg.width = 4u; reg.height = 4u;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_texture_update(f.dev, tex0, &reg, cyan, 16u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        {
            LnvPathVerb dia_v[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 dia_p[4] = {{96, 16}, {122, 64}, {96, 112}, {70, 64}};
            LnvPathData dia = {dia_v, 5u, dia_p, 4u};
            memset(&u, 0, sizeof(u));
            u.tint[0] = 1.0f; u.tint[3] = 1.0f;
            u.params[0] = 1.0f; u.params[1] = 1.0f; u.params[2] = 1.0f; u.params[3] = 1.0f;
            lnv_canvas_push_clip_rounded_rect(c, lnv_rect(8, 8, 52, 112), lnv_corner_radii(14.0f));
            lnv_canvas_draw_custom(c, lnv_rect(8, 8, 52, 112), sh, &u, tex0, zero_tex);
            lnv_canvas_pop(c);
            u.tint[0] = 0.9f; u.tint[1] = 0.25f; u.tint[2] = 0.1f; u.tint[3] = 1.0f;
            u.params[0] = 0.0f; u.params[1] = 2.0f; u.params[2] = 1.8f; u.params[3] = 1.0f;
            lnv_canvas_push_clip_path(c, &dia, LNV_FILL_NONZERO);
            lnv_canvas_draw_custom(c, lnv_rect(64, 8, 60, 112), sh, &u, zero_tex, zero_tex);
            lnv_canvas_pop(c);
        }
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK_EQ_INT(memcmp(px, px_before, sizeof(px)), 0);
    }

    /* 6. Reject lnv_render2d_shader_destroy while a canvas is open: log error, keep shader alive. */
    {
        int warn_before = f.log.warnings;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_render2d_shader_destroy(f.r2d, sh);
        LNV_CHECK_EQ_INT(f.log.warnings, warn_before + 1);
        LNV_CHECK(strstr(f.log.last, "lnv_render2d_shader_destroy") != NULL);
        f.log.warnings = warn_before;
        /* Shader must still be valid for the remainder of the open canvas. */
        memset(&u, 0, sizeof(u));
        u.tint[0] = 1.0f; u.tint[3] = 1.0f;
        u.params[0] = 1.0f; u.params[1] = 1.0f; u.params[2] = 1.0f; u.params[3] = 1.0f;
        lnv_canvas_draw_custom(c, lnv_rect(8, 8, 52, 112), sh, &u, tex0, zero_tex);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        CHECK_PX_TOL(px, 34, 64, 20, 220, 200, 255, 3);
    }

    lnv_render2d_shader_destroy(f.r2d, sh);
    /* After destroy outside canvas, handle must be stale. */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_custom(c, lnv_rect(0, 0, 16, 16), sh, &u, zero_tex, zero_tex);
    LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    lnv_gpu_texture_destroy(f.dev, tex0);
    r2d_fx_destroy(&f);
}

/* ---- 16. T2-R2D-02 PR 4 followups (KI-043..KI-046) ------------------------------------------- */

static bool r2d_readback_tex(LnvGpuDevice *dev, LnvGpuTexture tex, uint32_t w, uint32_t h,
                             uint32_t pitch, unsigned char *out_rgba)
{
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LnvResult r;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    if (lnv_gpu_buffer_create(dev, &bd, NULL, &rb) != LNV_OK) return false;

    r = lnv_gpu_begin_frame(dev, NULL);
    if (r == LNV_OK) r = lnv_gpu_acquire_command_buffer(dev, &cmd);
    if (r == LNV_OK) {
        memset(&reg, 0, sizeof(reg));
        reg.width = w;
        reg.height = h;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, pitch);
        r = lnv_gpu_submit(dev, cmd);
    }
    if (r == LNV_OK) r = lnv_gpu_end_frame(dev);
    if (r == LNV_OK) r = lnv_gpu_wait_idle(dev);
    if (r == LNV_OK) r = lnv_gpu_buffer_read(dev, rb, 0u, out_rgba, (uint64_t)pitch * (uint64_t)h);
    lnv_gpu_buffer_destroy(dev, rb);
    return r == LNV_OK;
}

static void run_path_followups(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvPaint red = lnv_paint_solid(lnv_color8(240, 40, 40, 255));
    LnvPaint blue = lnv_paint_solid(lnv_color8(40, 120, 240, 255));
    unsigned char px[R2D_SZ * R2D_PITCH];

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, false)) return;

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = lnv_color8(0, 0, 0, 255);
    t.content_scale = 1.0f;

    /* 1. KI-043: 65535-point convex polygon and 65535-point sawtooth concave polygon (fill & clip). */
    {
        const uint32_t n = 65535u;
        LnvPathVerb *verbs = (LnvPathVerb *)malloc((size_t)(n + 1u) * sizeof(LnvPathVerb));
        LnvVec2 *pts = (LnvVec2 *)malloc((size_t)n * sizeof(LnvVec2));
        uint32_t i;
        LnvPathData p;
        LNV_REQUIRE(verbs != NULL && pts != NULL);

        verbs[0] = LNV_PATH_MOVE_TO;
        for (i = 1u; i < n; ++i) verbs[i] = LNV_PATH_LINE_TO;
        verbs[n] = LNV_PATH_CLOSE;
        p.verbs = verbs;
        p.verb_count = n + 1u;
        p.points = pts;
        p.point_count = n;

        /* 1a. 65535-point convex circle (radius 48 around (64,64)) */
        for (i = 0u; i < n; ++i) {
            double ang = (2.0 * 3.14159265358979323846 * (double)i) / (double)n;
            pts[i].x = (float)(64.0 + 48.0 * cos(ang));
            pts[i].y = (float)(64.0 + 48.0 * sin(ang));
        }
        /* Fill */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, &p, LNV_FILL_NONZERO, &red);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        CHECK_PX_TOL(px, 64, 64, 240, 40, 40, 255, 2);
        CHECK_PX_TOL(px, 4, 4, 0, 0, 0, 255, 2);
        /* Clip */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_push_clip_path(c, &p, LNV_FILL_NONZERO);
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &blue);
        lnv_canvas_pop(c);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        CHECK_PX_TOL(px, 64, 64, 40, 120, 240, 255, 2);
        CHECK_PX_TOL(px, 4, 4, 0, 0, 0, 255, 2);

        /* 1b. 65535-point radial sawtooth concave polygon (alternating R=52 / R=30 around (64,64)) */
        for (i = 0u; i < n; ++i) {
            double ang = (2.0 * 3.14159265358979323846 * (double)i) / (double)n;
            double rad = ((i & 1u) == 0u) ? 52.0 : 30.0;
            pts[i].x = (float)(64.0 + rad * cos(ang));
            pts[i].y = (float)(64.0 + rad * sin(ang));
        }
        /* Fill */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, &p, LNV_FILL_NONZERO, &red);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        CHECK_PX_TOL(px, 64, 64, 240, 40, 40, 255, 2);
        CHECK_PX_TOL(px, 4, 4, 0, 0, 0, 255, 2);
        /* Clip */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_push_clip_path(c, &p, LNV_FILL_NONZERO);
        lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &blue);
        lnv_canvas_pop(c);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        CHECK_PX_TOL(px, 64, 64, 40, 120, 240, 255, 2);
        CHECK_PX_TOL(px, 4, 4, 0, 0, 0, 255, 2);

        /* 1c. 65535-point horizontal sawtooth waveform (top edge alternates y=24 / y=68, flat bottom y=104)
         *     Exercises high-aspect axis-spanning teeth that previously degraded Morton z-order hashing. */
        {
            const uint32_t top_n = n - 2u;
            for (i = 0u; i < top_n; ++i) {
                pts[i].x = (float)(8.0 + 112.0 * (double)i / (double)(top_n - 1u));
                pts[i].y = ((i & 1u) == 0u) ? 24.0f : 68.0f;
            }
            pts[top_n].x = 120.0f;
            pts[top_n].y = 104.0f;
            pts[top_n + 1u].x = 8.0f;
            pts[top_n + 1u].y = 104.0f;
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_fill_path(c, &p, LNV_FILL_NONZERO, &red);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback(&f, px));
            CHECK_PX_TOL(px, 64, 88, 240, 40, 40, 255, 2);
            CHECK_PX_TOL(px, 64, 12, 0, 0, 0, 255, 2);
            CHECK_PX_TOL(px, 64, 118, 0, 0, 0, 255, 2);
        }

        free(pts);
        free(verbs);
    }

    /* 2. KI-044: Overlapping same-winding subpaths (0,0)-(100,100) and (50,50)-(150,150) under
     *    NONZERO cover the entire union (17500 px) regardless of B's starting vertex. */
    {
        const uint32_t w = 256u, h = 200u, pitch = 256u * 4u;
        LnvGpuTextureDesc td;
        LnvGpuTexture rt2 = {0};
        LnvRender2DTarget t2;
        unsigned char *buf = (unsigned char *)malloc((size_t)pitch * (size_t)h);
        LnvVec2 b_corners[4] = {{50, 50}, {150, 50}, {150, 150}, {50, 150}};
        uint32_t rot;
        LNV_REQUIRE(buf != NULL);

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = w;
        td.height = h;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.array_layers = 1u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f.dev, &td, NULL, &rt2), LNV_OK);

        memset(&t2, 0, sizeof(t2));
        t2.size = (uint32_t)sizeof(t2);
        t2.texture = rt2;
        t2.load = LNV_GPU_LOAD_CLEAR;
        t2.clear_color = lnv_color8(0, 0, 0, 255);
        t2.content_scale = 1.0f;

        for (rot = 0u; rot < 4u; ++rot) {
            LnvPathVerb v[10] = {
                LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
                LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            };
            LnvVec2 pts[8];
            LnvPathData pd = {v, 10u, pts, 8u};
            uint32_t x, y, covered = 0u;
            pts[0] = lnv_vec2(0, 0);
            pts[1] = lnv_vec2(100, 0);
            pts[2] = lnv_vec2(100, 100);
            pts[3] = lnv_vec2(0, 100);
            pts[4] = b_corners[(rot + 0u) & 3u];
            pts[5] = b_corners[(rot + 1u) & 3u];
            pts[6] = b_corners[(rot + 2u) & 3u];
            pts[7] = b_corners[(rot + 3u) & 3u];

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t2, &c), LNV_OK);
            lnv_canvas_fill_path(c, &pd, LNV_FILL_NONZERO, &red);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback_tex(f.dev, rt2, w, h, pitch, buf));

            LNV_CHECK(buf[25u * pitch + 25u * 4u + 0u] > 230u);   /* A only */
            LNV_CHECK(buf[75u * pitch + 75u * 4u + 0u] > 230u);   /* A & B */
            LNV_CHECK(buf[125u * pitch + 125u * 4u + 0u] > 230u); /* B only */
            LNV_CHECK(buf[25u * pitch + 125u * 4u + 0u] < 5u);    /* outside */
            LNV_CHECK(buf[125u * pitch + 25u * 4u + 0u] < 5u);    /* outside */

            for (y = 0u; y < h; ++y) {
                for (x = 0u; x < w; ++x) {
                    if (buf[y * pitch + x * 4u + 0u] > 128u) covered++;
                }
            }
            LNV_CHECK_EQ_INT(covered, 17500u);
        }

        lnv_gpu_texture_destroy(f.dev, rt2);
        free(buf);
    }

    /* 3. KI-045: Centered 0.5-px AA fringe matches fill_rect and push_clip_rect pixel-for-pixel
     *    (max diff <= 1/255) at both 1.0x and 1.5x content scales. */
    {
        const float scales[2] = {1.0f, 1.5f};
        const uint32_t dims[2] = {128u, 192u}; /* 192*4=768, multiple of 256 */
        uint32_t si;
        for (si = 0u; si < 2u; ++si) {
            uint32_t sz = dims[si];
            uint32_t pitch = sz * 4u;
            LnvGpuTextureDesc td;
            LnvGpuTexture rt_s = {0};
            LnvRender2DTarget ts;
            unsigned char *b_ref = (unsigned char *)malloc((size_t)pitch * (size_t)sz);
            unsigned char *b_got = (unsigned char *)malloc((size_t)pitch * (size_t)sz);
            LnvRect rect = lnv_rect(10.0f, 10.0f, 40.0f, 40.0f);
            LnvPathVerb rv[5] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 rp[4] = {{10, 10}, {50, 10}, {50, 50}, {10, 50}};
            LnvPathData rpath = {rv, 5u, rp, 4u};
            uint32_t k, max_diff = 0u;
            LNV_REQUIRE(b_ref != NULL && b_got != NULL);

            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.width = sz;
            td.height = sz;
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
            td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
            td.array_layers = 1u;
            td.mip_levels = 1u;
            td.sample_count = 1u;
            LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f.dev, &td, NULL, &rt_s), LNV_OK);

            memset(&ts, 0, sizeof(ts));
            ts.size = (uint32_t)sizeof(ts);
            ts.texture = rt_s;
            ts.load = LNV_GPU_LOAD_CLEAR;
            ts.clear_color = lnv_color8(0, 0, 0, 255);
            ts.content_scale = scales[si];

            /* 3a. fill_rect vs fill_path */
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &ts, &c), LNV_OK);
            lnv_canvas_fill_rect(c, rect, &red);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback_tex(f.dev, rt_s, sz, sz, pitch, b_ref));

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &ts, &c), LNV_OK);
            lnv_canvas_fill_path(c, &rpath, LNV_FILL_NONZERO, &red);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback_tex(f.dev, rt_s, sz, sz, pitch, b_got));

            max_diff = 0u;
            for (k = 0u; k < pitch * sz; ++k) {
                uint32_t d = b_ref[k] > b_got[k] ? (uint32_t)(b_ref[k] - b_got[k]) : (uint32_t)(b_got[k] - b_ref[k]);
                if (d > max_diff) max_diff = d;
            }
            LNV_CHECK(max_diff <= 1u);

            /* 3b. push_clip_rect (scissor) vs push_clip_path */
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &ts, &c), LNV_OK);
            lnv_canvas_push_clip_rect(c, rect);
            lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &blue);
            lnv_canvas_pop(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback_tex(f.dev, rt_s, sz, sz, pitch, b_ref));

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &ts, &c), LNV_OK);
            lnv_canvas_push_clip_path(c, &rpath, LNV_FILL_NONZERO);
            lnv_canvas_fill_rect(c, lnv_rect(0, 0, 128, 128), &blue);
            lnv_canvas_pop(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback_tex(f.dev, rt_s, sz, sz, pitch, b_got));

            max_diff = 0u;
            for (k = 0u; k < pitch * sz; ++k) {
                uint32_t d = b_ref[k] > b_got[k] ? (uint32_t)(b_ref[k] - b_got[k]) : (uint32_t)(b_got[k] - b_ref[k]);
                if (d > max_diff) max_diff = d;
            }
            LNV_CHECK(max_diff <= 1u);

            lnv_gpu_texture_destroy(f.dev, rt_s);
            free(b_ref);
            free(b_got);
        }
    }

    /* 4. KI-046: Coordinate exceeding 1e7 in second subpath drops entire path and records LIMIT_EXCEEDED. */
    {
        LnvPathVerb v[10] = {
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
            LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE,
        };
        LnvVec2 pts[8] = {
            {10, 10}, {50, 10}, {50, 50}, {10, 50},
            {60, 10}, {2e7f, 10}, {60, 50}, {20, 50},
        };
        LnvPathData bad_coord = {v, 10u, pts, 8u};
        LnvStroke st = {2.0f, LNV_STROKE_CENTER, LNV_STROKE_CAP_BUTT, LNV_STROKE_JOIN_MITER, 4.0f};

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_fill_path(c, &bad_coord, LNV_FILL_NONZERO, &red);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_LIMIT_EXCEEDED);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_stroke_path(c, &bad_coord, &st, &red);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_LIMIT_EXCEEDED);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_push_clip_path(c, &bad_coord, LNV_FILL_NONZERO);
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_LIMIT_EXCEEDED);
        lnv_canvas_pop(c);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }

    r2d_fx_destroy(&f);
}

#if defined(LNV_HAS_TEXT)
static uint32_t r2d_count_nonbg_px(const unsigned char *px, LnvColor8 bg)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < R2D_SZ * R2D_SZ; ++i) {
        const unsigned char *p = px + (size_t)i * 4u;
        if (abs((int)p[0] - (int)bg.r) > 2 || abs((int)p[1] - (int)bg.g) > 2 ||
            abs((int)p[2] - (int)bg.b) > 2) {
            n++;
        }
    }
    return n;
}

static LnvTextLayout *r2d_make_layout(LnvTextEngine *eng, LnvFontCollection *col, const char *family,
                                      const char *text, float size, LnvColor8 col8,
                                      LnvTextDecorationLine dec_line, LnvTextDecorationStyle dec_style)
{
    LnvTextStyle st;
    LnvTextLayoutDesc ld;
    LnvTextLayout *ly = NULL;
    memset(&st, 0, sizeof(st));
    st.font.family = family;
    st.font.weight = 400u;
    st.size = size;
    st.color = col8;
    st.decoration = dec_line;
    st.decoration_style = dec_style;
    memset(&ld, 0, sizeof(ld));
    ld.size = (uint32_t)sizeof(ld);
    ld.fonts = col;
    ld.text = text;
    ld.text_len = strlen(text);
    ld.styles = &st;
    ld.style_count = 1u;
    LNV_CHECK_EQ_INT(lnv_text_layout_create(eng, &ld, &ly), LNV_OK);
    return ly;
}

static void run_glyphs(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DDesc rdesc;
    LnvTextEngine *eng1 = NULL, *eng2 = NULL;
    LnvFontCollection *col1 = NULL, *col2 = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource fsrc;
    size_t ttf_sz = 0u;
    uint8_t *ttf = lnv_build_synth_multiscript_ttf("R2dGlyphFont", &ttf_sz);
    unsigned char px[R2D_SZ * R2D_SZ * 4u];
    unsigned char ref_px[R2D_SZ * R2D_SZ * 4u];
    LnvColor8 white = lnv_color8(255, 255, 255, 255);
    LnvColor8 ink = lnv_color8(18, 24, 34, 255);
    LnvColor8 red = lnv_color8(210, 30, 30, 255);
    LnvColor8 blue = lnv_color8(24, 90, 210, 255);
    LnvCanvas *c = NULL;
    LnvRender2DTarget t;
    LnvRender2DStats stats = lnv_render2d_stats_init();

    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);

    /* Use a small 2-page 256x256 A8 atlas so LRU eviction is exercised deterministically. */
    memset(&rdesc, 0, sizeof(rdesc));
    rdesc.size = (uint32_t)sizeof(rdesc);
    rdesc.atlas_page_size = 256u;
    rdesc.atlas_layers = 2u;
    rdesc.atlas_max_arrays = 1u;

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rdesc, true)) {
        free(ttf);
        return;
    }

    LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng2) == LNV_OK);

    memset(&fsrc, 0, sizeof(fsrc));
    fsrc.data = ttf;
    fsrc.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col1) == LNV_OK);
    LNV_REQUIRE(lnv_font_collection_create(eng2, &fcd, &col2) == LNV_OK);

    t = r2d_target(&f, white, 1.0f);

    /* 1. Validation & cross-context mismatch (must record INVALID_ARGUMENT and draw nothing). */
    {
        LnvContext *other_ctx = NULL;
        LnvTextEngine *other_eng = NULL;
        LnvFontCollection *other_col = NULL;
        LnvTextLayout *other_ly = NULL;
        LnvGlyphRun other_run;

        /* Establish clean white background first so rejected passes leave it untouched. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        LNV_REQUIRE(lnv_context_create(NULL, &other_ctx) == LNV_OK);
        LNV_REQUIRE(lnv_text_engine_create(other_ctx, NULL, &other_eng) == LNV_OK);
        LNV_REQUIRE(lnv_font_collection_create(other_eng, &fcd, &other_col) == LNV_OK);
        other_ly = r2d_make_layout(other_eng, other_col, "R2dGlyphFont", "ABC", 24.0f, ink, 0u, 0u);
        LNV_REQUIRE(lnv_text_layout_run(other_ly, 0u, &other_run));

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, NULL, lnv_vec2(4.0f, 4.0f));
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, other_ly, lnv_vec2(4.0f, 4.0f));
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_glyph_run(c, other_eng, &other_run, lnv_vec2(4.0f, 4.0f));
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_glyph_run(c, eng1, &other_run, lnv_vec2(NAN, 0.0f));
        LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK_EQ_INT(r2d_count_nonbg_px(px, white), 0u);

        lnv_text_layout_destroy(other_ly);
        lnv_font_collection_release(other_col);
        lnv_text_engine_destroy(other_eng);
        lnv_context_destroy(other_ctx);
    }

    /* 2. Cold vs warm cache stats, duplicate draw counting, and multi-engine face_id sharing. */
    {
        LnvTextLayout *ly1 = r2d_make_layout(eng1, col1, "R2dGlyphFont", "ABCD", 20.0f, ink, 0u, 0u);
        LnvTextLayout *ly2 = r2d_make_layout(eng2, col2, "R2dGlyphFont", "ABCD", 20.0f, blue, 0u, 0u);
        LnvGlyphRun r1, r2;
        LNV_REQUIRE(lnv_text_layout_run(ly1, 0u, &r1));
        LNV_REQUIRE(lnv_text_layout_run(ly2, 0u, &r2));
        LNV_CHECK(lnv_font_face_id(r1.face) != lnv_font_face_id(r2.face));

        /* Frame 1 (cold): 4 misses for eng1 + 4 misses for eng2 (distinct face_ids -> no collision). */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly1, lnv_vec2(8.0f, 8.0f));
        lnv_canvas_draw_text_layout(c, ly2, lnv_vec2(8.0f, 40.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 8u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_nonbg_px(px, white) > 120u);

        /* Frame 2 (warm): drawing ly1 twice counts 8 hits, 0 misses (RFC-0007 §9). */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly1, lnv_vec2(8.0f, 8.0f));
        lnv_canvas_draw_text_layout(c, ly1, lnv_vec2(8.0f, 72.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 8u);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);

        /* Subpixel 1/4-px shift (+0.25) and hinting threshold (scale 1.5 -> NONE) are distinct keys. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly1, lnv_vec2(8.25f, 8.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 4u);

        {
            LnvRender2DTarget t15 = r2d_target(&f, white, 1.5f);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t15, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly1, lnv_vec2(4.0f, 4.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 4u);
        }

        lnv_text_layout_destroy(ly2);
        lnv_text_layout_destroy(ly1);
    }

    /* 3. >96 physical px path rendering, triangulation cache reuse, rotated text & zero steady-state alloc. */
    {
        LnvTextLayout *ly_big = r2d_make_layout(eng1, col1, "R2dGlyphFont", "AB", 104.0f, ink, 0u, 0u);
        LnvTextLayout *ly_small = r2d_make_layout(eng1, col1, "R2dGlyphFont", "XY", 20.0f, red, 0u, 0u);
        LnvAllocStats a0, a1;
        uint32_t big_ink = 0u;

        /* Warm up both bitmap cache and large-glyph triangulation cache. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_big, lnv_vec2(4.0f, 4.0f));
        lnv_canvas_draw_text_layout(c, ly_small, lnv_vec2(4.0f, 96.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 2u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 2u);
        LNV_CHECK(stats.path_triangles > 8u);
        LNV_REQUIRE(r2d_readback(&f, px));
        big_ink = r2d_count_nonbg_px(px, white);
        LNV_CHECK(big_ink > 500u);

        /* Warm frame 2: steady-state zero heap allocations across bitmap + cached 104 px outline paths. */
        lnv_tracking_allocator_stats(&f.tracker, &a0);
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_big, lnv_vec2(4.0f, 4.0f));
        lnv_canvas_draw_text_layout(c, ly_small, lnv_vec2(4.0f, 96.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_tracking_allocator_stats(&f.tracker, &a1);
        LNV_CHECK_EQ_INT(a1.total_count, a0.total_count);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 2u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 2u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);

        /* Rotated bitmap + rotated >96 px outline path. */
        {
            LnvMat3 xf = lnv_mat3_mul(lnv_mat3_translate(32.0f, 20.0f), lnv_mat3_rotate(0.25f));
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_push_transform(c, &xf);
            lnv_canvas_draw_text_layout(c, ly_small, lnv_vec2(0.0f, 0.0f));
            lnv_canvas_draw_text_layout(c, ly_big, lnv_vec2(0.0f, 16.0f));
            lnv_canvas_pop(c);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(r2d_count_nonbg_px(px, white) > 300u);
        }

        lnv_text_layout_destroy(ly_small);
        lnv_text_layout_destroy(ly_big);
    }

    /* 4. Decorations: SOLID, THICK, and DOTTED (verify DOTTED alternates ink and background). */
    {
        LnvTextLayout *ly_sol = r2d_make_layout(eng1, col1, "R2dGlyphFont", "ABCDE", 18.0f, ink,
                                                LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_SOLID);
        LnvTextLayout *ly_thk = r2d_make_layout(eng1, col1, "R2dGlyphFont", "ABCDE", 18.0f, ink,
                                                LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_THICK);
        LnvTextLayout *ly_dot = r2d_make_layout(eng1, col1, "R2dGlyphFont", "     ", 32.0f, red,
                                                LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOTTED);
        uint32_t transitions = 0u, x, y;
        LnvTextDecorationRect dec;

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_sol, lnv_vec2(6.0f, 6.0f));
        lnv_canvas_draw_text_layout(c, ly_thk, lnv_vec2(6.0f, 36.0f));
        lnv_canvas_draw_text_layout(c, ly_dot, lnv_vec2(6.0f, 70.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_REQUIRE(lnv_text_layout_decoration_count(ly_dot) == 1u);
        LNV_REQUIRE(lnv_text_layout_decoration(ly_dot, 0u, &dec));
        y = (uint32_t)(70.0f + dec.rect.y + dec.rect.h * 0.5f);
        if (y < R2D_SZ) {
            bool prev_ink = false;
            for (x = 6u; x < 110u && x < R2D_SZ; ++x) {
                const unsigned char *p = px + ((size_t)y * R2D_SZ + x) * 4u;
                bool cur_ink = (p[1] < 200u); /* red dot has low green on white bg */
                if (x > 6u && cur_ink != prev_ink) transitions++;
                prev_ink = cur_ink;
            }
        }
        LNV_CHECK(transitions >= 6u);

        lnv_text_layout_destroy(ly_dot);
        lnv_text_layout_destroy(ly_thk);
        lnv_text_layout_destroy(ly_sol);
    }

    /* 5. Small-atlas A8 per-page LRU eviction stress test + pixel-exact verification after re-rasterization. */
    {
        LnvTextLayout *ly_ref = r2d_make_layout(eng1, col1, "R2dGlyphFont", "M", 48.0f, ink, 0u, 0u);
        uint32_t batch;
        char chunk[13];

        /* Draw reference glyph "M" and capture reference pixels. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_ref, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, ref_px));
        LNV_CHECK(r2d_count_nonbg_px(ref_px, white) > 200u);

        /* Advance frames and flood the 2-layer A8 atlas (256x256, soft quota = 1) with 60 distinct
         * 84px glyphs so the page holding "M" is evicted (soft quota may temporarily spill to layer 1
         * within a frame when layer 0 is already pinned, and LRU evicts across frames). */
        for (batch = 0u; batch < 10u; ++batch) {
            uint32_t k;
            LnvTextLayout *ly_flood;
            for (k = 0u; k < 6u; ++k) {
                chunk[k] = (char)('!' + (batch * 6u + k) % 90u);
                if (chunk[k] == 'M') chunk[k] = '~';
            }
            chunk[6] = '\0';
            ly_flood = r2d_make_layout(eng1, col1, "R2dGlyphFont", chunk, 84.0f, ink, 0u, 0u);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_flood, lnv_vec2(0.0f, 0.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
            lnv_text_layout_destroy(ly_flood);
        }

        /* Redraw "M": must miss (evicted) and reproduce ref_px identically within the 2-layer atlas. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_ref, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_CHECK(stats.atlas_layers_used[0] <= 2u);
        LNV_REQUIRE(r2d_readback(&f, px));
        {
            uint32_t pi, max_diff = 0u;
            for (pi = 0u; pi < sizeof(px); ++pi) {
                uint32_t d = (uint32_t)abs((int)px[pi] - (int)ref_px[pi]);
                if (d > max_diff) max_diff = d;
            }
            LNV_CHECK(max_diff <= 1u);
        }

        /* 6. Device-loss recovery: simulate loss + recover clears glyph cache & A8 pages; next draw re-rasterizes cleanly. */
        LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(f.dev), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_ref, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_REQUIRE(r2d_readback(&f, px));
        {
            uint32_t pi, max_diff = 0u;
            for (pi = 0u; pi < sizeof(px); ++pi) {
                uint32_t d = (uint32_t)abs((int)px[pi] - (int)ref_px[pi]);
                if (d > max_diff) max_diff = d;
            }
            LNV_CHECK(max_diff <= 1u);
        }

        lnv_text_layout_destroy(ly_ref);
    }

    /* 7. PR #67 review items 1 & 3: thin underline (thickness=1) dotted at x=1e6 + oversized >1 MiB mesh not cached. */
    {
        size_t edge_sz = 0u;
        uint8_t *edge_ttf = lnv_build_synth_edge_ttf("EdgeFont", 1, 11000u, &edge_sz);
        LnvFontSource esrc;
        LnvFontCollectionDesc efcd;
        LnvFontCollection *ecol = NULL;
        LnvTextLayout *ly_dot_1e6, *ly_big_z;
        LnvTextDecorationRect dec;
        LnvMat3 xf_shift = lnv_mat3_translate(-999990.0f, 0.0f);
        uint32_t x, y, transitions = 0u;
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        size_t mesh_bytes_before = 0u, mesh_bytes_after = 0u;
#endif

        LNV_REQUIRE(edge_ttf != NULL && edge_sz > 0u);
        memset(&esrc, 0, sizeof(esrc));
        esrc.data = edge_ttf;
        esrc.data_size = edge_sz;
        memset(&efcd, 0, sizeof(efcd));
        efcd.size = (uint32_t)sizeof(efcd);
        efcd.sources = &esrc;
        efcd.source_count = 1u;
        efcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
        LNV_REQUIRE(lnv_font_collection_create(eng1, &efcd, &ecol) == LNV_OK);

        /* 7a. underlineThickness=1 at 12 DIP, origin.x = 1e6: must terminate, bound instances, and show visible dots. */
        ly_dot_1e6 = r2d_make_layout(eng1, ecol, "EdgeFont", "          ", 12.0f, red,
                                     LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOTTED);
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_push_transform(c, &xf_shift);
        lnv_canvas_draw_text_layout(c, ly_dot_1e6, lnv_vec2(1000000.0f, 20.0f));
        lnv_canvas_pop(c);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK(stats.instances > 0u && stats.instances <= 4096u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_REQUIRE(lnv_text_layout_decoration(ly_dot_1e6, 0u, &dec));
        y = (uint32_t)(20.0f + dec.rect.y + 0.5f);
        if (y < R2D_SZ) {
            bool prev_ink = false;
            for (x = 8u; x < 64u && x < R2D_SZ; ++x) {
                const unsigned char *p = px + ((size_t)y * R2D_SZ + x) * 4u;
                bool cur_ink = (p[1] < 220u);
                if (x > 8u && cur_ink != prev_ink) transitions++;
                prev_ink = cur_ink;
            }
        }
        LNV_CHECK(transitions >= 6u);

        /* 7b. Oversized 10,500-vertex glyph (> 1 MiB = budget/8): drawn directly without caching. */
        ly_big_z = r2d_make_layout(eng1, ecol, "EdgeFont", "Z", 104.0f, ink, 0u, 0u);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        mesh_bytes_before = lnv_r2d_glyph_mesh_cache_bytes_(f.r2d);
#endif
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_big_z, lnv_vec2(4.0f, 4.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 1u);
        LNV_CHECK(stats.path_triangles > 17477u); /* > 1 MiB (budget/8) at 3 * 20 bytes/tri */
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        LNV_CHECK((size_t)stats.path_triangles * 3u * sizeof(LnvR2dTessVert_) > 1024u * 1024u);
        mesh_bytes_after = lnv_r2d_glyph_mesh_cache_bytes_(f.r2d);
        LNV_CHECK_EQ_INT(mesh_bytes_after, mesh_bytes_before);
#endif
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_nonbg_px(px, white) > 500u);

        /* 7c. PR #71 follow-up: large (> 96 px) bad outline caches a blank mesh entry so subsequent
         *     frames skip without re-querying FreeType, while valid neighbor glyphs still draw. */
        {
            LnvGlyphRun big_ref, bad_big;
            uint32_t gids[2];
            LnvVec2 gpos[2] = {{4.0f, 108.0f}, {10.0f, 108.0f}};
            LNV_REQUIRE(lnv_text_layout_run(ly_big_z, 0u, &big_ref));
            gids[0] = 9999u; /* out-of-range GID -> LNV_ERR_INVALID_DATA */
            gids[1] = big_ref.glyphs[0];
            bad_big = big_ref;
            bad_big.glyph_count = 2u;
            bad_big.glyphs = gids;
            bad_big.positions = gpos;

            LNV_CHECK_EQ_INT(f.log.warnings, 0);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
            LNV_CHECK_EQ_INT(lnv_r2d_glyph_mesh_bad_count_(f.r2d), 0u);
#endif
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_glyph_run(c, eng1, &bad_big, lnv_vec2(0.0f, 0.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(f.log.warnings, 1);
            LNV_CHECK_EQ_INT(stats.glyph_paths, 1u); /* valid neighbor drew; bad outline skipped */
#if defined(LNV_TEST_RENDER2D_INTERNAL)
            LNV_CHECK_EQ_INT(lnv_r2d_glyph_mesh_bad_count_(f.r2d), 1u);
#endif

            /* Frame 2: cached blank mesh entry skips bad outline without re-querying or warning again. */
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_glyph_run(c, eng1, &bad_big, lnv_vec2(0.0f, 0.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(f.log.warnings, 1);
            LNV_CHECK_EQ_INT(stats.glyph_paths, 1u);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
            LNV_CHECK_EQ_INT(lnv_r2d_glyph_mesh_bad_count_(f.r2d), 1u);
#endif
            f.log.warnings = 0;
        }

        lnv_text_layout_destroy(ly_big_z);
        lnv_text_layout_destroy(ly_dot_1e6);
        lnv_font_collection_release(ecol);
        free(edge_ttf);
    }

    lnv_font_collection_release(col2);
    lnv_font_collection_release(col1);
    lnv_text_engine_destroy(eng2);
    lnv_text_engine_destroy(eng1);
    r2d_fx_destroy(&f);

    /* 8. PR #67 review item 2: A8 glyph page quota & bidirectional coexistence with user A8 images. */
    {
        unsigned char *a8_tile = (unsigned char *)malloc(126u * 126u);
        LnvRender2DImageDesc idesc;
        LnvRender2DImage imgs[12];
        LnvRender2DImage extra = {0};
        uint32_t i, batch;
        char chunk[11];

        LNV_REQUIRE(a8_tile != NULL);
        memset(a8_tile, 255, 126u * 126u);
        memset(&idesc, 0, sizeof(idesc));
        idesc.size = (uint32_t)sizeof(idesc);
        idesc.width = 126u;
        idesc.height = 126u;
        idesc.format = LNV_RENDER2D_IMAGE_A8;
        idesc.pixels = a8_tile;

        /* 8a. Direction A: 4-layer A8 atlas -> text floods up to quota (2), then A8 images take remaining 2 layers
         *     AND reclaim 1 evictable glyph page (3rd layer), while still preserving >= 1 glyph page for text. */
        memset(&rdesc, 0, sizeof(rdesc));
        rdesc.size = (uint32_t)sizeof(rdesc);
        rdesc.atlas_page_size = 256u;
        rdesc.atlas_layers = 4u;
        rdesc.atlas_max_arrays = 1u;
        if (r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rdesc, true)) {
            LnvTextLayout *ly_check;
            LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col1) == LNV_OK);
            t = r2d_target(&f, white, 1.0f);

            /* Flood 60 distinct 84px glyphs across frames: must cap at 2 glyph pages (half of 4). */
            for (batch = 0u; batch < 6u; ++batch) {
                uint32_t k;
                LnvTextLayout *ly_f;
                for (k = 0u; k < 10u; ++k) chunk[k] = (char)('!' + (batch * 10u + k) % 90u);
                chunk[10] = '\0';
                ly_f = r2d_make_layout(eng1, col1, "R2dGlyphFont", chunk, 84.0f, ink, 0u, 0u);
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_layout(c, ly_f, lnv_vec2(0.0f, 0.0f));
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
                lnv_text_layout_destroy(ly_f);
            }
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.atlas_layers_used[0], 2u);

            /* Create 12 x 126x126 A8 images (= 3 full 256x256 layers): 8 take the 2 unused layers,
             * and images 9..12 reclaim 1 evictable LRU glyph page while leaving 1 glyph page intact. */
            memset(imgs, 0, sizeof(imgs));
            for (i = 0u; i < 12u; ++i) {
                LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[i]), LNV_OK);
            }
            /* 13th A8 image must fail so the final glyph page stays reserved for text. */
            LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &extra), LNV_ERR_LIMIT_EXCEEDED);

            /* Text still renders through the remaining A8 bitmap glyph cache (0 outline path fallbacks). */
            ly_check = r2d_make_layout(eng1, col1, "R2dGlyphFont", "ABCD", 20.0f, ink, 0u, 0u);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_check, lnv_vec2(8.0f, 8.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
            LNV_CHECK(stats.glyph_cache_hits + stats.glyph_cache_misses == 4u);

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_check, lnv_vec2(8.0f, 8.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
            LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 4u);

            for (i = 0u; i < 12u; ++i) lnv_render2d_image_destroy(f.r2d, imgs[i]);
            lnv_text_layout_destroy(ly_check);
            lnv_font_collection_release(col1);
            lnv_text_engine_destroy(eng1);
            r2d_fx_destroy(&f);
        }

        /* 8b. Direction B: 2-layer A8 atlas -> A8 images fill first, reserving 1 layer for glyphs so text
         *     drawn afterwards still uses the A8 bitmap cache. */
        memset(&rdesc, 0, sizeof(rdesc));
        rdesc.size = (uint32_t)sizeof(rdesc);
        rdesc.atlas_page_size = 256u;
        rdesc.atlas_layers = 2u;
        rdesc.atlas_max_arrays = 1u;
        if (r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rdesc, true)) {
            LnvTextLayout *ly_check;
            LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col1) == LNV_OK);
            t = r2d_target(&f, white, 1.0f);

            memset(imgs, 0, sizeof(imgs));
            for (i = 0u; i < 4u; ++i) {
                LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[i]), LNV_OK);
            }
            /* 5th A8 image must fail because layer 1 is reserved for glyphs. */
            LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &extra), LNV_ERR_LIMIT_EXCEEDED);

            ly_check = r2d_make_layout(eng1, col1, "R2dGlyphFont", "WXYZ", 20.0f, ink, 0u, 0u);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_check, lnv_vec2(8.0f, 8.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
            LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 4u);

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_check, lnv_vec2(8.0f, 8.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
            LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 4u);
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(r2d_count_nonbg_px(px, white) > 100u);

            for (i = 0u; i < 4u; ++i) lnv_render2d_image_destroy(f.r2d, imgs[i]);
            lnv_text_layout_destroy(ly_check);
            lnv_font_collection_release(col1);
            lnv_text_engine_destroy(eng1);
            r2d_fx_destroy(&f);
        }
        free(a8_tile);
    }
    free(ttf);
}

static uint32_t r2d_count_color_px(const unsigned char *px,
                                   int min_r, int max_r, int min_g, int max_g, int min_b, int max_b)
{
    uint32_t i, n = 0u;
    for (i = 0u; i < R2D_SZ * R2D_SZ; ++i) {
        int r = px[i * 4u + 0u];
        int g = px[i * 4u + 1u];
        int b = px[i * 4u + 2u];
        if (r >= min_r && r <= max_r && g >= min_g && g <= max_g && b >= min_b && b <= max_b) {
            n++;
        }
    }
    return n;
}

static void run_text_decorations(LnvGpuBackend backend)
{
    R2dFx f;
    LnvTextEngine *eng1 = NULL, *eng2 = NULL;
    LnvFontCollection *col1 = NULL, *col2 = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource fsrc;
    size_t ttf_sz = 0u;
    uint8_t *ttf = lnv_build_synth_multiscript_ttf("R2dDecoFont", &ttf_sz);
    unsigned char px_a[R2D_SZ * R2D_SZ * 4u];
    unsigned char px_b[R2D_SZ * R2D_SZ * 4u];
    LnvColor8 white = lnv_color8(255, 255, 255, 255);
    LnvColor8 red = lnv_color8(210, 30, 30, 255);
    LnvColor8 blue = lnv_color8(24, 90, 210, 255);
    LnvCanvas *c = NULL;
    LnvRender2DTarget t;
    LnvContext *other_ctx = NULL;
    LnvTextLayout *ly_sol, *ly_thk, *ly_dot, *ly_str, *ly_other;
    static const float scales[3] = {1.0f, 1.25f, 2.0f};
    uint32_t si;

    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    if (!r2d_fx_init(&f, backend)) {
        free(ttf);
        return;
    }

    LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
    LNV_REQUIRE(lnv_context_create(NULL, &other_ctx) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(other_ctx, NULL, &eng2) == LNV_OK);

    memset(&fsrc, 0, sizeof(fsrc));
    fsrc.data = ttf;
    fsrc.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col1) == LNV_OK);
    LNV_REQUIRE(lnv_font_collection_create(eng2, &fcd, &col2) == LNV_OK);

    ly_sol = r2d_make_layout(eng1, col1, "R2dDecoFont", "ABCDE", 16.0f, red,
                             LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_SOLID);
    ly_thk = r2d_make_layout(eng1, col1, "R2dDecoFont", "ABCDE", 16.0f, red,
                             LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_THICK);
    ly_dot = r2d_make_layout(eng1, col1, "R2dDecoFont", "ABCDE", 16.0f, red,
                             LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_DOTTED);
    ly_str = r2d_make_layout(eng1, col1, "R2dDecoFont", "ABCDE", 16.0f, red,
                             LNV_TEXT_STRIKETHROUGH, LNV_TEXT_DECORATION_SOLID);
    ly_other = r2d_make_layout(eng2, col2, "R2dDecoFont", "ABC", 16.0f, red,
                               LNV_TEXT_UNDERLINE, LNV_TEXT_DECORATION_SOLID);

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = white;
    t.content_scale = 1.0f;

    /* 1. Validation: NULL layout, non-finite origin, wrong-context layout. */
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_text_decorations(c, NULL, lnv_vec2(0.0f, 0.0f), lnv_color8(0, 0, 0, 0));
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_text_decorations(c, ly_sol, lnv_vec2(NAN, 0.0f), lnv_color8(0, 0, 0, 0));
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_text_decorations(c, ly_other, lnv_vec2(4.0f, 4.0f), lnv_color8(0, 0, 0, 0));
    LNV_CHECK_EQ_INT(lnv_canvas_error(c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

    /* 2. Bit-exact equivalence vs lnv_canvas_draw_text_layout across SOLID, THICK, DOTTED, STRIKETHROUGH at 1/1.25/2x. */
    for (si = 0u; si < 3u; ++si) {
        LnvTextLayout *lys[4] = {ly_sol, ly_thk, ly_dot, ly_str};
        uint32_t li, ri;
        t.content_scale = scales[si];

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        for (li = 0u; li < 4u; ++li) {
            lnv_canvas_draw_text_layout(c, lys[li], lnv_vec2(4.0f, 4.0f + (float)li * 24.0f));
        }
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px_a));

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        for (li = 0u; li < 4u; ++li) {
            LnvVec2 org = lnv_vec2(4.0f, 4.0f + (float)li * 24.0f);
            uint32_t rc = lnv_text_layout_run_count(lys[li]);
            for (ri = 0u; ri < rc; ++ri) {
                LnvGlyphRun run;
                if (lnv_text_layout_run(lys[li], ri, &run)) {
                    lnv_canvas_draw_glyph_run(c, eng1, &run, org);
                }
            }
            lnv_canvas_draw_text_decorations(c, lys[li], org, lnv_color8(0, 0, 0, 0));
        }
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px_b));

        LNV_CHECK(memcmp(px_a, px_b, sizeof(px_a)) == 0);
    }

    /* 3. Color override (alpha != 0) replaces layout color and draws decorations without glyphs. */
    t.content_scale = 1.0f;
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
    lnv_canvas_draw_text_decorations(c, ly_thk, lnv_vec2(6.0f, 10.0f), blue);
    LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    LNV_REQUIRE(r2d_readback(&f, px_a));
    LNV_CHECK(r2d_count_color_px(px_a, 0, 60, 60, 120, 180, 255) >= 20u);
    LNV_CHECK_EQ_INT(r2d_count_color_px(px_a, 180, 255, 0, 60, 0, 60), 0u);

    /* 4. New styles (WAVY, DASHED, DOUBLE) x 3 positions (UNDERLINE, STRIKETHROUGH, OVERLINE) + split-run phase continuity. */
    {
        static const LnvTextDecorationStyle new_styles[3] = {
            LNV_TEXT_DECORATION_WAVY, LNV_TEXT_DECORATION_DASHED, LNV_TEXT_DECORATION_DOUBLE
        };
        uint32_t st_i;
        for (st_i = 0u; st_i < 3u; ++st_i) {
            LnvTextStyle st_one, st_two[2];
            LnvTextStyleRun runs[2];
            LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
            LnvTextLayout *ly_whole = NULL, *ly_split = NULL;
            LnvColor8 c_diff = lnv_color8(210, 30, 31, 255); /* prevents rect merge so 2 separate rects test phase continuity */

            memset(&st_one, 0, sizeof(st_one));
            st_one.font.family = "R2dDecoFont";
            st_one.size = 20.0f;
            st_one.color = red;
            st_one.decoration = LNV_TEXT_UNDERLINE | LNV_TEXT_STRIKETHROUGH | LNV_TEXT_OVERLINE;
            st_one.decoration_style = new_styles[st_i];
            st_one.decoration_thickness = 2.0f;
            st_one.decoration_offset = 1.5f;

            st_two[0] = st_one;
            st_two[1] = st_one;
            st_two[1].decoration_color = c_diff;
            runs[0].start = 0u; runs[0].end = 3u; runs[0].style = 0u;
            runs[1].start = 3u; runs[1].end = 8u; runs[1].style = 1u;

            ld.fonts = col1;
            ld.text = "ABCDEFGH";
            ld.text_len = 8u;
            ld.styles = &st_one;
            ld.style_count = 1u;
            LNV_REQUIRE(lnv_text_layout_create(eng1, &ld, &ly_whole) == LNV_OK);
            ld.styles = st_two;
            ld.style_count = 2u;
            ld.runs = runs;
            ld.run_count = 2u;
            LNV_REQUIRE(lnv_text_layout_create(eng1, &ld, &ly_split) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_text_layout_decoration_count(ly_split), 6u);

            for (si = 0u; si < 3u; ++si) {
                uint32_t pi, diff_px = 0u, ch;
                int most = 0;   /* of one channel */
                t.content_scale = scales[si];
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_decorations(c, ly_whole, lnv_vec2(4.0f, 18.0f), red);
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_REQUIRE(r2d_readback(&f, px_a));

                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_decorations(c, ly_split, lnv_vec2(4.0f, 18.0f), red);
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_REQUIRE(r2d_readback(&f, px_b));

                LNV_CHECK(r2d_count_nonbg_px(px_a, white) > 100u);
                for (pi = 0u; pi < R2D_SZ * R2D_SZ; ++pi) {
                    if (abs((int)px_a[pi * 4u + 0u] - (int)px_b[pi * 4u + 0u]) > 2 ||
                        abs((int)px_a[pi * 4u + 1u] - (int)px_b[pi * 4u + 1u]) > 2 ||
                        abs((int)px_a[pi * 4u + 2u] - (int)px_b[pi * 4u + 2u]) > 2) {
                        diff_px++;
                    }
                    for (ch = 0u; ch < 3u; ++ch) {
                        const int d = abs((int)px_a[pi * 4u + ch] - (int)px_b[pi * 4u + ch]);
                        if (d > most) most = d;
                    }
                }
                /* Split-run phase matches whole-run phase continuously: exact 0 for rect styles, only for WAVY the soft
                 * ends of the two halves, where the colour changes anyway: at most two columns of pixels, and no gap. */
                {
                    uint32_t max_seam = (new_styles[st_i] == LNV_TEXT_DECORATION_WAVY)
                                            ? (uint32_t)(12.5f * scales[si] + 0.5f)
                                            : 0u;
                    LNV_CHECK(most <= 90);
                    if (diff_px > max_seam) {
                        lnv_test_failf(__FILE__, __LINE__, "style=%u scale=%.2f diff_px=%u (max %u)",
                                       (unsigned)new_styles[st_i], (double)scales[si], (unsigned)diff_px,
                                       (unsigned)max_seam);
                    }
                }
            }
            lnv_text_layout_destroy(ly_split);
            lnv_text_layout_destroy(ly_whole);
        }
    }

    /* 5. Batching: 200 wavy spans on one document draw in only a handful of Render2D batches. */
    {
        char doc[400];
        LnvTextStyle st2[2];
        LnvTextStyleRun runs[200];
        LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
        LnvTextLayout *ly_many = NULL;
        LnvRender2DStats stats = lnv_render2d_stats_init();
        uint32_t wi;

        memset(st2, 0, sizeof(st2));
        st2[0].font.family = "R2dDecoFont";
        st2[0].size = 12.0f;
        st2[0].color = red;
        st2[1] = st2[0];
        st2[1].decoration = LNV_TEXT_UNDERLINE;
        st2[1].decoration_style = LNV_TEXT_DECORATION_WAVY;
        for (wi = 0u; wi < 200u; ++wi) {
            doc[wi * 2u + 0u] = 'a';
            doc[wi * 2u + 1u] = (wi % 10u == 9u) ? '\n' : ' ';
            runs[wi].start = (size_t)wi * 2u;
            runs[wi].end = (size_t)wi * 2u + 2u;
            runs[wi].style = (wi & 1u);
        }
        ld.fonts = col1;
        ld.text = doc;
        ld.text_len = 400u;
        ld.styles = st2;
        ld.style_count = 2u;
        ld.runs = runs;
        ld.run_count = 200u;
        LNV_REQUIRE(lnv_text_layout_create(eng1, &ld, &ly_many) == LNV_OK);
        LNV_CHECK(lnv_text_layout_decoration_count(ly_many) >= 100u);

        t.content_scale = 1.0f;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_decorations(c, ly_many, lnv_vec2(2.0f, 2.0f), lnv_color8(0, 0, 0, 0));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK(stats.batches <= 8u);
        lnv_text_layout_destroy(ly_many);
    }

    lnv_text_layout_destroy(ly_other);
    lnv_text_layout_destroy(ly_str);
    lnv_text_layout_destroy(ly_dot);
    lnv_text_layout_destroy(ly_thk);
    lnv_text_layout_destroy(ly_sol);
    lnv_font_collection_release(col2);
    lnv_font_collection_release(col1);
    lnv_text_engine_destroy(eng2);
    lnv_context_destroy(other_ctx);
    lnv_text_engine_destroy(eng1);
    r2d_fx_destroy(&f);
    free(ttf);
}

static void r2d_build_ref_wavy_path_(LnvRect r, double line_left, float t_draw,
                                     LnvVec2 *pts, LnvPathVerb *verbs,
                                     size_t max_waves, uint32_t *out_wave_n)
{
    double step = (double)t_draw * 3.0;
    double rx0 = (double)r.x, rx1 = (double)r.x + (double)r.w;
    double phase0 = line_left;
    int64_t k;
    uint32_t wave_n = 0u;
    k = (int64_t)floor((rx0 - phase0) / step);
    if (phase0 + (double)k * step + step <= rx0 + 1e-9) k++;
    while (wave_n < max_waves) {
        double sx0 = phase0 + (double)k * step;
        double x0 = (sx0 > rx0) ? sx0 : rx0;
        double x1 = sx0 + step;
        if (sx0 >= rx1 - 1e-9) break;
        if (x1 > rx1) x1 = rx1;
        if (x1 > x0) {
            float u0 = (float)((x0 - sx0) / step);
            float u1 = (float)((x1 - sx0) / step);
            float du = u1 - u0;
            float ym = r.y + 0.5f * r.h;
            float ya = ((k & 1) == 0) ? (ym - t_draw) : (ym + t_draw);
            float dy = ((k & 1) == 0) ? (2.0f * t_draw) : (-2.0f * t_draw);
            float xa = (float)x0, xb = (float)x1, dx = (xb - xa) * (1.0f / 3.0f);
            float y0 = ya + dy * (u0 * u0 * (3.0f - 2.0f * u0));
            float y3 = ya + dy * (u1 * u1 * (3.0f - 2.0f * u1));
            LnvVec2 *w = &pts[3u * wave_n];
            if (wave_n == 0u) {
                w[0] = lnv_vec2(xa, y0);
                verbs[0] = LNV_PATH_MOVE_TO;
            }
            w[1] = lnv_vec2(xa + dx, y0 + 2.0f * dy * u0 * (1.0f - u0) * du);
            w[2] = lnv_vec2(xb - dx, y3 - 2.0f * dy * u1 * (1.0f - u1) * du);
            w[3] = lnv_vec2(xb, y3);
            verbs[++wave_n] = LNV_PATH_CUBIC_TO;
        }
        k++;
    }
    *out_wave_n = wave_n;
}

static void run_wavy_cache(LnvGpuBackend backend)
{
    R2dFx f;
    LnvTextEngine *eng = NULL;
    LnvFontCollection *col = NULL;
    LnvFontCollectionDesc fcd;
    LnvFontSource fsrc;
    size_t ttf_sz = 0u;
    uint8_t *ttf = lnv_build_synth_multiscript_ttf("R2dWaveFont", &ttf_sz);
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    unsigned char px_a[R2D_SZ * R2D_SZ * 4u];
    unsigned char px_b[R2D_SZ * R2D_SZ * 4u];
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u);
    const LnvColor8 red_opaque = lnv_color8(220u, 32u, 32u, 255u);
    const LnvColor8 blue_alpha = lnv_color8(24u, 96u, 220u, 128u);
    static const float scales[3] = {1.0f, 1.5f, 2.0f};
    uint32_t si;

    LNV_REQUIRE(ttf != NULL && ttf_sz > 0u);
    if (!r2d_fx_init(&f, backend)) {
        free(ttf);
        return;
    }
    LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng) == LNV_OK);
    memset(&fsrc, 0, sizeof(fsrc));
    fsrc.data = ttf;
    fsrc.data_size = ttf_sz;
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &fsrc;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;
    LNV_REQUIRE(lnv_font_collection_create(eng, &fcd, &col) == LNV_OK);

    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f.rt;
    t.load = LNV_GPU_LOAD_CLEAR;
    t.clear_color = white;

    /* 1. Pixel accuracy vs reference stroke_path across scales, opaque + semi-transparent alpha,
     *    short/medium/long runs, arbitrary phases, rotation, and multiple thicknesses (KI-2241). */
    for (si = 0u; si < 3u; ++si) {
        static const char *const samples[4] = {"a", "abc", "abcdefghijkl", "AB CD EF GH IJ KL"};
        static const float thicks[2] = {1.25f, 2.25f};
        uint32_t ci, ti, rot;
        t.content_scale = scales[si];

        for (rot = 0u; rot < 2u; ++rot) {
            for (ti = 0u; ti < 2u; ++ti) {
                LnvTextStyle st;
                LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
                LnvTextLayout *ly = NULL;
                LnvColor8 col_use = (ti == 0u) ? red_opaque : blue_alpha;
                LnvVec2 org = lnv_vec2(6.3f, 22.7f);
                uint32_t dc, di, pi, ch, max_diff = 0u;

                memset(&st, 0, sizeof(st));
                st.font.family = "R2dWaveFont";
                st.size = 16.0f;
                st.color = col_use;
                st.decoration = LNV_TEXT_UNDERLINE;
                st.decoration_style = LNV_TEXT_DECORATION_WAVY;
                st.decoration_thickness = thicks[ti];

                ci = (si + ti + rot) & 3u;
                ld.fonts = col;
                ld.text = samples[ci];
                ld.text_len = strlen(samples[ci]);
                ld.styles = &st;
                ld.style_count = 1u;
                LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly) == LNV_OK);
                dc = lnv_text_layout_decoration_count(ly);
                LNV_REQUIRE(dc >= 1u);

                /* Render via lnv_canvas_draw_text_decorations (cached wave emitter). */
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                {
                    LnvMat3 rm = lnv_mat3_rotate(0.25f);
                    if (rot != 0u) lnv_canvas_push_transform(c, &rm);
                    lnv_canvas_draw_text_decorations(c, ly, org, col_use);
                    if (rot != 0u) lnv_canvas_pop(c);
                }
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_REQUIRE(r2d_readback(&f, px_a));

                /* Render exact reference via lnv_canvas_stroke_path. */
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                {
                    LnvMat3 rm = lnv_mat3_rotate(0.25f);
                    if (rot != 0u) lnv_canvas_push_transform(c, &rm);
                }
                for (di = 0u; di < dc; ++di) {
                    LnvTextDecorationRect dec;
                    LnvTextLine ln;
                    LnvRect r;
                    double line_left;
                    float t_draw, min_h = 1.0f / scales[si];
                    LnvVec2 wpts[3u * 256u + 1u];
                    LnvPathVerb wverbs[256u + 1u];
                    uint32_t wn = 0u;
                    LNV_REQUIRE(lnv_text_layout_decoration(ly, di, &dec));
                    r = dec.rect;
                    r.x += org.x;
                    r.y += org.y;
                    line_left = lnv_text_layout_line(ly, 0u, &ln) ? (double)org.x + (double)ln.x : (double)r.x;
                    t_draw = (dec.thickness > 0.0f && isfinite(dec.thickness)) ? dec.thickness : r.h;
                    if (t_draw < min_h) t_draw = min_h;
                    r2d_build_ref_wavy_path_(r, line_left, t_draw, wpts, wverbs, 256u, &wn);
                    if (wn > 0u) {
                        LnvStroke stroke;
                        LnvPathData pd;
                        LnvPaint paint = lnv_paint_solid(col_use);
                        stroke.width = t_draw;
                        stroke.align = LNV_STROKE_CENTER;
                        stroke.cap = LNV_STROKE_CAP_BUTT;
                        stroke.join = LNV_STROKE_JOIN_ROUND;
                        stroke.miter_limit = 0.0f;
                        pd.verbs = wverbs;
                        pd.verb_count = wn + 1u;
                        pd.points = wpts;
                        pd.point_count = 3u * wn + 1u;
                        lnv_canvas_stroke_path(c, &pd, &stroke, &paint);
                    }
                }
                if (rot != 0u) lnv_canvas_pop(c);
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_REQUIRE(r2d_readback(&f, px_b));

                {
                    uint32_t max_x = 0u, max_y = 0u;
                    for (pi = 0u; pi < R2D_SZ * R2D_SZ; ++pi) {
                        for (ch = 0u; ch < 4u; ++ch) {
                            uint32_t d = (uint32_t)abs((int)px_a[pi * 4u + ch] - (int)px_b[pi * 4u + ch]);
                            if (d > max_diff) {
                                max_diff = d;
                                max_x = pi % R2D_SZ;
                                max_y = pi / R2D_SZ;
                            }
                        }
                    }
                    if (max_diff > 1u) {
                        uint32_t idx = (max_y * R2D_SZ + max_x) * 4u;
                        lnv_test_failf(__FILE__, __LINE__,
                                       "wavy_cache pixel diff=%u (> 1) at (%u,%u) a=(%u,%u,%u,%u) b=(%u,%u,%u,%u) scale=%.2f rot=%u ti=%u",
                                       (unsigned)max_diff, (unsigned)max_x, (unsigned)max_y,
                                       (unsigned)px_a[idx], (unsigned)px_a[idx + 1u], (unsigned)px_a[idx + 2u], (unsigned)px_a[idx + 3u],
                                       (unsigned)px_b[idx], (unsigned)px_b[idx + 1u], (unsigned)px_b[idx + 2u], (unsigned)px_b[idx + 3u],
                                       (double)scales[si], (unsigned)rot, (unsigned)ti);
                    }
                }
                lnv_text_layout_destroy(ly);
            }
        }
    }

    /* 2. 1,000 wavy spans in one frame: reuse single cached period, verify cache hit count & batches. */
    {
        char doc[4000];
        LnvTextStyle st2[2];
        LnvTextStyleRun runs[2000];
        LnvTextLayoutDesc ld = lnv_text_layout_desc_default();
        LnvTextLayout *ly_1k = NULL;
        LnvRender2DStats stats = lnv_render2d_stats_init();
        uint32_t wi;
        int64_t t0, t1;
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        uint64_t builds0 = 0u, hits0 = 0u, builds1 = 0u, hits1 = 0u;
#endif
        memset(st2, 0, sizeof(st2));
        st2[0].font.family = "R2dWaveFont";
        st2[0].size = 14.0f;
        st2[0].color = red_opaque;
        st2[1] = st2[0];
        st2[1].decoration = LNV_TEXT_UNDERLINE;
        st2[1].decoration_style = LNV_TEXT_DECORATION_WAVY;
        st2[1].decoration_thickness = 1.5f;
        for (wi = 0u; wi < 1000u; ++wi) {
            doc[wi * 4u + 0u] = 'a';
            doc[wi * 4u + 1u] = 'b';
            doc[wi * 4u + 2u] = 'c';
            doc[wi * 4u + 3u] = (wi % 10u == 9u) ? '\n' : ' ';
            runs[wi * 2u + 0u].start = (size_t)wi * 4u;
            runs[wi * 2u + 0u].end = (size_t)wi * 4u + 3u;
            runs[wi * 2u + 0u].style = 1u;
            runs[wi * 2u + 1u].start = (size_t)wi * 4u + 3u;
            runs[wi * 2u + 1u].end = (size_t)wi * 4u + 4u;
            runs[wi * 2u + 1u].style = 0u;
        }
        ld.fonts = col;
        ld.text = doc;
        ld.text_len = sizeof(doc);
        ld.styles = st2;
        ld.style_count = 2u;
        ld.runs = runs;
        ld.run_count = 2000u;
        LNV_REQUIRE(lnv_text_layout_create(eng, &ld, &ly_1k) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_text_layout_decoration_count(ly_1k), 1000u);

        t.content_scale = 1.0f;
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        lnv_r2d_wave_cache_stats_(f.r2d, &builds0, &hits0);
#endif
        t0 = lnv_time_now_ns();
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_decorations(c, ly_1k, lnv_vec2(2.0f, 2.0f), red_opaque);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        t1 = lnv_time_now_ns();
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        printf("  [wavy_cache] 1000 wavy spans CPU: %.3f ms, batches=%u\n",
               (double)(t1 - t0) / 1000000.0, (unsigned)stats.batches);
        LNV_CHECK(stats.batches <= 8u);
#if defined(LNV_TEST_RENDER2D_INTERNAL)
        lnv_r2d_wave_cache_stats_(f.r2d, &builds1, &hits1);
        LNV_CHECK_EQ_U64(builds1 - builds0, 1u);
        LNV_CHECK_EQ_U64(hits1 - hits0, 999u);
#endif
        lnv_text_layout_destroy(ly_1k);
    }

    lnv_font_collection_release(col);
    lnv_text_engine_destroy(eng);
    r2d_fx_destroy(&f);
    free(ttf);
}

static void run_color_glyphs(LnvGpuBackend backend)
{
    R2dFx f;
    LnvRender2DDesc rdesc;
    LnvRender2DTarget t;
    LnvRender2DStats stats = lnv_render2d_stats_init();
    LnvCanvas *c = NULL;
    LnvTextEngine *eng1 = NULL, *eng2 = NULL;
    LnvFontCollection *col_v1 = NULL, *col_v0 = NULL, *col_bombs = NULL;
    LnvFontSource src;
    LnvFontCollectionDesc fcd;
    size_t sz_v1 = 0u, sz_v0 = 0u, sz_bombs = 0u;
    uint8_t *ttf_v1 = NULL, *ttf_v0 = NULL, *ttf_bombs = NULL;
    LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u);
    LnvColor8 blue = lnv_color8(30u, 80u, 240u, 255u);
    LnvColor8 green = lnv_color8(40u, 210u, 60u, 255u);
    unsigned char px[R2D_SZ * R2D_SZ * 4u];

    ttf_v1 = lnv_build_synth_colrv1_ttf("R2dColrV1", &sz_v1);
    ttf_v0 = lnv_build_synth_colrv0_ttf("R2dColrV0", &sz_v0);
    ttf_bombs = lnv_build_synth_colrv1_bombs_ttf("R2dBombs", &sz_bombs);
    LNV_REQUIRE(ttf_v1 != NULL && ttf_v0 != NULL && ttf_bombs != NULL);

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) {
        free(ttf_bombs);
        free(ttf_v0);
        free(ttf_v1);
        return;
    }

    LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
    LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng2) == LNV_OK);

    memset(&src, 0, sizeof(src));
    memset(&fcd, 0, sizeof(fcd));
    fcd.size = (uint32_t)sizeof(fcd);
    fcd.sources = &src;
    fcd.source_count = 1u;
    fcd.flags = LNV_FONT_COLLECTION_NO_SYSTEM;

    src.data = ttf_v1; src.data_size = sz_v1;
    LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_v1) == LNV_OK);
    src.data = ttf_v0; src.data_size = sz_v0;
    LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_v0) == LNV_OK);
    src.data = ttf_bombs; src.data_size = sz_bombs;
    LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_bombs) == LNV_OK);

    t = r2d_target(&f, white, 1.0f);

    /* 1. Non-foreground palette glyph ('S') vs USES_FOREGROUND glyph ('F') two-step cache key. */
    {
        LnvTextLayout *ly_s_blue = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 48.0f, blue, 0u, 0u);
        LnvTextLayout *ly_s_green = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 48.0f, green, 0u, 0u);
        LnvTextLayout *ly_f_blue = r2d_make_layout(eng1, col_v1, "R2dColrV1", "F", 48.0f, blue, 0u, 0u);
        LnvTextLayout *ly_f_green = r2d_make_layout(eng1, col_v1, "R2dColrV1", "F", 48.0f, green, 0u, 0u);
        LnvTextLayout *ly_f_green_half = r2d_make_layout(eng1, col_v1, "R2dColrV1", "F", 48.0f,
                                                         lnv_color8(40u, 210u, 60u, 128u), 0u, 0u);

        /* 'S' with blue run color: 1 miss, renders palette RED (no RGB tint). */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_s_blue, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 0u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 600u);

        /* 'S' with green run color: must HIT the exact same cache entry (0 misses, 1 hit) and stay RED. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_s_green, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 1u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 600u);

        /* 'F' (0xFFFF foreground) with blue: 1 miss, renders BLUE. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_f_blue, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 0, 60, 50, 110, 210, 255) > 600u);

        /* 'F' with green: 1 miss (distinct colored cache entry), renders GREEN. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_f_green, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 0u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 10, 70, 180, 240, 30, 90) > 600u);

        /* Drawing both blue and green 'F' again: 2 hits, 0 misses. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_f_blue, lnv_vec2(8.0f, 16.0f));
        lnv_canvas_draw_text_layout(c, ly_f_green, lnv_vec2(64.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 2u);

        /* Alpha fade on USES_FOREGROUND 'F' (a=128): hits cached RGB entry and applies alpha ONCE (~50% blend,
         * not 25% double-alpha!). Over white (255,255,255), (40,210,60) at 50% -> ~(147, 232, 157). */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_f_green_half, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 1u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 132, 162, 220, 245, 142, 172) > 600u);

        lnv_text_layout_destroy(ly_f_green_half);
        lnv_text_layout_destroy(ly_f_green);
        lnv_text_layout_destroy(ly_f_blue);
        lnv_text_layout_destroy(ly_s_green);
        lnv_text_layout_destroy(ly_s_blue);
    }

    /* 2. Alpha-only modulation (run->color.a and canvas->opacity) without RGB tinting. */
    {
        LnvTextLayout *ly_s_half = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 48.0f,
                                                   lnv_color8(0u, 255u, 0u, 128u), 0u, 0u);

        /* Palette red (240,40,40) at alpha=128/255 over white (255,255,255) -> ~(247, 147, 147), NOT green. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_s_half, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 238, 255, 134, 162, 134, 162) > 600u);

        /* Additional canvas->opacity = 0.5 -> effective alpha 0.25 -> ~(251, 201, 201). */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_push_opacity(c, 0.5f);
        lnv_canvas_draw_text_layout(c, ly_s_half, lnv_vec2(16.0f, 16.0f));
        lnv_canvas_pop(c);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 242, 255, 188, 214, 188, 214) > 600u);

        lnv_text_layout_destroy(ly_s_half);
    }

    /* 3. > 96 px color glyph stays bitmap (never outline path) and > 512 px upscales smoothly from 512 px. */
    {
        LnvTextLayout *ly_128 = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 128.0f, blue, 0u, 0u);
        LnvTextLayout *ly_640 = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 640.0f, blue, 0u, 0u);

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_128, lnv_vec2(0.0f, 0.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 2000u);

        /* 640 px (> 512 px): rasterized at 512 px and bilinear-upscaled by 1.25x without LIMIT_EXCEEDED. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_640, lnv_vec2(-160.0f, -160.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 4000u);

        lnv_text_layout_destroy(ly_640);
        lnv_text_layout_destroy(ly_128);
    }

    /* 4. COLRv0, monochrome glyph inside color font ('X'), and CBDT/sbix (when LNV_HAS_IMAGE). */
    {
        LnvTextLayout *ly_v0 = r2d_make_layout(eng1, col_v0, "R2dColrV0", "A", 48.0f, green, 0u, 0u);
        LnvTextLayout *ly_mono = r2d_make_layout(eng1, col_v1, "R2dColrV1", "X", 48.0f, blue, 0u, 0u);

        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_v0, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 60, 0, 60) > 400u);
        LNV_CHECK(r2d_count_color_px(px, 0, 60, 50, 110, 210, 255) > 200u);

        /* Monochrome glyph 'X' inside a color font falls back to A8 and IS tinted blue. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_mono, lnv_vec2(16.0f, 16.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));
        LNV_CHECK(r2d_count_color_px(px, 0, 60, 50, 110, 210, 255) > 400u);

        lnv_text_layout_destroy(ly_mono);
        lnv_text_layout_destroy(ly_v0);

#if defined(LNV_HAS_IMAGE)
        {
            size_t sz_cbdt = 0u, sz_sbix = 0u;
            uint8_t *ttf_cbdt = lnv_build_synth_cbdt_ttf("R2dCBDT", &sz_cbdt);
            uint8_t *ttf_sbix = lnv_build_synth_sbix_ttf("R2dSbix", &sz_sbix);
            LnvFontCollection *col_cbdt = NULL, *col_sbix = NULL;
            LnvTextLayout *ly_cbdt, *ly_sbix;
            LNV_REQUIRE(ttf_cbdt != NULL && ttf_sbix != NULL);
            src.data = ttf_cbdt; src.data_size = sz_cbdt;
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_cbdt) == LNV_OK);
            src.data = ttf_sbix; src.data_size = sz_sbix;
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_sbix) == LNV_OK);

            ly_cbdt = r2d_make_layout(eng1, col_cbdt, "R2dCBDT", "B", 48.0f, green, 0u, 0u);
            ly_sbix = r2d_make_layout(eng1, col_sbix, "R2dSbix", "S", 48.0f, green, 0u, 0u);

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_cbdt, lnv_vec2(8.0f, 16.0f));
            lnv_canvas_draw_text_layout(c, ly_sbix, lnv_vec2(64.0f, 16.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback(&f, px));
            /* Both CBDT and sbix draw 4-quadrant RGBA8 (red, green, blue, semi-gold). */
            LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 60, 0, 60) > 200u);
            LNV_CHECK(r2d_count_color_px(px, 0, 60, 190, 255, 20, 80) > 200u);
            LNV_CHECK(r2d_count_color_px(px, 0, 60, 50, 110, 210, 255) > 200u);

            lnv_text_layout_destroy(ly_sbix);
            lnv_text_layout_destroy(ly_cbdt);
            lnv_font_collection_release(col_sbix);
            lnv_font_collection_release(col_cbdt);
            free(ttf_sbix);
            free(ttf_cbdt);
        }
#endif
    }

    /* 5. Bad-glyph soft failure (RFC-0008 §8): COLRv1 bombs fall back to GRAY & cache; invalid GID
     *    logs warning ONCE per face, caches blank, keeps canvas LNV_OK, and valid neighbor still renders. */
    {
        LnvTextLayout *ly_bombs = r2d_make_layout(eng1, col_bombs, "R2dBombs", "134567", 18.0f, blue, 0u, 0u);
        LnvGlyphRun run_ref;
        LnvGlyphRun bad_run;
        uint32_t bad_gids[3] = {9999u, 9998u, 1u};
        LnvVec2 bad_pos[3] = {{8.0f, 64.0f}, {32.0f, 64.0f}, {56.0f, 64.0f}};

        /* First frame: '1','3','4','5','6' fail COLRv1 -> fall back to GRAY A8; '7' draws in color. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_bombs, lnv_vec2(4.0f, 24.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 6u);
        LNV_REQUIRE(r2d_readback(&f, px));
        /* Neighbor '7' renders green or red color; bombs render blue A8 fallback. */
        LNV_CHECK(r2d_count_color_px(px, 0, 70, 50, 120, 190, 255) > 200u);
        LNV_CHECK(r2d_count_color_px(px, 200, 255, 20, 80, 20, 80) +
                  r2d_count_color_px(px, 20, 80, 170, 230, 50, 110) > 80u);

        /* Second frame: all 6 entries cached under COLOR key -> 0 misses, 6 hits (no repeated retries). */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
        lnv_canvas_draw_text_layout(c, ly_bombs, lnv_vec2(4.0f, 24.0f));
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        lnv_render2d_stats(f.r2d, &stats);
        LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);
        LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 6u);

        /* Out-of-range GIDs (9999, 9998 -> INVALID_DATA) + valid GID 1 ('S'): warn ONCE per face, canvas OK. */
        {
            LnvTextLayout *ly_v1_ref = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 40.0f, blue, 0u, 0u);
            LNV_REQUIRE(lnv_text_layout_run(ly_v1_ref, 0u, &run_ref));
            bad_run = run_ref;
            bad_run.glyph_count = 3u;
            bad_run.glyphs = bad_gids;
            bad_run.positions = bad_pos;

            LNV_CHECK_EQ_INT(f.log.warnings, 0);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_glyph_run(c, eng1, &bad_run, lnv_vec2(0.0f, 0.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(f.log.warnings, 1); /* once per face, not twice */
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 400u);

            /* Second draw hits cached blank entries (0 misses, 3 hits) and emits 0 additional warnings. */
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_glyph_run(c, eng1, &bad_run, lnv_vec2(0.0f, 0.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 0u);
            LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 3u);
            LNV_CHECK_EQ_INT(f.log.warnings, 1);
            f.log.warnings = 0;

            /* 6. Cross-engine face mismatch rejected via lnv_canvas_draw_glyph_run (RFC-0008 §7). */
            {
                LnvGlyphRun cross_run = run_ref;
                cross_run.size = 43.0f; /* uncached size so rasterize_glyph checks face ownership */
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_glyph_run(c, eng2, &cross_run, lnv_vec2(0.0f, 0.0f));
                LNV_CHECK_EQ_INT(r2d_end(f.r2d, c), LNV_ERR_INVALID_ARGUMENT);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            }

            lnv_text_layout_destroy(ly_v1_ref);
        }
        lnv_text_layout_destroy(ly_bombs);
    }

    lnv_font_collection_release(col_bombs);
    lnv_font_collection_release(col_v0);
    lnv_font_collection_release(col_v1);
    lnv_text_engine_destroy(eng2);
    lnv_text_engine_destroy(eng1);
    r2d_fx_destroy(&f);

    /* 7. RGBA8 glyph page half-quota, LRU eviction, device-loss recovery & bidirectional image reclamation. */
    {
        unsigned char *rgba_tile = (unsigned char *)malloc(126u * 126u * 4u);
        LnvRender2DImageDesc idesc;
        LnvRender2DImage imgs[12];
        LnvRender2DImage extra = {0};
        uint32_t i, batch;

        LNV_REQUIRE(rgba_tile != NULL);
        memset(rgba_tile, 200, 126u * 126u * 4u);
        memset(&idesc, 0, sizeof(idesc));
        idesc.size = (uint32_t)sizeof(idesc);
        idesc.width = 126u;
        idesc.height = 126u;
        idesc.format = LNV_RENDER2D_IMAGE_RGBA8;
        idesc.pixels = rgba_tile;

        /* 7a. Direction A: 4-layer RGBA8 atlas -> color text floods up to quota (2), LRU evicts cleanly,
         *     device loss recovers, then user RGBA8 images take 2 free layers + reclaim 1 LRU glyph page
         *     while preserving >= 1 RGBA8 glyph page for color text. */
        memset(&rdesc, 0, sizeof(rdesc));
        rdesc.size = (uint32_t)sizeof(rdesc);
        rdesc.atlas_page_size = 256u;
        rdesc.atlas_layers = 4u;
        rdesc.atlas_max_arrays = 1u;
        if (r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rdesc, true)) {
            LnvTextLayout *ly_ref;
            unsigned char ref_px[R2D_SZ * R2D_SZ * 4u];
            static const char *const flood_strs[6] = {"LMN", "RQP", "WVU", "TGS", "SLM", "NRQ"};

            LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
            src.data = ttf_v1; src.data_size = sz_v1;
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_v1) == LNV_OK);
            t = r2d_target(&f, white, 1.0f);

            /* Record reference render of USES_FG glyph 'F' in blue. */
            ly_ref = r2d_make_layout(eng1, col_v1, "R2dColrV1", "F", 84.0f, blue, 0u, 0u);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_ref, lnv_vec2(16.0f, 16.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_REQUIRE(r2d_readback(&f, ref_px));

            /* Flood >20 distinct 84px RGBA8 glyphs across frames (distinct sizes/glyphs) to force LRU eviction. */
            for (batch = 0u; batch < 6u; ++batch) {
                float sz = 78.0f + (float)batch * 4.0f;
                LnvTextLayout *ly_f = r2d_make_layout(eng1, col_v1, "R2dColrV1", flood_strs[batch], sz, blue, 0u, 0u);
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_layout(c, ly_f, lnv_vec2(0.0f, 0.0f));
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
                lnv_text_layout_destroy(ly_f);
            }
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.atlas_layers_used[1], 2u); /* capped at half of 4 */

            /* Redraw 'F': must miss (evicted) and match ref_px identically. */
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_ref, lnv_vec2(16.0f, 16.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 1u);
            LNV_CHECK_EQ_INT(stats.atlas_layers_used[1], 2u);
            LNV_REQUIRE(r2d_readback(&f, px));
            {
                uint32_t pi, max_diff = 0u;
                for (pi = 0u; pi < sizeof(px); ++pi) {
                    uint32_t d = (uint32_t)abs((int)px[pi] - (int)ref_px[pi]);
                    if (d > max_diff) max_diff = d;
                }
                LNV_CHECK(max_diff <= 1u);
            }

            /* Device-loss recovery rebuilds RGBA8 glyph pages cleanly. */
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_OK);
            for (batch = 0u; batch < 4u; ++batch) {
                float sz = 78.0f + (float)batch * 4.0f;
                LnvTextLayout *ly_f = r2d_make_layout(eng1, col_v1, "R2dColrV1", flood_strs[batch], sz, blue, 0u, 0u);
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_layout(c, ly_f, lnv_vec2(0.0f, 0.0f));
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
                lnv_text_layout_destroy(ly_f);
            }
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.atlas_layers_used[1], 2u);

            /* 12 x 126x126 RGBA8 user images (= 3 full layers): 8 take 2 unused layers, 9..12 reclaim 1 LRU
             * RGBA8 glyph page while keeping 1 RGBA8 glyph page reserved; 13th must fail LIMIT_EXCEEDED. */
            memset(imgs, 0, sizeof(imgs));
            for (i = 0u; i < 12u; ++i) {
                LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[i]), LNV_OK);
            }
            LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &extra), LNV_ERR_LIMIT_EXCEEDED);

            /* Color text still renders via the remaining reserved RGBA8 glyph page and hits on next frame. */
            {
                LnvTextLayout *ly_sm = r2d_make_layout(eng1, col_v1, "R2dColrV1", "SF", 24.0f, green, 0u, 0u);
                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_layout(c, ly_sm, lnv_vec2(8.0f, 16.0f));
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                lnv_render2d_stats(f.r2d, &stats);
                LNV_CHECK_EQ_INT(stats.glyph_paths, 0u);
                LNV_CHECK_EQ_INT(stats.glyph_cache_hits + stats.glyph_cache_misses, 2u);

                LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
                lnv_canvas_draw_text_layout(c, ly_sm, lnv_vec2(8.0f, 16.0f));
                LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
                lnv_render2d_stats(f.r2d, &stats);
                LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 2u);
                lnv_text_layout_destroy(ly_sm);
            }

            for (i = 0u; i < 12u; ++i) lnv_render2d_image_destroy(f.r2d, imgs[i]);
            lnv_text_layout_destroy(ly_ref);
            lnv_font_collection_release(col_v1);
            lnv_text_engine_destroy(eng1);
            r2d_fx_destroy(&f);
        }

        /* 7b. Direction B: 2-layer RGBA8 atlas -> user RGBA8 images fill 1 layer, layer 1 stays reserved
         *     for RGBA8 glyphs so color text drawn afterwards succeeds cleanly. */
        memset(&rdesc, 0, sizeof(rdesc));
        rdesc.size = (uint32_t)sizeof(rdesc);
        rdesc.atlas_page_size = 256u;
        rdesc.atlas_layers = 2u;
        rdesc.atlas_max_arrays = 1u;
        if (r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rdesc, true)) {
            LnvTextLayout *ly_sm;
            LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
            src.data = ttf_v1; src.data_size = sz_v1;
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_v1) == LNV_OK);
            t = r2d_target(&f, white, 1.0f);

            memset(imgs, 0, sizeof(imgs));
            for (i = 0u; i < 4u; ++i) {
                LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &imgs[i]), LNV_OK);
            }
            LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &idesc, &extra), LNV_ERR_LIMIT_EXCEEDED);

            ly_sm = r2d_make_layout(eng1, col_v1, "R2dColrV1", "SLR", 24.0f, blue, 0u, 0u);
            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_sm, lnv_vec2(8.0f, 16.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 3u);

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_sm, lnv_vec2(8.0f, 16.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 3u);
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 100u);

            for (i = 0u; i < 4u; ++i) lnv_render2d_image_destroy(f.r2d, imgs[i]);
            lnv_text_layout_destroy(ly_sm);
            lnv_font_collection_release(col_v1);
            lnv_text_engine_destroy(eng1);
            r2d_fx_destroy(&f);
        }
        free(rgba_tile);
    }

    /* 8. PR #71 review: soft glyph page quota overflow in a single frame & graceful skip when truly full. */
    {
        /* 8a. Default atlas (1024x1024, 2 layers x 2 arrays = 4 RGBA8 layers, soft quota = 2):
         *     draw 109 distinct 130..148 px color glyphs (> 2 full RGBA8 pages) in ONE single frame.
         *     Soft quota expands into unused layers so all 109 render cleanly with 0 warnings; afterwards
         *     user RGBA8 images can reclaim those extra glyph pages once the frame completes. */
        if (r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) {
            LnvTextLayout *ly_rows[9];
            LnvTextLayout *ly_last;
            unsigned char *big_img_px = NULL;
            LnvRender2DImage big_imgs[3];
            uint32_t ri;

            LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
            src.data = ttf_v1; src.data_size = sz_v1;
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_v1) == LNV_OK);
            t = r2d_target(&f, white, 1.0f);

            for (ri = 0u; ri < 9u; ++ri) {
                ly_rows[ri] = r2d_make_layout(eng1, col_v1, "R2dColrV1", "FLMNRQPWVUTG",
                                              130.0f + (float)ri * 2.0f, blue, 0u, 0u);
            }
            ly_last = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 148.0f, blue, 0u, 0u);

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            for (ri = 0u; ri < 9u; ++ri) {
                lnv_canvas_draw_text_layout(c, ly_rows[ri], lnv_vec2(0.0f, 0.0f));
            }
            lnv_canvas_draw_text_layout(c, ly_last, lnv_vec2(0.0f, 0.0f));
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);

            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(f.log.warnings, 0);
            LNV_CHECK_EQ_INT(stats.glyph_cache_misses, 109u);
            LNV_CHECK(stats.atlas_layers_used[1] >= 3u); /* expanded past 2-page soft quota */
            LNV_REQUIRE(r2d_readback(&f, px));
            /* The 109th glyph ('S', palette red) drawn last on top must be rendered cleanly. */
            LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 4000u);

            /* User RGBA8 images can now reclaim extra glyph pages (leaving >= 1 glyph page). */
            big_img_px = (unsigned char *)malloc(1020u * 1020u * 4u);
            LNV_REQUIRE(big_img_px != NULL);
            memset(big_img_px, 180, 1020u * 1020u * 4u);
            {
                LnvRender2DImageDesc bdesc;
                memset(&bdesc, 0, sizeof(bdesc));
                bdesc.size = (uint32_t)sizeof(bdesc);
                bdesc.width = 1020u;
                bdesc.height = 1020u;
                bdesc.format = LNV_RENDER2D_IMAGE_RGBA8;
                bdesc.pixels = big_img_px;
                memset(big_imgs, 0, sizeof(big_imgs));
                for (ri = 0u; ri < 3u; ++ri) {
                    LNV_CHECK_EQ_INT(lnv_render2d_image_create(f.r2d, &bdesc, &big_imgs[ri]), LNV_OK);
                }
                for (ri = 0u; ri < 3u; ++ri) lnv_render2d_image_destroy(f.r2d, big_imgs[ri]);
            }
            free(big_img_px);

            lnv_text_layout_destroy(ly_last);
            for (ri = 0u; ri < 9u; ++ri) lnv_text_layout_destroy(ly_rows[ri]);
            lnv_font_collection_release(col_v1);
            lnv_text_engine_destroy(eng1);
            r2d_fx_destroy(&f);
        }

        /* 8b. Tiny 1-layer RGBA8 atlas (256x256, 1 layer x 1 array):
         *     excess distinct color glyphs in one frame are skipped without failing the canvas,
         *     emitting at most 1 warning for the frame, while fitted & cached glyphs still draw. */
        memset(&rdesc, 0, sizeof(rdesc));
        rdesc.size = (uint32_t)sizeof(rdesc);
        rdesc.atlas_page_size = 256u;
        rdesc.atlas_layers = 1u;
        rdesc.atlas_max_arrays = 1u;
        if (r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, &rdesc, true)) {
            LnvTextLayout *ly_first, *ly_overflow;
            LNV_REQUIRE(lnv_text_engine_create(f.ctx, NULL, &eng1) == LNV_OK);
            src.data = ttf_v1; src.data_size = sz_v1;
            LNV_REQUIRE(lnv_font_collection_create(eng1, &fcd, &col_v1) == LNV_OK);
            t = r2d_target(&f, white, 1.0f);

            ly_first = r2d_make_layout(eng1, col_v1, "R2dColrV1", "S", 84.0f, blue, 0u, 0u);
            ly_overflow = r2d_make_layout(eng1, col_v1, "R2dColrV1", "FLMNRQPWVUTG", 84.0f, blue, 0u, 0u);

            LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_render2d_begin(f.r2d, &t, &c), LNV_OK);
            lnv_canvas_draw_text_layout(c, ly_first, lnv_vec2(4.0f, 4.0f));
            lnv_canvas_draw_text_layout(c, ly_overflow, lnv_vec2(200.0f, 0.0f));
            lnv_canvas_draw_text_layout(c, ly_first, lnv_vec2(32.0f, 32.0f)); /* cached hit after overflow */
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, c, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);

            lnv_render2d_stats(f.r2d, &stats);
            LNV_CHECK_EQ_INT(f.log.warnings, 1); /* at most 1 warning per frame despite multiple skipped glyphs */
            LNV_CHECK(stats.glyph_cache_misses >= 4u && stats.glyph_cache_misses < 13u);
            LNV_CHECK_EQ_INT(stats.glyph_cache_hits, 1u);
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(r2d_count_color_px(px, 210, 255, 0, 70, 0, 70) > 2000u);
            f.log.warnings = 0;

            lnv_text_layout_destroy(ly_overflow);
            lnv_text_layout_destroy(ly_first);
            lnv_font_collection_release(col_v1);
            lnv_text_engine_destroy(eng1);
            r2d_fx_destroy(&f);
        }
    }

    free(ttf_bombs);
    free(ttf_v0);
    free(ttf_v1);
}
#endif /* LNV_HAS_TEXT */

/* ---- YUV->RGB built-in video primitive (T4-MED-02 PR 1, RFC-0019 §2.5) ----------------------- */

static LnvGpuTexture r2d_make_plane_tex_(R2dFx *f, LnvGpuFormat fmt, uint32_t w, uint32_t h,
                                         const void *data, uint32_t row_pitch)
{
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuTexture tex = {0};
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = fmt;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    init.data = data;
    init.row_pitch = row_pitch;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(f->dev, &td, &init, &tex), LNV_OK);
    return tex;
}

static void r2d_rgb_to_yuv8_limited_(float r, float g, float b, float kr, float kb,
                                     uint8_t *oy, uint8_t *ou, uint8_t *ov)
{
    float kg = 1.0f - kr - kb;
    float y = kr * r + kg * g + kb * b;
    float cb = (b - y) / (2.0f * (1.0f - kb));
    float cr = (r - y) / (2.0f * (1.0f - kr));
    int yi = (int)floorf(16.0f + y * 219.0f + 0.5f);
    int ui = (int)floorf(128.0f + cb * 224.0f + 0.5f);
    int vi = (int)floorf(128.0f + cr * 224.0f + 0.5f);
    if (yi < 0) yi = 0; else if (yi > 255) yi = 255;
    if (ui < 0) ui = 0; else if (ui > 255) ui = 255;
    if (vi < 0) vi = 0; else if (vi > 255) vi = 255;
    *oy = (uint8_t)yi;
    *ou = (uint8_t)ui;
    *ov = (uint8_t)vi;
}

static void run_yuv(LnvGpuBackend backend)
{
    R2dFx f;
    static unsigned char px[R2D_SZ * R2D_SZ * 4u];
    LnvRender2DTarget tgt;
    LnvCanvas *cv = NULL;
    LnvGpuYuvFrame yf;

    if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

    /* 1. NV12 BT.709 Limited: 4 quadrants = Red, Green, Blue, White. */
    {
        uint8_t y_buf[16 * 16];
        uint8_t uv_buf[8 * 8 * 2];
        uint8_t yr, ur, vr, yg, ug, vg, yb, ub, vb, yw, uw, vw;
        uint32_t x, y;
        LnvGpuTexture ty, tuv;

        r2d_rgb_to_yuv8_limited_(1.0f, 0.0f, 0.0f, 0.2126f, 0.0722f, &yr, &ur, &vr);
        r2d_rgb_to_yuv8_limited_(0.0f, 1.0f, 0.0f, 0.2126f, 0.0722f, &yg, &ug, &vg);
        r2d_rgb_to_yuv8_limited_(0.0f, 0.0f, 1.0f, 0.2126f, 0.0722f, &yb, &ub, &vb);
        r2d_rgb_to_yuv8_limited_(1.0f, 1.0f, 1.0f, 0.2126f, 0.0722f, &yw, &uw, &vw);

        for (y = 0u; y < 16u; ++y) {
            for (x = 0u; x < 16u; ++x) {
                uint8_t yv = (y < 8u) ? ((x < 8u) ? yr : yg) : ((x < 8u) ? yb : yw);
                y_buf[y * 16u + x] = yv;
            }
        }
        for (y = 0u; y < 8u; ++y) {
            for (x = 0u; x < 8u; ++x) {
                uint8_t u = (y < 4u) ? ((x < 4u) ? ur : ug) : ((x < 4u) ? ub : uw);
                uint8_t v = (y < 4u) ? ((x < 4u) ? vr : vg) : ((x < 4u) ? vb : vw);
                uv_buf[(y * 8u + x) * 2u + 0u] = u;
                uv_buf[(y * 8u + x) * 2u + 1u] = v;
            }
        }
        ty = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 16u, 16u, y_buf, 16u);
        tuv = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_RG8_UNORM, 8u, 8u, uv_buf, 16u);

        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.planes[0] = ty;
        yf.planes[1] = tuv;
        yf.plane_count = 2u;
        yf.layout = LNV_YUV_LAYOUT_NV12;
        yf.color_space.matrix = LNV_COLOR_MATRIX_BT709;
        yf.color_space.range = LNV_COLOR_RANGE_LIMITED;
        yf.width = 16u;
        yf.height = 16u;

        tgt = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &cv) == LNV_OK);
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 64.0f, 64.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, cv, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));

        CHECK_PX_TOL(px, 16u, 16u, 255, 0, 0, 255, 3);
        CHECK_PX_TOL(px, 48u, 16u, 0, 255, 0, 255, 3);
        CHECK_PX_TOL(px, 16u, 48u, 0, 0, 255, 255, 3);
        CHECK_PX_TOL(px, 48u, 48u, 255, 255, 255, 255, 2);

        /* Steady-state zero allocation check: repeat identical YUV draw after warmup. */
        {
            LnvAllocStats st_before, st_after;
            lnv_tracking_allocator_stats(&f.tracker, &st_before);
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &cv) == LNV_OK);
            lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 64.0f, 64.0f),
                                lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
            LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, cv, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_OK);
            lnv_tracking_allocator_stats(&f.tracker, &st_after);
            LNV_CHECK_EQ_INT(st_after.total_count, st_before.total_count);
            LNV_CHECK_EQ_INT(st_after.live_bytes, st_before.live_bytes);
        }

        lnv_gpu_texture_destroy(f.dev, ty);
        lnv_gpu_texture_destroy(f.dev, tuv);
    }

    /* 2. BT.601 vs BT.709 vs BT.2020 NCL + Limited vs Full range comparison. */
    {
        uint8_t y_const[4 * 4];
        uint8_t uv_const[2 * 2 * 2];
        uint8_t y_low[4 * 4];
        uint8_t uv_mid[2 * 2 * 2];
        LnvGpuTexture ty_c, tuv_c, ty_l, tuv_m;
        int g601, g709;

        memset(y_const, 150u, sizeof(y_const));
        for (uint32_t k = 0u; k < 4u; ++k) {
            uv_const[k * 2u + 0u] = 90u;
            uv_const[k * 2u + 1u] = 200u;
            uv_mid[k * 2u + 0u] = 128u;
            uv_mid[k * 2u + 1u] = 128u;
        }
        memset(y_low, 16u, sizeof(y_low));

        ty_c = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 4u, 4u, y_const, 4u);
        tuv_c = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_RG8_UNORM, 2u, 2u, uv_const, 4u);
        ty_l = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 4u, 4u, y_low, 4u);
        tuv_m = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_RG8_UNORM, 2u, 2u, uv_mid, 4u);

        tgt = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &cv) == LNV_OK);

        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.planes[0] = ty_c;
        yf.planes[1] = tuv_c;
        yf.plane_count = 2u;
        yf.layout = LNV_YUV_LAYOUT_NV12;
        yf.width = 4u;
        yf.height = 4u;

        yf.color_space.matrix = LNV_COLOR_MATRIX_BT601;
        yf.color_space.range = LNV_COLOR_RANGE_LIMITED;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);

        yf.color_space.matrix = LNV_COLOR_MATRIX_BT709;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(32.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);

        yf.color_space.matrix = LNV_COLOR_MATRIX_BT2020_NCL;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(64.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);

        /* Limited black (Y=16 -> 0) vs Full dark gray (Y=16 -> ~16). */
        yf.planes[0] = ty_l;
        yf.planes[1] = tuv_m;
        yf.color_space.matrix = LNV_COLOR_MATRIX_BT709;
        yf.color_space.range = LNV_COLOR_RANGE_LIMITED;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 32.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);

        yf.color_space.range = LNV_COLOR_RANGE_FULL;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(32.0f, 32.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);

        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, cv, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));

        /* Y=(150-16)/219=0.6119, Cb=(90-128)/224=-0.1696, Cr=(200-128)/224=0.3214:
         * BT.601 G = 0.6119 - 0.3441*(-0.1696) - 0.7141*(0.3214) = 0.4407 -> ~112
         * BT.709 G = 0.6119 - 0.1873*(-0.1696) - 0.4681*(0.3214) = 0.4932 -> ~126
         * BT.2020 G = 0.6119 - 0.1646*(-0.1696) - 0.5714*(0.3214) = 0.4562 -> ~116 */
        CHECK_PX_TOL(px, 16u, 16u, 255, 112, 79, 255, 3);
        CHECK_PX_TOL(px, 48u, 16u, 255, 126, 76, 255, 3);
        CHECK_PX_TOL(px, 80u, 16u, 255, 116, 75, 255, 3);
        g601 = (int)px[(16u * R2D_SZ + 16u) * 4u + 1u];
        g709 = (int)px[(16u * R2D_SZ + 48u) * 4u + 1u];
        LNV_CHECK(g709 - g601 >= 10);

        CHECK_PX_TOL(px, 16u, 48u, 0, 0, 0, 255, 1);
        CHECK_PX_TOL(px, 48u, 48u, 16, 16, 16, 255, 1);

        lnv_gpu_texture_destroy(f.dev, ty_c);
        lnv_gpu_texture_destroy(f.dev, tuv_c);
        lnv_gpu_texture_destroy(f.dev, ty_l);
        lnv_gpu_texture_destroy(f.dev, tuv_m);
    }

    /* 3. 10-bit layouts (P010 top-10-bit & I420_10LE low-10-bit) + 3-plane I420/I422/I444 + RGBA8. */
    {
        uint16_t p010_y[4 * 4], p010_uv[2 * 2 * 2];
        uint16_t le10_y[4 * 4], le10_u[2 * 2], le10_v[2 * 2];
        uint8_t p8_y[4 * 4], p8_u[4 * 4], p8_v[4 * 4];
        uint8_t rgba_px[4 * 4 * 4];
        LnvGpuTexture tp0_y, tp0_uv, tle_y, tle_u, tle_v, t8_y, t8_u, t8_v, trgba;
        uint32_t k;

        /* P010 studio white (Y=940<<6, U=V=512<<6) must decode to exact (255,255,255). */
        for (k = 0u; k < 16u; ++k) p010_y[k] = (uint16_t)(940u << 6);
        for (k = 0u; k < 4u; ++k) {
            p010_uv[k * 2u + 0u] = (uint16_t)(512u << 6);
            p010_uv[k * 2u + 1u] = (uint16_t)(512u << 6);
        }
        /* I420_10LE pure blue BT.709 Limited: Y=64+0.0722*876=127, U=512+0.5*896=960, V=512-0.0722/(2*0.7874)*896=471. */
        for (k = 0u; k < 16u; ++k) le10_y[k] = 127u;
        for (k = 0u; k < 4u; ++k) {
            le10_u[k] = 960u;
            le10_v[k] = 471u;
        }
        /* I444 pure green BT.709 Limited. */
        {
            uint8_t yg, ug, vg;
            r2d_rgb_to_yuv8_limited_(0.0f, 1.0f, 0.0f, 0.2126f, 0.0722f, &yg, &ug, &vg);
            memset(p8_y, yg, sizeof(p8_y));
            memset(p8_u, ug, sizeof(p8_u));
            memset(p8_v, vg, sizeof(p8_v));
        }
        for (k = 0u; k < 16u; ++k) {
            rgba_px[k * 4u + 0u] = 40u;
            rgba_px[k * 4u + 1u] = 180u;
            rgba_px[k * 4u + 2u] = 220u;
            rgba_px[k * 4u + 3u] = 255u;
        }

        tp0_y = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R16_UNORM, 4u, 4u, p010_y, 8u);
        tp0_uv = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_RG16_UNORM, 2u, 2u, p010_uv, 8u);
        tle_y = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R16_UNORM, 4u, 4u, le10_y, 8u);
        tle_u = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R16_UNORM, 2u, 2u, le10_u, 4u);
        tle_v = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R16_UNORM, 2u, 2u, le10_v, 4u);
        t8_y = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 4u, 4u, p8_y, 4u);
        t8_u = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 4u, 4u, p8_u, 4u);
        t8_v = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 4u, 4u, p8_v, 4u);
        trgba = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_RGBA8_UNORM, 4u, 4u, rgba_px, 16u);

        tgt = r2d_target(&f, lnv_color8(0, 0, 0, 255), 1.0f);
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &cv) == LNV_OK);

        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.width = 4u;
        yf.height = 4u;
        yf.color_space.matrix = LNV_COLOR_MATRIX_BT709;
        yf.color_space.range = LNV_COLOR_RANGE_LIMITED;

        yf.layout = LNV_YUV_LAYOUT_P010;
        yf.plane_count = 2u;
        yf.planes[0] = tp0_y;
        yf.planes[1] = tp0_uv;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);

        yf.layout = LNV_YUV_LAYOUT_I420_10LE;
        yf.plane_count = 3u;
        yf.planes[0] = tle_y;
        yf.planes[1] = tle_u;
        yf.planes[2] = tle_v;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(32.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);

        yf.layout = LNV_YUV_LAYOUT_I444;
        yf.plane_count = 3u;
        yf.planes[0] = t8_y;
        yf.planes[1] = t8_u;
        yf.planes[2] = t8_v;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(64.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);

        yf.layout = LNV_YUV_LAYOUT_RGBA8;
        yf.plane_count = 1u;
        yf.planes[0] = trgba;
        yf.planes[1].id = 0u;
        yf.planes[2].id = 0u;
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(96.0f, 0.0f, 32.0f, 32.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);

        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, cv, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));

        CHECK_PX_TOL(px, 16u, 16u, 255, 255, 255, 255, 1);
        CHECK_PX_TOL(px, 48u, 16u, 0, 0, 255, 255, 3);
        CHECK_PX_TOL(px, 80u, 16u, 0, 255, 0, 255, 3);
        CHECK_PX_TOL(px, 112u, 16u, 40, 180, 220, 255, 1);

        lnv_gpu_texture_destroy(f.dev, tp0_y);
        lnv_gpu_texture_destroy(f.dev, tp0_uv);
        lnv_gpu_texture_destroy(f.dev, tle_y);
        lnv_gpu_texture_destroy(f.dev, tle_u);
        lnv_gpu_texture_destroy(f.dev, tle_v);
        lnv_gpu_texture_destroy(f.dev, t8_y);
        lnv_gpu_texture_destroy(f.dev, t8_u);
        lnv_gpu_texture_destroy(f.dev, t8_v);
        lnv_gpu_texture_destroy(f.dev, trgba);
    }

    /* 4. Padded-border 0.5-texel chroma/luma anti-bleed + rounded-rect SDF clip (RFC-0019 §2.5). */
    {
        uint8_t y_pad[32 * 32];
        uint8_t uv_pad[16 * 16 * 2];
        LnvGpuTexture ty, tuv;
        uint32_t x, y;

        /* Fill entire 32x32 / 16x16 backing textures with (Y=0, U=0, V=0) green/dark padding garbage. */
        memset(y_pad, 0u, sizeof(y_pad));
        memset(uv_pad, 0u, sizeof(uv_pad));
        /* Visible [0..15, 0..15] is pure Limited white (Y=235, U=128, V=128). */
        for (y = 0u; y < 16u; ++y) {
            for (x = 0u; x < 16u; ++x) y_pad[y * 32u + x] = 235u;
        }
        for (y = 0u; y < 8u; ++y) {
            for (x = 0u; x < 8u; ++x) {
                uv_pad[(y * 16u + x) * 2u + 0u] = 128u;
                uv_pad[(y * 16u + x) * 2u + 1u] = 128u;
            }
        }
        ty = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_R8_UNORM, 32u, 32u, y_pad, 32u);
        tuv = r2d_make_plane_tex_(&f, LNV_GPU_FORMAT_RG8_UNORM, 16u, 16u, uv_pad, 32u);

        memset(&yf, 0, sizeof(yf));
        yf.size = (uint32_t)sizeof(yf);
        yf.planes[0] = ty;
        yf.planes[1] = tuv;
        yf.plane_count = 2u;
        yf.layout = LNV_YUV_LAYOUT_NV12;
        yf.color_space.matrix = LNV_COLOR_MATRIX_BT709;
        yf.color_space.range = LNV_COLOR_RANGE_LIMITED;
        yf.width = 16u;
        yf.height = 16u;

        tgt = r2d_target(&f, lnv_color8(20, 30, 40, 255), 1.0f);
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &cv) == LNV_OK);
        /* Left 64x64: unclipped linear upscale verifying zero bleed at bottom/right border. */
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 64.0f, 64.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        /* Right 64x64: clipped by rounded rect r=20 so corners stay clear color. */
        lnv_canvas_push_clip_rounded_rect(cv, lnv_rect(64.0f, 0.0f, 64.0f, 64.0f), lnv_corner_radii(20.0f));
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(64.0f, 0.0f, 64.0f, 64.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        lnv_canvas_pop(cv);
        LNV_CHECK_EQ_INT(lnv_render2d_end(f.r2d, cv, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
        LNV_REQUIRE(r2d_readback(&f, px));

        /* Every edge of the upscaled crop must be pure white (zero green bleed from padding). */
        CHECK_PX_TOL(px, 0u, 0u, 255, 255, 255, 255, 1);
        CHECK_PX_TOL(px, 63u, 32u, 255, 255, 255, 255, 1);
        CHECK_PX_TOL(px, 32u, 63u, 255, 255, 255, 255, 1);
        CHECK_PX_TOL(px, 63u, 63u, 255, 255, 255, 255, 1);
        /* Clipped quad: center white, rounded corner background clear color. */
        CHECK_PX_TOL(px, 96u, 32u, 255, 255, 255, 255, 1);
        CHECK_PX_TOL(px, 65u, 1u, 20, 30, 40, 255, 1);

        /* 5. Negative validation + stale handle checks. */
        lnv_gpu_texture_destroy(f.dev, ty);
        lnv_gpu_texture_destroy(f.dev, tuv);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &cv) == LNV_OK);
        lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 16.0f, 16.0f),
                            lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
        LNV_CHECK_EQ_INT(lnv_canvas_error(cv), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_EQ_INT(r2d_end(f.r2d, cv), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_OK);
    }

    r2d_fx_destroy(&f);
}

/* ---- T5-QA-01 audit regressions (08-render2d #1..#5, 28#10, 28#21, 28#22, 28#33) ------------ */

static void run_qa_audit_regressions(LnvGpuBackend backend)
{
    /* 1. [08#4 / 28#21] lnv_render2d_create OOM sweep must never free grad_hash_slots with size=0. */
    {
        LnvTrackingAllocator ta;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        int64_t step;

        lnv_tracking_allocator_init(&ta, lnv_default_allocator());
        cd.allocator = &ta.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        dd.backend = backend;
        dd.flags = r2d_device_flags(backend);
        if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK) {
            if (backend == LNV_GPU_BACKEND_VULKAN && r2d_env_set("LNV_TEST_VK_OPTIONAL")) {
                lnv_context_destroy(ctx);
                lnv_tracking_allocator_destroy(&ta);
                return;
            }
            LNV_REQUIRE(dev != NULL);
        }

        for (step = 0; step < 24; ++step) {
            LnvRender2D *r2d = NULL;
            LnvResult rr;
            lnv_tracking_allocator_fail_after(&ta, step);
            rr = lnv_render2d_create(dev, NULL, &r2d);
            lnv_tracking_allocator_fail_after(&ta, -1);
            if (rr == LNV_OK) {
                lnv_render2d_destroy(r2d);
                break;
            }
            LNV_CHECK(r2d == NULL);
        }

        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        {
            LnvAllocStats st;
            lnv_tracking_allocator_stats(&ta, &st);
            LNV_CHECK_EQ_U64(st.live_count, 0u);
        }
        lnv_tracking_allocator_destroy(&ta);
    }

    /* 2. [08#1, 08#2, 08#3/28#22, 08#5, 28#10, 28#33] Render2D runtime regressions. */
    {
        R2dFx f;
        unsigned char px[R2D_SZ * R2D_PITCH];
        LnvRender2DTarget tgt;
        LnvCanvas *c = NULL;
        LnvPaint red = lnv_paint_solid(lnv_color8(255u, 0u, 0u, 255u));
        LnvPaint green = lnv_paint_solid(lnv_color8(0u, 255u, 0u, 255u));

        if (!r2d_fx_init_ex(&f, backend, LNV_GPU_FORMAT_RGBA8_UNORM, NULL, true)) return;

        memset(&tgt, 0, sizeof(tgt));
        tgt.size = (uint32_t)sizeof(tgt);
        tgt.texture = f.rt;
        tgt.content_scale = 1.0f;
        tgt.load = LNV_GPU_LOAD_CLEAR;
        tgt.clear_color = lnv_color8(0u, 0u, 0u, 255u);

        /* 2a. [08#1] Discarding an empty clip-path pass then drawing in pass 0 must not crash/corrupt. */
        {
            LnvPathVerb verbs[4] = {LNV_PATH_MOVE_TO, LNV_PATH_LINE_TO, LNV_PATH_LINE_TO, LNV_PATH_CLOSE};
            LnvVec2 pts[3] = {lnv_vec2(8.0f, 8.0f), lnv_vec2(48.0f, 8.0f), lnv_vec2(28.0f, 48.0f)};
            LnvPathData tri;
            memset(&tri, 0, sizeof(tri));
            tri.verbs = verbs;
            tri.verb_count = 4u;
            tri.points = pts;
            tri.point_count = 3u;

            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &c) == LNV_OK);
            lnv_canvas_push_clip_path(c, &tri, LNV_FILL_NONZERO);
            lnv_canvas_pop(c);
            lnv_canvas_fill_rect(c, lnv_rect(0.0f, 0.0f, 64.0f, 64.0f), &red);
            LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(px[32u * R2D_PITCH + 32u * 4u + 0u] > 240u);
            LNV_CHECK(px[32u * R2D_PITCH + 32u * 4u + 1u] < 15u);
        }

        /* 2b. [08#2] Destroying a dedicated image while canvas is open must defer GPU texture destroy
           until after lnv_render2d_end submits. */
        {
            unsigned char gbuf[32u * 32u * 4u];
            LnvRender2DImageDesc id;
            LnvRender2DImage img = {0u};
            uint32_t k;
            for (k = 0u; k < 32u * 32u; ++k) {
                gbuf[k * 4u + 0u] = 0u;
                gbuf[k * 4u + 1u] = 255u;
                gbuf[k * 4u + 2u] = 0u;
                gbuf[k * 4u + 3u] = 255u;
            }
            memset(&id, 0, sizeof(id));
            id.size = (uint32_t)sizeof(id);
            id.width = 32u;
            id.height = 32u;
            id.format = LNV_RENDER2D_IMAGE_RGBA8;
            id.flags = LNV_RENDER2D_IMAGE_DEDICATED;
            id.pixels = gbuf;
            id.row_pitch = 32u * 4u;
            LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &id, &img) == LNV_OK);

            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &c) == LNV_OK);
            lnv_canvas_draw_image(c, img, NULL, lnv_rect(0.0f, 0.0f, 32.0f, 32.0f),
                                  lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
            lnv_render2d_image_destroy(f.r2d, img);
            LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(px[16u * R2D_PITCH + 16u * 4u + 1u] > 240u);
        }

        /* 2c. [08#5] Huge finite clip rect (-1e20..1e20) and huge axis-aligned line width must clamp
           safely without float-to-int UB or x86 INT64_MIN empty-scissor collapse. */
        {
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &c) == LNV_OK);
            lnv_canvas_push_clip_rect(c, lnv_rect(-1e20f, -1e20f, 2e20f, 2e20f));
            lnv_canvas_fill_rect(c, lnv_rect(10.0f, 10.0f, 50.0f, 50.0f), &green);
            lnv_canvas_pop(c);
            {
                LnvStroke big_s;
                memset(&big_s, 0, sizeof(big_s));
                big_s.width = 1e20f;
                lnv_canvas_stroke_line(c, lnv_vec2(0.0f, 100.0f), lnv_vec2(100.0f, 100.0f), &big_s, &red);
            }
            LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_REQUIRE(r2d_readback(&f, px));
            /* Pixel (30,30) was drawn inside the huge clip rect (and covered by huge line? Wait: draw line first or check clip separately). */
        }
        {
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &c) == LNV_OK);
            lnv_canvas_push_clip_rect(c, lnv_rect(-1e20f, -1e20f, 2e20f, 2e20f));
            lnv_canvas_fill_rect(c, lnv_rect(10.0f, 10.0f, 50.0f, 50.0f), &green);
            lnv_canvas_pop(c);
            LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_REQUIRE(r2d_readback(&f, px));
            LNV_CHECK(px[30u * R2D_PITCH + 30u * 4u + 1u] > 240u);
        }

#if defined(LNV_TEST_RENDER2D_INTERNAL)
        /* 2d. [08#3 / 28#22] Device recovery OOM inside lnv_r2d_atlas_on_recovery_ must NOT commit
           r->device_gen early so the next lnv_render2d_begin retries recovery cleanly. */
        {
            unsigned char p4[4u * 4u * 4u];
            LnvRender2DImageDesc id;
            LnvRender2DImage img = {0u};
            LnvResult br;
            uint64_t new_gen;
            memset(p4, 0xFF, sizeof(p4));
            memset(&id, 0, sizeof(id));
            id.size = (uint32_t)sizeof(id);
            id.width = 4u;
            id.height = 4u;
            id.format = LNV_RENDER2D_IMAGE_RGBA8;
            id.pixels = p4;
            id.row_pitch = 16u;
            LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &id, &img) == LNV_OK);

            LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_device_simulate_loss(f.dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_device_recover(f.dev) == LNV_OK);
            new_gen = lnv_gpu_device_generation(f.dev);

            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            lnv_tracking_allocator_fail_after(&f.tracker, 0);
            br = lnv_render2d_begin(f.r2d, &tgt, &c);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            LNV_CHECK_EQ_INT(br, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK(f.r2d->device_gen != new_gen);

            LNV_CHECK_OK(lnv_render2d_begin(f.r2d, &tgt, &c));
            LNV_CHECK_EQ_U64(f.r2d->device_gen, new_gen);
            LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            lnv_render2d_image_destroy(f.r2d, img);
        }

        /* 2e. [28#10] r2d_page_try_alloc OOM rollback when free_count == free_cap must preserve exact
           free area with zero overlapping free rects. */
        {
            unsigned char pbig[96u * 96u * 4u];
            LnvRender2DImageDesc id;
            LnvRender2DImage imgs[32];
            uint32_t icnt = 0u, i, j;
            LnvR2dAtlasPage_ *p = &f.r2d->atlases[1].arrays[0].pages[0];
            uint64_t area_before = 0u, area_after = 0u;
            LnvRender2DImage extra = {0u};
            LnvResult cr;

            memset(pbig, 0xCC, sizeof(pbig));
            memset(&id, 0, sizeof(id));
            id.size = (uint32_t)sizeof(id);
            id.format = LNV_RENDER2D_IMAGE_RGBA8;
            id.pixels = pbig;

            /* Vary sizes in 5-px steps so every split leaves rects >= 5 px wide/tall while driving
               free_count to free_cap. */
            while (p->free_count < p->free_cap && icnt < 32u) {
                id.width = 7u + (icnt % 12u) * 5u;
                id.height = 7u + icnt * 5u;
                id.row_pitch = id.width * 4u;
                LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &id, &imgs[icnt]) == LNV_OK);
                icnt++;
            }
            LNV_REQUIRE(p->free_count == p->free_cap);
            for (i = 0u; i < p->free_count; ++i) {
                area_before += (uint64_t)p->free_rects[i].w * (uint64_t)p->free_rects[i].h;
            }
            /* Pick 1x1 (3x3 with border), strictly smaller in both dimensions than every free rect
               (>= 6px), so both s0 and s1 are non-empty and s1 MUST trigger realloc in r2d_page_try_alloc. */
            id.width = 1u;
            id.height = 1u;
            id.row_pitch = 4u;
            lnv_tracking_allocator_fail_after(&f.tracker, 0);
            cr = lnv_render2d_image_create(f.r2d, &id, &extra);
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            LNV_CHECK_EQ_INT(cr, LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_U64(extra.id, 0u);
            for (i = 0u; i < p->free_count; ++i) {
                area_after += (uint64_t)p->free_rects[i].w * (uint64_t)p->free_rects[i].h;
                for (j = i + 1u; j < p->free_count; ++j) {
                    const LnvR2dFreeRect_ *a = &p->free_rects[i];
                    const LnvR2dFreeRect_ *b = &p->free_rects[j];
                    bool overlap = ((uint32_t)a->x < (uint32_t)b->x + b->w) &&
                                   ((uint32_t)b->x < (uint32_t)a->x + a->w) &&
                                   ((uint32_t)a->y < (uint32_t)b->y + b->h) &&
                                   ((uint32_t)b->y < (uint32_t)a->y + a->h);
                    LNV_CHECK(!overlap);
                }
            }
            LNV_CHECK_EQ_U64(area_after, area_before);
            for (i = 0u; i < icnt; ++i) lnv_render2d_image_destroy(f.r2d, imgs[i]);
        }

        /* 2f. [28#33] Destroying in-flight atlas images when pending_frees realloc OOMs must still
           allow the page to reset live_allocs to 0 once the in-flight frame finishes. */
        {
            unsigned char p4[4u * 4u * 4u];
            LnvRender2DImageDesc id;
            LnvRender2DImage imgs[24];
            uint32_t i;
            LnvR2dAtlasPage_ *p = &f.r2d->atlases[1].arrays[0].pages[0];

            LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
            lnv_r2d_atlas_reclaim_retired_(f.r2d);
            LNV_REQUIRE(p->live_allocs == 0u);

            memset(p4, 0xAA, sizeof(p4));
            memset(&id, 0, sizeof(id));
            id.size = (uint32_t)sizeof(id);
            id.width = 4u;
            id.height = 4u;
            id.format = LNV_RENDER2D_IMAGE_RGBA8;
            id.pixels = p4;
            id.row_pitch = 16u;
            for (i = 0u; i < 24u; ++i) {
                LNV_REQUIRE(lnv_render2d_image_create(f.r2d, &id, &imgs[i]) == LNV_OK);
            }
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_render2d_begin(f.r2d, &tgt, &c) == LNV_OK);
            for (i = 0u; i < 24u; ++i) {
                lnv_canvas_draw_image(c, imgs[i], NULL, lnv_rect((float)(i * 4u), 0.0f, 4.0f, 4.0f),
                                      lnv_color8(255u, 255u, 255u, 255u), LNV_CANVAS_SAMPLING_LINEAR);
            }
            LNV_CHECK_OK(lnv_render2d_end(f.r2d, c, NULL));
            /* Destroy all 24 in-flight images while allocator fails (pending_frees cannot grow). */
            lnv_tracking_allocator_fail_after(&f.tracker, 0);
            for (i = 0u; i < 24u; ++i) {
                lnv_render2d_image_destroy(f.r2d, imgs[i]);
            }
            lnv_tracking_allocator_fail_after(&f.tracker, -1);
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
            lnv_r2d_atlas_reclaim_retired_(f.r2d);
            LNV_CHECK_EQ_U64(p->live_allocs, 0u);
        }
#endif

        r2d_fx_destroy(&f);
    }

    /* A8: LnvRender2DStats output size versioning (smaller clamps, larger writes back sizeof). */
    {
        typedef struct GrownStats_ {
            LnvRender2DStats base;
            uint64_t canary;
        } GrownStats_;
        struct {
            uint32_t size;
            uint32_t batches;
            uint32_t canary;
        } small_st;
        GrownStats_ grown;

        small_st.size = 8u;
        small_st.batches = 0x12345678u;
        small_st.canary = 0xA5A5A5A5u;
        lnv_render2d_stats(NULL, (LnvRender2DStats *)&small_st);
        LNV_CHECK_EQ_U64(small_st.size, 8u);
        LNV_CHECK_EQ_U64(small_st.batches, 0u);
        LNV_CHECK_EQ_U64(small_st.canary, 0xA5A5A5A5u);

        memset(&grown, 0, sizeof(grown));
        grown.base.size = (uint32_t)sizeof(grown);
        grown.base.batches = 99u;
        grown.canary = UINT64_C(0xDEADBEEFCAFEBABE);
        lnv_render2d_stats(NULL, &grown.base);
        LNV_CHECK_EQ_U64(grown.base.size, (uint64_t)sizeof(LnvRender2DStats));
        LNV_CHECK_EQ_U64(grown.base.batches, 0u);
        LNV_CHECK_EQ_U64(grown.canary, UINT64_C(0xDEADBEEFCAFEBABE));
    }
}

/* ---- Suite registration per compiled backend ------------------------------------------------- */

#if defined(LNV_HAS_TEXT)
#  define R2D_DEFINE_GLYPHS_FN(name, backend_enum)                                  \
     static void r2d_##name##_glyphs(void) { run_glyphs(backend_enum); }            \
     static void r2d_##name##_text_decorations(void) { run_text_decorations(backend_enum); } \
     static void r2d_##name##_wavy_cache(void) { run_wavy_cache(backend_enum); } \
     static void r2d_##name##_color_glyphs(void) { run_color_glyphs(backend_enum); }
#  define R2D_REGISTER_GLYPHS_ENTRY(name)                                           \
     {"render2d." #name ".glyphs", r2d_##name##_glyphs},                            \
     {"render2d." #name ".text_decorations", r2d_##name##_text_decorations},        \
     {"render2d." #name ".wavy_cache", r2d_##name##_wavy_cache},                    \
     {"render2d." #name ".color_glyphs", r2d_##name##_color_glyphs},
#else
#  define R2D_DEFINE_GLYPHS_FN(name, backend_enum)
#  define R2D_REGISTER_GLYPHS_ENTRY(name)
#endif

#define DEFINE_R2D_SUITE(name, backend_enum)                                          \
    static void r2d_##name##_validate(void) { run_validate(backend_enum); }           \
    static void r2d_##name##_primitives(void) { run_primitives(backend_enum); }       \
    static void r2d_##name##_inset_shadow(void) { run_inset_shadow(backend_enum); }   \
    static void r2d_##name##_snapping(void) { run_pixel_snapping(backend_enum); }     \
    static void r2d_##name##_gradients(void) { run_gradients(backend_enum); }         \
    static void r2d_##name##_clip_blend(void) { run_clip_and_blend(backend_enum); }   \
    static void r2d_##name##_batch_alloc(void) { run_batch_and_zero_alloc(backend_enum); } \
    static void r2d_##name##_device_loss(void) { run_device_loss(backend_enum); }     \
    static void r2d_##name##_images(void) { run_images(backend_enum); }               \
    static void r2d_##name##_atlas_limits(void) { run_atlas_limits_and_recovery(backend_enum); } \
    static void r2d_##name##_frame_reclaim(void) { run_frame_reclaim_ki040(backend_enum); } \
    static void r2d_##name##_layers_clips(void) { run_layers_and_nested_clips(backend_enum); } \
    static void r2d_##name##_path_props(void) { run_path_tessellation_properties(); } \
    static void r2d_##name##_paths_clip(void) { run_paths_and_clip_path(backend_enum); } \
    static void r2d_##name##_pool_reclaim(void) { run_layer_pool_reclaim(backend_enum); } \
    static void r2d_##name##_custom_sh(void) { run_custom_shaders(backend_enum); }    \
    static void r2d_##name##_path_followups(void) { run_path_followups(backend_enum); } \
    static void r2d_##name##_yuv(void) { run_yuv(backend_enum); }                     \
    static void r2d_##name##_qa_audit(void) { run_qa_audit_regressions(backend_enum); } \
    R2D_DEFINE_GLYPHS_FN(name, backend_enum)                                          \
    LNV_TEST_SUITE(render2d_##name) = {                                               \
        {"render2d." #name ".validate", r2d_##name##_validate},                       \
        {"render2d." #name ".primitives", r2d_##name##_primitives},                   \
        {"render2d." #name ".inset_shadow", r2d_##name##_inset_shadow},               \
        {"render2d." #name ".pixel_snapping", r2d_##name##_snapping},                 \
        {"render2d." #name ".gradients", r2d_##name##_gradients},                     \
        {"render2d." #name ".clip_and_blend", r2d_##name##_clip_blend},               \
        {"render2d." #name ".batch_and_zero_alloc", r2d_##name##_batch_alloc},        \
        {"render2d." #name ".device_loss", r2d_##name##_device_loss},                 \
        {"render2d." #name ".images", r2d_##name##_images},                           \
        {"render2d." #name ".atlas_limits_recovery", r2d_##name##_atlas_limits},      \
        {"render2d." #name ".frame_reclaim", r2d_##name##_frame_reclaim},             \
        {"render2d." #name ".layers_and_nested_clips", r2d_##name##_layers_clips},    \
        {"render2d." #name ".path_tessellation_properties", r2d_##name##_path_props}, \
        {"render2d." #name ".paths_and_clip_path", r2d_##name##_paths_clip},          \
        {"render2d." #name ".layer_pool_reclaim", r2d_##name##_pool_reclaim},         \
        {"render2d." #name ".custom_shaders", r2d_##name##_custom_sh},                \
        {"render2d." #name ".path_followups", r2d_##name##_path_followups},           \
        {"render2d." #name ".yuv", r2d_##name##_yuv},                                 \
        {"render2d." #name ".qa_audit_regressions", r2d_##name##_qa_audit},           \
        R2D_REGISTER_GLYPHS_ENTRY(name)                                               \
    };                                                                                \
    LNV_TEST_SUITE_COUNT(render2d_##name);

#if defined(LNV_TEST_D3D11)
DEFINE_R2D_SUITE(d3d11, LNV_GPU_BACKEND_D3D11)
#endif
#if defined(LNV_TEST_D3D12)
DEFINE_R2D_SUITE(d3d12, LNV_GPU_BACKEND_D3D12)
#endif
#if defined(LNV_TEST_VULKAN)
DEFINE_R2D_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN)
#endif
#if defined(LNV_TEST_METAL)
DEFINE_R2D_SUITE(metal, LNV_GPU_BACKEND_METAL)
#endif
