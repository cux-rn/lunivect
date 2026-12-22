/*
 * Lunivect Audio - streaming peak-pyramid waveform builder & immutable pyramid (T3-AUD-02, RFC-0012 §5.5).
 * SPDX-License-Identifier: MIT
 *
 * Thread-safe per instance (@thread any-thread): aggregates interleaved F32 frames into
 * exact min/max peak buckets at level 0 (`base_samples_per_bucket` frames/bucket) and builds
 * 2x-decimated mip levels up to `max_levels` on finish.
 */
#include "../audio_internal.h"

#define LNV_AUDIO_WF_MIN_BUCKET   64u
#define LNV_AUDIO_WF_MAX_BUCKET   4096u
#define LNV_AUDIO_WF_MAX_LEVELS   16u

struct LnvAudioWaveformBuilder {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    uint32_t            channels;
    uint32_t            base_samples_per_bucket;
    uint32_t            max_levels;

    LnvAudioPeak       *l0_peaks;
    uint32_t            l0_count;
    uint32_t            l0_cap;

    /* Current partial bucket accumulator. */
    uint32_t            cur_frames;
    float               cur_min;
    float               cur_max;
};

struct LnvAudioWaveform {
    LnvContext         *ctx;
    const LnvAllocator *alloc;
    uint32_t            level_count;
    uint32_t            level_counts[LNV_AUDIO_WF_MAX_LEVELS];
    LnvAudioPeak       *level_data[LNV_AUDIO_WF_MAX_LEVELS];
};

/* Make room for `extra` more buckets. */
static LnvResult lnv_wf_reserve_l0_(LnvAudioWaveformBuilder *b, uint64_t extra)
{
    uint64_t need = (uint64_t)b->l0_count + extra;
    uint32_t new_cap = b->l0_cap == 0u ? 256u : b->l0_cap;
    size_t old_bytes;
    size_t new_bytes;
    LnvAudioPeak *nb;

    if (need <= (uint64_t)b->l0_cap) return LNV_OK;
    while ((uint64_t)new_cap < need) {
        if (new_cap > UINT32_MAX / 2u) return LNV_ERR_OUT_OF_MEMORY;
        new_cap *= 2u;
    }
    if (lnv_mul_overflow_size((size_t)b->l0_cap, sizeof(LnvAudioPeak), &old_bytes)
        || lnv_mul_overflow_size((size_t)new_cap, sizeof(LnvAudioPeak), &new_bytes)) {
        return LNV_ERR_OUT_OF_MEMORY;
    }
    nb = (LnvAudioPeak *)lnv_realloc(b->alloc, b->l0_peaks, old_bytes, new_bytes, LNV_ALIGNOF(LnvAudioPeak));
    if (nb == NULL) return LNV_ERR_OUT_OF_MEMORY;
    b->l0_peaks = nb;
    b->l0_cap = new_cap;
    return LNV_OK;
}

LnvResult lnv_audio_waveform_builder_create(LnvContext *ctx, const LnvAudioWaveformDesc *desc,
                                            uint32_t channels, LnvAudioWaveformBuilder **out_builder)
{
    LnvAudioWaveformDesc d;
    const LnvAllocator *alloc;
    LnvAudioWaveformBuilder *b;

    if (out_builder != NULL) *out_builder = NULL;
    if (ctx == NULL || out_builder == NULL || channels == 0u || channels > LNV_AUDIO_MAX_CHANNELS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    if (desc != NULL) {
        size_t copy_n;
        if (desc->size < sizeof(uint32_t)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        d = lnv_audio_waveform_desc_default();
        copy_n = desc->size < sizeof(d) ? desc->size : sizeof(d);
        memcpy(&d, desc, copy_n);
        d.size = (uint32_t)sizeof(d);
    } else {
        d = lnv_audio_waveform_desc_default();
    }

    if (d.base_samples_per_bucket == 0u) d.base_samples_per_bucket = 256u;
    if (d.max_levels == 0u) d.max_levels = 8u;
    if (d.base_samples_per_bucket < LNV_AUDIO_WF_MIN_BUCKET
        || d.base_samples_per_bucket > LNV_AUDIO_WF_MAX_BUCKET
        || !lnv_is_pow2_size((size_t)d.base_samples_per_bucket)
        || d.max_levels > LNV_AUDIO_WF_MAX_LEVELS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    alloc = lnv_context_allocator(ctx);
    b = (LnvAudioWaveformBuilder *)lnv_alloc(alloc, sizeof(LnvAudioWaveformBuilder),
                                             LNV_ALIGNOF(LnvAudioWaveformBuilder));
    if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(b, 0, sizeof(*b));

    b->ctx = ctx;
    b->alloc = alloc;
    b->channels = channels;
    b->base_samples_per_bucket = d.base_samples_per_bucket;
    b->max_levels = d.max_levels;

    lnv_context_object_created(ctx);
    *out_builder = b;
    return LNV_OK;
}

LnvResult lnv_audio_waveform_builder_push_f32(LnvAudioWaveformBuilder *b, const float *interleaved_pcm,
                                              uint32_t frame_count)
{
    uint32_t f;
    uint32_t c;
    uint32_t ch;
    uint32_t bucket_len;
    LnvResult r;

    if (b == NULL || (frame_count > 0u && interleaved_pcm == NULL)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (frame_count == 0u) return LNV_OK;

    ch = b->channels;
    bucket_len = b->base_samples_per_bucket;

    /* Before anything is taken: if this fails, the caller can push the same frames again. */
    r = lnv_wf_reserve_l0_(b, ((uint64_t)b->cur_frames + (uint64_t)frame_count) / (uint64_t)bucket_len);
    if (r != LNV_OK) return r;

    for (f = 0u; f < frame_count; f++) {
        const float *row = interleaved_pcm + (size_t)f * (size_t)ch;
        for (c = 0u; c < ch; c++) {
            float v = row[c];
            if (!isfinite(v)) v = 0.0f;
            if (b->cur_frames == 0u && c == 0u) {
                b->cur_min = v;
                b->cur_max = v;
            } else {
                if (v < b->cur_min) b->cur_min = v;
                if (v > b->cur_max) b->cur_max = v;
            }
        }
        b->cur_frames++;
        if (b->cur_frames >= bucket_len) {
            b->l0_peaks[b->l0_count].min_sample = b->cur_min;
            b->l0_peaks[b->l0_count].max_sample = b->cur_max;
            b->l0_count++;
            b->cur_frames = 0u;
            b->cur_min = 0.0f;
            b->cur_max = 0.0f;
        }
    }

    return LNV_OK;
}

LnvResult lnv_audio_waveform_builder_finish(LnvAudioWaveformBuilder *b,
                                            LnvAudioWaveform **out_waveform)
{
    LnvAudioWaveform *wf;
    uint32_t l0_total;
    size_t l0_bytes;
    uint32_t lvl;

    if (out_waveform != NULL) *out_waveform = NULL;
    if (b == NULL || out_waveform == NULL) return LNV_ERR_INVALID_ARGUMENT;

    wf = (LnvAudioWaveform *)lnv_alloc(b->alloc, sizeof(LnvAudioWaveform), LNV_ALIGNOF(LnvAudioWaveform));
    if (wf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(wf, 0, sizeof(*wf));
    wf->ctx = b->ctx;
    wf->alloc = b->alloc;

    l0_total = b->l0_count + (b->cur_frames > 0u ? 1u : 0u);
    if (l0_total == 0u) {
        wf->level_count = 0u;
        lnv_context_object_created(b->ctx);
        *out_waveform = wf;
        return LNV_OK;
    }

    if (lnv_mul_overflow_size((size_t)l0_total, sizeof(LnvAudioPeak), &l0_bytes)) {
        lnv_free(b->alloc, wf, sizeof(LnvAudioWaveform), LNV_ALIGNOF(LnvAudioWaveform));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    wf->level_data[0] = (LnvAudioPeak *)lnv_alloc(b->alloc, l0_bytes, LNV_ALIGNOF(LnvAudioPeak));
    if (wf->level_data[0] == NULL) {
        lnv_free(b->alloc, wf, sizeof(LnvAudioWaveform), LNV_ALIGNOF(LnvAudioWaveform));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (b->l0_count > 0u) {
        memcpy(wf->level_data[0], b->l0_peaks, (size_t)b->l0_count * sizeof(LnvAudioPeak));
    }
    if (b->cur_frames > 0u) {
        wf->level_data[0][b->l0_count].min_sample = b->cur_min;
        wf->level_data[0][b->l0_count].max_sample = b->cur_max;
    }
    wf->level_counts[0] = l0_total;
    wf->level_count = 1u;

    for (lvl = 1u; lvl < b->max_levels; lvl++) {
        uint32_t prev_n = wf->level_counts[lvl - 1u];
        const LnvAudioPeak *prev = wf->level_data[lvl - 1u];
        uint32_t next_n;
        size_t next_bytes;
        LnvAudioPeak *dst;
        uint32_t i;

        if (prev_n <= 1u) break;
        next_n = (prev_n + 1u) / 2u;
        if (lnv_mul_overflow_size((size_t)next_n, sizeof(LnvAudioPeak), &next_bytes)) {
            goto fail;
        }
        dst = (LnvAudioPeak *)lnv_alloc(b->alloc, next_bytes, LNV_ALIGNOF(LnvAudioPeak));
        if (dst == NULL) goto fail;

        for (i = 0u; i < next_n; i++) {
            uint32_t a = i * 2u;
            uint32_t b_idx = a + 1u;
            if (b_idx < prev_n) {
                dst[i].min_sample = prev[a].min_sample < prev[b_idx].min_sample
                    ? prev[a].min_sample : prev[b_idx].min_sample;
                dst[i].max_sample = prev[a].max_sample > prev[b_idx].max_sample
                    ? prev[a].max_sample : prev[b_idx].max_sample;
            } else {
                dst[i] = prev[a];
            }
        }
        wf->level_data[lvl] = dst;
        wf->level_counts[lvl] = next_n;
        wf->level_count = lvl + 1u;
    }

    lnv_context_object_created(b->ctx);
    *out_waveform = wf;
    return LNV_OK;

fail:
    for (lvl = 0u; lvl < wf->level_count; lvl++) {
        if (wf->level_data[lvl] != NULL) {
            lnv_free(b->alloc, wf->level_data[lvl],
                     (size_t)wf->level_counts[lvl] * sizeof(LnvAudioPeak), LNV_ALIGNOF(LnvAudioPeak));
        }
    }
    lnv_free(b->alloc, wf, sizeof(LnvAudioWaveform), LNV_ALIGNOF(LnvAudioWaveform));
    return LNV_ERR_OUT_OF_MEMORY;
}

void lnv_audio_waveform_builder_destroy(LnvAudioWaveformBuilder *b)
{
    const LnvAllocator *alloc;
    LnvContext *ctx;
    if (b == NULL) return;
    alloc = b->alloc;
    ctx = b->ctx;
    if (b->l0_peaks != NULL) {
        lnv_free(alloc, b->l0_peaks, (size_t)b->l0_cap * sizeof(LnvAudioPeak), LNV_ALIGNOF(LnvAudioPeak));
    }
    lnv_free(alloc, b, sizeof(LnvAudioWaveformBuilder), LNV_ALIGNOF(LnvAudioWaveformBuilder));
    lnv_context_object_destroyed(ctx);
}

void lnv_audio_waveform_destroy(LnvAudioWaveform *wf)
{
    const LnvAllocator *alloc;
    LnvContext *ctx;
    uint32_t lvl;
    if (wf == NULL) return;
    alloc = wf->alloc;
    ctx = wf->ctx;
    for (lvl = 0u; lvl < wf->level_count; lvl++) {
        if (wf->level_data[lvl] != NULL) {
            lnv_free(alloc, wf->level_data[lvl],
                     (size_t)wf->level_counts[lvl] * sizeof(LnvAudioPeak), LNV_ALIGNOF(LnvAudioPeak));
        }
    }
    lnv_free(alloc, wf, sizeof(LnvAudioWaveform), LNV_ALIGNOF(LnvAudioWaveform));
    lnv_context_object_destroyed(ctx);
}

uint32_t lnv_audio_waveform_level_count(const LnvAudioWaveform *wf)
{
    if (wf == NULL) return 0u;
    return wf->level_count;
}

uint32_t lnv_audio_waveform_level_peaks(const LnvAudioWaveform *wf, uint32_t level,
                                        const LnvAudioPeak **out_peaks)
{
    if (out_peaks != NULL) *out_peaks = NULL;
    if (wf == NULL || level >= wf->level_count) return 0u;
    if (out_peaks != NULL) *out_peaks = wf->level_data[level];
    return wf->level_counts[level];
}
