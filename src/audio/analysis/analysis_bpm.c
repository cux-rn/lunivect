/*
 * Lunivect Audio - self-contained onset-envelope + autocorrelation BPM detector (T3-AUD-02, RFC-0012 §5.5).
 * SPDX-License-Identifier: MIT
 *
 * Pure C17, zero third-party dependency, @thread any-thread:
 * 1. Mixes interleaved F32 PCM to mono, applies gentle first-order pre-emphasis, and computes
 *    a ~200 Hz log-compressed positive onset strength envelope;
 * 2. Evaluates normalized autocorrelation across [60, 200] BPM with parabolic sub-bin refinement
 *    and octave-error protection;
 * 3. Estimates first-beat phase by circular phase folding of the onset envelope.
 */
#include "../audio_internal.h"

#define LNV_BPM_MIN 60.0
#define LNV_BPM_MAX 200.0
#define LNV_BPM_TARGET_ENV_HZ 200.0

LnvResult lnv_audio_bpm_detect(LnvContext *ctx, const float *interleaved_pcm, uint32_t frame_count,
                               uint32_t sample_rate, uint32_t channels, LnvAudioBpmResult *out_result)
{
    const LnvAllocator *alloc;
    uint32_t hop;
    double env_rate;
    uint32_t env_len;
    size_t env_bytes;
    float *onset = NULL;
    float *ac = NULL;
    uint32_t lag_min;
    uint32_t lag_max;
    size_t ac_bytes;
    double total_energy = 0.0;
    double prev_log_e = 0.0;
    float prev_mono = 0.0f;
    double onset_mean = 0.0;
    double onset_var = 0.0;
    uint32_t t;
    uint32_t lag;
    uint32_t best_lag = 0u;
    double best_score = -1.0;
    double raw_ac_sum = 0.0;
    uint32_t raw_ac_count = 0u;
    double refined_lag;
    double bpm;
    double best_raw_ac;
    double mean_raw_ac;
    double conf;
    uint32_t period_bins;
    double best_phase_sum = -1.0;
    uint32_t best_phase_bin = 0u;

    if (out_result != NULL) memset(out_result, 0, sizeof(*out_result));
    if (ctx == NULL || out_result == NULL || (frame_count > 0u && interleaved_pcm == NULL)
        || sample_rate < LNV_AUDIO_MIN_SAMPLE_RATE || sample_rate > LNV_AUDIO_MAX_SAMPLE_RATE
        || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    /* Require at least 2 seconds of audio to estimate 60..200 BPM reliably. */
    if (frame_count < sample_rate * 2u) {
        return LNV_OK;
    }

    hop = (uint32_t)((double)sample_rate / LNV_BPM_TARGET_ENV_HZ + 0.5);
    if (hop < 32u) hop = 32u;
    env_rate = (double)sample_rate / (double)hop;
    env_len = frame_count / hop;

    lag_min = (uint32_t)floor((60.0 * env_rate) / LNV_BPM_MAX);
    lag_max = (uint32_t)ceil((60.0 * env_rate) / LNV_BPM_MIN);
    if (lag_min < 2u) lag_min = 2u;
    if (lag_max + 2u >= env_len) {
        return LNV_OK;
    }

    alloc = lnv_context_allocator(ctx);
    if (lnv_mul_overflow_size((size_t)env_len, sizeof(float), &env_bytes)
        || lnv_mul_overflow_size((size_t)(lag_max + 2u), sizeof(float), &ac_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }

    onset = (float *)lnv_alloc(alloc, env_bytes, 16u);
    ac = (float *)lnv_alloc(alloc, ac_bytes, 16u);
    if (onset == NULL || ac == NULL) {
        if (onset != NULL) lnv_free(alloc, onset, env_bytes, 16u);
        if (ac != NULL) lnv_free(alloc, ac, ac_bytes, 16u);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(ac, 0, ac_bytes);

    /* 1. Compute log-compressed positive onset strength envelope at ~200 Hz. */
    for (t = 0u; t < env_len; t++) {
        uint32_t base = t * hop;
        double frame_e = 0.0;
        uint32_t k;
        double log_e;
        double diff;

        for (k = 0u; k < hop; k++) {
            const float *row = interleaved_pcm + (size_t)(base + k) * (size_t)channels;
            float mono = 0.0f;
            float hp;
            uint32_t c;
            for (c = 0u; c < channels; c++) {
                float s = row[c];
                if (isfinite(s)) mono += s;
            }
            mono /= (float)channels;
            total_energy += (double)mono * (double)mono;
            /* Pre-emphasis highlights percussive transients while staying sensitive to low beats. */
            hp = mono - 0.5f * prev_mono;
            prev_mono = mono;
            frame_e += (double)hp * (double)hp;
        }
        frame_e /= (double)hop;
        log_e = log(1.0 + 1000.0 * frame_e);
        diff = (t == 0u) ? 0.0 : (log_e - prev_log_e);
        prev_log_e = log_e;
        onset[t] = (diff > 0.0) ? (float)diff : 0.0f;
        onset_mean += (double)onset[t];
    }

    /* Silence check (RMS < -90 dBFS). */
    if (sqrt(total_energy / (double)frame_count) < 3e-5) {
        lnv_free(alloc, onset, env_bytes, 16u);
        lnv_free(alloc, ac, ac_bytes, 16u);
        return LNV_OK;
    }

    onset_mean /= (double)env_len;
    for (t = 0u; t < env_len; t++) {
        double d = (double)onset[t] - onset_mean;
        onset_var += d * d;
    }
    if (onset_var < 1e-9) {
        lnv_free(alloc, onset, env_bytes, 16u);
        lnv_free(alloc, ac, ac_bytes, 16u);
        return LNV_OK;
    }

    /* 2. Normalized autocorrelation over [lag_min, lag_max] with gentle perceptual tempo prior. */
    for (lag = lag_min; lag <= lag_max; lag++) {
        uint32_t n = env_len - lag;
        double sum = 0.0;
        double e1 = 0.0;
        double e2 = 0.0;
        double r_val;
        double cand_bpm;
        double log_dist;
        double prior;
        double score;

        for (t = 0u; t < n; t++) {
            double a = (double)onset[t] - onset_mean;
            double b = (double)onset[t + lag] - onset_mean;
            sum += a * b;
            e1 += a * a;
            e2 += b * b;
        }
        r_val = (e1 > 1e-12 && e2 > 1e-12) ? (sum / sqrt(e1 * e2)) : 0.0;
        if (r_val < 0.0) r_val = 0.0;
        ac[lag] = (float)r_val;
        raw_ac_sum += r_val;
        raw_ac_count++;

        /* Gentle log-Gaussian prior centered at 120 BPM (sigma = 0.7 octaves) breaks 2x/0.5x ties
         * when harmonics have identical autocorrelation, while preserving true 60..200 BPM tempos. */
        cand_bpm = (60.0 * env_rate) / (double)lag;
        log_dist = log(cand_bpm / 120.0) / log(2.0);
        prior = 0.85 + 0.15 * exp(-0.5 * (log_dist / 0.7) * (log_dist / 0.7));
        score = r_val * prior;

        if (score > best_score) {
            best_score = score;
            best_lag = lag;
        }
    }

    if (best_lag == 0u || ac[best_lag] < 0.08f) {
        lnv_free(alloc, onset, env_bytes, 16u);
        lnv_free(alloc, ac, ac_bytes, 16u);
        return LNV_OK;
    }

    /* 3. Parabolic interpolation around best_lag for sub-bin BPM precision. */
    refined_lag = (double)best_lag;
    if (best_lag > lag_min && best_lag < lag_max) {
        double y0 = (double)ac[best_lag - 1u];
        double y1 = (double)ac[best_lag];
        double y2 = (double)ac[best_lag + 1u];
        double denom = (y0 - 2.0 * y1 + y2);
        if (fabs(denom) > 1e-9) {
            double delta = 0.5 * (y0 - y2) / denom;
            if (delta > -0.5 && delta < 0.5) {
                refined_lag += delta;
            }
        }
    }

    bpm = (60.0 * env_rate) / refined_lag;
    if (bpm < LNV_BPM_MIN) bpm = LNV_BPM_MIN;
    if (bpm > LNV_BPM_MAX) bpm = LNV_BPM_MAX;

    /* 4. Phase estimation: fold onset envelope modulo best_lag to find first-beat offset. */
    period_bins = best_lag;
    for (lag = 0u; lag < period_bins; lag++) {
        double sum = 0.0;
        for (t = lag; t < env_len; t += period_bins) {
            sum += (double)onset[t];
        }
        if (sum > best_phase_sum) {
            best_phase_sum = sum;
            best_phase_bin = lag;
        }
    }

    /* 5. Confidence metric in [0, 1] combining peak correlation and peak-to-mean contrast. */
    best_raw_ac = (double)ac[best_lag];
    mean_raw_ac = raw_ac_count > 0u ? (raw_ac_sum / (double)raw_ac_count) : 0.0;
    conf = best_raw_ac;
    if (best_raw_ac > mean_raw_ac) {
        double contrast = (best_raw_ac - mean_raw_ac) / (1.0 - mean_raw_ac + 1e-6);
        conf = 0.5 * best_raw_ac + 0.5 * contrast;
    }
    if (conf < 0.0) conf = 0.0;
    if (conf > 1.0) conf = 1.0;

    out_result->bpm = (float)bpm;
    out_result->phase_sec = (float)((double)best_phase_bin / env_rate);
    out_result->confidence = (float)conf;

    lnv_free(alloc, onset, env_bytes, 16u);
    lnv_free(alloc, ac, ac_bytes, 16u);
    return LNV_OK;
}
