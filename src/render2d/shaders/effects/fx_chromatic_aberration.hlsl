// Lunivect Render2D: lnv_effect_chromatic_aberration (RFC-0052). Red and blue grow apart towards the corners.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: DIP at the corners
float4 lnv_filter(LnvFilterInput i)
{
    float2 by = (i.pos - i.rect.xy - 0.5 * i.rect.zw) * (lnv_param[0].x / max(0.5 * length(i.rect.zw), 1e-3));
    float4 r = lnv_source(i.pos - by);
    float4 g = lnv_source(i.pos);
    float4 b = lnv_source(i.pos + by);
    return float4(r.r, g.g, b.b, max(g.a, max(r.a, b.a)));
}
