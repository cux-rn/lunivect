/*
 * T29 - 2048-point FFT spectrum analyzer: master-bus tap + read-only Canvas.
 *
 * Layout:  solution.lnvl declares { Canvas; id = "spectrumCanvas"; ... }.
 *
 * Data flow (no shared mutable state inside the draw callback):
 *   owner thread : lnv_audio_tap_read_spectrum() -> LnvSkillSpectrum snapshot
 *   draw callback: reads the snapshot and emits lnv_canvas_fill_rect() bars only
 *
 * The draw callback is STRICTLY read-only: calling any mutating UI API from
 * inside lnv_ui_canvas_set_draw() fails with LNV_ERR_PRECONDITION.
 */

#include "lunivect/audio.h"
#include "lunivect/ui.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define TRY_GOTO(expr)                   \
    do {                                 \
        r = (expr);                      \
        if (r != LNV_OK) goto fail;      \
    } while (0)

#define LNV_SKILL_FFT_SIZE    2048u
#define LNV_SKILL_BIN_CAP     (LNV_SKILL_FFT_SIZE / 2u + 1u) /* 1025 */
#define LNV_SKILL_BAR_COUNT   96u
#define LNV_SKILL_FLOOR_DB    (-96.0f)

/* Snapshot of the latest spectrum, owned by the caller (static or heap). */
typedef struct LnvSkillSpectrum {
    uint32_t bin_count;
    float bins[LNV_SKILL_BIN_CAP]; /* magnitudes in dBFS */
    float peak_db;
    float hold_db[LNV_SKILL_BAR_COUNT];
    bool hold_peak;
} LnvSkillSpectrum;

/* ------------------------------------------------------------------ helpers */

static float lnv_skill_db_to_unit(float db)
{
    float u;
    if (db <= LNV_SKILL_FLOOR_DB) return 0.0f;
    if (db >= 0.0f) return 1.0f;
    u = (db - LNV_SKILL_FLOOR_DB) / (0.0f - LNV_SKILL_FLOOR_DB);
    return (u < 0.0f) ? 0.0f : ((u > 1.0f) ? 1.0f : u);
}

void lnv_skill_spectrum_init(LnvSkillSpectrum *sp)
{
    uint32_t i;
    if (sp == NULL) return;
    memset(sp, 0, sizeof(*sp));
    sp->peak_db = LNV_SKILL_FLOOR_DB;
    for (i = 0u; i < LNV_SKILL_BAR_COUNT; ++i) sp->hold_db[i] = LNV_SKILL_FLOOR_DB;
    for (i = 0u; i < LNV_SKILL_BIN_CAP; ++i) sp->bins[i] = LNV_SKILL_FLOOR_DB;
}

/* -------------------------------------------------------------- audio side */

/* Creates the 2048-point analyzer tap on the output's master bus. */
LnvResult lnv_skill_spectrum_tap_create(LnvAudioOutput *out, LnvAudioTap *out_tap)
{
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvResult r;

    if (out == NULL || out_tap == NULL) return LNV_ERR_INVALID_ARGUMENT;

    td.bus = lnv_audio_output_master_bus(out);
    td.fft_size = LNV_SKILL_FFT_SIZE;
    r = lnv_audio_tap_create(out, &td, out_tap);
    if (r != LNV_OK) fprintf(stderr, "lnv_audio_tap_create failed: %d\n", (int)r);
    return r;
}

/*
 * Owner-thread refresh: pulls the newest FFT frame into the snapshot and
 * updates the per-bar peak hold. Safe to call once per UI frame.
 */
LnvResult lnv_skill_spectrum_refresh(LnvAudioOutput *out, LnvAudioTap tap, LnvSkillSpectrum *sp)
{
    uint32_t got = 0u, i, bar;
    float peak;
    LnvResult r;

    if (out == NULL || sp == NULL) return LNV_ERR_INVALID_ARGUMENT;

    r = lnv_audio_tap_read_spectrum(out, tap, sp->bins, LNV_SKILL_BIN_CAP, &got);
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_audio_tap_read_spectrum failed: %d\n", (int)r);
        return r;
    }
    sp->bin_count = got;
    if (got == 0u) return LNV_OK; /* no new frame yet: keep the previous snapshot */

    peak = sp->bins[0];
    for (i = 1u; i < got; ++i) {
        if (sp->bins[i] > peak) peak = sp->bins[i];
    }
    sp->peak_db = peak;

    for (bar = 0u; bar < LNV_SKILL_BAR_COUNT; ++bar) {
        uint32_t lo = (uint32_t)(((uint64_t)bar * got) / LNV_SKILL_BAR_COUNT);
        uint32_t hi = (uint32_t)(((uint64_t)(bar + 1u) * got) / LNV_SKILL_BAR_COUNT);
        float m = LNV_SKILL_FLOOR_DB;
        if (hi <= lo) hi = lo + 1u;
        if (hi > got) hi = got;
        for (i = lo; i < hi; ++i) {
            if (sp->bins[i] > m) m = sp->bins[i];
        }
        if (sp->hold_peak) {
            if (m > sp->hold_db[bar]) sp->hold_db[bar] = m;
        } else {
            sp->hold_db[bar] = m;
        }
    }
    return LNV_OK;
}

/* ------------------------------------------------------------- canvas side */

static void lnv_skill_draw_spectrum(LnvUi *ui, LnvNode node, LnvCanvas *canvas,
                                    LnvRect bounds, void *user)
{
    const LnvSkillSpectrum *sp = (const LnvSkillSpectrum *)user;
    LnvPaint bg = lnv_paint_solid(lnv_color8(15u, 23u, 42u, 255u));
    LnvPaint bar = lnv_paint_solid(lnv_color8(56u, 189u, 248u, 255u));
    LnvPaint hold = lnv_paint_solid(lnv_color8(244u, 244u, 245u, 200u));
    float slot, bar_w;
    uint32_t i, bars;

    LNV_UNUSED(ui);
    LNV_UNUSED(node);

    /* Read-only: only lnv_canvas_* calls are legal in a draw callback. */
    lnv_canvas_fill_rect(canvas, bounds, &bg);
    if (sp == NULL || bounds.w <= 0.0f || bounds.h <= 0.0f) return;

    bars = LNV_SKILL_BAR_COUNT;
    slot = bounds.w / (float)bars;
    bar_w = (slot > 2.0f) ? (slot - 1.0f) : slot;

    for (i = 0u; i < bars; ++i) {
        float u = lnv_skill_db_to_unit(sp->hold_db[i]);
        float h = u * bounds.h;
        float x = bounds.x + (float)i * slot;
        if (h < 1.0f) h = 1.0f;
        lnv_canvas_fill_rect(canvas, lnv_rect(x, bounds.y + bounds.h - h, bar_w, h), &bar);
        if (sp->hold_peak) {
            lnv_canvas_fill_rect(canvas,
                                 lnv_rect(x, bounds.y + bounds.h - h - 2.0f, bar_w, 2.0f),
                                 &hold);
        }
    }
}

/* Binds the snapshot to the Canvas node declared in solution.lnvl. */
LnvResult lnv_skill_spectrum_attach_canvas(LnvUi *ui, LnvNode canvas_node, LnvSkillSpectrum *sp)
{
    LnvResult r;
    if (ui == NULL || sp == NULL || canvas_node.id == 0u) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_ui_canvas_set_draw(ui, canvas_node, lnv_skill_draw_spectrum, sp);
    if (r != LNV_OK) fprintf(stderr, "lnv_ui_canvas_set_draw failed: %d\n", (int)r);
    return r;
}

/* ------------------------------------------------------------ one-shot demo */

/*
 * Creates an offline output, attaches the 2048-point tap, renders silence-free
 * test frames, refreshes the snapshot and tears everything down. The Canvas
 * binding above can then be driven by the same snapshot each UI frame.
 */
LnvResult lnv_skill_analyzer_probe(LnvContext *ctx, LnvSkillSpectrum *sp)
{
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioEngine *eng = NULL;
    LnvAudioOutput *out = NULL;
    LnvAudioStream stream = {0u};
    LnvAudioTap tap = {0u};
    float pcm_in[512u * 2u];
    float pcm_out[512u * 2u];
    uint32_t blk, i;
    LnvResult r = LNV_OK;

    if (ctx == NULL || sp == NULL) return LNV_ERR_INVALID_ARGUMENT;
    lnv_skill_spectrum_init(sp);
    memset(pcm_out, 0, sizeof(pcm_out));
    for (i = 0u; i < 512u * 2u; ++i) pcm_in[i] = (i % 128u < 64u) ? 0.25f : -0.25f;

    ed.flags = LNV_AUDIO_ENGINE_OFFLINE;
    TRY_GOTO(lnv_audio_engine_create(ctx, &ed, &eng));

    od.mode = LNV_AUDIO_MODE_STANDARD;
    od.spec.format = LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;
    TRY_GOTO(lnv_audio_output_open(eng, &od, &out));

    sd.source_spec = od.spec;
    sd.ring_capacity_frames = 8192u;
    TRY_GOTO(lnv_audio_stream_create(out, &sd, &stream));
    TRY_GOTO(lnv_audio_stream_play(out, stream));

    TRY_GOTO(lnv_skill_spectrum_tap_create(out, &tap));

    for (blk = 0u; blk < 8u; ++blk) {
        uint32_t written = 0u;
        TRY_GOTO(lnv_audio_stream_write_pcm(out, stream, pcm_in, 512u, &written));
        TRY_GOTO(lnv_audio_output_render_offline(out, pcm_out, 512u));
    }

    TRY_GOTO(lnv_skill_spectrum_refresh(out, tap, sp));

fail:
    if (r != LNV_OK) {
        fprintf(stderr, "lnv_skill_analyzer_probe failed (%d): %s\n",
                (int)r, lnv_context_last_error(ctx));
    }
    if (tap.id != 0u) lnv_audio_tap_destroy(out, tap);
    if (stream.id != 0u) lnv_audio_stream_destroy(out, stream);
    if (out != NULL) lnv_audio_output_close(out);
    if (eng != NULL) lnv_audio_engine_destroy(eng);
    return r;
}
