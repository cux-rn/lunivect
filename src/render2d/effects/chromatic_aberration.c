/*
 * Lunivect Render2D - lnv_effect_chromatic_aberration (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_chromatic_aberration.h"

LNV_R2D_FX_EFFECT(fx_chromatic_aberration, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_chromatic_aberration(float amount)
{
    float p[1];
    p[0] = lnv_r2d_fx_in_(amount, 0.0f, 64.0f);
    return lnv_filter_custom(&fx_chromatic_aberration_effect, 1.5f * p[0], p, 1u);   /* something may stick out of the box */
}
