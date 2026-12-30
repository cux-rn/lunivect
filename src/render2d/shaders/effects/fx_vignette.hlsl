// Lunivect Render2D: lnv_effect_vignette (RFC-0052). The colour grows towards the corners.
// SPDX-License-Identifier: MIT
// lnv_param[0]: amount, radius, softness; [1]: colour, not premultiplied
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float r = length(i.pos - i.rect.xy - 0.5 * i.rect.zw) / max(0.5 * length(i.rect.zw), 1e-3);
    float t = saturate((r - lnv_param[0].y) / max(lnv_param[0].z, 1e-4));
    c.rgb = lerp(c.rgb, lnv_param[1].rgb * c.a, t * t * (3.0 - 2.0 * t) * lnv_param[0].x * lnv_param[1].a);
    return c;
}
