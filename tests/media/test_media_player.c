/*
 * Lunivect Media Player unit tests (T4-MED-02 PR 3, RFC-0019 §5).
 * SPDX-License-Identifier: MIT
 *
 * Covers:
 *   - Deterministic MANUAL playback, LOOP generation increment, Render2D YUV pixel readback,
 *     240 Hz repeated acquire_frame zero heap allocation & tracking allocator zero-leak check
 *   - Async FAST / EXACT seek & coalesced/throttled SCRUB seek overridden by EXACT
 *   - 0.25x-4.0x rate control, LnvAudioOutput (offline) A/V master clock & Signalsmith Stretch,
 *     auto-mute outside [0.5, 2.0], and rate > 2.0x keyframe fallback heuristic
 *   - GPU device-lost pause & restore exact resume + trim_memory
 *   - Real background [media-worker] thread playback + async seek (TSan/ASan stress)
 */
#include "lnv_test.h"
#include "media_internal.h"
#include "lunivect/media.h"
#include "lunivect/core/time.h"
#include "lunivect/core/thread.h"

#if defined(LNV_HAS_GPU)
#  include "lunivect/gpu.h"
#endif
#if defined(LNV_HAS_RENDER2D)
#  include "lunivect/render2d.h"
#endif
#if defined(LNV_HAS_AUDIO)
#  include "lunivect/audio.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef LNV_MEDIA_FIXTURES_DIR
#  define LNV_MEDIA_FIXTURES_DIR "tests/media/fixtures"
#endif

static void mp_fixture_path_(char *out, size_t cap, const char *name)
{
    snprintf(out, cap, "%s/%s", LNV_MEDIA_FIXTURES_DIR, name);
}

#if defined(LNV_HAS_GPU) && !defined(__APPLE__)
static bool mp_env_truthy_(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}
#endif

#if defined(LNV_HAS_GPU)
static LnvGpuDevice *mp_create_test_gpu_(LnvContext *ctx, LnvResult *out_r, bool *out_optional)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvResult r;
    bool optional = false;
#if defined(_WIN32)
    dd.backend = LNV_GPU_BACKEND_D3D11;
    if (!mp_env_truthy_("LNV_TEST_D3D11_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
#elif defined(__APPLE__)
    dd.backend = LNV_GPU_BACKEND_METAL;
#elif defined(__ANDROID__)
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    if (!mp_env_truthy_("LNV_TEST_VK_VALIDATION")) dd.flags &= ~LNV_GPU_DEVICE_DEBUG;
    optional = true;
#else
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    if (!mp_env_truthy_("LNV_TEST_VK_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    if (!mp_env_truthy_("LNV_TEST_VK_VALIDATION")) dd.flags &= ~LNV_GPU_DEVICE_DEBUG;
    optional = true;
#endif
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    if (out_r != NULL) *out_r = r;
    if (out_optional != NULL) *out_optional = optional;
    if (r != LNV_OK) return NULL;
    return dev;
}
#endif

static bool mp_drain_find_event_(LnvMediaPlayer *player, LnvMediaPlayerEventType want,
                                 LnvMediaPlayerEvent *out_ev)
{
    LnvMediaPlayerEvent ev;
    bool found = false;
    while (lnv_media_player_poll_event(player, &ev)) {
        if (ev.type == want) {
            if (out_ev != NULL) *out_ev = ev;
            found = true;
        }
    }
    return found;
}

/* ---- 1. Manual playback, loop, Render2D YUV readback & steady-state zero-alloc -------------- */

static void test_media_player_manual_playback_and_loop(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.manual_playback_and_loop: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *gpu = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayer *player2 = NULL;
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    LnvAllocStats st0, st1;
    int64_t t0;
    uint32_t gen_before_loop;
    uint32_t i;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

#if defined(LNV_HAS_GPU)
    {
        LnvResult gr = LNV_OK;
        bool opt = false;
        gpu = mp_create_test_gpu_(ctx, &gr, &opt);
        if (gpu == NULL && !(opt && gr == LNV_ERR_UNSUPPORTED)) {
            LNV_REQUIRE(gr == LNV_OK);
        }
    }
#endif
    mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.gpu = gpu;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_LOOP | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    pd.video_frame_queue_count = 4u;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player2) == LNV_OK);

    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    /* Exclusive attachment guard: opening the same source on a second player returns BUSY. */
    LNV_CHECK_EQ_INT(lnv_media_player_open(player2, src), LNV_ERR_BUSY);
    lnv_media_player_destroy(player2);

    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK_EQ_INT(pos.clock_source, LNV_MEDIA_CLOCK_MONOTONIC);

    /* Step 1 frame -> FIRST_FRAME_READY event & presented frame has_frame=true, changed=true. */
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_FIRST_FRAME_READY, NULL));

#if defined(LNV_HAS_RENDER2D)
    if (gpu != NULL) {
        LnvRender2D *r2d = NULL;
        LnvGpuTexture rt = {0};
        LnvGpuBuffer rb = {0};
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvRender2DTarget tgt;
        LnvCanvas *cv = NULL;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint8_t px[128u * 64u * 4u];

        LNV_REQUIRE(lnv_render2d_create(gpu, NULL, &r2d) == LNV_OK);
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

        LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, 0, &pf) == LNV_OK);
        LNV_CHECK(pf.has_frame);
        LNV_CHECK(pf.changed);
        LNV_CHECK_EQ_INT(pf.display_width, 128u);
        LNV_CHECK_EQ_INT(pf.display_height, 64u);

        memset(&tgt, 0, sizeof(tgt));
        tgt.size = (uint32_t)sizeof(tgt);
        tgt.texture = rt;
        tgt.load = LNV_GPU_LOAD_CLEAR;
        tgt.clear_color = lnv_color8(0, 0, 0, 255);
        tgt.content_scale = 1.0f;
        LNV_REQUIRE(lnv_render2d_begin(r2d, &tgt, &cv) == LNV_OK);
        lnv_canvas_draw_yuv(cv, &pf.yuv, lnv_rect(0.0f, 0.0f, 128.0f, 64.0f),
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

        /* Verify BT.709 color bars rendered via LnvMediaPlayer GPU presentation ring. */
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

        lnv_gpu_buffer_destroy(gpu, rb);
        lnv_gpu_texture_destroy(gpu, rt);
        lnv_render2d_destroy(r2d);
    } else
#endif
    {
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, 0, &pf) == LNV_OK);
        LNV_CHECK(pf.has_frame);
        LNV_CHECK(pf.changed);
    }

    /* Repeated acquire_frame at same display timestamp (240 Hz reuse): changed=false, ZERO heap allocations! */
    lnv_tracking_allocator_stats(&tracker, &st0);
    for (i = 0u; i < 100u; ++i) {
        LnvMediaSubtitleCue cues[4];
        uint32_t ccount = 99u;
        LnvMediaPlayerEvent ev;
        LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
        LNV_CHECK(pf.has_frame);
        LNV_CHECK(!pf.changed);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_active_subtitles(player, 0, cues, 4u, &ccount), LNV_OK);
        LNV_CHECK_EQ_INT(ccount, 0u);
        (void)lnv_media_player_poll_event(player, &ev);
    }
    lnv_tracking_allocator_stats(&tracker, &st1);
    LNV_CHECK_EQ_INT(st1.total_count - st0.total_count, (uint64_t)0);

    /* Play through all 30 frames + EOF -> LOOP seamlessly seeks to 0 and increments generation. */
    LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    gen_before_loop = pos.generation;
    t0 = pos.host_time_ns;

    for (i = 1u; i <= 35u; ++i) {
        int64_t sim_t = t0 + (int64_t)i * 34000000LL;
        LNV_REQUIRE(lnv_media_player_step_manual(player, 2u, 0u) == LNV_OK);
#if defined(LNV_HAS_GPU)
        if (gpu != NULL) LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
#endif
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, sim_t, &pf) == LNV_OK);
#if defined(LNV_HAS_GPU)
        if (gpu != NULL) LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
#endif
    }
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK(pos.generation > gen_before_loop);

    LNV_CHECK_EQ_INT(lnv_media_player_pause(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_stop(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_READY);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
#if defined(LNV_HAS_GPU)
    if (gpu != NULL) {
        (void)lnv_gpu_wait_idle(gpu);
        lnv_gpu_device_destroy(gpu);
    }
#endif
    lnv_context_destroy(ctx);

    lnv_tracking_allocator_stats(&tracker, &st1);
    LNV_CHECK_EQ_INT(st1.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(st1.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&tracker);
#endif
}

/* ---- 2. Async FAST/EXACT seek & SCRUB coalescing / throttling ------------------------------- */

static void test_media_player_seek_and_scrub(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.seek_and_scrub: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvContext *ctx = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerEvent ev;
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    uint32_t g0, g1, g2;
    memset(&ev, 0, sizeof(ev));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    pd.scrub_throttle_ns = 10000000000LL; /* 10 s throttle so 2nd rapid scrub is guaranteed throttled */
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);

    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    g0 = pos.generation;

    /* 1. EXACT seek to 700 ms -> lands within 1 frame (34 ms) and increments generation. */
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 700000000LL, LNV_MEDIA_SEEK_EXACT), LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, &ev));
    LNV_CHECK(ev.generation == g0 + 1u);
    LNV_CHECK(ev.position_ns >= 666000000LL && ev.position_ns <= 734000000LL);
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, 0, &pf) == LNV_OK);
    LNV_CHECK(pf.has_frame && pf.changed);
    LNV_CHECK(pf.pts_ns >= 666000000LL && pf.pts_ns <= 734000000LL);

    /* 2. First SCRUB executes immediately (scrub_last_exec_ns == 0); rapid 2nd SCRUB is throttled. */
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 600000000LL, LNV_MEDIA_SEEK_SCRUB), LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, &ev));
    g1 = ev.generation;
    LNV_CHECK(g1 == g0 + 2u);
    /* Keyframe preview at 600 ms lands on GOP keyframe 15 (500 ms). */
    LNV_CHECK(ev.position_ns >= 490000000LL && ev.position_ns <= 510000000LL);

    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 100000000LL, LNV_MEDIA_SEEK_SCRUB), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 200000000LL, LNV_MEDIA_SEEK_SCRUB), LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    /* Throttled: must NOT have fired SEEK_COMPLETED yet! */
    LNV_CHECK(!mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, NULL));

    /* 3. Subsequent EXACT seek immediately overrides the throttled SCRUB and runs right away. */
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 300000000LL, LNV_MEDIA_SEEK_EXACT), LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, &ev));
    g2 = ev.generation;
    LNV_CHECK(g2 == g1 + 1u);
    LNV_CHECK(ev.position_ns >= 266000000LL && ev.position_ns <= 334000000LL);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* ---- 3. Rates (0.25x-4.0x), Audio master clock + Stretch + auto-mute & keyframe fallback ---- */

#if defined(LNV_HAS_AUDIO)
static uint8_t *mp_make_test_wav_(uint32_t sample_rate, uint32_t frames, size_t *out_size)
{
    uint32_t data_bytes = frames * 2u * 2u;
    uint32_t total = 44u + data_bytes;
    uint8_t *b = (uint8_t *)calloc(1u, total);
    uint32_t i;
    if (b == NULL) return NULL;
    memcpy(b + 0, "RIFF", 4);
    b[4] = (uint8_t)((total - 8u) & 0xFFu); b[5] = (uint8_t)(((total - 8u) >> 8) & 0xFFu);
    b[6] = (uint8_t)(((total - 8u) >> 16) & 0xFFu); b[7] = (uint8_t)(((total - 8u) >> 24) & 0xFFu);
    memcpy(b + 8, "WAVEfmt ", 8);
    b[16] = 16u; b[20] = 1u; b[22] = 2u;
    b[24] = (uint8_t)(sample_rate & 0xFFu); b[25] = (uint8_t)((sample_rate >> 8) & 0xFFu);
    b[26] = (uint8_t)((sample_rate >> 16) & 0xFFu); b[27] = (uint8_t)((sample_rate >> 24) & 0xFFu);
    {
        uint32_t br = sample_rate * 4u;
        b[28] = (uint8_t)(br & 0xFFu); b[29] = (uint8_t)((br >> 8) & 0xFFu);
        b[30] = (uint8_t)((br >> 16) & 0xFFu); b[31] = (uint8_t)((br >> 24) & 0xFFu);
    }
    b[32] = 4u; b[34] = 16u;
    memcpy(b + 36, "data", 4);
    b[40] = (uint8_t)(data_bytes & 0xFFu); b[41] = (uint8_t)((data_bytes >> 8) & 0xFFu);
    b[42] = (uint8_t)((data_bytes >> 16) & 0xFFu); b[43] = (uint8_t)((data_bytes >> 24) & 0xFFu);
    for (i = 0u; i < frames; ++i) {
        int16_t s = (int16_t)((i & 31u) * 500 - 8000);
        b[44u + i * 4u + 0u] = (uint8_t)(s & 0xFF);
        b[44u + i * 4u + 1u] = (uint8_t)((s >> 8) & 0xFF);
        b[44u + i * 4u + 2u] = (uint8_t)(s & 0xFF);
        b[44u + i * 4u + 3u] = (uint8_t)((s >> 8) & 0xFF);
    }
    *out_size = total;
    return b;
}
#endif

static void test_media_player_rates_and_av_sync(void)
{
    LnvContext *ctx = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPosition pos;
    LnvMediaPlayerEvent ev;
    memset(&ev, 0, sizeof(ev));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

#if defined(LNV_HAS_AUDIO)
    /* Part A: Offline AudioOutput master clock, Stretch @ 1.5x, auto-mute @ 0.25x & 4.0x. */
    {
        LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
        LnvAudioEngine *eng = NULL;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        size_t wav_sz = 0u;
        uint8_t *wav = mp_make_test_wav_(48000u, 48000u, &wav_sz);
        LnvMediaSource *asrc = NULL;
        float render_buf[1024u * 2u];

        LNV_REQUIRE(wav != NULL);
        ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
        LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
        od.mode = LNV_AUDIO_MODE_STANDARD;
        od.spec.format = LNV_AUDIO_FMT_F32;
        od.spec.channels = 2u;
        od.spec.sample_rate = 48000u;
        LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, wav_sz, NULL, &asrc) == LNV_OK);

        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.audio_output = out;
        pd.flags = LNV_MEDIA_PLAYER_MANUAL;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, asrc) == LNV_OK);

        /* Reject out-of-range rates. */
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 0.24f), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 4.01f), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        LNV_REQUIRE(lnv_media_player_step_manual(player, 0u, 4096u) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 1024u), LNV_OK);

        /* 1.0x uses AUDIO master clock. */
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.clock_source, LNV_MEDIA_CLOCK_AUDIO);
        LNV_CHECK(pos.content_ns > 0);

        /* 1.5x stays on AUDIO master clock (attaches Signalsmith Stretch). */
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 1.5f), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 1024u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.clock_source, LNV_MEDIA_CLOCK_AUDIO);

        /* 4.0x -> auto-mutes audio, emits AUDIO_MUTED_FOR_RATE (active=true), switches to MONOTONIC. */
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 4.0f), LNV_OK);
        LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE, &ev));
        LNV_CHECK(ev.active);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.clock_source, LNV_MEDIA_CLOCK_MONOTONIC);

        /* 0.25x -> remains muted & monotonic. */
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 0.25f), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.clock_source, LNV_MEDIA_CLOCK_MONOTONIC);

        /* Return to 1.0x -> emits AUDIO_MUTED_FOR_RATE (active=false), restores AUDIO clock. */
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 1.0f), LNV_OK);
        LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_AUDIO_MUTED_FOR_RATE, &ev));
        LNV_CHECK(!ev.active);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.clock_source, LNV_MEDIA_CLOCK_AUDIO);

        lnv_media_player_destroy(player);
        player = NULL;
        lnv_media_source_destroy(asrc);
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        free(wav);
    }
#endif

#if defined(LNV_TEST_MEDIA_DAV1D)
    /* Part B: Video at 4.0x lagging > 2 frame periods enters KEYFRAME_FALLBACK, exits at 1.0x. */
    {
        char path[512];
        LnvMediaSource *vsrc = NULL;
        LnvMediaPresentedFrame pf;
        int64_t t0;
        mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &vsrc) == LNV_OK);

        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, vsrc) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 4.0f), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        t0 = pos.host_time_ns;

        /* Present frame 0 when master clock is already 400 ms ahead (2 consecutive late acquires). */
        LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 100000000LL, &pf) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 120000000LL, &pf) == LNV_OK);
        LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_KEYFRAME_FALLBACK, &ev));
        LNV_CHECK(ev.active);

        /* Dropping rate back to 1.0x immediately exits keyframe fallback. */
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 1.0f), LNV_OK);
        LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_KEYFRAME_FALLBACK, &ev));
        LNV_CHECK(!ev.active);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(vsrc);
    }
#endif

    lnv_context_destroy(ctx);
}

/* ---- 4. GPU device-lost pause & restore exact resume + trim_memory -------------------------- */

static void test_media_player_device_lost_recovery(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.device_lost_recovery: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *gpu = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    LnvMediaPlayerEvent ev;
    memset(&ev, 0, sizeof(ev));
    LnvAllocStats st;
    uint32_t gen_before;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
#if defined(LNV_HAS_GPU)
    {
        LnvResult gr = LNV_OK;
        bool opt = false;
        gpu = mp_create_test_gpu_(ctx, &gr, &opt);
        if (gpu == NULL && !(opt && gr == LNV_ERR_UNSUPPORTED)) {
            LNV_REQUIRE(gr == LNV_OK);
        }
    }
#endif

    mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.gpu = gpu;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);

    /* Seek to ~400 ms and start playing. */
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 400000000LL, LNV_MEDIA_SEEK_EXACT), LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 2u, 0u) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
#if defined(LNV_HAS_GPU)
    if (gpu != NULL) LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
#endif
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, 0, &pf) == LNV_OK);
#if defined(LNV_HAS_GPU)
    if (gpu != NULL) LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
#endif
    LNV_CHECK(pf.has_frame);
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    gen_before = pos.generation;

    /* Trigger on_device_lost BEFORE device recovery (RFC-0019 §5.3.3). */
    LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_DEVICE_LOST);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED, &ev));
    LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
    LNV_CHECK(!pf.has_frame);

    /* Restore after device recovery -> resumes PLAYING at saved PTS with incremented generation. */
    LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
    LNV_CHECK(pos.generation > gen_before);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, &ev));

#if defined(LNV_HAS_GPU)
    if (gpu != NULL) LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
#endif
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, 0, &pf) == LNV_OK);
#if defined(LNV_HAS_GPU)
    if (gpu != NULL) LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
#endif
    LNV_CHECK(pf.has_frame && pf.changed);
    LNV_CHECK(pf.pts_ns >= 360000000LL);

    /* trim_memory frees idle slots while keeping currently presented frame valid. */
    LNV_CHECK_EQ_INT(lnv_media_player_trim_memory(player), LNV_OK);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
#if defined(LNV_HAS_GPU)
    if (gpu != NULL) {
        (void)lnv_gpu_wait_idle(gpu);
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

/* With a thread that decodes, between two key frames: so that coming back takes pictures that are not shown. In the
 * second round the picture is chosen anew while the device is gone, which asks for a jump as well. */
static void test_media_player_device_lost_with_a_worker(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.device_lost_with_a_worker: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    uint32_t round;
    for (round = 0u; round < 2u; ++round) {
        LnvContext *ctx = NULL;
        char path[512];
        LnvMediaSource *src = NULL;
        LnvMediaPlayerDesc pd;
        LnvMediaPlayer *player = NULL;
        LnvMediaPresentedFrame pf;
        LnvMediaPosition pos;
        int64_t deadline, lost_at;
        bool back = false;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 300000000LL, LNV_MEDIA_SEEK_EXACT), LNV_OK);
        deadline = lnv_time_now_ns() + 5000000000LL;
        while (!mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, NULL) && lnv_time_now_ns() < deadline) {
            lnv_thread_yield();
        }
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        lost_at = pos.content_ns;
        LNV_CHECK_NEAR((double)lost_at / 1e6, 300.0, 34.0);
        if (round == 1u) LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(player, 0u), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PAUSED);
        LNV_CHECK_NEAR((double)pos.content_ns / 1e6, (double)lost_at / 1e6, 34.0);
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        deadline = lnv_time_now_ns() + 5000000000LL;
        while (!back && lnv_time_now_ns() < deadline) { /* it goes on */
            LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
            back = pf.has_frame && pf.pts_ns >= lost_at + 100000000LL;
            lnv_thread_yield();
        }
        LNV_CHECK(back);
        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
#endif
}

/* ---- 5. Threaded [media-worker] playback + async seek + trim (ASan/TSan clean) -------------- */

static void test_media_player_threaded_playback_and_trim(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.threaded_playback_and_trim: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvContext *ctx = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPresentedFrame pf;
    LnvMediaPlayerEvent ev;
    bool got_first = false;
    bool got_seek = false;
    int64_t deadline;
    memset(&ev, 0, sizeof(ev));

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO; /* real [media-worker] background thread */
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);

    /* Wait up to 5 s for background worker to decode first frame. */
    deadline = lnv_time_now_ns() + 5000000000LL;
    while (!got_first && lnv_time_now_ns() < deadline) {
        if (mp_drain_find_event_(player, LNV_MEDIA_EVENT_FIRST_FRAME_READY, NULL)) {
            got_first = true;
            break;
        }
        lnv_thread_yield();
    }
    LNV_CHECK(got_first);

    LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
    LNV_CHECK(pf.has_frame);

    /* Post async EXACT seek to 500 ms and wait for SEEK_COMPLETED from worker. */
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 500000000LL, LNV_MEDIA_SEEK_EXACT), LNV_OK);
    deadline = lnv_time_now_ns() + 5000000000LL;
    while (!got_seek && lnv_time_now_ns() < deadline) {
        if (mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, &ev)) {
            got_seek = true;
            break;
        }
        lnv_thread_yield();
    }
    LNV_CHECK(got_seek);
    LNV_CHECK(ev.position_ns >= 466000000LL && ev.position_ns <= 534000000LL);

    LNV_CHECK_EQ_INT(lnv_media_player_trim_memory(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_pause(player), LNV_OK);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* ---- 6. KI-060 regression: first acquire after open/seek while PLAYING must not drain future frames -- */

static void test_media_player_seek_while_playing_no_future_drain(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.seek_while_playing_no_future_drain: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvContext *ctx = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    int64_t t_eval;
    int64_t pts0, pts1, pts2;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);

    /* Case A: initial presentation while PLAYING with 4 pre-buffered frames must not drain future frames. */
    LNV_REQUIRE(lnv_media_player_step_manual(player, 4u, 0u) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
    t_eval = pos.host_time_ns - pos.content_ns;
    if (t_eval < 1) t_eval = 1;
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t_eval, &pf) == LNV_OK);
    LNV_REQUIRE(pf.has_frame && pf.changed);
    LNV_CHECK_NEAR((double)pf.pts_ns / 1e6, 0.0, 5.0);

    /* Case B: seek while PLAYING + pre-buffer 3 future frames -> first acquire must return landed ~200 ms
     * frame (not drain to 300 ms) and leave the 3 buffered future frames available for subsequent ticks. */
    LNV_REQUIRE(lnv_media_player_seek(player, 200000000LL, LNV_MEDIA_SEEK_EXACT) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 3u, 0u) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
    t_eval = pos.host_time_ns + (200000000LL - pos.content_ns);
    if (t_eval < 1) t_eval = 1;
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t_eval, &pf) == LNV_OK);
    LNV_REQUIRE(pf.has_frame && pf.changed);
    pts0 = pf.pts_ns;
    LNV_CHECK_NEAR((double)pts0 / 1e6, 200.0, 34.0);

    /* Without stepping the decoder again, the buffered future frames must still be queued and advance in order. */
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t_eval + 35000000LL, &pf) == LNV_OK);
    LNV_REQUIRE(pf.has_frame && pf.changed);
    pts1 = pf.pts_ns;
    LNV_CHECK(pts1 > pts0);
    LNV_CHECK_NEAR((double)pts1 / 1e6, 233.333, 34.0);

    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t_eval + 70000000LL, &pf) == LNV_OK);
    LNV_REQUIRE(pf.has_frame && pf.changed);
    pts2 = pf.pts_ns;
    LNV_CHECK(pts2 > pts1);
    LNV_CHECK_NEAR((double)pts2 / 1e6, 266.667, 34.0);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* ---- T5-QA-01 regression tests -------------------------------------------------------------- */

/* [12#2][27#1] With the background worker (no LNV_MEDIA_PLAYER_MANUAL), a seek runs on the worker
   thread, but lnv_audio_stream_seek_reset is owner-thread only: the stream must still be reset, i.e.
   the up to 200 ms of pre-seek audio queued in the stream is discarded and the first audio rendered
   after the seek comes from the target. */
static void test_media_player_qa_threaded_seek_resets_audio(void)
{
#if !defined(LNV_HAS_AUDIO)
    printf("  SKIP media.player.qa_threaded_seek_resets_audio: LNV_HAS_AUDIO=OFF\n");
#else
    LnvContext *ctx = NULL;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPlayerEvent ev;
    LnvMediaPosition pos;
    size_t wav_sz = 0u;
    uint8_t *wav = mp_make_test_wav_(48000u, 96000u, &wav_sz); /* 2 s */
    float render_buf[1024u * 2u];
    float before;
    float first = 0.0f;
    bool seek_done = false;
    uint32_t f;
    int i;

    LNV_REQUIRE(wav != NULL);
    for (f = 0u; f < 96000u; ++f) { /* ramp: s16 = frame / 8 on both channels */
        int16_t v = (int16_t)(f / 8u);
        wav[44u + f * 4u + 0u] = (uint8_t)(v & 0xFF);
        wav[44u + f * 4u + 1u] = (uint8_t)((v >> 8) & 0xFF);
        wav[44u + f * 4u + 2u] = (uint8_t)(v & 0xFF);
        wav[44u + f * 4u + 3u] = (uint8_t)((v >> 8) & 0xFF);
    }
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.channels = 2u;
    od.spec.sample_rate = 48000u;
    LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, wav_sz, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.audio_output = out; /* threaded: no LNV_MEDIA_PLAYER_MANUAL */
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);
    for (i = 0; i < 10; ++i) {
        lnv_sleep_ns(2000000ULL);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 1024u), LNV_OK);
    }
    before = render_buf[1023u * 2u];

    LNV_REQUIRE(lnv_media_player_seek(player, 1500000000LL, LNV_MEDIA_SEEK_EXACT) == LNV_OK);
    for (i = 0; i < 5000 && !seek_done; ++i) {
        while (lnv_media_player_poll_event(player, &ev)) {
            if (ev.type == LNV_MEDIA_EVENT_SEEK_COMPLETED) seek_done = true;
        }
        if (!seek_done) lnv_sleep_ns(1000000ULL);
    }
    LNV_REQUIRE(seek_done);
    /* First audio after the seek that is louder than before it (the owner services the player in position()),
       taken behind the 5 ms in which the old level fades out and the new audio fades in. */
    for (i = 0; i < 2000; ++i) {
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 64u), LNV_OK);
        if (render_buf[0] > before) {
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, render_buf, 256u), LNV_OK);
            first = render_buf[255u * 2u];
            break;
        }
        lnv_sleep_ns(1000000ULL);
    }
    /* 1.5 s -> 9000 (0.27 FS); pre-seek audio is below 0.45 s -> under 2700 (0.083 FS). The bound
       leaves room for a centre pan law of up to -3 dB. */
    LNV_CHECK(first > 0.16f);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    free(wav);
#endif
}

/* [12#9, 12#10 / KI-133, KI-134] Short LnvMediaPlayerDesc must not OOB-read, and read_metadata
   on a source attached to an active LnvMediaPlayer must return LNV_ERR_BUSY. */
static void test_media_player_qa_short_desc_and_busy_metadata(void)
{
#if !defined(LNV_HAS_AUDIO)
    printf("  SKIP media.player.qa_short_desc_and_busy_metadata: LNV_HAS_AUDIO=OFF\n");
#else
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    size_t short_sz = offsetof(LnvMediaPlayerDesc, flags) + sizeof(LnvMediaPlayerFlags);
    uint8_t *short_buf = (uint8_t *)malloc(short_sz);
    uint32_t short_size_field = (uint32_t)short_sz;
    LnvMediaPlayerFlags short_flags = LNV_MEDIA_PLAYER_MANUAL;
    LnvMediaPlayer *player = NULL;
    uint8_t *wav = NULL;
    size_t wsz = 0u;
    LnvMediaSource *src = NULL;
    LnvMediaMetadata *meta = NULL;

    LNV_REQUIRE(short_buf != NULL);
    memset(short_buf, 0, short_sz);
    /* The buffer is deliberately shorter than LnvMediaPlayerDesc (an older caller's struct), so write the
       fields by offset: member access through a full-size struct pointer is out of bounds for GCC -O2. */
    memcpy(short_buf + offsetof(LnvMediaPlayerDesc, size), &short_size_field, sizeof(short_size_field));
    memcpy(short_buf + offsetof(LnvMediaPlayerDesc, flags), &short_flags, sizeof(short_flags));

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_create(ctx, (const LnvMediaPlayerDesc *)(const void *)short_buf, &player) == LNV_OK);
    free(short_buf);

    wav = mp_make_test_wav_(48000u, 4800u, &wsz);
    LNV_REQUIRE(wav != NULL);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, wsz, NULL, &src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);

    /* Source is attached to player: read_metadata must refuse with LNV_ERR_BUSY. */
    LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_ERR_BUSY);
    LNV_CHECK(meta == NULL);
    if (meta != NULL) lnv_media_metadata_destroy(meta);

    lnv_media_player_close(player);
    /* After close, source is detached and read_metadata succeeds again. */
    LNV_CHECK_EQ_INT(lnv_media_source_read_metadata(src, NULL, &meta), LNV_OK);
    if (meta != NULL) lnv_media_metadata_destroy(meta);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
    free(wav);
#endif
}

/* [12#6, 12#16 / KI-131, KI-137] Threaded playback state/rate mutation must be race-free, and
   failed select_audio_track must not leave the player stuck in PLAYING with a dead worker thread. */
static void test_media_player_qa_threaded_state_and_select_track_failure(void)
{
#if !defined(LNV_HAS_AUDIO)
    printf("  SKIP media.player.qa_threaded_state_and_select_track_failure: LNV_HAS_AUDIO=OFF\n");
    return;
#else
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od;
    LnvAudioOutput *out = NULL;
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPosition pos;
    LnvMediaPresentedFrame pf;
    uint8_t *wav = NULL;
    size_t wsz = 0u;
    float rbuf[256];
    int i;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    ed.flags |= LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
    od = lnv_audio_output_desc_default();
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.channels = 2u;
    od.spec.sample_rate = 48000u;
    LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);

    wav = mp_make_test_wav_(48000u, 48000u, &wsz);
    LNV_REQUIRE(wav != NULL);
    LNV_REQUIRE(lnv_media_source_open_memory(ctx, wav, wsz, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.audio_output = out; /* threaded */
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);

    /* 12#6: Stress concurrent owner APIs + rate mute toggling while worker thread pumps audio. */
    for (i = 0; i < 8; ++i) {
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, (i % 2 == 0) ? 2.5f : 1.0f), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, rbuf, 128u), LNV_OK);
        lnv_sleep_ns(1000000ULL);
    }

    /* 12#16: Force OOM inside select_audio_track -> must transition cleanly to ERROR (not stay PLAYING with dead worker). */
    lnv_tracking_allocator_fail_after(&tracker, 0);
    LNV_CHECK_EQ_INT(lnv_media_player_select_audio_track(player, 0u), LNV_ERR_OUT_OF_MEMORY);
    lnv_tracking_allocator_fail_after(&tracker, -1);

    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_ERROR);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
    free(wav);
#endif
}

/* [12#8 / KI-140] When all GPU presentation ring slots are still in-flight on the GPU,
   acquire_frame must grow up to LNV_MP_PRES_RING_MAX or retain the current presented frame
   (changed=false) instead of overwriting/destroying an in-flight slot's textures. */
static void test_media_player_qa_pres_ring_in_flight_no_overwrite(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D) || !defined(LNV_HAS_GPU)
    printf("  SKIP media.player.qa_pres_ring_in_flight_no_overwrite: requires AV1 + GPU\n");
    return;
#else
    LnvContext *ctx = NULL;
    LnvGpuDevice *gpu = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPosition pos;
    LnvMediaPresentedFrame pf;
    uint64_t seen_ids[8];
    uint32_t seen_count = 0u;
    bool hit_saturation = false;
    int64_t t0;
    uint32_t i, j;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    {
        LnvResult gr = LNV_OK;
        bool opt = false;
        gpu = mp_create_test_gpu_(ctx, &gr, &opt);
        if (gpu == NULL) {
            if (opt && gr == LNV_ERR_UNSUPPORTED) {
                printf("  SKIP media.player.qa_pres_ring_in_flight_no_overwrite: optional Vulkan unavailable (%s)\n",
                       lnv_result_name(gr));
                lnv_context_destroy(ctx);
                return;
            }
            LNV_REQUIRE(gr == LNV_OK);
        }
    }

    mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.gpu = gpu;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    pd.video_frame_queue_count = 8u;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
    t0 = pos.host_time_ns;

    /* Hold a single GPU frame open so completed_frame never catches up to cur_gpu_frame. */
    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    for (i = 0u; i < 6u; ++i) {
        LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + (int64_t)(i + 1u) * 34000000LL, &pf) == LNV_OK);
        LNV_CHECK(pf.has_frame);
        if (pf.changed) {
            uint64_t id = pf.yuv.planes[0].id;
            LNV_CHECK(id != 0u);
            /* Must NEVER reuse an already in-flight texture handle! */
            for (j = 0u; j < seen_count; ++j) {
                LNV_CHECK(seen_ids[j] != id);
            }
            if (seen_count < 8u) seen_ids[seen_count++] = id;
        } else {
            hit_saturation = true;
        }
    }
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
    LNV_CHECK(seen_count >= 3u && seen_count <= 4u);
    LNV_CHECK(hit_saturation);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
#endif
}

/* [KI-143 / #253] Mock video decoder wrapper returning LNV_ERR_TIMEOUT for N calls before
   delegating to the real decoder: player must neither enter ERROR nor treat TIMEOUT as EOF. */
#if defined(LNV_TEST_MEDIA_DAV1D)
static const LnvMediaVideoDecoderVtbl_ *g_timeout_orig_vtbl_ = NULL;
static uint32_t                         g_timeout_rem_ = 0u;
static uint32_t                         g_timeout_hits_ = 0u;

static LnvResult timeout_wrap_read_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    if (g_timeout_rem_ > 0u) {
        g_timeout_rem_--;
        g_timeout_hits_++;
        *out_frame = NULL;
        return LNV_ERR_TIMEOUT;
    }
    return g_timeout_orig_vtbl_->read_frame(dec, out_frame);
}

static LnvResult timeout_wrap_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns,
                                    LnvMediaSeekMode mode, int64_t *out_actual_ns)
{
    return g_timeout_orig_vtbl_->seek(dec, target_ns, mode, out_actual_ns);
}

static void timeout_wrap_destroy_(LnvMediaVideoDecoder *dec)
{
    const LnvMediaVideoDecoderVtbl_ *orig = g_timeout_orig_vtbl_;
    dec->vtbl = orig;
    if (orig != NULL) orig->destroy(dec);
}

static const LnvMediaVideoDecoderVtbl_ K_TIMEOUT_WRAP_VTBL_ = {
    timeout_wrap_read_frame_,
    timeout_wrap_seek_,
    timeout_wrap_destroy_
};
#endif

#if defined(LNV_TEST_MEDIA_DAV1D) && defined(LNV_HAS_GPU)
static const LnvMediaVideoDecoderVtbl_ *g_unread_orig_vtbl_;
static uint32_t                         g_unread_frames_;

/* Frames that say they are on the GPU, and nothing there can read them: what a decoder with a format of its own gives. */
static LnvResult mp_unread_frame_(LnvMediaVideoDecoder *dec, LnvMediaVideoFrame **out_frame)
{
    LnvResult r = g_unread_orig_vtbl_->read_frame(dec, out_frame);
    if (r == LNV_OK && *out_frame != NULL) {
        (*out_frame)->info.is_gpu_backed = true;
        g_unread_frames_++;
    }
    return r;
}

static LnvResult mp_unread_seek_(LnvMediaVideoDecoder *dec, int64_t target_ns, LnvMediaSeekMode mode, int64_t *out_actual_ns)
{
    return g_unread_orig_vtbl_->seek(dec, target_ns, mode, out_actual_ns);
}

static void mp_unread_destroy_(LnvMediaVideoDecoder *dec) { g_unread_orig_vtbl_->destroy(dec); }

static const LnvMediaVideoDecoderVtbl_ K_UNREAD_VTBL_ = {mp_unread_frame_, mp_unread_seek_, mp_unread_destroy_};
#endif

/* KI-2172: the device cannot read the pictures of the decoder. Another decoder gives them by way of the CPU, from the same place. */
static void test_media_player_unreadable_pictures(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D) || !defined(LNV_HAS_GPU)
    printf("  SKIP media.player.unreadable_pictures: no AV1 or no GPU in this build\n");
#else
    LnvContext *ctx = NULL;
    LnvGpuDevice *gpu;
    LnvResult gr = LNV_OK;
    bool optional = false;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaVideoDecoder *before;
    LnvMediaPresentedFrame pf;
    LnvMediaPosition pos;
    LnvMediaPlayerEvent ev;
    uint32_t i;
    memset(&ev, 0, sizeof(ev));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    gpu = mp_create_test_gpu_(ctx, &gr, &optional);
    if (gpu == NULL) {
        printf("  SKIP media.player.unreadable_pictures: no GPU here\n");
        LNV_CHECK(optional);
        lnv_context_destroy(ctx);
        return;
    }
    mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.gpu = gpu;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    before = lnv_media_player_video_decoder_for_test_(player);
    LNV_REQUIRE(before != NULL);
    g_unread_orig_vtbl_ = before->vtbl;
    g_unread_frames_ = 0u;
    before->vtbl = &K_UNREAD_VTBL_;
    LNV_CHECK_OK(lnv_media_player_seek(player, 200000000, LNV_MEDIA_SEEK_EXACT));
    for (i = 0u; i < 3u; ++i) LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    (void)mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, NULL);
    LNV_CHECK(g_unread_frames_ != 0u);

    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));   /* no error, and no picture yet */
    LNV_CHECK(!pf.has_frame);
    LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW, &ev));
    LNV_CHECK_EQ_INT(ev.fallback_reason, LNV_MEDIA_HW_FALLBACK_DRIVER_ERROR);
    g_unread_frames_ = 0u;

    for (i = 0u; i < 3u; ++i) LNV_CHECK_OK(lnv_media_player_step_manual(player, 1u, 0u));
    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_media_player_acquire_frame(player, 0, &pf));
    LNV_CHECK_OK(lnv_gpu_end_frame(gpu));
    LNV_CHECK_EQ_INT(g_unread_frames_, 0);                          /* it is another one */
    LNV_CHECK(pf.has_frame && pf.changed && !pf.zero_copy);
    LNV_CHECK(pf.pts_ns >= 190000000 && pf.pts_ns <= 240000000);
    LNV_CHECK_OK(lnv_media_player_position(player, &pos));
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK(!mp_drain_find_event_(player, LNV_MEDIA_EVENT_HW_FALLBACK_TO_SW, NULL));

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    (void)lnv_gpu_wait_idle(gpu);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
#endif
}

static void test_media_player_qa_video_timeout_retries_without_error_or_eof(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.qa_video_timeout_retries_without_error_or_eof: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    LnvContext *ctx = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaVideoDecoder *vdec = NULL;
    LnvMediaPosition pos;
    LnvMediaPresentedFrame pf;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);

    vdec = lnv_media_player_video_decoder_for_test_(player);
    LNV_REQUIRE(vdec != NULL && vdec->vtbl != NULL);
    g_timeout_orig_vtbl_ = vdec->vtbl;
    g_timeout_rem_ = 3u;
    g_timeout_hits_ = 0u;
    vdec->vtbl = &K_TIMEOUT_WRAP_VTBL_;

    /* First 3 steps get LNV_ERR_TIMEOUT: player must stay READY (not ERROR, not EOF). */
    for (i = 0u; i < 3u; ++i) {
        LNV_CHECK_EQ_INT(lnv_media_player_step_manual(player, 1u, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_READY);
        LNV_CHECK(!mp_drain_find_event_(player, LNV_MEDIA_EVENT_ERROR, NULL));
        LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
        LNV_CHECK(!pf.has_frame);
    }
    LNV_CHECK_EQ_INT(g_timeout_hits_, 3u);

    /* 4th step succeeds and delivers the first real decoded frame. */
    LNV_CHECK_EQ_INT(lnv_media_player_step_manual(player, 1u, 0u), LNV_OK);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_FIRST_FRAME_READY, NULL));
    LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
    LNV_CHECK(pf.has_frame && pf.changed);
    LNV_CHECK_EQ_INT(pf.display_width, 128u);
    LNV_CHECK_EQ_INT(pf.display_height, 64u);

    /* Also verify TIMEOUT right after seek does not enter ERROR or falsely mark EOF. */
    g_timeout_rem_ = 1u;
    LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 200000000LL, LNV_MEDIA_SEEK_FAST), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_step_manual(player, 1u, 0u), LNV_OK);
    LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_SEEK_COMPLETED, NULL));
    LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_READY);
    LNV_CHECK_EQ_INT(lnv_media_player_step_manual(player, 1u, 0u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
    LNV_CHECK(pf.has_frame && pf.changed);

    vdec->vtbl = g_timeout_orig_vtbl_;
    g_timeout_orig_vtbl_ = NULL;
    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_context_destroy(ctx);
#endif
}

/* [KI-1244] Reusing current_slot across GPU frames (changed == false) must refresh last_used_frame
   so the slot is neither overwritten in-place nor prematurely destroyed by trim_memory while in-flight. */
static void test_media_player_pres_ring_reuse_updates_last_used_frame(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D) || !defined(LNV_HAS_GPU)
    printf("  SKIP media.player.pres_ring_reuse_updates_last_used_frame: requires AV1 + GPU\n");
    return;
#else
    LnvContext *ctx = NULL;
    LnvGpuDevice *gpu = NULL;
    char path[512];
    LnvMediaSource *src = NULL;
    LnvMediaPlayerDesc pd;
    LnvMediaPlayer *player = NULL;
    LnvMediaPosition pos;
    LnvMediaPresentedFrame pf0, pf1, pf_reuse, pf2;
    LnvGpuTextureDesc td;
    int64_t t0;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    {
        LnvResult gr = LNV_OK;
        bool opt = false;
        gpu = mp_create_test_gpu_(ctx, &gr, &opt);
        if (gpu == NULL) {
            if (opt && gr == LNV_ERR_UNSUPPORTED) {
                printf("  SKIP media.player.pres_ring_reuse_updates_last_used_frame: optional Vulkan unavailable (%s)\n",
                       lnv_result_name(gr));
                lnv_context_destroy(ctx);
                return;
            }
            LNV_REQUIRE(gr == LNV_OK);
        }
    }

    mp_fixture_path_(path, sizeof(path), "av1_bt709_8bit_gop15.ivf");
    LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.gpu = gpu;
    pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
    pd.video_frame_queue_count = 8u;
    LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_play(player) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_position(player, &pos) == LNV_OK);
    t0 = pos.host_time_ns;

    /* GPU frame 1: upload video frame 0 into slot 0, then wait until frame 1 completes. */
    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 10000000LL, &pf0) == LNV_OK);
    LNV_CHECK(pf0.has_frame && pf0.changed);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(gpu), LNV_OK);

    /* GPU frame 2 (in-flight): reuse slot 0 (changed=false), then advance to video frame 1.
     * Slot 0 was just acquired in GPU frame 2 so it must NOT be overwritten in-place. */
    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 10000000LL, &pf_reuse) == LNV_OK);
    LNV_CHECK(pf_reuse.has_frame && !pf_reuse.changed);
    LNV_CHECK_EQ_U64(pf_reuse.yuv.planes[0].id, pf0.yuv.planes[0].id);
    /* Second acquire in the same GPU frame must also keep slot 0 alive. */
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 10000000LL, &pf_reuse) == LNV_OK);
    LNV_CHECK(pf_reuse.has_frame && !pf_reuse.changed);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 50000000LL, &pf1) == LNV_OK);
    LNV_CHECK(pf1.has_frame && pf1.changed);
    LNV_CHECK(pf1.yuv.planes[0].id != pf0.yuv.planes[0].id);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(gpu), LNV_OK);

    /* GPU frame 3 (in-flight): reuse slot 1 (changed=false), switch to video frame 2 (slot 0),
     * then call trim_memory while GPU frame 3 is still open -> slot 1 must stay alive! */
    LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 50000000LL, &pf_reuse) == LNV_OK);
    LNV_CHECK(pf_reuse.has_frame && !pf_reuse.changed);
    LNV_CHECK_EQ_U64(pf_reuse.yuv.planes[0].id, pf1.yuv.planes[0].id);
    LNV_REQUIRE(lnv_media_player_step_manual(player, 1u, 0u) == LNV_OK);
    LNV_REQUIRE(lnv_media_player_acquire_frame(player, t0 + 90000000LL, &pf2) == LNV_OK);
    LNV_CHECK(pf2.has_frame && pf2.changed);
    LNV_CHECK(pf2.yuv.planes[0].id != pf1.yuv.planes[0].id);
    LNV_CHECK_EQ_INT(lnv_media_player_trim_memory(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_texture_desc(gpu, pf1.yuv.planes[0], &td), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);

    /* After GPU frame 3 completes, trim_memory must now reclaim idle slot 1. */
    LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(gpu), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_media_player_trim_memory(player), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_texture_desc(gpu, pf1.yuv.planes[0], &td), LNV_ERR_STALE_HANDLE);

    lnv_media_player_destroy(player);
    lnv_media_source_destroy(src);
    lnv_gpu_device_destroy(gpu);
    lnv_context_destroy(ctx);
#endif
}

typedef struct MpFailMemReader_ {
    const uint8_t *data;
    size_t         size;
    size_t         pos;
    bool           fail;
} MpFailMemReader_;

static int64_t mp_fail_mem_read_(void *user, void *buf, size_t bytes)
{
    MpFailMemReader_ *r = (MpFailMemReader_ *)user;
    size_t left;
    if (r->fail) return -1;
    if (r->pos >= r->size) return 0;
    left = r->size - r->pos;
    if (bytes > left) bytes = left;
    memcpy(buf, r->data + r->pos, bytes);
    r->pos += bytes;
    return (int64_t)bytes;
}

static int64_t mp_fail_mem_seek_(void *user, int64_t offset, LnvMediaSeekOrigin origin)
{
    MpFailMemReader_ *r = (MpFailMemReader_ *)user;
    int64_t base = origin == LNV_MEDIA_SEEK_CUR ? (int64_t)r->pos
                 : origin == LNV_MEDIA_SEEK_END ? (int64_t)r->size : 0;
    int64_t to = base + offset;
    if (to < 0 || (size_t)to > r->size) return -1;
    r->pos = (size_t)to;
    return to;
}

static int64_t mp_fail_mem_size_(void *user) { return (int64_t)((MpFailMemReader_ *)user)->size; }

static uint8_t *mp_load_file_(const char *path, size_t *out_size)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf = NULL;
    long sz;
    if (f == NULL) return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (sz = ftell(f)) <= 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL || fread(buf, 1u, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_size = (size_t)sz;
    return buf;
}

/* [KI-1249] Verify on_device_restored rollback on seek/worker-start failure and deferred
   select_video_track during DEVICE_LOST. */
static void test_media_player_device_lost_rollback_and_track_select(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.device_lost_rollback_and_track_select: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    char path[512];
    size_t file_sz = 0u;
    uint8_t *file_buf = NULL;

    mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
    file_buf = mp_load_file_(path, &file_sz);
    LNV_REQUIRE(file_buf != NULL && file_sz > 0u);

    /* Subcase 1: seek failure inside on_device_restored rolls back video_dec and stays DEVICE_LOST. */
    {
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaPlayerDesc pd;
        LnvMediaPlayer *player = NULL;
        LnvMediaReader rd;
        MpFailMemReader_ mr;
        LnvMediaPosition pos;
        LnvResult r;

        memset(&mr, 0, sizeof(mr));
        mr.data = file_buf;
        mr.size = file_sz;
        memset(&rd, 0, sizeof(rd));
        rd.size = (uint32_t)sizeof(rd);
        rd.read = mp_fail_mem_read_;
        rd.seek = mp_fail_mem_seek_;
        rd.total_size = mp_fail_mem_size_;
        rd.user = &mr;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_reader(ctx, &rd, NULL, &src) == LNV_OK);
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) == NULL);

        mr.fail = true;
        r = lnv_media_player_on_device_restored(player);
        LNV_CHECK(r != LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) == NULL);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_DEVICE_LOST);
        LNV_CHECK(!mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, NULL));

        /* Retry after transient IO failure resolves must succeed cleanly. */
        mr.fail = false;
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) != NULL);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
        LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, NULL));

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }

    /* Subcase 2: worker-start OOM inside on_device_restored rolls back cleanly to DEVICE_LOST. */
    {
        LnvTrackingAllocator tracker;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaPlayerDesc pd;
        LnvMediaPlayer *player = NULL;
        LnvMediaPosition pos;
        LnvAllocStats st;
        int64_t deadline;
        int n;
        bool reached_ok = false;

        lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
        cd.allocator = &tracker.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, file_buf, file_sz, NULL, &src) == LNV_OK);
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        deadline = lnv_time_now_ns() + 5000000000LL;
        while (!mp_drain_find_event_(player, LNV_MEDIA_EVENT_FIRST_FRAME_READY, NULL) &&
               lnv_time_now_ns() < deadline) {
            lnv_thread_yield();
        }
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
        (void)mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_LOST_PAUSED, NULL);

        /* Sweep allocator failure point from 0 up until restore succeeds (covering decoder, seek, and thread create). */
        for (n = 0; n < 64 && !reached_ok; ++n) {
            LnvResult r;
            lnv_tracking_allocator_fail_after(&tracker, n);
            r = lnv_media_player_on_device_restored(player);
            lnv_tracking_allocator_fail_after(&tracker, -1);
            if (r == LNV_OK) {
                reached_ok = true;
                LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
                LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
                LNV_CHECK(mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, NULL));
            } else {
                LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) == NULL);
                LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
                LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_DEVICE_LOST);
                LNV_CHECK(!mp_drain_find_event_(player, LNV_MEDIA_EVENT_DEVICE_RESTORED, NULL));
            }
        }
        LNV_CHECK(reached_ok && n >= 2);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tracker, &st);
        LNV_CHECK_EQ_U64(st.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tracker);
    }

    /* Subcase 3: select_video_track during DEVICE_LOST only records the choice and defers opening until restore. */
    {
        LnvContext *ctx = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaPlayerDesc pd;
        LnvMediaPlayer *player = NULL;
        LnvMediaPosition pos;
        LnvMediaPresentedFrame pf;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_media_source_open_memory(ctx, file_buf, file_sz, NULL, &src) == LNV_OK);
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_MANUAL | LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);

        /* Re-selecting track 0 during DEVICE_LOST must NOT open a decoder yet. */
        LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(player, 0u), LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) == NULL);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_DEVICE_LOST);

        /* Selecting video OFF during DEVICE_LOST takes effect upon restore. */
        LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(player, UINT32_MAX), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_DEVICE_LOST);
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) == NULL);

        /* Re-enabling track 0 during a second DEVICE_LOST opens it on restore and delivers frames. */
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(player, 0u), LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) == NULL);
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);
        LNV_CHECK(lnv_media_player_video_decoder_for_test_(player) != NULL);
        LNV_CHECK_EQ_INT(lnv_media_player_acquire_frame(player, 0, &pf), LNV_OK);
        LNV_CHECK(pf.has_frame);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }

    free(file_buf);
#endif
}

/* KI-2181: seeking while the GPU device is lost (before on_device_lost arrives) must not fail into ERROR
 * or lose PLAYING state; it waits for recovery, executes the seek on restore, and resumes PLAYING. */
static void test_media_player_seek_during_gpu_device_loss(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D) || !defined(LNV_HAS_GPU)
    printf("  SKIP media.player.seek_during_gpu_device_loss: requires AV1 and GPU\n");
#else
    int mode; /* 0: manual step, 1: real worker thread */
    for (mode = 0; mode < 2; ++mode) {
        LnvContext *ctx = NULL;
        LnvGpuDevice *gpu = NULL;
        LnvMediaSource *src = NULL;
        LnvMediaPlayer *player = NULL;
        LnvMediaPlayerDesc pd = lnv_media_player_desc_default();
        LnvMediaPresentedFrame pf;
        LnvMediaPlayerEvent ev;
        LnvMediaPosition pos;
        char path[512];
        LnvResult gr = LNV_OK;
        bool opt = false, saw_error = false, saw_seek = false, saw_restored = false;

        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        gpu = mp_create_test_gpu_(ctx, &gr, &opt);
        if (gpu == NULL) {
            lnv_context_destroy(ctx);
            if (opt && gr == LNV_ERR_UNSUPPORTED) return;
            LNV_REQUIRE(gr == LNV_OK);
        }

        mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);

        pd.gpu = gpu;
        pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO | (mode == 0 ? LNV_MEDIA_PLAYER_MANUAL : 0u);
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);
        if (mode == 0) {
            LNV_CHECK_EQ_INT(lnv_media_player_step_manual(player, 2u, 0u), LNV_OK);
        } else {
            lnv_sleep_ns(40000000ULL);
        }

        /* Lose GPU device BEFORE app notifies player, then user seeks while PLAYING. */
        LNV_CHECK_EQ_INT(lnv_gpu_device_simulate_loss(gpu), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_seek(player, 600000000LL, LNV_MEDIA_SEEK_EXACT), LNV_OK);
        if (mode == 0) {
            LNV_CHECK_EQ_INT(lnv_media_player_step_manual(player, 1u, 0u), LNV_ERR_DEVICE_LOST);
        } else {
            lnv_sleep_ns(60000000ULL);
        }

        while (lnv_media_player_poll_event(player, &ev)) {
            if (ev.type == LNV_MEDIA_EVENT_ERROR) saw_error = true;
        }
        LNV_CHECK(!saw_error);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
        LNV_CHECK_EQ_INT(pos.content_ns, 600000000LL);

        /* App runs standard recovery sequence: on_device_lost -> recover -> on_device_restored. */
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_device_recover(gpu), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);

        while (lnv_media_player_poll_event(player, &ev)) {
            if (ev.type == LNV_MEDIA_EVENT_ERROR) saw_error = true;
            if (ev.type == LNV_MEDIA_EVENT_SEEK_COMPLETED) saw_seek = true;
            if (ev.type == LNV_MEDIA_EVENT_DEVICE_RESTORED) saw_restored = true;
        }
        LNV_CHECK(!saw_error);
        LNV_CHECK(saw_seek);
        LNV_CHECK(saw_restored);
        LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_MEDIA_PLAYER_PLAYING);
        LNV_CHECK(pos.content_ns >= 550000000LL);

        LNV_REQUIRE(lnv_gpu_begin_frame(gpu, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_acquire_frame(player, 0, &pf) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_end_frame(gpu), LNV_OK);
        LNV_CHECK(pf.has_frame);
        LNV_CHECK(pf.pts_ns >= 550000000LL);

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        (void)lnv_gpu_wait_idle(gpu);
        lnv_gpu_device_destroy(gpu);
        lnv_context_destroy(ctx);
    }
#endif
}

/* AM3: reading player->state in select_video_track / on_device_lost / on_device_restored while the
 * media worker transitions PLAYING -> ENDED must synchronize on player->mtx (TSan clean). */
static void test_media_player_device_lost_state_lock_race(void)
{
#if !defined(LNV_TEST_MEDIA_DAV1D)
    printf("  SKIP media.player.device_lost_state_lock_race: LNV_MEDIA_CODEC_AV1=OFF\n");
    return;
#else
    uint32_t round;
    for (round = 0u; round < 3u; ++round) {
        LnvContext *ctx = NULL;
        char path[512];
        LnvMediaSource *src = NULL;
        LnvMediaPlayerDesc pd;
        LnvMediaPlayer *player = NULL;
        LnvMediaPosition pos;
        int64_t deadline;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        mp_fixture_path_(path, sizeof(path), "av1_bt601_8bit_gop15.mp4");
        LNV_REQUIRE(lnv_media_source_open_fs(ctx, NULL, path, NULL, &src) == LNV_OK);
        memset(&pd, 0, sizeof(pd));
        pd.size = (uint32_t)sizeof(pd);
        pd.flags = LNV_MEDIA_PLAYER_NO_HARDWARE_VIDEO;
        LNV_REQUIRE(lnv_media_player_create(ctx, &pd, &player) == LNV_OK);
        LNV_REQUIRE(lnv_media_player_open(player, src) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_set_rate(player, 4.0f), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_media_player_play(player), LNV_OK);

        deadline = lnv_time_now_ns() + 5000000000LL;
        for (;;) {
            LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_ERR_PRECONDITION);
            if (round == 1u) {
                LNV_CHECK_EQ_INT(lnv_media_player_select_video_track(player, 0u), LNV_OK);
                break;
            }
            if (round == 2u) {
                LNV_CHECK_EQ_INT(lnv_media_player_on_device_lost(player), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_media_player_on_device_restored(player), LNV_OK);
                break;
            }
            LNV_CHECK_EQ_INT(lnv_media_player_position(player, &pos), LNV_OK);
            if (pos.state == LNV_MEDIA_PLAYER_ENDED || lnv_time_now_ns() >= deadline) break;
            lnv_thread_yield();
        }

        lnv_media_player_destroy(player);
        lnv_media_source_destroy(src);
        lnv_context_destroy(ctx);
    }
#endif
}

LNV_TEST_SUITE(media_player) = {
    {"media.player.manual_playback_and_loop", test_media_player_manual_playback_and_loop},
    {"media.player.seek_and_scrub", test_media_player_seek_and_scrub},
    {"media.player.rates_and_av_sync", test_media_player_rates_and_av_sync},
    {"media.player.device_lost_recovery", test_media_player_device_lost_recovery},
    {"media.player.device_lost_with_a_worker", test_media_player_device_lost_with_a_worker},
    {"media.player.threaded_playback_and_trim", test_media_player_threaded_playback_and_trim},
    {"media.player.seek_while_playing_no_future_drain", test_media_player_seek_while_playing_no_future_drain},
    {"media.player.qa_threaded_seek_resets_audio", test_media_player_qa_threaded_seek_resets_audio},
    {"media.player.qa_short_desc_and_busy_metadata", test_media_player_qa_short_desc_and_busy_metadata},
    {"media.player.qa_threaded_state_and_select_track_failure", test_media_player_qa_threaded_state_and_select_track_failure},
    {"media.player.qa_pres_ring_in_flight_no_overwrite", test_media_player_qa_pres_ring_in_flight_no_overwrite},
    {"media.player.qa_video_timeout_retries_without_error_or_eof", test_media_player_qa_video_timeout_retries_without_error_or_eof},
    {"media.player.unreadable_pictures", test_media_player_unreadable_pictures},
    {"media.player.pres_ring_reuse_updates_last_used_frame", test_media_player_pres_ring_reuse_updates_last_used_frame},
    {"media.player.device_lost_rollback_and_track_select", test_media_player_device_lost_rollback_and_track_select},
    {"media.player.seek_during_gpu_device_loss", test_media_player_seek_during_gpu_device_loss},
    {"media.player.device_lost_state_lock_race", test_media_player_device_lost_state_lock_race},
};
LNV_TEST_SUITE_COUNT(media_player);
