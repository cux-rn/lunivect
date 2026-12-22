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

float lnv_custom_sd_rrect_(float2 p, float2 hs, float4 radii, out float2 g)
{
    // Test each corner box against its own radius rather than quadrant sign (KI-307).
    if (p.x < -hs.x + radii.x && p.y < -hs.y + radii.x)
    {
        float2 q = float2(-hs.x + radii.x - p.x, -hs.y + radii.x - p.y);
        float len = length(q);
        g = (len > 1e-6) ? float2(-q.x / len, -q.y / len) : float2(-0.70710678, -0.70710678);
        return len - radii.x;
    }
    if (p.x > hs.x - radii.y && p.y < -hs.y + radii.y)
    {
        float2 q = float2(p.x - (hs.x - radii.y), -hs.y + radii.y - p.y);
        float len = length(q);
        g = (len > 1e-6) ? float2(q.x / len, -q.y / len) : float2(0.70710678, -0.70710678);
        return len - radii.y;
    }
    if (p.x > hs.x - radii.z && p.y > hs.y - radii.z)
    {
        float2 q = float2(p.x - (hs.x - radii.z), p.y - (hs.y - radii.z));
        float len = length(q);
        g = (len > 1e-6) ? float2(q.x / len, q.y / len) : float2(0.70710678, 0.70710678);
        return len - radii.z;
    }
    if (p.x < -hs.x + radii.w && p.y > hs.y - radii.w)
    {
        float2 q = float2(-hs.x + radii.w - p.x, p.y - (hs.y - radii.w));
        float len = length(q);
        g = (len > 1e-6) ? float2(-q.x / len, q.y / len) : float2(-0.70710678, 0.70710678);
        return len - radii.w;
    }
    float dx = abs(p.x) - hs.x;
    float dy = abs(p.y) - hs.y;
    float sx = p.x < 0.0 ? -1.0 : 1.0;
    float sy = p.y < 0.0 ? -1.0 : 1.0;
    if (dx > dy)
    {
        g = float2(sx, 0.0);
        return dx;
    }
    g = float2(0.0, sy);
    return dy;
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
        float d = lnv_custom_sd_rrect_(i.local_pos, hs, float4(0.0, 0.0, 0.0, 0.0), g);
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
