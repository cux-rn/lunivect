// Lunivect Render2D: lnv_effect_displace (RFC-0052). As feDisplacementMap, with 128 of 255 as the middle.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: how far x and y go
float4 lnv_filter(LnvFilterInput i)
{
    float2 by = (lnv_texture((i.pos - i.rect.xy) / i.rect.zw).rg * 255.0 - 128.0) / 127.0;
    return lnv_source(i.pos + by * lnv_param[0].xy);
}
