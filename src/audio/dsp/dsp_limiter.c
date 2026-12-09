/*
 * Lunivect Audio - lookahead brickwall limiter DSP node (T3-AUD-02, RFC-0012 §5.4).
 * SPDX-License-Identifier: MIT
 *
 * Uses a pre-allocated circular delay line and an O(1)-amortized monotonic max-peak deque
 * to look ahead across the configured window, smoothly reducing gain ahead of transients and
 * strictly enforcing peak <= ceiling_lin (zero heap allocation, zero locks on RT thread).
 */
#include "../audio_internal.h"

#define LNV_AUDIO_LIMITER_MAX_LOOKAHEAD_MS 50.0f

static bool lnv_lim_is_finite_(float v)
{
    return isfinite(v) != 0;
}

static void lnv_lim_publish_cfg_(LnvAudioLimiterState_ *lim,
                                 float ceiling_lin,
                                 uint32_t lookahead_frames,
                                 float release_coeff)
{
    uint64_t seq = lnv_atomic_load_u64(&lim->cfg_seq, LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&lim->cfg_seq, seq + 1u, LNV_ORDER_RELAXED);
    lnv_atomic_thread_fence(LNV_ORDER_RELEASE);
    lnv_atomic_store_u32(&lim->ceiling_lin_bits, lnv_audio_f32_to_u32_(ceiling_lin), LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&lim->lookahead_frames, lookahead_frames, LNV_ORDER_RELAXED);
    lnv_atomic_store_u32(&lim->release_coeff_bits, lnv_audio_f32_to_u32_(release_coeff), LNV_ORDER_RELAXED);
    lnv_atomic_store_u64(&lim->cfg_seq, seq + 2u, LNV_ORDER_RELEASE);
}

static void lnv_lim_read_cfg_rt_(const LnvAudioLimiterState_ *lim,
                                 float *out_ceiling_lin,
                                 uint32_t *out_lookahead_frames,
                                 float *out_release_coeff)
{
    uint64_t s1 = 0u, s2 = 0u;
    float ceil_lin = 1.0f;
    uint32_t la = 0u;
    float rel = 0.999f;
    uint32_t tries = 0u;

    do {
        s1 = lnv_atomic_load_u64(&lim->cfg_seq, LNV_ORDER_ACQUIRE);
        if ((s1 & 1u) != 0u) {
            lnv_cpu_relax();
            tries++;
            if (tries > 32u) break;
            continue;
        }
        ceil_lin = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&lim->ceiling_lin_bits, LNV_ORDER_RELAXED));
        la = lnv_atomic_load_u32(&lim->lookahead_frames, LNV_ORDER_RELAXED);
        rel = lnv_audio_u32_to_f32_(lnv_atomic_load_u32(&lim->release_coeff_bits, LNV_ORDER_RELAXED));
        lnv_atomic_thread_fence(LNV_ORDER_ACQUIRE);
        s2 = lnv_atomic_load_u64(&lim->cfg_seq, LNV_ORDER_RELAXED);
        tries++;
    } while (s1 != s2 && tries < 32u);

    *out_ceiling_lin = ceil_lin;
    *out_lookahead_frames = la;
    *out_release_coeff = rel;
}

LnvResult lnv_audio_limiter_create_(const LnvAllocator *alloc, uint32_t channels, uint32_t sample_rate,
                                    LnvAudioLimiterState_ **out_lim)
{
    LnvAudioLimiterState_ *lim;
    uint32_t max_la;
    size_t cap;
    size_t delay_bytes;
    size_t idx_bytes;
    size_t val_bytes;
    LnvAudioLimiterParams defaults;

    if (alloc == NULL || out_lim == NULL
        || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS
        || sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    *out_lim = NULL;

    max_la = (uint32_t)ceil((double)sample_rate * (double)LNV_AUDIO_LIMITER_MAX_LOOKAHEAD_MS * 0.001) + 1u;
    cap = lnv_next_pow2_size((size_t)max_la + 4u);
    if (cap == 0u || cap > (size_t)(1u << 20)) return LNV_ERR_OUT_OF_MEMORY;

    if (lnv_mul_overflow_size(cap, (size_t)channels * sizeof(float), &delay_bytes)
        || lnv_mul_overflow_size(cap, sizeof(uint64_t), &idx_bytes)
        || lnv_mul_overflow_size(cap, sizeof(float), &val_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    lim = (LnvAudioLimiterState_ *)lnv_alloc(alloc, sizeof(LnvAudioLimiterState_), LNV_ALIGNOF(LnvAudioLimiterState_));
    if (lim == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(lim, 0, sizeof(*lim));

    lim->channels = channels;
    lim->sample_rate = sample_rate;
    lim->max_lookahead_frames = max_la;
    lim->delay_cap = (uint32_t)cap;
    lim->delay_mask = (uint32_t)(cap - 1u);
    lim->rt_env_gain = 1.0f;

    lim->delay_buf = (float *)lnv_alloc(alloc, delay_bytes, 16u);
    lim->deque_idx = (uint64_t *)lnv_alloc(alloc, idx_bytes, LNV_ALIGNOF(uint64_t));
    lim->deque_val = (float *)lnv_alloc(alloc, val_bytes, 16u);
    if (lim->delay_buf == NULL || lim->deque_idx == NULL || lim->deque_val == NULL) {
        lnv_audio_limiter_destroy_(alloc, lim);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(lim->delay_buf, 0, delay_bytes);
    memset(lim->deque_idx, 0, idx_bytes);
    memset(lim->deque_val, 0, val_bytes);

    defaults.ceiling_db = -0.3f;
    defaults.lookahead_ms = 5.0f;
    defaults.release_ms = 50.0f;
    (void)lnv_audio_limiter_set_params_(lim, &defaults);
    lim->rt_applied_lookahead = lim->owner_lookahead_frames;

    *out_lim = lim;
    return LNV_OK;
}

void lnv_audio_limiter_destroy_(const LnvAllocator *alloc, LnvAudioLimiterState_ *lim)
{
    if (lim == NULL) return;
    if (lim->delay_buf != NULL) {
        lnv_free(alloc, lim->delay_buf,
                 (size_t)lim->delay_cap * (size_t)lim->channels * sizeof(float), 16u);
    }
    if (lim->deque_idx != NULL) {
        lnv_free(alloc, lim->deque_idx,
                 (size_t)lim->delay_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (lim->deque_val != NULL) {
        lnv_free(alloc, lim->deque_val,
                 (size_t)lim->delay_cap * sizeof(float), 16u);
    }
    lnv_free(alloc, lim, sizeof(LnvAudioLimiterState_), LNV_ALIGNOF(LnvAudioLimiterState_));
}

LnvResult lnv_audio_limiter_set_params_(LnvAudioLimiterState_ *lim, const LnvAudioLimiterParams *params)
{
    float ceiling_lin;
    uint32_t la_frames;
    float release_coeff;

    if (lim == NULL || params == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!lnv_lim_is_finite_(params->ceiling_db)
        || !lnv_lim_is_finite_(params->lookahead_ms)
        || !lnv_lim_is_finite_(params->release_ms)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (params->ceiling_db < -36.0f || params->ceiling_db > 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    if (params->lookahead_ms < 0.0f || params->lookahead_ms > LNV_AUDIO_LIMITER_MAX_LOOKAHEAD_MS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (params->release_ms < 1.0f || params->release_ms > 5000.0f) return LNV_ERR_INVALID_ARGUMENT;

    ceiling_lin = (float)pow(10.0, (double)params->ceiling_db / 20.0);
    if (ceiling_lin > 1.0f) ceiling_lin = 1.0f;

    la_frames = (uint32_t)floor((double)params->lookahead_ms * 0.001 * (double)lim->sample_rate + 0.5);
    if (la_frames > lim->max_lookahead_frames) la_frames = lim->max_lookahead_frames;

    release_coeff = (float)exp(-1.0 / ((double)params->release_ms * 0.001 * (double)lim->sample_rate));
    if (release_coeff < 0.0f) release_coeff = 0.0f;
    if (release_coeff > 0.999999f) release_coeff = 0.999999f;

    lim->owner_lookahead_frames = la_frames;
    lnv_lim_publish_cfg_(lim, ceiling_lin, la_frames, release_coeff);
    return LNV_OK;
}

uint32_t lnv_audio_limiter_latency_frames_(const LnvAudioLimiterState_ *lim)
{
    if (lim == NULL) return 0u;
    return lim->owner_lookahead_frames;
}

void lnv_audio_limiter_reset_rt_(LnvAudioLimiterState_ *lim)
{
    if (lim == NULL) return;
    if (lim->delay_buf != NULL) {
        memset(lim->delay_buf, 0, (size_t)lim->delay_cap * (size_t)lim->channels * sizeof(float));
    }
    lim->deque_head = 0u;
    lim->deque_tail = 0u;
    lim->frame_cursor = 0u;
    lim->rt_env_gain = 1.0f;
}

void lnv_audio_limiter_process_rt_(LnvAudioLimiterState_ *lim, float *interleaved_f32, uint32_t frames)
{
    float ceiling_lin = 1.0f;
    uint32_t la = 0u;
    float release_coeff = 0.999f;
    uint32_t ch;
    uint32_t mask;
    uint32_t f;
    float attack_coeff;

    if (lim == NULL || interleaved_f32 == NULL || frames == 0u || lim->delay_buf == NULL) return;

    lnv_lim_read_cfg_rt_(lim, &ceiling_lin, &la, &release_coeff);
    if (la > lim->max_lookahead_frames) la = lim->max_lookahead_frames;
    if (la != lim->rt_applied_lookahead) {
        /* Clear stale lookahead state when lookahead window changes cleanly. */
        lim->deque_head = 0u;
        lim->deque_tail = 0u;
        lim->rt_applied_lookahead = la;
    }

    ch = lim->channels;
    mask = lim->delay_mask;
    attack_coeff = (la > 0u) ? (1.0f - (1.0f / (float)(la + 1u))) : 0.0f;

    for (f = 0u; f < frames; f++) {
        float *row = interleaved_f32 + (size_t)f * (size_t)ch;
        uint64_t n = lim->frame_cursor;
        uint32_t widx = (uint32_t)(n & (uint64_t)mask);
        float *wslot = lim->delay_buf + (size_t)widx * (size_t)ch;
        float in_peak = 0.0f;
        float delayed_peak = 0.0f;
        float window_peak;
        float target_gain;
        float g;
        uint32_t c;

        /* 1. Compute linked peak of incoming frame & push into delay line. */
        for (c = 0u; c < ch; c++) {
            float s = row[c];
            float a = fabsf(s);
            if (a > in_peak) in_peak = a;
            wslot[c] = s;
        }

        /* 2. Maintain monotonic descending deque of peaks over [n - la, n] in O(1) amortized. */
        while (lim->deque_tail != lim->deque_head) {
            uint32_t prev = (lim->deque_tail - 1u) & mask;
            if (lim->deque_val[prev] <= in_peak) {
                lim->deque_tail = prev;
            } else {
                break;
            }
        }
        lim->deque_idx[lim->deque_tail] = n;
        lim->deque_val[lim->deque_tail] = in_peak;
        lim->deque_tail = (lim->deque_tail + 1u) & mask;

        while (lim->deque_head != lim->deque_tail) {
            if (lim->deque_idx[lim->deque_head] + (uint64_t)la < n) {
                lim->deque_head = (lim->deque_head + 1u) & mask;
            } else {
                break;
            }
        }

        window_peak = (lim->deque_head != lim->deque_tail) ? lim->deque_val[lim->deque_head] : in_peak;
        target_gain = (window_peak > ceiling_lin && window_peak > 1e-12f)
            ? (ceiling_lin / window_peak)
            : 1.0f;

        /* 3. Smooth gain envelope (fast lookahead attack, smooth exponential release). */
        g = lim->rt_env_gain;
        if (target_gain < g) {
            g = target_gain + attack_coeff * (g - target_gain);
            if (g < target_gain) g = target_gain;
        } else {
            g = target_gain + release_coeff * (g - target_gain);
            if (g > 1.0f) g = 1.0f;
        }

        /* 4. Read delayed sample (output is silent for first `la` frames). */
        if (n < (uint64_t)la) {
            for (c = 0u; c < ch; c++) {
                row[c] = 0.0f;
            }
            lim->rt_env_gain = g;
        } else {
            uint32_t ridx = (uint32_t)((n - (uint64_t)la) & (uint64_t)mask);
            const float *rslot = lim->delay_buf + (size_t)ridx * (size_t)ch;
            for (c = 0u; c < ch; c++) {
                float a = fabsf(rslot[c]);
                if (a > delayed_peak) delayed_peak = a;
            }
            /* Hard brickwall guarantee: never allow output to exceed ceiling_lin. */
            if (delayed_peak * g > ceiling_lin && delayed_peak > 1e-12f) {
                g = ceiling_lin / delayed_peak;
            }
            for (c = 0u; c < ch; c++) {
                float y = rslot[c] * g;
                if (y > ceiling_lin) y = ceiling_lin;
                if (y < -ceiling_lin) y = -ceiling_lin;
                row[c] = y;
            }
            lim->rt_env_gain = g;
        }

        lim->frame_cursor = n + 1u;
    }
}
