#include "lunivect/audio.h"
#include <stdbool.h>
#include <stdint.h>

LnvResult verify_bitperfect_and_dsp_rejection(LnvContext *ctx, bool *out_verified)
{
    LnvAudioEngineDesc eng_desc = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc out_desc = lnv_audio_output_desc_default();
    LnvAudioStreamDesc st_desc = lnv_audio_stream_desc_default();
    LnvAudioDspDesc eq_desc = lnv_audio_dsp_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioDsp rejected_eq = {0u};
    LnvAudioChainInfo chain;
    int16_t src_s16[256 * 2];
    int16_t dst_s16[256 * 2];
    uint32_t written = 0u, idx;
    LnvResult rc, dsp_rc;

    if (out_verified != NULL) *out_verified = false;
    eng_desc.flags = LNV_AUDIO_ENGINE_OFFLINE;
    rc = lnv_audio_engine_create(ctx, &eng_desc, &eng);
    if (rc != LNV_OK) goto cleanup;

    out_desc.mode = LNV_AUDIO_MODE_BITPERFECT;
    out_desc.spec.format = LNV_AUDIO_FMT_S16;
    out_desc.spec.sample_rate = 48000u;
    out_desc.spec.channels = 2u;
    out_desc.desired_period_frames = 256u;
    rc = lnv_audio_output_open(eng, &out_desc, &out);
    if (rc != LNV_OK) goto cleanup;

    st_desc.source_spec = out_desc.spec;
    st_desc.ring_capacity_frames = 2048u;
    rc = lnv_audio_stream_create(out, &st_desc, &stream);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_stream_play(out, stream);
    if (rc != LNV_OK) goto cleanup;

    for (idx = 0u; idx < 256u * 2u; ++idx) {
        src_s16[idx] = (int16_t)((idx & 1u) ? -1234 : 1234);
    }
    rc = lnv_audio_stream_write_pcm(out, stream, src_s16, 256u, &written);
    if (rc != LNV_OK) goto cleanup;
    rc = lnv_audio_output_render_offline(out, dst_s16, 256u);
    if (rc != LNV_OK) goto cleanup;

    eq_desc.kind = LNV_AUDIO_DSP_EQ;
    eq_desc.stream = stream;
    eq_desc.eq_band_count = 3u;
    dsp_rc = lnv_audio_dsp_create(out, &eq_desc, &rejected_eq);

    rc = lnv_audio_output_chain_info(out, &chain);
    if (rc == LNV_OK && out_verified != NULL) {
        *out_verified = chain.is_bitperfect && !chain.dsp_active && !chain.is_resampled && (dsp_rc != LNV_OK);
    }

cleanup:
    if (rejected_eq.id != 0u) lnv_audio_dsp_destroy(out, rejected_eq);
    if (stream.id != 0u) lnv_audio_stream_destroy(out, stream);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return rc;
}
