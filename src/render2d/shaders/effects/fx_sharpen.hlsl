// Lunivect Render2D: lnv_effect_sharpen (RFC-0052). Unsharp mask.
// SPDX-License-Identifier: MIT
// lnv_param[0]: amount
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float4 b = lnv_blurred(i.pos);
    float3 soft = b.a > 0.0 ? b.rgb * (c.a / b.a) : c.rgb;
    return float4(clamp(c.rgb + (c.rgb - soft) * lnv_param[0].x, 0.0, c.a), c.a);
}
