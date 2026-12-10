#include "lunivect/audio.h"

LnvResult build_dsp_chain(LnvContext *ctx)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream st = {0u};
    LnvAudioDsp eq = {0u}, stretch = {0u}, lim = {0u};
    LnvResult r;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    r = lnv_audio_engine_create(ctx, &ed, &eng);
    if (r != LNV_OK) goto fail;

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    r = lnv_audio_output_open(eng, &od, &out);
    if (r != LNV_OK) goto fail;

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 4096u;
    r = lnv_audio_stream_create(out, &sd, &st);
    if (r != LNV_OK) goto fail;

    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.stream = st;
    dd.eq_band_count = 10u;
    r = lnv_audio_dsp_create(out, &dd, &eq);
    if (r != LNV_OK) goto fail;

    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_STRETCH;
    dd.stream = st;
    r = lnv_audio_dsp_create(out, &dd, &stretch);
    if (r != LNV_OK) goto fail;

    dd = lnv_audio_dsp_desc_default();
    dd.kind = LNV_AUDIO_DSP_LIMITER;
    dd.bus = lnv_audio_output_master_bus(out);
    r = lnv_audio_dsp_create(out, &dd, &lim);

fail:
    if (lim.id != 0u) lnv_audio_dsp_destroy(out, lim);
    if (stretch.id != 0u) lnv_audio_dsp_destroy(out, stretch);
    if (eq.id != 0u) lnv_audio_dsp_destroy(out, eq);
    if (st.id != 0u) lnv_audio_stream_destroy(out, st);
    if (out) lnv_audio_output_close(out);
    if (eng) lnv_audio_engine_destroy(eng);
    return r;
}
