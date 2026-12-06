// Test custom fragment shader for Render2D (T2-R2D-02, RFC-0007 §7).
// SPDX-License-Identifier: MIT
//
// Exercises LnvCustomUniforms (register b1), LnvCustomInput (uv, size, time),
// and lnv_tex0 + lnv_sampler, returning sRGB-encoded premultiplied RGBA.

cbuffer LnvCustomUniforms : register(b1)
{
    float4 tint;    // premultiplied tint color
    float4 params;  // (tex_mix, wave_amp, aspect_scale, alpha_mul)
};

float4 lnv_custom(LnvCustomInput i)
{
    float wave = 0.5 + 0.5 * sin((i.uv.x * 6.2831853 + i.time) * max(params.y, 1.0));
    float2 aspect = i.size / max(min(i.size.x, i.size.y), 1.0);
    float ring = saturate(1.0 - length((i.uv - 0.5) * aspect * max(params.z, 1.0)));
    float4 proc_col = float4(tint.rgb * (0.4 + 0.6 * wave) + float3(0.0, 0.25 * ring, 0.35 * i.uv.y), 1.0);
    float4 tex_col = lnv_tex0.Sample(lnv_sampler, i.uv);
    float4 blended = lerp(proc_col, tex_col, saturate(params.x));
    float a = saturate(blended.a * params.w);
    return float4(saturate(blended.rgb) * a, a);
}
