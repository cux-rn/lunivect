/*
 * Lunivect Audio - cascaded biquad parametric / graphic EQ DSP node (T3-AUD-02, RFC-0012 §5.4).
 * SPDX-License-Identifier: MIT
 *
 * All filter coefficients are pre-computed on the owner thread via Robert Bristow-Johnson's
 * Audio EQ Cookbook formulas and published atomically. The RT thread runs Direct Form II
 * Transposed biquads with ZERO allocations, ZERO locks, and ZERO transcendental math.
 */
#include "../audio_internal.h"

#ifndef LNV_AUDIO_PI_D_
#  define LNV_AUDIO_PI_D_ 3.14159265358979323846
#endif

static bool lnv_eq_is_finite_(float v)
{
    return isfinite(v) != 0;
}

static bool lnv_eq_compute_band_(const LnvAudioEqBand *band, uint32_t sample_rate, LnvAudioEqBandCoeff_ *out)
{
    double sr = (double)sample_rate;
    double freq;
    double q;
    double gain_db;
    double w0;
    double cos_w0;
    double sin_w0;
    double alpha;
    double a_lin;
    double b0 = 1.0, b1 = 0.0, b2 = 0.0;
    double a0 = 1.0, a1 = 0.0, a2 = 0.0;

    if (band == NULL || out == NULL || sample_rate == 0u) return false;
    if (band->type > LNV_AUDIO_EQ_HIGH_PASS) return false;
    if (!lnv_eq_is_finite_(band->frequency_hz)
        || !lnv_eq_is_finite_(band->gain_db)
        || !lnv_eq_is_finite_(band->q)) {
        return false;
    }
    if (band->frequency_hz < 1.0f || (double)band->frequency_hz >= sr * 0.499) return false;
    if (band->gain_db < -24.0f || band->gain_db > 24.0f) return false;
    if (band->q <= 0.0f || band->q > 100.0f) return false;

    if (!band->enabled) {
        out->b0 = 1.0f;
        out->b1 = 0.0f;
        out->b2 = 0.0f;
        out->a1 = 0.0f;
        out->a2 = 0.0f;
        out->active = false;
        return true;
    }

    freq = (double)band->frequency_hz;
    q = (double)band->q;
    gain_db = (double)band->gain_db;
    w0 = 2.0 * LNV_AUDIO_PI_D_ * freq / sr;
    cos_w0 = cos(w0);
    sin_w0 = sin(w0);
    alpha = sin_w0 / (2.0 * q);
    a_lin = pow(10.0, gain_db / 40.0);

    switch (band->type) {
    case LNV_AUDIO_EQ_PEAK:
        if (fabs(gain_db) < 1e-5) {
            out->b0 = 1.0f;
            out->b1 = 0.0f;
            out->b2 = 0.0f;
            out->a1 = 0.0f;
            out->a2 = 0.0f;
            out->active = false;
            return true;
        }
        b0 = 1.0 + alpha * a_lin;
        b1 = -2.0 * cos_w0;
        b2 = 1.0 - alpha * a_lin;
        a0 = 1.0 + alpha / a_lin;
        a1 = -2.0 * cos_w0;
        a2 = 1.0 - alpha / a_lin;
        break;

    case LNV_AUDIO_EQ_LOW_SHELF: {
        double two_sqrt_a_alpha;
        if (fabs(gain_db) < 1e-5) {
            out->b0 = 1.0f;
            out->b1 = 0.0f;
            out->b2 = 0.0f;
            out->a1 = 0.0f;
            out->a2 = 0.0f;
            out->active = false;
            return true;
        }
        two_sqrt_a_alpha = 2.0 * sqrt(a_lin) * alpha;
        b0 = a_lin * ((a_lin + 1.0) - (a_lin - 1.0) * cos_w0 + two_sqrt_a_alpha);
        b1 = 2.0 * a_lin * ((a_lin - 1.0) - (a_lin + 1.0) * cos_w0);
        b2 = a_lin * ((a_lin + 1.0) - (a_lin - 1.0) * cos_w0 - two_sqrt_a_alpha);
        a0 = (a_lin + 1.0) + (a_lin - 1.0) * cos_w0 + two_sqrt_a_alpha;
        a1 = -2.0 * ((a_lin - 1.0) + (a_lin + 1.0) * cos_w0);
        a2 = (a_lin + 1.0) + (a_lin - 1.0) * cos_w0 - two_sqrt_a_alpha;
        break;
    }

    case LNV_AUDIO_EQ_HIGH_SHELF: {
        double two_sqrt_a_alpha;
        if (fabs(gain_db) < 1e-5) {
            out->b0 = 1.0f;
            out->b1 = 0.0f;
            out->b2 = 0.0f;
            out->a1 = 0.0f;
            out->a2 = 0.0f;
            out->active = false;
            return true;
        }
        two_sqrt_a_alpha = 2.0 * sqrt(a_lin) * alpha;
        b0 = a_lin * ((a_lin + 1.0) + (a_lin - 1.0) * cos_w0 + two_sqrt_a_alpha);
        b1 = -2.0 * a_lin * ((a_lin - 1.0) + (a_lin + 1.0) * cos_w0);
        b2 = a_lin * ((a_lin + 1.0) + (a_lin - 1.0) * cos_w0 - two_sqrt_a_alpha);
        a0 = (a_lin + 1.0) - (a_lin - 1.0) * cos_w0 + two_sqrt_a_alpha;
        a1 = 2.0 * ((a_lin - 1.0) - (a_lin + 1.0) * cos_w0);
        a2 = (a_lin + 1.0) - (a_lin - 1.0) * cos_w0 - two_sqrt_a_alpha;
        break;
    }

    case LNV_AUDIO_EQ_LOW_PASS:
        b0 = (1.0 - cos_w0) * 0.5;
        b1 = 1.0 - cos_w0;
        b2 = (1.0 - cos_w0) * 0.5;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cos_w0;
        a2 = 1.0 - alpha;
        break;

    case LNV_AUDIO_EQ_HIGH_PASS:
        b0 = (1.0 + cos_w0) * 0.5;
        b1 = -(1.0 + cos_w0);
        b2 = (1.0 + cos_w0) * 0.5;
        a0 = 1.0 + alpha;
        a1 = -2.0 * cos_w0;
        a2 = 1.0 - alpha;
        break;

    default:
        return false;
    }

    if (fabs(a0) < 1e-12) return false;
    out->b0 = (float)(b0 / a0);
    out->b1 = (float)(b1 / a0);
    out->b2 = (float)(b2 / a0);
    out->a1 = (float)(a1 / a0);
    out->a2 = (float)(a2 / a0);
    out->active = true;
    return true;
}

LnvResult lnv_audio_eq_create_(const LnvAllocator *alloc, uint32_t max_bands,
                               uint32_t channels, uint32_t sample_rate,
                               LnvAudioEqState_ **out_eq)
{
    LnvAudioEqState_ *eq;
    LnvAudioEqConfig_ *cfg;

    if (alloc == NULL || out_eq == NULL
        || max_bands == 0u || max_bands > LNV_AUDIO_MAX_EQ_BANDS
        || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS
        || sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_eq = NULL;

    eq = (LnvAudioEqState_ *)lnv_alloc(alloc, sizeof(LnvAudioEqState_), LNV_ALIGNOF(LnvAudioEqState_));
    if (eq == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(eq, 0, sizeof(*eq));

    cfg = (LnvAudioEqConfig_ *)lnv_alloc(alloc, sizeof(LnvAudioEqConfig_), LNV_ALIGNOF(LnvAudioEqConfig_));
    if (cfg == NULL) {
        lnv_free(alloc, eq, sizeof(LnvAudioEqState_), LNV_ALIGNOF(LnvAudioEqState_));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->band_count = 0u;

    eq->max_bands = max_bands;
    eq->channels = channels;
    eq->sample_rate = sample_rate;
    eq->owner_cfg = cfg;
    lnv_atomic_store_ptr(&eq->active_cfg, cfg, LNV_ORDER_RELEASE);

    *out_eq = eq;
    return LNV_OK;
}

void lnv_audio_eq_free_config_(const LnvAllocator *alloc, void *ptr)
{
    if (ptr == NULL) return;
    lnv_free(alloc, ptr, sizeof(LnvAudioEqConfig_), LNV_ALIGNOF(LnvAudioEqConfig_));
}

void lnv_audio_eq_destroy_(const LnvAllocator *alloc, LnvAudioEqState_ *eq)
{
    if (eq == NULL) return;
    if (eq->owner_cfg != NULL) {
        lnv_audio_eq_free_config_(alloc, eq->owner_cfg);
        eq->owner_cfg = NULL;
    }
    lnv_free(alloc, eq, sizeof(LnvAudioEqState_), LNV_ALIGNOF(LnvAudioEqState_));
}

LnvResult lnv_audio_eq_build_config_(const LnvAllocator *alloc, const LnvAudioEqState_ *eq,
                                     const LnvAudioEqBand *bands, uint32_t count,
                                     LnvAudioEqConfig_ **out_cfg)
{
    LnvAudioEqConfig_ *cfg;
    uint32_t i;

    if (alloc == NULL || eq == NULL || out_cfg == NULL) return LNV_ERR_INVALID_ARGUMENT;
    *out_cfg = NULL;
    if (count > eq->max_bands || count > LNV_AUDIO_MAX_EQ_BANDS) return LNV_ERR_INVALID_ARGUMENT;
    if (count > 0u && bands == NULL) return LNV_ERR_INVALID_ARGUMENT;

    cfg = (LnvAudioEqConfig_ *)lnv_alloc(alloc, sizeof(LnvAudioEqConfig_), LNV_ALIGNOF(LnvAudioEqConfig_));
    if (cfg == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(cfg, 0, sizeof(*cfg));
    cfg->band_count = count;

    for (i = 0u; i < count; i++) {
        if (!lnv_eq_compute_band_(&bands[i], eq->sample_rate, &cfg->bands[i])) {
            lnv_audio_eq_free_config_(alloc, cfg);
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }

    *out_cfg = cfg;
    return LNV_OK;
}

void lnv_audio_eq_reset_rt_(LnvAudioEqState_ *eq)
{
    if (eq == NULL) return;
    memset(eq->z1, 0, sizeof(eq->z1));
    memset(eq->z2, 0, sizeof(eq->z2));
}

void lnv_audio_eq_process_rt_(LnvAudioEqState_ *eq, float *interleaved_f32, uint32_t frames)
{
    const LnvAudioEqConfig_ *cfg;
    uint32_t ch;
    uint32_t b;
    uint32_t f;
    uint32_t c;

    if (eq == NULL || interleaved_f32 == NULL || frames == 0u) return;
    cfg = (const LnvAudioEqConfig_ *)lnv_atomic_load_ptr(&eq->active_cfg, LNV_ORDER_ACQUIRE);
    if (cfg == NULL || cfg->band_count == 0u) return;

    ch = eq->channels;
    for (b = 0u; b < cfg->band_count; b++) {
        const LnvAudioEqBandCoeff_ *bc = &cfg->bands[b];
        float b0, b1, b2, a1, a2;
        if (!bc->active) continue;
        b0 = bc->b0;
        b1 = bc->b1;
        b2 = bc->b2;
        a1 = bc->a1;
        a2 = bc->a2;

        for (c = 0u; c < ch; c++) {
            float z1 = eq->z1[b][c];
            float z2 = eq->z2[b][c];
            float *p = interleaved_f32 + c;
            for (f = 0u; f < frames; f++) {
                float x = *p;
                float y = b0 * x + z1;
                z1 = b1 * x - a1 * y + z2;
                z2 = b2 * x - a2 * y;
                *p = y;
                p += ch;
            }
            /* Flush denormals to zero to avoid x86/ARM subnormal slowdown. */
            if (fabsf(z1) < 1e-24f) z1 = 0.0f;
            if (fabsf(z2) < 1e-24f) z2 = 0.0f;
            eq->z1[b][c] = z1;
            eq->z2[b][c] = z2;
        }
    }
}
