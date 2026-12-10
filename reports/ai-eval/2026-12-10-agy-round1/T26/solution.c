#include "lunivect/audio.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define TRY_GOTO(expr)              \
    do {                            \
        r = (expr);                 \
        if (r != LNV_OK) goto fail; \
    } while (0)

LnvResult lnv_t26_mix_dual_streams_offline(LnvContext *ctx, LnvAudioPosition *out_pos)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream_a = {0u};
    LnvAudioStream stream_b = {0u};
    LnvAudioPosition pos_a;
    LnvAudioPosition pos_b;
    float pcm_a[512 * 2];
    float pcm_b[512 * 2];
    float pcm_out[512 * 2];
    uint32_t written_a = 0u;
    uint32_t written_b = 0u;
    uint32_t i;
    LnvResult r = LNV_OK;

    if (ctx == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 44100u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 4096u;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream_a));
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream_b));

    TRY_GOTO(lnv_audio_stream_set_gain(out, stream_a, 0.75f));
    TRY_GOTO(lnv_audio_stream_set_gain(out, stream_b, 0.25f));
    TRY_GOTO(lnv_audio_stream_play(out, stream_a));
    TRY_GOTO(lnv_audio_stream_play(out, stream_b));

    for (i = 0u; i < 512u * 2u; ++i) {
        pcm_a[i] = 0.4f;
        pcm_b[i] = -0.2f;
    }
    memset(pcm_out, 0, sizeof(pcm_out));

    TRY_GOTO(lnv_audio_stream_write_pcm(out, stream_a, pcm_a, 512u, &written_a));
    TRY_GOTO(lnv_audio_stream_write_pcm(out, stream_b, pcm_b, 512u, &written_b));
    TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, 512u));

    memset(&pos_a, 0, sizeof(pos_a));
    memset(&pos_b, 0, sizeof(pos_b));
    TRY_GOTO(lnv_audio_stream_position(out, stream_a, &pos_a));
    TRY_GOTO(lnv_audio_stream_position(out, stream_b, &pos_b));
    LNV_UNUSED(pos_b);
    if (out_pos != NULL) {
        *out_pos = pos_a;
    }

fail:
    if (stream_b.id != 0u) {
        lnv_audio_stream_destroy(out, stream_b);
    }
    if (stream_a.id != 0u) {
        lnv_audio_stream_destroy(out, stream_a);
    }
    if (out != NULL) {
        lnv_audio_output_close(out);
    }
    if (eng != NULL) {
        lnv_audio_engine_destroy(eng);
    }
    return r;
}
