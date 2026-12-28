/*
 * Lunivect Render2D - lnv_effect_convolve (RFC-0052 §4).
 * SPDX-License-Identifier: MIT
 */
#include "effect_internal.h"
#include "../shaders/generated/fx_convolve.h"

LNV_R2D_FX_EFFECT(fx_convolve, 1u, 10u, 0.0f, 0.0f, 0.0f, 0.0f);

LnvFilterOp lnv_effect_convolve(const float *kernel, float divisor, float bias)
{
    float p[10] = {0.0f}, sum = 0.0f;
    uint32_t i;
    if (kernel != NULL) {
        for (i = 0u; i < 9u; ++i) {
            p[i] = lnv_r2d_fx_in_(kernel[i], -1.0e6f, 1.0e6f);
            sum += p[i];
        }
        divisor = lnv_r2d_fx_in_(divisor, -1.0e9f, 1.0e9f);
        if (divisor == 0.0f) divisor = fabsf(sum) > 1.0e-6f ? sum : 1.0f;
        for (i = 0u; i < 9u; ++i) p[i] = lnv_r2d_fx_in_(p[i] / divisor, -1.0e6f, 1.0e6f);
        p[4] -= 1.0f;   /* the shader adds the pixel itself */
        p[9] = lnv_r2d_fx_in_(bias, -1.0f, 1.0f);
    }
    return lnv_filter_custom(&fx_convolve_effect, 1.0f, p, 10u);
}
