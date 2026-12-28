/*
 * Lunivect Render2D - lnv_effect_wave (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_wave.h"

LNV_R2D_FX_EFFECT(fx_wave, 1u, 1u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_wave(float angle, float amplitude, float wavelength, float phase)
{
    float p[6] = {0.0f};
    angle = lnv_r2d_fx_angle_(angle);
    p[0] = lnv_r2d_fx_in_(amplitude, 0.0f, 256.0f);
    p[1] = lnv_r2d_fx_in_(wavelength, 1.0f, LNV_R2D_FX_PLACE);
    p[2] = lnv_r2d_fx_in_(phase, -1.0e5f, 1.0e5f);   /* whole turns stay: a transition may count them */
    p[4] = cosf(angle);
    p[5] = sinf(angle);
    return lnv_filter_custom(&fx_wave_effect, p[0], p, 6u);
}
