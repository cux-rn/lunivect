// Lunivect Render2D: lnv_effect_zoom_blur (RFC-0052). Two passes, as in fx_directional_blur.hlsl; steps in proportion to the distance from the centre.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: amount; [1]: centre
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = i.pos - lnv_param[1].xy;
    float rate = log2(max(1.0 - lnv_param[0].x, 0.01));
    float4 sum = 0.0;
    [loop] for (int k = 0; k < 16; ++k)
    {
        float t = lnv_pass == 0u ? (float)k / 16.0 : ((float)k + 0.5) / 256.0;
        sum += lnv_source(lnv_param[1].xy + way * exp2(rate * t));
    }
    return sum / 16.0;
}
