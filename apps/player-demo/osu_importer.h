/*
 * Lunivect Player Demo - Read-only osu! beatmap/storyboard/directory importer (T4-VAL-03).
 * SPDX-License-Identifier: MIT
 *
 * Strict invariants:
 *   - Strictly read-only: NEVER writes, creates, or modifies files in any scanned directory.
 *   - Hard bounds on file size (4 MiB), line count (65,536), timing points, storyboard commands,
 *     directory scan depth (2), and asset paths (strictly rejects path traversal / absolute paths).
 *   - Sanitizes all strings to valid UTF-8 so untrusted .osu/.osb inputs never pollute UI/Store.
 *   - Ships ZERO copyrighted osu! assets; fuzz-tested via tests/fuzz/fuzz_osu_parser.c.
 */
#ifndef LUNIVECT_PLAYER_OSU_IMPORTER_H
#define LUNIVECT_PLAYER_OSU_IMPORTER_H

#include "lunivect/animation.h"
#include "lunivect/core.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LNV_OSU_MAX_FILE_BYTES    (4u * 1024u * 1024u)
#define LNV_OSU_MAX_LINES         65536u
#define LNV_OSU_MAX_PATH          192u
#define LNV_OSU_MAX_SB_COMMANDS   512u
#define LNV_OSU_MAX_BREAKS        64u
#define LNV_OSU_MAX_DIR_ENTRIES   512u
#define LNV_OSU_MAX_DURATION_MS   (24LL * 3600LL * 1000LL)

/* Storyboard target property tags (application-level, passed to LnvTimelineTrackDesc::prop_id). */
#define LNV_OSU_SB_PROP_OPACITY   1u  /* F: float [0..1] */
#define LNV_OSU_SB_PROP_POS_X     2u  /* M/MX: float (osu! 640x480 playfield X) */
#define LNV_OSU_SB_PROP_POS_Y     3u  /* M/MY: float (osu! 640x480 playfield Y) */
#define LNV_OSU_SB_PROP_SCALE     4u  /* S: float */
#define LNV_OSU_SB_PROP_ROTATION  5u  /* R: float (radians) */
#define LNV_OSU_SB_PROP_COLOR     6u  /* C: LnvColor8 */

#define LNV_OSU_SB_TARGET_BG      1u

typedef struct LnvOsuSbCommand {
    uint32_t prop_id;       /* LNV_OSU_SB_PROP_* */
    uint32_t easing;        /* 0=linear, 1=ease-out, 2=ease-in */
    int64_t  start_ms;      /* clamped [0, LNV_OSU_MAX_DURATION_MS] */
    int64_t  end_ms;        /* >= start_ms, clamped [0, LNV_OSU_MAX_DURATION_MS] */
    float    start_val[4];  /* scalar in [0], or RGBA [0..255] in [0..3] */
    float    end_val[4];
} LnvOsuSbCommand;

typedef struct LnvOsuBreakPeriod {
    int64_t start_ms;
    int64_t end_ms;
} LnvOsuBreakPeriod;

typedef struct LnvOsuBeatmap {
    uint32_t          format_version;
    uint32_t          mode;                 /* 0=std, 1=taiko, 2=catch, 3=mania */
    int32_t           audio_lead_in_ms;
    int32_t           preview_time_ms;
    int64_t           beatmap_id;
    int64_t           beatmap_set_id;

    char              title[128];
    char              artist[96];
    char              creator[64];
    char              version[64];

    /* Relative asset paths (strictly sanitized against traversal; empty if absent/rejected). */
    char              audio_file[LNV_OSU_MAX_PATH];
    char              bg_image_file[LNV_OSU_MAX_PATH];
    char              bg_video_file[LNV_OSU_MAX_PATH];
    int64_t           bg_video_offset_ms;
    bool              has_bg_video;
    bool              rejected_unsafe_path; /* true if any asset path failed traversal checks */

    double            bpm;                  /* first uninherited timing point BPM (clamped 1..10000) */
    int64_t           duration_ms;          /* max observed timestamp across events/hitobjects */

    LnvOsuBreakPeriod breaks[LNV_OSU_MAX_BREAKS];
    uint32_t          break_count;

    LnvOsuSbCommand   sb_commands[LNV_OSU_MAX_SB_COMMANDS];
    uint32_t          sb_command_count;
} LnvOsuBeatmap;

typedef struct LnvOsuImportedEntry {
    char          source_dir[256];  /* parent beatmapset folder (relative or native, read-only) */
    char          osu_filename[128];
    LnvOsuBeatmap beatmap;
} LnvOsuImportedEntry;

/**
 * Validate and normalize an untrusted relative asset path from a .osu/.osb file.
 * Rejects empty paths, leading '/' or '\\', Windows drive letters ('C:'), '..' segments,
 * NUL/control bytes, invalid UTF-8, and paths exceeding `out_cap - 1`.
 * Normalizes '\\' to '/'.
 */
bool lnv_osu_sanitize_rel_path(const char *raw, char *out, size_t out_cap);

/**
 * Parse a .osu beatmap from an in-memory buffer (bounded to LNV_OSU_MAX_FILE_BYTES).
 * Never writes to disk.
 */
LnvResult lnv_osu_parse_beatmap_mem(const uint8_t *data, size_t size, LnvOsuBeatmap *out_bm);

/**
 * Parse standalone .osb storyboard commands from memory and append into `bm` (up to cap).
 * Never writes to disk.
 */
LnvResult lnv_osu_parse_osb_mem(const uint8_t *data, size_t size, LnvOsuBeatmap *bm);

/**
 * Read-only scan of an osu! Songs directory (up to 2 directory levels deep: root/<file>.osu and
 * root/<set>/<file>.osu, auto-merging any sibling .osb file). Never modifies the directory.
 */
LnvResult lnv_osu_import_dir(LnvContext *ctx, const char *songs_dir,
                             LnvOsuImportedEntry *out_entries, uint32_t max_entries,
                             uint32_t *out_count);

/**
 * Compile parsed osu! storyboard commands and section/break markers into an immutable
 * LnvStoryboard via LnvStoryboardBuilder (T4-ANIM-02). When `bm` has no storyboard commands,
 * generates a deterministic ambient intro/fade track and markers so the timeline is always usable.
 */
LnvResult lnv_osu_build_storyboard(LnvContext *ctx, const LnvOsuBeatmap *bm,
                                   LnvStoryboard **out_sb);

#ifdef __cplusplus
}
#endif

#endif /* LUNIVECT_PLAYER_OSU_IMPORTER_H */
