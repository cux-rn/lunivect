// Lunivect Render2D layer filters (RFC-0029 §3.2, T6-FX-03).
// SPDX-License-Identifier: MIT
//
// Every pass covers its whole region with one triangle strip and reads one or two pooled textures.
// Textures are larger than the region they hold, or hold several, so sampling is limited to that region here and
// everything outside it reads as transparent (a "decal" border). The texels there must be finite, since
// bilinear samples at the edge read them with weight 0: passes into float targets clear them.

cbuffer FilterParams : register(b0)
{
    float4 f_size;     // (region width, region height) in output pixels; w = 1: colours may lie outside of 0..1 (RFC-0055 §6)
    float4 f_uv0;      // uv0 = output pixel * xy + zw
    float4 f_lim0;     // (region width, region height, 1 / texture width, 1 / texture height); region in uv
    float4 f_uv1;
    float4 f_lim1;
    float4 f_p[11];
};

// Regions of other passes may lie beside this one in tex0 and tex1: the corners of the regions, in uv (xy of tex0, zw of tex1). Every
// uv below is relative to them.
#define f_at f_p[6]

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
    return tex0.SampleLevel(smp_linear, clamp(uv, texel * 0.5, f_lim0.xy - texel * 0.5) + f_at.xy, 0.0) * (cov.x * cov.y);
}

// Continues the image past `edge` = (lo.x, lo.y, hi.x, hi.y) with tile = (mode, half_x, half_y, 0) (KI-306).
// mode: 1 = clamp, 2 = mirror, 3 = repeat.
float4 sample0_tile(float2 uv, float4 edge, float4 tile)
{
    float2 lo = edge.xy, hi = edge.zw, size = hi - lo, ht = tile.yz;
    float2 lo_c = lo + ht, hi_c = hi - ht;
    float2 t = (uv - lo) / size;
    if (tile.x > 2.5) t = frac(t);
    else if (tile.x > 1.5) t = 1.0 - abs(1.0 - 2.0 * frac(t * 0.5));
    float2 u = lo + t * size;
    float2 c = clamp(u, lo_c, hi_c);
    float4 res = tex0.SampleLevel(smp_linear, c + f_at.xy, 0.0);
    if (tile.x > 2.5)
    {
        float2 ov = (u - c) / (2.0 * ht);
        float2 af = abs(ov);
        if (af.x + af.y > 0.0)
        {
            float2 opp = lerp(lo_c, hi_c, step(ov, float2(0.0, 0.0)));
            float2 p2 = float2(af.x > 0.0 ? opp.x : c.x, af.y > 0.0 ? opp.y : c.y);
            res = lerp(res, tex0.SampleLevel(smp_linear, p2 + f_at.xy, 0.0), max(af.x, af.y));
        }
    }
    return res;
}

// Like sample0, but repeats border texels on sides flagged in clamp_lr_tb = (left, right, top, bottom) (KI-304).
float4 sample0_clamp(float2 uv, float4 clamp_lr_tb)
{
    float2 texel = f_lim0.zw;
    float2 lo = saturate(uv / texel + 0.5);
    float2 hi = saturate((f_lim0.xy - uv) / texel + 0.5);
    float2 cov = lerp(lo, float2(1.0, 1.0), clamp_lr_tb.xz) * lerp(hi, float2(1.0, 1.0), clamp_lr_tb.yw);
    float4 c = tex0.SampleLevel(smp_linear, clamp(uv, texel * 0.5, f_lim0.xy - texel * 0.5) + f_at.xy, 0.0) * (cov.x * cov.y);
    // What an ordinary target rounds to nothing is no edge in a wide one either: the far end of a blur, for one.
    if (f_size.w > 0.5) c.a = round(c.a * 255.0) / 255.0;
    return c;
}

float4 sample1(float2 uv)
{
    float2 texel = f_lim1.zw;
    float2 cov = saturate(uv / texel + 0.5) * saturate((f_lim1.xy - uv) / texel + 0.5);
    return tex1.SampleLevel(smp_linear, clamp(uv, texel * 0.5, f_lim1.xy - texel * 0.5) + f_at.zw, 0.0) * (cov.x * cov.y);
}

// px is the centre of a pixel. Interpolation is a little off on some GPUs, and with bilinear weights of 8 bits
// that lets 1/256 of the next texel in: visible beside dark pixels of an sRGB texture.
float2 uv0_of(float2 px) { return (floor(px) + 0.5) * f_uv0.xy + f_uv0.zw; }
float2 uv1_of(float2 px) { return (floor(px) + 0.5) * f_uv1.xy + f_uv1.zw; }

// Colour textures carry coverage in alpha, coverage textures (R8) in red.
float4 pick(float4 c, float alpha_only) { return alpha_only > 0.5 ? c.aaaa : c; }

// Copy, 2x / 4x box reduction, or enlargement. f_p[0] = (tap dx, tap dy, 4 taps?, alpha only)
// f_p[7] = edge (min uv, max uv), f_p[8] = (tile mode, half texel x, y, 0)
float4 ps_filter_sample(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float2 d = f_p[0].xy;
    float4 c;
    if (f_p[8].x < 0.5)
    {
        if (f_p[0].z > 0.5)
        {
            c = (sample0(uv + float2(-d.x, -d.y)) + sample0(uv + float2(d.x, -d.y)) +
                 sample0(uv + float2(-d.x, d.y)) + sample0(uv + float2(d.x, d.y))) * 0.25;
        }
        else
        {
            c = sample0(uv);
        }
    }
    else
    {
        uint count = f_p[0].z > 0.5 ? 4u : 1u;
        c = float4(0.0, 0.0, 0.0, 0.0);
        [loop]
        for (uint k = 0u; k < count; ++k)
        {
            float2 p = uv + (count > 1u ? float2((k & 1u) != 0u ? d.x : -d.x, (k & 2u) != 0u ? d.y : -d.y) : float2(0.0, 0.0));
            c += sample0_tile(p, f_p[7], f_p[8]);
        }
        c /= float(count);
    }
    return pick(c, f_p[0].w);
}

// One direction of a Gaussian. f_p[0] = (step x, step y, pairs, alpha only), f_p[1].x = centre weight,
// f_p[2..5] = (offset, weight) of up to 8 bilinear tap pairs, two per row.
// f_p[7] = edge (min uv, max uv), f_p[8] = (tile mode, half texel x, y, 0)
float4 ps_filter_blur(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    uint pairs = uint(f_p[0].z + 0.5);
    float4 c;
    if (f_p[8].x < 0.5)
    {
        c = sample0(uv) * f_p[1].x;
        [loop]
        for (uint k = 0u; k < pairs; ++k)
        {
            float4 row = f_p[2u + (k >> 1u)];
            float2 ow = (k & 1u) == 0u ? row.xy : row.zw;
            float2 d = f_p[0].xy * ow.x;
            c += (sample0(uv + d) + sample0(uv - d)) * ow.y;
        }
    }
    else
    {
        uint total = 1u + pairs * 2u;
        c = float4(0.0, 0.0, 0.0, 0.0);
        [loop]
        for (uint idx = 0u; idx < total; ++idx)
        {
            float2 o = float2(0.0, 0.0);
            float w = f_p[1].x;
            if (idx > 0u)
            {
                uint k = (idx - 1u) >> 1u;
                float4 row = f_p[2u + (k >> 1u)];
                float2 ow = (k & 1u) == 0u ? row.xy : row.zw;
                o = f_p[0].xy * ow.x * ((idx & 1u) != 0u ? 1.0 : -1.0);
                w = ow.y;
            }
            c += sample0_tile(uv + o, f_p[7], f_p[8]) * w;
        }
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
    float cov = min(f_p[1].y > 0.5 ? cov4.a : cov4.r, 1.0);   // alpha may be more, see filter_decode
    float4 src = float4(0.0, 0.0, 0.0, 0.0);
    float4 res;
    if (f_p[1].x < 0.5 || f_p[1].x > 1.5) src = sample0(uv0_of(i.px));
    if (f_p[1].x > 1.5)
    {
        float4 s = f_p[0] * (1.0 - cov);
        res = float4(src.rgb * (1.0 - s.a) + s.rgb * min(src.a, 1.0), src.a);
    }
    else
    {
        float4 s = f_p[0] * cov;
        res = src + s * max(1.0 - src.a, 0.0);
    }
    return res;
}

float filter_to_srgb(float c) { return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(max(c, 0.0), 1.0 / 2.4) - 0.055; }
float filter_to_linear(float c) { return c <= 0.04045 ? c / 12.92 : pow(max((c + 0.055) / 1.055, 0.0), 2.4); }

// Unpremultiplied, sRGB-encoded components of a stored colour, and back.
float4 filter_decode(float4 c, bool linear_target)
{
    c.a = min(c.a, 1.0);   // more after LNV_CANVAS_BLEND_ADD in a float target
    float3 rgb = c.a > 1e-5 ? c.rgb / c.a : float3(0.0, 0.0, 0.0);
    if (f_size.w < 0.5) rgb = saturate(rgb);
    if (linear_target) rgb = float3(filter_to_srgb(rgb.r), filter_to_srgb(rgb.g), filter_to_srgb(rgb.b));
    return float4(rgb, c.a);
}

// `v` is made of the colour `from`. What was in 0..1 stays in it, so that an ordinary colour becomes the same as in an ordinary target;
// one that was not may stay as far outside as it was.
float4 filter_encode(float4 v, float3 from, bool linear_target)
{
    v.rgb = clamp(v.rgb, min(from.r, min(from.g, min(from.b, 0.0))), max(from.r, max(from.g, max(from.b, 1.0))));
    v.a = saturate(v.a);
    if (linear_target) v.rgb = float3(filter_to_linear(v.r), filter_to_linear(v.g), filter_to_linear(v.b));
    return float4(v.rgb * v.a, v.a);
}

// f_p[0..3] = matrix rows (r, g, b, a), f_p[4] = offsets, f_p[5].x = the target stores linear values
float4 ps_filter_matrix(FilterVSOut i) : SV_Target0
{
    bool lin = f_p[5].x > 0.5;
    float4 v = filter_decode(sample0(uv0_of(i.px)), lin);
    return filter_encode(float4(dot(f_p[0], v), dot(f_p[1], v), dot(f_p[2], v), dot(f_p[3], v)) + f_p[4], v.rgb, lin);
}

float filter_range(float3 c) { return max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b)); }

float4 lut_at(float x, float y) { return tex1.SampleLevel(smp_linear, float2(x, y), 0.0); }

// tex1 = table. f_p[0] = (mode: 0 curves, 1 gradient, 2 cube; amount; table width; the target stores linear values)
// f_p[1].x = cube size
float4 ps_filter_lut(FilterVSOut i) : SV_Target0
{
    bool lin = f_p[0].w > 0.5;
    float4 all = filter_decode(sample0(uv0_of(i.px)), lin);
    // A table knows 0..1. What is brighter is looked up as bright as white and multiplied again; what is more saturated than sRGB keeps
    // the rest as far as the table keeps the saturation.
    float over = max(1.0, max(all.r, max(all.g, all.b)));
    float4 v = float4(saturate(all.rgb / over), all.a);
    float3 rest = all.rgb / over - v.rgb;
    float4 t = v;
    float w = f_p[0].z;
    if (f_p[0].x > 1.5)
    {
        float n = f_p[1].x;
        float b = v.b * (n - 1.0);
        float b0 = min(floor(b), n - 1.0);
        float b1 = min(b0 + 1.0, n - 1.0);
        float x = v.r * (n - 1.0) + 0.5;
        float y = (v.g * (n - 1.0) + 0.5) / n;
        t.rgb = lerp(lut_at((b0 * n + x) / w, y).rgb, lut_at((b1 * n + x) / w, y).rgb, b - b0);
    }
    else if (f_p[0].x > 0.5)
    {
        t.rgb = lut_at((dot(v.rgb, float3(0.213, 0.715, 0.072)) * (w - 1.0) + 0.5) / w, 0.5).rgb;
    }
    else
    {
        float4 u = (v * (w - 1.0) + 0.5) / w;
        t = float4(lut_at(u.r, 0.5).r, lut_at(u.g, 0.5).g, lut_at(u.b, 0.5).b, lut_at(u.a, 0.5).a);
    }
    t.rgb = (t.rgb + rest * min(1.0, filter_range(t.rgb) / max(filter_range(v.rgb), 1e-4))) * over;
    return filter_encode(lerp(all, t, f_p[0].y), all.rgb, lin);
}

// Opacity along a line. f_p[0] = (t per output pixel x, y, t at the region's corner, 0), f_p[1] = (from, to, 0, 0)
float4 ps_filter_fade(FilterVSOut i) : SV_Target0
{
    float t = saturate(dot(i.px, f_p[0].xy) + f_p[0].z);
    return sample0(uv0_of(i.px)) * lerp(f_p[1].x, f_p[1].y, t);
}

// pcg3d (Jarzynski and Olano, "Hash Functions for GPU Rendering", 2020), written from its published formula.
uint3 noise_hash(uint3 v)
{
    v = v * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> 16u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return v;
}

// f_p[0] = (amount, cells per pixel, independent channels?, the target stores linear values),
// f_p[1] = (centre of the region's first pixel from the origin x, y, seed low, seed high 16 bits)
// Borders of grains often fall exactly on the centre of a pixel (at 125%, say); moved a little, rounding cannot
// decide differently from one frame or region to the next.
float4 ps_filter_noise(FilterVSOut i) : SV_Target0
{
    bool lin = f_p[0].w > 0.5;
    float4 v = filter_decode(sample0(uv0_of(i.px)), lin);
    int2 cell = int2(floor((floor(i.px) + f_p[1].xy) * f_p[0].y + 1.0 / 256.0));
    uint seed = uint(f_p[1].z + 0.5) + (uint(f_p[1].w + 0.5) << 16u);
    uint3 h = noise_hash(uint3(uint(cell.x), uint(cell.y), seed)) >> 16u;
    float3 n = float3(h) / 65535.0 - 0.5;
    if (f_p[0].z < 0.5) n = n.xxx;
    return filter_encode(float4(v.rgb + n * f_p[0].x, v.a), v.rgb, lin);
}

// How much of the pixel at `uv` the image covers. A translucent pixel is part of the edge only if one next to it is
// empty (2/255 at most; fades out up to 4/255): every slope of one pixel ends in such a pixel. Its most opaque
// neighbour then tells how opaque the image is there. So gradients, grain and things that lie on a pale card have
// no edges inside. `a` is the pixel's alpha.
float edge_coverage(float2 uv, float a, float4 clamp_lr_tb)
{
    if (a <= 0.0 || a >= 1.0) return saturate(a);
    float lo = a, hi = a;
    [loop]
    for (int y = -1; y <= 1; ++y)
    {
        [loop]
        for (int x = -1; x <= 1; ++x)
        {
            float n = sample0_clamp(uv + float2(float(x), float(y)) * f_lim0.zw, clamp_lr_tb).a;
            lo = min(lo, n);
            hi = max(hi, n);
        }
    }
    return lerp(1.0, a / hi, saturate(2.0 - 128.0 * lo));
}

// For every pixel, two pixels of its row that may be the nearest part of the shape: the one that is nearest
// itself, and a nearby one with more coverage, which wins from further above or below. Together with the
// second pass this gives the distance to the edge.
// f_p[0] = (step x, 0, radius, look for the outside of the shape?). Result: (offset / 255, coverage) twice; coverage 0 = none.
// f_p[1] = (clamp left, right, top, bottom) for sides truncated by max_texture_2d (KI-304).
float4 ps_filter_edge(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float2 best = float2(1000.0, 1000.0);
    float4 res = float4(0.0, 0.0, 0.0, 0.0);
    float4 clamp_lr_tb = f_p[1];
    uint radius = uint(f_p[0].z + 0.5);
    [loop]
    for (uint k = 0u; k <= radius; ++k)
    {
        float d = float(k);
        float2 at = float2(f_p[0].x * d, 0.0);
        float a = sample0_clamp(uv + at, clamp_lr_tb).a;
        float b = sample0_clamp(uv - at, clamp_lr_tb).a;
        if (f_p[0].w > 0.5) a = 1.0 - min(edge_coverage(uv + at, a, clamp_lr_tb), edge_coverage(uv - at, b, clamp_lr_tb));
        else a = max(a, b);
        if (a > 0.012)   // 3 / 255: well above what sampling next to a covered texel can add
        {
            if (d - a < best.x) { best.x = d - a; res.xy = float2(d / 255.0, a); }
            if (d - 4.0 * a < best.y) { best.y = d - 4.0 * a; res.zw = float2(d / 255.0, a); }
        }
        if (d - 4.0 >= best.y) break;
    }
    return res;
}

// Second half of an outline: tex0 = image (1:1), tex1 = result of ps_filter_edge (1:1).
// f_p[0] = line colour, premultiplied; f_p[1] = (step y in tex1, radius, width, inner?),
// f_p[2].x = 0 image and line, 1 the line alone, 2 (inner only) the coverage left inside the line,
// f_p[3] = (clamp left, right, top, bottom) for sides truncated by max_texture_2d (KI-304).
// Line and image share an edge, so where both cover a pixel partly their coverages subtract, not multiply.
// The edge crosses a pixel of coverage c at (1 - 2c) h past its centre, h being how far the pixel reaches towards
// this one: 0.5 along an axis, 0.71 along a diagonal. Half of that growth fits circles and corners best (measured).
float4 ps_filter_outline(FilterVSOut i) : SV_Target0
{
    float2 uv = uv1_of(i.px);
    float best = 1000.0;
    uint radius = uint(f_p[1].y + 0.5);
    float4 src = sample0(uv0_of(i.px));
    float4 res = float4(0.0, 0.0, 0.0, 0.0);
    [loop]
    for (uint j = 0u; j <= radius; ++j)
    {
        float d = float(j);
        float4 a = sample1(uv + float2(0.0, f_p[1].x * d));
        float4 b = sample1(uv - float2(0.0, f_p[1].x * d));
        float4 k = round(float4(a.x, a.z, b.x, b.z) * 255.0);
        float4 cov = float4(a.y, a.w, b.y, b.w);
        float4 len = sqrt(k * k + d * d);
        float4 h = 0.25 + 0.25 * max(k + d, 1.0) / max(len, 1.0);
        float4 dist = len + (1.0 - 2.0 * cov) * h - 0.5 + 1000.0 * (1.0 - step(0.008, cov));
        best = min(best, min(min(dist.x, dist.y), min(dist.z, dist.w)));
        if (d - 1.11 >= best) break;   // nothing in a farther row can be nearer
    }
    float cov = saturate(f_p[1].z - best);
    if (f_p[1].w > 0.5)
    {
        float shape = edge_coverage(uv0_of(i.px), src.a, f_p[3]);
        float line_cov = max(shape + cov - 1.0, 0.0) * src.a / max(shape, 1e-5);
        if (f_p[2].x > 1.5) return float4(0.0, 0.0, 0.0, src.a - line_cov);
        if (f_p[2].x < 0.5) res = src * (1.0 - f_p[0].a * line_cov / max(src.a, 1e-5));
        return res + f_p[0] * line_cov;
    }
    if (f_p[2].x < 0.5) res = src;
    return res + f_p[0] * max(cov - src.a, 0.0);
}

// The light a stored colour gives off (RFC-0029 §3.4): the share of it that lies above the threshold. Brightness is the
// largest component, unpremultiplied and sRGB-encoded. Light without coverage (the result of an earlier bloom)
// counts as if it had some. The clamp also stops NaN and infinities, which would spread over the whole picture.
// t = (threshold, knee, the target stores linear values, 0)
float3 bloom_light(float4 c, float4 t)
{
    float3 rgb = min(max(c.rgb, 0.0), 65504.0);
    float m = max(rgb.r, max(rgb.g, rgb.b));
    float b = m / clamp(max(c.a, min(m, 1.0)), 1e-5, 1.0);
    if (t.z > 0.5) b = filter_to_srgb(b);
    float soft = clamp(b - t.x + t.y, 0.0, 2.0 * t.y);
    soft = soft * soft / (4.0 * t.y + 1e-5);
    return rgb * (max(max(soft, b - t.x), 0.0) / max(b, 1e-5));
}

// The two steps of a bloom; one shader, since each has a fixed cost in every binary format.
//
// f_p[1].x = 0: halve the light, 13 averages of 2 x 2 texels of tex0 (Jimenez, "Next Generation Post Processing in Call
// of Duty", 2014). The first time it is taken from the image; averages brighter than white then count less, or one very
// bright pixel would decide alone and flicker. What is no brighter adds up exactly.
// f_p[0] = see bloom_light, w = first time?
//
// f_p[1].x = 1: add the light in tex1, on a grid twice as coarse, to tex0 (1:1). It is enlarged with a tent of 3 x 3
// texels. A pixel is always a quarter of a texel off the middle of one, so four bilinear samples read exactly the same.
// f_p[0] = (colour of the light, share of tex0 that stays)
float4 ps_filter_bloom(FilterVSOut i) : SV_Target0
{
    float2 uv = uv0_of(i.px);
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    uint k;
    if (f_p[1].x > 0.5)
    {
        float2 at = uv1_of(i.px) / f_lim1.zw;
        float2 mid = floor(at) + 0.5;
        float2 side = step(mid, at) * 2.0 - 1.0;
        [loop]
        for (k = 0u; k < 4u; ++k)
        {
            float2 away = float2(k & 1u, k >> 1u);
            float2 w = 0.625 - 0.25 * away;
            sum.rgb += sample1((mid + side * (away * (22.0 / 15.0) - 0.3)) * f_lim1.zw).rgb * (w.x * w.y);
        }
        // 0 times NaN is not 0. Without any light, tex1 is the image itself, with everything that may be in it.
        sum.rgb = min(max(sum.rgb, 0.0), 65504.0);
        float4 src = f_p[0].w > 0.0 ? sample0(uv) * f_p[0].w : float4(0.0, 0.0, 0.0, 0.0);
        return float4(min(src.rgb + sum.rgb * f_p[0].rgb, 65504.0), src.a);
    }
    [loop]
    for (k = 0u; k < 13u; ++k)
    {
        float2 at = k < 9u ? float2(k % 3u, k / 3u) * 2.0 - 2.0 : float2((k - 9u) & 1u, (k - 9u) >> 1u) * 2.0 - 1.0;
        float2 w = 2.0 - abs(at) * 0.5;                    // the nine two texels apart: a tent, half of it all
        float4 c = sample0(uv + at * f_lim0.zw);
        float share = k < 9u ? w.x * w.y / 32.0 : 0.125;
        if (f_p[0].w > 0.5)
        {
            c.rgb = bloom_light(c, f_p[0]);
            share /= max(max(c.r, max(c.g, c.b)), 1.0);
        }
        sum += float4(c.rgb, 1.0) * share;
    }
    return float4(sum.rgb / sum.a, 1.0);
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
    return tex0.SampleLevel(smp_linear, uv + f_at.xy, 0.0);
}
