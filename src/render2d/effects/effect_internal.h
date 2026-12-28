/*
 * Lunivect Render2D - what the effects of lunivect/render2d_effects.h have in common (RFC-0052 §4). One file each, so that a program gets
 * the shaders of those it calls and no others.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_RENDER2D_EFFECT_INTERNAL_H
#define LUNIVECT_RENDER2D_EFFECT_INTERNAL_H

#include "../render2d_internal.h"
#include "lunivect/render2d_effects.h"

#include <math.h>

#define LNV_R2D_FX_PLACE 1.0e6f            /* no place is further away */
#define LNV_R2D_FX_TURN 6.28318530718f

/* The effect of a generated header: `strengths` numbers that are 0 where it does nothing. */
#define LNV_R2D_FX_EFFECT(name, passes, strengths, b0, b1, b2, b3)                                                                    \
    static const LnvR2dEffectInfo_ name##_info = {strengths, {b0, b1, b2, b3}};                                                       \
    static const LnvFilterEffect name##_effect = {                                                                                    \
        (uint32_t)sizeof(LnvFilterEffect), lnv_filter_effect_##name##_frags_,                                                         \
        (uint32_t)(sizeof(lnv_filter_effect_##name##_frags_) / sizeof(lnv_filter_effect_##name##_frags_[0])) - 1u, passes,            \
        "render2d." #name, &name##_info}

/* NaN counts as 0. */
LNV_INLINE float lnv_r2d_fx_in_(float v, float lo, float hi)
{
    if (!(v == v)) v = 0.0f;
    return v > lo ? (v < hi ? v : hi) : lo;
}

LNV_INLINE LnvVec2 lnv_r2d_fx_place_(LnvVec2 p)
{
    return lnv_vec2(lnv_r2d_fx_in_(p.x, -LNV_R2D_FX_PLACE, LNV_R2D_FX_PLACE), lnv_r2d_fx_in_(p.y, -LNV_R2D_FX_PLACE, LNV_R2D_FX_PLACE));
}

/* The same angle within one turn around 0, for an exact sine in the shader. */
LNV_INLINE float lnv_r2d_fx_angle_(float a)
{
    a = lnv_r2d_fx_in_(a, -1.0e9f, 1.0e9f);
    return (float)remainder((double)a, 6.283185307179586);
}

/* A number of turns that may grow for ever: beyond `most` whole ones are taken away. Below it they stay, a transition may count them. */
LNV_INLINE float lnv_r2d_fx_turns_(float v, float most)
{
    v = lnv_r2d_fx_in_(v, -1.0e9f, 1.0e9f);
    return fabsf(v) > most ? lnv_r2d_fx_angle_(v) : v;
}

#endif /* LUNIVECT_RENDER2D_EFFECT_INTERNAL_H */
