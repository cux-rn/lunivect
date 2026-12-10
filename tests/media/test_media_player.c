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
static LnvGpuDevice *mp_create_test_gpu_(LnvContext *ctx)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
#if defined(_WIN32)
    dd.backend = LNV_GPU_BACKEND_D3D11;
    if (!mp_env_truthy_("LNV_TEST_D3D11_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
#elif defined(__APPLE__)
    dd.backend = LNV_GPU_BACKEND_METAL;
#else
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    if (!mp_env_truthy_("LNV_TEST_VK_HARDWARE")) dd.flags |= LNV_GPU_DEVICE_SOFTWARE;
    if (!mp_env_truthy_("LNV_TEST_VK_VALIDATION")) dd.flags &= ~LNV_GPU_DEVICE_DEBUG;
#endif
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK) return NULL;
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
    gpu = mp_create_test_gpu_(ctx);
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
    gpu = mp_create_test_gpu_(ctx);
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

LNV_TEST_SUITE(media_player) = {
    {"media.player.manual_playback_and_loop", test_media_player_manual_playback_and_loop},
    {"media.player.seek_and_scrub", test_media_player_seek_and_scrub},
    {"media.player.rates_and_av_sync", test_media_player_rates_and_av_sync},
    {"media.player.device_lost_recovery", test_media_player_device_lost_recovery},
    {"media.player.threaded_playback_and_trim", test_media_player_threaded_playback_and_trim},
    {"media.player.seek_while_playing_no_future_drain", test_media_player_seek_while_playing_no_future_drain},
};
LNV_TEST_SUITE_COUNT(media_player);
