// A finished layer on a sheet that is tilted or bent (lnv_canvas_push_warp_layer, RFC-0053 section 2).
// SPDX-License-Identifier: MIT
//
// One instance per cell of the grid of points. The vertex shader puts n x n small quads on it, and at the outer edge of the sheet one
// more, on which it goes on straight: the pixel shader measures how far a pixel is from the edge and lets it fade over one pixel.
// The perspective is that of the GPU: positions keep their w.

#include "render2d_fx.hlsli"

// In the record, behind the paint; warp.c has the same numbers.
static const int FX_WARP_X = 8;         // (x, y, 1) of the layer -> pixels of the pass, times w
static const int FX_WARP_Y = 9;
static const int FX_WARP_W = 10;        // w; what is seen from behind is left out: 1 or -1, the side that is the front
static const int FX_WARP_TEX = 11;      // u, v of the sheet -> texture coordinates: scale, offset
static const int FX_WARP_LIMIT = 12;    // of the texture coordinates
static const int FX_WARP_AREA = 13;     // of the sheet: what the texture has, u0, v0, u1, v1
static const int FX_WARP_GRID = 14;     // size of the texture, columns and rows of cells

static const float WARP_NEAR = 0.01;    // w in the middle of the sheet is 1; nothing is nearer to the eye than this

struct WarpVSIn
{
    float4 top : TEXCOORD0;             // corners of the cell in the layer: top left, top right
    float4 bottom : TEXCOORD1;          // bottom left, bottom right
    float4 cell : TEXCOORD2;            // column, row, n, index of the style
};

struct WarpVSOut
{
    float4 pos : SV_Position;
    float3 place : TEXCOORD0;           // pixels of the pass times w, w
    float3 at : TEXCOORD1;              // u, v; > 0: seen from the front
    nointerpolation float style : TEXCOORD2;
};

float3 warp_project(int st, float2 p, float one)
{
    float3 q = float3(p, one);
    return float3(dot(fx_style[st + FX_WARP_X].xyz, q), dot(fx_style[st + FX_WARP_Y].xyz, q), dot(fx_style[st + FX_WARP_W].xyz, q));
}

WarpVSOut vs_warp(WarpVSIn v, uint vid : SV_VertexID)
{
    WarpVSOut o;
    int n = (int)(v.cell.z + 0.5);
    int st = (int)(v.cell.w + 0.5);
    float4 grid = fx_style[st + FX_WARP_GRID];
    float4 area = fx_style[st + FX_WARP_AREA];
    float4 head = fx_style[st + FX_WARP_W];

    // One strip: row by row, with two vertices more in each, so that nothing is drawn on the way back.
    uint per_row = 2u * (uint)n + 8u;
    int row = (int)(vid / per_row);
    int k = clamp((int)(vid % per_row) - 1, 0, (int)per_row - 3);
    int2 g = int2(k >> 1, row + (k & 1));
    float2 t = float2((float)clamp(g.x - 1, 0, n), (float)clamp(g.y - 1, 0, n)) / (float)n;

    // The texture may have more than the sheet, the shadow of what is in it, or less.
    float2 lo = area.xy * grid.zw - v.cell.xy;
    float2 hi = area.zw * grid.zw - v.cell.xy;
    float2 side = float2(0.0, 0.0);
    if (g.x == 0 && v.cell.x < 0.5) { t.x = min(lo.x, 0.0); side.x = -1.0; }
    if (g.x == n + 2 && v.cell.x > grid.z - 1.5) { t.x = max(hi.x, 1.0); side.x = 1.0; }
    if (g.y == 0 && v.cell.y < 0.5) { t.y = min(lo.y, 0.0); side.y = -1.0; }
    if (g.y == n + 2 && v.cell.y > grid.w - 1.5) { t.y = max(hi.y, 1.0); side.y = 1.0; }

    float2 a = v.top.xy;
    float2 b = v.top.zw - v.top.xy;
    float2 c = v.bottom.xy - v.top.xy;
    float2 d = v.bottom.zw - v.bottom.xy - b;
    float2 du = b + d * t.y;
    float2 dv = c + d * t.x;
    // An edge that two cells share comes out with the same bits from both, or pixels on it would be left out or drawn twice.
    float2 left = (t.y == 1.0) ? v.bottom.xy : (a + c * t.y);
    float2 right = (t.y == 1.0) ? v.bottom.zw : (v.top.zw + (v.bottom.zw - v.top.zw) * t.y);
    float3 q = warp_project(st, (t.x == 1.0) ? right : (left + (right - left) * t.x), 1.0);
    float w = max(q.z, WARP_NEAR);
    float3 qu = warp_project(st, du, 0.0);
    float3 qv = warp_project(st, dv, 0.0);
    float2 pu = (qu.xy - q.xy / w * qu.z) / w;
    float2 pv = (qv.xy - q.xy / w * qv.z) / w;
    // How far one pixel and a half beyond an edge is, as a share of the cell: x beyond one that goes with pv, y beyond one with pu.
    float area2 = abs(pu.x * pv.y - pu.y * pv.x);
    float2 len = float2(length(pv), length(pu));
    float2 wide = float2((len.x > 1e-6) ? area2 / len.x : len.y, (len.y > 1e-6) ? area2 / len.y : len.x);
    float2 rim = side * min(1.5 / max(wide, 1e-6), 8.0);
    float2 off = pu * rim.x + pv * rim.y;
    if (side.x != 0.0 && side.y != 0.0)
    {
        // A corner that is sharp, as those of a card that is seen nearly from the side, does not get a long tip.
        float shorter = min(1.0, 2.5 / max(length(off), 1e-6));
        rim *= shorter;
        off *= shorter;
    }
    else if (side.x != side.y)
    {
        // Beyond an edge the sheet goes on at a right angle to it in pixels, whatever the shape of the cell.
        bool upright = side.x != 0.0;
        float2 away = upright ? pu : pv;
        float2 along = upright ? pv : pu;
        float out_by = upright ? rim.x : rim.y;
        float l = upright ? len.x : len.y;
        float2 normal = (l > 1e-6) ? (float2(along.y, -along.x) / l) : (away / max(length(away), 1e-6));
        if (dot(normal, away) * out_by < 0.0) normal = -normal;
        off = normal * 1.5;
        float slip = (l > 1e-6) ? clamp(-out_by * dot(away, along) / (l * l), -8.0, 8.0) : 0.0;
        rim = upright ? float2(out_by, slip) : float2(slip, out_by);
    }
    t += rim;
    q.xy += off * q.z;
    o.pos = float4(q.xy * viewport_inv.xy + viewport_inv.zw * q.z, max(q.z, 0.0) - WARP_NEAR, q.z);
    o.place = q;
    o.at = float3((v.cell.xy + t) / grid.zw, (head.w == 0.0) ? 1.0 : ((du.x * dv.y - du.y * dv.x) * head.w));
    o.style = (float)st;
    return o;
}

float4 ps_warp(WarpVSOut i) : SV_Target
{
    int st = (int)(i.style + 0.5);
    float4 tex = fx_style[st + FX_WARP_TEX];
    float4 lim = fx_style[st + FX_WARP_LIMIT];
    float4 area = fx_style[st + FX_WARP_AREA];
    float4 grid = fx_style[st + FX_WARP_GRID];
    float2 dx = ddx(i.at.xy);
    float2 dy = ddy(i.at.xy);

    // Both edges count: a sheet that is seen nearly from the side is thinner than a pixel.
    float2 slope = max(sqrt(dx * dx + dy * dy), 1e-9);
    float2 near_edge = saturate((i.at.xy - area.xy) / slope + 0.5);
    float2 far_edge = saturate((area.zw - i.at.xy) / slope + 0.5);
    float2 cov2 = saturate(near_edge + far_edge - 1.0);
    float cov = cov2.x * cov2.y;
    if (i.at.z <= 0.0) cov = 0.0;

    // A pixel can cover many of the layer in one direction: several samples along it.
    float2 fx = dx * tex.xy * grid.xy;
    float2 fy = dy * tex.xy * grid.xy;
    float2 way = (dot(fx, fx) > dot(fy, fy)) ? dx : dy;
    float len = sqrt(max(dot(fx, fx), dot(fy, fy)));
    int n = (int)clamp(ceil(len - 0.25), 1.0, 16.0);
    float4 res = float4(0.0, 0.0, 0.0, 0.0);
    [loop]
    for (int k = 0; k < n; ++k)
    {
        float2 uv = (i.at.xy + way * (((float)k + 0.5) / (float)n - 0.5)) * tex.xy + tex.zw;
        res += extra_tex.SampleLevel(smp_linear, clamp(uv, lim.xy, lim.zw), 0.0);
    }

    res.a = min(res.a, (float)n);   // LNV_CANVAS_BLEND_ADD goes past 1 in a float target
    // The layer has what the target stores: nothing to decode or to encode.
    int clip_idx = (int)(fx_style[st + FX_ORIGIN].w + 0.5);
    if (clip_idx > 0) cov *= eval_analytical_clip(i.place.xy / i.place.z, clip_idx);
    res *= cov * fx_style[st + FX_COLOR].a / (float)n;
    if (res.a <= 0.0) discard;
    return res;
}
