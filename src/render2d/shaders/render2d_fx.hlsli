// What the shaders of lnv_canvas_stroke_shape and lnv_canvas_fill_shape share: the table of styles, and every LnvCanvasPaint
// (RFC-0029 sections 5.2 and 5.3). They run behind vs_main or vs_path of render2d.hlsl, with the same bindings and one group more.
// SPDX-License-Identifier: MIT

#ifndef LUNIVECT_RENDER2D_FX_HLSLI
#define LUNIVECT_RENDER2D_FX_HLSLI

#include "render2d.hlsl"

// 16 KiB, the least that GLES 3.0 promises. A record begins at a float4 and has FX_PAINT_SIZE of them, a stroke more.
cbuffer StyleTable : register(b2)
{
    float4 fx_style[1024];
};

// Offsets in a record; LnvR2dFxPaint_ in render2d_internal.h.
static const int FX_PAINT = 0;       // kind, spread, where in the record the stops are, their number
static const int FX_MATRIX = 1;      // pixels of the pass -> space of the paint: (m00, m10, m01, m11)
static const int FX_ORIGIN = 2;      // (tx, ty), strength of the dithering, clip_index
static const int FX_GEOMETRY = 3;    // linear: p0, d; radial, diamond: centre, 1 / radius; conic: centre, angle; pattern: tile x, y,
                                     // pixels of the image per unit in x and y
static const int FX_COLOR = 4;       // solid colour or tint, premultiplied, with the opacity
static const int FX_IMAGE = 5;       // width, height, tex_source, layer
static const int FX_TEXEL = 6;       // texture coordinates of the corner of the image, and of one pixel
static const int FX_TILE = 7;        // tile mode in x and y, 1 = nearest, 1 = only coverage
static const int FX_PAINT_SIZE = 8;
// Stops: 4 float4 with the offsets, then the colours, premultiplied and with the opacity. The ramp texture of the other shaders has
// 8 bits and 256 pixels: between two of its colours there is nothing left to dither.

static const int FX_KIND_SOLID = 0;
static const int FX_KIND_LINEAR = 1;
static const int FX_KIND_RADIAL = 2;
static const int FX_KIND_CONIC = 3;
static const int FX_KIND_DIAMOND = 4;
static const int FX_KIND_PATTERN = 5;

// The pixel of the image that is at `i` when the image is repeated; -1: none. `i` is a whole number; it is divided from the middle of the
// pixel, because GPUs do not divide exactly: 148 / 148 may be 0.99999994 (seen on an NVIDIA RTX 4070).
float fx_wrap(float i, float n, int mode)
{
    float r = i;
    if (mode == 0) r = (i < 0.0 || i >= n) ? -1.0 : i;            // LNV_FILTER_TILE_DECAL
    else if (mode == 1) r = clamp(i, 0.0, n - 1.0);               // CLAMP
    else if (mode == 2)                                           // MIRROR
    {
        r = i - 2.0 * n * floor((i + 0.5) / (2.0 * n));
        r = (r < n) ? r : (2.0 * n - 1.0 - r);
    }
    else r = i - n * floor((i + 0.5) / n);                        // REPEAT
    return r;
}

float4 fx_texel(int st, float2 at)
{
    float4 image = fx_style[st + FX_IMAGE];
    float4 texel = fx_style[st + FX_TEXEL];
    float4 tile = fx_style[st + FX_TILE];
    float x = fx_wrap(at.x, image.x, (int)(tile.x + 0.5));
    float y = fx_wrap(at.y, image.y, (int)(tile.y + 0.5));
    float4 res = float4(0.0, 0.0, 0.0, 0.0);
    if (x >= 0.0 && y >= 0.0)
    {
        res = sample_image_tex((int)(image.z + 0.5), texel.xy + (float2(x, y) + 0.5) * texel.zw, image.w);
    }
    if (tile.w > 0.5) res = res.rrrr;
    return res;
}

// Its own bilinear filter: a sampler does not know where the image ends in the atlas, or what comes after its edge.
float4 fx_pattern(int st, float2 p)
{
    float4 g = fx_style[st + FX_GEOMETRY];
    float2 at = (p - g.xy) * g.zw;
    // Nearest: the pixel that `at` is in, with all the weight.
    float2 b = (fx_style[st + FX_TILE].z > 0.5) ? floor(at) : (at - 0.5);
    float2 i = floor(b);
    float2 f = b - i;
    float4 res = float4(0.0, 0.0, 0.0, 0.0);
    [loop]
    for (int k = 0; k < 4; ++k)
    {
        float2 c = float2((float)(k & 1), (float)(k >> 1));
        float2 w = lerp(1.0 - f, f, c);
        res += fx_texel(st, i + c) * (w.x * w.y);
    }
    return res * fx_style[st + FX_COLOR];
}

// An 8 x 8 Bayer matrix, in -0.5 .. 0.5.
float fx_dither(float2 pixel)
{
    uint2 p = (uint2)((int2)pixel & 7);
    uint q = p.x ^ p.y;
    uint v = ((q & 1u) << 5) | ((p.y & 1u) << 4) | ((q & 2u) << 2) | ((p.y & 2u) << 1) | ((q & 4u) >> 1) | ((p.y & 4u) >> 2);
    return ((float)v + 0.5) / 64.0 - 0.5;
}

float4 fx_gradient(int st, float2 p, int kind)
{
    float4 head = fx_style[st + FX_PAINT];
    float4 g = fx_style[st + FX_GEOMETRY];
    int spread = (int)(head.y + 0.5);
    int stops = st + (int)(head.z + 0.5);
    int count = (int)(head.w + 0.5);
    float2 d = p - g.xy;
    float t;
    if (kind == FX_KIND_LINEAR) t = dot(d, g.zw);
    else if (kind == FX_KIND_RADIAL) t = length(d) * g.z;
    else if (kind == FX_KIND_DIAMOND) t = (abs(d.x) + abs(d.y)) * g.z;
    else
    {
        float a = (max(abs(d.x), abs(d.y)) < 1e-6) ? 0.0 : atan2(d.y, d.x);
        t = frac((a - g.z) * LNV_INV_2PI);
        spread = 0;
    }
    if (spread == 1) t = frac(t);
    else if (spread == 2) t = 1.0 - abs(1.0 - 2.0 * frac(0.5 * t));

    float4 res = fx_style[stops + 4];
    float o0 = fx_style[stops].x;
    [loop]
    for (int i = 1; i < count; ++i)
    {
        // Not `[i & 3]`: the GLES driver of an Adreno 650 reads 0 when a component of a uniform is picked by a variable.
        float4 four = fx_style[stops + (i >> 2)];
        float2 two = ((i & 2) != 0) ? four.zw : four.xy;
        float o1 = ((i & 1) != 0) ? two.y : two.x;
        if (t >= o0)
        {
            float f = (o1 > o0) ? saturate((t - o0) / (o1 - o0)) : 1.0;
            res = lerp(fx_style[stops + 3 + i], fx_style[stops + 4 + i], f);
        }
        o0 = o1;
    }
    return res;
}

// The colour of the paint at a pixel of the pass: premultiplied, sRGB-encoded, with the opacity.
float4 fx_paint(int st, float2 phys_pos)
{
    int kind = (int)(fx_style[st + FX_PAINT].x + 0.5);
    float4 res = fx_style[st + FX_COLOR];
    if (kind != FX_KIND_SOLID)
    {
        float4 m = fx_style[st + FX_MATRIX];
        float4 o = fx_style[st + FX_ORIGIN];
        float2 p = m.xy * phys_pos.x + m.zw * phys_pos.y + o.xy;
        if (kind == FX_KIND_PATTERN)
        {
            res = fx_pattern(st, p);
        }
        else
        {
            res = fx_gradient(st, p, kind);
            if (res.a > 0.0) res.rgb = max(res.rgb + fx_dither(floor(phys_pos)) * o.z, 0.0);
        }
    }
    return res;
}

// Applies the clip and gives the colour that the target stores.
float4 fx_output(float4 color, float cov, float2 phys_pos, int clip_idx)
{
    if (clip_idx > 0)
    {
        cov *= eval_analytical_clip(phys_pos, clip_idx);
    }
    float4 res = color * cov;
    if (res.a <= 0.0)
    {
        discard;
    }
    return encode_target_color(res);
}

#endif // LUNIVECT_RENDER2D_FX_HLSLI
