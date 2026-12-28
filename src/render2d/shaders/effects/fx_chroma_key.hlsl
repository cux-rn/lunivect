// Lunivect Render2D: lnv_effect_chroma_key (RFC-0052). What has the colour of the key goes; what is a little like it loses some of its colour.
// SPDX-License-Identifier: MIT
// lnv_param[0]: 1 = on, similarity, softness, spill; [1]: Cb and Cr of the key
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float3 v = c.a > 0.0 ? c.rgb / c.a : 0.0;
    float2 tone = float2(dot(v, float3(-0.168736, -0.331264, 0.5)), dot(v, float3(0.5, -0.418688, -0.081312)));
    float past = length(tone - lnv_param[1].xy) - lnv_param[0].y;
    float keep = smoothstep(0.0, 1.0, past / max(lnv_param[0].z, 1e-4));
    float pure = lnv_param[0].w > 0.0 ? saturate(past / lnv_param[0].w) : 1.0;
    float grey = dot(v, float3(0.2126, 0.7152, 0.0722));
    v = lerp(grey, v, pure * sqrt(pure));
    return lerp(c, float4(v, 1.0) * (c.a * keep), lnv_param[0].x);
}
