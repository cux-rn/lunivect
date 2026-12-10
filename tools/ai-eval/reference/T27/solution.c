#include "lunivect/audio.h"

LnvResult verify_bitperfect_passthrough(LnvContext *ctx, bool *out_ok)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioChainInfo info;
    LnvResult r;

    if (out_ok) *out_ok = false;
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    r = lnv_audio_engine_create(ctx, &ed, &eng);
    if (r != LNV_OK) goto fail;

    od.mode = LNV_AUDIO_MODE_BITPERFECT;
    od.spec.format = LNV_AUDIO_FMT_S16;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    r = lnv_audio_output_open(eng, &od, &out);
    if (r != LNV_OK) goto fail;

    r = lnv_audio_output_chain_info(out, &info);
    if (r == LNV_OK && out_ok) {
        *out_ok = info.is_bitperfect && !info.dsp_active && !info.is_resampled;
    }

fail:
    if (out) lnv_audio_output_close(out);
    if (eng) lnv_audio_engine_destroy(eng);
    return r;
}
