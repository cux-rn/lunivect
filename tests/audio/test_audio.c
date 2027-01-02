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
#include <stdio.h>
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
    *alloc_out = lnv_allocator_init();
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

/* ---- T5-QA-01 regression tests (docs/security/2026-12-14-gemini-triage-audio-media.md) ---------- */

static LnvAudioOutput *qa_open_offline_(LnvAudioEngine *eng, LnvAudioOutputDesc *od)
{
    LnvAudioOutput *out = NULL;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, od, &out), LNV_OK);
    return out;
}

static LnvAudioStream qa_stream_f32_(LnvAudioOutput *out, uint32_t rate, uint32_t channels)
{
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = rate;
    sd.source_spec.channels = channels;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    return s;
}

/* [13#1] A non-BITPERFECT spec asking for more than LNV_AUDIO_MAX_CHANNELS must be rejected: the RT
   scratch buffers hold LNV_AUDIO_MAX_RT_BLOCK_FRAMES x LNV_AUDIO_MAX_CHANNELS samples only. */
static void test_core_qa_channels_over_max_rejected(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioMode modes[3] = { LNV_AUDIO_MODE_STANDARD, LNV_AUDIO_MODE_LOW_LATENCY, LNV_AUDIO_MODE_CREATIVE };
    uint32_t m;

    LNV_CHECK(ctx != NULL);
    /* Real miniaudio callback thread (null device): it honours any channel count it is given. */
    LNV_CHECK_EQ_INT(lnv_audio_engine_create_null_for_test_(ctx, &eng), LNV_OK);
    for (m = 0u; m < 3u; m++) {
        od = lnv_audio_output_desc_default();
        od.mode = modes[m];
        od.spec.format = LNV_AUDIO_FMT_F32;
        od.spec.channels = LNV_AUDIO_MAX_CHANNELS * 2u;
        od.desired_period_frames = LNV_AUDIO_MAX_RT_BLOCK_FRAMES;
        out = NULL;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(out == NULL);
        if (out != NULL) lnv_audio_output_close(out);
    }
    lnv_audio_engine_destroy(eng);

    /* Offline engine: same contract. */
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od = lnv_audio_output_desc_default();
    od.spec.channels = LNV_AUDIO_MAX_CHANNELS + 1u;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_ERR_INVALID_ARGUMENT);
    lnv_audio_engine_destroy(eng);

    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

typedef struct QaCloseOnEvent_ {
    uint32_t          calls;
    LnvAudioEventKind close_on;
} QaCloseOnEvent_;

static void qa_close_on_event_cb_(LnvAudioOutput *output, const LnvAudioEvent *ev, void *user)
{
    QaCloseOnEvent_ *c = (QaCloseOnEvent_ *)user;
    c->calls++;
    if (ev->kind == c->close_on) {
        lnv_audio_output_close(output);
    }
}

/* [13#2][28#5] Closing the output from inside on_event must not make lnv_audio_output_poll touch freed memory
   nor dispatch further events to the closed output. */
static void test_core_qa_close_inside_on_event(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out;
    QaCloseOnEvent_ c;
    float out_pcm[256 * 2];

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);

    /* 1. DEVICE_DISCONNECTED (PAUSE policy) with a default switch also pending. */
    memset(&c, 0, sizeof(c));
    c.close_on = LNV_AUDIO_EVENT_DEVICE_DISCONNECTED;
    od.on_event = qa_close_on_event_cb_;
    od.user = &c;
    out = qa_open_offline_(eng, &od);
    lnv_audio_offline_trigger_disconnect_(out);
    lnv_audio_offline_trigger_default_switch_(out, "offline-default");
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    LNV_CHECK_EQ_INT(c.calls, 1u);

    /* 2. DEVICE_SWITCHED (SWITCH_TO_DEFAULT policy). */
    memset(&c, 0, sizeof(c));
    c.close_on = LNV_AUDIO_EVENT_DEVICE_SWITCHED;
    od.disconnect_policy = LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT;
    out = qa_open_offline_(eng, &od);
    lnv_audio_offline_trigger_disconnect_(out);
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    LNV_CHECK_EQ_INT(c.calls, 1u);

    /* 3. First of several queued RT events (3 underruns): the rest must not be dispatched. */
    memset(&c, 0, sizeof(c));
    c.close_on = LNV_AUDIO_EVENT_UNDERRUN;
    od.disconnect_policy = LNV_AUDIO_ON_DISCONNECT_PAUSE;
    out = qa_open_offline_(eng, &od);
    {
        LnvAudioStream s = qa_stream_f32_(out, 48000u, 2u);
        uint32_t i;
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        for (i = 0u; i < 3u; i++) {
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);
        }
    }
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    LNV_CHECK_EQ_INT(c.calls, 1u);

    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [13#8] NaN samples must not reach the float->integer conversion (UB; INT32_MIN full-scale click on x86). */
static void test_core_qa_nan_to_integer_pcm(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioFormat fmts[3] = { LNV_AUDIO_FMT_S16, LNV_AUDIO_FMT_S24_PACKED, LNV_AUDIO_FMT_S32 };
    uint32_t fi;

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    for (fi = 0u; fi < 3u; fi++) {
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out;
        LnvAudioStream s;
        float pcm[64 * 2];
        unsigned char dev_pcm[64 * 2 * 4];
        uint32_t written = 0u;
        uint32_t i;
        uint32_t bytes = (fmts[fi] == LNV_AUDIO_FMT_S16) ? 2u : (fmts[fi] == LNV_AUDIO_FMT_S24_PACKED ? 3u : 4u);

        od.spec.format = fmts[fi];
        od.spec.sample_rate = 48000u;
        od.spec.channels = 2u;
        out = qa_open_offline_(eng, &od);
        s = qa_stream_f32_(out, 48000u, 2u);
        for (i = 0u; i < 64u * 2u; i++) pcm[i] = 0.0f;
        pcm[0] = NAN;
        pcm[1] = -NAN;
        pcm[2] = 0.5f;
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 64u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        memset(dev_pcm, 0xAB, sizeof(dev_pcm));
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, dev_pcm, 64u), LNV_OK);
        /* NaN -> digital silence (all bytes zero) on both channels of frame 0. */
        for (i = 0u; i < 2u * bytes; i++) {
            LNV_CHECK_EQ_INT(dev_pcm[i], 0u);
        }
        /* Frame 1 left = +0.5 stays positive and non-zero (sign bit clear in the top byte). */
        LNV_CHECK((dev_pcm[2u * bytes + bytes - 1u] & 0x80u) == 0u);
        LNV_CHECK(dev_pcm[2u * bytes + bytes - 1u] != 0u);
        lnv_audio_output_close(out);
    }
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [KI-382] Packed 24-bit samples of both signs keep their value; UBSan watches the conversion. */
static void test_core_s24_source_keeps_the_sign(void)
{
    static const int32_t want[8] = { -8388608, -1, 0, 1, 8388607, -65536, 65535, -4660 };
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out;
    LnvAudioStream s = { 0u };
    unsigned char pcm[64 * 3];
    float dev[64];
    uint32_t written = 0u, i;

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 1u;
    out = qa_open_offline_(eng, &od);
    sd.source_spec.format = LNV_AUDIO_FMT_S24_PACKED;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 1u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    for (i = 0u; i < 64u; i++) {
        const uint32_t v = (uint32_t)want[i % 8u];
        pcm[i * 3u] = (unsigned char)(v & 0xFFu);
        pcm[i * 3u + 1u] = (unsigned char)((v >> 8) & 0xFFu);
        pcm[i * 3u + 2u] = (unsigned char)((v >> 16) & 0xFFu);
    }
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 64u, &written), LNV_OK);
    LNV_CHECK_EQ_U64(written, 64u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, dev, 64u), LNV_OK);
    /* The last block of samples: past the short fade at the start of a stream. */
    for (i = 56u; i < 64u; i++) {
        const float w = (float)want[i % 8u] / 8388608.0f;
        if (dev[i] < w - 1e-6f || dev[i] > w + 1e-6f) {
            printf("  sample %u: %.8f, expected %.8f\n", (unsigned)i, (double)dev[i], (double)w);
            LNV_CHECK(dev[i] >= w - 1e-6f && dev[i] <= w + 1e-6f);
        }
    }
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
}

/* [13#11] A tap attached to a destroyed sub-bus must be released with it instead of silently metering
   whatever bus later reuses the slot. */
static void test_core_qa_bus_destroy_releases_taps(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out;
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvAudioBus sub = { 0u };
    LnvAudioBus sub2 = { 0u };
    LnvAudioTap tap = { 0u };
    LnvAudioTap fft_tap = { 0u };
    LnvAudioMeter meter;
    float out_pcm[128 * 2];

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    out = qa_open_offline_(eng, &od);

    LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, NULL, &sub), LNV_OK);
    td.bus = sub;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap), LNV_OK);
    td.fft_size = 512u;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &fft_tap), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &meter), LNV_OK);

    lnv_audio_bus_destroy(out, sub);
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &meter), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, fft_tap, &meter), LNV_ERR_STALE_HANDLE);

    /* The new bus reuses the slot; the old tap handle must stay stale. */
    LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, NULL, &sub2), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &meter), LNV_ERR_STALE_HANDLE);
    lnv_audio_tap_destroy(out, tap); /* stale handle: no-op */

    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [13#12] A seek_reset that fails with LNV_ERR_BUSY must not drop the stream's EOS mark. */
static void test_core_qa_seek_reset_busy_keeps_eos(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out;
    LnvAudioStream s;
    float pcm[64 * 2];
    float out_pcm[64 * 2];
    uint32_t written = 0u;
    uint32_t pushed = 0u;

    LNV_CHECK(ctx != NULL);
    memset(pcm, 0, sizeof(pcm));
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    out = qa_open_offline_(eng, &od);
    s = qa_stream_f32_(out, 48000u, 2u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 64u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(out, s), LNV_OK);

    /* Fill the owner -> RT command ring (no render in between). */
    while (pushed < 4u * LNV_AUDIO_CMD_RING_CAP && lnv_audio_stream_set_muted(out, s, false) == LNV_OK) {
        pushed++;
    }
    LNV_CHECK(pushed < 4u * LNV_AUDIO_CMD_RING_CAP);
    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, 0), LNV_ERR_BUSY);
    /* EOS still marked: further writes are refused. */
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 16u, &written), LNV_ERR_PRECONDITION);

    /* After the ring drains, the seek goes through and clears EOS. */
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 64u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, 0), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 16u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, 16u);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [27#5] Owner-side seqlock readers (stream position, tap meter) must not return a half-updated or default
   snapshot when the RT writer is caught mid-update for longer than the bounded retry loop. */
static void test_core_qa_seqlock_reader_fallback(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out;
    LnvAudioStream s;
    LnvAudioTap tap = { 0u };
    LnvAudioStreamRt_ *srt;
    LnvAudioTapRt_ *trt;
    LnvAudioPosition p1, p2;
    LnvAudioMeter m1, m2;
    float pcm[256 * 2];
    float out_pcm[256 * 2];
    uint32_t written = 0u;
    uint32_t i;

    LNV_CHECK(ctx != NULL);
    for (i = 0u; i < 256u * 2u; i++) pcm[i] = 0.5f;
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    out = qa_open_offline_(eng, &od);
    s = qa_stream_f32_(out, 48000u, 2u);
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, NULL, &tap), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 256u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &p1), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &m1), LNV_OK);
    LNV_CHECK_EQ_INT(p1.state, LNV_AUDIO_STREAM_PLAYING);
    LNV_CHECK(p1.frames_played == 128u);
    LNV_CHECK(m1.peak_db[0] > -7.0f);

    /* Simulate the RT writer being preempted between its two sequence increments. */
    srt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&out->streams[lnv_audio_handle_slot_(s.id)].rt_ptr,
                                                   LNV_ORDER_RELAXED);
    trt = out->taps[lnv_audio_handle_slot_(tap.id)].rt;
    lnv_atomic_fetch_add_u64(&srt->snap_seq, 1u, LNV_ORDER_RELEASE);
    lnv_atomic_fetch_add_u64(&trt->meter_seq, 1u, LNV_ORDER_RELEASE);

    LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &p2), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_meter(out, tap, &m2), LNV_OK);
    LNV_CHECK_EQ_INT(p2.state, p1.state);
    LNV_CHECK_EQ_U64(p2.frames_played, p1.frames_played);
    LNV_CHECK_EQ_INT(p2.generation, p1.generation);
    LNV_CHECK_EQ_U64(p2.underrun_count, p1.underrun_count);
    LNV_CHECK(p2.playback_rate == p1.playback_rate);
    LNV_CHECK(m2.peak_db[0] == m1.peak_db[0]);
    LNV_CHECK(m2.rms_db[1] == m1.rms_db[1]);

    /* Writer finishes: sequences even again. */
    lnv_atomic_fetch_add_u64(&srt->snap_seq, 1u, LNV_ORDER_RELEASE);
    lnv_atomic_fetch_add_u64(&trt->meter_seq, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 128u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &p2), LNV_OK);
    LNV_CHECK(p2.frames_played == 256u);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [13#15] chain_info.dsp_active must drop back to false when gain returns to 1.0 and pan to 0.0. */
static void test_core_qa_dsp_active_clears(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out;
    LnvAudioStream s;
    LnvAudioBus sub = { 0u };
    LnvAudioChainInfo ci;

    LNV_CHECK(ctx != NULL);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    out = qa_open_offline_(eng, &od);
    s = qa_stream_f32_(out, 48000u, 2u);
    LNV_CHECK_EQ_INT(lnv_audio_bus_create(out, NULL, &sub), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(!ci.dsp_active);

    LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(out, s, 0.5f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(ci.dsp_active);
    LNV_CHECK(strstr(ci.summary, "+DSP") != NULL);
    LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(out, s, 1.0f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(!ci.dsp_active);
    LNV_CHECK(strstr(ci.summary, "+DSP") == NULL);

    LNV_CHECK_EQ_INT(lnv_audio_stream_set_pan(out, s, -0.5f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(ci.dsp_active);
    LNV_CHECK_EQ_INT(lnv_audio_stream_set_pan(out, s, 0.0f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(!ci.dsp_active);

    LNV_CHECK_EQ_INT(lnv_audio_bus_set_gain(out, sub, 0.25f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(ci.dsp_active);
    LNV_CHECK_EQ_INT(lnv_audio_bus_set_gain(out, sub, 1.0f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(!ci.dsp_active);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

typedef struct SeekCasFeederCtx_ {
    LnvAudioOutput *out;
    LnvAudioStream stream;
    LnvAtomicU32 start;
    LnvAtomicU32 done;
} SeekCasFeederCtx_;

static void seek_cas_feeder_worker_(void *arg)
{
    SeekCasFeederCtx_ *fc = (SeekCasFeederCtx_ *)arg;
    while (lnv_atomic_load_u32(&fc->start, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_thread_yield();
    }
    (void)lnv_audio_stream_mark_eos(fc->out, fc->stream);
    lnv_atomic_store_u32(&fc->done, 1u, LNV_ORDER_RELEASE);
}

/* [KI-076 / #228 follow-up] When seek_reset fails with LNV_ERR_BUSY, restoring eos_write_pos must use CAS
   so a concurrent mark_eos from the feeder thread is never overwritten back to UINT64_MAX. */
static void test_core_qa_seek_reset_busy_cas_preserves_new_eos(void)
{
    LnvContext *ctx = NULL;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioStreamRt_ *rt;
    float pcm[64 * 2];
    uint32_t written = 0u, i;

    memset(pcm, 0, sizeof(pcm));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_REQUIRE(lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
    LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);
    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    LNV_REQUIRE(lnv_audio_stream_create(out, &sd, &s) == LNV_OK);
    LNV_REQUIRE(lnv_audio_stream_write_pcm(out, s, pcm, 64u, &written) == LNV_OK);
    rt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&out->streams[lnv_audio_handle_slot_(s.id)].rt_ptr,
                                                  LNV_ORDER_RELAXED);
    LNV_REQUIRE(rt != NULL);

    /* Fill cmd_ring so seek_reset fails with LNV_ERR_BUSY while feeder marks EOS concurrently. */
    for (i = 0u; i < 600u; ++i) {
        if (lnv_audio_stream_set_gain(out, s, 1.0f) == LNV_ERR_BUSY) break;
    }
    LNV_CHECK_EQ_INT(lnv_audio_stream_set_gain(out, s, 1.0f), LNV_ERR_BUSY);

    for (i = 0u; i < 8u; ++i) {
        SeekCasFeederCtx_ fc;
        LnvThread *th = NULL;
        uint32_t spins = 0u;
        lnv_atomic_store_u64(&rt->eos_write_pos, UINT64_MAX, LNV_ORDER_RELEASE);
        memset(&fc, 0, sizeof(fc));
        fc.out = out;
        fc.stream = s;
        LNV_REQUIRE(lnv_thread_create(NULL, seek_cas_feeder_worker_, &fc, "aud-eos-cas", &th) == LNV_OK);
        lnv_atomic_store_u32(&fc.start, 1u, LNV_ORDER_RELEASE);
        while (lnv_atomic_load_u32(&fc.done, LNV_ORDER_ACQUIRE) == 0u && spins < 256u) {
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, 0), LNV_ERR_BUSY);
            spins++;
        }
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, 0), LNV_ERR_BUSY);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&rt->eos_write_pos, LNV_ORDER_ACQUIRE), 64u);
    }

    lnv_audio_stream_destroy(out, s);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
}

static void test_core_desc_forward_size(void)
{
    typedef struct GrownEngineDesc_ {
        LnvAudioEngineDesc base;
        uint64_t future_field;
    } GrownEngineDesc_;
    typedef struct GrownOutputDesc_ {
        LnvAudioOutputDesc base;
        uint64_t future_field;
    } GrownOutputDesc_;
    typedef struct GrownWaveformDesc_ {
        LnvAudioWaveformDesc base;
        uint64_t future_field;
    } GrownWaveformDesc_;

    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioWaveformBuilder *wb = NULL;
    GrownEngineDesc_ ged;
    GrownOutputDesc_ god;
    GrownWaveformDesc_ gwd;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    memset(&ged, 0, sizeof(ged));
    ged.base = lnv_audio_engine_desc_default();
    ged.base.size = (uint32_t)sizeof(ged);
    ged.base.flags = LNV_AUDIO_ENGINE_OFFLINE;
    ged.future_field = UINT64_C(0xCAFEBABEDEADBEEF);
    LNV_CHECK_OK(lnv_audio_engine_create(ctx, &ged.base, &eng));

    memset(&god, 0, sizeof(god));
    god.base = lnv_audio_output_desc_default();
    god.base.size = (uint32_t)sizeof(god);
    god.future_field = UINT64_C(0x1122334455667788);
    LNV_CHECK_OK(lnv_audio_output_open(eng, &god.base, &out));

    memset(&gwd, 0, sizeof(gwd));
    gwd.base = lnv_audio_waveform_desc_default();
    gwd.base.size = (uint32_t)sizeof(gwd);
    gwd.future_field = UINT64_C(0x99AABBCCDDEEFF00);
    LNV_CHECK_OK(lnv_audio_waveform_builder_create(ctx, &gwd.base, 2u, &wb));

    lnv_audio_waveform_builder_destroy(wb);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(audio_core) = {
    { "audio.core.lifecycle_and_modes", test_core_lifecycle_and_modes },
    { "audio.core.real_backend_smoke", test_core_real_backend_smoke },
    { "audio.core.oom_destroy_paths", test_core_oom_destroy_paths },
    { "audio.core.qa_channels_over_max_rejected", test_core_qa_channels_over_max_rejected },
    { "audio.core.qa_close_inside_on_event", test_core_qa_close_inside_on_event },
    { "audio.core.qa_nan_to_integer_pcm", test_core_qa_nan_to_integer_pcm },
    { "audio.core.qa_bus_destroy_releases_taps", test_core_qa_bus_destroy_releases_taps },
    { "audio.core.s24_source_keeps_the_sign", test_core_s24_source_keeps_the_sign },
    { "audio.core.qa_seek_reset_busy_keeps_eos", test_core_qa_seek_reset_busy_keeps_eos },
    { "audio.core.qa_seqlock_reader_fallback", test_core_qa_seqlock_reader_fallback },
    { "audio.core.qa_dsp_active_clears", test_core_qa_dsp_active_clears },
    { "audio.core.qa_seek_reset_busy_cas_preserves_new_eos", test_core_qa_seek_reset_busy_cas_preserves_new_eos },
    { "audio.core.desc_forward_size", test_core_desc_forward_size },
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
        /* No old frame is played and no new one is lost: over 5 ms (240 frames) the last old value fades out
           and the new frames fade in. */
        for (i = 0u; i < 256u * 2u; i++) {
            float k = i / 2u < 240u ? (float)(i / 2u + 1u) / 240.0f : 1.0f;
            LNV_CHECK(fabsf(out_pcm[i] - (0.25f * (1.0f - k) + 0.75f * k)) < 1e-4f);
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

/* [13#3] Stopping or uninitialising the miniaudio device ourselves (pause on disconnect, reopen) raises
   miniaudio's "stopped" notification; it must not be mistaken for a new disconnect, or every poll reopens
   the device (SWITCH_TO_DEFAULT) or re-reports DEVICE_DISCONNECTED (PAUSE). Uses the null device. */
static void test_clock_qa_self_stop_no_reopen_loop(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngine *eng = NULL;
    uint32_t pass;

    LNV_CHECK(ctx != NULL);
    LNV_CHECK_EQ_INT(lnv_audio_engine_create_null_for_test_(ctx, &eng), LNV_OK);
    for (pass = 0u; pass < 2u; pass++) {
        EventLog_ evlog;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        uint32_t i;

        memset(&evlog, 0, sizeof(evlog));
        od.mode = LNV_AUDIO_MODE_STANDARD;
        od.desired_period_frames = 256u;
        od.disconnect_policy = (pass == 0u) ? LNV_AUDIO_ON_DISCONNECT_SWITCH_TO_DEFAULT
                                            : LNV_AUDIO_ON_DISCONNECT_PAUSE;
        od.on_event = test_event_cb_;
        od.user = &evlog;
        evlog.in_poll = true;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
        lnv_sleep_ns(20LL * LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        LNV_CHECK_EQ_INT(evlog.switched + evlog.disconnected, 0u);

        lnv_audio_offline_trigger_disconnect_(out);
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        for (i = 0u; i < 5u; i++) {
            lnv_sleep_ns(20LL * LNV_NS_PER_MS);
            LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        }
        if (pass == 0u) {
            LNV_CHECK_EQ_INT(evlog.switched, 1u);
            LNV_CHECK_EQ_INT(evlog.disconnected, 0u);
        } else {
            LNV_CHECK_EQ_INT(evlog.switched, 0u);
            LNV_CHECK_EQ_INT(evlog.disconnected, 1u);
        }
        lnv_audio_output_close(out);
    }
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [13#4] DSP nodes and taps are built for the negotiated device rate/channels; after a device switch to a
   device with another native rate (48 kHz -> 96 kHz) they must still match the device spec. */
static void test_clock_qa_device_switch_keeps_dsp_spec(void)
{
    TestAllocState_ ast;
    LnvAllocator alloc;
    LnvContext *ctx = make_test_ctx_(&ast, &alloc);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp eq = { 0u };
    LnvAudioDsp lim = { 0u };
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvAudioTap tap = { 0u };
    LnvAudioStream s = { 0u };
    LnvAudioChainInfo ci;
    EventLog_ evlog;
    float pcm[256 * 2];
    float out_pcm[256 * 2];
    uint32_t written = 0u;
    LnvAudioDspRt_ *eq_rt;
    LnvAudioDspRt_ *lim_rt;
    LnvAudioTapRt_ *tap_rt;

    LNV_CHECK(ctx != NULL);
    memset(&evlog, 0, sizeof(evlog));
    memset(pcm, 0, sizeof(pcm));
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.on_event = test_event_cb_;
    od.user = &evlog;
    evlog.in_poll = true;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK_EQ_INT(ci.device_spec.sample_rate, 48000u);

    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.bus = lnv_audio_output_master_bus(out);
    dd.eq_band_count = 1u;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &eq), LNV_OK);
    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    dd.bus = lnv_audio_output_master_bus(out);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &lim), LNV_OK);
    td.fft_size = 512u;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap), LNV_OK);
    {
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = 48000u;
        sd.source_spec.channels = 2u;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    }

    lnv_audio_offline_trigger_default_switch_(out, "offline-hifi-dac");
    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    LNV_CHECK_EQ_INT(evlog.switched, 1u);

    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    eq_rt = out->dsps[lnv_audio_handle_slot_(eq.id)].rt;
    lim_rt = out->dsps[lnv_audio_handle_slot_(lim.id)].rt;
    tap_rt = out->taps[lnv_audio_handle_slot_(tap.id)].rt;
    LNV_CHECK(eq_rt != NULL && eq_rt->eq != NULL);
    LNV_CHECK(lim_rt != NULL && lim_rt->limiter != NULL);
    LNV_CHECK(tap_rt != NULL);
    if (eq_rt != NULL && eq_rt->eq != NULL && lim_rt != NULL && lim_rt->limiter != NULL && tap_rt != NULL) {
        LNV_CHECK_EQ_INT(eq_rt->eq->sample_rate, ci.device_spec.sample_rate);
        LNV_CHECK_EQ_INT(eq_rt->eq->channels, ci.device_spec.channels);
        LNV_CHECK_EQ_INT(lim_rt->limiter->sample_rate, ci.device_spec.sample_rate);
        LNV_CHECK_EQ_INT(lim_rt->limiter->channels, ci.device_spec.channels);
        LNV_CHECK_EQ_INT(tap_rt->channels, ci.device_spec.channels);
    }

    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 256u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [13#5][28#12] OOM while rebuilding stream resamplers after a device switch must neither free buffers with
   the wrong size nor leave the stream half-configured; the rebuild is retried on the next poll. */
static void test_clock_qa_device_switch_resampler_oom(void)
{
    int64_t k;
    uint32_t saw_oom = 0u;

    for (k = 0; k < 24; k++) {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
        LnvAudioEngine *eng = NULL;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAudioStream s = { 0u };
        LnvAudioStreamRt_ *srt;
        LnvAllocStats st;
        LnvResult pr;
        float pcm[256 * 2];
        float out_pcm[256 * 2];
        uint32_t written = 0u;

        memset(pcm, 0, sizeof(pcm));
        LNV_CHECK_EQ_INT(lnv_tracking_allocator_init(&tr, NULL), LNV_OK);
        cd.allocator = &tr.iface;
        LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_OK);
        ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
        LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
        {
            LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
            sd.source_spec.format = LNV_AUDIO_FMT_F32;
            sd.source_spec.sample_rate = 48000u;
            sd.source_spec.channels = 2u;
            LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
        }
        srt = (LnvAudioStreamRt_ *)lnv_atomic_load_ptr(&out->streams[lnv_audio_handle_slot_(s.id)].rt_ptr,
                                                       LNV_ORDER_RELAXED);
        LNV_CHECK(srt != NULL && srt->resampler == NULL);

        /* 48 kHz -> 96 kHz: the 48 kHz stream now needs a resampler + two scratch buffers. */
        lnv_tracking_allocator_fail_after(&tr, k);
        lnv_audio_offline_trigger_default_switch_(out, "offline-hifi-dac");
        pr = lnv_audio_output_poll(out);
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK(pr == LNV_OK || pr == LNV_ERR_OUT_OF_MEMORY);
        if (pr == LNV_ERR_OUT_OF_MEMORY) saw_oom++;
        if (srt != NULL) {
            /* Never half-configured: either a complete resampler set or none. */
            LNV_CHECK((srt->resampler == NULL) == (srt->resample_in_buf == NULL));
            LNV_CHECK((srt->resample_in_buf == NULL) == (srt->resample_out_buf == NULL));
            LNV_CHECK((srt->resample_in_buf == NULL) == (srt->resample_in_cap == 0u));
        }

        /* Retry on the next poll once memory is available again. */
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        if (srt != NULL) {
            LNV_CHECK(srt->resampler != NULL);
            LNV_CHECK(srt->resample_in_buf != NULL && srt->resample_out_buf != NULL);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 256u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_pcm, 256u), LNV_OK);

        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
    LNV_CHECK(saw_oom > 0u);
}

/* ---- T5-OPUS-A regression tests ------------------------------------------------------------------- */

typedef struct OaRig_ {
    LnvContext     *ctx;
    LnvAudioEngine *eng;
    LnvAudioOutput *out;
    LnvAudioStream  s;
} OaRig_;

static OaRig_ oa_open_(LnvAudioMode mode, uint32_t source_rate)
{
    OaRig_ r;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();

    memset(&r, 0, sizeof(r));
    LNV_CHECK_EQ_INT(lnv_context_create(NULL, &r.ctx), LNV_OK);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(r.ctx, &ed, &r.eng), LNV_OK);
    od.mode = mode;
    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = source_rate;
    sd.source_spec.channels = 2u;
    if (mode == LNV_AUDIO_MODE_BITPERFECT) {
        sd.source_spec.format = LNV_AUDIO_FMT_S16;
        sd.source_spec.valid_bits = 16u;
        od.spec = sd.source_spec;
    }
    r.out = qa_open_offline_(r.eng, &od);
    sd.ring_capacity_frames = 65536u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(r.out, &sd, &r.s), LNV_OK);
    return r;
}

static void oa_close_(OaRig_ *r)
{
    lnv_audio_output_close(r->out);
    lnv_audio_engine_destroy(r->eng);
    lnv_context_destroy(r->ctx);
}

static LnvAudioPosition oa_pos_(const OaRig_ *r)
{
    LnvAudioPosition pos;
    LNV_CHECK_EQ_INT(lnv_audio_stream_position(r->out, r->s, &pos), LNV_OK);
    return pos;
}

/* Render `blocks` blocks of 10 ms. The position must never go back and never jump. */
static void oa_run_clock_(OaRig_ *r, uint32_t blocks, int64_t *last_ns)
{
    float sink[480 * 2];
    uint32_t i;
    for (i = 0u; i < blocks; i++) {
        int64_t ns;
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r->out, sink, 480u), LNV_OK);
        ns = oa_pos_(r).content_ns;
        if (ns < *last_ns || ns > *last_ns + 30 * LNV_NS_PER_MS) {
            printf("  block %u: %.3f ms -> %.3f ms\n", (unsigned)i, (double)*last_ns / 1e6, (double)ns / 1e6);
            LNV_CHECK(ns >= *last_ns && ns <= *last_ns + 30 * LNV_NS_PER_MS);
        }
        *last_ns = ns;
    }
}

/* With a Bluetooth headset (200 ms) the sound goes on after a pause for as long as the device holds it, and
   starts again as late after a resume. The position follows what is heard and does not jump. */
static void test_clock_position_over_pause_and_end(void)
{
    static const float rates[3] = { 1.0f, 1.5f, 0.75f };
    float *zeros = (float *)calloc(48000u * 2u, sizeof(float));
    uint32_t i;
    LNV_REQUIRE(zeros != NULL);
    for (i = 0u; i < 3u; i++) {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, 48000u);
        const int64_t half = (int64_t)(500.0 * rates[i]) * LNV_NS_PER_MS;
        int64_t ns = 0;
        uint32_t written = 0u;

        lnv_audio_offline_set_sim_latency_ns_(r.out, 200 * LNV_NS_PER_MS);
        LNV_CHECK_EQ_INT(lnv_audio_offline_set_stream_rate_(r.out, r.s, rates[i]), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, zeros, 48000u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        oa_run_clock_(&r, 50u, &ns);
        LNV_CHECK_NEAR(ns, half * 3 / 5, LNV_NS_PER_MS); /* 200 of 500 ms are still on their way */

        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(r.out, r.s), LNV_OK);
        oa_run_clock_(&r, 5u, &ns);
        LNV_CHECK_EQ_INT(oa_pos_(&r).state, LNV_AUDIO_STREAM_PAUSED);
        LNV_CHECK_NEAR(ns, half * 7 / 10, LNV_NS_PER_MS);
        oa_run_clock_(&r, 30u, &ns);
        LNV_CHECK_NEAR(ns, half, LNV_NS_PER_MS);

        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        oa_run_clock_(&r, 20u, &ns);
        LNV_CHECK_NEAR(ns, half, LNV_NS_PER_MS);
        oa_run_clock_(&r, 60u, &ns); /* past the end of the track */
        LNV_CHECK_EQ_INT(oa_pos_(&r).state, LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_NEAR(ns, half * 2, LNV_NS_PER_MS);
        oa_close_(&r);
    }
    free(zeros);
}

/* A resampler gives out the last 2 ms only when something follows them. At the end of a track that is
   silence, or the end is cut off. */
static void test_clock_resampled_end_is_heard(void)
{
    static const uint32_t rates[3] = { 44100u, 96000u, 48000u };
    uint32_t n, k;
    for (n = 0u; n < 6u; n++) { /* from 3 on: after going back to the start from the very end */
        const uint32_t i = n % 3u;
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, rates[i]);
        const uint32_t frames = rates[i] / 10u;
        const uint32_t burst = rates[i] / 1000u; /* 1 ms at the very end */
        float *pcm = (float *)calloc((size_t)frames * 2u, sizeof(float));
        float heard[512 * 2];
        double energy = 0.0;
        uint32_t written = 0u;
        int64_t ns = 0;

        LNV_REQUIRE(pcm != NULL);
        for (k = frames - burst; k < frames; k++) {
            pcm[k * 2u] = pcm[k * 2u + 1u] = (float)(0.5 * sin(2.0 * 3.14159265358979 * 2000.0 * k / rates[i]));
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        if (n >= 3u) {
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, frames, &written), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(r.out, r.s), LNV_OK);
            for (k = 0u; k < 4840u; k += 40u) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, heard, 40u), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 0), LNV_OK);
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, frames, &written), LNV_OK);
        LNV_CHECK_EQ_INT(written, frames);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(r.out, r.s), LNV_OK);
        for (k = 0u; k < 20u; k++) {
            uint32_t f;
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, heard, 512u), LNV_OK);
            for (f = 0u; f < 512u; f++) energy += (double)heard[f * 2u] * (double)heard[f * 2u];
            LNV_CHECK(oa_pos_(&r).content_ns >= ns);
            ns = oa_pos_(&r).content_ns;
        }
        LNV_CHECK_NEAR(energy / (48.0 * 0.125), 1.0, 0.1); /* 1 ms of a sine with amplitude 0.5 */
        LNV_CHECK_EQ_INT(oa_pos_(&r).state, LNV_AUDIO_STREAM_ENDED);
        LNV_CHECK_NEAR(ns, 100 * LNV_NS_PER_MS, 100000);
        LNV_CHECK_EQ_U64(oa_pos_(&r).underrun_count, 0u);
        free(pcm);
        oa_close_(&r);
    }
}

static void oa_push_sine_(OaRig_ *r, uint32_t frames, double phase_frames)
{
    float pcm[4800 * 2];
    uint32_t i, written = 0u;
    LNV_REQUIRE(frames <= 4800u);
    for (i = 0u; i < frames; i++) {
        pcm[i * 2u] = pcm[i * 2u + 1u] = (float)(0.4 * sin(2.0 * 3.14159265358979 * 440.0 * (phase_frames + i) / 48000.0));
    }
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r->out, r->s, pcm, frames, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, frames);
}

/* Largest step between two neighbouring samples in `frames` frames, `*last` being the one before them. */
static float oa_max_step_(OaRig_ *r, uint32_t frames, float *last, float *out_peak)
{
    float pcm[2400 * 2];
    float step = 0.0f;
    uint32_t i;
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r->out, pcm, frames), LNV_OK);
    *out_peak = 0.0f;
    for (i = 0u; i < frames; i++) {
        float d = fabsf(pcm[i * 2u] - *last);
        if (d > step) step = d;
        if (fabsf(pcm[i * 2u]) > *out_peak) *out_peak = fabsf(pcm[i * 2u]);
        *last = pcm[i * 2u];
    }
    return step;
}

/* Cutting a wave off in the middle is heard as a click. Pause, resume and seek fade over 5 ms (240 frames);
   the sine itself moves by at most 0.023 per frame. The start of a track is not faded. */
static void test_clock_no_clicks_on_pause_resume_seek(void)
{
    static const uint32_t cuts[3] = { 1773u, 1800u, 2400u }; /* the first is near a crest of the sine */
    uint32_t i;
    for (i = 0u; i < 3u; i++) {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, 48000u);
        float last = 0.0f, peak = 0.0f;
        float first[2];

        oa_push_sine_(&r, 4800u, 27.0);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, first, 1u), LNV_OK);
        LNV_CHECK_NEAR(first[0], 0.4 * sin(2.0 * 3.14159265358979 * 440.0 * 27.0 / 48000.0), 1e-4); /* full level */
        last = first[0];
        LNV_CHECK(oa_max_step_(&r, cuts[i], &last, &peak) < 0.05f);

        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(r.out, r.s), LNV_OK);
        LNV_CHECK(oa_max_step_(&r, 240u, &last, &peak) < 0.05f);
        LNV_CHECK(oa_max_step_(&r, 480u, &last, &peak) < 0.05f);
        LNV_CHECK_NEAR(peak, 0.0, 1e-6);

        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        LNV_CHECK(oa_max_step_(&r, 240u, &last, &peak) < 0.05f);
        LNV_CHECK(oa_max_step_(&r, 480u + cuts[i] - 1773u, &last, &peak) < 0.05f);
        LNV_CHECK_NEAR(peak, 0.4, 0.001); /* back at full level */

        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 5000000000LL), LNV_OK);
        if (i == 2u) LNV_CHECK(oa_max_step_(&r, 480u, &last, &peak) < 0.05f); /* the decoder needs some time */
        oa_push_sine_(&r, 2400u, 27.0 + 54.5 * i);
        LNV_CHECK(oa_max_step_(&r, 240u, &last, &peak) < 0.05f);
        LNV_CHECK(oa_max_step_(&r, 480u, &last, &peak) < 0.05f);
        LNV_CHECK_NEAR(peak, 0.4, 0.001);

        LNV_CHECK_EQ_INT(lnv_audio_stream_stop(r.out, r.s), LNV_OK);
        LNV_CHECK(oa_max_step_(&r, 240u, &last, &peak) < 0.05f);
        LNV_CHECK(oa_max_step_(&r, 480u, &last, &peak) < 0.05f);
        LNV_CHECK_NEAR(peak, 0.0, 1e-6);
        oa_close_(&r);
    }

    /* A bit-perfect output changes no sample, so it does not fade. */
    {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_BITPERFECT, 48000u);
        int16_t pcm[480 * 2], heard[240 * 2];
        uint32_t written = 0u;
        for (i = 0u; i < 960u; i++) pcm[i] = (int16_t)(12000 + (int)i);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 480u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, heard, 240u), LNV_OK);
        LNV_CHECK(memcmp(heard, pcm, sizeof(heard)) == 0);
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, heard, 240u), LNV_OK);
        LNV_CHECK(heard[0] == 0 && heard[479] == 0);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, heard, 240u), LNV_OK);
        LNV_CHECK(memcmp(heard, pcm + 480, sizeof(heard)) == 0);
        oa_close_(&r);
    }
}

/* A seek empties the DSPs of a stream. They give out silence for their latency, and the fade in must begin
   behind it: otherwise it is over when the sound comes, and the sound starts with a click after all. */
static void test_clock_no_clicks_after_seek_with_dsps(void)
{
    enum { LIMITER = 1, STRETCH = 2 };
    static const struct { uint32_t rate; uint32_t dsps; } chains[5] = {
        { 48000u, LIMITER }, { 44100u, 0u }, { 48000u, STRETCH }, { 44100u, LIMITER }, { 44100u, STRETCH | LIMITER }
    };
    uint32_t i, k;
    for (i = 0u; i < 5u; i++) {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, chains[i].rate);
        float last = 0.0f, peak = 0.0f, step;
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioDsp dsp;
        bool supported = true;

        dd.stream = r.s;
        if ((chains[i].dsps & STRETCH) != 0u) {
            const LnvAudioStretchParams sp = { 1.5f, 0.0f, false };
            dd.kind = LNV_AUDIO_DSP_STRETCH;
            supported = lnv_audio_dsp_create(r.out, &dd, &dsp) != LNV_ERR_UNSUPPORTED; /* optional in the build */
            if (supported) LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(r.out, dsp, &sp), LNV_OK);
        }
        if ((chains[i].dsps & LIMITER) != 0u) {
            const LnvAudioLimiterParams lp = { -0.3f, 5.0f, 50.0f };
            dd.kind = LNV_AUDIO_DSP_LIMITER;
            LNV_CHECK_EQ_INT(lnv_audio_dsp_create(r.out, &dd, &dsp), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(r.out, dsp, &lp), LNV_OK);
        }
        if (supported) {
            for (k = 0u; k < 6u; k++) oa_push_sine_(&r, 4800u, 4800.0 * k);
            LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
            for (k = 0u; k < 30u; k++) (void)oa_max_step_(&r, 480u, &last, &peak);
            LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 5000000000LL), LNV_OK);
            for (k = 0u; k < 6u; k++) oa_push_sine_(&r, 4800u, 27.0 + 4800.0 * k); /* begins near a crest */
            for (k = 0u; k < 30u; k++) {
                step = oa_max_step_(&r, 480u, &last, &peak);
                if (step >= 0.05f) printf("  chain %u, block %u: step %.3f\n", (unsigned)i, (unsigned)k, (double)step);
                LNV_CHECK(step < 0.05f);
            }
            LNV_CHECK(peak > 0.35f); /* and the sound is there */
        }
        oa_close_(&r);
    }
}

/* At the end of a track the DSPs still hold up to 100 ms of it. A pause then must not cost those. */
static void test_clock_tail_of_dsps(void)
{
    OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, 48000u);
    const LnvAudioStretchParams sp = { 1.0f, 0.0f, false };
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp dsp;
    float last = 0.0f, peak = 0.0f;
    uint32_t k, loud = 0u;

    dd.stream = r.s;
    dd.kind = LNV_AUDIO_DSP_STRETCH;
    if (lnv_audio_dsp_create(r.out, &dd, &dsp) == LNV_ERR_UNSUPPORTED) { /* optional in the build */
        printf("  SKIP: no time stretch in this build\n");
        oa_close_(&r);
        return;
    }
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(r.out, dsp, &sp), LNV_OK);
    oa_push_sine_(&r, 4800u, 0.0);
    oa_push_sine_(&r, 4800u, 4800.0);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(r.out, r.s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
    for (k = 0u; k < 21u; k++) (void)oa_max_step_(&r, 480u, &last, &peak); /* the ring is empty now */
    LNV_CHECK_EQ_INT(lnv_audio_stream_pause(r.out, r.s), LNV_OK);
    for (k = 0u; k < 3u; k++) (void)oa_max_step_(&r, 480u, &last, &peak);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
    (void)oa_max_step_(&r, 480u, &last, &peak); /* fades in */
    (void)oa_max_step_(&r, 480u, &last, &peak);
    LNV_CHECK(peak > 0.3f);

    /* Back to the start from the middle of the tail: the next end is not cut short. */
    for (k = 0u; k < 4u; k++) (void)oa_max_step_(&r, 480u, &last, &peak);
    LNV_CHECK(oa_pos_(&r).state != LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 0), LNV_OK);
    oa_push_sine_(&r, 4800u, 0.0);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(r.out, r.s), LNV_OK);
    for (k = 0u; k < 40u; k++) {
        (void)oa_max_step_(&r, 480u, &last, &peak);
        if (peak > 0.3f) loud++;
    }
    LNV_CHECK(loud >= 9u); /* of the 10 blocks that were written */
    oa_close_(&r);
}

/* KI-2004: resampled streams use skip_zeros so their output is already aligned with input; reported
 * content_ns, dsp_latency_ns, and post-seek 5 ms fade-in must not subtract resampler latency twice. */
static void test_clock_resampled_position_and_fade(void)
{
    static const uint32_t rates[6] = { 22050u, 32000u, 44100u, 88200u, 96000u, 192000u };
    int64_t ref_ns = 0;
    uint32_t ri;

    /* Reference 48 kHz (no resampler) on a 48 kHz offline output. */
    {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, 48000u);
        float *pcm = (float *)malloc(48000u * 2u * sizeof(float));
        float out_buf[480 * 2];
        uint32_t written = 0u, k;
        LNV_REQUIRE(pcm != NULL);
        for (k = 0u; k < 48000u * 2u; k++) pcm[k] = 0.5f;
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 48000u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        for (k = 0u; k < 50u; k++) {
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        }
        ref_ns = oa_pos_(&r).content_ns;
        free(pcm);
        oa_close_(&r);
    }

    for (ri = 0u; ri < 6u; ri++) {
        uint32_t sr = rates[ri];
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, sr);
        uint32_t chunk = sr / 20u; /* 50 ms per write, fits in ring even at 192 kHz */
        float *zeros = (float *)calloc((size_t)chunk * 2u, sizeof(float));
        float *pcm = (float *)malloc((size_t)chunk * 2u * sizeof(float));
        float out_buf[512 * 2];
        LnvAudioChainInfo ci;
        LnvAudioPosition pos;
        uint32_t written = 0u, k;
        int first_full = -1;
        LNV_REQUIRE(zeros != NULL && pcm != NULL);
        for (k = 0u; k < chunk * 2u; k++) pcm[k] = 0.5f;

        LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(r.out, &ci), LNV_OK);
        LNV_CHECK_EQ_INT(ci.dsp_latency_ns, 0);

        /* Pre-seek silence so cut-ramp is 0 and post-seek fade-in of 0.5f is directly measurable. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        for (k = 0u; k < 50u; k++) {
            while (lnv_audio_stream_writable_frames(r.out, r.s) >= chunk) {
                LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, zeros, chunk, &written), LNV_OK);
            }
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        }
        pos = oa_pos_(&r);
        LNV_CHECK_EQ_INT(pos.dsp_latency_ns, 0);
        /* Within 1 device frame (~20.8 us) of the un-resampled 48 kHz stream. */
        if (llabs(pos.content_ns - ref_ns) > 25000LL) {
            lnv_test_failf(__FILE__, __LINE__, "KI-2004 rate=%u: content_ns=%lld vs ref=%lld (diff=%.3f ms)",
                           (unsigned)sr, (long long)pos.content_ns, (long long)ref_ns,
                           (double)(pos.content_ns - ref_ns) / 1e6);
        }

        /* Seek to middle of track (non-zero triggers 5 ms fade-in): 240 frames @ 48 kHz must start immediately. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 5000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, chunk, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 512u), LNV_OK);
        for (k = 0u; k < 512u; k++) {
            if (out_buf[k * 2u] >= 0.49f) {
                first_full = (int)k;
                break;
            }
        }
        if (first_full < 230 || first_full > 250) {
            lnv_test_failf(__FILE__, __LINE__, "KI-2004 rate=%u: post-seek fade reached full at frame %d (expected ~239)",
                           (unsigned)sr, first_full);
        }

        free(zeros);
        free(pcm);
        oa_close_(&r);
    }
}

/* KI-2282: after seek_reset, an empty ring waits cleanly for post-seek data or EOS without underrunning. */
static void test_clock_seek_waits_for_data_or_eos(void)
{
    static const uint32_t rates[2] = { 48000u, 44100u };
    uint32_t ri;
    for (ri = 0u; ri < 2u; ri++) {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_STANDARD, rates[ri]);
        float out_buf[480 * 2];
        float pcm[4800 * 2];
        uint32_t i, written = 0u;
        LnvAudioPosition pos;
        for (i = 0u; i < 4800u * 2u; i++) pcm[i] = 0.5f;

        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 2400u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        for (i = 0u; i < 3u; i++) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        LNV_CHECK_EQ_U64(oa_pos_(&r).underrun_count, 0u);

        /* 1. Seek with empty ring: 3 rendered blocks do not underrun; clock holds at 5 s with rate 0. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 5000000000LL), LNV_OK);
        for (i = 0u; i < 3u; i++) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        pos = oa_pos_(&r);
        LNV_CHECK_EQ_U64(pos.underrun_count, 0u);
        LNV_CHECK_EQ_INT(pos.content_ns, 5000000000LL);
        LNV_CHECK_NEAR(pos.playback_rate, 0.0, 1e-6);

        /* 2. Once a full block is written, playback starts immediately and clock advances with 0 underruns. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 1200u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        pos = oa_pos_(&r);
        LNV_CHECK_EQ_U64(pos.underrun_count, 0u);
        LNV_CHECK(pos.content_ns > 5000000000LL);
        LNV_CHECK(fabsf(out_buf[479 * 2]) > 0.4f);

        /* 3. Seek near EOF (< 1 block + mark_eos): plays tail and ends cleanly with 0 underruns. */
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 9000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 100u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(r.out, r.s), LNV_OK);
        for (i = 0u; i < 4u; i++) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        pos = oa_pos_(&r);
        LNV_CHECK_EQ_U64(pos.underrun_count, 0u);
        LNV_CHECK_EQ_INT(pos.state, LNV_AUDIO_STREAM_ENDED);

        /* 4. Seek while PAUSED: stays paused and silent until play(). */
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 2000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_pause(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 2400u, &written), LNV_OK);
        for (i = 0u; i < 3u; i++) LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        pos = oa_pos_(&r);
        LNV_CHECK_EQ_U64(pos.underrun_count, 0u);
        LNV_CHECK_EQ_INT(pos.state, LNV_AUDIO_STREAM_PAUSED);
        LNV_CHECK_EQ_INT(pos.content_ns, 2000000000LL);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        pos = oa_pos_(&r);
        LNV_CHECK_EQ_U64(pos.underrun_count, 0u);
        LNV_CHECK(pos.content_ns > 2000000000LL);

        oa_close_(&r);
    }

    /* Bitperfect mode also waits after seek_reset without underrunning. */
    {
        OaRig_ r = oa_open_(LNV_AUDIO_MODE_BITPERFECT, 48000u);
        int16_t pcm[1200 * 2], out_buf[480 * 2];
        uint32_t i, written = 0u;
        for (i = 0u; i < 1200u * 2u; i++) pcm[i] = 10000;
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 960u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(r.out, r.s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(r.out, r.s, 3000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        LNV_CHECK_EQ_U64(oa_pos_(&r).underrun_count, 0u);
        LNV_CHECK_EQ_INT(oa_pos_(&r).content_ns, 3000000000LL);
        LNV_CHECK_EQ_INT(out_buf[0], 0);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(r.out, r.s, pcm, 960u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(r.out, out_buf, 480u), LNV_OK);
        LNV_CHECK_EQ_U64(oa_pos_(&r).underrun_count, 0u);
        LNV_CHECK_EQ_INT(out_buf[0], 10000);
        oa_close_(&r);
    }
}

LNV_TEST_SUITE(audio_clock) = {
    { "audio.clock.seek_gapless_and_eos", test_clock_seek_gapless_and_eos },
    { "audio.clock.high_latency_variable_rate", test_clock_high_latency_variable_rate },
    { "audio.clock.hotplug_100x_policies", test_hotplug_100x_policies },
    { "audio.clock.qa_self_stop_no_reopen_loop", test_clock_qa_self_stop_no_reopen_loop },
    { "audio.clock.qa_device_switch_keeps_dsp_spec", test_clock_qa_device_switch_keeps_dsp_spec },
    { "audio.clock.qa_device_switch_resampler_oom", test_clock_qa_device_switch_resampler_oom },
    { "audio.clock.position_over_pause_and_end", test_clock_position_over_pause_and_end },
    { "audio.clock.resampled_end_is_heard", test_clock_resampled_end_is_heard },
    { "audio.clock.no_clicks_on_pause_resume_seek", test_clock_no_clicks_on_pause_resume_seek },
    { "audio.clock.no_clicks_after_seek_with_dsps", test_clock_no_clicks_after_seek_with_dsps },
    { "audio.clock.tail_of_dsps", test_clock_tail_of_dsps },
    { "audio.clock.resampled_position_and_fade", test_clock_resampled_position_and_fade },
    { "audio.clock.seek_waits_for_data_or_eos", test_clock_seek_waits_for_data_or_eos },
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

/* KI-2016: after a reset a resampler gives what a new one gives, on every channel and to the last bit. */
static void test_resampler_reset_is_like_new(void)
{
    static const uint32_t rates[6][2] = { { 44100u, 48000u }, { 48000u, 44100u }, { 96000u, 48000u }, { 192000u, 48000u },
                                          { 22050u, 96000u }, { 8000u, 48000u } };
    static float in[2000u * LNV_AUDIO_MAX_CHANNELS], used[3000u * LNV_AUDIO_MAX_CHANNELS], fresh[3000u * LNV_AUDIO_MAX_CHANNELS];
    uint32_t r, ch, i, x = 1u;
    for (r = 0u; r < 6u; r++) for (ch = 1u; ch <= LNV_AUDIO_MAX_CHANNELS; ch++) {
        LnvAudioResampler_ *a = NULL, *b = NULL;
        uint32_t in_a = 2000u, in_b = 500u, out_a = 3000u, out_b = 3000u;
        LNV_REQUIRE(lnv_audio_resampler_create_(NULL, ch, rates[r][0], rates[r][1], LNV_AUDIO_RESAMPLER_QUALITY, &a) == LNV_OK);
        LNV_REQUIRE(lnv_audio_resampler_create_(NULL, ch, rates[r][0], rates[r][1], LNV_AUDIO_RESAMPLER_QUALITY, &b) == LNV_OK);
        for (i = 0u; i < 2000u * ch; i++) {
            x = x * 1664525u + 1013904223u;
            in[i] = (float)(x >> 8) * (1.0f / 16777216.0f) - 0.5f;
        }
        lnv_audio_resampler_process_(a, in, &in_a, used, &out_a);
        lnv_audio_resampler_reset_(a);
        in_a = 500u;
        out_a = 3000u;
        lnv_audio_resampler_process_(a, in + 100u * ch, &in_a, used, &out_a);
        lnv_audio_resampler_process_(b, in + 100u * ch, &in_b, fresh, &out_b);
        LNV_CHECK_EQ_INT(in_a, in_b);
        LNV_CHECK_EQ_INT(out_a, out_b);
        LNV_CHECK(out_a > 0u);
        for (i = 0u; i < out_a * ch && used[i] == fresh[i]; i++) {}
        if (i < out_a * ch) {
            printf("  %u -> %u, %u channels: frame %u of channel %u differs\n", rates[r][0], rates[r][1], ch, i / ch, i % ch);
            lnv_test_fail(__FILE__, __LINE__, "reset");
        }
        lnv_audio_resampler_destroy_(a);
        lnv_audio_resampler_destroy_(b);
    }
}

/* The same through a stream: stopped or sought in the middle of a sound, it plays silence as silence. */
static void test_resampler_nothing_left_after_stop_and_seek(void)
{
    static const uint32_t rates[4] = { 22050u, 44100u, 96000u, 192000u };
    static float pcm[9600u * 2u], heard[2400u * 2u];
    uint32_t k, how, i, w;
    for (k = 0u; k < 4u; k++) for (how = 0u; how < 3u; how++) {
        LnvContext *ctx = NULL;
        LnvAudioEngine *eng = NULL;
        LnvAudioOutput *out = NULL;
        LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK && lnv_audio_engine_create(ctx, &ed, &eng) == LNV_OK);
        LNV_REQUIRE(lnv_audio_output_open(eng, NULL, &out) == LNV_OK);
        sd.source_spec.sample_rate = rates[k];
        sd.ring_capacity_frames = 1u << 15;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
        for (i = 0u; i < 9600u * 2u; i++) pcm[i] = 0.5f;
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 9600u, &w), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, heard, 480u), LNV_OK);
        if (how == 0u) LNV_CHECK_EQ_INT(lnv_audio_stream_stop(out, s), LNV_OK);
        else LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, how == 1u ? 0 : 1000000000), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, heard, 2400u), LNV_OK); /* the sound before has faded out */
        memset(pcm, 0, sizeof(pcm));
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, 9600u, &w), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, heard, 2400u), LNV_OK);
        for (i = 0u; i < 2400u * 2u && heard[i] == 0.0f; i++) {}
        if (i < 2400u * 2u) {
            printf("  %u Hz, %s: %f in frame %u of channel %u\n", rates[k], how == 0u ? "stop" : "seek", (double)heard[i], i / 2u, i % 2u);
            lnv_test_fail(__FILE__, __LINE__, "silence");
        }
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        lnv_context_destroy(ctx);
    }
}

LNV_TEST_SUITE(audio_resampler) = {
    { "audio.resampler.passband_and_stopband", test_resampler_passband_and_stopband },
    { "audio.resampler.reset_is_like_new", test_resampler_reset_is_like_new },
    { "audio.resampler.nothing_left_after_stop_and_seek", test_resampler_nothing_left_after_stop_and_seek },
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

/* [KI-076 / #228 follow-up] When resampler rebuild after device reopen fails with OOM, active_graph
   must remain NULL (RT thread outputs silence and never touches stream->resampler) until a later
   poll succeeds, even if graph mutations occur in the meantime. Must pass cleanly under TSan with a
   real miniaudio null callback thread running concurrently. */
static void test_qa_reconfig_retry_tsan(void)
{
    uint32_t saw_pending = 0u;
    int32_t base_reopen_allocs = 0;
    int32_t delta;

    /* Measure exact allocation count of a streamless null-device reopen on this platform so OOM
       injection targets lnv_audio_reconfigure_stream_resamplers_ without triggering upstream
       miniaudio's null-backend init assert. */
    {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvAudioEngine *eng = NULL;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAllocStats st_before, st_after;

        LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_audio_engine_create_null_for_test_(ctx, &eng) == LNV_OK);
        od.follow_default_device = true;
        LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);
        lnv_tracking_allocator_stats(&tr, &st_before);
        lnv_atomic_store_u32(&out->backend_default_changed, 1u, LNV_ORDER_RELEASE);
        LNV_REQUIRE(lnv_audio_output_poll(out) == LNV_OK);
        lnv_tracking_allocator_stats(&tr, &st_after);
        base_reopen_allocs = (int32_t)(st_after.total_count - st_before.total_count);
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
    }

    for (delta = 1; delta <= 6; delta++) {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvAudioEngine *eng = NULL;
        LnvAudioOutputDesc od = lnv_audio_output_desc_default();
        LnvAudioOutput *out = NULL;
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        LnvAudioStream s = { 0u };
        LnvAllocStats st;
        LnvResult pr;
        float pcm[1024 * 2];
        uint32_t written = 0u, i;

        for (i = 0u; i < 1024u * 2u; ++i) pcm[i] = 0.05f;
        LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        LNV_REQUIRE(lnv_audio_engine_create_null_for_test_(ctx, &eng) == LNV_OK);
        od.follow_default_device = true;
        LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);

        /* 44.1 kHz stream on 48 kHz null device: already has a live SpeexDSP resampler. */
        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = 44100u;
        sd.source_spec.channels = 2u;
        sd.ring_capacity_frames = 4096u;
        LNV_REQUIRE(lnv_audio_stream_create(out, &sd, &s) == LNV_OK);
        LNV_REQUIRE(lnv_audio_stream_write_pcm(out, s, pcm, 1024u, &written) == LNV_OK);
        LNV_REQUIRE(lnv_audio_stream_play(out, s) == LNV_OK);
        lnv_sleep_ns(15LL * LNV_NS_PER_MS);

        /* Trigger default-device reopen and inject OOM inside resampler rebuild (after reopen allocs). */
        lnv_atomic_store_u32(&out->backend_default_changed, 1u, LNV_ORDER_RELEASE);
        lnv_tracking_allocator_fail_after(&tr, base_reopen_allocs + delta);
        pr = lnv_audio_output_poll(out);
        lnv_tracking_allocator_fail_after(&tr, -1);
        LNV_CHECK(pr == LNV_OK || pr == LNV_ERR_OUT_OF_MEMORY);

        if (out->resampler_reconfig_pending) {
            LnvAudioBus tmp_b = { 0u };
            saw_pending++;
            /* Graph MUST remain unpublished (NULL) while resampler rebuild is pending. */
            LNV_CHECK(lnv_atomic_load_ptr(&out->active_graph, LNV_ORDER_ACQUIRE) == NULL);
            /* Owner-side graph swaps while pending must update owner_graph only, never publish active_graph. */
            if (lnv_audio_bus_create(out, NULL, &tmp_b) == LNV_OK) {
                LNV_CHECK(lnv_atomic_load_ptr(&out->active_graph, LNV_ORDER_ACQUIRE) == NULL);
                lnv_audio_bus_destroy(out, tmp_b);
                LNV_CHECK(lnv_atomic_load_ptr(&out->active_graph, LNV_ORDER_ACQUIRE) == NULL);
            }
            /* Let the live miniaudio RT callback thread run several periods while retrying. */
            lnv_sleep_ns(20LL * LNV_NS_PER_MS);
            LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
            LNV_CHECK(!out->resampler_reconfig_pending);
            LNV_CHECK(lnv_atomic_load_ptr(&out->active_graph, LNV_ORDER_ACQUIRE) != NULL);
            /* Verify RT thread safely renders again after graph publication. */
            (void)lnv_audio_stream_write_pcm(out, s, pcm, 1024u, &written);
            lnv_sleep_ns(20LL * LNV_NS_PER_MS);
        }

        lnv_audio_stream_destroy(out, s);
        LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
    LNV_CHECK(saw_pending > 0u);
}

/* The clock history is read while it is written (KI-2304): the oldest entry that may still be read is the next to be written over. */
enum { HIST_WRITES = 400000 };

typedef struct HistBox {
    LnvAtomicU64 seq;
    LnvAtomicU32 stop;
    LnvAudioClockEntry_ hist[LNV_AUDIO_CLOCK_HIST_CAP];
} HistBox;

static void hist_writer(void *user)
{
    HistBox *b = (HistBox *)user;
    uint64_t i;
    for (i = 0u; i < HIST_WRITES; ++i) {
        LnvAudioClockAt_ at;
        at.device_frame_start = i;
        at.source_content_ns = (int64_t)(i * 7u);
        at.playback_rate = (float)(i & 1023u);
        at.generation = (uint32_t)i;
        lnv_audio_hist_write_(b->hist, &b->seq, &at);
    }
    lnv_atomic_store_u32(&b->stop, 1u, LNV_ORDER_RELEASE);
}

static void test_clock_history_while_written(void)
{
    HistBox *b = (HistBox *)calloc(1u, sizeof(*b));
    LnvThread *t = NULL;
    uint64_t wrong = 0u, read = 0u;
    LNV_REQUIRE(b != NULL);
    LNV_CHECK_OK(lnv_thread_create(NULL, hist_writer, b, "hist", &t));
    while (t != NULL && lnv_atomic_load_u32(&b->stop, LNV_ORDER_ACQUIRE) == 0u) {
        const uint64_t now = lnv_atomic_load_u64(&b->seq, LNV_ORDER_ACQUIRE);
        const uint64_t seq = now >= LNV_AUDIO_CLOCK_HIST_CAP ? now + 1u - LNV_AUDIO_CLOCK_HIST_CAP : 0u;
        LnvAudioClockAt_ at;
        if (now <= seq || !lnv_audio_hist_read_(b->hist, &b->seq, seq, &at)) continue;
        ++read;
        if (at.device_frame_start != seq || at.source_content_ns != (int64_t)(seq * 7u) || at.generation != (uint32_t)seq ||
            at.playback_rate < (float)(seq & 1023u) || at.playback_rate > (float)(seq & 1023u)) {
            ++wrong;
        }
    }
    if (t != NULL) lnv_thread_join(t);
    printf("    %llu entries read while they were written\n", (unsigned long long)read);
    LNV_CHECK_EQ_U64(wrong, 0u);
    free(b);
}

static LnvResult am2_fail_reopen_(LnvAudioOutput *output, const char *new_device_id, LnvAudioSpec req_spec)
{
    LNV_UNUSED(new_device_id);
    LNV_UNUSED(req_spec);
    if (output != NULL && output->engine != NULL && output->engine->backend != NULL &&
        output->engine->backend->output_stop != NULL) {
        output->engine->backend->output_stop(output);
    }
    return LNV_ERR_DEVICE_LOST;
}

typedef struct Am2EvLog_ {
    uint32_t disconnected;
    uint32_t switched;
    uint64_t last_disc_val;
} Am2EvLog_;

static void am2_ev_cb_(LnvAudioOutput *output, const LnvAudioEvent *ev, void *user)
{
    Am2EvLog_ *log = (Am2EvLog_ *)user;
    LNV_UNUSED(output);
    if (ev->kind == LNV_AUDIO_EVENT_DEVICE_DISCONNECTED) {
        log->disconnected++;
        log->last_disc_val = ev->value;
    } else if (ev->kind == LNV_AUDIO_EVENT_DEVICE_SWITCHED) {
        log->switched++;
    }
}

/* Audit AM2: when a system default-device switch fails in output_reopen (after miniaudio tore down the old device),
 * audio_engine must pause streams, set output->disconnected = true, and emit DEVICE_DISCONNECTED; a later successful
 * switch must clear output->disconnected. */
static void test_default_switch_reopen_fail_disconnects(void)
{
    LnvContext *ctx = NULL;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioPosition pos;
    const LnvAudioBackendVtbl_ *orig_be = NULL;
    LnvAudioBackendVtbl_ fail_be;
    Am2EvLog_ evlog;

    memset(&evlog, 0, sizeof(evlog));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_audio_engine_create_null_for_test_(ctx, &eng) == LNV_OK);
    od.follow_default_device = true;
    od.on_event = am2_ev_cb_;
    od.user = &evlog;
    LNV_REQUIRE(lnv_audio_output_open(eng, &od, &out) == LNV_OK);

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    sd.ring_capacity_frames = 4096u;
    LNV_REQUIRE(lnv_audio_stream_create(out, &sd, &s) == LNV_OK);
    LNV_REQUIRE(lnv_audio_stream_play(out, s) == LNV_OK);

    orig_be = eng->backend;
    fail_be = *orig_be;
    fail_be.output_reopen = am2_fail_reopen_;
    eng->backend = &fail_be;

    lnv_atomic_store_u32(&out->backend_default_changed, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_audio_output_poll(out));
    LNV_CHECK(out->disconnected);
    LNV_CHECK_EQ_U64(evlog.disconnected, 1u);
    LNV_CHECK_EQ_U64(evlog.last_disc_val, (uint64_t)LNV_ERR_DEVICE_LOST);
    memset(&pos, 0, sizeof(pos));
    LNV_CHECK_OK(lnv_audio_stream_position(out, s, &pos));
    LNV_CHECK_EQ_INT(pos.state, LNV_AUDIO_STREAM_PAUSED);

    /* Later default switch succeeds: clears disconnected and emits DEVICE_SWITCHED. */
    eng->backend = orig_be;
    lnv_atomic_store_u32(&out->backend_default_changed, 1u, LNV_ORDER_RELEASE);
    LNV_CHECK_OK(lnv_audio_output_poll(out));
    LNV_CHECK(!out->disconnected);
    LNV_CHECK_EQ_U64(evlog.switched, 1u);

    lnv_audio_stream_destroy(out, s);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
}

LNV_TEST_SUITE(audio_concurrency) = {
    { "audio.concurrency.clock_history", test_clock_history_while_written },
    { "audio.concurrency.feeder_and_owner", test_feeder_owner_concurrency },
    { "audio.concurrency.tsan_null_device", test_tsan_null_device_real_callback },
    { "audio.concurrency.qa_reconfig_retry_tsan", test_qa_reconfig_retry_tsan },
    { "audio.concurrency.default_switch_reopen_fail_disconnects", test_default_switch_reopen_fail_disconnects },
};
LNV_TEST_SUITE_COUNT(audio_concurrency);
