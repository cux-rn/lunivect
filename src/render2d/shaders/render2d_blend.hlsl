// Composites a layer with a blend mode that the fixed-function unit does not have (lnv_canvas_push_blend_layer,
// RFC-0029 section 5.1).
// SPDX-License-Identifier: MIT
//
// Runs behind vs_custom like a custom shader, with the same bindings. All values are those that the target stores, premultiplied.
//
// Blend modes, W3C Compositing and Blending Level 1: the shader returns the source colour mixed with B(Cb, Cs), and ordinary
// source-over does the rest, so one draw is enough and what is behind the layer is not lost where the coverage is partial.
// Porter-Duff operators: dst * (1 - c * (1 - Fb)) + c * Fa * src, with c the coverage. First the part in brackets with
// LNV_R2D_BLEND_ERASE, then the sum.

#include "../../../include/lunivect/shaders/render2d_custom.hlsli"

cbuffer LnvCustomUniforms : register(b1)
{
    float4 b_layer_map;   // texture coordinates of the layer = physical position * xy + zw
    float4 b_layer_lim;   // centres of the outermost texels that belong to it (min, max)
    float4 b_back_map;    // the same for what is behind it
    float4 b_back_lim;
    float4 b_mode;        // LnvCanvasBlend, 1 = the erasing draw, 0, 0
};

// The same numbers as LNV_CANVAS_BLEND_* in render2d.h.
static const int BLEND_MULTIPLY = 3;
static const int BLEND_OVERLAY = 4;
static const int BLEND_DARKEN = 5;
static const int BLEND_LIGHTEN = 6;
static const int BLEND_COLOR_DODGE = 7;
static const int BLEND_COLOR_BURN = 8;
static const int BLEND_HARD_LIGHT = 9;
static const int BLEND_SOFT_LIGHT = 10;
static const int BLEND_DIFFERENCE = 11;
static const int BLEND_EXCLUSION = 12;
static const int BLEND_HUE = 13;
static const int BLEND_SATURATION = 14;
static const int BLEND_COLOR = 15;
static const int BLEND_LUMINOSITY = 16;
static const int BLEND_SUBTRACT = 17;
static const int BLEND_DIVIDE = 18;
static const int BLEND_LINEAR_BURN = 19;
static const int BLEND_LINEAR_LIGHT = 20;
static const int BLEND_VIVID_LIGHT = 21;
static const int BLEND_PIN_LIGHT = 22;
static const int BLEND_HARD_MIX = 23;
static const int BLEND_DARKER_COLOR = 24;
static const int BLEND_LIGHTER_COLOR = 25;
static const int BLEND_SRC = 26;
static const int BLEND_DST = 27;
static const int BLEND_DST_OVER = 28;
static const int BLEND_SRC_IN = 29;
static const int BLEND_DST_IN = 30;
static const int BLEND_SRC_OUT = 31;
static const int BLEND_DST_OUT = 32;
static const int BLEND_SRC_ATOP = 33;
static const int BLEND_DST_ATOP = 34;
static const int BLEND_XOR = 35;

// Dividing by alpha gives 0.9999999 for some whites. Where a formula jumps at 0 or 1, all of this counts as the end.
static const float BLEND_EPS = 1.0 / 1024.0;
// Less than this is no difference. The smallest step of an 8-bit sRGB target is 3e-4.
static const float BLEND_TINY = 2e-4;

float blend_dodge(float b, float s)
{
    float res = min(1.0, b / max(1.0 - s, BLEND_EPS));
    if (s >= 1.0 - BLEND_EPS) res = 1.0;
    if (b <= BLEND_EPS) res = 0.0;
    return res;
}

float blend_burn(float b, float s)
{
    float res = 1.0 - min(1.0, (1.0 - b) / max(s, BLEND_EPS));
    if (s <= BLEND_EPS) res = 0.0;
    if (b >= 1.0 - BLEND_EPS) res = 1.0;
    return res;
}

float blend_hard_light(float b, float s)
{
    return (s <= 0.5) ? (b * 2.0 * s) : (b + (2.0 * s - 1.0) - b * (2.0 * s - 1.0));
}

float blend_soft_light(float b, float s)
{
    float res;
    if (s <= 0.5)
    {
        res = b - (1.0 - 2.0 * s) * b * (1.0 - b);
    }
    else
    {
        float d = (b <= 0.25) ? (((16.0 * b - 12.0) * b + 4.0) * b) : sqrt(b);
        res = b + (2.0 * s - 1.0) * (d - b);
    }
    return res;
}

float blend_channel(int mode, float b, float s)
{
    float res = s;
    if (mode == BLEND_MULTIPLY) res = b * s;
    else if (mode == BLEND_OVERLAY) res = blend_hard_light(s, b);
    else if (mode == BLEND_DARKEN) res = min(b, s);
    else if (mode == BLEND_LIGHTEN) res = max(b, s);
    else if (mode == BLEND_COLOR_DODGE) res = blend_dodge(b, s);
    else if (mode == BLEND_COLOR_BURN) res = blend_burn(b, s);
    else if (mode == BLEND_HARD_LIGHT) res = blend_hard_light(b, s);
    else if (mode == BLEND_SOFT_LIGHT) res = blend_soft_light(b, s);
    else if (mode == BLEND_DIFFERENCE) res = abs(b - s);
    else if (mode == BLEND_EXCLUSION) res = b + s - 2.0 * b * s;
    else if (mode == BLEND_SUBTRACT) res = max(b - s, 0.0);
    else if (mode == BLEND_DIVIDE) res = (b <= BLEND_TINY) ? 0.0 : min(1.0, b / max(s, 1e-6));
    else if (mode == BLEND_LINEAR_BURN) res = max(b + s - 1.0, 0.0);
    else if (mode == BLEND_LINEAR_LIGHT) res = saturate(b + 2.0 * s - 1.0);
    else if (mode == BLEND_VIVID_LIGHT) res = (s <= 0.5) ? blend_burn(b, 2.0 * s) : blend_dodge(b, 2.0 * s - 1.0);
    else if (mode == BLEND_PIN_LIGHT) res = (s <= 0.5) ? min(b, 2.0 * s) : max(b, 2.0 * s - 1.0);
    else if (mode == BLEND_HARD_MIX) res = (b + s >= 1.0 - 0.5 / 255.0) ? 1.0 : 0.0;
    return res;
}

float blend_lum(float3 c) { return dot(c, float3(0.3, 0.59, 0.11)); }

float3 blend_set_lum(float3 c, float l)
{
    c += l - blend_lum(c);
    float n = min(c.r, min(c.g, c.b));
    float x = max(c.r, max(c.g, c.b));
    if (n < 0.0) c = l + (c - l) * (l / max(l - n, 1e-6));
    if (x > 1.0) c = l + (c - l) * ((1.0 - l) / max(x - l, 1e-6));
    return c;
}

float blend_sat(float3 c) { return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)); }

float3 blend_set_sat(float3 c, float s)
{
    float n = min(c.r, min(c.g, c.b));
    float d = max(c.r, max(c.g, c.b)) - n;
    return (d > BLEND_TINY) ? ((c - n) * (s / d)) : float3(0.0, 0.0, 0.0);
}

float3 blend_colors(int mode, float3 b, float3 s)
{
    float3 res;
    if (mode == BLEND_HUE) res = blend_set_lum(blend_set_sat(s, blend_sat(b)), blend_lum(b));
    else if (mode == BLEND_SATURATION) res = blend_set_lum(blend_set_sat(b, blend_sat(s)), blend_lum(b));
    else if (mode == BLEND_COLOR) res = blend_set_lum(s, blend_lum(b));
    else if (mode == BLEND_LUMINOSITY) res = blend_set_lum(b, blend_lum(s));
    // Equal colours that were divided by different alphas differ a little: then what is behind stays.
    else if (mode == BLEND_DARKER_COLOR) res = (blend_lum(s) < blend_lum(b) - BLEND_TINY) ? s : b;
    else if (mode == BLEND_LIGHTER_COLOR) res = (blend_lum(s) > blend_lum(b) + BLEND_TINY) ? s : b;
    else res = float3(blend_channel(mode, b.r, s.r), blend_channel(mode, b.g, s.g), blend_channel(mode, b.b, s.b));
    return res;
}

float4 ps_blend(LnvCustomVSOut_ i) : SV_Target
{
    float2 hs = i.rect_info.xy * 0.5;
    float cov;
    if (i.clip_aa.y > 0.5)
    {
        cov = lnv_custom_box_cov_(i.local_pos, hs, i.clip_aa.zw);
    }
    else
    {
        float2 g;
        float d = lnv_custom_sd_box_(i.local_pos, hs, g);
        cov = saturate(0.5 - d / lnv_custom_local_px_width_(g, ddx(i.local_pos), ddy(i.local_pos)));
    }
    int clip_idx = (int)(i.clip_aa.x + 0.5);
    if (clip_idx > 0)
    {
        cov *= lnv_custom_eval_clip_(i.phys_pos, clip_idx);
    }

    // Pixel for pixel, and with the nearest sampler: at the centre of a pixel, bilinear filters of some GPUs let 1/256 of the next one
    // in, and there are modes that jump.
    float2 at = floor(i.phys_pos) + 0.5;
    float4 src = lnv_tex0.SampleLevel(lnv_mask_sampler_, clamp(at * b_layer_map.xy + b_layer_map.zw, b_layer_lim.xy, b_layer_lim.zw), 0.0);
    float4 dst = lnv_tex1.SampleLevel(lnv_mask_sampler_, clamp(at * b_back_map.xy + b_back_map.zw, b_back_lim.xy, b_back_lim.zw), 0.0);
    src.a = min(src.a, 1.0);   // LNV_CANVAS_BLEND_ADD goes past 1 in a float target
    dst.a = min(dst.a, 1.0);
    src *= i.rect_info.w;

    int mode = (int)(b_mode.x + 0.5);
    float4 res;
    if (mode < BLEND_SRC)
    {
        float3 s = (src.a > 0.0) ? (src.rgb / src.a) : float3(0.0, 0.0, 0.0);
        float3 b = (dst.a > 0.0) ? (dst.rgb / dst.a) : float3(0.0, 0.0, 0.0);
        if (b_mode.z < 0.5)
        {
            s = saturate(s);
            b = saturate(b);
        }
        // The formulas know 0..1. A backdrop that is brighter is blended as bright as white and multiplied again; one that is more
        // saturated than sRGB keeps the rest as far as the formula keeps the saturation (RFC-0055 §6).
        float over = max(1.0, max(b.r, max(b.g, b.b)));
        float3 cb = saturate(b / over);
        float3 mixed = blend_colors(mode, cb, saturate(s));
        mixed = (mixed + (b / over - cb) * min(1.0, blend_sat(mixed) / max(blend_sat(cb), 1e-4))) * over;
        res = float4(lerp(s, mixed, dst.a) * src.a, src.a);
    }
    else
    {
        float fa = 0.0;
        float fb = 0.0;
        if (mode == BLEND_SRC) fa = 1.0;
        else if (mode == BLEND_DST) fb = 1.0;
        else if (mode == BLEND_DST_OVER) { fa = 1.0 - dst.a; fb = 1.0; }
        else if (mode == BLEND_SRC_IN) fa = dst.a;
        else if (mode == BLEND_DST_IN) fb = src.a;
        else if (mode == BLEND_SRC_OUT) fa = 1.0 - dst.a;
        else if (mode == BLEND_DST_OUT) fb = 1.0 - src.a;
        else if (mode == BLEND_SRC_ATOP) { fa = dst.a; fb = 1.0 - src.a; }
        else if (mode == BLEND_DST_ATOP) { fa = 1.0 - dst.a; fb = src.a; }
        else if (mode == BLEND_XOR) { fa = 1.0 - dst.a; fb = 1.0 - src.a; }
        res = (b_mode.y > 0.5) ? float4(0.0, 0.0, 0.0, 1.0 - fb) : (src * fa);
    }
    return res * cov;
}
