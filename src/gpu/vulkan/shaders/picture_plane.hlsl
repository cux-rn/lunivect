/* One plane of a decoded picture whose layout only the driver knows (an "external format" of an Android hardware buffer, RFC-0019 §2.4),
 * copied into an ordinary texture. The sampler belongs to the pipeline and leaves the numbers as they are stored: red is Cr, green Y, blue Cb.
 * Compiled by tools/shaderc/picture_plane.py; Vulkan only.
 * SPDX-License-Identifier: MIT */
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] Texture2D<float4> g_picture;
[[vk::combinedImageSampler]] [[vk::binding(0, 0)]] SamplerState g_nearest;

struct Copy {
    float2 scale, offset;   /* from the pixel that is drawn to the place in the picture, 0 to 1 */
    float level;            /* ten bits are stored in the upper bits of sixteen, as in P010 */
    float chroma;           /* 1: Cb and Cr; 0: Y */
};
[[vk::push_constant]] Copy g_copy;

float4 vs_main(uint id : SV_VertexID) : SV_Position
{
    return float4(float((id << 1) & 2) * 2.0f - 1.0f, float(id & 2) * 2.0f - 1.0f, 0.0f, 1.0f);
}

float4 fs_main(float4 at : SV_Position) : SV_Target0
{
    float4 v = g_picture.SampleLevel(g_nearest, at.xy * g_copy.scale + g_copy.offset, 0.0f);
    return float4((g_copy.chroma > 0.5f ? v.br : float2(v.g, 0.0f)) * g_copy.level, 0.0f, 1.0f);
}
