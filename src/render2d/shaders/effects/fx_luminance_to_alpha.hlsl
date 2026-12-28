// Lunivect Render2D: lnv_effect_luminance_to_alpha (RFC-0052). What is bright becomes opaque, what is dark transparent: a mask.
// SPDX-License-Identifier: MIT
// lnv_param[0]: 1 = on
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    return lerp(c, saturate(dot(c.rgb, float3(0.2126, 0.7152, 0.0722))), lnv_param[0].x);
}
