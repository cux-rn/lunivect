/*
 * Lunivect Core - T6-FX-01 unit tests: corner shape params, Oklab/OKLCH, contrast, HCT palette.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"

#include <math.h>
#include <stdlib.h>

static bool near_f_(float a, float b, float tol)
{
    return isfinite(a) && isfinite(b) && fabsf(a - b) <= tol;
}

/* Exact Figma cubic-Bezier + circular-arc continuous-curvature corner in first quadrant.
 * Follows the RFC-0029 Rev 2 §2.1 reference construction (two symmetric cubic Beziers + arc). */
typedef struct CornerPt_ { double x, y; } CornerPt_;

static CornerPt_ eval_cubic_(CornerPt_ p0, CornerPt_ p1, CornerPt_ p2, CornerPt_ p3, double t)
{
    double u = 1.0 - t;
    double b0 = u * u * u;
    double b1 = 3.0 * u * u * t;
    double b2 = 3.0 * u * t * t;
    double b3 = t * t * t;
    CornerPt_ r;
    r.x = b0 * p0.x + b1 * p1.x + b2 * p2.x + b3 * p3.x;
    r.y = b0 * p0.y + b1 * p1.y + b2 * p2.y + b3 * p3.y;
    return r;
}

static void sample_figma_corner_(double r, double s, CornerPt_ *out, int *out_n)
{
    const double pi = 3.14159265358979323846;
    int i, idx = 0;
    if (s <= 0.0) {
        for (i = 0; i <= 512; ++i) {
            double ang = pi + (pi * 0.5) * ((double)i / 512.0);
            out[idx].x = r + r * cos(ang);
            out[idx].y = r + r * sin(ang);
            ++idx;
        }
        *out_n = idx;
        return;
    }
    {
        double p = (1.0 + s) * r;
        double angle_alpha = (45.0 * s) * (pi / 180.0);
        double angle_beta = (90.0 * (1.0 - s)) * (pi / 180.0);
        double p3_to_p4 = r * tan(angle_alpha * 0.5);
        double arc_len = sin(angle_beta * 0.5) * r * sqrt(2.0);
        double c_proj = p3_to_p4 * cos(angle_alpha);
        double d_proj = c_proj * tan(angle_alpha);
        double b_len = (p - arc_len - c_proj - d_proj) / 3.0;
        double a_len = 2.0 * b_len;
        CornerPt_ p0 = { p, 0.0 };
        CornerPt_ p1 = { p - a_len, 0.0 };
        CornerPt_ p2 = { p - a_len - b_len, 0.0 };
        CornerPt_ p3 = { p - a_len - b_len - c_proj, d_proj };
        CornerPt_ q0 = { 0.0, p };
        CornerPt_ q1 = { 0.0, p - a_len };
        CornerPt_ q2 = { 0.0, p - a_len - b_len };
        CornerPt_ q3 = { d_proj, p - a_len - b_len - c_proj };
        double ang_start = atan2(p3.y - r, p3.x - r);
        double ang_end = atan2(q3.y - r, q3.x - r);
        for (i = 0; i <= 256; ++i) {
            out[idx++] = eval_cubic_(p0, p1, p2, p3, (double)i / 256.0);
        }
        for (i = 1; i < 256; ++i) {
            double ang = ang_start + (ang_end - ang_start) * ((double)i / 256.0);
            out[idx].x = r + r * cos(ang);
            out[idx].y = r + r * sin(ang);
            ++idx;
        }
        for (i = 0; i <= 256; ++i) {
            out[idx++] = eval_cubic_(q3, q2, q1, q0, (double)i / 256.0);
        }
    }
    *out_n = idx;
}

static double hausdorff_sym_(const CornerPt_ *a, int na, const CornerPt_ *b, int nb)
{
    double max_ab = 0.0, max_ba = 0.0;
    int i, j;
    for (i = 0; i < na; ++i) {
        double best = 1e30;
        for (j = 0; j < nb; ++j) {
            double dx = a[i].x - b[j].x;
            double dy = a[i].y - b[j].y;
            double d = dx * dx + dy * dy;
            if (d < best) best = d;
        }
        if (best > max_ab) max_ab = best;
    }
    for (j = 0; j < nb; ++j) {
        double best = 1e30;
        for (i = 0; i < na; ++i) {
            double dx = a[i].x - b[j].x;
            double dy = a[i].y - b[j].y;
            double d = dx * dx + dy * dy;
            if (d < best) best = d;
        }
        if (best > max_ba) max_ba = best;
    }
    return sqrt(max_ab > max_ba ? max_ab : max_ba);
}

static void test_corner_shape_defaults_and_css(void)
{
    const float nan_v = (float)nan("");
    const float pos_inf = (float)HUGE_VAL;
    const float neg_inf = -(float)HUGE_VAL;
    LnvCornerShape s;

    s = lnv_corner_shape_default(12.0f);
    LNV_CHECK_EQ_U64(s.size, sizeof(LnvCornerShape));
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_ROUND);
    LNV_CHECK(near_f_(s.top_left, 12.0f, 1e-6f));
    LNV_CHECK(near_f_(s.top_right, 12.0f, 1e-6f));
    LNV_CHECK(near_f_(s.bottom_right, 12.0f, 1e-6f));
    LNV_CHECK(near_f_(s.bottom_left, 12.0f, 1e-6f));
    LNV_CHECK(near_f_(s.smoothing, 0.0f, 1e-6f));
    LNV_CHECK(near_f_(s.exponent, 2.0f, 1e-6f));

    /* Non-finite / negative radii clamp to 0. */
    s = lnv_corner_shape_default(-5.0f);
    LNV_CHECK(near_f_(s.top_left, 0.0f, 1e-6f));
    s = lnv_corner_shape_default(nan_v);
    LNV_CHECK(near_f_(s.top_left, 0.0f, 1e-6f));
    s = lnv_corner_shape_default(pos_inf);
    LNV_CHECK(near_f_(s.top_left, 0.0f, 1e-6f));
    s = lnv_corner_shape_default(neg_inf);
    LNV_CHECK(near_f_(s.top_left, 0.0f, 1e-6f));

    /* CSS superellipse(K) mappings: n = 2^K (K = 1, 2, 0, -1, -inf, +inf, NaN). */
    s = lnv_corner_shape_from_css_superellipse(16.0f, 1.0f);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_SUPERELLIPSE);
    LNV_CHECK(near_f_(s.exponent, 2.0f, 1e-5f));
    LNV_CHECK(near_f_(s.top_left, 16.0f, 1e-6f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, 2.0f);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_SUPERELLIPSE);
    LNV_CHECK(near_f_(s.exponent, 4.0f, 1e-5f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, 0.0f);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_SUPERELLIPSE);
    LNV_CHECK(near_f_(s.exponent, 1.0f, 1e-5f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, -1.0f);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_SUPERELLIPSE);
    LNV_CHECK(near_f_(s.exponent, 0.5f, 1e-5f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, 0.5f);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_SUPERELLIPSE);
    LNV_CHECK(near_f_(s.exponent, 1.41421356f, 1e-5f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, neg_inf);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_NOTCH);
    LNV_CHECK(near_f_(s.top_left, 16.0f, 1e-6f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, pos_inf);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_ROUND);
    LNV_CHECK(near_f_(s.top_left, 0.0f, 1e-6f));
    LNV_CHECK(near_f_(s.bottom_right, 0.0f, 1e-6f));

    s = lnv_corner_shape_from_css_superellipse(16.0f, nan_v);
    LNV_CHECK_EQ_U64(s.kind, LNV_CORNER_SHAPE_ROUND);
    LNV_CHECK(near_f_(s.exponent, 2.0f, 1e-5f));
    LNV_CHECK(near_f_(s.top_left, 16.0f, 1e-6f));

    /* Exponent clamp to [0.0625, 64.0]. */
    s = lnv_corner_shape_from_css_superellipse(8.0f, -10.0f);
    LNV_CHECK(near_f_(s.exponent, 0.0625f, 1e-6f));
    s = lnv_corner_shape_from_css_superellipse(8.0f, 10.0f);
    LNV_CHECK(near_f_(s.exponent, 64.0f, 1e-5f));
}

static void test_corner_smoothing_exponent_and_hausdorff(void)
{
    const float nan_v = (float)nan("");
    const float pos_inf = (float)HUGE_VAL;
    const float neg_inf = -(float)HUGE_VAL;
    float prev;
    int step;

    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(0.0f), 2.0f, 1e-5f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(-0.5f), 2.0f, 1e-5f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(nan_v), 2.0f, 1e-5f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(pos_inf), 2.0f, 1e-5f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(neg_inf), 2.0f, 1e-5f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(0.6f), 3.428f, 0.005f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(1.0f), 4.377f, 0.005f));
    LNV_CHECK(near_f_(lnv_corner_smoothing_to_exponent(2.0f), lnv_corner_smoothing_to_exponent(1.0f), 1e-6f));

    /* Monotonic non-decreasing across [0, 1]. */
    prev = 0.0f;
    for (step = 0; step <= 100; ++step) {
        float s = (float)step / 100.0f;
        float n = lnv_corner_smoothing_to_exponent(s);
        LNV_CHECK(isfinite(n) && n >= 2.0f);
        LNV_CHECK(n >= prev);
        prev = n;
    }

    /* Compare exact Figma cubic-Bezier corner against superellipse SDF approximation with L_eff=(1+s)*R.
     * Dense sampling avoids measuring discretization error (real deviation ~1.65% R at s=0.6, ~1.81% R max). */
    for (step = 0; step <= 10; ++step) {
        const double s = (double)step / 10.0;
        const double r = 100.0;
        const double l_eff = (1.0 + s) * r;
        const double n = (double)lnv_corner_smoothing_to_exponent((float)s);
        CornerPt_ figma[800];
        CornerPt_ se[2049];
        int nf = 0, i;
        double h;

        sample_figma_corner_(r, s, figma, &nf);
        {
            /* Uniform u in [0, 2^(-1/n)] mirrored across 45 deg guarantees |dy/dx| <= 1 everywhere. */
            const double u_max = pow(0.5, 1.0 / n);
            for (i = 0; i <= 1024; ++i) {
                double u = u_max * ((double)i / 1024.0);
                double rem = 1.0 - pow(u, n);
                double v = pow(rem > 0.0 ? rem : 0.0, 1.0 / n);
                se[i].x = l_eff * (1.0 - u);
                se[i].y = l_eff * (1.0 - v);
            }
            for (i = 1; i <= 1024; ++i) {
                se[1024 + i].x = se[1024 - i].y;
                se[1024 + i].y = se[1024 - i].x;
            }
        }
        h = hausdorff_sym_(figma, nf, se, 2049) / r;
        if (step == 6) {
            LNV_CHECK(h <= 0.0175);
        }
        LNV_CHECK(h <= 0.020);
    }
}

static void test_oklab_oklch_roundtrip_and_safety(void)
{
    const float nan_v = (float)nan("");
    const float pos_inf = (float)HUGE_VAL;
    const float neg_inf = -(float)HUGE_VAL;
    int ri, gi, bi;
    int max_err = 0;
    LnvOklab bad_lab;
    LnvOklch bad_lch;
    LnvColor bad_lin;
    LnvColor8 c;

    /* Grid across full RGB cube (16 steps per channel + endpoints) => 17^3 = 4913 colors. */
    for (ri = 0; ri <= 255; ri = (ri == 240 ? 255 : ri + 16)) {
        for (gi = 0; gi <= 255; gi = (gi == 240 ? 255 : gi + 16)) {
            for (bi = 0; bi <= 255; bi = (bi == 240 ? 255 : bi + 16)) {
                LnvColor8 src = lnv_color8((uint8_t)ri, (uint8_t)gi, (uint8_t)bi, 187u);
                LnvOklab lab = lnv_color_to_oklab(src);
                LnvColor8 rt = lnv_oklab_to_color(lab);
                int dr = abs((int)src.r - (int)rt.r);
                int dg = abs((int)src.g - (int)rt.g);
                int db = abs((int)src.b - (int)rt.b);
                int da = abs((int)src.a - (int)rt.a);
                LnvOklch lch = lnv_color_to_oklch(src);
                LnvColor8 rt2 = lnv_oklch_to_color(lch);
                LNV_CHECK(isfinite(lab.L) && isfinite(lab.a) && isfinite(lab.b) && isfinite(lab.alpha));
                LNV_CHECK(isfinite(lch.L) && isfinite(lch.C) && isfinite(lch.h_deg) && isfinite(lch.alpha));
                LNV_CHECK(lch.h_deg >= 0.0f && lch.h_deg < 360.0f);
                if (ri == gi && gi == bi) {
                    LNV_CHECK(near_f_(lch.h_deg, 0.0f, 1e-6f));
                    LNV_CHECK(near_f_(lch.C, 0.0f, 1e-5f));
                }
                if (dr > max_err) max_err = dr;
                if (dg > max_err) max_err = dg;
                if (db > max_err) max_err = db;
                LNV_CHECK(da == 0);
                LNV_CHECK(abs((int)src.r - (int)rt2.r) <= 1);
                LNV_CHECK(abs((int)src.g - (int)rt2.g) <= 1);
                LNV_CHECK(abs((int)src.b - (int)rt2.b) <= 1);
            }
        }
    }
    LNV_CHECK(max_err <= 1);

    /* HDR linear roundtrip (unclamped RGB > 1). */
    bad_lin.r = 2.5f; bad_lin.g = 0.5f; bad_lin.b = 0.0f; bad_lin.a = 1.0f;
    bad_lab = lnv_linear_to_oklab(bad_lin);
    LNV_CHECK(isfinite(bad_lab.L) && isfinite(bad_lab.a) && isfinite(bad_lab.b));
    bad_lin = lnv_oklab_to_linear(bad_lab);
    LNV_CHECK(near_f_(bad_lin.r, 2.5f, 1e-4f));
    LNV_CHECK(near_f_(bad_lin.g, 0.5f, 1e-4f));
    LNV_CHECK(near_f_(bad_lin.b, 0.0f, 1e-4f));

    /* Known published Ottosson Oklab reference values (catches coupled forward/inverse errors). */
    {
        static const struct {
            LnvColor8 srgb;
            float L, a, b;
        } k_refs[] = {
            {{0u, 0u, 0u, 255u},       0.000000f,  0.000000f,  0.000000f},
            {{255u, 255u, 255u, 255u}, 1.000000f,  0.000000f,  0.000000f},
            {{255u, 0u, 0u, 255u},     0.627955f,  0.224863f,  0.125846f},
            {{0u, 255u, 0u, 255u},     0.866440f, -0.233888f,  0.179498f},
            {{0u, 0u, 255u, 255u},     0.452014f, -0.032457f, -0.311528f},
            {{128u, 128u, 128u, 255u}, 0.599871f,  0.000000f,  0.000000f},
        };
        size_t ri2;
        for (ri2 = 0u; ri2 < sizeof(k_refs) / sizeof(k_refs[0]); ++ri2) {
            LnvOklab ref_lab = lnv_color_to_oklab(k_refs[ri2].srgb);
            LNV_CHECK(near_f_(ref_lab.L, k_refs[ri2].L, 1e-4f));
            LNV_CHECK(near_f_(ref_lab.a, k_refs[ri2].a, 1e-4f));
            LNV_CHECK(near_f_(ref_lab.b, k_refs[ri2].b, 1e-4f));
        }
    }

    /* Non-finite inputs must stay finite and not crash; unit clamp: +inf -> 1, -inf -> 0, NaN -> 0. */
    bad_lin.r = nan_v; bad_lin.g = pos_inf; bad_lin.b = neg_inf; bad_lin.a = nan_v;
    bad_lab = lnv_linear_to_oklab(bad_lin);
    LNV_CHECK(isfinite(bad_lab.L) && isfinite(bad_lab.a) && isfinite(bad_lab.b) && isfinite(bad_lab.alpha));
    LNV_CHECK(near_f_(bad_lab.alpha, 0.0f, 1e-6f));
    bad_lab.L = nan_v; bad_lab.a = pos_inf; bad_lab.b = neg_inf; bad_lab.alpha = pos_inf;
    bad_lin = lnv_oklab_to_linear(bad_lab);
    LNV_CHECK(isfinite(bad_lin.r) && isfinite(bad_lin.g) && isfinite(bad_lin.b) && isfinite(bad_lin.a));
    LNV_CHECK(near_f_(bad_lin.a, 1.0f, 1e-6f));
    c = lnv_oklab_to_color(bad_lab);
    LNV_CHECK_EQ_U64(c.a, 255u);
    bad_lab.alpha = neg_inf;
    LNV_CHECK_EQ_U64(lnv_oklab_to_color(bad_lab).a, 0u);
    bad_lab.alpha = nan_v;
    LNV_CHECK_EQ_U64(lnv_oklab_to_color(bad_lab).a, 0u);
    bad_lab.alpha = 1.5f;
    c = lnv_oklab_to_color(bad_lab);
    LNV_CHECK_EQ_U64(c.a, 255u);
    /* Huge finite input must not overflow to +/-inf in float output. */
    bad_lab.L = 1e38f; bad_lab.a = 1e38f; bad_lab.b = -1e38f; bad_lab.alpha = 0.5f;
    bad_lin = lnv_oklab_to_linear(bad_lab);
    LNV_CHECK(isfinite(bad_lin.r) && isfinite(bad_lin.g) && isfinite(bad_lin.b) && isfinite(bad_lin.a));
    /* Report 54 #5: huge finite Oklab lightness must clamp to white instead of collapsing to black. */
    bad_lab.L = 1e30f; bad_lab.a = 0.0f; bad_lab.b = 0.0f; bad_lab.alpha = 1.0f;
    c = lnv_oklab_to_color(bad_lab);
    LNV_CHECK_EQ_U64(c.r, 255u);
    LNV_CHECK_EQ_U64(c.g, 255u);
    LNV_CHECK_EQ_U64(c.b, 255u);
    LNV_CHECK_EQ_U64(c.a, 255u);

    bad_lch.L = nan_v; bad_lch.C = -pos_inf; bad_lch.h_deg = nan_v; bad_lch.alpha = neg_inf;
    c = lnv_oklch_to_color(bad_lch);
    LNV_CHECK_EQ_U64(c.a, 0u);
}

static void test_mix_adjust_contrast_and_gradient_enum(void)
{
    const float nan_v = (float)nan("");
    const LnvColor8 black = lnv_color8(0u, 0u, 0u, 255u);
    const LnvColor8 white = lnv_color8(255u, 255u, 255u, 255u);
    const LnvColor8 red = lnv_color8(255u, 0u, 0u, 255u);
    const LnvColor8 blue = lnv_color8(0u, 0u, 255u, 255u);
    const LnvColor8 red_t = lnv_color8(255u, 0u, 0u, 255u);
    const LnvColor8 transp = lnv_color8(0u, 255u, 0u, 0u);
    LnvColor8 m0, m1, m_nan, m_short, m_long, m_pre, lighter;
    LnvGradientSpace spaces[4];
    float ratio;

    /* WCAG 2.x contrast ratio. */
    ratio = lnv_color_contrast_ratio(black, white);
    LNV_CHECK(near_f_(ratio, 21.0f, 1e-3f));
    LNV_CHECK(near_f_(lnv_color_contrast_ratio(white, black), 21.0f, 1e-3f));
    LNV_CHECK(near_f_(lnv_color_contrast_ratio(red, red), 1.0f, 1e-4f));
    /* Alpha ignored per RFC-0029 §2.2. */
    LNV_CHECK(near_f_(lnv_color_contrast_ratio(lnv_color8(0u, 0u, 0u, 0u), lnv_color8(255u, 255u, 255u, 10u)), 21.0f, 1e-3f));

    /* Mixing endpoints, clamping (+inf -> 1, -inf -> 0, NaN -> 0). */
    m0 = lnv_color_mix_oklab(red, blue, -1.0f);
    m1 = lnv_color_mix_oklab(red, blue, 2.0f);
    m_nan = lnv_color_mix_oklab(red, blue, nan_v);
    LNV_CHECK_EQ_U64(m0.r, red.r);
    LNV_CHECK_EQ_U64(m1.b, blue.b);
    LNV_CHECK_EQ_U64(m_nan.r, red.r);
    LNV_CHECK_EQ_U64(lnv_color_mix_oklab(red, blue, (float)HUGE_VAL).b, blue.b);
    LNV_CHECK_EQ_U64(lnv_color_mix_oklab(red, blue, -(float)HUGE_VAL).r, red.r);

    /* Premultiplied alpha mix must keep red hue when mixing with transparent green. */
    m_pre = lnv_color_mix_oklab(red_t, transp, 0.5f);
    LNV_CHECK(m_pre.r > 200u && m_pre.g < 10u && m_pre.a >= 127u && m_pre.a <= 129u);

    /* OKLCH shorter vs longer hue arc differ across red -> blue. */
    m_short = lnv_color_mix_oklch(red, blue, 0.5f, true);
    m_long = lnv_color_mix_oklch(red, blue, 0.5f, false);
    LNV_CHECK(m_short.r != m_long.r || m_short.g != m_long.g || m_short.b != m_long.b);
    /* Report 54 #8: identical hues with shorter_hue = false do not wrap 360 deg. */
    {
        LnvColor8 m_same = lnv_color_mix_oklch(red, red, 0.5f, false);
        LNV_CHECK_EQ_U64(m_same.r, red.r);
        LNV_CHECK_EQ_U64(m_same.g, red.g);
        LNV_CHECK_EQ_U64(m_same.b, red.b);
        LNV_CHECK_EQ_U64(m_same.a, red.a);
    }
    /* NaN -> 0 on OKLCH mix too. */
    m_nan = lnv_color_mix_oklch(red, blue, nan_v, true);
    LNV_CHECK(abs((int)m_nan.r - (int)red.r) <= 1);

    /* Lightness adjustment (NaN is no-op within 1 LSB). */
    lighter = lnv_color_adjust_lightness(lnv_color8(64u, 96u, 160u, 255u), 0.2f);
    LNV_CHECK(lnv_color_to_oklab(lighter).L > lnv_color_to_oklab(lnv_color8(64u, 96u, 160u, 255u)).L);
    m_nan = lnv_color_adjust_lightness(lnv_color8(64u, 96u, 160u, 255u), nan_v);
    LNV_CHECK(abs((int)m_nan.r - 64) <= 1 && abs((int)m_nan.g - 96) <= 1 && abs((int)m_nan.b - 160) <= 1);

    /* Gradient space enum constants match RFC-0029 §2.2 values. */
    spaces[0] = LNV_GRADIENT_SPACE_SRGB;
    spaces[1] = LNV_GRADIENT_SPACE_LINEAR;
    spaces[2] = LNV_GRADIENT_SPACE_OKLAB;
    spaces[3] = LNV_GRADIENT_SPACE_OKLCH;
    LNV_CHECK_EQ_U64(spaces[0], 0u);
    LNV_CHECK_EQ_U64(spaces[1], 1u);
    LNV_CHECK_EQ_U64(spaces[2], 2u);
    LNV_CHECK_EQ_U64(spaces[3], 3u);
}

static double srgb8_to_lstar_(LnvColor8 c)
{
    LnvColor lin = lnv_color8_to_linear(c);
    double y = 0.2126729 * (double)lin.r + 0.7151522 * (double)lin.g + 0.0721750 * (double)lin.b;
    if (y <= (216.0 / 24389.0)) {
        return y * (24389.0 / 27.0);
    }
    return 116.0 * cbrt(y) - 16.0;
}

static void test_hct_tonal_palette(void)
{
    static const double k_tones[13] = {
        0.0, 10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0, 90.0, 95.0, 99.0, 100.0
    };
    static const LnvColor8 k_seeds[] = {
        {255u, 0u, 0u, 255u},
        {0u, 200u, 83u, 255u},
        {33u, 150u, 243u, 255u},
        {255u, 214u, 0u, 255u},
        {103u, 80u, 164u, 255u},
        {128u, 128u, 128u, 255u},
        {0u, 0u, 0u, 255u},
        {255u, 255u, 255u, 255u},
    };
    LnvTonalPalette pal = lnv_tonal_palette_default();
    LnvTonalPalette small;
    size_t si, ti;

    LNV_CHECK_EQ_U64(pal.size, sizeof(LnvTonalPalette));
    LNV_CHECK_EQ_INT(lnv_color_hct_palette_from_seed(k_seeds[0], NULL), LNV_ERR_INVALID_ARGUMENT);
    small = pal;
    small.size = (uint32_t)(sizeof(LnvTonalPalette) - 1u);
    LNV_CHECK_EQ_INT(lnv_color_hct_palette_from_seed(k_seeds[0], &small), LNV_ERR_INVALID_ARGUMENT);

    for (si = 0u; si < sizeof(k_seeds) / sizeof(k_seeds[0]); ++si) {
        double prev_l = -1.0;
        LnvOklch seed_lch = lnv_color_to_oklch(k_seeds[si]);
        bool is_chromatic = (seed_lch.C > 0.05f);
        LNV_CHECK_OK(lnv_color_hct_palette_from_seed(k_seeds[si], &pal));
        LNV_CHECK_EQ_U64(pal.size, sizeof(LnvTonalPalette));
        LNV_CHECK_EQ_U64(pal.tones[0].r, 0u);
        LNV_CHECK_EQ_U64(pal.tones[0].g, 0u);
        LNV_CHECK_EQ_U64(pal.tones[0].b, 0u);
        LNV_CHECK_EQ_U64(pal.tones[12].r, 255u);
        LNV_CHECK_EQ_U64(pal.tones[12].g, 255u);
        LNV_CHECK_EQ_U64(pal.tones[12].b, 255u);
        for (ti = 0u; ti < 13u; ++ti) {
            double ls = srgb8_to_lstar_(pal.tones[ti]);
            LnvOklch tlch = lnv_color_to_oklch(pal.tones[ti]);
            LNV_CHECK_EQ_U64(pal.tones[ti].a, 255u);
            LNV_CHECK(ls > prev_l);
            LNV_CHECK(fabs(ls - k_tones[ti]) <= 1.0);
            if (!is_chromatic) {
                LNV_CHECK(tlch.C <= 0.005f);
            } else if (ti >= 3u && ti <= 8u) {
                /* Mid-tones (30..80) must retain non-gray chroma and stay near seed hue. */
                float dh = fabsf(tlch.h_deg - seed_lch.h_deg);
                if (dh > 180.0f) dh = 360.0f - dh;
                LNV_CHECK(tlch.C >= 0.04f);
                LNV_CHECK(dh <= 25.0f);
            }
            prev_l = ls;
        }
    }
}

/* The chromaticity of linear sRGB light, through the matrix of IEC 61966-2-1. */
static void chromaticity_(LnvColor c, double *x, double *y)
{
    double X = 0.4123907993 * (double)c.r + 0.3575843394 * (double)c.g + 0.1804807884 * (double)c.b;
    double Y = 0.2126390059 * (double)c.r + 0.7151686788 * (double)c.g + 0.0721923154 * (double)c.b;
    double Z = 0.0193308187 * (double)c.r + 0.1191947798 * (double)c.g + 0.9505321522 * (double)c.b;
    *x = X / (X + Y + Z);
    *y = Y / (X + Y + Z);
}

static bool near8_(LnvColor8 c, int r, int g, int b)
{
    return abs((int)c.r - r) <= 1 && abs((int)c.g - g) <= 1 && abs((int)c.b - b) <= 1;
}

/* RFC-0055 section 4.1. */
static void test_wide_colors(void)
{
    static const double p3[4][5] = {
        {1, 0, 0, 0.680, 0.320}, {0, 1, 0, 0.265, 0.690}, {0, 0, 1, 0.150, 0.060}, {1, 1, 1, 0.3127, 0.3290}};
    LnvColor c, nan_c;
    LnvColor8 q, e;
    LnvOklch lch;
    uint32_t seed = 12345u;
    int i, k;

    for (i = 0; i < 4; ++i) {
        double x, y;
        c = lnv_color_p3((float)p3[i][0], (float)p3[i][1], (float)p3[i][2], 1.0f);
        chromaticity_(c, &x, &y);
        LNV_CHECK(fabs(x - p3[i][3]) < 1e-5);
        LNV_CHECK(fabs(y - p3[i][4]) < 1e-5);
    }
    /* Greys are the greys of sRGB; the curve goes on on both sides. */
    c = lnv_color_p3(0.5f, 0.5f, 0.5f, 0.25f);
    LNV_CHECK(near_f_(c.r, 0.2140411f, 1e-6f) && near_f_(c.g, c.r, 1e-6f) && near_f_(c.b, c.r, 1e-6f) && c.a == 0.25f);
    c = lnv_color_p3(-0.5f, -0.5f, -0.5f, 2.0f);
    LNV_CHECK(near_f_(c.r, -0.2140411f, 1e-6f) && near_f_(c.b, c.r, 1e-6f) && c.a == 1.0f);
    c = lnv_color_p3(NAN, INFINITY, 0.0f, NAN);
    LNV_CHECK(c.r == 0.0f && c.g == 0.0f && c.b == 0.0f && c.a == 0.0f);

    /* OKLCH without clamping says the same as with it, and keeps what does not fit. */
    lch.L = 0.7f;
    lch.C = 0.05f;
    lch.h_deg = 200.0f;
    lch.alpha = 0.5f;
    c = lnv_oklch_to_linear(lch);
    q = lnv_color_to_srgb8(c);
    e = lnv_oklch_to_color(lch);
    LNV_CHECK(q.r == e.r && q.g == e.g && q.b == e.b && q.a == e.a && q.a == 128u);
    lch.C = 0.4f;
    c = lnv_oklch_to_linear(lch);
    LNV_CHECK(c.r < -0.1f);
    LNV_CHECK(near_f_(lnv_linear_to_oklab(c).L, 0.7f, 1e-4f));
    lch.C = -1.0f;
    c = lnv_oklch_to_linear(lch);
    LNV_CHECK(near_f_(c.r, c.g, 1e-5f) && near_f_(c.g, c.b, 1e-5f));

    c = lnv_color_light(lnv_color8_to_linear(lnv_color8(255, 128, 0, 64)), 3.0f);
    LNV_CHECK(near_f_(c.r, 3.0f, 1e-6f) && near_f_(c.g, 0.6475815f, 1e-5f) && c.b == 0.0f && near_f_(c.a, 64.0f / 255.0f, 1e-7f));
    LNV_CHECK(lnv_color_light(c, -1.0f).r == 0.0f && lnv_color_light(c, NAN).r == 0.0f && lnv_color_light(c, 0.0f).a == c.a);

    /* Every colour of sRGB stays, the alpha too. */
    for (i = 0; i < 4096; ++i) {
        q = lnv_color8((uint8_t)((i & 15) * 17), (uint8_t)(((i >> 4) & 15) * 17), (uint8_t)((i >> 8) * 17), (uint8_t)(i & 255));
        e = lnv_color_fit_srgb8(lnv_color8_to_linear(q));
        LNV_CHECK(e.r == q.r && e.g == q.g && e.b == q.b && e.a == q.a);
    }
    /* Computed apart from this code (CSS Color 4, section 13.2.2, light above white scaled down in P3). */
    LNV_CHECK(near8_(lnv_color_fit_srgb8(lnv_color_p3(1, 0, 0, 1)), 255, 11, 11));
    LNV_CHECK(near8_(lnv_color_fit_srgb8(lnv_color_p3(0, 1, 0, 1)), 0, 251, 41));
    LNV_CHECK(near8_(lnv_color_fit_srgb8(lnv_color_p3(0, 0, 1, 1)), 0, 0, 255));
    LNV_CHECK(near8_(lnv_color_fit_srgb8(lnv_color_p3(1, 0.45f, 0.1f, 1)), 255, 113, 13));
    /* Twice as bright is the same colour once it is scaled back; white is white. */
    LNV_CHECK(near8_(lnv_color_fit_srgb8(lnv_color_light(lnv_color_p3(1, 0, 0, 1), 2.0f)), 255, 11, 11));
    LNV_CHECK(near8_(lnv_color_fit_srgb8(lnv_color_light(lnv_color8_to_linear(lnv_color8(255, 255, 255, 255)), 5.0f)), 255, 255, 255));

    /* Any colour of P3: lightness and hue stay as far as the eye can tell. */
    for (i = 0; i < 4000; ++i) {
        float v[3];
        LnvOklab a, b;
        double ca, cb, turn;
        for (k = 0; k < 3; ++k) {
            seed = seed * 1664525u + 1013904223u;
            v[k] = (float)(seed >> 8) / 16777215.0f;
        }
        c = lnv_color_p3(v[0], v[1], v[2], 1.0f);
        a = lnv_linear_to_oklab(c);
        b = lnv_color_to_oklab(lnv_color_fit_srgb8(c));
        LNV_CHECK(fabsf(a.L - b.L) < 0.025f);
        ca = sqrt((double)a.a * (double)a.a + (double)a.b * (double)a.b);
        cb = sqrt((double)b.a * (double)b.a + (double)b.b * (double)b.b);
        LNV_CHECK(cb < ca + 0.025);
        /* How far the result lies beside the line of its hue. */
        turn = fabs((double)a.a * (double)b.b - (double)a.b * (double)b.a) / (ca > 1e-3 ? ca : 1e-3);
        LNV_CHECK(turn < 0.025);
    }
    nan_c.r = NAN;
    nan_c.g = 2.0f;
    nan_c.b = -INFINITY;
    nan_c.a = NAN;
    q = lnv_color_fit_srgb8(nan_c);
    LNV_CHECK(q.g > 200u && q.a == 0u);
}

LNV_TEST_SUITE(fx01) = {
    {"fx01.corner_shape_defaults_and_css", test_corner_shape_defaults_and_css},
    {"fx01.corner_smoothing_exponent_and_hausdorff", test_corner_smoothing_exponent_and_hausdorff},
    {"fx01.oklab_oklch_roundtrip_and_safety", test_oklab_oklch_roundtrip_and_safety},
    {"fx01.mix_adjust_contrast_and_gradient_enum", test_mix_adjust_contrast_and_gradient_enum},
    {"fx01.hct_tonal_palette", test_hct_tonal_palette},
    {"fx01.wide_colors", test_wide_colors},
};
LNV_TEST_SUITE_COUNT(fx01);
