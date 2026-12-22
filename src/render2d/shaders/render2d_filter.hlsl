// Lunivect Render2D layer filters (RFC-0029 §3.2, T6-FX-03).
// SPDX-License-Identifier: MIT
//
// Every pass covers its whole region with one triangle strip and reads one or two pooled textures.
// Textures are larger than the region they hold, so sampling is limited to that region here and
// everything outside it reads as transparent (a "decal" border). The texels there must be finite, since
// bilinear samples at the edge read them with weight 0: passes into float targets clear them.

cbuffer FilterParams : register(b0)
{
    float4 f_size;     // (region width, region height, 0, 0) in output pixels
    float4 f_uv0;      // uv0 = output pixel * xy + zw
    float4 f_lim0;     // (region width, region height, 1 / texture width, 1 / texture height); region in uv
    float4 f_uv1;
    float4 f_lim1;
    float4 f_p[11];
};

Texture2D tex0 : register(t0);
Texture2D tex1 : register(t1);
SamplerState smp_linear : register(s0);

struct FilterVSOut
{
    float4 pos : SV_Position;
    float2 px  : TEXCOORD0;
};

FilterVSOut vs_filter(uint vid : SV_VertexID)
{
    FilterVSOut o;
    float2 t = float2((vid & 1u) != 0u ? 1.0 : 0.0, (vid & 2u) != 0u ? 1.0 : 0.0);
    o.pos = float4(t.x * 2.0 - 1.0, 1.0 - t.y * 2.0, 0.0, 1.0);
    o.px = t * f_size.xy;
    return o;
}

// Bilinear sample with transparent black outside the region: exact, also half a texel around the edge.
float4 sample0(float2 uv)
{
    float2 texel = f_lim0.zw;
    float2 cov = saturate(uv / texel + 0.5) * saturate((f_lim0.xy - uv) / texel + 0.5);
    return tex0.SampleLevel(smp_linear, clamp(uv, texel * 0.5, f_lim0.xy - texel * 0.5), 0.0) * (cov.x * cov.y);
}

float4 sample1(float2 uv)
{
    float2 texel = f_lim1.zw;
    float2 cov = saturate(uv / texel + 0.5) * saturate((f_lim1.xy - uv) / texel + 0.5);
    return tex1.SampleLevel(smp_linear, clamp(uv, texel * 0.5, f_lim1.xy - texel * 0.5), 0.0) * (cov.x * cov.y);
}

float2 uv0_of(float2 px) { return px * f_uv0.xy + f_uv0.zw; }
float2 uv1_of(float2 px) { return px * f_uv1.xy + f_uv1.zw; }

// Colour textures carry coverage in alpha, coverage textures (R8) in red.
float4 pick(float4 c, float alpha_only) { return alpha_only > 0.5 ? c.aaaa : c; }

// Copy, 2x / 4x box reduction, or enlargement. f_p[0] = (tap dx, tap dy, 4 taps?, alpha only)
float4 ps_filter_sample(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float2 d = f_p[0].xy;
    float4 c;
    if (f_p[0].z > 0.5)
    {
        c = (sample0(uv + float2(-d.x, -d.y)) + sample0(uv + float2(d.x, -d.y)) +
             sample0(uv + float2(-d.x, d.y)) + sample0(uv + float2(d.x, d.y))) * 0.25;
    }
    else
    {
        c = sample0(uv);
    }
    return pick(c, f_p[0].w);
}

// One direction of a Gaussian. f_p[0] = (step x, step y, pairs, alpha only), f_p[1].x = centre weight,
// f_p[2..5] = (offset, weight) of up to 8 bilinear tap pairs, two per row.
float4 ps_filter_blur(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float4 c = sample0(uv) * f_p[1].x;
    uint pairs = uint(f_p[0].z + 0.5);
    [loop]
    for (uint k = 0u; k < pairs; ++k)
    {
        float4 row = f_p[2u + (k >> 1u)];
        float2 ow = (k & 1u) == 0u ? row.xy : row.zw;
        float2 d = f_p[0].xy * ow.x;
        c += (sample0(uv + d) + sample0(uv - d)) * ow.y;
    }
    return pick(c, f_p[0].w);
}

// One direction of a dilation (max) or erosion (min).
// f_p[0] = (step x, step y, whole radius, alpha only), f_p[1] = (radius, erode?, 0, 0)
float4 ps_filter_morph(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float4 c = sample0(uv);
    bool erode = f_p[1].y > 0.5;
    uint whole = uint(f_p[0].z + 0.5);
    [loop]
    for (uint k = 1u; k <= whole + 1u; ++k)
    {
        // The last step stops at the exact, possibly fractional radius.
        float2 d = f_p[0].xy * min(float(k), f_p[1].x);
        float4 a = sample0(uv + d);
        float4 b = sample0(uv - d);
        c = erode ? min(c, min(a, b)) : max(c, max(a, b));
    }
    return pick(c, f_p[0].w);
}

// Combine an image (tex0, 1:1) with its shadow coverage (tex1, possibly reduced).
// f_p[0] = shadow colour, premultiplied; f_p[1] = (0 drop, 1 drop without the image, 2 inner; coverage in alpha?)
float4 ps_filter_shadow(FilterVSOut i) : SV_Target0
{
    float4 cov4 = sample1(uv1_of(i.px));
    float cov = f_p[1].y > 0.5 ? cov4.a : cov4.r;
    float4 src = float4(0.0, 0.0, 0.0, 0.0);
    float4 res;
    if (f_p[1].x < 0.5 || f_p[1].x > 1.5) src = sample0(uv0_of(i.px));
    if (f_p[1].x > 1.5)
    {
        float4 s = f_p[0] * (1.0 - cov);
        res = float4(src.rgb * (1.0 - s.a) + s.rgb * src.a, src.a);
    }
    else
    {
        float4 s = f_p[0] * cov;
        res = src + s * (1.0 - src.a);
    }
    return res;
}

float filter_to_srgb(float c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055; }
float filter_to_linear(float c) { return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0.0), 2.4); }

// f_p[0..3] = matrix rows (r, g, b, a), f_p[4] = offsets, f_p[5].x = the target stores linear values
float4 ps_filter_matrix(FilterVSOut i) : SV_Target0
{
    float4 c = sample0(uv0_of(i.px));
    float3 rgb = c.a > 1e-5 ? saturate(c.rgb / c.a) : float3(0.0, 0.0, 0.0);
    float4 v;
    float4 res;
    if (f_p[5].x > 0.5) rgb = float3(filter_to_srgb(rgb.r), filter_to_srgb(rgb.g), filter_to_srgb(rgb.b));
    v = float4(rgb, c.a);
    res = saturate(float4(dot(f_p[0], v), dot(f_p[1], v), dot(f_p[2], v), dot(f_p[3], v)) + f_p[4]);
    if (f_p[5].x > 0.5) res.rgb = float3(filter_to_linear(res.r), filter_to_linear(res.g), filter_to_linear(res.b));
    return float4(res.rgb * res.a, res.a);
}

// Continue an image past its edges. f_p[0] = image (min uv, max uv) in tex0, f_p[1] = (mode, half texel x, y, 0)
float4 ps_filter_tile(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float2 lo = f_p[0].xy;
    float2 size = f_p[0].zw - lo;
    float2 t = (uv - lo) / size;
    if (f_p[1].x > 2.5) t = frac(t);                                 // repeat
    else if (f_p[1].x > 1.5) t = 1.0 - abs(1.0 - 2.0 * frac(t * 0.5)); // mirror
    uv = clamp(lo + t * size, lo + f_p[1].yz, f_p[0].zw - f_p[1].yz);
    return tex0.SampleLevel(smp_linear, uv, 0.0);
}
