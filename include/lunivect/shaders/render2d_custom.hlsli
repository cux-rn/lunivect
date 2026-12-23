// Lunivect Render2D custom fragment shader template (T2-R2D-02, RFC-0007 §7, 02-renderer2d §9).
// SPDX-License-Identifier: MIT
// @stability stable
//
// Usage:
//   Write a user HLSL file implementing:
//     float4 lnv_custom(LnvCustomInput i) { ... }
//   returning sRGB-encoded, premultiplied RGBA color.
//
//   Optional user uniform block (up to 256 bytes, must satisfy D3D/Vulkan layout parity):
//     cbuffer LnvCustomUniforms : register(b1) { ... };
//
//   Pre-declared resources available inside lnv_custom():
//     Texture2D lnv_tex0 : register(t0);         // texture0 from lnv_canvas_draw_custom
//     Texture2D lnv_tex1 : register(t1);         // texture1 from lnv_canvas_draw_custom
//     SamplerState lnv_sampler : register(s0);   // linear clamp-to-edge sampler
//
//   Compile via tools/shaderc/shaderc.py with "mode": "render2d_custom" (or --render2d-custom).

#ifndef LUNIVECT_RENDER2D_CUSTOM_HLSLI
#define LUNIVECT_RENDER2D_CUSTOM_HLSLI

// Group 0: per-pass frame uniforms and analytical/R8 clip table (shared with Render2D).
cbuffer FrameParams : register(b0)
{
    float4 lnv_viewport_inv_; // clip position = physical pixels * xy + zw
    float4 lnv_target_info_;  // (content_scale, is_linear_target, ramp_height_inv, 0)
};

cbuffer ClipTable : register(b2)
{
    // 204 entries * 5 float4s = 16,320 B (index 0 unused; valid clip_index in 1..203; <= 16 KiB GLES 3.0 min, RFC-0022).
    float4 lnv_clip_data_[1020];
};

// Group 1: two user textures (t0, t1), internal R8 clip mask (t2), linear sampler (s0), nearest mask sampler (s1).
Texture2D lnv_tex0 : register(t0);
Texture2D lnv_tex1 : register(t1);
Texture2D lnv_mask_tex_ : register(t2);
SamplerState lnv_sampler : register(s0);
SamplerState lnv_mask_sampler_ : register(s1);

struct LnvCustomInput
{
    float2 uv;   // local UV in [0, 1] x [0, 1]
    float2 size; // rectangle size in DIP (width, height)
    float time;  // elapsed seconds (from LnvRender2DTarget::time_ns * 1e-9)
};

struct LnvCustomVSOut_
{
    float4 pos       : SV_Position;
    float2 local_pos : TEXCOORD0;
    float2 phys_pos  : TEXCOORD1;
    float2 uv        : TEXCOORD2;
    nointerpolation float4 rect_info : TEXCOORD3; // (width_dip, height_dip, time_sec, opacity)
    nointerpolation float4 clip_aa   : TEXCOORD4; // (clip_index, axis_aligned, abs(m00), abs(m11))
};

// User entry point implemented in the user HLSL file included after this template.
float4 lnv_custom(LnvCustomInput i);

float lnv_custom_srgb_to_lin_(float c)
{
    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
}

float4 lnv_custom_encode_target_(float4 premul_srgb)
{
    float4 res = premul_srgb;
    if (lnv_target_info_.y > 0.5)
    {
        float a = premul_srgb.a;
        if (a <= 1e-6)
        {
            res = float4(0.0, 0.0, 0.0, 0.0);
        }
        else
        {
            float3 srgb = saturate(premul_srgb.rgb / a);
            float3 lin = float3(lnv_custom_srgb_to_lin_(srgb.r),
                                lnv_custom_srgb_to_lin_(srgb.g),
                                lnv_custom_srgb_to_lin_(srgb.b));
            res = float4(lin * a, a);
        }
    }
    return res;
}

float lnv_custom_local_px_width_(float2 g, float2 Jx, float2 Jy)
{
    float dx = dot(g, Jx);
    float dy = dot(g, Jy);
    return max(sqrt(dx * dx + dy * dy), 1e-6);
}

float lnv_custom_box_cov_(float2 p, float2 hs, float2 scale_xy)
{
    float dx = (abs(p.x) - hs.x) * scale_xy.x;
    float dy = (abs(p.y) - hs.y) * scale_xy.y;
    return saturate(0.5 - dx) * saturate(0.5 - dy);
}

float lnv_custom_sd_box_(float2 p, float2 hs, out float2 g)
{
    float2 q = abs(p) - hs;
    float2 sp = float2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
    if (q.x > 0.0 && q.y > 0.0)
    {
        float len = length(q);
        g = (len > 1e-6) ? (q / len) * sp : sp * 0.70710678;
        return len;
    }
    g = (q.x > q.y) ? float2(sp.x, 0.0) : float2(0.0, sp.y);
    return max(q.x, q.y);
}

// radii = (top_left, top_right, bottom_right, bottom_left), y-down.

// The corner of the quadrant that `p` is in decides: right as long as no corner reaches across a centre line.
float lnv_custom_sd_rrect_near_(float2 p, float2 hs, float4 radii, out float2 g)
{
    float2 sp = float2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
    float r = (p.y < 0.0) ? ((p.x < 0.0) ? radii.x : radii.y) : ((p.x < 0.0) ? radii.w : radii.z);
    float2 q = abs(p) - hs + r;
    float2 c = max(q, 0.0);
    float n = length(c);
    g = (n > 1e-6) ? (c * sp / n) : ((q.x > q.y) ? float2(sp.x, 0.0) : float2(0.0, sp.y));
    return n + min(max(q.x, q.y), 0.0) - r;
}

// The shape is what all four corners leave: one may reach across the centre lines, and over the one opposite (KI-307).
float lnv_custom_sd_rrect_all_(float2 p, float2 hs, float4 radii, out float2 g)
{
    float4 qx = float4(-p.x, p.x, p.x, -p.x) - hs.x + radii;
    float4 qy = float4(-p.y, -p.y, p.y, p.y) - hs.y + radii;
    float4 ox = max(qx, 0.0);
    float4 oy = max(qy, 0.0);
    float4 d = sqrt(ox * ox + oy * oy) + min(max(qx, qy), 0.0) - radii;
    float4 a = (d.x >= d.y) ? float4(qx.x, qy.x, -1.0, -1.0) : float4(qx.y, qy.y, 1.0, -1.0);
    float4 b = (d.z >= d.w) ? float4(qx.z, qy.z, 1.0, 1.0) : float4(qx.w, qy.w, -1.0, 1.0);
    float2 m = max(d.xz, d.yw);
    a = (m.x >= m.y) ? a : b;
    float2 o = max(a.xy, 0.0);
    float len = length(o);
    g = (len > 1e-6) ? (o * a.zw / len) : ((a.x > a.y) ? float2(a.z, 0.0) : float2(0.0, a.w));
    return max(m.x, m.y);
}

float lnv_custom_sd_rrect_(float2 p, float2 hs, float4 radii, out float2 g)
{
    float r = max(max(radii.x, radii.y), max(radii.z, radii.w));
    float d;
    // About half the cost. The 1.0001 is for the ends of a pill, which rounding can leave above.
    [branch] if (r <= min(hs.x, hs.y) * 1.0001) { d = lnv_custom_sd_rrect_near_(p, hs, radii, g); }
    else { d = lnv_custom_sd_rrect_all_(p, hs, radii, g); }
    return d;
}

float lnv_custom_eval_clip_(float2 phys_pos, int clip_index)
{
    int base = clip_index * 5;
    float4 inv_m = lnv_clip_data_[base + 0];
    float4 inv_ts = lnv_clip_data_[base + 1];
    float4 radii = lnv_clip_data_[base + 2];
    float4 meta = lnv_clip_data_[base + 3];
    float4 mrect = lnv_clip_data_[base + 4];
    int flags = (int)(meta.w + 0.5);
    float cov = 1.0;

    if ((flags & 1) != 0)
    {
        float2 cp = float2(inv_m.x * phys_pos.x + inv_m.z * phys_pos.y + inv_ts.x,
                           inv_m.y * phys_pos.x + inv_m.w * phys_pos.y + inv_ts.y);
        float2 hs = inv_ts.zw;
        if (meta.z > 0.5)
        {
            cov *= lnv_custom_box_cov_(cp, hs, meta.xy);
        }
        else
        {
            float2 g;
            float d = lnv_custom_sd_rrect_(cp, hs, radii, g);
            float fw = lnv_custom_local_px_width_(g, inv_m.xy, inv_m.zw);
            cov *= saturate(0.5 - d / fw);
        }
    }
    if ((flags & 2) != 0)
    {
        float2 muv = (phys_pos - mrect.xy) * mrect.zw;
        cov *= lnv_mask_tex_.SampleLevel(lnv_mask_sampler_, muv, 0.0).r;
    }
    return cov;
}

#endif // LUNIVECT_RENDER2D_CUSTOM_HLSLI

#if defined(LNV_RENDER2D_CUSTOM_EMIT_MAIN_) && !defined(LUNIVECT_RENDER2D_CUSTOM_MAIN_EMITTED_)
#define LUNIVECT_RENDER2D_CUSTOM_MAIN_EMITTED_

float4 ps_custom(LnvCustomVSOut_ i) : SV_Target
{
    float2 Jx = ddx(i.local_pos);
    float2 Jy = ddy(i.local_pos);
    float2 hs = i.rect_info.xy * 0.5;
    float cov = 1.0;
    if (i.clip_aa.y > 0.5)
    {
        cov = lnv_custom_box_cov_(i.local_pos, hs, i.clip_aa.zw);
    }
    else
    {
        float2 g;
        float d = lnv_custom_sd_box_(i.local_pos, hs, g);
        float fw = lnv_custom_local_px_width_(g, Jx, Jy);
        cov = saturate(0.5 - d / fw);
    }
    int clip_idx = (int)(i.clip_aa.x + 0.5);
    if (clip_idx > 0)
    {
        cov *= lnv_custom_eval_clip_(i.phys_pos, clip_idx);
    }
    LnvCustomInput inp;
    inp.uv = saturate(i.uv);
    inp.size = i.rect_info.xy;
    inp.time = i.rect_info.z;
    float4 col = lnv_custom(inp);
    float4 out_premul = col * (cov * i.rect_info.w);
    if (out_premul.a <= 0.0 && out_premul.r <= 0.0 && out_premul.g <= 0.0 && out_premul.b <= 0.0)
    {
        discard;
    }
    return lnv_custom_encode_target_(out_premul);
}

#endif // LNV_RENDER2D_CUSTOM_EMIT_MAIN_
