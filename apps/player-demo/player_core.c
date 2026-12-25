/*
 * Lunivect Player Demo - Phase 3 validation app core implementation (T3-VAL-01).
 * SPDX-License-Identifier: MIT
 */
#include "player_core.h"

#include "lunivect/render2d.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_widgets.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Small Helpers ========================================================================== */

static LnvValue pv_i32_(int32_t v)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_INT32;
    r.u.i = v;
    return r;
}

static LnvValue pv_f32_(float v)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_FLOAT;
    r.u.f = v;
    return r;
}

static LnvValue pv_bool_(bool v)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_BOOL;
    r.u.b = v;
    return r;
}

static LnvValue pv_str_(const char *s)
{
    LnvValue r;
    memset(&r, 0, sizeof(r));
    r.type = LNV_VALUE_STRING;
    r.u.str.ptr = s != NULL ? s : "";
    r.u.str.len = strlen(r.u.str.ptr);
    return r;
}

static void wr_u16le_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static void wr_u32le_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

/* Fast ASCII case-insensitive substring check (zero allocation, used over 20k synthetic tracks). */
static bool ascii_contains_ci_(const char *hay, const char *needle_lower, size_t nlen)
{
    const char *p;
    if (nlen == 0u) return true;
    for (p = hay; *p != '\0'; ++p) {
        if ((char)tolower((unsigned char)*p) == needle_lower[0]) {
            size_t k = 1u;
            while (k < nlen && p[k] != '\0' && (char)tolower((unsigned char)p[k]) == needle_lower[k]) {
                k++;
            }
            if (k == nlen) return true;
        }
    }
    return false;
}

/* ==== Deterministic 20,000-Track Synthetic Library =========================================== */

static LnvResult populate_synthetic_library_(LnvPlayerState *st, uint32_t count)
{
    static const char *const k_words_a[16] = {
        "Nocturne", "Prelude", "Solstice", "Resonance", "Harmonic", "Aether", "Chromatic", "Cascade",
        "Vesper",   "Overture","Mirage",   "Pulse",     "Sonata",   "Velvet", "Horizon",   "Lumen"
    };
    static const char *const k_words_b[16] = {
        "in D Minor", "No. 4",     "Suite",   "Reprise",  "Drift",    "Echoes",  "Etude",   "Sketch",
        "Acoustic",   "Session",   "Live",    "Remaster", "Studio",   "Waves",   "Fields",  "Signal"
    };
    static const char *const k_artists[12] = {
        "A. Kurosawa",   "M. Lindqvist", "S. Takahashi", "E. Moreau",
        "K. Lindholm",   "R. Castell",   "H. Watanabe",  "L. Novak",
        "T. Alverez",    "N. Bergstrom", "C. Delacroix", "J. Halvorsen"
    };
    static const char *const k_albums[10] = {
        "Analog Studies",  "Quiet Hours",     "Glass Cathedral", "Master Tape Vol. 1", "Late Night Sessions",
        "Chamber Works",   "Spectral Lines",  "Nordic Piano",    "Direct-to-Disc",     "Reference Cuts"
    };
    static const char *const k_codecs[4] = { "FLAC", "WAV", "Opus", "MP3" };
    static const uint32_t k_rates[4]     = { 44100u, 48000u, 96000u, 192000u };
    static const uint32_t k_bits[4]      = { 16u, 24u, 24u, 24u };
    static const float k_freqs[8]        = { 220.0f, 246.94f, 261.63f, 293.66f, 329.63f, 349.23f, 392.0f, 440.0f };
    uint32_t i;

    st->tracks = (LnvPlayerTrack *)malloc((size_t)count * sizeof(LnvPlayerTrack));
    st->filtered = (uint32_t *)malloc((size_t)count * sizeof(uint32_t));
    if (st->tracks == NULL || st->filtered == NULL) {
        free(st->tracks);
        free(st->filtered);
        st->tracks = NULL;
        st->filtered = NULL;
        return LNV_ERR_OUT_OF_MEMORY;
    }

    for (i = 0u; i < count; ++i) {
        LnvPlayerTrack *t = &st->tracks[i];
        uint32_t h = i * 2654435761u;
        uint32_t ci = h & 3u;
        uint32_t ri = (h >> 4) & 3u;
        uint32_t sr = (ci == 2u || ci == 3u) ? 48000u : k_rates[ri];
        uint32_t bd = (ci == 2u || ci == 3u) ? 16u : k_bits[ri];
        t->id = i;
        (void)snprintf(t->title, sizeof(t->title), "%s %s #%05u",
                       k_words_a[i & 15u], k_words_b[(i >> 4) & 15u], (unsigned)(i + 1u));
        (void)snprintf(t->artist, sizeof(t->artist), "%s", k_artists[(h >> 8) % 12u]);
        (void)snprintf(t->album, sizeof(t->album), "%s", k_albums[(h >> 13) % 10u]);
        (void)snprintf(t->format_tag, sizeof(t->format_tag), "%s %u/%uk",
                       k_codecs[ci], (unsigned)bd, (unsigned)(sr / 1000u));
        t->sample_rate = sr;
        t->bit_depth = bd;
        t->duration_sec = 140u + ((h >> 18) % 220u);
        t->bpm = 72u + ((h >> 22) % 104u);
        t->base_freq_hz = k_freqs[i & 7u];
        st->filtered[i] = i;
    }
    st->track_count = count;
    st->filtered_count = count;
    return LNV_OK;
}

/* ==== Synthesize Deterministic Stereo S16 WAV in Memory (Decoded via Lunivect::Media) ======== */

static LnvResult synthesize_track_wav_(float base_freq_hz, uint32_t sample_rate, uint32_t duration_sec_synth,
                                       uint8_t **out_bytes, size_t *out_size)
{
    uint32_t total_frames = sample_rate * duration_sec_synth;
    uint32_t data_bytes = total_frames * 2u * 2u; /* stereo S16 */
    size_t file_size = 44u + (size_t)data_bytes;
    uint8_t *buf = (uint8_t *)malloc(file_size);
    uint32_t f;
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;

    memcpy(buf + 0, "RIFF", 4u);
    wr_u32le_(buf + 4, (uint32_t)(file_size - 8u));
    memcpy(buf + 8, "WAVE", 4u);
    memcpy(buf + 12, "fmt ", 4u);
    wr_u32le_(buf + 16, 16u);
    wr_u16le_(buf + 20, 1u); /* PCM */
    wr_u16le_(buf + 22, 2u); /* stereo */
    wr_u32le_(buf + 24, sample_rate);
    wr_u32le_(buf + 28, sample_rate * 4u);
    wr_u16le_(buf + 32, 4u);
    wr_u16le_(buf + 34, 16u);
    memcpy(buf + 36, "data", 4u);
    wr_u32le_(buf + 40, data_bytes);

    for (f = 0u; f < total_frames; ++f) {
        double t = (double)f / (double)sample_rate;
        double beat = 0.55 + 0.45 * sin(2.0 * 3.141592653589793 * 2.0 * t);
        double env = (f < 256u) ? ((double)f / 256.0)
                   : ((f + 256u > total_frames) ? ((double)(total_frames - f) / 256.0) : 1.0);
        double w = 0.34 * sin(6.283185307179586 * (double)base_freq_hz * t)
                 + 0.24 * sin(6.283185307179586 * (double)(base_freq_hz * 1.5f) * t)
                 + 0.18 * sin(6.283185307179586 * (double)(base_freq_hz * 2.0f) * t)
                 + 0.12 * sin(6.283185307179586 * (double)(base_freq_hz * 4.0f) * t)
                 + 0.08 * sin(6.283185307179586 * (double)(base_freq_hz * 8.0f) * t);
        double sl = w * beat * env;
        double sr = w * (0.60 + 0.40 * cos(2.0 * 3.141592653589793 * 2.0 * t)) * env;
        int16_t il = (int16_t)(sl * 28000.0);
        int16_t ir = (int16_t)(sr * 28000.0);
        size_t off = 44u + (size_t)f * 4u;
        wr_u16le_(buf + off + 0u, (uint16_t)il);
        wr_u16le_(buf + off + 2u, (uint16_t)ir);
    }

    *out_bytes = buf;
    *out_size = file_size;
    return LNV_OK;
}

/* ==== Virtualized LnvListModel & Delegate (20,000 Tracks) ==================================== */

static uint32_t plm_count_(const LnvListModel *m)
{
    const LnvPlayerListModel *pm = (const LnvPlayerListModel *)m;
    return pm->owner != NULL ? pm->owner->filtered_count : 0u;
}

static uint64_t plm_key_(const LnvListModel *m, uint32_t index)
{
    const LnvPlayerListModel *pm = (const LnvPlayerListModel *)m;
    if (pm->owner == NULL || index >= pm->owner->filtered_count) return 0u;
    return (uint64_t)pm->owner->tracks[pm->owner->filtered[index]].id + 1u;
}

static uint32_t plm_index_of_key_(const LnvListModel *m, uint64_t key)
{
    const LnvPlayerListModel *pm = (const LnvPlayerListModel *)m;
    uint32_t target, i;
    if (pm->owner == NULL || key == 0u) return LNV_LIST_NO_INDEX;
    target = (uint32_t)(key - 1u);
    for (i = 0u; i < pm->owner->filtered_count; ++i) {
        if (pm->owner->tracks[pm->owner->filtered[i]].id == target) return i;
    }
    return LNV_LIST_NO_INDEX;
}

static LnvResult plm_subscribe_(LnvListModel *m, LnvListModelChangedFn cb, void *user, uint64_t *out_token)
{
    LnvPlayerListModel *pm = (LnvPlayerListModel *)m;
    pm->cb = cb;
    pm->cb_user = user;
    pm->active_token = ++pm->next_token;
    if (out_token != NULL) *out_token = pm->active_token;
    return LNV_OK;
}

static void plm_unsubscribe_(LnvListModel *m, uint64_t token)
{
    LnvPlayerListModel *pm = (LnvPlayerListModel *)m;
    if (pm->active_token == token) {
        pm->cb = NULL;
        pm->cb_user = NULL;
        pm->active_token = 0u;
    }
}

static const LnvListModelVtbl k_plm_vtbl_ = {
    (uint32_t)sizeof(LnvListModelVtbl),
    plm_count_,
    plm_key_,
    NULL,
    plm_index_of_key_,
    plm_subscribe_,
    plm_unsubscribe_
};

static LnvResult pl_create_row_item_(LnvUi *ui, uint32_t view_type, void *user, LnvNode *out_node)
{
    LnvNode row = {0u}, t_title = {0u}, t_fmt = {0u};
    LnvValue v;
    LnvResult r;
    LNV_UNUSED(view_type);
    LNV_UNUSED(user);

    r = lnv_node_create(ui, LNV_WIDGET_ROW, &row);
    if (r != LNV_OK) return r;
    (void)lnv_node_set_float(ui, row, LNV_PROP_GAP, 8.0f);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(34.0f);
    (void)lnv_node_set(ui, row, LNV_PROP_HEIGHT, &v);
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_THICKNESS;
    v.u.thickness = lnv_thickness(4.0f, 8.0f, 4.0f, 8.0f);
    (void)lnv_node_set(ui, row, LNV_PROP_PADDING, &v);

    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &t_title);
    if (r != LNV_OK) { lnv_node_destroy(ui, row); return r; }
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length(1.0f, LNV_UNIT_FILL);
    (void)lnv_node_set(ui, t_title, LNV_PROP_WIDTH, &v);
    (void)lnv_node_set_float(ui, t_title, LNV_PROP_FONT_SIZE, 12.5f);
    (void)lnv_node_set_int(ui, t_title, LNV_PROP_MAX_LINES, 1);
    (void)lnv_node_set_enum(ui, t_title, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
    (void)lnv_node_append(ui, row, t_title);

    r = lnv_node_create(ui, LNV_WIDGET_TEXT, &t_fmt);
    if (r != LNV_OK) { lnv_node_destroy(ui, row); return r; }
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_LENGTH;
    v.u.length = lnv_length_dp(92.0f);
    (void)lnv_node_set(ui, t_fmt, LNV_PROP_WIDTH, &v);
    (void)lnv_node_set_float(ui, t_fmt, LNV_PROP_FONT_SIZE, 11.0f);
    (void)lnv_node_set_int(ui, t_fmt, LNV_PROP_MAX_LINES, 1);
    (void)lnv_node_set_enum(ui, t_fmt, LNV_PROP_TEXT_OVERFLOW, LNV_TEXT_OVERFLOW_ELLIPSIS);
    (void)lnv_node_append(ui, row, t_fmt);

    *out_node = row;
    return LNV_OK;
}

static void pl_bind_row_item_(LnvUi *ui, LnvNode item_node, const LnvListModel *model, uint32_t index, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    LnvNode t_title, t_fmt;
    char line[128];
    LNV_UNUSED(model);
    if (st == NULL || index >= st->filtered_count) return;
    {
        const LnvPlayerTrack *t = &st->tracks[st->filtered[index]];
        t_title = lnv_node_first_child(ui, item_node);
        t_fmt = lnv_node_next_sibling(ui, t_title);
        (void)snprintf(line, sizeof(line), "%s - %s", t->title, t->artist);
        if (!lnv_node_is_null(t_title)) (void)lnv_node_set_string(ui, t_title, LNV_PROP_TEXT, line);
        if (!lnv_node_is_null(t_fmt)) (void)lnv_node_set_string(ui, t_fmt, LNV_PROP_TEXT, t->format_tag);
    }
}

/* ==== Canvas Draw Callbacks: Waveform Peak Pyramid & Live FFT Spectrum ======================= */

static void waveform_draw_cb_(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    const LnvPlayerState *st = (const LnvPlayerState *)user;
    LnvPaint bg = lnv_paint_solid(lnv_color8(20u, 24u, 33u, 255u));
    LnvPaint bar_played = lnv_paint_solid(lnv_color8(66u, 184u, 255u, 255u));
    LnvPaint bar_rest = lnv_paint_solid(lnv_color8(78u, 96u, 128u, 255u));
    LnvPaint head_paint = lnv_paint_solid(lnv_color8(255u, 180u, 64u, 255u));
    LnvPaint mid_paint = lnv_paint_solid(lnv_color8(44u, 52u, 68u, 255u));
    float mid_y = bounds.y + bounds.h * 0.5f;
    float frac = (st != NULL && st->dur_sec > 0.0) ? (float)(st->pos_sec / st->dur_sec) : 0.0f;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);

    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;

    lnv_canvas_fill_rounded_rect(canvas, bounds, lnv_corner_radii(6.0f), &bg);
    lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x + 8.0f, mid_y - 0.5f, bounds.w - 16.0f, 1.0f), &mid_paint);

    if (st != NULL && st->waveform != NULL && bounds.w > 24.0f && bounds.h > 12.0f) {
        uint32_t lvl_count = lnv_audio_waveform_level_count(st->waveform);
        uint32_t lvl = (lvl_count > 1u) ? 1u : 0u;
        const LnvAudioPeak *peaks = NULL;
        uint32_t got = lnv_audio_waveform_level_peaks(st->waveform, lvl, &peaks);
        if (got > 128u) got = 128u;
        if (got > 0u && peaks != NULL) {
            float inner_w = bounds.w - 16.0f;
            float max_half = bounds.h * 0.42f;
            float step = inner_w / (float)got;
            float bar_w = step > 2.5f ? (step - 1.0f) : step;
            uint32_t k;
            for (k = 0u; k < got; ++k) {
                float amp = fabsf(peaks[k].max_sample) > fabsf(peaks[k].min_sample)
                          ? fabsf(peaks[k].max_sample) : fabsf(peaks[k].min_sample);
                float half_h = amp * max_half;
                float bx = bounds.x + 8.0f + (float)k * step;
                float bar_frac = (float)k / (float)got;
                if (half_h < 1.5f) half_h = 1.5f;
                lnv_canvas_fill_rect(canvas, lnv_rect(bx, mid_y - half_h, bar_w, half_h * 2.0f),
                                     (bar_frac <= frac) ? &bar_played : &bar_rest);
            }
        }
    }

    if (bounds.w > 20.0f) {
        float hx = bounds.x + 8.0f + (bounds.w - 16.0f) * frac;
        lnv_canvas_fill_rect(canvas, lnv_rect(hx - 1.0f, bounds.y + 4.0f, 2.0f, bounds.h - 8.0f), &head_paint);
    }
}

static void spectrum_draw_cb_(LnvUi *ui, LnvNode node, LnvCanvas *canvas, LnvRect bounds, void *user)
{
    const LnvPlayerState *st = (const LnvPlayerState *)user;
    LnvPaint bg = lnv_paint_solid(lnv_color8(16u, 20u, 28u, 255u));
    LnvPaint grid = lnv_paint_solid(lnv_color8(34u, 42u, 58u, 255u));
    uint32_t k;
    LNV_UNUSED(ui);
    LNV_UNUSED(node);

    lnv_canvas_fill_rounded_rect(canvas, bounds, lnv_corner_radii(6.0f), &bg);
    if (bounds.w <= 20.0f || bounds.h <= 20.0f) return;

    /* Subtle horizontal dB grid lines. */
    for (k = 1u; k <= 3u; ++k) {
        float gy = bounds.y + bounds.h * ((float)k * 0.25f);
        lnv_canvas_fill_rect(canvas, lnv_rect(bounds.x + 8.0f, gy, bounds.w - 16.0f, 1.0f), &grid);
    }

    if (st != NULL) {
        float inner_w = bounds.w - 16.0f;
        float inner_h = bounds.h - 14.0f;
        float step = inner_w / (float)LNV_PLAYER_SPECTRUM_BINS;
        float bar_w = step > 3.0f ? (step - 2.0f) : (step * 0.8f);
        for (k = 0u; k < LNV_PLAYER_SPECTRUM_BINS; ++k) {
            float v = st->spectrum_bars[k];
            float bh = v * inner_h;
            float bx = bounds.x + 8.0f + (float)k * step;
            uint8_t r_col = (uint8_t)(48u + (uint32_t)(v * 180.0f));
            uint8_t g_col = (uint8_t)(160u + (uint32_t)((1.0f - v) * 70.0f));
            uint8_t b_col = (uint8_t)(255u - (uint32_t)(v * 120.0f));
            LnvPaint bp = lnv_paint_solid(lnv_color8(r_col, g_col, b_col, 255u));
            if (bh < 2.0f) bh = 2.0f;
            lnv_canvas_fill_rounded_rect(canvas,
                                         lnv_rect(bx, bounds.y + bounds.h - 7.0f - bh, bar_w, bh),
                                         lnv_corner_radii(2.0f), &bp);
        }
    }
}

/* ==== Store Sync Helpers ===================================================================== */

static void sync_chain_to_store_(LnvPlayerState *st)
{
    const char *badge;
    if (st->audio_output != NULL) {
        (void)lnv_audio_output_chain_info(st->audio_output, &st->chain_info);
    }
    if (st->chain_info.is_bitperfect) {
        badge = "[BITPERFECT PASSTHROUGH]";
    } else if (st->chain_info.dsp_active) {
        badge = "[STANDARD + DSP]";
    } else {
        badge = "[STANDARD]";
    }
    (void)lnv_store_set(st->store, "chain.badge", &(LnvValue){ .type = LNV_VALUE_STRING, .u.str = { badge, strlen(badge) } });
    (void)lnv_store_set(st->store, "chain.summary", &(LnvValue){ .type = LNV_VALUE_STRING,
                        .u.str = { st->chain_info.summary, strlen(st->chain_info.summary) } });
    (void)lnv_store_set(st->store, "chain.status", &(LnvValue){ .type = LNV_VALUE_STRING,
                        .u.str = { st->chain_status, strlen(st->chain_status) } });
}

static void sync_dsp_to_store_(LnvPlayerState *st)
{
    char tbuf[32], pbuf[32];
    LnvValue v;
    (void)snprintf(tbuf, sizeof(tbuf), "Speed %.2fx", (double)st->tempo_pct / 100.0);
    (void)snprintf(pbuf, sizeof(pbuf), "Pitch %+.0fst", (double)st->pitch_st);
    v = pv_f32_(st->volume_pct);  (void)lnv_store_set(st->store, "dsp.volume_pct", &v);
    v = pv_bool_(st->bitperfect); (void)lnv_store_set(st->store, "dsp.bitperfect", &v);
    v = pv_bool_(st->eq_enabled); (void)lnv_store_set(st->store, "dsp.eq_enabled", &v);
    v = pv_f32_(st->tempo_pct);   (void)lnv_store_set(st->store, "dsp.tempo_pct", &v);
    v = pv_f32_(st->pitch_st);    (void)lnv_store_set(st->store, "dsp.pitch_st", &v);
    v = pv_str_(tbuf);            (void)lnv_store_set(st->store, "dsp.tempo_label", &v);
    v = pv_str_(pbuf);            (void)lnv_store_set(st->store, "dsp.pitch_label", &v);
}

static void sync_transport_to_store_(LnvPlayerState *st)
{
    LnvValue v;
    float permille = (st->dur_sec > 0.0) ? (float)((st->pos_sec / st->dur_sec) * 1000.0) : 0.0f;
    if (permille < 0.0f) permille = 0.0f;
    if (permille > 1000.0f) permille = 1000.0f;
    v = pv_str_(st->playing ? "Pause" : "Play"); (void)lnv_store_set(st->store, "transport.play_label", &v);
    v = pv_f32_(permille);                       (void)lnv_store_set(st->store, "transport.seek_permille", &v);
    v = pv_i32_((int32_t)st->pos_sec);           (void)lnv_store_set(st->store, "transport.pos_sec", &v);
    v = pv_i32_((int32_t)st->dur_sec);           (void)lnv_store_set(st->store, "transport.dur_sec", &v);
}

static void sync_now_playing_to_store_(LnvPlayerState *st)
{
    const LnvPlayerTrack *t = &st->tracks[st->current_track_idx];
    char sub[128], fmt[128];
    LnvValue v;
    (void)snprintf(sub, sizeof(sub), "%s  |  %s", t->artist, t->album);
    (void)snprintf(fmt, sizeof(fmt), "%s  |  %u Hz / %u-bit  |  %u BPM",
                   t->format_tag, (unsigned)t->sample_rate, (unsigned)t->bit_depth, (unsigned)t->bpm);
    v = pv_str_(t->title); (void)lnv_store_set(st->store, "now.title", &v);
    v = pv_str_(sub);      (void)lnv_store_set(st->store, "now.subtitle", &v);
    v = pv_str_(fmt);      (void)lnv_store_set(st->store, "now.format", &v);
}

/* ==== Audio + Media Pipeline Setup / Teardown ================================================ */

static void close_media_pipeline_(LnvPlayerState *st)
{
    if (st->media_feeder != NULL) {
        lnv_media_audio_feeder_destroy(st->media_feeder);
        st->media_feeder = NULL;
    }
    if (st->media_decoder != NULL) {
        lnv_media_audio_decoder_destroy(st->media_decoder);
        st->media_decoder = NULL;
    }
    if (st->media_source != NULL) {
        lnv_media_source_destroy(st->media_source);
        st->media_source = NULL;
    }
    if (st->waveform != NULL) {
        lnv_audio_waveform_destroy(st->waveform);
        st->waveform = NULL;
    }
    free(st->wav_bytes);
    st->wav_bytes = NULL;
    st->wav_size = 0u;
}

static void close_audio_output_(LnvPlayerState *st)
{
    /* Feeder must always be destroyed before closing audio output! */
    if (st->media_feeder != NULL) {
        lnv_media_audio_feeder_destroy(st->media_feeder);
        st->media_feeder = NULL;
    }
    if (st->audio_output != NULL) {
        lnv_audio_output_close(st->audio_output);
        st->audio_output = NULL;
    }
    st->audio_stream.id = 0u;
    st->dsp_eq.id = 0u;
    st->dsp_lim.id = 0u;
    st->dsp_stretch.id = 0u;
    st->tap_fft.id = 0u;
    st->has_stretch = false;
}

static LnvResult apply_eq_bands_(LnvPlayerState *st)
{
    static const float k_freqs[10] = { 32.f, 64.f, 125.f, 250.f, 500.f, 1000.f, 2000.f, 4000.f, 8000.f, 16000.f };
    static const float k_gains[10] = { 2.5f, 1.5f, 0.5f, -1.0f, 0.0f, 1.0f, 1.5f, 1.0f, 2.0f, 1.5f };
    LnvAudioEqBand bands[10];
    uint32_t k;
    if (st->dsp_eq.id == 0u || st->audio_output == NULL) return LNV_OK;
    for (k = 0u; k < 10u; ++k) {
        bands[k].type = (k == 0u) ? LNV_AUDIO_EQ_LOW_SHELF
                      : ((k == 9u) ? LNV_AUDIO_EQ_HIGH_SHELF : LNV_AUDIO_EQ_PEAK);
        bands[k].frequency_hz = k_freqs[k];
        bands[k].gain_db = k_gains[k];
        bands[k].q = 1.41f;
        bands[k].enabled = true;
    }
    (void)lnv_audio_dsp_set_eq_bands(st->audio_output, st->dsp_eq, bands, 10u);
    return lnv_audio_dsp_set_bypass(st->audio_output, st->dsp_eq, !st->eq_enabled);
}

static LnvResult open_audio_pipeline_(LnvPlayerState *st, bool want_bitperfect)
{
    LnvAudioOutputDesc od = lnv_audio_output_desc_default();
    LnvAudioStreamDesc sd = lnv_audio_stream_desc_default();
    LnvAudioTapDesc td = lnv_audio_tap_desc_default();
    LnvResult r;

    close_audio_output_(st);

    od.mode = want_bitperfect ? LNV_AUDIO_MODE_BITPERFECT : LNV_AUDIO_MODE_STANDARD;
    od.spec.format = want_bitperfect ? LNV_AUDIO_FMT_S16 : LNV_AUDIO_FMT_F32;
    od.spec.sample_rate = 48000u;
    od.spec.channels = 2u;
    od.desired_period_frames = 512u;

    r = lnv_audio_output_open(st->audio_engine, &od, &st->audio_output);
    if (r != LNV_OK) {
        if (want_bitperfect) {
            (void)snprintf(st->chain_status, sizeof(st->chain_status),
                           "BITPERFECT unavailable (%d); fell back to STANDARD", (int)r);
            st->bitperfect = false;
            return open_audio_pipeline_(st, false);
        }
        return r;
    }
    st->bitperfect = want_bitperfect;

    sd.source_spec.format = want_bitperfect ? LNV_AUDIO_FMT_S16 : LNV_AUDIO_FMT_F32;
    sd.source_spec.sample_rate = 48000u;
    sd.source_spec.channels = 2u;
    sd.ring_capacity_frames = 16384u;
    sd.initial_gain = want_bitperfect ? 1.0f : (st->volume_pct / 100.0f);
    sd.initial_pan = 0.0f;

    r = lnv_audio_stream_create(st->audio_output, &sd, &st->audio_stream);
    if (r != LNV_OK) { close_audio_output_(st); return r; }

    /* Master-bus read-only FFT tap is allowed in BOTH STANDARD and BITPERFECT (RFC-0012 §3.2). */
    td.fft_size = 2048u;
    td.window = LNV_AUDIO_WINDOW_HANN;
    td.a_weighting = true;
    td.smoothing = 0.65f;
    r = lnv_audio_tap_create(st->audio_output, &td, &st->tap_fft);
    if (r != LNV_OK) { close_audio_output_(st); return r; }

    if (!want_bitperfect) {
        LnvAudioDspDesc dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_EQ;
        dd.stream = st->audio_stream;
        dd.eq_band_count = 10u;
        if (lnv_audio_dsp_create(st->audio_output, &dd, &st->dsp_eq) == LNV_OK) {
            (void)apply_eq_bands_(st);
        }

        dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_STRETCH;
        dd.stream = st->audio_stream;
        if (lnv_audio_dsp_create(st->audio_output, &dd, &st->dsp_stretch) == LNV_OK) {
            LnvAudioStretchParams sp;
            sp.tempo = st->tempo_pct / 100.0f;
            sp.pitch_semitones = st->pitch_st;
            sp.cheaper_mode = false;
            (void)lnv_audio_dsp_set_stretch(st->audio_output, st->dsp_stretch, &sp);
            st->has_stretch = true;
        }

        dd = lnv_audio_dsp_desc_default();
        dd.kind = LNV_AUDIO_DSP_LIMITER;
        dd.bus = lnv_audio_output_master_bus(st->audio_output);
        if (lnv_audio_dsp_create(st->audio_output, &dd, &st->dsp_lim) == LNV_OK) {
            LnvAudioLimiterParams lp = { -0.3f, 5.0f, 50.0f };
            (void)lnv_audio_dsp_set_limiter(st->audio_output, st->dsp_lim, &lp);
        }
        (void)snprintf(st->chain_status, sizeof(st->chain_status), "DSP ready");
    } else {
        (void)snprintf(st->chain_status, sizeof(st->chain_status), "Integer S16 passthrough (DSP bypassed)");
    }

    if (st->playing) {
        (void)lnv_audio_stream_play(st->audio_output, st->audio_stream);
    }
    return LNV_OK;
}

static LnvResult attach_media_feeder_for_current_track_(LnvPlayerState *st)
{
    LnvMediaAudioDecoderDesc ddesc;
    LnvMediaAudioFeederDesc fdesc;
    LnvAudioWaveformDesc wdesc = lnv_audio_waveform_desc_default();
    LnvAudioWaveformBuilder *wb = NULL;
    LnvMediaAudioDecoder *wf_dec = NULL;
    LnvMediaSource *wf_src = NULL;
    float tmp_pcm[1024 * 2];
    uint32_t got = 0u;
    LnvResult r;
    const LnvPlayerTrack *t = &st->tracks[st->current_track_idx];

    close_media_pipeline_(st);

    /* Synthesize a 2-second 48 kHz stereo WAV representing this track. */
    r = synthesize_track_wav_(t->base_freq_hz, 48000u, 2u, &st->wav_bytes, &st->wav_size);
    if (r != LNV_OK) return r;
    st->dur_sec = 2.0;
    st->pos_sec = 0.0;

    /* 1. Build waveform peak pyramid via a temporary Media decode pass into LnvAudioWaveformBuilder. */
    r = lnv_media_source_open_memory(st->ctx, st->wav_bytes, st->wav_size, NULL, &wf_src);
    if (r != LNV_OK) return r;
    memset(&ddesc, 0, sizeof(ddesc));
    ddesc.size = (uint32_t)sizeof(ddesc);
    ddesc.output_format = LNV_AUDIO_FMT_F32;
    r = lnv_media_audio_decoder_create(wf_src, &ddesc, &wf_dec);
    if (r == LNV_OK) {
        r = lnv_audio_waveform_builder_create(st->ctx, &wdesc, 2u, &wb);
        if (r == LNV_OK) {
            for (;;) {
                r = lnv_media_audio_decoder_read_frames(wf_dec, tmp_pcm, 1024u, &got);
                if (r != LNV_OK || got == 0u) break;
                (void)lnv_audio_waveform_builder_push_f32(wb, tmp_pcm, got);
            }
            (void)lnv_audio_waveform_builder_finish(wb, &st->waveform);
            lnv_audio_waveform_builder_destroy(wb);
        }
        lnv_media_audio_decoder_destroy(wf_dec);
    }
    lnv_media_source_destroy(wf_src);

    /* 2. Open playback Media source + decoder matching active output format (S16 in BITPERFECT, F32 in STANDARD). */
    r = lnv_media_source_open_memory(st->ctx, st->wav_bytes, st->wav_size, NULL, &st->media_source);
    if (r != LNV_OK) return r;
    memset(&ddesc, 0, sizeof(ddesc));
    ddesc.size = (uint32_t)sizeof(ddesc);
    ddesc.output_format = st->bitperfect ? LNV_AUDIO_FMT_S16 : LNV_AUDIO_FMT_F32;
    r = lnv_media_audio_decoder_create(st->media_source, &ddesc, &st->media_decoder);
    if (r != LNV_OK) return r;

    memset(&fdesc, 0, sizeof(fdesc));
    fdesc.size = (uint32_t)sizeof(fdesc);
    fdesc.flags = st->offline_audio ? LNV_MEDIA_FEEDER_MANUAL : 0u;
    fdesc.decode_chunk_frames = 2048u;
    r = lnv_media_audio_feeder_create(st->ctx, st->audio_output, st->audio_stream,
                                      st->media_decoder, &fdesc, &st->media_feeder);
    if (r != LNV_OK) return r;

    sync_now_playing_to_store_(st);
    sync_transport_to_store_(st);
    sync_chain_to_store_(st);
    if (!lnv_node_is_null(st->n_waveform)) (void)lnv_node_invalidate_render(st->ui, st->n_waveform);
    return LNV_OK;
}

static void refresh_spectrum_and_clock_(LnvPlayerState *st)
{
    uint32_t written = 0u;
    LnvAudioPosition pos;
    if (st->audio_output == NULL) return;

    (void)lnv_audio_output_poll(st->audio_output);

    if (st->audio_stream.id != 0u && lnv_audio_stream_position(st->audio_output, st->audio_stream, &pos) == LNV_OK) {
        st->pos_sec = (double)pos.content_ns / 1e9;
        if (st->pos_sec > st->dur_sec) st->pos_sec = st->dur_sec;
        sync_transport_to_store_(st);
    }

    if (st->tap_fft.id != 0u &&
        lnv_audio_tap_read_spectrum(st->audio_output, st->tap_fft, st->raw_fft_db, 1025u, &written) == LNV_OK &&
        written > 4u) {
        uint32_t k;
        float max_db = -120.0f;
        for (k = 0u; k < LNV_PLAYER_SPECTRUM_BINS; ++k) {
            /* Log-spaced frequency bin mapping from bin 1..written/2. */
            float t0 = (float)k / (float)LNV_PLAYER_SPECTRUM_BINS;
            float t1 = (float)(k + 1u) / (float)LNV_PLAYER_SPECTRUM_BINS;
            uint32_t b0 = (uint32_t)(1.0f * powf((float)(written / 2u), t0));
            uint32_t b1 = (uint32_t)(1.0f * powf((float)(written / 2u), t1));
            uint32_t b;
            float best = -96.0f;
            if (b0 < 1u) b0 = 1u;
            if (b1 <= b0) b1 = b0 + 1u;
            if (b1 > written) b1 = written;
            for (b = b0; b < b1; ++b) {
                if (st->raw_fft_db[b] > best) best = st->raw_fft_db[b];
            }
            if (best > max_db) max_db = best;
            {
                float norm = (best + 80.0f) / 80.0f;
                if (norm < 0.0f) norm = 0.0f;
                if (norm > 1.0f) norm = 1.0f;
                st->spectrum_bars[k] = norm;
            }
        }
        st->peak_fft_db = max_db;
    }

    sync_chain_to_store_(st);
    if (!lnv_node_is_null(st->n_waveform)) (void)lnv_node_invalidate_render(st->ui, st->n_waveform);
    if (!lnv_node_is_null(st->n_spectrum)) (void)lnv_node_invalidate_render(st->ui, st->n_spectrum);
}

/* ==== Named UI Handlers Registered for player.lnvl =========================================== */

static void h_search_changed_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    const char *q;
    LNV_UNUSED(ev);
    if (st == NULL || lnv_node_is_null(st->n_search)) return;
    q = lnv_node_get_string(ui, st->n_search, LNV_PROP_TEXT, NULL);
    (void)lnv_player_set_filter(st, q != NULL ? q : "", NULL);
}

static void h_track_activate_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    uint32_t sel[1];
    LNV_UNUSED(ev);
    if (st == NULL || lnv_node_is_null(st->n_list)) return;
    if (lnv_list_view_selected_indices(ui, st->n_list, sel, 1u) >= 1u && sel[0] < st->filtered_count) {
        (void)lnv_player_select_track(st, st->filtered[sel[0]]);
    }
}

static void pl_tracks_moved_(void *user, const LnvListChange *change)
{
    const LnvPlayerState *st = (const LnvPlayerState *)user;
    if (st->list_model.cb != NULL) st->list_model.cb(st->list_model.cb_user, change);
}

/* Tracks change places in the list: with the mouse or a finger, or with Alt and the arrow keys. Not while a search shows only
 * some of them (canReorder in player.lnvl), so the rows of the list are the tracks. */
static void h_tracks_moved_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    const LnvDropEventArgs *a = (const LnvDropEventArgs *)ev->args;
    uint32_t playing, i;
    if (st == NULL || st->filtered_count != st->track_count || a->items->list.id != st->n_list.id) {
        (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL);
        return;
    }
    playing = st->tracks[st->current_track_idx].id;
    if (lnv_list_move_items(st->tracks, sizeof(st->tracks[0]), st->track_count, a->items->ranges, a->items->range_count,
                            a->place.index, pl_tracks_moved_, st, NULL) != LNV_OK) {
        (void)lnv_ui_drop_accept(ui, LNV_DRAG_ACTION_NONE, NULL);
        return;
    }
    for (i = 0u; i < st->track_count && st->tracks[i].id != playing; ++i) {}
    st->current_track_idx = i;
}

static void h_prev_track_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (st == NULL || st->track_count == 0u) return;
    (void)lnv_player_select_track(st, (st->current_track_idx + st->track_count - 1u) % st->track_count);
}

static void h_next_track_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (st == NULL || st->track_count == 0u) return;
    (void)lnv_player_select_track(st, (st->current_track_idx + 1u) % st->track_count);
}

static void h_play_pause_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    if (st != NULL) (void)lnv_player_set_playing(st, !st->playing);
}

static void h_seek_commit_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    float v;
    if (st == NULL || ev == NULL) return;
    v = lnv_node_get_float(ui, ev->target, LNV_PROP_VALUE);
    (void)lnv_player_seek_fraction(st, v / 1000.0f);
}

static void h_volume_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    if (st == NULL || ev == NULL) return;
    (void)lnv_player_set_volume(st, lnv_node_get_float(ui, ev->target, LNV_PROP_VALUE));
}

static void h_bitperfect_toggle_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    if (st == NULL || ev == NULL) return;
    (void)lnv_player_set_bitperfect(st, lnv_node_get_bool(ui, ev->target, LNV_PROP_CHECKED));
}

static void h_eq_toggle_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    if (st == NULL || ev == NULL) return;
    (void)lnv_player_set_eq_enabled(st, lnv_node_get_bool(ui, ev->target, LNV_PROP_CHECKED));
}

static void h_tempo_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    if (st == NULL || ev == NULL) return;
    (void)lnv_player_set_stretch(st, lnv_node_get_float(ui, ev->target, LNV_PROP_VALUE), st->pitch_st);
}

static void h_pitch_change_(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LnvPlayerState *st = (LnvPlayerState *)user;
    if (st == NULL || ev == NULL) return;
    (void)lnv_player_set_stretch(st, st->tempo_pct, lnv_node_get_float(ui, ev->target, LNV_PROP_VALUE));
}

/* ==== Public API ============================================================================= */

static uint8_t *read_entire_file_(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    long sz;
    uint8_t *buf;
    if (fp == NULL) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    buf = (uint8_t *)malloc((size_t)sz + 1u);
    if (buf == NULL) { fclose(fp); return NULL; }
    if (fread(buf, 1u, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return NULL; }
    buf[sz] = 0u;
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}

LnvResult lnv_player_init(LnvContext *ctx, LnvUi *ui, const LnvPlayerOptions *opts, LnvPlayerState *st)
{
    LnvPlayerOptions def_opts;
    LnvAudioEngineDesc ed = lnv_audio_engine_desc_default();
    LnvLayoutInstantiateDesc idesc = lnv_layout_instantiate_desc_default();
    LnvListViewDelegate lvd = lnv_list_view_delegate_default();
    LnvBuiltinThemeOptions to = lnv_builtin_theme_options_default();
    LnvTheme *th = NULL;
    uint8_t *layout_bytes = NULL;
    size_t layout_len = 0u;
    LnvLayoutDiagList *diags = NULL;
    LnvResult r;

    if (ctx == NULL || ui == NULL || st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    memset(st, 0, sizeof(*st));
    memset(&def_opts, 0, sizeof(def_opts));
    def_opts.layout_path = LNV_PLAYER_DEMO_LNVL_PATH;
    def_opts.track_count = LNV_PLAYER_DEFAULT_TRACK_COUNT;
    def_opts.theme = LNV_BUILTIN_THEME_DARK;
    if (opts == NULL) opts = &def_opts;

    st->ctx = ctx;
    st->ui = ui;
    st->offline_audio = opts->offline_audio;
    st->playing = true;
    st->bitperfect = opts->start_bitperfect;
    st->eq_enabled = true;
    st->volume_pct = 80.0f;
    st->tempo_pct = 100.0f;
    st->pitch_st = 0.0f;
    st->peak_fft_db = -120.0f;

    r = lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT | LNV_WIDGETS_BASIC | LNV_WIDGETS_EXTENDED);
    if (r != LNV_OK) return r;

    if (lnv_theme_create_builtin(ctx, opts->theme, &to, &th) == LNV_OK) {
        (void)lnv_ui_set_theme(ui, th);
        lnv_theme_release(th);
    }

    r = populate_synthetic_library_(st, opts->track_count > 0u ? opts->track_count : LNV_PLAYER_DEFAULT_TRACK_COUNT);
    if (r != LNV_OK) { lnv_player_destroy(st); return r; }

    r = lnv_store_create(ctx, NULL, &st->store);
    if (r != LNV_OK) { lnv_player_destroy(st); return r; }

    /* Populate initial store keys before Layout instantiation. */
    {
        LnvValue v;
        v = pv_i32_((int32_t)st->track_count);    (void)lnv_store_set(st->store, "lib.total", &v);
        v = pv_i32_((int32_t)st->filtered_count); (void)lnv_store_set(st->store, "lib.filtered", &v);
        v = pv_str_("Filter: 0.0 ms");            (void)lnv_store_set(st->store, "lib.search_ms_text", &v);
        sync_dsp_to_store_(st);
        sync_now_playing_to_store_(st);
        sync_transport_to_store_(st);
    }

    /* Register named UI handlers referenced by player.lnvl. */
    (void)lnv_ui_register_handler(ui, "onSearchChanged", h_search_changed_, st);
    (void)lnv_ui_register_handler(ui, "onTrackActivate", h_track_activate_, st);
    (void)lnv_ui_register_handler(ui, "onTrackSelect", h_track_activate_, st);
    (void)lnv_ui_register_handler(ui, "onTracksMoved", h_tracks_moved_, st);
    (void)lnv_ui_register_handler(ui, "onPrevTrack", h_prev_track_, st);
    (void)lnv_ui_register_handler(ui, "onPlayPause", h_play_pause_, st);
    (void)lnv_ui_register_handler(ui, "onNextTrack", h_next_track_, st);
    (void)lnv_ui_register_handler(ui, "onSeekCommit", h_seek_commit_, st);
    (void)lnv_ui_register_handler(ui, "onVolumeChange", h_volume_change_, st);
    (void)lnv_ui_register_handler(ui, "onBitperfectToggle", h_bitperfect_toggle_, st);
    (void)lnv_ui_register_handler(ui, "onEqToggle", h_eq_toggle_, st);
    (void)lnv_ui_register_handler(ui, "onTempoChange", h_tempo_change_, st);
    (void)lnv_ui_register_handler(ui, "onPitchChange", h_pitch_change_, st);

    /* Load player.lnvl or compiled player.lnvlb. */
    {
        const char *lpath = opts->layout_path != NULL
                          ? opts->layout_path
                          : (opts->use_binary ? LNV_PLAYER_DEMO_LNVLB_PATH : LNV_PLAYER_DEMO_LNVL_PATH);
        layout_bytes = read_entire_file_(lpath, &layout_len);
        if (layout_bytes == NULL) { lnv_player_destroy(st); return LNV_ERR_IO; }
        if (opts->use_binary) {
            r = lnv_layout_load_binary(ctx, layout_bytes, layout_len, NULL, &st->layout_doc, &diags);
        } else {
            r = lnv_layout_load_text(ctx, (const char *)layout_bytes, layout_len, NULL, &st->layout_doc, &diags);
        }
        free(layout_bytes);
        lnv_layout_diag_list_destroy(diags);
        if (r != LNV_OK) { lnv_player_destroy(st); return r; }
    }

    idesc.model = lnv_store_model(st->store);
    r = lnv_layout_instantiate(ui, st->layout_doc, &idesc, &st->layout_inst);
    if (r != LNV_OK) { lnv_player_destroy(st); return r; }

    /* Bind virtualized 20,000-track LnvListModel & Canvas draw callbacks via lnv_ui_find(). */
    st->n_search = lnv_ui_find(ui, (LnvNode){0}, "playerRoot/headerBar/searchInput");
    st->n_list = lnv_ui_find(ui, (LnvNode){0}, "playerRoot/mainSplit/libraryPane/trackList");
    st->n_waveform = lnv_ui_find(ui, (LnvNode){0}, "playerRoot/mainSplit/playerPane/waveformCanvas");
    st->n_spectrum = lnv_ui_find(ui, (LnvNode){0}, "playerRoot/mainSplit/playerPane/spectrumCanvas");

    st->list_model.base.vtbl = &k_plm_vtbl_;
    st->list_model.owner = st;
    lvd.create_item = pl_create_row_item_;
    lvd.bind_item = pl_bind_row_item_;
    lvd.user = st;
    if (!lnv_node_is_null(st->n_list)) {
        r = lnv_list_view_set_delegate(ui, st->n_list, &lvd);
        if (r != LNV_OK) { lnv_player_destroy(st); return r; }
        r = lnv_list_view_set_model(ui, st->n_list, &st->list_model.base);
        if (r != LNV_OK) { lnv_player_destroy(st); return r; }
    }
    if (!lnv_node_is_null(st->n_waveform)) {
        (void)lnv_ui_canvas_set_draw(ui, st->n_waveform, waveform_draw_cb_, st);
    }
    if (!lnv_node_is_null(st->n_spectrum)) {
        (void)lnv_ui_canvas_set_draw(ui, st->n_spectrum, spectrum_draw_cb_, st);
    }

    /* Create Audio Engine + Output + Media Feeder for track 0. */
    ed.flags = opts->offline_audio ? LNV_AUDIO_ENGINE_OFFLINE : 0u;
    r = lnv_audio_engine_create(ctx, &ed, &st->audio_engine);
    if (r != LNV_OK) { lnv_player_destroy(st); return r; }
    r = open_audio_pipeline_(st, opts->start_bitperfect);
    if (r != LNV_OK) { lnv_player_destroy(st); return r; }
    r = attach_media_feeder_for_current_track_(st);
    if (r != LNV_OK) { lnv_player_destroy(st); return r; }

    return LNV_OK;
}

void lnv_player_destroy(LnvPlayerState *st)
{
    if (st == NULL) return;
    close_media_pipeline_(st);
    close_audio_output_(st);
    if (st->audio_engine != NULL) {
        lnv_audio_engine_destroy(st->audio_engine);
        st->audio_engine = NULL;
    }
    if (st->ui != NULL) {
        if (!lnv_node_is_null(st->n_list) && lnv_node_is_valid(st->ui, st->n_list)) {
            (void)lnv_list_view_set_model(st->ui, st->n_list, NULL);
        }
        lnv_ui_unregister_handler(st->ui, "onSearchChanged");
        lnv_ui_unregister_handler(st->ui, "onTrackActivate");
        lnv_ui_unregister_handler(st->ui, "onTrackSelect");
        lnv_ui_unregister_handler(st->ui, "onTracksMoved");
        lnv_ui_unregister_handler(st->ui, "onPrevTrack");
        lnv_ui_unregister_handler(st->ui, "onPlayPause");
        lnv_ui_unregister_handler(st->ui, "onNextTrack");
        lnv_ui_unregister_handler(st->ui, "onSeekCommit");
        lnv_ui_unregister_handler(st->ui, "onVolumeChange");
        lnv_ui_unregister_handler(st->ui, "onBitperfectToggle");
        lnv_ui_unregister_handler(st->ui, "onEqToggle");
        lnv_ui_unregister_handler(st->ui, "onTempoChange");
        lnv_ui_unregister_handler(st->ui, "onPitchChange");
    }
    if (st->layout_inst != NULL) {
        lnv_layout_instance_destroy(st->layout_inst);
        st->layout_inst = NULL;
    }
    if (st->layout_doc != NULL) {
        lnv_layout_doc_release(st->layout_doc);
        st->layout_doc = NULL;
    }
    if (st->store != NULL) {
        lnv_store_destroy(st->store);
        st->store = NULL;
    }
    free(st->filtered);
    free(st->tracks);
    st->filtered = NULL;
    st->tracks = NULL;
    st->track_count = 0u;
    st->filtered_count = 0u;
}

LnvResult lnv_player_set_filter(LnvPlayerState *st, const char *query, double *out_elapsed_ms)
{
    char qlow[128];
    size_t qlen = 0u, k;
    int64_t t0, t1;
    uint32_t i, out_n = 0u;
    char lbuf[48];
    LnvValue v;

    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (query == NULL) query = "";
    qlen = strlen(query);
    if (qlen >= sizeof(qlow)) qlen = sizeof(qlow) - 1u;
    memcpy(st->search_query, query, qlen);
    st->search_query[qlen] = '\0';
    for (k = 0u; k < qlen; ++k) qlow[k] = (char)tolower((unsigned char)query[k]);
    qlow[qlen] = '\0';

    t0 = lnv_time_now_ns();
    if (qlen == 0u) {
        for (i = 0u; i < st->track_count; ++i) st->filtered[i] = i;
        out_n = st->track_count;
    } else {
        for (i = 0u; i < st->track_count; ++i) {
            const LnvPlayerTrack *t = &st->tracks[i];
            if (ascii_contains_ci_(t->title, qlow, qlen) ||
                ascii_contains_ci_(t->artist, qlow, qlen) ||
                ascii_contains_ci_(t->album, qlow, qlen) ||
                ascii_contains_ci_(t->format_tag, qlow, qlen)) {
                st->filtered[out_n++] = i;
            }
        }
    }
    st->filtered_count = out_n;
    if (st->list_model.cb != NULL) {
        LnvListChange ch;
        memset(&ch, 0, sizeof(ch));
        ch.kind = LNV_LIST_CHANGE_RESET;
        st->list_model.cb(st->list_model.cb_user, &ch);
    }
    t1 = lnv_time_now_ns();

    st->last_search_ms = (double)(t1 - t0) / 1e6;
    if (out_elapsed_ms != NULL) *out_elapsed_ms = st->last_search_ms;

    (void)snprintf(lbuf, sizeof(lbuf), "Filter: %.2f ms", st->last_search_ms);
    v = pv_i32_((int32_t)st->filtered_count); (void)lnv_store_set(st->store, "lib.filtered", &v);
    v = pv_str_(lbuf);                        (void)lnv_store_set(st->store, "lib.search_ms_text", &v);
    return LNV_OK;
}

LnvResult lnv_player_select_track(LnvPlayerState *st, uint32_t track_idx)
{
    if (st == NULL || track_idx >= st->track_count) return LNV_ERR_INVALID_ARGUMENT;
    st->current_track_idx = track_idx;
    if (st->audio_output != NULL && st->audio_stream.id != 0u) {
        (void)lnv_audio_stream_seek_reset(st->audio_output, st->audio_stream, 0);
    }
    return attach_media_feeder_for_current_track_(st);
}

LnvResult lnv_player_set_bitperfect(LnvPlayerState *st, bool enabled)
{
    LnvResult r;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = open_audio_pipeline_(st, enabled);
    if (r != LNV_OK) return r;
    r = attach_media_feeder_for_current_track_(st);
    sync_dsp_to_store_(st);
    sync_chain_to_store_(st);
    return r;
}

LnvResult lnv_player_set_eq_enabled(LnvPlayerState *st, bool enabled)
{
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    st->eq_enabled = enabled;
    if (!st->bitperfect && st->dsp_eq.id != 0u && st->audio_output != NULL) {
        (void)lnv_audio_dsp_set_bypass(st->audio_output, st->dsp_eq, !enabled);
    }
    sync_dsp_to_store_(st);
    sync_chain_to_store_(st);
    return LNV_OK;
}

LnvResult lnv_player_set_stretch(LnvPlayerState *st, float tempo_pct, float pitch_semitones)
{
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (tempo_pct < 50.0f) tempo_pct = 50.0f;
    if (tempo_pct > 200.0f) tempo_pct = 200.0f;
    if (pitch_semitones < -12.0f) pitch_semitones = -12.0f;
    if (pitch_semitones > 12.0f) pitch_semitones = 12.0f;
    st->tempo_pct = tempo_pct;
    st->pitch_st = pitch_semitones;
    if (!st->bitperfect && st->has_stretch && st->dsp_stretch.id != 0u && st->audio_output != NULL) {
        LnvAudioStretchParams sp;
        sp.tempo = tempo_pct / 100.0f;
        sp.pitch_semitones = pitch_semitones;
        sp.cheaper_mode = false;
        (void)lnv_audio_dsp_set_stretch(st->audio_output, st->dsp_stretch, &sp);
    }
    sync_dsp_to_store_(st);
    sync_chain_to_store_(st);
    return LNV_OK;
}

LnvResult lnv_player_set_volume(LnvPlayerState *st, float volume_pct)
{
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (volume_pct < 0.0f) volume_pct = 0.0f;
    if (volume_pct > 100.0f) volume_pct = 100.0f;
    st->volume_pct = volume_pct;
    if (!st->bitperfect && st->audio_output != NULL && st->audio_stream.id != 0u) {
        (void)lnv_audio_stream_set_gain(st->audio_output, st->audio_stream, volume_pct / 100.0f);
    }
    sync_dsp_to_store_(st);
    return LNV_OK;
}

LnvResult lnv_player_set_playing(LnvPlayerState *st, bool playing)
{
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    st->playing = playing;
    if (st->audio_output != NULL && st->audio_stream.id != 0u) {
        if (playing) (void)lnv_audio_stream_play(st->audio_output, st->audio_stream);
        else (void)lnv_audio_stream_pause(st->audio_output, st->audio_stream);
    }
    sync_transport_to_store_(st);
    return LNV_OK;
}

LnvResult lnv_player_seek_fraction(LnvPlayerState *st, float frac)
{
    uint64_t target_frame;
    int64_t landed_ns = 0;
    if (st == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    target_frame = (uint64_t)((double)frac * st->dur_sec * 48000.0);
    if (st->media_feeder != NULL) {
        (void)lnv_media_audio_feeder_seek(st->media_feeder, target_frame, LNV_MEDIA_SEEK_EXACT, &landed_ns);
    }
    st->pos_sec = (landed_ns > 0) ? ((double)landed_ns / 1e9) : ((double)frac * st->dur_sec);
    sync_transport_to_store_(st);
    if (!lnv_node_is_null(st->n_waveform)) (void)lnv_node_invalidate_render(st->ui, st->n_waveform);
    return LNV_OK;
}

void lnv_player_tick(LnvPlayerState *st)
{
    if (st == NULL) return;
    if (st->offline_audio && st->playing) {
        (void)lnv_player_step_offline(st, 2u);
    } else {
        refresh_spectrum_and_clock_(st);
    }
}

LnvResult lnv_player_step_offline(LnvPlayerState *st, uint32_t blocks)
{
    uint32_t b;
    float out_f32[512 * 2];
    int16_t out_s16[512 * 2];
    if (st == NULL || !st->offline_audio || st->audio_output == NULL) return LNV_ERR_PRECONDITION;

    for (b = 0u; b < blocks; ++b) {
        if (st->media_feeder != NULL) {
            uint32_t pushed = 0u;
            LnvResult pr = lnv_media_audio_feeder_pump(st->media_feeder, 2048u, &pushed);
            if (pr != LNV_OK) return pr;
        }
        {
            void *dst = st->bitperfect ? (void *)out_s16 : (void *)out_f32;
            LnvResult rr = lnv_audio_output_render_offline(st->audio_output, dst, 512u);
            if (rr != LNV_OK) return rr;
        }
        /* Drain tap ring every 2 blocks (~21 ms, matching a ~60 Hz UI tick) so it never stalls on priming silence. */
        if (((b + 1u) & 1u) == 0u || b + 1u == blocks) {
            refresh_spectrum_and_clock_(st);
        }
    }
    return LNV_OK;
}
