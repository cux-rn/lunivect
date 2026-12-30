/*
 * Lunivect Render2D - lnv_effect_pixelate (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_pixelate.h"

LNV_R2D_FX_EFFECT(fx_pixelate, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_pixelate(float cell)
{
    LnvFilterOp f;
    float p[1];
    p[0] = lnv_r2d_fx_in_(cell, 0.0f, 256.0f);
    f = lnv_filter_custom(&fx_pixelate_effect, p[0], p, 1u);
    f.u.custom.blur = 0.35f * p[0];   /* weights a cell about evenly */
    return f;
}
