// Lunivect Render2D: lnv_effect_hsl (RFC-0052). Hue, saturation and lightness.
// SPDX-License-Identifier: MIT
// lnv_param[0]: hue (turns), saturation, lightness
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float3 all = c.a > 0.0 ? c.rgb / c.a : 0.0;
    if (lnv_f_size_.w < 0.5) all = saturate(all);
    // Colours outside of 0..1, as in render2d_filter.hlsl: looked at as bright as white, and the rest of the saturation goes along
    float over = max(1.0, max(all.r, max(all.g, all.b)));
    float3 v = saturate(all / over), rest = all / over - v;
    float hi = max(v.r, max(v.g, v.b)), lo = min(v.r, min(v.g, v.b)), d = hi - lo, l = 0.5 * (hi + lo), h = 0.0;
    if (d > 0.0)
    {
        h = hi == v.r ? (v.g - v.b) / d : (hi == v.g ? (v.b - v.r) / d + 2.0 : (v.r - v.g) / d + 4.0);
        float room = 1.0 - abs(2.0 * l - 1.0);
        float3 pure = saturate(abs(frac(h / 6.0 + lnv_param[0].x + float3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
        v = l + (pure - 0.5) * room * saturate(d / max(room, 1e-5) * (1.0 + lnv_param[0].y));
    }
    v = lnv_param[0].z < 0.0 ? v * (1.0 + lnv_param[0].z) : lerp(v, 1.0, lnv_param[0].z);
    v = saturate(v);
    v += rest * min(1.0, (max(v.r, max(v.g, v.b)) - min(v.r, min(v.g, v.b))) / max(d, 1e-4));
    return float4(v * over * c.a, c.a);
}
