// Lunivect Render2D uber-shader (SDF primitives, gradients, box shadows, images, 1-level SDF clip).
// SPDX-License-Identifier: MIT
//
// All 8 vertex attributes are per-instance FLOAT4 (LNV_GPU_MAX_VERTEX_ATTRIBUTES = 8); quad corners
// come from SV_VertexID (4-vertex triangle strip). Compiled to DXBC, SPIR-V and MSL by shaderc.py.

static const float LNV_PI = 3.14159265358979323846;
static const float LNV_INV_2PI = 0.15915494309189533577;
static const float LNV_SQRT2 = 1.41421356237309504880;
static const float LNV_INV_SQRT_2PI = 0.39894228040143267794;

// Kind codes (meta.x)
static const int KIND_RRECT      = 0;
static const int KIND_ELLIPSE    = 1;
static const int KIND_LINE       = 2;
static const int KIND_ARC        = 3;
static const int KIND_BOX_SHADOW = 4;
static const int KIND_IMAGE_RGBA = 5;
static const int KIND_IMAGE_A8   = 6;

// Bind group 0: per-pass frame uniforms and analytical SDF clip table (up to 203 clips per chunk).
cbuffer FrameParams : register(b0)
{
    float4 viewport_inv;   // clip position = physical pixels * xy + zw
    float4 target_info;    // (content_scale, is_linear_target, ramp_height_inv, 0)
};

cbuffer ClipTable : register(b1)
{
    // 204 entries * 5 float4s = 16,320 B (index 0 unused; valid clip_index in 1..203; <= 16 KiB GLES 3.0 min, RFC-0022).
    // [base+0]: inv_xform (m00, m10, m01, m11) mapping phys px -> clip local space
    // [base+1]: (inv_tx, inv_ty, hx, hy)
    // [base+2]: radii (tl, tr, br, bl)
    // [base+3]: (aa_px_x, aa_px_y, axis_aligned_sharp, clip_flags: bit0=SDF, bit1=R8 mask)
    // [base+4]: mask_rect (origin_x, origin_y, inv_tex_w, inv_tex_h) in current pass phys px
    float4 clip_data[1020];
};

// Bind group 1: gradient ramp, 4 atlas texture arrays (2 A8 + 2 RGBA8), 1 extra texture, 1 R8 clip mask, 2 samplers.
Texture2D ramp_tex : register(t0);
Texture2DArray atlas_a8_0 : register(t1);
Texture2DArray atlas_a8_1 : register(t2);
Texture2DArray atlas_rgba_0 : register(t3);
Texture2DArray atlas_rgba_1 : register(t4);
Texture2D extra_tex : register(t5);
Texture2D mask_tex : register(t6);

SamplerState smp_linear : register(s0);
SamplerState smp_nearest : register(s1);

struct VSIn
{
    float4 quad         : TEXCOORD0; // (quad_cx, quad_cy, quad_hx, quad_hy) in local space
    float4 xform_m      : TEXCOORD1; // (m00, m10, m01, m11) local -> physical pixels
    float4 xform_t_size : TEXCOORD2; // (tx, ty) phys px, (hx, hy) shape core half-size in local space
    float4 params       : TEXCOORD3; // radii (tl,tr,br,bl) | arc (cos_ap,sin_ap,cap,full) | line (caps, cut at the start) | uv (u0,v0,u1,v1)
    float4 extra        : TEXCOORD4; // (stroke_w, align_off | shadow_sigma | tex_layer, off_x | 0, off_y | 0); line: (cut at the end, 0)
    float4 paint0       : TEXCOORD5; // solid rgba premul | linear (p0.xy, d.xy) | radial (c.xy, inv_r, 0) | conic (c.xy, ang, 0) | image tint premul
    float4 paint1       : TEXCOORD6; // (ramp_v | first colour, opacity, is_axis_aligned_phys, shadow_spread)
    float4 meta         : TEXCOORD7; // (kind, paint_mode_spread, tex_source | second colour, clip_index)
};

struct VSOut
{
    float4 pos          : SV_Position;
    float2 local_pos    : TEXCOORD0;
    float2 phys_pos     : TEXCOORD1;
    nointerpolation float4 xform_m      : TEXCOORD2;
    nointerpolation float4 shape_size   : TEXCOORD3; // (hx, hy, stroke_w, align_or_sigma)
    nointerpolation float4 params       : TEXCOORD4;
    nointerpolation float4 extra_zw     : TEXCOORD5; // (extra.z, extra.w, paint1.z, paint1.w)
    nointerpolation float4 paint0       : TEXCOORD6;
    nointerpolation float4 paint1_meta  : TEXCOORD7; // (ramp_v, opacity, kind_packed, clip_index)
    float2 uv           : TEXCOORD8;
    nointerpolation float4 meta_tex     : TEXCOORD9; // (kind, paint_mode_spread, tex_source, tex_layer)
};

VSOut vs_main(VSIn i, uint vid : SV_VertexID)
{
    VSOut o;
    float cx = (vid & 1u) != 0u ? 1.0 : -1.0;
    float cy = (vid & 2u) != 0u ? 1.0 : -1.0;
    float2 local_pos = i.quad.xy + float2(cx * i.quad.z, cy * i.quad.w);
    float2 phys_pos = i.xform_t_size.xy
                    + i.xform_m.xy * local_pos.x
                    + i.xform_m.zw * local_pos.y;

    float2 ndc = float2(phys_pos.x * viewport_inv.x + viewport_inv.z,
                        phys_pos.y * viewport_inv.y + viewport_inv.w);
    o.pos = float4(ndc, 0.0, 1.0);
    o.local_pos = local_pos;
    o.phys_pos = phys_pos;
    o.xform_m = i.xform_m;
    o.shape_size = float4(i.xform_t_size.zw, i.extra.xy);
    o.params = i.params;
    o.extra_zw = float4(i.extra.zw, i.paint1.zw);
    o.paint0 = i.paint0;
    o.paint1_meta = float4(i.paint1.xy, i.meta.x, i.meta.w);
    o.meta_tex = float4(i.meta.xyz, i.extra.y);

    float2 hs = max(i.xform_t_size.zw, float2(1e-5, 1e-5));
    float2 t_uv = (local_pos / hs) * 0.5 + 0.5;
    o.uv = lerp(i.params.xy, i.params.zw, t_uv);
    return o;
}

// --- Helpers ------------------------------------------------------------------------------------

float srgb_to_linear_ch(float c)
{
    return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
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

// Compute pixel footprint along local unit normal `g` given linear screen derivatives Jx, Jy.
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

float box_fill_cov(float2 p, float2 hs, float axis_aligned, float2 scale_xy, float2 Jx, float2 Jy)
{
    if (axis_aligned > 0.5) return box_aa_cov(p, hs, scale_xy);
    float2 g;
    float d = sd_box_with_grad(p, hs, g);
    return saturate(0.5 - d / local_px_width(g, Jx, Jy));
}

float rrect_fill_cov(float2 p, float2 hs, float4 radii, float axis_aligned, float2 scale_xy, float2 Jx, float2 Jy)
{
    float max_r = max(max(radii.x, radii.y), max(radii.z, radii.w));
    if (max_r <= 1e-5 && axis_aligned > 0.5)
    {
        return box_aa_cov(p, hs, scale_xy);
    }
    float2 g;
    float d = sd_rrect_with_grad(p, hs, radii, g);
    float fw = local_px_width(g, Jx, Jy);
    return saturate(0.5 - d / fw);
}

// Fast erf approximation (Abramowitz & Stegun 7.1.27, max error < 5e-4).
float erf_approx(float x)
{
    float s = (x < 0.0) ? -1.0 : 1.0;
    float a = abs(x);
    float t = 1.0 + (0.278393 + (0.230389 + (0.000972 + 0.078108 * a) * a) * a) * a;
    float t2 = t * t;
    return s - s / (t2 * t2);
}

// Horizontal Gaussian integral of a 1D interval [x_lo, x_hi] evaluated at x with std dev sigma.
float gaussian_interval_1d(float x, float x_lo, float x_hi, float inv_sqrt2_sigma)
{
    return 0.5 * (erf_approx((x - x_lo) * inv_sqrt2_sigma) - erf_approx((x - x_hi) * inv_sqrt2_sigma));
}

// Ends of the horizontal slice of a rounded rectangle at `y` (in [-hs.y, hs.y]). `tall`: a radius is over hs.y, so
// that corners of the other half can reach over the centre line (KI-366).
void rrect_slice_x(float y, float2 hs, float4 radii, bool tall, out float x_lo, out float x_hi)
{
    float2 r = (y < 0.0) ? radii.xy : radii.wz;
    float2 dy = max(abs(y) - hs.y + r, 0.0);
    float2 dx = r - sqrt(max(r * r - dy * dy, 0.0));
    [branch] if (tall)
    {
        r = (y < 0.0) ? radii.wz : radii.xy;
        dy = max(r - hs.y - abs(y), 0.0);
        dx = max(dx, r - sqrt(max(r * r - dy * dy, 0.0)));
    }
    x_lo = dx.x - hs.x;
    x_hi = hs.x - dx.y;
}

float rrect_shadow_blur(float2 p, float2 hs, float4 radii, float sigma)
{
    if (hs.x <= 1e-5 || hs.y <= 1e-5)
    {
        return 0.0;
    }
    float inv_sqrt2_sigma = 1.0 / (LNV_SQRT2 * sigma);
    float max_r = max(max(radii.x, radii.y), max(radii.z, radii.w));
    if (max_r <= 1e-5)
    {
        return gaussian_interval_1d(p.x, -hs.x, hs.x, inv_sqrt2_sigma)
             * gaussian_interval_1d(p.y, -hs.y, hs.y, inv_sqrt2_sigma);
    }
    float y_lo = max(-hs.y, p.y - 3.0 * sigma);
    float y_hi = min( hs.y, p.y + 3.0 * sigma);
    if (y_hi <= y_lo)
    {
        return 0.0;
    }
    const int STEPS = 8;
    float step = (y_hi - y_lo) / (float)STEPS;
    float inv_sigma = 1.0 / sigma;
    float sum = 0.0;
    [loop]
    for (int k = 0; k < STEPS; ++k)
    {
        float yi = y_lo + ((float)k + 0.5) * step;
        float x_lo, x_hi;
        rrect_slice_x(yi, hs, radii, max_r > hs.y, x_lo, x_hi);
        if (x_hi > x_lo)
        {
            float dy = (p.y - yi) * inv_sigma;
            float wy = exp(-0.5 * dy * dy) * LNV_INV_SQRT_2PI * inv_sigma;
            sum += gaussian_interval_1d(p.x, x_lo, x_hi, inv_sqrt2_sigma) * wy * step;
        }
    }
    return saturate(sum);
}

// Analytical 1-level SDF clip and/or R8 clip mask evaluation (clip_index in 1..203).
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
            // Physical pixel step in clip local space is columns of inv_m.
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

// r + 256 g + 65536 b, premultiplied with an alpha of 0..255.
float4 unpack_color(float rgb, int alpha)
{
    int c = (int)rgb;
    return float4(float3((float)(c & 255), (float)((c >> 8) & 255), (float)(c >> 16)) * (float)alpha / 65025.0, (float)alpha / 255.0);
}

// mode_spread: mode | spread << 2 | two colours << 4 | their alphas << 5 and << 13. `ends`: the two colours, or (ramp_v, unused).
float4 eval_paint(float2 p, float4 paint0, float2 ends, float opacity, int mode_spread)
{
    int mode = mode_spread & 3;
    float4 res = paint0;
    if (mode != 0)
    {
        int spread = (mode_spread >> 2) & 3;
        float t = 0.0;
        if (mode == 1)
        {
            // Linear gradient: paint0 = (p0.x, p0.y, dx, dy)
            t = dot(p - paint0.xy, paint0.zw);
        }
        else if (mode == 2)
        {
            // Radial gradient: paint0 = (cx, cy, inv_r, 0)
            t = length(p - paint0.xy) * paint0.z;
        }
        else
        {
            // Conic gradient: paint0 = (cx, cy, angle_rad, 0)
            float2 d = p - paint0.xy;
            float ang = (max(abs(d.x), abs(d.y)) < 1e-6) ? 0.0 : atan2(d.y, d.x);
            t = frac((ang - paint0.z) * LNV_INV_2PI);
        }
        if (mode != 3)
        {
            if (spread == 0)
            {
                t = saturate(t);
            }
            else if (spread == 1)
            {
                t = frac(t);
            }
            else
            {
                float f = frac(t * 0.5) * 2.0;
                t = (f > 1.0) ? (2.0 - f) : f;
            }
        }
        if ((mode_spread & 16) != 0)
        {
            res = lerp(unpack_color(ends.x, (mode_spread >> 5) & 255), unpack_color(ends.y, mode_spread >> 13), t);
        }
        else
        {
            res = ramp_tex.SampleLevel(smp_linear, float2((t * 255.0 + 0.5) / 256.0, ends.x), 0.0);
        }
        res *= opacity;
    }
    return res;
}

float4 sample_image_tex(int tex_src, float2 uv, float layer)
{
    float4 res = float4(1.0, 1.0, 1.0, 1.0);
    if (tex_src == 1)       res = atlas_a8_0.SampleLevel(smp_linear, float3(uv, layer), 0.0);
    else if (tex_src == 2)  res = atlas_a8_1.SampleLevel(smp_linear, float3(uv, layer), 0.0);
    else if (tex_src == 3)  res = atlas_rgba_0.SampleLevel(smp_linear, float3(uv, layer), 0.0);
    else if (tex_src == 4)  res = atlas_rgba_1.SampleLevel(smp_linear, float3(uv, layer), 0.0);
    else if (tex_src == 5)  res = extra_tex.SampleLevel(smp_linear, uv, 0.0);
    else if (tex_src == 6)  res = extra_tex.SampleLevel(smp_nearest, uv, 0.0);
    else if (tex_src == 7)  res = atlas_a8_0.SampleLevel(smp_nearest, float3(uv, layer), 0.0);
    else if (tex_src == 8)  res = atlas_a8_1.SampleLevel(smp_nearest, float3(uv, layer), 0.0);
    else if (tex_src == 9)  res = atlas_rgba_0.SampleLevel(smp_nearest, float3(uv, layer), 0.0);
    else if (tex_src == 10) res = atlas_rgba_1.SampleLevel(smp_nearest, float3(uv, layer), 0.0);
    return res;
}

// --- Fragment main ------------------------------------------------------------------------------

float4 ps_main(VSOut i) : SV_Target
{
    // Evaluate linear screen derivatives outside varying branches.
    float2 Jx = ddx(i.local_pos);
    float2 Jy = ddy(i.local_pos);

    int kind = (int)(i.meta_tex.x + 0.5);
    int mode_spread = (int)(i.meta_tex.y + 0.5);
    int tex_src = (int)(i.meta_tex.z + 0.5);
    int clip_idx = (int)(i.paint1_meta.w + 0.5);

    float2 p = i.local_pos;
    float2 hs = i.shape_size.xy;
    float stroke_w = i.shape_size.z;
    float align_or_sigma = i.shape_size.w;
    float axis_aligned = i.extra_zw.z;
    float2 scale_xy = float2(abs(i.xform_m.x), abs(i.xform_m.w));

    float cov = 0.0;
    float4 color = float4(0.0, 0.0, 0.0, 0.0);

    if (kind == KIND_RRECT)
    {
        float4 radii = i.params;
        if (stroke_w <= 0.0)
        {
            cov = rrect_fill_cov(p, hs, radii, axis_aligned, scale_xy, Jx, Jy);
        }
        else
        {
            // align_off: 0 (CENTER), +w/2 (INSIDE -> outer=0, inner=w), -w/2 (OUTSIDE -> outer=w, inner=0)
            float out_ext = max(stroke_w * 0.5 - align_or_sigma, 0.0);
            float in_ext  = max(stroke_w * 0.5 + align_or_sigma, 0.0);
            float2 hs_out = hs + float2(out_ext, out_ext);
            float2 hs_in  = hs - float2(in_ext, in_ext);
            float4 r_out = float4(
                radii.x > 1e-5 ? radii.x + out_ext : 0.0,
                radii.y > 1e-5 ? radii.y + out_ext : 0.0,
                radii.z > 1e-5 ? radii.z + out_ext : 0.0,
                radii.w > 1e-5 ? radii.w + out_ext : 0.0
            );
            float4 r_in = max(radii - float4(in_ext, in_ext, in_ext, in_ext), float4(0.0, 0.0, 0.0, 0.0));
            float cov_out = rrect_fill_cov(p, hs_out, r_out, axis_aligned, scale_xy, Jx, Jy);
            float cov_in = 0.0;
            if (hs_in.x > 0.0 && hs_in.y > 0.0)
            {
                cov_in = rrect_fill_cov(p, hs_in, r_in, axis_aligned, scale_xy, Jx, Jy);
            }
            cov = saturate(cov_out - cov_in);
        }
    }
    else if (kind == KIND_ELLIPSE)
    {
        float2 r = max(hs, float2(1e-5, 1e-5));
        float len = length(p);
        float d = len - r.x;
        float2 g = (len > 1e-6) ? (p / len) : float2(1.0, 0.0);
        float diff = r.x - r.y;
        // Keep circles off the iterative ellipse projection (KI-2221).
        [branch] if (abs(diff) > 1e-5 * r.x)
        {
            float2 inv_r = 1.0 / r;
            float2 q = abs(p);
            float2 ec = (diff * (r.x + r.y)) * float2(inv_r.x, -inv_r.y);
            float2 t = float2(0.70703125, 0.70703125);
            [loop]
            for (int k = 0; k < 4; ++k)
            {
                float2 ev = ec * (t * t * t);
                float2 rq = q - ev;
                t = normalize(max((ev + rq * (length(r * t - ev) * rsqrt(max(dot(rq, rq), 1e-12)))) * inv_r, 1e-12));
            }
            d = length(q - r * t) * (length(q * inv_r) < 1.0 ? -1.0 : 1.0);
            g = normalize(t * inv_r) * (p < 0.0 ? -1.0 : 1.0);
        }
        float fw = local_px_width(g, Jx, Jy);
        if (stroke_w <= 0.0)
        {
            cov = saturate(0.5 - d / fw);
        }
        else
        {
            float d_stroke = abs(d + align_or_sigma) - stroke_w * 0.5;
            cov = saturate(0.5 - d_stroke / fw);
        }
    }
    else if (kind == KIND_LINE)
    {
        // Segment along local X axis [-hl, +hl], half-width hw = hs.y.
        float hl = hs.x;
        float hw = hs.y;
        int caps = (int)(i.params.x + 0.5);
        int cap = ((p.x < 0.0) ? caps : (caps >> 2)) & 3;
        if (cap == 1) // ROUND
        {
            float qx = max(abs(p.x) - hl, 0.0);
            float2 q = float2(qx, p.y);
            float len = length(q);
            float d = len - hw;
            float2 g = (len > 1e-6) ? float2((p.x < 0.0 ? -1.0 : 1.0) * qx / len, p.y / len)
                                    : float2(0.0, 1.0);
            float fw = local_px_width(g, Jx, Jy);
            cov = saturate(0.5 - d / fw);
        }
        else
        {
            float ext = (cap == 0) ? 0.0 : ((cap == 2) ? hw : 1e6); // SQUARE extends by hw; 3 goes on to the cut
            float2 box_hs = float2(hl + ext, hw);
            if (axis_aligned > 0.5)
            {
                cov = box_aa_cov(p, box_hs, scale_xy);
            }
            else
            {
                float2 g;
                float d = sd_box_with_grad(p, box_hs, g);
                float fw = local_px_width(g, Jx, Jy);
                cov = saturate(0.5 - d / fw);
            }
        }
        if (caps >= 16)
        {
            // A piece of a path. Where it meets another one, each pixel belongs to one of the two: by its centre, exactly, and by
            // the same numbers in both.
            float2 c = floor(i.phys_pos) + 0.5;
            if (dot(i.params.yz, c) < i.params.w || dot(i.shape_size.zw, c) >= i.extra_zw.x) cov = 0.0;
        }
    }
    else if (kind == KIND_ARC)
    {
        // Symmetric about local +X axis: half-aperture cos/sin = params.xy, cap = params.z, full = params.w
        float radius = hs.x;
        float hw = hs.y;
        float2 sc = i.params.xy;
        int cap = (int)(i.params.z + 0.5);
        float is_full = i.params.w;

        float2 q = float2(p.x, abs(p.y));
        float rlen = length(q);
        float2 radial_g = (rlen > 1e-6) ? (q / rlen) : float2(1.0, 0.0);
        float2 g = float2(radial_g.x, (p.y < 0.0) ? -radial_g.y : radial_g.y);
        float d = abs(rlen - radius) - hw;

        if (is_full < 0.5)
        {
            float ap = atan2(sc.y, sc.x);
            float ang = (rlen < 1e-6) ? 0.0 : atan2(q.y, q.x);
            float2 ep = radius * sc;
            float2 n = sc;
            float2 t = float2(-sc.y, sc.x); // outward tangent past endpoint
            float2 v = q - ep;
            float along = dot(v, t);
            float across = dot(v, n);

            if (ang <= ap)
            {
                if (cap == 0 && dot(q, sc) > 0.0)
                {
                    if (along > d)
                    {
                        d = along;
                        g = float2(t.x, (p.y < 0.0) ? -t.y : t.y);
                    }
                }
            }
            else
            {
                if (cap == 1) // ROUND
                {
                    float vlen = length(v);
                    d = vlen - hw;
                    float2 vg = (vlen > 1e-6) ? (v / vlen) : t;
                    g = float2(vg.x, (p.y < 0.0) ? -vg.y : vg.y);
                }
                else if (cap == 0) // BUTT
                {
                    float2 cq = float2(max(along, 0.0), max(abs(across) - hw, 0.0));
                    float clen = length(cq);
                    d = clen;
                    float2 cg = (clen > 1e-6)
                        ? (t * (cq.x / clen) + n * ((across < 0.0 ? -1.0 : 1.0) * cq.y / clen))
                        : t;
                    g = float2(cg.x, (p.y < 0.0) ? -cg.y : cg.y);
                }
                else // SQUARE
                {
                    float2 bq = float2(along - hw, abs(across) - hw);
                    float2 bg;
                    if (bq.x > 0.0 && bq.y > 0.0)
                    {
                        float blen = length(bq);
                        d = blen;
                        bg = t * (bq.x / blen) + n * ((across < 0.0 ? -1.0 : 1.0) * bq.y / blen);
                    }
                    else if (bq.x > bq.y)
                    {
                        d = bq.x;
                        bg = t;
                    }
                    else
                    {
                        d = bq.y;
                        bg = n * (across < 0.0 ? -1.0 : 1.0);
                    }
                    g = float2(bg.x, (p.y < 0.0) ? -bg.y : bg.y);
                }
            }
        }
        float fw = local_px_width(g, Jx, Jy);
        cov = saturate(0.5 - d / fw);
    }
    else if (kind == KIND_BOX_SHADOW)
    {
        float sigma = align_or_sigma;
        float2 off = i.extra_zw.xy;
        float spread = i.extra_zw.w;
        float4 radii_orig = i.params;
        bool inset = mode_spread == 1;   // `spread` is then how much larger the opening is, and its square corners stay
        float square = inset ? 0.0 : max(spread, 0.0);

        float2 hs_sh = hs + float2(spread, spread);
        float4 radii_sh = float4(
            radii_orig.x > 1e-5 ? max(radii_orig.x + spread, 0.0) : square,
            radii_orig.y > 1e-5 ? max(radii_orig.y + spread, 0.0) : square,
            radii_orig.z > 1e-5 ? max(radii_orig.z + spread, 0.0) : square,
            radii_orig.w > 1e-5 ? max(radii_orig.w + spread, 0.0) : square
        );
        radii_sh = min(radii_sh, 2.0 * max(min(hs_sh.x, hs_sh.y), 0.0));   // a negative spread can leave more

        float sh_cov = 0.0;
        if (hs_sh.x > 0.0 && hs_sh.y > 0.0)
        {
            if (sigma <= 1e-4)
            {
                sh_cov = rrect_fill_cov(p - off, hs_sh, radii_sh, axis_aligned, scale_xy, Jx, Jy);
            }
            else
            {
                sh_cov = rrect_shadow_blur(p - off, hs_sh, radii_sh, sigma);
            }
        }
        // Outer shadow cutout: not drawn inside original rect (with radii_orig). An inset shadow is everything around
        // the opening, inside of it; the blur stops at 3 sigma, so that 0.3 % would be left in the middle.
        float inner_cov = rrect_fill_cov(p, hs, radii_orig, axis_aligned, scale_xy, Jx, Jy);
        cov = inset ? inner_cov * (1.0 - saturate(sh_cov * 1.004)) : saturate(sh_cov * (1.0 - inner_cov));
        color = i.paint0;
    }
    else if (kind == KIND_IMAGE_RGBA)
    {
        cov = box_fill_cov(p, hs, axis_aligned, scale_xy, Jx, Jy);
        float2 uv_lo = min(i.params.xy, i.params.zw);
        float2 uv_hi = max(i.params.xy, i.params.zw);
        float4 texel = sample_image_tex(tex_src, clamp(i.uv, uv_lo, uv_hi), i.meta_tex.w);
        // Colours added up in a layer of a float canvas can leave alpha over 1. It counts as 1, before the opacity:
        // the canvas below would show through late in a fade, or be subtracted (KI-309).
        if (mode_spread == 1) texel.a = min(texel.a, 1.0);
        // A picture in extended sRGB for a target that has only sRGB: clipped before it is blended.
        if (mode_spread == 2) texel.rgb = clamp(texel.rgb, float3(0.0, 0.0, 0.0), texel.aaa);
        color = texel * i.paint0;
    }
    else // KIND_IMAGE_A8
    {
        cov = box_fill_cov(p, hs, axis_aligned, scale_xy, Jx, Jy);
        float2 uv_lo = min(i.params.xy, i.params.zw);
        float2 uv_hi = max(i.params.xy, i.params.zw);
        float alpha = sample_image_tex(tex_src, clamp(i.uv, uv_lo, uv_hi), i.meta_tex.w).r;
        if (mode_spread == 1 && alpha > 0.0 && alpha < 1.0)
        {
            // Text gamma and contrast enhancement (ADR-0005 decision 13, RFC-0008 §8).
            // Empirically calibrated against Windows 11 DirectWrite grayscale (Segoe UI + Microsoft
            // YaHei UI, 12-20 DIP, 1x & 2x DPI, dark-on-light & light-on-dark) in T2-R2D-03 so
            // stem ink density matches DirectWrite within ~1% across both UNORM and _SRGB targets.
            float fg_a = max(i.paint0.a, 1e-5);
            float3 fg_srgb = saturate(i.paint0.rgb / fg_a);
            float lum = dot(fg_srgb, float3(0.2126, 0.7152, 0.0722));
            alpha = saturate(alpha + 0.08 * alpha * (1.0 - alpha));
            if (target_info.y > 0.5)
            {
                // Linear-blended target (_SRGB / RGBA16_FLOAT): compensate gamma-2.2 thinning/bloom.
                float g_lin = lerp(0.40, 1.52, lum);
                alpha = pow(alpha, g_lin);
            }
            else
            {
                // sRGB-blended UNORM target: balance dark/light stem weight to match DirectWrite.
                float g_srgb = lerp(1.11, 0.74, lum);
                alpha = pow(alpha, g_srgb);
            }
        }
        color = i.paint0 * alpha;
    }

    if (kind <= KIND_ARC) color = eval_paint(p, i.paint0, float2(i.paint1_meta.x, i.meta_tex.z), i.paint1_meta.y, mode_spread);
    if (clip_idx > 0)
    {
        cov *= eval_analytical_clip(i.phys_pos, clip_idx);
    }

    float4 out_premul = color * cov;
    if (out_premul.a <= 0.0 && out_premul.r <= 0.0 && out_premul.g <= 0.0 && out_premul.b <= 0.0)
    {
        discard;
    }
    if (kind == KIND_IMAGE_RGBA && mode_spread == 1)
    {
        // draw_texture whose source is already in linear target space: skip sRGB->linear decode.
        return out_premul;
    }
    return encode_target_color(out_premul);
}

// --- Path triangle shader (ear-clipped paths + 1-px AA fringe + R8 clip masks) ------------------

struct PathVSIn
{
    float4 pos    : TEXCOORD0; // (phys_x, phys_y, dip_x, dip_y)
    float4 paint0 : TEXCOORD1; // solid rgba premul | linear/radial/conic gradient params in DIP
    float4 paint1 : TEXCOORD2; // (0, opacity, aa_coverage, clip_index)
    float4 meta   : TEXCOORD3; // (paint_mode_spread, ramp_v | first colour, second colour, 0)
};

struct PathVSOut
{
    float4 pos       : SV_Position;
    float2 phys_pos  : TEXCOORD0;
    float2 dip_pos   : TEXCOORD1;
    nointerpolation float4 paint0 : TEXCOORD2;
    float4 paint1    : TEXCOORD3; // paint1.z (aa_coverage) linearly interpolated across AA fringe
    nointerpolation float4 meta   : TEXCOORD4;
};

PathVSOut vs_path(PathVSIn i)
{
    PathVSOut o;
    float2 ndc = float2(i.pos.x * viewport_inv.x + viewport_inv.z,
                        i.pos.y * viewport_inv.y + viewport_inv.w);
    o.pos = float4(ndc, 0.0, 1.0);
    o.phys_pos = i.pos.xy;
    o.dip_pos = i.pos.zw;
    o.paint0 = i.paint0;
    o.paint1 = i.paint1;
    o.meta = i.meta;
    return o;
}

float4 ps_path(PathVSOut i) : SV_Target
{
    int mode_spread = (int)(i.meta.x + 0.5);
    int clip_idx = (int)(i.paint1.w + 0.5);
    float4 color = eval_paint(i.dip_pos, i.paint0, i.meta.yz, i.paint1.y, mode_spread);
    float cov = saturate(i.paint1.z);
    if (clip_idx > 0)
    {
        cov *= eval_analytical_clip(i.phys_pos, clip_idx);
    }
    float4 out_premul = color * cov;
    if (out_premul.a <= 0.0 && out_premul.r <= 0.0 && out_premul.g <= 0.0 && out_premul.b <= 0.0)
    {
        discard;
    }
    return encode_target_color(out_premul);
}

// --- Custom fragment shader vertex stage (T2-R2D-02, RFC-0007 §7) -------------------------------

struct CustomVSIn
{
    float4 xform_m      : TEXCOORD0; // (m00, m10, m01, m11) local DIP -> physical px
    float4 xform_t_size : TEXCOORD1; // (tx, ty) center phys px, (hx, hy) rect half-size in DIP
    float4 quad_pad     : TEXCOORD2; // (quad_hx, quad_hy, opacity, clip_index)
    float4 extra        : TEXCOORD3; // (time_sec, is_axis_aligned_phys, 0, 0)
};

struct CustomVSOut
{
    float4 pos       : SV_Position;
    float2 local_pos : TEXCOORD0;
    float2 phys_pos  : TEXCOORD1;
    float2 uv        : TEXCOORD2;
    nointerpolation float4 rect_info : TEXCOORD3; // (width_dip, height_dip, time_sec, opacity)
    nointerpolation float4 clip_aa   : TEXCOORD4; // (clip_index, axis_aligned, abs(m00), abs(m11))
};

CustomVSOut vs_custom(CustomVSIn i, uint vid : SV_VertexID)
{
    CustomVSOut o;
    float cx = (vid & 1u) != 0u ? 1.0 : -1.0;
    float cy = (vid & 2u) != 0u ? 1.0 : -1.0;
    float2 local_pos = float2(cx * i.quad_pad.x, cy * i.quad_pad.y);
    float2 phys_pos = i.xform_t_size.xy
                    + i.xform_m.xy * local_pos.x
                    + i.xform_m.zw * local_pos.y;
    float2 ndc = float2(phys_pos.x * viewport_inv.x + viewport_inv.z,
                        phys_pos.y * viewport_inv.y + viewport_inv.w);
    float2 hs = max(i.xform_t_size.zw, float2(1e-5, 1e-5));
    o.pos = float4(ndc, 0.0, 1.0);
    o.local_pos = local_pos;
    o.phys_pos = phys_pos;
    o.uv = (local_pos / hs) * 0.5 + 0.5;
    o.rect_info = float4(i.xform_t_size.z * 2.0, i.xform_t_size.w * 2.0, i.extra.x, i.quad_pad.z);
    o.clip_aa = float4(i.quad_pad.w, i.extra.y, abs(i.xform_m.x), abs(i.xform_m.w));
    return o;
}
