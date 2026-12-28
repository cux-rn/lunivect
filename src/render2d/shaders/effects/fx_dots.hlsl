// Lunivect Render2D: lnv_effect_dots (RFC-0052). One round lamp for every cell.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: size of a cell, dark gap between two lamps; the blur is the mean of a cell
float4 lnv_filter(LnvFilterInput i)
{
    float cell = lnv_param[0].x;
    bool on = cell * i.px > 1.0;
    float2 at = i.rect.xy + (floor((i.pos - i.rect.xy) / max(cell, 1e-3)) + 0.5) * cell;
    float lamp = saturate((0.5 * (cell - lnv_param[0].y) - length(i.pos - at)) * i.px + 0.5);
    return on ? lnv_blurred(at) * lamp : lnv_source(i.pos);
}
