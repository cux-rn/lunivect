/*
 * T26 - Offline dual-stream mixing with per-stream gain.
 *
 * Opens a 44.1 kHz stereo F32 LNV_AUDIO_MODE_STANDARD output on an offline
 * engine, mixes two independently gained streams through it, renders a few
 * periods with lnv_audio_output_render_offline() and reports each stream's
 * playback position.
 *
 * Everything here runs on the owner thread: no allocation, locking, logging or
 * I/O ever happens on the real-time audio path (RFC-0012) - the PCM buffers are
 * plain stack arrays handed to the lock-free SPSC ring.
 */

#include "lunivect/audio.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define TRY_GOTO(expr)                   \
    do {                                 \
        r = (expr);                      \
        if (r != LNV_OK) goto fail;      \
    } while (0)

#define LNV_SKILL_SAMPLE_RATE   44100u
#define LNV_SKILL_CHANNELS      2u
#define LNV_SKILL_PERIOD        512u
#define LNV_SKILL_BLOCKS        8u
#define LNV_SKILL_RING_FRAMES   8192u

#define LNV_SKILL_GAIN_A        0.80f
#define LNV_SKILL_GAIN_B        0.35f

/* Fills an interleaved stereo period with a deterministic test tone. */
static void lnv_skill_fill_tone(float *dst, uint32_t frames, uint32_t start_frame, float hz, float amp)
{
    const float step = 6.28318530718f * hz / (float)LNV_SKILL_SAMPLE_RATE;
    uint32_t i;
    for (i = 0u; i < frames; ++i) {
        float s = amp * sinf(step * (float)(start_frame + i));
        dst[(size_t)i * LNV_SKILL_CHANNELS + 0u] = s;
        dst[(size_t)i * LNV_SKILL_CHANNELS + 1u] = s;
    }
}

/* Pushes up to `frames` frames into the stream ring; reports how many landed. */
static LnvResult lnv_skill_write_period(LnvAudioOutput *out,
                                        LnvAudioStream st,
                                        const float *pcm,
                                        uint32_t frames,
                                        uint32_t *out_pushed)
{
    uint32_t pushed = 0u;
    LnvResult r;

    while (pushed < frames) {
        uint32_t written = 0u;
        r = lnv_audio_stream_write_pcm(out, st,
                                       pcm + (size_t)pushed * LNV_SKILL_CHANNELS,
                                       frames - pushed, &written);
        if (r != LNV_OK) return r;
        if (written == 0u) break; /* ring is full: the renderer has to drain first */
        pushed += written;
    }
    *out_pushed = pushed;
    return LNV_OK;
}

LnvResult lnv_skill_deck_mix_offline(LnvContext *ctx,
                                     LnvAudioPosition *out_pos_a,
                                     LnvAudioPosition *out_pos_b)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd_a = lnv_audio_stream_desc_default();
    LnvAudioStreamDesc sd_b = lnv_audio_stream_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream_a = {0u};
    LnvAudioStream stream_b = {0u};
    LnvAudioPosition pos_a;
    LnvAudioPosition pos_b;
    LnvAudioChainInfo info;
    float pcm_a[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    float pcm_b[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    float pcm_mix[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    uint32_t blk, pushed_a = 0u, pushed_b = 0u, frame_a = 0u, frame_b = 0u;
    LnvResult r = LNV_OK;

    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;

    memset(&pos_a, 0, sizeof(pos_a));
    memset(&pos_b, 0, sizeof(pos_b));
    memset(&info, 0, sizeof(info));
    memset(pcm_mix, 0, sizeof(pcm_mix));

    /* ---- offline engine --------------------------------------------------- */
    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    /* ---- 44.1 kHz stereo F32 standard-mode output ------------------------- */
    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = LNV_SKILL_SAMPLE_RATE;
    od.spec.channels = LNV_SKILL_CHANNELS;
    od.desired_period_frames = LNV_SKILL_PERIOD;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    /* ---- two streams, two gains ------------------------------------------ */
    sd_a.source_spec = od.spec;
    sd_a.ring_capacity_frames = LNV_SKILL_RING_FRAMES;
    TRY_GOTO(lnv_audio_stream_create(out, &sd_a, &stream_a));
    TRY_GOTO(lnv_audio_stream_set_gain(out, stream_a, LNV_SKILL_GAIN_A));
    TRY_GOTO(lnv_audio_stream_set_pan(out, stream_a, -0.25f));
    TRY_GOTO(lnv_audio_stream_set_muted(out, stream_a, false));
    TRY_GOTO(lnv_audio_stream_play(out, stream_a));

    sd_b.source_spec = od.spec;
    sd_b.ring_capacity_frames = LNV_SKILL_RING_FRAMES;
    TRY_GOTO(lnv_audio_stream_create(out, &sd_b, &stream_b));
    TRY_GOTO(lnv_audio_stream_set_gain(out, stream_b, LNV_SKILL_GAIN_B));
    TRY_GOTO(lnv_audio_stream_set_pan(out, stream_b, 0.25f));
    TRY_GOTO(lnv_audio_stream_set_muted(out, stream_b, false));
    TRY_GOTO(lnv_audio_stream_play(out, stream_b));

    /* ---- feed both streams and render the mix ----------------------------- */
    for (blk = 0u; blk < LNV_SKILL_BLOCKS; ++blk) {
        lnv_skill_fill_tone(pcm_a, LNV_SKILL_PERIOD, frame_a, 440.0f, 0.5f);
        lnv_skill_fill_tone(pcm_b, LNV_SKILL_PERIOD, frame_b, 660.0f, 0.5f);

        TRY_GOTO(lnv_skill_write_period(out, stream_a, pcm_a, LNV_SKILL_PERIOD, &pushed_a));
        TRY_GOTO(lnv_skill_write_period(out, stream_b, pcm_b, LNV_SKILL_PERIOD, &pushed_b));
        frame_a += pushed_a;
        frame_b += pushed_b;

        TRY_GOTO(lnv_audio_output_render_offline(out, pcm_mix, LNV_SKILL_PERIOD));
    }

    /* ---- transport readout ------------------------------------------------ */
    TRY_GOTO(lnv_audio_stream_position(out, stream_a, &pos_a));
    TRY_GOTO(lnv_audio_stream_position(out, stream_b, &pos_b));
    TRY_GOTO(lnv_audio_output_chain_info(out, &info));

    if (out_pos_a != NULL) *out_pos_a = pos_a;
    if (out_pos_b != NULL) *out_pos_b = pos_b;

fail:
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_skill_deck_mix_offline failed (%d): %s\n",
                (int)r, lnv_context_last_error(ctx));
    }
    /* Reverse dependency order; handle teardown is safe on partial failure. */
    if (stream_b.id != 0u) lnv_audio_stream_destroy(out, stream_b);
    if (stream_a.id != 0u) lnv_audio_stream_destroy(out, stream_a);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return r;
}
