#include "lunivect/audio.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define TRY_GOTO(expr)              \
    do {                            \
        r = (expr);                 \
        if (r != LNV_OK) goto fail; \
    } while (0)

LnvResult lnv_t28_build_dsp_pipeline(LnvContext *ctx)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioDspDesc eq_desc = lnv_audio_dsp_desc_default();
    LnvAudioDspDesc lim_desc = lnv_audio_dsp_desc_default();
    LnvAudioDspDesc stretch_desc = lnv_audio_dsp_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioDsp eq = {0u};
    LnvAudioDsp limiter = {0u};
    LnvAudioDsp stretch = {0u};
    float pcm_in[512 * 2];
    float pcm_out[512 * 2];
    uint32_t written = 0u;
    uint32_t i;
    LnvResult r = LNV_OK;

    if (ctx == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 4096u;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream));
    TRY_GOTO(lnv_audio_stream_play(out, stream));

    eq_desc.kind = LNV_AUDIO_DSP_EQ;
    eq_desc.stream = stream;
    eq_desc.eq_band_count = 10u;
    TRY_GOTO(lnv_audio_dsp_create(out, &eq_desc, &eq));

    lim_desc.kind = LNV_AUDIO_DSP_LIMITER;
    lim_desc.bus = lnv_audio_output_master_bus(out);
    TRY_GOTO(lnv_audio_dsp_create(out, &lim_desc, &limiter));

    stretch_desc.kind = LNV_AUDIO_DSP_STRETCH;
    stretch_desc.stream = stream;
    TRY_GOTO(lnv_audio_dsp_create(out, &stretch_desc, &stretch));

    for (i = 0u; i < 512u * 2u; ++i) {
        pcm_in[i] = 0.25f;
    }
    memset(pcm_out, 0, sizeof(pcm_out));

    TRY_GOTO(lnv_audio_stream_write_pcm(out, stream, pcm_in, 512u, &written));
    TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, 512u));

fail:
    if (stretch.id != 0u) {
        lnv_audio_dsp_destroy(out, stretch);
    }
    if (limiter.id != 0u) {
        lnv_audio_dsp_destroy(out, limiter);
    }
    if (eq.id != 0u) {
        lnv_audio_dsp_destroy(out, eq);
    }
    if (stream.id != 0u) {
        lnv_audio_stream_destroy(out, stream);
    }
    if (out != NULL) {
        lnv_audio_output_close(out);
    }
    if (eng != NULL) {
        lnv_audio_engine_destroy(eng);
    }
    return r;
}
