// Lunivect Render2D: template for filters that an application writes (RFC-0052, LNV_FILTER_CUSTOM).
// SPDX-License-Identifier: MIT
// @stability experimental
//
// Write a file with
//
//     float4 lnv_filter(LnvFilterInput i) { ... }
//
// that returns the new colour of one pixel, sRGB-encoded and premultiplied, and compile it with
//
//     python tools/shaderc/shaderc.py --render2d-filter my_filter.hlsl --out generated
//
// or from a *.shader.json with "mode": "render2d_filter". Include the header that comes out in one C or C++ file, and give the result of
// its function lnv_filter_effect_my_filter() to lnv_filter_custom().
//
// What may be used in lnv_filter():
//
//     float4 lnv_source(float2 pos);   // the image at a place, interpolated; transparent outside of it, or with
//                                      // LNV_FILTER_CUSTOM_CLAMP and behind glass the last pixel
//     float4 lnv_blurred(float2 pos);  // the image as it came in, after a blur of LnvFilterCustom::blur
//     float4 lnv_texture(float2 uv);   // LnvFilterCustom::texture as it is stored (an _SRGB one: decoded); the edge repeats. Not with lnv_blurred()
//     float4 lnv_param[4];             // LnvFilterCustom::params: 0..3, 4..7, 8..11, 12..15
//     uint   lnv_pass;                 // 0 .. LnvFilterEffect::passes - 1; from 1 on lnv_source() is what the pass before returned
//
// Colours are 0..1. In a window with LnvWindowDesc::color on a screen that shows more than sRGB, those that are more saturated or brighter
// than sRGB has them lie outside of it, less than 0 or more than 1, and what lnv_filter() returns may, too.
//
// `pos` is in DIP, in the coordinates in which the layer was opened: for the `filter` of a control its own box, with (0, 0) at the top left.
// Only what is within LnvFilterCustom::outset of the pixel may be read, by all passes together, unless LNV_FILTER_CUSTOM_WHOLE is set.
//
// With `#define LNV_FILTER_STORED` in the file, the colours of lnv_source(), lnv_blurred() and lnv_filter() are premultiplied as the target
// stores them: sRGB-encoded, or linear light where the target is linear. For filters that only add up samples; saves the conversions.

#ifndef LUNIVECT_RENDER2D_FILTER_HLSLI
#define LUNIVECT_RENDER2D_FILTER_HLSLI

// FXC takes the result of a function that returns early, as in `if (lnv_pass == 0u) return ...;`, for a variable without a value.
#pragma warning(disable : 4000)

// 256 bytes, filled in by the renderer.
cbuffer LnvFilterParams_ : register(b0)
{
    float4 lnv_f_size_;     // (region width, region height) in output pixels; z = 1: the edges of the images repeat; w = 1: colours may lie outside of 0..1
    float4 lnv_f_uv0_;      // texture coordinate = output pixel * xy + zw
    float4 lnv_f_lim0_;     // (region width, region height, 1 / texture width, 1 / texture height); region in texture coordinates
    float4 lnv_f_uv1_;
    float4 lnv_f_lim1_;
    float4 lnv_f_inv0_;     // pos.x = dot((output pixel, 1), xyz); w = number of the pass
    float4 lnv_f_inv1_;     // pos.y; w = pixels per DIP
    float4 lnv_f_fwd0_;     // output pixel x = dot((pos, 1), xyz); w = 1: the target stores linear light
    float4 lnv_f_fwd1_;     // output pixel y
    float4 lnv_f_rect_;
    float4 lnv_param[4];
    float4 lnv_f_spare_[2];
};

Texture2D lnv_f_tex0_ : register(t0);
Texture2D lnv_f_tex1_ : register(t1);
SamplerState lnv_f_smp_ : register(s0);

#define lnv_pass ((uint)(lnv_f_inv0_.w + 0.5))

struct LnvFilterInput
{
    float2 pos;    // DIP: the centre of the pixel
    float4 rect;   // the box of the layer or control in the same coordinates: x, y, width, height. A layer without `bounds` has none, and this
                   // is what can be seen of it: give it bounds if the pattern is not to move along with the clip
    float px;      // pixels per DIP
};

float4 lnv_filter(LnvFilterInput i);
float4 lnv_source(float2 pos);
float4 lnv_blurred(float2 pos);
float4 lnv_texture(float2 uv);

#endif // LUNIVECT_RENDER2D_FILTER_HLSLI

#if defined(LNV_RENDER2D_FILTER_EMIT_MAIN_) && !defined(LUNIVECT_RENDER2D_FILTER_MAIN_EMITTED_)
#define LUNIVECT_RENDER2D_FILTER_MAIN_EMITTED_

float2 lnv_f_pixel_(float2 pos)
{
    float3 p = float3(pos, 1.0);
    return float2(dot(p, lnv_f_fwd0_.xyz), dot(p, lnv_f_fwd1_.xyz));
}

// Bilinear. Outside of the region transparent black, exact also half a texel around the edge, or the edge itself.
float4 lnv_f_sample_(Texture2D t, float2 uv, float4 lim)
{
    float2 texel = lim.zw;
    float2 cov = saturate(uv / texel + 0.5) * saturate((lim.xy - uv) / texel + 0.5);
    float4 c = t.SampleLevel(lnv_f_smp_, clamp(uv, texel * 0.5, lim.xy - texel * 0.5), 0.0);
    c.a = min(c.a, 1.0);   // LNV_CANVAS_BLEND_ADD goes past 1 in a float target
    return c * max(cov.x * cov.y, lnv_f_size_.z);
}

float4 lnv_f_from_target_(float4 c)
{
#ifndef LNV_FILTER_STORED
    if (lnv_f_fwd0_.w > 0.5 && c.a > 0.0)
    {
        float3 v = max(c.rgb / c.a, 0.0);
        v = float3(v.r <= 0.0031308 ? v.r * 12.92 : 1.055 * pow(v.r, 1.0 / 2.4) - 0.055,
                   v.g <= 0.0031308 ? v.g * 12.92 : 1.055 * pow(v.g, 1.0 / 2.4) - 0.055,
                   v.b <= 0.0031308 ? v.b * 12.92 : 1.055 * pow(v.b, 1.0 / 2.4) - 0.055);
        c.rgb = v * c.a;
    }
#endif
    return c;
}

float4 lnv_source(float2 pos)
{
    return lnv_f_from_target_(lnv_f_sample_(lnv_f_tex0_, lnv_f_pixel_(pos) * lnv_f_uv0_.xy + lnv_f_uv0_.zw, lnv_f_lim0_));
}

float4 lnv_blurred(float2 pos)
{
    return lnv_f_from_target_(lnv_f_sample_(lnv_f_tex1_, lnv_f_pixel_(pos) * lnv_f_uv1_.xy + lnv_f_uv1_.zw, lnv_f_lim1_));
}

float4 lnv_texture(float2 uv)
{
    return lnv_f_tex1_.SampleLevel(lnv_f_smp_, saturate(uv), 0.0);
}

struct LnvFilterVSOut_
{
    float4 pos : SV_Position;
    float2 px  : TEXCOORD0;
};

float4 ps_filter_custom(LnvFilterVSOut_ i) : SV_Target
{
    // The centre of a pixel: interpolation is a little off on some GPUs, and the weights of 8 bits let that be seen.
    float3 p = float3(floor(i.px) + 0.5, 1.0);
    LnvFilterInput f;
    float4 c;
    f.pos = float2(dot(p, lnv_f_inv0_.xyz), dot(p, lnv_f_inv1_.xyz));
    f.rect = lnv_f_rect_;
    f.px = lnv_f_inv1_.w;
    c = lnv_filter(f);
#ifndef LNV_FILTER_STORED
    if (lnv_f_fwd0_.w > 0.5 && c.a > 0.0)
    {
        float3 v = max(c.rgb / c.a, 0.0);
        v = float3(v.r <= 0.04045 ? v.r / 12.92 : pow((v.r + 0.055) / 1.055, 2.4),
                   v.g <= 0.04045 ? v.g / 12.92 : pow((v.g + 0.055) / 1.055, 2.4),
                   v.b <= 0.04045 ? v.b / 12.92 : pow((v.b + 0.055) / 1.055, 2.4));
        c.rgb = v * c.a;
    }
#endif
    return c;
}

#endif // LNV_RENDER2D_FILTER_EMIT_MAIN_
