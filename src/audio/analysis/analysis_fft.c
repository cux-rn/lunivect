/*
 * Lunivect Audio - KISS FFT 131.2.0 real-valued spectrum tap analyzer (T3-AUD-02, ADR-0014, RFC-0012).
 * SPDX-License-Identifier: MIT
 *
 * Compiles KISS FFT 131.2.0 inside this single internal TU with prefixed static/hidden symbols
 * (zero exported kiss_* symbols, zero conflict with libopus's internal kiss_fft.c) and places
 * the kiss_fftr plan buffer inside an LnvAllocator-owned block so zero libc malloc calls occur.
 */
#include "../audio_internal.h"

#ifndef LNV_AUDIO_PI_D_
#  define LNV_AUDIO_PI_D_ 3.14159265358979323846
#endif

/* Prefix all KISS FFT symbols to prevent any linkage clash with libopus's internal kiss_fft.c. */
#define kiss_fft_alloc          lnv_kfft_alloc_
#define kiss_fft_stride         lnv_kfft_stride_
#define kiss_fft                lnv_kfft_
#define kiss_fft_cleanup        lnv_kfft_cleanup_
#define kiss_fft_next_fast_size lnv_kfft_next_fast_size_
#define kiss_fftr_alloc         lnv_kfftr_alloc_
#define kiss_fftr               lnv_kfftr_
#define kiss_fftri              lnv_kfftri_

/* Route any fallback KISS_FFT_MALLOC/FREE through LnvAllocator (power-of-2 sizes use our pre-alloc mem). */
static void *lnv_kfft_fallback_malloc_(size_t n)
{
    /* Should never be called for power-of-2 FFTs with caller-supplied plan buffer. */
    (void)n;
    return NULL;
}
static void lnv_kfft_fallback_free_(void *p)
{
    (void)p;
}
#define KISS_FFT_MALLOC lnv_kfft_fallback_malloc_
#define KISS_FFT_FREE   lnv_kfft_fallback_free_

#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wconversion"
#  pragma GCC diagnostic ignored "-Wshadow"
#  pragma GCC diagnostic ignored "-Wsign-conversion"
#  pragma GCC diagnostic ignored "-Wunused-function"
#  pragma GCC diagnostic ignored "-Wunused-parameter"
#  pragma GCC diagnostic ignored "-Wcast-qual"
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

struct LnvAudioFftState_ {
    uint32_t          fft_size;
    uint32_t          bin_count; /* fft_size / 2 + 1 */
    uint32_t          sample_rate;
    LnvAudioFftWindow window;
    bool              a_weighting;
    float             smoothing;
    float             window_sum;
    bool              has_smoothed;

    void             *plan_mem;
    size_t            plan_bytes;
    kiss_fftr_cfg     plan;

    float            *window_weights; /* [fft_size] */
    float            *a_weight_db;    /* [bin_count] */
    float            *history_mono;   /* [fft_size] */
    float            *windowed;       /* [fft_size] */
    kiss_fft_cpx     *freq_out;       /* [bin_count] */
    float            *smoothed_db;    /* [bin_count] */
};

/* IEC 61672-1 A-weighting curve in dB (0 dB at 1 kHz; clamped to -120 dB at 0 Hz). */
static float lnv_fft_a_weight_db_(double freq_hz)
{
    double f2;
    double num;
    double den;
    double ra;
    if (freq_hz < 1.0) return -120.0f;
    f2 = freq_hz * freq_hz;
    num = 12194.0 * 12194.0 * f2 * f2;
    den = (f2 + 20.6 * 20.6)
        * sqrt((f2 + 107.7 * 107.7) * (f2 + 737.9 * 737.9))
        * (f2 + 12194.0 * 12194.0);
    if (den <= 0.0) return -120.0f;
    ra = num / den;
    if (ra <= 1e-12) return -120.0f;
    /* +2.0 dB offset normalizes A-weighting to 0.0 dB at 1000 Hz. */
    return (float)(20.0 * log10(ra) + 2.0);
}

LnvResult lnv_audio_fft_create_(const LnvAllocator *alloc, uint32_t fft_size, uint32_t sample_rate,
                                LnvAudioFftWindow window, bool a_weighting, float smoothing,
                                LnvAudioFftState_ **out_fft)
{
    LnvAudioFftState_ *st;
    uint32_t bin_count;
    size_t plan_bytes = 0u;
    size_t n_bytes;
    size_t b_bytes;
    size_t cpx_bytes;
    uint32_t i;
    double wsum = 0.0;

    if (alloc == NULL || out_fft == NULL
        || fft_size < 512u || fft_size > LNV_AUDIO_MAX_FFT_SIZE || !lnv_is_pow2_size((size_t)fft_size)
        || sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE
        || window > LNV_AUDIO_WINDOW_BLACKMAN_HARRIS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_fft = NULL;

    bin_count = fft_size / 2u + 1u;
    /* Query exact KISS FFT real-plan size (returns NULL and fills plan_bytes). */
    (void)kiss_fftr_alloc((int)fft_size, 0, NULL, &plan_bytes);
    if (plan_bytes == 0u) return LNV_ERR_OUT_OF_MEMORY;

    if (lnv_mul_overflow_size((size_t)fft_size, sizeof(float), &n_bytes)
        || lnv_mul_overflow_size((size_t)bin_count, sizeof(float), &b_bytes)
        || lnv_mul_overflow_size((size_t)bin_count, sizeof(kiss_fft_cpx), &cpx_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    st = (LnvAudioFftState_ *)lnv_alloc(alloc, sizeof(LnvAudioFftState_), LNV_ALIGNOF(LnvAudioFftState_));
    if (st == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(st, 0, sizeof(*st));

    st->fft_size = fft_size;
    st->bin_count = bin_count;
    st->sample_rate = sample_rate;
    st->window = window;
    st->a_weighting = a_weighting;
    st->smoothing = smoothing;
    st->plan_bytes = plan_bytes;

    st->plan_mem = lnv_alloc(alloc, plan_bytes, 16u);
    st->window_weights = (float *)lnv_alloc(alloc, n_bytes, 16u);
    st->a_weight_db = (float *)lnv_alloc(alloc, b_bytes, 16u);
    st->history_mono = (float *)lnv_alloc(alloc, n_bytes, 16u);
    st->windowed = (float *)lnv_alloc(alloc, n_bytes, 16u);
    st->freq_out = (kiss_fft_cpx *)lnv_alloc(alloc, cpx_bytes, 16u);
    st->smoothed_db = (float *)lnv_alloc(alloc, b_bytes, 16u);

    if (st->plan_mem == NULL || st->window_weights == NULL || st->a_weight_db == NULL
        || st->history_mono == NULL || st->windowed == NULL || st->freq_out == NULL
        || st->smoothed_db == NULL) {
        lnv_audio_fft_destroy_(alloc, st);
        return LNV_ERR_OUT_OF_MEMORY;
    }

    memset(st->history_mono, 0, n_bytes);
    memset(st->windowed, 0, n_bytes);
    memset(st->freq_out, 0, cpx_bytes);
    for (i = 0u; i < bin_count; i++) {
        st->smoothed_db[i] = -120.0f;
    }

    {
        size_t len_check = plan_bytes;
        st->plan = kiss_fftr_alloc((int)fft_size, 0, st->plan_mem, &len_check);
        if (st->plan == NULL) {
            lnv_audio_fft_destroy_(alloc, st);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    /* Pre-compute periodic analysis window & coherent gain sum. */
    for (i = 0u; i < fft_size; i++) {
        double phase = (2.0 * LNV_AUDIO_PI_D_ * (double)i) / (double)fft_size;
        double w;
        if (window == LNV_AUDIO_WINDOW_BLACKMAN_HARRIS) {
            w = 0.35875
              - 0.48829 * cos(phase)
              + 0.14128 * cos(2.0 * phase)
              - 0.01168 * cos(3.0 * phase);
        } else {
            w = 0.5 * (1.0 - cos(phase));
        }
        st->window_weights[i] = (float)w;
        wsum += w;
    }
    st->window_sum = (float)(wsum > 1e-6 ? wsum : (double)fft_size);

    /* Pre-compute IEC 61672-1 A-weighting per bin. */
    for (i = 0u; i < bin_count; i++) {
        double freq = ((double)i * (double)sample_rate) / (double)fft_size;
        st->a_weight_db[i] = lnv_fft_a_weight_db_(freq);
    }

    *out_fft = st;
    return LNV_OK;
}

void lnv_audio_fft_destroy_(const LnvAllocator *alloc, LnvAudioFftState_ *st)
{
    size_t n_bytes;
    size_t b_bytes;
    size_t cpx_bytes;
    if (st == NULL) return;
    n_bytes = (size_t)st->fft_size * sizeof(float);
    b_bytes = (size_t)st->bin_count * sizeof(float);
    cpx_bytes = (size_t)st->bin_count * sizeof(kiss_fft_cpx);

    if (st->plan_mem != NULL) lnv_free(alloc, st->plan_mem, st->plan_bytes, 16u);
    if (st->window_weights != NULL) lnv_free(alloc, st->window_weights, n_bytes, 16u);
    if (st->a_weight_db != NULL) lnv_free(alloc, st->a_weight_db, b_bytes, 16u);
    if (st->history_mono != NULL) lnv_free(alloc, st->history_mono, n_bytes, 16u);
    if (st->windowed != NULL) lnv_free(alloc, st->windowed, n_bytes, 16u);
    if (st->freq_out != NULL) lnv_free(alloc, st->freq_out, cpx_bytes, 16u);
    if (st->smoothed_db != NULL) lnv_free(alloc, st->smoothed_db, b_bytes, 16u);
    lnv_free(alloc, st, sizeof(LnvAudioFftState_), LNV_ALIGNOF(LnvAudioFftState_));
}

LnvResult lnv_audio_fft_compute_tap_(LnvAudioTapRt_ *tap, float *out_bins_db,
                                     uint32_t bin_count, uint32_t *out_written)
{
    LnvAudioFftState_ *st;
    uint32_t n;
    uint32_t ch;
    uint64_t wp;
    uint64_t rp;
    uint64_t avail;
    uint32_t pull;
    uint32_t write_bins;
    uint32_t i;
    float inv_wsum;
    float s;

    if (tap == NULL || tap->fft_state == NULL || out_bins_db == NULL || bin_count == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    st = tap->fft_state;
    n = st->fft_size;
    ch = tap->channels > 0u ? tap->channels : 1u;

    /* Drain available frames from tap SPSC ring into sliding mono history window. */
    if (tap->sample_ring != NULL && tap->ring_cap_frames > 0u) {
        wp = lnv_atomic_load_u64(&tap->ring_write_pos, LNV_ORDER_ACQUIRE);
        rp = lnv_atomic_load_u64(&tap->ring_read_pos, LNV_ORDER_RELAXED);
        avail = (wp >= rp) ? (wp - rp) : 0u;
        if (avail > (uint64_t)tap->ring_cap_frames) {
            rp = wp - (uint64_t)tap->ring_cap_frames;
            avail = (uint64_t)tap->ring_cap_frames;
        }
        if (avail > (uint64_t)n) {
            /* Skip older frames and keep only the newest `fft_size` frames. */
            rp = wp - (uint64_t)n;
            avail = (uint64_t)n;
        }
        pull = (uint32_t)avail;
        if (pull > 0u) {
            if (pull < n) {
                memmove(st->history_mono, st->history_mono + pull, (size_t)(n - pull) * sizeof(float));
            }
            for (i = 0u; i < pull; i++) {
                uint32_t ridx = (uint32_t)((rp + (uint64_t)i) & (uint64_t)tap->ring_mask);
                const float *row = tap->sample_ring + (size_t)ridx * (size_t)ch;
                float sum = 0.0f;
                uint32_t c;
                for (c = 0u; c < ch; c++) {
                    sum += row[c];
                }
                st->history_mono[(n - pull) + i] = sum / (float)ch;
            }
            lnv_atomic_store_u64(&tap->ring_read_pos, wp, LNV_ORDER_RELEASE);
        }
    }

    /* Apply analysis window & execute real-to-complex FFT. */
    for (i = 0u; i < n; i++) {
        st->windowed[i] = st->history_mono[i] * st->window_weights[i];
    }
    kiss_fftr(st->plan, st->windowed, st->freq_out);

    /* Convert complex magnitudes to dBFS (coherent gain normalized: 0 dBFS sine -> ~0 dBFS). */
    inv_wsum = 1.0f / st->window_sum;
    s = st->smoothing;
    write_bins = bin_count < st->bin_count ? bin_count : st->bin_count;

    for (i = 0u; i < st->bin_count; i++) {
        float re = st->freq_out[i].r;
        float im = st->freq_out[i].i;
        float scale = (i == 0u || i == st->bin_count - 1u) ? inv_wsum : (2.0f * inv_wsum);
        float mag = sqrtf(re * re + im * im) * scale;
        float db = (mag > 1e-6f) ? (20.0f * log10f(mag)) : -120.0f;
        if (st->a_weighting) {
            db += st->a_weight_db[i];
        }
        if (db < -120.0f) db = -120.0f;
        if (st->has_smoothed && s > 0.0f && s < 1.0f) {
            db = st->smoothed_db[i] * s + db * (1.0f - s);
        }
        st->smoothed_db[i] = db;
        if (i < write_bins) {
            out_bins_db[i] = db;
        }
    }
    st->has_smoothed = true;

    if (out_written != NULL) *out_written = write_bins;
    return LNV_OK;
}
