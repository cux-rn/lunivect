// Lunivect Render2D: lnv_effect_spin_blur (RFC-0052). Two passes, as in fx_directional_blur.hlsl, along an arc.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: angle; [1]: centre
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = i.pos - lnv_param[1].xy;
    float all = lnv_param[0].x * (lnv_pass == 0u ? 1.0 : 1.0 / 16.0);
    float4 sum = 0.0;
    [loop] for (int k = 0; k < 16; ++k)
    {
        float s, c;
        sincos(all * (((float)k + 0.5) / 16.0 - 0.5), s, c);
        sum += lnv_source(lnv_param[1].xy + float2(way.x * c - way.y * s, way.x * s + way.y * c));
    }
    return sum / 16.0;
}
