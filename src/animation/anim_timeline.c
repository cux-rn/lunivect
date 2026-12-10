/*
 * Lunivect Animation - LnvTimeline instance management, dual-phase track arbitration,
 * external clock sync, and zero-alloc steady-state stepping (T4-ANIM-02, RFC-0016).
 * SPDX-License-Identifier: MIT
 */
#include "anim_internal.h"

#include "lunivect/core/overflow.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define TL_ALLOWED_FLAGS                                                                           \
    (LNV_ANIM_ESSENTIAL | LNV_ANIM_AUTO_DESTROY | LNV_ANIM_START_PAUSED | LNV_ANIM_ABSOLUTE_CLOCK | \
     LNV_TIMELINE_EXTERNAL_SYNC)

/* ---- Pooled per-timeline state blocks (zero-alloc steady-state AUTO_DESTROY reuse) ---------- */

static uint32_t tl_bucket_for_(uint32_t count)
{
    uint32_t b = 0u;
    uint32_t cap = 1u;
    while (cap < count && b + 1u < ANIM_TL_BUCKETS) {
        cap <<= 1u;
        b++;
    }
    return b;
}

static size_t tl_align_up_(size_t v, size_t a)
{
    return (v + (a - 1u)) & ~(a - 1u);
}

static TimelineStateBlock_ *tl_state_acquire_(LnvAnimDriver *d, uint32_t track_count)
{
    uint32_t b, cap;
    TimelineStateBlock_ *blk;
    size_t off_tid, off_pval, off_cval, off_pg, off_pph, off_cph, off_em, off_pa, off_pe, total;
    uint8_t *base;

    if (track_count == 0u) return NULL;
    b = tl_bucket_for_(track_count);

    if (d->tl_free[b] != NULL) {
        blk = d->tl_free[b];
        d->tl_free[b] = blk->next;
        blk->next = NULL;
        return blk;
    }

    if (d->tl_all_count == d->tl_all_cap) {
        uint32_t ncap = d->tl_all_cap == 0u ? 16u : d->tl_all_cap * 2u;
        size_t obytes = (size_t)d->tl_all_cap * sizeof(TimelineStateBlock_ *);
        size_t nbytes = 0u;
        TimelineStateBlock_ **grown;
        if (ncap < d->tl_all_cap ||
            lnv_mul_overflow_size((size_t)ncap, sizeof(TimelineStateBlock_ *), &nbytes)) {
            return NULL;
        }
        grown = (TimelineStateBlock_ **)lnv_realloc(d->alloc, d->tl_all, obytes, nbytes,
                                                    ANIM_ALIGNOF(TimelineStateBlock_ *));
        if (grown == NULL) return NULL;
        d->tl_all = grown;
        d->tl_all_cap = ncap;
    }

    cap = 1u << b;
    off_tid = tl_align_up_(sizeof(TimelineStateBlock_), ANIM_ALIGNOF(uint64_t));
    off_pval = tl_align_up_(off_tid + (size_t)cap * sizeof(uint64_t), ANIM_ALIGNOF(LnvAnimValue));
    off_cval = tl_align_up_(off_pval + (size_t)cap * sizeof(LnvAnimValue), ANIM_ALIGNOF(LnvAnimValue));
    off_pg = tl_align_up_(off_cval + (size_t)cap * sizeof(LnvAnimValue), ANIM_ALIGNOF(uint32_t));
    off_pph = tl_align_up_(off_pg + (size_t)cap * sizeof(uint32_t), ANIM_ALIGNOF(LnvTimelineTrackPhase));
    off_cph = tl_align_up_(off_pph + (size_t)cap * sizeof(LnvTimelineTrackPhase),
                           ANIM_ALIGNOF(LnvTimelineTrackPhase));
    off_em = off_cph + (size_t)cap * sizeof(LnvTimelineTrackPhase);
    off_pa = off_em + (size_t)cap * sizeof(uint8_t);
    off_pe = off_pa + (size_t)cap * sizeof(uint8_t);
    total = tl_align_up_(off_pe + (size_t)cap * sizeof(uint8_t), ANIM_ALIGNOF(TimelineStateBlock_));

    base = (uint8_t *)lnv_alloc(d->alloc, total, ANIM_ALIGNOF(TimelineStateBlock_));
    if (base == NULL) return NULL;

    blk = (TimelineStateBlock_ *)base;
    blk->next = NULL;
    blk->bucket = b;
    blk->cap = cap;
    blk->total_bytes = total;
    blk->resolved_target_ids = (uint64_t *)(base + off_tid);
    blk->prev_values = (LnvAnimValue *)(base + off_pval);
    blk->cur_values = (LnvAnimValue *)(base + off_cval);
    blk->pair_groups = (uint32_t *)(base + off_pg);
    blk->prev_phases = (LnvTimelineTrackPhase *)(base + off_pph);
    blk->cur_phases = (LnvTimelineTrackPhase *)(base + off_cph);
    blk->prev_emitted = (uint8_t *)(base + off_em);
    blk->pair_active = (uint8_t *)(base + off_pa);
    blk->pair_had_exit = (uint8_t *)(base + off_pe);

    d->tl_all[d->tl_all_count++] = blk;
    return blk;
}

static void tl_state_release_(LnvAnimDriver *d, TimelineStateBlock_ *blk)
{
    if (blk == NULL) return;
    blk->next = d->tl_free[blk->bucket];
    d->tl_free[blk->bucket] = blk;
}

static bool tl_ensure_pair_ht_(LnvAnimDriver *d, uint32_t track_count)
{
    uint32_t need = (track_count < 8u) ? 16u : (track_count * 2u);
    uint32_t ncap = 16u;
    size_t obytes, nbytes = 0u;
    TimelinePairSlot_ *grown;

    while (ncap < need) {
        if (ncap > UINT32_MAX / 2u) return false;
        ncap <<= 1u;
    }
    if (ncap <= d->tl_pair_ht_cap) return true;

    obytes = (size_t)d->tl_pair_ht_cap * sizeof(TimelinePairSlot_);
    if (lnv_mul_overflow_size((size_t)ncap, sizeof(TimelinePairSlot_), &nbytes)) return false;
    grown = (TimelinePairSlot_ *)lnv_realloc(d->alloc, d->tl_pair_ht, obytes, nbytes,
                                             ANIM_ALIGNOF(TimelinePairSlot_));
    if (grown == NULL) return false;
    memset(grown, 0, nbytes);
    d->tl_pair_ht = grown;
    d->tl_pair_ht_cap = ncap;
    d->tl_pair_ht_epoch = 0u;
    return true;
}

static uint32_t tl_hash_pair_(uint64_t target_id, uint32_t prop_id)
{
    uint64_t h = target_id ^ ((uint64_t)prop_id * 0x9E3779B97F4A7C15ull);
    h ^= h >> 33u;
    h *= 0xFF51AFD7ED558CCDull;
    h ^= h >> 33u;
    return (uint32_t)h;
}

/* Pre-compute resolved (target_id, prop_id) equivalence classes in O(N) with 0 steady-state allocs. */
static uint32_t tl_build_pair_groups_(LnvAnimDriver *d, const LnvStoryboard *sb,
                                      const LnvTimelineDesc *desc, TimelineStateBlock_ *ts)
{
    uint32_t i, mask, epoch, next_grp = 0u;
    if (sb->track_count == 0u) return 0u;

    d->tl_pair_ht_epoch++;
    if (d->tl_pair_ht_epoch == 0u) {
        memset(d->tl_pair_ht, 0, (size_t)d->tl_pair_ht_cap * sizeof(TimelinePairSlot_));
        d->tl_pair_ht_epoch = 1u;
    }
    epoch = d->tl_pair_ht_epoch;
    mask = d->tl_pair_ht_cap - 1u;

    for (i = 0u; i < sb->track_count; ++i) {
        uint32_t slot_idx = sb->tracks[i].target_slot;
        uint64_t tid = (desc->target_ids != NULL && slot_idx < desc->target_id_count)
                           ? desc->target_ids[slot_idx]
                           : desc->default_target_id;
        uint32_t pid = sb->tracks[i].prop_id;
        uint32_t idx = tl_hash_pair_(tid, pid) & mask;

        ts->resolved_target_ids[i] = tid;
        ts->prev_phases[i] = LNV_TIMELINE_TRACK_INACTIVE;
        ts->prev_emitted[i] = 0u;
        memset(&ts->prev_values[i], 0, sizeof(LnvAnimValue));

        for (;;) {
            TimelinePairSlot_ *e = &d->tl_pair_ht[idx];
            if (e->epoch != epoch) {
                e->epoch = epoch;
                e->target_id = tid;
                e->prop_id = pid;
                e->group_id = next_grp;
                ts->pair_groups[i] = next_grp;
                next_grp++;
                break;
            }
            if (e->target_id == tid && e->prop_id == pid) {
                ts->pair_groups[i] = e->group_id;
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
    return next_grp;
}

/* ---- Deferred destruction ------------------------------------------------------------------- */

static void tl_release_now_(LnvAnimDriver *d, uint64_t hid)
{
    TimelineRec_ *rec = (TimelineRec_ *)lnv_handle_table_get(&d->timelines, hid);
    if (rec == NULL) return;
    if (rec->track_state != NULL) {
        tl_state_release_(d, rec->track_state);
        rec->track_state = NULL;
    }
    if (rec->sb != NULL) {
        LnvStoryboard *sb = rec->sb;
        rec->sb = NULL;
        lnv_storyboard_release(sb);
    }
    (void)lnv_handle_table_release(&d->timelines, hid);
}

static void tl_schedule_destroy_(LnvAnimDriver *d, TimelineRec_ *rec)
{
    if (rec->destroyed) return;
    rec->destroyed = true;
    rec->mutation_seq++;
    if (d->in_step_depth == 0u) {
        tl_release_now_(d, rec->handle_id);
        return;
    }
    LNV_ASSERT(d->tl_pending_count < d->tl_pending_cap);
    if (d->tl_pending_count < d->tl_pending_cap) {
        d->tl_pending_destroys[d->tl_pending_count++] = rec->handle_id;
    }
}

void lnv_timeline_driver_flush_pending_(LnvAnimDriver *d)
{
    uint32_t i;
    if (d->in_step_depth != 0u) return;
    for (i = 0u; i < d->tl_pending_count; ++i) {
        tl_release_now_(d, d->tl_pending_destroys[i]);
    }
    d->tl_pending_count = 0u;
}

void lnv_timeline_driver_destroy_all_(LnvAnimDriver *d)
{
    uint32_t cursor = 0u;
    uint64_t hid = 0u;
    void *payload = NULL;
    uint32_t i;

    while (lnv_handle_table_next(&d->timelines, &cursor, &hid, &payload)) {
        TimelineRec_ *rec = (TimelineRec_ *)payload;
        if (rec->sb != NULL) {
            lnv_storyboard_release(rec->sb);
            rec->sb = NULL;
        }
        rec->track_state = NULL;
    }
    lnv_handle_table_destroy(&d->timelines);

    for (i = 0u; i < d->tl_all_count; ++i) {
        TimelineStateBlock_ *blk = d->tl_all[i];
        lnv_free(d->alloc, blk, blk->total_bytes, ANIM_ALIGNOF(TimelineStateBlock_));
    }
    if (d->tl_all != NULL) {
        lnv_free(d->alloc, d->tl_all, (size_t)d->tl_all_cap * sizeof(TimelineStateBlock_ *),
                 ANIM_ALIGNOF(TimelineStateBlock_ *));
    }
    if (d->tl_step_handles != NULL) {
        lnv_free(d->alloc, d->tl_step_handles, (size_t)d->tl_step_cap * sizeof(uint64_t),
                 ANIM_ALIGNOF(uint64_t));
    }
    if (d->tl_pending_destroys != NULL) {
        lnv_free(d->alloc, d->tl_pending_destroys, (size_t)d->tl_pending_cap * sizeof(uint64_t),
                 ANIM_ALIGNOF(uint64_t));
    }
    if (d->tl_pair_ht != NULL) {
        lnv_free(d->alloc, d->tl_pair_ht, (size_t)d->tl_pair_ht_cap * sizeof(TimelinePairSlot_),
                 ANIM_ALIGNOF(TimelinePairSlot_));
    }
}

/* ---- Lookup helper -------------------------------------------------------------------------- */

static TimelineRec_ *tl_get_checked_(LnvAnimDriver *d, LnvTimeline tl, LnvResult *out_err)
{
    LnvResult tr;
    TimelineRec_ *rec;
    if (d == NULL) {
        *out_err = LNV_ERR_INVALID_ARGUMENT;
        return NULL;
    }
    tr = lnv_context_check_thread(d->ctx);
    if (tr != LNV_OK) {
        *out_err = tr;
        return NULL;
    }
    if (tl.id == 0u) {
        *out_err = LNV_ERR_STALE_HANDLE;
        return NULL;
    }
    rec = (TimelineRec_ *)lnv_handle_table_get(&d->timelines, tl.id);
    if (rec == NULL || rec->destroyed) {
        *out_err = LNV_ERR_STALE_HANDLE;
        return NULL;
    }
    *out_err = LNV_OK;
    return rec;
}

/* ---- 3-Phase Delivery (Tracks -> Markers -> Complete) --------------------------------------- */

static void tl_fire_state_cb_(LnvAnimDriver *d, TimelineRec_ *rec, LnvTimelineStateFn fn, LnvAnimState st)
{
    LnvTimelineStateEvent ev;
    if (fn == NULL || rec->destroyed) return;
    ev.timeline.id = rec->handle_id;
    ev.state = st;
    ev.local_time_ns = rec->root_time_ns;
    d->in_step_depth++;
    fn(&ev, rec->user);
    d->in_step_depth--;
}

/* Deliver Phase 1 (INACTIVE clears), Phase 2 (ACTIVE/FILL updates), Phase 3a (markers),
 * and Phase 3b (on_complete + AUTO_DESTROY). Immediately aborts remaining callbacks if any
 * callback mutates `rec` (cancel/finish/destroy/play/seek). */
static void tl_deliver_step_(LnvAnimDriver *d, TimelineRec_ *rec, int64_t eval_root_ns,
                             bool fire_markers, int64_t m_start, int64_t m_end, bool m_inclusive,
                             bool became_finished)
{
    const LnvStoryboard *sb = rec->sb;
    TimelineStateBlock_ *ts = rec->track_state;
    uint32_t saved_seq = rec->mutation_seq;
    uint32_t n = sb->track_count;
    uint32_t i;

    /* Evaluate all tracks into per-timeline state buffers (0 heap allocations, reentrant-safe). */
    if (n > 0u && ts != NULL) {
        LnvTimelineTrackPhase *cph = ts->cur_phases;
        LnvAnimValue *cval = ts->cur_values;
        uint8_t *p_act = ts->pair_active;
        uint8_t *p_exit = ts->pair_had_exit;

        memset(p_act, 0, rec->pair_count);
        memset(p_exit, 0, rec->pair_count);

        for (i = 0u; i < n; ++i) {
            lnv_sb_eval_track_(sb, i, eval_root_ns, &cph[i], &cval[i]);
            if (cph[i] != LNV_TIMELINE_TRACK_INACTIVE) {
                p_act[ts->pair_groups[i]] = 1u;
            } else if (ts->prev_phases[i] != LNV_TIMELINE_TRACK_INACTIVE) {
                p_exit[ts->pair_groups[i]] = 1u;
            }
        }

        /* Phase 1: Exit clears (ascending track_index), suppressed when another track drives the
         * same resolved (target_id, prop_id). */
        for (i = 0u; i < n; ++i) {
            if (ts->prev_phases[i] != LNV_TIMELINE_TRACK_INACTIVE &&
                cph[i] == LNV_TIMELINE_TRACK_INACTIVE) {
                ts->prev_phases[i] = LNV_TIMELINE_TRACK_INACTIVE;
                ts->prev_emitted[i] = 0u;
                memset(&ts->prev_values[i], 0, sizeof(LnvAnimValue));
                if (p_act[ts->pair_groups[i]] == 0u && rec->on_track_update != NULL) {
                    LnvTimelineTrackEvent ev;
                    ev.timeline.id = rec->handle_id;
                    ev.track_index = i;
                    ev.target_slot = sb->tracks[i].target_slot;
                    ev.target_id = ts->resolved_target_ids[i];
                    ev.prop_id = sb->tracks[i].prop_id;
                    ev.phase = LNV_TIMELINE_TRACK_INACTIVE;
                    memset(&ev.value, 0, sizeof(ev.value));
                    d->in_step_depth++;
                    rec->on_track_update(&ev, rec->user);
                    d->in_step_depth--;
                    if (rec->destroyed || rec->mutation_seq != saved_seq) return;
                }
            }
        }

        /* Phase 2: Active / Fill updates (ascending track_index; higher index wins on same pair). */
        for (i = 0u; i < n; ++i) {
            if (cph[i] != LNV_TIMELINE_TRACK_INACTIVE) {
                bool changed = !ts->prev_emitted[i] ||
                               ts->prev_phases[i] != cph[i] ||
                               !lnv_anim_value_equal_(&ts->prev_values[i], &cval[i]) ||
                               p_exit[ts->pair_groups[i]] != 0u;
                ts->prev_phases[i] = cph[i];
                ts->prev_values[i] = cval[i];
                ts->prev_emitted[i] = 1u;
                if (changed && rec->on_track_update != NULL) {
                    LnvTimelineTrackEvent ev;
                    ev.timeline.id = rec->handle_id;
                    ev.track_index = i;
                    ev.target_slot = sb->tracks[i].target_slot;
                    ev.target_id = ts->resolved_target_ids[i];
                    ev.prop_id = sb->tracks[i].prop_id;
                    ev.phase = cph[i];
                    ev.value = cval[i];
                    d->in_step_depth++;
                    rec->on_track_update(&ev, rec->user);
                    d->in_step_depth--;
                    if (rec->destroyed || rec->mutation_seq != saved_seq) return;
                }
            }
        }
    }

    /* Phase 3a: Markers in strict chronological order. Use driver buffer when free and stack
     * buffer only if reentered via seek(..., FIRE_PASSED_MARKERS) inside a callback. */
    if (fire_markers && rec->on_marker != NULL && sb->marker_count > 0u) {
        LnvTimeline tl_h;
        tl_h.id = rec->handle_id;
        if (!d->tl_marker_col_busy) {
            SbMarkerCollector_ *col = &d->marker_collector;
            d->tl_marker_col_busy = true;
            lnv_sb_collect_markers_(sb, tl_h, m_start, m_end, m_inclusive, col);
            for (i = 0u; i < col->count; ++i) {
                d->in_step_depth++;
                rec->on_marker(&col->events[i], rec->user);
                d->in_step_depth--;
                if (rec->destroyed || rec->mutation_seq != saved_seq) {
                    d->tl_marker_col_busy = false;
                    return;
                }
            }
            d->tl_marker_col_busy = false;
        } else {
            SbMarkerCollector_ local_col;
            lnv_sb_collect_markers_(sb, tl_h, m_start, m_end, m_inclusive, &local_col);
            for (i = 0u; i < local_col.count; ++i) {
                d->in_step_depth++;
                rec->on_marker(&local_col.events[i], rec->user);
                d->in_step_depth--;
                if (rec->destroyed || rec->mutation_seq != saved_seq) return;
            }
        }
    }

    /* Phase 3b: Completion callback & AUTO_DESTROY. */
    if (became_finished && !rec->destroyed && rec->mutation_seq == saved_seq) {
        tl_fire_state_cb_(d, rec, rec->on_complete, LNV_ANIM_STATE_FINISHED);
        if (!rec->destroyed && rec->mutation_seq == saved_seq &&
            (rec->flags & LNV_ANIM_AUTO_DESTROY) != 0u) {
            tl_schedule_destroy_(d, rec);
        }
    }
}

/* Advance a single timeline `rec` to external/clock observation `(eff_time_ns, discontinuity)`. */
static void tl_step_one_(LnvAnimDriver *d, TimelineRec_ *rec, int64_t eff_time_ns, bool discontinuity)
{
    const LnvStoryboard *sb = rec->sb;
    int64_t total_dur = sb->groups[0].total_duration_ns;
    bool reduced = d->reduced_motion && ((rec->flags & LNV_ANIM_ESSENTIAL) == 0u);
    int64_t new_root_ns;

    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
        if (rec->speed == 1.0f) {
            int64_t scaled_i64 = eff_time_ns - rec->start_time_ns;
            rec->elapsed_ns = (double)scaled_i64;
            new_root_ns = scaled_i64 - rec->delay_ns;
        } else {
            double scaled = (double)(eff_time_ns - rec->start_time_ns) * (double)rec->speed;
            rec->elapsed_ns = scaled;
            new_root_ns = (int64_t)llround(scaled - (double)rec->delay_ns);
        }
        rec->anchored = true;
        rec->has_clock_sample = true;
        rec->last_sample_time_ns = eff_time_ns;
    } else {
        if (!rec->anchored || discontinuity) {
            rec->anchored = true;
            rec->has_clock_sample = true;
            rec->last_sample_time_ns = eff_time_ns;
        } else if (eff_time_ns > rec->last_sample_time_ns) {
            rec->elapsed_ns += (double)(eff_time_ns - rec->last_sample_time_ns) * (double)rec->speed;
            rec->has_clock_sample = true;
            rec->last_sample_time_ns = eff_time_ns;
        } else {
            rec->has_clock_sample = true;
        }
        new_root_ns = (int64_t)llround(rec->elapsed_ns - (double)rec->delay_ns);
    }

    /* Reduced motion (§6.3.1) */
    if (reduced) {
        if (total_dur != LNV_TIMELINE_DURATION_INFINITE) {
            bool was_finished = (rec->state == LNV_ANIM_STATE_FINISHED);
            bool m_incl = !rec->marker_cursor_valid;
            int64_t m_start = rec->marker_cursor_valid ? rec->marker_cursor_ns : 0;
            bool do_markers = m_incl || (total_dur > m_start);

            rec->state = LNV_ANIM_STATE_FINISHED;
            rec->root_time_ns = total_dur;
            rec->elapsed_ns = (double)rec->delay_ns + (double)total_dur;
            rec->marker_cursor_valid = true;
            rec->marker_cursor_ns = total_dur;
            tl_deliver_step_(d, rec, total_dur, do_markers, m_start, total_dur, m_incl, !was_finished);
            return;
        }
        /* Infinite non-essential timeline freezes at t = 0 under reduced_motion. */
        if (!rec->reduced_frozen_emitted) {
            rec->reduced_frozen_emitted = true;
            rec->root_time_ns = 0;
            tl_deliver_step_(d, rec, 0, false, 0, 0, false, false);
        }
        return;
    }

    /* Absolute-clock discontinuity jump: equivalent to SUPPRESS_MARKERS seek (§6.2.3). */
    if (discontinuity && (rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
        if (new_root_ns < 0) {
            rec->state = LNV_ANIM_STATE_DELAYED;
            rec->root_time_ns = 0;
            rec->marker_cursor_valid = false;
            rec->marker_cursor_ns = 0;
            tl_deliver_step_(d, rec, new_root_ns, false, 0, 0, false, false);
        } else {
            bool finished = (total_dur != LNV_TIMELINE_DURATION_INFINITE && new_root_ns >= total_dur);
            bool became_finished = finished && (rec->state != LNV_ANIM_STATE_FINISHED);
            int64_t clamped_root = finished ? total_dur : new_root_ns;
            rec->state = finished ? LNV_ANIM_STATE_FINISHED : LNV_ANIM_STATE_RUNNING;
            rec->root_time_ns = clamped_root;
            rec->marker_cursor_valid = true;
            rec->marker_cursor_ns = clamped_root;
            tl_deliver_step_(d, rec, clamped_root, false, 0, 0, false, became_finished);
        }
        return;
    }

    /* Normal monotonic advance */
    if (new_root_ns < 0) {
        rec->state = LNV_ANIM_STATE_DELAYED;
        rec->root_time_ns = 0;
        tl_deliver_step_(d, rec, new_root_ns, false, 0, 0, false, false);
        return;
    }

    {
        bool finished = (total_dur != LNV_TIMELINE_DURATION_INFINITE && new_root_ns >= total_dur);
        bool became_finished = finished && (rec->state != LNV_ANIM_STATE_FINISHED);
        int64_t clamped_root = finished ? total_dur : new_root_ns;
        bool m_incl = !rec->marker_cursor_valid;
        int64_t m_start = rec->marker_cursor_valid ? rec->marker_cursor_ns : 0;
        bool do_markers = m_incl || (clamped_root > m_start);

        rec->state = finished ? LNV_ANIM_STATE_FINISHED : LNV_ANIM_STATE_RUNNING;
        rec->root_time_ns = clamped_root;
        rec->marker_cursor_valid = true;
        rec->marker_cursor_ns = clamped_root;
        tl_deliver_step_(d, rec, clamped_root, do_markers, m_start, clamped_root, m_incl, became_finished);
    }
}

/* ---- Driver hooks called by anim_driver.c --------------------------------------------------- */

void lnv_timeline_driver_step_clock_(LnvAnimDriver *driver, LnvAnimClock clock, int64_t eff_time_ns,
                                     bool discontinuity)
{
    uint32_t cursor = 0u, count = 0u, i;
    uint64_t hid = 0u;
    void *payload = NULL;

    while (lnv_handle_table_next(&driver->timelines, &cursor, &hid, &payload)) {
        TimelineRec_ *rec = (TimelineRec_ *)payload;
        if (rec->destroyed) continue;
        if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) continue;
        if (rec->clock != clock) continue;
        if (rec->state != LNV_ANIM_STATE_RUNNING && rec->state != LNV_ANIM_STATE_DELAYED) {
            if (!(discontinuity && (rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u &&
                  rec->state == LNV_ANIM_STATE_FINISHED)) {
                continue;
            }
        }
        LNV_ASSERT(count < driver->tl_step_cap);
        if (count < driver->tl_step_cap) {
            driver->tl_step_handles[count++] = hid;
        }
    }

    for (i = 0u; i < count; ++i) {
        TimelineRec_ *rec = (TimelineRec_ *)lnv_handle_table_get(&driver->timelines,
                                                                 driver->tl_step_handles[i]);
        if (rec == NULL || rec->destroyed) continue;
        if (rec->state != LNV_ANIM_STATE_RUNNING && rec->state != LNV_ANIM_STATE_DELAYED) {
            if (!(discontinuity && (rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u &&
                  rec->state == LNV_ANIM_STATE_FINISHED)) {
                continue;
            }
        }
        tl_step_one_(driver, rec, eff_time_ns, discontinuity);
    }
}

bool lnv_timeline_driver_is_active_(const LnvAnimDriver *driver, LnvAnimClock clock)
{
    uint32_t cursor = 0u;
    uint64_t hid = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&driver->timelines, &cursor, &hid, &payload)) {
        const TimelineRec_ *rec = (const TimelineRec_ *)payload;
        if (rec->destroyed) continue;
        if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) continue;
        if (rec->clock != clock) continue;
        if (rec->state != LNV_ANIM_STATE_RUNNING) continue;
        if (driver->reduced_motion && (rec->flags & LNV_ANIM_ESSENTIAL) == 0u &&
            rec->sb->groups[0].total_duration_ns == LNV_TIMELINE_DURATION_INFINITE) {
            continue;
        }
        return true;
    }
    return false;
}

int64_t lnv_timeline_driver_next_deadline_ns_(const LnvAnimDriver *driver, LnvAnimClock clock)
{
    uint32_t cursor = 0u;
    uint64_t hid = 0u;
    void *payload = NULL;
    int64_t earliest = INT64_MAX;
    const AnimClockState_ *cs = &driver->clocks[clock];

    while (lnv_handle_table_next(&driver->timelines, &cursor, &hid, &payload)) {
        const TimelineRec_ *rec = (const TimelineRec_ *)payload;
        bool reduced_inf;
        if (rec->destroyed) continue;
        if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) continue;
        if (rec->clock != clock) continue;
        reduced_inf = driver->reduced_motion && (rec->flags & LNV_ANIM_ESSENTIAL) == 0u &&
                      rec->sb->groups[0].total_duration_ns == LNV_TIMELINE_DURATION_INFINITE;
        if (reduced_inf) continue;

        if (rec->state == LNV_ANIM_STATE_RUNNING) {
            return cs->has_time ? cs->last_time_ns : 0;
        }
        if (rec->state == LNV_ANIM_STATE_DELAYED) {
            bool reduced = driver->reduced_motion && ((rec->flags & LNV_ANIM_ESSENTIAL) == 0u);
            int64_t eff_delay = reduced ? 0 : rec->delay_ns;
            double rem_local = (double)eff_delay - rec->elapsed_ns;
            int64_t deadline;
            if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
                double off = (double)eff_delay / (double)rec->speed;
                deadline = rec->start_time_ns + (int64_t)ceil(off);
            } else {
                int64_t base = rec->anchored ? rec->last_sample_time_ns
                                             : (cs->has_time ? cs->last_time_ns : 0);
                double wall_rem = rem_local > 0.0 ? (rem_local / (double)rec->speed) : 0.0;
                deadline = base + (int64_t)ceil(wall_rem);
            }
            if (deadline < earliest) earliest = deadline;
        }
    }
    return earliest;
}

/* ---- Public LnvTimeline API ----------------------------------------------------------------- */

LnvResult lnv_timeline_create(LnvAnimDriver *driver, LnvStoryboard *sb, const LnvTimelineDesc *desc,
                              LnvTimeline *out_tl)
{
    LnvResult res;
    LnvTimelineDesc cfg;
    float speed;
    uint64_t hid = 0u;
    void *payload = NULL;
    TimelineRec_ *rec;
    TimelineStateBlock_ *ts = NULL;
    uint32_t pair_count = 0u;

    if (out_tl != NULL) out_tl->id = 0u;
    if (driver == NULL || sb == NULL || out_tl == NULL) return LNV_ERR_INVALID_ARGUMENT;
    res = lnv_context_check_thread(driver->ctx);
    if (res != LNV_OK) return res;

    memset(&cfg, 0, sizeof(cfg));
    cfg.size = (uint32_t)sizeof(cfg);
    cfg.clock = LNV_ANIM_CLOCK_UI;
    cfg.speed = 1.0f;

    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvTimelineDesc, user)) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_timeline_create: desc->size too small");
        }
        if ((desc->flags & ~TL_ALLOWED_FLAGS) != 0u) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_timeline_create: unsupported or unknown flags");
        }
        if ((desc->flags & LNV_TIMELINE_EXTERNAL_SYNC) == 0u && desc->clock >= LNV_ANIM_CLOCK_COUNT) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_timeline_create: invalid clock");
        }
        if (desc->delay_ns < 0 || !isfinite(desc->speed) || desc->speed < 0.0f) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_timeline_create: invalid delay_ns or speed");
        }
        if (desc->target_id_count > LNV_TIMELINE_MAX_TARGET_BINDINGS) {
            return lnv_context_fail(driver->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_timeline_create: exceeds LNV_TIMELINE_MAX_TARGET_BINDINGS");
        }
        if (desc->target_id_count > 0u && desc->target_ids == NULL) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_timeline_create: target_ids is NULL with non-zero count");
        }
        cfg = *desc;
    }
    speed = (cfg.speed == 0.0f) ? 1.0f : cfg.speed;

    /* Pre-grow scratch & handle buffers so steady-state stepping and destroy-in-callback never allocate. */
    {
        uint32_t need = lnv_handle_table_count(&driver->timelines) + 1u;
        if (need == 0u ||
            !lnv_anim_ensure_u64_buf_(driver->alloc, &driver->tl_step_handles, &driver->tl_step_cap, need) ||
            !lnv_anim_ensure_u64_buf_(driver->alloc, &driver->tl_pending_destroys,
                                      &driver->tl_pending_cap, need)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    if (sb->track_count > 0u) {
        if (!tl_ensure_pair_ht_(driver, sb->track_count)) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
        ts = tl_state_acquire_(driver, sb->track_count);
        if (ts == NULL) return LNV_ERR_OUT_OF_MEMORY;
        pair_count = tl_build_pair_groups_(driver, sb, &cfg, ts);
    }

    res = lnv_handle_table_create(&driver->timelines, &hid, &payload);
    if (res != LNV_OK) {
        if (ts != NULL) tl_state_release_(driver, ts);
        return res;
    }

    lnv_storyboard_retain(sb);
    rec = (TimelineRec_ *)payload;
    memset(rec, 0, sizeof(*rec));
    rec->handle_id = hid;
    rec->sb = sb;
    rec->clock = ((cfg.flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) ? LNV_ANIM_CLOCK_MANUAL : cfg.clock;
    rec->flags = cfg.flags;
    rec->delay_ns = cfg.delay_ns;
    rec->start_time_ns = cfg.start_time_ns;
    rec->speed = speed;
    rec->track_state = ts;
    rec->pair_count = pair_count;
    rec->on_track_update = cfg.on_track_update;
    rec->on_marker = cfg.on_marker;
    rec->on_complete = cfg.on_complete;
    rec->on_cancel = cfg.on_cancel;
    rec->user = cfg.user;

    if ((cfg.flags & LNV_ANIM_START_PAUSED) != 0u) {
        rec->state = LNV_ANIM_STATE_IDLE;
    } else {
        rec->state = (cfg.delay_ns > 0) ? LNV_ANIM_STATE_DELAYED : LNV_ANIM_STATE_RUNNING;
        if ((cfg.flags & LNV_TIMELINE_EXTERNAL_SYNC) == 0u) {
            if ((cfg.flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
                rec->anchored = true;
                if (driver->clocks[rec->clock].has_time) {
                    int64_t ct = driver->clocks[rec->clock].last_time_ns;
                    double scaled = (double)(ct - rec->start_time_ns) * (double)rec->speed;
                    rec->has_clock_sample = true;
                    rec->last_sample_time_ns = ct;
                    rec->elapsed_ns = scaled;
                    rec->state = (scaled < (double)rec->delay_ns) ? LNV_ANIM_STATE_DELAYED
                                                                  : LNV_ANIM_STATE_RUNNING;
                }
            } else if (driver->clocks[rec->clock].has_time) {
                rec->anchored = true;
                rec->has_clock_sample = true;
                rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
            }
        }
    }

    out_tl->id = hid;
    return LNV_OK;
}

void lnv_timeline_destroy(LnvAnimDriver *driver, LnvTimeline tl)
{
    TimelineRec_ *rec;
    if (driver == NULL) return;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_timeline_destroy")) return;
    if (tl.id == 0u) return;
    rec = (TimelineRec_ *)lnv_handle_table_get(&driver->timelines, tl.id);
    if (rec == NULL) return;
    tl_schedule_destroy_(driver, rec);
}

LnvResult lnv_timeline_play(LnvAnimDriver *driver, LnvTimeline tl)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    uint32_t i;
    if (rec == NULL) return err;

    rec->elapsed_ns = 0.0;
    rec->root_time_ns = 0;
    rec->marker_cursor_valid = false;
    rec->marker_cursor_ns = 0;
    rec->reduced_frozen_emitted = false;
    rec->mutation_seq++;

    if (rec->track_state != NULL) {
        for (i = 0u; i < rec->sb->track_count; ++i) {
            rec->track_state->prev_phases[i] = LNV_TIMELINE_TRACK_INACTIVE;
            rec->track_state->prev_emitted[i] = 0u;
            memset(&rec->track_state->prev_values[i], 0, sizeof(LnvAnimValue));
        }
    }

    rec->state = (rec->delay_ns > 0) ? LNV_ANIM_STATE_DELAYED : LNV_ANIM_STATE_RUNNING;
    if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) {
        if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) == 0u && rec->ext_has_time) {
            rec->anchored = true;
            rec->last_sample_time_ns = rec->ext_last_time_ns;
        } else {
            rec->anchored = ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u);
        }
    } else if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
        rec->anchored = true;
    } else if (driver->clocks[rec->clock].has_time) {
        rec->anchored = true;
        rec->has_clock_sample = true;
        rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
    } else {
        rec->anchored = false;
    }
    return LNV_OK;
}

LnvResult lnv_timeline_pause(LnvAnimDriver *driver, LnvTimeline tl)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    if (rec == NULL) return err;
    if (rec->state == LNV_ANIM_STATE_RUNNING || rec->state == LNV_ANIM_STATE_DELAYED) {
        rec->state = LNV_ANIM_STATE_PAUSED;
    }
    return LNV_OK;
}

LnvResult lnv_timeline_resume(LnvAnimDriver *driver, LnvTimeline tl)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    if (rec == NULL) return err;
    if (rec->state == LNV_ANIM_STATE_PAUSED || rec->state == LNV_ANIM_STATE_IDLE) {
        rec->state = (rec->elapsed_ns < (double)rec->delay_ns) ? LNV_ANIM_STATE_DELAYED
                                                               : LNV_ANIM_STATE_RUNNING;
        if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) == 0u) {
            if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) {
                if (rec->ext_has_time) {
                    rec->anchored = true;
                    rec->last_sample_time_ns = rec->ext_last_time_ns;
                } else {
                    rec->anchored = false;
                }
            } else if (driver->clocks[rec->clock].has_time) {
                rec->anchored = true;
                rec->has_clock_sample = true;
                rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
            } else {
                rec->anchored = false;
            }
        }
    }
    return LNV_OK;
}

LnvResult lnv_timeline_cancel(LnvAnimDriver *driver, LnvTimeline tl)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    if (rec == NULL) return err;
    if (rec->state != LNV_ANIM_STATE_CANCELLED) {
        uint32_t saved_seq;
        rec->state = LNV_ANIM_STATE_CANCELLED;
        rec->mutation_seq++;
        saved_seq = rec->mutation_seq;
        tl_fire_state_cb_(driver, rec, rec->on_cancel, LNV_ANIM_STATE_CANCELLED);
        if (!rec->destroyed && rec->mutation_seq == saved_seq &&
            (rec->flags & LNV_ANIM_AUTO_DESTROY) != 0u) {
            tl_schedule_destroy_(driver, rec);
        }
        lnv_timeline_driver_flush_pending_(driver);
    }
    return LNV_OK;
}

LnvResult lnv_timeline_finish(LnvAnimDriver *driver, LnvTimeline tl)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    int64_t total_dur;
    bool was_finished;
    if (rec == NULL) return err;

    total_dur = rec->sb->groups[0].total_duration_ns;
    if (total_dur == LNV_TIMELINE_DURATION_INFINITE) {
        return lnv_context_fail(driver->ctx, LNV_ERR_PRECONDITION,
                                "lnv_timeline_finish: cannot finish an infinite-duration storyboard");
    }

    was_finished = (rec->state == LNV_ANIM_STATE_FINISHED);
    rec->root_time_ns = total_dur;
    rec->elapsed_ns = (double)rec->delay_ns + (double)total_dur;
    rec->marker_cursor_valid = true;
    rec->marker_cursor_ns = total_dur;
    rec->state = LNV_ANIM_STATE_FINISHED;
    rec->mutation_seq++;

    /* Suppress intermediate markers; deliver final track phases/values + on_complete once. */
    tl_deliver_step_(driver, rec, total_dur, false, 0, 0, false, !was_finished);
    lnv_timeline_driver_flush_pending_(driver);
    return LNV_OK;
}

LnvResult lnv_timeline_seek(LnvAnimDriver *driver, LnvTimeline tl, int64_t local_time_ns,
                            LnvTimelineSeekMode seek_mode)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    LnvAnimState saved_state;
    int64_t old_cursor_ns;
    bool old_cursor_valid;
    bool fire_markers = false;
    bool m_incl = false;
    int64_t m_start = 0;
    int64_t total_dur;

    if (rec == NULL) return err;
    if (local_time_ns < 0 || seek_mode > LNV_TIMELINE_SEEK_FIRE_PASSED_MARKERS) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    saved_state = rec->state;
    old_cursor_valid = rec->marker_cursor_valid;
    old_cursor_ns = rec->marker_cursor_ns;
    total_dur = rec->sb->groups[0].total_duration_ns;

    rec->root_time_ns = local_time_ns;
    rec->elapsed_ns = (double)rec->delay_ns + (double)local_time_ns;
    rec->marker_cursor_valid = true;
    rec->marker_cursor_ns = local_time_ns;
    rec->mutation_seq++;

    if (saved_state == LNV_ANIM_STATE_PAUSED || saved_state == LNV_ANIM_STATE_IDLE) {
        rec->state = saved_state;
    } else if (total_dur != LNV_TIMELINE_DURATION_INFINITE && local_time_ns >= total_dur) {
        rec->state = LNV_ANIM_STATE_FINISHED;
    } else {
        rec->state = LNV_ANIM_STATE_RUNNING;
    }

    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) == 0u) {
        if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) != 0u) {
            if (rec->ext_has_time) {
                rec->anchored = true;
                rec->last_sample_time_ns = rec->ext_last_time_ns;
            }
        } else if (driver->clocks[rec->clock].has_time) {
            rec->anchored = true;
            rec->has_clock_sample = true;
            rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
        }
    }

    if (seek_mode == LNV_TIMELINE_SEEK_FIRE_PASSED_MARKERS) {
        if (!old_cursor_valid) {
            fire_markers = true;
            m_incl = true;
            m_start = 0;
        } else if (local_time_ns > old_cursor_ns) {
            fire_markers = true;
            m_incl = false;
            m_start = old_cursor_ns;
        }
    }

    tl_deliver_step_(driver, rec, local_time_ns, fire_markers, m_start, local_time_ns, m_incl, false);
    lnv_timeline_driver_flush_pending_(driver);
    return LNV_OK;
}

LnvResult lnv_timeline_set_speed(LnvAnimDriver *driver, LnvTimeline tl, float speed)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    if (rec == NULL) return err;
    if (!isfinite(speed) || speed <= 0.0f) return LNV_ERR_INVALID_ARGUMENT;

    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u && rec->has_clock_sample) {
        int64_t t_now = rec->last_sample_time_ns;
        double old_scaled = (double)(t_now - rec->start_time_ns) * (double)rec->speed;
        int64_t new_offset = (int64_t)llround(old_scaled / (double)speed);
        rec->start_time_ns = t_now - new_offset;
    }
    rec->speed = speed;
    return LNV_OK;
}

LnvResult lnv_timeline_sync_clock(LnvAnimDriver *driver, LnvTimeline tl, int64_t time_ns,
                                  uint32_t generation)
{
    LnvResult err = LNV_OK;
    TimelineRec_ *rec = tl_get_checked_(driver, tl, &err);
    bool discontinuity = false;
    int64_t eff_time_ns = time_ns;

    if (rec == NULL) return err;
    if ((rec->flags & LNV_TIMELINE_EXTERNAL_SYNC) == 0u) {
        return lnv_context_fail(driver->ctx, LNV_ERR_PRECONDITION,
                                "lnv_timeline_sync_clock: timeline was not created with LNV_TIMELINE_EXTERNAL_SYNC");
    }
    if (driver->in_step_depth > 0u) {
        LnvResult perr = lnv_context_fail(
            driver->ctx, LNV_ERR_PRECONDITION,
            "lnv_timeline_sync_clock: reentrant call from inside callback is forbidden");
        LNV_ASSERT(driver->in_step_depth == 0u);
        return perr;
    }

    if (rec->ext_has_time) {
        if (generation != rec->ext_last_generation) {
            discontinuity = true;
        } else if (eff_time_ns < rec->ext_last_time_ns) {
            eff_time_ns = rec->ext_last_time_ns;
        }
    }
    rec->ext_has_time = true;
    rec->ext_last_time_ns = eff_time_ns;
    rec->ext_last_generation = generation;

    if (rec->state != LNV_ANIM_STATE_RUNNING && rec->state != LNV_ANIM_STATE_DELAYED) {
        if (!(discontinuity && (rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u &&
              rec->state == LNV_ANIM_STATE_FINISHED)) {
            return LNV_OK;
        }
    }

    driver->in_step_depth++;
    tl_step_one_(driver, rec, eff_time_ns, discontinuity);
    driver->in_step_depth--;
    lnv_timeline_driver_flush_pending_(driver);
    return LNV_OK;
}

LnvAnimState lnv_timeline_state(const LnvAnimDriver *driver, LnvTimeline tl)
{
    const TimelineRec_ *rec;
    if (driver == NULL) return LNV_ANIM_STATE_INVALID;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_timeline_state")) return LNV_ANIM_STATE_INVALID;
    if (tl.id == 0u) return LNV_ANIM_STATE_INVALID;
    rec = (const TimelineRec_ *)lnv_handle_table_get(&driver->timelines, tl.id);
    if (rec == NULL || rec->destroyed) return LNV_ANIM_STATE_INVALID;
    return rec->state;
}

int64_t lnv_timeline_time_ns(const LnvAnimDriver *driver, LnvTimeline tl)
{
    const TimelineRec_ *rec;
    if (driver == NULL) return 0;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_timeline_time_ns")) return 0;
    if (tl.id == 0u) return 0;
    rec = (const TimelineRec_ *)lnv_handle_table_get(&driver->timelines, tl.id);
    if (rec == NULL || rec->destroyed) return 0;
    return rec->root_time_ns;
}

uint32_t lnv_anim_driver_timeline_count(const LnvAnimDriver *driver)
{
    uint32_t live;
    if (driver == NULL) return 0u;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_driver_timeline_count")) return 0u;
    live = lnv_handle_table_count(&driver->timelines);
    return live >= driver->tl_pending_count ? (live - driver->tl_pending_count) : 0u;
}
