// Lunivect Render2D YUV->RGB built-in video shader (RFC-0019 §2.5).
// SPDX-License-Identifier: MIT
//
// Supports 1-plane RGBA8 passthrough, 2-plane NV12 / P010, and 3-plane I420 / I420_10LE /
// I422 / I444 with BT.601 / BT.709 / BT.2020 NCL matrices, Limited / Full ranges, independent
// luma and chroma 0.5-texel crop clamping, analytical SDF + R8 path clips, opacity, and
// linear target sRGB encoding. HDR (PQ, HLG) is mapped to what the target can show, and the primaries of BT.2020 and
// P3 become those of sRGB (RFC-0055 section 9). Compiled to DXBC, SPIR-V and MSL by shaderc.py.

cbuffer FrameParams : register(b0)
{
    float4 viewport_inv;   // clip position = physical pixels * xy + zw
    float4 target_info;    // (content_scale, is_linear_target, ramp_height_inv, 0)
};

cbuffer ClipTable : register(b1)
{
    float4 clip_data[1020];
};

// Bind group 1: up to 3 planar textures + R8 clip mask + linear/nearest samplers.
Texture2D yuv_p0 : register(t0);
Texture2D yuv_p1 : register(t1);
Texture2D yuv_p2 : register(t2);
Texture2D mask_tex : register(t3);

SamplerState smp_linear : register(s0);
SamplerState smp_nearest : register(s1);

struct YuvVSIn
{
    float4 xform_m      : TEXCOORD0; // (m00, m10, m01, m11) local DIP -> physical pixels
    float4 xform_t_size : TEXCOORD1; // (tx, ty) phys px, (hx, hy) rect half-size in local DIP
    float4 uv_y         : TEXCOORD2; // (u0, v0, u1, v1) visible crop in luma plane UV
    float4 uv_y_clamp   : TEXCOORD3; // (min_u, min_v, max_u, max_v) 0.5-texel inset luma bounds
    float4 uv_c         : TEXCOORD4; // (cu0, cv0, cu1, cv1) visible crop in chroma plane UV
    float4 uv_c_clamp   : TEXCOORD5; // (min_cu, min_cv, max_cu, max_cv) 0.5-texel inset chroma bounds
    float4 tint         : TEXCOORD6; // premultiplied tint * opacity; HDR: (tint 0xRRGGBB, tint.a * opacity, brightest of the
                                     // target, its white), light in cd/m2
    float4 meta         : TEXCOORD7; // (quad_pad_x, quad_pad_y, packed_cfg, clip_index + 256 * brightest of the content)
};

struct YuvVSOut
{
    float4 pos          : SV_Position;
    float2 local_pos    : TEXCOORD0;
    float2 phys_pos     : TEXCOORD1;
    float2 uv_y         : TEXCOORD2;
    float2 uv_c         : TEXCOORD3;
    nointerpolation float4 shape_scale : TEXCOORD4; // (hx, hy, abs(m00), abs(m11))
    nointerpolation float4 uv_y_clamp  : TEXCOORD5;
    nointerpolation float4 uv_c_clamp  : TEXCOORD6;
    nointerpolation float4 tint        : TEXCOORD7;
    nointerpolation float4 meta_out    : TEXCOORD8; // (packed_cfg, clip_index, 0, 0)
    nointerpolation float3 light       : TEXCOORD9; // HDR: PQ of the brightest of the target / of the content, of the content,
                                                    // white in cd/m2
};

static const float PQ_M1 = 0.1593017578125;   // SMPTE ST 2084
static const float PQ_M2 = 78.84375;
static const float PQ_C1 = 0.8359375;
static const float PQ_C2 = 18.8515625;
static const float PQ_C3 = 18.6875;

float pq_encode(float nits)
{
    float y = pow(max(saturate(nits / 10000.0), 1e-12), PQ_M1);
    return pow((PQ_C1 + PQ_C2 * y) / (1.0 + PQ_C3 * y), PQ_M2);
}

float3 pq_decode(float3 e)
{
    float3 p = pow(max(saturate(e), 1e-12), 1.0 / PQ_M2);
    return 10000.0 * pow(max(p - PQ_C1, 0.0) / (PQ_C2 - PQ_C3 * p), 1.0 / PQ_M1);
}

YuvVSOut vs_yuv(YuvVSIn i, uint vid : SV_VertexID)
{
    YuvVSOut o;
    float cx = (vid & 1u) != 0u ? 1.0 : -1.0;
    float cy = (vid & 2u) != 0u ? 1.0 : -1.0;
    float2 hs = max(i.xform_t_size.zw, float2(1e-5, 1e-5));
    float2 qhs = hs + i.meta.xy;
    float2 local_pos = float2(cx * qhs.x, cy * qhs.y);
    float2 phys_pos = i.xform_t_size.xy
                    + i.xform_m.xy * local_pos.x
                    + i.xform_m.zw * local_pos.y;
    float2 ndc = float2(phys_pos.x * viewport_inv.x + viewport_inv.z,
                        phys_pos.y * viewport_inv.y + viewport_inv.w);
    float2 t_uv = (local_pos / hs) * 0.5 + 0.5;

    o.pos = float4(ndc, 0.0, 1.0);
    o.local_pos = local_pos;
    o.phys_pos = phys_pos;
    o.uv_y = lerp(i.uv_y.xy, i.uv_y.zw, t_uv);
    o.uv_c = lerp(i.uv_c.xy, i.uv_c.zw, t_uv);
    o.shape_scale = float4(i.xform_t_size.zw, abs(i.xform_m.x), abs(i.xform_m.w));
    o.uv_y_clamp = i.uv_y_clamp;
    o.uv_c_clamp = i.uv_c_clamp;
    o.tint = i.tint;
    o.meta_out = float4(i.meta.z, i.meta.w, 0.0, 0.0);
    o.light = float3(1.0, 1.0, 1.0);
    if ((((int)(i.meta.z + 0.5)) >> 9 & 3) != 0)
    {
        float peak = floor(i.meta.w / 256.0);
        float r = floor(i.tint.x / 65536.0);
        float g = floor((i.tint.x - r * 65536.0) / 256.0);
        float b = i.tint.x - r * 65536.0 - g * 256.0;
        o.meta_out.y = i.meta.w - peak * 256.0;
        o.tint = float4(float3(r, g, b) / 255.0 * i.tint.y, i.tint.y);
        o.light.y = pq_encode(peak);
        o.light.x = pq_encode(i.tint.z) / o.light.y;
        o.light.z = i.tint.w;
    }
    return o;
}

float srgb_to_linear_ch(float c)
{
    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
}

float3 srgb_to_linear_signed(float3 c)
{
    float3 a = abs(c);
    float3 l = float3(srgb_to_linear_ch(a.r), srgb_to_linear_ch(a.g), srgb_to_linear_ch(a.b));
    return float3(c.r < 0.0 ? -l.r : l.r, c.g < 0.0 ? -l.g : l.g, c.b < 0.0 ? -l.b : l.b);
}

float linear_to_srgb_ch(float c)
{
    float a = abs(c);
    float e = (a <= 0.0031308) ? (a * 12.92) : (1.055 * pow(a, 1.0 / 2.4) - 0.055);
    return c < 0.0 ? -e : e;
}

// Light in cd/m2 of a signal from 0 to 1.
float3 hlg_to_light(float3 e)
{
    float3 lo = e * e / 3.0;
    float3 hi = (exp((e - 0.55991073) / 0.17883277) + 0.28466892) / 12.0;
    float3 s = float3(e.r <= 0.5 ? lo.r : hi.r, e.g <= 0.5 ? lo.g : hi.g, e.b <= 0.5 ? lo.b : hi.b);
    float ys = dot(s, float3(0.2627, 0.6780, 0.0593));
    return 1000.0 * pow(max(ys, 1e-12), 0.2) * s;   // the system gamma of a display with 1000 cd/m2 is 1.2
}

// The tone curve of BT.2390 section 5.4.1 on the largest component; the others keep their ratio to it.
float3 map_light(float3 light, float peak_ratio, float peak_pq)
{
    float m = max(light.r, max(light.g, light.b));
    float e = min(pq_encode(m) / peak_pq, 1.0);
    float ks = max(1.5 * peak_ratio - 0.5, 0.0);
    float3 res = light;
    if (peak_ratio < 1.0 && e > ks)
    {
        float t = (e - ks) / (1.0 - ks);
        float t2 = t * t;
        float t3 = t2 * t;
        float e2 = (2.0 * t3 - 3.0 * t2 + 1.0) * ks + (t3 - 2.0 * t2 + t) * (1.0 - ks) + (3.0 * t2 - 2.0 * t3) * peak_ratio;
        res = light * (pq_decode(float3(e2 * peak_pq, 0.0, 0.0)).r / m);
    }
    return res;
}

// 1 = BT.2020, 2 = P3; anything else stays.
float3 to_srgb_primaries(float3 c, int primaries)
{
    float3 res = c;
    if (primaries == 1)
    {
        res = float3(dot(c, float3(1.66049100, -0.58764114, -0.07284986)),
                     dot(c, float3(-0.12455047, 1.13289990, -0.00834942)),
                     dot(c, float3(-0.01815076, -0.10057890, 1.11872966)));
    }
    else if (primaries == 2)
    {
        res = float3(dot(c, float3(1.22494018, -0.22494018, 0.00000000)),
                     dot(c, float3(-0.04205695, 1.04205695, 0.00000000)),
                     dot(c, float3(-0.01963755, -0.07863605, 1.09827360)));
    }
    return res;
}

// Linear sRGB as it is stored in the target. One that has only sRGB gets the colours outside of it with less chroma, until the
// smallest component is 0.
float3 fit_and_encode(float3 c, int extended)
{
    if (extended == 0)
    {
        float lum = max(dot(c, float3(0.2126, 0.7152, 0.0722)), 0.0);
        float lo = min(c.r, min(c.g, c.b));
        if (lo < 0.0) c = lum + (c - lum) * (lum / max(lum - lo, 1e-12));
        c = saturate(c);
    }
    return float3(linear_to_srgb_ch(c.r), linear_to_srgb_ch(c.g), linear_to_srgb_ch(c.b));
}

float4 encode_target_color(float4 premul_srgb)
{
    float4 res = premul_srgb;
    if (target_info.y > 0.5)
    {
        float a = premul_srgb.a;
        if (a <= 1e-6)
        {
            res = float4(0.0, 0.0, 0.0, 0.0);
        }
        else
        {
            float3 srgb = saturate(premul_srgb.rgb / a);
            float3 lin = float3(srgb_to_linear_ch(srgb.r),
                                srgb_to_linear_ch(srgb.g),
                                srgb_to_linear_ch(srgb.b));
            res = float4(lin * a, a);
        }
    }
    return res;
}

float local_px_width(float2 g, float2 Jx, float2 Jy)
{
    float dx = dot(g, Jx);
    float dy = dot(g, Jy);
    return max(sqrt(dx * dx + dy * dy), 1e-6);
}

float sd_box_with_grad(float2 p, float2 hs, out float2 g)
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

float sd_rrect_with_grad(float2 p, float2 hs, float4 radii, out float2 g)
{
    // radii = (top_left, top_right, bottom_right, bottom_left), y-down. The shape is what all four corners leave, not
    // that of the quadrant or of the first box that `p` is in: a corner may reach across the centre lines, and over the
    // one opposite (KI-307).
    float r = max(max(radii.x, radii.y), max(radii.z, radii.w));
    float dist;
    [branch] if (r <= min(hs.x, hs.y) * 1.0001)   // also the ends of a pill, which rounding can leave above
    {
        // No corner does: the one of the quadrant decides, at about half the cost.
        float2 sp = float2(p.x < 0.0 ? -1.0 : 1.0, p.y < 0.0 ? -1.0 : 1.0);
        r = (p.y < 0.0) ? ((p.x < 0.0) ? radii.x : radii.y) : ((p.x < 0.0) ? radii.w : radii.z);
        float2 q = abs(p) - hs + r;
        float2 c = max(q, 0.0);
        float n = length(c);
        g = (n > 1e-6) ? (c * sp / n) : ((q.x > q.y) ? float2(sp.x, 0.0) : float2(0.0, sp.y));
        dist = n + min(max(q.x, q.y), 0.0) - r;
    }
    else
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
        dist = max(m.x, m.y);
    }
    return dist;
}

float box_aa_cov(float2 p, float2 hs, float2 scale_xy)
{
    float dx = (abs(p.x) - hs.x) * scale_xy.x;
    float dy = (abs(p.y) - hs.y) * scale_xy.y;
    return saturate(0.5 - dx) * saturate(0.5 - dy);
}

float quad_fill_cov(float2 p, float2 hs, int axis_aligned, float2 scale_xy, float2 Jx, float2 Jy)
{
    if (axis_aligned != 0)
    {
        return box_aa_cov(p, hs, scale_xy);
    }
    float2 g;
    float d = sd_box_with_grad(p, hs, g);
    float fw = local_px_width(g, Jx, Jy);
    return saturate(0.5 - d / fw);
}

float eval_analytical_clip(float2 phys_pos, int clip_index)
{
    int base = clip_index * 5;
    float4 inv_m = clip_data[base + 0];
    float4 inv_ts = clip_data[base + 1];
    float4 radii = clip_data[base + 2];
    float4 meta = clip_data[base + 3];
    float4 mrect = clip_data[base + 4];
    int flags = (int)(meta.w + 0.5);
    float cov = 1.0;

    if ((flags & 1) != 0)
    {
        float2 cp = float2(inv_m.x * phys_pos.x + inv_m.z * phys_pos.y + inv_ts.x,
                           inv_m.y * phys_pos.x + inv_m.w * phys_pos.y + inv_ts.y);
        float2 hs = inv_ts.zw;
        if (meta.z > 0.5)
        {
            cov *= box_aa_cov(cp, hs, meta.xy);
        }
        else
        {
            float2 g;
            float d = sd_rrect_with_grad(cp, hs, radii, g);
            float2 Jx = inv_m.xy;
            float2 Jy = inv_m.zw;
            float fw = local_px_width(g, Jx, Jy);
            cov *= saturate(0.5 - d / fw);
        }
    }
    if ((flags & 2) != 0)
    {
        float2 muv = (phys_pos - mrect.xy) * mrect.zw;
        cov *= mask_tex.SampleLevel(smp_nearest, muv, 0.0).r;
    }
    return cov;
}

float4 sample_p0(float2 uv, int is_nearest)
{
    float4 res;
    if (is_nearest != 0) { res = yuv_p0.SampleLevel(smp_nearest, uv, 0.0); }
    else                 { res = yuv_p0.SampleLevel(smp_linear, uv, 0.0); }
    return res;
}

float4 sample_p1(float2 uv, int is_nearest)
{
    float4 res;
    if (is_nearest != 0) { res = yuv_p1.SampleLevel(smp_nearest, uv, 0.0); }
    else                 { res = yuv_p1.SampleLevel(smp_linear, uv, 0.0); }
    return res;
}

float4 sample_p2(float2 uv, int is_nearest)
{
    float4 res;
    if (is_nearest != 0) { res = yuv_p2.SampleLevel(smp_nearest, uv, 0.0); }
    else                 { res = yuv_p2.SampleLevel(smp_linear, uv, 0.0); }
    return res;
}

float4 ps_yuv(YuvVSOut i) : SV_Target
{
    float2 Jx = ddx(i.local_pos);
    float2 Jy = ddy(i.local_pos);

    int cfg            = (int)(i.meta_out.x + 0.5);
    int clip_idx       = (int)(i.meta_out.y + 0.5);
    int layout         = cfg & 7;
    int matrix_id      = (cfg >> 3) & 3;
    int is_full        = (cfg >> 5) & 1;
    int is_nearest     = (cfg >> 6) & 1;
    int axis_aligned   = (cfg >> 7) & 1;
    int already_linear = (cfg >> 8) & 1;
    int transfer       = (cfg >> 9) & 3;    // 0 = that of sRGB, 1 = PQ, 2 = HLG, 3 = extended sRGB (pictures)
    int primaries      = (cfg >> 11) & 3;   // 0 = those of sRGB, 1 = BT.2020, 2 = P3
    int extended       = (cfg >> 13) & 1;   // the target takes less than 0 and more than 1

    float cov = quad_fill_cov(i.local_pos, i.shape_scale.xy, axis_aligned, i.shape_scale.zw, Jx, Jy);
    float2 uy = clamp(i.uv_y, i.uv_y_clamp.xy, i.uv_y_clamp.zw);
    float2 uc = clamp(i.uv_c, i.uv_c_clamp.xy, i.uv_c_clamp.zw);

    float4 color;
    if (layout == 7)
    {
        // LNV_YUV_LAYOUT_RGBA8 passthrough
        color = sample_p0(uy, is_nearest);
        [branch] if (transfer == 3)
        {
            // A picture in extended sRGB, premultiplied, that is brighter than the target.
            float a = clamp(color.a, 0.0, 1.0);
            float3 light = srgb_to_linear_signed(color.rgb / max(a, 1e-6)) * i.light.z;
            color = float4(fit_and_encode(map_light(light, i.light.x, i.light.y) / i.light.z, extended) * a, a);
        }
        if (already_linear != 0) color.a = min(color.a, 1.0);   // as in render2d.hlsl (KI-309)
        color *= i.tint;
    }
    else
    {
        float y_raw = sample_p0(uy, is_nearest).r;
        float u_raw;
        float v_raw;
        if (layout == 1 || layout == 2)
        {
            // 2-plane NV12 / P010 interleaved UV
            float2 uv_s = sample_p1(uc, is_nearest).rg;
            u_raw = uv_s.x;
            v_raw = uv_s.y;
        }
        else
        {
            // 3-plane I420 / I420_10LE / I422 / I444
            u_raw = sample_p1(uc, is_nearest).r;
            v_raw = sample_p2(uc, is_nearest).r;
        }

        float Y;
        float Cb;
        float Cr;
        if (layout == 2 || layout == 4)
        {
            // 10-bit: P010 stores 10-bit sample in top 10 bits (v10 << 6); I420_10LE stores in low 10 bits (v10).
            float scale10 = (layout == 2) ? (65535.0 / 64.0) : 65535.0;
            float y10 = y_raw * scale10;
            float u10 = u_raw * scale10;
            float v10 = v_raw * scale10;
            if (is_full != 0)
            {
                Y  = y10 / 1023.0;
                Cb = (u10 - 512.0) / 1023.0;
                Cr = (v10 - 512.0) / 1023.0;
            }
            else
            {
                Y  = (y10 - 64.0) / 876.0;
                Cb = (u10 - 512.0) / 896.0;
                Cr = (v10 - 512.0) / 896.0;
            }
        }
        else
        {
            // 8-bit: NV12 / I420 / I422 / I444
            float y8 = y_raw * 255.0;
            float u8 = u_raw * 255.0;
            float v8 = v_raw * 255.0;
            if (is_full != 0)
            {
                Y  = y_raw;
                Cb = (u8 - 128.0) / 255.0;
                Cr = (v8 - 128.0) / 255.0;
            }
            else
            {
                Y  = (y8 - 16.0) / 219.0;
                Cb = (u8 - 128.0) / 224.0;
                Cr = (v8 - 128.0) / 224.0;
            }
        }

        float3 rgb;
        if (matrix_id == 1)
        {
            // ITU-R BT.601 (Kr = 0.299, Kb = 0.114)
            rgb = float3(Y + 1.402000 * Cr,
                         Y - 0.344136286 * Cb - 0.714136286 * Cr,
                         Y + 1.772000 * Cb);
        }
        else if (matrix_id == 3)
        {
            // ITU-R BT.2020 NCL (Kr = 0.2627, Kb = 0.0593)
            rgb = float3(Y + 1.474600 * Cr,
                         Y - 0.164553127 * Cb - 0.571353127 * Cr,
                         Y + 1.881400 * Cb);
        }
        else
        {
            // ITU-R BT.709 (Kr = 0.2126, Kb = 0.0722)
            rgb = float3(Y + 1.574800 * Cr,
                         Y - 0.187324273 * Cb - 0.468124273 * Cr,
                         Y + 1.855600 * Cb);
        }
        rgb = saturate(rgb);
        [branch] if (transfer + primaries != 0)
        {
            float3 lin;
            if (transfer == 0)
            {
                lin = srgb_to_linear_signed(rgb);
            }
            else
            {
                float3 light;
                if (transfer == 1) { light = pq_decode(rgb); }
                else               { light = hlg_to_light(rgb); }
                lin = map_light(light, i.light.x, i.light.y) / i.light.z;
            }
            rgb = fit_and_encode(to_srgb_primaries(lin, primaries), extended);
        }
        color = float4(rgb, 1.0) * i.tint;
    }

    if (clip_idx > 0)
    {
        cov *= eval_analytical_clip(i.phys_pos, clip_idx);
    }

    float4 out_premul = color * cov;
    if (out_premul.a <= 0.0 && out_premul.r <= 0.0 && out_premul.g <= 0.0 && out_premul.b <= 0.0)
    {
        discard;
    }
    if (layout == 7 && already_linear != 0)
    {
        return out_premul;
    }
    return encode_target_color(out_premul);
}
