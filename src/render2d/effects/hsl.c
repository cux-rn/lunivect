/*
 * Lunivect Render2D - lnv_effect_hsl (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_hsl.h"

LNV_R2D_FX_EFFECT(fx_hsl, 1u, 3u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_hsl(float hue, float saturation, float lightness)
{
    float p[3];
    p[0] = lnv_r2d_fx_in_(hue, -4.0f * LNV_R2D_FX_TURN, 4.0f * LNV_R2D_FX_TURN) / LNV_R2D_FX_TURN;
    p[1] = lnv_r2d_fx_in_(saturation, -1.0f, 1.0f);
    p[2] = lnv_r2d_fx_in_(lightness, -1.0f, 1.0f);
    return lnv_filter_custom(&fx_hsl_effect, 0.0f, p, 3u);
}
