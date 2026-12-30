/*
 * Lunivect Render2D - lnv_effect_vignette (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_vignette.h"

LNV_R2D_FX_EFFECT(fx_vignette, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_vignette(float amount, float radius, float softness, LnvColor8 color)
{
    float p[8] = {0.0f};
    p[0] = lnv_r2d_fx_in_(amount, 0.0f, 1.0f);
    p[1] = lnv_r2d_fx_in_(radius, 0.0f, 2.0f);
    p[2] = lnv_r2d_fx_in_(softness, 0.0f, 2.0f);
    p[4] = (float)color.r / 255.0f;
    p[5] = (float)color.g / 255.0f;
    p[6] = (float)color.b / 255.0f;
    p[7] = (float)color.a / 255.0f;
    return lnv_filter_custom(&fx_vignette_effect, 0.0f, p, 8u);
}
