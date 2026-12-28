/*
 * Lunivect Render2D - lnv_effect_fade (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_fade.h"

LNV_R2D_FX_EFFECT(fx_fade, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_fade(LnvVec2 from, LnvVec2 to, float amount)
{
    float p[8] = {0.0f};
    from = lnv_r2d_fx_place_(from);
    to = lnv_r2d_fx_place_(to);
    p[0] = lnv_r2d_fx_in_(amount, 0.0f, 1.0f);
    p[4] = from.x;
    p[5] = from.y;
    p[6] = to.x;
    p[7] = to.y;
    return lnv_filter_custom(&fx_fade_effect, 0.0f, p, 8u);
}
