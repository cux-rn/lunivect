// Lunivect Render2D: lnv_effect_pixelate (RFC-0052). One colour for every cell.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: size of a cell; the blur is the mean of one
float4 lnv_filter(LnvFilterInput i)
{
    float cell = lnv_param[0].x;
    bool on = cell * i.px > 1.0;
    float2 at = i.rect.xy + (floor((i.pos - i.rect.xy) / max(cell, 1e-3)) + 0.5) * cell;
    return on ? lnv_blurred(at) : lnv_source(i.pos);
}
