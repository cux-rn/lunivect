// A filter of an application, for the tests (RFC-0052 §3).
// SPDX-License-Identifier: MIT
//
// lnv_param[0].x picks what it does; [1] are its numbers.

float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    int mode = (int)(lnv_param[0].x + 0.5);
    if (mode == 1) c = lnv_source(i.pos + lnv_param[1].xy);                       // move
    else if (mode == 2) c.rgb = min(c.rgb + ((float)lnv_pass + 1.0) * lnv_param[1].x * c.a, c.a);
    else if (mode == 3) c = lnv_texture((i.pos - i.rect.xy) / i.rect.zw);
    else if (mode == 4) c = float4(saturate((i.pos - i.rect.xy) / i.rect.zw), i.px * 0.25, 1.0);
    else if (mode == 5) c = lnv_blurred(i.pos + lnv_param[1].xy);
    return c;
}
