/*
 * Reproducible ADR-0016 measurement harness for SpeexDSP 1.2.1 resampler.
 * SPDX-License-Identifier: MIT
 *
 * Measures:
 *   1. Passband frequency response & ripple (0 .. 0.95 * Nyquist) for 44.1->48k and 96->48k
 *   2. Stopband image / alias rejection (dBc) across Q6, Q8, Q9, Q10 (+ linear baseline)
 *   3. Zero-allocation probe during 1000 x 256-frame stereo process() calls via the real
 *      os_support.h OVERRIDE_SPEEX_* hook path with a 16-byte size-prefix header and
 *      thread-local allocator guard (matching ADR-0016 constraint #3)
 *   4. Per-block CPU time & init memory footprint
 *
 * See reports/2026-12-09-adr0016-speexdsp/README.md for tarball download, SHA-256 check,
 * and build instructions. SpeexDSP source is not vendored until ADR-0016 is accepted.
 */
#define _USE_MATH_DEFINES
#include <assert.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#define LNV_BENCH_TLS __declspec(thread)
#else
#include <time.h>
#define LNV_BENCH_TLS _Thread_local
#endif

/* ==== Allocator Hook (os_support.h OVERRIDE_SPEEX_* + 16-byte size prefix + TLS guard) ======= */

typedef struct BenchAllocStats {
    int probe_active;
    uint64_t init_allocs;
    uint64_t init_bytes;
    uint64_t live_bytes;
    uint64_t rt_allocs;
    uint64_t rt_reallocs;
    uint64_t rt_frees;
} BenchAllocStats;

typedef struct BenchAllocHdr {
    size_t total_size;
    size_t align;
} BenchAllocHdr;

static LNV_BENCH_TLS BenchAllocStats *g_tls_stats = NULL;

static void *lnv_spx_alloc(int size)
{
    BenchAllocStats *st = g_tls_stats;
    size_t payload = (size > 0) ? (size_t)size : 1u;
    size_t total = sizeof(BenchAllocHdr) + payload;
    BenchAllocHdr *hdr;
    if (st == NULL || st->probe_active) {
        if (st != NULL) st->rt_allocs++;
        return NULL;
    }
    hdr = (BenchAllocHdr *)calloc(1u, total);
    if (hdr == NULL) return NULL;
    hdr->total_size = total;
    hdr->align = 16u;
    st->init_allocs++;
    st->init_bytes += (uint64_t)payload;
    st->live_bytes += (uint64_t)total;
    return (void *)(hdr + 1);
}

static void *lnv_spx_realloc(void *ptr, int size)
{
    BenchAllocStats *st = g_tls_stats;
    BenchAllocHdr *old_hdr;
    BenchAllocHdr *new_hdr;
    size_t old_total;
    size_t payload;
    size_t new_total;
    if (st == NULL || st->probe_active) {
        if (st != NULL) st->rt_reallocs++;
        return NULL;
    }
    if (ptr == NULL) return lnv_spx_alloc(size);
    if (size <= 0) {
        old_hdr = ((BenchAllocHdr *)ptr) - 1;
        st->live_bytes -= (uint64_t)old_hdr->total_size;
        free(old_hdr);
        return NULL;
    }
    old_hdr = ((BenchAllocHdr *)ptr) - 1;
    old_total = old_hdr->total_size;
    payload = (size_t)size;
    new_total = sizeof(BenchAllocHdr) + payload;
    new_hdr = (BenchAllocHdr *)realloc(old_hdr, new_total);
    if (new_hdr == NULL) return NULL;
    new_hdr->total_size = new_total;
    new_hdr->align = 16u;
    st->init_allocs++;
    st->init_bytes += (uint64_t)payload;
    st->live_bytes = st->live_bytes - (uint64_t)old_total + (uint64_t)new_total;
    return (void *)(new_hdr + 1);
}

static void lnv_spx_free(void *ptr)
{
    BenchAllocStats *st = g_tls_stats;
    BenchAllocHdr *hdr;
    if (ptr == NULL) return;
    if (st == NULL || st->probe_active) {
        if (st != NULL) st->rt_frees++;
        return;
    }
    hdr = ((BenchAllocHdr *)ptr) - 1;
    st->live_bytes -= (uint64_t)hdr->total_size;
    free(hdr);
}

static void lnv_spx_fatal(const char *str, const char *file, int line)
{
    fprintf(stderr, "speex fatal (%s:%d): %s\n", file != NULL ? file : "?", line, str != NULL ? str : "");
}

static void lnv_spx_warning(const char *str) { (void)str; }
static void lnv_spx_warning_int(const char *str, int val) { (void)str; (void)val; }

/* Compile SpeexDSP resample.c via the real os_support.h path (OUTSIDE_SPEEX NOT defined).
 * Include <stdint.h> above so SpeexDSP 1.2.1 resample_neon.h builds unpatched on aarch64. */
#define FLOATING_POINT 1
#define EXPORT static
#define OVERRIDE_SPEEX_ALLOC 1
#define OVERRIDE_SPEEX_ALLOC_SCRATCH 1
#define OVERRIDE_SPEEX_REALLOC 1
#define OVERRIDE_SPEEX_FREE 1
#define OVERRIDE_SPEEX_FREE_SCRATCH 1
#define OVERRIDE_SPEEX_FATAL 1
#define OVERRIDE_SPEEX_WARNING 1
#define OVERRIDE_SPEEX_WARNING_INT 1

static inline void *speex_alloc(int size) { return lnv_spx_alloc(size); }
static inline void *speex_alloc_scratch(int size) { return lnv_spx_alloc(size); }
static inline void *speex_realloc(void *ptr, int size) { return lnv_spx_realloc(ptr, size); }
static inline void speex_free(void *ptr) { lnv_spx_free(ptr); }
static inline void speex_free_scratch(void *ptr) { lnv_spx_free(ptr); }
static inline void _speex_fatal(const char *str, const char *file, int line) { lnv_spx_fatal(str, file, line); }
static inline void speex_warning(const char *str) { lnv_spx_warning(str); }
static inline void speex_warning_int(const char *str, int val) { lnv_spx_warning_int(str, val); }

#include "resample.c"

/* ==== Timing & Hann-Windowed DFT ============================================================= */

static double now_sec(void)
{
#if defined(_WIN32)
    LARGE_INTEGER freq, cnt;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&cnt);
    return (double)cnt.QuadPart / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

static double dft_mag_at(const float *y, int start, int N, double fs, double f_hz)
{
    double re = 0.0, im = 0.0, wsum = 0.0;
    double w_step = 2.0 * M_PI * f_hz / fs;
    for (int n = 0; n < N; ++n) {
        double w = 0.5 * (1.0 - cos(2.0 * M_PI * (double)n / (double)(N - 1)));
        double s = (double)y[start + n] * w;
        double ph = w_step * (double)n;
        re += s * cos(ph);
        im -= s * sin(ph);
        wsum += w;
    }
    return 2.0 * sqrt(re * re + im * im) / wsum;
}

static int run_speex_mono(int in_rate, int out_rate, int quality, const float *in, uint32_t in_len, float *out,
                          uint32_t out_cap)
{
    BenchAllocStats stats;
    int err = 0;
    SpeexResamplerState *st;
    uint32_t in_pos = 0, out_pos = 0;

    memset(&stats, 0, sizeof(stats));
    g_tls_stats = &stats;
    st = speex_resampler_init(1u, (spx_uint32_t)in_rate, (spx_uint32_t)out_rate, quality, &err);
    g_tls_stats = NULL;
    if (st == NULL || err != 0) return -1;

    while (in_pos < in_len && out_pos < out_cap) {
        spx_uint32_t il = (in_len - in_pos > 1024u) ? 1024u : (in_len - in_pos);
        spx_uint32_t ol = out_cap - out_pos;
        speex_resampler_process_float(st, 0u, in + in_pos, &il, out + out_pos, &ol);
        in_pos += il;
        out_pos += ol;
        if (il == 0u && ol == 0u) break;
    }

    g_tls_stats = &stats;
    speex_resampler_destroy(st);
    g_tls_stats = NULL;
    assert(stats.live_bytes == 0u);
    return (int)out_pos;
}

static int run_linear_mono(int in_rate, int out_rate, const float *in, uint32_t in_len, float *out, uint32_t out_cap)
{
    double ratio = (double)in_rate / (double)out_rate;
    uint32_t out_pos = 0;
    for (; out_pos < out_cap; ++out_pos) {
        double src = (double)out_pos * ratio;
        uint32_t idx = (uint32_t)src;
        double frac;
        if (idx + 1u >= in_len) break;
        frac = src - (double)idx;
        out[out_pos] = (float)((1.0 - frac) * in[idx] + frac * in[idx + 1u]);
    }
    return (int)out_pos;
}

static void measure_passband_and_images(int in_rate, int out_rate, int quality, int is_linear)
{
    const uint32_t in_len = (uint32_t)in_rate; /* 1.0 s */
    const uint32_t out_cap = (uint32_t)out_rate + 1024u;
    float *in = (float *)malloc(in_len * sizeof(float));
    float *out = (float *)malloc(out_cap * sizeof(float));
    double nyq_min = 0.5 * (double)(in_rate < out_rate ? in_rate : out_rate);
    const double fracs[] = {0.02, 0.10, 0.25, 0.50, 0.70, 0.80, 0.85, 0.88, 0.90, 0.92, 0.94, 0.95};
    const int nfracs = (int)(sizeof(fracs) / sizeof(fracs[0]));
    double min_db_90 = 1e9, max_db_90 = -1e9;
    double worst_img_db = -200.0;
    double worst_img_f_in = 0.0, worst_img_f_out = 0.0;

    printf("  [%s Q=%d] %d -> %d Hz Passband:\n", is_linear ? "Linear" : "SpeexDSP", quality, in_rate, out_rate);
    for (int i = 0; i < nfracs; ++i) {
        double f = fracs[i] * nyq_min;
        int out_n, start, win;
        double mag, db;
        for (uint32_t n = 0; n < in_len; ++n) {
            in[n] = (float)sin(2.0 * M_PI * f * (double)n / (double)in_rate);
        }
        out_n = is_linear ? run_linear_mono(in_rate, out_rate, in, in_len, out, out_cap)
                          : run_speex_mono(in_rate, out_rate, quality, in, in_len, out, out_cap);
        start = out_n / 4;
        win = 8192;
        if (start + win > out_n) win = out_n - start;
        mag = dft_mag_at(out, start, win, (double)out_rate, f);
        db = 20.0 * log10(mag > 1e-12 ? mag : 1e-12);
        if (fracs[i] <= 0.9001) {
            if (db < min_db_90) min_db_90 = db;
            if (db > max_db_90) max_db_90 = db;
        }
        printf("    frac=%.2f (%.0f Hz): gain=%+.4f dB", fracs[i], f, db);
        if (out_rate > in_rate && ((double)in_rate - f) < 0.5 * (double)out_rate) {
            double f_img = (double)in_rate - f;
            double m_img = dft_mag_at(out, start, win, (double)out_rate, f_img);
            double img_db = 20.0 * log10(m_img > 1e-12 ? m_img : 1e-12);
            if (fracs[i] <= 0.9001 && img_db > worst_img_db) {
                worst_img_db = img_db;
                worst_img_f_in = f;
                worst_img_f_out = f_img;
            }
            printf(" | image@%.0f Hz = %.2f dB", f_img, img_db);
        }
        printf("\n");
    }
    printf("  => Passband [0..0.90*Nyq]: min=%+.4f dB, max=%+.4f dB, ripple=%.4f dB", min_db_90, max_db_90,
           max_db_90 - min_db_90);
    if (out_rate > in_rate) {
        printf(" | worst image (<=0.90*Nyq) = %.2f dB (in=%.0f Hz -> img=%.0f Hz)", worst_img_db, worst_img_f_in,
               worst_img_f_out);
    }
    printf("\n");

    if (in_rate > out_rate) {
        const double stop_freqs[] = {24500.0, 25000.0, 26000.0, 28000.0, 32000.0, 40000.0, 44000.0};
        const int nstop = (int)(sizeof(stop_freqs) / sizeof(stop_freqs[0]));
        double worst_alias_25k = -200.0;
        printf("  [%s Q=%d] %d -> %d Hz Stopband Alias Rejection:\n", is_linear ? "Linear" : "SpeexDSP", quality,
               in_rate, out_rate);
        for (int i = 0; i < nstop; ++i) {
            double f = stop_freqs[i];
            int out_n, start, win;
            double f_alias, m_alias, db_alias;
            for (uint32_t n = 0; n < in_len; ++n) {
                in[n] = (float)sin(2.0 * M_PI * f * (double)n / (double)in_rate);
            }
            out_n = is_linear ? run_linear_mono(in_rate, out_rate, in, in_len, out, out_cap)
                              : run_speex_mono(in_rate, out_rate, quality, in, in_len, out, out_cap);
            start = out_n / 4;
            win = 8192;
            f_alias = fabs((double)out_rate - f);
            m_alias = dft_mag_at(out, start, win, (double)out_rate, f_alias);
            db_alias = 20.0 * log10(m_alias > 1e-12 ? m_alias : 1e-12);
            if (f >= 25000.0 && db_alias > worst_alias_25k) worst_alias_25k = db_alias;
            printf("    stop_in=%.0f Hz -> alias@%.0f Hz: %.2f dB\n", f, f_alias, db_alias);
        }
        printf("  => Worst stopband alias (>=25 kHz): %.2f dB\n", worst_alias_25k);
    }

    free(in);
    free(out);
}

static void run_rt_probe_and_bench(int quality)
{
    const int in_rate = 44100, out_rate = 48000, ch = 2;
    const uint32_t block_frames = 256u;
    const int iters = 1000;
    float in_buf[256 * 2];
    float out_buf[512 * 2];
    BenchAllocStats stats;
    int err = 0;
    SpeexResamplerState *st;
    int in_lat, out_lat;
    double t0, t1, us_per_block, budget_pct;
    uint64_t total_out = 0;

    for (uint32_t i = 0; i < block_frames; ++i) {
        float s = (float)sin(2.0 * M_PI * 1000.0 * (double)i / (double)in_rate);
        in_buf[2 * i] = s;
        in_buf[2 * i + 1] = -s;
    }

    memset(&stats, 0, sizeof(stats));
    g_tls_stats = &stats;
    st = speex_resampler_init((spx_uint32_t)ch, (spx_uint32_t)in_rate, (spx_uint32_t)out_rate, quality, &err);
    g_tls_stats = NULL;
    assert(st != NULL && err == 0);
    in_lat = speex_resampler_get_input_latency(st);
    out_lat = speex_resampler_get_output_latency(st);

    /* Warmup 10 blocks */
    for (int k = 0; k < 10; ++k) {
        spx_uint32_t il = block_frames, ol = 512u;
        speex_resampler_process_interleaved_float(st, in_buf, &il, out_buf, &ol);
    }

    /* Real-time zero-allocation probe: TLS stats pointer is active with probe_active=1 (rejects & counts any alloc) */
    stats.probe_active = 1;
    g_tls_stats = &stats;
    t0 = now_sec();
    for (int k = 0; k < iters; ++k) {
        spx_uint32_t il = block_frames, ol = 512u;
        speex_resampler_process_interleaved_float(st, in_buf, &il, out_buf, &ol);
        total_out += ol;
    }
    t1 = now_sec();
    stats.probe_active = 0;
    g_tls_stats = NULL;

    us_per_block = (t1 - t0) * 1e6 / (double)iters;
    budget_pct = (us_per_block / (256.0 / 48000.0 * 1e6)) * 100.0;

    g_tls_stats = &stats;
    speex_resampler_destroy(st);
    g_tls_stats = NULL;
    assert(stats.live_bytes == 0u);

    printf("[RT Probe Q=%d, 44.1->48k stereo, 1000x256 frames] init_allocs=%llu init_bytes=%llu | "
           "RT allocs=%llu reallocs=%llu frees=%llu | live_after_destroy=%llu | "
           "latency(in=%d,out=%d) | %.2f us/block (%.2f%% of 5.33ms) | out_frames=%llu\n",
           quality, (unsigned long long)stats.init_allocs, (unsigned long long)stats.init_bytes,
           (unsigned long long)stats.rt_allocs, (unsigned long long)stats.rt_reallocs,
           (unsigned long long)stats.rt_frees, (unsigned long long)stats.live_bytes, in_lat, out_lat, us_per_block,
           budget_pct, (unsigned long long)total_out);
}

int main(void)
{
    int qs[] = {6, 8, 9, 10};
    printf("=== SpeexDSP 1.2.1 Resampler Real Measurement Harness (os_support.h OVERRIDE_SPEEX_* path) ===\n");
    measure_passband_and_images(44100, 48000, 0, 1);
    measure_passband_and_images(96000, 48000, 0, 1);

    for (int i = 0; i < 4; ++i) {
        measure_passband_and_images(44100, 48000, qs[i], 0);
        measure_passband_and_images(96000, 48000, qs[i], 0);
    }

    printf("\n=== Real-Time Zero-Allocation Probe & CPU Cost ===\n");
    for (int i = 0; i < 4; ++i) {
        run_rt_probe_and_bench(qs[i]);
    }
    return 0;
}
