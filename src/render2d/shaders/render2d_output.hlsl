// Lunivect Render2D: lnv_render2d_output (RFC-0055 §7). From a target with LNV_GPU_ENCODING_EXTENDED_SRGB to a swapchain.
// SPDX-License-Identifier: MIT

cbuffer OutputParams : register(b0)
{
    float4 o_size;     // (width, height) in pixels, the encoded value that ordinary light over a transparent place may have, strength of the dithering
    float4 o_light;    // white of the target, headroom
    float4 o_rows[3];  // from linear sRGB to the primaries of the target
};

Texture2D o_source : register(t0);

struct OutputVSOut
{
    float4 pos : SV_Position;
    float2 px  : TEXCOORD0;
};

OutputVSOut vs_output(uint vid : SV_VertexID)
{
    OutputVSOut o;
    float2 t = float2((vid & 1u) != 0u ? 2.0 : 0.0, (vid & 2u) != 0u ? 2.0 : 0.0);   // one triangle that covers more than all
    o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
    o.px = t * o_size.xy;
    return o;
}

float out_decode(float e)
{
    float a = abs(e);
    a = (a <= 0.04045) ? (a / 12.92) : pow((a + 0.055) / 1.055, 2.4);
    return (e < 0.0) ? -a : a;
}

float out_encode(float x) { return (x <= 0.0031308) ? (x * 12.92) : (1.055 * pow(x, 1.0 / 2.4) - 0.055); }

// Linear sRGB without alpha; `k`: what it is to be multiplied with. That is the alpha, and more where light without coverage lies on
// a transparent place (a glow, LNV_CANVAS_BLEND_ADD), which would be much too bright divided by it.
float3 out_light(int2 at, out float a, out float k)
{
    float4 c = o_source.Load(int3(at, 0));
    // A custom shader may have left NaN. Compilers drop `c != c`.
    c = float4((asuint(c.r) & 0x7FFFFFFFu) > 0x7F800000u ? 0.0 : c.r, (asuint(c.g) & 0x7FFFFFFFu) > 0x7F800000u ? 0.0 : c.g,
               (asuint(c.b) & 0x7FFFFFFFu) > 0x7F800000u ? 0.0 : c.b, (asuint(c.a) & 0x7FFFFFFFu) > 0x7F800000u ? 0.0 : c.a);
    c.rgb = clamp(c.rgb, -65504.0, 65504.0);
    a = saturate(c.a);
    k = clamp(max(c.r, max(c.g, c.b)) / o_size.z, a, 1.0);
    float3 e = (k > 0.0) ? (c.rgb / k) : float3(0.0, 0.0, 0.0);
    return float3(out_decode(e.r), out_decode(e.g), out_decode(e.b));
}

// Half floats, linear light with the primaries of sRGB.
float4 ps_output_linear(OutputVSOut i) : SV_Target0
{
    static const float3x3 TO_BT2020 = float3x3(0.627403895934699, 0.329283038377884, 0.0433130656874172,
                                               0.0690972893582321, 0.919540395075459, 0.0113623155663092,
                                               0.0163914388751503, 0.0880133078772257, 0.895595253247624);
    static const float3x3 FROM_BT2020 = float3x3(1.66049100210843, -0.587641138788550, -0.0728498633198849,
                                                 -0.124550474521591, 1.13289989712596, -0.00834942260436947,
                                                 -0.0181507633549053, -0.100578898008007, 1.11872966136291);
    float a, k;
    float3 light = out_light(int2(floor(i.px)), a, k);
    // What adds up to more than the screen can show is cut off, as an ordinary target does at 1. In BT.2020: a saturated colour has more than
    // 1 of red in sRGB without being brighter than white.
    float3 wide = mul(TO_BT2020, light);
    light += mul(FROM_BT2020, min(wide, o_light.y) - wide);
    return float4(light * (k * o_light.x), a);
}

// An 8 x 8 Bayer matrix, in -0.5 .. 0.5 (fx_dither in render2d_fx.hlsli).
float out_dither(int2 pixel)
{
    uint2 p = (uint2)(pixel & 7);
    uint q = p.x ^ p.y;
    uint v = ((q & 1u) << 5) | ((p.y & 1u) << 4) | ((q & 2u) << 2) | ((p.y & 2u) << 1) | ((q & 4u) >> 1) | ((p.y & 4u) >> 2);
    return ((float)v + 0.5) / 64.0 - 0.5;
}

// 8 bits, with the curve of sRGB.
float4 ps_output_8bit(OutputVSOut i) : SV_Target0
{
    int2 at = int2(floor(i.px));
    float a, k;
    float3 light = out_light(at, a, k);
    light = saturate(float3(dot(o_rows[0].rgb, light), dot(o_rows[1].rgb, light), dot(o_rows[2].rgb, light)));
    light = float3(out_encode(light.r), out_encode(light.g), out_encode(light.b)) * k;
    if (k > 0.0) light = max(light + out_dither(at) * o_size.w, 0.0);
    return float4(light, a);
}
