// Lunivect Render2D: lnv_effect_fade (RFC-0052). The picture grows transparent from one place to another.
// SPDX-License-Identifier: MIT
// lnv_param[0]: amount; [1]: from, to
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = lnv_param[1].zw - lnv_param[1].xy;
    float len = dot(way, way);
    float t = len > 0.0 ? saturate(dot(i.pos - lnv_param[1].xy, way) / len) : 1.0;
    return lnv_source(i.pos) * (1.0 - t * lnv_param[0].x);
}
