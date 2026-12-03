// hello-quad: a colored quad turned by an angle and kept square in any window shape.
// SPDX-License-Identifier: MIT
//
// Compiled by tools/shaderc into generated/quad.h (DXBC, SPIR-V, MSL); vertex inputs use
// TEXCOORD<location>, as shaderc requires. Regenerate from the repository root:
//   python tools/shaderc/shaderc.py examples/hello-quad/shaders/quad.shader.json --out examples/hello-quad/shaders/generated

cbuffer Params : register(b0)
{
    float4 xform;   // x: cos(angle), y: sin(angle), z: height / width (keeps the quad square)
};

struct VSIn {
    float2 pos : TEXCOORD0;
    float4 color : TEXCOORD1;
};

struct VSOut {
    float4 pos : SV_Position;
    float4 color : TEXCOORD0;
};

VSOut vs_main(VSIn i)
{
    VSOut o;
    float2 p = float2(i.pos.x * xform.x - i.pos.y * xform.y, i.pos.x * xform.y + i.pos.y * xform.x);
    o.pos = float4(p.x * xform.z, p.y, 0.0, 1.0);
    o.color = i.color;
    return o;
}

float4 ps_main(VSOut i) : SV_Target
{
    return i.color;
}
