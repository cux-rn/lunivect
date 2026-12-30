/*
 * Lunivect Render2D - lnv_effect_progressive_blur (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_progressive_blur.h"

LNV_R2D_FX_EFFECT(fx_progressive_blur, 4u, 1u, 0.125f, 0.25f, 0.5f, 1.0f);

LnvFilterOp lnv_effect_progressive_blur(LnvVec2 from, LnvVec2 to, float from_sigma, float to_sigma)
{
    LnvFilterOp f;
    float p[8] = {0.0f};
    from = lnv_r2d_fx_place_(from);
    to = lnv_r2d_fx_place_(to);
    p[1] = lnv_r2d_fx_in_(from_sigma, 0.0f, LNV_FILTER_MAX_SIGMA_PX);
    p[2] = lnv_r2d_fx_in_(to_sigma, 0.0f, LNV_FILTER_MAX_SIGMA_PX);
    p[0] = lnv_maxf(p[1], p[2]);
    p[4] = from.x;
    p[5] = from.y;
    p[6] = to.x;
    p[7] = to.y;
    f = lnv_filter_custom(&fx_progressive_blur_effect, 0.0f, p, 8u);
    f.u.custom.blur = p[0];
    return f;
}
