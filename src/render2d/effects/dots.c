/*
 * Lunivect Render2D - lnv_effect_dots (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_dots.h"

LNV_R2D_FX_EFFECT(fx_dots, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_dots(float cell, float gap)
{
    LnvFilterOp f;
    float p[2];
    p[0] = lnv_r2d_fx_in_(cell, 0.0f, 256.0f);
    p[1] = lnv_r2d_fx_in_(gap, 0.0f, p[0]);
    f = lnv_filter_custom(&fx_dots_effect, p[0], p, 2u);
    f.u.custom.blur = 0.35f * p[0];
    return f;
}
