#include "lunivect/audio.h"
#include "lunivect/ui.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define TRY_GOTO(expr)              \
    do {                            \
        r = (expr);                 \
        if (r != LNV_OK) goto fail; \
    } while (0)

typedef struct SpectrumAnalyzerState {
    float bins[1025];
    uint32_t bin_count;
} SpectrumAnalyzerState;

static void draw_spectrum_bars(LnvUi *ui,
                               LnvNode node,
                               LnvCanvas *canvas,
                               LnvRect bounds,
                               void *user)
{
    const SpectrumAnalyzerState *st = (const SpectrumAnalyzerState *)user;
    LnvPaint bg = lnv_paint_solid(lnv_color8(15u, 23u, 42u, 255u));
    LnvPaint fg = lnv_paint_solid(lnv_color8(56u, 189u, 248u, 255u));
    uint32_t bars = 32u;
    uint32_t i;
    float bar_w;

    LNV_UNUSED(ui);
    LNV_UNUSED(node);

    lnv_canvas_fill_rect(canvas, bounds, &bg);
    if (st == NULL || st->bin_count == 0u || bounds.w <= 0.0f || bounds.h <= 0.0f) {
        return;
    }

    if (st->bin_count < bars) {
        bars = st->bin_count;
    }
    bar_w = bounds.w / (float)bars;
    for (i = 0u; i < bars; ++i) {
        uint32_t idx = (i * st->bin_count) / bars;
        float db = st->bins[idx];
        float norm = (db + 96.0f) / 96.0f;
        float h;
        float w;
        if (norm < 0.0f) {
            norm = 0.0f;
        } else if (norm > 1.0f) {
            norm = 1.0f;
        }
        h = norm * bounds.h;
        w = (bar_w > 2.0f) ? (bar_w - 2.0f) : bar_w;
        lnv_canvas_fill_rect(
            canvas,
            lnv_rect(bounds.x + (float)i * bar_w + 1.0f, bounds.y + (bounds.h - h), w, h),
            &fg);
    }
}

LnvResult lnv_t29_setup_spectrum_analyzer(LnvContext *ctx,
                                          LnvUi *ui,
                                          LnvNode canvas_node,
                                          SpectrumAnalyzerState *state)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioTap fft = {0u};
    float pcm_in[512 * 2];
    float pcm_out[512 * 2];
    uint32_t written = 0u;
    uint32_t i;
    LnvResult r = LNV_OK;

    if (ctx == NULL || ui == NULL || state == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    memset(state, 0, sizeof(*state));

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

    td.bus = lnv_audio_output_master_bus(out);
    td.fft_size = 2048u;
    TRY_GOTO(lnv_audio_tap_create(out, &td, &fft));

    for (i = 0u; i < 512u * 2u; ++i) {
        pcm_in[i] = 0.25f;
    }
    memset(pcm_out, 0, sizeof(pcm_out));
    for (i = 0u; i < 6u; ++i) {
        TRY_GOTO(lnv_audio_stream_write_pcm(out, stream, pcm_in, 512u, &written));
        TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, 512u));
    }

    TRY_GOTO(lnv_audio_tap_read_spectrum(out, fft, state->bins, 1025u, &state->bin_count));
    TRY_GOTO(lnv_ui_canvas_set_draw(ui, canvas_node, draw_spectrum_bars, state));

fail:
    if (fft.id != 0u) {
        lnv_audio_tap_destroy(out, fft);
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
