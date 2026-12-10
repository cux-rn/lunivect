/*
 * Lunivect Game2D - optional 2D polyphonic one-shot SFX pool (compiled only when LNV_HAS_AUDIO).
 * (T4-G2D-01, RFC-0020 §7.3).
 * SPDX-License-Identifier: MIT
 */
#include "g2d_internal.h"
#include "lunivect/core/overflow.h"

#if defined(LNV_HAS_AUDIO)

#define G2D_SFX_MAX_VOICES_ 64u
#define G2D_SFX_MAX_FRAMES_ (48000u * 30u) /* 30 s max per one-shot clip */

typedef struct G2dSfxClip_ {
    float   *pcm_f32_stereo; /* interleaved stereo F32 at pool->sample_rate */
    uint32_t frames;
} G2dSfxClip_;

typedef struct G2dSfxVoice_ {
    LnvAudioStream stream;
    uint64_t       play_seq;
} G2dSfxVoice_;

struct LnvG2dSfxPool {
    const LnvAllocator *alloc;
    LnvAudioOutput     *output;
    uint32_t            sample_rate;
    G2dSfxVoice_       *voices;
    uint32_t            voice_count;
    uint64_t            next_seq;
    LnvHandleTable      clips;
};

static void g2d_sfx_free_clip_(const LnvAllocator *alloc, G2dSfxClip_ *c)
{
    if (c == NULL) return;
    if (c->pcm_f32_stereo != NULL) {
        lnv_free(alloc, c->pcm_f32_stereo, (size_t)c->frames * 2u * sizeof(float), LNV_ALIGNOF(float));
        c->pcm_f32_stereo = NULL;
    }
    c->frames = 0u;
}

LnvResult lnv_g2d_sfx_pool_create(LnvContext *ctx, LnvAudioOutput *output, uint32_t max_voices,
                                  LnvG2dSfxPool **out_pool)
{
    const LnvAllocator *alloc;
    LnvG2dSfxPool *pool;
    LnvAudioChainInfo ci;
    uint32_t nvoices, i, created = 0u;
    LnvResult r;

    if (out_pool != NULL) *out_pool = NULL;
    if (ctx == NULL || output == NULL || out_pool == NULL) return LNV_ERR_INVALID_ARGUMENT;

    nvoices = max_voices == 0u ? 16u : max_voices;
    if (nvoices > G2D_SFX_MAX_VOICES_) nvoices = G2D_SFX_MAX_VOICES_;

    memset(&ci, 0, sizeof(ci));
    r = lnv_audio_output_chain_info(output, &ci);
    if (r != LNV_OK) return r;

    alloc = lnv_context_allocator(ctx);
    pool = (LnvG2dSfxPool *)lnv_alloc(alloc, sizeof(LnvG2dSfxPool), LNV_ALIGNOF(LnvG2dSfxPool));
    if (pool == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(pool, 0, sizeof(*pool));
    pool->alloc = alloc;
    pool->output = output;
    pool->sample_rate = ci.device_spec.sample_rate != 0u ? ci.device_spec.sample_rate : 48000u;

    r = lnv_handle_table_init(&pool->clips, alloc, sizeof(G2dSfxClip_), LNV_ALIGNOF(G2dSfxClip_),
                              LNV_HANDLE_TAG_G2D_SFX, 0u);
    if (r != LNV_OK) {
        lnv_free(alloc, pool, sizeof(LnvG2dSfxPool), LNV_ALIGNOF(LnvG2dSfxPool));
        return r;
    }

    pool->voices = (G2dSfxVoice_ *)lnv_alloc_array(alloc, nvoices, sizeof(G2dSfxVoice_), LNV_ALIGNOF(G2dSfxVoice_));
    if (pool->voices == NULL) {
        lnv_handle_table_destroy(&pool->clips);
        lnv_free(alloc, pool, sizeof(LnvG2dSfxPool), LNV_ALIGNOF(LnvG2dSfxPool));
        return LNV_ERR_OUT_OF_MEMORY;
    }
    memset(pool->voices, 0, (size_t)nvoices * sizeof(G2dSfxVoice_));
    pool->voice_count = nvoices;

    for (i = 0u; i < nvoices; ++i) {
        LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
        sd.source_spec.format = LNV_AUDIO_FMT_F32;
        sd.source_spec.sample_rate = pool->sample_rate;
        sd.source_spec.channels = 2u;
        sd.ring_capacity_frames = pool->sample_rate / 2u; /* 500 ms pre-allocated one-shot ring */
        r = lnv_audio_stream_create(output, &sd, &pool->voices[i].stream);
        if (r != LNV_OK) {
            uint32_t j;
            for (j = 0u; j < created; ++j) {
                lnv_audio_stream_destroy(output, pool->voices[j].stream);
            }
            lnv_free(alloc, pool->voices, (size_t)nvoices * sizeof(G2dSfxVoice_), LNV_ALIGNOF(G2dSfxVoice_));
            lnv_handle_table_destroy(&pool->clips);
            lnv_free(alloc, pool, sizeof(LnvG2dSfxPool), LNV_ALIGNOF(LnvG2dSfxPool));
            return r;
        }
        ++created;
    }

    *out_pool = pool;
    return LNV_OK;
}

void lnv_g2d_sfx_pool_destroy(LnvG2dSfxPool *pool)
{
    const LnvAllocator *alloc;
    uint32_t i, cur = 0u;
    uint64_t h = 0u;
    void *p = NULL;
    if (pool == NULL) return;
    alloc = pool->alloc;

    for (i = 0u; i < pool->voice_count; ++i) {
        if (pool->voices[i].stream.id != 0u) {
            lnv_audio_stream_destroy(pool->output, pool->voices[i].stream);
        }
    }
    if (pool->voices != NULL) {
        lnv_free(alloc, pool->voices, (size_t)pool->voice_count * sizeof(G2dSfxVoice_), LNV_ALIGNOF(G2dSfxVoice_));
    }
    while (lnv_handle_table_next(&pool->clips, &cur, &h, &p)) {
        g2d_sfx_free_clip_(alloc, (G2dSfxClip_ *)p);
    }
    lnv_handle_table_destroy(&pool->clips);
    lnv_free(alloc, pool, sizeof(LnvG2dSfxPool), LNV_ALIGNOF(LnvG2dSfxPool));
}

static float g2d_read_sample_f32_(LnvAudioFormat fmt, const void *pcm, size_t sample_idx)
{
    if (fmt == LNV_AUDIO_FMT_F32) {
        return ((const float *)pcm)[sample_idx];
    }
    return (float)((const int16_t *)pcm)[sample_idx] * (1.0f / 32768.0f);
}

LnvResult lnv_g2d_sfx_load_pcm(LnvG2dSfxPool *pool, const LnvAudioSpec *spec,
                               const void *pcm, uint64_t frames, LnvG2dSfx *out_sfx)
{
    uint64_t dst_frames64;
    uint32_t dst_frames, i;
    float *buf;
    uint64_t h = 0u;
    void *slot = NULL;
    G2dSfxClip_ *clip;
    LnvResult r;

    if (out_sfx != NULL) out_sfx->id = 0u;
    if (pool == NULL || spec == NULL || pcm == NULL || frames == 0u || out_sfx == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (spec->format != LNV_AUDIO_FMT_F32 && spec->format != LNV_AUDIO_FMT_S16) {
        return LNV_ERR_UNSUPPORTED;
    }
    if ((spec->channels != 1u && spec->channels != 2u) || spec->sample_rate == 0u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (frames > G2D_SFX_MAX_FRAMES_) return LNV_ERR_LIMIT_EXCEEDED;

    dst_frames64 = (frames * (uint64_t)pool->sample_rate + (uint64_t)spec->sample_rate - 1u) /
                   (uint64_t)spec->sample_rate;
    if (dst_frames64 == 0u) dst_frames64 = 1u;
    if (dst_frames64 > G2D_SFX_MAX_FRAMES_) return LNV_ERR_LIMIT_EXCEEDED;
    dst_frames = (uint32_t)dst_frames64;

    buf = (float *)lnv_alloc_array(pool->alloc, (size_t)dst_frames * 2u, sizeof(float), LNV_ALIGNOF(float));
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    /* Convert + linear resample into stereo F32 at pool->sample_rate once at load time. */
    for (i = 0u; i < dst_frames; ++i) {
        double src_pos = ((double)i * (double)spec->sample_rate) / (double)pool->sample_rate;
        uint64_t i0 = (uint64_t)src_pos;
        uint64_t i1 = i0 + 1u < frames ? i0 + 1u : frames - 1u;
        float frac = (float)(src_pos - (double)i0);
        float l0, r0, l1, r1;
        if (i0 >= frames) i0 = frames - 1u;
        if (spec->channels == 1u) {
            l0 = r0 = g2d_read_sample_f32_(spec->format, pcm, (size_t)i0);
            l1 = r1 = g2d_read_sample_f32_(spec->format, pcm, (size_t)i1);
        } else {
            l0 = g2d_read_sample_f32_(spec->format, pcm, (size_t)(i0 * 2u));
            r0 = g2d_read_sample_f32_(spec->format, pcm, (size_t)(i0 * 2u + 1u));
            l1 = g2d_read_sample_f32_(spec->format, pcm, (size_t)(i1 * 2u));
            r1 = g2d_read_sample_f32_(spec->format, pcm, (size_t)(i1 * 2u + 1u));
        }
        buf[i * 2u] = lnv_lerpf(l0, l1, frac);
        buf[i * 2u + 1u] = lnv_lerpf(r0, r1, frac);
    }

    r = lnv_handle_table_create(&pool->clips, &h, &slot);
    if (r != LNV_OK) {
        lnv_free(pool->alloc, buf, (size_t)dst_frames * 2u * sizeof(float), LNV_ALIGNOF(float));
        return r;
    }
    clip = (G2dSfxClip_ *)slot;
    clip->pcm_f32_stereo = buf;
    clip->frames = dst_frames;
    out_sfx->id = h;
    return LNV_OK;
}

void lnv_g2d_sfx_destroy(LnvG2dSfxPool *pool, LnvG2dSfx sfx)
{
    G2dSfxClip_ *clip;
    if (pool == NULL || sfx.id == 0u) return;
    clip = (G2dSfxClip_ *)lnv_handle_table_get(&pool->clips, sfx.id);
    if (clip == NULL) return;
    g2d_sfx_free_clip_(pool->alloc, clip);
    (void)lnv_handle_table_release(&pool->clips, sfx.id);
}

LnvResult lnv_g2d_sfx_play(LnvG2dSfxPool *pool, LnvG2dSfx sfx, float gain, float pan)
{
    const G2dSfxClip_ *clip;
    uint32_t i, chosen = 0u;
    bool found_idle = false;
    uint64_t oldest_seq = UINT64_MAX;
    uint32_t written = 0u, to_write;
    LnvResult r;

    if (pool == NULL || !isfinite(gain) || gain < 0.0f || !isfinite(pan)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    clip = (const G2dSfxClip_ *)lnv_handle_table_get(&pool->clips, sfx.id);
    if (clip == NULL) return LNV_ERR_STALE_HANDLE;
    if (pool->voice_count == 0u) return LNV_ERR_BUSY;

    pan = lnv_clampf(pan, -1.0f, 1.0f);

    /* Choose an idle voice (STOPPED/ENDED), or steal the oldest playing voice (zero alloc). */
    for (i = 0u; i < pool->voice_count; ++i) {
        LnvAudioPosition pos;
        if (lnv_audio_stream_position(pool->output, pool->voices[i].stream, &pos) == LNV_OK) {
            if (pos.state == LNV_AUDIO_STREAM_STOPPED || pos.state == LNV_AUDIO_STREAM_ENDED) {
                chosen = i;
                found_idle = true;
                break;
            }
        }
        if (pool->voices[i].play_seq < oldest_seq) {
            oldest_seq = pool->voices[i].play_seq;
            chosen = i;
        }
    }
    LNV_UNUSED(found_idle);

    {
        LnvAudioStream st = pool->voices[chosen].stream;
        uint32_t writable;
        r = lnv_audio_stream_seek_reset(pool->output, st, 0);
        if (r != LNV_OK) return r;
        r = lnv_audio_stream_set_gain(pool->output, st, gain);
        if (r != LNV_OK) return r;
        r = lnv_audio_stream_set_pan(pool->output, st, pan);
        if (r != LNV_OK) return r;
        writable = lnv_audio_stream_writable_frames(pool->output, st);
        to_write = clip->frames < writable ? clip->frames : writable;
        if (to_write > 0u) {
            r = lnv_audio_stream_write_pcm(pool->output, st, clip->pcm_f32_stereo, to_write, &written);
            if (r != LNV_OK) return r;
        }
        /* Mark EOS so the one-shot voice transitions cleanly to ENDED instead of underrunning (KI-057). */
        r = lnv_audio_stream_mark_eos(pool->output, st);
        if (r != LNV_OK) return r;
        r = lnv_audio_stream_play(pool->output, st);
        if (r != LNV_OK) return r;
        pool->voices[chosen].play_seq = ++pool->next_seq;
    }
    return LNV_OK;
}

#else

/* Keep translation unit non-empty in strict ISO C17 builds when LNV_ENABLE_AUDIO=OFF. */
typedef int g2d_sfx_disabled_tu_;

#endif /* defined(LNV_HAS_AUDIO) */
