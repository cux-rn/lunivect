// Lunivect Render2D: lnv_effect_glitch (RFC-0052). Strips that slip sideways, and colours that come apart.
// SPDX-License-Identifier: MIT
#define LNV_FILTER_STORED
// lnv_param[0]: amount, the two halves of the seed
float fx_random(uint a, uint b)
{
    uint x = a * 0x9E3779B9u + b * 0x85EBCA6Bu + (uint)(lnv_param[0].y + 0.5) + (uint)(lnv_param[0].z + 0.5) * 65536u;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return (float)(x & 0xFFFFu) / 65535.0;
}

float4 lnv_filter(LnvFilterInput i)
{
    float y = max(i.pos.y - i.rect.y, -4096.0) + 4096.0;
    uint wide = (uint)(y / 24.0);
    uint thin = (uint)(y / 6.0);
    float slip = 0.0;
    if (fx_random(wide, 1u) < 0.3) slip += (fx_random(wide, 2u) * 2.0 - 1.0) * 24.0;
    if (fx_random(thin, 3u) < 0.12) slip += (fx_random(thin, 4u) * 2.0 - 1.0) * 12.0;
    slip *= lnv_param[0].x;
    float split = 3.0 * lnv_param[0].x;
    float4 r = lnv_source(i.pos + float2(slip - split, 0.0));
    float4 g = lnv_source(i.pos + float2(slip, 0.0));
    float4 b = lnv_source(i.pos + float2(slip + split, 0.0));
    return float4(r.r, g.g, b.b, max(g.a, max(r.a, b.a)));
}
