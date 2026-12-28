// Lunivect Render2D: lnv_effect_swirl (RFC-0052). A circle is turned, most in its middle.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: angle, radius; [1]: centre
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = i.pos - lnv_param[1].xy;
    float left = saturate(1.0 - length(way) / max(lnv_param[0].y, 1e-3));
    float s, c;
    sincos(lnv_param[0].x * left * left, s, c);
    return lnv_source(lnv_param[1].xy + float2(way.x * c + way.y * s, way.y * c - way.x * s));
}
