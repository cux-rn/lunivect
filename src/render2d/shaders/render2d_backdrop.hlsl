// Draws a filtered backdrop into a rounded rectangle (lnv_canvas_draw_backdrop, RFC-0029 section 4).
// SPDX-License-Identifier: MIT
//
// Runs behind vs_custom like a custom shader, with the same bindings.

#include "../../../include/lunivect/shaders/render2d_custom.hlsli"

cbuffer LnvCustomUniforms : register(b1)
{
    float4 b_map;    // texture coordinates = physical position * xy + zw
    float4 b_lim;    // centres of the outermost texels of the result (min, max)
    float4 b_radii;  // top left, top right, bottom right, bottom left, in units of local_pos
    float4 b_mode;   // x > 0.5: coverage only, in alpha
};

float4 ps_backdrop(LnvCustomVSOut_ i) : SV_Target
{
    float2 hs = i.rect_info.xy * 0.5;
    float cov;
    if (i.clip_aa.y > 0.5 && !any(b_radii > 0.0))
    {
        cov = lnv_custom_box_cov_(i.local_pos, hs, i.clip_aa.zw);
    }
    else
    {
        float2 g;
        float d = lnv_custom_sd_rrect_(i.local_pos, hs, b_radii, g);
        cov = saturate(0.5 - d / lnv_custom_local_px_width_(g, ddx(i.local_pos), ddy(i.local_pos)));
    }
    int clip_idx = (int)(i.clip_aa.x + 0.5);
    if (clip_idx > 0)
    {
        cov *= lnv_custom_eval_clip_(i.phys_pos, clip_idx);
    }
    // The centre of the pixel exactly: see uv0_of in render2d_filter.hlsl.
    float2 uv = clamp((floor(i.phys_pos) + 0.5) * b_map.xy + b_map.zw, b_lim.xy, b_lim.zw);
    float4 col = lnv_tex0.SampleLevel(lnv_sampler, uv, 0.0);
    col.a = min(col.a, 1.0);   // LNV_CANVAS_BLEND_ADD goes past 1 in a float target
    if (b_mode.x > 0.5) col = float4(0.0, 0.0, 0.0, 1.0);
    return col * (cov * i.rect_info.w);
}
