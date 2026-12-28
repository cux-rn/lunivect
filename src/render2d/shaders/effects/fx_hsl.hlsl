// Lunivect Render2D: lnv_effect_hsl (RFC-0052). Hue, saturation and lightness.
// SPDX-License-Identifier: MIT
// lnv_param[0]: hue (turns), saturation, lightness
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float3 v = c.a > 0.0 ? saturate(c.rgb / c.a) : 0.0;
    float hi = max(v.r, max(v.g, v.b)), lo = min(v.r, min(v.g, v.b)), d = hi - lo, l = 0.5 * (hi + lo), h = 0.0;
    if (d > 0.0)
    {
        h = hi == v.r ? (v.g - v.b) / d : (hi == v.g ? (v.b - v.r) / d + 2.0 : (v.r - v.g) / d + 4.0);
        float room = 1.0 - abs(2.0 * l - 1.0);
        float3 pure = saturate(abs(frac(h / 6.0 + lnv_param[0].x + float3(1.0, 2.0 / 3.0, 1.0 / 3.0)) * 6.0 - 3.0) - 1.0);
        v = l + (pure - 0.5) * room * saturate(d / max(room, 1e-5) * (1.0 + lnv_param[0].y));
    }
    v = lnv_param[0].z < 0.0 ? v * (1.0 + lnv_param[0].z) : lerp(v, 1.0, lnv_param[0].z);
    return float4(saturate(v) * c.a, c.a);
}
