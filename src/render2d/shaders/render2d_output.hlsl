// Lunivect Render2D: lnv_render2d_output (RFC-0055 §7). From a target with LNV_GPU_ENCODING_EXTENDED_SRGB to a swapchain.
// SPDX-License-Identifier: MIT

// The vertex shader is vs_filter of render2d_filter.hlsl, which programs have already.

cbuffer OutputParams : register(b0)
{
    float4 o_size;       // (width, height) in pixels, the encoded value that ordinary light over a transparent place may have, strength of the dithering
    float4 o_light;      // white of the target, headroom, 1 = half floats with linear light, 0 = 8 bits with the curve of sRGB
    float4 o_to[3];      // from linear sRGB to the primaries in which light is cut off: those of the target, or BT.2020 with half floats
    float4 o_back[3];    // half floats: from there back to sRGB
    float4 o_unused[8];  // vs_filter wants a buffer of this size
};

Texture2D o_source : register(t0);

struct OutputVSOut
{
    float4 pos : SV_Position;
    float2 px  : TEXCOORD0;
};

float3 out_rows(float4 m[3], float3 c) { return float3(dot(m[0].rgb, c), dot(m[1].rgb, c), dot(m[2].rgb, c)); }

// An 8 x 8 Bayer matrix, in -0.5 .. 0.5 (fx_dither in render2d_fx.hlsli).
float out_dither(int2 pixel)
{
    uint2 p = (uint2)(pixel & 7);
    uint q = p.x ^ p.y;
    uint v = ((q & 1u) << 5) | ((p.y & 1u) << 4) | ((q & 2u) << 2) | ((p.y & 2u) << 1) | ((q & 4u) >> 1) | ((p.y & 4u) >> 2);
    return ((float)v + 0.5) / 64.0 - 0.5;
}

float4 ps_output(OutputVSOut i) : SV_Target0
{
    int2 at = int2(floor(i.px));
    float4 c = o_source.Load(int3(at, 0));
    // A custom shader may have left NaN: 0 instead. In integers, as compilers drop `c != c`.
    c = asfloat(asuint(c) * uint4((asuint(c) & 0x7FFFFFFFu) <= 0x7F800000u));
    c.rgb = clamp(c.rgb, -65504.0, 65504.0);
    float a = saturate(c.a);
    // What the light is divided by, and multiplied with at the end. That is the alpha, and more where light without coverage lies on a
    // transparent place (a glow, LNV_CANVAS_BLEND_ADD), which would be much too bright divided by it.
    float k = clamp(max(c.r, max(c.g, c.b)) / o_size.z, a, 1.0);
    float3 e = abs(c.rgb) / max(k, 1e-6);
    float3 steep = step(0.04045001, e);
    float3 light = sign(c.rgb) * (e / 12.92 * (1.0 - steep) + pow((e + 0.055) / 1.055, 2.4) * steep);

    float3 wide = out_rows(o_to, light);
    if (o_light.z > 0.0)
    {
        // Half floats, linear light with the primaries of sRGB. What adds up to more than the screen can show is cut off, as an ordinary
        // target does at 1. In BT.2020: a saturated colour has more than 1 of red in sRGB without being brighter than white.
        light += out_rows(o_back, min(wide, o_light.y) - wide);
        return float4(light * (k * o_light.x), a);
    }
    wide = saturate(wide);
    steep = step(0.0031308001, wide);
    light = (wide * 12.92 * (1.0 - steep) + (1.055 * pow(max(wide, 1e-12), 1.0 / 2.4) - 0.055) * steep) * k;
    if (k > 0.0) light = max(light + out_dither(at) * o_size.w, 0.0);
    return float4(light, a);
}
