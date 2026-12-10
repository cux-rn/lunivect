#include "lunivect/audio.h"
#include <string.h>

LnvResult run_offline_audio_transport(LnvContext *ctx)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream st = {0u};
    float in_buf[512 * 2];
    float out_buf[512 * 2];
    uint32_t written = 0u;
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

    r = lnv_audio_stream_play(out, st);
    if (r != LNV_OK) goto fail;

    memset(in_buf, 0, sizeof(in_buf));
    r = lnv_audio_stream_write_pcm(out, st, in_buf, 512u, &written);
    if (r != LNV_OK) goto fail;

    r = lnv_audio_output_render_offline(out, out_buf, 512u);

fail:
    if (st.id != 0u) lnv_audio_stream_destroy(out, st);
    if (out) lnv_audio_output_close(out);
    if (eng) lnv_audio_engine_destroy(eng);
    return r;
}
