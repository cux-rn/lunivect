/*
 * Lunivect Rhythm - original 4K vertical-scrolling rhythm game core (T4-VAL-02).
 * SPDX-License-Identifier: MIT
 *
 * Strictly implements docs/multimedia/04-game2d-and-rhythm.md §2–§5:
 *   - Song time comes exclusively from the audio content clock (LnvAudioPosition), never frame counts.
 *   - Note Y position: y = judge_line_y - (note_time - song_time(t_present) - visual_offset) * scroll_speed.
 *   - Judgment delta:  delta = (song_time(input_timestamp) - input_offset) - note_time,
 *     using OS monotonic input timestamps (LnvEvent / RFC-0018 Raw Input).
 *   - Hold notes judge head (press) and tail (release) independently with separate windows.
 *   - Latency calibration (30-tap audio & visual median) persisted per (audio_device, display) pair.
 *   - >= 3 original procedurally synthesized tracks + hit SFX (zero third-party/copyrighted assets).
 *   - Minimal chart editor (timeline tap/hold CRUD, BPM timing points, preview, .lnvchart round-trip).
 */
#ifndef LUNIVECT_APPS_RHYTHM_CORE_H
#define LUNIVECT_APPS_RHYTHM_CORE_H

#include "lunivect/animation.h"
#include "lunivect/audio.h"
#include "lunivect/core.h"
#include "lunivect/game2d.h"
#include "lunivect/render2d.h"
#include "lunivect/text.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

/* ==== Constants & hard limits ================================================================= */

#define RHYTHM_LANES            4u
#define RHYTHM_MAX_NOTES        16384u
#define RHYTHM_MAX_BPM_POINTS   256u
#define RHYTHM_MAX_CHART_BYTES  (1024u * 1024u)
#define RHYTHM_MAX_BEAT         (999.0 * 60.0) /* <= 1 hour at max 999 BPM */
#define RHYTHM_MAX_DURATION_NS  (3600LL * 1000000000LL) /* 1 hour hard cap */
#define RHYTHM_CALIB_TAPS       30u
#define RHYTHM_MAX_CALIB_ENTRIES 64u
#define RHYTHM_MAX_CALIB_BYTES  (64u * 1024u)
#define RHYTHM_SAMPLE_RATE      48000u
#define RHYTHM_CHANNELS         2u

/* Game2D action IDs for the 4 lanes */
#define RHYTHM_ACTION_LANE_0    0u
#define RHYTHM_ACTION_LANE_1    1u
#define RHYTHM_ACTION_LANE_2    2u
#define RHYTHM_ACTION_LANE_3    3u

/* USB HID scancodes (A=4..Z=29, 1=30..0=39, -=45, ==46; core/event.h) */
#define RHYTHM_SCANCODE_C       (LNV_SCANCODE_A + 2u)
#define RHYTHM_SCANCODE_D       (LNV_SCANCODE_A + 3u)
#define RHYTHM_SCANCODE_E       (LNV_SCANCODE_A + 4u)
#define RHYTHM_SCANCODE_F       (LNV_SCANCODE_A + 5u)
#define RHYTHM_SCANCODE_J       (LNV_SCANCODE_A + 9u)
#define RHYTHM_SCANCODE_K       (LNV_SCANCODE_A + 10u)
#define RHYTHM_SCANCODE_R       (LNV_SCANCODE_A + 17u)
#define RHYTHM_SCANCODE_1       30u
#define RHYTHM_SCANCODE_2       31u
#define RHYTHM_SCANCODE_3       32u
#define RHYTHM_SCANCODE_MINUS   45u
#define RHYTHM_SCANCODE_EQUALS  46u

/* ==== Chart, BPM & Notes ====================================================================== */

typedef enum RhythmNoteKind {
    RHYTHM_NOTE_TAP  = 0,
    RHYTHM_NOTE_HOLD = 1
} RhythmNoteKind;

typedef struct RhythmBpmPoint {
    double  beat;    /* >= 0.0, strictly increasing */
    double  bpm;     /* [20.0, 999.0] */
    int64_t time_ns; /* compiled content-clock time in ns */
} RhythmBpmPoint;

typedef struct RhythmNote {
    uint8_t lane;        /* 0..RHYTHM_LANES-1 */
    uint8_t kind;        /* RhythmNoteKind */
    double  beat;        /* head beat >= 0.0 */
    double  end_beat;    /* == beat for TAP, > beat for HOLD */
    int64_t time_ns;     /* compiled head content-clock time in ns */
    int64_t end_time_ns; /* compiled tail content-clock time in ns */
} RhythmNote;

typedef struct RhythmChart {
    char            title[128];
    char            artist[128];
    char            difficulty[64];
    uint32_t        audio_seed;
    int64_t         duration_ns;
    int64_t         preview_ns;
    RhythmBpmPoint *bpm_points;
    uint32_t        bpm_count;
    uint32_t        bpm_cap;
    RhythmNote     *notes;
    uint32_t        note_count;
    uint32_t        note_cap;
} RhythmChart;

/* ==== Judgment Windows & Statistics =========================================================== */

typedef enum RhythmJudgeGrade {
    RHYTHM_GRADE_NONE    = 0,
    RHYTHM_GRADE_PERFECT = 1,
    RHYTHM_GRADE_GREAT   = 2,
    RHYTHM_GRADE_GOOD    = 3,
    RHYTHM_GRADE_MISS    = 4
} RhythmJudgeGrade;

typedef struct RhythmJudgeWindows {
    /* Tap / hold-head windows (symmetric +/- around note time_ns) */
    int64_t perfect_ns;
    int64_t great_ns;
    int64_t good_ns;
    int64_t miss_ns;
    /* Independent hold-tail release windows (symmetric +/- around end_time_ns) */
    int64_t release_perfect_ns;
    int64_t release_great_ns;
    int64_t release_good_ns;
    int64_t release_miss_ns;
} RhythmJudgeWindows;

typedef struct RhythmJudgeRecord {
    uint32_t         note_index;
    uint8_t          lane;
    bool             is_release;
    RhythmJudgeGrade grade;
    int64_t          delta_ns;     /* signed: negative = early, positive = late */
    int64_t          song_time_ns; /* song time when judged */
} RhythmJudgeRecord;

typedef struct RhythmStats {
    uint32_t perfect;
    uint32_t great;
    uint32_t good;
    uint32_t miss;
    uint32_t hold_head_hits;
    uint32_t hold_tail_hits;
    uint32_t combo;
    uint32_t max_combo;
    uint64_t score;
    uint32_t total_judgments;
    uint64_t underrun_count;
    double   accuracy_pct;
    double   mean_error_ms;
    double   p99_abs_error_ms;
} RhythmStats;

/* ==== Latency Calibration (per audio_device + display pair) =================================== */

typedef struct RhythmCalibEntry {
    char     audio_device_id[128];
    char     display_id[128];
    int64_t  audio_offset_ns;
    int64_t  visual_offset_ns;
    int64_t  input_offset_ns;
    uint32_t audio_samples;
    uint32_t visual_samples;
} RhythmCalibEntry;

typedef struct RhythmCalibStore {
    RhythmCalibEntry entries[RHYTHM_MAX_CALIB_ENTRIES];
    uint32_t         count;
} RhythmCalibStore;

typedef enum RhythmCalibPhase {
    RHYTHM_CALIB_AUDIO  = 0, /* Listen to metronome ticks and tap */
    RHYTHM_CALIB_VISUAL = 1  /* Watch visual flashes and tap */
} RhythmCalibPhase;

typedef struct RhythmCalibSession {
    RhythmCalibPhase phase;
    int64_t          period_ns;      /* default 500 ms */
    int64_t          start_time_ns;
    int64_t          samples_ns[RHYTHM_CALIB_TAPS];
    uint32_t         sample_count;
    int64_t          audio_offset_ns;
    int64_t          visual_offset_ns;
    bool             audio_done;
    bool             visual_done;
} RhythmCalibSession;

/* ==== Chart Editor ============================================================================ */

typedef struct RhythmEditor {
    RhythmChart chart;
    double      cursor_beat;
    uint32_t    snap_divisor; /* 1, 2, 4, 8 */
    int32_t     selected_note;
    bool        dirty;
} RhythmEditor;

/* ==== Gameplay Session ======================================================================== */

typedef enum RhythmMode {
    RHYTHM_MODE_PLAY      = 0,
    RHYTHM_MODE_AUTOPLAY  = 1,
    RHYTHM_MODE_CALIBRATE = 2,
    RHYTHM_MODE_EDITOR    = 3
} RhythmMode;

typedef struct RhythmSessionConfig {
    bool               offline_audio;
    bool               autoplay;
    uint32_t           track_index; /* 0..rhythm_builtin_track_count()-1 */
    float              scroll_speed_px_s; /* default 680.0f px/s */
    float              judge_line_ratio;  /* default 0.84f of viewport height */
    RhythmJudgeWindows windows;
    int64_t            audio_offset_ns;
    int64_t            visual_offset_ns;
    int64_t            input_offset_ns;
} RhythmSessionConfig;

typedef struct RhythmNoteRuntime {
    uint8_t head_state; /* 0=pending, 1=judged_hit, 2=missed */
    uint8_t tail_state; /* 0=pending, 1=holding, 2=judged_hit, 3=missed */
} RhythmNoteRuntime;

typedef struct RhythmSession {
    LnvContext         *ctx; /* borrowed */
    RhythmSessionConfig cfg;
    RhythmMode          mode;
    RhythmChart         chart;
    RhythmNoteRuntime  *note_rt;
    uint32_t            note_rt_cap;

    /* Audio engine & procedural music + hit SFX */
    LnvAudioEngine     *audio_engine;
    LnvAudioOutput     *audio_out;
    LnvAudioStream      music_stream;
    LnvG2dSfxPool      *sfx_pool;
    LnvG2dSfx           sfx_tap;
    LnvG2dSfx           sfx_release;
    LnvG2dSfx           sfx_miss;
    uint64_t            synth_frame_cursor;
    uint64_t            total_song_frames;
    float               synth_buf[2048u * RHYTHM_CHANNELS];
    bool                music_eos_marked;
    uint64_t            underrun_count;

    /* Audio content clock snapshot */
    LnvAudioPosition    audio_pos;
    int64_t             song_time_ns;     /* latest song_time(t_present) */
    int64_t             last_present_ns;

    /* Game2D loop, timestamp-preserving input, particles */
    LnvG2dLoop          sim_loop;
    LnvG2dInput        *input;
    LnvG2dWorld        *g2d_world;
    LnvG2dEmitter       hit_emitters[RHYTHM_LANES];

    /* Animation timeline (RFC-0016, LNV_TIMELINE_EXTERNAL_SYNC) for judgment flash/pop */
    LnvAnimDriver      *anim_driver;
    LnvStoryboard      *judge_sb;
    LnvTimeline         judge_tl;
    int64_t             last_judge_song_ns;
    RhythmJudgeGrade    last_judge_grade;
    int64_t             last_judge_delta_ns;
    float               judge_pop_scale;
    float               judge_flash_alpha;
    float               lane_glow[RHYTHM_LANES];
    bool                lane_held[RHYTHM_LANES];

    /* Pre-allocated judgment history for zero-alloc steady state & exact P99 stats */
    RhythmJudgeRecord  *records;
    int64_t            *abs_err_scratch;
    uint32_t            record_count;
    uint32_t            record_cap;
    RhythmStats         stats;
} RhythmSession;

/* ==== Pure timing & math functions (04-game2d-and-rhythm.md §2) =============================== */

RhythmJudgeWindows rhythm_judge_windows_default(void);
RhythmSessionConfig rhythm_session_config_default(void);

/* Exact note Y position formula decoupled from refresh rate. */
float rhythm_note_y(int64_t note_time_ns, int64_t song_time_ns, int64_t visual_offset_ns,
                    float judge_line_y, float scroll_speed_px_s);

/* Exact OS-timestamp judgment delta against audio content clock. */
int64_t rhythm_judge_delta_ns(const LnvAudioPosition *audio_pos, int64_t input_timestamp_ns,
                              int64_t input_offset_ns, int64_t target_time_ns);

/* Classify signed delta_ns into a RhythmJudgeGrade. */
RhythmJudgeGrade rhythm_classify_delta(int64_t delta_ns, const RhythmJudgeWindows *w, bool is_release);

/* ==== Built-in original tracks & chart serialization ========================================== */

uint32_t rhythm_builtin_track_count(void);
LnvResult rhythm_chart_init_builtin(RhythmChart *chart, uint32_t track_index);
void rhythm_chart_destroy(RhythmChart *chart);
LnvResult rhythm_chart_copy(RhythmChart *dst, const RhythmChart *src);
LnvResult rhythm_chart_compile_times(RhythmChart *chart);
int64_t rhythm_chart_beat_to_ns(const RhythmChart *chart, double beat);
double rhythm_chart_bpm_at_ns(const RhythmChart *chart, int64_t time_ns);

LnvResult rhythm_chart_serialize(const RhythmChart *chart, char **out_text, size_t *out_len);
LnvResult rhythm_chart_parse(const char *text, size_t len, RhythmChart *out_chart);
LnvResult rhythm_chart_save_file(const RhythmChart *chart, const char *path);
LnvResult rhythm_chart_load_file(const char *path, RhythmChart *out_chart);

/* ==== Procedural audio & SFX synthesis (zero external assets) ================================= */

void rhythm_synth_track_pcm(const RhythmChart *chart, uint64_t start_frame, uint32_t frame_count,
                            float *out_interleaved_f32);
void rhythm_synth_sfx_pcm(uint32_t kind, float *out_interleaved_f32, uint32_t frame_count);

/* ==== Latency calibration & per-(audio_device, display) persistence =========================== */

void rhythm_calib_session_init(RhythmCalibSession *cs, int64_t start_time_ns);
LnvResult rhythm_calib_session_record_tap(RhythmCalibSession *cs, int64_t tap_timestamp_ns,
                                          int64_t *out_delta_ns);
bool rhythm_calib_session_finish_phase(RhythmCalibSession *cs, int64_t *out_median_ns);
void rhythm_calib_derive_entry(const RhythmCalibSession *cs, const char *audio_device_id,
                               const char *display_id, int64_t reported_output_latency_ns,
                               RhythmCalibEntry *out_entry);

void rhythm_calib_store_init(RhythmCalibStore *store);
bool rhythm_calib_store_lookup(const RhythmCalibStore *store, const char *audio_device_id,
                               const char *display_id, RhythmCalibEntry *out_entry);
LnvResult rhythm_calib_store_upsert(RhythmCalibStore *store, const RhythmCalibEntry *entry);
LnvResult rhythm_calib_store_serialize(const RhythmCalibStore *store, char **out_text, size_t *out_len);
LnvResult rhythm_calib_store_parse(const char *text, size_t len, RhythmCalibStore *out_store);
LnvResult rhythm_calib_store_save_file(const RhythmCalibStore *store, const char *path);
LnvResult rhythm_calib_store_load_file(const char *path, RhythmCalibStore *out_store);

/* ==== Minimal chart editor ==================================================================== */

LnvResult rhythm_editor_init(RhythmEditor *ed, const RhythmChart *initial_chart);
void rhythm_editor_destroy(RhythmEditor *ed);
LnvResult rhythm_editor_add_note(RhythmEditor *ed, uint8_t lane, double beat, double end_beat,
                                 uint32_t *out_index);
LnvResult rhythm_editor_move_note(RhythmEditor *ed, uint32_t index, uint8_t new_lane,
                                  double new_beat, double new_end_beat);
LnvResult rhythm_editor_delete_note(RhythmEditor *ed, uint32_t index);
LnvResult rhythm_editor_add_bpm(RhythmEditor *ed, double beat, double bpm);
LnvResult rhythm_editor_delete_bpm(RhythmEditor *ed, uint32_t bpm_index);

/* ==== Gameplay session lifecycle, stepping & Render2D drawing ================================= */

LnvResult rhythm_session_init(LnvContext *ctx, LnvRender2D *r2d_opt,
                              const RhythmSessionConfig *cfg,
                              const RhythmChart *custom_chart_opt, RhythmSession *out_session);
void rhythm_session_destroy(RhythmSession *s);
LnvResult rhythm_session_load_track(RhythmSession *s, uint32_t track_index);
LnvResult rhythm_session_load_chart(RhythmSession *s, const RhythmChart *chart);
LnvResult rhythm_session_restart(RhythmSession *s, int64_t start_beat_ns);

/* Push procedural track PCM into the audio ring buffer (non-blocking). */
LnvResult rhythm_session_feed_audio(RhythmSession *s);

/* Deterministic offline audio step (requires cfg.offline_audio == true). */
LnvResult rhythm_session_step_offline_audio(RhythmSession *s, uint32_t frames, int64_t host_time_ns);

/* Judge a single lane key press/release edge using exact OS timestamp (or explicit audio_pos). */
RhythmJudgeGrade rhythm_session_judge_edge(RhythmSession *s, uint8_t lane, bool pressed,
                                           int64_t input_timestamp_ns,
                                           const LnvAudioPosition *pos_override);

/* Advance gameplay, Autoplay, misses, Game2D particles, and Animation timeline for t_present. */
LnvResult rhythm_session_update(RhythmSession *s, int64_t now_h_ns, int64_t t_present_ns);

/* Recompute summary stats (accuracy, mean error, exact P99 abs error in ms). */
void rhythm_session_finalize_stats(RhythmSession *s);

/* Render the 4K playfield (or editor timeline view) via Render2D. */
LnvResult rhythm_session_render(const RhythmSession *s, LnvCanvas *canvas,
                                float width, float height,
                                LnvTextEngine *te_opt, LnvFontCollection *fc_opt,
                                const RhythmEditor *editor_opt);

LNV_EXTERN_C_END

#endif /* LUNIVECT_APPS_RHYTHM_CORE_H */
