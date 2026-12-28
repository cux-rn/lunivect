/*
 * Lunivect Render2D - lnv_effect_swirl (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_swirl.h"

LNV_R2D_FX_EFFECT(fx_swirl, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_swirl(LnvVec2 center, float radius, float angle)
{
    LnvFilterOp f;
    float p[6] = {0.0f};
    center = lnv_r2d_fx_place_(center);
    p[0] = lnv_r2d_fx_in_(angle, -4.0f * LNV_R2D_FX_TURN, 4.0f * LNV_R2D_FX_TURN);
    p[1] = lnv_r2d_fx_in_(radius, 0.0f, LNV_R2D_FX_PLACE);
    p[4] = center.x;
    p[5] = center.y;
    f = lnv_filter_custom(&fx_swirl_effect, 0.0f, p, 6u);
    f.u.custom.flags = LNV_FILTER_CUSTOM_WHOLE;   /* from the other side of the circle */
    return f;
}
