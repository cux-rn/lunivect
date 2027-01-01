/*
 * Lunivect Media video decoding tests (T4-MED-02, ADR-0008, RFC-0019 §1.4 & §3):
 * SPDX-License-Identifier: MIT
 *
 *   - Runtime video capability probing (with/without GPU + wrong-thread guard)
 *   - Built-in dav1d 1.5.5 decode of synthetic AV1 IVF (8-bit BT.709 & 10-bit I420_10LE) and MP4 (BT.601)
 *   - 1,000 random EXACT seeks (<= 1 frame PTS error) + FAST keyframe seeks
 *   - End-to-end Render2D lnv_canvas_draw_yuv color-matrix pixel readback
 *   - Untrusted container limits (0x0, >8192, >32 MiB packet, >64 tracks truncation)
 *   - Windows MF + D3D11 non-MT host fallback & D3D11 Debug Layer + ASan 1,000-frame concurrent stress
 */
#include "lnv_test.h"
#include "lunivect/media.h"
#include "lunivect/gpu.h"
#include "media_internal.h"
#if defined(LNV_HAS_RENDER2D)
#  include "lunivect/render2d.h"
#endif
#if defined(LNV_TEST_MEDIA_GOLDEN)
#  include "golden.h"
#endif
#if defined(__APPLE__)
extern void lnv_test_media_video_apple_vt_(void);
extern void lnv_test_media_video_apple_10bit_(void);
extern void lnv_test_media_video_apple_cut_(void);
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include "lunivect/gpu_d3d11.h"
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef COBJMACROS
#    define COBJMACROS
#  endif
#  include <windows.h>
#  include <objbase.h>
#  include <d3d11_1.h>
#  if defined(__clang__)
#    pragma clang diagnostic push
#    pragma clang diagnostic ignored "-Weverything"
#  elif defined(_MSC_VER)
#    pragma warning(push, 0)
#  endif
#  include <mfapi.h>
#  include <mfidl.h>
#  include <mfreadwrite.h>
#  if defined(__clang__)
#    pragma clang diagnostic pop
#  elif defined(_MSC_VER)
#    pragma warning(pop)
#  endif
#endif

#ifndef LNV_MEDIA_FIXTURES_DIR
#  define LNV_MEDIA_FIXTURES_DIR "tests/media/fixtures"
#endif

static void fixture_path_(char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/%s", LNV_MEDIA_FIXTURES_DIR, name);
}

#if defined(LNV_HAS_GPU) && !defined(__APPLE__)
static bool env_truthy_(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}
#endif

#if defined(LNV_HAS_GPU)
static LnvGpuDevice *create_test_gpu_(LnvContext *ctx, bool debug_layer)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    dd.flags = debug_layer ? LNV_GPU_DEVICE_DEBUG : 0u;
#if defined(_WIN32)
    dd.backend = LNV_GPU_BACKEND_D3D11;
    if (!env_truthy_("LNV_TEST_D3D11_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
#elif defined(__APPLE__)
    dd.backend = LNV_GPU_BACKEND_METAL;
#elif defined(__ANDROID__)
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    if (!env_truthy_("LNV_TEST_VK_VALIDATION")) dd.flags &= ~LNV_GPU_DEVICE_DEBUG;
#else
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    if (!env_truthy_("LNV_TEST_VK_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    if (!env_truthy_("LNV_TEST_VK_VALIDATION")) dd.flags &= ~LNV_GPU_DEVICE_DEBUG;
#endif
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK) return NULL;
    return dev;
}
#endif

/* ---- 1. Video capability probing & thread guards -------------------------------------------- */

#if defined(LNV_HAS_GPU)
typedef struct CapsThreadArg_ {
    LnvContext   *ctx;
    LnvGpuDevice *gpu;
    LnvResult     res_single;
    LnvResult     res_list;
} CapsThreadArg_;

static void caps_wrong_thread_fn_(void *user)
{
    CapsThreadArg_ *a = (CapsThreadArg_ *)user;
    LnvMediaVideoCapsQuery q;
    LnvMediaVideoCaps caps;
    uint32_t cnt = 0u;
    memset(&q, 0, sizeof(q));
    q.size = (uint32_t)sizeof(q);
    q.codec = LNV_MEDIA_CODEC_AV1;
    a->res_single = lnv_media_video_caps(a->ctx, a->gpu, &q, &caps);
    a->res_list = lnv_media_video_caps_list(a->ctx, a->gpu, NULL, 0u, &cnt);
}
#endif

static void test_media_video_caps(void)
{
    LnvContext *ctx = NULL;
    LnvMediaVideoCaps caps[8];
    uint32_t count = 0u;
    LnvMediaVideoCapsQuery q;
    LnvMediaVideoCaps single;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Query count & full list with gpu == NULL (any-thread safe). */
    LNV_CHECK_EQ_INT(lnv_media_video_caps_list(ctx, NULL, NULL, 0u, &count), LNV_OK);
    LNV_CHECK_EQ_INT(count, 5u);
    LNV_CHECK_EQ_INT(lnv_media_video_caps_list(ctx, NULL, caps, 8u, &count), LNV_OK);
    LNV_CHECK_EQ_INT(count, 5u);
    LNV_CHECK_EQ_INT(caps[0].codec, LNV_MEDIA_CODEC_AV1);
#if defined(LNV_TEST_MEDIA_DAV1D)
    LNV_CHECK(caps[0].software_supported);
    LNV_CHECK_EQ_INT(caps[0].preferred_layer, LNV_MEDIA_LAYER_BUILTIN_DAV1D);
    LNV_CHECK(!caps[0].hardware_supported);
    LNV_CHECK(!caps[0].zero_copy_supported);
    LNV_CHECK_EQ_INT(caps[0].max_bit_depth, 10u);
#endif

    /* Invalid query arguments rejected. */
    memset(&q, 0, sizeof(q));
    q.size = (uint32_t)sizeof(q);
    q.codec = LNV_MEDIA_CODEC_WAV; /* audio codec */
    LNV_CHECK_EQ_INT(lnv_media_video_caps(ctx, NULL, &q, &single), LNV_ERR_INVALID_ARGUMENT);
    q.codec = LNV_MEDIA_CODEC_AV1;
    q.bit_depth = 12u;
    LNV_CHECK_EQ_INT(lnv_media_video_caps(ctx, NULL, &q, &single), LNV_ERR_INVALID_ARGUMENT);

#if defined(LNV_HAS_GPU)
    /* With GPU: owner thread succeeds, worker thread returns LNV_ERR_WRONG_THREAD. */
    {
        LnvGpuDevice *gpu = create_test_gpu_(ctx, false);
        if (gpu != NULL) {
            CapsThreadArg_ arg;
            LnvThread *th = NULL;
            q.bit_depth = 8u;
            LNV_CHECK_EQ_INT(lnv_media_video_caps(ctx, gpu, &q, &single), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_video_caps_list(ctx, gpu, caps, 5u, &count), LNV_OK);

            memset(&arg, 0, sizeof(arg));
            arg.ctx = ctx;
            arg.gpu = gpu;
            LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(ctx), caps_wrong_thread_fn_, &arg, "vidcaps", &th) == LNV_OK);
            lnv_thread_join(th);
            LNV_CHECK_EQ_INT(arg.res_single, LNV_ERR_WRONG_THREAD);
            LNV_CHECK_EQ_INT(arg.res_list, LNV_ERR_WRONG_THREAD);
            lnv_gpu_device_destroy(gpu);
        }
    }
#endif

    lnv_context_destroy(ctx);
}

/* ---- 2. dav1d IVF (8-bit BT.709 & 10-bit I420_10LE) + MP4 (BT.601), 1000 seeks & Render2D --- */

#if defined(LNV_HAS_RENDER2D)
static void verify_frame_render2d_(LnvContext *ctx, LnvGpuDevice *gpu, LnvRender2D *r2d,
                                   LnvGpuTexture rt, LnvGpuBuffer rb,
                                   const LnvMediaVideoFrame *frame)
{
    LnvMediaVideoFrameInfo fi;
    LnvMediaVideoCpuPlanes cp;
    LnvGpuTexture planes[3] = { {0}, {0}, {0} };
    LnvGpuYuvFrame yf;
    LnvRender2DTarget tgt;
    LnvCanvas *cv = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t px[128u * 64u * 4u];
    uint32_t p;

    LNV_REQUIRE(lnv_media_video_frame_info(frame, &fi) == LNV_OK);
    LNV_REQUIRE(lnv_media_video_frame_cpu_planes(frame, &cp) == LNV_OK);
    LNV_REQUIRE(cp.plane_count == 3u);

    for (p = 0u; p < 3u; ++p) {
        LnvGpuTextureDesc td;
        LnvGpuTextureData init;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = (fi.layout == LNV_YUV_LAYOUT_I420_10LE) ? LNV_GPU_FORMAT_R16_UNORM : LNV_GPU_FORMAT_R8_UNORM;
        td.width = cp.width[p];
        td.height = cp.height[p];
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        init.data = cp.data[p];
        init.row_pitch = cp.row_pitch[p];
        LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, &init, &planes[p]) == LNV_OK);
    }

    memset(&yf, 0, sizeof(yf));
    yf.size = (uint32_t)sizeof(yf);
    yf.planes[0] = planes[0];
    yf.planes[1] = planes[1];
    yf.planes[2] = planes[2];
    yf.plane_count = 3u;
    yf.layout = fi.layout;
    yf.color_space = fi.color_space;
    yf.width = fi.width;
    yf.height = fi.height;

    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt);
    tgt.texture = rt;
    tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.clear_color = lnv_color8(0, 0, 0, 255);
    tgt.content_scale = 1.0f;

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
    lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 128.0f, 64.0f),
                        lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, cv, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(gpu, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = 128u;
    reg.height = 64u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 512u);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(gpu, cmd), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(gpu, rb, 0u, px, sizeof(px)), LNV_OK);

    /* Top half 4 color bars: Red (16,16), Green (48,16), Blue (80,16), White (112,16). */
    {
        const uint8_t *pr = px + (16u * 128u + 16u) * 4u;
        const uint8_t *pg = px + (16u * 128u + 48u) * 4u;
        const uint8_t *pb = px + (16u * 128u + 80u) * 4u;
        const uint8_t *pw = px + (16u * 128u + 112u) * 4u;
        LNV_CHECK(pr[0] >= 240u && pr[1] <= 15u && pr[2] <= 15u);
        LNV_CHECK(pg[0] <= 15u && pg[1] >= 240u && pg[2] <= 15u);
        LNV_CHECK(pb[0] <= 15u && pb[1] <= 15u && pb[2] >= 240u);
        LNV_CHECK(pw[0] >= 240u && pw[1] >= 240u && pw[2] >= 240u);
    }

    for (p = 0u; p < 3u; ++p) lnv_gpu_texture_destroy(gpu, planes[p]);
    (void)ctx;
}
#endif

static void test_av1_fixture_(LnvContext *ctx, const char *filename, const char *expected_container,
                              uint32_t expected_frames, LnvYuvPixelLayout expected_layout,
                              LnvColorMatrix expected_matrix, bool run_1000_seeks,
                              LnvGpuDevice *gpu, void *r2d_v, LnvGpuTexture rt, LnvGpuBuffer rb)
{
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaSourceInfo sinfo;
    LnvMediaVideoTrackInfo vti;
    LnvMediaVideoDecoderDesc vd;
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoDecodeInfo di;
    uint32_t count = 0u;
    int64_t prev_pts = -1;
    LnvMediaVideoFrame *first_retained = NULL;

    fixture_path_(path, sizeof(path), filename);
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_source_info(src, &sinfo), LNV_OK);
    LNV_CHECK_EQ_INT(sinfo.video_track_count, 1u);
    LNV_CHECK(!sinfo.tracks_truncated);
    LNV_CHECK(strcmp(sinfo.container_name, expected_container) == 0);

    LNV_CHECK_EQ_INT(lnv_media_source_video_track_count(src), 1u);
    LNV_CHECK_EQ_INT(lnv_media_source_video_track_info(src, 0u, &vti), LNV_OK);
    LNV_CHECK_EQ_INT(vti.codec, LNV_MEDIA_CODEC_AV1);
    LNV_CHECK_EQ_INT(vti.width, 128u);
    LNV_CHECK_EQ_INT(vti.height, 64u);
    LNV_CHECK_EQ_INT(vti.frame_count, expected_frames);
    LNV_CHECK_EQ_INT(lnv_media_source_video_track_info(src, 1u, &vti), LNV_ERR_NOT_FOUND);

    vd = lnv_media_video_decoder_desc_default();
    vd.prefer_hardware = false;
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);

    /* Single attachment guard (RFC-0019 §1.2). */
    {
        LnvMediaVideoDecoder *dup = NULL;
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_create(src, &vd, &dup), LNV_ERR_BUSY);
        LNV_CHECK(dup == NULL);
    }

    LNV_CHECK_EQ_INT(lnv_media_video_decoder_info(dec, &di), LNV_OK);
    LNV_CHECK_EQ_INT(di.active_layer, LNV_MEDIA_LAYER_BUILTIN_DAV1D);
    LNV_CHECK(!di.hardware_active);

    for (;;) {
        LnvMediaVideoFrame *f = NULL;
        LnvMediaVideoFrameInfo fi;
        LnvMediaVideoCpuPlanes cp;
        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &f) == LNV_OK);
        if (f == NULL) break;
        LNV_CHECK_EQ_INT(lnv_media_video_frame_info(f, &fi), LNV_OK);
        LNV_CHECK_EQ_INT(fi.width, 128u);
        LNV_CHECK_EQ_INT(fi.height, 64u);
        LNV_CHECK_EQ_INT(fi.layout, expected_layout);
        LNV_CHECK_EQ_INT(fi.color_space.matrix, expected_matrix);
        LNV_CHECK_EQ_INT(fi.color_space.range, LNV_COLOR_RANGE_LIMITED);
        LNV_CHECK(!fi.is_gpu_backed);
        LNV_CHECK(fi.pts_ns > prev_pts);
        prev_pts = fi.pts_ns;

        LNV_CHECK_EQ_INT(lnv_media_video_frame_cpu_planes(f, &cp), LNV_OK);
        LNV_CHECK_EQ_INT(cp.plane_count, 3u);
        LNV_CHECK_EQ_INT(cp.width[0], 128u);
        LNV_CHECK_EQ_INT(cp.height[0], 64u);
        LNV_CHECK_EQ_INT(cp.width[1], 64u);
        LNV_CHECK_EQ_INT(cp.height[1], 32u);

        if (count == 0u) {
            lnv_media_video_frame_retain(f);
            first_retained = f;
        }
        lnv_media_video_frame_release(f);
        count++;
    }
    LNV_CHECK_EQ_INT(count, expected_frames);

    if (run_1000_seeks) {
        /* FAST keyframe seek: target 600 ms must land on frame 15 (500 ms). */
        int64_t act = -1;
        LnvMediaVideoFrame *kf = NULL;
        LnvMediaVideoFrameInfo kfi;
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, 600000000LL, LNV_MEDIA_SEEK_FAST, &act), LNV_OK);
        LNV_CHECK(act >= 490000000LL && act <= 510000000LL);
        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &kf) == LNV_OK && kf != NULL);
        LNV_CHECK_EQ_INT(lnv_media_video_frame_info(kf, &kfi), LNV_OK);
        LNV_CHECK(kfi.is_keyframe);
        lnv_media_video_frame_release(kf);

        /* 1,000 deterministic pseudo-random EXACT seeks: PTS error <= 1 frame (33.34 ms @ 30 fps). */
        {
            uint32_t rng = 0x12345678u;
            uint32_t s;
            int64_t max_err = 0;
            const int64_t one_frame_ns = 34000000LL;
            const int64_t max_pts_ns = (int64_t)(expected_frames - 1u) * 33333333LL;
            for (s = 0u; s < 1000u; ++s) {
                int64_t target_ns;
                int64_t landed_ns = -1;
                int64_t err;
                LnvMediaVideoFrame *sf = NULL;
                LnvMediaVideoFrameInfo sfi;
                rng = rng * 1664525u + 1013904223u;
                target_ns = (int64_t)((uint64_t)(rng >> 4) % (uint64_t)(max_pts_ns + 1LL));
                LNV_REQUIRE(lnv_media_video_decoder_seek(dec, target_ns, LNV_MEDIA_SEEK_EXACT, &landed_ns) == LNV_OK);
                LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &sf) == LNV_OK && sf != NULL);
                LNV_CHECK_EQ_INT(lnv_media_video_frame_info(sf, &sfi), LNV_OK);
                LNV_CHECK_EQ_INT(sfi.pts_ns, landed_ns);
                err = landed_ns >= target_ns ? (landed_ns - target_ns) : (target_ns - landed_ns);
                if (err > max_err) max_err = err;
                lnv_media_video_frame_release(sf);
            }
            LNV_CHECK(max_err <= one_frame_ns);
        }
    }

    lnv_media_video_decoder_destroy(dec);
    lnv_media_source_destroy(src);

    /* Retained frame stays valid AFTER decoder and source are destroyed! */
    LNV_REQUIRE(first_retained != NULL);
#if defined(LNV_HAS_RENDER2D)
    if (gpu != NULL && r2d_v != NULL) {
        verify_frame_render2d_(ctx, gpu, (LnvRender2D *)r2d_v, rt, rb, first_retained);
    }
#else
    (void)gpu; (void)r2d_v; (void)rt; (void)rb;
#endif
    lnv_media_video_frame_release(first_retained);
}

static void test_media_video_dav1d_and_render(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.video.dav1d_and_render: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *gpu = NULL;
    void *r2d = NULL;
    LnvGpuTexture rt = {0};
    LnvGpuBuffer rb = {0};
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

#if defined(LNV_HAS_RENDER2D)
    gpu = create_test_gpu_(ctx, false);
    if (gpu != NULL) {
        LnvRender2D *r = NULL;
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        if (lnv_render2d_create(gpu, NULL, &r) == LNV_OK) {
            r2d = r;
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            td.width = 128u;
            td.height = 64u;
            td.mip_levels = 1u;
            td.sample_count = 1u;
            td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
            LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, NULL, &rt) == LNV_OK);
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = 512u * 64u;
            bd.usage = LNV_GPU_BUFFER_COPY_DST;
            bd.memory = LNV_GPU_MEMORY_READBACK;
            LNV_REQUIRE(lnv_gpu_buffer_create(gpu, &bd, NULL, &rb) == LNV_OK);
        }
    }
#endif

    test_av1_fixture_(ctx, "av1_bt709_8bit_gop15.ivf", "ivf", 30u, LNV_YUV_LAYOUT_I420,
                      LNV_COLOR_MATRIX_BT709, true, gpu, r2d, rt, rb);
    test_av1_fixture_(ctx, "av1_bt601_8bit_gop15.mp4", "mp4", 30u, LNV_YUV_LAYOUT_I420,
                      LNV_COLOR_MATRIX_BT601, true, gpu, r2d, rt, rb);
    test_av1_fixture_(ctx, "av1_bt709_10bit_gop15.ivf", "ivf", 15u, LNV_YUV_LAYOUT_I420_10LE,
                      LNV_COLOR_MATRIX_BT709, false, gpu, r2d, rt, rb);

#if defined(LNV_HAS_RENDER2D)
    if (gpu != NULL) {
        (void)lnv_gpu_wait_idle(gpu);
        if (rb.id != 0u) lnv_gpu_buffer_destroy(gpu, rb);
        if (rt.id != 0u) lnv_gpu_texture_destroy(gpu, rt);
        if (r2d != NULL) lnv_render2d_destroy((LnvRender2D *)r2d);
        lnv_gpu_device_destroy(gpu);
    }
#endif
    lnv_context_destroy(ctx);

    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(st.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
#endif
}

/* ---- 3. Untrusted container limits (0x0, >8192, >32 MiB packet, >64 tracks) ----------------- */

static void wr_u16le_(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr_u32le_(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void wr_u32be_(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static void test_media_video_untrusted_limits(void)
{
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    uint8_t ivf[64];

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* 0x0 dimensions -> LNV_ERR_INVALID_DATA */
    memset(ivf, 0, sizeof(ivf));
    memcpy(ivf, "DKIF", 4);
    wr_u16le_(ivf + 6, 32u);
    memcpy(ivf + 8, "AV01", 4);
    wr_u16le_(ivf + 12, 0u);
    wr_u16le_(ivf + 14, 64u);
    wr_u32le_(ivf + 16, 30u);
    wr_u32le_(ivf + 20, 1u);
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, ivf, sizeof(ivf), NULL, &src), LNV_ERR_INVALID_DATA);

    /* > 8192 dimensions -> LNV_ERR_LIMIT_EXCEEDED */
    wr_u16le_(ivf + 12, 9000u);
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, ivf, sizeof(ivf), NULL, &src), LNV_ERR_LIMIT_EXCEEDED);

    /* 8192x8192 exceeds 8K UHD pixel budget (8192 * 4320 = 35,389,440 px) -> rejected at demux open! */
    wr_u16le_(ivf + 12, 8192u);
    wr_u16le_(ivf + 14, 8192u);
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, ivf, sizeof(ivf), NULL, &src), LNV_ERR_LIMIT_EXCEEDED);

    /* 8192x4320 (8K UHD landscape) and 4320x8192 (8K portrait) are within the pixel cap -> accepted at demux open. */
    wr_u16le_(ivf + 12, 8192u);
    wr_u16le_(ivf + 14, 4320u);
    wr_u32le_(ivf + 32, 4u); /* 32B IVF header + 12B frame header + 4B payload = 48B */
    LNV_CHECK_OK(lnv_media_source_open_memory(ctx, ivf, 48u, NULL, &src));
    lnv_media_source_destroy(src);
    src = NULL;
    wr_u16le_(ivf + 12, 4320u);
    wr_u16le_(ivf + 14, 8192u);
    LNV_CHECK_OK(lnv_media_source_open_memory(ctx, ivf, 48u, NULL, &src));
    lnv_media_source_destroy(src);
    src = NULL;

    /* > 32 MiB packet -> LNV_ERR_LIMIT_EXCEEDED */
    wr_u16le_(ivf + 12, 128u);
    wr_u16le_(ivf + 14, 64u);
    wr_u32le_(ivf + 32, 33u * 1024u * 1024u);
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, ivf, sizeof(ivf), NULL, &src), LNV_ERR_LIMIT_EXCEEDED);

    /* MP4 with 70 tracks (> LNV_MEDIA_MAX_TRACKS=64): keep first 64, set tracks_truncated = true (RFC-0019 §3.1). */
    {
        /* Load our valid AV1 MP4, find moov, and append 69 minimal subtitle trak boxes inside moov. */
        char path[512];
        FILE *fp;
        uint8_t *orig = NULL;
        long orig_len = 0;
        fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
        fp = fopen(path, "rb");
        LNV_REQUIRE(fp != NULL);
        fseek(fp, 0, SEEK_END);
        orig_len = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        orig = (uint8_t *)malloc((size_t)orig_len);
        LNV_REQUIRE(orig != NULL && fread(orig, 1u, (size_t)orig_len, fp) == (size_t)orig_len);
        fclose(fp);

        /* Minimal valid empty trak box (8-byte header) x 69 appended to moov if moov is at end, or build synthetic MP4. */
        {
            /* Build a tiny valid MP4 with ftyp + moov containing 1 video trak + 69 minimal empty traks (total 70). */
            /* Copy original MP4's ftyp + moov (shifted? Better: copy original MP4's mdat offsets intact by putting moov at end!). */
            uint32_t moov_off = 0u, moov_sz = 0u;
            uint32_t p = 0u;
            while (p + 8u <= (uint32_t)orig_len) {
                uint32_t bsz = ((uint32_t)orig[p] << 24) | ((uint32_t)orig[p + 1] << 16) |
                               ((uint32_t)orig[p + 2] << 8) | (uint32_t)orig[p + 3];
                if (bsz < 8u || p + bsz > (uint32_t)orig_len) break;
                if (memcmp(orig + p + 4u, "moov", 4) == 0) {
                    moov_off = p;
                    moov_sz = bsz;
                    break;
                }
                p += bsz;
            }
            LNV_REQUIRE(moov_sz > 8u);
            /* Move moov to the end so mdat byte offsets stay unchanged! Put 'free' over old moov. */
            {
                const uint32_t extra_traks = 69u;
                const uint32_t extra_bytes = extra_traks * 8u;
                size_t total = (size_t)orig_len + (size_t)moov_sz + (size_t)extra_bytes;
                uint8_t *buf = (uint8_t *)malloc(total);
                uint32_t k;
                LNV_REQUIRE(buf != NULL);
                memcpy(buf, orig, (size_t)orig_len);
                memcpy(buf + moov_off + 4u, "free", 4);
                memcpy(buf + orig_len, orig + moov_off, moov_sz);
                wr_u32be_(buf + orig_len, moov_sz + extra_bytes);
                for (k = 0u; k < extra_traks; ++k) {
                    uint8_t *tp = buf + orig_len + moov_sz + k * 8u;
                    wr_u32be_(tp, 8u);
                    memcpy(tp + 4u, "trak", 4);
                }
                LNV_REQUIRE(lnv_media_source_open_memory(ctx, buf, total, NULL, &src) == LNV_OK);
                {
                    LnvMediaSourceInfo si;
                    LnvMediaVideoTrackInfo vti;
                    LNV_CHECK_EQ_INT(lnv_media_source_info(src, &si), LNV_OK);
                    LNV_CHECK(si.tracks_truncated);
                    LNV_CHECK_EQ_INT(si.video_track_count, 1u);
                    LNV_CHECK_EQ_INT(lnv_media_source_video_track_info(src, 64u, &vti), LNV_ERR_NOT_FOUND);
                }
                lnv_media_source_destroy(src);
                free(buf);
            }
        }
        free(orig);
    }

    lnv_context_destroy(ctx);
}

/* ---- 3a. Picture and sound of one file, read by two threads --------------------------------- */

#if defined(LNV_TEST_MEDIA_DAV1D)
typedef struct TwoReader_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    LnvAtomicU32   inside;
    LnvAtomicU32   overlaps; /* calls that began while another one was not over */
    LnvAtomicU32   broken;   /* 1: the disk has been pulled out */
} TwoReader_;

static void two_enter_(TwoReader_ *t)
{
    if (lnv_atomic_exchange_u32(&t->inside, 1u, LNV_ORDER_ACQ_REL) != 0u) {
        lnv_atomic_fetch_add_u32(&t->overlaps, 1u, LNV_ORDER_RELAXED);
    }
}

static void two_leave_(TwoReader_ *t)
{
    lnv_atomic_store_u32(&t->inside, 0u, LNV_ORDER_RELEASE);
}

static int64_t two_read_(void *user, void *out, size_t bytes)
{
    TwoReader_ *t = (TwoReader_ *)user;
    size_t left, n;
    two_enter_(t);
    left = t->pos < t->size ? t->size - t->pos : 0u;
    n = bytes < left ? bytes : left;
    lnv_sleep_ns(200000); /* a slow disk: time enough for the other thread to come in */
    if (n > 0u) memcpy(out, t->data + t->pos, n);
    t->pos += n;
    two_leave_(t);
    return lnv_atomic_load_u32(&t->broken, LNV_ORDER_RELAXED) != 0u ? -1 : (int64_t)n;
}

static int64_t two_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    TwoReader_ *t = (TwoReader_ *)user;
    int64_t to;
    two_enter_(t);
    to = offset + (origin == LNV_MEDIA_SEEK_CUR ? (int64_t)t->pos : origin == LNV_MEDIA_SEEK_END ? (int64_t)t->size : 0);
    if (to >= 0) t->pos = (size_t)to;
    two_leave_(t);
    return to >= 0 ? to : -1;
}

static int64_t two_size_(void *user)
{
    TwoReader_ *t = (TwoReader_ *)user;
    two_enter_(t);
    two_leave_(t);
    return (int64_t)t->size;
}

#define TWO_FRAMES_ 88200u
typedef struct TwoSound_ {
    LnvMediaAudioDecoder *dec;
    float                *pcm;
    LnvResult             result;
    uint32_t              frames;
} TwoSound_;

static void two_decode_(TwoSound_ *s)
{
    uint32_t got = 1u;
    s->frames = 0u;
    s->result = s->dec->vtbl->seek(s->dec, 0u, LNV_MEDIA_SEEK_EXACT, NULL);
    while (s->result == LNV_OK && got > 0u && s->frames < TWO_FRAMES_) {
        s->result = s->dec->vtbl->read_frames(s->dec, s->pcm + s->frames, TWO_FRAMES_ - s->frames < 1024u ? TWO_FRAMES_ - s->frames : 1024u, &got);
        s->frames += got;
    }
}

/* A new decoder. One that has been used need not give the very same sound again: AAC may contain noise that the decoder
 * makes up, and that of macOS goes on where it was. */
static LnvResult two_renew_(TwoSound_ *s, LnvMediaSource *src)
{
    LnvMediaAudioDecoderDesc desc = lnv_media_audio_decoder_desc_default();
    desc.output_format = LNV_AUDIO_FMT_F32;
    if (s->dec != NULL) lnv_media_audio_decoder_destroy(s->dec);
    s->dec = NULL;
    return lnv_media_audio_decoder_create_for_player_(src, &desc, &s->dec); /* only the player has both */
}

static void two_sound_thread_(void *user)
{
    two_decode_((TwoSound_ *)user);
}

/* The decoders of the two tracks read from one file, each where it needs to, and some do so in threads of their own. */
static void test_media_video_and_audio_at_once(void)
{
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoder *vd = NULL;
    LnvMediaVideoDecoderDesc vdesc = lnv_media_video_decoder_desc_default();
    LnvMediaReader reader;
    TwoReader_ t;
    TwoSound_ alone, both;
    char path[512];
    static uint8_t data[32768];
    size_t size;
    FILE *fp;
    LnvResult r;
    int round;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    fixture_path_(path, sizeof(path), "av1_aac_numbered.mp4");
    fp = fopen(path, "rb");
    LNV_REQUIRE(fp != NULL);
    size = fread(data, 1u, sizeof(data), fp);
    (void)fclose(fp);
    LNV_REQUIRE(size > 0u && size < sizeof(data));
    memset(&t, 0, sizeof(t));
    t.data = data;
    t.size = size;
    memset(&reader, 0, sizeof(reader));
    reader.size = (uint32_t)sizeof(reader);
    reader.user = &t;
    reader.read = two_read_;
    reader.seek = two_seek_;
    reader.total_size = two_size_;
    LNV_REQUIRE(lnv_media_source_open_reader(ctx, &reader, NULL, &src) == LNV_OK);
    vdesc.prefer_hardware = false;
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &vdesc, &vd) == LNV_OK);
    memset(&alone, 0, sizeof(alone));
    memset(&both, 0, sizeof(both));
    r = two_renew_(&alone, src);
    if (r == LNV_OK) {
        uint32_t got = 0u;
        alone.pcm = (float *)calloc(TWO_FRAMES_, sizeof(float));
        both.pcm = (float *)calloc(TWO_FRAMES_, sizeof(float));
        LNV_REQUIRE(alone.pcm != NULL && both.pcm != NULL);
        two_decode_(&alone);
        LNV_CHECK_OK(alone.result);
        LNV_CHECK_EQ_U64(alone.frames, TWO_FRAMES_);
        lnv_media_audio_decoder_destroy(alone.dec); /* a source has one at a time */
        for (round = 0; round < 3; ++round) {
            LnvThread *thread = NULL;
            uint32_t n = 0u, wrong = 0u;
            LNV_REQUIRE(two_renew_(&both, src) == LNV_OK);
            LNV_REQUIRE(lnv_thread_create(NULL, two_sound_thread_, &both, "sound", &thread) == LNV_OK);
            LNV_CHECK_OK(lnv_media_video_decoder_seek(vd, 0, LNV_MEDIA_SEEK_EXACT, NULL));
            for (;;) {
                LnvMediaVideoFrame *f = NULL;
                LnvMediaVideoCpuPlanes planes;
                r = lnv_media_video_decoder_read_frame(vd, &f);
                LNV_CHECK_OK(r);
                if (r != LNV_OK || f == NULL) break;
                LNV_CHECK_OK(lnv_media_video_frame_cpu_planes(f, &planes));
                if (abs((int)planes.data[0][planes.row_pitch[0] * 32u + 32u] - (16 + 4 * (int)n)) > 1) wrong++;
                n++;
                lnv_media_video_frame_release(f);
            }
            lnv_thread_join(thread);
            LNV_CHECK_EQ_U64(n, 50u);
            LNV_CHECK_EQ_U64(wrong, 0u);
            LNV_CHECK_OK(both.result);
            LNV_CHECK_EQ_U64(both.frames, alone.frames);
            LNV_CHECK(memcmp(alone.pcm, both.pcm, TWO_FRAMES_ * sizeof(float)) == 0);
        }
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&t.overlaps, LNV_ORDER_RELAXED), 0u);

        /* A file that could be opened and can no longer be read is not a damaged one. A jump may leave the reading to
         * the next read. */
        lnv_atomic_store_u32(&t.broken, 1u, LNV_ORDER_RELAXED);
        r = both.dec->vtbl->seek(both.dec, 40000u, LNV_MEDIA_SEEK_EXACT, NULL);
        if (r == LNV_OK) r = both.dec->vtbl->read_frames(both.dec, both.pcm, 1024u, &got);
        LNV_CHECK_EQ_INT(r, LNV_ERR_IO);
        lnv_atomic_store_u32(&t.broken, 0u, LNV_ORDER_RELAXED);
        two_decode_(&both);
        LNV_CHECK_OK(both.result);
        LNV_CHECK_EQ_U64(both.frames, alone.frames);
        free(alone.pcm);
        free(both.pcm);
        lnv_media_audio_decoder_destroy(both.dec);
    } else {
        LNV_CHECK_EQ_INT(r, LNV_ERR_NOT_FOUND); /* a track that cannot be decoded is not listed */
        printf("  SKIP: no AAC decoder on this machine\n");
    }
    lnv_media_video_decoder_destroy(vd);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
}
#endif

/* ---- 3c. MP4 edit lists --------------------------------------------------------------------- */

#if defined(LNV_TEST_MEDIA_DAV1D) || (defined(_WIN32) && defined(LNV_TEST_MEDIA_PLATFORM))
/* What the edit list of the picture track says: nothing for `empty`, then the track from `start` on for `length`
 * (0: to the end). In ms. */
typedef struct EditCase_ {
    uint32_t empty, start, length;
} EditCase_;

typedef struct EditFile_ {
    const uint8_t *data;
    size_t         size;
    uint32_t       pictures;
    double         step_ms;
    double         first_ms;    /* when the first picture is shown, in the time of the track */
    int            luma0, luma_step; /* step 0: the number of the picture is in its last rows, as black and white bars */
    uint32_t       number0;     /* that of the first one */
} EditFile_;

static void ed_be32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t ed_rd32_(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* The first box of a type in [at, end), or 0. */
static size_t ed_find_(const uint8_t *d, size_t at, size_t end, const char *type)
{
    while (at + 8u <= end) {
        uint32_t n = ed_rd32_(d + at);
        if (n < 8u || (size_t)n > end - at) return 0u;
        if (memcmp(d + at + 4u, type, 4u) == 0) return at;
        at += n;
    }
    return 0u;
}

#if defined(_WIN32) && defined(LNV_TEST_MEDIA_PLATFORM)
/* A table of the picture track, or 0. The file has only that track. */
static size_t ed_table_(const uint8_t *d, size_t size, const char *type)
{
    static const char *const path[] = {"moov", "trak", "mdia", "minf", "stbl"};
    size_t at = 0u, end = size, i;
    for (i = 0u; i < sizeof(path) / sizeof(path[0]); ++i) {
        size_t box = ed_find_(d, at, end, path[i]);
        if (box == 0u) return 0u;
        at = box + 8u;
        end = box + ed_rd32_(d + box);
    }
    return ed_find_(d, at, end, type);
}
#endif

/* The file with this edit list in its picture track. Its `moov` has to be the last box, so that no picture moves. */
static uint8_t *ed_make_(const EditFile_ *f, const EditCase_ *c, size_t *out_size)
{
    uint8_t *d = (uint8_t *)malloc(f->size + 64u);
    uint8_t box[48];
    size_t moov, end, trak, mdia = 0u, mdhd, hdlr, at, n;
    uint32_t movie_ts, track_ts, length, entries = c->empty > 0u ? 2u : 1u;
    if (d == NULL) return NULL;
    memcpy(d, f->data, f->size);
    moov = ed_find_(d, 0u, f->size, "moov");
    end = moov + ed_rd32_(d + moov);
    LNV_CHECK(moov > 0u && end == f->size);
    movie_ts = ed_rd32_(d + ed_find_(d, moov + 8u, end, "mvhd") + 20u);
    for (trak = ed_find_(d, moov + 8u, end, "trak"); trak != 0u; trak = ed_find_(d, trak + ed_rd32_(d + trak), end, "trak")) {
        size_t trak_end = trak + ed_rd32_(d + trak);
        mdia = ed_find_(d, trak + 8u, trak_end, "mdia");
        hdlr = ed_find_(d, mdia + 8u, mdia + ed_rd32_(d + mdia), "hdlr");
        if (memcmp(d + hdlr + 16u, "vide", 4u) == 0) break;
    }
    LNV_CHECK(trak != 0u);
    if (trak == 0u) return d;
    mdhd = ed_find_(d, mdia + 8u, mdia + ed_rd32_(d + mdia), "mdhd");
    track_ts = ed_rd32_(d + mdhd + 20u);
    at = ed_find_(d, trak + 8u, trak + ed_rd32_(d + trak), "edts");
    if (at != 0u) memcpy(d + at + 4u, "free", 4u);

    memset(box, 0, sizeof(box));
    n = 24u + 12u * entries;
    ed_be32_(box, (uint32_t)n);
    memcpy(box + 4u, "edts", 4u);
    ed_be32_(box + 8u, (uint32_t)n - 8u);
    memcpy(box + 12u, "elst", 4u);
    ed_be32_(box + 20u, entries);
    if (entries == 2u) {
        ed_be32_(box + 24u, (uint32_t)((uint64_t)c->empty * movie_ts / 1000u));
        ed_be32_(box + 28u, UINT32_MAX);
        ed_be32_(box + 32u, 0x10000u);
    }
    length = c->length > 0u ? (uint32_t)((uint64_t)c->length * movie_ts / 1000u)
                            : (uint32_t)((f->first_ms + f->pictures * f->step_ms - c->start) * movie_ts / 1000.0);
    ed_be32_(box + n - 12u, length);
    length += (uint32_t)((uint64_t)c->empty * movie_ts / 1000u);
    ed_be32_(d + ed_find_(d, moov + 8u, end, "mvhd") + 24u, length);
    ed_be32_(d + ed_find_(d, trak + 8u, trak + ed_rd32_(d + trak), "tkhd") + 28u, length);
    ed_be32_(box + n - 8u, (uint32_t)((uint64_t)c->start * track_ts / 1000u));
    ed_be32_(box + n - 4u, 0x10000u);

    at = ed_find_(d, trak + 8u, trak + ed_rd32_(d + trak), "tkhd");
    at += ed_rd32_(d + at);
    memmove(d + at + n, d + at, f->size - at);
    memcpy(d + at, box, n);
    ed_be32_(d + trak, ed_rd32_(d + trak) + (uint32_t)n);
    ed_be32_(d + moov, ed_rd32_(d + moov) + (uint32_t)n);
    *out_size = f->size + n;
    return d;
}

/* The next picture has to be number `n`, at `ms`. Only what lies between `from` and `to` is shown of it. */
static void ed_check_next_(LnvMediaVideoDecoder *dec, const EditFile_ *f, uint32_t n, double ms, double from, double to)
{
    LnvMediaVideoFrame *frame = NULL;
    double length = (ms + f->step_ms < to ? ms + f->step_ms : to);
    if (ms < from) ms = from;
    length -= ms;
    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &frame));
    LNV_CHECK(frame != NULL);
    if (frame != NULL) {
        LnvMediaVideoFrameInfo fi;
        LnvMediaVideoCpuPlanes planes;
        LNV_CHECK_OK(lnv_media_video_frame_info(frame, &fi));
        LNV_CHECK_OK(lnv_media_video_frame_cpu_planes(frame, &planes));
        LNV_CHECK_NEAR((double)fi.pts_ns / 1e6, ms, 0.2);
        LNV_CHECK_NEAR((double)fi.duration_ns / 1e6, length, 0.2);
        if (f->luma_step == 0) {
            uint32_t bit, seen = 0u;
            for (bit = 0u; bit < 5u; ++bit) {
                if (planes.data[0][planes.row_pitch[0] * 52u + 12u + 24u * bit] > 126u) seen |= 1u << bit;
            }
            LNV_CHECK_EQ_U64(seen, f->number0 + n);
        } else {
            LNV_CHECK_NEAR((double)planes.data[0][planes.row_pitch[0] * 32u + 32u],
                           (double)(f->luma0 + f->luma_step * (int)n), (double)f->luma_step * 0.45);
        }
        lnv_media_video_frame_release(frame);
    }
}

static void ed_run_(LnvContext *ctx, const EditFile_ *f)
{
    static const EditCase_ cases[] = {
        {0u, 0u, 0u}, {0u, 80u, 0u}, {520u, 0u, 0u}, {0u, 340u, 0u}, {0u, 0u, 500u}, {200u, 340u, 300u},
        {0u, 0u, 20u}, /* where the first picture comes later than that, the end is damaged, and all of them are shown */
        {300u, 540u, 310u}, {0u, 0u, 510u}, /* both ends within a picture */
    };
    uint32_t ci;
    for (ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
        const EditCase_ *c = &cases[ci];
        const double begin = (double)c->empty - (double)c->start + f->first_ms;
        const bool cut = c->length > 0u && begin < (double)c->empty + (double)c->length;
        const double from = (double)c->empty, end = cut ? from + (double)c->length : 1e9;
        const double over = begin + f->pictures * f->step_ms;
        const int failed = lnv_test_current_failed();
        LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
        LnvMediaSource *src = NULL;
        LnvMediaVideoTrackInfo vi;
        size_t size = 0u;
        uint8_t *data = ed_make_(f, c, &size);
        uint32_t first = 0u, last = f->pictures - 1u, n, pass;
        LNV_REQUIRE(data != NULL);
        while (begin + (first + 1u) * f->step_ms <= from + 1.0) first++;
        while (begin + last * f->step_ms >= end - 0.5) last--;
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK);
        LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vi));
        LNV_CHECK_NEAR((double)vi.duration_ns / 1e6, end < over ? end : over, 1.0);
        desc.prefer_hardware = false;
        for (pass = 0u; pass < 2u; ++pass) { /* from the start, and with a jump as the first thing */
            LnvMediaVideoDecoder *dec = NULL;
            LNV_REQUIRE(lnv_media_video_decoder_create(src, &desc, &dec) == LNV_OK);
            for (n = first; pass == 0u && n <= last; ++n) {
                ed_check_next_(dec, f, n, begin + n * f->step_ms, from, end);
            }
            if (pass == 0u) {
                LnvMediaVideoFrame *frame = NULL;
                LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &frame));
                LNV_CHECK(frame == NULL);
                lnv_media_video_frame_release(frame);
            }
            LNV_CHECK((last - first + 1u) % 11u != 0u);
            /* To every picture, in leaps; the second time only to a few. */
            for (n = 0u; n < last - first + 1u && (pass == 0u || n < 3u); ++n) {
                uint32_t k = last - n * 11u % (last - first + 1u);
                const double at = begin + k * f->step_ms, ms = at > from ? at : from;
                int64_t actual = -1;
                LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, (int64_t)(ms * 1e6), LNV_MEDIA_SEEK_EXACT, &actual));
                LNV_CHECK_NEAR((double)actual / 1e6, ms, 0.2);
                ed_check_next_(dec, f, k, at, from, end);
                if (k < last && k > first) ed_check_next_(dec, f, k + 1u, begin + (k + 1u) * f->step_ms, from, end);

                if (n % 3u != 0u) continue;
                actual = -1;
                LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, (int64_t)(ms * 1e6), LNV_MEDIA_SEEK_FAST, &actual));
                {
                    LnvMediaVideoFrame *frame = NULL;
                    LnvMediaVideoFrameInfo fi;
                    LNV_CHECK_OK(lnv_media_video_decoder_read_frame(dec, &frame));
                    LNV_CHECK(frame != NULL);
                    if (frame != NULL) {
                        LNV_CHECK_OK(lnv_media_video_frame_info(frame, &fi));
                        LNV_CHECK_NEAR((double)fi.pts_ns / 1e6, (double)actual / 1e6, 0.2);
                        LNV_CHECK((double)actual / 1e6 <= ms + 0.2);
                        lnv_media_video_frame_release(frame);
                    }
                }
            }
            LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, 3600000000000LL, LNV_MEDIA_SEEK_EXACT, NULL));
            ed_check_next_(dec, f, last, begin + last * f->step_ms, from, end);
            lnv_media_video_decoder_destroy(dec);
        }
        if (lnv_test_current_failed() != failed) {
            (void)printf("  in edit list %u: %u ms of nothing, then from %u ms for %u ms\n", ci, c->empty, c->start, c->length);
        }
        lnv_media_source_destroy(src);
        free(data);
    }
}
#endif

/* How often the decoder is asked for a picture: that is what a jump or the first picture costs. */
#if defined(LNV_TEST_MEDIA_DAV1D) || (defined(_WIN32) && defined(LNV_TEST_MEDIA_PLATFORM))
static const LnvMediaVideoDecoderVtbl_ *g_ed_vtbl_;
static uint32_t g_ed_reads_;

static LnvResult ed_count_read_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    g_ed_reads_++;
    return g_ed_vtbl_->read_frame(dec, out_frame);
}

static LnvResult ed_count_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode, int64_t *out_actual_ns)
{
    return g_ed_vtbl_->seek(dec, target_ns, mode, out_actual_ns);
}

static void ed_count_destroy_(LnvMediaVideoDecoder *dec) { g_ed_vtbl_->destroy(dec); }

static bool ed_gives_up_(void *user)
{
    uint32_t *left = (uint32_t *)user;
    if (*left == 0u) return true;
    --*left;
    return false;
}

/* The edit starts at the last pictures of the track, with nothing before them for a while. */
static void ed_run_late_(LnvContext *ctx, const EditFile_ *f)
{
    static const LnvMediaVideoDecoderVtbl_ k_count = {ed_count_read_, ed_count_seek_, ed_count_destroy_};
    const uint32_t first = f->pictures - 3u;
    const EditCase_ c = {200u, (uint32_t)(f->first_ms + first * f->step_ms + 0.5 * f->step_ms), 0u};
    const double begin = 200.0 - (double)c.start + f->first_ms;
    LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoFrame *frame = NULL;
    LnvMediaSource *src = NULL;
    size_t size = 0u;
    uint8_t *data = ed_make_(f, &c, &size);
    uint32_t left = 1u, keys = 0u, i;
    int64_t actual = 0;
    LNV_REQUIRE(data != NULL);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK);
    desc.prefer_hardware = false;
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &desc, &dec) == LNV_OK);
    for (i = 0u; i < src->video_tables[0].count; ++i) {
        if (src->video_tables[0].samples[i].is_keyframe) keys++;
    }
    LNV_REQUIRE(keys >= 3u);
    g_ed_vtbl_ = dec->vtbl;
    g_ed_reads_ = 0u;
    dec->vtbl = &k_count;
    ed_check_next_(dec, f, first, begin + first * f->step_ms, 200.0, 1e9);
    LNV_CHECK(g_ed_reads_ <= f->pictures / keys); /* from the last key frame on, not from the first */
    lnv_media_video_decoder_destroy(dec);

    /* What is not shown can take long. The player ends that when it stops or has somewhere else to go. */
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &desc, &dec) == LNV_OK);
    dec->give_up = ed_gives_up_;
    dec->give_up_user = &left;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_read_frame(dec, &frame), LNV_ERR_CANCELLED);
    LNV_CHECK(frame == NULL && left == 0u);
    left = 1000000u; /* a decoder that waits for the system asks, too */
    ed_check_next_(dec, f, first, begin + first * f->step_ms, 200.0, 1e9); /* goes on where it was */
    left = 1u;
    LNV_CHECK_EQ_INT(lnv_media_video_decoder_seek(dec, 3600000000000LL, LNV_MEDIA_SEEK_EXACT, &actual), LNV_ERR_CANCELLED);
    LNV_CHECK_EQ_U64(left, 0u);
    left = 1000000u; /* a decoder that waits for the system asks, too */
    LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, 3600000000000LL, LNV_MEDIA_SEEK_EXACT, &actual));
    ed_check_next_(dec, f, first + 2u, begin + (first + 2u) * f->step_ms, 200.0, 1e9);
    lnv_media_video_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    free(data);
}
#endif

/* Only the tables of a file, for what they say about times. */
typedef struct EditTable_ {
    const char *what;
    uint32_t movie_rate, track_rate, mdhd_length;
    uint32_t pictures, step;
    int32_t  later;                /* ctts: shown that much later than decoded */
    bool     edit, mvhd_last;
    uint64_t empty, length, start; /* `empty` and `length` in units of the movie, the others in those of the track */
    double   duration_ms, first_ms, last_ms; /* expected: of the file, and when the first and the last picture begin */
} EditTable_;

static uint8_t *edt_box_(uint8_t **p, const char *type, uint32_t payload)
{
    uint8_t *b = *p;
    wr_u32be_(b, 8u + payload);
    memcpy(b + 4u, type, 4u);
    *p += 8u + payload;
    return b + 8u;
}

static size_t edt_make_(const EditTable_ *t, uint8_t *out)
{
    static const char *const parents[4] = {"mdia", "minf", "stbl", NULL};
    uint8_t *p = out, *moov, *trak, *open[4], *b;
    uint32_t i, pass;
    memset(out, 0, 1024u);
    memcpy(edt_box_(&p, "ftyp", 12u), "isom\0\0\0\0isom", 12u);
    memset(edt_box_(&p, "mdat", 4u), 0x12, 4u);
    moov = p;
    (void)edt_box_(&p, "moov", 0u);
    for (pass = 0u; pass < 2u; ++pass) {
        if ((pass == 1u) == t->mvhd_last) {
            b = edt_box_(&p, "mvhd", 100u);
            wr_u32be_(b + 12u, t->movie_rate);
            wr_u32be_(b + 16u, (uint32_t)(t->empty + t->length));
            continue;
        }
        trak = p;
        (void)edt_box_(&p, "trak", 0u);
        if (t->edit) {
            const uint32_t entries = t->empty > 0u ? 2u : 1u;
            b = edt_box_(&p, "edts", 16u + 20u * entries) + 8u;
            wr_u32be_(b - 8u, 16u + 20u * entries);
            memcpy(b - 4u, "elst", 4u);
            b[0] = 1u;
            wr_u32be_(b + 4u, entries);
            b += 8u;
            if (entries == 2u) {
                wr_u32be_(b, (uint32_t)(t->empty >> 32));
                wr_u32be_(b + 4u, (uint32_t)t->empty);
                memset(b + 8u, 0xFF, 8u);
                b += 20u;
            }
            wr_u32be_(b, (uint32_t)(t->length >> 32));
            wr_u32be_(b + 4u, (uint32_t)t->length);
            wr_u32be_(b + 8u, (uint32_t)(t->start >> 32));
            wr_u32be_(b + 12u, (uint32_t)t->start);
        }
        for (i = 0u; i < 3u; ++i) {
            open[i] = p;
            (void)edt_box_(&p, parents[i], 0u);
            if (i == 0u) {
                b = edt_box_(&p, "mdhd", 24u);
                wr_u32be_(b + 12u, t->track_rate);
                wr_u32be_(b + 16u, t->mdhd_length);
                memcpy(edt_box_(&p, "hdlr", 24u) + 8u, "vide", 4u);
            }
        }
        b = edt_box_(&p, "stsd", 8u + 86u);
        b[7] = 1u;
        b[11] = 86u;
        memcpy(b + 12u, "av01", 4u);
        b[8 + 33] = 16u;
        b[8 + 35] = 16u;
        b = edt_box_(&p, "stts", 16u);
        b[7] = 1u;
        wr_u32be_(b + 8u, t->pictures);
        wr_u32be_(b + 12u, t->step);
        b = edt_box_(&p, "ctts", 16u);
        b[0] = 1u;
        b[7] = 1u;
        wr_u32be_(b + 8u, t->pictures);
        wr_u32be_(b + 12u, (uint32_t)t->later);
        b = edt_box_(&p, "stsz", 12u);
        wr_u32be_(b + 4u, 1u);
        wr_u32be_(b + 8u, t->pictures);
        b = edt_box_(&p, "stsc", 20u);
        b[7] = b[11] = b[19] = 1u;
        wr_u32be_(b + 12u, t->pictures);
        b = edt_box_(&p, "stco", 12u);
        b[7] = 1u;
        wr_u32be_(b + 8u, 28u); /* in mdat */
        while (i-- > 0u) wr_u32be_(open[i], (uint32_t)(p - open[i]));
        wr_u32be_(trak, (uint32_t)(p - trak));
    }
    wr_u32be_(moov, (uint32_t)(p - moov));
    return (size_t)(p - out);
}

static void test_media_video_edit_tables(void)
{
    static const EditTable_ k[] = {
        {"no edit", 1000u, 1000u, 400u, 10u, 40u, 0, false, false, 0u, 0u, 0u, 400.0, 0.0, 360.0},
        {"the usual one", 1000u, 1000u, 400u, 10u, 40u, 80, true, false, 0u, 400u, 80u, 400.0, 0.0, 360.0},
        {"blank and a later start", 1000u, 1000u, 400u, 10u, 40u, 0, true, false, 100u, 200u, 80u, 300.0, 100.0, 260.0},
        {"mvhd behind the track", 600u, 1000u, 400u, 10u, 40u, 0, true, true, 60u, 120u, 80u, 300.0, 100.0, 260.0},
        {"no length", 1000u, 1000u, 400u, 10u, 40u, 0, true, false, 100u, 0u, 80u, 420.0, 100.0, 380.0},
        {"longer than the track", 1000u, 1000u, 400u, 10u, 40u, 0, true, false, 0u, 3600000u, 40u, 360.0, 0.0, 320.0},
        {"ends within a picture", 1000u, 1000u, 400u, 10u, 40u, 0, true, false, 0u, 210u, 0u, 210.0, 0.0, 200.0},
        {"ends less than 1 ms after one begins", 10000u, 1000u, 400u, 10u, 40u, 0, true, false, 0u, 2005u, 0u, 200.0, 0.0, 160.0},
        {"starts within the last picture", 1000u, 1000u, 400u, 10u, 40u, 0, true, false, 0u, 0u, 390u, 10.0, -30.0, -30.0},
        /* damaged: the whole track is played */
        {"starts behind all pictures, mdhd says nothing", 1000u, 1000u, 0u, 10u, 40u, 0, true, false, 0u, 100u, 500u, 400.0, 0.0, 360.0},
        {"starts behind all pictures, but not for mdhd", 1000u, 1000u, 9000u, 10u, 40u, 0, true, false, 700u, 100u, 500u, 400.0, 0.0, 360.0},
        {"ends before all pictures", 1000u, 1000u, 400u, 10u, 40u, 100, true, false, 0u, 50u, 0u, 500.0, 100.0, 460.0},
        {"ends before all pictures, with a blank", 1000u, 1000u, 400u, 10u, 40u, 100, true, false, 300u, 50u, 0u, 800.0, 400.0, 760.0},
        {"all pictures before 0", 1000u, 1000u, 400u, 10u, 40u, -900, false, false, 0u, 0u, 0u, 400.0, 0.0, 360.0},
        /* these ended the program (the numbers of b_rec_ts1, b_rec_v1max_ctsneg and a_v1max_ts1_delta0) */
        {"starts at the largest number, 1 Hz", 44100u, 1u, 0u, 120u, 1000u, 0, true, false, 0u, 1000u, INT64_MAX, 120000000.0, 0.0, 119000000.0},
        {"starts at the largest number", 44100u, 30000u, 0u, 120u, 1000u, -1, true, false, 0u, 1000u, INT64_MAX, 3999.967, -0.033, 3966.633},
        {"starts at the largest number, no time at all", 1000u, 1u, 0u, 50u, 0u, 0, true, false, 0u, 0u, INT64_MAX, 0.0, 0.0, 0.0},
        {"nothing for ever", 1u, 1000u, 400u, 10u, 40u, 0, true, false, UINT64_MAX, UINT64_MAX, 0u, -1.0, -1.0, -1.0},
        {"slowest clock, longest pictures", 1u, 1u, 0u, 10u, UINT32_MAX, INT32_MIN, true, false, 3u, UINT64_MAX, 5u, -1.0, -1.0, -1.0},
    };
    LnvContext *ctx = NULL;
    uint32_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        uint8_t file[1024];
        const size_t size = edt_make_(&k[i], file);
        const int failed = lnv_test_current_failed();
        LnvMediaSource *src = NULL;
        LnvMediaVideoTrackInfo vi;
        LNV_CHECK_OK(lnv_media_source_open_memory(ctx, file, size, NULL, &src));
        if (src != NULL) {
            const LnvMediaVideoSampleTable_ *t = &src->video_tables[0];
            uint32_t n;
            LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vi));
            LNV_CHECK_EQ_U64(t->count, k[i].pictures);
            LNV_CHECK(vi.duration_ns >= 0 && t->start_ns >= 0 && t->shown_end_ns >= t->start_ns);
            if (k[i].duration_ms >= 0.0) {
                LNV_CHECK_NEAR((double)vi.duration_ns / 1e6, k[i].duration_ms, 0.001);
                LNV_CHECK_NEAR((double)t->first_pts_ns / 1e6, k[i].first_ms, 0.001);
                LNV_CHECK_NEAR((double)t->last_pts_ns / 1e6, k[i].last_ms, 0.001);
            }
            for (n = 1u; n < t->count; ++n) LNV_CHECK(t->samples[t->by_time[n - 1u]].pts_ns <= t->samples[t->by_time[n]].pts_ns);
        }
        if (lnv_test_current_failed() != failed) printf("  in \"%s\"\n", k[i].what);
        lnv_media_source_destroy(src);
    }
    lnv_context_destroy(ctx);
}

/* Pictures are found by time in whatever order they are stored. */
static void test_media_video_find_by_time(void)
{
    LnvMediaVideoSample_ samples[200];
    uint32_t by_time[200];
    LnvMediaVideoSampleTable_ t;
    uint32_t i;
    memset(samples, 0, sizeof(samples));
    memset(&t, 0, sizeof(t));
    t.samples = samples;
    LNV_CHECK(lnv_media_video_sample_at_(&t, 0) == NULL); /* tables that are made by hand have no order */
    t.by_time = by_time;
    LNV_CHECK(lnv_media_video_sample_at_(&t, 0) == NULL);
    t.count = 200u;
    for (i = 0u; i < 200u; ++i) {
        const uint32_t n = i * 77u % 200u;
        samples[i].pts_ns = (int64_t)n * 33333333LL - 1000000000LL;
        by_time[n] = i;
    }
    for (i = 0u; i < 200u; ++i) {
        const int64_t at = samples[i].pts_ns;
        LNV_CHECK(lnv_media_video_sample_at_(&t, at) == &samples[i]);
        LNV_CHECK(lnv_media_video_sample_at_(&t, at - 1000) == &samples[i]);
        LNV_CHECK(lnv_media_video_sample_at_(&t, at + 1000) == &samples[i]);
        LNV_CHECK(lnv_media_video_sample_at_(&t, at - 1001) == NULL);
        LNV_CHECK(lnv_media_video_sample_at_(&t, at + 1001) == NULL);
    }
}

/* A jump to where there is no picture yet goes there, and not to the first picture: there may be sound. */
#if defined(LNV_TEST_MEDIA_DAV1D)
static void ed_run_player_(LnvContext *ctx, const EditFile_ *f)
{
    static const EditCase_ c = {520u, 340u, 0u};
    static const struct { int64_t to_ms; LnvMediaSeekMode mode; double lands_ms; } jumps[] = {
        {100, LNV_MEDIA_SEEK_EXACT, 100.0}, {700, LNV_MEDIA_SEEK_EXACT, 700.0}, {200, LNV_MEDIA_SEEK_FAST, 200.0},
        {519, LNV_MEDIA_SEEK_EXACT, 519.0}, {0, LNV_MEDIA_SEEK_EXACT, 0.0}, {530, LNV_MEDIA_SEEK_FAST, 520.0},
    };
    LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
    LnvMediaPlayer *player = NULL;
    LnvMediaSource *src = NULL;
    size_t size = 0u;
    uint8_t *data = ed_make_(f, &c, &size);
    uint32_t i;
    LNV_REQUIRE(data != NULL);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    for (i = 0u; i < sizeof(jumps) / sizeof(jumps[0]); ++i) {
        LnvMediaPosition pos;
        LnvMediaPresentedFrame pf;
        LNV_CHECK_OK(lnv_media_player_seek(player, jumps[i].to_ms * 1000000LL, jumps[i].mode));
        LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
        LNV_CHECK_OK(lnv_media_player_position(player, &pos));
        LNV_CHECK_NEAR((double)pos.content_ns / 1e6, jumps[i].lands_ms, 0.001);
        LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
        if (pf.has_frame) LNV_CHECK(pf.pts_ns >= 520000000LL); /* none that has been cut off */
    }
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    free(data);
}
#endif

static void test_media_video_edit_lists(void)
{
#if defined(LNV_TEST_MEDIA_DAV1D)
    static uint8_t data[32768];
    LnvContext *ctx = NULL;
    EditFile_ f;
    char path[512];
    FILE *fp;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    fixture_path_(path, sizeof(path), "av1_aac_numbered.mp4");
    fp = fopen(path, "rb");
    LNV_REQUIRE(fp != NULL);
    memset(&f, 0, sizeof(f));
    f.size = fread(data, 1u, sizeof(data), fp);
    (void)fclose(fp);
    LNV_REQUIRE(f.size > 0u && f.size < sizeof(data));
    f.data = data;
    f.pictures = 50u;
    f.step_ms = 40.0;
    f.luma0 = 16;
    f.luma_step = 4;
    ed_run_(ctx, &f);
    ed_run_late_(ctx, &f);
    ed_run_player_(ctx, &f);
    lnv_context_destroy(ctx);
#else
    printf("  SKIP media.video.edit_lists: LNV_MEDIA_CODEC_AV1=OFF\n");
#endif
}

/* ==== HDR: primaries and light (RFC-0055 section 9) ============================================ */

#if defined(LNV_TEST_MEDIA_DAV1D)
/* `file` with `boxes` at the end of the description of its pictures (stsd, av01). Its `moov` is the last box. */
static uint8_t *hd_insert_(const uint8_t *file, size_t size, const uint8_t *boxes, uint32_t n)
{
    static const char *const path[] = {"moov", "trak", "mdia", "minf", "stbl", "stsd", "av01"};
    static const size_t head[] = {8u, 8u, 8u, 8u, 8u, 16u, 0u};
    uint8_t *out = (uint8_t *)malloc(size + n);
    size_t at = 0u, end = size, i;
    if (out == NULL) return NULL;
    memcpy(out, file, size);
    for (i = 0u; i < sizeof(path) / sizeof(path[0]); ++i) {
        size_t box = ed_find_(out, at, end, path[i]);
        if (box == 0u) {
            free(out);
            return NULL;
        }
        end = box + ed_rd32_(out + box);
        ed_be32_(out + box, (uint32_t)(end - box) + n);
        at = box + head[i];
    }
    memmove(out + end + n, out + end, size - end);
    memcpy(out + end, boxes, n);
    return out;
}

/* The first picture of a film in memory: what is known about its light. */
static bool hd_first_(LnvContext *ctx, const uint8_t *data, size_t size, LnvMediaVideoFrameInfo *fi, LnvColorPrimaries *pri,
                      LnvHdrMetadata *hdr)
{
    LnvMediaVideoDecoderDesc d = lnv_media_video_decoder_desc_default();
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoFrame *frame = NULL;
    bool ok = lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK &&
              lnv_media_video_decoder_create(src, &d, &dec) == LNV_OK &&
              lnv_media_video_decoder_read_frame(dec, &frame) == LNV_OK && frame != NULL;
    if (ok) {
        LNV_CHECK_OK(lnv_media_video_frame_info(frame, fi));
        LNV_CHECK_OK(lnv_media_video_frame_hdr(frame, pri, hdr));
        LNV_CHECK_OK(lnv_media_video_frame_hdr(frame, NULL, NULL));
    }
    lnv_media_video_frame_release(frame);
    lnv_media_video_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    return ok;
}
#endif

static void test_media_video_hdr(void)
{
#if defined(LNV_TEST_MEDIA_DAV1D)
    /* 1000 cd/m2 for the display it was made on, 600 for the brightest pixel; then the same in boxes that are too short or too long. */
    static const uint8_t good[44] = {
        0, 0, 0, 32, 'm', 'd', 'c', 'v', 0x33, 0xC2, 0x86, 0xC4, 0x1D, 0x4C, 0x0B, 0xB8, 0x84, 0xD0, 0x3E, 0x80, 0x3D, 0x13, 0x40, 0x42,
        0x00, 0x98, 0x96, 0x80, 0, 0, 0, 1,
        0, 0, 0, 12, 'c', 'l', 'l', 'i', 0x02, 0x58, 0x00, 0xC8};
    static const uint8_t bad[45] = {
        0, 0, 0, 31, 'm', 'd', 'c', 'v', 0x33, 0xC2, 0x86, 0xC4, 0x1D, 0x4C, 0x0B, 0xB8, 0x84, 0xD0, 0x3E, 0x80, 0x3D, 0x13, 0x40, 0x42,
        0x00, 0x98, 0x96, 0x80, 0, 0, 0,
        0, 0, 0, 14, 'c', 'l', 'l', 'i', 0x02, 0x58, 0x00, 0xC8, 0, 0};
    static uint8_t data[4096];
    LnvContext *ctx = NULL;
    LnvMediaVideoFrameInfo fi;
    LnvColorPrimaries pri = 0u;
    LnvHdrMetadata hdr;
    uint8_t *file;
    size_t size, i;
    uint32_t hidden = 0u;
    char path[512];
    FILE *fp;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    fixture_path_(path, sizeof(path), "av1_hdr10_pq.mp4");
    fp = fopen(path, "rb");
    LNV_REQUIRE(fp != NULL);
    size = fread(data, 1u, sizeof(data), fp);
    (void)fclose(fp);
    LNV_REQUIRE(size > 0u && size < sizeof(data));

    /* What the pictures say themselves. */
    LNV_REQUIRE(hd_first_(ctx, data, size, &fi, &pri, &hdr));
    LNV_CHECK_EQ_INT(fi.layout, LNV_YUV_LAYOUT_I420_10LE);
    LNV_CHECK_EQ_INT(fi.color_space.transfer, LNV_COLOR_TRANSFER_PQ);
    LNV_CHECK_EQ_INT(fi.color_space.matrix, LNV_COLOR_MATRIX_BT2020_NCL);
    LNV_CHECK_EQ_INT(pri, LNV_COLOR_PRIMARIES_BT2020);
    LNV_CHECK_NEAR(hdr.max_content_nits, 1200.0f, 0.01f);
    LNV_CHECK_NEAR(hdr.mastering_max_nits, 4000.0f, 0.01f);

    /* The boxes of the file do not count then... */
    file = hd_insert_(data, size, good, sizeof(good));
    LNV_REQUIRE(file != NULL);
    LNV_CHECK(hd_first_(ctx, file, size + sizeof(good), &fi, &pri, &hdr));
    LNV_CHECK_NEAR(hdr.max_content_nits, 1200.0f, 0.01f);
    free(file);
    /* ...but where the pictures say nothing: both metadata OBUs get a type that nobody knows. */
    for (i = 44u; i + 2u < size && memcmp(data + i, "moov", 4u) != 0; ++i) {
        if (data[i] == 0x2Au && data[i + 1u] < 40u && (data[i + 2u] == 1u || data[i + 2u] == 2u)) {
            data[i + 2u] = 30u;
            hidden++;
        }
    }
    LNV_CHECK_EQ_U64(hidden, 2u);
    LNV_CHECK(hd_first_(ctx, data, size, &fi, &pri, &hdr));
    LNV_CHECK(pri == LNV_COLOR_PRIMARIES_BT2020 && hdr.max_content_nits == 0.0f && hdr.mastering_max_nits == 0.0f);
    file = hd_insert_(data, size, good, sizeof(good));
    LNV_REQUIRE(file != NULL);
    LNV_CHECK(hd_first_(ctx, file, size + sizeof(good), &fi, &pri, &hdr));
    LNV_CHECK_NEAR(hdr.max_content_nits, 600.0f, 0.01f);
    LNV_CHECK_NEAR(hdr.mastering_max_nits, 1000.0f, 0.01f);
#if defined(LNV_HAS_RENDER2D)
    { /* and the player hands it on */
        LnvGpuDevice *gpu = create_test_gpu_(ctx, false);
        if (gpu != NULL) {
            LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
            LnvMediaPlayer *player = NULL;
            LnvMediaSource *src = NULL;
            LnvMediaPresentedFrame pf;
            memset(&pf, 0, sizeof(pf));
            pd.gpu = gpu;
            pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
            LNV_REQUIRE(lnv_media_source_open_memory(ctx, file, size + sizeof(good), NULL, &src) == LNV_OK);
            LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
            LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
            LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
            LNV_CHECK_OK(lnv_gpu_begin_frame(gpu, NULL));
            LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
            LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
            LNV_CHECK(pf.has_frame && pf.yuv.color_space.transfer == LNV_COLOR_TRANSFER_PQ);
            LNV_CHECK_EQ_INT(pf.yuv.primaries, LNV_COLOR_PRIMARIES_BT2020);
            LNV_CHECK_NEAR(pf.yuv.hdr.max_content_nits, 600.0f, 0.01f);
            LNV_CHECK_NEAR(pf.yuv.hdr.mastering_max_nits, 1000.0f, 0.01f);
            lnv_media_player_destroy(player);
            lnv_media_source_destroy(src);
            (void)lnv_gpu_wait_idle(gpu);
            lnv_gpu_device_destroy(gpu);
        }
    }
#endif
    free(file);
    file = hd_insert_(data, size, bad, sizeof(bad));
    LNV_REQUIRE(file != NULL);
    LNV_CHECK(hd_first_(ctx, file, size + sizeof(bad), &fi, &pri, &hdr));
    LNV_CHECK(hdr.max_content_nits == 0.0f && hdr.mastering_max_nits == 0.0f);
    free(file);

    { /* P010: 5 x 3 pixels need rows of 12 bytes, and 3 + 2 of them */
        uint8_t *src = (uint8_t *)malloc(60u), *y = (uint8_t *)malloc(30u), *uv = (uint8_t *)malloc(24u);
        size_t at = 0u;
        LNV_REQUIRE(src != NULL && y != NULL && uv != NULL);
        for (i = 0u; i < 60u; ++i) src[i] = (uint8_t)i;
        LNV_CHECK(lnv_media_nv12_validate_deep_(src, 60u, 12, 3u, 5u, 3u, 2u, &at) && at == 36u);
        LNV_CHECK(!lnv_media_nv12_validate_deep_(src, 59u, 12, 3u, 5u, 3u, 2u, NULL));
        LNV_CHECK(!lnv_media_nv12_validate_deep_(src, 60u, 11, 3u, 5u, 3u, 2u, NULL));
        LNV_CHECK(!lnv_media_nv12_validate_deep_(src, 60u, 12, 3u, 5u, 3u, 3u, NULL));
        LNV_CHECK(!lnv_media_nv12_copy_deep_(src, 60u, 12, 3u, 5u, 3u, 2u, y, 9u, uv, 12u));
        LNV_CHECK(!lnv_media_nv12_copy_deep_(src, 60u, 12, 3u, 5u, 3u, 2u, y, 10u, uv, 11u));
        LNV_CHECK(lnv_media_nv12_copy_deep_(src, 60u, 12, 3u, 5u, 3u, 2u, y, 10u, uv, 12u));
        LNV_CHECK(y[9] == 9u && y[10] == 12u && y[29] == 33u && uv[0] == 36u && uv[23] == 59u);
        free(src);
        free(y);
        free(uv);
    }
    LNV_CHECK_EQ_INT(lnv_media_guess_matrix_(LNV_COLOR_TRANSFER_HLG, 0u, 640u, 360u), LNV_COLOR_MATRIX_BT2020_NCL);
    LNV_CHECK_EQ_INT(lnv_media_guess_matrix_(LNV_COLOR_TRANSFER_SDR_SRGB, LNV_COLOR_PRIMARIES_BT2020, 640u, 360u), LNV_COLOR_MATRIX_BT2020_NCL);
    LNV_CHECK_EQ_INT(lnv_media_guess_matrix_(LNV_COLOR_TRANSFER_SDR_SRGB, 0u, 640u, 720u), LNV_COLOR_MATRIX_BT709);
    LNV_CHECK_EQ_INT(lnv_media_guess_matrix_(LNV_COLOR_TRANSFER_UNKNOWN, 0u, 640u, 360u), LNV_COLOR_MATRIX_BT601);
    LNV_CHECK_EQ_INT(lnv_media_primaries_from_cicp_(1u), LNV_COLOR_PRIMARIES_BT709);
    LNV_CHECK_EQ_INT(lnv_media_primaries_from_cicp_(12u), LNV_COLOR_PRIMARIES_P3_D65);
    LNV_CHECK_EQ_INT(lnv_media_primaries_from_cicp_(2u), LNV_COLOR_PRIMARIES_UNKNOWN);
    memset(&hdr, 0xff, sizeof(hdr));
    LNV_CHECK_EQ_INT(lnv_media_video_frame_hdr(NULL, &pri, &hdr), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(pri == LNV_COLOR_PRIMARIES_UNKNOWN && hdr.max_content_nits == 0.0f);
    lnv_context_destroy(ctx);
#else
    printf("  SKIP media.video.hdr: LNV_MEDIA_CODEC_AV1=OFF\n");
#endif
}

/* The versions of Windows count the time of a picture from different points (KI-323), and with a damaged start the first
 * picture that comes out is a later key frame. Here for all of them, whatever this test runs on. */
static void test_media_video_time_of_the_first_picture(void)
{
    static const struct { double raw_ms; uint32_t number; } k[] = {
        {66.6667, 0u}, {0.0, 0u},      /* in the track; since its first picture */
        {400.0, 10u}, {333.3333, 10u}, /* the same without the first 10; 400 is also no. 12, 333.3 also no. 8 */
        {733.3333, 20u}, {666.6666, 20u},
        {12.3, 0u},                    /* neither */
    };
    LnvMediaVideoSample_ samples[30];
    uint32_t by_time[30], i;
    LnvMediaVideoSampleTable_ t;
    memset(samples, 0, sizeof(samples));
    memset(&t, 0, sizeof(t));
    t.samples = samples;
    t.by_time = by_time;
    t.count = 30u;
    t.shift_ns = 200000000LL - 340000000LL; /* 200 ms of nothing, then from 340 ms on */
    for (i = 0u; i < 30u; ++i) { /* 30 per second from 66.7 ms on, a key frame every 10 */
        samples[i].pts_ns = (int64_t)(i + 2u) * 1000000000LL / 30LL + t.shift_ns;
        samples[i].is_keyframe = i % 10u == 0u;
        by_time[i] = i;
    }
    for (i = 0u; i < sizeof(k) / sizeof(k[0]); ++i) {
        const int64_t raw_ns = (int64_t)(k[i].raw_ms * 1e4) * 100LL; /* cut to 100 ns */
        const int64_t at = raw_ns + lnv_media_video_shift_from_(&t, raw_ns);
        LNV_CHECK_NEAR((double)at / 1e6, (double)samples[k[i].number].pts_ns / 1e6, 0.001);
    }
}

/* The key frames around a time, against looking at all of them. */
static void test_media_video_key_frames_around(void)
{
    LnvMediaVideoSample_ samples[60];
    uint32_t by_time[60], i, round;
    LnvMediaVideoSampleTable_ t;
    LnvMediaSource src;
    LnvMediaVideoDecoder dec;
    memset(&src, 0, sizeof(src));
    memset(&dec, 0, sizeof(dec));
    src.video_tables = &t;
    src.video_track_count = 1u;
    dec.source = &src;
    for (round = 0u; round < 48u; ++round) {
        const uint32_t count = round % 4u == 0u ? 1u + round / 4u : 60u, every = round % 3u == 0u ? 1u : (round % 3u == 1u ? 7u : 100u);
        const uint32_t first = round % 5u; /* the number of the first key frame */
        int64_t at;
        memset(samples, 0, sizeof(samples));
        memset(&t, 0, sizeof(t));
        t.samples = samples;
        t.by_time = by_time;
        t.count = count;
        t.start_ns = round % 2u == 0u ? 0 : 95000000LL;
        t.end_ns = round % 7u < 3u ? 0 : 400000000LL;
        for (i = 0u; i < count; ++i) { /* pictures are 10 ms long; pairs of them are decoded the other way round */
            const uint32_t shown = (i ^ 1u) < count ? i ^ 1u : i;
            samples[i].pts_ns = (int64_t)shown * 10000000LL - 20000000LL;
            samples[i].is_keyframe = i % every == first % every;
            by_time[shown] = i;
        }
        for (at = -30000000LL; at < 650000000LL; at += 3000000LL) {
            int64_t want = -1, want_next = INT64_MAX, next = 0, got;
            for (i = 0u; i < count; ++i) {
                int64_t pts = samples[i].pts_ns;
                if (!samples[i].is_keyframe || (t.end_ns > 0 && pts >= t.end_ns)) continue;
                if (pts < t.start_ns) pts = t.start_ns;
                if (pts > at && pts < want_next) want_next = pts;
                if (pts <= at && pts > want) want = pts;
            }
            got = lnv_media_video_key_frame_before_(&dec, at, &next);
            if (got != want || next != want_next) {
                lnv_test_failf(__FILE__, __LINE__, "round %u, at %d ms: %d and %d, not %d and %d ms", (unsigned)round,
                               (int)(at / 1000000), (int)(got / 1000000), (int)(next / 1000000), (int)(want / 1000000),
                               (int)(want_next / 1000000));
                break;
            }
        }
    }
}

/* ---- 3b. MP4 sample-table mid-read failure + strict tracking allocator regression ----------- */

typedef struct ShortReadFile_ {
    const uint8_t *data;
    size_t         size;
    size_t         fail_at;
    size_t         pos;
} ShortReadFile_;

typedef struct ShortReadFsCtx_ {
    const uint8_t *data;
    size_t         size;
    size_t         fail_at;
    ShortReadFile_ file;
    bool           in_use;
} ShortReadFsCtx_;

static LnvResult srfs_open_read_(void *user, const char *path, LnvFile **out_file)
{
    ShortReadFsCtx_ *c = (ShortReadFsCtx_ *)user;
    (void)path;
    if (c->in_use) return LNV_ERR_BUSY;
    c->in_use = true;
    c->file.data = c->data;
    c->file.size = c->size;
    c->file.fail_at = c->fail_at;
    c->file.pos = 0u;
    *out_file = (LnvFile *)&c->file;
    return LNV_OK;
}

static LnvResult srfs_read_(void *user, LnvFile *file, void *dst, size_t size, size_t *out_read)
{
    ShortReadFile_ *f = (ShortReadFile_ *)file;
    size_t avail;
    (void)user;
    if (f->pos >= f->fail_at) {
        *out_read = 0u;
        return LNV_ERR_IO;
    }
    avail = f->fail_at - f->pos;
    if (avail > size) avail = size;
    memcpy(dst, f->data + f->pos, avail);
    f->pos += avail;
    *out_read = avail;
    return LNV_OK;
}

static LnvResult srfs_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    ShortReadFile_ *f = (ShortReadFile_ *)file;
    (void)user;
    *out_size = (uint64_t)f->size;
    return LNV_OK;
}

static void srfs_close_(void *user, LnvFile *file)
{
    ShortReadFsCtx_ *c = (ShortReadFsCtx_ *)user;
    (void)file;
    c->in_use = false;
}

static LnvResult srfs_seek_(void *user, LnvFile *file, uint64_t offset)
{
    ShortReadFile_ *f = (ShortReadFile_ *)file;
    (void)user;
    if (offset > (uint64_t)f->size) return LNV_ERR_INVALID_ARGUMENT;
    f->pos = (size_t)offset;
    return LNV_OK;
}

/* Build a minimal MP4 with stts, ctts, stsc, stco, stss (4 entries each) and record mid-box offsets. */
static size_t build_5table_mp4_(uint8_t *out, size_t cap, size_t mid_offsets[5])
{
    uint8_t *p = out;
    uint8_t *moov, *trak, *mdia, *minf, *stbl;
    uint8_t *b;
    uint32_t i;
    (void)cap;

    /* ftyp (20 bytes) */
    wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); wr_u32be_(p + 12, 0u); memcpy(p + 16, "isom", 4);
    p += 20u;

    /* moov -> trak -> mdia -> (hdlr + minf -> stbl -> (stts, ctts, stsc, stco, stss)) */
    moov = p; memcpy(p + 4, "moov", 4); p += 8u;
    trak = p; memcpy(p + 4, "trak", 4); p += 8u;
    mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;

    /* hdlr: vide (32 bytes) */
    b = p; memset(p, 0, 32u); wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;

    minf = p; memcpy(p + 4, "minf", 4); p += 8u;
    stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;

    /* 0: stts (8 + 8 + 4*8 = 48 bytes) */
    b = p; wr_u32be_(p, 48u); memcpy(p + 4, "stts", 4); wr_u32be_(p + 8, 0u); wr_u32be_(p + 12, 4u); p += 16u;
    for (i = 0u; i < 4u; ++i) { wr_u32be_(p, 1u); wr_u32be_(p + 4, 1000u); p += 8u; }
    mid_offsets[0] = (size_t)(b - out) + 16u + 16u; /* after 2 of 4 entries */

    /* 1: ctts (8 + 8 + 4*8 = 48 bytes) */
    b = p; wr_u32be_(p, 48u); memcpy(p + 4, "ctts", 4); wr_u32be_(p + 8, 0u); wr_u32be_(p + 12, 4u); p += 16u;
    for (i = 0u; i < 4u; ++i) { wr_u32be_(p, 1u); wr_u32be_(p + 4, 0u); p += 8u; }
    mid_offsets[1] = (size_t)(b - out) + 16u + 16u;

    /* 2: stsc (8 + 8 + 4*12 = 64 bytes) */
    b = p; wr_u32be_(p, 64u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 8, 0u); wr_u32be_(p + 12, 4u); p += 16u;
    for (i = 0u; i < 4u; ++i) { wr_u32be_(p, i + 1u); wr_u32be_(p + 4, 1u); wr_u32be_(p + 8, 1u); p += 12u; }
    mid_offsets[2] = (size_t)(b - out) + 16u + 24u;

    /* 3: stco (8 + 8 + 4*4 = 32 bytes) */
    b = p; wr_u32be_(p, 32u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 8, 0u); wr_u32be_(p + 12, 4u); p += 16u;
    for (i = 0u; i < 4u; ++i) { wr_u32be_(p, 16u); p += 4u; }
    mid_offsets[3] = (size_t)(b - out) + 16u + 8u;

    /* 4: stss (8 + 8 + 4*4 = 32 bytes) */
    b = p; wr_u32be_(p, 32u); memcpy(p + 4, "stss", 4); wr_u32be_(p + 8, 0u); wr_u32be_(p + 12, 4u); p += 16u;
    for (i = 0u; i < 4u; ++i) { wr_u32be_(p, i + 1u); p += 4u; }
    mid_offsets[4] = (size_t)(b - out) + 16u + 8u;

    wr_u32be_(stbl, (uint32_t)(p - stbl));
    wr_u32be_(minf, (uint32_t)(p - minf));
    wr_u32be_(mdia, (uint32_t)(p - mdia));
    wr_u32be_(trak, (uint32_t)(p - trak));
    wr_u32be_(moov, (uint32_t)(p - moov));
    return (size_t)(p - out);
}

static void test_media_video_mp4_short_read_alloc_size(void)
{
    uint8_t mp4[512];
    size_t mid_offsets[5] = {0u, 0u, 0u, 0u, 0u};
    size_t mp4_len = build_5table_mp4_(mp4, sizeof(mp4), mid_offsets);
    uint32_t k;

    for (k = 0u; k < 5u; ++k) {
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        ShortReadFsCtx_ fsc;
        LnvFileSystem fs;
        LnvMediaSource *src = NULL;
        LnvAllocStats st;

        lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

        memset(&fsc, 0, sizeof(fsc));
        fsc.data = mp4;
        fsc.size = mp4_len;
        fsc.fail_at = mid_offsets[k];
        fs = lnv_file_system_init();
        fs.open_read = srfs_open_read_;
        fs.read = srfs_read_;
        fs.file_size = srfs_size_;
        fs.close = srfs_close_;
        fs.seek = srfs_seek_;
        fs.user = &fsc;

        /* Mid-read failure inside stts/ctts/stsc/stco/stss must reject as INVALID_DATA
         * and free every allocated table with its exact original byte size (live_bytes == 0). */
        LNV_CHECK_EQ_INT(lnv_media_source_open_fs(ctx, &fs, "truncated.mp4", NULL, &src), LNV_ERR_INVALID_DATA);
        LNV_CHECK(src == NULL);
        lnv_context_destroy(ctx);

        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
        LNV_CHECK_EQ_INT(st.live_count, (uint64_t)0);
        lnv_tracking_allocator_destroy(&tracker);
    }
}

/* Regression (KI-064): with a fixed sample size, stsz can declare 524,288 samples in 20 bytes. The sample
 * table used to be preallocated from that count (tens of MiB per track, kept for the source's lifetime)
 * even though stsc/stco map only one sample. Allocation must follow the samples the chunks can produce. */
static void test_media_video_mp4_declared_count_not_preallocated(void)
{
    uint8_t mp4[512];
    uint8_t *p = mp4;
    uint8_t *moov, *trak, *mdia, *minf, *stbl;
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvAllocStats st;

    memset(mp4, 0, sizeof(mp4));
    wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
    moov = p; memcpy(p + 4, "moov", 4); p += 8u;
    trak = p; memcpy(p + 4, "trak", 4); p += 8u;
    mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
    wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
    minf = p; memcpy(p + 4, "minf", 4); p += 8u;
    stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
    /* stsd with one 16x16 av01 visual sample entry (8-byte header + 78-byte VisualSampleEntry) */
    wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
    wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4);
    p[8 + 24] = 0u; p[8 + 25] = 16u; p[8 + 26] = 0u; p[8 + 27] = 16u;
    p += 86u;
    /* stsz: fixed size 1, 524,288 samples declared */
    wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 524288u); p += 20u;
    /* stsc: one entry, 1 sample per chunk */
    wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
    wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 1u); wr_u32be_(p + 24, 1u); p += 28u;
    /* stco: one chunk at offset 0 */
    wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 0u); p += 20u;
    wr_u32be_(stbl, (uint32_t)(p - stbl));
    wr_u32be_(minf, (uint32_t)(p - minf));
    wr_u32be_(mdia, (uint32_t)(p - mdia));
    wr_u32be_(trak, (uint32_t)(p - trak));
    wr_u32be_(moov, (uint32_t)(p - moov));

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src));
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK(st.peak_bytes < (uint64_t)(4u * 1024u * 1024u));
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* Regression (KI-069): MP4 stsz entry with size 0 must never be passed to dav1d_send_data
 * (which aborts in Debug builds via validate_input_or_ret(in->sz > 0)). */
static void test_media_video_mp4_zero_size_sample(void)
{
    uint8_t mp4[512];
    uint8_t *p = mp4;
    uint8_t *moov, *trak, *mdia, *minf, *stbl;
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
    LnvMediaVideoFrame *frame = NULL;

    /* 2-sample stsz: sample 0 has size 0 (empty), sample 1 has size 4 (non-empty). */
    memset(mp4, 0, sizeof(mp4));
    wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
    moov = p; memcpy(p + 4, "moov", 4); p += 8u;
    trak = p; memcpy(p + 4, "trak", 4); p += 8u;
    mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
    wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
    minf = p; memcpy(p + 4, "minf", 4); p += 8u;
    stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
    wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
    wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4);
    p[8 + 24] = 0u; p[8 + 25] = 16u; p[8 + 26] = 0u; p[8 + 27] = 16u;
    p += 86u;
    /* stsz: fixed=0, count=2, sizes=[0, 4] */
    wr_u32be_(p, 28u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 0u); wr_u32be_(p + 16, 2u);
    wr_u32be_(p + 20, 0u); wr_u32be_(p + 24, 4u); p += 28u;
    /* stsc: 1 entry, 2 samples per chunk */
    wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
    wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 2u); wr_u32be_(p + 24, 1u); p += 28u;
    /* stco: 1 chunk at offset 0 */
    wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 0u); p += 20u;
    wr_u32be_(stbl, (uint32_t)(p - stbl));
    wr_u32be_(minf, (uint32_t)(p - minf));
    wr_u32be_(mdia, (uint32_t)(p - mdia));
    wr_u32be_(trak, (uint32_t)(p - trak));
    wr_u32be_(moov, (uint32_t)(p - moov));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_media_source_video_track_count(src), 1u);
    {
        LnvMediaVideoTrackInfo vti;
        LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vti));
        /* The 0-byte sample must be stripped during demux, leaving only the 4-byte sample. */
        LNV_CHECK_EQ_U64(vti.frame_count, 1u);
    }
    vd.prefer_hardware = false;
    vd.max_dav1d_threads = 1u;
    if (lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK) {
        /* Must NOT abort in Debug dav1d_send_data on the 0-byte sample; invalid 4-byte payload fails cleanly. */
        (void)lnv_media_video_decoder_read_frame(dec, &frame);
        if (frame != NULL) lnv_media_video_frame_release(frame);
        lnv_media_video_decoder_destroy(dec);
    }
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);

    /* All-zero-size stsz track must fail cleanly with LNV_ERR_INVALID_DATA (no 0-frame video track). */
    p = mp4;
    memset(mp4, 0, sizeof(mp4));
    wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
    moov = p; memcpy(p + 4, "moov", 4); p += 8u;
    trak = p; memcpy(p + 4, "trak", 4); p += 8u;
    mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
    wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
    minf = p; memcpy(p + 4, "minf", 4); p += 8u;
    stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
    wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
    wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4);
    p[8 + 24] = 0u; p[8 + 25] = 16u; p[8 + 26] = 0u; p[8 + 27] = 16u;
    p += 86u;
    wr_u32be_(p, 24u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 0u); wr_u32be_(p + 16, 1u);
    wr_u32be_(p + 20, 0u); p += 24u;
    wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
    wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 1u); wr_u32be_(p + 24, 1u); p += 28u;
    wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 0u); p += 20u;
    wr_u32be_(stbl, (uint32_t)(p - stbl));
    wr_u32be_(minf, (uint32_t)(p - minf));
    wr_u32be_(mdia, (uint32_t)(p - mdia));
    wr_u32be_(trak, (uint32_t)(p - trak));
    wr_u32be_(moov, (uint32_t)(p - moov));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    src = NULL;
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src), LNV_ERR_INVALID_DATA);
    LNV_CHECK(src == NULL);
    lnv_context_destroy(ctx);
}

/* A damaged edit list and damaged offsets together: no time is before or after what can be calculated with. All pictures
 * at the earliest possible time once made the search for the last one call itself without end. */
static void test_media_video_mp4_times_out_of_range(void)
{
    static const uint32_t starts[3] = {0x7FFFFFFFu, 0x40000000u, 0u}; /* the upper half */
    static const uint32_t offsets[3] = {0xFFFFFFFFu, 0x80000000u, 0x7FFFFFFFu};
    uint32_t k;
    for (k = 0u; k < 18u; ++k) {
        uint8_t mp4[640];
        uint8_t *p = mp4;
        uint8_t *moov, *trak, *mdia, *minf, *stbl;
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
        LnvMediaVideoTrackInfo vti;
        memset(mp4, 0, sizeof(mp4));
        wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
        moov = p; memcpy(p + 4, "moov", 4); p += 8u;
        /* mvhd: one tick in a second */
        wr_u32be_(p, 32u); memcpy(p + 4, "mvhd", 4); wr_u32be_(p + 20, 1u); p += 32u;
        trak = p; memcpy(p + 4, "trak", 4); p += 8u;
        /* edts: an elst of version 1 with nothing for a time (k >= 9), then an edit */
        {
            uint32_t entries = k >= 9u ? 2u : 1u;
            wr_u32be_(p, 24u + 20u * entries); memcpy(p + 4, "edts", 4);
            wr_u32be_(p + 8, 16u + 20u * entries); memcpy(p + 12, "elst", 4); p[16] = 1u; wr_u32be_(p + 20, entries); p += 24u;
            if (entries == 2u) {
                memset(p, 0xFF, 16u); p[0] = 0x7Fu; wr_u32be_(p + 16, 0x10000u); p += 20u;
            }
            wr_u32be_(p, k % 2u != 0u ? 0x7FFFFFFFu : 0u); wr_u32be_(p + 4, 1u);
            wr_u32be_(p + 8, starts[k % 3u]); wr_u32be_(p + 12, 0xFFFFFFFFu); wr_u32be_(p + 16, 0x10000u); p += 20u;
        }
        mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
        /* mdhd: one tick in a second, no length */
        wr_u32be_(p, 32u); memcpy(p + 4, "mdhd", 4); wr_u32be_(p + 20, 1u); p += 32u;
        wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
        minf = p; memcpy(p + 4, "minf", 4); p += 8u;
        stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
        wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
        wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4); p[8 + 25] = 16u; p[8 + 27] = 16u; p += 86u;
        wr_u32be_(p, 24u); memcpy(p + 4, "stts", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 2u); wr_u32be_(p + 20, 1u); p += 24u;
        wr_u32be_(p, 24u); memcpy(p + 4, "ctts", 4); p[8] = 1u; wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 2u);
        wr_u32be_(p + 20, offsets[k / 3u % 3u]); p += 24u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 4u); wr_u32be_(p + 16, 2u); p += 20u;
        wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
        wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 2u); wr_u32be_(p + 24, 1u); p += 28u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); p += 20u;
        wr_u32be_(stbl, (uint32_t)(p - stbl));
        wr_u32be_(minf, (uint32_t)(p - minf));
        wr_u32be_(mdia, (uint32_t)(p - mdia));
        wr_u32be_(trak, (uint32_t)(p - trak));
        wr_u32be_(moov, (uint32_t)(p - moov));

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src) == LNV_OK);
        LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vti));
        LNV_CHECK_EQ_U64(vti.frame_count, 2u);
        LNV_CHECK(vti.duration_ns >= 0);
        vd.prefer_hardware = false;
        vd.max_dav1d_threads = 1u;
        if (lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK) {
            LnvMediaVideoFrame *frame = NULL;
            (void)lnv_media_video_decoder_seek(dec, 0, LNV_MEDIA_SEEK_EXACT, NULL);
            (void)lnv_media_video_decoder_read_frame(dec, &frame);
            if (frame != NULL) lnv_media_video_frame_release(frame);
            lnv_media_video_decoder_destroy(dec);
        }
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
}

/* [KI-1252] MP4 mdhd.duration == 0 uses display-order shown_end_ns (B-frame reorder),
 * and huge mdhd.duration_ticks is clamped to LNV_MEDIA_TIME_LIMIT_NS. */
static void test_media_video_mp4_duration_bframes_and_limit(void)
{
    /* Case 1: 4 frames with ctts (DTS 0,40,80,120 ms; PTS 0,120,40,80 ms; each 40 ms), mdhd.duration == 0, no elst. */
    {
        uint8_t mp4[512];
        uint8_t *p = mp4;
        uint8_t *moov, *trak, *mdia, *minf, *stbl;
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaVideoTrackInfo vti;
        static const int32_t cto[4] = { 0, 80, -40, -40 };
        uint32_t i;
        memset(mp4, 0, sizeof(mp4));
        wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
        moov = p; memcpy(p + 4, "moov", 4); p += 8u;
        wr_u32be_(p, 32u); memcpy(p + 4, "mvhd", 4); wr_u32be_(p + 20, 1000u); p += 32u;
        trak = p; memcpy(p + 4, "trak", 4); p += 8u;
        mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
        wr_u32be_(p, 32u); memcpy(p + 4, "mdhd", 4); wr_u32be_(p + 20, 1000u); wr_u32be_(p + 24, 0u); p += 32u;
        wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
        minf = p; memcpy(p + 4, "minf", 4); p += 8u;
        stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
        wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
        wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4); p[8 + 25] = 16u; p[8 + 27] = 16u; p += 86u;
        wr_u32be_(p, 24u); memcpy(p + 4, "stts", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 4u); wr_u32be_(p + 20, 40u); p += 24u;
        wr_u32be_(p, 16u + 32u); memcpy(p + 4, "ctts", 4); p[8] = 1u; wr_u32be_(p + 12, 4u); p += 16u;
        for (i = 0u; i < 4u; ++i) {
            wr_u32be_(p, 1u); wr_u32be_(p + 4, (uint32_t)cto[i]); p += 8u;
        }
        wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 4u); wr_u32be_(p + 16, 4u); p += 20u;
        wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
        wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 4u); wr_u32be_(p + 24, 1u); p += 28u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); p += 20u;
        wr_u32be_(stbl, (uint32_t)(p - stbl));
        wr_u32be_(minf, (uint32_t)(p - minf));
        wr_u32be_(mdia, (uint32_t)(p - mdia));
        wr_u32be_(trak, (uint32_t)(p - trak));
        wr_u32be_(moov, (uint32_t)(p - moov));

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src) == LNV_OK);
        LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vti));
        LNV_CHECK_EQ_U64(vti.frame_count, 4u);
        LNV_CHECK_EQ_INT(vti.duration_ns, 160000000LL);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }

    /* Case 2: mdhd v1 duration_ticks = UINT64_MAX (timescale = 1), no elst -> clamped to LNV_MEDIA_TIME_LIMIT_NS. */
    {
        uint8_t mp4[512];
        uint8_t *p = mp4;
        uint8_t *moov, *trak, *mdia, *minf, *stbl;
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaVideoTrackInfo vti;
        memset(mp4, 0, sizeof(mp4));
        wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
        moov = p; memcpy(p + 4, "moov", 4); p += 8u;
        wr_u32be_(p, 32u); memcpy(p + 4, "mvhd", 4); wr_u32be_(p + 20, 1u); p += 32u;
        trak = p; memcpy(p + 4, "trak", 4); p += 8u;
        mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
        /* mdhd v1 (44 bytes): version=1 at +8, timescale at +28, duration (u64) at +32 */
        wr_u32be_(p, 44u); memcpy(p + 4, "mdhd", 4); p[8] = 1u;
        wr_u32be_(p + 28, 1u); memset(p + 32, 0xFF, 8u); p += 44u;
        wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
        minf = p; memcpy(p + 4, "minf", 4); p += 8u;
        stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
        wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
        wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4); p[8 + 25] = 16u; p[8 + 27] = 16u; p += 86u;
        wr_u32be_(p, 24u); memcpy(p + 4, "stts", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 1u); p += 24u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 4u); wr_u32be_(p + 16, 1u); p += 20u;
        wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
        wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 1u); wr_u32be_(p + 24, 1u); p += 28u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); p += 20u;
        wr_u32be_(stbl, (uint32_t)(p - stbl));
        wr_u32be_(minf, (uint32_t)(p - minf));
        wr_u32be_(mdia, (uint32_t)(p - mdia));
        wr_u32be_(trak, (uint32_t)(p - trak));
        wr_u32be_(moov, (uint32_t)(p - moov));

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src) == LNV_OK);
        LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vti));
        LNV_CHECK_EQ_INT(vti.duration_ns, LNV_MEDIA_TIME_LIMIT_NS);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
}

/* [KI-1245] Non-video MP4 tracks must not parse full sample tables (stsz/stco/stsc/ctts/stss)
 * under LNV_VID_MAX_SAMPLES: a ~3.14h (530,000 AAC packets) M4A or video+long-audio MP4 must open. */
static void test_media_video_mp4_long_audio_track(void)
{
    int mode;
    /* mode 0: pure ~3.14h AAC M4A (530,000 * 1024 @ 48 kHz = 542,720,000 frames)
     * mode 1: AV1 video (2 frames) + ~3.14h AAC audio track
     * mode 2: AV1 video + ~23.5h AAC audio track (3,965,625 packets, mdhd v1) */
    for (mode = 0; mode < 3; ++mode) {
        uint8_t mp4[1024];
        uint8_t *p = mp4;
        uint8_t *moov, *trak, *mdia, *minf, *stbl;
        const uint32_t pkt_count = (mode == 2) ? 3965625u : 530000u;
        const uint64_t audio_frames = (uint64_t)pkt_count * 1024ULL;
        const int64_t want_audio_ns = lnv_media_frames_to_ns_(audio_frames, 48000u);
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvResult r;

        memset(mp4, 0, sizeof(mp4));
        wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
        moov = p; memcpy(p + 4, "moov", 4); p += 8u;
        wr_u32be_(p, 32u); memcpy(p + 4, "mvhd", 4); wr_u32be_(p + 20, 1000u); wr_u32be_(p + 24, 1000u); p += 32u;

        if (mode >= 1) {
            /* Short video track (2 frames, 40 ms each = 80 ms). */
            trak = p; memcpy(p + 4, "trak", 4); p += 8u;
            mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
            wr_u32be_(p, 32u); memcpy(p + 4, "mdhd", 4); wr_u32be_(p + 20, 1000u); wr_u32be_(p + 24, 80u); p += 32u;
            wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
            minf = p; memcpy(p + 4, "minf", 4); p += 8u;
            stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
            wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
            wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4); p[8 + 25] = 16u; p[8 + 27] = 16u; p += 86u;
            wr_u32be_(p, 24u); memcpy(p + 4, "stts", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 2u); wr_u32be_(p + 20, 40u); p += 24u;
            wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 4u); wr_u32be_(p + 16, 2u); p += 20u;
            wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
            wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 2u); wr_u32be_(p + 24, 1u); p += 28u;
            wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); p += 20u;
            wr_u32be_(stbl, (uint32_t)(p - stbl));
            wr_u32be_(minf, (uint32_t)(p - minf));
            wr_u32be_(mdia, (uint32_t)(p - mdia));
            wr_u32be_(trak, (uint32_t)(p - trak));
        }

        /* Long AAC audio track: stsz fixed=256, sample_count=pkt_count > LNV_VID_MAX_SAMPLES. */
        trak = p; memcpy(p + 4, "trak", 4); p += 8u;
        mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
        if (mode == 2) {
            wr_u32be_(p, 44u); memcpy(p + 4, "mdhd", 4); p[8] = 1u;
            wr_u32be_(p + 28, 48000u);
            wr_u32be_(p + 32, (uint32_t)(audio_frames >> 32));
            wr_u32be_(p + 36, (uint32_t)(audio_frames & 0xFFFFFFFFu));
            p += 44u;
        } else {
            wr_u32be_(p, 32u); memcpy(p + 4, "mdhd", 4);
            wr_u32be_(p + 20, 48000u); wr_u32be_(p + 24, (uint32_t)audio_frames);
            p += 32u;
        }
        wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "soun", 4); p += 32u;
        minf = p; memcpy(p + 4, "minf", 4); p += 8u;
        stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
        /* Minimal MP4 AudioSampleEntry ('mp4a', 36 bytes): 2 ch, 16-bit, 48000 Hz. */
        wr_u32be_(p, 16u + 36u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
        wr_u32be_(p, 36u); memcpy(p + 4, "mp4a", 4);
        p[25] = 2u; p[27] = 16u; /* channels=2, sampleSize=16 */
        p[32] = (uint8_t)(48000u >> 8); p[33] = (uint8_t)(48000u & 0xFFu); /* sampleRate hi16 */
        p += 36u;
        wr_u32be_(p, 24u); memcpy(p + 4, "stts", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, pkt_count); wr_u32be_(p + 20, 1024u); p += 24u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 256u); wr_u32be_(p + 16, pkt_count); p += 20u;
        wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
        wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, pkt_count); wr_u32be_(p + 24, 1u); p += 28u;
        wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); p += 20u;
        wr_u32be_(stbl, (uint32_t)(p - stbl));
        wr_u32be_(minf, (uint32_t)(p - minf));
        wr_u32be_(mdia, (uint32_t)(p - mdia));
        wr_u32be_(trak, (uint32_t)(p - trak));
        wr_u32be_(moov, (uint32_t)(p - moov));

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        r = lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src);
        if (mode == 0) {
            /* Never rejected with LNV_ERR_LIMIT_EXCEEDED; opens with exact duration where platform AAC exists. */
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_UNSUPPORTED);
            if (r == LNV_OK) {
                LnvMediaAudioTrackInfo ati;
                LNV_CHECK_OK(lnv_media_source_audio_track_info(src, 0u, &ati));
                LNV_CHECK_EQ_U64(ati.total_frames, audio_frames);
                LNV_CHECK_EQ_INT(ati.duration_ns, want_audio_ns);
            }
        } else {
            LnvMediaVideoTrackInfo vti;
            LNV_CHECK_EQ_INT(r, LNV_OK);
            if (r == LNV_OK) {
                LNV_CHECK_EQ_INT(lnv_media_source_video_track_count(src), 1);
                LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vti));
                LNV_CHECK_EQ_INT(vti.duration_ns, 80000000LL);
                if (lnv_media_source_audio_track_count(src) > 0u) {
                    LnvMediaAudioTrackInfo ati;
                    LNV_CHECK_OK(lnv_media_source_audio_track_info(src, 0u, &ati));
                    LNV_CHECK_EQ_U64(ati.total_frames, audio_frames);
                    LNV_CHECK_EQ_INT(ati.duration_ns, want_audio_ns);
                }
            }
        }
        if (src != NULL) lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
}

/* Regression (KI-070): multi-track MP4 with fixed sample size and overlapping chunk offsets
 * must NOT amplify ~23 KiB of input into ~1.5 GiB of sample-table allocations. Also tests
 * cross-track cumulative sample-byte budget when each track individually fits inside file_size. */
static void test_media_video_mp4_multitrack_sample_amplification(void)
{
    /* Case A: 64 tracks x 32 chunks x 16,384 fixed 1-byte samples at offset 0 (~22.9 KiB file).
     * Before KI-070 fix this opened cleanly and peaked at 1,610,634,256 B (1,536.02 MiB). */
    {
        enum { NTRACKS = 64, NCHUNKS = 32, SPC = 16384 };
        size_t cap = 64u * 1024u;
        uint8_t *mp4 = (uint8_t *)calloc(1u, cap);
        uint8_t *p = mp4;
        uint8_t *moov;
        uint32_t ti, ci;
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvAllocStats st;

        LNV_REQUIRE(mp4 != NULL);
        wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
        moov = p; memcpy(p + 4, "moov", 4); p += 8u;
        for (ti = 0u; ti < NTRACKS; ++ti) {
            uint8_t *trak = p; memcpy(p + 4, "trak", 4); p += 8u;
            uint8_t *mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
            uint8_t *minf, *stbl;
            wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
            minf = p; memcpy(p + 4, "minf", 4); p += 8u;
            stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
            wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
            wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4);
            p[8 + 24] = 0u; p[8 + 25] = 16u; p[8 + 26] = 0u; p[8 + 27] = 16u;
            p += 86u;
            wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 524288u); p += 20u;
            wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
            wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, (uint32_t)SPC); wr_u32be_(p + 24, 1u); p += 28u;
            wr_u32be_(p, 16u + NCHUNKS * 4u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, (uint32_t)NCHUNKS); p += 16u;
            for (ci = 0u; ci < NCHUNKS; ++ci) {
                wr_u32be_(p, 0u);
                p += 4u;
            }
            wr_u32be_(stbl, (uint32_t)(p - stbl));
            wr_u32be_(minf, (uint32_t)(p - minf));
            wr_u32be_(mdia, (uint32_t)(p - mdia));
            wr_u32be_(trak, (uint32_t)(p - trak));
        }
        wr_u32be_(moov, (uint32_t)(p - moov));

        lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src), LNV_ERR_INVALID_DATA);
        LNV_CHECK(src == NULL);
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK(st.peak_bytes < (uint64_t)(1u * 1024u * 1024u));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
        lnv_tracking_allocator_destroy(&tracker);
        free(mp4);
    }

    /* Case B: Cross-track cumulative byte budget: 8 tracks x 2,000 samples x 1 B in a ~2.1 KiB file
     * (each track alone fits within file_size, but track 0 + track 1 = 4,000 B > file_size). */
    {
        enum { NTRACKS = 8, SPC = 2000 };
        size_t cap = 8u * 1024u;
        uint8_t *mp4 = (uint8_t *)calloc(1u, cap);
        uint8_t *p = mp4;
        uint8_t *moov;
        uint32_t ti;
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvAllocStats st;

        LNV_REQUIRE(mp4 != NULL);
        wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
        moov = p; memcpy(p + 4, "moov", 4); p += 8u;
        for (ti = 0u; ti < NTRACKS; ++ti) {
            uint8_t *trak = p; memcpy(p + 4, "trak", 4); p += 8u;
            uint8_t *mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
            uint8_t *minf, *stbl;
            wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
            minf = p; memcpy(p + 4, "minf", 4); p += 8u;
            stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
            wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
            wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4);
            p[8 + 24] = 0u; p[8 + 25] = 16u; p[8 + 26] = 0u; p[8 + 27] = 16u;
            p += 86u;
            wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, (uint32_t)SPC); p += 20u;
            wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
            wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, (uint32_t)SPC); wr_u32be_(p + 24, 1u); p += 28u;
            wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 0u); p += 20u;
            wr_u32be_(stbl, (uint32_t)(p - stbl));
            wr_u32be_(minf, (uint32_t)(p - minf));
            wr_u32be_(mdia, (uint32_t)(p - mdia));
            wr_u32be_(trak, (uint32_t)(p - trak));
        }
        wr_u32be_(moov, (uint32_t)(p - moov));

        lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src), LNV_ERR_INVALID_DATA);
        LNV_CHECK(src == NULL);
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK(st.peak_bytes < (uint64_t)(1u * 1024u * 1024u));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
        lnv_tracking_allocator_destroy(&tracker);
        free(mp4);
    }
}

/* Proof for audit item #4: IVF probe failures (0-frame header & truncated frame) leak 0 bytes
 * because lnv_media_source_finish_open_ always frees demux state via lnv_media_video_demux_free_. */
static void test_media_video_ivf_probe_fail_no_leak(void)
{
    static const uint8_t k_ivf_empty[32] = {
        'D','K','I','F', 0x00,0x00, 0x20,0x00, 'A','V','0','1',
        0x10,0x00, 0x10,0x00, 0x1E,0x00,0x00,0x00, 0x01,0x00,0x00,0x00,
        0x00,0x00,0x00,0x00, 0x00,0x00,0x00,0x00
    };
    static const uint8_t k_ivf_trunc[48] = {
        'D','K','I','F', 0x00,0x00, 0x20,0x00, 'A','V','0','1',
        0x10,0x00, 0x10,0x00, 0x1E,0x00,0x00,0x00, 0x01,0x00,0x00,0x00,
        0x01,0x00,0x00,0x00, 0x00,0x00,0x00,0x00,
        0xFF,0x00,0x00,0x00, 0,0,0,0,0,0,0,0, 1,2,3,4
    };
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, k_ivf_empty, sizeof(k_ivf_empty), NULL, &src),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(src == NULL);
    LNV_CHECK_EQ_INT(lnv_media_source_open_memory(ctx, k_ivf_trunc, sizeof(k_ivf_trunc), NULL, &src),
                     LNV_ERR_INVALID_DATA);
    LNV_CHECK(src == NULL);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
}

/* Regression: ISO/IEC 14496-12 allows minf (stbl/stsd) to precede hdlr inside mdia. */
static void test_media_video_mp4_minf_before_hdlr(void)
{
    uint8_t mp4[512];
    uint8_t *p = mp4;
    uint8_t *moov, *trak, *mdia, *minf, *stbl;
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaSourceInfo info;
    LnvMediaVideoTrackInfo vinfo;

    memset(mp4, 0, sizeof(mp4));
    wr_u32be_(p, 20u); memcpy(p + 4, "ftypisom", 8); memcpy(p + 16, "isom", 4); p += 20u;
    moov = p; memcpy(p + 4, "moov", 4); p += 8u;
    trak = p; memcpy(p + 4, "trak", 4); p += 8u;
    mdia = p; memcpy(p + 4, "mdia", 4); p += 8u;
    /* Place minf/stbl BEFORE hdlr. */
    minf = p; memcpy(p + 4, "minf", 4); p += 8u;
    stbl = p; memcpy(p + 4, "stbl", 4); p += 8u;
    wr_u32be_(p, 16u + 86u); memcpy(p + 4, "stsd", 4); wr_u32be_(p + 12, 1u); p += 16u;
    wr_u32be_(p, 86u); memcpy(p + 4, "av01", 4);
    p[8 + 24] = 0u; p[8 + 25] = 32u; p[8 + 26] = 0u; p[8 + 27] = 16u;
    p += 86u;
    wr_u32be_(p, 20u); memcpy(p + 4, "stsz", 4); wr_u32be_(p + 12, 4u); wr_u32be_(p + 16, 1u); p += 20u;
    wr_u32be_(p, 28u); memcpy(p + 4, "stsc", 4); wr_u32be_(p + 12, 1u);
    wr_u32be_(p + 16, 1u); wr_u32be_(p + 20, 1u); wr_u32be_(p + 24, 1u); p += 28u;
    wr_u32be_(p, 20u); memcpy(p + 4, "stco", 4); wr_u32be_(p + 12, 1u); wr_u32be_(p + 16, 0u); p += 20u;
    wr_u32be_(stbl, (uint32_t)(p - stbl));
    wr_u32be_(minf, (uint32_t)(p - minf));
    /* hdlr AFTER minf */
    wr_u32be_(p, 32u); memcpy(p + 4, "hdlr", 4); memcpy(p + 16, "vide", 4); p += 32u;
    wr_u32be_(mdia, (uint32_t)(p - mdia));
    wr_u32be_(trak, (uint32_t)(p - trak));
    wr_u32be_(moov, (uint32_t)(p - moov));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_OK(lnv_media_source_open_memory(ctx, mp4, (size_t)(p - mp4), NULL, &src));
    if (src != NULL) {
        LNV_CHECK_OK(lnv_media_source_info(src, &info));
        LNV_CHECK_EQ_U64(info.video_track_count, 1u);
        LNV_CHECK_OK(lnv_media_source_video_track_info(src, 0u, &vinfo));
        LNV_CHECK_EQ_INT(vinfo.codec, LNV_MEDIA_CODEC_AV1);
        LNV_CHECK_EQ_U64(vinfo.width, 32u);
        LNV_CHECK_EQ_U64(vinfo.height, 16u);
        lnv_media_source_destroy(src);
    }
    lnv_context_destroy(ctx);
}

/* ---- 4. Windows MF + D3D11 non-MT fallback & Debug-Layer + ASan 1000-frame concurrent test -- */

#if defined(_WIN32) && defined(LNV_HAS_RENDER2D)
static const GUID K_T_MF_MT_MAJOR     = { 0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f } };
static const GUID K_T_MF_MT_SUBTYPE   = { 0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 } };
static const GUID K_T_MF_MT_PROFILE   = { 0xad76a80b, 0x2d5c, 0x4e0b, { 0xb3, 0x75, 0x64, 0xe5, 0x20, 0x13, 0x70, 0x36 } };
static const GUID K_T_ENC_GOP_SIZE    = { 0x95f31b26, 0x95a4, 0x41aa, { 0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1 } };
static const GUID K_T_ENC_B_PICTURES  = { 0x8d390aac, 0xdc5c, 0x4200, { 0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2 } };
static const GUID K_T_MF_MT_AVG_BR    = { 0x20332624, 0xfb0d, 0x4d9e, { 0xbd, 0x0d, 0xcb, 0xf6, 0x78, 0x6c, 0x10, 0x2e } };
static const GUID K_T_MF_MT_INTERLACE = { 0xe2724bb8, 0xe676, 0x4806, { 0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd } };
static const GUID K_T_MF_MT_FSIZE     = { 0x1652c33d, 0xd6b2, 0x4012, { 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d } };
static const GUID K_T_MF_MT_FRATE     = { 0xc459a2e8, 0x3d2c, 0x4e44, { 0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0 } };
static const GUID K_T_MF_MT_PAR       = { 0xc6376a1e, 0x8d0a, 0x4027, { 0xbe, 0x45, 0x6d, 0x9a, 0x0a, 0xd3, 0x9b, 0xb6 } };
static const GUID K_T_MF_VID          = { 0x73646976, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_T_MF_H264         = { 0x34363248, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_T_MF_NV12         = { 0x3231564e, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID K_T_IID_ID3D10MT    = { 0x9b7e4e00, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };

typedef HRESULT (WINAPI *PFN_T_MFStartup_)(ULONG, DWORD);
typedef HRESULT (WINAPI *PFN_T_MFShutdown_)(void);
typedef HRESULT (WINAPI *PFN_T_MFCreateMediaType_)(IMFMediaType **);
typedef HRESULT (WINAPI *PFN_T_MFCreateSample_)(IMFSample **);
typedef HRESULT (WINAPI *PFN_T_MFCreateAttributes_)(IMFAttributes **, UINT32);
typedef HRESULT (WINAPI *PFN_T_MFCreateMemoryBuffer_)(DWORD, IMFMediaBuffer **);
typedef HRESULT (WINAPI *PFN_T_MFCreateSinkWriterFromURL_)(LPCWSTR, IMFByteStream *, IMFAttributes *, IMFSinkWriter **);

/* Synthesize a tiny runtime-only H.264 MP4 via built-in Windows IMFSinkWriter (ADR-0008 OQ-3: zero repo files). */
static bool synth_win_h264_mp4_from_(const wchar_t *out_wpath, uint32_t number0, uint32_t height)
{
    HMODULE h_plat = LoadLibraryW(L"mfplat.dll");
    HMODULE h_rw = LoadLibraryW(L"mfreadwrite.dll");
    PFN_T_MFStartup_ pStartup;
    PFN_T_MFShutdown_ pShutdown;
    PFN_T_MFCreateMediaType_ pCreateMT;
    PFN_T_MFCreateSample_ pCreateSample;
    PFN_T_MFCreateAttributes_ pCreateAttr;
    PFN_T_MFCreateMemoryBuffer_ pCreateBuf;
    PFN_T_MFCreateSinkWriterFromURL_ pCreateSW;
    IMFSinkWriter *sw = NULL;
    IMFMediaType *out_mt = NULL, *in_mt = NULL;
    IMFAttributes *enc = NULL;
    DWORD stream_idx = 0u;
    bool ok = false;
    HRESULT co_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);

    if (h_plat == NULL || h_rw == NULL) goto done;
    pStartup = (PFN_T_MFStartup_)(void *)GetProcAddress(h_plat, "MFStartup");
    pShutdown = (PFN_T_MFShutdown_)(void *)GetProcAddress(h_plat, "MFShutdown");
    pCreateMT = (PFN_T_MFCreateMediaType_)(void *)GetProcAddress(h_plat, "MFCreateMediaType");
    pCreateSample = (PFN_T_MFCreateSample_)(void *)GetProcAddress(h_plat, "MFCreateSample");
    pCreateAttr = (PFN_T_MFCreateAttributes_)(void *)GetProcAddress(h_plat, "MFCreateAttributes");
    pCreateBuf = (PFN_T_MFCreateMemoryBuffer_)(void *)GetProcAddress(h_plat, "MFCreateMemoryBuffer");
    pCreateSW = (PFN_T_MFCreateSinkWriterFromURL_)(void *)GetProcAddress(h_rw, "MFCreateSinkWriterFromURL");
    if (!pStartup || !pShutdown || !pCreateMT || !pCreateSample || !pCreateAttr || !pCreateBuf || !pCreateSW) goto done;
    if (FAILED(pStartup(MF_VERSION, MFSTARTUP_FULL))) goto done;
    DeleteFileW(out_wpath);

    if (SUCCEEDED(pCreateSW(out_wpath, NULL, NULL, &sw)) && sw != NULL &&
        SUCCEEDED(pCreateMT(&out_mt)) && SUCCEEDED(pCreateMT(&in_mt))) {
        const uint32_t W = 128u, H = height, FPS = 30u, NF = 30u;
        const UINT64 fsz = ((UINT64)W << 32) | (UINT64)H;
        const UINT64 frt = ((UINT64)FPS << 32) | 1ULL;
        const UINT64 par = (1ULL << 32) | 1ULL;
        const LONGLONG dur = 10000000LL / (LONGLONG)FPS;

        IMFMediaType_SetGUID(out_mt, &K_T_MF_MT_MAJOR, &K_T_MF_VID);
        IMFMediaType_SetGUID(out_mt, &K_T_MF_MT_SUBTYPE, &K_T_MF_H264);
        IMFMediaType_SetUINT32(out_mt, &K_T_MF_MT_AVG_BR, 4000000u);
        IMFMediaType_SetUINT32(out_mt, &K_T_MF_MT_PROFILE, 77u); /* main, which has B pictures */
        IMFMediaType_SetUINT32(out_mt, &K_T_MF_MT_INTERLACE, 2u); /* progressive */
        IMFMediaType_SetUINT64(out_mt, &K_T_MF_MT_FSIZE, fsz);
        IMFMediaType_SetUINT64(out_mt, &K_T_MF_MT_FRATE, frt);
        IMFMediaType_SetUINT64(out_mt, &K_T_MF_MT_PAR, par);

        IMFMediaType_SetGUID(in_mt, &K_T_MF_MT_MAJOR, &K_T_MF_VID);
        IMFMediaType_SetGUID(in_mt, &K_T_MF_MT_SUBTYPE, &K_T_MF_NV12);
        IMFMediaType_SetUINT32(in_mt, &K_T_MF_MT_INTERLACE, 2u);
        IMFMediaType_SetUINT64(in_mt, &K_T_MF_MT_FSIZE, fsz);
        IMFMediaType_SetUINT64(in_mt, &K_T_MF_MT_FRATE, frt);
        IMFMediaType_SetUINT64(in_mt, &K_T_MF_MT_PAR, par);

        /* A key frame every 10 pictures, and pictures that are not stored in the order they are shown in. */
        if (SUCCEEDED(pCreateAttr(&enc, 2u))) {
            IMFAttributes_SetUINT32(enc, &K_T_ENC_GOP_SIZE, 10u);
            IMFAttributes_SetUINT32(enc, &K_T_ENC_B_PICTURES, 2u);
        }
        if (SUCCEEDED(IMFSinkWriter_AddStream(sw, out_mt, &stream_idx)) &&
            SUCCEEDED(IMFSinkWriter_SetInputMediaType(sw, stream_idx, in_mt, enc)) &&
            SUCCEEDED(IMFSinkWriter_BeginWriting(sw))) {
            uint32_t fi;
            ok = true;
            for (fi = 0u; fi < NF && ok; ++fi) {
                IMFSample *smp = NULL;
                IMFMediaBuffer *mb = NULL;
                BYTE *ptr = NULL;
                const DWORD nv12_sz = W * H + (W * H) / 2u;
                if (FAILED(pCreateSample(&smp)) || FAILED(pCreateBuf(nv12_sz, &mb))) {
                    ok = false;
                } else if (SUCCEEDED(IMFMediaBuffer_Lock(mb, &ptr, NULL, NULL))) {
                    /* Solid BT.709 gray-to-white ramp across frames */
                    uint8_t yv = (uint8_t)(40u + (fi * 6u));
                    uint32_t bx, by;
                    memset(ptr, yv, W * H);
                    for (by = 40u; by < H; ++by) { /* the number of the picture, low bit at the left */
                        for (bx = 0u; bx < 120u; ++bx) ptr[by * W + bx] = (((fi + number0) >> (bx / 24u)) & 1u) != 0u ? 235u : 16u;
                    }
                    memset(ptr + W * H, 128u, (W * H) / 2u);
                    IMFMediaBuffer_Unlock(mb);
                    IMFMediaBuffer_SetCurrentLength(mb, nv12_sz);
                    IMFSample_AddBuffer(smp, mb);
                    IMFSample_SetSampleTime(smp, (LONGLONG)fi * dur);
                    IMFSample_SetSampleDuration(smp, dur);
                    if (FAILED(IMFSinkWriter_WriteSample(sw, stream_idx, smp))) ok = false;
                } else {
                    ok = false;
                }
                if (mb != NULL) IMFMediaBuffer_Release(mb);
                if (smp != NULL) IMFSample_Release(smp);
            }
            if (ok && FAILED(IMFSinkWriter_Finalize(sw))) ok = false;
        }
    }
    if (enc != NULL) IMFAttributes_Release(enc);
    if (in_mt != NULL) IMFMediaType_Release(in_mt);
    if (out_mt != NULL) IMFMediaType_Release(out_mt);
    if (sw != NULL) IMFSinkWriter_Release(sw);
    pShutdown();
done:
    if (h_rw != NULL) FreeLibrary(h_rw);
    if (h_plat != NULL) FreeLibrary(h_plat);
    if (co_hr == S_OK || co_hr == S_FALSE) CoUninitialize();
    return ok;
}

static bool synth_win_h264_mp4_(const wchar_t *out_wpath) { return synth_win_h264_mp4_from_(out_wpath, 0u, 64u); }

/* For test_media_video_mf.c: that file in memory, or one of another height, to be released with free(). NULL: it could not
 * be made. */
uint8_t *lnv_test_win_h264_(uint32_t height, size_t *out_size);
uint8_t *lnv_test_win_h264_(uint32_t height, size_t *out_size)
{
    const size_t most = 1u << 20;
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    uint8_t *data;
    FILE *fp;
    *out_size = 0u;
    if (GetTempPathW(MAX_PATH, dir) == 0u) return NULL;
    swprintf(path, MAX_PATH, L"%slnv_mf_h264_%lu.mp4", dir, (unsigned long)GetCurrentProcessId());
    if (!synth_win_h264_mp4_from_(path, 0u, height)) return NULL;
    data = (uint8_t *)malloc(most);
    fp = _wfopen(path, L"rb");
    if (data != NULL && fp != NULL) *out_size = fread(data, 1u, most, fp);
    if (fp != NULL) (void)fclose(fp);
    (void)DeleteFileW(path);
    if (*out_size == 0u || *out_size == most) {
        free(data);
        return NULL;
    }
    return data;
}

/* The first picture cannot be decoded, nor can those that refer to it. The others are where they belong. */
static void ed_run_without_first_(LnvContext *ctx, const EditFile_ *f)
{
    static const EditCase_ cases[] = {{0u, 0u, 0u}, {520u, 0u, 0u}, {0u, 80u, 0u}, {200u, 80u, 0u}, {0u, 170u, 0u}};
    uint32_t ci;
    for (ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
        const EditCase_ *c = &cases[ci];
        const double begin = (double)c->empty - (double)c->start + f->first_ms;
        LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaSource *src = NULL;
        size_t size = 0u, stco, stsz, at, end;
        uint8_t *data = ed_make_(f, c, &size);
        uint32_t n = 0u, right = 0u, key;
        LNV_REQUIRE(data != NULL);
        stco = ed_table_(data, size, "stco");
        stsz = ed_table_(data, size, "stsz");
        key = ed_rd32_(data + ed_table_(data, size, "stss") + 20u) - 1u; /* the second key frame */
        LNV_REQUIRE(stco != 0u && stsz != 0u && ed_rd32_(data + stsz + 12u) == 0u && key > 1u && key + 5u < f->pictures);
        at = ed_rd32_(data + stco + 16u);
        end = at + ed_rd32_(data + stsz + 20u);
        while (at + 5u <= end) { /* its units say that they are only there to fill space */
            data[at + 4u] = 12u;
            at += 4u + ed_rd32_(data + at);
        }
        LNV_CHECK_EQ_U64(at, end);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK);
        desc.prefer_hardware = false;
        LNV_REQUIRE(lnv_media_video_decoder_create(src, &desc, &dec) == LNV_OK);
        while (n++ < 2u * f->pictures) {
            LnvMediaVideoFrame *frame = NULL;
            LnvMediaVideoFrameInfo fi;
            LnvMediaVideoCpuPlanes planes;
            uint32_t bit, seen = 0u;
            LnvResult r = lnv_media_video_decoder_read_frame(dec, &frame);
            if (r != LNV_OK || frame == NULL) break;
            LNV_CHECK_OK(lnv_media_video_frame_info(frame, &fi));
            LNV_CHECK_OK(lnv_media_video_frame_cpu_planes(frame, &planes));
            for (bit = 0u; bit < 5u; ++bit) {
                if (planes.data[0][planes.row_pitch[0] * 52u + 12u + 24u * bit] > 126u) seen |= 1u << bit;
            }
            if (seen > key && fabs((double)fi.pts_ns / 1e6 - (begin + seen * f->step_ms)) < 0.2) right++;
            lnv_media_video_frame_release(frame);
        }
        printf("  %u of %u pictures without the first one, the second key frame is %u\n", n - 1u, f->pictures, key);
        LNV_CHECK_EQ_U64(right, f->pictures - 1u - key);
        lnv_media_video_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(data);
    }
}

/* Reads of the system end anywhere, also within what is changed in the file for it. */
static void ed_run_reads_(LnvContext *ctx, const EditFile_ *f)
{
    static const EditCase_ c = {200u, 340u, 300u};
    LnvMediaSource *src = NULL;
    size_t size = 0u, at, edts, trak, mvhd, i, n;
    uint8_t *data = ed_make_(f, &c, &size), *all, part[16];
    uint32_t end_ticks;
    LNV_REQUIRE(data != NULL);
    all = (uint8_t *)malloc(size);
    LNV_REQUIRE(all != NULL && lnv_media_source_open_memory(ctx, data, size, NULL, &src) == LNV_OK);
    at = ed_find_(data, 0u, size, "moov") + 8u;
    mvhd = ed_find_(data, at, size, "mvhd");
    trak = ed_find_(data, at, size, "trak");
    edts = ed_find_(data, trak + 8u, trak + ed_rd32_(data + trak), "edts");
    LNV_REQUIRE(mvhd != 0u && edts != 0u && src->video_tables[0].trak_at == (int64_t)trak + 4);
    LNV_CHECK_EQ_INT(lnv_mp4_stream_read_(&src->reader, 0u, all, size, (int64_t)trak + 4), size);
    LNV_CHECK(memcmp(all + edts + 4u, "free", 4u) == 0);
    /* the length: at least that of the whole track, and no more than one unit too long */
    end_ticks = (uint32_t)((f->first_ms + f->pictures * f->step_ms) * ed_rd32_(data + mvhd + 20u) / 1000.0);
    LNV_CHECK(ed_rd32_(data + mvhd + 24u) < end_ticks);
    LNV_CHECK(ed_rd32_(all + mvhd + 24u) >= end_ticks && ed_rd32_(all + mvhd + 24u) <= end_ticks + 2u);
    for (i = 0u, n = 0u; i < size; ++i) {
        if ((i < edts + 4u || i >= edts + 8u) && (i < mvhd + 24u || i >= mvhd + 28u) && all[i] != data[i]) n++;
    }
    LNV_CHECK_EQ_U64(n, 0u);
    for (at = mvhd; at < edts + 12u; ++at) {
        for (n = 1u; n <= sizeof(part); ++n) {
            LNV_CHECK_EQ_INT(lnv_mp4_stream_read_(&src->reader, at, part, n, (int64_t)trak + 4), n);
            if (memcmp(part, all + at, n) != 0) {
                printf("  %u bytes from %u\n", (unsigned)n, (unsigned)at);
                LNV_CHECK(false);
            }
        }
    }
    LNV_CHECK_EQ_INT(lnv_mp4_stream_read_(&src->reader, 0u, all, size, 0), size); /* some other track */
    LNV_CHECK(memcmp(all + trak + 4u, "free", 4u) == 0 && memcmp(all + edts + 4u, "edts", 4u) == 0);
    lnv_media_source_destroy(src);
    free(all);
    free(data);
}

/* The same through the decoder: it reads 256 KiB at a time, and the type of the edit list's box lies on the border. */
static void ed_run_border_(LnvContext *ctx, const EditFile_ *f)
{
    static const EditCase_ c = {200u, 340u, 300u};
    const double begin = 200.0 - 340.0 + f->first_ms;
    uint32_t before, n, first = 0u;
    while (begin + (first + 1u) * f->step_ms <= 201.0) first++;
    for (before = 1u; before <= 3u; ++before) { /* bytes of it before the border */
        LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaSource *src = NULL;
        size_t size = 0u, moov, trak, edts, pad;
        uint8_t *data = ed_make_(f, &c, &size), *big;
        LNV_REQUIRE(data != NULL);
        moov = ed_find_(data, 0u, size, "moov");
        trak = ed_find_(data, moov + 8u, size, "trak");
        edts = ed_find_(data, trak + 8u, trak + ed_rd32_(data + trak), "edts");
        LNV_REQUIRE(edts != 0u && edts + 100u < 262144u);
        pad = 262144u - before - (edts + 4u);
        big = (uint8_t *)calloc(1u, size + pad);
        LNV_REQUIRE(big != NULL);
        memcpy(big, data, moov);
        ed_be32_(big + moov, (uint32_t)pad);
        memcpy(big + moov + 4u, "free", 4u);
        memcpy(big + moov + pad, data + moov, size - moov);
        LNV_CHECK(memcmp(big + 262144u - before, "edts", 4u) == 0);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, big, size + pad, NULL, &src) == LNV_OK);
        desc.prefer_hardware = false;
        LNV_REQUIRE(lnv_media_video_decoder_create(src, &desc, &dec) == LNV_OK);
        for (n = first; n < first + 5u; ++n) ed_check_next_(dec, f, n, begin + n * f->step_ms, 200.0, 500.0);
        lnv_media_video_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        free(big);
        free(data);
    }
}

/* A file with the picture tracks of two others. `moov` is their last box. */
static uint8_t *ed_merge_(const uint8_t *a, size_t size_a, uint32_t id_a, const uint8_t *b, size_t size_b, uint32_t id_b,
                          size_t *out_size)
{
    const size_t moov_a = ed_find_(a, 0u, size_a, "moov"), moov_b = ed_find_(b, 0u, size_b, "moov");
    const size_t mvhd = ed_find_(a, moov_a + 8u, size_a, "mvhd");
    const size_t trak_a = ed_find_(a, moov_a + 8u, size_a, "trak"), trak_b = ed_find_(b, moov_b + 8u, size_b, "trak");
    uint8_t *d = (uint8_t *)malloc(size_a + size_b + 64u);
    size_t p, moov, k;
    if (d == NULL) return NULL;
    memcpy(d, a, moov_a);
    p = moov_a;
    ed_be32_(d + p, (uint32_t)moov_b + 8u); /* all of the other file before its moov, in one box */
    memcpy(d + p + 4u, "free", 4u);
    memcpy(d + p + 8u, b, moov_b);
    p += 8u + moov_b;
    moov = p;
    memcpy(d + p + 4u, "moov", 4u);
    p += 8u;
    memcpy(d + p, a + mvhd, ed_rd32_(a + mvhd));
    p += ed_rd32_(a + mvhd);
    for (k = 0u; k < 2u; ++k) {
        static const char *const path[] = {"mdia", "minf", "stbl", "stco"};
        const uint8_t *from = k == 0u ? a + trak_a : b + trak_b;
        const size_t n = ed_rd32_(from);
        size_t at = p, end = p + n, tkhd, i;
        memcpy(d + p, from, n);
        tkhd = ed_find_(d, p + 8u, end, "tkhd");
        ed_be32_(d + tkhd + (d[tkhd + 8u] == 1u ? 28u : 20u), k == 0u ? id_a : id_b);
        for (i = 0u; i < 4u; ++i) {
            at = ed_find_(d, at + 8u, end, path[i]);
            LNV_CHECK(at != 0u);
            if (at == 0u) break;
            end = at + ed_rd32_(d + at);
        }
        for (i = 0u; k == 1u && at != 0u && i < ed_rd32_(d + at + 12u); ++i) {
            ed_be32_(d + at + 16u + 4u * i, ed_rd32_(d + at + 16u + 4u * i) + (uint32_t)moov_a + 8u);
        }
        p += n;
    }
    ed_be32_(d + moov, (uint32_t)(p - moov));
    *out_size = p;
    return d;
}

/* Two picture tracks: the system may count them in another order than the file. */
static void ed_run_two_tracks_(LnvContext *ctx, const EditFile_ *a, const EditFile_ *b)
{
    static const EditCase_ cases[2] = {{0u, 340u, 0u}, {200u, 170u, 0u}};
    static const uint32_t ids[2][2] = {{1u, 2u}, {2u, 1u}};
    uint32_t v, k, n;
    for (v = 0u; v < 4u; ++v) {
        const EditFile_ *f[2];
        uint8_t *data[2], *both;
        size_t size[2] = {0u, 0u}, total = 0u;
        LnvMediaSource *src = NULL;
        const int failed = lnv_test_current_failed();
        f[0] = (v & 1u) != 0u ? b : a;
        f[1] = (v & 1u) != 0u ? a : b;
        for (k = 0u; k < 2u; ++k) {
            data[k] = ed_make_(f[k], &cases[k], &size[k]);
            LNV_REQUIRE(data[k] != NULL);
        }
        both = ed_merge_(data[0], size[0], ids[v >> 1u][0], data[1], size[1], ids[v >> 1u][1], &total);
        LNV_REQUIRE(both != NULL && lnv_media_source_open_memory(ctx, both, total, NULL, &src) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_video_track_count(src) == 2u);
        for (k = 0u; k < 2u; ++k) {
            const double from = (double)cases[k].empty, begin = from - (double)cases[k].start + f[k]->first_ms;
            LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
            LnvMediaVideoDecoder *dec = NULL;
            uint32_t first = 0u;
            desc.prefer_hardware = false;
            desc.track_index = k;
            while (begin + (first + 1u) * f[k]->step_ms <= from + 1.0) first++;
            LNV_REQUIRE(lnv_media_video_decoder_create(src, &desc, &dec) == LNV_OK);
            for (n = first; n < first + 4u; ++n) ed_check_next_(dec, f[k], n, begin + n * f[k]->step_ms, from, 1e9);
            LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, (int64_t)((begin + 25.0 * f[k]->step_ms) * 1e6), LNV_MEDIA_SEEK_EXACT, NULL));
            ed_check_next_(dec, f[k], 25u, begin + 25.0 * f[k]->step_ms, from, 1e9);
            lnv_media_video_decoder_destroy(dec);
        }
        if (lnv_test_current_failed() != failed) printf("  in file %u\n", v);
        lnv_media_source_destroy(src);
        free(both);
        free(data[0]);
        free(data[1]);
    }
}

/* The same for the decoder of Windows, whose versions treat edit lists differently. */
static void test_media_video_win_mf_edit_lists(void)
{
    wchar_t tmp_dir[MAX_PATH];
    wchar_t wpath[MAX_PATH];
    LnvContext *ctx = NULL;
    EditFile_ f, other;
    uint8_t *data = (uint8_t *)malloc(1u << 20), *data2 = (uint8_t *)malloc(1u << 20);
    FILE *fp;
    LNV_REQUIRE(data != NULL && data2 != NULL);
    LNV_REQUIRE(GetTempPathW(MAX_PATH, tmp_dir) > 0u);
    swprintf(wpath, MAX_PATH, L"%slnv_edits_h264_%lu.mp4", tmp_dir, (unsigned long)GetCurrentProcessId());
    LNV_REQUIRE(synth_win_h264_mp4_(wpath));
    memset(&f, 0, sizeof(f));
    fp = _wfopen(wpath, L"rb");
    LNV_REQUIRE(fp != NULL);
    f.size = fread(data, 1u, 1u << 20, fp);
    (void)fclose(fp);
    (void)DeleteFileW(wpath);
    f.data = data;
    f.pictures = 30u;
    f.step_ms = 1000.0 / 30.0;
    {
        /* Without these, half of what is checked here would be the same as for pictures that are stored in order. */
        size_t stss = ed_table_(data, f.size, "stss"), ctts = ed_table_(data, f.size, "ctts");
        size_t mdhd = ed_find_(data, ed_find_(data, 0u, f.size, "moov") + 8u, f.size, "trak");
        mdhd = ed_find_(data, mdhd + 8u, f.size, "mdia");
        mdhd = ed_find_(data, mdhd + 8u, f.size, "mdhd");
        LNV_REQUIRE(stss != 0u && ed_rd32_(data + stss + 12u) >= 3u);
        LNV_REQUIRE(ctts != 0u && ed_rd32_(data + ctts + 12u) >= 3u && mdhd != 0u);
        f.first_ms = (double)ed_rd32_(data + ctts + 20u) * 1000.0 / (double)ed_rd32_(data + mdhd + 20u);
    }
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    ed_run_(ctx, &f);
    ed_run_late_(ctx, &f);
    ed_run_without_first_(ctx, &f);
    ed_run_reads_(ctx, &f);
    ed_run_border_(ctx, &f);

    LNV_REQUIRE(synth_win_h264_mp4_from_(wpath, 2u, 64u));
    other = f;
    fp = _wfopen(wpath, L"rb");
    LNV_REQUIRE(fp != NULL);
    other.size = fread(data2, 1u, 1u << 20, fp);
    (void)fclose(fp);
    (void)DeleteFileW(wpath);
    other.data = data2;
    other.number0 = 2u;
    ed_run_two_tracks_(ctx, &f, &other);
    lnv_context_destroy(ctx);
    free(data2);
    free(data);
}

/* KI-378: fragmented MP4 (`moov` contains `mvex`) with two video tracks must hide the other tracks
 * from Windows MF so track 0 never plays track 1's pictures; if MF cannot open fragments after hiding
 * the other track it must return LNV_ERR_UNSUPPORTED rather than playing the wrong track. */
static void test_media_video_win_mf_mvex_two_tracks(void)
{
    static const EditCase_ cases[2] = {{0u, 0u, 0u}, {0u, 0u, 0u}};
    static const uint32_t ids[2][2] = {{1u, 2u}, {2u, 1u}};
    wchar_t tmp_dir[MAX_PATH];
    wchar_t wpath[MAX_PATH];
    LnvContext *ctx = NULL;
    EditFile_ f, other;
    uint8_t *data = (uint8_t *)malloc(1u << 20), *data2 = (uint8_t *)malloc(1u << 20);
    FILE *fp;
    uint32_t v, k, n;

    LNV_REQUIRE(data != NULL && data2 != NULL);
    LNV_REQUIRE(GetTempPathW(MAX_PATH, tmp_dir) > 0u);
    swprintf(wpath, MAX_PATH, L"%slnv_mvex_h264_%lu.mp4", tmp_dir, (unsigned long)GetCurrentProcessId());
    LNV_REQUIRE(synth_win_h264_mp4_(wpath));
    memset(&f, 0, sizeof(f));
    fp = _wfopen(wpath, L"rb");
    LNV_REQUIRE(fp != NULL);
    f.size = fread(data, 1u, 1u << 20, fp);
    (void)fclose(fp);
    (void)DeleteFileW(wpath);
    f.data = data;
    f.pictures = 30u;
    f.step_ms = 1000.0 / 30.0;
    {
        size_t ctts = ed_table_(data, f.size, "ctts");
        size_t mdhd = ed_find_(data, ed_find_(data, 0u, f.size, "moov") + 8u, f.size, "trak");
        mdhd = ed_find_(data, mdhd + 8u, f.size, "mdia");
        mdhd = ed_find_(data, mdhd + 8u, f.size, "mdhd");
        LNV_REQUIRE(ctts != 0u && mdhd != 0u);
        f.first_ms = (double)ed_rd32_(data + ctts + 20u) * 1000.0 / (double)ed_rd32_(data + mdhd + 20u);
    }

    LNV_REQUIRE(synth_win_h264_mp4_from_(wpath, 2u, 64u));
    other = f;
    fp = _wfopen(wpath, L"rb");
    LNV_REQUIRE(fp != NULL);
    other.size = fread(data2, 1u, 1u << 20, fp);
    (void)fclose(fp);
    (void)DeleteFileW(wpath);
    other.data = data2;
    other.number0 = 2u;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (v = 0u; v < 4u; ++v) {
        const EditFile_ *ef[2];
        uint8_t *d[2], *both, *with_mvex;
        size_t sz[2] = {0u, 0u}, total = 0u, moov;
        LnvMediaSource *src = NULL;
        const int failed = lnv_test_current_failed();
        const uint32_t id0 = ids[v >> 1u][0], id1 = ids[v >> 1u][1];

        ef[0] = (v & 1u) != 0u ? &other : &f;
        ef[1] = (v & 1u) != 0u ? &f : &other;
        for (k = 0u; k < 2u; ++k) {
            d[k] = ed_make_(ef[k], &cases[k], &sz[k]);
            LNV_REQUIRE(d[k] != NULL);
        }
        both = ed_merge_(d[0], sz[0], id0, d[1], sz[1], id1, &total);
        LNV_REQUIRE(both != NULL);

        /* Append an `mvex` box containing `trex` entries for both tracks inside `moov`. */
        with_mvex = (uint8_t *)malloc(total + 72u);
        LNV_REQUIRE(with_mvex != NULL);
        memcpy(with_mvex, both, total);
        moov = ed_find_(with_mvex, 0u, total, "moov");
        LNV_REQUIRE(moov != 0u && moov + ed_rd32_(with_mvex + moov) == total);
        {
            uint8_t *p = with_mvex + total;
            memset(p, 0, 72u);
            ed_be32_(p, 72u); memcpy(p + 4u, "mvex", 4u);
            ed_be32_(p + 8u, 32u); memcpy(p + 12u, "trex", 4u);
            ed_be32_(p + 20u, id0); ed_be32_(p + 24u, 1u);
            ed_be32_(p + 40u, 32u); memcpy(p + 44u, "trex", 4u);
            ed_be32_(p + 52u, id1); ed_be32_(p + 56u, 1u);
            ed_be32_(with_mvex + moov, ed_rd32_(with_mvex + moov) + 72u);
        }
        total += 72u;

        LNV_REQUIRE(lnv_media_source_open_memory(ctx, with_mvex, total, NULL, &src) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_video_track_count(src) == 2u);
        for (k = 0u; k < 2u; ++k) {
            LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
            LnvMediaVideoDecoder *dec = NULL;
            LnvResult cr;
            desc.prefer_hardware = false;
            desc.track_index = k;
            cr = lnv_media_video_decoder_create(src, &desc, &dec);
            LNV_CHECK_EQ_INT(cr, LNV_OK);
            if (cr == LNV_OK) {
                for (n = 0u; n < 4u; ++n) {
                    ed_check_next_(dec, ef[k], n, ef[k]->first_ms + (double)n * ef[k]->step_ms, 0.0, 1e9);
                }
                LNV_CHECK_OK(lnv_media_video_decoder_seek(dec, (int64_t)((ef[k]->first_ms + 20.0 * ef[k]->step_ms) * 1e6),
                                                          LNV_MEDIA_SEEK_EXACT, NULL));
                ed_check_next_(dec, ef[k], 20u, ef[k]->first_ms + 20.0 * ef[k]->step_ms, 0.0, 1e9);
                lnv_media_video_decoder_destroy(dec);
            }
        }

        /* Also test a real `moof`+`mdat` fragment carrying `traf` boxes for BOTH track IDs after `moov`:
         * hiding the unwanted track must still decode the requested track or fail with LNV_ERR_UNSUPPORTED,
         * never decode the wrong track. */
        if (v < 2u) {
            const size_t stco0 = ed_table_(d[0], sz[0], "stco"), stsz0 = ed_table_(d[0], sz[0], "stsz");
            const size_t stco1 = ed_table_(d[1], sz[1], "stco"), stsz1 = ed_table_(d[1], sz[1], "stsz");
            const uint32_t off0 = ed_rd32_(d[0] + stco0 + 16u), len0 = ed_rd32_(d[0] + stsz0 + 20u);
            const uint32_t off1 = ed_rd32_(d[1] + stco1 + 16u), len1 = ed_rd32_(d[1] + stsz1 + 20u);
            const size_t moof_sz = 152u;
            const size_t frag_total = total + moof_sz + 8u + (size_t)len0 + (size_t)len1;
            uint8_t *frag = (uint8_t *)malloc(frag_total);
            LnvMediaSource *fsrc = NULL;
            LNV_REQUIRE(frag != NULL && (size_t)off0 + len0 <= sz[0] && (size_t)off1 + len1 <= sz[1]);
            memcpy(frag, with_mvex, total);
            {
                uint8_t *p = frag + total;
                memset(p, 0, moof_sz + 8u);
                ed_be32_(p, (uint32_t)moof_sz); memcpy(p + 4u, "moof", 4u);
                ed_be32_(p + 8u, 16u); memcpy(p + 12u, "mfhd", 4u); ed_be32_(p + 20u, 1u);
                /* traf 0 (track id0) */
                ed_be32_(p + 24u, 64u); memcpy(p + 28u, "traf", 4u);
                ed_be32_(p + 32u, 24u); memcpy(p + 36u, "tfhd", 4u);
                ed_be32_(p + 40u, 0x00020020u); ed_be32_(p + 44u, id0); ed_be32_(p + 48u, 0x02000000u);
                ed_be32_(p + 56u, 32u); memcpy(p + 60u, "trun", 4u);
                ed_be32_(p + 64u, 0x00000301u); ed_be32_(p + 68u, 1u); ed_be32_(p + 72u, (uint32_t)(moof_sz + 8u));
                ed_be32_(p + 76u, 3000u); ed_be32_(p + 80u, len0);
                /* traf 1 (track id1) */
                ed_be32_(p + 88u, 64u); memcpy(p + 92u, "traf", 4u);
                ed_be32_(p + 96u, 24u); memcpy(p + 100u, "tfhd", 4u);
                ed_be32_(p + 104u, 0x00020020u); ed_be32_(p + 108u, id1); ed_be32_(p + 112u, 0x02000000u);
                ed_be32_(p + 120u, 32u); memcpy(p + 124u, "trun", 4u);
                ed_be32_(p + 128u, 0x00000301u); ed_be32_(p + 132u, 1u); ed_be32_(p + 136u, (uint32_t)(moof_sz + 8u + len0));
                ed_be32_(p + 140u, 3000u); ed_be32_(p + 144u, len1);
                /* mdat */
                ed_be32_(p + moof_sz, (uint32_t)(8u + len0 + len1)); memcpy(p + moof_sz + 4u, "mdat", 4u);
                memcpy(p + moof_sz + 8u, d[0] + off0, len0);
                memcpy(p + moof_sz + 8u + len0, d[1] + off1, len1);
            }
            LNV_REQUIRE(lnv_media_source_open_memory(ctx, frag, frag_total, NULL, &fsrc) == LNV_OK);
            for (k = 0u; k < 2u; ++k) {
                LnvMediaVideoDecoderDesc desc = lnv_media_video_decoder_desc_default();
                LnvMediaVideoDecoder *dec = NULL;
                LnvResult cr;
                desc.prefer_hardware = false;
                desc.track_index = k;
                cr = lnv_media_video_decoder_create(fsrc, &desc, &dec);
                printf("  mvex+moof file %u track %u -> r=%d\n", v, k, (int)cr);
                if (cr == LNV_OK) {
                    for (n = 0u; n < 4u; ++n) {
                        ed_check_next_(dec, ef[k], n, ef[k]->first_ms + (double)n * ef[k]->step_ms, 0.0, 1e9);
                    }
                    lnv_media_video_decoder_destroy(dec);
                } else {
                    LNV_CHECK_EQ_INT(cr, LNV_ERR_UNSUPPORTED);
                }
            }
            lnv_media_source_destroy(fsrc);
            free(frag);
        }
        if (lnv_test_current_failed() != failed) printf("  in mvex file %u\n", v);
        lnv_media_source_destroy(src);
        free(with_mvex);
        free(both);
        free(d[0]);
        free(d[1]);
    }
    lnv_context_destroy(ctx);
    free(data2);
    free(data);
}

typedef struct StressWorker_ {
    LnvMediaVideoDecoder *dec;
    LnvMutex              mtx;
    LnvCondVar            cv_prod;
    LnvCondVar            cv_cons;
    LnvMediaVideoFrame   *slot;
    bool                  done;
    LnvResult             err;
    uint32_t              target_frames;
    uint32_t              produced;
} StressWorker_;

static void stress_decode_worker_(void *user)
{
    StressWorker_ *w = (StressWorker_ *)user;
    while (w->produced < w->target_frames) {
        LnvMediaVideoFrame *f = NULL;
        LnvResult r = lnv_media_video_decoder_read_frame(w->dec, &f);
        if (r != LNV_OK) {
            lnv_mutex_lock(&w->mtx);
            w->err = r;
            w->done = true;
            lnv_cond_signal(&w->cv_cons);
            lnv_mutex_unlock(&w->mtx);
            return;
        }
        if (f == NULL) {
            r = lnv_media_video_decoder_seek(w->dec, 0, LNV_MEDIA_SEEK_FAST, NULL);
            if (r != LNV_OK) {
                lnv_mutex_lock(&w->mtx);
                w->err = r;
                w->done = true;
                lnv_cond_signal(&w->cv_cons);
                lnv_mutex_unlock(&w->mtx);
                return;
            }
            continue;
        }
        lnv_mutex_lock(&w->mtx);
        while (w->slot != NULL) lnv_cond_wait(&w->cv_prod, &w->mtx);
        w->slot = f;
        w->produced++;
        lnv_cond_signal(&w->cv_cons);
        lnv_mutex_unlock(&w->mtx);
    }
    lnv_mutex_lock(&w->mtx);
    w->done = true;
    lnv_cond_signal(&w->cv_cons);
    lnv_mutex_unlock(&w->mtx);
}

static void test_media_video_win_mf_d3d11_stress(void)
{
    wchar_t tmp_dir[MAX_PATH];
    wchar_t wpath[MAX_PATH];
    char utf8_path[MAX_PATH * 3];
    LnvContext *ctx = NULL;

    LNV_REQUIRE(GetTempPathW(MAX_PATH, tmp_dir) > 0u);
    swprintf(wpath, MAX_PATH, L"%slnv_t4_med02_h264_%lu.mp4", tmp_dir, (unsigned long)GetCurrentProcessId());
    LNV_REQUIRE(synth_win_h264_mp4_(wpath));
    LNV_REQUIRE(WideCharToMultiByte(CP_UTF8, 0, wpath, -1, utf8_path, (int)sizeof(utf8_path), NULL, NULL) > 0);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* A. Embedded non-MT host D3D11 device: MUST NOT enable MT and MUST report DEVICE_NOT_MULTITHREAD (RFC-0019 §1.4). */
    {
        ID3D11Device *hdev = NULL;
        ID3D11DeviceContext *hctx = NULL;
        ID3D10Multithread *hmt = NULL;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        LnvGpuD3D11Import imp;
        LnvGpuDevice *imp_gpu = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaVideoDecoderDesc vd;
        LnvMediaVideoDecoder *dec = NULL;
        LnvMediaVideoDecodeInfo di;
        LnvMediaVideoFrame *f = NULL;

        LNV_REQUIRE(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0u, &fl, 1u,
                                                D3D11_SDK_VERSION, &hdev, NULL, &hctx)));
        LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(hdev, &K_T_IID_ID3D10MT, (void **)&hmt)));
        LNV_CHECK(ID3D10Multithread_GetMultithreadProtected(hmt) == FALSE);

        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = hdev;
        imp.immediate_context = hctx;
        LNV_REQUIRE(lnv_gpu_device_import_d3d11(ctx, &imp, NULL, &imp_gpu) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, utf8_path, NULL, &src) == LNV_OK);

        vd = lnv_media_video_decoder_desc_default();
        vd.gpu = imp_gpu;
        vd.prefer_hardware = true;
        vd.allow_software_fallback = true;
        LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_video_decoder_info(dec, &di), LNV_OK);
        LNV_CHECK(!di.hardware_active);
        LNV_CHECK(!di.zero_copy_active);
        LNV_CHECK_EQ_INT(di.fallback_reason, LNV_MEDIA_HW_FALLBACK_DEVICE_NOT_MULTITHREAD);
        LNV_CHECK(ID3D10Multithread_GetMultithreadProtected(hmt) == FALSE);

        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &f) == LNV_OK && f != NULL);
        {
            LnvMediaVideoCpuPlanes cp;
            LNV_CHECK_EQ_INT(lnv_media_video_frame_cpu_planes(f, &cp), LNV_OK);
            LNV_CHECK_EQ_INT(cp.plane_count, 2u);
        }
        lnv_media_video_frame_release(f);
        lnv_media_video_decoder_destroy(dec);
        lnv_media_source_destroy(src);
        lnv_gpu_device_destroy(imp_gpu);
        ID3D10Multithread_Release(hmt);
        ID3D11DeviceContext_Release(hctx);
        ID3D11Device_Release(hdev);
    }

    /* B. D3D11 Debug Layer + ASan 1,000-frame concurrent MF DXVA decode & Render2D YUV render stress (RFC-0019 §1.4). */
    {
        LnvGpuDevice *gpu = create_test_gpu_(ctx, true);
        LNV_REQUIRE(gpu != NULL);
        {
            LnvGpuCaps gcaps;
            LnvRender2D *r2d = NULL;
            LnvGpuTexture rt = {0};
            LnvGpuTextureDesc rtd;
            LnvMediaSource *src = NULL;
            LnvMediaVideoDecoderDesc vd;
            LnvMediaVideoDecoder *dec = NULL;
            LnvMediaVideoDecodeInfo di;
            ID3D11Texture2D *transit_nv12 = NULL;
            LnvGpuTexture ty = {0}, tuv = {0};
            LnvGpuTexture cpu_ty = {0}, cpu_tuv = {0};
            StressWorker_ sw;
            LnvThread *th = NULL;
            uint32_t rendered = 0u;
            uint32_t gpu_frames = 0u;

            gcaps = lnv_gpu_caps_init();
            LNV_CHECK_OK(lnv_gpu_device_caps(gpu, &gcaps));
            printf("  win_mf_d3d11_stress: adapter='%s' (%s)\n",
                   gcaps.device_name, gcaps.software ? "WARP" : "hardware");

            LNV_REQUIRE(lnv_render2d_create(gpu, NULL, &r2d) == LNV_OK);
            memset(&rtd, 0, sizeof(rtd));
            rtd.size = (uint32_t)sizeof(rtd);
            rtd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            rtd.width = 128u;
            rtd.height = 64u;
            rtd.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
            LNV_REQUIRE(lnv_gpu_texture_create(gpu, &rtd, NULL, &rt) == LNV_OK);

            /* 1-slice NV12 transit texture for GPU zero-copy presentation (ADR-0008, RFC-0019 §2.2). */
            {
                D3D11_TEXTURE2D_DESC nd;
                LnvGpuD3D11TexturePlaneImport pi;
                memset(&nd, 0, sizeof(nd));
                nd.Width = 128u;
                nd.Height = 64u;
                nd.MipLevels = 1u;
                nd.ArraySize = 1u;
                nd.Format = DXGI_FORMAT_NV12;
                nd.SampleDesc.Count = 1u;
                nd.Usage = D3D11_USAGE_DEFAULT;
                nd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(lnv_gpu_d3d11_device(gpu), &nd, NULL, &transit_nv12)));
                memset(&pi, 0, sizeof(pi));
                pi.size = (uint32_t)sizeof(pi);
                pi.texture = transit_nv12;
                pi.plane_index = 0u;
                pi.view_format = LNV_GPU_FORMAT_R8_UNORM;
                LNV_REQUIRE(lnv_gpu_texture_import_d3d11_plane(gpu, &pi, &ty) == LNV_OK);
                pi.plane_index = 1u;
                pi.view_format = LNV_GPU_FORMAT_RG8_UNORM;
                LNV_REQUIRE(lnv_gpu_texture_import_d3d11_plane(gpu, &pi, &tuv) == LNV_OK);
            }
            {
                LnvGpuTextureDesc ptd;
                memset(&ptd, 0, sizeof(ptd));
                ptd.size = (uint32_t)sizeof(ptd);
                ptd.format = LNV_GPU_FORMAT_R8_UNORM;
                ptd.width = 128u;
                ptd.height = 64u;
                ptd.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
                LNV_REQUIRE(lnv_gpu_texture_create(gpu, &ptd, NULL, &cpu_ty) == LNV_OK);
                ptd.format = LNV_GPU_FORMAT_RG8_UNORM;
                ptd.width = 64u;
                ptd.height = 32u;
                LNV_REQUIRE(lnv_gpu_texture_create(gpu, &ptd, NULL, &cpu_tuv) == LNV_OK);
            }

            LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, utf8_path, NULL, &src) == LNV_OK);
            vd = lnv_media_video_decoder_desc_default();
            vd.gpu = gpu;
            vd.prefer_hardware = true;
            vd.allow_software_fallback = true;
            LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_media_video_decoder_info(dec, &di), LNV_OK);
            printf("  win_mf_d3d11_stress: detail='%s' hw=%d zc=%d fb=%u\n",
                   di.detail, di.hardware_active ? 1 : 0, di.zero_copy_active ? 1 : 0, (unsigned)di.fallback_reason);

            /*
             * Simulate LnvMediaPlayer's exact threading model (RFC-0019 §1.4):
             *   - Worker thread runs MF DXVA decoding (zero RHI calls)
             *   - Owner thread concurrently executes CopySubresourceRegion + Render2D YUV draw
             *     for 1,000 frames on the same ID3D11Device (protected by ID3D10Multithread).
             * Temporarily clear dec->gpu thread check for the internal worker-thread stress only.
             */
            dec->gpu = NULL;
            memset(&sw, 0, sizeof(sw));
            sw.dec = dec;
            sw.target_frames = 1000u;
            LNV_REQUIRE(lnv_mutex_init(&sw.mtx) == LNV_OK);
            LNV_REQUIRE(lnv_cond_init(&sw.cv_prod) == LNV_OK);
            LNV_REQUIRE(lnv_cond_init(&sw.cv_cons) == LNV_OK);
            LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(ctx), stress_decode_worker_, &sw, "mfstress", &th) == LNV_OK);

            for (;;) {
                LnvMediaVideoFrame *f = NULL;
                LnvMediaVideoFrameInfo fi;
                LnvGpuYuvFrame yf;
                LnvRender2DTarget tgt;
                LnvCanvas *cv = NULL;

                lnv_mutex_lock(&sw.mtx);
                while (sw.slot == NULL && !sw.done) lnv_cond_wait(&sw.cv_cons, &sw.mtx);
                f = sw.slot;
                sw.slot = NULL;
                if (f != NULL) lnv_cond_signal(&sw.cv_prod);
                else if (sw.done) { lnv_mutex_unlock(&sw.mtx); break; }
                lnv_mutex_unlock(&sw.mtx);

                LNV_REQUIRE(lnv_media_video_frame_info(f, &fi) == LNV_OK);
                LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
                memset(&yf, 0, sizeof(yf));
                yf.size = (uint32_t)sizeof(yf);
                yf.plane_count = 2u;
                yf.layout = LNV_YUV_LAYOUT_NV12;
                yf.color_space = fi.color_space;
                yf.width = fi.width;
                yf.height = fi.height;

                if (fi.is_gpu_backed) {
                    LnvMediaVideoCpuPlanes dummy_cp;
                    /* Zero-copy GPU frame must reject implicit CPU readback (RFC-0019 §3.4). */
                    LNV_CHECK_EQ_INT(lnv_media_video_frame_cpu_planes(f, &dummy_cp), LNV_ERR_UNSUPPORTED);
                    LNV_CHECK_EQ_INT(lnv_media_mf_frame_copy_d3d11_(f, gpu, transit_nv12), LNV_OK);
                    yf.planes[0] = ty;
                    yf.planes[1] = tuv;
                    gpu_frames++;
                } else {
                    LnvMediaVideoCpuPlanes cp;
                    LnvGpuTextureRegion ry, ruv;
                    LNV_REQUIRE(lnv_media_video_frame_cpu_planes(f, &cp) == LNV_OK);
                    memset(&ry, 0, sizeof(ry)); ry.width = 128u; ry.height = 64u;
                    memset(&ruv, 0, sizeof(ruv)); ruv.width = 64u; ruv.height = 32u;
                    LNV_CHECK_EQ_INT(lnv_gpu_texture_update(gpu, cpu_ty, &ry, cp.data[0], cp.row_pitch[0]), LNV_OK);
                    LNV_CHECK_EQ_INT(lnv_gpu_texture_update(gpu, cpu_tuv, &ruv, cp.data[1], cp.row_pitch[1]), LNV_OK);
                    yf.planes[0] = cpu_ty;
                    yf.planes[1] = cpu_tuv;
                }

                memset(&tgt, 0, sizeof(tgt));
                tgt.size = (uint32_t)sizeof(tgt);
                tgt.texture = rt;
                tgt.load = LNV_GPU_LOAD_CLEAR;
                tgt.clear_color = lnv_color8(0, 0, 0, 255);
                tgt.content_scale = 1.0f;
                LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
                lnv_canvas_draw_yuv(cv, &yf, lnv_rect(0.0f, 0.0f, 128.0f, 64.0f),
                                    lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_LINEAR);
                LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, cv, NULL), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);

                lnv_media_video_frame_release(f);
                rendered++;
            }

            lnv_thread_join(th);
            LNV_CHECK_EQ_INT(sw.err, LNV_OK);
            LNV_CHECK_EQ_INT(rendered, 1000u);
            printf("  win_mf_d3d11_stress: rendered=%u frames (zero_copy_gpu_frames=%u)\n",
                   (unsigned)rendered, (unsigned)gpu_frames);

            lnv_cond_destroy(&sw.cv_cons);
            lnv_cond_destroy(&sw.cv_prod);
            lnv_mutex_destroy(&sw.mtx);

            dec->gpu = gpu;
            lnv_media_video_decoder_destroy(dec);
            lnv_media_source_destroy(src);

            (void)lnv_gpu_wait_idle(gpu);
            lnv_gpu_texture_destroy(gpu, cpu_ty);
            lnv_gpu_texture_destroy(gpu, cpu_tuv);
            lnv_gpu_texture_destroy(gpu, ty);
            lnv_gpu_texture_destroy(gpu, tuv);
            lnv_gpu_texture_destroy(gpu, rt);
            lnv_render2d_destroy(r2d);
            ID3D11Texture2D_Release(transit_nv12);
            lnv_gpu_device_destroy(gpu);
        }
    }

    lnv_context_destroy(ctx);
    (void)DeleteFileW(wpath);
}

/* KI-109 regression: container MP4 avc1 declares 1024x1024 while the H.264 bitstream is 128x64.
 * MF CPU NV12 decode must clamp copy dimensions to coded_w x coded_h and never read OOB. */
static void test_media_video_win_mf_oversized_container_dims(void)
{
    wchar_t tmp_dir[MAX_PATH];
    wchar_t wpath[MAX_PATH];
    FILE *fp = NULL;
    long flen = 0;
    uint8_t *buf = NULL;
    size_t i;
    bool patched = false;
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoTrackInfo ti;
    LnvMediaVideoDecoderDesc vd;
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoFrame *f = NULL;
    LnvMediaVideoFrameInfo fi;
    LnvMediaVideoCpuPlanes cp;

    LNV_REQUIRE(GetTempPathW(MAX_PATH, tmp_dir) > 0u);
    swprintf(wpath, MAX_PATH, L"%slnv_ki109_h264_%lu.mp4", tmp_dir, (unsigned long)GetCurrentProcessId());
    if (!synth_win_h264_mp4_(wpath)) {
        printf("  SKIP media.video.win_mf_oversized_container_dims: IMFSinkWriter H.264 encoder unavailable\n");
        return;
    }

    fp = _wfopen(wpath, L"rb");
    (void)DeleteFileW(wpath);
    LNV_REQUIRE(fp != NULL);
    LNV_REQUIRE(fseek(fp, 0, SEEK_END) == 0);
    flen = ftell(fp);
    LNV_REQUIRE(flen > 64 && flen < 4 * 1024 * 1024);
    LNV_REQUIRE(fseek(fp, 0, SEEK_SET) == 0);
    buf = (uint8_t *)malloc((size_t)flen);
    LNV_REQUIRE(buf != NULL);
    LNV_REQUIRE(fread(buf, 1u, (size_t)flen, fp) == (size_t)flen);
    fclose(fp);
    fp = NULL;

    /* Patch VisualSampleEntry ('avc1') width/height (offset +24/+26 after 8-byte box header,
     * i.e. +28/+30 after the 'avc1' type tag) from 128x64 to 1024x1024. */
    for (i = 4u; i + 32u <= (size_t)flen; ++i) {
        if (memcmp(buf + i, "avc1", 4) == 0) {
            uint16_t old_w = (uint16_t)(((uint16_t)buf[i + 28u] << 8) | buf[i + 29u]);
            uint16_t old_h = (uint16_t)(((uint16_t)buf[i + 30u] << 8) | buf[i + 31u]);
            if (old_w == 128u && old_h == 64u) {
                buf[i + 28u] = (uint8_t)(1024u >> 8);
                buf[i + 29u] = (uint8_t)(1024u & 0xFFu);
                buf[i + 30u] = (uint8_t)(1024u >> 8);
                buf[i + 31u] = (uint8_t)(1024u & 0xFFu);
                patched = true;
                break;
            }
        }
    }
    LNV_REQUIRE(patched);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, buf, (size_t)flen, NULL, &src) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_video_track_info(src, 0u, &ti) == LNV_OK);
    LNV_CHECK_EQ_U64(ti.width, 1024u);
    LNV_CHECK_EQ_U64(ti.height, 1024u);

    vd = lnv_media_video_decoder_desc_default();
    vd.prefer_hardware = false;
    vd.allow_software_fallback = true;
    LNV_REQUIRE(lnv_media_video_decoder_create(src, &vd, &dec) == LNV_OK);

    LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec, &f) == LNV_OK && f != NULL);
    LNV_CHECK_EQ_INT(lnv_media_video_frame_info(f, &fi), LNV_OK);
    LNV_CHECK_EQ_U64(fi.width, 128u);
    LNV_CHECK_EQ_U64(fi.height, 64u);
    LNV_CHECK(!fi.is_gpu_backed);
    LNV_CHECK_EQ_INT(lnv_media_video_frame_cpu_planes(f, &cp), LNV_OK);
    LNV_CHECK_EQ_INT(cp.plane_count, 2u);
    LNV_CHECK_EQ_U64(cp.width[0], 128u);
    LNV_CHECK_EQ_U64(cp.height[0], 64u);
    LNV_CHECK_EQ_U64(cp.width[1], 64u);
    LNV_CHECK_EQ_U64(cp.height[1], 32u);

    lnv_media_video_frame_release(f);
    lnv_media_video_decoder_destroy(dec);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    free(buf);
}
#endif /* _WIN32 && LNV_HAS_RENDER2D */

static void test_media_video_ivf_max_pts_no_overflow(void)
{
    /* Regression test for UBSan signed integer overflow at media_video_demux.c:358
     * (pts_ns == INT64_MAX + duration_ns) discovered by fuzz_media_video_container. */
    uint8_t ivf[32 + 12 + 4];
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoTrackInfo vti;

    memset(ivf, 0, sizeof(ivf));
    memcpy(ivf + 0, "DKIF", 4);
    ivf[6] = 32u; /* header length = 32 */
    memcpy(ivf + 8, "AV01", 4);
    ivf[12] = 64u; /* width = 64 */
    ivf[14] = 64u; /* height = 64 */
    ivf[16] = 30u; /* rate = 30 */
    ivf[20] = 1u;  /* scale = 1 */
    ivf[24] = 1u;  /* frame count = 1 */
    /* Frame 0: size = 4, pts = 0x7FFFFFFFFFFFFFFF (saturates pts_ns to INT64_MAX) */
    ivf[32] = 4u;
    ivf[36] = 0xFFu;
    ivf[37] = 0xFFu;
    ivf[38] = 0xFFu;
    ivf[39] = 0xFFu;
    ivf[40] = 0xFFu;
    ivf[41] = 0xFFu;
    ivf[42] = 0xFFu;
    ivf[43] = 0x7Fu;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, ivf, sizeof(ivf), NULL, &src) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_source_video_track_count(src), 1u);
    LNV_CHECK_EQ_INT(lnv_media_source_video_track_info(src, 0u, &vti), LNV_OK);
    LNV_CHECK(vti.duration_ns >= INT64_MAX / 4); /* no time goes further than that */
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
}

static void test_media_video_dav1d_frame_size_limit(void)
{
    /* Regression for CI Fuzz smoke OOM (oom-02cb698621e3d6351fbf9a0f18e4275210f28e6f):
     * 192-byte IVF claiming 128x64 in container header but oversized AV1 OBU frame dimensions.
     * dav1d frame_size_limit must reject it before allocating multi-GiB picture buffers. */
    static const uint8_t k_oom_ivf[192] = {
        0x44u, 0x4Bu, 0x49u, 0x46u, 0x00u, 0x00u, 0x20u, 0x00u, 0x41u, 0x56u, 0x30u, 0x31u, 0x80u, 0x00u, 0x40u, 0x00u,
        0x1Eu, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x0Fu, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
        0x68u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x12u, 0x00u, 0x0Au, 0x0Du,
        0x00u, 0x00u, 0x00u, 0x2Fu, 0xFFu, 0x03u, 0xCDu, 0xAFu, 0x85u, 0x01u, 0x01u, 0x01u, 0x04u, 0x32u, 0x55u, 0x10u,
        0x00u, 0x80u, 0x40u, 0x00u, 0x01u, 0x00u, 0xB4u, 0x4Cu, 0x3Au, 0x2Fu, 0xDCu, 0x1Du, 0xFAu, 0xA9u, 0xACu, 0xE6u,
        0x87u, 0xF9u, 0x3Cu, 0x00u, 0x83u, 0xF3u, 0x46u, 0xE7u, 0xB3u, 0x1Bu, 0x79u, 0xDCu, 0x4Eu, 0x87u, 0x0Cu, 0x82u,
        0x37u, 0xD7u, 0xF0u, 0x6Fu, 0x58u, 0x9Fu, 0xC6u, 0x69u, 0x31u, 0x32u, 0xA7u, 0x24u, 0x11u, 0xBBu, 0x67u, 0x6Fu,
        0x17u, 0xFDu, 0x6Eu, 0x7Fu, 0x54u, 0x73u, 0x37u, 0x0Eu, 0x90u, 0x10u, 0xC8u, 0xE7u, 0xA5u, 0xECu, 0x65u, 0x12u,
        0x01u, 0x6Eu, 0xC2u, 0x31u, 0x62u, 0x0Du, 0xB8u, 0x8Bu, 0x00u, 0x08u, 0xC9u, 0xDAu, 0xB4u, 0xABu, 0xC1u, 0xF0u,
        0x96u, 0xACu, 0xB8u, 0xB6u, 0x20u, 0x00u, 0x00u, 0x00u, 0x01u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
        0x32u, 0x1Cu, 0x30u, 0x03u, 0xC0u, 0x80u, 0x00u, 0x00u, 0x46u, 0x84u, 0x00u, 0x00u, 0x01u, 0x50u, 0x00u, 0x24u,
        0x75u, 0x9Du, 0xB7u, 0xC4u, 0x6Du, 0x78u, 0x74u, 0xF1u, 0x3Eu, 0xF0u, 0x42u, 0x44u, 0x4Bu, 0x49u, 0x46u, 0x24u,
    };
    LnvContext *ctx = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    LnvMediaVideoFrame *frame = NULL;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, k_oom_ivf, sizeof(k_oom_ivf), NULL, &src) == LNV_OK);
    vd.prefer_hardware = false;
    vd.max_dav1d_threads = 1u;
    r = lnv_media_video_decoder_create(src, &vd, &dec);
    if (r == LNV_OK && dec != NULL) {
        r = lnv_media_video_decoder_read_frame(dec, &frame);
        LNV_CHECK(r == LNV_ERR_LIMIT_EXCEEDED || r == LNV_ERR_INVALID_DATA);
        LNV_CHECK(frame == NULL);
        lnv_media_video_decoder_destroy(dec);
    }
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
}

#if defined(LNV_TEST_MEDIA_GOLDEN) && defined(LNV_HAS_RENDER2D) && defined(LNV_TEST_MEDIA_DAV1D)
static void run_media_video_color_golden_(LnvGpuBackend backend, const char *backend_name)
{
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gpu = NULL;
    LnvRender2D *r2d = NULL;
    LnvGpuTexture rt = {0};
    LnvGpuBuffer rb = {0};
    LnvMediaSource *src709 = NULL, *src601 = NULL;
    LnvMediaVideoDecoder *dec709 = NULL, *dec601 = NULL;
    LnvMediaVideoFrame *f709 = NULL, *f601 = NULL;
    LnvMediaVideoFrameInfo fi709, fi601;
    LnvMediaVideoCpuPlanes cp709, cp601;
    LnvGpuTexture p709[3] = { {0}, {0}, {0} };
    LnvGpuTexture p601[3] = { {0}, {0}, {0} };
    LnvGpuYuvFrame yf709, yf601;
    LnvRender2DTarget tgt;
    LnvCanvas *cv = NULL;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t px[256u * 64u * 4u];
    char path[512];
    char msg[512];
    uint32_t i;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.backend = backend;
#if !defined(__APPLE__)
    if (backend == LNV_GPU_BACKEND_D3D11 && !env_truthy_("LNV_TEST_D3D11_HARDWARE")) {
        dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
#if !defined(__ANDROID__)
        if (!env_truthy_("LNV_TEST_VK_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
#endif
        if (env_truthy_("LNV_TEST_VK_VALIDATION")) dd.flags |= LNV_GPU_DEVICE_DEBUG;
    }
#endif
    r = lnv_gpu_device_create(ctx, &dd, &gpu);
    if (r != LNV_OK || gpu == NULL) {
        if (backend == LNV_GPU_BACKEND_VULKAN && getenv("LNV_TEST_VK_OPTIONAL") != NULL) {
            printf("  SKIP media.golden.%s: Vulkan loader unavailable (LNV_TEST_VK_OPTIONAL=1)\n", backend_name);
            lnv_context_destroy(ctx);
            return;
        }
        LNV_REQUIRE(r == LNV_OK && gpu != NULL);
    }

    LNV_REQUIRE(lnv_render2d_create(gpu, NULL, &r2d) == LNV_OK);
    {
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 256u;
        td.height = 64u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, NULL, &rt) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 256u * 4u * 64u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(gpu, &bd, NULL, &rb) == LNV_OK);
    }

    /* Decode first frame of BT.709 IVF and BT.601 MP4 via built-in dav1d 1.5.5. */
    {
        LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
        vd.prefer_hardware = false;

        fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src709) == LNV_OK);
        LNV_REQUIRE(lnv_media_video_decoder_create(src709, &vd, &dec709) == LNV_OK);
        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec709, &f709) == LNV_OK && f709 != NULL);
        LNV_REQUIRE(lnv_media_video_frame_info(f709, &fi709) == LNV_OK);
        LNV_REQUIRE(lnv_media_video_frame_cpu_planes(f709, &cp709) == LNV_OK);

        fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src601) == LNV_OK);
        LNV_REQUIRE(lnv_media_video_decoder_create(src601, &vd, &dec601) == LNV_OK);
        LNV_REQUIRE(lnv_media_video_decoder_read_frame(dec601, &f601) == LNV_OK && f601 != NULL);
        LNV_REQUIRE(lnv_media_video_frame_info(f601, &fi601) == LNV_OK);
        LNV_REQUIRE(lnv_media_video_frame_cpu_planes(f601, &cp601) == LNV_OK);
    }

    for (i = 0u; i < 3u; ++i) {
        LnvGpuTextureDesc td;
        LnvGpuTextureData init;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;

        td.width = cp709.width[i];
        td.height = cp709.height[i];
        init.data = cp709.data[i];
        init.row_pitch = cp709.row_pitch[i];
        LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, &init, &p709[i]) == LNV_OK);

        td.width = cp601.width[i];
        td.height = cp601.height[i];
        init.data = cp601.data[i];
        init.row_pitch = cp601.row_pitch[i];
        LNV_REQUIRE(lnv_gpu_texture_create(gpu, &td, &init, &p601[i]) == LNV_OK);
    }

    memset(&yf709, 0, sizeof(yf709));
    yf709.size = (uint32_t)sizeof(yf709);
    yf709.planes[0] = p709[0]; yf709.planes[1] = p709[1]; yf709.planes[2] = p709[2];
    yf709.plane_count = 3u;
    yf709.layout = fi709.layout;
    yf709.color_space = fi709.color_space;
    yf709.width = fi709.width;
    yf709.height = fi709.height;

    memset(&yf601, 0, sizeof(yf601));
    yf601.size = (uint32_t)sizeof(yf601);
    yf601.planes[0] = p601[0]; yf601.planes[1] = p601[1]; yf601.planes[2] = p601[2];
    yf601.plane_count = 3u;
    yf601.layout = fi601.layout;
    yf601.color_space = fi601.color_space;
    yf601.width = fi601.width;
    yf601.height = fi601.height;

    memset(&tgt, 0, sizeof(tgt));
    tgt.size = (uint32_t)sizeof(tgt);
    tgt.texture = rt;
    tgt.load = LNV_GPU_LOAD_CLEAR;
    tgt.clear_color = lnv_color8(0, 0, 0, 255);
    tgt.content_scale = 1.0f;

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
    /* Left half: BT.709 IVF; Right half: BT.601 MP4. */
    lnv_canvas_draw_yuv(cv, &yf709, lnv_rect(0.0f, 0.0f, 128.0f, 64.0f),
                        lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    lnv_canvas_draw_yuv(cv, &yf601, lnv_rect(128.0f, 0.0f, 128.0f, 64.0f),
                        lnv_color8(255, 255, 255, 255), LNV_CANVAS_SAMPLING_NEAREST);
    LNV_CHECK_EQ_INT(lnv_render2d_end(r2d, cv, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(gpu, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = 256u;
    reg.height = 64u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u * 4u);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(gpu, cmd), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(gpu, rb, 0u, px, sizeof(px)), LNV_OK);

    if (!golden_check(backend_name, "media_video_color_100", px, 256u, 64u, msg, sizeof(msg))) {
        printf("  GOLDEN FAIL (%s): %s\n", backend_name, msg);
        LNV_CHECK(false);
    }

    for (i = 0u; i < 3u; ++i) {
        lnv_gpu_texture_destroy(gpu, p709[i]);
        lnv_gpu_texture_destroy(gpu, p601[i]);
    }
    lnv_media_video_frame_release(f709);
    lnv_media_video_frame_release(f601);
    lnv_media_video_decoder_destroy(dec709);
    lnv_media_video_decoder_destroy(dec601);
    lnv_media_source_destroy(src709);
    lnv_media_source_destroy(src601);
    (void)lnv_gpu_wait_idle(gpu);
    lnv_gpu_buffer_destroy(gpu, rb);
    lnv_gpu_texture_destroy(gpu, rt);
    lnv_render2d_destroy(r2d);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
}

#  if defined(LNV_GOLDEN_D3D11)
static void test_media_video_golden_d3d11(void) { run_media_video_color_golden_(LNV_GPU_BACKEND_D3D11, "d3d11"); }
#  endif
#  if defined(LNV_GOLDEN_VULKAN)
static void test_media_video_golden_vulkan(void) { run_media_video_color_golden_(LNV_GPU_BACKEND_VULKAN, "vulkan"); }
#  endif
#  if defined(LNV_GOLDEN_METAL)
static void test_media_video_golden_metal(void) { run_media_video_color_golden_(LNV_GPU_BACKEND_METAL, "metal"); }
#  endif
#endif /* LNV_TEST_MEDIA_GOLDEN && LNV_HAS_RENDER2D && LNV_TEST_MEDIA_DAV1D */

static void test_media_video_ffmpeg_probe_and_fallback(void)
{
    LnvContext *ctx = NULL;
    LnvMediaVideoCapsQuery q;
    LnvMediaVideoCaps c;
    uint8_t vp8_ivf[32 + 12 + 4];
    LnvMediaSource *src = NULL;
    LnvMediaVideoDecoderDesc vd = lnv_media_video_decoder_desc_default();
    LnvMediaVideoDecoder *dec = NULL;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Query H.264 capability without GPU: verifies honest reporting across Windows/macOS/Linux
     * with LNV_MEDIA_FFMPEG=OFF and LNV_MEDIA_FFMPEG=ON. */
    memset(&q, 0, sizeof(q));
    q.size = (uint32_t)sizeof(q);
    q.codec = LNV_MEDIA_CODEC_H264;
    q.width = 1280u;
    q.height = 720u;
    q.bit_depth = 8u;
    LNV_CHECK_EQ_INT(lnv_media_video_caps(ctx, NULL, &q, &c), LNV_OK);
    LNV_CHECK(c.detail[0] != '\0');
    printf("  ffmpeg_probe(h264): sw=%d layer=%u detail='%s'\n",
           c.software_supported ? 1 : 0, (unsigned)c.preferred_layer, c.detail);

#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__ANDROID__)
    /* On Linux desktop without platform video framework: */
#  if !defined(LNV_TEST_MEDIA_FFMPEG)
    LNV_CHECK(!c.software_supported);
    LNV_CHECK(!c.hardware_supported);
    LNV_CHECK_EQ_INT(c.preferred_layer, LNV_MEDIA_LAYER_NONE);
    LNV_CHECK(strstr(c.detail, "LNV_MEDIA_FFMPEG=OFF") != NULL);
#  else
    /* With LNV_MEDIA_FFMPEG=ON: either dlopen succeeded (LAYER_FFMPEG) or libavcodec absent (LAYER_NONE). */
    LNV_CHECK(c.preferred_layer == LNV_MEDIA_LAYER_EXTERNAL_FFMPEG || c.preferred_layer == LNV_MEDIA_LAYER_NONE);
#  endif
#endif

    /* Synthetic VP8 IVF header: verifies graceful LNV_ERR_UNSUPPORTED when neither platform nor
     * FFmpeg provides VP8 on this machine (never crashes or returns OK with a stub). */
    memset(vp8_ivf, 0, sizeof(vp8_ivf));
    memcpy(vp8_ivf, "DKIF", 4);
    wr_u16le_(vp8_ivf + 6, 32u);
    memcpy(vp8_ivf + 8, "VP80", 4);
    wr_u16le_(vp8_ivf + 12, 64u);
    wr_u16le_(vp8_ivf + 14, 64u);
    wr_u32le_(vp8_ivf + 16, 30u);
    wr_u32le_(vp8_ivf + 20, 1u);
    wr_u32le_(vp8_ivf + 32, 4u);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, vp8_ivf, sizeof(vp8_ivf), NULL, &src) == LNV_OK);
    q.codec = LNV_MEDIA_CODEC_VP8;
    LNV_CHECK_EQ_INT(lnv_media_video_caps(ctx, NULL, &q, &c), LNV_OK);
    vd.prefer_hardware = false;
    r = lnv_media_video_decoder_create(src, &vd, &dec);
    if (!c.software_supported) {
        LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
        LNV_CHECK(dec == NULL);
    } else if (r == LNV_OK && dec != NULL) {
        lnv_media_video_decoder_destroy(dec);
    }
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
}

/* What of a decoded picture is to be seen: decoders round the size up, 360 lines to 368. */
static void test_media_video_visible(void)
{
    const int32_t none[4] = {0, 0, 0, 0}, all[4] = {0, 0, 640, 360}, odd[4] = {5, 3, 645, 363};
    const int32_t outside[4] = {0, 0, 641, 360}, before[4] = {-2, 0, 638, 360}, turned[4] = {640, 0, 0, 360};
    const int32_t beside[4] = {8, 0, 648, 360}, below[4] = {0, 16, 640, 376};
    LnvMediaVisible_ v;
    LNV_CHECK(lnv_media_visible_(640u, 368u, all, 0u, 0u, &v));
    LNV_CHECK(v.x == 0u && v.y == 0u && v.width == 640u && v.height == 360u);
    LNV_CHECK(lnv_media_visible_(656u, 368u, odd, 640u, 360u, &v));          /* from an even place on, so one more */
    LNV_CHECK(v.x == 4u && v.y == 2u && v.width == 641u && v.height == 361u);
    LNV_CHECK(lnv_media_visible_(640u, 368u, none, 640u, 360u, &v) && v.height == 360u); /* it does not say: what the file says */
    LNV_CHECK(lnv_media_visible_(640u, 368u, NULL, 640u, 360u, &v) && v.height == 360u);
    LNV_CHECK(lnv_media_visible_(640u, 368u, outside, 640u, 360u, &v) && v.width == 640u && v.height == 360u);
    LNV_CHECK(lnv_media_visible_(640u, 368u, before, 640u, 360u, &v) && v.x == 0u && v.width == 640u);
    LNV_CHECK(lnv_media_visible_(640u, 368u, turned, 640u, 360u, &v) && v.x == 0u && v.width == 640u);
    /* As large as the picture, and yet not in it: nothing is read beside the memory. */
    LNV_CHECK(lnv_media_visible_(640u, 368u, beside, 640u, 360u, &v) && v.x == 0u && v.width == 640u);
    LNV_CHECK(lnv_media_visible_(640u, 368u, below, 640u, 360u, &v) && v.y == 0u && v.height == 360u);
    LNV_CHECK(lnv_media_visible_(640u, 368u, NULL, 0u, 0u, &v) && v.height == 368u);
    LNV_CHECK(!lnv_media_visible_(0u, 368u, all, 640u, 360u, &v) && v.width == 0u && v.height == 0u);
    LNV_CHECK(!lnv_media_visible_(0xffffffffu, 368u, NULL, 0u, 0u, &v));
}

static void test_media_video_qa_nv12_bounds_and_copy(void)
{
    uint32_t w = 0u, h = 0u;
    size_t usable = 0u;
    size_t uv_off = 0u;
    uint8_t small_buf[128];
    uint8_t dst_y[128 * 80];
    uint8_t dst_uv[128 * 40];

    /* 1. Dimension clamping (container vs coded + 8K budget). */
    LNV_CHECK(lnv_media_nv12_clamp_dims_(1024u, 1024u, 128u, 64u, &w, &h));
    LNV_CHECK_EQ_U64(w, 128u);
    LNV_CHECK_EQ_U64(h, 64u);

    LNV_CHECK(lnv_media_nv12_clamp_dims_(128u, 64u, 128u, 80u, &w, &h));
    LNV_CHECK_EQ_U64(w, 128u);
    LNV_CHECK_EQ_U64(h, 64u);

    LNV_CHECK(lnv_media_nv12_clamp_dims_(0u, 0u, 128u, 64u, &w, &h));
    LNV_CHECK_EQ_U64(w, 128u);
    LNV_CHECK_EQ_U64(h, 64u);

    LNV_CHECK(!lnv_media_nv12_clamp_dims_(128u, 64u, 0u, 64u, &w, &h));
    LNV_CHECK(!lnv_media_nv12_clamp_dims_(128u, 64u, 128u, 0u, &w, &h));
    LNV_CHECK(!lnv_media_nv12_clamp_dims_(8193u, 64u, 8193u, 64u, &w, &h));
    LNV_CHECK(!lnv_media_nv12_clamp_dims_(64u, 8193u, 64u, 8193u, &w, &h));
    LNV_CHECK(!lnv_media_nv12_clamp_dims_(8192u, 8192u, 8192u, 8192u, &w, &h));
    LNV_CHECK(lnv_media_nv12_clamp_dims_(8192u, 4320u, 8192u, 4320u, &w, &h));
    LNV_CHECK(lnv_media_nv12_clamp_dims_(4320u, 8192u, 4320u, 8192u, &w, &h));
    LNV_CHECK(!lnv_media_nv12_clamp_dims_(128u, 64u, 128u, 64u, NULL, &h));

    /* 2. Subspan check (Lock2DSize buf_start / buf_len / scan0). */
    LNV_CHECK(lnv_media_nv12_subspan_(small_buf, sizeof(small_buf), small_buf, &usable));
    LNV_CHECK_EQ_U64(usable, sizeof(small_buf));
    LNV_CHECK(lnv_media_nv12_subspan_(small_buf, sizeof(small_buf), small_buf + 32u, &usable));
    LNV_CHECK_EQ_U64(usable, sizeof(small_buf) - 32u);
    LNV_CHECK(lnv_media_nv12_subspan_(small_buf, sizeof(small_buf), small_buf + sizeof(small_buf), &usable));
    LNV_CHECK_EQ_U64(usable, 0u);
    LNV_CHECK(!lnv_media_nv12_subspan_(small_buf + 16u, 64u, small_buf + 8u, &usable));
    LNV_CHECK(!lnv_media_nv12_subspan_(small_buf, 64u, small_buf + 65u, &usable));
    LNV_CHECK(!lnv_media_nv12_subspan_(NULL, 64u, small_buf, &usable));

    /* 3. Negative / zero pitch and invalid plane height rejected without touching dst. */
    memset(small_buf, 0x5Au, sizeof(small_buf));
    memset(dst_y, 0xCC, sizeof(dst_y));
    memset(dst_uv, 0xDD, sizeof(dst_uv));
    LNV_CHECK(!lnv_media_nv12_copy_checked_(small_buf, sizeof(small_buf), -16, 4u, 4u, 4u, dst_y, 16u, dst_uv, 16u));
    LNV_CHECK(!lnv_media_nv12_copy_checked_(small_buf, sizeof(small_buf), INT32_MIN, 4u, 4u, 4u, dst_y, 16u, dst_uv, 16u));
    LNV_CHECK(!lnv_media_nv12_copy_checked_(small_buf, sizeof(small_buf), 0, 4u, 4u, 4u, dst_y, 16u, dst_uv, 16u));
    LNV_CHECK(!lnv_media_nv12_copy_checked_(small_buf, sizeof(small_buf), 16, 3u, 4u, 4u, dst_y, 16u, dst_uv, 16u));
    LNV_CHECK_EQ_INT(dst_y[0], 0xCC);
    LNV_CHECK_EQ_INT(dst_uv[0], 0xDD);

    /* 4. 32-bit wrap-around in plane offset calculation (0x40000000 * 0x10000 == 0 mod 2^32) rejected safely. */
    LNV_CHECK(!lnv_media_nv12_validate_src_(small_buf, sizeof(small_buf), 0x10000, 0x40000000u, 64u, 64u, &uv_off));
    LNV_CHECK(!lnv_media_nv12_validate_src_(small_buf, 0x100000u, INT32_MAX, UINT32_MAX, 64u, 64u, &uv_off));

    /* 5. Odd width (101x65): pitch == 101 must fail (UV row needs 2*ceil(101/2) = 102 bytes). */
    {
        const uint32_t ow = 101u, oh = 65u;
        const uint32_t ocw = (ow + 1u) / 2u; /* 51 */
        const uint32_t och = (oh + 1u) / 2u; /* 33 */
        const uint32_t uv_row = ocw * 2u;    /* 102 */
        const size_t exact_req = (size_t)oh * (size_t)uv_row + (size_t)(och - 1u) * (size_t)uv_row + (size_t)uv_row;
        uint8_t *short_src = (uint8_t *)malloc(exact_req - 1u);
        uint8_t *exact_src = (uint8_t *)malloc(exact_req);
        uint32_t r, c;
        LNV_REQUIRE(short_src != NULL && exact_src != NULL);
        memset(short_src, 0x11, exact_req - 1u);
        for (r = 0u; r < oh; ++r) {
            for (c = 0u; c < ow; ++c) {
                exact_src[(size_t)r * uv_row + c] = (uint8_t)((r * 7u + c * 3u) & 0xFFu);
            }
            exact_src[(size_t)r * uv_row + ow] = 0xEEu; /* padding byte beyond odd Y width */
        }
        for (r = 0u; r < och; ++r) {
            for (c = 0u; c < uv_row; ++c) {
                exact_src[(size_t)oh * uv_row + (size_t)r * uv_row + c] = (uint8_t)((0x80u + r + c) & 0xFFu);
            }
        }

        /* Pitch == 101 (< 102) rejected even when src_len is huge. */
        LNV_CHECK(!lnv_media_nv12_copy_checked_(exact_src, exact_req, (int32_t)ow, oh, ow, oh, dst_y, 128u, dst_uv, 128u));
        /* Truncated by 1 byte rejected (ASan guarantees zero OOB read). */
        LNV_CHECK(!lnv_media_nv12_copy_checked_(short_src, exact_req - 1u, (int32_t)uv_row, oh, ow, oh, dst_y, 128u, dst_uv, 128u));
        /* Narrow destination pitches rejected. */
        LNV_CHECK(!lnv_media_nv12_copy_checked_(exact_src, exact_req, (int32_t)uv_row, oh, ow, oh, dst_y, ow - 1u, dst_uv, 128u));
        LNV_CHECK(!lnv_media_nv12_copy_checked_(exact_src, exact_req, (int32_t)uv_row, oh, ow, oh, dst_y, 128u, dst_uv, uv_row - 1u));
        /* Exact-fit buffer succeeds and copies exact Y and UV bytes. */
        memset(dst_y, 0xAA, sizeof(dst_y));
        memset(dst_uv, 0xBB, sizeof(dst_uv));
        LNV_CHECK(lnv_media_nv12_copy_checked_(exact_src, exact_req, (int32_t)uv_row, oh, ow, oh, dst_y, 128u, dst_uv, 128u));
        for (r = 0u; r < oh; ++r) {
            for (c = 0u; c < ow; ++c) {
                LNV_CHECK_EQ_INT(dst_y[(size_t)r * 128u + c], (int)((r * 7u + c * 3u) & 0xFFu));
            }
            LNV_CHECK_EQ_INT(dst_y[(size_t)r * 128u + ow], 0xAA);
        }
        for (r = 0u; r < och; ++r) {
            for (c = 0u; c < uv_row; ++c) {
                LNV_CHECK_EQ_INT(dst_uv[(size_t)r * 128u + c], (int)((0x80u + r + c) & 0xFFu));
            }
        }
        free(short_src);
        free(exact_src);
    }

    /* 6. Minimum 1x1 frame. */
    {
        uint8_t *tiny = (uint8_t *)malloc(4u);
        uint8_t dy[4] = { 0 };
        uint8_t duv[4] = { 0 };
        LNV_REQUIRE(tiny != NULL);
        tiny[0] = 0x42u; tiny[1] = 0xFFu; tiny[2] = 0x81u; tiny[3] = 0x82u;
        LNV_CHECK(!lnv_media_nv12_copy_checked_(tiny, 4u, 1, 1u, 1u, 1u, dy, 4u, duv, 4u));
        LNV_CHECK(!lnv_media_nv12_copy_checked_(tiny, 3u, 2, 1u, 1u, 1u, dy, 4u, duv, 4u));
        LNV_CHECK(lnv_media_nv12_copy_checked_(tiny, 4u, 2, 1u, 1u, 1u, dy, 4u, duv, 4u));
        LNV_CHECK_EQ_INT(dy[0], 0x42);
        LNV_CHECK_EQ_INT(duv[0], 0x81);
        LNV_CHECK_EQ_INT(duv[1], 0x82);
        free(tiny);
    }

    /* 7. Macroblock-padded src_plane_h > copy_h with tight last UV row. */
    {
        const uint32_t cw_copy = 128u, ch_copy = 64u, plane_h = 80u, pitch = 144u;
        const size_t req = (size_t)plane_h * pitch + (size_t)(32u - 1u) * pitch + cw_copy;
        uint8_t *src = (uint8_t *)malloc(req);
        LNV_REQUIRE(src != NULL);
        memset(src, 0x20, (size_t)plane_h * pitch);
        memset(src + (size_t)plane_h * pitch, 0x90, req - (size_t)plane_h * pitch);

        /* Buffer sized only for copy_h (missing plane_h padding) must fail. */
        LNV_CHECK(!lnv_media_nv12_copy_checked_(src, (size_t)ch_copy * pitch + 32u * pitch,
                                                (int32_t)pitch, plane_h, cw_copy, ch_copy,
                                                dst_y, 128u, dst_uv, 128u));
        /* One byte short of tight last UV row must fail. */
        LNV_CHECK(!lnv_media_nv12_copy_checked_(src, req - 1u, (int32_t)pitch, plane_h, cw_copy, ch_copy,
                                                dst_y, 128u, dst_uv, 128u));
        /* Exact tight last UV row succeeds and reads UV starting at plane_h * pitch. */
        LNV_CHECK(lnv_media_nv12_copy_checked_(src, req, (int32_t)pitch, plane_h, cw_copy, ch_copy,
                                               dst_y, 128u, dst_uv, 128u));
        LNV_CHECK_EQ_INT(dst_y[0], 0x20);
        LNV_CHECK_EQ_INT(dst_uv[0], 0x90);
        LNV_CHECK_EQ_INT(dst_uv[31u * 128u + 127u], 0x90);
        free(src);
    }
}

typedef struct Bits_ {
    uint8_t p[512];
    size_t  at;
} Bits_;

static void put_(Bits_ *b, uint32_t v, uint32_t count)
{
    while (count-- > 0u) {
        if (((v >> count) & 1u) != 0u) b->p[b->at / 8u] |= (uint8_t)(0x80u >> (b->at % 8u));
        b->at++;
    }
}

static void put_ue_(Bits_ *b, uint32_t v)
{
    uint32_t n = 0u;
    while (((v + 1u) >> n) > 1u) n++;
    put_(b, 0u, n);
    put_(b, v + 1u, n + 1u);
}

static void put_se_(Bits_ *b, int32_t v) { put_ue_(b, v > 0 ? 2u * (uint32_t)v - 1u : 2u * (uint32_t)-v); }

static void put_hrd_(Bits_ *b)
{
    uint32_t i;
    put_ue_(b, 1u);
    put_(b, 0x5Au, 8u);
    for (i = 0u; i < 2u; ++i) {
        put_ue_(b, 1000u);
        put_ue_(b, 77u);
        put_(b, 1u, 1u);
    }
    put_(b, 0xABCDEu, 20u);
}

/* An avcC with an H.264 sequence header; each bit of `how` is something that such a header may have. */
static size_t h264_header_(uint8_t *out, uint32_t how, uint32_t refs, uint32_t buffered, bool endless)
{
    static const uint8_t pps[] = {1u, 0u, 4u, 0x68u, 0xEEu, 0x3Cu, 0x80u};
    static const int32_t stops[3][2] = {{-8, 0}, {-3, -5}, {127, 121}}; /* the last value becomes 0: the rest is not stored */
    Bits_ b;
    const bool high = (how & 1u) != 0u, chroma3 = (how & 2u) != 0u;
    const uint32_t kind = ((how >> 3) & 3u) % 3u;
    size_t n = 8u, bytes, i;
    uint32_t zeros = 0u, k;
    memset(&b, 0, sizeof(b));
    put_(&b, 0x67u, 8u);
    put_(&b, !high ? 77u : (chroma3 ? 244u : 100u), 8u);
    put_(&b, 40u, 16u);
    if (endless) put_(&b, 0u, 32u); /* no number has so many zeros in front */
    if (endless) put_(&b, 0x80000000u, 32u);
    else put_ue_(&b, 0u);
    if (high) {
        put_ue_(&b, chroma3 ? 3u : 1u);
        if (chroma3) put_(&b, 1u, 1u);
        put_ue_(&b, 1u);
        put_ue_(&b, 2u);
        put_(&b, 1u, 1u);
        put_(&b, (how >> 2) & 1u, 1u);
        for (k = 0u; (how & 4u) != 0u && k < (chroma3 ? 12u : 8u); ++k) {
            put_(&b, k != 1u, 1u);
            if (k == 1u) continue;
            if (k % 4u == 3u) {
                for (i = 0u; i < (k < 6u ? 16u : 64u); ++i) put_se_(&b, 1);
            } else {
                put_se_(&b, stops[k % 4u][0]);
                if (stops[k % 4u][1] != 0) put_se_(&b, stops[k % 4u][1]);
            }
        }
    }
    put_ue_(&b, 5u);
    put_ue_(&b, kind);
    if (kind == 0u) put_ue_(&b, 6u);
    if (kind == 1u) {
        put_(&b, 1u, 1u);
        put_se_(&b, -3);
        put_se_(&b, 4);
        put_ue_(&b, 2u);
        put_se_(&b, 9);
        put_se_(&b, -9);
    }
    put_ue_(&b, refs);
    put_(&b, 1u, 1u);
    put_ue_(&b, 39u);
    put_ue_(&b, 29u);
    if ((how & 32u) != 0u) put_(&b, 1u, 2u); /* fields */
    else put_(&b, 1u, 1u);
    put_(&b, 0u, 1u);
    put_(&b, (how >> 6) & 1u, 1u);
    for (k = 0u; (how & 64u) != 0u && k < 4u; ++k) put_ue_(&b, k);
    put_(&b, (how >> 7) & 1u, 1u);
    if ((how & 128u) != 0u) {
        put_(&b, 1u, 1u);
        put_(&b, (how & 256u) != 0u ? 255u : 1u, 8u);
        if ((how & 256u) != 0u) put_(&b, 0x00400021u, 32u);
        put_(&b, 3u, 2u);
        put_(&b, 1u, 1u);
        put_(&b, 0xBu, 4u);
        put_(&b, 1u, 1u);
        put_(&b, 0x010101u, 24u);
        put_(&b, 1u, 1u);
        put_ue_(&b, 1u);
        put_ue_(&b, 2u);
        put_(&b, 1u, 1u);
        put_(&b, 1001u, 32u);
        put_(&b, 60000u, 32u);
        put_(&b, 1u, 1u);
        for (k = 512u; k <= 1024u; k *= 2u) {
            put_(&b, (how & k) != 0u, 1u);
            if ((how & k) != 0u) put_hrd_(&b);
        }
        if ((how & (512u | 1024u)) != 0u) put_(&b, 1u, 1u);
        put_(&b, 1u, 1u);
        put_(&b, (how >> 11) & 1u, 1u);
        if ((how & 2048u) != 0u) {
            put_(&b, 1u, 1u);
            for (k = 0u; k < 5u; ++k) put_ue_(&b, k + 1u);
            put_ue_(&b, buffered);
        }
    }
    put_(&b, 1u, 1u);
    bytes = (b.at + 7u) / 8u;
    for (i = 0u; i < bytes; ++i) { /* no start code may appear in it */
        if (zeros == 2u && b.p[i] <= 3u) {
            out[n++] = 3u;
            zeros = 0u;
        }
        out[n++] = b.p[i];
        zeros = b.p[i] == 0u ? zeros + 1u : 0u;
    }
    memcpy(out, "\x01\x64\x00\x28\xFF\xE1", 6u);
    out[6] = (uint8_t)((n - 8u) >> 8);
    out[7] = (uint8_t)(n - 8u);
    memcpy(out + n, pps, sizeof(pps));
    return n + sizeof(pps);
}

/* How many pictures a decoder keeps, from the headers of encoders. What was measured on Windows is eight less than the places
 * that the decoder of the system has for the film. */
static void test_media_video_h264_kept_pictures(void)
{
    static const struct {
        const char *avcc;
        uint32_t    kept;
    } k[] = {
        {"014d4028ffe1001a674d4028965603c0113f2e0220000003002000000781b41108a701000468ce3c80", 2u},             /* Media Foundation */
        {"0164001effe100196764001eacb405017fcb8088000003000800000301e078b17501000568ef0f2c8bfdf8f800", 1u},     /* x264 from here on */
        {"0164001effe1001a6764001eacd940a02ff970110000030001000003003c0f162d9601000668e938f2c8b0fdf8f800", 4u},
        {"01640033ffe1001c67640033ac720440a02ff970110000030001000003003c0f1831846001000668e8438f2c8bfdf8f800", 16u},
        {"0164101effe100166764101eacb81405ff2e02200000030020000007808001000568ee0f2c8bfdf8f800", 1u},           /* key frames only: 0 */
        {"0142c01effe100196742c01eda0280bfe5c044000003000400000300f03c58ba8001000568ce0f2c80", 1u},             /* baseline */
        {"0164001fffe1001a6764001facc84014016ec044000003000400000300f03c60c65801000668eae3cb22c0fdf8f800", 4u}, /* 3, and 4 to put them in order */
        {"0164001fffe1001a6764001facd9805005bb0110000003001000000303c0f18319a001000768e978f2cc00b0fdf8f800", 5u},
        {"01640020ffe1001a67640020acd940500bbf2e0220000003002000000783e2c5b2c001000668fba3cb22c0fdf8f800", 4u}, /* two fields */
    };
    uint8_t a[128];
    size_t n, i, size = 0u, seen = 0u;
    for (n = 0u; n < sizeof(k) / sizeof(k[0]); ++n) {
        size = strlen(k[n].avcc) / 2u;
        for (i = 0u; i < size; ++i) {
            const char hex[3] = {k[n].avcc[i * 2u], k[n].avcc[i * 2u + 1u], '\0'};
            a[i] = (uint8_t)strtoul(hex, NULL, 16);
        }
        LNV_CHECK_EQ_U64(lnv_media_h264_kept_pictures_(a, size), k[n].kept);
        for (i = 0u; i <= size; ++i) { /* cut off anywhere: nothing behind the end is read (ASan), and it is never too many */
            uint8_t *cut = (uint8_t *)malloc(i > 0u ? i : 1u);
            LNV_REQUIRE(cut != NULL);
            memcpy(cut, a, i);
            LNV_CHECK(lnv_media_h264_kept_pictures_(cut, i) <= 16u);
            free(cut);
        }
        for (i = 0u; i < size * 8u; ++i) { /* a wrong bit anywhere */
            a[i / 8u] ^= (uint8_t)(1u << (i % 8u));
            if (lnv_media_h264_kept_pictures_(a, size) != k[n].kept) seen++;
            LNV_CHECK(lnv_media_h264_kept_pictures_(a, size) <= 16u);
            a[i / 8u] ^= (uint8_t)(1u << (i % 8u));
        }
    }
    LNV_CHECK(seen > 0u);
    for (n = 0u; n < 4096u; ++n) {
        uint8_t h[1024];
        const uint32_t refs = (uint32_t)n % 18u, buffered = (uint32_t)(n / 5u) % 18u; /* over 16 is not possible */
        const bool says = (n & 128u) != 0u && (n & 2048u) != 0u && buffered <= 16u;
        uint32_t want = refs > 0u ? refs : 1u;
        if (says && buffered > want) want = buffered;
        if (refs > 16u) want = 0u;
        size = h264_header_(h, (uint32_t)n, refs, buffered, false);
        LNV_REQUIRE(size <= sizeof(h));
        if (lnv_media_h264_kept_pictures_(h, size) != want) {
            printf("  header %u: %u, not %u\n", (unsigned)n, lnv_media_h264_kept_pictures_(h, size), want);
            LNV_CHECK(false);
            break;
        }
        size = h264_header_(h, (uint32_t)n, refs, buffered, true);
        LNV_CHECK_EQ_U64(lnv_media_h264_kept_pictures_(h, size), 0u);
    }
    LNV_CHECK_EQ_U64(lnv_media_h264_kept_pictures_(NULL, 0u), 0u);
    {
        static const uint8_t none[] = {1u, 100u, 0u, 30u, 0xFFu, 0xE0u, 0u}; /* no sequence header at all */
        static const uint8_t ones[] = {1u, 100u, 0u, 30u, 0xFFu, 0xE1u, 0u, 5u, 0x67u, 0u, 0u, 0u, 0u}; /* a number that never ends */
        LNV_CHECK_EQ_U64(lnv_media_h264_kept_pictures_(none, sizeof(none)), 0u);
        LNV_CHECK_EQ_U64(lnv_media_h264_kept_pictures_(ones, sizeof(ones)), 0u);
    }
}

/* KI-386. The times of the system, in ns: none are below 0, and none so large that sums overflow. */
static void test_times_of_the_system(void)
{
    static const struct { int64_t t, unit, ns; } k[] = {
        { 0, 100, 0 }, { 1, 100, 100 }, { 123456789, 1000, 123456789000LL },
        { -1, 1000, 0 }, { INT64_MIN, 100, 0 },
        { INT64_MAX / 1000 + 1, 1000, INT64_MAX / 4 }, { INT64_MAX, 100, INT64_MAX / 4 }, { INT64_MAX, 1, INT64_MAX / 4 }
    };
    size_t i;
    for (i = 0u; i < LNV_ARRAY_COUNT(k); ++i) LNV_CHECK_EQ_INT(lnv_media_time_ns_(k[i].t, k[i].unit), k[i].ns);
    for (i = 1u; i <= 3u; ++i) { /* around the limit it only grows */
        const int64_t t = INT64_MAX / 4 / 100 - 2 + (int64_t)i;
        LNV_CHECK(lnv_media_time_ns_(t, 100) >= lnv_media_time_ns_(t - 1, 100));
        LNV_CHECK(lnv_media_time_ns_(t, 100) <= INT64_MAX / 4);
    }
}

LNV_TEST_SUITE(media_video) = {
    {"media.video.times_of_the_system", test_times_of_the_system},
    {"media.video.h264_kept_pictures", test_media_video_h264_kept_pictures},
    {"media.video.caps", test_media_video_caps},
    {"media.video.qa_nv12_bounds_and_copy", test_media_video_qa_nv12_bounds_and_copy},
    {"media.video.visible", test_media_video_visible},
    {"media.video.dav1d_and_render", test_media_video_dav1d_and_render},
    {"media.video.untrusted_limits", test_media_video_untrusted_limits},
#if defined(LNV_TEST_MEDIA_DAV1D)
    {"media.video.and_audio_at_once", test_media_video_and_audio_at_once},
#endif
    {"media.video.edit_lists", test_media_video_edit_lists},
    {"media.video.edit_tables", test_media_video_edit_tables},
    {"media.video.hdr", test_media_video_hdr},
    {"media.video.find_by_time", test_media_video_find_by_time},
    {"media.video.time_of_the_first_picture", test_media_video_time_of_the_first_picture},
    {"media.video.key_frames_around", test_media_video_key_frames_around},
    {"media.video.mp4_short_read_alloc_size", test_media_video_mp4_short_read_alloc_size},
    {"media.video.mp4_declared_count_not_preallocated", test_media_video_mp4_declared_count_not_preallocated},
    {"media.video.mp4_zero_size_sample", test_media_video_mp4_zero_size_sample},
    {"media.video.mp4_times_out_of_range", test_media_video_mp4_times_out_of_range},
    {"media.video.mp4_duration_bframes_and_limit", test_media_video_mp4_duration_bframes_and_limit},
    {"media.video.mp4_long_audio_track", test_media_video_mp4_long_audio_track},
    {"media.video.mp4_multitrack_sample_amplification", test_media_video_mp4_multitrack_sample_amplification},
    {"media.video.ivf_probe_fail_no_leak", test_media_video_ivf_probe_fail_no_leak},
    {"media.video.mp4_minf_before_hdlr", test_media_video_mp4_minf_before_hdlr},
    {"media.video.ivf_max_pts_no_overflow", test_media_video_ivf_max_pts_no_overflow},
    {"media.video.dav1d_frame_size_limit", test_media_video_dav1d_frame_size_limit},
    {"media.video.ffmpeg_probe_and_fallback", test_media_video_ffmpeg_probe_and_fallback},
#if defined(_WIN32) && defined(LNV_HAS_RENDER2D)
    {"media.video.win_mf_d3d11_stress", test_media_video_win_mf_d3d11_stress},
    {"media.video.win_mf_edit_lists", test_media_video_win_mf_edit_lists},
    {"media.video.win_mf_mvex_two_tracks", test_media_video_win_mf_mvex_two_tracks},
    {"media.video.win_mf_oversized_container_dims", test_media_video_win_mf_oversized_container_dims},
#endif
#if defined(__APPLE__)
    {"media.video.apple_vt_metal", lnv_test_media_video_apple_vt_},
    {"media.video.apple_10bit", lnv_test_media_video_apple_10bit_},
    {"media.video.apple_cut", lnv_test_media_video_apple_cut_},
#endif
#if defined(LNV_TEST_MEDIA_GOLDEN) && defined(LNV_HAS_RENDER2D) && defined(LNV_TEST_MEDIA_DAV1D)
#  if defined(LNV_GOLDEN_D3D11)
    {"media.golden.d3d11", test_media_video_golden_d3d11},
#  endif
#  if defined(LNV_GOLDEN_VULKAN)
    {"media.golden.vulkan", test_media_video_golden_vulkan},
#  endif
#  if defined(LNV_GOLDEN_METAL)
    {"media.golden.metal", test_media_video_golden_metal},
#  endif
#endif
};
LNV_TEST_SUITE_COUNT(media_video);
