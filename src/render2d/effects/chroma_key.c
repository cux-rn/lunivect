/*
 * Lunivect Render2D - lnv_effect_chroma_key (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_chroma_key.h"

LNV_R2D_FX_EFFECT(fx_chroma_key, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_chroma_key(LnvColor8 key, float similarity, float softness, float spill)
{
    float p[6] = {0.0f}, r = (float)key.r / 255.0f, g = (float)key.g / 255.0f, b = (float)key.b / 255.0f;
    p[0] = 1.0f;
    p[1] = lnv_r2d_fx_in_(similarity, 0.0f, 1.0f);
    p[2] = lnv_r2d_fx_in_(softness, 0.0f, 1.0f);
    p[3] = lnv_r2d_fx_in_(spill, 0.0f, 1.0f);
    p[4] = -0.168736f * r - 0.331264f * g + 0.5f * b;
    p[5] = 0.5f * r - 0.418688f * g - 0.081312f * b;
    return lnv_filter_custom(&fx_chroma_key_effect, 0.0f, p, 6u);
}
