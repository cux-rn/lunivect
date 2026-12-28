// Lunivect Render2D: lnv_effect_wave (RFC-0052). The image swings to and fro across the way the wave runs.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: amplitude, wavelength, phase; [1]: the way the wave runs
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = lnv_param[1].xy;
    float s = sin(6.2831853 * dot(i.pos - i.rect.xy, way) / max(lnv_param[0].y, 1e-3) - lnv_param[0].z);
    return lnv_source(i.pos + float2(-way.y, way.x) * (s * lnv_param[0].x));
}
