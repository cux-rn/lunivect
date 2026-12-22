/*
 * Lunivect Core - corner shape and curvature parameters (RFC-0029 Rev 2 §2.1).
 * SPDX-License-Identifier: MIT
 *
 * Pure value types shared by Core, Render2D, and UI without introducing any
 * dependency from Core onto Render2D.
 * @stability experimental
 */
#ifndef LUNIVECT_CORE_SHAPE_PARAMS_H
#define LUNIVECT_CORE_SHAPE_PARAMS_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvCornerShapeKind;
#define LNV_CORNER_SHAPE_ROUND        0u /* circular arc (superellipse n = 2, CSS K = 1) */
#define LNV_CORNER_SHAPE_SQUIRCLE     1u /* continuous-curvature corner using `smoothing` [0, 1] only */
#define LNV_CORNER_SHAPE_SUPERELLIPSE 2u /* CSS corner-shape: superellipse(K), using `exponent` = n = 2^K only */
#define LNV_CORNER_SHAPE_BEVEL        3u /* straight chamfer (n = 1, CSS K = 0) */
#define LNV_CORNER_SHAPE_SCOOP        4u /* concave quarter-circle (n = 0.5, CSS K = -1) */
#define LNV_CORNER_SHAPE_NOTCH        5u /* inward right-angle notch (CSS K = -inf) */

/**
 * Per-corner radii and corner-shape parameterization (RFC-0029 Rev 2 §2.1).
 * Independent of LnvCornerRadii so Core never depends on Render2D.
 *
 * Parameter separation:
 * - `SQUIRCLE` uses `smoothing` [0, 1] exclusively (`exponent` is ignored).
 * - `SUPERELLIPSE` uses `exponent` = actual superellipse exponent n (> 0) exclusively
 *   (`smoothing` is ignored). Relationship to CSS `superellipse(K)`: n = 2^K:
 *     round    : K =  1    -> n = 2.0
 *     squircle : K =  2    -> n = 4.0
 *     bevel    : K =  0    -> n = 1.0
 *     scoop    : K = -1    -> n = 0.5
 *     notch    : K = -inf  -> use LNV_CORNER_SHAPE_NOTCH
 *     square   : K = +inf  -> sharp corner (radius 0)
 * - In 1.0 all four corners share one `kind` (and `smoothing`/`exponent`). CSS permits
 *   per-corner shapes; per-corner overrides can be appended at the tail gated by `size`
 *   in a future revision without breaking ABI.
 * @stability experimental
 */
typedef struct LnvCornerShape {
    uint32_t size;             /* = sizeof(LnvCornerShape) */
    float top_left;            /* DIP, >= 0, non-finite clamped to 0 */
    float top_right;
    float bottom_right;
    float bottom_left;
    LnvCornerShapeKind kind;
    float smoothing;           /* [0.0f, 1.0f] for SQUIRCLE only; 0 = circular, ~0.6 = iOS/Figma */
    float exponent;            /* superellipse n (> 0, n = 2^K) for SUPERELLIPSE only */
} LnvCornerShape;

/**
 * Default-initialized LnvCornerShape (size set, circular corners of radius `r`).
 * @thread any-thread
 * @ownership Pure value.
 * @return Default LnvCornerShape value.
 * @stability experimental
 */
LNV_INLINE LnvCornerShape lnv_corner_shape_default(float r)
{
    const float flt_max = 3.4028234663852886e+38f;
    float cr = (r > 0.0f && r <= flt_max) ? r : 0.0f;
    LnvCornerShape s;
    s.size = (uint32_t)sizeof(LnvCornerShape);
    s.top_left = cr;
    s.top_right = cr;
    s.bottom_right = cr;
    s.bottom_left = cr;
    s.kind = LNV_CORNER_SHAPE_ROUND;
    s.smoothing = 0.0f;
    s.exponent = 2.0f;
    return s;
}

/**
 * Construct an LnvCornerShape from uniform radius `r` and CSS `superellipse(k)` parameter `k`
 * (`exponent = 2^k`). Special cases:
 * - `k == -inf` -> `LNV_CORNER_SHAPE_NOTCH` (preserves clamped `r`).
 * - `k == +inf` -> sharp 90-degree corner (`LNV_CORNER_SHAPE_ROUND`, radii = 0).
 * - `NaN`       -> `LNV_CORNER_SHAPE_ROUND` (`exponent = 2.0f`, clamped `r`).
 * - Finite `k`  -> `LNV_CORNER_SHAPE_SUPERELLIPSE` with `exponent` clamped to [0.0625f, 64.0f].
 * @thread any-thread
 * @ownership Pure value.
 * @return Constructed LnvCornerShape value.
 * @stability experimental
 */
LNV_INLINE LnvCornerShape lnv_corner_shape_from_css_superellipse(float r, float k)
{
    const float flt_max = 3.4028234663852886e+38f;
    LnvCornerShape s = lnv_corner_shape_default(r);
    if (!(k == k)) {
        return s;
    }
    if (k < -flt_max) {
        s.kind = LNV_CORNER_SHAPE_NOTCH;
        return s;
    }
    if (k > flt_max) {
        s.top_left = 0.0f;
        s.top_right = 0.0f;
        s.bottom_right = 0.0f;
        s.bottom_left = 0.0f;
        return s;
    }
    s.kind = LNV_CORNER_SHAPE_SUPERELLIPSE;
    if (k <= -4.0f) {
        s.exponent = 0.0625f;
    } else if (k >= 6.0f) {
        s.exponent = 64.0f;
    } else {
        /* 2^k on (-4, 6) without pulling <math.h> into Core's umbrella header. */
        double kd = (double)k;
        int ki = (int)(kd >= 0.0 ? kd + 0.5 : kd - 0.5);
        double kf = kd - (double)ki;
        double x = kf * 0.69314718055994530942;
        double frac = 1.0 + x * (1.0 + x * (0.5 + x * ((1.0 / 6.0) + x * ((1.0 / 24.0) +
                      x * ((1.0 / 120.0) + x * ((1.0 / 720.0) + x * ((1.0 / 5040.0) +
                      x * ((1.0 / 40320.0) + x * ((1.0 / 362880.0) + x * (1.0 / 3628800.0))))))))));
        double scale = 1.0;
        while (ki > 0) { scale *= 2.0; --ki; }
        while (ki < 0) { scale *= 0.5; ++ki; }
        double val = frac * scale;
        if (val < 0.0625) val = 0.0625;
        if (val > 64.0) val = 64.0;
        s.exponent = (float)val;
    }
    return s;
}

/**
 * Map Figma-style smoothing `s` in [0, 1] to an approximate superellipse exponent n >= 2
 * for analytical SDF/shadow approximations ONLY (NOT for clipping/fill/stroke geometry).
 * Matches the 45-degree midpoint when paired with effective corner reach L_eff = (1 + s) * R:
 *   n(s) = -1 / log2(1 - (1 - 1/sqrt(2)) / (1 + s))
 *   (s = 0 -> n = 2.0, s = 0.6 -> n ~= 3.428, s = 1.0 -> n ~= 4.377).
 * Measured symmetric Hausdorff deviation vs exact Figma cubic Bezier corner:
 *   - with L_eff = (1 + s) * R: <= 1.65% of R at s = 0.6, <= 1.81% of R over s in [0, 1].
 *   - WARNING: using n with unscaled L = R deviates up to 23.1% of R at s = 1.0.
 * Non-finite inputs clamp to s = 0 (n = 2.0f).
 * @thread any-thread
 * @ownership Pure value.
 * @return Finite exponent >= 2.0f.
 * @stability experimental
 */
LNV_API float lnv_corner_smoothing_to_exponent(float smoothing);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_SHAPE_PARAMS_H */
