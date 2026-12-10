#include "lunivect/audio.h"
#include "lunivect/media.h"
#include <string.h>

LnvResult pump_memory_wav_offline(LnvContext *ctx, const void *wav_data, size_t wav_size)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvMediaAudioDecoderDesc dd;
    LnvMediaAudioFeederDesc fd;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream st = {0u};
    LnvMediaSource *src = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    LnvMediaAudioFeeder *feeder = NULL;
    LnvAudioSpec spec;
    float out_pcm[512 * 2];
    uint32_t pushed = 0u;
    LnvResult r;

    r = lnv_media_source_open_memory(ctx, wav_data, wav_size, NULL, &src);
    if (r != LNV_OK) goto fail;

    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.output_format = LNV_AUDIO_FMT_F32;
    r = lnv_media_audio_decoder_create(src, &dd, &dec);
    if (r != LNV_OK) goto fail;

    r = lnv_media_audio_decoder_spec(dec, &spec);
    if (r != LNV_OK) goto fail;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    r = lnv_audio_engine_create(ctx, &ed, &eng);
    if (r != LNV_OK) goto fail;

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec = spec;
    od.desired_period_frames = 512u;
    r = lnv_audio_output_open(eng, &od, &out);
    if (r != LNV_OK) goto fail;

    sd.source_spec = spec;
    sd.ring_capacity_frames = 4096u;
    r = lnv_audio_stream_create(out, &sd, &st);
    if (r != LNV_OK) goto fail;
    r = lnv_audio_stream_play(out, st);
    if (r != LNV_OK) goto fail;

    memset(&fd, 0, sizeof(fd));
    fd.size = (uint32_t)sizeof(fd);
    fd.flags = LNV_MEDIA_FEEDER_MANUAL;
    r = lnv_media_audio_feeder_create(ctx, out, st, dec, &fd, &feeder);
    if (r != LNV_OK) goto fail;

    r = lnv_media_audio_feeder_pump(feeder, 512u, &pushed);
    if (r != LNV_OK) goto fail;
    r = lnv_audio_output_render_offline(out, out_pcm, 512u);

fail:
    if (feeder) lnv_media_audio_feeder_destroy(feeder);
    if (dec) lnv_media_audio_decoder_destroy(dec);
    if (src) lnv_media_source_destroy(src);
    if (st.id != 0u) lnv_audio_stream_destroy(out, st);
    if (out) lnv_audio_output_close(out);
    if (eng) lnv_audio_engine_destroy(eng);
    return r;
}
