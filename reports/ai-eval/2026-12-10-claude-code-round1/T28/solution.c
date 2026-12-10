/*
 * T28 - 10-band EQ + master Limiter + time Stretch DSP pipeline.
 *
 * Standard-mode (F32 mixing) offline output, one stream, and three DSP nodes:
 *
 *     stream  -> LNV_AUDIO_DSP_EQ      (10 bands)
 *     stream  -> LNV_AUDIO_DSP_STRETCH (tempo / time stretch)
 *     master  -> LNV_AUDIO_DSP_LIMITER (bus-wide peak limiter)
 *
 * DSP is configured on the owner thread only; the real-time callback never
 * allocates, locks, logs or performs I/O (RFC-0012). Every LnvResult is
 * checked and all DSP handles are destroyed in reverse creation order.
 */

#include "lunivect/audio.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define TRY_GOTO(expr)                   \
    do {                                 \
        r = (expr);                      \
        if (r != LNV_OK) goto fail;      \
    } while (0)

#define LNV_SKILL_SAMPLE_RATE   48000u
#define LNV_SKILL_CHANNELS      2u
#define LNV_SKILL_PERIOD        512u
#define LNV_SKILL_BLOCKS        8u
#define LNV_SKILL_RING_FRAMES   8192u
#define LNV_SKILL_EQ_BANDS      10u

static void lnv_skill_fill_tone(float *dst, uint32_t frames, uint32_t start_frame)
{
    const float step = 6.28318530718f * 220.0f / (float)LNV_SKILL_SAMPLE_RATE;
    uint32_t i;
    for (i = 0u; i < frames; ++i) {
        float s = 0.6f * sinf(step * (float)(start_frame + i));
        dst[(size_t)i * LNV_SKILL_CHANNELS + 0u] = s;
        dst[(size_t)i * LNV_SKILL_CHANNELS + 1u] = s;
    }
}

LnvResult lnv_skill_dsp_pipeline_offline(LnvContext *ctx, LnvAudioChainInfo *out_info)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioDspDesc eq_desc = lnv_audio_dsp_desc_default();
    LnvAudioDspDesc lim_desc = lnv_audio_dsp_desc_default();
    LnvAudioDspDesc str_desc = lnv_audio_dsp_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioDsp eq = {0u};
    LnvAudioDsp limiter = {0u};
    LnvAudioDsp stretch = {0u};
    LnvAudioChainInfo info;
    float pcm_in[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    float pcm_out[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    uint32_t blk, frame = 0u;
    LnvResult r = LNV_OK;

    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&info, 0, sizeof(info));
    memset(pcm_out, 0, sizeof(pcm_out));

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    /* EQ / Limiter / Stretch require F32 mixing, i.e. STANDARD mode. */
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = LNV_SKILL_SAMPLE_RATE;
    od.spec.channels = LNV_SKILL_CHANNELS;
    od.desired_period_frames = LNV_SKILL_PERIOD;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = LNV_SKILL_RING_FRAMES;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream));
    TRY_GOTO(lnv_audio_stream_set_gain(out, stream, 0.9f));
    TRY_GOTO(lnv_audio_stream_play(out, stream));

    /* ---- 1) 10-band EQ on the stream -------------------------------------- */
    eq_desc.kind = LNV_AUDIO_DSP_EQ;
    eq_desc.stream = stream;
    eq_desc.eq_band_count = LNV_SKILL_EQ_BANDS;
    TRY_GOTO(lnv_audio_dsp_create(out, &eq_desc, &eq));

    /* ---- 2) Limiter on the master bus ------------------------------------- */
    lim_desc.kind = LNV_AUDIO_DSP_LIMITER;
    lim_desc.bus = lnv_audio_output_master_bus(out);
    TRY_GOTO(lnv_audio_dsp_create(out, &lim_desc, &limiter));

    /* ---- 3) Time stretch on the stream ------------------------------------ */
    str_desc.kind = LNV_AUDIO_DSP_STRETCH;
    str_desc.stream = stream;
    TRY_GOTO(lnv_audio_dsp_create(out, &str_desc, &stretch));

    /* ---- run the chain offline -------------------------------------------- */
    for (blk = 0u; blk < LNV_SKILL_BLOCKS; ++blk) {
        uint32_t written = 0u;
        lnv_skill_fill_tone(pcm_in, LNV_SKILL_PERIOD, frame);
        TRY_GOTO(lnv_audio_stream_write_pcm(out, stream, pcm_in, LNV_SKILL_PERIOD, &written));
        frame += written;
        TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, LNV_SKILL_PERIOD));
    }

    TRY_GOTO(lnv_audio_output_chain_info(out, &info));
    if (!info.dsp_active) {
        fprintf(stderr, "chain_info reports no active DSP after attaching EQ/Limiter/Stretch\n");
        r = LNV_ERR_PRECONDITION;
        goto fail;
    }
    if (out_info != NULL) *out_info = info;

fail:
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_skill_dsp_pipeline_offline failed (%d): %s\n",
                (int)r, lnv_context_last_error(ctx));
    }
    /* Reverse creation order: Stretch -> Limiter -> EQ -> stream -> output. */
    if (stretch.id != 0u) lnv_audio_dsp_destroy(out, stretch);
    if (limiter.id != 0u) lnv_audio_dsp_destroy(out, limiter);
    if (eq.id != 0u) lnv_audio_dsp_destroy(out, eq);
    if (stream.id != 0u) lnv_audio_stream_destroy(out, stream);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return r;
}
