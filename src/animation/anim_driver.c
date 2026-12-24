/*
 * Lunivect Animation - multi-clock property animation driver (T2-ANIM-01, RFC-0010).
 * SPDX-License-Identifier: MIT
 *
 * Strictly zero heap allocations during steady-state stepping and AUTO_DESTROY slot recycling.
 * Does NOT call lnv_time_now_ns() anywhere; callers feed explicit timestamps per clock slot.
 */
#include "anim_internal.h"
#include "anim_peek.h"

#include "lunivect/core/overflow.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

#define ANIM_ALL_FLAGS                                                                             \
    (LNV_ANIM_ESSENTIAL | LNV_ANIM_AUTO_DESTROY | LNV_ANIM_START_PAUSED | LNV_ANIM_SPRING |        \
     LNV_ANIM_ABSOLUTE_CLOCK)

typedef struct AnimRec_ {
    uint64_t handle_id;
    LnvAnimClock clock;
    uint32_t flags;
    LnvAnimState state;
    LnvAnimValueType value_type;
    LnvAnimColorSpace color_space;

    /* Value source */
    LnvAnimValue from;
    LnvAnimValue to;
    LnvEasing easing;
    AnimKfBlock_ *kf_block;
    uint32_t kf_count;

    /* Timing */
    int64_t delay_ns;
    int64_t duration_ns;
    int64_t start_time_ns; /* used when LNV_ANIM_ABSOLUTE_CLOCK */
    uint32_t repeat_count;
    LnvAnimDirection direction;
    LnvAnimFillMode fill_mode;
    float speed;

    /* Analytical spring state (premultiplied color space for COLOR) */
    LnvSpringParams spring;
    float spring_from[6];
    float spring_to[6];
    float spring_vel[6];
    float cur_vel[6];

    /* Runtime clock tracking */
    bool anchored;
    int64_t last_sample_time_ns;
    double local_ns; /* scaled local elapsed time since play/delay start */
    float progress;
    LnvAnimValue current_value;
    bool has_emitted;
    bool destroyed; /* marked for deferred release when destroyed inside callback */
    uint32_t mutation_seq; /* bumped by play/cancel/finish/seek/retarget/destroy to abort stale callbacks */

    /* Callbacks */
    uint64_t target_id;
    uint32_t prop_id;
    LnvAnimCallbackFn on_update;
    LnvAnimCallbackFn on_complete;
    LnvAnimCallbackFn on_cancel;
    void *user;
} AnimRec_;

/* ---- Keyframe block pool (steady-state zero-alloc reuse) ------------------------------------- */

static uint32_t anim_kf_bucket_for(uint32_t count)
{
    uint32_t b = 0u;
    uint32_t cap = 2u;
    while (cap < count && b + 1u < ANIM_KF_BUCKETS) {
        cap <<= 1u;
        b++;
    }
    return b;
}

static size_t anim_kf_block_bytes(uint32_t bucket)
{
    uint32_t cap = 2u << bucket;
    return offsetof(AnimKfBlock_, kfs) + (size_t)cap * sizeof(LnvKeyframe);
}

static AnimKfBlock_ *anim_kf_acquire(LnvAnimDriver *d, uint32_t count)
{
    uint32_t b = anim_kf_bucket_for(count);
    AnimKfBlock_ *blk;
    size_t bytes;

    if (d->kf_free[b] != NULL) {
        blk = d->kf_free[b];
        d->kf_free[b] = blk->next;
        blk->next = NULL;
        return blk;
    }

    if (d->kf_all_count == d->kf_all_cap) {
        uint32_t ncap = d->kf_all_cap == 0u ? 16u : d->kf_all_cap * 2u;
        size_t obytes = (size_t)d->kf_all_cap * sizeof(AnimKfBlock_ *);
        size_t nbytes = 0u;
        AnimKfBlock_ **grown;
        if (ncap < d->kf_all_cap || lnv_mul_overflow_size((size_t)ncap, sizeof(AnimKfBlock_ *), &nbytes)) {
            return NULL;
        }
        grown = (AnimKfBlock_ **)lnv_realloc(d->alloc, d->kf_all, obytes, nbytes, ANIM_ALIGNOF(AnimKfBlock_ *));
        if (grown == NULL) return NULL;
        d->kf_all = grown;
        d->kf_all_cap = ncap;
    }

    bytes = anim_kf_block_bytes(b);
    blk = (AnimKfBlock_ *)lnv_alloc(d->alloc, bytes, ANIM_ALIGNOF(AnimKfBlock_));
    if (blk == NULL) return NULL;
    blk->next = NULL;
    blk->bucket = b;
    d->kf_all[d->kf_all_count++] = blk;
    return blk;
}

static void anim_kf_release(LnvAnimDriver *d, AnimKfBlock_ *blk)
{
    if (blk == NULL) return;
    blk->next = d->kf_free[blk->bucket];
    d->kf_free[blk->bucket] = blk;
}

/* ---- Reusable handle buffers ----------------------------------------------------------------- */

bool lnv_anim_ensure_u64_buf_(const LnvAllocator *alloc, uint64_t **buf, uint32_t *cap, uint32_t need)
{
    uint32_t ncap;
    size_t obytes, nbytes = 0u;
    uint64_t *grown;
    if (need <= *cap) return true;
    ncap = *cap == 0u ? 64u : *cap;
    while (ncap < need) {
        if (ncap > UINT32_MAX / 2u) return false;
        ncap *= 2u;
    }
    obytes = (size_t)(*cap) * sizeof(uint64_t);
    if (lnv_mul_overflow_size((size_t)ncap, sizeof(uint64_t), &nbytes)) return false;
    grown = (uint64_t *)lnv_realloc(alloc, *buf, obytes, nbytes, ANIM_ALIGNOF(uint64_t));
    if (grown == NULL) return false;
    *buf = grown;
    *cap = ncap;
    return true;
}

/* ---- Deferred destruction -------------------------------------------------------------------- */

static void anim_release_now(LnvAnimDriver *d, uint64_t hid)
{
    AnimRec_ *rec = (AnimRec_ *)lnv_handle_table_get(&d->anims, hid);
    if (rec == NULL) return;
    if (rec->kf_block != NULL) {
        anim_kf_release(d, rec->kf_block);
        rec->kf_block = NULL;
        rec->kf_count = 0u;
    }
    (void)lnv_handle_table_release(&d->anims, hid);
}

bool lnv_anim_check_owner_thread_(const LnvAnimDriver *driver, const char *fn)
{
    LnvResult tr = lnv_context_check_thread(driver->ctx);
    if (tr != LNV_OK) {
        LNV_LOG_ERRORF(driver->ctx, "animation",
                       "%s: called from non-owner thread (LNV_ERR_WRONG_THREAD)", fn);
        LNV_ASSERT(tr == LNV_OK);
        return false;
    }
    return true;
}

static void anim_schedule_destroy(LnvAnimDriver *d, AnimRec_ *rec)
{
    if (rec->destroyed) return;
    rec->destroyed = true;
    rec->mutation_seq++;
    if (d->in_step_depth == 0u) {
        anim_release_now(d, rec->handle_id);
        return;
    }
    /* lnv_anim_create pre-grows pending_destroys to >= live handle count so callback destroy never allocates. */
    LNV_ASSERT(d->pending_count < d->pending_cap);
    if (d->pending_count < d->pending_cap) {
        d->pending_destroys[d->pending_count++] = rec->handle_id;
    }
}

/* Release the LnvAnim and LnvTimeline destroys deferred while callbacks ran (no-op inside a step). */
void lnv_anim_driver_flush_pending_(LnvAnimDriver *d)
{
    uint32_t i;
    if (d->in_step_depth != 0u) return;
    for (i = 0u; i < d->pending_count; ++i) {
        anim_release_now(d, d->pending_destroys[i]);
    }
    d->pending_count = 0u;
    lnv_timeline_driver_flush_pending_(d);
}

/* ---- Sampling helpers ------------------------------------------------------------------------ */

static bool anim_is_reverse_iter(LnvAnimDirection dir, uint64_t iter)
{
    switch (dir) {
    case LNV_ANIM_DIR_REVERSE:           return true;
    case LNV_ANIM_DIR_ALTERNATE:         return (iter & 1u) != 0u;
    case LNV_ANIM_DIR_ALTERNATE_REVERSE: return (iter & 1u) == 0u;
    default:                             return false;
    }
}

static LnvAnimValue anim_eval_timed_at_norm(const AnimRec_ *rec, float norm_t)
{
    if (rec->kf_block != NULL) {
        LnvAnimTrack tr;
        LnvAnimValue out = rec->from;
        tr.keyframes = rec->kf_block->kfs;
        tr.keyframe_count = rec->kf_count;
        tr.color_space = rec->color_space;
        (void)lnv_anim_track_sample(&tr, norm_t, &out);
        return out;
    }
    {
        float eased = lnv_ease_eval(&rec->easing, norm_t);
        return lnv_anim_value_lerp(&rec->from, &rec->to, eased, rec->color_space);
    }
}

static LnvAnimValue anim_final_value(const AnimRec_ *rec)
{
    if ((rec->flags & LNV_ANIM_SPRING) != 0u) {
        return rec->to;
    }
    if (rec->repeat_count == LNV_ANIM_REPEAT_INFINITE) {
        return anim_eval_timed_at_norm(rec, anim_is_reverse_iter(rec->direction, 0u) ? 0.0f : 1.0f);
    }
    {
        bool rev = anim_is_reverse_iter(rec->direction, (uint64_t)rec->repeat_count);
        return anim_eval_timed_at_norm(rec, rev ? 0.0f : 1.0f);
    }
}

static LnvAnimValue anim_initial_value(const AnimRec_ *rec)
{
    if ((rec->flags & LNV_ANIM_SPRING) != 0u) {
        return rec->from;
    }
    {
        bool rev = anim_is_reverse_iter(rec->direction, 0u);
        return anim_eval_timed_at_norm(rec, rev ? 1.0f : 0.0f);
    }
}

static LnvAnimCallbackInfo anim_info(const AnimRec_ *rec, LnvAnimState st)
{
    LnvAnimCallbackInfo info;
    info.anim.id = rec->handle_id;
    info.target_id = rec->target_id;
    info.prop_id = rec->prop_id;
    info.state = st;
    info.value = rec->current_value;
    return info;
}

static void anim_fire_cb(LnvAnimDriver *d, AnimRec_ *rec, LnvAnimCallbackFn fn, LnvAnimState st)
{
    LnvAnimCallbackInfo info;
    if (fn == NULL || rec->destroyed) return;
    info = anim_info(rec, st);
    d->in_step_depth++;
    fn(&info, rec->user);
    d->in_step_depth--;
}

/* Evaluate `rec` at its current `rec->local_ns` and update `state`, `progress`, `current_value`,
 * and `cur_vel`. Returns whether `on_update` and/or `on_complete` should be invoked. */
static void anim_evaluate_rec(const LnvAnimDriver *d, AnimRec_ *rec, bool *out_update, bool *out_complete)
{
    bool reduced = d->reduced_motion && ((rec->flags & LNV_ANIM_ESSENTIAL) == 0u);
    int64_t eff_delay = reduced ? 0 : rec->delay_ns;
    int64_t eff_dur = reduced ? 0 : rec->duration_ns;
    LnvAnimValue prev_val = rec->current_value;
    LnvAnimState prev_state = rec->state;
    *out_update = false;
    *out_complete = false;

    if (rec->local_ns < (double)eff_delay) {
        rec->state = LNV_ANIM_STATE_DELAYED;
        rec->progress = 0.0f;
        if (rec->fill_mode == LNV_ANIM_FILL_BACKWARDS || rec->fill_mode == LNV_ANIM_FILL_BOTH) {
            rec->current_value = anim_initial_value(rec);
            if (!rec->has_emitted || !lnv_anim_value_equal_(&prev_val, &rec->current_value)) {
                rec->has_emitted = true;
                *out_update = true;
            }
        }
        return;
    }

    if ((rec->flags & LNV_ANIM_SPRING) != 0u) {
        double active_sec = (rec->local_ns - (double)eff_delay) * 1e-9;
        uint32_t nch = lnv_anim_value_channels_(rec->value_type);
        float ch_val[6] = {0};
        bool all_settled = true;
        uint32_t k;

        if (reduced) {
            rec->current_value = rec->to;
            memset(rec->cur_vel, 0, sizeof(rec->cur_vel));
            rec->progress = 1.0f;
            rec->state = LNV_ANIM_STATE_FINISHED;
            if (!rec->has_emitted || !lnv_anim_value_equal_(&prev_val, &rec->current_value)) {
                rec->has_emitted = true;
                *out_update = true;
            }
            if (prev_state != LNV_ANIM_STATE_FINISHED) *out_complete = true;
            return;
        }

        for (k = 0u; k < nch; ++k) {
            LnvSpringSample s;
            lnv_spring_eval(&rec->spring, rec->spring_from[k], rec->spring_to[k], rec->spring_vel[k],
                            active_sec, &s);
            ch_val[k] = s.value;
            rec->cur_vel[k] = s.velocity;
            if (!s.settled) all_settled = false;
        }
        rec->current_value = all_settled
                                 ? rec->to
                                 : lnv_anim_channels_to_value_(rec->value_type, rec->color_space, ch_val);
        if (all_settled) {
            rec->progress = 1.0f;
            rec->state = LNV_ANIM_STATE_FINISHED;
        } else {
            double total_dist = 0.0, rem_dist = 0.0;
            for (k = 0u; k < nch; ++k) {
                double d0 = (double)rec->spring_to[k] - (double)rec->spring_from[k];
                double dr = (double)rec->spring_to[k] - (double)ch_val[k];
                total_dist += d0 * d0;
                rem_dist += dr * dr;
            }
            if (total_dist > 1e-12) {
                double ratio = 1.0 - sqrt(rem_dist / total_dist);
                rec->progress = ratio < 0.0 ? 0.0f : (ratio > 1.0 ? 1.0f : (float)ratio);
            } else {
                rec->progress = 0.0f;
            }
            rec->state = LNV_ANIM_STATE_RUNNING;
        }
        if (!rec->has_emitted || !lnv_anim_value_equal_(&prev_val, &rec->current_value)) {
            rec->has_emitted = true;
            *out_update = true;
        }
        if (all_settled && prev_state != LNV_ANIM_STATE_FINISHED) {
            *out_complete = true;
        }
        return;
    }

    /* Timed from->to or keyframe track animation. */
    {
        double active_ns = rec->local_ns - (double)eff_delay;
        bool finished = false;
        float eval_t = 0.0f;

        if (eff_dur <= 0) {
            finished = true;
            rec->progress = 1.0f;
            rec->current_value = anim_final_value(rec);
        } else {
            double dur = (double)eff_dur;
            double total_iters = (rec->repeat_count == LNV_ANIM_REPEAT_INFINITE)
                                     ? 0.0
                                     : ((double)rec->repeat_count + 1.0);
            if (rec->repeat_count != LNV_ANIM_REPEAT_INFINITE && active_ns >= dur * total_iters) {
                finished = true;
                rec->progress = 1.0f;
                rec->current_value = anim_final_value(rec);
            } else {
                uint64_t iter = lnv_anim_iter_u64_sat_(floor(active_ns / dur));
                double frac = (active_ns - (double)iter * dur) / dur;
                if (frac < 0.0) frac = 0.0;
                if (frac > 1.0) frac = 1.0;
                rec->progress = (float)frac;
                eval_t = anim_is_reverse_iter(rec->direction, iter) ? (float)(1.0 - frac) : (float)frac;
                rec->current_value = anim_eval_timed_at_norm(rec, eval_t);
            }
        }

        rec->state = finished ? LNV_ANIM_STATE_FINISHED : LNV_ANIM_STATE_RUNNING;
        if (!rec->has_emitted || !lnv_anim_value_equal_(&prev_val, &rec->current_value)) {
            rec->has_emitted = true;
            *out_update = true;
        }
        if (finished && prev_state != LNV_ANIM_STATE_FINISHED) {
            *out_complete = true;
        }
    }
}

/* ---- Driver lifecycle ------------------------------------------------------------------------ */

LnvResult lnv_anim_driver_create(LnvContext *ctx, const LnvAnimDriverDesc *desc, LnvAnimDriver **out_driver)
{
    LnvAnimDriverDesc cfg;
    const LnvAllocator *alloc;
    LnvAnimDriver *d;
    LnvResult res;

    if (out_driver != NULL) *out_driver = NULL;
    if (ctx == NULL || out_driver == NULL) return LNV_ERR_INVALID_ARGUMENT;
    res = lnv_context_check_thread(ctx);
    if (res != LNV_OK) return res;

    memset(&cfg, 0, sizeof(cfg));
    cfg.size = (uint32_t)sizeof(cfg);
    cfg.initial_capacity = 64u;
    if (desc != NULL) {
        if (!LNV_DESC_HAS(desc, LnvAnimDriverDesc, flags)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_anim_driver_create: desc->size too small");
        }
        if (desc->flags != 0u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_anim_driver_create: reserved flags must be 0");
        }
        if (desc->initial_capacity != 0u) cfg.initial_capacity = desc->initial_capacity;
    }

    alloc = lnv_context_allocator(ctx);
    d = (LnvAnimDriver *)lnv_alloc(alloc, sizeof(LnvAnimDriver), ANIM_ALIGNOF(LnvAnimDriver));
    if (d == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(d, 0, sizeof(*d));
    d->ctx = ctx;
    d->alloc = alloc;

    res = lnv_handle_table_init(&d->anims, alloc, sizeof(AnimRec_), ANIM_ALIGNOF(AnimRec_),
                                LNV_HANDLE_TAG_ANIM, 0u);
    if (res != LNV_OK) {
        lnv_free(alloc, d, sizeof(LnvAnimDriver), ANIM_ALIGNOF(LnvAnimDriver));
        return res;
    }
    res = lnv_handle_table_init(&d->timelines, alloc, sizeof(TimelineRec_), ANIM_ALIGNOF(TimelineRec_),
                                LNV_HANDLE_TAG_TIMELINE, 0u);
    if (res != LNV_OK) {
        lnv_handle_table_destroy(&d->anims);
        lnv_free(alloc, d, sizeof(LnvAnimDriver), ANIM_ALIGNOF(LnvAnimDriver));
        return res;
    }
    if (!lnv_anim_ensure_u64_buf_(alloc, &d->step_handles, &d->step_cap, cfg.initial_capacity) ||
        !lnv_anim_ensure_u64_buf_(alloc, &d->pending_destroys, &d->pending_cap, cfg.initial_capacity) ||
        !lnv_anim_ensure_u64_buf_(alloc, &d->tl_step_handles, &d->tl_step_cap, cfg.initial_capacity) ||
        !lnv_anim_ensure_u64_buf_(alloc, &d->tl_pending_destroys, &d->tl_pending_cap, cfg.initial_capacity)) {
        lnv_free(alloc, d->step_handles, (size_t)d->step_cap * sizeof(uint64_t), ANIM_ALIGNOF(uint64_t));
        lnv_free(alloc, d->pending_destroys, (size_t)d->pending_cap * sizeof(uint64_t), ANIM_ALIGNOF(uint64_t));
        lnv_free(alloc, d->tl_step_handles, (size_t)d->tl_step_cap * sizeof(uint64_t), ANIM_ALIGNOF(uint64_t));
        lnv_free(alloc, d->tl_pending_destroys, (size_t)d->tl_pending_cap * sizeof(uint64_t), ANIM_ALIGNOF(uint64_t));
        lnv_handle_table_destroy(&d->timelines);
        lnv_handle_table_destroy(&d->anims);
        lnv_free(alloc, d, sizeof(LnvAnimDriver), ANIM_ALIGNOF(LnvAnimDriver));
        return LNV_ERR_OUT_OF_MEMORY;
    }

    lnv_context_object_created(ctx);
    *out_driver = d;
    return LNV_OK;
}

void lnv_anim_driver_destroy(LnvAnimDriver *driver)
{
    uint32_t i;
    if (driver == NULL) return;
    if (driver->in_step_depth > 0u) {
        /* Forbidden inside a driver callback (RFC-0010 §1.1): never silently ignore in Release. */
        LNV_LOG_ERRORF(driver->ctx, "animation",
                       "lnv_anim_driver_destroy: forbidden from inside an animation callback");
        LNV_ASSERT(driver->in_step_depth == 0u);
        return;
    }

    lnv_timeline_driver_destroy_all_(driver);

    for (i = 0u; i < driver->kf_all_count; ++i) {
        AnimKfBlock_ *blk = driver->kf_all[i];
        lnv_free(driver->alloc, blk, anim_kf_block_bytes(blk->bucket), ANIM_ALIGNOF(AnimKfBlock_));
    }
    if (driver->kf_all != NULL) {
        lnv_free(driver->alloc, driver->kf_all, (size_t)driver->kf_all_cap * sizeof(AnimKfBlock_ *),
                 ANIM_ALIGNOF(AnimKfBlock_ *));
    }
    if (driver->step_handles != NULL) {
        lnv_free(driver->alloc, driver->step_handles, (size_t)driver->step_cap * sizeof(uint64_t),
                 ANIM_ALIGNOF(uint64_t));
    }
    if (driver->pending_destroys != NULL) {
        lnv_free(driver->alloc, driver->pending_destroys, (size_t)driver->pending_cap * sizeof(uint64_t),
                 ANIM_ALIGNOF(uint64_t));
    }
    lnv_handle_table_destroy(&driver->anims);
    lnv_context_object_destroyed(driver->ctx);
    lnv_free(driver->alloc, driver, sizeof(LnvAnimDriver), ANIM_ALIGNOF(LnvAnimDriver));
}

void lnv_anim_driver_set_reduced_motion(LnvAnimDriver *driver, bool reduced)
{
    if (driver == NULL) return;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_driver_set_reduced_motion")) return;
    driver->reduced_motion = reduced;
}

bool lnv_anim_driver_reduced_motion(const LnvAnimDriver *driver)
{
    if (driver == NULL) return false;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_driver_reduced_motion")) return false;
    return driver->reduced_motion;
}

/* ---- Animation create / destroy / control ---------------------------------------------------- */

static AnimRec_ *anim_get_checked(LnvAnimDriver *d, LnvAnim anim, LnvResult *out_err)
{
    LnvResult tr;
    AnimRec_ *rec;
    if (d == NULL) {
        *out_err = LNV_ERR_INVALID_ARGUMENT;
        return NULL;
    }
    tr = lnv_context_check_thread(d->ctx);
    if (tr != LNV_OK) {
        *out_err = tr;
        return NULL;
    }
    if (anim.id == 0u) {
        *out_err = LNV_ERR_STALE_HANDLE;
        return NULL;
    }
    rec = (AnimRec_ *)lnv_handle_table_get(&d->anims, anim.id);
    if (rec == NULL || rec->destroyed) {
        *out_err = LNV_ERR_STALE_HANDLE;
        return NULL;
    }
    *out_err = LNV_OK;
    return rec;
}

LnvResult lnv_anim_create(LnvAnimDriver *driver, const LnvAnimDesc *desc, LnvAnim *out_anim)
{
    LnvResult res;
    bool is_spring, has_kf;
    LnvAnimValueType vtype;
    float speed;
    uint64_t hid = 0u;
    void *payload = NULL;
    AnimRec_ *rec;
    AnimKfBlock_ *kfb = NULL;

    if (out_anim != NULL) out_anim->id = 0u;
    if (driver == NULL || desc == NULL || out_anim == NULL) return LNV_ERR_INVALID_ARGUMENT;
    res = lnv_context_check_thread(driver->ctx);
    if (res != LNV_OK) return res;

    if (!LNV_DESC_HAS(desc, LnvAnimDesc, user)) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_anim_create: desc->size too small");
    }
    if (desc->clock >= LNV_ANIM_CLOCK_COUNT) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: invalid clock");
    }
    if ((desc->flags & ~ANIM_ALL_FLAGS) != 0u) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: unknown flags");
    }
    if (desc->color_space > LNV_ANIM_COLOR_LINEAR_SRGB) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: invalid color_space");
    }
    if (desc->direction > LNV_ANIM_DIR_ALTERNATE_REVERSE || desc->fill_mode > LNV_ANIM_FILL_BOTH) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: invalid direction/fill_mode");
    }
    if (desc->delay_ns < 0 || desc->duration_ns < 0) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: negative delay or duration");
    }
    if (!isfinite(desc->speed) || desc->speed < 0.0f) {
        return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: invalid speed");
    }
    speed = (desc->speed == 0.0f) ? 1.0f : desc->speed;

    is_spring = (desc->flags & LNV_ANIM_SPRING) != 0u;
    has_kf = (desc->keyframes != NULL || desc->keyframe_count != 0u);

    if (is_spring) {
        uint32_t k, nch;
        if (has_kf) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_anim_create: LNV_ANIM_SPRING cannot be combined with keyframes");
        }
        if (desc->from.type != desc->to.type || !lnv_anim_value_is_valid_(&desc->from) ||
            !lnv_anim_value_is_valid_(&desc->to) || desc->from.type == LNV_ANIM_VALUE_DISCRETE_I32) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_anim_create: invalid spring from/to value");
        }
        if (lnv_spring_validate(&desc->spring) != LNV_OK) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: invalid spring params");
        }
        nch = lnv_anim_value_channels_(desc->from.type);
        for (k = 0u; k < nch; ++k) {
            if (!isfinite(desc->initial_velocity[k])) {
                return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_anim_create: non-finite initial_velocity");
            }
        }
        vtype = desc->from.type;
    } else if (has_kf) {
        LnvAnimTrack tr;
        tr.keyframes = desc->keyframes;
        tr.keyframe_count = desc->keyframe_count;
        tr.color_space = desc->color_space;
        res = lnv_anim_track_validate(&tr);
        if (res != LNV_OK) return res;
        vtype = desc->keyframes[0].value.type;
    } else {
        if (desc->from.type != desc->to.type || !lnv_anim_value_is_valid_(&desc->from) ||
            !lnv_anim_value_is_valid_(&desc->to)) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_anim_create: invalid or mismatched from/to values");
        }
        if (lnv_ease_validate(&desc->easing) != LNV_OK) {
            return lnv_context_fail(driver->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_anim_create: invalid easing");
        }
        vtype = desc->from.type;
    }

    if (has_kf) {
        kfb = anim_kf_acquire(driver, desc->keyframe_count);
        if (kfb == NULL) return LNV_ERR_OUT_OF_MEMORY;
        memcpy(kfb->kfs, desc->keyframes, (size_t)desc->keyframe_count * sizeof(LnvKeyframe));
    }

    /* Pre-grow step_handles and pending_destroys to >= live handle count so stepping and
     * destroy-in-callback never allocate or fail on OOM. */
    {
        uint32_t need = lnv_handle_table_count(&driver->anims) + 1u;
        if (need == 0u ||
            !lnv_anim_ensure_u64_buf_(driver->alloc, &driver->step_handles, &driver->step_cap, need) ||
            !lnv_anim_ensure_u64_buf_(driver->alloc, &driver->pending_destroys, &driver->pending_cap, need)) {
            if (kfb != NULL) anim_kf_release(driver, kfb);
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }

    res = lnv_handle_table_create(&driver->anims, &hid, &payload);
    if (res != LNV_OK) {
        if (kfb != NULL) anim_kf_release(driver, kfb);
        return res;
    }

    rec = (AnimRec_ *)payload;
    rec->handle_id = hid;
    rec->clock = desc->clock;
    rec->flags = desc->flags;
    rec->value_type = vtype;
    rec->color_space = desc->color_space;
    rec->from = has_kf ? kfb->kfs[0].value : desc->from;
    rec->to = has_kf ? kfb->kfs[desc->keyframe_count - 1u].value : desc->to;
    rec->easing = desc->easing;
    rec->kf_block = kfb;
    rec->kf_count = has_kf ? desc->keyframe_count : 0u;
    rec->delay_ns = desc->delay_ns;
    rec->duration_ns = desc->duration_ns;
    rec->start_time_ns = desc->start_time_ns;
    rec->repeat_count = desc->repeat_count;
    rec->direction = desc->direction;
    rec->fill_mode = desc->fill_mode;
    rec->speed = speed;
    rec->spring = desc->spring;
    if (is_spring) {
        lnv_anim_value_to_channels_(&rec->from, rec->color_space, rec->spring_from);
        lnv_anim_value_to_channels_(&rec->to, rec->color_space, rec->spring_to);
        memcpy(rec->spring_vel, desc->initial_velocity, sizeof(rec->spring_vel));
        memcpy(rec->cur_vel, desc->initial_velocity, sizeof(rec->cur_vel));
    }
    rec->target_id = desc->target_id;
    rec->prop_id = desc->prop_id;
    rec->on_update = desc->on_update;
    rec->on_complete = desc->on_complete;
    rec->on_cancel = desc->on_cancel;
    rec->user = desc->user;
    rec->current_value = anim_initial_value(rec);
    rec->local_ns = 0.0;
    rec->progress = 0.0f;

    if ((desc->flags & LNV_ANIM_START_PAUSED) != 0u) {
        rec->state = LNV_ANIM_STATE_IDLE;
        rec->anchored = false;
    } else {
        rec->state = (desc->delay_ns > 0) ? LNV_ANIM_STATE_DELAYED : LNV_ANIM_STATE_RUNNING;
        if ((desc->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
            rec->anchored = true;
            rec->last_sample_time_ns = desc->start_time_ns;
            if (driver->clocks[desc->clock].has_time) {
                int64_t ct = driver->clocks[desc->clock].last_time_ns;
                rec->local_ns = (double)lnv_anim_sub_sat_i64_(ct, desc->start_time_ns) * (double)rec->speed;
                rec->state = (rec->local_ns < (double)desc->delay_ns) ? LNV_ANIM_STATE_DELAYED : LNV_ANIM_STATE_RUNNING;
            }
        } else if (driver->clocks[desc->clock].has_time) {
            rec->anchored = true;
            rec->last_sample_time_ns = driver->clocks[desc->clock].last_time_ns;
        } else {
            rec->anchored = false;
        }
    }

    out_anim->id = hid;
    return LNV_OK;
}

void lnv_anim_destroy(LnvAnimDriver *driver, LnvAnim anim)
{
    AnimRec_ *rec;
    LnvAnimCallbackInfo info;
    if (driver == NULL) return;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_destroy")) return;
    if (anim.id == 0u) return;
    rec = (AnimRec_ *)lnv_handle_table_get(&driver->anims, anim.id);
    if (rec == NULL || rec->destroyed) return;
    info = anim_info(rec, rec->state);
    anim_schedule_destroy(driver, rec);
    if (driver->on_destroy != NULL) {
        driver->in_step_depth++;
        driver->on_destroy(&info, driver->on_destroy_user);
        driver->in_step_depth--;
        lnv_anim_driver_flush_pending_(driver);
    }
}

void lnv_anim_driver_on_destroy_(LnvAnimDriver *driver, LnvAnimCallbackFn fn, void *user)
{
    driver->on_destroy = fn;
    driver->on_destroy_user = user;
}

void lnv_anim_driver_on_play_(LnvAnimDriver *driver, LnvAnimCallbackFn fn)
{
    driver->on_play = fn;
}

static void anim_tell_play(LnvAnimDriver *driver, const AnimRec_ *rec)
{
    const LnvAnimCallbackInfo info = anim_info(rec, rec->state);
    if (driver->on_play == NULL) return;
    driver->in_step_depth++;
    driver->on_play(&info, driver->on_destroy_user);
    driver->in_step_depth--;
    lnv_anim_driver_flush_pending_(driver);
}

LnvResult lnv_anim_play(LnvAnimDriver *driver, LnvAnim anim)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    if (rec == NULL) return err;

    rec->mutation_seq++;
    rec->local_ns = 0.0;
    rec->progress = 0.0f;
    rec->has_emitted = false;
    rec->current_value = anim_initial_value(rec);
    if ((rec->flags & LNV_ANIM_SPRING) != 0u) {
        lnv_anim_value_to_channels_(&rec->from, rec->color_space, rec->spring_from);
        lnv_anim_value_to_channels_(&rec->to, rec->color_space, rec->spring_to);
        memcpy(rec->cur_vel, rec->spring_vel, sizeof(rec->cur_vel));
    }
    rec->state = (rec->delay_ns > 0) ? LNV_ANIM_STATE_DELAYED : LNV_ANIM_STATE_RUNNING;
    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
        rec->anchored = true;
        rec->last_sample_time_ns = rec->start_time_ns;
    } else if (driver->clocks[rec->clock].has_time) {
        rec->anchored = true;
        rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
    } else {
        rec->anchored = false;
    }
    anim_tell_play(driver, rec);
    return LNV_OK;
}

LnvResult lnv_anim_pause(LnvAnimDriver *driver, LnvAnim anim)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    if (rec == NULL) return err;
    if (rec->state == LNV_ANIM_STATE_RUNNING || rec->state == LNV_ANIM_STATE_DELAYED) {
        rec->state = LNV_ANIM_STATE_PAUSED;
    }
    return LNV_OK;
}

LnvResult lnv_anim_resume(LnvAnimDriver *driver, LnvAnim anim)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    if (rec == NULL) return err;
    if (rec->state == LNV_ANIM_STATE_PAUSED || rec->state == LNV_ANIM_STATE_IDLE) {
        rec->state = (rec->local_ns < (double)rec->delay_ns) ? LNV_ANIM_STATE_DELAYED : LNV_ANIM_STATE_RUNNING;
        if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) == 0u) {
            if (driver->clocks[rec->clock].has_time) {
                rec->anchored = true;
                rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
            } else {
                rec->anchored = false;
            }
        }
    }
    return LNV_OK;
}

LnvResult lnv_anim_cancel(LnvAnimDriver *driver, LnvAnim anim)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    if (rec == NULL) return err;
    if (rec->state != LNV_ANIM_STATE_CANCELLED) {
        uint32_t seq;
        rec->state = LNV_ANIM_STATE_CANCELLED;
        seq = ++rec->mutation_seq;
        anim_fire_cb(driver, rec, rec->on_cancel, LNV_ANIM_STATE_CANCELLED);
        /* on_cancel may have replayed or finished the animation: then it is no longer this cancel's to recycle. */
        if (!rec->destroyed && rec->mutation_seq == seq && (rec->flags & LNV_ANIM_AUTO_DESTROY) != 0u) {
            anim_schedule_destroy(driver, rec);
        }
        lnv_anim_driver_flush_pending_(driver);
    }
    return LNV_OK;
}

LnvResult lnv_anim_finish(LnvAnimDriver *driver, LnvAnim anim)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    const uint64_t outer = driver != NULL ? driver->finishing : 0u; /* a callback can finish another one */
    uint32_t seq;
    if (rec == NULL) return err;
    driver->finishing = rec->handle_id;
    rec->current_value = anim_final_value(rec);
    rec->progress = 1.0f;
    memset(rec->cur_vel, 0, sizeof(rec->cur_vel));
    rec->state = LNV_ANIM_STATE_FINISHED;
    rec->has_emitted = true;
    seq = ++rec->mutation_seq;
    anim_fire_cb(driver, rec, rec->on_update, LNV_ANIM_STATE_FINISHED);
    /* A callback that replayed, cancelled, sought, retargeted or destroyed the animation supersedes
     * the remaining callbacks of this finish (RFC-0010: on_complete only on transition to FINISHED). */
    if (!rec->destroyed && rec->mutation_seq == seq) {
        anim_fire_cb(driver, rec, rec->on_complete, LNV_ANIM_STATE_FINISHED);
    }
    if (!rec->destroyed && rec->mutation_seq == seq && (rec->flags & LNV_ANIM_AUTO_DESTROY) != 0u) {
        anim_schedule_destroy(driver, rec);
    }
    driver->finishing = outer;
    lnv_anim_driver_flush_pending_(driver);
    return LNV_OK;
}

LnvResult lnv_anim_seek(LnvAnimDriver *driver, LnvAnim anim, int64_t local_time_ns)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    LnvAnimState saved_state;
    bool dummy_u = false, dummy_c = false, shows;
    if (rec == NULL) return err;
    if (local_time_ns < 0) return LNV_ERR_INVALID_ARGUMENT;
    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) return LNV_ERR_UNSUPPORTED;

    saved_state = rec->state;
    rec->mutation_seq++;
    rec->local_ns = (double)local_time_ns;
    anim_evaluate_rec(driver, rec, &dummy_u, &dummy_c);
    shows = rec->state != LNV_ANIM_STATE_DELAYED || (rec->fill_mode & LNV_ANIM_FILL_BACKWARDS) != 0u;
    /* Preserve PAUSED/IDLE state when scrubbing a paused animation. */
    if (saved_state == LNV_ANIM_STATE_PAUSED || saved_state == LNV_ANIM_STATE_IDLE) {
        rec->state = saved_state;
    }
    if (driver->clocks[rec->clock].has_time) {
        rec->anchored = true;
        rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
    }
    /* RFC-0010 §6: seek synchronously triggers on_update so scrubbing always delivers the new value. */
    rec->has_emitted = shows; /* if not, the first value after the delay is news, even if it is the initial one */
    anim_fire_cb(driver, rec, rec->on_update, rec->state);
    lnv_anim_driver_flush_pending_(driver);
    return LNV_OK;
}

LnvResult lnv_anim_set_speed(LnvAnimDriver *driver, LnvAnim anim, float speed)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    if (rec == NULL) return err;
    if (!isfinite(speed) || speed <= 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    /* Absolute-clock local time is (clock - start_time_ns) * speed: keep it unchanged at the current
     * clock time by moving start_time_ns, as lnv_timeline_set_speed does. */
    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u && driver->clocks[rec->clock].has_time) {
        int64_t t_now = driver->clocks[rec->clock].last_time_ns;
        double old_scaled = (double)lnv_anim_sub_sat_i64_(t_now, rec->start_time_ns) * (double)rec->speed;
        int64_t new_offset = lnv_anim_llround_sat_(old_scaled / (double)speed);
        rec->start_time_ns = lnv_anim_sub_sat_i64_(t_now, new_offset);
    }
    rec->speed = speed;
    return LNV_OK;
}

LnvResult lnv_anim_retarget(LnvAnimDriver *driver, LnvAnim anim, const LnvAnimValue *new_to,
                            int64_t new_duration_ns)
{
    LnvResult err = LNV_OK;
    AnimRec_ *rec = anim_get_checked(driver, anim, &err);
    bool over;
    if (rec == NULL) return err;
    if (new_to == NULL || !lnv_anim_value_is_valid_(new_to) || new_duration_ns < 0) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    over = rec->state == LNV_ANIM_STATE_FINISHED || rec->state == LNV_ANIM_STATE_CANCELLED;
    if (rec->kf_block != NULL) {
        return LNV_ERR_UNSUPPORTED;
    }
    if (new_to->type != rec->value_type) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    rec->mutation_seq++;

    if ((rec->flags & LNV_ANIM_SPRING) != 0u) {
        uint32_t k, nch = lnv_anim_value_channels_(rec->value_type);
        float cur_ch[6] = {0};
        /* Preserve exact instantaneous (value, velocity) in the spring's solving space. */
        if (rec->state == LNV_ANIM_STATE_RUNNING && rec->local_ns >= (double)rec->delay_ns) {
            double active_sec = (rec->local_ns - (double)rec->delay_ns) * 1e-9;
            for (k = 0u; k < nch; ++k) {
                LnvSpringSample s;
                lnv_spring_eval(&rec->spring, rec->spring_from[k], rec->spring_to[k], rec->spring_vel[k],
                                active_sec, &s);
                cur_ch[k] = s.value;
                rec->cur_vel[k] = s.velocity;
            }
        } else {
            lnv_anim_value_to_channels_(&rec->current_value, rec->color_space, cur_ch);
        }
        rec->from = lnv_anim_channels_to_value_(rec->value_type, rec->color_space, cur_ch);
        rec->to = *new_to;
        memcpy(rec->spring_from, cur_ch, sizeof(rec->spring_from));
        lnv_anim_value_to_channels_(&rec->to, rec->color_space, rec->spring_to);
        memcpy(rec->spring_vel, rec->cur_vel, sizeof(rec->spring_vel));
        rec->delay_ns = 0;
        rec->local_ns = 0.0;
        rec->progress = 0.0f;
        rec->current_value = rec->from;
    } else {
        rec->from = rec->current_value;
        rec->to = *new_to;
        if (new_duration_ns > 0) rec->duration_ns = new_duration_ns;
        rec->delay_ns = 0;
        rec->local_ns = 0.0;
        rec->progress = 0.0f;
    }

    /* Absolute-clock local time is (clock - start_time_ns) * speed: restart it at 0 from the current
     * clock time, otherwise the next step would jump straight to the elapsed time since the original start. */
    if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u && driver->clocks[rec->clock].has_time) {
        rec->start_time_ns = driver->clocks[rec->clock].last_time_ns;
        rec->last_sample_time_ns = rec->start_time_ns;
    }

    if (rec->state != LNV_ANIM_STATE_PAUSED && rec->state != LNV_ANIM_STATE_IDLE) {
        rec->state = LNV_ANIM_STATE_RUNNING;
        if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) == 0u) {
            if (driver->clocks[rec->clock].has_time) {
                rec->anchored = true;
                rec->last_sample_time_ns = driver->clocks[rec->clock].last_time_ns;
            } else {
                rec->anchored = false;
            }
        }
    }
    if (over) anim_tell_play(driver, rec);
    return LNV_OK;
}

/* ---- Queries --------------------------------------------------------------------------------- */

LnvAnimState lnv_anim_state(const LnvAnimDriver *driver, LnvAnim anim)
{
    const AnimRec_ *rec;
    if (driver == NULL) return LNV_ANIM_STATE_INVALID;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_state")) return LNV_ANIM_STATE_INVALID;
    if (anim.id == 0u) return LNV_ANIM_STATE_INVALID;
    rec = (const AnimRec_ *)lnv_handle_table_get(&driver->anims, anim.id);
    if (rec == NULL || rec->destroyed) return LNV_ANIM_STATE_INVALID;
    return rec->state;
}

LnvResult lnv_anim_get_value(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value)
{
    LnvResult tr;
    const AnimRec_ *rec;
    if (driver == NULL || out_value == NULL) return LNV_ERR_INVALID_ARGUMENT;
    tr = lnv_context_check_thread(driver->ctx);
    if (tr != LNV_OK) return tr;
    if (anim.id == 0u) return LNV_ERR_STALE_HANDLE;
    rec = (const AnimRec_ *)lnv_handle_table_get(&driver->anims, anim.id);
    if (rec == NULL || rec->destroyed) return LNV_ERR_STALE_HANDLE;
    *out_value = rec->current_value;
    return LNV_OK;
}

bool lnv_anim_is_finishing_(const LnvAnimDriver *driver, LnvAnim anim) { return anim.id != 0u && driver->finishing == anim.id; }

bool lnv_anim_peek_(const LnvAnimDriver *driver, LnvAnim anim, LnvAnimValue *out_value)
{
    const AnimRec_ *rec = (const AnimRec_ *)lnv_handle_table_get(&driver->anims, anim.id);
    AnimRec_ now;
    bool update, complete;
    if (rec == NULL || rec->destroyed) return false;
    if (rec->state == LNV_ANIM_STATE_IDLE && !rec->has_emitted) return false;
    now = *rec;
    if (now.state != LNV_ANIM_STATE_FINISHED) anim_evaluate_rec(driver, &now, &update, &complete);
    if (now.state == LNV_ANIM_STATE_DELAYED && (now.fill_mode & LNV_ANIM_FILL_BACKWARDS) == 0u) return false;
    if (now.state == LNV_ANIM_STATE_FINISHED && (now.fill_mode & LNV_ANIM_FILL_FORWARDS) == 0u) return false;
    *out_value = now.current_value;
    return true;
}

float lnv_anim_progress(const LnvAnimDriver *driver, LnvAnim anim)
{
    const AnimRec_ *rec;
    if (driver == NULL) return 0.0f;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_progress")) return 0.0f;
    if (anim.id == 0u) return 0.0f;
    rec = (const AnimRec_ *)lnv_handle_table_get(&driver->anims, anim.id);
    if (rec == NULL || rec->destroyed) return 0.0f;
    return rec->progress;
}

/* ---- Stepping & Scheduling ------------------------------------------------------------------- */

LnvResult lnv_anim_driver_step_clock(LnvAnimDriver *driver, LnvAnimClock clock, int64_t time_ns,
                                     uint32_t generation)
{
    LnvResult res;
    AnimClockState_ *cs;
    bool discontinuity = false;
    int64_t eff_time_ns = time_ns;
    uint32_t cursor = 0u, count = 0u, i;
    uint64_t hid = 0u;
    void *payload = NULL;

    if (driver == NULL || clock >= LNV_ANIM_CLOCK_COUNT) return LNV_ERR_INVALID_ARGUMENT;
    res = lnv_context_check_thread(driver->ctx);
    if (res != LNV_OK) return res;

    if (driver->in_step_depth > 0u) {
        LnvResult err = lnv_context_fail(
            driver->ctx, LNV_ERR_PRECONDITION,
            "lnv_anim_driver_step_clock: reentrant step from inside callback is forbidden");
        LNV_ASSERT(driver->in_step_depth == 0u);
        return err;
    }

    cs = &driver->clocks[clock];
    if (cs->has_time) {
        if (generation != cs->last_generation) {
            discontinuity = true;
        } else if (eff_time_ns < cs->last_time_ns) {
            eff_time_ns = cs->last_time_ns; /* monotonic clamp within a generation */
        }
    }
    cs->has_time = true;
    cs->last_time_ns = eff_time_ns;
    cs->last_generation = generation;

    /* Snapshot handles bound to `clock` into pre-grown buffer (0 allocs; lnv_anim_create guarantees step_cap >= live count). */
    while (lnv_handle_table_next(&driver->anims, &cursor, &hid, &payload)) {
        AnimRec_ *rec = (AnimRec_ *)payload;
        if (rec->destroyed || rec->clock != clock) continue;
        if (rec->state != LNV_ANIM_STATE_RUNNING && rec->state != LNV_ANIM_STATE_DELAYED) {
            /* Absolute-clock animations on a discontinuity can jump back into active range. */
            if (!(discontinuity && (rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u &&
                  rec->state == LNV_ANIM_STATE_FINISHED)) {
                continue;
            }
        }
        LNV_ASSERT(count < driver->step_cap);
        if (count < driver->step_cap) {
            driver->step_handles[count++] = hid;
        }
    }

    driver->in_step_depth++;
    for (i = 0u; i < count; ++i) {
        AnimRec_ *rec = (AnimRec_ *)lnv_handle_table_get(&driver->anims, driver->step_handles[i]);
        bool do_update = false, do_complete = false;
        uint32_t seq;
        if (rec == NULL || rec->destroyed) continue;
        seq = rec->mutation_seq;

        if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
            rec->local_ns = (double)lnv_anim_sub_sat_i64_(eff_time_ns, rec->start_time_ns) * (double)rec->speed;
            rec->anchored = true;
            rec->last_sample_time_ns = eff_time_ns;
        } else {
            if (!rec->anchored || discontinuity) {
                /* First sample or clock discontinuity: re-anchor smoothly without jumping local_ns. */
                rec->anchored = true;
                rec->last_sample_time_ns = eff_time_ns;
            } else if (eff_time_ns > rec->last_sample_time_ns) {
                rec->local_ns += (double)lnv_anim_sub_sat_i64_(eff_time_ns, rec->last_sample_time_ns) * (double)rec->speed;
                rec->last_sample_time_ns = eff_time_ns;
            }
        }

        anim_evaluate_rec(driver, rec, &do_update, &do_complete);

        if (do_update && !rec->destroyed) {
            anim_fire_cb(driver, rec, rec->on_update, rec->state);
        }
        /* Skip the stale completion if on_update replayed, cancelled, finished, sought or retargeted
         * this animation (same rule as tl_deliver_step_). */
        if (do_complete && !rec->destroyed && rec->mutation_seq == seq) {
            anim_fire_cb(driver, rec, rec->on_complete, LNV_ANIM_STATE_FINISHED);
            if (!rec->destroyed && rec->mutation_seq == seq && (rec->flags & LNV_ANIM_AUTO_DESTROY) != 0u) {
                anim_schedule_destroy(driver, rec);
            }
        }
    }
    lnv_timeline_driver_step_clock_(driver, clock, eff_time_ns, discontinuity);
    driver->in_step_depth--;
    lnv_anim_driver_flush_pending_(driver);
    return LNV_OK;
}

LnvResult lnv_anim_driver_step(LnvAnimDriver *driver, int64_t ui_time_ns)
{
    return lnv_anim_driver_step_clock(driver, LNV_ANIM_CLOCK_UI, ui_time_ns, 0u);
}

bool lnv_anim_driver_is_active(const LnvAnimDriver *driver, LnvAnimClock clock)
{
    uint32_t cursor = 0u;
    uint64_t hid = 0u;
    void *payload = NULL;
    if (driver == NULL) return false;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_driver_is_active")) return false;
    if (clock >= LNV_ANIM_CLOCK_COUNT) return false;
    while (lnv_handle_table_next(&driver->anims, &cursor, &hid, &payload)) {
        const AnimRec_ *rec = (const AnimRec_ *)payload;
        if (!rec->destroyed && rec->clock == clock && rec->state == LNV_ANIM_STATE_RUNNING) {
            return true;
        }
    }
    return lnv_timeline_driver_is_active_(driver, clock);
}

int64_t lnv_anim_driver_next_deadline_ns(const LnvAnimDriver *driver, LnvAnimClock clock)
{
    uint32_t cursor = 0u;
    uint64_t hid = 0u;
    void *payload = NULL;
    int64_t earliest = INT64_MAX;
    const AnimClockState_ *cs;

    if (driver == NULL) return INT64_MAX;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_driver_next_deadline_ns")) return 0;
    if (clock >= LNV_ANIM_CLOCK_COUNT) return INT64_MAX;
    cs = &driver->clocks[clock];

    while (lnv_handle_table_next(&driver->anims, &cursor, &hid, &payload)) {
        const AnimRec_ *rec = (const AnimRec_ *)payload;
        if (rec->destroyed || rec->clock != clock) continue;
        if (rec->state == LNV_ANIM_STATE_RUNNING) {
            return cs->has_time ? cs->last_time_ns : 0;
        }
        if (rec->state == LNV_ANIM_STATE_DELAYED) {
            bool reduced = driver->reduced_motion && ((rec->flags & LNV_ANIM_ESSENTIAL) == 0u);
            int64_t eff_delay = reduced ? 0 : rec->delay_ns;
            double rem_local = (double)eff_delay - rec->local_ns;
            int64_t deadline;
            if ((rec->flags & LNV_ANIM_ABSOLUTE_CLOCK) != 0u) {
                double off = (double)eff_delay / (double)rec->speed;
                deadline = lnv_anim_deadline_after_(rec->start_time_ns, off);
            } else {
                int64_t base = rec->anchored ? rec->last_sample_time_ns : (cs->has_time ? cs->last_time_ns : 0);
                double wall_rem = rem_local > 0.0 ? (rem_local / (double)rec->speed) : 0.0;
                deadline = lnv_anim_deadline_after_(base, wall_rem);
            }
            if (deadline < earliest) earliest = deadline;
        }
    }
    {
        int64_t tl_earliest = lnv_timeline_driver_next_deadline_ns_(driver, clock);
        if (tl_earliest < earliest) earliest = tl_earliest;
    }
    return earliest;
}

uint32_t lnv_anim_driver_count(const LnvAnimDriver *driver)
{
    uint32_t live;
    if (driver == NULL) return 0u;
    if (!lnv_anim_check_owner_thread_(driver, "lnv_anim_driver_count")) return 0u;
    live = lnv_handle_table_count(&driver->anims);
    return live >= driver->pending_count ? (live - driver->pending_count) : 0u;
}
