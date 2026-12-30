// Lunivect Render2D: lnv_effect_scanlines (RFC-0052). The dark lines of a tube.
// SPDX-License-Identifier: MIT
// lnv_param[0]: strength, distance of two lines
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float pixels = max(lnv_param[0].y, 1e-3) * i.px;
    float wave = 0.5 - 0.5 * cos(6.2831853 * (i.pos.y - i.rect.y) / max(lnv_param[0].y, 1e-3));
    c.rgb *= 1.0 - lnv_param[0].x * lerp(0.5, wave, saturate(pixels - 2.0));   // too fine to be seen: their mean
    return c;
}
