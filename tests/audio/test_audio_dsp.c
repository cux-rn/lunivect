/*
 * Lunivect Audio DSP & Analysis test suites (T3-AUD-02, RFC-0012 §5.4–5.5, ADR-0014).
 * SPDX-License-Identifier: MIT
 *
 * Covers:
 * - audio.dsp.validation_and_modes: API contracts, BITPERFECT / LOW_LATENCY restrictions, limits, stale handles
 * - audio.dsp.eq_frequency_response: 5 biquad filter types (PEAK/LOW_SHELF/HIGH_SHELF/LOW_PASS/HIGH_PASS) + bypass
 * - audio.dsp.limiter_brickwall: lookahead brickwall peak <= ceiling_db (<= 0 dBFS) & latency reporting
 * - audio.dsp.stretch_tempo_pitch_and_clock: 0.5x/1.0x/2.0x tempo, +-12 st pitch, cheaper_mode hot-swap,
 *   and offline content clock error < 10 ms under 200 ms latency
 * - audio.dsp.hotswap_1000_tsan_and_oom_destroy: 1,000 live graph hot-swaps on real null-device callback
 *   thread (TSan clean) + permanent-OOM zero-allocation DSP destroy (ASan clean, zero leak)
 * - audio.analysis.fft_spectrum: Hann & Blackman-Harris exact peak bin, 0 dBFS sine calibration,
 *   IEC 61672-1 A-weighting, exponential smoothing, and BITPERFECT read-only FFT tap
 * - audio.analysis.waveform_pyramid: exact bit-for-bit min/max match against brute-force scan on all mip levels
 * - audio.analysis.bpm_detect: synthetic 90 / 120 / 140 BPM click tracks, phase accuracy, silence rejection
 */
#include "lnv_test.h"
#include "audio_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef LNV_TEST_PI_
#  define LNV_TEST_PI_ 3.14159265358979323846
#endif

/* ==== Tracking & Fault-Injecting Allocator =================================================== */

typedef struct TestDspAlloc_ {
    LnvAtomicU64 live_bytes;
    LnvAtomicU64 alloc_calls;
    LnvAtomicU32 fail_all;
} TestDspAlloc_;

static void *tdsp_alloc_(void *user, size_t size, size_t align)
{
    TestDspAlloc_ *st = (TestDspAlloc_ *)user;
    if (lnv_atomic_load_u32(&st->fail_all, LNV_ORDER_ACQUIRE) != 0u) return NULL;
    void *p = lnv_alloc(lnv_default_allocator(), size, align);
    if (p != NULL) {
        lnv_atomic_fetch_add_u64(&st->live_bytes, (uint64_t)size, LNV_ORDER_RELAXED);
        lnv_atomic_fetch_add_u64(&st->alloc_calls, 1u, LNV_ORDER_RELAXED);
    }
    return p;
}

static void *tdsp_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    TestDspAlloc_ *st = (TestDspAlloc_ *)user;
    if (lnv_atomic_load_u32(&st->fail_all, LNV_ORDER_ACQUIRE) != 0u) return NULL;
    void *p = lnv_realloc(lnv_default_allocator(), ptr, old_size, new_size, align);
    if (p != NULL) {
        lnv_atomic_fetch_sub_u64(&st->live_bytes, (uint64_t)old_size, LNV_ORDER_RELAXED);
        lnv_atomic_fetch_add_u64(&st->live_bytes, (uint64_t)new_size, LNV_ORDER_RELAXED);
        lnv_atomic_fetch_add_u64(&st->alloc_calls, 1u, LNV_ORDER_RELAXED);
    }
    return p;
}

static void tdsp_free_(void *user, void *ptr, size_t size, size_t align)
{
    TestDspAlloc_ *st = (TestDspAlloc_ *)user;
    if (ptr != NULL) {
        lnv_atomic_fetch_sub_u64(&st->live_bytes, (uint64_t)size, LNV_ORDER_RELAXED);
    }
    lnv_free(lnv_default_allocator(), ptr, size, align);
}

static LnvContext *tdsp_make_ctx_(TestDspAlloc_ *st, LnvAllocator *al)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    memset(st, 0, sizeof(*st));
    *al = lnv_allocator_init();
    al->alloc = tdsp_alloc_;
    al->realloc = tdsp_realloc_;
    al->free = tdsp_free_;
    al->user = st;
    cd.allocator = al;
    LNV_CHECK_EQ_INT(lnv_context_create(&cd, &ctx), LNV_OK);
    return ctx;
}

static void tdsp_gen_sine_f32_(float *buf, uint32_t frames, uint32_t ch, uint32_t sr,
                               double freq_hz, double amp, uint64_t start_frame)
{
    uint32_t f, c;
    for (f = 0u; f < frames; f++) {
        double t = (double)(start_frame + (uint64_t)f) / (double)sr;
        float v = (float)(amp * sin(2.0 * LNV_TEST_PI_ * freq_hz * t));
        for (c = 0u; c < ch; c++) {
            buf[(size_t)f * (size_t)ch + c] = v;
        }
    }
}

static double tdsp_rms_db_(const float *buf, uint32_t frames, uint32_t ch, uint32_t skip_frames)
{
    double sum = 0.0;
    uint32_t count = 0u;
    uint32_t f;
    for (f = skip_frames; f < frames; f++) {
        double v = (double)buf[(size_t)f * (size_t)ch];
        sum += v * v;
        count++;
    }
    if (count == 0u) return -120.0;
    {
        double rms = sqrt(sum / (double)count);
        return rms > 1e-9 ? (20.0 * log10(rms)) : -120.0;
    }
}

/* Measure dominant frequency of a mono channel using a simple DFT scan around expected range. */
static double tdsp_dominant_freq_hz_(const float *interleaved, uint32_t frames, uint32_t ch,
                                     uint32_t sr, double min_hz, double max_hz, double step_hz)
{
    double best_f = min_hz;
    double best_mag = -1.0;
    double f_hz;
    for (f_hz = min_hz; f_hz <= max_hz; f_hz += step_hz) {
        double re = 0.0;
        double im = 0.0;
        double w = 2.0 * LNV_TEST_PI_ * f_hz / (double)sr;
        uint32_t i;
        for (i = 0u; i < frames; i++) {
            double x = (double)interleaved[(size_t)i * (size_t)ch];
            re += x * cos(w * (double)i);
            im -= x * sin(w * (double)i);
        }
        {
            double mag = re * re + im * im;
            if (mag > best_mag) {
                best_mag = mag;
                best_f = f_hz;
            }
        }
    }
    return best_f;
}

/* ==== Suite: audio.dsp ======================================================================= */

static void test_dsp_validation_and_modes(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioBus master;
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp dsp = { 0u };
    LnvAudioDsp dsps[LNV_AUDIO_MAX_DSPS_PER_NODE];
    uint32_t i;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);

    /* 1. LOW_LATENCY: EQ and Limiter allowed; STRETCH forbidden (-> PRECONDITION). */
    od.mode = LNV_AUDIO_MODE_LOW_LATENCY;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    master = lnv_audio_output_master_bus(out);
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

    /* Invalid: neither stream nor bus; both stream and bus; bad kind; eq_band_count == 0. */
    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.eq_band_count = 3u;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_INVALID_ARGUMENT);
    dd.stream = s;
    dd.bus = master;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_INVALID_ARGUMENT);
    dd.bus.id = 0u;
    dd.eq_band_count = 0u;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_INVALID_ARGUMENT);
    dd.eq_band_count = 3u;
    dd.kind = 99u;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_INVALID_ARGUMENT);

    /* STRETCH rejected in LOW_LATENCY. */
    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_STRETCH;
    dd.stream = s;
#if defined(LNV_AUDIO_HAS_STRETCH)
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_PRECONDITION);
#else
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_UNSUPPORTED);
#endif

    /* Up to LNV_AUDIO_MAX_DSPS_PER_NODE allowed on one node; 9th -> LIMIT_EXCEEDED. */
    for (i = 0u; i < LNV_AUDIO_MAX_DSPS_PER_NODE; i++) {
        dd = lnv_audio_dsp_desc_default();
        dd.kind = (i % 2u == 0u) ? LNV_AUDIO_DSP_EQ : LNV_AUDIO_DSP_LIMITER;
        dd.bus = master;
        dd.eq_band_count = 2u;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsps[i]), LNV_OK);
    }
    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    dd.bus = master;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_ERR_LIMIT_EXCEEDED);

    /* Wrong-kind parameter setters return PRECONDITION; destroyed DSP returns STALE_HANDLE. */
    {
        LnvAudioLimiterParams lp = { -1.0f, 5.0f, 50.0f };
        LnvAudioEqBand eb = { LNV_AUDIO_EQ_PEAK, 1000.0f, 6.0f, 1.0f, true };
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(out, dsps[0], &lp), LNV_ERR_PRECONDITION);
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, dsps[1], &eb, 1u), LNV_ERR_PRECONDITION);
        /* Invalid EQ band parameters rejected. */
        eb.gain_db = 30.0f;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, dsps[0], &eb, 1u), LNV_ERR_INVALID_ARGUMENT);
        eb.gain_db = 0.0f;
        eb.q = 0.0f;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, dsps[0], &eb, 1u), LNV_ERR_INVALID_ARGUMENT);
        /* Invalid limiter ceiling > 0 dBFS rejected. */
        lp.ceiling_db = 1.0f;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(out, dsps[1], &lp), LNV_ERR_INVALID_ARGUMENT);
    }

    lnv_audio_dsp_destroy(out, dsps[0]);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_bypass(out, dsps[0], true), LNV_ERR_STALE_HANDLE);
    for (i = 1u; i < LNV_AUDIO_MAX_DSPS_PER_NODE; i++) {
        lnv_audio_dsp_destroy(out, dsps[i]);
    }

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static double tdsp_run_eq_sine_db_(LnvAudioOutput *out, LnvAudioStream s, double freq_hz)
{
    enum { TOTAL_FRAMES = 4096 };
    float in_buf[TOTAL_FRAMES * 2];
    float out_buf[TOTAL_FRAMES * 2];
    uint32_t written = 0u;

    /* Use race-free seek_reset (resets EQ filter states & flushes old frames BEFORE write_pcm). */
    LNV_CHECK_EQ_INT(lnv_audio_stream_seek_reset(out, s, 0), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    tdsp_gen_sine_f32_(in_buf, TOTAL_FRAMES, 2u, 48000u, freq_hz, 0.25, 0u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, TOTAL_FRAMES, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, TOTAL_FRAMES);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, TOTAL_FRAMES), LNV_OK);
    /* Skip first 1024 frames for filter settling. */
    return tdsp_rms_db_(out_buf, TOTAL_FRAMES, 2u, 1024u);
}

static void test_dsp_eq_frequency_response(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp eq = { 0u };
    LnvAudioEqBand band;
    double ref_1k, boost_1k, cut_1k, bypass_1k;
    double lpf_200, lpf_4k, hpf_200, hpf_4k;
    double ls_100, hs_8k;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.stream = s;
    dd.eq_band_count = 4u;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &eq), LNV_OK);

    /* Flat reference. */
    ref_1k = tdsp_run_eq_sine_db_(out, s, 1000.0);

    /* 1. PEAK +12 dB @ 1 kHz. */
    band.type = LNV_AUDIO_EQ_PEAK;
    band.frequency_hz = 1000.0f;
    band.gain_db = 12.0f;
    band.q = 1.414f;
    band.enabled = true;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, &band, 1u), LNV_OK);
    boost_1k = tdsp_run_eq_sine_db_(out, s, 1000.0);
    LNV_CHECK(fabs((boost_1k - ref_1k) - 12.0) < 0.8);

    /* 2. Bypass returns exact flat level. */
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_bypass(out, eq, true), LNV_OK);
    bypass_1k = tdsp_run_eq_sine_db_(out, s, 1000.0);
    LNV_CHECK(fabs(bypass_1k - ref_1k) < 0.1);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_bypass(out, eq, false), LNV_OK);

    /* 3. PEAK -12 dB @ 1 kHz. */
    band.gain_db = -12.0f;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, &band, 1u), LNV_OK);
    cut_1k = tdsp_run_eq_sine_db_(out, s, 1000.0);
    LNV_CHECK(fabs((cut_1k - ref_1k) - (-12.0)) < 0.8);

    /* 4. LOW_PASS @ 500 Hz passes 200 Hz and strongly attenuates 4 kHz (> 30 dB). */
    band.type = LNV_AUDIO_EQ_LOW_PASS;
    band.frequency_hz = 500.0f;
    band.gain_db = 0.0f;
    band.q = 0.7071f;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, &band, 1u), LNV_OK);
    lpf_200 = tdsp_run_eq_sine_db_(out, s, 200.0);
    lpf_4k = tdsp_run_eq_sine_db_(out, s, 4000.0);
    LNV_CHECK(fabs(lpf_200 - ref_1k) < 1.0);
    LNV_CHECK((lpf_200 - lpf_4k) > 30.0);

    /* 5. HIGH_PASS @ 2000 Hz passes 4 kHz and strongly attenuates 200 Hz (> 30 dB). */
    band.type = LNV_AUDIO_EQ_HIGH_PASS;
    band.frequency_hz = 2000.0f;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, &band, 1u), LNV_OK);
    hpf_200 = tdsp_run_eq_sine_db_(out, s, 200.0);
    hpf_4k = tdsp_run_eq_sine_db_(out, s, 4000.0);
    LNV_CHECK(fabs(hpf_4k - ref_1k) < 1.0);
    LNV_CHECK((hpf_4k - hpf_200) > 30.0);

    /* 6. LOW_SHELF +9 dB @ 250 Hz & HIGH_SHELF +9 dB @ 4000 Hz. */
    {
        LnvAudioEqBand shelves[2];
        shelves[0].type = LNV_AUDIO_EQ_LOW_SHELF;
        shelves[0].frequency_hz = 250.0f;
        shelves[0].gain_db = 9.0f;
        shelves[0].q = 0.7071f;
        shelves[0].enabled = true;
        shelves[1].type = LNV_AUDIO_EQ_HIGH_SHELF;
        shelves[1].frequency_hz = 4000.0f;
        shelves[1].gain_db = 9.0f;
        shelves[1].q = 0.7071f;
        shelves[1].enabled = true;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, shelves, 2u), LNV_OK);
        ls_100 = tdsp_run_eq_sine_db_(out, s, 100.0);
        hs_8k = tdsp_run_eq_sine_db_(out, s, 8000.0);
        LNV_CHECK((ls_100 - ref_1k) > 6.5);
        LNV_CHECK((hs_8k - ref_1k) > 6.5);
    }

    LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static void test_dsp_limiter_brickwall(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp eq = { 0u };
    LnvAudioDsp lim = { 0u };
    LnvAudioEqBand boost = { LNV_AUDIO_EQ_PEAK, 1000.0f, 18.0f, 1.0f, true };
    LnvAudioLimiterParams lp = { -0.3f, 5.0f, 40.0f };
    LnvAudioChainInfo ci;
    float in_buf[2048 * 2];
    float out_buf[2048 * 2];
    uint32_t written = 0u;
    uint32_t i;
    float max_abs = 0.0f;
    float ceiling_lin = (float)pow(10.0, -0.3 / 20.0);

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

    /* Master bus: EQ (+18 dB overload) -> Brickwall Limiter (-0.3 dBFS, 5 ms lookahead). */
    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.bus = lnv_audio_output_master_bus(out);
    dd.eq_band_count = 1u;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &eq), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, &boost, 1u), LNV_OK);

    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    dd.bus = lnv_audio_output_master_bus(out);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &lim), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(out, lim, &lp), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(ci.dsp_active);
    /* 5 ms lookahead at 48 kHz = 240 frames = 5,000,000 ns. */
    LNV_CHECK(ci.dsp_latency_ns >= 4500000 && ci.dsp_latency_ns <= 5500000);

    /* Feed hot 1 kHz sine (0.7 * +18 dB = ~5.5x full scale) plus sharp +4.0 impulse spike! */
    tdsp_gen_sine_f32_(in_buf, 2048u, 2u, 48000u, 1000.0, 0.7, 0u);
    in_buf[512u * 2u] = 4.0f;
    in_buf[512u * 2u + 1u] = -4.0f;

    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, 2048u, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, 2048u), LNV_OK);

    for (i = 0u; i < 2048u * 2u; i++) {
        float a = fabsf(out_buf[i]);
        if (a > max_abs) max_abs = a;
    }
    /* Strict brickwall ceiling: never exceeds -0.3 dBFS (and always <= 0 dBFS). */
    LNV_CHECK(max_abs > 0.5f);
    LNV_CHECK(max_abs <= ceiling_lin + 1e-5f);
    LNV_CHECK(max_abs <= 1.0f);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static void test_dsp_stretch_tempo_pitch_and_clock(void)
{
#if !defined(LNV_AUDIO_HAS_STRETCH)
    return;
#else
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp st_dsp = { 0u };
    LnvAudioStretchParams sp;
    LnvAudioChainInfo ci;
    float in_block[1024 * 2];
    float out_block[512 * 2];
    uint64_t src_cursor = 0u;
    uint32_t blk;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_CREATIVE;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    /* Simulate 200 ms hardware output latency for clock accuracy verification. */
    lnv_audio_offline_set_sim_latency_ns_(out, 200000000LL);

    sd.ring_capacity_frames = 32768u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

    dd.kind = LNV_AUDIO_DSP_STRETCH;
    dd.stream = s;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &st_dsp), LNV_OK);

    /* Duplicate STRETCH on same stream rejected. */
    {
        LnvAudioDsp dup = { 0u };
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dup), LNV_ERR_PRECONDITION);
    }

    /* Stretch latency reported in chain_info (> 0). */
    LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
    LNV_CHECK(ci.dsp_active);
    LNV_CHECK(ci.dsp_latency_ns > 0);

    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);

    /* 1. Test tempo = 0.5x, 1.0x, 2.0x with 200 ms simulated latency: verify clock error < 10 ms! */
    {
        const float tempos[3] = { 0.5f, 1.0f, 2.0f };
        int ti;
        double expected_src_frames = 0.0;

        for (ti = 0; ti < 3; ti++) {
            double start_played_frames = 0.0;
            uint32_t total_out = 0u;
            LnvAudioPosition pos;

            sp.tempo = tempos[ti];
            sp.pitch_semitones = 0.0f;
            sp.cheaper_mode = (ti == 1); /* also exercises runtime cheaper_mode instance hot-swap! */
            LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(out, st_dsp, &sp), LNV_OK);

            LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
            start_played_frames = (double)pos.frames_played;

            /* Render 48 blocks x 512 frames = 24,576 device frames (~512 ms per tempo segment). */
            for (blk = 0u; blk < 48u; blk++) {
                uint32_t w = 0u;
                while (lnv_audio_stream_writable_frames(out, s) >= 1024u) {
                    tdsp_gen_sine_f32_(in_block, 1024u, 2u, 48000u, 440.0, 0.5, src_cursor);
                    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_block, 1024u, &w), LNV_OK);
                    src_cursor += w;
                }
                LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_block, 512u), LNV_OK);
                LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
                total_out += 512u;
                expected_src_frames += 512.0 * (double)tempos[ti];
            }

            LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
            /* Verify source consumption tracks tempo accurately. */
            {
                double delta_src = (double)pos.frames_played - start_played_frames;
                double expected_delta = (double)total_out * (double)tempos[ti];
                LNV_CHECK(fabs(delta_src - expected_delta) < 16.0);
            }
            /* Verify latency-compensated content_ns vs true audible source time (< 10 ms!). */
            {
                LnvAudioChainInfo cur_ci;
                double rendered_src_ns;
                double dev_lat_src_ns;
                double dsp_lat_ns;
                double expected_audible_ns;
                double err_ms;

                LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &cur_ci), LNV_OK);
                rendered_src_ns = (expected_src_frames * 1e9) / 48000.0;
                /* 200 ms device latency is in device time -> corresponds to 200 ms * tempo of source time! */
                dev_lat_src_ns = 200000000.0 * (double)tempos[ti];
                dsp_lat_ns = (double)cur_ci.dsp_latency_ns;
                expected_audible_ns = rendered_src_ns - dev_lat_src_ns - dsp_lat_ns;
                if (expected_audible_ns < 0.0) expected_audible_ns = 0.0;
                err_ms = fabs((double)pos.content_ns - expected_audible_ns) / 1e6;
                LNV_CHECK(err_ms < 10.0);
                LNV_CHECK(fabsf(pos.playback_rate - tempos[ti]) < 0.02f);
            }
        }
    }

    /* 2. Pitch shift verification: +12 semitones doubles 440 Hz -> ~880 Hz; -12 halves -> ~220 Hz. */
    {
        float capture[4096 * 2];
        double f_up, f_down;

        sp.tempo = 1.0f;
        sp.pitch_semitones = 12.0f;
        sp.cheaper_mode = false;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(out, st_dsp, &sp), LNV_OK);

        /* Warm up stretch pipeline past its inherent latency (~100 ms). */
        for (blk = 0u; blk < 24u; blk++) {
            uint32_t w = 0u;
            if (lnv_audio_stream_writable_frames(out, s) >= 512u) {
                tdsp_gen_sine_f32_(in_block, 512u, 2u, 48000u, 440.0, 0.5, src_cursor);
                LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_block, 512u, &w), LNV_OK);
                src_cursor += w;
            }
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_block, 512u), LNV_OK);
        }
        for (blk = 0u; blk < 8u; blk++) {
            uint32_t w = 0u;
            tdsp_gen_sine_f32_(in_block, 512u, 2u, 48000u, 440.0, 0.5, src_cursor);
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_block, 512u, &w), LNV_OK);
            src_cursor += w;
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, capture + (size_t)blk * 512u * 2u, 512u), LNV_OK);
        }
        f_up = tdsp_dominant_freq_hz_(capture, 4096u, 2u, 48000u, 200.0, 1200.0, 10.0);
        LNV_CHECK(fabs(f_up - 880.0) <= 30.0);

        sp.pitch_semitones = -12.0f;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(out, st_dsp, &sp), LNV_OK);
        for (blk = 0u; blk < 24u; blk++) {
            uint32_t w = 0u;
            if (lnv_audio_stream_writable_frames(out, s) >= 512u) {
                tdsp_gen_sine_f32_(in_block, 512u, 2u, 48000u, 440.0, 0.5, src_cursor);
                LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_block, 512u, &w), LNV_OK);
                src_cursor += w;
            }
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_block, 512u), LNV_OK);
        }
        for (blk = 0u; blk < 8u; blk++) {
            uint32_t w = 0u;
            tdsp_gen_sine_f32_(in_block, 512u, 2u, 48000u, 440.0, 0.5, src_cursor);
            LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_block, 512u, &w), LNV_OK);
            src_cursor += w;
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, capture + (size_t)blk * 512u * 2u, 512u), LNV_OK);
        }
        f_down = tdsp_dominant_freq_hz_(capture, 4096u, 2u, 48000u, 100.0, 600.0, 10.0);
        LNV_CHECK(fabs(f_down - 220.0) <= 20.0);
    }

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
#endif
}

static void test_dsp_hotswap_1000_tsan_and_oom_destroy(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioBus master;
    LnvAudioDsp eq = { 0u };
    LnvAudioDsp lim = { 0u };
    uint32_t iter;
    uint64_t ctx_base_bytes = lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED);

    /* Part 1: 1,000 live graph hot-swaps under real background miniaudio null-device RT thread (TSan). */
    LNV_CHECK_EQ_INT(lnv_audio_engine_create_null_for_test_(ctx, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    master = lnv_audio_output_master_bus(out);
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);

    for (iter = 0u; iter < 1000u; iter++) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioEqBand eb = { LNV_AUDIO_EQ_PEAK, 500.0f + (float)(iter % 20u) * 100.0f, 3.0f, 1.2f, true };
        LnvAudioLimiterParams lp = { -0.5f, (iter % 2u == 0u) ? 2.0f : 5.0f, 40.0f };

        if (eq.id != 0u) {
            lnv_audio_dsp_destroy(out, eq);
            eq.id = 0u;
        }
        dd.kind = LNV_AUDIO_DSP_EQ;
        dd.bus = master;
        dd.eq_band_count = 2u;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &eq), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_eq_bands(out, eq, &eb, 1u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_bypass(out, eq, (iter % 3u) == 0u), LNV_OK);

        if ((iter % 10u) == 0u) {
            if (lim.id != 0u) {
                lnv_audio_dsp_destroy(out, lim);
                lim.id = 0u;
            }
            dd = lnv_audio_dsp_desc_default();
            dd.kind = LNV_AUDIO_DSP_LIMITER;
            dd.stream = s;
            LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &lim), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(out, lim, &lp), LNV_OK);
        }

        if ((iter % 8u) == 0u) {
            LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        }
    }

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), ctx_base_bytes);

    /* Part 2: Permanent-OOM DSP destroy path performs 0 heap allocations, 0 UAF, 0 leaks. */
    {
        LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
        LnvAudioDsp burst[8];
        float pcm[128 * 2];
        uint64_t allocs_before;
        uint64_t allocs_after;

        ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
        LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
        master = lnv_audio_output_master_bus(out);
        for (iter = 0u; iter < 8u; iter++) {
            LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
            dd.kind = (iter % 2u == 0u) ? LNV_AUDIO_DSP_EQ : LNV_AUDIO_DSP_LIMITER;
            dd.bus = master;
            dd.eq_band_count = 2u;
            LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &burst[iter]), LNV_OK);
        }

        /* Inject permanent total OOM before destroying all 8 DSPs! */
        lnv_atomic_store_u32(&ast.fail_all, 1u, LNV_ORDER_RELEASE);
        allocs_before = lnv_atomic_load_u64(&ast.alloc_calls, LNV_ORDER_RELAXED);

        for (iter = 0u; iter < 8u; iter++) {
            lnv_audio_dsp_destroy(out, burst[iter]);
            LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, pcm, 128u), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_audio_output_poll(out), LNV_OK);
        }

        allocs_after = lnv_atomic_load_u64(&ast.alloc_calls, LNV_ORDER_RELAXED);
        LNV_CHECK_EQ_INT(allocs_after, allocs_before);

        lnv_atomic_store_u32(&ast.fail_all, 0u, LNV_ORDER_RELEASE);
        lnv_audio_output_close(out);
        lnv_audio_engine_destroy(eng);
    }

    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* ==== Suite: audio.analysis ================================================================== */

static void test_analysis_fft_spectrum(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvAudioTap tap_hann = { 0u };
    LnvAudioTap tap_bh = { 0u };
    LnvAudioTap tap_aw = { 0u };
    enum { FFT_N = 2048, BINS = FFT_N / 2 + 1 };
    float in_buf[FFT_N * 2];
    float out_buf[FFT_N * 2];
    float spec_hann[BINS];
    float spec_bh[BINS];
    float spec_aw[BINS];
    uint32_t written = 0u;
    uint32_t out_bins = 0u;
    uint32_t peak_bin = 0u;
    uint32_t i;
    /* Choose exact bin-centered frequency: bin 43 @ 48 kHz / 2048 = 1007.8125 Hz. */
    const uint32_t target_bin = 43u;
    const double target_hz = ((double)target_bin * 48000.0) / (double)FFT_N;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_STANDARD;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);

    td.fft_size = FFT_N;
    td.window = LNV_AUDIO_WINDOW_HANN;
    td.a_weighting = false;
    td.smoothing = 0.0f;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap_hann), LNV_OK);

    td.window = LNV_AUDIO_WINDOW_BLACKMAN_HARRIS;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap_bh), LNV_OK);

    td.window = LNV_AUDIO_WINDOW_HANN;
    td.a_weighting = true;
    LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &td, &tap_aw), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    tdsp_gen_sine_f32_(in_buf, FFT_N, 2u, 48000u, target_hz, 1.0, 0u);
    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, FFT_N, &written), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, FFT_N), LNV_OK);

    /* 1. Hann window exact peak bin & ~0 dBFS calibration. */
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, tap_hann, spec_hann, BINS, &out_bins), LNV_OK);
    LNV_CHECK_EQ_INT(out_bins, BINS);
    peak_bin = 0u;
    for (i = 1u; i < BINS; i++) {
        if (spec_hann[i] > spec_hann[peak_bin]) peak_bin = i;
    }
    LNV_CHECK_EQ_INT(peak_bin, target_bin);
    LNV_CHECK(fabsf(spec_hann[target_bin] - 0.0f) < 0.5f);
    /* Sidelobe 10 bins away must be well below -50 dBFS. */
    LNV_CHECK(spec_hann[target_bin + 10u] < -50.0f);

    /* 2. Blackman-Harris exact peak bin & ultra-low sidelobes (< -80 dBFS 10 bins away). */
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, tap_bh, spec_bh, BINS, &out_bins), LNV_OK);
    peak_bin = 0u;
    for (i = 1u; i < BINS; i++) {
        if (spec_bh[i] > spec_bh[peak_bin]) peak_bin = i;
    }
    LNV_CHECK_EQ_INT(peak_bin, target_bin);
    LNV_CHECK(fabsf(spec_bh[target_bin] - 0.0f) < 0.5f);
    LNV_CHECK(spec_bh[target_bin + 10u] < -80.0f);

    /* 3. A-weighting at ~1 kHz is ~0 dB; at ~100 Hz (bin 4 = 93.75 Hz) is ~ -20 dB. */
    LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, tap_aw, spec_aw, BINS, &out_bins), LNV_OK);
    LNV_CHECK(fabsf(spec_aw[target_bin] - spec_hann[target_bin]) < 0.5f);

    /* Feed bin 4 (~93.75 Hz) and check A-weighting attenuation vs unweighted Hann. */
    {
        const uint32_t low_bin = 4u;
        const double low_hz = ((double)low_bin * 48000.0) / (double)FFT_N;
        tdsp_gen_sine_f32_(in_buf, FFT_N, 2u, 48000u, low_hz, 1.0, 0u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, FFT_N, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, FFT_N), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, tap_hann, spec_hann, BINS, &out_bins), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, tap_aw, spec_aw, BINS, &out_bins), LNV_OK);
        /* IEC 61672 A-weighting at 93.75 Hz is approx -20.1 dB. */
        LNV_CHECK((spec_hann[low_bin] - spec_aw[low_bin]) > 18.0f);
        LNV_CHECK((spec_hann[low_bin] - spec_aw[low_bin]) < 22.0f);
    }

    lnv_audio_output_close(out);

    /* 4. BITPERFECT master-bus FFT tap reads spectrum while leaving S16 output bit-exact! */
    {
        LnvAudioOutputDesc bpod = lnv_audio_output_desc_default();
        LnvAudioStreamDesc bpsd = lnv_audio_stream_desc_default();
        LnvAudioTapDesc bptd = lnv_audio_tap_desc_default();
        LnvAudioTap bptap = { 0u };
        int16_t s16_in[FFT_N * 2];
        int16_t s16_out[FFT_N * 2];
        LnvAudioChainInfo ci;

        bpod.mode = LNV_AUDIO_MODE_BITPERFECT;
        bpod.spec.format = LNV_AUDIO_FMT_S16;
        bpod.spec.sample_rate = 48000u;
        bpod.spec.channels = 2u;
        LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &bpod, &out), LNV_OK);
        bpsd.source_spec = bpod.spec;
        LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &bpsd, &s), LNV_OK);
        bptd.fft_size = FFT_N;
        LNV_CHECK_EQ_INT(lnv_audio_tap_create(out, &bptd, &bptap), LNV_OK);

        for (i = 0u; i < FFT_N; i++) {
            double t = (double)i / 48000.0;
            int16_t v = (int16_t)(28000.0 * sin(2.0 * LNV_TEST_PI_ * target_hz * t));
            s16_in[i * 2u] = v;
            s16_in[i * 2u + 1u] = v;
        }
        LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, s16_in, FFT_N, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, s16_out, FFT_N), LNV_OK);
        LNV_CHECK(memcmp(s16_in, s16_out, sizeof(s16_in)) == 0);

        LNV_CHECK_EQ_INT(lnv_audio_output_chain_info(out, &ci), LNV_OK);
        LNV_CHECK(ci.is_bitperfect);

        LNV_CHECK_EQ_INT(lnv_audio_tap_read_spectrum(out, bptap, spec_hann, BINS, &out_bins), LNV_OK);
        peak_bin = 0u;
        for (i = 1u; i < BINS; i++) {
            if (spec_hann[i] > spec_hann[peak_bin]) peak_bin = i;
        }
        LNV_CHECK_EQ_INT(peak_bin, target_bin);
        lnv_audio_output_close(out);
    }

    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* A push that runs out of memory takes none of its frames. Pushed again, every peak is in its own bucket. */
static void test_analysis_waveform_after_out_of_memory(void)
{
    enum { BUCKET = 64, BUCKETS = 1100 };
    LnvTrackingAllocator tracker;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAudioWaveformDesc wd = lnv_audio_waveform_desc_default();
    LnvAudioWaveformBuilder *wb = NULL;
    LnvAudioWaveform *wf = NULL;
    const LnvAudioPeak *peaks = NULL;
    float pcm[BUCKET * 3];
    uint32_t failures = 0u;
    uint32_t k, i;

    lnv_tracking_allocator_init(&tracker, lnv_default_allocator());
    cd.allocator = &tracker.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    wd.base_samples_per_bucket = BUCKET;
    LNV_REQUIRE(lnv_audio_waveform_builder_create(ctx, &wd, 1u, &wb) == LNV_OK);

    for (k = 0u; k < BUCKETS; k += 2u) { /* two buckets at a time, the peak of each says which one it is */
        LnvResult r;
        for (i = 0u; i < 2u * BUCKET; i++) pcm[i] = (float)(k + i / BUCKET + 1u) / 2048.0f;
        lnv_tracking_allocator_fail_after(&tracker, 0);
        r = lnv_audio_waveform_builder_push_f32(wb, pcm, 2u * BUCKET);
        lnv_tracking_allocator_fail_after(&tracker, -1);
        if (r != LNV_OK) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
            failures++;
            LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_push_f32(wb, pcm, 2u * BUCKET), LNV_OK);
        }
    }
    LNV_CHECK(failures > 1u);
    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_finish(wb, &wf), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_waveform_level_peaks(wf, 0u, &peaks), BUCKETS);
    for (k = 0u; k < lnv_audio_waveform_level_peaks(wf, 0u, &peaks); k++) {
        float want = (float)(k + 1u) / 2048.0f;
        if (peaks[k].min_sample != want || peaks[k].max_sample != want) {
            printf("  bucket %u\n", (unsigned)k);
            LNV_CHECK_NEAR(peaks[k].min_sample, want, 0.0f);
            LNV_CHECK_NEAR(peaks[k].max_sample, want, 0.0f);
            break;
        }
    }
    lnv_audio_waveform_destroy(wf);
    lnv_audio_waveform_builder_destroy(wb);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tracker);
}

static void test_analysis_waveform_pyramid(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioWaveformDesc wd = lnv_audio_waveform_desc_default();
    LnvAudioWaveformBuilder *wb = NULL;
    LnvAudioWaveform *wf = NULL;
    enum { TOTAL_FRAMES = 31337, BASE_BUCKET = 128 };
    float *pcm;
    uint32_t i;
    uint32_t pos = 0u;
    uint32_t lvl;
    uint32_t levels;

    /* Invalid descriptor rejection. */
    wd.base_samples_per_bucket = 100u; /* not power of 2 */
    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_create(ctx, &wd, 2u, &wb), LNV_ERR_INVALID_ARGUMENT);
    wd.base_samples_per_bucket = 32u;  /* < 64 */
    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_create(ctx, &wd, 2u, &wb), LNV_ERR_INVALID_ARGUMENT);

    /* Empty input -> 0 levels. */
    wd = lnv_audio_waveform_desc_default();
    wd.base_samples_per_bucket = BASE_BUCKET;
    wd.max_levels = 8u;
    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_create(ctx, &wd, 2u, &wb), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_finish(wb, &wf), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_waveform_level_count(wf), 0u);
    {
        const LnvAudioPeak *p = NULL;
        LNV_CHECK_EQ_INT(lnv_audio_waveform_level_peaks(wf, 0u, &p), 0u);
        LNV_CHECK(p == NULL);
    }
    lnv_audio_waveform_destroy(wf);
    lnv_audio_waveform_builder_destroy(wb);

    /* Full streaming test with uneven chunk sizes and exact brute-force verification on every level! */
    pcm = (float *)malloc((size_t)TOTAL_FRAMES * 2u * sizeof(float));
    LNV_CHECK(pcm != NULL);
    for (i = 0u; i < TOTAL_FRAMES; i++) {
        float l = 0.5f * sinf((float)i * 0.037f);
        float r = 0.4f * cosf((float)i * 0.071f);
        if (i == 777u) l = 0.99f;
        if (i == 15001u) r = -0.97f;
        if (i == TOTAL_FRAMES - 1u) l = 0.88f;
        pcm[i * 2u] = l;
        pcm[i * 2u + 1u] = r;
    }

    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_create(ctx, &wd, 2u, &wb), LNV_OK);
    /* Push in prime-sized uneven chunks (73, 199, 509, ...) to exercise partial-bucket carry. */
    {
        const uint32_t chunks[5] = { 73u, 199u, 509u, 1021u, 37u };
        uint32_t ci = 0u;
        while (pos < TOTAL_FRAMES) {
            uint32_t n = chunks[ci % 5u];
            if (pos + n > TOTAL_FRAMES) n = TOTAL_FRAMES - pos;
            LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_push_f32(wb, pcm + (size_t)pos * 2u, n), LNV_OK);
            pos += n;
            ci++;
        }
    }
    LNV_CHECK_EQ_INT(lnv_audio_waveform_builder_finish(wb, &wf), LNV_OK);

    levels = lnv_audio_waveform_level_count(wf);
    LNV_CHECK(levels == 8u);

    for (lvl = 0u; lvl < levels; lvl++) {
        const LnvAudioPeak *peaks = NULL;
        uint32_t count = lnv_audio_waveform_level_peaks(wf, lvl, &peaks);
        uint32_t stride = BASE_BUCKET << lvl;
        uint32_t expected_count = (TOTAL_FRAMES + stride - 1u) / stride;
        uint32_t b;

        LNV_CHECK(peaks != NULL);
        LNV_CHECK_EQ_INT(count, expected_count);

        for (b = 0u; b < count; b++) {
            uint32_t f0 = b * stride;
            uint32_t f1 = f0 + stride;
            float ref_min = pcm[f0 * 2u];
            float ref_max = pcm[f0 * 2u];
            uint32_t f;
            if (f1 > TOTAL_FRAMES) f1 = TOTAL_FRAMES;
            for (f = f0; f < f1; f++) {
                float a = pcm[f * 2u];
                float c = pcm[f * 2u + 1u];
                if (a < ref_min) ref_min = a;
                if (a > ref_max) ref_max = a;
                if (c < ref_min) ref_min = c;
                if (c > ref_max) ref_max = c;
            }
            LNV_CHECK(peaks[b].min_sample == ref_min);
            LNV_CHECK(peaks[b].max_sample == ref_max);
        }
    }

    free(pcm);
    lnv_audio_waveform_destroy(wf);
    lnv_audio_waveform_builder_destroy(wb);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

static void tdsp_gen_click_track_(float *buf, uint32_t frames, uint32_t sr, double bpm, double phase_sec)
{
    uint32_t f;
    double period = 60.0 / bpm;
    memset(buf, 0, (size_t)frames * 2u * sizeof(float));
    for (f = 0u; f < frames; f++) {
        double t = (double)f / (double)sr;
        if (t >= phase_sec) {
            double rel = fmod(t - phase_sec, period);
            if (rel < 0.015) {
                /* 15 ms damped percussive burst at 1 kHz. */
                double env = exp(-rel / 0.004);
                float v = (float)(0.85 * env * sin(2.0 * LNV_TEST_PI_ * 1000.0 * rel));
                buf[f * 2u] = v;
                buf[f * 2u + 1u] = v;
            }
        }
    }
}

static void test_analysis_bpm_detect(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    const uint32_t sr = 48000u;
    const uint32_t frames = sr * 8u; /* 8 seconds */
    float *pcm = (float *)malloc((size_t)frames * 2u * sizeof(float));
    LnvAudioBpmResult res;
    const double test_bpms[3] = { 90.0, 120.0, 140.0 };
    int i;

    LNV_CHECK(pcm != NULL);

    /* 1. Silence returns bpm == 0, confidence == 0. */
    memset(pcm, 0, (size_t)frames * 2u * sizeof(float));
    LNV_CHECK_EQ_INT(lnv_audio_bpm_detect(ctx, pcm, frames, sr, 2u, &res), LNV_OK);
    LNV_CHECK(res.bpm == 0.0f);
    LNV_CHECK(res.confidence == 0.0f);

    /* 2. Synthetic click tracks at 90, 120, 140 BPM with 0.12 s initial phase. */
    for (i = 0; i < 3; i++) {
        double phase_in = 0.12;
        tdsp_gen_click_track_(pcm, frames, sr, test_bpms[i], phase_in);
        LNV_CHECK_EQ_INT(lnv_audio_bpm_detect(ctx, pcm, frames, sr, 2u, &res), LNV_OK);
        LNV_CHECK(fabs((double)res.bpm - test_bpms[i]) < 1.5);
        LNV_CHECK(res.confidence > 0.5f);
        LNV_CHECK(fabs((double)res.phase_sec - phase_in) < 0.03);
    }

    free(pcm);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* [27#5] T5-QA-01: if the owner is preempted inside lnv_audio_limiter_set_params_ (odd cfg_seq) for longer
   than the RT reader's bounded retry loop, the RT thread must keep the last consistent config instead of
   falling back to built-in defaults (ceiling 0 dBFS, no lookahead) and breaking the brickwall ceiling. */
static void test_dsp_qa_limiter_torn_cfg_keeps_ceiling(void)
{
    TestDspAlloc_ ast;
    LnvAllocator al;
    LnvContext *ctx = tdsp_make_ctx_(&ast, &al);
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp lim = { 0u };
    LnvAudioLimiterParams lp = { -6.0f, 1.0f, 40.0f };
    LnvAudioLimiterState_ *ls;
    float in_buf[1024 * 2];
    float out_buf[1024 * 2];
    float ceiling_lin = (float)pow(10.0, -6.0 / 20.0);
    uint32_t written = 0u;
    uint32_t pass;
    uint32_t i;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    dd.bus = lnv_audio_output_master_bus(out);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &lim), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_dsp_set_limiter(out, lim, &lp), LNV_OK);
    ls = out->dsps[lnv_audio_handle_slot_(lim.id)].rt->limiter;
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);

    for (pass = 0u; pass < 2u; pass++) {
        float max_abs = 0.0f;
        if (pass == 1u) {
            /* Owner caught between its two sequence increments. */
            lnv_atomic_fetch_add_u64(&ls->cfg_seq, 1u, LNV_ORDER_RELEASE);
        }
        tdsp_gen_sine_f32_(in_buf, 1024u, 2u, 48000u, 1000.0, 0.9, (uint64_t)pass * 1024u);
        LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, in_buf, 1024u, &written), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, out_buf, 1024u), LNV_OK);
        for (i = 0u; i < 1024u * 2u; i++) {
            float a = fabsf(out_buf[i]);
            if (a > max_abs) max_abs = a;
        }
        LNV_CHECK(max_abs > 0.25f);
        LNV_CHECK(max_abs <= ceiling_lin + 1e-5f);
    }
    lnv_atomic_fetch_add_u64(&ls->cfg_seq, 1u, LNV_ORDER_RELEASE);

    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_INT(lnv_atomic_load_u64(&ast.live_bytes, LNV_ORDER_RELAXED), 0u);
}

/* ---- T5-OPUS-A regression tests ------------------------------------------------------------------- */

#define OA_TRACK 48000u /* 1 s */

typedef struct OaDspRun_ {
    double  energy;
    int64_t end_ns;
    uint32_t out_frames;
} OaDspRun_;

/* Play 1 s with a tone burst of 20 ms that starts at `burst_at`, pausing once on the way; `tempo` 0 = without
   Stretch, else with it. A limiter with 5 ms lookahead follows. */
static OaDspRun_ oa_play_burst_(float tempo, uint32_t burst_at)
{
    OaDspRun_ res;
    LnvContext *ctx = NULL;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream s = { 0u };
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioDsp dsp = { 0u };
    LnvAudioPosition pos;
    float *pcm = (float *)calloc(OA_TRACK * 2u, sizeof(float));
    float heard[256 * 2];
    int64_t last_ns = 0;
    uint32_t written = 0u, i, blk;

    memset(&res, 0, sizeof(res));
    LNV_CHECK(pcm != NULL);
    if (pcm == NULL) return res;
    for (i = 0u; i < 960u; i++) {
        pcm[(burst_at + i) * 2u] = pcm[(burst_at + i) * 2u + 1u] = (float)(0.5 * sin(2.0 * 3.14159265358979 * 1000.0 * i / 48000.0));
    }
    LNV_CHECK_EQ_INT(lnv_context_create(NULL, &ctx), LNV_OK);
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    LNV_CHECK_EQ_INT(lnv_audio_engine_create(ctx, &ed, &eng), LNV_OK);
    od.mode = LNV_AUDIO_MODE_CREATIVE;
    LNV_CHECK_EQ_INT(lnv_audio_output_open(eng, &od, &out), LNV_OK);
    sd.ring_capacity_frames = 65536u;
    LNV_CHECK_EQ_INT(lnv_audio_stream_create(out, &sd, &s), LNV_OK);
    dd.stream = s;
    if (tempo > 0.0f) {
        LnvAudioStretchParams sp;
        sp.tempo = tempo;
        sp.pitch_semitones = 0.0f;
        sp.cheaper_mode = false;
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_dsp_set_stretch(out, dsp, &sp), LNV_OK);
    }
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    LNV_CHECK_EQ_INT(lnv_audio_dsp_create(out, &dd, &dsp), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_audio_stream_write_pcm(out, s, pcm, OA_TRACK, &written), LNV_OK);
    LNV_CHECK_EQ_INT(written, OA_TRACK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_mark_eos(out, s), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
    for (blk = 0u; blk < 800u; blk++) {
        if (blk == 40u) LNV_CHECK_EQ_INT(lnv_audio_stream_pause(out, s), LNV_OK);
        if (blk == 60u) LNV_CHECK_EQ_INT(lnv_audio_stream_play(out, s), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_audio_output_render_offline(out, heard, 256u), LNV_OK);
        for (i = 0u; i < 256u; i++) res.energy += (double)heard[i * 2u] * (double)heard[i * 2u];
        LNV_CHECK_EQ_INT(lnv_audio_stream_position(out, s, &pos), LNV_OK);
        if (pos.content_ns < last_ns || pos.content_ns > last_ns + 30000000) {
            printf("  tempo %.2f, block %u: %.3f ms -> %.3f ms\n", (double)tempo, (unsigned)blk,
                   (double)last_ns / 1e6, (double)pos.content_ns / 1e6);
            LNV_CHECK(pos.content_ns >= last_ns && pos.content_ns <= last_ns + 30000000);
        }
        last_ns = pos.content_ns;
        if (pos.state != LNV_AUDIO_STREAM_ENDED) res.out_frames += 256u;
    }
    LNV_CHECK_EQ_INT(pos.state, LNV_AUDIO_STREAM_ENDED);
    LNV_CHECK_EQ_U64(pos.underrun_count, 0u);
    res.end_ns = pos.content_ns;
    free(pcm);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);
    return res;
}

/* Stretch holds 150 to 300 ms and a limiter 5 ms. At the end of a track they must give it out: what is played
   in the last 20 ms is as loud as the same sound in the middle, and the position ends at the track length. */
static void test_dsp_end_of_track_is_heard(void)
{
    static const float tempos[4] = { 0.0f, 1.0f, 1.5f, 0.75f };
    uint32_t i;
    for (i = 0u; i < 4u; i++) {
#if !defined(LNV_AUDIO_HAS_STRETCH)
        if (tempos[i] > 0.0f) continue;
#endif
        {
            OaDspRun_ mid = oa_play_burst_(tempos[i], 24000u);
            OaDspRun_ end = oa_play_burst_(tempos[i], OA_TRACK - 960u);
            LNV_CHECK(mid.energy > 10.0);
            LNV_CHECK_NEAR(end.energy / mid.energy, 1.0, 0.15);
            LNV_CHECK_NEAR(end.end_ns, 1000000000, 100000);
        }
    }
}

LNV_TEST_SUITE(audio_dsp) = {
    { "audio.dsp.validation_and_modes", test_dsp_validation_and_modes },
    { "audio.dsp.eq_frequency_response", test_dsp_eq_frequency_response },
    { "audio.dsp.limiter_brickwall", test_dsp_limiter_brickwall },
    { "audio.dsp.stretch_tempo_pitch_and_clock", test_dsp_stretch_tempo_pitch_and_clock },
    { "audio.dsp.hotswap_1000_tsan_and_oom_destroy", test_dsp_hotswap_1000_tsan_and_oom_destroy },
    { "audio.dsp.qa_limiter_torn_cfg_keeps_ceiling", test_dsp_qa_limiter_torn_cfg_keeps_ceiling },
    { "audio.dsp.end_of_track_is_heard", test_dsp_end_of_track_is_heard },
};
LNV_TEST_SUITE_COUNT(audio_dsp);

LNV_TEST_SUITE(audio_analysis) = {
    { "audio.analysis.fft_spectrum", test_analysis_fft_spectrum },
    { "audio.analysis.waveform_pyramid", test_analysis_waveform_pyramid },
    { "audio.analysis.waveform_after_out_of_memory", test_analysis_waveform_after_out_of_memory },
    { "audio.analysis.bpm_detect", test_analysis_bpm_detect },
};
LNV_TEST_SUITE_COUNT(audio_analysis);
