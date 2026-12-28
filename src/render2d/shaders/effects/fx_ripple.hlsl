// Lunivect Render2D: lnv_effect_ripple (RFC-0052). Rings that run outwards and end at a radius.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: amplitude, wavelength, phase, radius; [1]: centre
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = i.pos - lnv_param[1].xy;
    float r = length(way);
    float left = saturate(1.0 - r / max(lnv_param[0].w, 1e-3));
    float by = sin(6.2831853 * r / max(lnv_param[0].y, 1e-3) - lnv_param[0].z) * lnv_param[0].x * left * left;
    return lnv_source(i.pos + (r > 1e-3 ? way / r : 0.0) * by);
}
