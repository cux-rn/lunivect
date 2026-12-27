// Fills with every paint (lnv_canvas_fill_shape, RFC-0029 section 5.3): patterns, diamond gradients, transforms, dithering.
// SPDX-License-Identifier: MIT
//
// The instances and vertices are those that the functions for LnvPaint record, so that the shapes have the same edges; only
// where they keep the kind of the gradient there is the index of the style.

#include "render2d_fx.hlsli"

float4 fill_output(int st, float cov, float2 phys_pos)
{
    if (cov <= 0.0)
    {
        discard;
    }
    return fx_output(fx_paint(st, phys_pos), cov, phys_pos, (int)(fx_style[st + FX_ORIGIN].w + 0.5));
}

// Rectangles and ellipses, behind vs_main.
float4 ps_fill(VSOut i) : SV_Target
{
    float2 jx = ddx(i.local_pos);
    float2 jy = ddy(i.local_pos);
    float2 p = i.local_pos;
    float cov;
    if ((int)(i.meta_tex.x + 0.5) == KIND_ELLIPSE)
    {
        // As in ps_main.
        float2 r = max(i.shape_size.xy, float2(1e-5, 1e-5));
        float2 q = p / r;
        float2 grad = q / r;
        float k0 = length(q);
        float k1 = length(grad);
        float d = (k0 < 1e-5) ? -min(r.x, r.y) : (k0 * (k0 - 1.0) / max(k1, 1e-6));
        float2 g = (k1 > 1e-6) ? (grad / k1) : float2(1.0, 0.0);
        cov = saturate(0.5 - d / local_px_width(g, jx, jy));
    }
    else
    {
        cov = rrect_fill_cov(p, i.shape_size.xy, i.params, i.extra_zw.z, float2(abs(i.xform_m.x), abs(i.xform_m.w)), jx, jy);
    }
    return fill_output((int)(i.meta_tex.y + 0.5), cov, i.phys_pos);
}

// Paths, behind vs_path.
float4 ps_fill_path(PathVSOut i) : SV_Target
{
    return fill_output((int)(i.meta.y + 0.5), saturate(i.paint1.z), i.phys_pos);
}
