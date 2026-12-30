/*
 * Lunivect Render2D - lnv_effect_glitch (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_glitch.h"

LNV_R2D_FX_EFFECT(fx_glitch, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_glitch(float amount, uint32_t seed)
{
    float p[3];
    p[0] = lnv_r2d_fx_in_(amount, 0.0f, 1.0f);
    p[1] = (float)(seed & 0xFFFFu);   /* a float holds 24 bits */
    p[2] = (float)(seed >> 16);
    return lnv_filter_custom(&fx_glitch_effect, 40.0f * p[0], p, 3u);
}
