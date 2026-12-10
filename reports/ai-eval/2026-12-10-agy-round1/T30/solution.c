#include "lunivect/audio.h"
#include "lunivect/media.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define TRY_GOTO(expr)              \
    do {                            \
        r = (expr);                 \
        if (r != LNV_OK) goto fail; \
    } while (0)

static void build_minimal_wav(uint8_t *buf, uint32_t frames)
{
    uint32_t data_bytes = frames * 4u; /* stereo S16 */
    uint32_t riff_size = 36u + data_bytes;
    uint32_t byte_rate = 48000u * 4u;

    memcpy(buf + 0, "RIFF", 4u);
    buf[4] = (uint8_t)(riff_size & 0xFFu);
    buf[5] = (uint8_t)((riff_size >> 8) & 0xFFu);
    buf[6] = (uint8_t)((riff_size >> 16) & 0xFFu);
    buf[7] = (uint8_t)((riff_size >> 24) & 0xFFu);
    memcpy(buf + 8, "WAVEfmt ", 8u);
    buf[16] = 16u;
    buf[17] = 0u;
    buf[18] = 0u;
    buf[19] = 0u;
    buf[20] = 1u; /* PCM */
    buf[21] = 0u;
    buf[22] = 2u; /* stereo */
    buf[23] = 0u;
    buf[24] = (uint8_t)(48000u & 0xFFu);
    buf[25] = (uint8_t)((48000u >> 8) & 0xFFu);
    buf[26] = (uint8_t)((48000u >> 16) & 0xFFu);
    buf[27] = (uint8_t)((48000u >> 24) & 0xFFu);
    buf[28] = (uint8_t)(byte_rate & 0xFFu);
    buf[29] = (uint8_t)((byte_rate >> 8) & 0xFFu);
    buf[30] = (uint8_t)((byte_rate >> 16) & 0xFFu);
    buf[31] = (uint8_t)((byte_rate >> 24) & 0xFFu);
    buf[32] = 4u; /* block align */
    buf[33] = 0u;
    buf[34] = 16u; /* bits per sample */
    buf[35] = 0u;
    memcpy(buf + 36, "data", 4u);
    buf[40] = (uint8_t)(data_bytes & 0xFFu);
    buf[41] = (uint8_t)((data_bytes >> 8) & 0xFFu);
    buf[42] = (uint8_t)((data_bytes >> 16) & 0xFFu);
    buf[43] = (uint8_t)((data_bytes >> 24) & 0xFFu);
    memset(buf + 44, 0, data_bytes);
}

LnvResult lnv_t30_decode_and_feed_wav(LnvContext *ctx,
                                      const void *wav_data,
                                      size_t wav_size,
                                      LnvMediaAudioFeederStats *out_stats)
{
    uint8_t fallback_wav[44u + 512u * 4u];
    const void *src_data = wav_data;
    size_t src_size = wav_size;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvMediaAudioDecoderDesc dd;
    LnvMediaAudioFeederDesc fd;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvMediaSource *source = NULL;
    LnvMediaMetadata *meta = NULL;
    LnvMediaMetadataView view;
    LnvMediaAudioDecoder *dec = NULL;
    LnvMediaAudioFeeder *feeder = NULL;
    LnvMediaAudioFeederStats stats;
    float pcm_out[512 * 2];
    uint32_t pushed = 0u;
    LnvResult r = LNV_OK;

    if (ctx == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    if (src_data == NULL || src_size == 0u) {
        build_minimal_wav(fallback_wav, 512u);
        src_data = fallback_wav;
        src_size = sizeof(fallback_wav);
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

    TRY_GOTO(lnv_media_source_open_memory(ctx, src_data, src_size, NULL, &source));

    TRY_GOTO(lnv_media_source_read_metadata(source, NULL, &meta));
    memset(&view, 0, sizeof(view));
    TRY_GOTO(lnv_media_metadata_view(meta, &view));
    LNV_UNUSED(view);
    lnv_media_metadata_destroy(meta);
    meta = NULL;

    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    TRY_GOTO(lnv_media_audio_decoder_create(source, &dd, &dec));

    memset(&fd, 0, sizeof(fd));
    fd.size = (uint32_t)sizeof(fd);
    fd.flags = LNV_MEDIA_FEEDER_MANUAL;
    TRY_GOTO(lnv_media_audio_feeder_create(ctx, out, stream, dec, &fd, &feeder));

    TRY_GOTO(lnv_media_audio_feeder_pump(feeder, 512u, &pushed));
    LNV_UNUSED(pushed);

    memset(&stats, 0, sizeof(stats));
    TRY_GOTO(lnv_media_audio_feeder_stats(feeder, &stats));
    if (out_stats != NULL) {
        *out_stats = stats;
    }

    memset(pcm_out, 0, sizeof(pcm_out));
    TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, 512u));

fail:
    if (feeder != NULL) {
        lnv_media_audio_feeder_destroy(feeder);
    }
    if (dec != NULL) {
        lnv_media_audio_decoder_destroy(dec);
    }
    if (meta != NULL) {
        lnv_media_metadata_destroy(meta);
    }
    if (source != NULL) {
        lnv_media_source_destroy(source);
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
