// Lunivect Render3D Phase 6e shaders: HDR Bloom (extract + separable 9-tap blur),
// FXAA / SMAA post-tonemap anti-aliasing, GPU compute 3D particle simulation,
// and dual-path (CPU UBO batch / GPU storage buffer) camera-facing 3D particle billboards.
// SPDX-License-Identifier: MIT

// ---- Post-Processing Uniforms & Resources ------------------------------------------------------
cbuffer R3dPpUBO : register(b0)
{
    float4 pp_p0; // extract: (texel_x, texel_y, threshold, knee); blur: (step_x, step_y, 0, 0); aa: (texel_x, texel_y, mode, decode_srgb)
    float4 pp_uv; // xy = uv_min, zw = uv_size
};

Texture2D tex_pp_src : register(t0);
SamplerState smp_pp  : register(s0);

struct PpVSOut
{
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

PpVSOut vs_pp_tri(uint vid : SV_VertexID)
{
    PpVSOut o;
    float2 uv = float2((vid == 2u) ? 2.0 : 0.0, (vid == 1u) ? 2.0 : 0.0);
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    o.uv = pp_uv.xy + uv * pp_uv.zw;
    return o;
}

float4 ps_bloom_extract(PpVSOut i) : SV_Target
{
    float2 h = pp_p0.xy * 0.5;
    float3 c0 = tex_pp_src.Sample(smp_pp, i.uv + float2(-h.x, -h.y)).rgb;
    float3 c1 = tex_pp_src.Sample(smp_pp, i.uv + float2( h.x, -h.y)).rgb;
    float3 c2 = tex_pp_src.Sample(smp_pp, i.uv + float2(-h.x,  h.y)).rgb;
    float3 c3 = tex_pp_src.Sample(smp_pp, i.uv + float2( h.x,  h.y)).rgb;
    float3 c = max((c0 + c1 + c2 + c3) * 0.25, 0.0);

    float br = max(c.r, max(c.g, c.b));
    float thresh = max(pp_p0.z, 0.0);
    float knee = max(pp_p0.w, 1e-4);
    float soft = clamp(br - thresh + knee, 0.0, 2.0 * knee);
    soft = (soft * soft) / (4.0 * knee + 1e-5);
    float contrib = max(soft, br - thresh) / max(br, 1e-5);
    return float4(c * max(contrib, 0.0), 1.0);
}

float4 ps_bloom_blur(PpVSOut i) : SV_Target
{
    static const float w0 = 0.227027;
    static const float w1 = 0.1945946;
    static const float w2 = 0.1216216;
    static const float w3 = 0.054054;
    static const float w4 = 0.016216;
    float2 step_uv = pp_p0.xy;
    float3 acc = tex_pp_src.Sample(smp_pp, i.uv).rgb * w0;
    acc += tex_pp_src.Sample(smp_pp, i.uv + step_uv * 1.0).rgb * w1;
    acc += tex_pp_src.Sample(smp_pp, i.uv - step_uv * 1.0).rgb * w1;
    acc += tex_pp_src.Sample(smp_pp, i.uv + step_uv * 2.0).rgb * w2;
    acc += tex_pp_src.Sample(smp_pp, i.uv - step_uv * 2.0).rgb * w2;
    acc += tex_pp_src.Sample(smp_pp, i.uv + step_uv * 3.0).rgb * w3;
    acc += tex_pp_src.Sample(smp_pp, i.uv - step_uv * 3.0).rgb * w3;
    acc += tex_pp_src.Sample(smp_pp, i.uv + step_uv * 4.0).rgb * w4;
    acc += tex_pp_src.Sample(smp_pp, i.uv - step_uv * 4.0).rgb * w4;
    return float4(acc, 1.0);
}

float pp_luma(float3 c)
{
    return dot(c, float3(0.299, 0.587, 0.114));
}

float3 pp_srgb_to_linear(float3 c)
{
    float3 lo = c / 12.92;
    float3 hi = pow(max((c + 0.055) / 1.055, 0.0), 2.4);
    return lerp(lo, hi, step(0.04045, c));
}

float4 ps_aa(PpVSOut i) : SV_Target
{
    float2 t = pp_p0.xy;
    float4 cM = tex_pp_src.Sample(smp_pp, i.uv);
    float3 cN = tex_pp_src.Sample(smp_pp, i.uv + float2( 0.0, -t.y)).rgb;
    float3 cS = tex_pp_src.Sample(smp_pp, i.uv + float2( 0.0,  t.y)).rgb;
    float3 cW = tex_pp_src.Sample(smp_pp, i.uv + float2(-t.x,  0.0)).rgb;
    float3 cE = tex_pp_src.Sample(smp_pp, i.uv + float2( t.x,  0.0)).rgb;

    float lM = pp_luma(cM.rgb);
    float lN = pp_luma(cN);
    float lS = pp_luma(cS);
    float lW = pp_luma(cW);
    float lE = pp_luma(cE);
    float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
    float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
    float lRange = lMax - lMin;

    float4 out_col = cM;
    if (lRange >= max(0.0312, lMax * 0.125))
    {
        float3 cNW = tex_pp_src.Sample(smp_pp, i.uv + float2(-t.x, -t.y)).rgb;
        float3 cNE = tex_pp_src.Sample(smp_pp, i.uv + float2( t.x, -t.y)).rgb;
        float3 cSW = tex_pp_src.Sample(smp_pp, i.uv + float2(-t.x,  t.y)).rgb;
        float3 cSE = tex_pp_src.Sample(smp_pp, i.uv + float2( t.x,  t.y)).rgb;
        float lNW = pp_luma(cNW);
        float lNE = pp_luma(cNE);
        float lSW = pp_luma(cSW);
        float lSE = pp_luma(cSE);

        float edge_h = abs((lNW + lNE) - 2.0 * lN) + 2.0 * abs((lW + lE) - 2.0 * lM) + abs((lSW + lSE) - 2.0 * lS);
        float edge_v = abs((lNW + lSW) - 2.0 * lW) + 2.0 * abs((lN + lS) - 2.0 * lM) + abs((lNE + lSE) - 2.0 * lE);
        bool is_horiz = (edge_h >= edge_v);

        float grad_pos = is_horiz ? abs(lS - lM) : abs(lE - lM);
        float grad_neg = is_horiz ? abs(lN - lM) : abs(lW - lM);
        float step_sign = (grad_pos >= grad_neg) ? 1.0 : -1.0;
        float2 perp = is_horiz ? float2(0.0, t.y * step_sign) : float2(t.x * step_sign, 0.0);

        float lAvg = (2.0 * (lN + lS + lW + lE) + (lNW + lNE + lSW + lSE)) * (1.0 / 12.0);
        float sub = saturate(abs(lAvg - lM) / max(lRange, 1e-4));
        float sub_blend = (-2.0 * sub + 3.0) * (sub * sub);
        float blend = sub_blend * sub_blend * 0.75;

        out_col = tex_pp_src.Sample(smp_pp, i.uv + perp * blend);
    }

    if (pp_p0.w > 0.5)
    {
        // Premultiplied, and the curve is for the colour itself.
        float a = (out_col.a < 0.998) ? max(out_col.a, 1e-4) : 1.0;
        out_col.rgb = pp_srgb_to_linear(out_col.rgb / a) * a;
    }
    return out_col;
}

// ---- 3D Particle System (Phase 6e: Compute Simulation + Dual-Path Instanced Billboards) --------
cbuffer R3dPartStepUBO : register(b1)
{
    float4 pstep0;      // x = dt_sec, y = max_particles, z = spawn_start, w = spawn_count
    float4 pstep1;      // x = rng_seed, y = life_min, z = life_max, w = size_start
    float4 pstep2;        // x = size_end, y = spawn_batch_count, zw = 0
    float4 pgravity;      // xyz = gravity
    float4 pvel_min;      // xyz = initial_velocity_min
    float4 pvel_max;      // xyz = initial_velocity_max
    float4 pcol_start;    // linear RGBA
    float4 pcol_end;      // linear RGBA
    float4 pbatch_end[2]; // cumulative end offsets for up to 8 per-frame spawn batches
    float4 pbatch_dt[2];  // dt_after integrated for each per-frame spawn batch
};

RWByteAddressBuffer part_rw : register(u0);

uint r3d_hash_u32(uint x)
{
    x = (x ^ 61u) ^ (x >> 16u);
    x *= 9u;
    x = x ^ (x >> 4u);
    x *= 0x27d4eb2du;
    x = x ^ (x >> 15u);
    return x;
}

float r3d_rand01(inout uint state)
{
    state = r3d_hash_u32(state);
    return (float)(state & 0x00ffffffu) * (1.0 / 16777216.0);
}

[numthreads(64, 1, 1)]
void cs_particle_step(uint3 tid_v : SV_DispatchThreadID)
{
    uint tid = tid_v.x;
    uint max_p = (uint)(pstep0.y + 0.5);
    if (tid >= max_p) return;

    uint boff = tid * 64u;
    uint spawn_start = (uint)(pstep0.z + 0.5);
    uint spawn_count = (uint)(pstep0.w + 0.5);
    uint dist = (tid + max_p - (spawn_start % max_p)) % max_p;

    float4 pos_age;
    float4 vel_life;
    float4 col;
    float4 size_seed;

    float dt_step = max(pstep0.x, 0.0);
    if (spawn_count > 0u && dist < spawn_count)
    {
        uint rng = r3d_hash_u32(tid ^ ((uint)(pstep1.x + 0.5) * 1664525u + 1013904223u));
        float rx = r3d_rand01(rng);
        float ry = r3d_rand01(rng);
        float rz = r3d_rand01(rng);
        float rl = r3d_rand01(rng);
        float life = lerp(pstep1.y, pstep1.z, rl);
        float3 vel = float3(lerp(pvel_min.x, pvel_max.x, rx),
                            lerp(pvel_min.y, pvel_max.y, ry),
                            lerp(pvel_min.z, pvel_max.z, rz));
        uint batch_count = (uint)(pstep2.y + 0.5);
        pos_age = float4(0.0, 0.0, 0.0, 0.0);
        vel_life = float4(vel, max(life, 1e-4));
        col = pcol_start;
        size_seed = float4(pstep1.w, (float)(rng & 0xffffu), 0.0, 0.0);

        // Per-batch post-spawn dt matches CPU ordering for burst+step, step+burst, and emit_rate (KI-298).
        dt_step = 0.0;
        if      (batch_count > 0u && dist < (uint)(pbatch_end[0].x + 0.5)) dt_step = max(pbatch_dt[0].x, 0.0);
        else if (batch_count > 1u && dist < (uint)(pbatch_end[0].y + 0.5)) dt_step = max(pbatch_dt[0].y, 0.0);
        else if (batch_count > 2u && dist < (uint)(pbatch_end[0].z + 0.5)) dt_step = max(pbatch_dt[0].z, 0.0);
        else if (batch_count > 3u && dist < (uint)(pbatch_end[0].w + 0.5)) dt_step = max(pbatch_dt[0].w, 0.0);
        else if (batch_count > 4u && dist < (uint)(pbatch_end[1].x + 0.5)) dt_step = max(pbatch_dt[1].x, 0.0);
        else if (batch_count > 5u && dist < (uint)(pbatch_end[1].y + 0.5)) dt_step = max(pbatch_dt[1].y, 0.0);
        else if (batch_count > 6u && dist < (uint)(pbatch_end[1].z + 0.5)) dt_step = max(pbatch_dt[1].z, 0.0);
        else if (batch_count > 7u && dist < (uint)(pbatch_end[1].w + 0.5)) dt_step = max(pbatch_dt[1].w, 0.0);
    }
    else
    {
        pos_age = asfloat(part_rw.Load4(boff + 0u));
        vel_life = asfloat(part_rw.Load4(boff + 16u));
        col = asfloat(part_rw.Load4(boff + 32u));
        size_seed = asfloat(part_rw.Load4(boff + 48u));
    }

    if (dt_step > 0.0 && pos_age.w >= 0.0 && vel_life.w > 0.0)
    {
        pos_age.w += dt_step;
        if (pos_age.w >= vel_life.w)
        {
            pos_age.w = -1.0;
        }
        else
        {
            vel_life.xyz += pgravity.xyz * dt_step;
            pos_age.xyz += vel_life.xyz * dt_step;
            float t = saturate(pos_age.w / vel_life.w);
            col = lerp(pcol_start, pcol_end, t);
            size_seed.x = lerp(pstep1.w, pstep2.x, t);
        }
    }

    part_rw.Store4(boff + 0u, asuint(pos_age));
    part_rw.Store4(boff + 16u, asuint(vel_life));
    part_rw.Store4(boff + 32u, asuint(col));
    part_rw.Store4(boff + 48u, asuint(size_seed));
}

cbuffer R3dPartDrawUBO : register(b2)
{
    float4 p_view_proj[4];
    float4 p_world[4];
    float4 p_cam_right; // xyz = camera right
    float4 p_cam_up;    // xyz = camera up
    float4 p_flags;     // x = has_sprite_tex (0/1), yzw = 0
};

cbuffer R3dPartBatchUBO : register(b3)
{
    float4 p_inst_pos_size[256]; // xyz = local pos, w = size
    float4 p_inst_color[256];    // linear RGBA
};

ByteAddressBuffer part_ro : register(t1);
Texture2D tex_part        : register(t2);
SamplerState smp_part     : register(s1);

struct PartVSOut
{
    float4 pos   : SV_Position;
    float2 uv    : TEXCOORD0;
    float4 color : TEXCOORD1;
};

PartVSOut r3d_emit_billboard(float3 local_pos, float sz, float4 col, uint vid)
{
    static const float2 k_corner[6] = {
        float2(-0.5, -0.5), float2( 0.5, -0.5), float2( 0.5,  0.5),
        float2(-0.5, -0.5), float2( 0.5,  0.5), float2(-0.5,  0.5),
    };
    static const float2 k_uv[6] = {
        float2(0.0, 1.0), float2(1.0, 1.0), float2(1.0, 0.0),
        float2(0.0, 1.0), float2(1.0, 0.0), float2(0.0, 0.0),
    };
    PartVSOut o;
    float2 c = k_corner[vid % 6u];
    float4 wp = p_world[0] * local_pos.x + p_world[1] * local_pos.y + p_world[2] * local_pos.z + p_world[3];
    float3 bill = wp.xyz + p_cam_right.xyz * (c.x * sz) + p_cam_up.xyz * (c.y * sz);
    o.pos = p_view_proj[0] * bill.x + p_view_proj[1] * bill.y + p_view_proj[2] * bill.z + p_view_proj[3];
    o.uv = k_uv[vid % 6u];
    o.color = col;
    return o;
}

PartVSOut vs_particle_cpu(uint vid : SV_VertexID, uint inst_id : SV_InstanceID)
{
    float4 ps = p_inst_pos_size[inst_id];
    float4 col = p_inst_color[inst_id];
    return r3d_emit_billboard(ps.xyz, ps.w, col, vid);
}

PartVSOut vs_particle_gpu(uint vid : SV_VertexID, uint inst_id : SV_InstanceID)
{
    uint boff = inst_id * 64u;
    float4 pos_age = asfloat(part_ro.Load4(boff + 0u));
    if (pos_age.w < 0.0)
    {
        PartVSOut dead_o;
        dead_o.pos = float4(0.0, 0.0, 0.0, 0.0);
        dead_o.uv = float2(0.0, 0.0);
        dead_o.color = float4(0.0, 0.0, 0.0, 0.0);
        return dead_o;
    }
    float4 col = asfloat(part_ro.Load4(boff + 32u));
    float4 size_seed = asfloat(part_ro.Load4(boff + 48u));
    return r3d_emit_billboard(pos_age.xyz, size_seed.x, col, vid);
}

float4 ps_particle(PartVSOut i) : SV_Target
{
    float4 out_c = i.color;
    if (p_flags.x > 0.5)
    {
        out_c *= tex_part.Sample(smp_part, i.uv);
    }
    else
    {
        float r = length(i.uv * 2.0 - 1.0);
        float mask = 1.0 - smoothstep(0.25, 1.0, r);
        out_c.a *= mask;
    }
    if (out_c.a <= 0.001) discard;
    return out_c;
}
