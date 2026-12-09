/*
 * Lunivect Player Demo - Phase 3 validation app core (T3-VAL-01).
 * SPDX-License-Identifier: MIT
 *
 * Exercises the full Phase 3 vertical stack:
 *   - 20,000 synthetic track library + virtualized ListView + instant search (<= 50 ms)
 *   - Real Media WAV decode + LnvMediaAudioFeeder -> Audio engine/output/stream
 *   - 10-band EQ + lookahead limiter + Signalsmith Stretch (0.5x..2.0x, +-12 st) + BITPERFECT toggle
 *   - Waveform peak pyramid (LnvAudioWaveformBuilder) + live 2048-pt FFT spectrum (LnvAudioTap)
 *   - Signal chain transparency (LnvAudioChainInfo) + Layout v1 (.lnvl / .lnvlb) UI
 */
#ifndef LUNIVECT_PLAYER_DEMO_CORE_H
#define LUNIVECT_PLAYER_DEMO_CORE_H

#include "lunivect/audio.h"
#include "lunivect/layout.h"
#include "lunivect/media.h"
#include "lunivect/ui.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LNV_PLAYER_DEFAULT_TRACK_COUNT 20000u
#define LNV_PLAYER_SPECTRUM_BINS       48u

typedef struct LnvPlayerTrack {
    uint32_t id;
    char     title[64];
    char     artist[40];
    char     album[44];
    char     format_tag[16]; /* e.g. "FLAC 24/96k" */
    uint32_t sample_rate;
    uint32_t bit_depth;
    uint32_t duration_sec;
    uint32_t bpm;
    float    base_freq_hz;   /* deterministic synthesis pitch per track */
} LnvPlayerTrack;

typedef struct LnvPlayerListModel {
    LnvListModel           base;
    struct LnvPlayerState *owner;
    LnvListModelChangedFn  cb;
    void                  *cb_user;
    uint64_t               next_token;
    uint64_t               active_token;
} LnvPlayerListModel;

typedef struct LnvPlayerOptions {
    const char      *layout_path;    /* path to player.lnvl or player.lnvlb */
    bool             use_binary;     /* true -> load as .lnvlb via lnv_layout_load_binary */
    bool             offline_audio;  /* true -> LNV_AUDIO_ENGINE_OFFLINE + MANUAL feeder (CI/Golden) */
    bool             start_bitperfect;
    uint32_t         track_count;    /* 0 -> LNV_PLAYER_DEFAULT_TRACK_COUNT (20,000) */
    LnvBuiltinTheme  theme;
} LnvPlayerOptions;

typedef struct LnvPlayerState {
    LnvContext          *ctx;
    LnvUi               *ui;
    LnvStore            *store;
    LnvLayoutDoc        *layout_doc;
    LnvLayoutInstance   *layout_inst;

    /* 20,000 synthetic tracks + filtered view for virtualized ListView. */
    LnvPlayerTrack      *tracks;
    uint32_t             track_count;
    uint32_t            *filtered;
    uint32_t             filtered_count;
    char                 search_query[128];
    double               last_search_ms;
    uint32_t             current_track_idx; /* index into tracks[] */
    LnvPlayerListModel   list_model;

    /* Real Audio + Media + DSP + Visualization objects. */
    bool                 offline_audio;
    LnvAudioEngine      *audio_engine;
    LnvAudioOutput      *audio_output;
    LnvAudioStream       audio_stream;
    LnvAudioDsp          dsp_eq;
    LnvAudioDsp          dsp_lim;
    LnvAudioDsp          dsp_stretch;
    LnvAudioTap          tap_fft;
    bool                 has_stretch;

    uint8_t             *wav_bytes;
    size_t               wav_size;
    LnvMediaSource      *media_source;
    LnvMediaAudioDecoder *media_decoder;
    LnvMediaAudioFeeder *media_feeder;
    LnvAudioWaveform    *waveform;

    /* Playback & DSP state mirrored into LnvStore bindings. */
    bool                 playing;
    bool                 bitperfect;
    bool                 eq_enabled;
    float                volume_pct;     /* 0..100 */
    float                tempo_pct;      /* 50..200 (0.5x..2.0x) */
    float                pitch_st;       /* -12..+12 */
    double               pos_sec;
    double               dur_sec;
    LnvAudioChainInfo    chain_info;
    char                 chain_status[160];

    /* Cached FFT spectrum bars [0..1] normalized from dBFS for Canvas rendering. */
    float                spectrum_bars[LNV_PLAYER_SPECTRUM_BINS];
    float                raw_fft_db[1025];
    float                peak_fft_db;

    /* Cached UI node handles from lnv_ui_find(). */
    LnvNode              n_search;
    LnvNode              n_list;
    LnvNode              n_waveform;
    LnvNode              n_spectrum;
} LnvPlayerState;

LnvResult lnv_player_init(LnvContext *ctx, LnvUi *ui, const LnvPlayerOptions *opts, LnvPlayerState *out_state);
void      lnv_player_destroy(LnvPlayerState *st);

/* Filter the 20,000-track library; writes elapsed milliseconds into *out_elapsed_ms if non-NULL. */
LnvResult lnv_player_set_filter(LnvPlayerState *st, const char *query, double *out_elapsed_ms);

/* Switch active track (re-synthesizes WAV, rebuilds waveform pyramid, reloads Media feeder). */
LnvResult lnv_player_select_track(LnvPlayerState *st, uint32_t track_idx);

/* Toggle BITPERFECT vs STANDARD (reopens output honestly; reverts and reports error on failure). */
LnvResult lnv_player_set_bitperfect(LnvPlayerState *st, bool enabled);

/* Update DSP settings (ignored in BITPERFECT mode). */
LnvResult lnv_player_set_eq_enabled(LnvPlayerState *st, bool enabled);
LnvResult lnv_player_set_stretch(LnvPlayerState *st, float tempo_pct, float pitch_semitones);
LnvResult lnv_player_set_volume(LnvPlayerState *st, float volume_pct);
LnvResult lnv_player_set_playing(LnvPlayerState *st, bool playing);
LnvResult lnv_player_seek_fraction(LnvPlayerState *st, float frac_0_to_1);

/* Advance live audio polling & visualization (call once per UI frame). */
void      lnv_player_tick(LnvPlayerState *st);

/* Deterministically pump Media feeder + render N offline audio blocks (512 frames each) + update FFT/clock. */
LnvResult lnv_player_step_offline(LnvPlayerState *st, uint32_t blocks);

#ifdef __cplusplus
}
#endif

#endif /* LUNIVECT_PLAYER_DEMO_CORE_H */
