// Lunivect Render2D: lnv_effect_directional_blur (RFC-0052). Two passes of 16 samples: the second fills the gaps of the first, together 256 along the line.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: length, direction
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = lnv_param[0].yz * (lnv_param[0].x * (lnv_pass == 0u ? 1.0 : 1.0 / 16.0));
    float4 sum = 0.0;
    [loop] for (int k = 0; k < 16; ++k) sum += lnv_source(i.pos + way * (((float)k + 0.5) / 16.0 - 0.5));
    return sum / 16.0;
}
