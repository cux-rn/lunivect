// Lunivect Render2D: lnv_effect_legible (RFC-0054 §2). Moves colours towards a ground until text has enough contrast on them.
// SPDX-License-Identifier: MIT
// lnv_param[0]: strength; 1 = darker than the limit, -1 = lighter; the limit, a relative luminance; [1]: the ground, sRGB
float lnv_missing_(float3 v, float at)
{
    v = saturate(lerp(v, lnv_param[1].rgb, at));
    float3 low = v / 12.92, high = pow((v + 0.055) / 1.055, 2.4);
    float l = dot(float3(v.r <= 0.04045 ? low.r : high.r, v.g <= 0.04045 ? low.g : high.g, v.b <= 0.04045 ? low.b : high.b),
                  float3(0.2126, 0.7152, 0.0722));
    return (l - lnv_param[0].z) * lnv_param[0].y;
}

float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float3 v = c.a > 0.0 ? c.rgb / c.a : 0.0;
    float lo = 0.0, hi = 1.0, e_lo = lnv_missing_(v, 0.0), e_hi = lnv_missing_(v, 1.0);
    float a = e_lo > 0.0 ? 1.0 : 0.0;
    if (e_lo > 0.0 && e_hi <= 0.0)
    {
        [unroll] for (int k = 0; k < 5; ++k)
        {
            float mid = 0.5 * (lo + hi), e = lnv_missing_(v, mid);
            if (e > 0.0) { lo = mid; e_lo = e; }
            else { hi = mid; e_hi = e; }
        }
        a = lo + (hi - lo) * e_lo / max(e_lo - e_hi, 1e-6);   // smooth from pixel to pixel, where steps of 1/32 would show
    }
    return float4(lerp(c.rgb, lnv_param[1].rgb * c.a, a * lnv_param[0].x), c.a);
}
