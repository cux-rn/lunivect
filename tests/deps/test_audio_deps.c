/* Link and run check for the vendored Audio third-party stack (T3-DEP-01):
 * miniaudio 0.11.26 (MA_NO_DECODING), SpeexDSP 1.2.1 (os_support.h OVERRIDE_SPEEX_*),
 * KISS FFT 131.2.0 (custom allocator hooks), and Signalsmith Stretch 1.4.0 + linear 0.6.4.
 * SPDX-License-Identifier: MIT */
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 1. miniaudio 0.11.26 (device layer only, ADR-0013) ------------------------------------ */
#define MA_API static
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_IMPLEMENTATION
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <miniaudio.h>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

_Static_assert(MA_VERSION_MAJOR == 0 && MA_VERSION_MINOR == 11 && MA_VERSION_REVISION == 26,
               "expected miniaudio 0.11.26");

/* ---- 2. SpeexDSP 1.2.1 (os_support.h OVERRIDE_SPEEX_* hooks, NO OUTSIDE_SPEEX, ADR-0016) --- */
typedef struct SpxAllocHeader_ {
    size_t size;
    size_t magic;
} SpxAllocHeader_;

static size_t g_spx_allocs = 0;
static size_t g_spx_reallocs = 0;
static size_t g_spx_frees = 0;
static size_t g_spx_live_bytes = 0;
static int g_spx_in_rt = 0;

static void *spx_alloc_hook_(int size)
{
    size_t n = size > 0 ? (size_t)size : 1u;
    SpxAllocHeader_ *hdr;
    if (g_spx_in_rt) return NULL;
    hdr = (SpxAllocHeader_ *)calloc(1u, sizeof(SpxAllocHeader_) + n);
    if (!hdr) return NULL;
    hdr->size = n;
    hdr->magic = 0x53505831u;
    g_spx_allocs++;
    g_spx_live_bytes += n;
    return (void *)(hdr + 1);
}

static void *spx_realloc_hook_(void *ptr, int size)
{
    SpxAllocHeader_ *old_hdr;
    SpxAllocHeader_ *new_hdr;
    size_t n = size > 0 ? (size_t)size : 1u;
    size_t old_n;
    if (g_spx_in_rt) return NULL;
    if (!ptr) return spx_alloc_hook_(size);
    old_hdr = ((SpxAllocHeader_ *)ptr) - 1;
    old_n = old_hdr->size;
    new_hdr = (SpxAllocHeader_ *)realloc(old_hdr, sizeof(SpxAllocHeader_) + n);
    if (!new_hdr) return NULL;
    new_hdr->size = n;
    new_hdr->magic = 0x53505831u;
    g_spx_reallocs++;
    g_spx_live_bytes = g_spx_live_bytes - old_n + n;
    return (void *)(new_hdr + 1);
}

static void spx_free_hook_(void *ptr)
{
    SpxAllocHeader_ *hdr;
    if (!ptr) return;
    hdr = ((SpxAllocHeader_ *)ptr) - 1;
    g_spx_frees++;
    g_spx_live_bytes -= hdr->size;
    free(hdr);
}

#define OVERRIDE_SPEEX_ALLOC
#define OVERRIDE_SPEEX_ALLOC_SCRATCH
#define OVERRIDE_SPEEX_REALLOC
#define OVERRIDE_SPEEX_FREE
#define OVERRIDE_SPEEX_FREE_SCRATCH
#define OVERRIDE_SPEEX_FATAL
#define OVERRIDE_SPEEX_WARNING
#define OVERRIDE_SPEEX_WARNING_INT
#define speex_alloc(size) spx_alloc_hook_(size)
#define speex_alloc_scratch(size) spx_alloc_hook_(size)
#define speex_realloc(ptr, size) spx_realloc_hook_((ptr), (size))
#define speex_free(ptr) spx_free_hook_(ptr)
#define speex_free_scratch(ptr) spx_free_hook_(ptr)
#define _speex_fatal(str, file, line) ((void)(str), (void)(file), (void)(line))
#define speex_warning(str) ((void)(str))
#define speex_warning_int(str, val) ((void)(str), (void)(val))

#define FLOATING_POINT
/* Prefix SpeexDSP symbols and mark definitions hidden so upstream speex_resampler.h
   (which declares non-static prototypes) matches resample.c under GCC/Clang/MSVC without
   defining OUTSIDE_SPEEX (which would bypass OVERRIDE_SPEEX_* allocator hooks). */
#define speex_resampler_init lnv_spx_depstest_init
#define speex_resampler_init_frac lnv_spx_depstest_init_frac
#define speex_resampler_destroy lnv_spx_depstest_destroy
#define speex_resampler_process_float lnv_spx_depstest_process_float
#define speex_resampler_process_int lnv_spx_depstest_process_int
#define speex_resampler_process_interleaved_float lnv_spx_depstest_process_interleaved_float
#define speex_resampler_process_interleaved_int lnv_spx_depstest_process_interleaved_int
#define speex_resampler_set_rate lnv_spx_depstest_set_rate
#define speex_resampler_get_rate lnv_spx_depstest_get_rate
#define speex_resampler_set_rate_frac lnv_spx_depstest_set_rate_frac
#define speex_resampler_get_ratio lnv_spx_depstest_get_ratio
#define speex_resampler_set_quality lnv_spx_depstest_set_quality
#define speex_resampler_get_quality lnv_spx_depstest_get_quality
#define speex_resampler_set_input_stride lnv_spx_depstest_set_input_stride
#define speex_resampler_get_input_stride lnv_spx_depstest_get_input_stride
#define speex_resampler_set_output_stride lnv_spx_depstest_set_output_stride
#define speex_resampler_get_output_stride lnv_spx_depstest_get_output_stride
#define speex_resampler_get_input_latency lnv_spx_depstest_get_input_latency
#define speex_resampler_get_output_latency lnv_spx_depstest_get_output_latency
#define speex_resampler_skip_zeros lnv_spx_depstest_skip_zeros
#define speex_resampler_reset_mem lnv_spx_depstest_reset_mem
#define speex_resampler_strerror lnv_spx_depstest_strerror
#if defined(__GNUC__) || defined(__clang__)
#  define EXPORT __attribute__((visibility("hidden")))
#else
#  define EXPORT
#endif
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wundef"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <resample.c>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

/* ---- 3. KISS FFT 131.2.0 (custom allocator hooks, ADR-0014) -------------------------------- */
static size_t g_fft_allocs = 0;
static size_t g_fft_frees = 0;

static void *fft_malloc_hook_(size_t n)
{
    g_fft_allocs++;
    return malloc(n);
}

static void fft_free_hook_(void *p)
{
    if (!p) return;
    g_fft_frees++;
    free(p);
}

#define KISS_FFT_MALLOC(nbytes) fft_malloc_hook_(nbytes)
#define KISS_FFT_FREE(ptr) fft_free_hook_(ptr)
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wcast-qual"
#  pragma GCC diagnostic ignored "-Wpedantic"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wundef"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <kiss_fft.c>
#include <kiss_fftr.c>
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

#if defined(LNV_DEPS_HAS_STRETCH)
extern int lnv_test_stretch_smoke(void);
#endif

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            printf("deps.audio: FAILED: %s (line %d)\n", #cond, __LINE__);        \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static void null_data_cb_(ma_device *dev, void *out, const void *in, ma_uint32 frame_count)
{
    (void)dev;
    (void)in;
    if (out != NULL && frame_count > 0) {
        memset(out, 0, (size_t)frame_count * 2u * sizeof(float));
    }
}

static void test_miniaudio(void)
{
    ma_context ctx;
    ma_backend backends[1] = { ma_backend_null };
    ma_device_config dcfg;
    ma_device dev;

    printf("deps.audio: miniaudio %s\n", ma_version_string());
    CHECK(strcmp(ma_version_string(), "0.11.26") == 0);
    CHECK(ma_context_init(backends, 1u, NULL, &ctx) == MA_SUCCESS);

    dcfg = ma_device_config_init(ma_device_type_playback);
    dcfg.playback.format = ma_format_f32;
    dcfg.playback.channels = 2u;
    dcfg.sampleRate = 48000u;
    dcfg.dataCallback = null_data_cb_;
    CHECK(ma_device_init(&ctx, &dcfg, &dev) == MA_SUCCESS);
    ma_device_uninit(&dev);
    ma_context_uninit(&ctx);
}

static void test_speexdsp(void)
{
    int err = 0;
    SpeexResamplerState *st;
    float in_buf[256 * 2];
    float out_buf[320 * 2];
    size_t allocs_before, reallocs_before, frees_before;
    double energy = 0.0;

    st = speex_resampler_init(2u, 44100u, 48000u, 8, &err);
    CHECK(st != NULL && err == RESAMPLER_ERR_SUCCESS);
    if (!st) return;

    CHECK(speex_resampler_get_input_latency(st) == 80);
    CHECK(g_spx_allocs > 0 && g_spx_live_bytes > 0);

    for (unsigned i = 0; i < 256u; ++i) {
        float v = (float)sin(2.0 * 3.14159265358979323846 * 1000.0 * (double)i / 44100.0);
        in_buf[i * 2u] = v;
        in_buf[i * 2u + 1u] = v;
    }

    allocs_before = g_spx_allocs;
    reallocs_before = g_spx_reallocs;
    frees_before = g_spx_frees;
    g_spx_in_rt = 1;
    for (int blk = 0; blk < 16; ++blk) {
        spx_uint32_t in_len = 256u;
        spx_uint32_t out_len = 320u;
        int rc = speex_resampler_process_interleaved_float(st, in_buf, &in_len, out_buf, &out_len);
        CHECK(rc == RESAMPLER_ERR_SUCCESS && out_len > 0u);
        for (spx_uint32_t i = 0; i < out_len * 2u; ++i) {
            CHECK(isfinite(out_buf[i]));
            energy += (double)out_buf[i] * (double)out_buf[i];
        }
    }
    g_spx_in_rt = 0;

    CHECK(g_spx_allocs == allocs_before);
    CHECK(g_spx_reallocs == reallocs_before);
    CHECK(g_spx_frees == frees_before);
    CHECK(energy > 100.0);

    speex_resampler_destroy(st);
    CHECK(g_spx_live_bytes == 0u);
    printf("deps.audio: SpeexDSP 1.2.1 Q8 ok (init_allocs=%zu, rt_allocs=0, live=0)\n", allocs_before);
}

static void test_kissfft(void)
{
    enum { N = 2048 };
    float in[N];
    kiss_fft_cpx out[N / 2 + 1];
    kiss_fftr_cfg cfg;
    size_t allocs_before, frees_before;
    int peak_bin = -1;
    float peak_mag = 0.0f;

    cfg = kiss_fftr_alloc(N, 0, NULL, NULL);
    CHECK(cfg != NULL);
    if (!cfg) return;
    CHECK(g_fft_allocs > 0u);

    for (int i = 0; i < N; ++i) {
        in[i] = (float)cos(2.0 * 3.14159265358979323846 * 64.0 * (double)i / (double)N);
    }

    allocs_before = g_fft_allocs;
    frees_before = g_fft_frees;
    kiss_fftr(cfg, in, out);
    CHECK(g_fft_allocs == allocs_before && g_fft_frees == frees_before);

    for (int b = 0; b <= N / 2; ++b) {
        float mag = (float)sqrt((double)out[b].r * (double)out[b].r + (double)out[b].i * (double)out[b].i);
        if (mag > peak_mag) {
            peak_mag = mag;
            peak_bin = b;
        }
    }
    CHECK(peak_bin == 64 && peak_mag > 1000.0f);

    kiss_fftr_free(cfg);
    CHECK(g_fft_allocs == g_fft_frees);
    printf("deps.audio: KISS FFT 131.2.0 ok (peak_bin=%d, mag=%.1f)\n", peak_bin, (double)peak_mag);
}

int main(void)
{
    test_miniaudio();
    test_speexdsp();
    test_kissfft();
#if defined(LNV_DEPS_HAS_STRETCH)
    CHECK(lnv_test_stretch_smoke() == 0);
#endif
    return failures == 0 ? 0 : 1;
}
