#include "lunivect/audio.h"
#include <string.h>

LnvResult mix_two_streams_offline(LnvContext *ctx, LnvAudioPosition *out_pos_a)
{
    LnvAudioEngineDesc engine_desc = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc output_desc = lnv_audio_output_desc_default();
    LnvAudioStreamDesc stream_desc = lnv_audio_stream_desc_default();
    LnvAudioEngine *engine = NULL;
    LnvAudioOutput *output = NULL;
    LnvAudioStream voice_a = {0u};
    LnvAudioStream voice_b = {0u};
    float buf_a[256 * 2];
    float buf_b[256 * 2];
    float mixed[256 * 2];
    uint32_t wrote_a = 0u, wrote_b = 0u, k;
    LnvResult rc;

    engine_desc.flags = LNV_AUDIO_ENGINE_OFFLINE;
    rc = lnv_audio_engine_create(ctx, &engine_desc, &engine);
    if (rc != LNV_OK) goto cleanup;

    output_desc.mode = LNV_AUDIO_MODE_STANDARD;
    output_desc.spec.format = LNV_AUDIO_FMT_F32;
    output_desc.spec.sample_rate = 44100u;
    output_desc.spec.channels = 2u;
    output_desc.desired_period_frames = 256u;
    rc = lnv_audio_output_open(engine, &output_desc, &output);
    if (rc != LNV_OK) goto cleanup;

    stream_desc.source_spec = output_desc.spec;
    stream_desc.ring_capacity_frames = 2048u;
    rc = lnv_audio_stream_create(output, &stream_desc, &voice_a);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_stream_create(output, &stream_desc, &voice_b);
    if (rc != LNV_OK) goto cleanup;

    rc = lnv_audio_stream_set_gain(output, voice_a, 0.75f);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_stream_set_gain(output, voice_b, 0.25f);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_stream_play(output, voice_a);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_stream_play(output, voice_b);
    if (rc != LNV_OK) goto cleanup;

    for (k = 0u; k < 256u * 2u; ++k) {
        buf_a[k] = 0.2f;
        buf_b[k] = -0.1f;
    }
    rc = lnv_audio_stream_write_pcm(output, voice_a, buf_a, 256u, &wrote_a);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_stream_write_pcm(output, voice_b, buf_b, 256u, &wrote_b);
    if (rc != LNV_OK) goto cleanup;

    rc = lnv_audio_output_render_offline(output, mixed, 256u);
    if (rc != LNV_OK) goto cleanup;

    if (out_pos_a != NULL) {
        rc = lnv_audio_stream_position(output, voice_a, out_pos_a);
    }

cleanup:
    if (voice_b.id != 0u) lnv_audio_stream_destroy(output, voice_b);
    if (voice_a.id != 0u) lnv_audio_stream_destroy(output, voice_a);
    if (output != NULL) lnv_audio_output_close(output);
    if (engine != NULL) lnv_audio_engine_destroy(engine);
    return rc;
}
