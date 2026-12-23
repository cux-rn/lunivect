// Thick glass with a curved rim over a filtered backdrop (lnv_canvas_draw_glass, RFC-0029 section 4.3).
// SPDX-License-Identifier: MIT
//
// Runs behind vs_custom like a custom shader, with the same bindings. "Local" is the space of local_pos.

#include "../../../include/lunivect/shaders/render2d_custom.hlsli"

#define GLASS_MAX_SHAPES 8

cbuffer LnvCustomUniforms : register(b1)
{
    float4 g_map;        // texture coordinates = physical position * xy + zw
    float4 g_lim;        // centres of the outermost texels of the backdrop (min, max)
    float4 g_axes;       // physical length of the local x axis (xy) and y axis (zw)
    float4 g_optic;      // width of the rim, distance from the rim to the backdrop, refractive index, 3 * merge
    float4 g_light;      // direction to the light, dispersion, one DIP in local units
    float4 g_tint;       // these three: straight alpha, sRGB-encoded
    float4 g_highlight;
    float4 g_shadow;
    float4 g_cast;       // offset of the shadow, its sigma, number of shapes
    float4 g_mode;       // x > 0.5: only what is removed from the target, in alpha; y > 0.5: some corner reaches
                         // across a centre line of its shape
    float4 g_shape[GLASS_MAX_SHAPES * 2]; // (centre, half size), (radii: top left, top right, bottom right, bottom left)
};

// Signed distance to the shapes, which flow into each other where they are close. g = its gradient, shorter than
// 1 in between. rim = the width of the curved part there.
float glass_distance(float2 p, out float2 g, out float rim)
{
    int count = (int)(g_cast.w + 0.5);
    float d = 0.0;
    g = float2(0.0, 0.0);
    rim = 0.0;
    [loop] for (int i = 0; i < count; ++i)
    {
        float4 box = g_shape[i * 2];
        float2 gi;
        float di;
        [branch] if (g_mode.y > 0.5) { di = lnv_custom_sd_rrect_all_(p - box.xy, box.zw, g_shape[i * 2 + 1], gi); }
        else { di = lnv_custom_sd_rrect_near_(p - box.xy, box.zw, g_shape[i * 2 + 1], gi); }
        // Cubic smooth minimum. Edges that face the same way are left alone: they would bulge outwards.
        float k = max(g_optic.w * saturate(0.5 - 0.5 * dot(g, gi)), 1e-6);
        float h = saturate(1.0 - abs(d - di) / k);
        float w = di < d ? 1.0 - 0.5 * h * h : 0.5 * h * h;
        if (i == 0) { d = di; h = 0.0; w = 1.0; }
        d = min(d, di) - h * h * h * k / 6.0;
        g = lerp(g, gi, w);
        rim = lerp(rim, min(g_optic.x, min(box.z, box.w)), w);
    }
    return d;
}

float4 glass_over(float4 top, float4 below) { return top + below * (1.0 - top.a); }

float4 glass_ink(float4 straight, float amount)
{
    float a = straight.a * amount;
    return lnv_custom_encode_target_(float4(straight.rgb * a, a));
}

float4 glass_backdrop(float2 phys)
{
    float4 c = lnv_tex0.SampleLevel(lnv_sampler, clamp(phys * g_map.xy + g_map.zw, g_lim.xy, g_lim.zw), 0.0);
    c.a = min(c.a, 1.0);   // adding colours in a float canvas also adds alpha
    return c;
}

float4 ps_glass(LnvCustomVSOut_ i) : SV_Target
{
    float2 Jx = ddx(i.local_pos);
    float2 Jy = ddy(i.local_pos);
    float2 g;
    float rim;
    float d = glass_distance(i.local_pos, g, rim);
    float cov = saturate(0.5 - d / lnv_custom_local_px_width_(g, Jx, Jy));
    float shade = 0.0;
    [branch] if (g_shadow.a > 0.0 && cov < 1.0)
    {
        float2 unused_g;
        float unused_rim;
        float ds = glass_distance(i.local_pos - g_cast.xy, unused_g, unused_rim);
        shade = 1.0 - smoothstep(-2.0 * g_cast.z, 2.0 * g_cast.z, ds);
    }
    float mask = i.rect_info.w;
    int clip_idx = (int)(i.clip_aa.x + 0.5);
    if (clip_idx > 0)
    {
        mask *= lnv_custom_eval_clip_(i.phys_pos, clip_idx);
    }
    // The shadow lies on the canvas beside the glass, never under it.
    float4 shadow = glass_ink(g_shadow, shade * (1.0 - cov));
    if (g_mode.x > 0.5) return float4(0.0, 0.0, 0.0, (cov + shadow.a) * mask);
    [branch] if (cov <= 0.0) return shadow * mask;

    // The surface rises from the rim to a flat top along a superellipse: height = (1 - u^4)^(1/4), u = 1 at the
    // rim. A ray from above bends inwards there and meets the backdrop further from the edge.
    float u = 1.0 - saturate(-d / max(rim, 1e-6));
    float u4 = u * u * u * u;
    float base = max(1.0 - u4, 0.0);
    float height = sqrt(sqrt(base));
    float2 slope = float2(u * u * u, height * height * height); // rise, run
    slope /= max(length(slope), 1e-6);
    float sin_i = slope.x, cos_i = slope.y;
    float sin_t = sin_i / g_optic.z;
    float cos_t = sqrt(1.0 - sin_t * sin_t);
    float bend = (sin_i * cos_t - cos_i * sin_t) / (cos_i * cos_t + sin_i * sin_t);
    float2 to = g * (-bend * (g_optic.y + rim * height));
    to = g_axes.xy * to.x + g_axes.zw * to.y;

    float2 phys = floor(i.phys_pos) + 0.5; // see uv0_of in render2d_filter.hlsl
    float4 col = glass_backdrop(phys + to);
    [branch] if (g_light.z * u > 0.0)
    {
        float4 red = glass_backdrop(phys + to * (1.0 - g_light.z));
        float4 blue = glass_backdrop(phys + to * (1.0 + g_light.z));
        col = float4(red.r, col.g, blue.b, max(col.a, max(red.a, blue.a)));
    }
    col = glass_over(glass_ink(g_tint, 1.0), col);

    // A line of light along the rim, brightest where it faces the light, weaker on the far side, and a sheen
    // that fades with the curve.
    float facing = dot(g, g_light.xy);
    facing = facing > 0.0 ? facing : -0.6 * facing;
    float line_pos = max(-d, 0.0) / (0.9 * g_light.w);
    float gleam = exp(-0.5 * line_pos * line_pos) * (0.25 + 0.75 * facing) + 0.3 * facing * sin_i * sin_i;
    col = glass_over(glass_ink(g_highlight, saturate(gleam)), col);
    return (col * cov + shadow) * mask;
}
