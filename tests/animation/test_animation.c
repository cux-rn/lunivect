/*
 * Lunivect Animation tests (T2-ANIM-01, RFC-0010 test plan §1-§8).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/animation.h"

#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- Test log sink & fixture helpers --------------------------------------------------------- */

typedef struct AnimLog {
    int errors;
    int warnings;
    char last[512];
} AnimLog;

static void anim_log_cb(void *user, const LnvLogRecord *rec)
{
    AnimLog *l = (AnimLog *)user;
    if (rec->level >= LNV_LOG_ERROR) {
        l->errors++;
        snprintf(l->last, sizeof(l->last), "%s", rec->message ? rec->message : "");
    } else if (rec->level >= LNV_LOG_WARN) {
        l->warnings++;
    }
}

typedef struct AnimFx {
    LnvTrackingAllocator tracker;
    AnimLog log;
    LnvLogSink sink;
    LnvContext *ctx;
    LnvAnimDriver *drv;
} AnimFx;

static bool anim_fx_init(AnimFx *f, uint32_t initial_cap)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvAnimDriverDesc dd;
    memset(f, 0, sizeof(*f));
    lnv_tracking_allocator_init(&f->tracker, lnv_default_allocator());
    f->sink.write = anim_log_cb;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.allocator = &f->tracker.iface;
    cd.log = &f->sink;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    memset(&dd, 0, sizeof(dd));
    dd.size = (uint32_t)sizeof(dd);
    dd.initial_capacity = initial_cap;
    if (lnv_anim_driver_create(f->ctx, &dd, &f->drv) != LNV_OK) {
        lnv_context_destroy(f->ctx);
        lnv_tracking_allocator_destroy(&f->tracker);
        return false;
    }
    return true;
}

static void anim_fx_destroy(AnimFx *f)
{
    LnvAllocStats st;
    if (f->drv != NULL) lnv_anim_driver_destroy(f->drv);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    lnv_tracking_allocator_stats(&f->tracker, &st);
    LNV_CHECK_EQ_INT(st.live_bytes, (uint64_t)0);
    LNV_CHECK_EQ_INT(st.live_count, (uint64_t)0);
    lnv_tracking_allocator_destroy(&f->tracker);
    memset(f, 0, sizeof(*f));
}

/* ---- Independent double-precision reference helpers ------------------------------------------ */

static double ref_cubic_bezier(double x1, double y1, double x2, double y2, double t)
{
    double lo = 0.0, hi = 1.0, u = 0.5;
    int i;
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    for (i = 0; i < 80; ++i) {
        double mu = 1.0 - u;
        double x = 3.0 * mu * mu * u * x1 + 3.0 * mu * u * u * x2 + u * u * u;
        if (x < t) lo = u;
        else hi = u;
        u = 0.5 * (lo + hi);
    }
    {
        double mu = 1.0 - u;
        return 3.0 * mu * mu * u * y1 + 3.0 * mu * u * u * y2 + u * u * u;
    }
}

static void ref_spring_rk4(double m, double k, double c, double from, double target, double v0,
                           double t_sec, double *out_x, double *out_v)
{
    const double dt = 1e-5;
    double y = from - target;
    double v = v0;
    double t = 0.0;
    while (t < t_sec) {
        double h = (t + dt > t_sec) ? (t_sec - t) : dt;
        double k1y = v;
        double k1v = -(c * v + k * y) / m;
        double k2y = v + 0.5 * h * k1v;
        double k2v = -(c * (v + 0.5 * h * k1v) + k * (y + 0.5 * h * k1y)) / m;
        double k3y = v + 0.5 * h * k2v;
        double k3v = -(c * (v + 0.5 * h * k2v) + k * (y + 0.5 * h * k2y)) / m;
        double k4y = v + h * k3v;
        double k4v = -(c * (v + h * k3v) + k * (y + h * k3y)) / m;
        y += (h / 6.0) * (k1y + 2.0 * k2y + 2.0 * k3y + k4y);
        v += (h / 6.0) * (k1v + 2.0 * k2v + 2.0 * k3v + k4v);
        t += h;
    }
    *out_x = target + y;
    *out_v = v;
}

/* ---- 1. Easing curves vs double-precision reference ------------------------------------------ */

static void test_easing(void)
{
    static const struct {
        LnvEaseKind kind;
        double x1, y1, x2, y2;
    } presets[] = {
        {LNV_EASE_EASE,        0.25, 0.10, 0.25, 1.00},
        {LNV_EASE_EASE_IN,     0.42, 0.00, 1.00, 1.00},
        {LNV_EASE_EASE_OUT,    0.00, 0.00, 0.58, 1.00},
        {LNV_EASE_EASE_IN_OUT, 0.42, 0.00, 0.58, 1.00},
        {LNV_EASE_STANDARD,    0.20, 0.00, 0.00, 1.00},
        {LNV_EASE_EMPHASIZED,  0.05, 0.70, 0.10, 1.00},
        {LNV_EASE_DECELERATE,  0.00, 0.00, 0.20, 1.00},
        {LNV_EASE_ACCELERATE,  0.30, 0.00, 1.00, 1.00},
    };
    static const double customs[][4] = {
        {0.00, 0.00, 1.00, 1.00},
        {0.00, 0.00, 0.00, 1.00}, /* steep vertical start */
        {1.00, 0.00, 1.00, 1.00}, /* steep vertical end */
        {0.00, 1.00, 1.00, 0.00},
        {0.34, 1.56, 0.64, 1.00}, /* overshoot > 1 */
        {0.68, -0.60, 0.32, 1.60}, /* anticipate < 0 and overshoot > 1 */
        {0.17, 0.67, 0.83, 0.67},
        {0.95, 0.05, 0.795, 0.035},
        {0.19, 1.00, 0.22, 1.00},
        {0.77, 0.00, 0.175, 1.00},
        {0.55, 0.085, 0.68, 0.53},
        {0.25, 0.46, 0.45, 0.94},
        {0.455, 0.03, 0.515, 0.955},
        {0.55, 0.055, 0.675, 0.19},
        {0.215, 0.61, 0.355, 1.00},
        {0.645, 0.045, 0.355, 1.00},
        {0.895, 0.03, 0.685, 0.22},
        {0.165, 0.84, 0.44, 1.00},
        {0.60, -0.28, 0.735, 0.045},
        {0.175, 0.885, 0.32, 1.275},
        {0.01, 0.99, 0.99, 0.01},
    };
    size_t ci;
    int i;

    /* Validation checks */
    {
        LnvEasing bad = lnv_easing_cubic_bezier(-0.1f, 0.0f, 0.5f, 1.0f);
        LNV_CHECK_EQ_INT(lnv_ease_validate(NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_ease_validate(&bad), LNV_ERR_INVALID_ARGUMENT);
        bad = lnv_easing_cubic_bezier(0.2f, 0.0f, 1.1f, 1.0f);
        LNV_CHECK_EQ_INT(lnv_ease_validate(&bad), LNV_ERR_INVALID_ARGUMENT);
        bad = lnv_easing_steps(0u, LNV_STEP_JUMP_END);
        LNV_CHECK_EQ_INT(lnv_ease_validate(&bad), LNV_ERR_INVALID_ARGUMENT);
        bad = lnv_easing_steps(1u, LNV_STEP_JUMP_NONE);
        LNV_CHECK_EQ_INT(lnv_ease_validate(&bad), LNV_ERR_INVALID_ARGUMENT);
        bad = lnv_easing_preset(99u);
        LNV_CHECK_EQ_INT(lnv_ease_validate(&bad), LNV_ERR_INVALID_ARGUMENT);
    }

    /* Linear + clamping + NaN */
    {
        LnvEasing lin = lnv_easing_preset(LNV_EASE_LINEAR);
        LNV_CHECK_EQ_INT(lnv_ease_validate(&lin), LNV_OK);
        LNV_CHECK(fabsf(lnv_ease_eval(&lin, -0.5f) - 0.0f) < 1e-7f);
        LNV_CHECK(fabsf(lnv_ease_eval(&lin, 0.37f) - 0.37f) < 1e-7f);
        LNV_CHECK(fabsf(lnv_ease_eval(&lin, 1.5f) - 1.0f) < 1e-7f);
        LNV_CHECK(fabsf(lnv_ease_eval(&lin, (float)NAN) - 0.0f) < 1e-7f);
    }

    /* Presets across 1001 samples: max error < 1e-6 */
    for (ci = 0u; ci < sizeof(presets) / sizeof(presets[0]); ++ci) {
        LnvEasing e = lnv_easing_preset(presets[ci].kind);
        double max_err = 0.0;
        LNV_CHECK_EQ_INT(lnv_ease_validate(&e), LNV_OK);
        for (i = 0; i <= 1000; ++i) {
            float tf = (float)i / 1000.0f;
            double got = (double)lnv_ease_eval(&e, tf);
            double ref = ref_cubic_bezier(presets[ci].x1, presets[ci].y1, presets[ci].x2, presets[ci].y2, (double)tf);
            double err = fabs(got - ref);
            if (err > max_err) max_err = err;
        }
        LNV_CHECK(max_err < 1e-6);
    }

    /* 21 custom cubic-beziers across 1001 samples: max error < 1e-6 */
    for (ci = 0u; ci < sizeof(customs) / sizeof(customs[0]); ++ci) {
        LnvEasing e = lnv_easing_cubic_bezier((float)customs[ci][0], (float)customs[ci][1],
                                              (float)customs[ci][2], (float)customs[ci][3]);
        double max_err = 0.0;
        LNV_CHECK_EQ_INT(lnv_ease_validate(&e), LNV_OK);
        for (i = 0; i <= 1000; ++i) {
            float tf = (float)i / 1000.0f;
            double got = (double)lnv_ease_eval(&e, tf);
            double ref = ref_cubic_bezier((double)(float)customs[ci][0], (double)(float)customs[ci][1],
                                          (double)(float)customs[ci][2], (double)(float)customs[ci][3], (double)tf);
            double err = fabs(got - ref);
            if (err > max_err) max_err = err;
        }
        LNV_CHECK(max_err < 1e-6);
    }

    /* All 4 LnvStepPosition variants */
    {
        LnvEasing se = lnv_easing_steps(4u, LNV_STEP_JUMP_END);
        LnvEasing ss = lnv_easing_steps(4u, LNV_STEP_JUMP_START);
        LnvEasing sn = lnv_easing_steps(4u, LNV_STEP_JUMP_NONE);
        LnvEasing sb = lnv_easing_steps(4u, LNV_STEP_JUMP_BOTH);
        LNV_CHECK(fabsf(lnv_ease_eval(&se, 0.24f) - 0.00f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&se, 0.25f) - 0.25f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&se, 0.99f) - 0.75f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&se, 1.00f) - 1.00f) < 1e-6f);

        LNV_CHECK(fabsf(lnv_ease_eval(&ss, 0.00f) - 0.00f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&ss, 0.01f) - 0.25f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&ss, 0.76f) - 1.00f) < 1e-6f);

        LNV_CHECK(fabsf(lnv_ease_eval(&sn, 0.00f) - 0.00f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&sn, 0.26f) - (1.0f / 3.0f)) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&sn, 0.76f) - 1.00f) < 1e-6f);

        LNV_CHECK(fabsf(lnv_ease_eval(&sb, 0.00f) - 0.00f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&sb, 0.01f) - 0.20f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&sb, 0.99f) - 0.80f) < 1e-6f);
        LNV_CHECK(fabsf(lnv_ease_eval(&sb, 1.00f) - 1.00f) < 1e-6f);
    }
}

/* ---- 2. Analytical spring vs RK4 + retarget continuity --------------------------------------- */

static void test_springs(void)
{
    static const float zetas[3] = {0.5f, 1.0f, 2.0f};
    int zi, ti;

    /* Validation */
    {
        LnvSpringParams bad = {-1.0f, 100.0f, 10.0f, 1e-3f, 1e-3f};
        LNV_CHECK_EQ_INT(lnv_spring_validate(NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_spring_validate(&bad), LNV_ERR_INVALID_ARGUMENT);
    }

    /* Compare underdamped, critically damped, and overdamped vs RK4 (dt = 1e-5 s) */
    for (zi = 0; zi < 3; ++zi) {
        LnvSpringParams p = lnv_spring_from_ratio(zetas[zi], 180.0f);
        double max_x_err = 0.0, max_v_err = 0.0;
        LnvSpringSample end_s;
        p.rest_delta = 1e-5f;
        p.rest_velocity = 1e-5f;
        LNV_CHECK_EQ_INT(lnv_spring_validate(&p), LNV_OK);

        for (ti = 1; ti <= 10; ++ti) {
            double t = (double)ti * 0.1;
            LnvSpringSample got;
            double rx = 0.0, rv = 0.0;
            lnv_spring_eval(&p, 0.0f, 100.0f, 250.0f, t, &got);
            ref_spring_rk4((double)p.mass, (double)p.stiffness, (double)p.damping,
                           0.0, 100.0, 250.0, t, &rx, &rv);
            if (!got.settled) {
                double ex = fabs((double)got.value - rx);
                double ev = fabs((double)got.velocity - rv);
                if (ex > max_x_err) max_x_err = ex;
                if (ev > max_v_err) max_v_err = ev;
            }
        }
        LNV_CHECK(max_x_err < 1e-4);
        LNV_CHECK(max_v_err < 1e-3);

        /* Settles cleanly to exact target at large t */
        lnv_spring_eval(&p, 0.0f, 100.0f, 250.0f, 30.0, &end_s);
        LNV_CHECK(end_s.settled);
        LNV_CHECK(end_s.value == 100.0f);
        LNV_CHECK(end_s.velocity == 0.0f);
    }

    /* Mid-flight retarget preserves exact position and first-derivative velocity; speed scales time */
    {
        AnimFx f;
        LnvAnimDesc d;
        LnvAnim a = {0};
        LnvAnimValue v_before, v_at_ret, v_plus1, v_minus1;
        LnvAnimValue new_to = lnv_anim_value_f32(20.0f);
        double slope_before, slope_after;
        LNV_REQUIRE(anim_fx_init(&f, 16u));

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.clock = LNV_ANIM_CLOCK_MANUAL;
        d.flags = LNV_ANIM_SPRING;
        d.from = lnv_anim_value_f32(0.0f);
        d.to = lnv_anim_value_f32(100.0f);
        d.spring = lnv_spring_from_ratio(0.6f, 200.0f);
        d.duration_ns = 123456789LL; /* ignored for spring */
        d.speed = 2.0f;              /* scales spring time by 2x */

        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &a), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, 0, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, 49000000LL, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &v_minus1), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, 50000000LL, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &v_before), LNV_OK);

        /* Verify speed=2x matched analytical spring at t = 0.05 * 2 = 0.10 s */
        {
            LnvSpringSample ref_s;
            lnv_spring_eval(&d.spring, 0.0f, 100.0f, 0.0f, 0.10, &ref_s);
            LNV_CHECK(fabsf(v_before.v.f32 - ref_s.value) < 1e-4f);
        }

        slope_before = ((double)v_before.v.f32 - (double)v_minus1.v.f32) / 0.001;

        /* Retarget from 100 -> 20 at t = 50 ms */
        LNV_CHECK_EQ_INT(lnv_anim_retarget(f.drv, a, &new_to, 0), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &v_at_ret), LNV_OK);
        LNV_CHECK(fabsf(v_at_ret.v.f32 - v_before.v.f32) < 1e-5f); /* C0 continuity */

        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, 51000000LL, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &v_plus1), LNV_OK);
        slope_after = ((double)v_plus1.v.f32 - (double)v_at_ret.v.f32) / 0.001;
        /* C1 velocity continuity: both positive (still moving upward briefly due to inertia!) */
        LNV_CHECK(slope_before > 100.0 && slope_after > 100.0);
        LNV_CHECK(fabs(slope_after - slope_before) / fabs(slope_before) < 0.05);

        /* Eventually settles at 20.0 */
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, 10000000000LL, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_FINISHED);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &v_at_ret), LNV_OK);
        LNV_CHECK(v_at_ret.v.f32 == 20.0f);

        anim_fx_destroy(&f);
    }
}

/* ---- 3. Color spaces (OKLab / sRGB / linear sRGB), color spring & LnvTransform2D ------------- */

static void test_color_and_transform(void)
{
    LnvAnimValue red = lnv_anim_value_color8(lnv_color8(255, 0, 0, 255));
    LnvAnimValue green = lnv_anim_value_color8(lnv_color8(0, 255, 0, 255));
    LnvColor c_tb = {0.0f, 0.0f, 0.0f, 0.0f};
    LnvColor c_bw = {1.0f, 1.0f, 1.0f, 1.0f};
    LnvAnimValue transp_black = lnv_anim_value_color(c_tb);
    LnvAnimValue bright_white = lnv_anim_value_color(c_bw);
    LnvAnimColorSpace spaces[3] = {LNV_ANIM_COLOR_OKLAB, LNV_ANIM_COLOR_SRGB, LNV_ANIM_COLOR_LINEAR_SRGB};
    int si;

    for (si = 0; si < 3; ++si) {
        LnvAnimValue r0 = lnv_anim_value_lerp(&red, &green, 0.0f, spaces[si]);
        LnvAnimValue r1 = lnv_anim_value_lerp(&red, &green, 1.0f, spaces[si]);
        LnvAnimValue mid_t = lnv_anim_value_lerp(&transp_black, &bright_white, 0.5f, spaces[si]);
        /* Endpoint round-trip */
        LNV_CHECK(fabsf(r0.v.color.r - red.v.color.r) < 1e-4f);
        LNV_CHECK(fabsf(r0.v.color.g - red.v.color.g) < 1e-4f);
        LNV_CHECK(fabsf(r1.v.color.r - green.v.color.r) < 1e-4f);
        LNV_CHECK(fabsf(r1.v.color.g - green.v.color.g) < 1e-4f);
        /* Premultiplied transparent-black -> white at t=0.5 has straight RGB == (1,1,1), a == 0.5 (no dark fringe!) */
        LNV_CHECK(fabsf(mid_t.v.color.a - 0.5f) < 1e-5f);
        LNV_CHECK(fabsf(mid_t.v.color.r - 1.0f) < 1e-4f);
        LNV_CHECK(fabsf(mid_t.v.color.g - 1.0f) < 1e-4f);
        LNV_CHECK(fabsf(mid_t.v.color.b - 1.0f) < 1e-4f);
    }

    /* OKLab red->green midpoint is perceptually brighter than sRGB encoded midpoint (no muddy gray dip) */
    {
        LnvAnimValue m_ok = lnv_anim_value_lerp(&red, &green, 0.5f, LNV_ANIM_COLOR_OKLAB);
        LnvAnimValue m_sr = lnv_anim_value_lerp(&red, &green, 0.5f, LNV_ANIM_COLOR_SRGB);
        LnvAnimValue m_ln = lnv_anim_value_lerp(&red, &green, 0.5f, LNV_ANIM_COLOR_LINEAR_SRGB);
        /* sRGB encoded midpoint of (1,0) and (0,1) is sRGB(0.5, 0.5, 0) -> linear ~0.21404 */
        LNV_CHECK(fabsf(m_sr.v.color.r - lnv_srgb_to_linear(0.5f)) < 1e-5f);
        LNV_CHECK(fabsf(m_sr.v.color.g - lnv_srgb_to_linear(0.5f)) < 1e-5f);
        /* Linear midpoint is (0.5, 0.5, 0) */
        LNV_CHECK(fabsf(m_ln.v.color.r - 0.5f) < 1e-5f);
        LNV_CHECK(fabsf(m_ln.v.color.g - 0.5f) < 1e-5f);
        /* OKLab luminance > sRGB encoded luminance */
        LNV_CHECK((0.2126f * m_ok.v.color.r + 0.7152f * m_ok.v.color.g) >
                  (0.2126f * m_sr.v.color.r + 0.7152f * m_sr.v.color.g));
    }

    /* Color spring converges cleanly in all 3 premultiplied spaces */
    {
        AnimFx f;
        LNV_REQUIRE(anim_fx_init(&f, 16u));
        for (si = 0; si < 3; ++si) {
            LnvAnimDesc d;
            LnvAnim a = {0};
            LnvAnimValue cur;
            memset(&d, 0, sizeof(d));
            d.size = (uint32_t)sizeof(d);
            d.clock = LNV_ANIM_CLOCK_MANUAL;
            d.flags = LNV_ANIM_SPRING;
            d.from = transp_black;
            d.to = red;
            d.color_space = spaces[si];
            d.spring = lnv_spring_from_ratio(1.0f, 180.0f);
            LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &a), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, (int64_t)si * 20000000000LL, (uint32_t)si), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, (int64_t)si * 20000000000LL + 100000000LL, (uint32_t)si), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &cur), LNV_OK);
            /* Premultiplied interpolation from transparent black -> red keeps straight R ~= 1.0 mid-flight */
            LNV_CHECK(cur.v.color.a > 0.1f && cur.v.color.a < 0.99f);
            LNV_CHECK(fabsf(cur.v.color.r - 1.0f) < 1e-2f);
            LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_MANUAL, (int64_t)si * 20000000000LL + 10000000000LL, (uint32_t)si), LNV_OK);
            LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a), LNV_ANIM_STATE_FINISHED);
            LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &cur), LNV_OK);
            LNV_CHECK(cur.v.color.r == red.v.color.r && cur.v.color.a == red.v.color.a);
            lnv_anim_destroy(f.drv, a);
        }
        anim_fx_destroy(&f);
    }

    /* LnvTransform2D lerp & mat3 composition */
    {
        LnvTransform2D a = lnv_transform2d_identity();
        LnvTransform2D b = lnv_transform2d_identity();
        LnvAnimValue va, vb, vm;
        LnvMat3 m_got, m_ref;
        b.translate = lnv_vec2(20.0f, -10.0f);
        b.rotation_rad = 1.57079632679f; /* pi/2 */
        b.scale = lnv_vec2(3.0f, 5.0f);
        b.skew_x = 0.0f;
        va = lnv_anim_value_transform2d(a);
        vb = lnv_anim_value_transform2d(b);
        vm = lnv_anim_value_lerp(&va, &vb, 0.5f, LNV_ANIM_COLOR_OKLAB);
        LNV_CHECK(fabsf(vm.v.transform2d.translate.x - 10.0f) < 1e-5f);
        LNV_CHECK(fabsf(vm.v.transform2d.scale.y - 3.0f) < 1e-5f);

        m_got = lnv_transform2d_to_mat3(vm.v.transform2d);
        m_ref = lnv_mat3_mul(lnv_mat3_translate(10.0f, -5.0f),
                             lnv_mat3_mul(lnv_mat3_rotate(vm.v.transform2d.rotation_rad),
                                          lnv_mat3_scale(2.0f, 3.0f)));
        {
            int k;
            for (k = 0; k < 9; ++k) LNV_CHECK(fabsf(m_got.m[k] - m_ref.m[k]) < 1e-5f);
        }
        /* SkewX check */
        b.rotation_rad = 0.0f;
        b.scale = lnv_vec2(2.0f, 3.0f);
        b.skew_x = 0.5f;
        m_got = lnv_transform2d_to_mat3(b);
        {
            LnvVec2 p = lnv_mat3_transform_point(m_got, lnv_vec2(1.0f, 2.0f));
            /* S: (2, 6) -> SkewX(0.5): (2 + 0.5*6, 6) = (5, 6) -> T(20, -10): (25, -4) */
            LNV_CHECK(fabsf(p.x - 25.0f) < 1e-5f && fabsf(p.y - (-4.0f)) < 1e-5f);
        }
    }

    /* Discrete i32 step threshold */
    {
        LnvAnimValue ia = lnv_anim_value_i32(10), ib = lnv_anim_value_i32(42);
        LNV_CHECK_EQ_INT(lnv_anim_value_lerp(&ia, &ib, 0.49f, LNV_ANIM_COLOR_OKLAB).v.i32, 10);
        LNV_CHECK_EQ_INT(lnv_anim_value_lerp(&ia, &ib, 0.50f, LNV_ANIM_COLOR_OKLAB).v.i32, 42);
        LNV_CHECK_EQ_INT(lnv_anim_value_lerp(&ia, &ib, 1.00f, LNV_ANIM_COLOR_OKLAB).v.i32, 42);
    }
}

/* ---- 4. Keyframe track validation & sampling ------------------------------------------------- */

static void test_keyframes(void)
{
    LnvKeyframe kfs[4];
    LnvAnimTrack tr;
    LnvAnimValue out;

    memset(kfs, 0, sizeof(kfs));
    kfs[0].time_norm = 0.0f; kfs[0].value = lnv_anim_value_f32(0.0f);   kfs[0].easing = lnv_easing_preset(LNV_EASE_LINEAR);
    kfs[1].time_norm = 0.5f; kfs[1].value = lnv_anim_value_f32(50.0f);  kfs[1].easing = lnv_easing_preset(LNV_EASE_LINEAR);
    kfs[2].time_norm = 0.5f; kfs[2].value = lnv_anim_value_f32(80.0f);  kfs[2].easing = lnv_easing_preset(LNV_EASE_LINEAR);
    kfs[3].time_norm = 1.0f; kfs[3].value = lnv_anim_value_f32(100.0f); kfs[3].easing = lnv_easing_preset(LNV_EASE_LINEAR);

    tr.keyframes = kfs;
    tr.keyframe_count = 4u;
    tr.color_space = LNV_ANIM_COLOR_OKLAB;
    LNV_CHECK_EQ_INT(lnv_anim_track_validate(&tr), LNV_OK);

    LNV_CHECK_EQ_INT(lnv_anim_track_sample(&tr, 0.25f, &out), LNV_OK);
    LNV_CHECK(fabsf(out.v.f32 - 25.0f) < 1e-5f);
    /* Duplicate timestamp at 0.5 evaluates at right-most keyframe (80.0) */
    LNV_CHECK_EQ_INT(lnv_anim_track_sample(&tr, 0.50f, &out), LNV_OK);
    LNV_CHECK(fabsf(out.v.f32 - 80.0f) < 1e-5f);
    LNV_CHECK_EQ_INT(lnv_anim_track_sample(&tr, 0.75f, &out), LNV_OK);
    LNV_CHECK(fabsf(out.v.f32 - 90.0f) < 1e-5f);

    /* Error cases */
    tr.keyframe_count = LNV_ANIM_MAX_KEYFRAMES + 1u;
    LNV_CHECK_EQ_INT(lnv_anim_track_validate(&tr), LNV_ERR_LIMIT_EXCEEDED);
    tr.keyframe_count = 1u;
    LNV_CHECK_EQ_INT(lnv_anim_track_validate(&tr), LNV_ERR_INVALID_ARGUMENT);
    tr.keyframe_count = 4u;
    kfs[2].time_norm = 0.4f; /* decreasing */
    LNV_CHECK_EQ_INT(lnv_anim_track_validate(&tr), LNV_ERR_INVALID_ARGUMENT);
}

/* ---- 5. Multi-refresh-rate consistency (60 Hz vs 144 Hz) & determinism ----------------------- */

static void test_refresh_rate_determinism(void)
{
    AnimFx f60, f144;
    LnvAnimDesc dt, ds;
    LnvAnim at60 = {0}, at144 = {0}, as60 = {0}, as144 = {0};
    LnvAnimValue vt60, vt144, vs60, vs144;
    int step;
    const int64_t target_ns = 250000000LL; /* 250 ms exact */

    LNV_REQUIRE(anim_fx_init(&f60, 16u));
    LNV_REQUIRE(anim_fx_init(&f144, 16u));

    memset(&dt, 0, sizeof(dt));
    dt.size = (uint32_t)sizeof(dt);
    dt.clock = LNV_ANIM_CLOCK_UI;
    dt.from = lnv_anim_value_f32(10.0f);
    dt.to = lnv_anim_value_f32(210.0f);
    dt.duration_ns = 500000000LL;
    dt.easing = lnv_easing_preset(LNV_EASE_EMPHASIZED);

    memset(&ds, 0, sizeof(ds));
    ds.size = (uint32_t)sizeof(ds);
    ds.clock = LNV_ANIM_CLOCK_UI;
    ds.flags = LNV_ANIM_SPRING;
    ds.from = lnv_anim_value_vec2(lnv_vec2(0.0f, 100.0f));
    ds.to = lnv_anim_value_vec2(lnv_vec2(300.0f, -50.0f));
    ds.spring = lnv_spring_from_ratio(0.7f, 180.0f);

    LNV_CHECK_EQ_INT(lnv_anim_create(f60.drv, &dt, &at60), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_create(f60.drv, &ds, &as60), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_create(f144.drv, &dt, &at144), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_create(f144.drv, &ds, &as144), LNV_OK);

    /* Step at 60 Hz (15 steps to 250 ms) */
    for (step = 0; step <= 15; ++step) {
        int64_t t = ((int64_t)step * target_ns) / 15;
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f60.drv, t), LNV_OK);
    }
    /* Step at 144 Hz (36 steps to 250 ms) */
    for (step = 0; step <= 36; ++step) {
        int64_t t = ((int64_t)step * target_ns) / 36;
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f144.drv, t), LNV_OK);
    }

    LNV_CHECK_EQ_INT(lnv_anim_get_value(f60.drv, at60, &vt60), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_get_value(f144.drv, at144, &vt144), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_get_value(f60.drv, as60, &vs60), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_get_value(f144.drv, as144, &vs144), LNV_OK);

    LNV_CHECK(fabsf(vt60.v.f32 - vt144.v.f32) < 1e-5f);
    LNV_CHECK(fabsf(vs60.v.vec2.x - vs144.v.vec2.x) < 1e-4f);
    LNV_CHECK(fabsf(vs60.v.vec2.y - vs144.v.vec2.y) < 1e-4f);

    anim_fx_destroy(&f60);
    anim_fx_destroy(&f144);
}

/* ---- 6. Multi-clock isolation, per-clock is_active, deadline, CONTENT seek & lnv_anim_seek --- */

typedef struct SeekCount {
    int updates;
    float last_val;
} SeekCount;

static void cb_seek_track(const LnvAnimCallbackInfo *info, void *user)
{
    SeekCount *sc = (SeekCount *)user;
    sc->updates++;
    sc->last_val = info->value.v.f32;
}

static void test_clocks_and_seek(void)
{
    AnimFx f;
    LnvAnimDesc dc, dd_ui;
    LnvAnim a_content = {0}, a_delayed = {0};
    LnvAnimValue val;
    SeekCount sc = {0, -1.0f};

    LNV_REQUIRE(anim_fx_init(&f, 16u));

    /* Content-clock animation anchored at absolute t = 1.0 s, duration = 2.0 s */
    memset(&dc, 0, sizeof(dc));
    dc.size = (uint32_t)sizeof(dc);
    dc.clock = LNV_ANIM_CLOCK_CONTENT;
    dc.flags = LNV_ANIM_ABSOLUTE_CLOCK;
    dc.from = lnv_anim_value_f32(0.0f);
    dc.to = lnv_anim_value_f32(200.0f);
    dc.start_time_ns = 1000000000LL;
    dc.duration_ns = 2000000000LL;
    dc.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    dc.on_update = cb_seek_track;
    dc.user = &sc;
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &dc, &a_content), LNV_OK);

    /* UI-clock delayed animation (delay = 500 ms, duration = 500 ms) */
    memset(&dd_ui, 0, sizeof(dd_ui));
    dd_ui.size = (uint32_t)sizeof(dd_ui);
    dd_ui.clock = LNV_ANIM_CLOCK_UI;
    dd_ui.from = lnv_anim_value_f32(0.0f);
    dd_ui.to = lnv_anim_value_f32(1.0f);
    dd_ui.delay_ns = 500000000LL;
    dd_ui.duration_ns = 500000000LL;
    dd_ui.easing = lnv_easing_preset(LNV_EASE_LINEAR);
    LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &dd_ui, &a_delayed), LNV_OK);

    /* Per-clock is_active: UI animation is DELAYED -> NOT active! CONTENT is RUNNING -> active on CONTENT only! */
    LNV_CHECK(!lnv_anim_driver_is_active(f.drv, LNV_ANIM_CLOCK_UI));
    LNV_CHECK(lnv_anim_driver_is_active(f.drv, LNV_ANIM_CLOCK_CONTENT));
    LNV_CHECK(!lnv_anim_driver_is_active(f.drv, 99u)); /* invalid clock */

    /* UI clock step at t = 1000 ms sets anchor; next_deadline_ns must be 1500 ms */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 1000000000LL), LNV_OK);
    LNV_CHECK(!lnv_anim_driver_is_active(f.drv, LNV_ANIM_CLOCK_UI));
    LNV_CHECK_EQ_INT(lnv_anim_driver_next_deadline_ns(f.drv, LNV_ANIM_CLOCK_UI), 1500000000LL);
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 1500000000LL), LNV_OK);
    LNV_CHECK(lnv_anim_driver_is_active(f.drv, LNV_ANIM_CLOCK_UI));

    /* CONTENT clock: t = 2.0 s -> midpoint (100.0) */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, 2000000000LL, 1u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a_content, &val), LNV_OK);
    LNV_CHECK(fabsf(val.v.f32 - 100.0f) < 1e-4f);

    /* CONTENT clock frozen (media paused): stepping at same time does not advance */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, 2000000000LL, 1u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a_content, &val), LNV_OK);
    LNV_CHECK(fabsf(val.v.f32 - 100.0f) < 1e-4f);

    /* CONTENT clock seek backward via generation increment to t = 1.5 s -> 50.0 */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, 1500000000LL, 2u), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a_content, &val), LNV_OK);
    LNV_CHECK(fabsf(val.v.f32 - 50.0f) < 1e-4f);

    /* ABSOLUTE_CLOCK animation must reject lnv_anim_seek with LNV_ERR_UNSUPPORTED. */
    LNV_CHECK_EQ_INT(lnv_anim_pause(f.drv, a_content), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_content), LNV_ANIM_STATE_PAUSED);
    {
        int prev_u = sc.updates;
        LNV_CHECK_EQ_INT(lnv_anim_seek(f.drv, a_content, 1500000000LL), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(sc.updates, prev_u);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_content), LNV_ANIM_STATE_PAUSED);
    }

    /* Regular (relative-clock) paused animation: lnv_anim_seek MUST synchronously fire on_update. */
    {
        LnvAnimDesc d_rel;
        LnvAnim a_rel = {0};
        int prev_u;
        memset(&d_rel, 0, sizeof(d_rel));
        d_rel.size = (uint32_t)sizeof(d_rel);
        d_rel.clock = LNV_ANIM_CLOCK_MANUAL;
        d_rel.flags = LNV_ANIM_START_PAUSED;
        d_rel.from = lnv_anim_value_f32(0.0f);
        d_rel.to = lnv_anim_value_f32(200.0f);
        d_rel.duration_ns = 2000000000LL;
        d_rel.on_update = cb_seek_track;
        d_rel.user = &sc;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d_rel, &a_rel), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_rel), LNV_ANIM_STATE_IDLE);
        prev_u = sc.updates;
        LNV_CHECK_EQ_INT(lnv_anim_seek(f.drv, a_rel, 1500000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(sc.updates, prev_u + 1);
        LNV_CHECK(fabsf(sc.last_val - 150.0f) < 1e-4f);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_rel), LNV_ANIM_STATE_IDLE);
        lnv_anim_destroy(f.drv, a_rel);
    }

    anim_fx_destroy(&f);
}

/* ---- 7. Steady-state zero heap allocations (1000 frames x 64 animations) --------------------- */

static void test_steady_state_zero_alloc(void)
{
    AnimFx f;
    LnvAnim handles[64];
    LnvKeyframe kfs[3];
    LnvAllocStats before, after;
    uint32_t i;
    int frame;

    LNV_REQUIRE(anim_fx_init(&f, 128u));
    memset(handles, 0, sizeof(handles));
    memset(kfs, 0, sizeof(kfs));
    kfs[0].time_norm = 0.0f; kfs[0].value = lnv_anim_value_f32(0.0f);  kfs[0].easing = lnv_easing_preset(LNV_EASE_EASE);
    kfs[1].time_norm = 0.5f; kfs[1].value = lnv_anim_value_f32(80.0f); kfs[1].easing = lnv_easing_preset(LNV_EASE_EASE_OUT);
    kfs[2].time_norm = 1.0f; kfs[2].value = lnv_anim_value_f32(10.0f); kfs[2].easing = lnv_easing_preset(LNV_EASE_LINEAR);

    /* Warm up 64 slots + keyframe pool blocks */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 0), LNV_OK);
    for (i = 0u; i < 64u; ++i) {
        LnvAnimDesc d;
        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.clock = LNV_ANIM_CLOCK_UI;
        d.flags = LNV_ANIM_AUTO_DESTROY;
        if ((i % 3u) == 0u) {
            d.from = lnv_anim_value_f32(0.0f);
            d.to = lnv_anim_value_f32((float)i + 1.0f);
            d.duration_ns = 100000000LL;
            d.easing = lnv_easing_preset(LNV_EASE_STANDARD);
        } else if ((i % 3u) == 1u) {
            d.flags |= LNV_ANIM_SPRING;
            d.from = lnv_anim_value_f32(0.0f);
            d.to = lnv_anim_value_f32(10.0f);
            d.spring = lnv_spring_from_ratio(1.0f, 300.0f);
        } else {
            d.keyframes = kfs;
            d.keyframe_count = 3u;
            d.duration_ns = 100000000LL;
        }
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &handles[i]), LNV_OK);
    }
    /* Run one warm-up cycle so all AUTO_DESTROY slots & kf pool blocks are recycled once */
    LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 5000000000LL), LNV_OK);
    LNV_CHECK_EQ_INT(lnv_anim_driver_count(f.drv), 0u);

    /* Measure 1000 frames of 64 live animations (including AUTO_DESTROY + recreation): 0 allocs! */
    lnv_tracking_allocator_stats(&f.tracker, &before);
    for (frame = 0; frame < 1000; ++frame) {
        int64_t t_ns = 5000000000LL + (int64_t)(frame + 1) * 16666667LL;
        if (lnv_anim_driver_count(f.drv) == 0u) {
            for (i = 0u; i < 64u; ++i) {
                LnvAnimDesc d;
                memset(&d, 0, sizeof(d));
                d.size = (uint32_t)sizeof(d);
                d.clock = LNV_ANIM_CLOCK_UI;
                d.flags = LNV_ANIM_AUTO_DESTROY;
                if ((i % 3u) == 0u) {
                    d.from = lnv_anim_value_f32(0.0f);
                    d.to = lnv_anim_value_f32((float)i + 1.0f);
                    d.duration_ns = 100000000LL;
                    d.easing = lnv_easing_preset(LNV_EASE_STANDARD);
                } else if ((i % 3u) == 1u) {
                    d.flags |= LNV_ANIM_SPRING;
                    d.from = lnv_anim_value_f32(0.0f);
                    d.to = lnv_anim_value_f32(10.0f);
                    d.spring = lnv_spring_from_ratio(1.0f, 300.0f);
                } else {
                    d.keyframes = kfs;
                    d.keyframe_count = 3u;
                    d.duration_ns = 100000000LL;
                }
                LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &handles[i]), LNV_OK);
            }
        }
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, t_ns), LNV_OK);
    }
    lnv_tracking_allocator_stats(&f.tracker, &after);
    LNV_CHECK_EQ_INT(after.total_count, before.total_count);

    anim_fx_destroy(&f);
}

/* ---- 8. Lifecycle, reentrancy, Debug-assert / Release-log, reduced motion, thread check ------ */

typedef struct ReentState {
    LnvAnimDriver *drv;
    LnvAnim victim;
    LnvAnim spawned;
    int self_completed;
    LnvResult step_res;
    bool test_destroy_driver;
    bool test_reentrant_step;
} ReentState;

#if defined(LNV_DEBUG)
static jmp_buf g_anim_panic_jmp;
static volatile int g_anim_panic_hits = 0;

static void anim_test_panic_handler(const char *file, int line, const char *message, void *user)
{
    (void)file;
    (void)line;
    (void)message;
    (void)user;
    g_anim_panic_hits++;
    longjmp(g_anim_panic_jmp, 1);
}
#endif

static void cb_reent_update(const LnvAnimCallbackInfo *info, void *user)
{
    ReentState *st = (ReentState *)user;
    if (st->test_destroy_driver) {
#if defined(LNV_DEBUG)
        if (setjmp(g_anim_panic_jmp) == 0) {
            lnv_anim_driver_destroy(st->drv);
        }
#else
        lnv_anim_driver_destroy(st->drv);
#endif
        return;
    }
    if (st->test_reentrant_step) {
#if defined(LNV_DEBUG)
        if (setjmp(g_anim_panic_jmp) == 0) {
            st->step_res = lnv_anim_driver_step_clock(st->drv, LNV_ANIM_CLOCK_UI, 999, 0u);
        }
#else
        st->step_res = lnv_anim_driver_step_clock(st->drv, LNV_ANIM_CLOCK_UI, 999, 0u);
#endif
        return;
    }

    /* Allowed inside callback: destroy another animation, destroy self, and create a new animation. */
    if (st->victim.id != 0u) {
        lnv_anim_destroy(st->drv, st->victim);
        st->victim.id = 0u;
    }
    if (st->spawned.id == 0u) {
        LnvAnimDesc nd;
        memset(&nd, 0, sizeof(nd));
        nd.size = (uint32_t)sizeof(nd);
        nd.from = lnv_anim_value_f32(0.0f);
        nd.to = lnv_anim_value_f32(1.0f);
        nd.duration_ns = 100000000LL;
        (void)lnv_anim_create(st->drv, &nd, &st->spawned);
    }
    lnv_anim_destroy(st->drv, info->anim);
}

static void cb_reent_complete(const LnvAnimCallbackInfo *info, void *user)
{
    ReentState *st = (ReentState *)user;
    (void)info;
    st->self_completed++;
}

typedef struct WorkerThreadArg {
    LnvAnimDriver *drv;
    LnvAnim live_anim;
    LnvResult step_res;
    LnvResult create_res;
    LnvAnimState state_res;
    float progress_res;
    bool active_res;
    int64_t deadline_res;
    uint32_t count_res;
    bool reduced_res;
    int debug_panics;
} WorkerThreadArg;

static void worker_thread_fn(void *user)
{
    WorkerThreadArg *a = (WorkerThreadArg *)user;
    LnvAnimDesc d;
    LnvAnim h = {0};
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.from = lnv_anim_value_f32(0.0f);
    d.to = lnv_anim_value_f32(1.0f);
    d.duration_ns = 100000000LL;
    a->step_res = lnv_anim_driver_step(a->drv, 100);
    a->create_res = lnv_anim_create(a->drv, &d, &h);

    /* Exercise all 8 owner-thread void/query functions from a non-owner thread. */
#if defined(LNV_DEBUG)
    g_anim_panic_hits = 0;
    lnv_set_panic_handler(anim_test_panic_handler, NULL);
    if (setjmp(g_anim_panic_jmp) == 0) { lnv_anim_destroy(a->drv, a->live_anim); }
    if (setjmp(g_anim_panic_jmp) == 0) { a->state_res = lnv_anim_state(a->drv, a->live_anim); }
    if (setjmp(g_anim_panic_jmp) == 0) { a->progress_res = lnv_anim_progress(a->drv, a->live_anim); }
    if (setjmp(g_anim_panic_jmp) == 0) { a->active_res = lnv_anim_driver_is_active(a->drv, LNV_ANIM_CLOCK_UI); }
    if (setjmp(g_anim_panic_jmp) == 0) { a->deadline_res = lnv_anim_driver_next_deadline_ns(a->drv, LNV_ANIM_CLOCK_UI); }
    if (setjmp(g_anim_panic_jmp) == 0) { a->count_res = lnv_anim_driver_count(a->drv); }
    if (setjmp(g_anim_panic_jmp) == 0) { lnv_anim_driver_set_reduced_motion(a->drv, true); }
    if (setjmp(g_anim_panic_jmp) == 0) { a->reduced_res = lnv_anim_driver_reduced_motion(a->drv); }
    lnv_set_panic_handler(NULL, NULL);
    a->debug_panics = g_anim_panic_hits;
#else
    lnv_anim_destroy(a->drv, a->live_anim);
    a->state_res = lnv_anim_state(a->drv, a->live_anim);
    a->progress_res = lnv_anim_progress(a->drv, a->live_anim);
    a->active_res = lnv_anim_driver_is_active(a->drv, LNV_ANIM_CLOCK_UI);
    a->deadline_res = lnv_anim_driver_next_deadline_ns(a->drv, LNV_ANIM_CLOCK_UI);
    a->count_res = lnv_anim_driver_count(a->drv);
    lnv_anim_driver_set_reduced_motion(a->drv, true);
    a->reduced_res = lnv_anim_driver_reduced_motion(a->drv);
#endif
}

typedef struct OomDestroyState {
    LnvAnimDriver *drv;
    LnvAnim *victims;
    uint32_t victim_count;
    int fired;
} OomDestroyState;

static void cb_oom_destroy_update(const LnvAnimCallbackInfo *info, void *user)
{
    OomDestroyState *st = (OomDestroyState *)user;
    uint32_t i;
    st->fired++;
    if (st->victims != NULL) {
        for (i = 0u; i < st->victim_count; ++i) {
            if (st->victims[i].id != 0u) {
                lnv_anim_destroy(st->drv, st->victims[i]);
                st->victims[i].id = 0u;
            }
        }
        st->victims = NULL;
    }
    lnv_anim_destroy(st->drv, info->anim);
}

static void cb_abs_seek_noop(const LnvAnimCallbackInfo *info, void *user)
{
    int *hits = (int *)user;
    (void)info;
    (*hits)++;
}

static void test_lifecycle_and_safety(void)
{
    AnimFx f;
    LNV_REQUIRE(anim_fx_init(&f, 16u));

    /* 1. Forward-compat desc->size & invalid/spring+keyframes validation */
    {
        struct { LnvAnimDriverDesc base; uint32_t future; } big_dd;
        LnvAnimDriverDesc small_dd;
        LnvAnimDriver *tmp_drv = NULL;
        struct { LnvAnimDesc base; uint32_t future; } big_ad;
        LnvAnimDesc small_ad, bad_sp;
        LnvKeyframe kfs[2];
        LnvAnim h = {0};

        memset(&small_dd, 0, sizeof(small_dd));
        small_dd.size = 4u;
        LNV_CHECK_EQ_INT(lnv_anim_driver_create(f.ctx, &small_dd, &tmp_drv), LNV_ERR_INVALID_ARGUMENT);

        memset(&big_dd, 0, sizeof(big_dd));
        big_dd.base.size = (uint32_t)sizeof(big_dd);
        LNV_CHECK_EQ_INT(lnv_anim_driver_create(f.ctx, &big_dd.base, &tmp_drv), LNV_OK);
        lnv_anim_driver_destroy(tmp_drv);

        memset(&small_ad, 0, sizeof(small_ad));
        small_ad.size = 4u;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &small_ad, &h), LNV_ERR_INVALID_ARGUMENT);

        memset(&big_ad, 0, sizeof(big_ad));
        big_ad.base.size = (uint32_t)sizeof(big_ad);
        big_ad.base.from = lnv_anim_value_f32(0.0f);
        big_ad.base.to = lnv_anim_value_f32(1.0f);
        big_ad.base.duration_ns = 100000000LL;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &big_ad.base, &h), LNV_OK);
        lnv_anim_destroy(f.drv, h);

        /* LNV_ANIM_SPRING + keyframes must be rejected */
        memset(kfs, 0, sizeof(kfs));
        kfs[0].time_norm = 0.0f; kfs[0].value = lnv_anim_value_f32(0.0f);
        kfs[1].time_norm = 1.0f; kfs[1].value = lnv_anim_value_f32(1.0f);
        memset(&bad_sp, 0, sizeof(bad_sp));
        bad_sp.size = (uint32_t)sizeof(bad_sp);
        bad_sp.flags = LNV_ANIM_SPRING;
        bad_sp.from = lnv_anim_value_f32(0.0f);
        bad_sp.to = lnv_anim_value_f32(1.0f);
        bad_sp.keyframes = kfs;
        bad_sp.keyframe_count = 2u;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &bad_sp, &h), LNV_ERR_INVALID_ARGUMENT);
    }

    /* 2. Invalid/stale handle vs IDLE state */
    {
        LnvAnim null_h = {0}, paused_h = {0};
        LnvAnimDesc d;
        LnvAnimValue out;
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, null_h), LNV_ANIM_STATE_INVALID);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, null_h, &out), LNV_ERR_STALE_HANDLE);

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.flags = LNV_ANIM_START_PAUSED;
        d.from = lnv_anim_value_f32(1.0f);
        d.to = lnv_anim_value_f32(2.0f);
        d.duration_ns = 100000000LL;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &paused_h), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, paused_h), LNV_ANIM_STATE_IDLE);
        lnv_anim_destroy(f.drv, paused_h);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, paused_h), LNV_ANIM_STATE_INVALID);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, paused_h, &out), LNV_ERR_STALE_HANDLE);
    }

    /* 3. Allowed reentrant callback operations (destroy self + other + create new) */
    {
        ReentState st;
        LnvAnimDesc d;
        LnvAnim a1 = {0}, a2 = {0};
        memset(&st, 0, sizeof(st));
        st.drv = f.drv;

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.from = lnv_anim_value_f32(0.0f);
        d.to = lnv_anim_value_f32(10.0f);
        d.duration_ns = 100000000LL;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &a2), LNV_OK);
        st.victim = a2;

        d.on_update = cb_reent_update;
        d.on_complete = cb_reent_complete;
        d.user = &st;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &a1), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 0), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 50000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(st.self_completed, 0); /* destroyed itself inside on_update */
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a1), LNV_ANIM_STATE_INVALID);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a2), LNV_ANIM_STATE_INVALID);
        LNV_CHECK(st.spawned.id != 0u);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, st.spawned), LNV_ANIM_STATE_RUNNING);
        lnv_anim_destroy(f.drv, st.spawned);
    }

    /* 4. Forbidden callback calls: lnv_anim_driver_destroy (Debug assert + Release LNV_LOG_ERROR)
     *    and reentrant lnv_anim_driver_step_clock (Debug assert + Release LNV_ERR_PRECONDITION). */
    {
        ReentState st;
        LnvAnimDesc d;
        LnvAnim a = {0};
        int err_before = f.log.errors;
        memset(&st, 0, sizeof(st));
        st.drv = f.drv;
        st.test_destroy_driver = true;

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.from = lnv_anim_value_f32(0.0f);
        d.to = lnv_anim_value_f32(10.0f);
        d.duration_ns = 5000000000LL;
        d.on_update = cb_reent_update;
        d.user = &st;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &a), LNV_OK);

#if defined(LNV_DEBUG)
        g_anim_panic_hits = 0;
        lnv_set_panic_handler(anim_test_panic_handler, NULL);
#endif
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 100000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 150000000LL), LNV_OK);
#if defined(LNV_DEBUG)
        lnv_set_panic_handler(NULL, NULL);
        LNV_CHECK(g_anim_panic_hits >= 1); /* Confirmed Debug asserts on destroy inside callback */
#endif
        LNV_CHECK(f.log.errors > err_before); /* Confirmed LNV_LOG_ERROR logged (even in Release!) */

        /* Now test reentrant step_clock inside callback */
        st.test_destroy_driver = false;
        st.test_reentrant_step = true;
        st.step_res = LNV_OK;
#if defined(LNV_DEBUG)
        g_anim_panic_hits = 0;
        lnv_set_panic_handler(anim_test_panic_handler, NULL);
#endif
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 200000000LL), LNV_OK);
#if defined(LNV_DEBUG)
        lnv_set_panic_handler(NULL, NULL);
        LNV_CHECK(g_anim_panic_hits >= 1);
#else
        LNV_CHECK_EQ_INT(st.step_res, LNV_ERR_PRECONDITION);
#endif
        lnv_anim_destroy(f.drv, a);
    }

    /* 5. Reduced motion: non-ESSENTIAL completes in 1 step; ESSENTIAL runs normally */
    {
        LnvAnimDesc d_norm, d_ess;
        LnvAnim a_norm = {0}, a_ess = {0};
        LnvAnimValue vn, ve;
        lnv_anim_driver_set_reduced_motion(f.drv, true);
        LNV_CHECK(lnv_anim_driver_reduced_motion(f.drv));

        /* Establish base UI clock time = 2.0 s before creating test animations */
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 2000000000LL), LNV_OK);

        memset(&d_norm, 0, sizeof(d_norm));
        d_norm.size = (uint32_t)sizeof(d_norm);
        d_norm.from = lnv_anim_value_f32(0.0f);
        d_norm.to = lnv_anim_value_f32(100.0f);
        d_norm.delay_ns = 500000000LL;
        d_norm.duration_ns = 1000000000LL;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d_norm, &a_norm), LNV_OK);

        d_ess = d_norm;
        d_ess.delay_ns = 0;
        d_ess.flags = LNV_ANIM_ESSENTIAL;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d_ess, &a_ess), LNV_OK);

        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 2000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_norm), LNV_ANIM_STATE_FINISHED);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a_norm, &vn), LNV_OK);
        LNV_CHECK(vn.v.f32 == 100.0f);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_ess), LNV_ANIM_STATE_RUNNING);

        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 2500000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, a_ess), LNV_ANIM_STATE_RUNNING);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a_ess, &ve), LNV_OK);
        LNV_CHECK(fabsf(ve.v.f32 - 50.0f) < 1e-4f);

        lnv_anim_driver_set_reduced_motion(f.drv, false);
        lnv_anim_destroy(f.drv, a_norm);
        lnv_anim_destroy(f.drv, a_ess);
    }

    /* 6. Cross-thread calls return LNV_ERR_WRONG_THREAD and assert/log on all 8 void/query functions. */
    {
        WorkerThreadArg wa;
        LnvThread *th = NULL;
        LnvAnimDesc d;
        LnvAnim live = {0};
        int err_before;

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.from = lnv_anim_value_f32(0.0f);
        d.to = lnv_anim_value_f32(100.0f);
        d.duration_ns = 1000000000LL;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &live), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 3000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(f.drv, 3250000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, live), LNV_ANIM_STATE_RUNNING);
        LNV_CHECK(!lnv_anim_driver_reduced_motion(f.drv));

        err_before = f.log.errors;
        memset(&wa, 0, sizeof(wa));
        wa.drv = f.drv;
        wa.live_anim = live;
        wa.state_res = LNV_ANIM_STATE_RUNNING;
        wa.progress_res = 0.5f;
        wa.active_res = true;
        wa.deadline_res = 12345;
        wa.count_res = 99u;
        wa.reduced_res = true;
        LNV_CHECK_EQ_INT(lnv_thread_create(lnv_default_allocator(), worker_thread_fn, &wa,
                                           "anim_wrong_thread", &th), LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(wa.step_res, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(wa.create_res, LNV_ERR_WRONG_THREAD);
        LNV_CHECK(f.log.errors >= err_before + 8);
#if defined(LNV_DEBUG)
        LNV_CHECK_EQ_INT(wa.debug_panics, 8);
#else
        LNV_CHECK_EQ_INT(wa.state_res, LNV_ANIM_STATE_INVALID);
        LNV_CHECK(wa.progress_res == 0.0f);
        LNV_CHECK(!wa.active_res);
        LNV_CHECK_EQ_INT(wa.deadline_res, 0);
        LNV_CHECK_EQ_INT(wa.count_res, 0u);
        LNV_CHECK(!wa.reduced_res);
#endif
        /* Verify wrong-thread destroy and set_reduced_motion did NOT mutate driver state. */
        LNV_CHECK_EQ_INT(lnv_anim_state(f.drv, live), LNV_ANIM_STATE_RUNNING);
        LNV_CHECK_EQ_INT(lnv_anim_driver_count(f.drv), 1u);
        LNV_CHECK(!lnv_anim_driver_reduced_motion(f.drv));
        lnv_anim_destroy(f.drv, live);
    }

    /* 7. Pre-grown step_handles & pending_destroys: create 70 animations (exceeding initial_capacity=1
     *    and the 64-slot initial buffer), then inject OOM; stepping and destroying all 70 inside the
     *    callback must succeed with zero allocations (without pre-growth in lnv_anim_create, old code
     *    fails reallocating step_handles / pending_destroys from 64 -> 128 under OOM). */
    {
        AnimFx oom_fx;
        OomDestroyState ost;
        LnvAnimDesc d;
        LnvAnim victims[69];
        LnvAnim trigger = {0};
        uint32_t i;

        LNV_REQUIRE(anim_fx_init(&oom_fx, 1u));
        memset(victims, 0, sizeof(victims));
        memset(&ost, 0, sizeof(ost));
        ost.drv = oom_fx.drv;
        ost.victims = victims;
        ost.victim_count = 69u;

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.from = lnv_anim_value_f32(0.0f);
        d.to = lnv_anim_value_f32(50.0f);
        d.duration_ns = 1000000000LL;
        for (i = 0u; i < 69u; ++i) {
            LNV_CHECK_EQ_INT(lnv_anim_create(oom_fx.drv, &d, &victims[i]), LNV_OK);
        }

        d.on_update = cb_oom_destroy_update;
        d.user = &ost;
        LNV_CHECK_EQ_INT(lnv_anim_create(oom_fx.drv, &d, &trigger), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_count(oom_fx.drv), 70u);

        /* Inject OOM on all subsequent heap allocations: stepping and destroying 70 handles must not allocate. */
        lnv_tracking_allocator_fail_after(&oom_fx.tracker, 0);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(oom_fx.drv, 4000000000LL), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step(oom_fx.drv, 4200000000LL), LNV_OK);
        lnv_tracking_allocator_fail_after(&oom_fx.tracker, -1);

        LNV_CHECK(ost.fired >= 1);
        LNV_CHECK_EQ_INT(lnv_anim_driver_count(oom_fx.drv), 0u);
        LNV_CHECK_EQ_INT(lnv_anim_state(oom_fx.drv, trigger), LNV_ANIM_STATE_INVALID);
        for (i = 0u; i < 69u; ++i) {
            LNV_CHECK_EQ_INT(lnv_anim_state(oom_fx.drv, victims[i]), LNV_ANIM_STATE_INVALID);
        }
        anim_fx_destroy(&oom_fx);
    }

    /* 8. lnv_anim_seek on LNV_ANIM_ABSOLUTE_CLOCK returns LNV_ERR_UNSUPPORTED without firing callbacks. */
    {
        LnvAnimDesc d;
        LnvAnim a = {0};
        LnvAnimValue val;
        int cb_hits = 0;

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.clock = LNV_ANIM_CLOCK_CONTENT;
        d.flags = LNV_ANIM_ABSOLUTE_CLOCK;
        d.start_time_ns = 1000000000LL;
        d.duration_ns = 1000000000LL;
        d.from = lnv_anim_value_f32(10.0f);
        d.to = lnv_anim_value_f32(20.0f);
        d.on_update = cb_abs_seek_noop;
        d.user = &cb_hits;
        LNV_CHECK_EQ_INT(lnv_anim_create(f.drv, &d, &a), LNV_OK);
        LNV_CHECK_EQ_INT(lnv_anim_driver_step_clock(f.drv, LNV_ANIM_CLOCK_CONTENT, 1200000000LL, 0u), LNV_OK);
        LNV_CHECK_EQ_INT(cb_hits, 1);

        LNV_CHECK_EQ_INT(lnv_anim_seek(f.drv, a, 500000000LL), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(cb_hits, 1);
        LNV_CHECK_EQ_INT(lnv_anim_get_value(f.drv, a, &val), LNV_OK);
        LNV_CHECK(fabsf(val.v.f32 - 12.0f) < 1e-4f);
        lnv_anim_destroy(f.drv, a);
    }

    anim_fx_destroy(&f);
}

LNV_TEST_SUITE(anim_core) = {
    {"anim.easing", test_easing},
    {"anim.springs", test_springs},
    {"anim.color_and_transform", test_color_and_transform},
    {"anim.keyframes", test_keyframes},
    {"anim.refresh_rate_determinism", test_refresh_rate_determinism},
    {"anim.clocks_and_seek", test_clocks_and_seek},
    {"anim.steady_state_zero_alloc", test_steady_state_zero_alloc},
    {"anim.lifecycle_and_safety", test_lifecycle_and_safety},
};
LNV_TEST_SUITE_COUNT(anim_core);
