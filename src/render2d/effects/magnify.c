/*
 * Lunivect Render2D - lnv_effect_magnify (RFC-0054 §2).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_magnify.h"

LNV_R2D_FX_EFFECT(fx_magnify, 1u, 3u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_magnify(LnvVec2 place, LnvVec2 center, float radius, float zoom)
{
    LnvFilterOp f;
    float p[6], far_;
    place = lnv_r2d_fx_place_(place);
    center = lnv_r2d_fx_place_(center);
    p[0] = 1.0f - 1.0f / lnv_r2d_fx_in_(zoom, 1.0f, 16.0f);
    p[1] = place.x - center.x;
    p[2] = place.y - center.y;
    p[3] = lnv_r2d_fx_in_(radius, 0.0f, LNV_R2D_FX_PLACE);
    p[4] = center.x;
    p[5] = center.y;
    far_ = sqrtf(p[1] * p[1] + p[2] * p[2]) + p[0] * p[3] + 1.0f;
    f = lnv_filter_custom(&fx_magnify_effect, lnv_minf(far_, LNV_FILTER_CUSTOM_MAX_OUTSET), p, 6u);
    if (far_ > LNV_FILTER_CUSTOM_MAX_OUTSET) f.u.custom.flags = LNV_FILTER_CUSTOM_WHOLE;
    return f;
}
