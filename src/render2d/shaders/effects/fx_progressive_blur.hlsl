// Lunivect Render2D: lnv_effect_progressive_blur (RFC-0052). Every pass goes on from the blur of the one before to one twice as wide.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: largest sigma, sigma at `from`, sigma at `to`; [1]: from, to. The blurs have 1/8, 1/4, 1/2 and all of the largest.
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = lnv_param[1].zw - lnv_param[1].xy;
    float len = dot(way, way);
    float t = len > 0.0 ? saturate(dot(i.pos - lnv_param[1].xy, way) / len) : 1.0;
    float share = lnv_param[0].x > 0.0 ? lerp(lnv_param[0].y, lnv_param[0].z, t) / lnv_param[0].x : 0.0;
    float top = 0.125 * exp2((float)lnv_pass);
    float low = lnv_pass == 0u ? 0.0 : 0.5 * top;
    return lerp(lnv_source(i.pos), lnv_blurred(i.pos), saturate((share - low) / (top - low)));
}
