// Lunivect Render2D: lnv_effect_bevel (RFC-0052). The blurred alpha is the height; its slope says how much light a place gets.
// SPDX-License-Identifier: MIT
// lnv_param[0]: highlight, shadow, towards the light; [1].x: sigma of the blur in DIP
float4 lnv_filter(LnvFilterInput i)
{
    float d = 1.0 / i.px;
    float4 c = lnv_source(i.pos);
    float2 slope = float2(lnv_blurred(i.pos + float2(d, 0.0)).a - lnv_blurred(i.pos - float2(d, 0.0)).a,
                          lnv_blurred(i.pos + float2(0.0, d)).a - lnv_blurred(i.pos - float2(0.0, d)).a) * (0.5 * i.px);
    float lit = -dot(slope, lnv_param[0].zw) * max(lnv_param[1].x, d) * 2.5066;   // 1 on a straight edge that faces the light
    lit *= saturate(2.0 * lnv_param[1].x * i.px);   // an edge without a width is none
    c.rgb = lerp(c.rgb, c.a, saturate(lit) * lnv_param[0].x);
    c.rgb *= 1.0 - saturate(-lit) * lnv_param[0].y;
    return c;
}
