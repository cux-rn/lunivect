// A border with a width and a colour for each side (lnv_canvas_draw_border, RFC-0029 section 5.2).
// SPDX-License-Identifier: MIT
//
// Runs behind vs_main: one instance for all four sides, with the outer rectangle and its radii. A pixel belongs to the side that it
// is least deep in, measured in widths of the sides: that divides them along the lines from the outer to the inner corners.

#include "render2d_fx.hlsli"

static const int FX_BORDER = 8;         // widths: left, top, right, bottom, in the units of the instance
static const int FX_BORDER_COLOR = 9;   // premultiplied, with the opacity; in the same order

// Coverage of the inside, whose corners are parts of ellipses if the widths of two sides differ.
float border_hole_cov(float2 p, float2 hs, float4 radii, float4 w, float axis_aligned, float2 scale_xy, float2 jx, float2 jy)
{
    float cov = 0.0;
    p -= 0.5 * (w.xy - w.zw);
    hs -= 0.5 * (w.xy + w.zw);
    if (hs.x > 0.0 && hs.y > 0.0)
    {
        bool in_corner = false;
        float d = 0.0;
        float2 g = float2(1.0, 0.0);
        [loop]
        for (int k = 0; k < 4; ++k)
        {
            // Top left, top right, bottom right, bottom left.
            float2 sg = float2((k == 1 || k == 2) ? 1.0 : -1.0, (k >= 2) ? 1.0 : -1.0);
            float2 r = radii[k] - float2((sg.x < 0.0) ? w.x : w.z, (sg.y < 0.0) ? w.y : w.w);
            if (r.x > 0.0 && r.y > 0.0)
            {
                float2 q = (p * sg - (hs - r)) / r;
                if (q.x > 0.0 && q.y > 0.0)
                {
                    float2 grad = q / r;
                    float k0 = length(q);
                    float k1 = max(length(grad), 1e-9);
                    float e = k0 * (k0 - 1.0) / k1;
                    if (!in_corner || e > d)
                    {
                        d = e;
                        g = grad * sg / k1;
                    }
                    in_corner = true;
                }
            }
        }
        // A corner may reach over the opposite side: a quarter of a circle.
        cov = box_fill_cov(p, hs, axis_aligned, scale_xy, jx, jy);
        if (in_corner) cov = min(cov, saturate(0.5 - d / local_px_width(g, jx, jy)));
    }
    return cov;
}

float4 ps_border(VSOut i) : SV_Target
{
    float2 jx = ddx(i.local_pos);
    float2 jy = ddy(i.local_pos);
    float2 p = i.local_pos;
    float2 hs = i.shape_size.xy;
    float2 scale_xy = float2(abs(i.xform_m.x), abs(i.xform_m.w));
    int st = (int)(i.meta_tex.y + 0.5);
    float4 w = fx_style[st + FX_BORDER];
    float cov = rrect_fill_cov(p, hs, i.params, i.extra_zw.z, scale_xy, jx, jy);
    cov = saturate(cov - border_hole_cov(p, hs, i.params, w, i.extra_zw.z, scale_xy, jx, jy));

    // How deep the pixel is in each side, and which way that grows.
    float4 depth = float4(p.x + hs.x, p.y + hs.y, hs.x - p.x, hs.y - p.y);
    int first = -1;
    int second = -1;
    float t0 = 0.0;
    float t1 = 0.0;
    [loop]
    for (int k = 0; k < 4; ++k)
    {
        if (w[k] > 0.0)
        {
            float t = depth[k] / w[k];
            if (first < 0 || t < t0)
            {
                second = first;
                t1 = t0;
                first = k;
                t0 = t;
            }
            else if (second < 0 || t < t1)
            {
                second = k;
                t1 = t;
            }
        }
    }
    if (first < 0 || cov <= 0.0)
    {
        discard;
    }
    float4 color = fx_style[st + FX_BORDER_COLOR + max(first, 0)];
    if (second >= 0)
    {
        float2 n0 = float2((first == 0) ? 1.0 : ((first == 2) ? -1.0 : 0.0), (first == 1) ? 1.0 : ((first == 3) ? -1.0 : 0.0)) / w[max(first, 0)];
        float2 n1 = float2((second == 0) ? 1.0 : ((second == 2) ? -1.0 : 0.0), (second == 1) ? 1.0 : ((second == 3) ? -1.0 : 0.0)) / w[second];
        float mine = saturate(0.5 + (t1 - t0) / local_px_width(n1 - n0, jx, jy));
        color = lerp(fx_style[st + FX_BORDER_COLOR + second], color, mine);
    }
    return fx_output(color, cov, i.phys_pos, (int)(fx_style[st + FX_ORIGIN].w + 0.5));
}
