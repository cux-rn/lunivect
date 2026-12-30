/*
 * Lunivect Render2D - lnv_effect_displace (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_displace.h"

LNV_R2D_FX_EFFECT(fx_displace, 1u, 2u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_displace(LnvGpuTexture map, float x, float y)
{
    LnvFilterOp f;
    float p[2], far_;
    p[0] = map.id != 0u ? lnv_r2d_fx_in_(x, -256.0f, 256.0f) : 0.0f;   /* without a map the shader would read the image instead */
    p[1] = map.id != 0u ? lnv_r2d_fx_in_(y, -256.0f, 256.0f) : 0.0f;
    far_ = sqrtf(p[0] * p[0] + p[1] * p[1]);
    f = lnv_filter_custom(&fx_displace_effect, lnv_minf(far_, LNV_FILTER_CUSTOM_MAX_OUTSET), p, 2u);
    f.u.custom.texture = map;
    if (far_ > LNV_FILTER_CUSTOM_MAX_OUTSET) f.u.custom.flags = LNV_FILTER_CUSTOM_WHOLE;
    return f;
}
