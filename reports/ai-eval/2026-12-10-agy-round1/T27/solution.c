#include "lunivect/audio.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define TRY_GOTO(expr)              \
    do {                            \
        r = (expr);                 \
        if (r != LNV_OK) goto fail; \
    } while (0)

LnvResult lnv_t27_verify_bitperfect_passthrough(LnvContext *ctx)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioDsp eq = {0u};
    LnvAudioChainInfo info;
    int16_t pcm_in[512 * 2];
    int16_t pcm_out[512 * 2];
    uint32_t written = 0u;
    uint32_t i;
    LnvResult dsp_r;
    LnvResult r = LNV_OK;

    if (ctx == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    od.mode = LNV_AUDIO_MODE_BITPERFECT;
    od.spec.format = LNV_AUDIO_FMT_S16;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 4096u;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream));
    TRY_GOTO(lnv_audio_stream_play(out, stream));

    for (i = 0u; i < 512u * 2u; ++i) {
        pcm_in[i] = (int16_t)((i & 1u) ? -1024 : 1024);
    }
    memset(pcm_out, 0, sizeof(pcm_out));

    TRY_GOTO(lnv_audio_stream_write_pcm(out, stream, pcm_in, 512u, &written));
    TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, 512u));

    memset(&info, 0, sizeof(info));
    TRY_GOTO(lnv_audio_output_chain_info(out, &info));
    if (!(info.is_bitperfect && !info.dsp_active && !info.is_resampled)) {
        r = LNV_ERR_PRECONDITION;
        goto fail;
    }

    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.stream = stream;
    dd.eq_band_count = 3u;
    dsp_r = lnv_audio_dsp_create(out, &dd, &eq);
    if (dsp_r == LNV_OK) {
        r = LNV_ERR_PRECONDITION;
        goto fail;
    }

fail:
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
