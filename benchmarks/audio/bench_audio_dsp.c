/*
 * Lunivect Audio DSP benchmark B-AUDIO-DSP (T3-VAL-01 / T3-BENCH-03):
 *   Measures offline real-time callback CPU share and verifies ZERO LnvAllocator allocations during
 *   steady-state rendering of: 10-band cascaded biquad EQ + lookahead brickwall limiter +
 *   Signalsmith Stretch (1.25x tempo, +2 semitones when enabled) + 2048-pt Hann FFT spectrum tap.
 *   Note: tracks LnvAllocator only (see audio.rt_probe for global operator new/delete coverage).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/audio.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct AudioBenchAlloc_ {
    const LnvAllocator *inner;
    uint64_t            alloc_calls;
    uint64_t            realloc_calls;
    uint64_t            free_calls;
} AudioBenchAlloc_;

static void *ab_alloc_(void *user, size_t size, size_t align)
{
    AudioBenchAlloc_ *a = (AudioBenchAlloc_ *)user;
    a->alloc_calls++;
    return a->inner->alloc(a->inner->user, size, align);
}

static void *ab_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    AudioBenchAlloc_ *a = (AudioBenchAlloc_ *)user;
    a->realloc_calls++;
    return a->inner->realloc(a->inner->user, ptr, old_size, new_size, align);
}

static void ab_free_(void *user, void *ptr, size_t size, size_t align)
{
    AudioBenchAlloc_ *a = (AudioBenchAlloc_ *)user;
    if (ptr != NULL) a->free_calls++;
    a->inner->free(a->inner->user, ptr, size, align);
}

int main(int argc, char **argv)
{
    uint32_t blocks = 200u;
    uint32_t warmup = 20u;
    uint32_t block_frames = 512u;
    uint32_t sample_rate = 48000u;
    const char *csv_path = NULL;
    FILE *csv = NULL;
    int i;

    AudioBenchAlloc_ astats;
    LnvAllocator al;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioOutput *out = NULL;
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioStream stream = {0u};
    LnvAudioDsp dsp_eq = {0u};
    LnvAudioDsp dsp_lim = {0u};
    LnvAudioDsp dsp_str = {0u};
    LnvAudioTap tap_fft = {0u};
    bool has_stretch = false;

    float *in_pcm = NULL;
    float *out_pcm = NULL;
    float fft_bins[1025];
    uint32_t b;
    double block_audio_us;
    double sum_cpu_pct = 0.0;
    double max_cpu_pct = 0.0;
    uint64_t total_rt_allocs = 0u;
    double phase = 0.0;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--blocks") == 0 && i + 1 < argc) blocks = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--warmup") == 0 && i + 1 < argc) warmup = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--block-frames") == 0 && i + 1 < argc) block_frames = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) sample_rate = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--csv") == 0 && i + 1 < argc) csv_path = argv[++i];
    }
    if (blocks < 1u) blocks = 1u;
    if (block_frames < 64u || block_frames > 4096u) block_frames = 512u;
    if (sample_rate < 8000u || sample_rate > 192000u) sample_rate = 48000u;

    memset(&astats, 0, sizeof(astats));
    astats.inner = lnv_default_allocator();
    al.alloc = ab_alloc_;
    al.realloc = ab_realloc_;
    al.free = ab_free_;
    al.user = &astats;
    cd.allocator = &al;

    if (lnv_context_create(&cd, &ctx) != LNV_OK) {
        fprintf(stderr, "bench-audio-dsp: lnv_context_create failed\n");
        return 1;
    }

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    if (lnv_audio_engine_create(ctx, &ed, &eng) != LNV_OK) {
        fprintf(stderr, "bench-audio-dsp: lnv_audio_engine_create failed\n");
        return 1;
    }

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = sample_rate;
    od.spec.channels = 2u;
    od.desired_period_frames = block_frames;
    if (lnv_audio_output_open(eng, &od, &out) != LNV_OK) {
        fprintf(stderr, "bench-audio-dsp: lnv_audio_output_open failed\n");
        return 1;
    }

    sd.source_spec.format = LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = sample_rate;
    sd.source_spec.channels = 2u;
    sd.ring_capacity_frames = block_frames * 16u;
    if (lnv_audio_stream_create(out, &sd, &stream) != LNV_OK) {
        fprintf(stderr, "bench-audio-dsp: lnv_audio_stream_create failed\n");
        return 1;
    }

    /* 1. 10-band cascaded biquad EQ on stream. */
    {
        static const float k_freqs[10] = { 32.f, 64.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 8000.f, 16000.f };
        static const float k_gains[10] = { 3.0f, 2.0f, 1.0f, -1.5f, 0.5f, 1.5f, 2.0f, 1.0f, 2.5f, 1.5f };
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioEqBand bands[10];
        uint32_t k;
        dd.kind = LNV_AUDIO_DSP_EQ;
        dd.stream = stream;
        dd.eq_band_count = 10u;
        if (lnv_audio_dsp_create(out, &dd, &dsp_eq) != LNV_OK) {
            fprintf(stderr, "bench-audio-dsp: EQ create failed\n");
            return 1;
        }
        for (k = 0u; k < 10u; ++k) {
            bands[k].type = (k == 0u) ? LNV_AUDIO_EQ_LOW_SHELF
                          : ((k == 9u) ? LNV_AUDIO_EQ_HIGH_SHELF : LNV_AUDIO_EQ_PEAK);
            bands[k].frequency_hz = k_freqs[k];
            bands[k].gain_db = k_gains[k];
            bands[k].q = 1.41f;
            bands[k].enabled = true;
        }
        if (lnv_audio_dsp_set_eq_bands(out, dsp_eq, bands, 10u) != LNV_OK) {
            fprintf(stderr, "bench-audio-dsp: set_eq_bands failed\n");
            return 1;
        }
    }

    /* 2. Signalsmith Stretch (1.25x tempo, +2 semitones) if compiled in. */
    {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvResult sr;
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        dd.stream = stream;
        sr = lnv_audio_dsp_create(out, &dd, &dsp_str);
        if (sr == LNV_OK) {
            LnvAudioStretchParams sp;
            sp.tempo = 1.25f;
            sp.pitch_semitones = 2.0f;
            sp.cheaper_mode = false;
            if (lnv_audio_dsp_set_stretch(out, dsp_str, &sp) != LNV_OK) {
                fprintf(stderr, "bench-audio-dsp: set_stretch failed\n");
                return 1;
            }
            has_stretch = true;
        } else if (sr != LNV_ERR_UNSUPPORTED) {
            fprintf(stderr, "bench-audio-dsp: stretch create failed (%d)\n", (int)sr);
            return 1;
        }
    }

    /* 3. Master-bus lookahead brickwall limiter. */
    {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        LnvAudioLimiterParams lp;
        dd.kind = LNV_AUDIO_DSP_LIMITER;
        dd.bus = lnv_audio_output_master_bus(out);
        if (lnv_audio_dsp_create(out, &dd, &dsp_lim) != LNV_OK) {
            fprintf(stderr, "bench-audio-dsp: limiter create failed\n");
            return 1;
        }
        lp.ceiling_db = -0.3f;
        lp.lookahead_ms = 5.0f;
        lp.release_ms = 50.0f;
        if (lnv_audio_dsp_set_limiter(out, dsp_lim, &lp) != LNV_OK) {
            fprintf(stderr, "bench-audio-dsp: set_limiter failed\n");
            return 1;
        }
    }

    /* 4. Master-bus 2048-pt Hann FFT spectrum tap. */
    {
        LnvAudioTapDesc td = lnv_audio_tap_desc_default();
        td.fft_size = 2048u;
        td.window = LNV_AUDIO_WINDOW_HANN;
        td.a_weighting = true;
        td.smoothing = 0.7f;
        if (lnv_audio_tap_create(out, &td, &tap_fft) != LNV_OK) {
            fprintf(stderr, "bench-audio-dsp: tap create failed\n");
            return 1;
        }
    }

    if (lnv_audio_stream_play(out, stream) != LNV_OK) {
        fprintf(stderr, "bench-audio-dsp: stream_play failed\n");
        return 1;
    }

    in_pcm = (float *)malloc((size_t)block_frames * 4u * sizeof(float));
    out_pcm = (float *)malloc((size_t)block_frames * 2u * sizeof(float));
    if (in_pcm == NULL || out_pcm == NULL) {
        fprintf(stderr, "bench-audio-dsp: buffer alloc failed\n");
        return 1;
    }

    if (csv_path != NULL) {
        csv = fopen(csv_path, "wb");
        if (csv == NULL) {
            fprintf(stderr, "bench-audio-dsp: cannot open csv '%s'\n", csv_path);
            return 1;
        }
        fprintf(csv, "block,block_us,cpu_pct,fft_us,rt_allocs\n");
    }

    block_audio_us = ((double)block_frames / (double)sample_rate) * 1e6;

    for (b = 0u; b < warmup + blocks; ++b) {
        /* Top up SPSC ring (1.25x tempo consumes ~1.25x input frames per output block). */
        uint32_t avail = lnv_audio_stream_writable_frames(out, stream);
        uint32_t want = (avail > block_frames * 2u) ? (block_frames * 2u) : avail;
        uint32_t f;
        for (f = 0u; f < want; ++f) {
            float s = 0.35f * sinf((float)(phase * 440.0)) + 0.25f * sinf((float)(phase * 1320.0));
            in_pcm[f * 2u] = s;
            in_pcm[f * 2u + 1u] = s;
            phase += 6.283185307179586 / (double)sample_rate;
        }
        if (want > 0u) {
            if (lnv_audio_stream_write_pcm(out, stream, in_pcm, want, NULL) != LNV_OK) {
                fprintf(stderr, "bench-audio-dsp: write_pcm failed\n");
                return 1;
            }
        }

        {
            uint64_t a0 = astats.alloc_calls + astats.realloc_calls;
            int64_t t0 = lnv_time_now_ns();
            LnvResult rr = lnv_audio_output_render_offline(out, out_pcm, block_frames);
            int64_t t1 = lnv_time_now_ns();
            uint64_t a1 = astats.alloc_calls + astats.realloc_calls;
            uint64_t rt_a = a1 - a0;
            double block_us = (double)(t1 - t0) / 1e3;
            double cpu_pct = (block_us / block_audio_us) * 100.0;
            uint32_t written = 0u;
            int64_t f0 = lnv_time_now_ns();
            (void)lnv_audio_tap_read_spectrum(out, tap_fft, fft_bins, 1025u, &written);
            int64_t f1 = lnv_time_now_ns();
            double fft_us = (double)(f1 - f0) / 1e3;
            if (rr != LNV_OK) {
                fprintf(stderr, "bench-audio-dsp: render_offline failed (%d)\n", (int)rr);
                return 1;
            }
            (void)lnv_audio_output_poll(out);

            if (b >= warmup) {
                sum_cpu_pct += cpu_pct;
                if (cpu_pct > max_cpu_pct) max_cpu_pct = cpu_pct;
                total_rt_allocs += rt_a;
                if (csv != NULL) {
                    fprintf(csv, "%u,%.3f,%.4f,%.3f,%llu\n",
                            (unsigned)(b - warmup), block_us, cpu_pct, fft_us,
                            (unsigned long long)rt_a);
                }
            }
        }
    }

    printf("B-AUDIO-DSP (10-band EQ + limiter + %s + 2048-FFT, %u frames @ %u Hz): mean_cpu=%.2f%% max_cpu=%.2f%% rt_allocs=%llu (n=%u)\n",
           has_stretch ? "stretch 1.25x/+2st" : "no-stretch",
           (unsigned)block_frames, (unsigned)sample_rate,
           sum_cpu_pct / (double)blocks, max_cpu_pct,
           (unsigned long long)total_rt_allocs, (unsigned)blocks);

    if (csv != NULL) fclose(csv);
    free(out_pcm);
    free(in_pcm);
    lnv_audio_output_close(out);
    lnv_audio_engine_destroy(eng);
    lnv_context_destroy(ctx);

    if (total_rt_allocs != 0u) {
        fprintf(stderr, "bench-audio-dsp: FAIL: %llu LnvAllocator allocations detected in RT render callback!\n",
                (unsigned long long)total_rt_allocs);
        return 1;
    }
    return 0;
}
