// Lunivect Render3D core shaders: 3D instanced vertex transform, depth-only shadow pass,
// glTF 2.0 Metallic-Roughness PBR (multi-light Forward, split-sum IBL, CSM + 9-tap hardware PCF,
// normal mapping, KHR_texture_transform, alpha modes, unlit, distance fog), and full-screen HDR
// tone mapping (None / Khronos PBR Neutral / ACES / AgX + color grading).
// SPDX-License-Identifier: MIT
//
// All constant buffers use float4 members exclusively for guaranteed D3D / Vulkan / Metal / GLES3
// std140 layout identity and stay strictly within GLES 3.0 limits (single UBO <= 16,384 B).

static const float R3D_PI = 3.14159265358979323846;
static const float R3D_INV_PI = 0.31830988618379067154;

// ---- Group 0: Per-frame uniforms, dynamic lights, CSM shadows & IBL ----------------------------
cbuffer R3dFrameUBO : register(b0)
{
    float4 view_proj_col[4]; // column-major P * V
    float4 camera_pos_time;  // xyz = camera world pos, w = time_sec
    float4 ambient_sky;      // xyz = linear sky ambient, w = env_intensity
    float4 ambient_ground;   // xyz = linear ground ambient, w = active_light_count
    float4 fog_params0;      // xyz = linear fog color, w = fog_mode (0=none, 1=lin, 2=exp, 3=exp2)
    float4 fog_params1;      // x = fog_start, y = fog_end, z = fog_density, w = reverse_z
};

cbuffer R3dLightUBO : register(b1)
{
    // Up to 64 lights * 4 float4s = 4,096 B
    float4 lights[256];
};

cbuffer R3dShadowUBO : register(b5)
{
    float4 csm_vp_col[16];  // 4 cascades * 4 column-major float4s (256 B)
    float4 csm_splits;      // linear view-space split far distances (x=c0, y=c1, z=c2, w=c3)
    float4 csm_params0;     // x = cascade_count (0=off), y = depth_bias, z = normal_bias, w = pcf_step
    float4 csm_params1;     // x = shadow_light_idx (-1=none), y = has_ibl (0/1), z = prefilter_max_mip, w = 0
    float4 csm_cam_fwd;     // xyz = camera world forward, w = 0
};

Texture2DArray tex_csm         : register(t6);
SamplerComparisonState smp_csm : register(s6);
TextureCube tex_ibl_irr        : register(t7);
TextureCube tex_ibl_pref       : register(t8);
Texture2D tex_brdf_lut         : register(t9);
SamplerState smp_ibl           : register(s7);
Texture2D tex_csm_atlas        : register(t10);

// ---- Group 1: Per-material uniforms, 5 PBR textures & 5 samplers -------------------------------
cbuffer R3dMaterialUBO : register(b2)
{
    float4 mat_base_color;     // linear RGBA
    float4 mat_mr_params;      // x = metallic, y = roughness, z = normal_scale, w = occlusion_strength
    float4 mat_emissive_alpha; // xyz = linear HDR emissive, w = alpha_cutoff
    float4 mat_flags;          // x = kind (0=PBR, 1=UNLIT), y = alpha_mode (0=OPQ, 1=MASK, 2=BLEND), z = has_normal_tex, w = double_sided
    float4 mat_uv_select0;     // x = base_uv, y = mr_uv, z = normal_uv, w = occ_uv
    float4 mat_uv_select1;     // x = emissive_uv, y = receive_shadows (0/1), zw = 0
    float4 mat_uv_xform[10];   // 5 slots * 2 float4s: [s*2+0]=(m00,m01,m10,m11), [s*2+1]=(ox,oy,0,0)
};

Texture2D tex_base     : register(t0);
Texture2D tex_mr       : register(t1);
Texture2D tex_normal   : register(t2);
Texture2D tex_occ      : register(t3);
Texture2D tex_emissive : register(t4);

SamplerState smp_base     : register(s0);
SamplerState smp_mr       : register(s1);
SamplerState smp_normal   : register(s2);
SamplerState smp_occ      : register(s3);
SamplerState smp_emissive : register(s4);

// ---- Group 2: Per-batch instanced transforms (VS only, 128 instances * 80 B = 10,240 B) --------
cbuffer R3dInstanceUBO : register(b3)
{
    float4 inst_data[640];
};

// ---- Shadow-pass-only matrix UBO (referenced only by vs_shadow / vs_shadow_skinned) ------------
cbuffer R3dShadowPassUBO : register(b6)
{
    float4 shadow_vp_col[4]; // light cascade P * V
};

// ---- Group 3: Per-skinned-draw joint palette (3x4 rows, 256*48 = 12,288 B <= 16 KiB) & morphs --
cbuffer R3dSkinUBO : register(b7)
{
    float4 skin_rows[768];
};

cbuffer R3dMorphUBO : register(b8)
{
    float4 morph_w0;    // weights 0..3
    float4 morph_w1;    // weights 4..7
    float4 morph_info0; // x = morph_count, y = vertex_count, z = tex_width, w = 0
    float4 morph_info1; // x = has_skin (0/1), y = joint_count, z = 0, w = 0
};

ByteAddressBuffer morph_buf : register(t11);
Texture2D<float4> tex_morph : register(t12);

// ---- Post-process / ToneMap resources (only referenced by vs_fullscreen / ps_tonemap) ----------
cbuffer R3dPostUBO : register(b4)
{
    float4 post0;     // x = tone_map (0..3), y = exposure, z = encode_srgb (0 or 1), w = saturation
    float4 post1;     // x = contrast, yzw = 0
    float4 post_tint; // xyz = linear tint multiplier, w = 0
    float4 post_uv;   // xy = uv_min, zw = uv_size
};

Texture2D tex_hdr    : register(t5);
SamplerState smp_hdr : register(s5);
Texture2D tex_bloom  : register(t13);

// ---- Vertex Shaders ----------------------------------------------------------------------------
struct VSIn
{
    float3 pos     : TEXCOORD0;
    float3 normal  : TEXCOORD1;
    float4 tangent : TEXCOORD2;
    float4 uv01    : TEXCOORD3;
    float4 color   : TEXCOORD4;
};

struct VSOut
{
    float4 clip_pos      : SV_Position;
    float3 world_pos     : TEXCOORD0;
    float3 world_normal  : TEXCOORD1;
    float4 world_tangent : TEXCOORD2;
    float4 uv01          : TEXCOORD3;
    float4 vert_color    : TEXCOORD4;
};

float3 r3d_srgb_to_linear(float3 c)
{
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return lerp(lo, hi, step(0.04045, c));
}

float3 r3d_linear_to_srgb(float3 c)
{
    float3 cl = saturate(c);
    float3 lo = cl * 12.92;
    float3 hi = 1.055 * pow(max(cl, 0.0), 1.0 / 2.4) - 0.055;
    return lerp(lo, hi, step(0.0031308, cl));
}

VSOut vs_main(VSIn i, uint inst_id : SV_InstanceID)
{
    VSOut o;
    uint base = inst_id * 5u;
    float4 c0 = inst_data[base + 0u];
    float4 c1 = inst_data[base + 1u];
    float4 c2 = inst_data[base + 2u];
    float4 c3 = inst_data[base + 3u];
    float4 tint = inst_data[base + 4u];

    float4 wp = c0 * i.pos.x + c1 * i.pos.y + c2 * i.pos.z + c3;
    o.clip_pos = view_proj_col[0] * wp.x
               + view_proj_col[1] * wp.y
               + view_proj_col[2] * wp.z
               + view_proj_col[3] * wp.w;
    o.world_pos = wp.xyz;

    float3 m0 = c0.xyz;
    float3 m1 = c1.xyz;
    float3 m2 = c2.xyz;
    float3 cof0 = cross(m1, m2);
    float3 cof1 = cross(m2, m0);
    float3 cof2 = cross(m0, m1);
    float det = dot(m0, cof0);
    float det_sign = (det < 0.0) ? -1.0 : 1.0;
    float3 wn = cof0 * i.normal.x + cof1 * i.normal.y + cof2 * i.normal.z;
    float wn_len = length(wn);
    o.world_normal = (wn_len > 1e-8) ? (wn * (det_sign / wn_len)) : float3(0.0, 1.0, 0.0);

    float3 wt = m0 * i.tangent.x + m1 * i.tangent.y + m2 * i.tangent.z;
    float wt_len = length(wt);
    o.world_tangent = float4((wt_len > 1e-8) ? (wt / wt_len) : float3(1.0, 0.0, 0.0),
                             i.tangent.w * det_sign);

    o.uv01 = i.uv01;
    o.vert_color = float4(r3d_srgb_to_linear(i.color.rgb), i.color.a) * tint;
    return o;
}

struct ShadowVSIn
{
    float3 pos : TEXCOORD0;
};

float4 vs_shadow(ShadowVSIn i, uint inst_id : SV_InstanceID) : SV_Position
{
    uint base = inst_id * 5u;
    float4 c0 = inst_data[base + 0u];
    float4 c1 = inst_data[base + 1u];
    float4 c2 = inst_data[base + 2u];
    float4 c3 = inst_data[base + 3u];
    float4 wp = c0 * i.pos.x + c1 * i.pos.y + c2 * i.pos.z + c3;
    return shadow_vp_col[0] * wp.x
         + shadow_vp_col[1] * wp.y
         + shadow_vp_col[2] * wp.z
         + shadow_vp_col[3] * wp.w;
}

// ---- Skinned & Morphed Vertex Shaders (Phase 6d, RFC-0024 §2.2 & §2.8) -------------------------
struct SkinnedVSIn
{
    float3 pos       : TEXCOORD0;
    float3 normal    : TEXCOORD1;
    float4 tangent   : TEXCOORD2;
    float4 uv01      : TEXCOORD3;
    float4 color     : TEXCOORD4;
    uint4  joints    : TEXCOORD5;
    float4 weights   : TEXCOORD6;
    uint   vertex_id : TEXCOORD7;
};

struct ShadowSkinnedVSIn
{
    float3 pos       : TEXCOORD0;
    uint4  joints    : TEXCOORD1;
    float4 weights   : TEXCOORD2;
    uint   vertex_id : TEXCOORD3;
};

float r3d_morph_weight(uint t)
{
    if (t == 0u) return morph_w0.x;
    if (t == 1u) return morph_w0.y;
    if (t == 2u) return morph_w0.z;
    if (t == 3u) return morph_w0.w;
    if (t == 4u) return morph_w1.x;
    if (t == 5u) return morph_w1.y;
    if (t == 6u) return morph_w1.z;
    return morph_w1.w;
}

void r3d_apply_skin(uint4 joints, float4 weights, inout float3 pos, inout float3 norm, inout float3 tang,
                    inout float tang_w)
{
    if (morph_info1.x <= 0.5) return;
    uint jmax = (uint)max(morph_info1.y - 1.0, 0.0);
    uint j0 = min(joints.x, jmax);
    uint j1 = min(joints.y, jmax);
    uint j2 = min(joints.z, jmax);
    uint j3 = min(joints.w, jmax);
    float4 w = weights;
    float wsum = w.x + w.y + w.z + w.w;
    w = (wsum > 1e-6) ? (w / wsum) : float4(1.0, 0.0, 0.0, 0.0);

    float4 r0 = skin_rows[j0 * 3u + 0u] * w.x + skin_rows[j1 * 3u + 0u] * w.y
              + skin_rows[j2 * 3u + 0u] * w.z + skin_rows[j3 * 3u + 0u] * w.w;
    float4 r1 = skin_rows[j0 * 3u + 1u] * w.x + skin_rows[j1 * 3u + 1u] * w.y
              + skin_rows[j2 * 3u + 1u] * w.z + skin_rows[j3 * 3u + 1u] * w.w;
    float4 r2 = skin_rows[j0 * 3u + 2u] * w.x + skin_rows[j1 * 3u + 2u] * w.y
              + skin_rows[j2 * 3u + 2u] * w.z + skin_rows[j3 * 3u + 2u] * w.w;

    float4 p4 = float4(pos, 1.0);
    pos = float3(dot(r0, p4), dot(r1, p4), dot(r2, p4));

    /* Cofactor (inverse-transpose) of upper 3x3 for non-uniform joint scales. */
    float3 c0 = float3(r0.x, r1.x, r2.x);
    float3 c1 = float3(r0.y, r1.y, r2.y);
    float3 c2 = float3(r0.z, r1.z, r2.z);
    float3 cof0 = cross(c1, c2);
    float3 cof1 = cross(c2, c0);
    float3 cof2 = cross(c0, c1);
    float det = dot(c0, cof0);
    float det_sign = (det < 0.0) ? -1.0 : 1.0;
    float3 sn = cof0 * norm.x + cof1 * norm.y + cof2 * norm.z;
    float sn_len = length(sn);
    norm = (sn_len > 1e-8) ? (sn * (det_sign / sn_len)) : norm;

    float3 st = float3(dot(r0.xyz, tang), dot(r1.xyz, tang), dot(r2.xyz, tang));
    float st_len = length(st);
    tang = (st_len > 1e-8) ? (st / st_len) : tang;
    /* Flip tangent handedness when blended skin matrix has negative determinant (31#5). */
    tang_w *= det_sign;
}

VSOut r3d_finish_vs_out(float3 pos, float3 norm, float3 tang, float tang_w, float4 uv01, float4 color)
{
    float4 c0 = inst_data[0u];
    float4 c1 = inst_data[1u];
    float4 c2 = inst_data[2u];
    float4 c3 = inst_data[3u];
    float4 tint = inst_data[4u];

    float4 wp = c0 * pos.x + c1 * pos.y + c2 * pos.z + c3;
    VSOut o;
    o.clip_pos = view_proj_col[0] * wp.x
               + view_proj_col[1] * wp.y
               + view_proj_col[2] * wp.z
               + view_proj_col[3] * wp.w;
    o.world_pos = wp.xyz;

    float3 m0 = c0.xyz;
    float3 m1 = c1.xyz;
    float3 m2 = c2.xyz;
    float3 cof0 = cross(m1, m2);
    float3 cof1 = cross(m2, m0);
    float3 cof2 = cross(m0, m1);
    float det = dot(m0, cof0);
    float det_sign = (det < 0.0) ? -1.0 : 1.0;
    float3 wn = cof0 * norm.x + cof1 * norm.y + cof2 * norm.z;
    float wn_len = length(wn);
    o.world_normal = (wn_len > 1e-8) ? (wn * (det_sign / wn_len)) : float3(0.0, 1.0, 0.0);

    float3 wt = m0 * tang.x + m1 * tang.y + m2 * tang.z;
    float wt_len = length(wt);
    o.world_tangent = float4((wt_len > 1e-8) ? (wt / wt_len) : float3(1.0, 0.0, 0.0), tang_w * det_sign);

    o.uv01 = uv01;
    o.vert_color = float4(r3d_srgb_to_linear(color.rgb), color.a) * tint;
    return o;
}

float4 r3d_finish_shadow_pos(float3 pos)
{
    float4 c0 = inst_data[0u];
    float4 c1 = inst_data[1u];
    float4 c2 = inst_data[2u];
    float4 c3 = inst_data[3u];
    float4 wp = c0 * pos.x + c1 * pos.y + c2 * pos.z + c3;
    return shadow_vp_col[0] * wp.x
         + shadow_vp_col[1] * wp.y
         + shadow_vp_col[2] * wp.z
         + shadow_vp_col[3] * wp.w;
}

VSOut vs_skinned(SkinnedVSIn i)
{
    float3 pos = i.pos;
    float3 norm = i.normal;
    float3 tang = i.tangent.xyz;
    uint mcount = (uint)(morph_info0.x + 0.5);
    uint vcount = (uint)(morph_info0.y + 0.5);
    if (mcount > 0u && vcount > 0u)
    {
        [unroll]
        for (uint t = 0u; t < 8u; ++t)
        {
            if (t < mcount)
            {
                float mw = r3d_morph_weight(t);
                if (abs(mw) > 1e-6)
                {
                    uint boff = ((t * vcount) + i.vertex_id) * 48u;
                    float3 dp = asfloat(morph_buf.Load4(boff + 0u)).xyz;
                    float3 dn = asfloat(morph_buf.Load4(boff + 16u)).xyz;
                    float3 dt = asfloat(morph_buf.Load4(boff + 32u)).xyz;
                    pos += dp * mw;
                    norm += dn * mw;
                    tang += dt * mw;
                }
            }
        }
        float nlen = length(norm);
        if (nlen > 1e-8) norm /= nlen;
        float tlen = length(tang);
        if (tlen > 1e-8) tang /= tlen;
    }
    float tang_w = i.tangent.w;
    r3d_apply_skin(i.joints, i.weights, pos, norm, tang, tang_w);
    return r3d_finish_vs_out(pos, norm, tang, tang_w, i.uv01, i.color);
}

VSOut vs_skinned_tex(SkinnedVSIn i)
{
    float3 pos = i.pos;
    float3 norm = i.normal;
    float3 tang = i.tangent.xyz;
    uint mcount = (uint)(morph_info0.x + 0.5);
    uint vcount = (uint)(morph_info0.y + 0.5);
    uint tw = max((uint)(morph_info0.z + 0.5), 1u);
    if (mcount > 0u && vcount > 0u)
    {
        [unroll]
        for (uint t = 0u; t < 8u; ++t)
        {
            if (t < mcount)
            {
                float mw = r3d_morph_weight(t);
                if (abs(mw) > 1e-6)
                {
                    uint idx0 = ((t * vcount) + i.vertex_id) * 3u;
                    uint idx1 = idx0 + 1u;
                    uint idx2 = idx0 + 2u;
                    float3 dp = tex_morph.Load(int3((int)(idx0 % tw), (int)(idx0 / tw), 0)).xyz;
                    float3 dn = tex_morph.Load(int3((int)(idx1 % tw), (int)(idx1 / tw), 0)).xyz;
                    float3 dt = tex_morph.Load(int3((int)(idx2 % tw), (int)(idx2 / tw), 0)).xyz;
                    pos += dp * mw;
                    norm += dn * mw;
                    tang += dt * mw;
                }
            }
        }
        float nlen = length(norm);
        if (nlen > 1e-8) norm /= nlen;
        float tlen = length(tang);
        if (tlen > 1e-8) tang /= tlen;
    }
    float tang_w = i.tangent.w;
    r3d_apply_skin(i.joints, i.weights, pos, norm, tang, tang_w);
    return r3d_finish_vs_out(pos, norm, tang, tang_w, i.uv01, i.color);
}

float4 vs_shadow_skinned(ShadowSkinnedVSIn i) : SV_Position
{
    float3 pos = i.pos;
    float3 dummy_n = float3(0.0, 1.0, 0.0);
    float3 dummy_t = float3(1.0, 0.0, 0.0);
    uint mcount = (uint)(morph_info0.x + 0.5);
    uint vcount = (uint)(morph_info0.y + 0.5);
    if (mcount > 0u && vcount > 0u)
    {
        [unroll]
        for (uint t = 0u; t < 8u; ++t)
        {
            if (t < mcount)
            {
                float mw = r3d_morph_weight(t);
                if (abs(mw) > 1e-6)
                {
                    uint boff = ((t * vcount) + i.vertex_id) * 48u;
                    pos += asfloat(morph_buf.Load4(boff)).xyz * mw;
                }
            }
        }
    }
    float dummy_tw = 1.0;
    r3d_apply_skin(i.joints, i.weights, pos, dummy_n, dummy_t, dummy_tw);
    return r3d_finish_shadow_pos(pos);
}

float4 vs_shadow_skinned_tex(ShadowSkinnedVSIn i) : SV_Position
{
    float3 pos = i.pos;
    float3 dummy_n = float3(0.0, 1.0, 0.0);
    float3 dummy_t = float3(1.0, 0.0, 0.0);
    uint mcount = (uint)(morph_info0.x + 0.5);
    uint vcount = (uint)(morph_info0.y + 0.5);
    uint tw = max((uint)(morph_info0.z + 0.5), 1u);
    if (mcount > 0u && vcount > 0u)
    {
        [unroll]
        for (uint t = 0u; t < 8u; ++t)
        {
            if (t < mcount)
            {
                float mw = r3d_morph_weight(t);
                if (abs(mw) > 1e-6)
                {
                    uint idx0 = ((t * vcount) + i.vertex_id) * 3u;
                    pos += tex_morph.Load(int3((int)(idx0 % tw), (int)(idx0 / tw), 0)).xyz * mw;
                }
            }
        }
    }
    float dummy_tw = 1.0;
    r3d_apply_skin(i.joints, i.weights, pos, dummy_n, dummy_t, dummy_tw);
    return r3d_finish_shadow_pos(pos);
}

// ---- Fragment Shader (glTF 2.0 PBR, Split-Sum IBL, CSM + 9-tap PCF & Unlit) --------------------
float2 r3d_xform_uv(float4 uv01, float uv_set, uint slot)
{
    float2 uv = (uv_set > 0.5) ? uv01.zw : uv01.xy;
    float4 m = mat_uv_xform[slot * 2u + 0u];
    float4 t = mat_uv_xform[slot * 2u + 1u];
    return float2(m.x * uv.x + m.y * uv.y + t.x,
                  m.z * uv.x + m.w * uv.y + t.y);
}

float r3d_d_ggx(float NoH, float a)
{
    float a2 = a * a;
    float d = (NoH * a2 - NoH) * NoH + 1.0;
    return a2 / (R3D_PI * max(d * d, 1e-7));
}

float r3d_v_smith_ggx(float NoV, float NoL, float a)
{
    float a2 = a * a;
    float ggxv = NoL * sqrt(NoV * NoV * (1.0 - a2) + a2);
    float ggxl = NoV * sqrt(NoL * NoL * (1.0 - a2) + a2);
    return 0.5 / max(ggxv + ggxl, 1e-5);
}

float3 r3d_f_schlick(float VoH, float3 f0)
{
    float f = pow(saturate(1.0 - VoH), 5.0);
    return f0 + (1.0 - f0) * f;
}

float3 r3d_eval_brdf(float3 N, float3 V, float3 L, float3 albedo, float metallic, float roughness)
{
    float NoL = saturate(dot(N, L));
    if (NoL <= 0.0) return float3(0.0, 0.0, 0.0);
    float NoV = max(dot(N, V), 1e-4);
    float3 h_sum = V + L;
    float h_len2 = dot(h_sum, h_sum);
    float3 H = (h_len2 > 1e-10) ? (h_sum * rsqrt(h_len2)) : N;
    float NoH = saturate(dot(N, H));
    float VoH = saturate(dot(V, H));

    float a = max(roughness * roughness, 0.002);
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), albedo, metallic);
    float3 F = r3d_f_schlick(VoH, f0);
    float D = r3d_d_ggx(NoH, a);
    float Vis = r3d_v_smith_ggx(NoV, NoL, a);

    /* Guard degenerate V == -L so normalize(0) never injects NaN into HDR/Bloom (31#4). */
    float3 specular = (h_len2 > 1e-10) ? ((D * Vis) * F) : float3(0.0, 0.0, 0.0);
    float3 kD = (1.0 - F) * (1.0 - metallic);
    float3 diffuse = kD * albedo * R3D_INV_PI;
    return (diffuse + specular) * NoL;
}

float r3d_eval_csm_shadow(float3 world_pos, float3 N)
{
    int count = (int)(csm_params0.x + 0.5);
    if (count <= 0) return 1.0;

    float view_depth = dot(world_pos - camera_pos_time.xyz, csm_cam_fwd.xyz);
    /* Unused split slots are initialized to far_d, so csm_splits.w applies for any cascade count (31#6). */
    if (view_depth > csm_splits.w) return 1.0;
    int ci = count - 1;
    if (view_depth <= csm_splits.x) ci = 0;
    else if (count > 1 && view_depth <= csm_splits.y) ci = 1;
    else if (count > 2 && view_depth <= csm_splits.z) ci = 2;
    else if (count > 3 && view_depth <= csm_splits.w) ci = 3;

    float3 biased_pos = world_pos + N * csm_params0.z;
    int base = ci * 4;
    float4 lc = csm_vp_col[base + 0] * biased_pos.x
              + csm_vp_col[base + 1] * biased_pos.y
              + csm_vp_col[base + 2] * biased_pos.z
              + csm_vp_col[base + 3];
    float3 ndc = lc.xyz / max(lc.w, 1e-6);
    float2 suv = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    float cmp_z = ndc.z - csm_params0.y;

    if (suv.x < 0.0 || suv.x > 1.0 || suv.y < 0.0 || suv.y > 1.0 || cmp_z < 0.0 || cmp_z > 1.0)
    {
        return 1.0;
    }

    float step_uv = csm_params0.w;
    bool use_atlas = (csm_params1.w > 0.5);
    float tile_ox = (ci == 1 || ci == 3) ? 0.5 : 0.0;
    float tile_oy = (ci >= 2) ? 0.5 : 0.0;
    float pad = max(step_uv * 0.5, 0.0005);
    float sum = 0.0;
    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            float2 uv_tap = suv + float2((float)ox, (float)oy) * step_uv;
            if (use_atlas)
            {
                float2 clamped = clamp(uv_tap, float2(pad, pad), float2(1.0 - pad, 1.0 - pad));
                float2 atlas_uv = float2(tile_ox, tile_oy) + clamped * 0.5;
                sum += tex_csm_atlas.SampleCmpLevelZero(smp_csm, atlas_uv, cmp_z);
            }
            else
            {
                sum += tex_csm.SampleCmpLevelZero(smp_csm, float3(uv_tap, (float)ci), cmp_z);
            }
        }
    }
    return sum * (1.0 / 9.0);
}

float3 r3d_apply_fog(float3 color, float3 world_pos)
{
    int mode = (int)(fog_params0.w + 0.5);
    if (mode == 0) return color;
    float dist = length(world_pos - camera_pos_time.xyz);
    float factor = 1.0;
    if (mode == 1)
    {
        float denom = max(fog_params1.y - fog_params1.x, 1e-4);
        factor = saturate((fog_params1.y - dist) / denom);
    }
    else if (mode == 2)
    {
        factor = exp(-fog_params1.z * dist);
    }
    else
    {
        float x = fog_params1.z * dist;
        factor = exp(-(x * x));
    }
    return lerp(fog_params0.xyz, color, saturate(factor));
}

float4 ps_pbr(VSOut i, bool is_front_face : SV_IsFrontFace) : SV_Target
{
    float2 uv_base = r3d_xform_uv(i.uv01, mat_uv_select0.x, 0u);
    float4 base_sample = tex_base.Sample(smp_base, uv_base);
    float4 base_col = base_sample * mat_base_color * i.vert_color;

    int alpha_mode = (int)(mat_flags.y + 0.5);
    if (alpha_mode == 1 && base_col.a < mat_emissive_alpha.w)
    {
        discard;
    }
    float out_alpha = (alpha_mode == 2) ? base_col.a : 1.0;

    int mat_kind = (int)(mat_flags.x + 0.5);
    if (mat_kind == 1)
    {
        float3 col = r3d_apply_fog(base_col.rgb, i.world_pos);
        return float4(col, out_alpha);
    }

    float2 uv_mr = r3d_xform_uv(i.uv01, mat_uv_select0.y, 1u);
    float4 mr_sample = tex_mr.Sample(smp_mr, uv_mr);
    float metallic = saturate(mat_mr_params.x * mr_sample.b);
    float roughness = clamp(mat_mr_params.y * mr_sample.g, 0.045, 1.0);

    float3 to_cam = camera_pos_time.xyz - i.world_pos;
    float v_len2 = dot(to_cam, to_cam);
    float3 V = (v_len2 > 1e-12) ? (to_cam * rsqrt(v_len2)) : float3(0.0, 0.0, 1.0);

    /* Guard degenerate interpolated normals (e.g. opposite vertex normals, KI-376) so normalize(0) never makes NaN. */
    float n_len2 = dot(i.world_normal, i.world_normal);
    float3 geom_n;
    if (n_len2 > 1e-12)
    {
        geom_n = i.world_normal * rsqrt(n_len2);
        if (!is_front_face && mat_flags.w > 0.5)
        {
            geom_n = -geom_n;
        }
    }
    else
    {
        geom_n = V;
    }
    float3 N = geom_n;
    if (mat_flags.z > 0.5)
    {
        float2 uv_norm = r3d_xform_uv(i.uv01, mat_uv_select0.z, 2u);
        float3 map_n = tex_normal.Sample(smp_normal, uv_norm).xyz * 2.0 - 1.0;
        map_n.xy *= mat_mr_params.z;
        float3 t_orth = i.world_tangent.xyz - N * dot(N, i.world_tangent.xyz);
        float t_len2 = dot(t_orth, t_orth);
        /* Skip normal perturbation when tangent is collinear/degenerate to prevent NaN (31#4). */
        if (t_len2 > 1e-10)
        {
            float3 T = t_orth * rsqrt(t_len2);
            float3 B = cross(N, T) * i.world_tangent.w;
            float3 n_pert = T * map_n.x + B * map_n.y + N * map_n.z;
            float np_len2 = dot(n_pert, n_pert);
            if (np_len2 > 1e-10) N = n_pert * rsqrt(np_len2);
        }
    }

    float shadow_vis = 1.0;
    int shadow_li = (int)floor(csm_params1.x + 0.5);
    if (shadow_li >= 0 && mat_uv_select1.y > 0.5)
    {
        shadow_vis = r3d_eval_csm_shadow(i.world_pos, geom_n);
    }

    float3 Lo = float3(0.0, 0.0, 0.0);
    int light_count = (int)(ambient_ground.w + 0.5);
    [loop]
    for (int li = 0; li < light_count; ++li)
    {
        float4 l0 = lights[li * 4 + 0];
        float4 l1 = lights[li * 4 + 1];
        float4 l2 = lights[li * 4 + 2];
        float4 l3 = lights[li * 4 + 3];
        int lkind = (int)(l0.w + 0.5);

        float3 L;
        float atten = 1.0;
        if (lkind == 0)
        {
            L = normalize(-l1.xyz);
            if (li == shadow_li) atten = shadow_vis;
        }
        else
        {
            float3 to_light = l0.xyz - i.world_pos;
            float dist_sq = dot(to_light, to_light);
            float dist = sqrt(max(dist_sq, 1e-8));
            L = to_light / dist;

            atten = 1.0 / max(dist_sq, 1e-4);
            if (l1.w > 0.0)
            {
                float ratio = dist / l1.w;
                float r2 = ratio * ratio;
                float w = saturate(1.0 - r2 * r2);
                atten *= w * w;
            }
            if (lkind == 2)
            {
                float cd = dot(normalize(l1.xyz), -L);
                float cos_inner = l2.w;
                float cos_outer = l3.x;
                float spot = saturate((cd - cos_outer) / max(cos_inner - cos_outer, 1e-4));
                atten *= spot * spot;
            }
        }
        if (atten > 0.0)
        {
            Lo += r3d_eval_brdf(N, V, L, base_col.rgb, metallic, roughness) * (l2.rgb * atten);
        }
    }

    // Indirect / IBL lighting (split-sum IBL when env valid, else neutral hemisphere ambient)
    float2 uv_occ = r3d_xform_uv(i.uv01, mat_uv_select0.w, 3u);
    float ao_sample = tex_occ.Sample(smp_occ, uv_occ).r;
    float ao = lerp(1.0, ao_sample, saturate(mat_mr_params.w));
    float3 f0 = lerp(float3(0.04, 0.04, 0.04), base_col.rgb, metallic);
    float3 indirect;
    if (csm_params1.y > 0.5)
    {
        float NoV = max(dot(N, V), 1e-4);
        float3 R = reflect(-V, N);
        float2 brdf = tex_brdf_lut.Sample(smp_ibl, float2(NoV, roughness)).rg;
        float3 irr = tex_ibl_irr.Sample(smp_ibl, N).rgb;
        float3 pref = tex_ibl_pref.SampleLevel(smp_ibl, R, roughness * csm_params1.z).rgb;
        float3 kS = f0 + (max(float3(1.0 - roughness, 1.0 - roughness, 1.0 - roughness), f0) - f0) *
                         pow(saturate(1.0 - NoV), 5.0);
        float3 kD = (1.0 - kS) * (1.0 - metallic);
        float3 ibl_diff = kD * base_col.rgb * irr;
        float3 ibl_spec = pref * (f0 * brdf.x + brdf.y);
        indirect = (ibl_diff + ibl_spec) * (ambient_sky.w * ao);
    }
    else
    {
        float3 hemi = lerp(ambient_ground.rgb, ambient_sky.rgb, N.y * 0.5 + 0.5) * ambient_sky.w;
        float3 amb_diffuse = (1.0 - metallic) * base_col.rgb * hemi * ao;
        float3 amb_spec = f0 * hemi * (1.0 - roughness * 0.7) * ao * 0.35;
        indirect = amb_diffuse + amb_spec;
    }

    float2 uv_em = r3d_xform_uv(i.uv01, mat_uv_select1.x, 4u);
    float3 emissive = tex_emissive.Sample(smp_emissive, uv_em).rgb * mat_emissive_alpha.rgb;

    float3 color = Lo + indirect + emissive;
    color = r3d_apply_fog(color, i.world_pos);
    return float4(color, out_alpha);
}

// ---- Full-screen HDR Tone Mapping & Color Grading ----------------------------------------------
struct PostVSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

PostVSOut vs_fullscreen(uint vid : SV_VertexID)
{
    PostVSOut o;
    float2 uv = float2((vid == 2u) ? 2.0 : 0.0, (vid == 1u) ? 2.0 : 0.0);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = post_uv.xy + uv * post_uv.zw;
    return o;
}

float3 r3d_tonemap_neutral(float3 color)
{
    const float start_compression = 0.8 - 0.04;
    const float desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = (x < 0.08) ? (x - 6.25 * x * x) : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < start_compression) return color;
    float d = 1.0 - start_compression;
    float new_peak = 1.0 - d * d / (peak + d - start_compression);
    color *= new_peak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);
    return lerp(color, float3(new_peak, new_peak, new_peak), g);
}

float3 r3d_tonemap_aces(float3 x)
{
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

float3 r3d_tonemap_agx(float3 val)
{
    const float3x3 agx_mat = float3x3(
        0.842479062253094,  0.0784335999999992, 0.0792237451477643,
        0.0423282422610123, 0.878468636469772,  0.0791661274605434,
        0.0423756549057051, 0.0784336,          0.879142973793104);
    const float3x3 agx_mat_inv = float3x3(
         1.19687900512017,   -0.0980208811401368, -0.0990297440797205,
        -0.0528968517574562,  1.15190312990417,   -0.0989611768448433,
        -0.0529716355144438, -0.0980434501171241,  1.15107367264116);
    float3 x = mul(agx_mat, max(val, 1e-6));
    x = clamp(log2(x), -12.47393, 4.026069);
    x = (x + 12.47393) / (4.026069 + 12.47393);
    float3 x2 = x * x;
    float3 x4 = x2 * x2;
    float3 y = +15.5 * x4 * x2 - 40.14 * x4 * x + 31.96 * x4 - 6.868 * x2 * x + 0.4298 * x2 + 0.1191 * x - 0.00232;
    y = mul(agx_mat_inv, y);
    return pow(saturate(y), 2.2);
}

// From linear light to what the target holds, except the encoding of an _SRGB format.
float3 r3d_grade(float3 col)
{
    int tm = (int)(post0.x + 0.5);
    if (tm == 1)
    {
        col = r3d_tonemap_neutral(col);
    }
    else if (tm == 2)
    {
        col = r3d_tonemap_aces(col);
    }
    else if (tm == 3)
    {
        col = r3d_tonemap_agx(col);
    }
    else
    {
        col = saturate(col);
    }

    col *= post_tint.rgb;
    col = saturate((col - 0.5) * post1.x + 0.5);
    float luma = dot(col, float3(0.2126, 0.7152, 0.0722));
    col = saturate(lerp(float3(luma, luma, luma), col, post0.w));

    if (post0.z > 0.5)
    {
        col = r3d_linear_to_srgb(col);
    }
    return col;
}

float4 ps_tonemap(PostVSOut i) : SV_Target
{
    float4 hdr = tex_hdr.Sample(smp_hdr, i.uv);
    float3 bloom = (post1.y > 0.0) ? (tex_bloom.Sample(smp_hdr, i.uv).rgb * post1.y) : float3(0.0, 0.0, 0.0);
    float a = saturate(hdr.a);
    float3 body = max(hdr.rgb, 0.0);
    // The picture is premultiplied. Tone mapping is not linear, so it is for the colour itself; the glow over what is transparent is
    // light that is added there. A loop, so that r3d_grade is in the shader once: the colour, then the glow, then black.
    bool see_through = a < 0.998;
    if (see_through) body /= max(a, 1e-4);
    float3 light = (body + max(bloom, 0.0)) * post0.y;
    float3 col = float3(0.0, 0.0, 0.0);
    float3 glow = float3(0.0, 0.0, 0.0);
    int rounds = (see_through && post1.y > 0.0) ? 3 : 1;
    [loop] for (int k = 0; k < rounds; ++k)
    {
        float3 g = r3d_grade(light);
        if (k == 0)
        {
            col = g;
            light = max(bloom, 0.0) * post0.y;
        }
        else if (k == 1)
        {
            glow = g;
            light = float3(0.0, 0.0, 0.0);
        }
        else
        {
            glow = max(glow - g, 0.0);
        }
    }
    if (see_through) col = min(col * a + glow * (1.0 - a), 1.0);
    return float4(col, a);
}
