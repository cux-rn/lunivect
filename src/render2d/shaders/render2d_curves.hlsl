// Many cubic Bezier curves (lnv_canvas_stroke_curves, RFC-0029 section 5.6.4).
// SPDX-License-Identifier: MIT
//
// One instance per curve, or per part of one that is very long in pixels. The vertex shader lays a ribbon of a few pieces along it,
// wide enough for the line and for what the pieces are away from the curve, and a pixel longer at an end of the curve. The pixel
// shader measures the distance to the curve itself: triangles are what costs on a CPU, and this needs a quarter of them.

#include "render2d_fx.hlsli"

// In the record, behind the paint; curves.c has the same numbers.
static const int FX_CURVES_M = 8;       // DIP -> pixels of the pass, without the translation: (m00, m10, m01, m11)
static const int FX_CURVES_INV = 9;     // its inverse
static const int FX_CURVES_ROWS = 10;   // rows of a ribbon - 1

struct CurveVSIn
{
    float4 p01   : TEXCOORD0;           // pixels of the pass
    float4 p23   : TEXCOORD1;
    float4 ink   : TEXCOORD2;           // colours at the start and at the end (unpack_color), alphas (a0 + 256 a1), width in DIP
    float4 range : TEXCOORD3;           // the part of the curve; how far apart the rows are at both ends of it, in the coarser part
};

struct CurveVSOut
{
    float4 pos      : SV_Position;
    float2 phys_pos : TEXCOORD0;
    nointerpolation float4 from : TEXCOORD1;   // colours at t = 0 and t = 1, premultiplied
    float4 at       : TEXCOORD2;        // row; half of the width in DIP; rows per parameter; parameter of row 0
    nointerpolation float4 ab : TEXCOORD3;   // the curve is ((a t + b) t + c) t + d; a, b, c in DIP, d in pixels
    nointerpolation float4 cd : TEXCOORD4;
    nointerpolation float4 to : TEXCOORD5;
};

struct CurveFrame
{
    float2 p;
    float2 along;                       // unit vector
    float2 section;                     // from the middle of the line outwards, one pixel away from it; not at a right angle if the
                                        // transform is skew
    float hw;                           // half of the width, in pixels
};

float2 linear_map(float4 m, float2 v)
{
    return m.xy * v.x + m.zw * v.y;
}

CurveFrame curve_at(CurveVSIn c, float t, float4 m, float4 inv)
{
    CurveFrame f;
    float u = 1.0 - t;
    float2 a = c.p01.zw - c.p01.xy;
    float2 b = c.p23.xy - c.p01.zw;
    float2 d = c.p23.zw - c.p23.xy;
    f.p = u * u * (u * c.p01.xy + 3.0 * t * c.p01.zw) + t * t * (3.0 * u * c.p23.xy + t * c.p23.zw);
    float2 v = u * u * a + 2.0 * u * t * b + t * t * d;
    if (dot(v, v) < 1e-6)   // control points on one place: the direction in which it goes on
    {
        v = (t < 0.5) ? (u * (b - a) + t * (d - b)) : (u * (a - b) + t * (b - d));
        if (dot(v, v) < 1e-6) v = c.p23.zw - c.p01.xy;
        if (dot(v, v) < 1e-6) v = float2(1.0, 0.0);
    }
    f.along = v / length(v);
    float2 n = linear_map(inv, f.along);
    float2 s = linear_map(m, float2(-n.y, n.x) / length(n));
    float away = dot(s, float2(-f.along.y, f.along.x));
    f.section = s / away;
    f.hw = 0.5 * c.ink.w * abs(away);
    return f;
}

CurveVSOut vs_curve(CurveVSIn c, uint vid : SV_VertexID)
{
    CurveVSOut o;
    float4 m = fx_style[FX_CURVES_M];
    float4 inv = fx_style[FX_CURVES_INV];
    int rows = (int)(fx_style[FX_CURVES_ROWS].x + 0.5);
    int row = (int)(vid >> 1);
    // Two parts of a curve meet in the same two vertices, from the same numbers.
    float t = (row == 0) ? c.range.x : ((row >= rows) ? c.range.y : lerp(c.range.x, c.range.y, (float)row / (float)rows));
    CurveFrame f = curve_at(c, t, m, inv);
    float side = ((vid & 1u) != 0u) ? 1.0 : -1.0;
    // The outer edge of a bend is longer than the curve, and its pieces are further away from it.
    float dt = (row == 0) ? c.range.z : ((row >= rows) ? c.range.w : (c.range.y - c.range.x) / (float)rows);
    float2 e0 = c.p01.xy - 2.0 * c.p01.zw + c.p23.xy;
    float2 e1 = c.p01.zw - 2.0 * c.p23.xy + c.p23.zw;
    float2 bend = lerp(e0, e1, t);
    float off = (abs(bend.x * f.along.y - bend.y * f.along.x) + 0.5 * dt * length(e1 - e0)) * 0.75 * dt * dt;
    float2 p = f.p + f.section * (side * (max(f.hw, 0.5) + 0.55 + off) * 1.08);
    // Along the line, for one pixel at a right angle to its end.
    if (row == 0 && c.range.x <= 0.0) p -= f.along * length(f.section);
    if (row >= rows && c.range.y >= 1.0) p += f.along * length(f.section);
    int alphas = (int)(c.ink.z + 0.5);
    o.pos = float4(p * viewport_inv.xy + viewport_inv.zw, 0.0, 1.0);
    o.phys_pos = p;
    o.from = unpack_color(c.ink.x, alphas & 255) * fx_style[FX_COLOR].a;
    o.to = unpack_color(c.ink.y, alphas >> 8) * fx_style[FX_COLOR].a;
    o.at = float4((float)row, 0.5 * c.ink.w, (float)rows / (c.range.y - c.range.x), c.range.x);
    float2 k = 3.0 * (c.p01.zw - c.p01.xy);
    float2 b = 3.0 * (c.p23.xy - c.p01.zw) - k;
    o.ab = float4(linear_map(inv, c.p23.zw - c.p01.xy - k - b), linear_map(inv, b));
    o.cd = float4(linear_map(inv, k), c.p01.xy);
    return o;
}

float4 ps_curve(CurveVSOut i) : SV_Target
{
    // In DIP, where the line has the same width everywhere, also if the transform is skew.
    float4 inv = fx_style[FX_CURVES_INV];
    float2 a = i.ab.xy;
    float2 b = i.ab.zw;
    float2 c = i.cd.xy;
    float2 p = linear_map(inv, i.phys_pos - i.cd.zw);
    float t = i.at.w + i.at.x / i.at.z;
    // From the piece to the place of the curve that is next to the pixel, by Newton's method.
    float far = 1.0 / i.at.z;
    float first = floor(i.at.x);        // the piece that this triangle belongs to
    float rows = fx_style[FX_CURVES_ROWS].x;
    bool begins = first < 0.5 && i.at.w <= 0.0;
    bool ends = first > rows - 1.5 && i.at.w + (rows + 0.5) * far > 1.0;
    // If the place is not in that piece or close to it, another one draws the pixel, see below.
    float low = begins ? -1.0 : i.at.w + (first - 0.5) * far;
    float high = ends ? 2.0 : i.at.w + (first + 1.5) * far;
    float2 d;
    float2 q;
    [unroll] for (int step = 0; step < 3; ++step)
    {
        d = (3.0 * a * t + 2.0 * b) * t + c;
        q = p - ((a * t + b) * t + c) * t;
        t += clamp(dot(q, d) / (max(dot(d, d) - dot(q, 6.0 * a * t + 2.0 * b), 0.5 * dot(d, d)) + 1e-12), -far, far);
        t = clamp(t, low, high);
    }
    d = (3.0 * a * t + 2.0 * b) * t + c;
    q = p - ((a * t + b) * t + c) * t;
    // A pixel in DIP, measured across the line and along it.
    float2 n = float2(-d.y, d.x) / max(length(d), 1e-6);
    float px = length(float2(dot(inv.xy, n), dot(inv.zw, n)));
    float hw = i.at.y / px;
    // Thinner than a pixel: a pixel wide, and fainter.
    float cov = saturate(0.5 + max(hw, 0.5) - length(q) / px) * saturate(2.0 * hw);
    // What is next to another piece belongs to that one. Otherwise the inner side of a bend would be drawn twice.
    float own = (t - i.at.w) * i.at.z - first;
    if ((own < -0.25 && !begins) || (own > 1.25 && !ends)) cov = 0.0;
    if (begins || ends)
    {
        // The line across the end. At the very end there may be no direction: a control point can lie on it.
        float2 e = begins ? float2(0.0, 0.0) : (a + b + c);
        float2 d0 = begins ? c : (3.0 * a + 2.0 * b + c);
        float te = begins ? 0.001 : 0.999;
        float2 d1 = (3.0 * a * te + 2.0 * b) * te + c;
        if (dot(d0, d0) < 1e-4 * dot(d1, d1)) d0 = d1;
        d0 /= max(length(d0), 1e-6);
        px = length(float2(dot(inv.xy, d0), dot(inv.zw, d0)));
        // What is next to a place before the end is not cut: if it is behind that line, the curve has a hook there, or comes back to it.
        float left = begins ? t : 1.0 - t;
        if (left < 0.0 || (left * length(d) < 0.5 * px && length(p - q - e) < 0.5 * px))
        {
            cov *= saturate(0.5 + dot(p - e, d0) * (begins ? 1.0 : -1.0) / px);
        }
    }
    return fx_output(lerp(i.from, i.to, saturate(t)), cov, i.phys_pos, (int)(fx_style[FX_ORIGIN].w + 0.5));
}
