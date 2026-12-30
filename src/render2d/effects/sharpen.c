/*
 * Lunivect Render2D - lnv_effect_sharpen (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_sharpen.h"

LNV_R2D_FX_EFFECT(fx_sharpen, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_sharpen(float amount, float sigma)
{
    LnvFilterOp f;
    float p[1];
    p[0] = lnv_r2d_fx_in_(amount, -1.0f, 10.0f);
    f = lnv_filter_custom(&fx_sharpen_effect, 0.0f, p, 1u);
    f.u.custom.blur = lnv_r2d_fx_in_(sigma, 0.0f, 64.0f);
    return f;
}
