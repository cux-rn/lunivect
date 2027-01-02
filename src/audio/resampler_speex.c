/*
 * Lunivect Audio - SpeexDSP 1.2.1 resampler wrapper (ADR-0016).
 * SPDX-License-Identifier: MIT
 *
 * Compiles upstream resample.c in one internal TU with:
 * - hidden-visibility prefixed symbols (no OUTSIDE_SPEEX, so OVERRIDE_SPEEX_* stays active);
 * - 16-byte aligned size-prefix allocator hooks routed to owner-thread TLS LnvAllocator;
 * - Debug assertion guaranteeing zero SpeexDSP allocations on the real-time audio thread.
 */
#include "audio_internal.h"

#include <stdint.h>
#include <stdlib.h>

/* ==== Thread-local RT guard & owner allocator for SpeexDSP hooks ============================= */

#if defined(_MSC_VER)
#  define LNV_AUDIO_TLS_ __declspec(thread)
#elif defined(__cplusplus)
#  define LNV_AUDIO_TLS_ thread_local
#else
#  define LNV_AUDIO_TLS_ _Thread_local
#endif

static LNV_AUDIO_TLS_ uint32_t g_lnv_audio_rt_depth_ = 0u;
static LNV_AUDIO_TLS_ const LnvAllocator *g_lnv_spx_tls_alloc_ = NULL;

void lnv_audio_rt_thread_enter_(void)
{
    g_lnv_audio_rt_depth_++;
}

void lnv_audio_rt_thread_leave_(void)
{
    LNV_ASSERT(g_lnv_audio_rt_depth_ > 0u);
    if (g_lnv_audio_rt_depth_ > 0u) g_lnv_audio_rt_depth_--;
}

bool lnv_audio_in_rt_thread_(void)
{
    return g_lnv_audio_rt_depth_ > 0u;
}

typedef struct LnvSpxAllocHdr_ {
    size_t payload_size;
    size_t reserved_pad; /* keeps payload 16-byte aligned for SSE/NEON loads */
} LnvSpxAllocHdr_;

LNV_STATIC_ASSERT(sizeof(LnvSpxAllocHdr_) == 16u, "SpeexDSP header must preserve 16-byte alignment");

static void *lnv_spx_alloc_hook_(int size)
{
    const LnvAllocator *alloc = g_lnv_spx_tls_alloc_;
    size_t payload;
    size_t total;
    LnvSpxAllocHdr_ *hdr;

    LNV_ASSERT(!lnv_audio_in_rt_thread_() && "SpeexDSP allocated on real-time audio thread");
    if (lnv_audio_in_rt_thread_() || alloc == NULL || size <= 0) {
        return NULL;
    }
    payload = (size_t)size;
    if (lnv_add_overflow_size(sizeof(LnvSpxAllocHdr_), payload, &total)) {
        return NULL;
    }
    hdr = (LnvSpxAllocHdr_ *)lnv_alloc(alloc, total, 16u);
    if (hdr == NULL) {
        return NULL;
    }
    hdr->payload_size = payload;
    hdr->reserved_pad = 0u;
    memset(hdr + 1, 0, payload);
    return hdr + 1;
}

static void *lnv_spx_realloc_hook_(void *ptr, int size)
{
    const LnvAllocator *alloc = g_lnv_spx_tls_alloc_;
    LnvSpxAllocHdr_ *old_hdr;
    LnvSpxAllocHdr_ *new_hdr;
    size_t payload;
    size_t total;
    size_t copy_n;

    LNV_ASSERT(!lnv_audio_in_rt_thread_() && "SpeexDSP reallocated on real-time audio thread");
    if (lnv_audio_in_rt_thread_() || alloc == NULL) {
        return NULL;
    }
    if (ptr == NULL) {
        return lnv_spx_alloc_hook_(size);
    }
    old_hdr = ((LnvSpxAllocHdr_ *)ptr) - 1;
    if (size <= 0) {
        size_t old_total = sizeof(LnvSpxAllocHdr_) + old_hdr->payload_size;
        lnv_free(alloc, old_hdr, old_total, 16u);
        return NULL;
    }
    payload = (size_t)size;
    if (lnv_add_overflow_size(sizeof(LnvSpxAllocHdr_), payload, &total)) {
        return NULL;
    }
    new_hdr = (LnvSpxAllocHdr_ *)lnv_alloc(alloc, total, 16u);
    if (new_hdr == NULL) {
        return NULL;
    }
    new_hdr->payload_size = payload;
    new_hdr->reserved_pad = 0u;
    copy_n = old_hdr->payload_size < payload ? old_hdr->payload_size : payload;
    if (copy_n > 0u) {
        memcpy(new_hdr + 1, old_hdr + 1, copy_n);
    }
    if (payload > copy_n) {
        memset((unsigned char *)(new_hdr + 1) + copy_n, 0, payload - copy_n);
    }
    lnv_free(alloc, old_hdr, sizeof(LnvSpxAllocHdr_) + old_hdr->payload_size, 16u);
    return new_hdr + 1;
}

static void lnv_spx_free_hook_(void *ptr)
{
    const LnvAllocator *alloc = g_lnv_spx_tls_alloc_;
    LnvSpxAllocHdr_ *hdr;
    size_t old_total;

    if (ptr == NULL) return;
    LNV_ASSERT(!lnv_audio_in_rt_thread_() && "SpeexDSP freed on real-time audio thread");
    LNV_ASSERT(alloc != NULL);
    if (alloc == NULL) return;
    hdr = ((LnvSpxAllocHdr_ *)ptr) - 1;
    old_total = sizeof(LnvSpxAllocHdr_) + hdr->payload_size;
    lnv_free(alloc, hdr, old_total, 16u);
}

/* ==== Upstream SpeexDSP 1.2.1 inclusion (unmodified, ADR-0016) =============================== */

#define OVERRIDE_SPEEX_ALLOC
#define OVERRIDE_SPEEX_ALLOC_SCRATCH
#define OVERRIDE_SPEEX_REALLOC
#define OVERRIDE_SPEEX_FREE
#define OVERRIDE_SPEEX_FREE_SCRATCH
#define OVERRIDE_SPEEX_FATAL
#define OVERRIDE_SPEEX_WARNING
#define OVERRIDE_SPEEX_WARNING_INT

#define speex_alloc(size)         lnv_spx_alloc_hook_((int)(size))
#define speex_alloc_scratch(size) lnv_spx_alloc_hook_((int)(size))
#define speex_realloc(ptr, size)  lnv_spx_realloc_hook_((ptr), (int)(size))
#define speex_free(ptr)           lnv_spx_free_hook_((ptr))
#define speex_free_scratch(ptr)   lnv_spx_free_hook_((ptr))
#define _speex_fatal(s, f, l)     ((void)(s), (void)(f), (void)(l))
#define speex_warning(s)          ((void)(s))
#define speex_warning_int(s, v)   ((void)(s), (void)(v))

#define FLOATING_POINT
#if defined(LNV_ARCH_X64) || defined(__SSE2__)
#  define USE_SSE
#  define USE_SSE2
#elif (defined(LNV_ARCH_ARM64) || defined(__ARM_NEON)) && !defined(LNV_COMPILER_MSVC)
#  define USE_NEON
   /* Upstream resample_neon.h uses GNU `asm (...)` which is disabled under strict -std=c17, and in clang-cl. */
#  define asm __asm__
#  define LNV_SPX_UNDEF_ASM_ 1
#elif defined(LNV_HAS_NEON)
   /* MSVC has no assembly inside of C for ARM64: what resample_neon.h does for floats there, with the intrinsics. */
#  include <arm_neon.h>
#  define OVERRIDE_INNER_PRODUCT_SINGLE
/* len is a multiple of 8 and not 0, as resample.c has its filters. */
static inline float inner_product_single(const float *a, const float *b, unsigned int len)
{
    float32x4_t s0 = vdupq_n_f32(0.0f), s1 = s0;
    for (unsigned int i = 0; i < len; i += 8) {
        s0 = vfmaq_f32(s0, vld1q_f32(a + i), vld1q_f32(b + i));
        s1 = vfmaq_f32(s1, vld1q_f32(a + i + 4), vld1q_f32(b + i + 4));
    }
    return vaddvq_f32(vaddq_f32(s0, s1));
}
#endif
#if defined(LNV_HAS_NEON)
   /* Most rates, 44.1 to 48 kHz, too, go through this one, for which upstream has only SSE. */
#  include <arm_neon.h>
#  define OVERRIDE_INTERPOLATE_PRODUCT_SINGLE
static inline float interpolate_product_single(const float *a, const float *b, unsigned int len, unsigned int oversample, const float *frac)
{
    float32x4_t s0 = vdupq_n_f32(0.0f), s1 = s0;
    for (unsigned int i = 0; i < len; i += 2) {
        s0 = vfmaq_n_f32(s0, vld1q_f32(b + (size_t)i * oversample), a[i]);
        s1 = vfmaq_n_f32(s1, vld1q_f32(b + (size_t)(i + 1) * oversample), a[i + 1]);
    }
    return vaddvq_f32(vmulq_f32(vld1q_f32(frac), vaddq_f32(s0, s1)));
}
#endif

/* Prefix symbols and mark hidden so upstream speex_resampler.h matches resample.c across GCC/Clang/MSVC. */
#define speex_resampler_init                       lnv_spx_audio_init
#define speex_resampler_init_frac                  lnv_spx_audio_init_frac
#define speex_resampler_destroy                    lnv_spx_audio_destroy
#define speex_resampler_process_float              lnv_spx_audio_process_float
#define speex_resampler_process_int                lnv_spx_audio_process_int
#define speex_resampler_process_interleaved_float  lnv_spx_audio_process_interleaved_float
#define speex_resampler_process_interleaved_int    lnv_spx_audio_process_interleaved_int
#define speex_resampler_set_rate                   lnv_spx_audio_set_rate
#define speex_resampler_get_rate                   lnv_spx_audio_get_rate
#define speex_resampler_set_rate_frac              lnv_spx_audio_set_rate_frac
#define speex_resampler_get_ratio                  lnv_spx_audio_get_ratio
#define speex_resampler_set_quality                lnv_spx_audio_set_quality
#define speex_resampler_get_quality                lnv_spx_audio_get_quality
#define speex_resampler_set_input_stride           lnv_spx_audio_set_input_stride
#define speex_resampler_get_input_stride           lnv_spx_audio_get_input_stride
#define speex_resampler_set_output_stride          lnv_spx_audio_set_output_stride
#define speex_resampler_get_output_stride          lnv_spx_audio_get_output_stride
#define speex_resampler_get_input_latency          lnv_spx_audio_get_input_latency
#define speex_resampler_get_output_latency         lnv_spx_audio_get_output_latency
#define speex_resampler_skip_zeros                 lnv_spx_audio_skip_zeros
#define speex_resampler_reset_mem                  lnv_spx_audio_reset_mem
#define speex_resampler_strerror                   lnv_spx_audio_strerror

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
#  pragma GCC diagnostic ignored "-Wsign-compare"
#elif defined(_MSC_VER)
#  pragma warning(push, 0)
#endif
#include <resample.c>
#if defined(LNV_SPX_UNDEF_ASM_)
#  undef asm
#  undef LNV_SPX_UNDEF_ASM_
#endif
#if defined(__clang__)
#  pragma clang diagnostic pop
#elif defined(__GNUC__)
#  pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#  pragma warning(pop)
#endif

/* ==== Lunivect Internal Wrapper ============================================================== */

struct LnvAudioResampler_ {
    const LnvAllocator  *alloc;
    SpeexResamplerState *state;
    uint32_t             channels;
    uint32_t             in_rate;
    uint32_t             out_rate;
};

LnvResult lnv_audio_resampler_create_(const LnvAllocator *alloc,
                                      uint32_t channels,
                                      uint32_t in_rate,
                                      uint32_t out_rate,
                                      int quality,
                                      LnvAudioResampler_ **out_resampler)
{
    const LnvAllocator *prev_alloc;
    LnvAudioResampler_ *r;
    int err = RESAMPLER_ERR_SUCCESS;

    if (out_resampler == NULL || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS
        || in_rate < LNV_AUDIO_MIN_SAMPLE_RATE || in_rate > LNV_AUDIO_MAX_SAMPLE_RATE
        || out_rate < LNV_AUDIO_MIN_SAMPLE_RATE || out_rate > LNV_AUDIO_MAX_SAMPLE_RATE) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_resampler = NULL;
    if (alloc == NULL) alloc = lnv_default_allocator();
    if (quality < 0) quality = 0;
    if (quality > 10) quality = 10;

    r = (LnvAudioResampler_ *)lnv_alloc(alloc, sizeof(LnvAudioResampler_), LNV_ALIGNOF(LnvAudioResampler_));
    if (r == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(r, 0, sizeof(*r));
    r->alloc = alloc;
    r->channels = channels;
    r->in_rate = in_rate;
    r->out_rate = out_rate;

    prev_alloc = g_lnv_spx_tls_alloc_;
    g_lnv_spx_tls_alloc_ = alloc;
    r->state = speex_resampler_init((spx_uint32_t)channels, (spx_uint32_t)in_rate,
                                    (spx_uint32_t)out_rate, quality, &err);
    if (r->state != NULL && err == RESAMPLER_ERR_SUCCESS) {
        /* Pre-warm filter table on owner thread so RT process() never triggers update_filter() allocs. */
        float zero_in[LNV_AUDIO_MAX_CHANNELS];
        float zero_out[LNV_AUDIO_MAX_CHANNELS];
        spx_uint32_t in_len = 1u;
        spx_uint32_t out_len = 1u;
        memset(zero_in, 0, sizeof(zero_in));
        memset(zero_out, 0, sizeof(zero_out));
        (void)speex_resampler_process_interleaved_float(r->state, zero_in, &in_len, zero_out, &out_len);
        (void)speex_resampler_reset_mem(r->state);
        (void)speex_resampler_skip_zeros(r->state);
    }
    g_lnv_spx_tls_alloc_ = prev_alloc;

    if (r->state == NULL || err != RESAMPLER_ERR_SUCCESS) {
        if (r->state != NULL) {
            g_lnv_spx_tls_alloc_ = alloc;
            speex_resampler_destroy(r->state);
            g_lnv_spx_tls_alloc_ = prev_alloc;
        }
        lnv_free(alloc, r, sizeof(LnvAudioResampler_), LNV_ALIGNOF(LnvAudioResampler_));
        return err == RESAMPLER_ERR_ALLOC_FAILED ? LNV_ERR_OUT_OF_MEMORY : LNV_ERR_INVALID_ARGUMENT;
    }

    *out_resampler = r;
    return LNV_OK;
}

void lnv_audio_resampler_destroy_(LnvAudioResampler_ *r)
{
    const LnvAllocator *prev_alloc;
    const LnvAllocator *alloc;
    if (r == NULL) return;
    alloc = r->alloc;
    if (r->state != NULL) {
        prev_alloc = g_lnv_spx_tls_alloc_;
        g_lnv_spx_tls_alloc_ = alloc;
        speex_resampler_destroy(r->state);
        g_lnv_spx_tls_alloc_ = prev_alloc;
    }
    lnv_free(alloc, r, sizeof(LnvAudioResampler_), LNV_ALIGNOF(LnvAudioResampler_));
}

void lnv_audio_resampler_reset_(LnvAudioResampler_ *r)
{
    if (r == NULL || r->state == NULL) return;
    (void)speex_resampler_reset_mem(r->state);
    /* KI-2016: that clears the start of `mem` as if the channels lay side by side, but the history of channel c is at
     * c * mem_alloc_size, so all but the first keep some of the old sound. */
    memset(r->state->mem, 0, (size_t)r->state->nb_channels * (size_t)r->state->mem_alloc_size * sizeof(r->state->mem[0]));
    (void)speex_resampler_skip_zeros(r->state);
}

void lnv_audio_resampler_process_(LnvAudioResampler_ *r,
                                  const float *in_interleaved, uint32_t *io_in_frames,
                                  float *out_interleaved, uint32_t *io_out_frames)
{
    spx_uint32_t in_len;
    spx_uint32_t out_len;
    if (r == NULL || r->state == NULL || io_in_frames == NULL || io_out_frames == NULL) {
        return;
    }
    in_len = (spx_uint32_t)*io_in_frames;
    out_len = (spx_uint32_t)*io_out_frames;
    (void)speex_resampler_process_interleaved_float(r->state, in_interleaved, &in_len,
                                                    out_interleaved, &out_len);
    *io_in_frames = (uint32_t)in_len;
    *io_out_frames = (uint32_t)out_len;
}

uint32_t lnv_audio_resampler_input_latency_(const LnvAudioResampler_ *r)
{
    int lat;
    if (r == NULL || r->state == NULL) return 0u;
    lat = speex_resampler_get_input_latency(r->state);
    return lat > 0 ? (uint32_t)lat : 0u;
}

uint32_t lnv_audio_resampler_output_latency_(const LnvAudioResampler_ *r)
{
    int lat;
    if (r == NULL || r->state == NULL) return 0u;
    lat = speex_resampler_get_output_latency(r->state);
    return lat > 0 ? (uint32_t)lat : 0u;
}
