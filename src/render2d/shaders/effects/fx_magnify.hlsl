// Lunivect Render2D: lnv_effect_magnify (RFC-0054 §2). A circle that shows a place larger; at its rim the picture gets its own size back.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: 1 - 1 / zoom, from the centre to the place that is shown, radius; [1]: centre
float4 lnv_filter(LnvFilterInput i)
{
    float2 way = i.pos - lnv_param[1].xy;
    float d = length(way), rim = saturate(d / max(lnv_param[0].w, 1e-3) * 4.0 - 3.0);
    float4 sum = 0.0;
    [unroll] for (int k = 0; k < 4; ++k)   // the rim squeezes several pixels into one
    {
        float s = d + ((float)k - 1.5) * 0.25 * rim / max(i.px, 1e-3), t = saturate(s / max(lnv_param[0].w, 1e-3) * 4.0 - 3.0);
        sum += lnv_source(i.pos + lnv_param[0].yz - way * (lnv_param[0].x * (1.0 - t * t)));
    }
    return lerp(lnv_source(i.pos), sum * 0.25, saturate((lnv_param[0].w - d) * i.px + 0.5));
}
