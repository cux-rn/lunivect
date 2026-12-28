/*
 * Lunivect Render2D - lnv_effect_luminance_to_alpha (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_luminance_to_alpha.h"

LNV_R2D_FX_EFFECT(fx_luminance_to_alpha, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_luminance_to_alpha(void)
{
    const float on = 1.0f;
    return lnv_filter_custom(&fx_luminance_to_alpha_effect, 0.0f, &on, 1u);
}
