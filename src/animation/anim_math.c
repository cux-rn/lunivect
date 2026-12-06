/*
 * Lunivect Animation - stateless easing curves, analytical damped springs, color-space
 * interpolation (OKLab / sRGB / linear sRGB, all premultiplied), 2D transform composition,
 * and keyframe track validation/sampling (T2-ANIM-01, RFC-0010).
 * SPDX-License-Identifier: MIT
 */
#include "anim_internal.h"

#include <math.h>
#include <string.h>

/* ---- Float finiteness helpers ---------------------------------------------------------------- */

static bool anim_finite_f(float x) { return isfinite(x) != 0; }

bool lnv_anim_value_is_valid_(const LnvAnimValue *v)
{
    if (v == NULL) return false;
    switch (v->type) {
    case LNV_ANIM_VALUE_FLOAT:
        return anim_finite_f(v->v.f32);
    case LNV_ANIM_VALUE_VEC2:
        return anim_finite_f(v->v.vec2.x) && anim_finite_f(v->v.vec2.y);
    case LNV_ANIM_VALUE_VEC3:
        return anim_finite_f(v->v.vec3.x) && anim_finite_f(v->v.vec3.y) && anim_finite_f(v->v.vec3.z);
    case LNV_ANIM_VALUE_VEC4:
        return anim_finite_f(v->v.vec4.x) && anim_finite_f(v->v.vec4.y) &&
               anim_finite_f(v->v.vec4.z) && anim_finite_f(v->v.vec4.w);
    case LNV_ANIM_VALUE_COLOR:
        return anim_finite_f(v->v.color.r) && anim_finite_f(v->v.color.g) &&
               anim_finite_f(v->v.color.b) && anim_finite_f(v->v.color.a);
    case LNV_ANIM_VALUE_TRANSFORM_2D:
        return anim_finite_f(v->v.transform2d.translate.x) && anim_finite_f(v->v.transform2d.translate.y) &&
               anim_finite_f(v->v.transform2d.rotation_rad) &&
               anim_finite_f(v->v.transform2d.scale.x) && anim_finite_f(v->v.transform2d.scale.y) &&
               anim_finite_f(v->v.transform2d.skew_x);
    case LNV_ANIM_VALUE_DISCRETE_I32:
        return true;
    default:
        return false;
    }
}

bool lnv_anim_value_equal_(const LnvAnimValue *a, const LnvAnimValue *b)
{
    if (a->type != b->type) return false;
    switch (a->type) {
    case LNV_ANIM_VALUE_FLOAT:
        return a->v.f32 == b->v.f32;
    case LNV_ANIM_VALUE_VEC2:
        return a->v.vec2.x == b->v.vec2.x && a->v.vec2.y == b->v.vec2.y;
    case LNV_ANIM_VALUE_VEC3:
        return a->v.vec3.x == b->v.vec3.x && a->v.vec3.y == b->v.vec3.y && a->v.vec3.z == b->v.vec3.z;
    case LNV_ANIM_VALUE_VEC4:
        return a->v.vec4.x == b->v.vec4.x && a->v.vec4.y == b->v.vec4.y &&
               a->v.vec4.z == b->v.vec4.z && a->v.vec4.w == b->v.vec4.w;
    case LNV_ANIM_VALUE_COLOR:
        return a->v.color.r == b->v.color.r && a->v.color.g == b->v.color.g &&
               a->v.color.b == b->v.color.b && a->v.color.a == b->v.color.a;
    case LNV_ANIM_VALUE_TRANSFORM_2D:
        return a->v.transform2d.translate.x == b->v.transform2d.translate.x &&
               a->v.transform2d.translate.y == b->v.transform2d.translate.y &&
               a->v.transform2d.rotation_rad == b->v.transform2d.rotation_rad &&
               a->v.transform2d.scale.x == b->v.transform2d.scale.x &&
               a->v.transform2d.scale.y == b->v.transform2d.scale.y &&
               a->v.transform2d.skew_x == b->v.transform2d.skew_x;
    case LNV_ANIM_VALUE_DISCRETE_I32:
        return a->v.i32 == b->v.i32;
    default:
        return false;
    }
}

uint32_t lnv_anim_value_channels_(LnvAnimValueType type)
{
    switch (type) {
    case LNV_ANIM_VALUE_FLOAT:        return 1u;
    case LNV_ANIM_VALUE_VEC2:         return 2u;
    case LNV_ANIM_VALUE_VEC3:         return 3u;
    case LNV_ANIM_VALUE_VEC4:         return 4u;
    case LNV_ANIM_VALUE_COLOR:        return 4u;
    case LNV_ANIM_VALUE_TRANSFORM_2D: return 6u;
    case LNV_ANIM_VALUE_DISCRETE_I32: return 1u;
    default:                          return 0u;
    }
}

/* ---- Color space conversion (Bjorn Ottosson OKLab, IEC 61966-2-1 sRGB, linear sRGB) ---------- */

static void linear_rgb_to_oklab(double r, double g, double b, double *out_l, double *out_a, double *out_b)
{
    double l = 0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b;
    double m = 0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b;
    double s = 0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b;
    double l_ = cbrt(l);
    double m_ = cbrt(m);
    double s_ = cbrt(s);
    *out_l = 0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_;
    *out_a = 1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_;
    *out_b = 0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_;
}

static void oklab_to_linear_rgb(double L, double a, double bk, double *out_r, double *out_g, double *out_b)
{
    double l_ = L + 0.3963377774 * a + 0.2158037573 * bk;
    double m_ = L - 0.1055613458 * a - 0.0638541728 * bk;
    double s_ = L - 0.0894841775 * a - 1.2914855480 * bk;
    double l = l_ * l_ * l_;
    double m = m_ * m_ * m_;
    double s = s_ * s_ * s_;
    *out_r = +4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    *out_g = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    *out_b = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
}

static float clamp01_f(float x) { return x < 0.0f ? 0.0f : (x > 1.0f ? 1.0f : x); }

static void color_to_premul_space(LnvColor c, LnvAnimColorSpace cs, float out[4])
{
    double a = (double)c.a;
    if (cs == LNV_ANIM_COLOR_OKLAB) {
        double L, ok_a, ok_b;
        linear_rgb_to_oklab((double)c.r, (double)c.g, (double)c.b, &L, &ok_a, &ok_b);
        out[0] = (float)(L * a);
        out[1] = (float)(ok_a * a);
        out[2] = (float)(ok_b * a);
        out[3] = (float)a;
    } else if (cs == LNV_ANIM_COLOR_SRGB) {
        double sr = (double)lnv_linear_to_srgb(clamp01_f(c.r));
        double sg = (double)lnv_linear_to_srgb(clamp01_f(c.g));
        double sb = (double)lnv_linear_to_srgb(clamp01_f(c.b));
        out[0] = (float)(sr * a);
        out[1] = (float)(sg * a);
        out[2] = (float)(sb * a);
        out[3] = (float)a;
    } else {
        out[0] = (float)((double)c.r * a);
        out[1] = (float)((double)c.g * a);
        out[2] = (float)((double)c.b * a);
        out[3] = (float)a;
    }
}

static LnvColor premul_space_to_color(const float in[4], LnvAnimColorSpace cs)
{
    LnvColor out;
    double a = (double)in[3];
    if (a <= 1e-6) {
        out.r = 0.0f;
        out.g = 0.0f;
        out.b = 0.0f;
        out.a = a < 0.0 ? 0.0f : (float)a;
        return out;
    }
    {
        double inv_a = 1.0 / a;
        double c0 = (double)in[0] * inv_a;
        double c1 = (double)in[1] * inv_a;
        double c2 = (double)in[2] * inv_a;
        if (cs == LNV_ANIM_COLOR_OKLAB) {
            double r, g, b;
            oklab_to_linear_rgb(c0, c1, c2, &r, &g, &b);
            out.r = (float)r;
            out.g = (float)g;
            out.b = (float)b;
        } else if (cs == LNV_ANIM_COLOR_SRGB) {
            out.r = lnv_srgb_to_linear(clamp01_f((float)c0));
            out.g = lnv_srgb_to_linear(clamp01_f((float)c1));
            out.b = lnv_srgb_to_linear(clamp01_f((float)c2));
        } else {
            out.r = (float)c0;
            out.g = (float)c1;
            out.b = (float)c2;
        }
        out.a = (float)a;
    }
    return out;
}

void lnv_anim_value_to_channels_(const LnvAnimValue *v, LnvAnimColorSpace cs, float out_ch[6])
{
    memset(out_ch, 0, sizeof(float) * 6u);
    switch (v->type) {
    case LNV_ANIM_VALUE_FLOAT:
        out_ch[0] = v->v.f32;
        break;
    case LNV_ANIM_VALUE_VEC2:
        out_ch[0] = v->v.vec2.x;
        out_ch[1] = v->v.vec2.y;
        break;
    case LNV_ANIM_VALUE_VEC3:
        out_ch[0] = v->v.vec3.x;
        out_ch[1] = v->v.vec3.y;
        out_ch[2] = v->v.vec3.z;
        break;
    case LNV_ANIM_VALUE_VEC4:
        out_ch[0] = v->v.vec4.x;
        out_ch[1] = v->v.vec4.y;
        out_ch[2] = v->v.vec4.z;
        out_ch[3] = v->v.vec4.w;
        break;
    case LNV_ANIM_VALUE_COLOR:
        color_to_premul_space(v->v.color, cs, out_ch);
        break;
    case LNV_ANIM_VALUE_TRANSFORM_2D:
        out_ch[0] = v->v.transform2d.translate.x;
        out_ch[1] = v->v.transform2d.translate.y;
        out_ch[2] = v->v.transform2d.rotation_rad;
        out_ch[3] = v->v.transform2d.scale.x;
        out_ch[4] = v->v.transform2d.scale.y;
        out_ch[5] = v->v.transform2d.skew_x;
        break;
    case LNV_ANIM_VALUE_DISCRETE_I32:
        out_ch[0] = (float)v->v.i32;
        break;
    default:
        break;
    }
}

LnvAnimValue lnv_anim_channels_to_value_(LnvAnimValueType type, LnvAnimColorSpace cs, const float ch[6])
{
    LnvAnimValue out;
    memset(&out, 0, sizeof(out));
    out.type = type;
    switch (type) {
    case LNV_ANIM_VALUE_FLOAT:
        out.v.f32 = ch[0];
        break;
    case LNV_ANIM_VALUE_VEC2:
        out.v.vec2 = lnv_vec2(ch[0], ch[1]);
        break;
    case LNV_ANIM_VALUE_VEC3:
        out.v.vec3 = lnv_vec3(ch[0], ch[1], ch[2]);
        break;
    case LNV_ANIM_VALUE_VEC4:
        out.v.vec4 = lnv_vec4(ch[0], ch[1], ch[2], ch[3]);
        break;
    case LNV_ANIM_VALUE_COLOR:
        out.v.color = premul_space_to_color(ch, cs);
        break;
    case LNV_ANIM_VALUE_TRANSFORM_2D:
        out.v.transform2d.translate = lnv_vec2(ch[0], ch[1]);
        out.v.transform2d.rotation_rad = ch[2];
        out.v.transform2d.scale = lnv_vec2(ch[3], ch[4]);
        out.v.transform2d.skew_x = ch[5];
        break;
    case LNV_ANIM_VALUE_DISCRETE_I32:
        out.v.i32 = (int32_t)ch[0];
        break;
    default:
        break;
    }
    return out;
}

/* ---- Easing curves --------------------------------------------------------------------------- */

LnvResult lnv_ease_validate(const LnvEasing *easing)
{
    if (easing == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (easing->kind <= LNV_EASE_ACCELERATE) return LNV_OK;
    if (easing->kind == LNV_EASE_CUBIC_BEZIER) {
        if (!anim_finite_f(easing->x1) || !anim_finite_f(easing->y1) ||
            !anim_finite_f(easing->x2) || !anim_finite_f(easing->y2)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (easing->x1 < 0.0f || easing->x1 > 1.0f || easing->x2 < 0.0f || easing->x2 > 1.0f) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    }
    if (easing->kind == LNV_EASE_STEPS) {
        if (easing->step_pos > LNV_STEP_JUMP_BOTH) return LNV_ERR_INVALID_ARGUMENT;
        if (easing->step_count == 0u) return LNV_ERR_INVALID_ARGUMENT;
        if (easing->step_pos == LNV_STEP_JUMP_NONE && easing->step_count < 2u) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        return LNV_OK;
    }
    return LNV_ERR_INVALID_ARGUMENT;
}

static float eval_cubic_bezier(double x1, double y1, double x2, double y2, double t)
{
    double cx, bx, ax, cy, by, ay;
    double lo = 0.0, hi = 1.0, u = t;
    int i;

    if (t <= 0.0) return 0.0f;
    if (t >= 1.0) return 1.0f;

    cx = 3.0 * x1;
    bx = 3.0 * (x2 - x1) - cx;
    ax = 1.0 - cx - bx;

    cy = 3.0 * y1;
    by = 3.0 * (y2 - y1) - cy;
    ay = 1.0 - cy - by;

    /* 8 Newton-Raphson iterations bracketed inside [lo, hi], falling back to bisection. */
    for (i = 0; i < 8; ++i) {
        double x = ((ax * u + bx) * u + cx) * u;
        double err = x - t;
        double dx;
        if (fabs(err) <= 1e-9) break;
        if (err < 0.0) lo = u;
        else hi = u;
        dx = (3.0 * ax * u + 2.0 * bx) * u + cx;
        if (fabs(dx) > 1e-7) {
            double next = u - err / dx;
            if (next > lo && next < hi) {
                u = next;
                continue;
            }
        }
        u = 0.5 * (lo + hi);
    }

    for (i = 0; i < 48; ++i) {
        double x = ((ax * u + bx) * u + cx) * u;
        double err = x - t;
        if (fabs(err) <= 1e-9 || (hi - lo) <= 1e-12) break;
        if (err < 0.0) lo = u;
        else hi = u;
        u = 0.5 * (lo + hi);
    }

    return (float)(((ay * u + by) * u + cy) * u);
}

static float eval_steps(uint32_t count, LnvStepPosition pos, double t)
{
    double n = (double)count;
    if (t <= 0.0) return 0.0f;
    if (t >= 1.0) return 1.0f;

    switch (pos) {
    case LNV_STEP_JUMP_END:
    {
        double step = floor(t * n);
        if (step > n) step = n;
        return (float)(step / n);
    }
    case LNV_STEP_JUMP_START:
    {
        double step = floor(t * n) + 1.0;
        if (step > n) step = n;
        return (float)(step / n);
    }
    case LNV_STEP_JUMP_NONE:
    {
        double step = floor(t * n);
        double jumps = n - 1.0;
        if (step > jumps) step = jumps;
        return (float)(step / jumps);
    }
    case LNV_STEP_JUMP_BOTH:
    {
        double step = floor(t * n) + 1.0;
        double jumps = n + 1.0;
        if (step > jumps) step = jumps;
        return (float)(step / jumps);
    }
    default:
        return (float)t;
    }
}

float lnv_ease_eval(const LnvEasing *easing, float t)
{
    double td;
    if (!anim_finite_f(t)) td = 0.0;
    else if (t <= 0.0f) td = 0.0;
    else if (t >= 1.0f) td = 1.0;
    else td = (double)t;

    if (lnv_ease_validate(easing) != LNV_OK) {
        LNV_ASSERT(easing != NULL && lnv_ease_validate(easing) == LNV_OK);
        return (float)td;
    }

    switch (easing->kind) {
    case LNV_EASE_LINEAR:      return (float)td;
    case LNV_EASE_EASE:        return eval_cubic_bezier(0.25, 0.10, 0.25, 1.00, td);
    case LNV_EASE_EASE_IN:     return eval_cubic_bezier(0.42, 0.00, 1.00, 1.00, td);
    case LNV_EASE_EASE_OUT:    return eval_cubic_bezier(0.00, 0.00, 0.58, 1.00, td);
    case LNV_EASE_EASE_IN_OUT: return eval_cubic_bezier(0.42, 0.00, 0.58, 1.00, td);
    case LNV_EASE_STANDARD:    return eval_cubic_bezier(0.20, 0.00, 0.00, 1.00, td);
    case LNV_EASE_EMPHASIZED:  return eval_cubic_bezier(0.05, 0.70, 0.10, 1.00, td);
    case LNV_EASE_DECELERATE:  return eval_cubic_bezier(0.00, 0.00, 0.20, 1.00, td);
    case LNV_EASE_ACCELERATE:  return eval_cubic_bezier(0.30, 0.00, 1.00, 1.00, td);
    case LNV_EASE_CUBIC_BEZIER:
        return eval_cubic_bezier((double)easing->x1, (double)easing->y1,
                                 (double)easing->x2, (double)easing->y2, td);
    case LNV_EASE_STEPS:
        return eval_steps(easing->step_count, easing->step_pos, td);
    default:
        return (float)td;
    }
}

/* ---- Analytical 1D damped spring ------------------------------------------------------------- */

LnvSpringParams lnv_spring_from_ratio(float damping_ratio, float stiffness)
{
    LnvSpringParams p;
    double k = (anim_finite_f(stiffness) && stiffness > 0.0f) ? (double)stiffness : 180.0;
    double z = (anim_finite_f(damping_ratio) && damping_ratio > 0.0f) ? (double)damping_ratio : 1.0;
    p.mass = 1.0f;
    p.stiffness = (float)k;
    p.damping = (float)(2.0 * z * sqrt(k));
    p.rest_delta = 1e-3f;
    p.rest_velocity = 1e-3f;
    return p;
}

LnvResult lnv_spring_validate(const LnvSpringParams *params)
{
    if (params == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (!anim_finite_f(params->mass) || !anim_finite_f(params->stiffness) ||
        !anim_finite_f(params->damping) || !anim_finite_f(params->rest_delta) ||
        !anim_finite_f(params->rest_velocity)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (params->mass < 0.0f || params->stiffness < 0.0f || params->damping < 0.0f) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    return LNV_OK;
}

void lnv_spring_eval(const LnvSpringParams *params, float from, float target, float velocity0,
                     double t_sec, LnvSpringSample *out)
{
    double m, k, c, rd, rv;
    double y0, v0, w0, zeta;
    double y = 0.0, v = 0.0;

    if (out == NULL) return;
    if (!anim_finite_f(from) || !anim_finite_f(target) || !anim_finite_f(velocity0) || !isfinite(t_sec)) {
        out->value = anim_finite_f(target) ? target : 0.0f;
        out->velocity = 0.0f;
        out->settled = true;
        return;
    }
    if (params != NULL && lnv_spring_validate(params) != LNV_OK) {
        LNV_ASSERT(lnv_spring_validate(params) == LNV_OK);
        out->value = target;
        out->velocity = 0.0f;
        out->settled = true;
        return;
    }

    m  = (params != NULL && params->mass > 0.0f) ? (double)params->mass : 1.0;
    k  = (params != NULL && params->stiffness > 0.0f) ? (double)params->stiffness : 180.0;
    c  = (params != NULL && params->damping > 0.0f) ? (double)params->damping : (2.0 * sqrt(k * m));
    rd = (params != NULL && params->rest_delta > 0.0f) ? (double)params->rest_delta : 1e-3;
    rv = (params != NULL && params->rest_velocity > 0.0f) ? (double)params->rest_velocity : 1e-3;

    y0 = (double)from - (double)target;
    v0 = (double)velocity0;
    if (t_sec <= 0.0) {
        bool settled = (fabs(y0) <= rd && fabs(v0) <= rv);
        out->value = settled ? target : from;
        out->velocity = settled ? 0.0f : velocity0;
        out->settled = settled;
        return;
    }

    w0 = sqrt(k / m);
    zeta = c / (2.0 * sqrt(k * m));

    if (zeta < 1.0 - 1e-7) {
        /* Underdamped */
        double decay = zeta * w0 * t_sec;
        if (decay > 80.0) {
            y = 0.0;
            v = 0.0;
        } else {
            double wd = w0 * sqrt(1.0 - zeta * zeta);
            double a = y0;
            double b = (v0 + zeta * w0 * y0) / wd;
            double e = exp(-decay);
            double cs = cos(wd * t_sec);
            double sn = sin(wd * t_sec);
            y = e * (a * cs + b * sn);
            v = e * ((-zeta * w0 * a + wd * b) * cs + (-zeta * w0 * b - wd * a) * sn);
        }
    } else if (zeta <= 1.0 + 1e-7) {
        /* Critically damped */
        double decay = w0 * t_sec;
        if (decay > 80.0) {
            y = 0.0;
            v = 0.0;
        } else {
            double a = y0;
            double b = v0 + w0 * y0;
            double e = exp(-decay);
            y = e * (a + b * t_sec);
            v = e * (b - w0 * (a + b * t_sec));
        }
    } else {
        /* Overdamped */
        double s = sqrt(zeta * zeta - 1.0);
        double r1 = -w0 * (zeta - s);
        double r2 = -w0 * (zeta + s);
        double c1 = (v0 - r2 * y0) / (r1 - r2);
        double c2 = y0 - c1;
        double e1 = (r1 * t_sec < -80.0) ? 0.0 : exp(r1 * t_sec);
        double e2 = (r2 * t_sec < -80.0) ? 0.0 : exp(r2 * t_sec);
        y = c1 * e1 + c2 * e2;
        v = c1 * r1 * e1 + c2 * r2 * e2;
    }

    if (!isfinite(y) || !isfinite(v) || (fabs(y) <= rd && fabs(v) <= rv)) {
        out->value = target;
        out->velocity = 0.0f;
        out->settled = true;
    } else {
        out->value = (float)((double)target + y);
        out->velocity = (float)v;
        out->settled = false;
    }
}

/* ---- 2D Transform & Value Interpolation ------------------------------------------------------ */

LnvMat3 lnv_transform2d_to_mat3(LnvTransform2D tr)
{
    double cs = cos((double)tr.rotation_rad);
    double sn = sin((double)tr.rotation_rad);
    double sx = (double)tr.scale.x;
    double sy = (double)tr.scale.y;
    double sk = (double)tr.skew_x;
    LnvMat3 m;

    /* T(translate) * R(rotation_rad) * SkewX(skew_x) * S(scale) in column-major LnvMat3 */
    m.m[0] = (float)(cs * sx);
    m.m[1] = (float)(sn * sx);
    m.m[2] = 0.0f;
    m.m[3] = (float)((cs * sk - sn) * sy);
    m.m[4] = (float)((sn * sk + cs) * sy);
    m.m[5] = 0.0f;
    m.m[6] = tr.translate.x;
    m.m[7] = tr.translate.y;
    m.m[8] = 1.0f;
    return m;
}

static float lerp_f(float a, float b, float t)
{
    return (float)((double)a + ((double)b - (double)a) * (double)t);
}

LnvAnimValue lnv_anim_value_lerp(const LnvAnimValue *a, const LnvAnimValue *b, float t,
                                 LnvAnimColorSpace color_space)
{
    LnvAnimValue out;
    if (a == NULL || b == NULL) {
        LNV_ASSERT(a != NULL && b != NULL);
        memset(&out, 0, sizeof(out));
        return out;
    }
    if (a->type != b->type) {
        LNV_ASSERT(a->type == b->type);
        return *a;
    }
    if (!anim_finite_f(t)) t = 0.0f;

    memset(&out, 0, sizeof(out));
    out.type = a->type;
    switch (a->type) {
    case LNV_ANIM_VALUE_FLOAT:
        out.v.f32 = lerp_f(a->v.f32, b->v.f32, t);
        break;
    case LNV_ANIM_VALUE_VEC2:
        out.v.vec2.x = lerp_f(a->v.vec2.x, b->v.vec2.x, t);
        out.v.vec2.y = lerp_f(a->v.vec2.y, b->v.vec2.y, t);
        break;
    case LNV_ANIM_VALUE_VEC3:
        out.v.vec3.x = lerp_f(a->v.vec3.x, b->v.vec3.x, t);
        out.v.vec3.y = lerp_f(a->v.vec3.y, b->v.vec3.y, t);
        out.v.vec3.z = lerp_f(a->v.vec3.z, b->v.vec3.z, t);
        break;
    case LNV_ANIM_VALUE_VEC4:
        out.v.vec4.x = lerp_f(a->v.vec4.x, b->v.vec4.x, t);
        out.v.vec4.y = lerp_f(a->v.vec4.y, b->v.vec4.y, t);
        out.v.vec4.z = lerp_f(a->v.vec4.z, b->v.vec4.z, t);
        out.v.vec4.w = lerp_f(a->v.vec4.w, b->v.vec4.w, t);
        break;
    case LNV_ANIM_VALUE_COLOR:
    {
        float ca[4], cb[4], cm[4];
        LnvAnimColorSpace cs = color_space <= LNV_ANIM_COLOR_LINEAR_SRGB ? color_space : LNV_ANIM_COLOR_OKLAB;
        int k;
        color_to_premul_space(a->v.color, cs, ca);
        color_to_premul_space(b->v.color, cs, cb);
        for (k = 0; k < 4; ++k) cm[k] = lerp_f(ca[k], cb[k], t);
        out.v.color = premul_space_to_color(cm, cs);
        break;
    }
    case LNV_ANIM_VALUE_TRANSFORM_2D:
        out.v.transform2d.translate.x = lerp_f(a->v.transform2d.translate.x, b->v.transform2d.translate.x, t);
        out.v.transform2d.translate.y = lerp_f(a->v.transform2d.translate.y, b->v.transform2d.translate.y, t);
        out.v.transform2d.rotation_rad = lerp_f(a->v.transform2d.rotation_rad, b->v.transform2d.rotation_rad, t);
        out.v.transform2d.scale.x = lerp_f(a->v.transform2d.scale.x, b->v.transform2d.scale.x, t);
        out.v.transform2d.scale.y = lerp_f(a->v.transform2d.scale.y, b->v.transform2d.scale.y, t);
        out.v.transform2d.skew_x = lerp_f(a->v.transform2d.skew_x, b->v.transform2d.skew_x, t);
        break;
    case LNV_ANIM_VALUE_DISCRETE_I32:
        out.v.i32 = (t >= 0.5f) ? b->v.i32 : a->v.i32;
        break;
    default:
        return *a;
    }
    return out;
}

/* ---- Keyframe tracks ------------------------------------------------------------------------- */

LnvResult lnv_anim_track_validate(const LnvAnimTrack *track)
{
    uint32_t i;
    LnvAnimValueType vtype;

    if (track == NULL || track->keyframes == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (track->keyframe_count > LNV_ANIM_MAX_KEYFRAMES) return LNV_ERR_LIMIT_EXCEEDED;
    if (track->keyframe_count < 2u) return LNV_ERR_INVALID_ARGUMENT;
    if (track->color_space > LNV_ANIM_COLOR_LINEAR_SRGB) return LNV_ERR_INVALID_ARGUMENT;

    vtype = track->keyframes[0].value.type;
    for (i = 0u; i < track->keyframe_count; ++i) {
        const LnvKeyframe *kf = &track->keyframes[i];
        if (!anim_finite_f(kf->time_norm) || kf->time_norm < 0.0f || kf->time_norm > 1.0f) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (i == 0u && kf->time_norm != 0.0f) return LNV_ERR_INVALID_ARGUMENT;
        if (i + 1u == track->keyframe_count && kf->time_norm != 1.0f) return LNV_ERR_INVALID_ARGUMENT;
        if (i > 0u && kf->time_norm < track->keyframes[i - 1u].time_norm) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (kf->value.type != vtype || !lnv_anim_value_is_valid_(&kf->value)) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
        if (i + 1u < track->keyframe_count && lnv_ease_validate(&kf->easing) != LNV_OK) {
            return LNV_ERR_INVALID_ARGUMENT;
        }
    }
    return LNV_OK;
}

LnvResult lnv_anim_track_sample(const LnvAnimTrack *track, float t_norm, LnvAnimValue *out_value)
{
    uint32_t lo, hi, idx;
    float t, t0, t1, span, local_t, eased;

    if (track == NULL || track->keyframes == NULL || out_value == NULL || track->keyframe_count < 2u) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    if (!anim_finite_f(t_norm)) t = 0.0f;
    else if (t_norm <= 0.0f) t = 0.0f;
    else if (t_norm >= 1.0f) t = 1.0f;
    else t = t_norm;

    /* Upper-bound binary search: find first keyframe with time_norm > t. */
    lo = 0u;
    hi = track->keyframe_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (track->keyframes[mid].time_norm <= t) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }

    if (lo == 0u) {
        *out_value = track->keyframes[0].value;
        return LNV_OK;
    }
    if (lo >= track->keyframe_count) {
        *out_value = track->keyframes[track->keyframe_count - 1u].value;
        return LNV_OK;
    }

    idx = lo - 1u;
    t0 = track->keyframes[idx].time_norm;
    t1 = track->keyframes[idx + 1u].time_norm;
    span = t1 - t0;
    if (span <= 1e-7f) {
        *out_value = track->keyframes[idx].value;
        return LNV_OK;
    }
    local_t = (t - t0) / span;
    eased = lnv_ease_eval(&track->keyframes[idx].easing, local_t);
    *out_value = lnv_anim_value_lerp(&track->keyframes[idx].value, &track->keyframes[idx + 1u].value,
                                     eased, track->color_space);
    return LNV_OK;
}
