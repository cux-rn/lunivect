/*
 * Lunivect Render2D - lnv_effect_ripple (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_ripple.h"

LNV_R2D_FX_EFFECT(fx_ripple, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_ripple(LnvVec2 center, float amplitude, float wavelength, float phase, float radius)
{
    float p[6] = {0.0f};
    center = lnv_r2d_fx_place_(center);
    p[0] = lnv_r2d_fx_in_(amplitude, 0.0f, 256.0f);
    p[1] = lnv_r2d_fx_in_(wavelength, 1.0f, LNV_R2D_FX_PLACE);
    p[2] = lnv_r2d_fx_in_(phase, -1.0e5f, 1.0e5f);
    p[3] = lnv_r2d_fx_in_(radius, 0.0f, LNV_R2D_FX_PLACE);
    p[4] = center.x;
    p[5] = center.y;
    return lnv_filter_custom(&fx_ripple_effect, p[0], p, 6u);
}
