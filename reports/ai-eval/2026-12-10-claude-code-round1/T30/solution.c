/*
 * T30 - Mini media player back end: in-memory WAV -> metadata -> decoder ->
 *       LnvMediaAudioFeeder -> offline LnvAudioOutput.
 *
 * Pipeline (all on the owner thread; the real-time path only ever drains the
 * lock-free ring the feeder fills, per RFC-0012):
 *
 *   lnv_media_source_open_memory()      in-memory RIFF/WAVE buffer
 *   lnv_media_source_read_metadata()    read-only tag parse
 *   lnv_media_metadata_view()           borrowed view, valid until destroy
 *   lnv_media_metadata_destroy()
 *   lnv_media_audio_decoder_create()    Layer 1 dr_libs WAV decoder
 *   lnv_media_audio_decoder_spec()      drives the output / stream spec
 *   lnv_media_audio_feeder_create()     LNV_MEDIA_FEEDER_MANUAL
 *   lnv_media_audio_feeder_pump()       + lnv_audio_output_render_offline()
 *   lnv_media_audio_feeder_stats()
 *
 * Teardown is strictly reverse: feeder -> decoder -> source, then
 * stream -> output -> engine.
 */

#include "lunivect/audio.h"
#include "lunivect/media.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TRY_GOTO(expr)                   \
    do {                                 \
        r = (expr);                      \
        if (r != LNV_OK) goto fail;      \
    } while (0)

#define LNV_SKILL_WAV_RATE      48000u
#define LNV_SKILL_WAV_CHANNELS  2u
#define LNV_SKILL_WAV_FRAMES    12000u          /* 0.25 s */
#define LNV_SKILL_WAV_CAP       (64u * 1024u)
#define LNV_SKILL_PERIOD        512u
#define LNV_SKILL_BLOCKS        16u

/* Single-use demo asset in static storage (48 KB of PCM is too big for stack). */
static uint8_t g_lnv_skill_wav[LNV_SKILL_WAV_CAP];

/* ------------------------------------------------------- tiny RIFF writer */

typedef struct LnvSkillWav {
    uint8_t *buf;
    uint32_t cap;
    uint32_t pos;
    bool ok;
} LnvSkillWav;

static void lnv_skill_put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static void lnv_skill_w_bytes(LnvSkillWav *w, const void *src, uint32_t n)
{
    if (!w->ok || n > w->cap - w->pos) { w->ok = false; return; }
    memcpy(w->buf + w->pos, src, (size_t)n);
    w->pos += n;
}

static void lnv_skill_w_u8(LnvSkillWav *w, uint8_t v)
{
    lnv_skill_w_bytes(w, &v, 1u);
}

static void lnv_skill_w_u16(LnvSkillWav *w, uint16_t v)
{
    uint8_t b[2];
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)((v >> 8) & 0xFFu);
    lnv_skill_w_bytes(w, b, 2u);
}

static void lnv_skill_w_u32(LnvSkillWav *w, uint32_t v)
{
    uint8_t b[4];
    lnv_skill_put_u32le(b, v);
    lnv_skill_w_bytes(w, b, 4u);
}

static void lnv_skill_w_tag(LnvSkillWav *w, const char *tag)
{
    lnv_skill_w_bytes(w, tag, 4u);
}

/* Builds a 16-bit PCM RIFF/WAVE file with a LIST/INFO tag block.
   Returns the byte size, or 0 on overflow. */
static uint32_t lnv_skill_build_wav(uint8_t *dst, uint32_t cap,
                                    uint32_t rate, uint16_t channels, uint32_t frames)
{
    static const char k_title[] = "Mini Player Test Tone";
    static const char k_artist[] = "Lunivect";
    LnvSkillWav w;
    const uint16_t bits = 16u;
    const uint16_t block_align = (uint16_t)(channels * (bits / 8u));
    const uint32_t data_size = frames * (uint32_t)block_align;
    const uint32_t title_len = (uint32_t)sizeof(k_title);   /* includes NUL */
    const uint32_t artist_len = (uint32_t)sizeof(k_artist);
    const uint32_t list_payload = 4u
        + (8u + title_len + (title_len & 1u))
        + (8u + artist_len + (artist_len & 1u));
    const float step = 6.28318530718f * 440.0f / (float)rate;
    uint32_t riff_size_pos, i;
    uint16_t ch;

    w.buf = dst;
    w.cap = cap;
    w.pos = 0u;
    w.ok = true;

    lnv_skill_w_tag(&w, "RIFF");
    riff_size_pos = w.pos;
    lnv_skill_w_u32(&w, 0u); /* patched after the payload is known */
    lnv_skill_w_tag(&w, "WAVE");

    lnv_skill_w_tag(&w, "fmt ");
    lnv_skill_w_u32(&w, 16u);
    lnv_skill_w_u16(&w, 1u); /* WAVE_FORMAT_PCM */
    lnv_skill_w_u16(&w, channels);
    lnv_skill_w_u32(&w, rate);
    lnv_skill_w_u32(&w, rate * (uint32_t)block_align);
    lnv_skill_w_u16(&w, block_align);
    lnv_skill_w_u16(&w, bits);

    lnv_skill_w_tag(&w, "LIST");
    lnv_skill_w_u32(&w, list_payload);
    lnv_skill_w_tag(&w, "INFO");
    lnv_skill_w_tag(&w, "INAM");
    lnv_skill_w_u32(&w, title_len);
    lnv_skill_w_bytes(&w, k_title, title_len);
    if ((title_len & 1u) != 0u) lnv_skill_w_u8(&w, 0u);
    lnv_skill_w_tag(&w, "IART");
    lnv_skill_w_u32(&w, artist_len);
    lnv_skill_w_bytes(&w, k_artist, artist_len);
    if ((artist_len & 1u) != 0u) lnv_skill_w_u8(&w, 0u);

    lnv_skill_w_tag(&w, "data");
    lnv_skill_w_u32(&w, data_size);
    for (i = 0u; i < frames; ++i) {
        float s = 0.5f * sinf(step * (float)i);
        int32_t q = (int32_t)(s * 32767.0f);
        if (q > 32767) q = 32767;
        if (q < -32768) q = -32768;
        for (ch = 0u; ch < channels; ++ch) {
            lnv_skill_w_u16(&w, (uint16_t)(int16_t)q);
        }
    }

    if (!w.ok) return 0u;
    lnv_skill_put_u32le(dst + riff_size_pos, w.pos - (riff_size_pos + 4u));
    return w.pos;
}

/* ------------------------------------------------------------- the pipeline */

LnvResult lnv_skill_mini_player_run(LnvContext *ctx, LnvMediaAudioFeederStats *out_stats)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvMediaAudioDecoderDesc dd;
    LnvMediaAudioFeederDesc fd;
    LnvMediaAudioFeederStats stats;
    LnvMediaMetadataView view;
    LnvMediaSource *source = NULL;
    LnvMediaMetadata *meta = NULL;
    LnvMediaAudioDecoder *dec = NULL;
    LnvMediaAudioFeeder *feeder = NULL;
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioSpec dec_spec;
    float pcm_out[LNV_SKILL_PERIOD * LNV_SKILL_WAV_CHANNELS];
    uint32_t wav_size, blk, total_pushed = 0u;
    LnvResult r = LNV_OK;

    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    memset(&fd, 0, sizeof(fd));
    fd.size = (uint32_t)sizeof(fd);
    memset(&stats, 0, sizeof(stats));
    memset(&view, 0, sizeof(view));
    memset(&dec_spec, 0, sizeof(dec_spec));
    memset(pcm_out, 0, sizeof(pcm_out));

    /* ---- in-memory WAV asset ---------------------------------------------- */
    wav_size = lnv_skill_build_wav(g_lnv_skill_wav, LNV_SKILL_WAV_CAP,
                                   LNV_SKILL_WAV_RATE,
                                   (uint16_t)LNV_SKILL_WAV_CHANNELS,
                                   LNV_SKILL_WAV_FRAMES);
    if (wav_size == 0u) return LNV_ERR_OVERFLOW;

    TRY_GOTO(lnv_media_source_open_memory(ctx, g_lnv_skill_wav, (size_t)wav_size, NULL, &source));

    /* ---- read-only metadata ----------------------------------------------- */
    TRY_GOTO(lnv_media_source_read_metadata(source, NULL, &meta));
    TRY_GOTO(lnv_media_metadata_view(meta, &view));
    /* `view` borrows from `meta`: copy out anything you need (field names are
       listed in docs/api/reference/media.md) before destroying the parse. */
    lnv_media_metadata_destroy(meta);
    meta = NULL;

    /* ---- decoder ----------------------------------------------------------- */
    TRY_GOTO(lnv_media_audio_decoder_create(source, &dd, &dec));
    TRY_GOTO(lnv_media_audio_decoder_spec(dec, &dec_spec));

    /* ---- offline output matching the decoded stream ------------------------ */
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    od.mode = LNV_AUDIO_MODE_STANDARD; /* F32 mixing: the feeder may convert */
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = dec_spec.sample_rate;
    od.spec.channels = dec_spec.channels;
    od.desired_period_frames = LNV_SKILL_PERIOD;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    sd.source_spec = dec_spec; /* the feeder pushes decoder-native frames */
    sd.ring_capacity_frames = 8192u;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream));
    TRY_GOTO(lnv_audio_stream_set_gain(out, stream, 0.9f));
    TRY_GOTO(lnv_audio_stream_play(out, stream));

    /* ---- feeder: manual pumping from the owner thread ---------------------- */
    fd.flags = LNV_MEDIA_FEEDER_MANUAL;
    TRY_GOTO(lnv_media_audio_feeder_create(ctx, out, stream, dec, &fd, &feeder));

    for (blk = 0u; blk < LNV_SKILL_BLOCKS; ++blk) {
        uint32_t pushed = 0u;
        TRY_GOTO(lnv_media_audio_feeder_pump(feeder, LNV_SKILL_PERIOD, &pushed));
        total_pushed += pushed;
        TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, LNV_SKILL_PERIOD));
        if (pushed == 0u) break; /* decoder reached end of stream */
    }

    TRY_GOTO(lnv_media_audio_feeder_stats(feeder, &stats));
    printf("mini player: %u frames pumped from a %u byte WAV\n",
           (unsigned)total_pushed, (unsigned)wav_size);
    if (out_stats != NULL) *out_stats = stats;

fail:
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_skill_mini_player_run failed (%d): %s\n",
                (int)r, lnv_context_last_error(ctx));
    }
    /* Reverse order: feeder -> decoder -> source, then audio objects. */
    if (feeder != NULL) lnv_media_audio_feeder_destroy(feeder);
    if (dec != NULL) lnv_media_audio_decoder_destroy(dec);
    if (meta != NULL) lnv_media_metadata_destroy(meta);
    if (source != NULL) lnv_media_source_destroy(source);
    if (stream.id != 0u) lnv_audio_stream_destroy(out, stream);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return r;
}
