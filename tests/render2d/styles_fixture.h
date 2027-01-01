/*
 * What the tests of shapes, styles and blend modes share: a device, a target that is read back, and coverage of polygons computed
 * here (T6-FX-06, RFC-0029 §5).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TEST_STYLES_FIXTURE_H
#define LUNIVECT_TEST_STYLES_FIXTURE_H

#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render2d.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Rounds of a test with random drawings: fewer in a Debug build and with a sanitizer, where a device in software takes minutes. */
#if defined(__has_feature)
#  if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#    define SF_SLOW 1
#  endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || !defined(NDEBUG)
#  undef SF_SLOW
#  define SF_SLOW 1
#endif
#if defined(SF_SLOW)
#  define SF_ROUNDS(all, few) (few)
#else
#  define SF_ROUNDS(all, few) (all)
#endif

#if !defined(SF_W)
#  define SF_W 160
#  define SF_H 120
#  define SF_PITCH 768u     /* 160 * 4 rounded up to LNV_GPU_COPY_PITCH_ALIGNMENT (256) */
#endif

typedef struct SfFx {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvLogSink sink;
    int warnings;
    char last[256];
    LnvGpuDevice *dev;
    LnvRender2D *r2d;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
    LnvGpuLoadOp load;
    unsigned char *px;    /* SF_PITCH * SF_H, the last read-back */
} SfFx;

static void sf_log(void *user, const LnvLogRecord *rec)
{
    SfFx *f = (SfFx *)user;
    if (rec->message == NULL || strncmp(rec->message, "LNV_ERR_", 8) == 0 || rec->level < LNV_LOG_WARN) return;
    f->warnings++;
    snprintf(f->last, sizeof(f->last), "%s", rec->message);
}

/* Built with LNV_RENDER2D_FILTERS=OFF: what has filters in it is not drawn, and tests of that have nothing to look at. */
static inline bool sf_has_filters(void)
{
#if defined(LNV_RENDER2D_HAS_FILTERS) && !LNV_RENDER2D_HAS_FILTERS
    return false;
#else
    return true;
#endif
}

static bool sf_env(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t sf_flags(LnvGpuBackend b)
{
    uint32_t f = LNV_GPU_DEVICE_DEBUG;
    if (b == LNV_GPU_BACKEND_D3D11 && !sf_env("LNV_TEST_D3D11_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
    if (b == LNV_GPU_BACKEND_D3D12 && !sf_env("LNV_TEST_D3D12_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
    if (b == LNV_GPU_BACKEND_VULKAN) {
        if (!sf_env("LNV_TEST_VK_HARDWARE")) f |= LNV_GPU_DEVICE_SOFTWARE;
        if (!sf_env("LNV_TEST_VK_VALIDATION")) f &= ~LNV_GPU_DEVICE_DEBUG;
    }
    return f;
}

static void sf_destroy(SfFx *f)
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

static bool sf_init(SfFx *f, LnvGpuBackend backend, LnvGpuFormat fmt)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvResult r;
    memset(f, 0, sizeof(*f));
    f->px = (unsigned char *)calloc(SF_PITCH, SF_H);
    if (f->px == NULL) return false;
    f->load = LNV_GPU_LOAD_CLEAR;
    f->sink = lnv_log_sink_init();
    f->sink.write = sf_log;
    f->sink.user = f;
    f->sink.min_level = LNV_LOG_WARN;
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cd.log = &f->sink;
    cd.allocator = &f->tracker.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    dd.backend = backend;
    dd.flags = sf_flags(backend);
    r = lnv_gpu_device_create(f->ctx, &dd, &f->dev);
    if (r != LNV_OK) {
        if (backend == LNV_GPU_BACKEND_VULKAN && sf_env("LNV_TEST_VK_OPTIONAL")) {
            printf("  SKIP render2d.vulkan styles: %s\n", lnv_context_last_error(f->ctx));
        } else if (backend == LNV_GPU_BACKEND_GLES3 && r == LNV_ERR_UNSUPPORTED && !sf_env("LNV_TEST_GLES3_REQUIRED")) {
            printf("  SKIP render2d.gles3 styles (GL 3.3 unavailable; LNV_TEST_GLES3_REQUIRED=1 makes this fail): %s\n",
                   lnv_context_last_error(f->ctx));
        } else {
            lnv_test_failf(__FILE__, __LINE__, "device: %s", lnv_context_last_error(f->ctx));
        }
        sf_destroy(f);
        return false;
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = fmt;
    td.width = SF_W;
    td.height = SF_H;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "test.styles.rt";
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)SF_PITCH * SF_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "test.styles.rb";
    if (lnv_render2d_create(f->dev, NULL, &f->r2d) != LNV_OK || lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt) != LNV_OK ||
        lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "setup: %s", lnv_context_last_error(f->ctx));
        sf_destroy(f);
        return false;
    }
    return true;
}

typedef void (*SfDraw)(LnvCanvas *c, void *user);

LNV_INLINE LnvResult sf_render(SfFx *f, float scale, LnvColor8 clear, SfDraw draw, void *user)
{
    LnvRender2DTarget t;
    LnvCanvas *c = NULL;
    LnvResult r;
    memset(&t, 0, sizeof(t));
    t.size = (uint32_t)sizeof(t);
    t.texture = f->rt;
    t.load = f->load;
    t.clear_color = clear;
    t.content_scale = scale;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    r = lnv_render2d_begin(f->r2d, &t, &c);
    if (r == LNV_OK) {
        draw(c, user);
        LnvResult err = lnv_canvas_error(c);   /* also of a single command, although the rest is drawn */
        r = lnv_render2d_end(f->r2d, c, NULL);
        if (err != LNV_OK) r = err;
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    return r;
}

static void sf_read(SfFx *f)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = SF_W;
    reg.height = SF_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, &reg, f->rb, 0u, SF_PITCH);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f->dev, f->rb, 0u, f->px, (uint64_t)SF_PITCH * SF_H));
}

/* The last read-back is the same picture as `want`, up to `tolerance` in each component. The bytes between the rows do not count.
 * True if it is. */
static inline bool sf_expect_near(const SfFx *f, const unsigned char *want, const char *what, int tolerance)
{
    int x, y, n = 0, max = 0, at_x = 0, at_y = 0, shown = 0;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W * 4; ++x) {
            int d = abs((int)want[(size_t)y * SF_PITCH + (size_t)x] - (int)f->px[(size_t)y * SF_PITCH + (size_t)x]);
            if (d <= tolerance) continue;
            n++;
            if (shown < 12) {
                printf("  (%d, %d) component %d: %d, now %d\n", x / 4, y, x % 4, (int)want[(size_t)y * SF_PITCH + (size_t)x],
                       (int)f->px[(size_t)y * SF_PITCH + (size_t)x]);
                shown++;
            }
            if (d <= max) continue;
            max = d;
            at_x = x / 4;
            at_y = y;
        }
    }
#if defined(LNV_TEST_DUMP_DIR)   /* a folder, as a string literal: both pictures, to look at */
    if (n != 0) {
        char name[160];
        FILE *o;
        snprintf(name, sizeof(name), LNV_TEST_DUMP_DIR "/differs-%p.raw", (const void *)f->px);
        o = fopen(name, "wb");
        if (o != NULL) {
            fwrite(want, SF_PITCH, SF_H, o);
            fwrite(f->px, SF_PITCH, SF_H, o);
            fclose(o);
            printf("  both pictures (%u bytes for a row) are in %s\n", SF_PITCH, name);
        }
    }
#endif
    if (n != 0) lnv_test_failf(__FILE__, __LINE__, "%s: %d components differ, up to %d at (%d, %d)", what, n, max, at_x, at_y);
    return n == 0;
}

/* The step of a loop that lets every allocation of memory fail once. It takes a new Render2D each time, for which a Vulkan device in
 * software compiles all shaders again: up to ten seconds in a Debug build or with a sanitizer, and then only every `few`th is tried.
 * The other backends try each allocation. */
static inline int sf_failure_step(LnvGpuBackend backend, int few)
{
    LNV_UNUSED(few);
    return backend == LNV_GPU_BACKEND_VULKAN ? SF_ROUNDS(1, few) : 1;
}

/* The frame came out whole: no error, and nothing left out because there was no memory for the texture that it needs. */
static inline bool sf_whole(const SfFx *f, LnvResult r)
{
    LnvRender2DStats st = lnv_render2d_stats_init();
    if (r != LNV_OK) return false;
    lnv_render2d_stats(f->r2d, &st);
    return st.dropped_commands == 0u;
}

static inline void sf_expect_same(const SfFx *f, const unsigned char *want, const char *what) { (void)sf_expect_near(f, want, what, 0); }

/* For shapes that come from what is kept of them (kept.c) in one of the two pictures: they are the same up to one level. A few components
 * (of 76800) may be two away: where a line crosses itself, triangles are drawn over each other, and each time the pixel is rounded to 8
 * bits; what is in the atlas is rounded once, and drawn once. How many depends on the processor or the graphics card: up to 9 so far. */
static inline void sf_expect_kept(const SfFx *f, const unsigned char *want, const char *what)
{
    int x, y, far = 0;
    for (y = 0; y < SF_H; ++y) {
        for (x = 0; x < SF_W * 4; ++x) {
            const size_t at = (size_t)y * SF_PITCH + (size_t)x;
            far += abs((int)want[at] - (int)f->px[at]) == 2;
        }
    }
    (void)sf_expect_near(f, want, what, far <= 16 ? 2 : 1);
}

static inline const unsigned char *sf_at(const SfFx *f, int x, int y) { return f->px + (size_t)y * SF_PITCH + (size_t)x * 4u; }

#endif
