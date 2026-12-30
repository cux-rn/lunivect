// Lunivect Render2D: lnv_effect_convolve (RFC-0052). Colours without their alpha; a transparent neighbour counts as the pixel itself, so that edges get no dark line.
// SPDX-License-Identifier: MIT
// lnv_param[0..1], [2].x: the nine numbers of the kernel, less those of the one that changes nothing; [2].y: added
float4 lnv_filter(LnvFilterInput i)
{
    float4 c = lnv_source(i.pos);
    float3 here = c.a > 0.0 ? c.rgb / c.a : 0.0;
    float3 sum = here + lnv_param[2].y;
    [loop] for (int k = 0; k < 9; ++k)
    {
        float2 at = float2((float)((uint)k % 3u) - 1.0, (float)((uint)k / 3u) - 1.0) / i.px;
        float4 n = lnv_source(i.pos + at);
        float4 four = lnv_param[(uint)k / 4u];   // a component is not picked by a variable: some GLES drivers read 0 then
        float2 two = (((uint)k & 2u) != 0u) ? four.zw : four.xy;
        sum += ((((uint)k & 1u) != 0u) ? two.y : two.x) * (n.rgb + here * (1.0 - n.a));
    }
    here *= lnv_f_size_.w;   // 1: colours may lie outside of 0..1 (RFC-0055 §6). They do not get further outside than they were
    sum = clamp(sum, min(here.r, min(here.g, min(here.b, 0.0))), max(here.r, max(here.g, max(here.b, 1.0))));
    return float4(sum * c.a, c.a);
}
