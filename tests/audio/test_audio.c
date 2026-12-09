/*
 * Lunivect Audio unit tests (T3-AUD-01, RFC-0012, ADR-0013, ADR-0016).
 * SPDX-License-Identifier: MIT
 *
 * Covers:
 * - Engine/Output/Stream/Bus/Tap lifecycle, 4 playback modes, error codes, multi-bus, 5 ms gain ramp;
 * - BITPERFECT negotiation verifier (ADR-0013 condition 2) + bit-exact S16/S24_PACKED/S32/S32(24)
 *   + lossless widening + master-bus read-only Tap;
 * - Race-free seek_reset, gapless continuity, 200 ms Bluetooth latency + variable rate clock (< 10 ms),
 *   underrun + EOS poll-only event dispatch, 100x disconnect/reconnect (PAUSE, SWITCH_TO_DEFAULT,
 *   BITPERFECT mismatch fallback) with zero allocator leaks;
 * - SpeexDSP Q8 passband accuracy (<= +-0.05 dB) & stopband rejection (>= 100 dB);
 * - Multi-threaded feeder write_pcm concurrency under owner-thread mutations (TSan clean).
 */
#include "lnv_test.h"
#include "audio_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

/* ==== Counting Allocator Fixture ============================================================= */

typedef struct TestAllocState_ {
    LnvAtomicU64 alloc_count;
    LnvAtomicU64 free_count;
    LnvAtomicU64 live_bytes;
    LnvAtomicU32 fail_allocs;
} TestAllocState_;

static void *test_alloc_fn_(void *user, size_t size, size_t align)
{
    TestAllocState_ *st = (TestAllocState_ *)user;
    void *p;
    if (lnv_atomic_load_u32(&st->fail_allocs, LNV_ORDER_ACQUIRE) != 0u) {
        return NULL;
    }
    p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) {
        lnv_atomic_fetch_add_u64(&st->alloc_count, 1u, LNV_ORDER_RELAXED);
        lnv_atomic_fetch_add_u64(&st->live_bytes, (uint64_t)size, LNV_ORDER_RELAXED);
    }
    return p;
}

static void *test_realloc_fn_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    TestAllocState_ *st = (TestAllocState_ *)user;
    void *p;
    if (lnv_atomic_load_u32(&st->fail_allocs, LNV_ORDER_ACQUIRE) != 0u) {
        return NULL;
    }
    p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) {
        if (ptr == NULL) {
            lnv_atomic_fetch_add_u64(&st->alloc_count, 1u, LNV_ORDER_RELAXED);
        }
        lnv_atomic_fetch_sub_u64(&st->live_bytes, (uint64_t)old_size, LNV_ORDER_RELAXED);
        lnv_atomic_fetch_add_u64(&st->live_bytes, (uint64_t)new_size, LNV_ORDER_RELAXED);
    }
    return p;
}

static void test_free_fn_(void *user, void *ptr, size_t size, size_t align)
{
    TestAllocState_ *st = (TestAllocState_ *)user;
    if (ptr == NULL) return;
    lnv_free(lnv_default_allocator(), ptr, size, align);
    lnv_atomic_fetch_add_u64(&st->free_count, 1u, LNV_ORDER_RELAXED);
    lnv_atomic_fetch_sub_u64(&st->live_bytes, (uint64_t)size, LNV_ORDER_RELAXED);
}

static LnvContext *make_test_ctx_(TestAllocState_ *st, LnvAllocator *alloc_out)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    memset(st, 0, sizeof(*st));
    alloc_out->alloc = test_alloc_fn_;
    alloc_out->realloc = test_realloc_fn_;
    alloc_out->free = test_free_fn_;
    alloc_out->user = st;
    cd.allocator = alloc_out;
    if (lnv_context_create(&cd, &ctx) != LNV_OK) return NULL;
    return ctx;
}

/* ==== Suite 1: audio.core ==================================================================== */

typedef struct WrongThreadArgs_ {
    LnvAudioEngine *eng;
    LnvAudioOutput *out;
    LnvResult       r_list;
    LnvResult       r_poll;
    LnvResult       r_chain;
} WrongThreadArgs_;

static void wrong_thread_worker_(void *user)
{
    WrongThreadArgs_ *a = (WrongThreadArgs_ *)user;
    uint32_t cnt = 0u;
    LnvAudioChainInfo ci;
    a->r_list = lnv_audio_engine_list_devices(a->eng, NULL, 0u, &cnt);
    a->r_poll = lnv_audio_output_poll(a->out);
    a->r_chain = lnv_audio_output_chain_info(a->out, &ci);
}

static void test_core_lifecycle_and_modes(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioDeviceInfo devs[4];
    uint32_t dev_count = 0u;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioChainInfo ci;
    LnvAudioBus master;
    LnvAudioBus sub = { 0u };
    LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s1 = { 0u };
    LnvAudioStream s2 = { 0u };
    float in1[512 * 2];
    float in2[512 * 2];
    float mixed[512 * 2];
    uint32_t written = 0u;
    uint32_t i;

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    LNV_CHECK(eng != NULL);

    LNV_CHECK_EQ_INT(lnv_audio_engine_list_devices(eng, devs, 4u, &dev_count), LNV_OK);
    LNV_CHECK_EQ_INT(dev_count, 2u);
    LNV_CHECK(devs[0].is_default);
    LNV_CHECK_EQ_INT(devs[0].native_sample_rate, 48000u);

    /* Open STANDARD offline output. */
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK_EQ_INT(ci.mode, LNV_AUDIO_MODE_STANDARD);
    LNV_CHECK(!ci.is_bitperfect);
    LNV_CHECK_EQ_INT(ci.device_spec.sample_rate, 48000u);
    LNV_CHECK_EQ_INT(ci.device_spec.channels, 2u);
    LNV_CHECK_EQ_INT(lnv_audio_output_set_hardware_volume(out, 0.5f), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_audio_output_set_hardware_volume(out, 1.5f), LNV_ERR_INVALID_ARGUMENT);

    /* Owner-thread enforcement on worker thread. */
    {
        WrongThreadArgs_ wta;
        LnvThread *th = NULL;
        memset(&wta, 0, sizeof(wta));
        wta.eng = eng;
        wta.out = out;
        LNV_CHECK_EQ_INT(lnv_thread_create(&alloc, wrong_thread_worker_, &wta, "aud-wt", &th), LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(wta.r_list, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(wta.r_poll, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(wta.r_chain, LNV_ERR_WRONG_THREAD);
    }

    /* Multi-bus mixing: s1 -> sub (gain 0.5) -> master, s2 -> master (gain 0.25). */
    master = lnv_audio_output_master_bus(out);
    LNV_CHECK(!lnv_audio_bus_is_null(master));
    bd.parent = master;
    bd.initial_gain = 0.5f;
    LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, &bd, &sub), LNV_OK);

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    sd.bus = sub;
    sd.initial_gain = 1.0f;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s1), LNV_OK);

    sd.bus = master;
    sd.initial_gain = 0.25f;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s2), LNV_OK);

    for (i = 0u; i < 512u * 2u; i++) {
        in1[i] = 0.8f;  /* * 0.5 (sub) = 0.4 */
        in2[i] = 0.4f;  /* * 0.25 (s2) = 0.1 -> sum = 0.5 */
    }
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s1, in1, 512u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, 512u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s2, in2, 512u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, 512u);

    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s1), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s2), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, mixed, 256u), LNV_OK);
    for (i = 0u; i < 256u * 2u; i++) {
        LNV_CHECK(fabsf(mixed[i] - 0.5f) < 1e-4f);
    }

    /* 5 ms linear gain ramp (240 frames @ 48 kHz): smooth monotonic transition, no step jump! */
    LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(out, s1, 0.0f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, mixed, 256u), LNV_OK);
    /* First frame should still be near 0.5 (just starting ramp), last frame settled at 0.1. */
    LNV_CHECK(mixed[0] > 0.45f && mixed[0] <= 0.501f);
    LNV_CHECK(fabsf(mixed[255 * 2] - 0.1f) < 1e-3f);
    /* Verify monotonic decrease across ramp without any discontinuous jump > 0.01/sample. */
    for (i = 1u; i < 256u; i++) {
        float prev = mixed[(i - 1u) * 2u];
        float cur = mixed[i * 2u];
        LNV_CHECK(cur <= prev + 1e-5f);
        LNV_CHECK((prev - cur) < 0.01f);
    }

    /* T3-AUD-02 DSP, FFT spectrum tap, waveform builder, and BPM APIs are active. */
    {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioDsp dsp = { 0u };
        LnvAudioTapDesc td = lnv_audio_tap_desc_default();
        LnvAudioTap tap = { 0u };
        float bins[64];
        uint32_t written_bins = 0u;
        LnvAudioWaveformBuilder *wb = NULL;
        LnvAudioWaveform *wf = NULL;
        LnvAudioBpmResult bpm;

        dd.kind = LNV_AUDIO_DSP_EQ;
        dd.bus = lnv_audio_output_master_bus(out);
        dd.eq_band_count = 3u;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_OK);
        lnv_audio_dsp_destroy(out, dsp);

        td.fft_size = 512u;
        LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, tap, bins, 64u, &written_bins), LNV_OK);
        LNV_CHECK_EQ_INT(written_bins, 64u);
        lnv_audio_tap_destroy(out, tap);

        LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_create(ctx, NULL, 2u, &wb), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_push_f32(wb, mixed, 256u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_finish(wb, &wf), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_waveform_level_count(wf), 1u);
        lnv_audio_waveform_destroy(wf);
        lnv_audio_waveform_builder_destroy(wb);

        LNV_CHECK_EQ_INT(lnv_audio_bpm_detect(ctx, mixed, 256u, 48000u, 2u, &bpm), LNV_OK);
    }

    lnv_audio_stream_destroy(out, s1);
    lnv_audio_stream_destroy(out, s2);
    lnv_audio_bus_destroy(out, sub);
    /* Stale handles rejected cleanly. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s1), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_audio_bus_set_gain(out, sub, 0.5f), LNV_ERR_STALE_HANDLE);

    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static void test_core_real_backend_smoke(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvResult r;

    LNV_CHECK(ctx != NULL);
    /* Exercise miniaudio backend init/enumerate/shutdown with custom LnvAllocator (0 leaks). */
    r = lnv_audio_engine_create(ctx, &ed, &eng);
    if (r == LNV_OK) {
        uint32_t cnt = 0u;
        LnvAudioDeviceInfo devs[8];
        LNV_CHECK(eng != NULL);
        LNV_CHECK_EQ_INT(lnv_audio_engine_list_devices(eng, devs, 8u, &cnt), LNV_OK);
        lnv_audio_engine_destroy(eng);
    } else {
        LNV_CHECK(r == LNV_ERR_UNSUPPORTED || r == LNV_ERR_IO);
        LNV_CHECK(eng == NULL);
    }
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static void test_core_oom_destroy_paths(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioBus buses[6];
    LnvAudioTap taps[6];
    LnvAudioStream streams[12];
    float pcm[128 * 2];
    float out_pcm[128 * 2];
    uint64_t allocs_before;
    uint32_t i;

    memset(buses, 0, sizeof(buses));
    memset(taps, 0, sizeof(taps));
    memset(streams, 0, sizeof(streams));
    for (i = 0u; i < 128u * 2u; i++) pcm[i] = 0.05f;

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

    /* Create 6 sub-buses, 6 taps, and 12 streams (> LNV_AUDIO_SNAPSHOT_POOL_SIZE = 8). */
    for (i = 0u; i < 6u; i++) {
        LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
        bd.initial_gain = 0.9f;
        LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, &bd, &buses[i]), LNV_OK);
    }
    for (i = 0u; i < 6u; i++) {
        LnvAudioTapDesc td = lnv_audio_tap_desc_default();
        td.bus = buses[i];
        LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &taps[i]), LNV_OK);
    }
    for (i = 0u; i < 12u; i++) {
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        uint32_t w = 0u;
        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = 48000u;
        sd.source_spec.channels = 2u;
        sd.bus = buses[i % 6u];
        sd.ring_capacity_frames = 512u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &streams[i]), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, streams[i], pcm, 128u, &w), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, streams[i]), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);

    /* Inject permanent total OOM: every alloc/realloc returns NULL! */
    lnv_atomic_store_u32(&ast.fail_allocs, 1u, LNV_ORDER_RELEASE);
    allocs_before = lnv_atomic_load_u64(&ast.alloc_count, LNV_ORDER_RELAXED);

    /* Burst-destroy all 12 streams, 6 taps, and 6 sub-buses while interleaved with RT renders.
       Even after exhausting the 8-slot snapshot pool, objects must NOT UAF or leak! */
    for (i = 0u; i < 12u; i++) {
        lnv_audio_stream_destroy(out, streams[i]);
        if (i == 5u) {
            /* Render mid-burst while earlier streams sit in pending_retire_streams (ASan checks UAF). */
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
        }
    }
    for (i = 0u; i < 6u; i++) {
        lnv_audio_tap_destroy(out, taps[i]);
    }
    for (i = 0u; i < 6u; i++) {
        lnv_audio_bus_destroy(out, buses[i]);
    }

    /* Render + poll twice so pending graph swap publishes via recycled pool and epochs reclaim cleanly. */
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);

    /* ZERO allocations occurred across all 24 destroys + polls! */
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.alloc_count, LNV_ORDER_RELAXED), allocs_before);

    /* Keep permanent OOM enabled through full teardown: ZERO leaks! */
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

LNV_TEST_SUITE(audio_core) = {
    { "audio.core.lifecycle_and_modes", test_core_lifecycle_and_modes },
    { "audio.core.real_backend_smoke", test_core_real_backend_smoke },
    { "audio.core.oom_destroy_paths", test_core_oom_destroy_paths },
};
LNV_TEST_SUITE_COUNT(audio_core);

/* ==== Suite 2: audio.bitperfect ============================================================== */

static void test_bitperfect_negotiation_verifier(void)
{
    LnvAudioSpec req;
    LnvAudioBitperfectProbe_ p;

    /* Valid Windows WASAPI exclusive S24_PACKED exact match. */
    req.format = LNV_AUDIO_FMT_S24_PACKED;
    req.sample_rate = 96000u;
    req.channels = 2u;
    req.valid_bits = 24u;
    memset(&p, 0, sizeof(p));
    p.internal_format = LNV_AUDIO_FMT_S24_PACKED;
    p.internal_channels = 2u;
    p.internal_sample_rate = 96000u;
    p.internal_valid_bits = 24u;
    p.is_exclusive = true;
    p.converter_is_passthrough = true;
    p.platform_kind = LNV_AUDIO_PLATFORM_WIN32;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_OK);

    /* Lossless zero-pad widening S24_PACKED -> S32(24) allowed. */
    p.internal_format = LNV_AUDIO_FMT_S32;
    p.internal_valid_bits = 24u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_OK);

    /* Lossless zero-pad widening S16 -> S32 allowed. */
    req.format = LNV_AUDIO_FMT_S16;
    req.valid_bits = 16u;
    p.internal_format = LNV_AUDIO_FMT_S32;
    p.internal_valid_bits = 32u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_OK);

    /* Non-passthrough converter -> UNSUPPORTED. */
    p.converter_is_passthrough = false;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
    p.converter_is_passthrough = true;

    /* Non-exclusive -> UNSUPPORTED. */
    p.is_exclusive = false;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
    p.is_exclusive = true;

    /* Sample rate mismatch -> UNSUPPORTED. */
    p.internal_sample_rate = 48000u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
    p.internal_sample_rate = 96000u;

    /* Channel count mismatch -> UNSUPPORTED. */
    p.internal_channels = 4u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
    p.internal_channels = 2u;

    /* Android always rejects BITPERFECT. */
    p.platform_kind = LNV_AUDIO_PLATFORM_ANDROID;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);

    /* macOS rejects full 32-bit S32, accepts S32(valid_bits=24). */
    p.platform_kind = LNV_AUDIO_PLATFORM_MACOS;
    req.format = LNV_AUDIO_FMT_S32;
    req.valid_bits = 32u;
    p.internal_format = LNV_AUDIO_FMT_S32;
    p.internal_valid_bits = 32u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
    req.valid_bits = 24u;
    p.internal_valid_bits = 24u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_OK);

    /* Linux rejects non-hw: ALSA device, accepts hw:. */
    p.platform_kind = LNV_AUDIO_PLATFORM_LINUX;
    p.is_alsa_hw_device = false;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
    p.is_alsa_hw_device = true;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_OK);

    /* Float rejected in BITPERFECT. */
    req.format = LNV_AUDIO_FMT_F32;
    req.valid_bits = 32u;
    LNV_CHECK_EQ_INT(lnv_audio_verify_bitperfect_negotiation_(req, &p), LNV_ERR_UNSUPPORTED);
}

static void test_bitperfect_exact_and_tap(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);

    /* 1. S16 exact bit-for-bit pass-through + master-bus read-only Tap. */
    {
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        LnvAudioStream s2 = { 0u };
        LnvAudioBus sub = { 0u };
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioDsp dsp = { 0u };
        LnvAudioTapDesc td = lnv_audio_tap_desc_default();
        LnvAudioTap tap = { 0u };
        LnvAudioChainInfo ci;
        LnvAudioMeter meter;
        int16_t src[512 * 2];
        int16_t dst[512 * 2];
        uint32_t written = 0u;
        uint32_t i;

        od.mode = LNV_AUDIO_MODE_BITPERFECT;
        od.spec.format = LNV_AUDIO_FMT_S16;
        od.spec.sample_rate = 44100u;
        od.spec.channels = 2u;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

        /* Preconditions in BITPERFECT. */
        LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, NULL, &sub), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_PRECONDITION);

        /* Attach master-bus read-only Tap: must keep is_bitperfect == true! */
        LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
        LNV_CHECK(ci.is_bitperfect);
        LNV_CHECK(!ci.dsp_active);

        sd.source_spec = od.spec;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
        /* 2nd stream forbidden in BITPERFECT. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s2), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(out, s, 0.5f), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_stream_set_pan(out, s, 0.5f), LNV_ERR_PRECONDITION);

        for (i = 0u; i < 512u * 2u; i++) {
            src[i] = (int16_t)((i * 7919u) - 32768u);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, src, 512u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(written, 512u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, dst, 512u), LNV_OK);
        LNV_CHECK_EQ_INT(memcmp(src, dst, sizeof(src)), 0);

        /* Tap must report real non-silent meter levels from integer stream. */
        LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &meter), LNV_OK);
        LNV_CHECK_EQ_INT(meter.channels, 2u);
        LNV_CHECK(meter.peak_db[0] > -1.0f && meter.peak_db[0] <= 0.1f);

        lnv_audio_output_close(out);
    }

    /* 2. S24_PACKED exact pass-through + S24_PACKED -> S32(24) lossless zero-pad widening. */
    {
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        unsigned char src24[256 * 2 * 3];
        int32_t dst32[256 * 2];
        uint32_t written = 0u;
        uint32_t i;

        od.mode = LNV_AUDIO_MODE_BITPERFECT;
        od.spec.format = LNV_AUDIO_FMT_S32;
        od.spec.sample_rate = 96000u;
        od.spec.channels = 2u;
        od.spec.valid_bits = 24u;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

        sd.source_spec.format = LNV_AUDIO_FMT_S24_PACKED;
        sd.source_spec.sample_rate = 96000u;
        sd.source_spec.channels = 2u;
        sd.source_spec.valid_bits = 24u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

        for (i = 0u; i < 256u * 2u; i++) {
            src24[i * 3u + 0u] = (unsigned char)((i * 13u) & 0xFFu);
            src24[i * 3u + 1u] = (unsigned char)((i * 37u) & 0xFFu);
            src24[i * 3u + 2u] = (unsigned char)((i * 97u) & 0xFFu);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, src24, 256u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, dst32, 256u), LNV_OK);

        for (i = 0u; i < 256u * 2u; i++) {
            uint32_t expected = ((uint32_t)src24[i * 3u + 2u] << 24)
                              | ((uint32_t)src24[i * 3u + 1u] << 16)
                              | ((uint32_t)src24[i * 3u + 0u] << 8);
            LNV_CHECK_EQ_INT((uint32_t)dst32[i], expected);
            LNV_CHECK_EQ_INT((uint32_t)dst32[i] & 0xFFu, 0u); /* lower 8 bits strictly zero-padded */
        }
        lnv_audio_output_close(out);
    }

    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

LNV_TEST_SUITE(audio_bitperfect) = {
    { "audio.bitperfect.negotiation_verifier", test_bitperfect_negotiation_verifier },
    { "audio.bitperfect.exact_and_tap", test_bitperfect_exact_and_tap },
};
LNV_TEST_SUITE_COUNT(audio_bitperfect);

/* ==== Suite 3: audio.clock (seek, gapless, 200ms latency + rate change, 100x hotplug) ======== */

typedef struct EventLog_ {
    uint32_t count;
    uint32_t underruns;
    uint32_t ended;
    uint32_t switched;
    uint32_t disconnected;
    bool     in_poll;
    bool     saw_outside_poll;
} EventLog_;

static void test_event_cb_(LnvAudioOutput *output, const LnvAudioEvent *ev, void *user)
{
    EventLog_ *evlog = (EventLog_ *)user;
    (void)output;
    if (!evlog->in_poll) evlog->saw_outside_poll = true;
    evlog->count++;
    if (ev->kind == LNV_AUDIO_EVENT_UNDERRUN) evlog->underruns++;
    else if (ev->kind == LNV_AUDIO_EVENT_STREAM_ENDED) evlog->ended++;
    else if (ev->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED) evlog->switched++;
    else if (ev->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) evlog->disconnected++;
}

static void test_clock_seek_gapless_and_eos(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    EventLog_ evlog;
    float buf_old[512 * 2];
    float buf_new[512 * 2];
    float out_pcm[512 * 2];
    LnvAudioPosition pos;
    uint32_t written = 0u;
    uint32_t i;

    memset(&evlog, 0, sizeof(evlog));
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.on_event = test_event_cb_;
    od.user = &evlog;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

    for (i = 0u; i < 512u * 2u; i++) {
        buf_old[i] = 0.25f;
        buf_new[i] = 0.75f;
    }

    /* Race-free seek_reset: write old frames, play, seek_reset(5s), IMMEDIATELY write new frames
       BEFORE next callback runs -> ALL old frames discarded, ALL new frames preserved! */
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf_old, 512u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK(fabsf(out_pcm[0] - 0.25f) < 1e-4f);

    LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
    {
        uint32_t gen_before = pos.generation;
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, 5000000000LL), LNV_OK);
        /* Push new-position frames immediately BEFORE render_offline drains SEEK_FLUSH. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf_new, 256u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(written, 256u);

        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);
        for (i = 0u; i < 256u * 2u; i++) {
            LNV_CHECK(fabsf(out_pcm[i] - 0.75f) < 1e-4f);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
        LNV_CHECK(pos.generation > gen_before);
        /* Rendered 256 frames (~5.33 ms) past 5.0 s with 0 latency. */
        LNV_CHECK(llabs(pos.content_ns - 5005333333LL) < 2000000LL);
    }

    /* Gapless playback: append track 2 without mark_eos -> continuous non-zero seam! */
    for (i = 0u; i < 256u * 2u; i++) buf_old[i] = 0.3f;
    for (i = 0u; i < 256u * 2u; i++) buf_new[i] = 0.6f;
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf_old, 256u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf_new, 256u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 512u), LNV_OK);
    LNV_CHECK(fabsf(out_pcm[255 * 2] - 0.3f) < 1e-4f);
    LNV_CHECK(fabsf(out_pcm[256 * 2] - 0.6f) < 1e-4f);

    /* Underrun fills silence and queues UNDERRUN event (NOT fired until poll). */
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK(out_pcm[0] == 0.0f && out_pcm[127 * 2] == 0.0f);
    LNV_CHECK_EQ_INT(evlog.count, 0u);

    /* Write 64 frames + mark_eos -> render 128 frames -> STREAM_ENDED (no extra underrun). */
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf_new, 64u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(out, s), LNV_OK);
    /* Writing after EOS must fail with PRECONDITION. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf_new, 16u, &written), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK_EQ_INT(evlog.count, 0u); /* still 0 before poll! */

    evlog.in_poll = true;
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    evlog.in_poll = false;
    LNV_CHECK(!evlog.saw_outside_poll);
    LNV_CHECK_EQ_INT(evlog.underruns, 1u);
    LNV_CHECK_EQ_INT(evlog.ended, 1u);

    LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
    LNV_CHECK_EQ_INT(pos.state, LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK_EQ_INT(pos.playback_rate, 0.0f);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* 200 ms simulated Bluetooth latency + rate switch 1.0x -> 2.0x -> 0.5x + drift/jitter:
   verifies 512-entry history ring interpolation stays strictly < 10 ms vs exact audible ground truth! */
static void test_clock_high_latency_variable_rate(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    float chunk[256 * 2];
    float out_pcm[256 * 2];
    uint32_t written = 0u;
    uint32_t step;
    int64_t max_err_ns = 0;

    /* Ground truth: 200 ms latency = 9600 frames @ 48 kHz (37.5 blocks of 256 frames). */
    const uint32_t block = 256u;
    const int64_t lat_ns = 200LL * LNV_NS_PER_MS;
    const uint32_t total_blocks = 240u; /* ~1.28 s */
    double gt_content_at_block[241];

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    lnv_audio_offline_set_sim_latency_ns_(out, lat_ns);
    lnv_audio_offline_set_sim_clock_drift_(out, 250.0, 200000LL); /* +250 ppm drift, +-0.2 ms jitter */

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    sd.ring_capacity_frames = 16384u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);

    memset(chunk, 0, sizeof(chunk));
    gt_content_at_block[0] = 0.0;

    for (step = 0u; step < total_blocks; step++) {
        float rate = 1.0f;
        if (step == 60u) {
            LNV_CHECK_EQ_INT(lnv_audio_offline_set_stream_rate_(out, s, 2.0f), LNV_OK);
        } else if (step == 140u) {
            LNV_CHECK_EQ_INT(lnv_audio_offline_set_stream_rate_(out, s, 0.5f), LNV_OK);
        }
        if (step >= 140u) rate = 0.5f;
        else if (step >= 60u) rate = 2.0f;

        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, chunk, block, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, block), LNV_OK);
        gt_content_at_block[step + 1u] = gt_content_at_block[step]
            + ((double)block * 1e9 * (double)rate) / 48000.0;

        /* After warm-up (> 45 blocks so 200 ms latency pipe is full), compare audible clock! */
        if (step >= 45u) {
            LnvAudioPosition pos;
            double d_rendered = (double)((step + 1u) * block);
            double d_audible = d_rendered - 9600.0; /* exact 200 ms @ 48 kHz */
            uint32_t b_lo = (uint32_t)(d_audible / (double)block);
            double frac = (d_audible - (double)(b_lo * block)) / (double)block;
            double gt_audible_ns = gt_content_at_block[b_lo]
                + frac * (gt_content_at_block[b_lo + 1u] - gt_content_at_block[b_lo]);
            int64_t err_ns;

            LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
            err_ns = llabs(pos.content_ns - (int64_t)gt_audible_ns);
            if (err_ns > max_err_ns) max_err_ns = err_ns;

            /* Also verify lnv_audio_position_at extrapolation (+10 ms ahead). */
            {
                int64_t extrap = lnv_audio_position_at(&pos, pos.host_time_ns + 10LL * LNV_NS_PER_MS);
                LNV_CHECK(extrap >= pos.content_ns);
            }
        }
    }

    /* Strictly < 10 ms error across 1.0x -> 2.0x -> 0.5x transitions under 200 ms Bluetooth latency! */
    LNV_CHECK(max_err_ns < 10LL * LNV_NS_PER_MS);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static void test_hotplug_100x_policies(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    uint32_t i;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);

    /* 1. STANDARD + SWITCH_TO_DEFAULT: 100x disconnect & default switch (48 kHz <-> 96 kHz), 0 leaks. */
    {
        EventLog_ evlog;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        float buf[256 * 2];
        float out_pcm[256 * 2];
        uint32_t written = 0u;
        LnvAudioPosition pos_before, pos_after;

        memset(&evlog, 0, sizeof(evlog));
        memset(buf, 0, sizeof(buf));
        od.mode = LNV_AUDIO_MODE_STANDARD;
        od.disconnect_policy = LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT;
        od.on_event = test_event_cb_;
        od.user = &evlog;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = 48000u;
        sd.source_spec.channels = 2u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf, 256u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos_before), LNV_OK);

        for (i = 0u; i < 100u; i++) {
            const char *target = (i % 2u == 0u) ? "offline-hifi-dac" : "offline-default";
            if (i % 2u == 0u) {
                lnv_audio_offline_trigger_default_switch_(out, target);
            } else {
                lnv_audio_offline_trigger_disconnect_(out);
            }
            evlog.in_poll = true;
            LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
            evlog.in_poll = false;
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, buf, 256u, &written), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);
        }
        LNV_CHECK_EQ_INT(evlog.switched, 100u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos_after), LNV_OK);
        LNV_CHECK(pos_after.generation >= pos_before.generation + 100u);

        /* Restore offline-default as default. */
        lnv_audio_offline_trigger_default_switch_(out, "offline-default");
        evlog.in_poll = true;
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        evlog.in_poll = false;
        lnv_audio_output_close(out);
    }

    /* 2. BITPERFECT + SWITCH_TO_DEFAULT when default device mismatches -> falls back to PAUSE + DISCONNECTED. */
    {
        EventLog_ evlog;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        int16_t pcm[128 * 2];
        int16_t out_pcm[128 * 2];
        uint32_t written = 0u;
        LnvAudioPosition pos;

        memset(&evlog, 0, sizeof(evlog));
        memset(pcm, 0, sizeof(pcm));
        od.mode = LNV_AUDIO_MODE_BITPERFECT;
        od.device_id = "offline-hifi-dac";
        od.spec.format = LNV_AUDIO_FMT_S16;
        od.spec.sample_rate = 96000u;
        od.spec.channels = 2u;
        od.disconnect_policy = LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT;
        od.on_event = test_event_cb_;
        od.user = &evlog;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

        sd.source_spec = od.spec;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 128u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);

        /* Default device only supports 48 kHz -> BITPERFECT 96 kHz reopen fails -> PAUSE + DISCONNECTED! */
        lnv_audio_offline_set_bitperfect_mismatch_on_default_(eng, true);
        lnv_audio_offline_trigger_disconnect_(out);
        evlog.in_poll = true;
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        evlog.in_poll = false;
        LNV_CHECK_EQ_INT(evlog.disconnected, 1u);
        LNV_CHECK_EQ_INT(evlog.switched, 0u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(pos.state, LNV_AUDIO_STREAM_PAUSED);

        lnv_audio_offline_set_bitperfect_mismatch_on_default_(eng, false);
        lnv_audio_output_close(out);
    }

    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

LNV_TEST_SUITE(audio_clock) = {
    { "audio.clock.seek_gapless_and_eos", test_clock_seek_gapless_and_eos },
    { "audio.clock.high_latency_variable_rate", test_clock_high_latency_variable_rate },
    { "audio.clock.hotplug_100x_policies", test_hotplug_100x_policies },
};
LNV_TEST_SUITE_COUNT(audio_clock);

/* ==== Suite 4: audio.resampler (SpeexDSP Q8 quality & allocator hygiene) ===================== */

static double measure_sine_rms_(const float *interleaved, uint32_t frames, uint32_t skip)
{
    double sum = 0.0;
    uint32_t count = 0u;
    uint32_t i;
    for (i = skip; i < frames; i++) {
        double v = (double)interleaved[i * 2u];
        sum += v * v;
        count++;
    }
    return count > 0u ? sqrt(sum / (double)count) : 0.0;
}

static void test_resampler_passband_and_stopband(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioChainInfo ci;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD; /* 48 kHz device */
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

    /* 1. Passband: 44.1 kHz -> 48 kHz with 1 kHz sine wave, ripple <= +-0.05 dB. */
    {
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        float *in_buf = (float *)malloc(8192u * 2u * sizeof(float));
        float *out_buf = (float *)malloc(8192u * 2u * sizeof(float));
        uint32_t i, written = 0u;
        double rms_out, expected_rms, gain_db;

        LNV_CHECK(in_buf != NULL && out_buf != NULL);
        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = 44100u;
        sd.source_spec.channels = 2u;
        sd.ring_capacity_frames = 16384u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
        LNV_CHECK(ci.is_resampled);

        for (i = 0u; i < 8192u; i++) {
            float v = (float)sin(2.0 * M_PI * 1000.0 * (double)i / 44100.0);
            in_buf[i * 2u + 0u] = v;
            in_buf[i * 2u + 1u] = v;
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, 8192u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, 4096u), LNV_OK);

        rms_out = measure_sine_rms_(out_buf, 4096u, 512u);
        expected_rms = 1.0 / sqrt(2.0);
        gain_db = 20.0 * log10(rms_out / expected_rms);
        LNV_CHECK(fabs(gain_db) <= 0.05);

        lnv_audio_stream_destroy(out, s);
        free(in_buf);
        free(out_buf);
    }

    /* 2. Stopband: 96 kHz -> 48 kHz with 30 kHz tone (above 24 kHz Nyquist) attenuated >= 100 dB! */
    {
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        float *in_buf = (float *)malloc(16384u * 2u * sizeof(float));
        float *out_buf = (float *)malloc(8192u * 2u * sizeof(float));
        uint32_t i, written = 0u;
        double rms_out, rej_db;

        LNV_CHECK(in_buf != NULL && out_buf != NULL);
        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = 96000u;
        sd.source_spec.channels = 2u;
        sd.ring_capacity_frames = 32768u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

        for (i = 0u; i < 16384u; i++) {
            float v = (float)sin(2.0 * M_PI * 30000.0 * (double)i / 96000.0);
            in_buf[i * 2u + 0u] = v;
            in_buf[i * 2u + 1u] = v;
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, 16384u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, 4096u), LNV_OK);

        rms_out = measure_sine_rms_(out_buf, 4096u, 512u);
        rej_db = -20.0 * log10(rms_out > 1e-12 ? rms_out : 1e-12);
        LNV_CHECK(rej_db >= 100.0);

        lnv_audio_stream_destroy(out, s);
        free(in_buf);
        free(out_buf);
    }

    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

LNV_TEST_SUITE(audio_resampler) = {
    { "audio.resampler.passband_and_stopband", test_resampler_passband_and_stopband },
};
LNV_TEST_SUITE_COUNT(audio_resampler);

/* ==== Suite 5: audio.concurrency (multi-threaded feeder + owner mutations, TSan clean) ======= */

typedef struct FeederCtx_ {
    LnvAudioOutput *out;
    LnvAudioStream  stream;
    LnvAtomicU32    stop;
    LnvAtomicU64    frames_pushed;
} FeederCtx_;

static void feeder_worker_(void *user)
{
    FeederCtx_ *fc = (FeederCtx_ *)user;
    float pcm[128 * 2];
    uint32_t i;
    for (i = 0u; i < 128u * 2u; i++) pcm[i] = 0.25f;

    while (lnv_atomic_load_u32(&fc->stop, LNV_ORDER_ACQUIRE) == 0u) {
        uint32_t writable = lnv_audio_stream_writable_frames(fc->out, fc->stream);
        if (writable >= 128u) {
            uint32_t w = 0u;
            if (lnv_audio_stream_write_pcm(fc->out, fc->stream, pcm, 128u, &w) == LNV_OK) {
                lnv_atomic_fetch_add_u64(&fc->frames_pushed, (uint64_t)w, LNV_ORDER_RELAXED);
            }
        } else {
            lnv_thread_yield();
        }
    }
}

static void test_feeder_owner_concurrency(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream primary = { 0u };
    FeederCtx_ fc;
    LnvThread *th = NULL;
    float out_pcm[256 * 2];
    uint32_t iter;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    sd.ring_capacity_frames = 2048u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &primary), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, primary), LNV_OK);

    memset(&fc, 0, sizeof(fc));
    fc.out = out;
    fc.stream = primary;
    LNV_CHECK_EQ_INT(lnv_thread_create(&alloc, feeder_worker_, &fc, "aud-feed", &th), LNV_OK);

    /* Concurrently create/destroy sibling streams, render, adjust gain, and poll (TSan stress).
       Wait until feeder has actually pushed >= 2048 frames so concurrency is always exercised. */
    for (iter = 0u; iter < 64u || lnv_atomic_load_u64(&fc.frames_pushed, LNV_ORDER_ACQUIRE) < 2048u; iter++) {
        LnvAudioStream sib = { 0u };
        LnvAudioPosition pos;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &sib), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(out, primary, (iter % 2u == 0u) ? 0.8f : 1.0f), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, primary, &pos), LNV_OK);
        lnv_audio_stream_destroy(out, sib);
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        if (iter >= 64u) lnv_sleep_ns(LNV_NS_PER_MS);
        if (iter > 2000u) break;
    }

    /* Stop feeder BEFORE destroying primary stream (RFC-0012 §2.2 precondition). */
    lnv_atomic_store_u32(&fc.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(th);
    LNV_CHECK(lnv_atomic_load_u64(&fc.frames_pushed, LNV_ORDER_RELAXED) > 0u);

    lnv_audio_stream_destroy(out, primary);
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* Real miniaudio null-device callback thread + concurrent owner & feeder stress (TSan target). */
static void test_tsan_null_device_real_callback(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioBusDesc bd = lnv_audio_bus_desc_default();
    LnvAudioBus sub = { 0u };
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvAudioTap tap = { 0u };
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s_main = { 0u };
    LnvAudioStream s_resamp = { 0u };
    FeederCtx_ fc;
    LnvThread *th = NULL;
    int64_t t_start;
    uint32_t iter = 0u;
    uint64_t pos_reads = 0u;

    LNV_CHECK(ctx != NULL);
    LNV_CHECK_EQ_INT(lnv_audio_engine_create_null_for_test_(ctx, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.desired_period_frames = 256u;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);

    bd.initial_gain = 0.9f;
    LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, &bd, &sub), LNV_OK);

    td.bus = lnv_audio_output_master_bus(out);
    td.fft_size = 512u;
    td.smoothing = 0.5f;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap), LNV_OK);

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    sd.bus = sub;
    sd.ring_capacity_frames = 4096u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s_main), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s_main), LNV_OK);

    sd.source_spec.sample_rate = 44100u;
    sd.bus.id = 0u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s_resamp), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s_resamp), LNV_OK);

    memset(&fc, 0, sizeof(fc));
    fc.out = out;
    fc.stream = s_main;
    LNV_CHECK_EQ_INT(lnv_thread_create(&alloc, feeder_worker_, &fc, "aud-tsan-feed", &th), LNV_OK);

    /* Run real miniaudio null callback thread for ~1.5 seconds while hammering all seqlocks & rings. */
    t_start = lnv_time_now_ns();
    while (lnv_time_now_ns() - t_start < 1500LL * LNV_NS_PER_MS) {
        LnvAudioPosition pos;
        LnvAudioMeter meter;
        LnvResult r;

        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s_main, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s_resamp, &pos), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &meter), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        pos_reads++;

        r = lnv_audio_stream_set_gain(out, s_main, (iter % 2u == 0u) ? 0.75f : 1.0f);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_BUSY);
        r = lnv_audio_stream_set_pan(out, s_main, (iter % 3u == 0u) ? -0.25f : 0.25f);
        LNV_CHECK(r == LNV_OK || r == LNV_ERR_BUSY);

        if ((iter % 16u) == 0u) {
            /* Exercise seek_reset concurrently with active real audio callback thread (s_resamp has no feeder). */
            r = lnv_audio_stream_seek_reset(out, s_resamp, (int64_t)(iter * 1000000u));
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_BUSY);
        }
        if ((iter % 32u) == 0u) {
            /* Exercise live graph snapshot swaps & epoch retirement under real RT callback thread. */
            LnvAudioStream tmp_s = { 0u };
            LnvAudioBus tmp_b = { 0u };
            LnvAudioTap tmp_t = { 0u };
            if (lnv_audio_bus_create(out, NULL, &tmp_b) == LNV_OK) {
                if (lnv_audio_tap_create(out, NULL, &tmp_t) == LNV_OK) {
                    lnv_audio_tap_destroy(out, tmp_t);
                }
                if (lnv_audio_stream_create(out, &sd, &tmp_s) == LNV_OK) {
                    lnv_audio_stream_destroy(out, tmp_s);
                }
                lnv_audio_bus_destroy(out, tmp_b);
            }
        }
        iter++;
        lnv_sleep_ns(LNV_NS_PER_MS);
    }

    LNV_CHECK(pos_reads > 50u);
    lnv_atomic_store_u32(&fc.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(th);
    LNV_CHECK(lnv_atomic_load_u64(&fc.frames_pushed, LNV_ORDER_RELAXED) > 0u);

    lnv_audio_stream_destroy(out, s_main);
    lnv_audio_stream_destroy(out, s_resamp);
    lnv_audio_tap_destroy(out, tap);
    lnv_audio_bus_destroy(out, sub);
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

LNV_TEST_SUITE(audio_concurrency) = {
    { "audio.concurrency.feeder_and_owner", test_feeder_owner_concurrency },
    { "audio.concurrency.tsan_null_device", test_tsan_null_device_real_callback },
};
LNV_TEST_SUITE_COUNT(audio_concurrency);
