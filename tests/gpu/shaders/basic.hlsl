// Test shaders for the GPU backends and the Golden scenes.
// SPDX-License-Identifier: MIT
//
// Vertex inputs use TEXCOORD<location> (shaderc enforces it). Registers are the flat slots the
// D3D11 backend binds; groups and bindings are listed in basic.shader.json.

cbuffer Params : register(b0)
{
    float4 color;    // solid color, or a tint multiplied with the texture
    float4 offset;   // xy: position offset in NDC
};

Texture2D tex : register(t0);
SamplerState smp : register(s0);

struct VSIn {
    float2 pos : TEXCOORD0;
    float2 uv : TEXCOORD1;
};

struct VSOut {
    float4 pos : SV_Position;
    float2 uv : TEXCOORD0;
};

VSOut vs_main(VSIn i)
{
    VSOut o;
    o.pos = float4(i.pos + offset.xy, 0.0, 1.0);
    o.uv = i.uv;
    return o;
}

float4 ps_color(VSOut i) : SV_Target
{
    return color;
}

float4 ps_tex(VSOut i) : SV_Target
{
    return tex.Sample(smp, i.uv);
}

float4 ps_tex_tint(VSOut i) : SV_Target
{
    return tex.Sample(smp, i.uv) * color;
}
