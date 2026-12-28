/*
 * Lunivect Render2D - lnv_effect_bevel (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_bevel.h"

LNV_R2D_FX_EFFECT(fx_bevel, 1u, 2u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_bevel(float size, float angle, float highlight, float shadow)
{
    LnvFilterOp f;
    float p[5];
    angle = lnv_r2d_fx_angle_(angle);
    p[0] = lnv_r2d_fx_in_(highlight, 0.0f, 1.0f);
    p[1] = lnv_r2d_fx_in_(shadow, 0.0f, 1.0f);
    p[2] = cosf(angle);
    p[3] = sinf(angle);
    p[4] = 0.5f * lnv_r2d_fx_in_(size, 0.0f, 64.0f);
    f = lnv_filter_custom(&fx_bevel_effect, 1.0f, p, 5u);   /* the slope reads the next pixels */
    f.u.custom.blur = p[4];
    return f;
}
