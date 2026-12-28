// Lunivect Render2D: lnv_effect_pixelate (RFC-0052). One colour for every cell.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: size of a cell; the blur is the mean of one
float4 lnv_filter(LnvFilterInput i)
{
    float cell = lnv_param[0].x;
    float much = saturate(cell * i.px - 1.0);   // cells of less than two pixels fade to the image: no jump when the size is animated
    float2 at = i.rect.xy + (floor((i.pos - i.rect.xy) / max(cell, 1e-3)) + 0.5) * cell;
    return lerp(lnv_source(i.pos), lnv_blurred(at), much);
}
