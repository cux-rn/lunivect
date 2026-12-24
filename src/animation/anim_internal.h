/*
 * Lunivect Animation - internal helpers and shared types (RFC-0010, RFC-0016).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_ANIM_INTERNAL_H
#define LUNIVECT_ANIM_INTERNAL_H

#include "lunivect/animation.h"

#include <math.h>

#if defined(__cplusplus)
#  define ANIM_ALIGNOF(T) alignof(T)
#else
#  define ANIM_ALIGNOF(T) _Alignof(T)
#endif

#define ANIM_KF_BUCKETS 10u /* power-of-2 capacities: 2..1024 */
#define ANIM_TL_BUCKETS 13u /* power-of-2 track capacities: 1..4096 */

/* ---- Math helpers (anim_math.c) ------------------------------------------------------------- */

bool lnv_anim_value_is_valid_(const LnvAnimValue *v);
bool lnv_anim_value_equal_(const LnvAnimValue *a, const LnvAnimValue *b);
uint32_t lnv_anim_value_channels_(LnvAnimValueType type);

void lnv_anim_value_to_channels_(const LnvAnimValue *v, LnvAnimColorSpace cs, float out_ch[6]);
LnvAnimValue lnv_anim_channels_to_value_(LnvAnimValueType type, LnvAnimColorSpace cs, const float ch[6]);

LNV_INLINE bool lnv_anim_is_reverse_iter_(LnvAnimDirection dir, uint64_t iter)
{
    switch (dir) {
    case LNV_ANIM_DIR_REVERSE:           return true;
    case LNV_ANIM_DIR_ALTERNATE:         return (iter & 1u) != 0u;
    case LNV_ANIM_DIR_ALTERNATE_REVERSE: return (iter & 1u) == 0u;
    default:                             return false;
    }
}

/* ---- Saturating time arithmetic -------------------------------------------------------------- */

/* Scheduling deadline `base + ceil(off_ns)`, saturated to INT64_MAX: for extreme (but accepted)
 * delay / speed / start_time values `off_ns` exceeds the int64 range, and converting it or adding it
 * directly would be undefined behaviour. */
LNV_INLINE int64_t lnv_anim_deadline_after_(int64_t base, double off_ns)
{
    double c;
    int64_t off;
    if (!(off_ns > 0.0)) return base; /* also NaN */
    c = ceil(off_ns);
    if (c >= 9223372036854775808.0) return INT64_MAX; /* 2^63 */
    off = (int64_t)c;
    return (base > INT64_MAX - off) ? INT64_MAX : base + off;
}

/* `a - b` saturated to the int64 range. Clock samples and `start_time_ns` are arbitrary int64 values
 * supplied by the caller, so their difference can exceed the range (signed overflow is undefined). */
LNV_INLINE int64_t lnv_anim_sub_sat_i64_(int64_t a, int64_t b)
{
    if (b < 0 && a > INT64_MAX + b) return INT64_MAX;
    if (b > 0 && a < INT64_MIN + b) return INT64_MIN;
    return a - b;
}

/* llround(v) saturated to the int64 range (NaN -> 0). Times scaled by a very large speed exceed it,
 * and llround's result is then unspecified (INT64_MIN on x86: the timeline would fall back to DELAYED). */
LNV_INLINE int64_t lnv_anim_llround_sat_(double v)
{
    if (v != v) return 0;
    if (v >= 9223372036854775808.0) return INT64_MAX; /* 2^63 */
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)llround(v);
}

/* (int64_t)v (truncation) saturated to the int64 range (NaN -> 0). */
LNV_INLINE int64_t lnv_anim_trunc_i64_sat_(double v)
{
    if (v != v) return 0;
    if (v >= 9223372036854775808.0) return INT64_MAX;
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (int64_t)v;
}

/* (uint64_t)v for an iteration count `v` (floor result), saturated; NaN or negative -> 0. */
LNV_INLINE uint64_t lnv_anim_iter_u64_sat_(double v)
{
    if (!(v > 0.0)) return 0u;
    if (v >= 18446744073709551616.0) return UINT64_MAX; /* 2^64 */
    return (uint64_t)v;
}

/* ---- Compiled Storyboard asset (anim_storyboard.c) ------------------------------------------ */

typedef struct SbGroup_ {
    uint32_t parent_group; /* UINT32_MAX for root */
    uint32_t depth;        /* 0 for root .. LNV_TIMELINE_MAX_DEPTH */
    LnvTimelineGroupKind kind;
    int64_t offset_ns;
    int64_t start_ns;
    int64_t min_duration_ns;
    int64_t iter_duration_ns;        /* D_iter or LNV_TIMELINE_DURATION_INFINITE */
    int64_t parent_iter_duration_ns; /* D_parent or LNV_TIMELINE_DURATION_INFINITE */
    int64_t total_duration_ns;       /* T or LNV_TIMELINE_DURATION_INFINITE */
    uint32_t repeat_count;
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;
    uint32_t first_child_group;
    uint32_t child_group_count;
    uint32_t first_marker;
    uint32_t marker_count;
    uint64_t subtree_markers_per_iter;
} SbGroup_;

typedef struct SbTrack_ {
    uint32_t parent_group;
    uint32_t target_slot;
    uint32_t prop_id;
    LnvAnimValue from;
    LnvAnimValue to;
    uint32_t kf_offset;
    uint32_t kf_count;
    LnvAnimColorSpace color_space;
    int64_t offset_ns;
    int64_t start_ns;
    int64_t duration_ns;             /* D_iter (finite >= 0) */
    int64_t parent_iter_duration_ns; /* D_parent */
    int64_t total_duration_ns;       /* T or LNV_TIMELINE_DURATION_INFINITE */
    LnvEasing easing;
    uint32_t repeat_count;
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;
} SbTrack_;

typedef struct SbMarker_ {
    uint32_t marker_index;
    uint32_t parent_group;
    int64_t time_ns;
    uint32_t marker_id;
    uint32_t name_offset;
    uint64_t payload;
} SbMarker_;

struct LnvStoryboard {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvAtomicU32 refcount;

    SbGroup_ *groups;
    SbTrack_ *tracks;
    SbMarker_ *markers;
    uint32_t *group_children;
    uint32_t *group_markers;
    LnvKeyframe *keyframes;
    char *strings;

    uint32_t group_count;
    uint32_t track_count;
    uint32_t marker_count;
    uint32_t group_children_count;
    uint32_t group_markers_count;
    uint32_t total_keyframes;
    size_t strings_bytes;
};

/* Marker collector buffer (zero heap allocations; lives in LnvAnimDriver). */
typedef struct SbMarkerCollector_ {
    LnvTimelineMarkerEvent events[LNV_TIMELINE_MAX_MARKERS_PER_STEP];
    uint32_t count;
    uint64_t dropped_total;
    bool any_coalesced;
    bool any_truncated;
} SbMarkerCollector_;

/* Evaluate track `track_index` at root-local time `root_time_ns` (allows negative root_time_ns
 * for instance-level delay_ns / FILL_BACKWARDS evaluation). */
void lnv_sb_eval_track_(const LnvStoryboard *sb, uint32_t track_index, int64_t root_time_ns,
                        LnvTimelineTrackPhase *out_phase, LnvAnimValue *out_value);

/* Collect markers in [r_start, r_end] (if inclusive_start) or (r_start, r_end] (otherwise),
 * applying cycle coalescing and newest-256 truncation, then sorting ascending by
 * (occurrence_time_ns, marker_index, iteration). */
void lnv_sb_collect_markers_(const LnvStoryboard *sb, LnvTimeline tl_handle, int64_t r_start,
                             int64_t r_end, bool inclusive_start, SbMarkerCollector_ *out);

/* ---- Shared driver & timeline structures (anim_driver.c / anim_timeline.c) ------------------ */

typedef struct AnimKfBlock_ {
    struct AnimKfBlock_ *next;
    uint32_t bucket;
    LnvKeyframe kfs[1];
} AnimKfBlock_;

typedef struct AnimClockState_ {
    bool has_time;
    int64_t last_time_ns;
    uint32_t last_generation;
} AnimClockState_;

/* Pooled per-timeline state block (single allocation per bucket, recycled on destroy for 0-alloc
 * steady-state AUTO_DESTROY handle reuse). */
typedef struct TimelineStateBlock_ {
    struct TimelineStateBlock_ *next;
    uint32_t bucket;
    uint32_t cap;
    size_t total_bytes;
    uint64_t *resolved_target_ids;
    LnvAnimValue *prev_values;
    LnvAnimValue *cur_values;
    uint32_t *pair_groups;
    LnvTimelineTrackPhase *prev_phases;
    LnvTimelineTrackPhase *cur_phases;
    uint8_t *prev_emitted;
    uint8_t *pair_active;
    uint8_t *pair_had_exit;
} TimelineStateBlock_;

/* Reusable open-addressing hash slot for O(N) (target_id, prop_id) pair grouping at create time. */
typedef struct TimelinePairSlot_ {
    uint64_t target_id;
    uint32_t prop_id;
    uint32_t group_id;
    uint32_t epoch;
} TimelinePairSlot_;

typedef struct TimelineRec_ {
    uint64_t handle_id;
    LnvStoryboard *sb;
    LnvAnimClock clock;
    uint32_t flags;
    LnvAnimState state;

    int64_t delay_ns;
    int64_t start_time_ns;
    float speed;

    /* Clock tracking */
    bool anchored;
    bool has_clock_sample;
    int64_t last_sample_time_ns;
    bool ext_has_time;
    int64_t ext_last_time_ns;
    uint32_t ext_last_generation;

    double elapsed_ns; /* scaled elapsed time since delay start (root_t = elapsed_ns - delay_ns) */
    int64_t root_time_ns;
    bool marker_cursor_valid;
    int64_t marker_cursor_ns;

    bool reduced_frozen_emitted;
    bool destroyed;
    uint32_t mutation_seq; /* incremented on cancel/finish/destroy/play/seek to abort stale callbacks */

    TimelineStateBlock_ *track_state;
    uint32_t pair_count;

    LnvTimelineTrackFn on_track_update;
    LnvTimelineMarkerFn on_marker;
    LnvTimelineStateFn on_complete;
    LnvTimelineStateFn on_cancel;
    void *user;
} TimelineRec_;

struct LnvAnimDriver {
    LnvContext *ctx;
    const LnvAllocator *alloc;
    LnvHandleTable anims;
    LnvHandleTable timelines;
    AnimClockState_ clocks[LNV_ANIM_CLOCK_COUNT];
    bool reduced_motion;
    uint32_t in_step_depth;
    LnvAnimCallbackFn on_destroy; /* anim_peek.h */
    void *on_destroy_user;
    LnvAnimCallbackFn on_play;
    uint64_t finishing;          /* the animation whose lnv_anim_finish runs its callbacks, 0: none */

    /* Reusable scratch buffers for LnvAnim stepping & deferred destroys. */
    uint64_t *step_handles;
    uint32_t step_cap;
    uint64_t *pending_destroys;
    uint32_t pending_count;
    uint32_t pending_cap;

    /* Reusable keyframe block pool for LnvAnim. */
    AnimKfBlock_ *kf_free[ANIM_KF_BUCKETS];
    AnimKfBlock_ **kf_all;
    uint32_t kf_all_count;
    uint32_t kf_all_cap;

    /* Reusable scratch buffers & state pool for LnvTimeline (0-alloc steady state). */
    uint64_t *tl_step_handles;
    uint32_t tl_step_cap;
    uint64_t *tl_pending_destroys;
    uint32_t tl_pending_count;
    uint32_t tl_pending_cap;

    TimelineStateBlock_ *tl_free[ANIM_TL_BUCKETS];
    TimelineStateBlock_ **tl_all;
    uint32_t tl_all_count;
    uint32_t tl_all_cap;

    /* Reusable hash table for (target_id, prop_id) arbitration grouping on lnv_timeline_create. */
    TimelinePairSlot_ *tl_pair_ht;
    uint32_t tl_pair_ht_cap;
    uint32_t tl_pair_ht_epoch;

    /* Fixed 256-slot marker collector (zero heap allocations; reentrant calls use stack). */
    bool tl_marker_col_busy;
    SbMarkerCollector_ marker_collector;
};

/* Shared helpers in anim_driver.c */
bool lnv_anim_ensure_u64_buf_(const LnvAllocator *alloc, uint64_t **buf, uint32_t *cap, uint32_t need);
bool lnv_anim_check_owner_thread_(const LnvAnimDriver *driver, const char *fn);
void lnv_anim_driver_flush_pending_(LnvAnimDriver *driver);

/* Timeline driver hooks in anim_timeline.c */
void lnv_timeline_driver_step_clock_(LnvAnimDriver *driver, LnvAnimClock clock, int64_t eff_time_ns,
                                     bool discontinuity);
bool lnv_timeline_driver_is_active_(const LnvAnimDriver *driver, LnvAnimClock clock);
int64_t lnv_timeline_driver_next_deadline_ns_(const LnvAnimDriver *driver, LnvAnimClock clock);
void lnv_timeline_driver_flush_pending_(LnvAnimDriver *driver);
void lnv_timeline_driver_destroy_all_(LnvAnimDriver *driver);

#endif /* LUNIVECT_ANIM_INTERNAL_H */
