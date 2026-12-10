/*
 * T27 - BITPERFECT passthrough verification.
 *
 * Opens an offline LNV_AUDIO_MODE_BITPERFECT output at S16 / 48 kHz / stereo,
 * pushes native-format S16 frames through it, renders offline, and asserts the
 * signal-chain contract:
 *
 *     info.is_bitperfect && !info.dsp_active && !info.is_resampled
 *
 * It then proves the mode really is a strict integer passthrough by attempting
 * to attach an LNV_AUDIO_DSP_EQ, which must fail (LNV_ERR_UNSUPPORTED or
 * LNV_ERR_PRECONDITION). If the EQ were accepted the chain would no longer be
 * bit-perfect, so that case is reported as a contract violation.
 *
 * Owner thread only: no allocation / locking / logging on the audio callback.
 */

#include "lunivect/audio.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TRY_GOTO(expr)                   \
    do {                                 \
        r = (expr);                      \
        if (r != LNV_OK) goto fail;      \
    } while (0)

#define LNV_SKILL_SAMPLE_RATE   48000u
#define LNV_SKILL_CHANNELS      2u
#define LNV_SKILL_PERIOD        480u
#define LNV_SKILL_BLOCKS        6u
#define LNV_SKILL_RING_FRAMES   4096u

/* Deterministic S16 ramp/tone: integer values must survive untouched. */
static void lnv_skill_fill_s16(int16_t *dst, uint32_t frames, uint32_t start_frame)
{
    uint32_t i;
    for (i = 0u; i < frames; ++i) {
        int32_t v = (int32_t)(((start_frame + i) % 2048u) * 16u) - 16384;
        dst[(size_t)i * LNV_SKILL_CHANNELS + 0u] = (int16_t)v;
        dst[(size_t)i * LNV_SKILL_CHANNELS + 1u] = (int16_t)(-v);
    }
}

LnvResult lnv_skill_bitperfect_verify(LnvContext *ctx, LnvAudioChainInfo *out_info)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioDsp rejected_eq = {0u};
    LnvAudioChainInfo info;
    int16_t pcm_in[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    int16_t pcm_out[LNV_SKILL_PERIOD * LNV_SKILL_CHANNELS];
    /* BITPERFECT consumes/produces the device-native sample format; the generic
       PCM entry points take the frame buffer as-is (void* converts implicitly). */
    const void *in_frames = (const void *)pcm_in;
    void *out_frames = (void *)pcm_out;
    uint32_t blk, frame = 0u;
    LnvResult r = LNV_OK;
    LnvResult eq_r;

    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(&info, 0, sizeof(info));
    memset(pcm_out, 0, sizeof(pcm_out));

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    /* ---- strict integer passthrough output -------------------------------- */
    od.mode = LNV_AUDIO_MODE_BITPERFECT;
    od.spec.format = LNV_AUDIO_FMT_S16;
    od.spec.sample_rate = LNV_SKILL_SAMPLE_RATE;
    od.spec.channels = LNV_SKILL_CHANNELS;
    od.desired_period_frames = LNV_SKILL_PERIOD;
    r = lnv_audio_output_open(eng, &od, &out);
    if (r == LNV_ERR_UNSUPPORTED) {
        /* Documented behaviour: the device cannot match the requested format
           exactly, so BITPERFECT is refused rather than silently converted. */
        fprintf(stderr, "BITPERFECT unavailable for S16/48000/2: %s\n",
                lnv_context_last_error(ctx));
        goto fail;
    }
    if (r != LNV_OK) goto fail;

    /* Source spec must equal the device spec: no resampler exists in this mode. */
    sd.source_spec = od.spec;
    sd.ring_capacity_frames = LNV_SKILL_RING_FRAMES;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream));
    TRY_GOTO(lnv_audio_stream_play(out, stream));

    for (blk = 0u; blk < LNV_SKILL_BLOCKS; ++blk) {
        uint32_t written = 0u;
        lnv_skill_fill_s16(pcm_in, LNV_SKILL_PERIOD, frame);
        TRY_GOTO(lnv_audio_stream_write_pcm(out, stream, in_frames, LNV_SKILL_PERIOD, &written));
        frame += written;
        TRY_GOTO(lnv_audio_output_render_offline(out, out_frames, LNV_SKILL_PERIOD));
    }

    /* ---- chain contract --------------------------------------------------- */
    TRY_GOTO(lnv_audio_output_chain_info(out, &info));
    if (!info.is_bitperfect || info.dsp_active || info.is_resampled) {
        fprintf(stderr,
                "chain is not bit-perfect: is_bitperfect=%d dsp_active=%d is_resampled=%d\n",
                (int)info.is_bitperfect, (int)info.dsp_active, (int)info.is_resampled);
        r = LNV_ERR_PRECONDITION;
        goto fail;
    }

    /* ---- DSP must be rejected in BITPERFECT mode -------------------------- */
    dd.kind = LNV_AUDIO_DSP_EQ;
    dd.stream = stream;
    dd.eq_band_count = 10u;
    eq_r = lnv_audio_dsp_create(out, &dd, &rejected_eq);
    if (eq_r == LNV_OK) {
        fprintf(stderr, "LNV_AUDIO_DSP_EQ was accepted on a BITPERFECT output\n");
        r = LNV_ERR_PRECONDITION; /* would break the integer passthrough guarantee */
        goto fail;
    }
    printf("EQ correctly rejected on BITPERFECT output (%d)\n", (int)eq_r);

    if (out_info != NULL) *out_info = info;
    r = LNV_OK;

fail:
    if (rejected_eq.id != 0u) lnv_audio_dsp_destroy(out, rejected_eq);
    if (stream.id != 0u) lnv_audio_stream_destroy(out, stream);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return r;
}
