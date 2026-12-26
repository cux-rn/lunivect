// A smooth surface through coloured points (lnv_canvas_draw_mesh_gradient, RFC-0029 section 5.3).
// SPDX-License-Identifier: MIT
//
// One instance per cell. The vertex shader puts a grid of (n + 2) x (n + 2) small quads on it: n x n for the surface, and at the
// outer edge of the mesh a border of one pixel, half inside and half outside, that fades out. Positions are Catmull-Rom splines
// through the points; colours are cubic, too, but monotone, so that between two colours there is never a third one.

#include "render2d_fx.hlsli"

// In the record, behind the paint; render2d_internal.h has the same numbers.
static const int FX_MESH = 8;           // columns, rows of points
static const int FX_MESH_POINTS = 9;    // pixels of the pass, two in each float4
static const int FX_MESH_COLORS = 41;   // premultiplied, with the opacity

struct MeshVSIn
{
    float4 cell : TEXCOORD0;            // column, row, n, index of the style
};

struct MeshVSOut
{
    float4 pos : SV_Position;
    float2 phys_pos : TEXCOORD0;
    float4 at : TEXCOORD1;              // place in the cell, 0..1; coverage in both directions
    nointerpolation float3 cell : TEXCOORD2;   // column, row, index of the style
};

float2 mesh_point(int st, int i)
{
    float4 q = fx_style[st + FX_MESH_POINTS + (i >> 1)];
    return ((i & 1) != 0) ? q.zw : q.xy;
}

// Point (x, y), also one step outside, where the mesh goes on straight.
float2 mesh_point_at(int st, int2 size, int2 c)
{
    int2 i = clamp(c, int2(0, 0), size - 1);
    int2 over = c - i;                  // -1, 0 or 1
    float2 p = mesh_point(st, i.y * size.x + i.x);
    float2 px = mesh_point(st, i.y * size.x + clamp(i.x - over.x, 0, size.x - 1));
    float2 py = mesh_point(st, clamp(i.y - over.y, 0, size.y - 1) * size.x + i.x);
    return p + ((over.x != 0) ? (p - px) : float2(0.0, 0.0)) + ((over.y != 0) ? (p - py) : float2(0.0, 0.0));
}

// Weights of the four points around t, and those of the derivative.
float4 spline(float t)
{
    float4 w;
    w.x = ((-0.5 * t + 1.0) * t - 0.5) * t;
    w.y = (1.5 * t - 2.5) * t * t + 1.0;
    w.z = ((-1.5 * t + 2.0) * t + 0.5) * t;
    w.w = (0.5 * t - 0.5) * t * t;
    return w;
}

float4 spline_slope(float t)
{
    float4 w;
    w.x = (-1.5 * t + 2.0) * t - 0.5;
    w.y = (4.5 * t - 5.0) * t;
    w.z = (-4.5 * t + 4.0) * t + 0.5;
    w.w = (1.5 * t - 1.0) * t;
    return w;
}

// The unit vector across `along`, to the side where `to` points.
float2 across(float2 along, float2 to)
{
    float2 n = float2(-along.y, along.x);
    float len = length(n);
    n = (len > 1e-6) ? (n / len) : float2(0.0, 0.0);
    return (dot(n, to) < 0.0) ? -n : n;
}

// Line i of 0 .. n + 2 in one direction: where it is, and how far the edge of the mesh is moved. x: 0..1, y: pixels inwards,
// z: coverage.
float3 grid_line(int i, int n, bool first, bool last)
{
    float3 res;
    res.x = (float)clamp(i - 1, 0, n) / (float)n;
    res.y = 0.0;
    res.z = 1.0;
    if ((first && i == 0) || (last && i == n + 2)) { res.y = -0.5; res.z = 0.0; }
    if ((first && i == 1) || (last && i == n + 1)) res.y = 0.5;
    return res;
}

MeshVSOut vs_mesh(MeshVSIn v, uint vid : SV_VertexID)
{
    MeshVSOut o;
    int2 cell = (int2)(v.cell.xy + 0.5);
    int n = (int)(v.cell.z + 0.5);
    int st = (int)(v.cell.w + 0.5);
    int2 size = (int2)(fx_style[st + FX_MESH].xy + 0.5);

    // One strip: row by row, with two vertices more in each, so that nothing is drawn on the way back.
    uint per_row = 2u * (uint)n + 8u;
    int row = (int)(vid / per_row);
    int k = clamp((int)(vid % per_row) - 1, 0, (int)per_row - 3);
    int2 g = int2(k >> 1, row + (k & 1));

    float3 lx = grid_line(g.x, n, cell.x == 0, cell.x == size.x - 2);
    float3 ly = grid_line(g.y, n, cell.y == 0, cell.y == size.y - 2);

    // The end of a cell is the beginning of the next: from the same numbers, so that there is no gap.
    int2 c = cell;
    float2 t = float2(lx.x, ly.x);
    if (t.x >= 1.0 && c.x < size.x - 2) { t.x = 0.0; c.x += 1; }
    if (t.y >= 1.0 && c.y < size.y - 2) { t.y = 0.0; c.y += 1; }

    float4 wx = spline(t.x);
    float4 wy = spline(t.y);
    float4 sx = spline_slope(t.x);
    float4 sy = spline_slope(t.y);
    float2 p = float2(0.0, 0.0);
    float2 du = float2(0.0, 0.0);
    float2 dv = float2(0.0, 0.0);
    [loop]
    for (int i = 0; i < 16; ++i)
    {
        int ix = i & 3;
        int iy = i >> 2;
        float2 q = mesh_point_at(st, size, c + int2(ix - 1, iy - 1));
        p += q * (wx[ix] * wy[iy]);
        du += q * (sx[ix] * wy[iy]);
        dv += q * (wx[ix] * sy[iy]);
    }
    // The edges u = 0 and u = 1 go along dv, and the mesh lies on the side of du or of -du.
    float2 in_u = (lx.x < 0.5) ? du : -du;
    float2 in_v = (ly.x < 0.5) ? dv : -dv;
    float2 nu = across(dv, in_u);
    float2 nv = across(du, in_v);
    p += nu * lx.y + nv * ly.y;
    // The colour does not move with the edge.
    float2 moved = clamp(float2(lx.y, ly.y) / max(float2(dot(nu, in_u), dot(nv, in_v)), 1e-3), -0.5, 0.5);
    float2 at = float2(lx.x + ((lx.x < 0.5) ? moved.x : -moved.x), ly.x + ((ly.x < 0.5) ? moved.y : -moved.y));

    o.pos = float4(p * viewport_inv.xy + viewport_inv.zw, 0.0, 1.0);
    o.phys_pos = p;
    o.at = float4(at, lx.z, ly.z);
    o.cell = float3((float)cell.x, (float)cell.y, (float)st);
    return o;
}

float4 mesh_slope(float4 a, float4 b)
{
    float4 s = a + b;
    float4 same = step(1e-12, a * b);   // both up or both down
    return same * 2.0 * a * b / (s + (1.0 - same));
}

// From b (t = 0) to c (t = 1); never outside of these two.
float4 mesh_mix(float4 a, float4 b, float4 c, float4 d, float t)
{
    float4 e = c - b;
    float4 m0 = mesh_slope(b - a, e);
    float4 m1 = mesh_slope(e, d - c);
    return b + t * (m0 + t * (3.0 * e - 2.0 * m0 - m1 + t * (m0 + m1 - 2.0 * e)));
}

float4 ps_mesh(MeshVSOut i) : SV_Target
{
    int st = (int)(i.cell.z + 0.5);
    int2 cell = (int2)(i.cell.xy + 0.5);
    int2 size = (int2)(fx_style[st + FX_MESH].xy + 0.5);
    float2 t = saturate(i.at.xy);
    float4 row[4];
    [loop]
    for (int y = 0; y < 4; ++y)
    {
        // Outside of the mesh the colour goes on as before the edge.
        int iy = cell.y + y - 1;
        int base = st + FX_MESH_COLORS + clamp(iy, 0, size.y - 1) * size.x;
        float4 b = fx_style[base + cell.x];
        float4 c = fx_style[base + cell.x + 1];
        float4 a = (cell.x > 0) ? fx_style[base + max(cell.x - 1, 0)] : (2.0 * b - c);
        float4 d = (cell.x + 2 < size.x) ? fx_style[base + min(cell.x + 2, size.x - 1)] : (2.0 * c - b);
        row[y] = mesh_mix(a, b, c, d, t.x);
    }
    if (cell.y == 0) row[0] = 2.0 * row[1] - row[2];
    if (cell.y + 2 >= size.y) row[3] = 2.0 * row[2] - row[1];
    float4 res = mesh_mix(row[0], row[1], row[2], row[3], t.y);
    res.rgb = min(res.rgb, res.a);
    if (res.a > 0.0) res.rgb = max(res.rgb + fx_dither(floor(i.phys_pos)) * fx_style[st + FX_ORIGIN].z, 0.0);
    return fx_output(res, saturate(i.at.z) * saturate(i.at.w), i.phys_pos, (int)(fx_style[st + FX_ORIGIN].w + 0.5));
}
