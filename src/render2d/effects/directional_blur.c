/*
 * Lunivect Render2D - lnv_effect_directional_blur (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_directional_blur.h"

LNV_R2D_FX_EFFECT(fx_directional_blur, 2u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_directional_blur(float angle, float length)
{
    float p[3];
    p[0] = lnv_r2d_fx_in_(length, 0.0f, 512.0f);
    angle = lnv_r2d_fx_angle_(angle);
    p[1] = cosf(angle);
    p[2] = sinf(angle);
    return lnv_filter_custom(&fx_directional_blur_effect, 0.5f * p[0], p, 3u);
}
