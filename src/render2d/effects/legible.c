/*
 * Lunivect Render2D - lnv_effect_legible (RFC-0054 §2).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_legible.h"

LNV_R2D_FX_EFFECT(fx_legible, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

static float fx_luminance(LnvColor8 c)
{
    LnvColor v;
    c.a = 255u;
    v = lnv_color8_to_linear(c);
    return 0.2126f * v.r + 0.7152f * v.g + 0.0722f * v.b;
}

LnvFilterOp lnv_effect_legible(LnvColor8 text, LnvColor8 ground, float ratio)
{
    float p[7] = {0.0f}, lt = fx_luminance(text), lg = fx_luminance(ground);
    ratio = lnv_r2d_fx_in_(ratio, 1.0f, 21.0f);
    p[0] = lnv_minf(ratio - 1.0f, 1.0f);
    p[1] = lg > lt ? -1.0f : 1.0f;
    p[2] = lg > lt ? (lt + 0.05f) * ratio - 0.05f : (lt + 0.05f) / ratio - 0.05f;
    p[4] = (float)ground.r / 255.0f;
    p[5] = (float)ground.g / 255.0f;
    p[6] = (float)ground.b / 255.0f;
    return lnv_filter_custom(&fx_legible_effect, 0.0f, p, 7u);
}
