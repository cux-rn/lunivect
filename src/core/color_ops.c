/*
 * Lunivect Core - perceptual color spaces and tonal palette ops (RFC-0029 Rev 2 §2.2).
 * SPDX-License-Identifier: MIT
 *
 * Oklab/OKLCH use Bjorn Ottosson's revised linear-sRGB <-> LMS <-> Lab matrices.
 * HCT-style tonal palettes are implemented independently from published CAM16
 * (Li et al., 2017, Color Research & Application 42(6):703-718) and CIE 15:2004 L*
 * equations under standard D65 viewing conditions (L_A = 200/pi * 0.2, Y_b = 20, average).
 */
#include "lunivect/core/color_ops.h"

#include <float.h>
#include <math.h>

#define LNV_COLOR_PI_      3.14159265358979323846
#define LNV_COLOR_DEG2RAD_ (LNV_COLOR_PI_ / 180.0)
#define LNV_COLOR_RAD2DEG_ (180.0 / LNV_COLOR_PI_)

static double lnv_color_finite_(double v)
{
    return isfinite(v) ? v : 0.0;
}

static double lnv_color_clamp_unit_(double v)
{
    if (!(v == v)) return 0.0; /* NaN -> 0 */
    if (v <= 0.0) return 0.0;  /* includes -inf */
    if (v >= 1.0) return 1.0;  /* includes +inf */
    return v;
}

static double lnv_color_wrap_deg_(double deg)
{
    double r;
    if (!isfinite(deg)) return 0.0;
    r = fmod(deg, 360.0);
    if (r < 0.0) r += 360.0;
    if (r >= 360.0) r = 0.0;
    return r;
}

static float lnv_color_out_f_(double v)
{
    if (!isfinite(v)) return 0.0f;
    if (v > (double)FLT_MAX) return FLT_MAX;
    if (v < -(double)FLT_MAX) return -FLT_MAX;
    return (float)v;
}

static LnvOklab lnv_color_linear_to_oklab_d_(double r, double g, double b, double alpha)
{
    double l, m, s, l_, m_, s_;
    LnvOklab out;
    r = lnv_color_finite_(r);
    g = lnv_color_finite_(g);
    b = lnv_color_finite_(b);
    alpha = lnv_color_clamp_unit_(alpha);

    l = 0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b;
    m = 0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b;
    s = 0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b;

    l_ = cbrt(l);
    m_ = cbrt(m);
    s_ = cbrt(s);

    out.L = lnv_color_out_f_(0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_);
    out.a = lnv_color_out_f_(1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_);
    out.b = lnv_color_out_f_(0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_);
    out.alpha = (float)alpha;
    return out;
}

static void lnv_color_oklab_to_linear_d_(double L, double a, double b, double *out_r, double *out_g, double *out_b)
{
    double l_, m_, s_, l, m, s;
    L = lnv_color_finite_(L);
    a = lnv_color_finite_(a);
    b = lnv_color_finite_(b);

    l_ = L + 0.3963377774 * a + 0.2158037573 * b;
    m_ = L - 0.1055613458 * a - 0.0638541728 * b;
    s_ = L - 0.0894841775 * a - 1.2914855480 * b;

    l = l_ * l_ * l_;
    m = m_ * m_ * m_;
    s = s_ * s_ * s_;

    *out_r = lnv_color_finite_(4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s);
    *out_g = lnv_color_finite_(-1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s);
    *out_b = lnv_color_finite_(-0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s);
}

LnvOklab lnv_linear_to_oklab(LnvColor c)
{
    return lnv_color_linear_to_oklab_d_((double)c.r, (double)c.g, (double)c.b, (double)c.a);
}

LnvOklab lnv_color_to_oklab(LnvColor8 c)
{
    LnvColor lin = lnv_color8_to_linear(c);
    return lnv_linear_to_oklab(lin);
}

LnvColor lnv_oklab_to_linear(LnvOklab lab)
{
    double r, g, b;
    LnvColor out;
    lnv_color_oklab_to_linear_d_((double)lab.L, (double)lab.a, (double)lab.b, &r, &g, &b);
    out.r = lnv_color_out_f_(r);
    out.g = lnv_color_out_f_(g);
    out.b = lnv_color_out_f_(b);
    out.a = (float)lnv_color_clamp_unit_((double)lab.alpha);
    return out;
}

LnvColor8 lnv_oklab_to_color(LnvOklab lab)
{
    return lnv_color_to_srgb8(lnv_oklab_to_linear(lab));
}

LnvOklch lnv_color_to_oklch(LnvColor8 c)
{
    LnvOklab lab = lnv_color_to_oklab(c);
    double a = (double)lab.a;
    double b = (double)lab.b;
    double chroma = sqrt(a * a + b * b);
    LnvOklch out;
    out.L = lab.L;
    if (!(chroma > 1e-6)) {
        out.C = 0.0f;
        out.h_deg = 0.0f;
    } else {
        out.C = lnv_color_out_f_(chroma);
        out.h_deg = (float)lnv_color_wrap_deg_(atan2(b, a) * LNV_COLOR_RAD2DEG_);
    }
    out.alpha = lab.alpha;
    return out;
}

LnvColor lnv_oklch_to_linear(LnvOklch lch)
{
    double L = lnv_color_finite_((double)lch.L);
    double C = lnv_color_finite_((double)lch.C);
    double h = lnv_color_wrap_deg_((double)lch.h_deg);
    double rad = h * LNV_COLOR_DEG2RAD_;
    LnvOklab lab;
    if (C < 0.0) C = 0.0;
    lab.L = lnv_color_out_f_(L);
    lab.a = lnv_color_out_f_(C * cos(rad));
    lab.b = lnv_color_out_f_(C * sin(rad));
    lab.alpha = (float)lnv_color_clamp_unit_((double)lch.alpha);
    return lnv_oklab_to_linear(lab);
}

LnvColor8 lnv_oklch_to_color(LnvOklch lch)
{
    return lnv_color_to_srgb8(lnv_oklch_to_linear(lch));
}

LnvColor lnv_color_p3(float r, float g, float b, float a)
{
    LnvColor out;
    float in[3];
    double v[3];
    int i;
    in[0] = r;
    in[1] = g;
    in[2] = b;
    for (i = 0; i < 3; i++) {
        double x = lnv_color_finite_((double)in[i]);
        v[i] = x < 0.0 ? -(double)lnv_srgb_to_linear((float)-x) : (double)lnv_srgb_to_linear((float)x);
    }
    /* Display P3 to sRGB, both D65; test_fx01_core.c computes it again from the primaries. */
    out.r = lnv_color_out_f_(1.2249401762805598 * v[0] - 0.2249401762805600 * v[1]);
    out.g = lnv_color_out_f_(-0.0420569547096882 * v[0] + 1.0420569547096881 * v[1]);
    out.b = lnv_color_out_f_(-0.0196375545903344 * v[0] - 0.0786360455506319 * v[1] + 1.0982736001409663 * v[2]);
    out.a = (float)lnv_color_clamp_unit_((double)a);
    return out;
}

/* Rounding to 8 bits does not show more than this. */
#define LNV_COLOR_FITS_ 0.0005
/* Two colours this near in Oklab look the same (CSS Color 4, 13.2.2). */
#define LNV_COLOR_JND_  0.02

static bool lnv_color_fits_(const double c[3])
{
    int i;
    for (i = 0; i < 3; i++) {
        if (c[i] < -LNV_COLOR_FITS_ || c[i] > 1.0 + LNV_COLOR_FITS_) return false;
    }
    return true;
}

LnvColor8 lnv_color_fit_srgb8(LnvColor c)
{
    double v[3], cut[3], m, lo = 0.0, hi = 1.0;
    LnvOklab lab;
    int i, step;
    v[0] = lnv_color_finite_((double)c.r);
    v[1] = lnv_color_finite_((double)c.g);
    v[2] = lnv_color_finite_((double)c.b);
    c.a = (float)lnv_color_clamp_unit_((double)c.a);
    if (!lnv_color_fits_(v)) {
        /* Brighter than white: as bright as white. Measured in Display P3, so that its own colours are not made darker. */
        m = 0.8224619687143623 * v[0] + 0.1775380312856377 * v[1];
        m = fmax(m, 0.0331941988509616 * v[0] + 0.9668058011490385 * v[1]);
        m = fmax(m, 0.0170826307212003 * v[0] + 0.0723974406639635 * v[1] + 0.9105199286148362 * v[2]);
        if (m > 1.0) {
            for (i = 0; i < 3; i++) v[i] /= m;
        }
        lab = lnv_color_linear_to_oklab_d_(v[0], v[1], v[2], 1.0);
        /* The most chroma that fits, or that looks as if it did once it is cut off. The first try is the colour itself. */
        for (step = 0; step < 13; step++) {
            double k = step == 0 ? 1.0 : (lo + hi) * 0.5;
            LnvOklab near_;
            double d;
            lnv_color_oklab_to_linear_d_((double)lab.L, (double)lab.a * k, (double)lab.b * k, &v[0], &v[1], &v[2]);
            for (i = 0; i < 3; i++) cut[i] = lnv_color_clamp_unit_(v[i]);
            near_ = lnv_color_linear_to_oklab_d_(cut[0], cut[1], cut[2], 1.0);
            d = ((double)near_.L - (double)lab.L) * ((double)near_.L - (double)lab.L) +
                ((double)near_.a - (double)lab.a * k) * ((double)near_.a - (double)lab.a * k) +
                ((double)near_.b - (double)lab.b * k) * ((double)near_.b - (double)lab.b * k);
            if (d < LNV_COLOR_JND_ * LNV_COLOR_JND_) {
                if (step == 0) break;
                lo = k;
            } else {
                hi = k;
            }
        }
        v[0] = cut[0];
        v[1] = cut[1];
        v[2] = cut[2];
    }
    c.r = (float)v[0];
    c.g = (float)v[1];
    c.b = (float)v[2];
    return lnv_color_to_srgb8(c);
}

LnvColor8 lnv_color_mix_oklab(LnvColor8 a, LnvColor8 b, float t)
{
    double td = lnv_color_clamp_unit_((double)t);
    double it = 1.0 - td;
    LnvOklab la = lnv_color_to_oklab(a);
    LnvOklab lb = lnv_color_to_oklab(b);
    double aa = (double)la.alpha;
    double ab = (double)lb.alpha;
    double a_out = aa * it + ab * td;
    LnvOklab out;
    if (a_out > 1e-7) {
        out.L = (float)(((double)la.L * aa * it + (double)lb.L * ab * td) / a_out);
        out.a = (float)(((double)la.a * aa * it + (double)lb.a * ab * td) / a_out);
        out.b = (float)(((double)la.b * aa * it + (double)lb.b * ab * td) / a_out);
    } else {
        out.L = (float)((double)la.L * it + (double)lb.L * td);
        out.a = 0.0f;
        out.b = 0.0f;
    }
    out.alpha = (float)a_out;
    return lnv_oklab_to_color(out);
}

LnvColor8 lnv_color_mix_oklch(LnvColor8 a, LnvColor8 b, float t, bool shorter_hue)
{
    double td = lnv_color_clamp_unit_((double)t);
    double it = 1.0 - td;
    LnvOklch la = lnv_color_to_oklch(a);
    LnvOklch lb = lnv_color_to_oklch(b);
    double aa = (double)la.alpha;
    double ab = (double)lb.alpha;
    double a_out = aa * it + ab * td;
    bool a_has_hue = (la.C > 1e-6f && aa > 1e-6);
    bool b_has_hue = (lb.C > 1e-6f && ab > 1e-6);
    double h_out;
    LnvOklch out;

    if (!a_has_hue && !b_has_hue) {
        h_out = 0.0;
    } else if (!a_has_hue) {
        h_out = (double)lb.h_deg;
    } else if (!b_has_hue) {
        h_out = (double)la.h_deg;
    } else {
        double dh = lnv_color_wrap_deg_((double)lb.h_deg - (double)la.h_deg);
        if (shorter_hue) {
            if (dh > 180.0) dh -= 360.0;
        } else {
            if (dh > 0.0 && dh < 180.0) dh -= 360.0;
        }
        h_out = lnv_color_wrap_deg_((double)la.h_deg + dh * td);
    }

    if (a_out > 1e-7) {
        out.L = (float)(((double)la.L * aa * it + (double)lb.L * ab * td) / a_out);
        out.C = (float)(((double)la.C * aa * it + (double)lb.C * ab * td) / a_out);
    } else {
        out.L = (float)((double)la.L * it + (double)lb.L * td);
        out.C = 0.0f;
    }
    out.h_deg = (float)h_out;
    out.alpha = (float)a_out;
    return lnv_oklch_to_color(out);
}

LnvColor8 lnv_color_adjust_lightness(LnvColor8 c, float delta_l)
{
    LnvOklch lch = lnv_color_to_oklch(c);
    double dl = lnv_color_finite_((double)delta_l);
    lch.L = (float)lnv_color_clamp_unit_((double)lch.L + dl);
    return lnv_oklch_to_color(lch);
}

float lnv_color_contrast_ratio(LnvColor8 fg, LnvColor8 bg)
{
    LnvColor lf = lnv_color8_to_linear(fg);
    LnvColor lb = lnv_color8_to_linear(bg);
    double yf = 0.2126 * (double)lf.r + 0.7152 * (double)lf.g + 0.0722 * (double)lf.b;
    double yb = 0.2126 * (double)lb.r + 0.7152 * (double)lb.g + 0.0722 * (double)lb.b;
    double hi = yf > yb ? yf : yb;
    double lo = yf > yb ? yb : yf;
    double ratio = (hi + 0.05) / (lo + 0.05);
    if (!isfinite(ratio) || ratio < 1.0) return 1.0f;
    if (ratio > 21.0) return 21.0f;
    return (float)ratio;
}

/* ---- Independent CAM16 + CIE L* tonal palette (D65, Y_b = 20, avg surround) -------- */

typedef struct LnvCam16VC_ {
    double rgb_d[3];
    double aw;
    double nbb;
    double ncb;
    double c;
    double nc;
    double n;
    double fl;
    double z;
} LnvCam16VC_;

static double lnv_color_cam16_adapt_(double v, double fl)
{
    double av = fabs(v);
    double p = pow(fl * av * 0.01, 0.42);
    double s = (v < 0.0) ? -1.0 : 1.0;
    return s * (400.0 * p) / (p + 27.13);
}

static double lnv_color_cam16_unadapt_(double v, double fl)
{
    double av = fabs(v);
    double s = (v < 0.0) ? -1.0 : 1.0;
    double denom = 400.0 - av;
    if (denom <= 1e-9) denom = 1e-9;
    return s * (100.0 / fl) * pow((27.13 * av) / denom, 1.0 / 0.42);
}

static void lnv_color_cam16_vc_init_(LnvCam16VC_ *vc)
{
    /* D65 reference white (Y_w = 100), adapting luminance L_A = (200/pi)*0.2, Y_b = 20. */
    const double xw = 95.047, yw = 100.0, zw = 108.883;
    const double la = (200.0 / LNV_COLOR_PI_) * 0.2;
    const double yb = 20.0;
    const double rw =  0.401288 * xw + 0.650173 * yw - 0.051461 * zw;
    const double gw = -0.250268 * xw + 1.204414 * yw + 0.045854 * zw;
    const double bw = -0.002079 * xw + 0.048952 * yw + 0.953127 * zw;
    const double k = 1.0 / (5.0 * la + 1.0);
    const double k4 = k * k * k * k;
    double raw[3];
    double r_aw, g_aw, b_aw;
    int i;

    vc->c = 0.69;
    vc->nc = 1.0;
    vc->n = yb / yw;
    vc->z = 1.48 + sqrt(vc->n);
    vc->nbb = 0.725 * pow(1.0 / vc->n, 0.2);
    vc->ncb = vc->nbb;
    vc->fl = 0.2 * k4 * (5.0 * la) + 0.1 * (1.0 - k4) * (1.0 - k4) * cbrt(5.0 * la);

    /* Full chromatic adaptation (D = 1.0) for self-luminous sRGB reference white. */
    vc->rgb_d[0] = yw / rw;
    vc->rgb_d[1] = yw / gw;
    vc->rgb_d[2] = yw / bw;
    raw[0] = rw * vc->rgb_d[0];
    raw[1] = gw * vc->rgb_d[1];
    raw[2] = bw * vc->rgb_d[2];
    for (i = 0; i < 3; ++i) {
        raw[i] = lnv_color_cam16_adapt_(raw[i], vc->fl);
    }
    r_aw = raw[0];
    g_aw = raw[1];
    b_aw = raw[2];
    vc->aw = (2.0 * r_aw + g_aw + 0.05 * b_aw) * vc->nbb;
}

static void lnv_color_srgb_to_xyz100_(LnvColor8 c, double *x, double *y, double *z)
{
    LnvColor lin = lnv_color8_to_linear(c);
    double r = (double)lin.r * 100.0;
    double g = (double)lin.g * 100.0;
    double b = (double)lin.b * 100.0;
    *x = 0.4124564 * r + 0.3575761 * g + 0.1804375 * b;
    *y = 0.2126729 * r + 0.7151522 * g + 0.0721750 * b;
    *z = 0.0193339 * r + 0.1191920 * g + 0.9503041 * b;
}

static void lnv_color_xyz100_to_lin01_(double x, double y, double z, double *r, double *g, double *b)
{
    *r = ( 3.2404542 * x - 1.5371385 * y - 0.4985314 * z) * 0.01;
    *g = (-0.9692660 * x + 1.8760108 * y + 0.0415560 * z) * 0.01;
    *b = ( 0.0556434 * x - 0.2040259 * y + 1.0572252 * z) * 0.01;
}

static double lnv_color_lstar_to_y100_(double lstar)
{
    double fy;
    if (lstar <= 8.0) {
        return lstar * (100.0 / 903.2962962962963);
    }
    fy = (lstar + 16.0) / 116.0;
    return 100.0 * fy * fy * fy;
}

static void lnv_color_cam16_forward_(const LnvCam16VC_ *vc, double x, double y, double z,
                                     double *out_j, double *out_c, double *out_h_deg)
{
    double r_c =  0.401288 * x + 0.650173 * y - 0.051461 * z;
    double g_c = -0.250268 * x + 1.204414 * y + 0.045854 * z;
    double b_c = -0.002079 * x + 0.048952 * y + 0.953127 * z;
    double r_a = lnv_color_cam16_adapt_(r_c * vc->rgb_d[0], vc->fl);
    double g_a = lnv_color_cam16_adapt_(g_c * vc->rgb_d[1], vc->fl);
    double b_a = lnv_color_cam16_adapt_(b_c * vc->rgb_d[2], vc->fl);
    double a_opp = r_a - (12.0 * g_a / 11.0) + (b_a / 11.0);
    double b_opp = (r_a + g_a - 2.0 * b_a) / 9.0;
    double u = (20.0 * r_a + 20.0 * g_a + 21.0 * b_a) / 20.0;
    double p2 = (40.0 * r_a + 20.0 * g_a + b_a) / 20.0;
    double h_deg = lnv_color_wrap_deg_(atan2(b_opp, a_opp) * LNV_COLOR_RAD2DEG_);
    double h_rad = h_deg * LNV_COLOR_DEG2RAD_;
    double ac = p2 * vc->nbb;
    double j = 0.0;
    double e_hue, t, alpha;

    if (ac > 0.0 && vc->aw > 0.0) {
        j = 100.0 * pow(ac / vc->aw, vc->c * vc->z);
    }
    e_hue = 0.25 * (cos(h_rad + 2.0) + 3.8);
    t = (50000.0 / 13.0) * vc->nc * vc->ncb * e_hue * hypot(a_opp, b_opp) / (u + 0.305);
    alpha = (t > 0.0) ? pow(1.64 - pow(0.29, vc->n), 0.73) * pow(t, 0.9) : 0.0;

    *out_j = j;
    *out_c = alpha * sqrt(j * 0.01);
    *out_h_deg = h_deg;
}

static void lnv_color_cam16_inverse_xyz_(const LnvCam16VC_ *vc, double j, double chroma, double h_deg,
                                         double *out_x, double *out_y, double *out_z)
{
    double alpha = 0.0;
    double t = 0.0;
    double h_rad = h_deg * LNV_COLOR_DEG2RAD_;
    double cos_h = cos(h_rad);
    double sin_h = sin(h_rad);
    double e_hue = 0.25 * (cos(h_rad + 2.0) + 3.8);
    double ac = vc->aw * pow(lnv_color_clamp_unit_(j * 0.01), 1.0 / (vc->c * vc->z));
    double p1, p2, a_opp, b_opp;
    double r_a, g_a, b_a;
    double r_c, g_c, b_c;

    if (chroma > 0.0 && j > 0.0) {
        alpha = chroma / sqrt(j * 0.01);
        t = pow(alpha / pow(1.64 - pow(0.29, vc->n), 0.73), 1.0 / 0.9);
    }
    p2 = ac / vc->nbb;
    if (t > 1e-12) {
        double gamma = 23.0 * (p2 + 0.305) * t;
        double denom;
        p1 = (50000.0 / 13.0) * vc->nc * vc->ncb * e_hue;
        denom = 23.0 * p1 + 11.0 * t * cos_h + 108.0 * t * sin_h;
        if (fabs(denom) > 1e-12) {
            a_opp = (gamma * cos_h) / denom;
            b_opp = (gamma * sin_h) / denom;
        } else {
            a_opp = 0.0;
            b_opp = 0.0;
        }
    } else {
        a_opp = 0.0;
        b_opp = 0.0;
    }

    r_a = (460.0 * p2 + 451.0 * a_opp + 288.0 * b_opp) / 1403.0;
    g_a = (460.0 * p2 - 891.0 * a_opp - 261.0 * b_opp) / 1403.0;
    b_a = (460.0 * p2 - 220.0 * a_opp - 6300.0 * b_opp) / 1403.0;

    r_c = lnv_color_cam16_unadapt_(r_a, vc->fl) / vc->rgb_d[0];
    g_c = lnv_color_cam16_unadapt_(g_a, vc->fl) / vc->rgb_d[1];
    b_c = lnv_color_cam16_unadapt_(b_a, vc->fl) / vc->rgb_d[2];

    /* Inverse of CAT16 M16 matrix. */
    *out_x =  1.8620678550872327 * r_c - 1.0112546305316843 * g_c + 0.14918677544445175 * b_c;
    *out_y =  0.38752654323613717 * r_c + 0.6214474419314753 * g_c - 0.008973985167612518 * b_c;
    *out_z = -0.015841498849333856 * r_c - 0.03412293802851557 * g_c + 1.0499644368778496 * b_c;
}

static bool lnv_color_solve_j_for_y_(const LnvCam16VC_ *vc, double target_y, double chroma, double h_deg,
                                     double *out_r, double *out_g, double *out_b)
{
    double lo = 0.0, hi = 100.0;
    double x = 0.0, y = 0.0, z = 0.0;
    int iter;
    for (iter = 0; iter < 22; ++iter) {
        double mid = 0.5 * (lo + hi);
        lnv_color_cam16_inverse_xyz_(vc, mid, chroma, h_deg, &x, &y, &z);
        if (!isfinite(y) || y > target_y) {
            hi = mid;
        } else {
            lo = mid;
        }
    }
    lnv_color_cam16_inverse_xyz_(vc, 0.5 * (lo + hi), chroma, h_deg, &x, &y, &z);
    lnv_color_xyz100_to_lin01_(x, y, z, out_r, out_g, out_b);
    return (*out_r >= -1e-4 && *out_r <= 1.0001 &&
            *out_g >= -1e-4 && *out_g <= 1.0001 &&
            *out_b >= -1e-4 && *out_b <= 1.0001);
}

LnvResult lnv_color_hct_palette_from_seed(LnvColor8 seed, LnvTonalPalette *out_palette)
{
    static const double k_tones[13] = {
        0.0, 10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0, 90.0, 95.0, 99.0, 100.0
    };
    LnvCam16VC_ vc;
    double sx, sy, sz;
    double seed_j, seed_c, seed_h;
    size_t i;

    if (out_palette == NULL || out_palette->size < (uint32_t)sizeof(LnvTonalPalette)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }

    *out_palette = lnv_tonal_palette_default();
    lnv_color_cam16_vc_init_(&vc);
    lnv_color_srgb_to_xyz100_(seed, &sx, &sy, &sz);
    lnv_color_cam16_forward_(&vc, sx, sy, sz, &seed_j, &seed_c, &seed_h);
    if (!isfinite(seed_c) || seed_c < 0.0) seed_c = 0.0;
    if (seed_c < 1e-3) seed_c = 0.0; /* keep neutral seeds strictly achromatic */

    out_palette->tones[0] = lnv_color8(0u, 0u, 0u, 255u);
    out_palette->tones[12] = lnv_color8(255u, 255u, 255u, 255u);

    for (i = 1u; i < 12u; ++i) {
        double target_y = lnv_color_lstar_to_y100_(k_tones[i]);
        double r = 0.0, g = 0.0, b = 0.0;
        LnvColor lin;
        if (!lnv_color_solve_j_for_y_(&vc, target_y, seed_c, seed_h, &r, &g, &b)) {
            double c_lo = 0.0, c_hi = seed_c;
            int iter;
            for (iter = 0; iter < 16; ++iter) {
                double c_mid = 0.5 * (c_lo + c_hi);
                if (lnv_color_solve_j_for_y_(&vc, target_y, c_mid, seed_h, &r, &g, &b)) {
                    c_lo = c_mid;
                } else {
                    c_hi = c_mid;
                }
            }
            (void)lnv_color_solve_j_for_y_(&vc, target_y, c_lo, seed_h, &r, &g, &b);
        }
        lin.r = (float)lnv_color_clamp_unit_(r);
        lin.g = (float)lnv_color_clamp_unit_(g);
        lin.b = (float)lnv_color_clamp_unit_(b);
        lin.a = 1.0f;
        out_palette->tones[i] = lnv_color_to_srgb8(lin);
    }

    return LNV_OK;
}
