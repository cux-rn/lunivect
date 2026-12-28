/*
 * Lunivect Render2D - lnv_effect_scanlines (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_scanlines.h"

LNV_R2D_FX_EFFECT(fx_scanlines, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_scanlines(float spacing, float strength)
{
    float p[2];
    p[0] = lnv_r2d_fx_in_(strength, 0.0f, 1.0f);
    p[1] = lnv_r2d_fx_in_(spacing, 1.0f, 4096.0f);
    return lnv_filter_custom(&fx_scanlines_effect, 0.0f, p, 2u);
}
