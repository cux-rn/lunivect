/*
 * Lunivect Render2D - lnv_effect_zoom_blur (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_zoom_blur.h"

LNV_R2D_FX_EFFECT(fx_zoom_blur, 2u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_zoom_blur(LnvVec2 center, float amount)
{
    LnvFilterOp f;
    float p[6] = {0.0f};
    center = lnv_r2d_fx_place_(center);
    p[0] = lnv_r2d_fx_in_(amount, 0.0f, 0.95f);
    p[4] = center.x;
    p[5] = center.y;
    f = lnv_filter_custom(&fx_zoom_blur_effect, lnv_minf(512.0f * p[0] / (1.0f - p[0]), 128.0f), p, 6u);   /* whole for what is up to 512 DIP from the centre */
    f.u.custom.flags = LNV_FILTER_CUSTOM_WHOLE;
    return f;
}
