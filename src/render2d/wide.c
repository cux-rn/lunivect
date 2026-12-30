/*
 * Lunivect Render2D - paints with colours that sRGB does not have (RFC-0055 section 4.5).
 * SPDX-License-Identifier: MIT
 */
#include "render2d_internal.h"

#include "lunivect/core/color_ops.h"

#include <math.h>

static float r2d_wide_finite(float v) { return isfinite(v) ? v : 0.0f; }

LnvPaint lnv_paint_wide(LnvColor color)
{
    LnvPaint p = lnv_paint_solid(lnv_color_fit_srgb8(color));
    p.kind |= LNV_PAINT_WIDE;
    p.p0 = lnv_vec2(r2d_wide_finite(color.r), r2d_wide_finite(color.g));
    p.p1 = lnv_vec2(r2d_wide_finite(color.b), r2d_wide_finite(color.a));
    return p;
}

LnvWideStop lnv_wide_stop(float offset, LnvColor color)
{
    LnvWideStop s;
    s.stop.offset = offset;
    s.stop.color = lnv_color_fit_srgb8(color);
    s.color = color;
    return s;
}
