/*
 * Lunivect Animation - Storyboard & Timeline test suite (T4-ANIM-02, RFC-0016).
 * SPDX-License-Identifier: MIT
 *
 * Covers all 6 test plan groups from docs/rfc/0016-animation-timeline-api.md:
 *   1. Nesting, hierarchical time math, and +/-1 ns active-window boundary clamping
 *   2. Cross-refresh-rate determinism (60 / 144 / 240 Hz)
 *   3. 1,000 random seeks, ABSOLUTE_CLOCK speed re-anchor, and cross-slot arbitration
 *   4. Marker chronological order, reverse, cycle coalescing, and newest-256 truncation
 *   5. 10,000-frame steady-state zero heap allocation (incl. AUTO_DESTROY reuse)
 *   6. Reentrancy, EXTERNAL_SYNC, reduced_motion, frame scheduling, limits, and TSan
 */
#include "lnv_test.h"
#include "lunivect/animation.h"

#include <math.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MS(x) ((int64_t)(x) * 1000000LL)

/* ---- Fixture -------------------------------------------------------------------------------- */

typedef struct TlFixture {
    LnvTrackingAllocator tracker;
    LnvContext *ctx;
    LnvAnimDriver *drv;
} TlFixture;

static void tl_fx_init(TlFixture *f)
{
    LnvContextDesc cdesc = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    cdesc.allocator = &f->tracker.iface;
    cdesc.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_CHECK_EQ_INT(lnv_context_create(&cdesc, &f->ctx), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_create(f->ctx, NULL, &f->drv), LNV_OK);
}

static void tl_fx_destroy(TlFixture *f)
{
    LnvAllocStats stats;
    lnv_anim_driver_destroy(f->drv);
    LNV_CHECK_EQ_INT(lnv_context_live_objects(f->ctx), 0u);
    lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &stats);
    LNV_CHECK_EQ_INT(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&f->tracker);
}

static void tl_init_group_desc(LnvTimelineGroupDesc *g, uint32_t parent, LnvTimelineGroupKind kind)
{
    memset(g, 0, sizeof(*g));
    g->size = (uint32_t)sizeof(*g);
    g->parent_group = parent;
    g->kind = kind;
    g->speed = 1.0f;
}

static void tl_init_track_f32(LnvTimelineTrackDesc *t, uint32_t parent, uint32_t slot, uint32_t prop,
                              float a, float b, int64_t offset_ns, int64_t dur_ns)
{
    memset(t, 0, sizeof(*t));
    t->size = (uint32_t)sizeof(*t);
    t->parent_group = parent;
    t->target_slot = slot;
    t->prop_id = prop;
    t->from = lnv_anim_value_f32(a);
    t->to = lnv_anim_value_f32(b);
    t->offset_ns = offset_ns;
    t->duration_ns = dur_ns;
    t->easing = lnv_easing_preset(LNV_EASE_LINEAR);
    t->speed = 1.0f;
}

static void tl_init_marker(LnvTimelineMarkerDesc *m, uint32_t parent, int64_t time_ns, uint32_t id,
                           const char *name, uint64_t payload)
{
    memset(m, 0, sizeof(*m));
    m->size = (uint32_t)sizeof(*m);
    m->parent_group = parent;
    m->time_ns = time_ns;
    m->marker_id = id;
    m->name = name;
    m->payload = payload;
}

static void tl_init_desc(LnvTimelineDesc *d)
{
    memset(d, 0, sizeof(*d));
    d->size = (uint32_t)sizeof(*d);
    d->clock = LNV_ANIM_CLOCK_UI;
    d->speed = 1.0f;
}

/* ---- Independent reference evaluator for Group 1 -------------------------------------------- */

static bool ref_is_rev(LnvAnimDirection dir, uint64_t iter)
{
    if (dir == LNV_ANIM_DIR_REVERSE) return true;
    if (dir == LNV_ANIM_DIR_ALTERNATE) return (iter & 1u) != 0u;
    if (dir == LNV_ANIM_DIR_ALTERNATE_REVERSE) return (iter & 1u) == 0u;
    return false;
}

static LnvTimelineTrackPhase ref_map(double t_p, double start, double d_iter, double total,
                                     uint32_t rep, LnvAnimDirection dir, LnvAnimFillMode fill,
                                     double speed, double *out_local)
{
    double tau = t_p - start;
    if (tau < 0.0) {
        if (fill == LNV_ANIM_FILL_BACKWARDS || fill == LNV_ANIM_FILL_BOTH) {
            *out_local = ref_is_rev(dir, 0u) ? d_iter : 0.0;
            return LNV_TIMELINE_TRACK_FILL_BACKWARDS;
        }
        return LNV_TIMELINE_TRACK_INACTIVE;
    }
    if (tau >= total) {
        if (fill == LNV_ANIM_FILL_FORWARDS || fill == LNV_ANIM_FILL_BOTH) {
            *out_local = ref_is_rev(dir, rep) ? 0.0 : d_iter;
            return LNV_TIMELINE_TRACK_FILL_FORWARDS;
        }
        return LNV_TIMELINE_TRACK_INACTIVE;
    }
    {
        double u = tau * speed;
        uint64_t iter = (uint64_t)floor(u / d_iter);
        double rem;
        if (iter > rep) {
            iter = rep;
            rem = d_iter;
        } else {
            rem = u - (double)iter * d_iter;
        }
        *out_local = ref_is_rev(dir, iter) ? (d_iter - rem) : rem;
        return LNV_TIMELINE_TRACK_ACTIVE;
    }
}

/* ---- 1. Nesting, time math & +/-1 ns boundary clamping -------------------------------------- */

static void test_timeline_nesting_and_boundary_pm1ns(void)
{
    TlFixture f;
    LnvStoryboardBuilder *b = NULL;
    LnvStoryboardBuilderDesc bdesc;
    LnvTimelineGroupDesc g1d, g2d, g3d;
    LnvTimelineTrackDesc td;
    LnvStoryboard *sb = NULL;
    uint32_t g1 = 0, g2 = 0, g3 = 0;
    uint32_t tr0 = 0, tr1 = 0, tr2 = 0, tr_zero = 0;
    const float speeds[4] = { 0.3f, 0.5f, 1.7f, 2.0f };
    size_t si;

    tl_fx_init(&f);

    /* Build 3-level nested SERIAL/PARALLEL storyboard with non-integer speeds & ALTERNATE/REVERSE */
    memset(&bdesc, 0, sizeof(bdesc));
    bdesc.size = (uint32_t)sizeof(bdesc);
    bdesc.root_kind = LNV_TIMELINE_GROUP_SERIAL;
    bdesc.root_fill_mode = LNV_ANIM_FILL_BOTH;
    bdesc.root_speed = 1.0f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, &bdesc, &b), LNV_OK);

    /* Level 1 (g1): PARALLEL, offset 50ms, speed 1.7, repeat=1 (2 iters), ALTERNATE, FILL_BOTH */
    tl_init_group_desc(&g1d, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    g1d.offset_ns = MS(50);
    g1d.min_duration_ns = MS(200);
    g1d.repeat_count = 1u;
    g1d.direction = LNV_ANIM_DIR_ALTERNATE;
    g1d.fill_mode = LNV_ANIM_FILL_BOTH;
    g1d.speed = 1.7f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &g1d, &g1), LNV_OK);

    /* Level 2 (g2) under g1: SERIAL, offset 20ms, speed 0.5, repeat=0, REVERSE, FILL_FORWARDS */
    tl_init_group_desc(&g2d, g1, LNV_TIMELINE_GROUP_SERIAL);
    g2d.offset_ns = MS(20);
    g2d.direction = LNV_ANIM_DIR_REVERSE;
    g2d.fill_mode = LNV_ANIM_FILL_FORWARDS;
    g2d.speed = 0.5f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &g2d, &g2), LNV_OK);

    /* Level 3 (g3) under g2: PARALLEL, offset 10ms, speed 2.0, repeat=2, ALTERNATE_REVERSE, FILL_NONE */
    tl_init_group_desc(&g3d, g2, LNV_TIMELINE_GROUP_PARALLEL);
    g3d.offset_ns = MS(10);
    g3d.repeat_count = 2u;
    g3d.direction = LNV_ANIM_DIR_ALTERNATE_REVERSE;
    g3d.fill_mode = LNV_ANIM_FILL_NONE;
    g3d.speed = 2.0f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &g3d, &g3), LNV_OK);

    /* tr0 in g3: 0 -> 100 over 60ms, speed 1.0, FILL_NONE */
    tl_init_track_f32(&td, g3, 0u, 1u, 0.0f, 100.0f, 0, MS(60));
    td.fill_mode = LNV_ANIM_FILL_NONE;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, &tr0), LNV_OK);

    /* tr1 in g2 (SERIAL after g3): offset 5ms, 10 -> 20 over 40ms, speed 0.3, FILL_BACKWARDS */
    tl_init_track_f32(&td, g2, 1u, 2u, 10.0f, 20.0f, MS(5), MS(40));
    td.speed = 0.3f;
    td.fill_mode = LNV_ANIM_FILL_BACKWARDS;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, &tr1), LNV_OK);

    /* tr2 in root (SERIAL after g1): offset 30ms, 50 -> 150 over 100ms, repeat=1, ALTERNATE, FILL_FORWARDS */
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 2u, 3u, 50.0f, 150.0f, MS(30), MS(100));
    td.repeat_count = 1u;
    td.direction = LNV_ANIM_DIR_ALTERNATE;
    td.fill_mode = LNV_ANIM_FILL_FORWARDS;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, &tr2), LNV_OK);

    /* tr_zero in root (SERIAL after tr2): 0-duration snap 1 -> 9, FILL_BOTH */
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 3u, 4u, 1.0f, 9.0f, MS(10), 0);
    td.fill_mode = LNV_ANIM_FILL_BOTH;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, &tr_zero), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    /* Compute expected exact durations bottom-up:
     * g3: D_iter = 60ms, D_parent = llround(60ms / 2.0) = 30ms, T = 30ms * 3 = 90ms; start in g2 = 10ms, end = 100ms.
     * tr1: D_iter = 40ms, D_parent = llround(40ms / 0.3) = 133333333ns, T = 133333333ns; start in g2 = 105ms, end = 238333333ns.
     * g2: D_iter = 238333333ns, D_parent = llround(238333333 / 0.5) = 476666666ns, T = 476666666ns; start in g1 = 20ms, end = 496666666ns.
     * g1: D_iter = max(200ms, 496666666ns) = 496666666ns, D_parent = llround(496666666 / 1.7) = 292156862ns, T = 584313724ns; start in root = 50ms, end = 634313724ns.
     * tr2: start in root = 634313724 + 30ms = 664313724ns, T = 200ms, end = 864313724ns.
     * tr_zero: start in root = 864313724 + 10ms = 874313724ns, T = 0, end = 874313724ns. */
    {
        int64_t g3_d_iter = MS(60), g3_t = MS(90);
        int64_t tr1_d = (int64_t)llround((double)MS(40) / (double)0.3f);
        int64_t g2_d_iter = MS(10) + g3_t + MS(5) + tr1_d;
        int64_t g2_t = (int64_t)llround((double)g2_d_iter / (double)0.5f);
        int64_t g1_d_iter = MS(20) + g2_t;
        int64_t g1_dp = (int64_t)llround((double)g1_d_iter / (double)1.7f);
        int64_t g1_t = g1_dp * 2;
        int64_t root_dur = MS(50) + g1_t + MS(30) + MS(200) + MS(10);
        int64_t t;
        LNV_CHECK_EQ_INT(lnv_storyboard_duration_ns(sb), root_dur);
        LNV_CHECK_EQ_INT(lnv_storyboard_group_count(sb), 4u);
        LNV_CHECK_EQ_INT(lnv_storyboard_track_count(sb), 4u);

        /* Compare lnv_storyboard_sample_track against independent reference across full timeline */
        for (t = 0; t <= root_dur + MS(20); t += MS(7)) {
            LnvTimelineTrackPhase ph = 0;
            LnvAnimValue val;
            double lg1 = 0, lg2 = 0, lg3 = 0, lt0 = 0;
            LnvTimelineTrackPhase rg1, rg2, rg3, rt0, rfinal;

            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb, tr0, t, &ph, &val), LNV_OK);
            rg1 = ref_map((double)t, (double)MS(50), (double)g1_d_iter, (double)g1_t, 1u,
                          LNV_ANIM_DIR_ALTERNATE, LNV_ANIM_FILL_BOTH, (double)1.7f, &lg1);
            if (rg1 == LNV_TIMELINE_TRACK_INACTIVE) {
                rfinal = LNV_TIMELINE_TRACK_INACTIVE;
            } else {
                rg2 = ref_map(lg1, (double)MS(20), (double)g2_d_iter, (double)g2_t, 0u,
                              LNV_ANIM_DIR_REVERSE, LNV_ANIM_FILL_FORWARDS, 0.5, &lg2);
                if (rg2 == LNV_TIMELINE_TRACK_INACTIVE) {
                    rfinal = LNV_TIMELINE_TRACK_INACTIVE;
                } else {
                    rg3 = ref_map(lg2, (double)MS(10), (double)g3_d_iter, (double)g3_t, 2u,
                                  LNV_ANIM_DIR_ALTERNATE_REVERSE, LNV_ANIM_FILL_NONE, 2.0, &lg3);
                    if (rg3 == LNV_TIMELINE_TRACK_INACTIVE) {
                        rfinal = LNV_TIMELINE_TRACK_INACTIVE;
                    } else {
                        rt0 = ref_map(lg3, 0.0, (double)MS(60), (double)MS(60), 0u,
                                      LNV_ANIM_DIR_NORMAL, LNV_ANIM_FILL_NONE, 1.0, &lt0);
                        if (rt0 == LNV_TIMELINE_TRACK_INACTIVE) {
                            rfinal = LNV_TIMELINE_TRACK_INACTIVE;
                        } else {
                            LnvTimelineTrackPhase outer = LNV_TIMELINE_TRACK_ACTIVE;
                            if (t >= root_dur) outer = LNV_TIMELINE_TRACK_FILL_FORWARDS;
                            else if (rg1 != LNV_TIMELINE_TRACK_ACTIVE) outer = rg1;
                            else if (rg2 != LNV_TIMELINE_TRACK_ACTIVE) outer = rg2;
                            rfinal = (outer != LNV_TIMELINE_TRACK_ACTIVE) ? outer : rt0;
                        }
                    }
                }
            }
            LNV_CHECK_EQ_INT(ph, rfinal);
            if (ph != LNV_TIMELINE_TRACK_INACTIVE) {
                float expected = (float)(lt0 / (double)MS(60)) * 100.0f;
                LNV_CHECK(fabsf(val.v.f32 - expected) < 1e-4f);
            }
        }

        /* Zero-duration track snap around exact start */
        {
            int64_t zstart = root_dur;
            LnvTimelineTrackPhase ph = 0;
            LnvAnimValue val;
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb, tr_zero, zstart - 1, &ph, &val), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_FILL_BACKWARDS);
            LNV_CHECK(fabsf(val.v.f32 - 1.0f) < 1e-5f);

            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb, tr_zero, zstart, &ph, &val), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_FILL_FORWARDS);
            LNV_CHECK(fabsf(val.v.f32 - 9.0f) < 1e-5f);
        }
    }
    lnv_storyboard_release(sb);

    /* Dedicated +/-1 ns active-window boundary clamping test across non-integer speeds & directions */
    for (si = 0u; si < 4u; ++si) {
        uint32_t dir;
        for (dir = 0u; dir <= LNV_ANIM_DIR_ALTERNATE_REVERSE; ++dir) {
            LnvStoryboardBuilder *b2 = NULL;
            LnvStoryboard *sb2 = NULL;
            LnvTimelineTrackDesc t2;
            uint32_t tidx = 0u;
            int64_t s = MS(13);
            int64_t d_iter = 100000003LL; /* prime-like ns to provoke llround rounding */
            int64_t dp = (int64_t)llround((double)d_iter / (double)speeds[si]);
            int64_t e = s + dp * 3; /* repeat_count = 2 -> 3 iterations */
            bool rev_first = ref_is_rev(dir, 0u);
            bool rev_last = ref_is_rev(dir, 2u);
            float exp_start = rev_first ? 100.0f : 0.0f;
            float exp_end = rev_last ? 0.0f : 100.0f;
            LnvTimelineTrackPhase ph = 0;
            LnvAnimValue v;

            LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b2), LNV_OK);
            tl_init_track_f32(&t2, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 100.0f, s, d_iter);
            t2.repeat_count = 2u;
            t2.direction = dir;
            t2.fill_mode = LNV_ANIM_FILL_NONE;
            t2.speed = speeds[si];
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b2, &t2, &tidx), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b2, &sb2), LNV_OK);
            lnv_storyboard_builder_destroy(b2);

            LNV_CHECK_EQ_INT(lnv_storyboard_duration_ns(sb2), e);

            /* start - 1 -> INACTIVE */
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb2, tidx, s - 1, &ph, &v), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_INACTIVE);

            /* start -> ACTIVE, at initial endpoint */
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb2, tidx, s, &ph, &v), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_ACTIVE);
            LNV_CHECK(fabsf(v.v.f32 - exp_start) < 1e-4f);

            /* start + 1 -> ACTIVE, strictly moved away from start */
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb2, tidx, s + 1, &ph, &v), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_ACTIVE);
            LNV_CHECK(fabsf(v.v.f32 - exp_start) < 1e-3f);

            /* end - 1 -> ACTIVE, clamped cleanly near final endpoint (NO wrap-back to start!) */
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb2, tidx, e - 1, &ph, &v), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_ACTIVE);
            LNV_CHECK(fabsf(v.v.f32 - exp_end) < 1e-3f);

            /* end & end + 1 -> INACTIVE (root_fill_mode = NONE) */
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb2, tidx, e, &ph, &v), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_INACTIVE);
            LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb2, tidx, e + 1, &ph, &v), LNV_OK);
            LNV_CHECK_EQ_INT(ph, LNV_TIMELINE_TRACK_INACTIVE);

            lnv_storyboard_release(sb2);
        }
    }

    tl_fx_destroy(&f);
}

/* ---- 2. Cross-refresh-rate determinism (60 / 144 / 240 Hz) ---------------------------------- */

typedef struct RateCapture {
    float track_val[4];
    LnvTimelineTrackPhase track_phase[4];
    uint32_t m_idx[64];
    int64_t m_occ[64];
    uint32_t m_iter[64];
    LnvTimelineMarkerFlags m_flags[64];
    uint32_t m_count;
    int completed;
} RateCapture;

static void rate_on_track(const LnvTimelineTrackEvent *ev, void *user)
{
    RateCapture *c = (RateCapture *)user;
    if (ev->track_index < 4u) {
        c->track_phase[ev->track_index] = ev->phase;
        c->track_val[ev->track_index] = ev->value.v.f32;
    }
}

static void rate_on_marker(const LnvTimelineMarkerEvent *ev, void *user)
{
    RateCapture *c = (RateCapture *)user;
    if (c->m_count < 64u) {
        c->m_idx[c->m_count] = ev->marker_index;
        c->m_occ[c->m_count] = ev->occurrence_time_ns;
        c->m_iter[c->m_count] = ev->iteration;
        c->m_flags[c->m_count] = ev->flags;
    }
    c->m_count++;
}

static void rate_on_complete(const LnvTimelineStateEvent *ev, void *user)
{
    RateCapture *c = (RateCapture *)user;
    (void)ev;
    c->completed++;
}

static void test_timeline_cross_refresh_rate_determinism(void)
{
    TlFixture f;
    LnvStoryboardBuilder *b = NULL;
    LnvStoryboardBuilderDesc bdesc;
    LnvTimelineGroupDesc gd;
    LnvTimelineTrackDesc td;
    LnvTimelineMarkerDesc md;
    LnvStoryboard *sb = NULL;
    uint32_t g1 = 0, g2 = 0;
    const int64_t step_ns[3] = { 16666667LL, 6944444LL, 4166667LL }; /* 60, 144, 240 Hz */
    RateCapture cap[3];
    int r;
    uint32_t i;

    tl_fx_init(&f);

    memset(&bdesc, 0, sizeof(bdesc));
    bdesc.size = (uint32_t)sizeof(bdesc);
    bdesc.root_kind = LNV_TIMELINE_GROUP_SERIAL;
    bdesc.root_fill_mode = LNV_ANIM_FILL_BOTH;
    bdesc.root_speed = 1.0f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, &bdesc, &b), LNV_OK);

    tl_init_marker(&md, LNV_TIMELINE_GROUP_ROOT, 0, 100u, "start", 1u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);

    tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    gd.repeat_count = 2u;
    gd.direction = LNV_ANIM_DIR_ALTERNATE;
    gd.fill_mode = LNV_ANIM_FILL_FORWARDS;
    gd.speed = 1.25f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g1), LNV_OK);

    tl_init_track_f32(&td, g1, 0u, 1u, 0.0f, 100.0f, 0, MS(200));
    td.easing = lnv_easing_preset(LNV_EASE_EASE_IN_OUT);
    td.fill_mode = LNV_ANIM_FILL_BOTH;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);

    tl_init_marker(&md, g1, MS(40), 101u, "beat_a", 2u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    tl_init_marker(&md, g1, MS(150), 102u, "beat_b", 3u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);

    tl_init_group_desc(&gd, g1, LNV_TIMELINE_GROUP_SERIAL);
    gd.offset_ns = MS(20);
    gd.fill_mode = LNV_ANIM_FILL_FORWARDS;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g2), LNV_OK);

    tl_init_track_f32(&td, g2, 1u, 2u, 10.0f, 50.0f, 0, MS(80));
    td.fill_mode = LNV_ANIM_FILL_FORWARDS;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    tl_init_marker(&md, g2, MS(50), 103u, "sub_hit", 4u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);

    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 2u, 3u, 5.0f, 15.0f, MS(20), MS(180));
    td.fill_mode = LNV_ANIM_FILL_FORWARDS;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);

    tl_init_marker(&md, LNV_TIMELINE_GROUP_ROOT, MS(680), 104u, "end_cue", 5u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    for (r = 0; r < 3; ++r) {
        LnvAnimDriver *drv = NULL;
        LnvTimelineDesc d;
        LnvTimeline tl = {0};
        int64_t target = MS(600);
        int64_t cur = 0;

        memset(&cap[r], 0, sizeof(cap[r]));
        LNV_CHECK_EQ_INT(lnv_anim_driver_create(f.ctx, NULL, &drv), LNV_OK);
        tl_init_desc(&d);
        d.on_track_update = rate_on_track;
        d.on_marker = rate_on_marker;
        d.on_complete = rate_on_complete;
        d.user = &cap[r];
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb, &d, &tl), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_anim_driver_step(drv, 0), LNV_OK);
        while (cur < target) {
            cur += step_ns[r];
            if (cur > target) cur = target;
            LNV_CHECK_EQ_INT(lnv_anim_driver_step(drv, cur), LNV_OK);
        }
        lnv_anim_driver_destroy(drv);
    }

    LNV_CHECK(cap[0].m_count >= 10u);
    for (r = 1; r < 3; ++r) {
        LNV_CHECK_EQ_INT(cap[r].m_count, cap[0].m_count);
        for (i = 0u; i < 3u; ++i) {
            LNV_CHECK_EQ_INT(cap[r].track_phase[i], cap[0].track_phase[i]);
            LNV_CHECK(fabsf(cap[r].track_val[i] - cap[0].track_val[i]) < 1e-5f);
        }
        for (i = 0u; i < cap[0].m_count; ++i) {
            LNV_CHECK_EQ_INT(cap[r].m_idx[i], cap[0].m_idx[i]);
            LNV_CHECK_EQ_INT(cap[r].m_occ[i], cap[0].m_occ[i]);
            LNV_CHECK_EQ_INT(cap[r].m_iter[i], cap[0].m_iter[i]);
            LNV_CHECK_EQ_INT(cap[r].m_flags[i], cap[0].m_flags[i]);
        }
    }

    lnv_storyboard_release(sb);
    tl_fx_destroy(&f);
}

/* ---- 3. 1,000 random seeks, ABSOLUTE_CLOCK speed re-anchor & cross-slot arbitration --------- */

typedef struct SeekSpy {
    /* Track last delivered state per resolved (target_id, prop_id) pair (targets 1000..1019) */
    bool pair_active[20];
    float pair_val[20];
    uint32_t pair_winner_track[20];
    uint32_t pair_inactive_clears[20];
    uint32_t marker_fires;
    int64_t last_marker_occ;
} SeekSpy;

static void seek_spy_track(const LnvTimelineTrackEvent *ev, void *user)
{
    SeekSpy *s = (SeekSpy *)user;
    uint32_t idx = (uint32_t)(ev->target_id - 1000u);
    if (idx >= 20u) return;
    if (ev->phase == LNV_TIMELINE_TRACK_INACTIVE) {
        s->pair_active[idx] = false;
        s->pair_inactive_clears[idx]++;
    } else {
        s->pair_active[idx] = true;
        s->pair_val[idx] = ev->value.v.f32;
        s->pair_winner_track[idx] = ev->track_index;
    }
}

static void seek_spy_marker(const LnvTimelineMarkerEvent *ev, void *user)
{
    SeekSpy *s = (SeekSpy *)user;
    s->marker_fires++;
    s->last_marker_occ = ev->occurrence_time_ns;
}

static uint32_t lcg_next(uint32_t *state)
{
    *state = (*state * 1664525u) + 1013904223u;
    return *state;
}

static void test_timeline_random_seek_reanchor_and_arbitration(void)
{
    TlFixture f;
    LnvStoryboardBuilder *b = NULL;
    LnvStoryboardBuilderDesc bdesc;
    LnvTimelineGroupDesc gd;
    LnvTimelineTrackDesc td;
    LnvTimelineMarkerDesc md;
    LnvStoryboard *sb = NULL;
    LnvTimelineDesc d;
    LnvTimeline tl = {0};
    SeekSpy spy;
    uint32_t g_sub = 0, i;
    uint64_t target_map[20];
    uint32_t rng = 0x12345678u;
    uint32_t gen = 1u;
    int64_t total_dur;

    tl_fx_init(&f);

    memset(&bdesc, 0, sizeof(bdesc));
    bdesc.size = (uint32_t)sizeof(bdesc);
    bdesc.root_kind = LNV_TIMELINE_GROUP_PARALLEL;
    bdesc.root_fill_mode = LNV_ANIM_FILL_BOTH;
    bdesc.root_speed = 1.0f;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, &bdesc, &b), LNV_OK);

    /* Cross-slot arbitration pair 0 (target_id = 1000, prop = 1):
     * - track 0 (slot 0): [0, 500ms] 0->50, FILL_NONE
     * - track 1 (slot 1 -> mapped to SAME target_id 1000!): [500ms, 1000ms] 50->100, FILL_NONE (serial handoff)
     * - track 2 (slot 2 -> mapped to SAME target_id 1000!): [250ms, 750ms] 200->300, FILL_NONE (overlap, higher track_index wins!) */
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 50.0f, 0, MS(500));
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 1u, 1u, 50.0f, 100.0f, MS(500), MS(500));
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 2u, 1u, 200.0f, 300.0f, MS(250), MS(500));
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);

    /* Remaining 17 tracks (indices 3..19) across root and nested group */
    tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    gd.offset_ns = MS(100);
    gd.fill_mode = LNV_ANIM_FILL_NONE;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_sub), LNV_OK);

    for (i = 3u; i < 20u; ++i) {
        uint32_t parent = (i % 2u == 0u) ? g_sub : LNV_TIMELINE_GROUP_ROOT;
        int64_t off = MS((int64_t)(i * 30u));
        int64_t dur = MS(300);
        tl_init_track_f32(&td, parent, i, 1u, (float)i * 10.0f, (float)i * 10.0f + 100.0f, off, dur);
        td.fill_mode = (i % 3u == 0u) ? LNV_ANIM_FILL_FORWARDS : LNV_ANIM_FILL_NONE;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    }

    /* 50 nested markers across root and g_sub */
    for (i = 0u; i < 50u; ++i) {
        uint32_t parent = (i % 2u == 0u) ? LNV_TIMELINE_GROUP_ROOT : g_sub;
        tl_init_marker(&md, parent, MS((int64_t)(i * 20u)), 1000u + i, "m", (uint64_t)i);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    }

    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
    lnv_storyboard_builder_destroy(b);
    total_dur = lnv_storyboard_duration_ns(sb);

    /* Map slots 0, 1, 2 ALL to target_id 1000; slots 3..19 to 1003..1019 */
    target_map[0] = 1000u;
    target_map[1] = 1000u;
    target_map[2] = 1000u;
    for (i = 3u; i < 20u; ++i) target_map[i] = 1000u + i;

    memset(&spy, 0, sizeof(spy));
    tl_init_desc(&d);
    d.clock = LNV_ANIM_CLOCK_CONTENT;
    d.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    d.start_time_ns = MS(100);
    d.target_ids = target_map;
    d.target_id_count = 20u;
    d.on_track_update = seek_spy_track;
    d.on_marker = seek_spy_marker;
    d.user = &spy;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);

    /* Verify cross-slot handoff/overlap has ZERO spurious INACTIVE clears on pair 0 (target 1000) */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(100), gen), LNV_OK);
    LNV_CHECK(spy.pair_active[0]);
    LNV_CHECK_EQ_INT(spy.pair_winner_track[0], 0u);
    LNV_CHECK_EQ_INT(spy.pair_inactive_clears[0], 0u);

    /* Into overlap [250, 750]: track 2 (slot 2 -> target 1000) wins over track 0 */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(400), gen), LNV_OK);
    LNV_CHECK(spy.pair_active[0]);
    LNV_CHECK_EQ_INT(spy.pair_winner_track[0], 2u);
    LNV_CHECK_EQ_INT(spy.pair_inactive_clears[0], 0u);

    /* Past track 0 end (500ms) into track 1 + track 2 overlap: still ZERO INACTIVE clears! */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(600), gen), LNV_OK);
    LNV_CHECK(spy.pair_active[0]);
    LNV_CHECK_EQ_INT(spy.pair_winner_track[0], 2u);
    LNV_CHECK_EQ_INT(spy.pair_inactive_clears[0], 0u);

    /* Past track 2 end (750ms) into track 1 only: track 2 exits, track 1 MUST take over (val=80), 0 INACTIVE clears! */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(800), gen), LNV_OK);
    LNV_CHECK(spy.pair_active[0]);
    LNV_CHECK_EQ_INT(spy.pair_winner_track[0], 1u);
    LNV_CHECK(fabsf(spy.pair_val[0] - 80.0f) < 1e-4f);
    LNV_CHECK_EQ_INT(spy.pair_inactive_clears[0], 0u);

    /* Past all 3 tracks (1050ms): NOW pair 0 receives INACTIVE clear! */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(1050), gen), LNV_OK);
    LNV_CHECK(!spy.pair_active[0]);
    LNV_CHECK_EQ_INT(spy.pair_inactive_clears[0], 1u);

    /* 1,000 random forward/backward seeks and generation+1 discontinuities */
    for (i = 0u; i < 1000u; ++i) {
        int64_t t_root = (int64_t)(lcg_next(&rng) % (uint32_t)(total_dur / MS(1) + 50)) * MS(1);
        uint32_t fires_before = spy.marker_fires;
        uint32_t k;

        if ((i & 1u) == 0u) {
            LNV_CHECK_EQ_INT(lnv_timeline_seek(f.drv, tl, t_root, LNV_TIMELINE_SEEK_SUPPRESS_MARKERS),
                             LNV_OK);
        } else {
            gen++;
            LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT,
                                                        MS(100) + t_root, gen),
                             LNV_OK);
            if (t_root > total_dur) t_root = total_dur;
        }
        /* SUPPRESS_MARKERS and generation jump must NEVER fire markers */
        LNV_CHECK_EQ_INT(spy.marker_fires, fires_before);

        /* Verify every resolved pair matches stateless lnv_storyboard_sample_track (highest active track wins) */
        for (k = 0u; k < 20u; ++k) {
            if (k == 1u || k == 2u) continue; /* mapped into pair 0 */
            bool exp_act = false;
            float exp_val = 0.0f;
            uint32_t exp_win = 0u;
            uint32_t tr;
            uint32_t tr_lo = (k == 0u) ? 0u : k;
            uint32_t tr_hi = (k == 0u) ? 2u : k;
            for (tr = tr_lo; tr <= tr_hi; ++tr) {
                LnvTimelineTrackPhase ph = 0;
                LnvAnimValue v;
                LNV_CHECK_EQ_INT(lnv_storyboard_sample_track(sb, tr, t_root, &ph, &v), LNV_OK);
                if (ph != LNV_TIMELINE_TRACK_INACTIVE) {
                    exp_act = true;
                    exp_val = v.v.f32;
                    exp_win = tr;
                }
            }
            LNV_CHECK_EQ_INT(spy.pair_active[k], exp_act);
            if (exp_act) {
                LNV_CHECK_EQ_INT(spy.pair_winner_track[k], exp_win);
                LNV_CHECK(fabsf(spy.pair_val[k] - exp_val) < 1e-4f);
            }
        }
    }

    /* Resume monotonic playback after generation jump: markers in (t0, t1] must fire accurately */
    gen++;
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(100), gen), LNV_OK);
    {
        uint32_t before = spy.marker_fires;
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(100) + MS(165), gen), LNV_OK);
        LNV_CHECK(spy.marker_fires > before);
        LNV_CHECK(spy.last_marker_occ > MS(100) && spy.last_marker_occ <= MS(165));
    }

    /* ABSOLUTE_CLOCK speed re-anchor formula test (§5.2):
     * At t_now = 300ms (start_time = 100ms, old_speed = 1.0 -> root_t = 200ms), change speed to 2.0:
     * start_time' = 300 - (200 * 1.0) / 2.0 = 200ms.
     * - Next sample at t_now = 300ms stays at root_t = 200ms (zero jump).
     * - Subsequent generation+1 jump to t = 450ms evaluates (450 - 200) * 2.0 = 500ms! */
    gen++;
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(300), gen), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_time_ns(f.drv, tl), MS(200));
    LNV_CHECK_EQ_INT(lnv_timeline_set_speed(f.drv, tl, 2.0f), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(300), gen), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_time_ns(f.drv, tl), MS(200));
    gen++;
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, MS(450), gen), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_time_ns(f.drv, tl), MS(500));

    lnv_timeline_destroy(f.drv, tl);
    lnv_storyboard_release(sb);
    tl_fx_destroy(&f);
}

/* ---- 4. Markers: order, reverse, cycle coalescing, newest-256 truncation -------------------- */

typedef struct MarkerLog {
    LnvTimelineMarkerEvent evs[300];
    uint32_t count;
} MarkerLog;

static void marker_log_cb(const LnvTimelineMarkerEvent *ev, void *user)
{
    MarkerLog *l = (MarkerLog *)user;
    if (l->count < 300u) l->evs[l->count] = *ev;
    l->count++;
}

static void test_timeline_markers_order_reverse_coalesce_truncate(void)
{
    TlFixture f;
    tl_fx_init(&f);

    /* 4a. Parallel order + REVERSE (D - t_m, LNV_TIMELINE_MARKER_REVERSE) */
    {
        LnvStoryboardBuilder *b = NULL;
        LnvTimelineGroupDesc gd;
        LnvTimelineMarkerDesc md;
        LnvStoryboard *sb = NULL;
        LnvTimelineDesc d;
        LnvTimeline tl = {0};
        MarkerLog log;
        uint32_t g_rev = 0, g_fwd = 0;

        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);

        tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
        gd.min_duration_ns = MS(100);
        gd.direction = LNV_ANIM_DIR_REVERSE;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_rev), LNV_OK);

        tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
        gd.min_duration_ns = MS(100);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_fwd), LNV_OK);

        /* g_rev marker at t_m = 30ms -> occurs at D - 30 = 70ms with REVERSE flag */
        tl_init_marker(&md, g_rev, MS(30), 1u, "rev30", 11u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
        /* g_fwd markers at 70ms (tie with rev30 -> marker_index order!) and 20ms */
        tl_init_marker(&md, g_fwd, MS(70), 2u, "fwd70", 22u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
        tl_init_marker(&md, g_fwd, MS(20), 3u, "fwd20", 33u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
        lnv_storyboard_builder_destroy(b);

        memset(&log, 0, sizeof(log));
        tl_init_desc(&d);
        d.on_marker = marker_log_cb;
        d.user = &log;
        LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 0), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(100)), LNV_OK);

        LNV_CHECK_EQ_INT(log.count, 3u);
        LNV_CHECK_EQ_INT(log.evs[0].marker_id, 3u);
        LNV_CHECK_EQ_INT(log.evs[0].occurrence_time_ns, MS(20));
        LNV_CHECK_EQ_INT(log.evs[0].flags, 0u);
        LNV_CHECK_EQ_INT(log.evs[1].marker_id, 1u);
        LNV_CHECK_EQ_INT(log.evs[1].occurrence_time_ns, MS(70));
        LNV_CHECK((log.evs[1].flags & LNV_TIMELINE_MARKER_REVERSE) != 0u);
        LNV_CHECK_EQ_INT(log.evs[2].marker_id, 2u);
        LNV_CHECK_EQ_INT(log.evs[2].occurrence_time_ns, MS(70));
        LNV_CHECK_EQ_INT(log.evs[2].flags, 0u);

        lnv_timeline_destroy(f.drv, tl);
        lnv_storyboard_release(sb);
    }

    /* 4b. High-frequency repeating group crossing 100 cycles in 1 step -> COALESCED + exact dropped_count */
    {
        LnvStoryboardBuilder *b = NULL;
        LnvTimelineGroupDesc gd;
        LnvTimelineMarkerDesc md;
        LnvStoryboard *sb = NULL;
        LnvTimelineDesc d;
        LnvTimeline tl = {0};
        MarkerLog log;
        uint32_t g_rep = 0;

        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
        tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
        gd.min_duration_ns = MS(10);
        gd.repeat_count = LNV_ANIM_REPEAT_INFINITE;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_rep), LNV_OK);

        tl_init_marker(&md, g_rep, MS(2), 10u, "a", 1u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
        tl_init_marker(&md, g_rep, MS(7), 20u, "b", 2u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
        lnv_storyboard_builder_destroy(b);

        memset(&log, 0, sizeof(log));
        tl_init_desc(&d);
        d.on_marker = marker_log_cb;
        d.user = &log;
        LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);

        /* Jump 0 -> 1000 ms (from current UI clock MS(100) to MS(1100)): 100 complete cycles
         * (iter 0..99, 2 markers/cycle = 200 total). Expect ONLY final iter 99 (992ms, 997ms)
         * + dropped_count == 198 (99 * 2). */
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(1100)), LNV_OK);
        LNV_CHECK_EQ_INT(log.count, 2u);
        LNV_CHECK_EQ_INT(log.evs[0].occurrence_time_ns, MS(992));
        LNV_CHECK_EQ_INT(log.evs[0].iteration, 99u);
        LNV_CHECK((log.evs[0].flags & LNV_TIMELINE_MARKER_COALESCED) != 0u);
        LNV_CHECK_EQ_INT(log.evs[0].dropped_count, 198u);
        LNV_CHECK_EQ_INT(log.evs[1].occurrence_time_ns, MS(997));
        LNV_CHECK_EQ_INT(log.evs[1].iteration, 99u);
        LNV_CHECK((log.evs[1].flags & LNV_TIMELINE_MARKER_COALESCED) != 0u);

        lnv_timeline_destroy(f.drv, tl);
        lnv_storyboard_release(sb);
    }

    /* 4c. > 256 parallel markers in a single step -> keeps NEWEST 256 in ascending order + TRUNCATED */
    {
        LnvStoryboardBuilder *b = NULL;
        LnvTimelineMarkerDesc md;
        LnvStoryboard *sb = NULL;
        LnvTimelineDesc d;
        LnvTimeline tl = {0};
        MarkerLog log;
        uint32_t i;

        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
        for (i = 0u; i < 400u; ++i) {
            tl_init_marker(&md, LNV_TIMELINE_GROUP_ROOT, MS((int64_t)(i + 1u)), 5000u + i, "p", i);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
        }
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
        lnv_storyboard_builder_destroy(b);

        memset(&log, 0, sizeof(log));
        tl_init_desc(&d);
        d.on_marker = marker_log_cb;
        d.user = &log;
        LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(1600)), LNV_OK);

        LNV_CHECK_EQ_INT(log.count, LNV_TIMELINE_MAX_MARKERS_PER_STEP);
        LNV_CHECK((log.evs[0].flags & LNV_TIMELINE_MARKER_TRUNCATED) != 0u);
        LNV_CHECK_EQ_INT(log.evs[0].dropped_count, 144u);
        /* Oldest kept must be index 144 (t=145ms), newest must be index 399 (t=400ms), strictly ascending */
        LNV_CHECK_EQ_INT(log.evs[0].marker_index, 144u);
        LNV_CHECK_EQ_INT(log.evs[0].occurrence_time_ns, MS(145));
        LNV_CHECK_EQ_INT(log.evs[255].marker_index, 399u);
        LNV_CHECK_EQ_INT(log.evs[255].occurrence_time_ns, MS(400));
        for (i = 1u; i < 256u; ++i) {
            LNV_CHECK(log.evs[i].occurrence_time_ns > log.evs[i - 1u].occurrence_time_ns);
        }

        lnv_timeline_destroy(f.drv, tl);
        lnv_storyboard_release(sb);
    }

    tl_fx_destroy(&f);
}

/* ---- 5. 10,000-frame steady-state zero heap allocation -------------------------------------- */

static void noop_track_cb(const LnvTimelineTrackEvent *ev, void *user) { (void)ev; (void)user; }
static void noop_marker_cb(const LnvTimelineMarkerEvent *ev, void *user) { (void)ev; (void)user; }
static void noop_state_cb(const LnvTimelineStateEvent *ev, void *user) { (void)ev; (void)user; }

static void test_timeline_steady_state_zero_alloc(void)
{
    TlFixture f;
    LnvStoryboardBuilder *b = NULL;
    LnvTimelineGroupDesc gd;
    LnvTimelineTrackDesc td;
    LnvTimelineMarkerDesc md;
    LnvStoryboard *sb_loop = NULL;
    LnvStoryboard *sb_short = NULL;
    LnvTimelineDesc d;
    LnvTimeline tl_loop = {0}, tl_short = {0};
    LnvAllocStats before, after;
    uint32_t g_rep = 0, i;
    uint64_t tmap[4] = { 10u, 10u, 20u, 30u };
    int64_t t_ns = 0;

    tl_fx_init(&f);

    /* Looping storyboard with cross-slot arbitration + high-freq coalescing + >256 markers */
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
    tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    gd.min_duration_ns = MS(10);
    gd.repeat_count = LNV_ANIM_REPEAT_INFINITE;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_rep), LNV_OK);
    for (i = 0u; i < 4u; ++i) {
        tl_init_track_f32(&td, g_rep, i, 1u, 0.0f, 1.0f, 0, MS(10));
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    }
    for (i = 0u; i < 300u; ++i) {
        tl_init_marker(&md, g_rep, (int64_t)(i * 10000u), i, "k", i);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb_loop), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    /* Short finite storyboard for AUTO_DESTROY handle & state-block pool reuse */
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
    for (i = 0u; i < 4u; ++i) {
        tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, i, 2u, 0.0f, 1.0f, 0, MS(32));
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    }
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb_short), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    /* Warmup: allocate handle table slots, scratch, and pooled TimelineStateBlocks */
    tl_init_desc(&d);
    d.target_ids = tmap;
    d.target_id_count = 4u;
    d.on_track_update = noop_track_cb;
    d.on_marker = noop_marker_cb;
    d.on_complete = noop_state_cb;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb_loop, &d, &tl_loop), LNV_OK);
    d.flags = LNV_ANIM_AUTO_DESTROY;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb_short, &d, &tl_short), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 0), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(50)), LNV_OK); /* auto-destroys tl_short */
    LNV_CHECK_EQ_INT(lnv_anim_driver_timeline_count(f.drv), 1u);

    /* Measure 10,000 steady-state frames: MUST perform strictly 0 heap allocations! */
    lnv_tracking_allocator_stats(&f.tracker, &before);
    t_ns = MS(50);
    for (i = 0u; i < 10000u; ++i) {
        if ((i % 4u) == 0u) {
            LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb_short, &d, &tl_short), LNV_OK);
        }
        t_ns += MS(16); /* crosses >1 cycle of 10ms group -> coalescing + 300-marker truncation */
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, t_ns), LNV_OK);
        if ((i % 100u) == 50u) {
            LNV_CHECK_EQ_INT(lnv_timeline_seek(f.drv, tl_loop, MS(25), LNV_TIMELINE_SEEK_SUPPRESS_MARKERS),
                             LNV_OK);
        }
    }
    lnv_tracking_allocator_stats(&f.tracker, &after);
    LNV_CHECK_EQ_INT(after.total_count, before.total_count);

    lnv_timeline_destroy(f.drv, tl_loop);
    lnv_storyboard_release(sb_loop);
    lnv_storyboard_release(sb_short);
    tl_fx_destroy(&f);
}

/* ---- 6. Reentrancy, EXTERNAL_SYNC, reduced_motion, scheduling, limits & TSan ---------------- */

#if defined(LNV_DEBUG)
static jmp_buf g_tl_panic_jmp;
static volatile int g_tl_panic_hits = 0;
static void tl_test_panic_handler(const char *file, int line, const char *message, void *user)
{
    (void)file; (void)line; (void)message; (void)user;
    g_tl_panic_hits++;
    longjmp(g_tl_panic_jmp, 1);
}
#endif

typedef struct TlReent {
    LnvAnimDriver *drv;
    LnvStoryboard *sb;
    LnvTimeline spawned;
    int track_hits;
    int marker_hits;
    int complete_hits;
    int cancel_hits;
    int mode; /* 0=cancel self, 1=destroy self + spawn, 2=seek self, 3=reentrant step, 4=reentrant sync */
    LnvResult err;
    LnvTimeline ext_tl;
} TlReent;

static void reent_on_track(const LnvTimelineTrackEvent *ev, void *user)
{
    TlReent *r = (TlReent *)user;
    r->track_hits++;
    if (r->track_hits == 1) {
        if (r->mode == 0) {
            LNV_CHECK_EQ_INT(lnv_timeline_cancel(r->drv, ev->timeline), LNV_OK);
        } else if (r->mode == 1) {
            LnvTimelineDesc d;
            tl_init_desc(&d);
            LNV_CHECK_EQ_INT(lnv_timeline_create(r->drv, r->sb, &d, &r->spawned), LNV_OK);
            lnv_timeline_destroy(r->drv, ev->timeline);
        } else if (r->mode == 2) {
            LNV_CHECK_EQ_INT(lnv_timeline_seek(r->drv, ev->timeline, MS(50), LNV_TIMELINE_SEEK_SUPPRESS_MARKERS),
                             LNV_OK);
        } else if (r->mode == 3) {
#if defined(LNV_DEBUG)
            if (setjmp(g_tl_panic_jmp) == 0) {
                r->err = lnv_anim_driver_step_clock(r->drv, LNV_ANIM_CLOCK_UI, MS(200), 0u);
            }
#else
            r->err = lnv_anim_driver_step_clock(r->drv, LNV_ANIM_CLOCK_UI, MS(200), 0u);
#endif
        } else if (r->mode == 4) {
#if defined(LNV_DEBUG)
            if (setjmp(g_tl_panic_jmp) == 0) {
                r->err = lnv_timeline_sync_clock(r->drv, r->ext_tl, MS(200), 0u);
            }
#else
            r->err = lnv_timeline_sync_clock(r->drv, r->ext_tl, MS(200), 0u);
#endif
        }
    }
}

static void reent_on_marker(const LnvTimelineMarkerEvent *ev, void *user)
{
    TlReent *r = (TlReent *)user;
    (void)ev;
    r->marker_hits++;
}

static void reent_on_complete(const LnvTimelineStateEvent *ev, void *user)
{
    TlReent *r = (TlReent *)user;
    (void)ev;
    r->complete_hits++;
}

static void reent_on_cancel(const LnvTimelineStateEvent *ev, void *user)
{
    TlReent *r = (TlReent *)user;
    (void)ev;
    r->cancel_hits++;
}

typedef struct TsanBuildArg {
    LnvContext *ctx;
    LnvStoryboard *sb;
    LnvResult res;
} TsanBuildArg;

static void tsan_build_worker(void *user)
{
    TsanBuildArg *a = (TsanBuildArg *)user;
    LnvStoryboardBuilder *b = NULL;
    LnvTimelineTrackDesc td;
    LnvTimelineMarkerDesc md;
    a->res = lnv_storyboard_builder_create(a->ctx, NULL, &b);
    if (a->res != LNV_OK) return;
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 10.0f, 0, MS(100));
    td.fill_mode = LNV_ANIM_FILL_BOTH;
    a->res = lnv_storyboard_builder_add_track(b, &td, NULL);
    if (a->res != LNV_OK) { lnv_storyboard_builder_destroy(b); return; }
    tl_init_marker(&md, LNV_TIMELINE_GROUP_ROOT, MS(50), 7u, "mid", 77u);
    a->res = lnv_storyboard_builder_add_marker(b, &md, NULL);
    if (a->res != LNV_OK) { lnv_storyboard_builder_destroy(b); return; }
    a->res = lnv_storyboard_builder_build(b, &a->sb);
    lnv_storyboard_builder_destroy(b);
}

typedef struct TsanReadArg {
    LnvStoryboard *sb;
    int ok;
} TsanReadArg;

static void tsan_read_worker(void *user)
{
    TsanReadArg *a = (TsanReadArg *)user;
    int i;
    a->ok = 1;
    for (i = 0; i < 500; ++i) {
        LnvTimelineTrackPhase ph = 0;
        LnvAnimValue val;
        LnvTimelineMarkerInfo mi;
        lnv_storyboard_retain(a->sb);
        if (lnv_storyboard_sample_track(a->sb, 0u, MS(i % 100), &ph, &val) != LNV_OK) a->ok = 0;
        if (lnv_storyboard_marker_info(a->sb, 0u, &mi) != LNV_OK) a->ok = 0;
        lnv_storyboard_release(a->sb);
    }
    lnv_storyboard_release(a->sb); /* drop thread's own ref */
}

static void test_timeline_reentrancy_extsync_reduced_limits_tsan(void)
{
    TlFixture f;
    LnvStoryboardBuilder *b = NULL;
    LnvTimelineTrackDesc td;
    LnvTimelineMarkerDesc md;
    LnvStoryboard *sb = NULL;
    LnvStoryboard *sb_inf = NULL;

    tl_fx_init(&f);

    /* Common 2-track, 2-marker finite storyboard (100ms) */
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 10.0f, 0, MS(100));
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 1u, 2u, 0.0f, 20.0f, 0, MS(100));
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    tl_init_marker(&md, LNV_TIMELINE_GROUP_ROOT, MS(30), 1u, "m1", 1u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    tl_init_marker(&md, LNV_TIMELINE_GROUP_ROOT, MS(80), 2u, "m2", 2u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    /* Infinite storyboard */
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
    tl_init_track_f32(&td, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 10.0f, 0, MS(100));
    td.repeat_count = LNV_ANIM_REPEAT_INFINITE;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb_inf), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    /* 6a. Callback reentrancy: cancel / destroy+spawn / seek abort stale callbacks */
    {
        int mode;
        for (mode = 0; mode <= 2; ++mode) {
            TlReent r;
            LnvTimelineDesc d;
            LnvTimeline tl = {0};
            memset(&r, 0, sizeof(r));
            r.drv = f.drv;
            r.sb = sb;
            r.mode = mode;

            tl_init_desc(&d);
            d.on_track_update = reent_on_track;
            d.on_marker = reent_on_marker;
            d.on_complete = reent_on_complete;
            d.on_cancel = reent_on_cancel;
            d.user = &r;
            LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 0), LNV_OK);

            if (mode == 0) {
                /* Cancelled in track 0 callback: track 1, markers, complete must NOT fire! */
                LNV_CHECK_EQ_INT(r.track_hits, 1);
                LNV_CHECK_EQ_INT(r.cancel_hits, 1);
                LNV_CHECK_EQ_INT(r.marker_hits, 0);
                LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_CANCELLED);
                lnv_timeline_destroy(f.drv, tl);
            } else if (mode == 1) {
                LNV_CHECK_EQ_INT(r.track_hits, 1);
                LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_INVALID);
                LNV_CHECK(!lnv_timeline_is_null(r.spawned));
                lnv_timeline_destroy(f.drv, r.spawned);
            } else if (mode == 2) {
                /* Seeked to 50ms inside track 0 callback: seek synchronously delivered 2 tracks,
                 * outer loop aborted so total hits = 1 + 2 = 3 (no stale outer track 1!). */
                LNV_CHECK_EQ_INT(r.track_hits, 3);
                LNV_CHECK_EQ_INT(lnv_timeline_time_ns(f.drv, tl), MS(50));
                lnv_timeline_destroy(f.drv, tl);
            }
        }
    }

    /* 6b. Forbidden reentrant step_clock / sync_clock inside callback -> PRECONDITION (+ Debug assert) */
    {
        TlReent r;
        LnvTimelineDesc d, dext;
        LnvTimeline tl = {0}, ext = {0};
        memset(&r, 0, sizeof(r));
        r.drv = f.drv;
        r.sb = sb;

        tl_init_desc(&dext);
        dext.flags = LNV_TIMELINE_EXTERNAL_SYNC;
        LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &dext, &ext), LNV_OK);
        r.ext_tl = ext;

        tl_init_desc(&d);
        d.on_track_update = reent_on_track;
        d.user = &r;
        LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);

        r.mode = 3;
        r.track_hits = 0;
        r.err = LNV_OK;
#if defined(LNV_DEBUG)
        g_tl_panic_hits = 0;
        lnv_set_panic_handler(tl_test_panic_handler, NULL);
#endif
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(10)), LNV_OK);
#if defined(LNV_DEBUG)
        lnv_set_panic_handler(NULL, NULL);
        LNV_CHECK(g_tl_panic_hits >= 1);
#else
        LNV_CHECK_EQ_INT(r.err, LNV_ERR_PRECONDITION);
#endif

        r.mode = 4;
        r.track_hits = 0;
        r.err = LNV_OK;
#if defined(LNV_DEBUG)
        g_tl_panic_hits = 0;
        lnv_set_panic_handler(tl_test_panic_handler, NULL);
#endif
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(20)), LNV_OK);
#if defined(LNV_DEBUG)
        lnv_set_panic_handler(NULL, NULL);
        LNV_CHECK(g_tl_panic_hits >= 1);
#else
        LNV_CHECK_EQ_INT(r.err, LNV_ERR_PRECONDITION);
#endif
        lnv_timeline_destroy(f.drv, tl);
        lnv_timeline_destroy(f.drv, ext);
    }

    /* 6c. EXTERNAL_SYNC isolation & scheduling (is_active / next_deadline_ns) */
    {
        LnvAnimDriver *drv = NULL;
        LnvTimelineDesc d_ext, d_norm, d_delay;
        LnvTimeline tl_ext = {0}, tl_norm = {0}, tl_delay = {0};
        MarkerLog log_ext;

        LNV_CHECK_EQ_INT(lnv_anim_driver_create(f.ctx, NULL, &drv), LNV_OK);
        memset(&log_ext, 0, sizeof(log_ext));
        tl_init_desc(&d_ext);
        d_ext.flags = LNV_TIMELINE_EXTERNAL_SYNC;
        d_ext.on_marker = marker_log_cb;
        d_ext.user = &log_ext;
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb, &d_ext, &tl_ext), LNV_OK);

        /* EXTERNAL_SYNC excluded from is_active & next_deadline_ns on ALL clock slots */
        LNV_CHECK(!lnv_anim_driver_is_active(drv, LNV_ANIM_CLOCK_UI));
        LNV_CHECK(!lnv_anim_driver_is_active(drv, LNV_ANIM_CLOCK_MANUAL));
        LNV_CHECK_EQ_INT(lnv_anim_driver_next_deadline_ns(drv, LNV_ANIM_CLOCK_UI), INT64_MAX);
        LNV_CHECK_EQ_INT(lnv_anim_driver_next_deadline_ns(drv, LNV_ANIM_CLOCK_MANUAL), INT64_MAX);

        /* step_clock on UI/MANUAL does NOT advance EXTERNAL_SYNC */
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(drv, LNV_ANIM_CLOCK_UI, MS(100), 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(drv, LNV_ANIM_CLOCK_MANUAL, MS(100), 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_time_ns(drv, tl_ext), 0);
        LNV_CHECK_EQ_INT(log_ext.count, 0u);

        /* sync_clock drives EXTERNAL_SYNC */
        LNV_CHECK_EQ_INT(lnv_timeline_sync_clock(drv, tl_ext, MS(0), 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_sync_clock(drv, tl_ext, MS(50), 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_time_ns(drv, tl_ext), MS(50));
        LNV_CHECK_EQ_INT(log_ext.count, 1u);
        LNV_CHECK_EQ_INT(log_ext.evs[0].marker_id, 1u);

        /* Non-EXTERNAL_SYNC timeline calling sync_clock returns LNV_ERR_PRECONDITION */
        tl_init_desc(&d_norm);
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb, &d_norm, &tl_norm), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_sync_clock(drv, tl_norm, MS(10), 0u), LNV_ERR_PRECONDITION);
        LNV_CHECK(lnv_anim_driver_is_active(drv, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_EQ_INT(lnv_timeline_pause(drv, tl_norm), LNV_OK);
        LNV_CHECK(!lnv_anim_driver_is_active(drv, LNV_ANIM_CLOCK_UI));

        /* DELAYED timeline reports exact next_deadline_ns */
        tl_init_desc(&d_delay);
        d_delay.delay_ns = MS(250);
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb, &d_delay, &tl_delay), LNV_OK);
        LNV_CHECK(!lnv_anim_driver_is_active(drv, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_EQ_INT(lnv_anim_driver_next_deadline_ns(drv, LNV_ANIM_CLOCK_UI), MS(100) + MS(250));

        lnv_anim_driver_destroy(drv);
    }

    /* 6d. reduced_motion: non-ESSENTIAL finite fires remaining markers then on_complete;
     *     ESSENTIAL advances normally; infinite non-ESSENTIAL freezes at t=0 & is_active==false */
    {
        LnvAnimDriver *drv = NULL;
        LnvTimelineDesc d;
        LnvTimeline tl_fin = {0}, tl_ess = {0}, tl_inf = {0};
        MarkerLog log_fin, log_ess;
        TlReent st_fin;

        LNV_CHECK_EQ_INT(lnv_anim_driver_create(f.ctx, NULL, &drv), LNV_OK);
        lnv_anim_driver_set_reduced_motion(drv, true);

        memset(&log_fin, 0, sizeof(log_fin));
        memset(&log_ess, 0, sizeof(log_ess));
        memset(&st_fin, 0, sizeof(st_fin));

        tl_init_desc(&d);
        d.on_marker = marker_log_cb;
        d.on_complete = reent_on_complete;
        d.user = &log_fin;
        /* Separate state callback via small wrapper? Just check state == FINISHED + markers */
        d.on_complete = NULL;
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb, &d, &tl_fin), LNV_OK);

        d.flags = LNV_ANIM_ESSENTIAL;
        d.user = &log_ess;
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb, &d, &tl_ess), LNV_OK);

        tl_init_desc(&d);
        LNV_CHECK_EQ_INT(lnv_timeline_create(drv, sb_inf, &d, &tl_inf), LNV_OK);
        /* Infinite non-essential under reduced_motion does NOT count as active */
        LNV_CHECK_EQ_INT(lnv_timeline_pause(drv, tl_fin), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_pause(drv, tl_ess), LNV_OK);
        LNV_CHECK(!lnv_anim_driver_is_active(drv, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_EQ_INT(lnv_timeline_resume(drv, tl_fin), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_resume(drv, tl_ess), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_anim_driver_step(drv, MS(10)), LNV_OK);
        /* tl_fin jumped directly to end (100ms) and fired BOTH remaining markers (30ms, 80ms) in order! */
        LNV_CHECK_EQ_INT(lnv_timeline_state(drv, tl_fin), LNV_ANIM_STATE_FINISHED);
        LNV_CHECK_EQ_INT(lnv_timeline_time_ns(drv, tl_fin), MS(100));
        LNV_CHECK_EQ_INT(log_fin.count, 2u);
        LNV_CHECK_EQ_INT(log_fin.evs[0].marker_id, 1u);
        LNV_CHECK_EQ_INT(log_fin.evs[1].marker_id, 2u);

        /* tl_ess is still RUNNING at t=0 on first sample, then advances to 10ms on next */
        LNV_CHECK_EQ_INT(lnv_timeline_state(drv, tl_ess), LNV_ANIM_STATE_RUNNING);
        LNV_CHECK_EQ_INT(log_ess.count, 0u);

        /* tl_inf frozen at t = 0 */
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(drv, MS(50)), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_time_ns(drv, tl_inf), 0);
        LNV_CHECK_EQ_INT(lnv_timeline_time_ns(drv, tl_ess), MS(40));
        LNV_CHECK_EQ_INT(log_ess.count, 1u);

        /* finish on infinite storyboard -> LNV_ERR_PRECONDITION */
        LNV_CHECK_EQ_INT(lnv_timeline_finish(drv, tl_inf), LNV_ERR_PRECONDITION);

        lnv_anim_driver_destroy(drv);
    }

    /* 6e. Hard limits & invalid inputs */
    {
        LnvStoryboardBuilder *lb = NULL;
        LnvStoryboard *lsb = NULL;
        LnvTimelineGroupDesc gd;
        LnvTimelineTrackDesc tdesc;
        LnvTimelineMarkerDesc mdesc;
        uint32_t parent = LNV_TIMELINE_GROUP_ROOT, gid = 0, i;

        /* Depth > 16 */
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &lb), LNV_OK);
        for (i = 0u; i < LNV_TIMELINE_MAX_DEPTH; ++i) {
            tl_init_group_desc(&gd, parent, LNV_TIMELINE_GROUP_PARALLEL);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(lb, &gd, &gid), LNV_OK);
            parent = gid;
        }
        tl_init_group_desc(&gd, parent, LNV_TIMELINE_GROUP_PARALLEL);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(lb, &gd, &gid), LNV_ERR_LIMIT_EXCEEDED);
        lnv_storyboard_builder_destroy(lb);

        /* Groups > 256 */
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &lb), LNV_OK);
        for (i = 1u; i < LNV_TIMELINE_MAX_GROUPS; ++i) {
            tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(lb, &gd, &gid), LNV_OK);
        }
        tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(lb, &gd, &gid), LNV_ERR_LIMIT_EXCEEDED);
        lnv_storyboard_builder_destroy(lb);

        /* Tracks > 4096 & Markers > 4096 & Marker name > 128 B & invalid UTF-8 */
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &lb), LNV_OK);
        for (i = 0u; i < LNV_TIMELINE_MAX_TRACKS; ++i) {
            tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 1.0f, 0, MS(10));
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_OK);
        }
        tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 1.0f, 0, MS(10));
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_ERR_LIMIT_EXCEEDED);

        {
            char long_name[LNV_TIMELINE_MAX_MARKER_NAME_LEN + 2u];
            const char bad_utf8[3] = "\xFF\xFE";
            memset(long_name, 'a', LNV_TIMELINE_MAX_MARKER_NAME_LEN + 1u);
            long_name[LNV_TIMELINE_MAX_MARKER_NAME_LEN + 1u] = '\0';
            tl_init_marker(&mdesc, LNV_TIMELINE_GROUP_ROOT, 0, 1u, long_name, 0u);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(lb, &mdesc, NULL), LNV_ERR_LIMIT_EXCEEDED);
            tl_init_marker(&mdesc, LNV_TIMELINE_GROUP_ROOT, 0, 1u, bad_utf8, 0u);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(lb, &mdesc, NULL), LNV_ERR_INVALID_ARGUMENT);
        }
        for (i = 0u; i < LNV_TIMELINE_MAX_MARKERS; ++i) {
            tl_init_marker(&mdesc, LNV_TIMELINE_GROUP_ROOT, 0, i, "ok", 0u);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(lb, &mdesc, NULL), LNV_OK);
        }
        tl_init_marker(&mdesc, LNV_TIMELINE_GROUP_ROOT, 0, 9999u, "over", 0u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(lb, &mdesc, NULL), LNV_ERR_LIMIT_EXCEEDED);
        lnv_storyboard_builder_destroy(lb);

        /* Non-last infinite child in SERIAL -> INVALID_ARGUMENT */
        {
            LnvStoryboardBuilderDesc bd;
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.root_kind = LNV_TIMELINE_GROUP_SERIAL;
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, &bd, &lb), LNV_OK);
            tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 1.0f, 0, MS(10));
            tdesc.repeat_count = LNV_ANIM_REPEAT_INFINITE;
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_OK);
            tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 1u, 1u, 0.0f, 1.0f, 0, MS(10));
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(lb, &lsb), LNV_ERR_INVALID_ARGUMENT);
            lnv_storyboard_builder_destroy(lb);
        }

        /* Repeating/reversing an infinite group -> INVALID_ARGUMENT */
        {
            LnvStoryboardBuilderDesc bd;
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.root_repeat_count = 1u;
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, &bd, &lb), LNV_OK);
            tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 1.0f, 0, MS(10));
            tdesc.repeat_count = LNV_ANIM_REPEAT_INFINITE;
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(lb, &lsb), LNV_ERR_INVALID_ARGUMENT);
            lnv_storyboard_builder_destroy(lb);
        }

        /* 0-duration infinite repeat -> INVALID_ARGUMENT */
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &lb), LNV_OK);
        tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 1.0f, 0, 0);
        tdesc.repeat_count = LNV_ANIM_REPEAT_INFINITE;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(lb, &lsb), LNV_ERR_INVALID_ARGUMENT);
        lnv_storyboard_builder_destroy(lb);

        /* Duration overflow -> LIMIT_EXCEEDED */
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &lb), LNV_OK);
        tl_init_track_f32(&tdesc, LNV_TIMELINE_GROUP_ROOT, 0u, 1u, 0.0f, 1.0f, 0, INT64_MAX / 4);
        tdesc.repeat_count = 10u;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(lb, &tdesc, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(lb, &lsb), LNV_ERR_LIMIT_EXCEEDED);
        lnv_storyboard_builder_destroy(lb);

        /* LNV_ANIM_SPRING flag rejected on LnvTimelineCreate */
        {
            LnvTimelineDesc bad;
            LnvTimeline tl = {0};
            tl_init_desc(&bad);
            bad.flags = LNV_ANIM_SPRING;
            LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &bad, &tl), LNV_ERR_INVALID_ARGUMENT);
        }
    }

    /* 6f. Cross-thread build + owner-thread playback + 4-thread concurrent retain/sample/release (TSan) */
    {
        LnvContext *mt_ctx = NULL;
        LnvAnimDriver *mt_drv = NULL;
        LnvThread *build_th = NULL;
        LnvThread *readers[4] = {0};
        TsanBuildArg barg;
        TsanReadArg rargs[4];
        LnvTimelineDesc d;
        LnvTimeline tl = {0};
        int ti;

        /* Use default system allocator (thread-safe per RFC-0016 §1.2) */
        LNV_CHECK_EQ_INT(lnv_context_create(NULL, &mt_ctx), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_create(mt_ctx, NULL, &mt_drv), LNV_OK);

        memset(&barg, 0, sizeof(barg));
        barg.ctx = mt_ctx;
        LNV_CHECK_EQ_INT(lnv_thread_create(lnv_default_allocator(), tsan_build_worker, &barg, "sb-build",
                                           &build_th),
                         LNV_OK);
        lnv_thread_join(build_th);
        LNV_CHECK_EQ_INT(barg.res, LNV_OK);
        LNV_CHECK(barg.sb != NULL);

        tl_init_desc(&d);
        LNV_CHECK_EQ_INT(lnv_timeline_create(mt_drv, barg.sb, &d, &tl), LNV_OK);

        for (ti = 0; ti < 4; ++ti) {
            lnv_storyboard_retain(barg.sb);
            rargs[ti].sb = barg.sb;
            rargs[ti].ok = 0;
            LNV_CHECK_EQ_INT(lnv_thread_create(lnv_default_allocator(), tsan_read_worker, &rargs[ti],
                                               "sb-read", &readers[ti]),
                             LNV_OK);
        }
        for (ti = 0; ti < 50; ++ti) {
            LNV_CHECK_EQ_INT(lnv_anim_driver_step(mt_drv, MS(ti * 2)), LNV_OK);
        }
        for (ti = 0; ti < 4; ++ti) {
            lnv_thread_join(readers[ti]);
            LNV_CHECK_EQ_INT(rargs[ti].ok, 1);
        }

        lnv_timeline_destroy(mt_drv, tl);
        lnv_storyboard_release(barg.sb);
        lnv_anim_driver_destroy(mt_drv);
        LNV_CHECK_EQ_INT(lnv_context_live_objects(mt_ctx), 0u);
        lnv_context_destroy(mt_ctx);
    }

    lnv_storyboard_release(sb);
    lnv_storyboard_release(sb_inf);
    tl_fx_destroy(&f);
}

/* ---- T5-QA-01 regression tests (docs/security/2026-12-14-gemini-triage-audio-media.md) ---------- */

/* Root PARALLEL storyboard: a 100 ms padding group plus a 0-duration group `g0` at offset 50 ms with
   `rep0` repeats. If `rep1` is not UINT32_MAX, `g0` holds a 0-duration child group with `rep1` repeats
   that owns the marker; otherwise the marker sits in `g0` itself. */
static LnvStoryboard *qa_zero_dur_sb_(LnvContext *ctx, uint32_t rep0, uint32_t rep1)
{
    LnvStoryboardBuilder *b = NULL;
    LnvTimelineGroupDesc gd;
    LnvTimelineMarkerDesc md;
    LnvStoryboard *sb = NULL;
    uint32_t g_pad = 0, g0 = 0, g1 = 0;

    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(ctx, NULL, &b), LNV_OK);
    tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    gd.min_duration_ns = MS(100);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_pad), LNV_OK);
    tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    gd.offset_ns = MS(50);
    gd.repeat_count = rep0;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g0), LNV_OK);
    if (rep1 != UINT32_MAX) {
        tl_init_group_desc(&gd, g0, LNV_TIMELINE_GROUP_PARALLEL);
        gd.repeat_count = rep1;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g1), LNV_OK);
        tl_init_marker(&md, g1, 0, 7u, "z", 0u);
    } else {
        tl_init_marker(&md, g0, 0, 7u, "z", 0u);
    }
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
    lnv_storyboard_builder_destroy(b);
    return sb;
}

/* [13#6] Every cycle of a 0-duration repeating group happens at the same instant, so a step that
   reaches that instant passes all of them: cycle coalescing (RFC-0016 §6.2.2) must apply instead of
   visiting each cycle (repeat_count up to 0xFFFFFFFE per group, nested up to 16 levels). */
static void test_timeline_qa_zero_duration_group_repeat_bounded(void)
{
    TlFixture f;
    LnvStoryboard *sb;
    LnvTimelineDesc d;
    LnvTimeline tl = {0};
    MarkerLog log;

    tl_fx_init(&f);

    /* 1000 cycles of one marker: only the last cycle fires, the other 999 are counted as dropped. */
    sb = qa_zero_dur_sb_(f.ctx, 999u, UINT32_MAX);
    memset(&log, 0, sizeof(log));
    tl_init_desc(&d);
    d.on_marker = marker_log_cb;
    d.user = &log;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 0), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(100)), LNV_OK);
    LNV_CHECK_EQ_INT(log.count, 1u);
    LNV_CHECK_EQ_INT(log.evs[0].iteration, 999u);
    LNV_CHECK_EQ_INT(log.evs[0].occurrence_time_ns, MS(50));
    LNV_CHECK((log.evs[0].flags & LNV_TIMELINE_MARKER_COALESCED) != 0u);
    LNV_CHECK_EQ_INT(log.evs[0].dropped_count, 999u);
    lnv_timeline_destroy(f.drv, tl);
    lnv_storyboard_release(sb);

    /* Maximum finite repeat counts, nested: must finish at once (before the fix: ~1.8e19 visits). */
    sb = qa_zero_dur_sb_(f.ctx, 0xFFFFFFFEu, 0xFFFFFFFEu);
    memset(&log, 0, sizeof(log));
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(200)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(300)), LNV_OK);
    LNV_CHECK_EQ_INT(log.count, 1u);
    LNV_CHECK_EQ_INT(log.evs[0].iteration, 0xFFFFFFFEu);
    LNV_CHECK_EQ_INT(log.evs[0].occurrence_time_ns, MS(50));
    LNV_CHECK((log.evs[0].flags & LNV_TIMELINE_MARKER_COALESCED) != 0u);
    LNV_CHECK_EQ_INT(log.evs[0].dropped_count, UINT32_MAX);
    lnv_timeline_destroy(f.drv, tl);
    lnv_storyboard_release(sb);

    tl_fx_destroy(&f);
}

/* [13#9] next_deadline_ns must saturate at INT64_MAX instead of converting an out-of-range double or
   overflowing a signed addition (UB) for extreme but accepted delay / speed / start_time values. */
static void test_timeline_qa_deadline_saturates(void)
{
    TlFixture f;
    LnvAnimDesc ad;
    LnvAnim a = {0};
    LnvStoryboard *sb;
    LnvTimelineDesc d;
    LnvTimeline tl = {0};

    tl_fx_init(&f);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(1)), LNV_OK);

    /* LnvAnim, relative clock: delay INT64_MAX at half speed -> wall delay ~1.8e19 ns. */
    memset(&ad, 0, sizeof(ad));
    ad.size = (uint32_t)sizeof(ad);
    ad.from = lnv_anim_value_f32(0.0f);
    ad.to = lnv_anim_value_f32(1.0f);
    ad.duration_ns = MS(100);
    ad.delay_ns = INT64_MAX;
    ad.speed = 0.5f;
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &ad, &a), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_DELAYED);
    LNV_CHECK(lnv_anim_driver_next_deadline_ns(f.drv, LNV_ANIM_CLOCK_UI) == INT64_MAX);
    lnv_anim_destroy(f.drv, a);

    /* LnvAnim, absolute clock: start_time_ns + delay exceeds INT64_MAX. */
    ad.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    ad.speed = 1.0f;
    ad.delay_ns = MS(10);
    ad.start_time_ns = INT64_MAX - MS(1);
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &ad, &a), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_DELAYED);
    LNV_CHECK(lnv_anim_driver_next_deadline_ns(f.drv, LNV_ANIM_CLOCK_UI) == INT64_MAX);
    lnv_anim_destroy(f.drv, a);

    /* LnvTimeline, relative and absolute clock: same two cases. */
    sb = qa_zero_dur_sb_(f.ctx, 0u, UINT32_MAX);
    tl_init_desc(&d);
    d.delay_ns = INT64_MAX;
    d.speed = 0.25f;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_DELAYED);
    LNV_CHECK(lnv_anim_driver_next_deadline_ns(f.drv, LNV_ANIM_CLOCK_UI) == INT64_MAX);
    lnv_timeline_destroy(f.drv, tl);

    tl_init_desc(&d);
    d.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    d.delay_ns = MS(10);
    d.start_time_ns = INT64_MAX - MS(1);
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_DELAYED);
    LNV_CHECK(lnv_anim_driver_next_deadline_ns(f.drv, LNV_ANIM_CLOCK_UI) == INT64_MAX);
    lnv_timeline_destroy(f.drv, tl);

    lnv_storyboard_release(sb);
    tl_fx_destroy(&f);
}

/* [13#10] A very large (finite, accepted) speed scales elapsed time past the int64 range: the root time
   must saturate instead of wrapping to a negative value (timeline falling back to DELAYED), and the
   LnvAnim iteration index must not be converted out of range (UB). */
static void test_timeline_qa_huge_speed_saturates(void)
{
    TlFixture f;
    LnvAnimDesc ad;
    LnvAnim a = {0};
    LnvStoryboard *sb;
    LnvStoryboardBuilder *b = NULL;
    LnvTimelineGroupDesc gd;
    LnvTimelineMarkerDesc md;
    LnvTimelineDesc d;
    LnvTimeline tl = {0};
    MarkerLog log;
    uint32_t g_rep = 0;

    tl_fx_init(&f);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(1)), LNV_OK);

    /* LnvAnim repeating forever at 1e30x. */
    memset(&ad, 0, sizeof(ad));
    ad.size = (uint32_t)sizeof(ad);
    ad.from = lnv_anim_value_f32(0.0f);
    ad.to = lnv_anim_value_f32(1.0f);
    ad.duration_ns = MS(100);
    ad.repeat_count = LNV_ANIM_REPEAT_INFINITE;
    ad.direction = LNV_ANIM_DIR_ALTERNATE;
    ad.speed = 1e30f;
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &ad, &a), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(2)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_RUNNING);
    lnv_anim_destroy(f.drv, a);

    /* Finite 100 ms storyboard at 1e30x, relative and absolute clock: one step finishes it. */
    sb = qa_zero_dur_sb_(f.ctx, 0u, UINT32_MAX);
    tl_init_desc(&d);
    d.speed = 1e30f;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(3)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_FINISHED);
    LNV_CHECK_EQ_INT(lnv_timeline_time_ns(f.drv, tl), MS(100));
    lnv_timeline_destroy(f.drv, tl);

    tl_init_desc(&d);
    d.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    d.start_time_ns = MS(3);
    d.speed = 1e30f;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(4)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_FINISHED);
    lnv_timeline_destroy(f.drv, tl);
    lnv_storyboard_release(sb);

    /* Infinite storyboard (forever-repeating 10 ms group with a marker) at 1e30x keeps RUNNING. */
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
    tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
    gd.min_duration_ns = MS(10);
    gd.repeat_count = LNV_ANIM_REPEAT_INFINITE;
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_rep), LNV_OK);
    tl_init_marker(&md, g_rep, MS(5), 1u, "m", 0u);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
    lnv_storyboard_builder_destroy(b);

    memset(&log, 0, sizeof(log));
    tl_init_desc(&d);
    d.speed = 1e30f;
    d.on_marker = marker_log_cb;
    d.user = &log;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(5)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(6)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_RUNNING);
    LNV_CHECK(lnv_timeline_time_ns(f.drv, tl) > 0);
    LNV_CHECK(lnv_anim_driver_is_active(f.drv, LNV_ANIM_CLOCK_UI));
    lnv_timeline_destroy(f.drv, tl);
    lnv_storyboard_release(sb);

    /* Same at the storyboard level: a forever-repeating group (track + marker) with group speed 1e30. */
    {
        LnvTimelineTrackDesc td;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_create(f.ctx, NULL, &b), LNV_OK);
        tl_init_group_desc(&gd, LNV_TIMELINE_GROUP_ROOT, LNV_TIMELINE_GROUP_PARALLEL);
        gd.repeat_count = LNV_ANIM_REPEAT_INFINITE;
        gd.speed = 1e30f;
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_group(b, &gd, &g_rep), LNV_OK);
        tl_init_track_f32(&td, g_rep, 0u, 1u, 0.0f, 1.0f, 0, MS(10));
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_track(b, &td, NULL), LNV_OK);
        tl_init_marker(&md, g_rep, MS(5), 1u, "m", 0u);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_add_marker(b, &md, NULL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_storyboard_builder_build(b, &sb), LNV_OK);
        lnv_storyboard_builder_destroy(b);

        memset(&log, 0, sizeof(log));
        tl_init_desc(&d);
        d.on_marker = marker_log_cb;
        d.user = &log;
        LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(7)), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(8)), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_RUNNING);
        lnv_timeline_destroy(f.drv, tl);
        lnv_storyboard_release(sb);
    }

    tl_fx_destroy(&f);
}

/* [13#14] Clock samples and start_time_ns are arbitrary int64 values: their differences must
   saturate instead of overflowing (signed overflow is UB). */
static void test_timeline_qa_clock_difference_saturates(void)
{
    TlFixture f;
    LnvAnimDesc ad;
    LnvAnim a = {0};
    LnvStoryboard *sb;
    LnvTimelineDesc d;
    LnvTimeline tl = {0};

    tl_fx_init(&f);
    memset(&ad, 0, sizeof(ad));
    ad.size = (uint32_t)sizeof(ad);
    ad.from = lnv_anim_value_f32(0.0f);
    ad.to = lnv_anim_value_f32(1.0f);
    ad.duration_ns = MS(100);

    /* Relative clock: first sample near INT64_MIN, next one positive (same generation). */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, INT64_MIN + 10), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &ad, &a), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(1)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_FINISHED);
    lnv_anim_destroy(f.drv, a);

    /* Absolute clock: start_time_ns near INT64_MIN, clock positive. */
    ad.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    ad.start_time_ns = INT64_MIN + 5;
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &ad, &a), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(2)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_FINISHED);
    lnv_anim_destroy(f.drv, a);

    /* LnvTimeline, absolute clock: create, step and set_speed with the same distant start. */
    sb = qa_zero_dur_sb_(f.ctx, 0u, UINT32_MAX);
    tl_init_desc(&d);
    d.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    d.start_time_ns = INT64_MIN + 5;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, MS(3)), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_FINISHED);
    LNV_CHECK_EQ_INT(lnv_timeline_set_speed(f.drv, tl, 0.5f), LNV_OK);
    lnv_timeline_destroy(f.drv, tl);

    /* LnvTimeline, relative clock: clock restarts near INT64_MIN in a new generation. */
    tl_init_desc(&d);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_UI, INT64_MIN + 10, 1u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_UI, MS(4), 1u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_FINISHED);
    lnv_timeline_destroy(f.drv, tl);

    lnv_storyboard_release(sb);
    tl_fx_destroy(&f);
}

typedef struct QaVictim {
    LnvAnimDriver *drv;
    LnvAnim victim;
} QaVictim;

static void qa_victim_state_cb_(const LnvTimelineStateEvent *ev, void *user)
{
    QaVictim *v = (QaVictim *)user;
    (void)ev;
    lnv_anim_destroy(v->drv, v->victim);
}

static void qa_victim_marker_cb_(const LnvTimelineMarkerEvent *ev, void *user)
{
    QaVictim *v = (QaVictim *)user;
    (void)ev;
    lnv_anim_destroy(v->drv, v->victim);
}

static LnvAnim qa_kf_anim_(TlFixture *f)
{
    LnvKeyframe kfs[2];
    LnvAnimDesc ad;
    LnvAnim a = {0};
    memset(kfs, 0, sizeof(kfs));
    kfs[0].time_norm = 0.0f;
    kfs[0].value = lnv_anim_value_f32(0.0f);
    kfs[0].easing = lnv_easing_preset(LNV_EASE_LINEAR);
    kfs[1].time_norm = 1.0f;
    kfs[1].value = lnv_anim_value_f32(1.0f);
    kfs[1].easing = lnv_easing_preset(LNV_EASE_LINEAR);
    memset(&ad, 0, sizeof(ad));
    ad.size = (uint32_t)sizeof(ad);
    ad.keyframes = kfs;
    ad.keyframe_count = 2u;
    ad.duration_ns = MS(100);
    LNV_CHECK_EQ_INT(lnv_anim_create(f->drv, &ad, &a), LNV_OK);
    return a;
}

/* After a timeline API call returns, an LnvAnim its callback destroyed is released: its keyframe
   block is back in the pool, so an equal keyframe animation created next allocates nothing. */
static void qa_check_victim_released_(TlFixture *f, QaVictim *v)
{
    LnvAllocStats before, after;
    LnvAnim probe;
    LNV_CHECK_EQ_INT(lnv_anim_state(f->drv, v->victim), LNV_ANIM_STATE_INVALID);
    lnv_tracking_allocator_stats(&f->tracker, &before);
    probe = qa_kf_anim_(f);
    lnv_tracking_allocator_stats(&f->tracker, &after);
    LNV_CHECK_EQ_INT(after.total_count - before.total_count, 0u);
    lnv_anim_destroy(f->drv, probe);
}

/* [28#30] lnv_timeline_cancel / finish / seek / sync_clock run callbacks with destroys deferred, and
   afterwards must release deferred LnvAnim destroys too, not only deferred timeline destroys. */
static void test_timeline_qa_api_flushes_deferred_anim_destroys(void)
{
    TlFixture f;
    LnvStoryboard *sb;
    LnvTimelineDesc d;
    LnvTimeline tl = {0};
    QaVictim v;

    tl_fx_init(&f);
    sb = qa_zero_dur_sb_(f.ctx, 0u, UINT32_MAX); /* 100 ms, marker at 50 ms */
    v.drv = f.drv;

    /* cancel -> on_cancel */
    tl_init_desc(&d);
    d.on_cancel = qa_victim_state_cb_;
    d.user = &v;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    v.victim = qa_kf_anim_(&f);
    LNV_CHECK_EQ_INT(lnv_timeline_cancel(f.drv, tl), LNV_OK);
    qa_check_victim_released_(&f, &v);
    lnv_timeline_destroy(f.drv, tl);

    /* finish -> on_complete */
    tl_init_desc(&d);
    d.on_complete = qa_victim_state_cb_;
    d.user = &v;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    v.victim = qa_kf_anim_(&f);
    LNV_CHECK_EQ_INT(lnv_timeline_finish(f.drv, tl), LNV_OK);
    qa_check_victim_released_(&f, &v);
    lnv_timeline_destroy(f.drv, tl);

    /* seek over the marker -> on_marker */
    tl_init_desc(&d);
    d.on_marker = qa_victim_marker_cb_;
    d.user = &v;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    v.victim = qa_kf_anim_(&f);
    LNV_CHECK_EQ_INT(lnv_timeline_seek(f.drv, tl, MS(60), LNV_TIMELINE_SEEK_FIRE_PASSED_MARKERS), LNV_OK);
    qa_check_victim_released_(&f, &v);
    lnv_timeline_destroy(f.drv, tl);

    /* sync_clock past the end -> on_complete */
    tl_init_desc(&d);
    d.flags = LNV_TIMELINE_EXTERNAL_SYNC;
    d.on_complete = qa_victim_state_cb_;
    d.user = &v;
    LNV_CHECK_EQ_INT(lnv_timeline_create(f.drv, sb, &d, &tl), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_sync_clock(f.drv, tl, 0, 0u), LNV_OK);
    v.victim = qa_kf_anim_(&f);
    LNV_CHECK_EQ_INT(lnv_timeline_sync_clock(f.drv, tl, MS(200), 0u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_timeline_state(f.drv, tl), LNV_ANIM_STATE_FINISHED);
    qa_check_victim_released_(&f, &v);
    lnv_timeline_destroy(f.drv, tl);

    lnv_storyboard_release(sb);
    tl_fx_destroy(&f);
}

LNV_TEST_SUITE(anim_timeline) = {
    { "anim.timeline.nesting_and_boundary_pm1ns", test_timeline_nesting_and_boundary_pm1ns },
    { "anim.timeline.cross_refresh_rate_determinism", test_timeline_cross_refresh_rate_determinism },
    { "anim.timeline.random_seek_reanchor_and_arbitration", test_timeline_random_seek_reanchor_and_arbitration },
    { "anim.timeline.markers_order_reverse_coalesce_truncate", test_timeline_markers_order_reverse_coalesce_truncate },
    { "anim.timeline.steady_state_zero_alloc", test_timeline_steady_state_zero_alloc },
    { "anim.timeline.reentrancy_extsync_reduced_limits_tsan", test_timeline_reentrancy_extsync_reduced_limits_tsan },
    { "anim.timeline.qa_zero_duration_group_repeat_bounded", test_timeline_qa_zero_duration_group_repeat_bounded },
    { "anim.timeline.qa_deadline_saturates", test_timeline_qa_deadline_saturates },
    { "anim.timeline.qa_huge_speed_saturates", test_timeline_qa_huge_speed_saturates },
    { "anim.timeline.qa_clock_difference_saturates", test_timeline_qa_clock_difference_saturates },
    { "anim.timeline.qa_api_flushes_deferred_anim_destroys", test_timeline_qa_api_flushes_deferred_anim_destroys },
};
LNV_TEST_SUITE_COUNT(anim_timeline);
