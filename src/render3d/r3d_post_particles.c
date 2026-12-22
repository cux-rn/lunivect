/*
 * Lunivect Render3D - Post-processing pipeline (Bloom, FXAA/SMAA) and dual-path 3D Particle
 * System (GPU compute + CPU instanced fallback, T6-R3D-02 Phase 6e, RFC-0024 §2.4 & §2.6).
 * SPDX-License-Identifier: MIT
 */
#include "r3d_internal.h"
#include "shaders/generated/r3d_post_part.h"

static uint32_t r3d_hash_u32_(uint32_t x)
{
    x = (x ^ 61u) ^ (x >> 16u);
    x *= 9u;
    x = x ^ (x >> 4u);
    x *= 0x27d4eb2du;
    x = x ^ (x >> 15u);
    return x;
}

static float r3d_rand01_(uint32_t *state)
{
    *state = r3d_hash_u32_(*state);
    return (float)(*state & 0x00ffffffu) * (1.0f / 16777216.0f);
}

static float r3d_lerpf_(float a, float b, float t)
{
    return a + (b - a) * t;
}

static void r3d_part_free_payload_(LnvRender3D *r3d, LnvR3dParticleSystem_ *ps)
{
    LnvGpuBuffer zero = {0};
    if (ps == NULL) return;
    lnv_gpu_buffer_destroy(r3d->device, ps->gpu_buf);
    ps->gpu_buf = zero;
    if (ps->cpu_recs != NULL) {
        lnv_free(r3d->allocator, ps->cpu_recs, ps->cpu_recs_bytes, LNV_ALIGNOF(LnvR3dParticleRec_));
        ps->cpu_recs = NULL;
        ps->cpu_recs_bytes = 0u;
    }
}

static LnvResult r3d_create_pp_pipe_(LnvRender3D *r3d, LnvGpuShader ps, LnvGpuFormat fmt, bool alpha_blend,
                                     const char *name, LnvGpuPipeline *out_pipe)
{
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    if (alpha_blend) {
        ct.blend.enabled = true;
        ct.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
        ct.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        ct.blend.color_op = LNV_GPU_BLEND_OP_ADD;
        ct.blend.src_alpha = LNV_GPU_BLEND_ONE;
        ct.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        ct.blend.alpha_op = LNV_GPU_BLEND_OP_ADD;
    }
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r3d->vs_pp_tri;
    pd.fragment_shader = ps;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = name;
    return lnv_gpu_pipeline_create(r3d->device, &pd, out_pipe);
}

LnvResult lnv_r3d_pp_part_init_(LnvRender3D *r3d)
{
    LnvGpuShaderDesc sd;
    LnvResult r;

    r = lnv_handle_table_init(&r3d->particles, r3d->allocator, sizeof(LnvR3dParticleSystem_),
                              LNV_ALIGNOF(LnvR3dParticleSystem_), LNV_HANDLE_TAG_R3D_PARTICLE, 0u);
    if (r != LNV_OK) return r;

    lnv_vec_init(&r3d->aa_pipes, r3d->allocator, sizeof(LnvR3dAaPipeEntry_), LNV_ALIGNOF(LnvR3dAaPipeEntry_));
    lnv_vec_init(&r3d->part_pipes, r3d->allocator, sizeof(LnvR3dPartPipeEntry_), LNV_ALIGNOF(LnvR3dPartPipeEntry_));
    lnv_vec_init(&r3d->frame.particle_draws, r3d->allocator, sizeof(LnvR3dPartDrawItem_),
                 LNV_ALIGNOF(LnvR3dPartDrawItem_));
    r = lnv_vec_reserve(&r3d->aa_pipes, 8u);
    if (r != LNV_OK) return r;
    r = lnv_vec_reserve(&r3d->part_pipes, 8u);
    if (r != LNV_OK) return r;
    r = lnv_vec_reserve(&r3d->frame.particle_draws, 16u);
    if (r != LNV_OK) return r;

    /* Post-processing shaders (all backends). */
    if (!lnv_shader_r3d_post_part_vs_pp_tri(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_pp_tri);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_post_part_ps_bloom_extract(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_bloom_extract);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_post_part_ps_bloom_blur(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_bloom_blur);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_post_part_ps_aa(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_aa);
    if (r != LNV_OK) return r;

    r = r3d_create_pp_pipe_(r3d, r3d->ps_bloom_extract, r3d->caps.hdr_format, false, "r3d-bloom-extract",
                            &r3d->pipe_bloom_extract);
    if (r != LNV_OK) return r;
    r = r3d_create_pp_pipe_(r3d, r3d->ps_bloom_blur, r3d->caps.hdr_format, false, "r3d-bloom-blur",
                            &r3d->pipe_bloom_blur);
    if (r != LNV_OK) return r;

    /* Particle shaders: CPU UBO billboard path is always available; GPU compute path gated by caps. */
    if (!lnv_shader_r3d_post_part_vs_particle_cpu(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_particle_cpu);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_post_part_ps_particle(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_particle);
    if (r != LNV_OK) return r;

    if (r3d->caps.gpu_particles_compute) {
        LnvGpuComputePipelineDesc cpd = lnv_gpu_compute_pipeline_desc_default();
        if (!lnv_shader_r3d_post_part_cs_particle_step(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
        r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->cs_particle_step);
        if (r != LNV_OK) return r;
        if (!lnv_shader_r3d_post_part_vs_particle_gpu(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
        r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_particle_gpu);
        if (r != LNV_OK) return r;

        cpd.compute_shader = r3d->cs_particle_step;
        cpd.debug_name = "r3d-particle-step";
        r = lnv_gpu_compute_pipeline_create(r3d->device, &cpd, &r3d->pipe_part_step);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

void lnv_r3d_pp_part_destroy_targets_(LnvRender3D *r3d)
{
    LnvGpuTexture zero = {0};
    lnv_gpu_texture_destroy(r3d->device, r3d->bloom_a);
    lnv_gpu_texture_destroy(r3d->device, r3d->bloom_b);
    lnv_gpu_texture_destroy(r3d->device, r3d->aa_ldr);
    r3d->bloom_a = zero;
    r3d->bloom_b = zero;
    r3d->aa_ldr = zero;
    r3d->bloom_w = 0u;
    r3d->bloom_h = 0u;
    r3d->aa_w = 0u;
    r3d->aa_h = 0u;
}

void lnv_r3d_pp_part_shutdown_(LnvRender3D *r3d)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    size_t i;

    while (lnv_handle_table_next(&r3d->particles, &cursor, &h, &payload)) {
        r3d_part_free_payload_(r3d, (LnvR3dParticleSystem_ *)payload);
    }
    lnv_handle_table_destroy(&r3d->particles);

    for (i = 0u; i < r3d->aa_pipes.count; ++i) {
        LnvR3dAaPipeEntry_ *e = LNV_VEC_AT(&r3d->aa_pipes, LnvR3dAaPipeEntry_, i);
        lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
    }
    for (i = 0u; i < r3d->part_pipes.count; ++i) {
        LnvR3dPartPipeEntry_ *e = LNV_VEC_AT(&r3d->part_pipes, LnvR3dPartPipeEntry_, i);
        lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
    }
    lnv_vec_destroy(&r3d->aa_pipes);
    lnv_vec_destroy(&r3d->part_pipes);
    lnv_vec_destroy(&r3d->frame.particle_draws);

    lnv_r3d_pp_part_destroy_targets_(r3d);
    lnv_gpu_compute_pipeline_destroy(r3d->device, r3d->pipe_part_step);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_bloom_extract);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_bloom_blur);

    lnv_gpu_shader_destroy(r3d->device, r3d->vs_pp_tri);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_bloom_extract);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_bloom_blur);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_aa);
    lnv_gpu_shader_destroy(r3d->device, r3d->cs_particle_step);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_particle_cpu);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_particle_gpu);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_particle);
}

void lnv_r3d_pp_part_mark_dirty_(LnvRender3D *r3d)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    while (lnv_handle_table_next(&r3d->particles, &cursor, &h, &payload)) {
        LnvR3dParticleSystem_ *ps = (LnvR3dParticleSystem_ *)payload;
        if (ps->use_gpu_compute) {
            ps->gpu_needs_clear = true;
        }
    }
}

/* ==== Post-Processing (Bloom + FXAA / SMAA) =================================================== */

LnvResult lnv_r3d_pp_ensure_bloom_(LnvRender3D *r3d, uint32_t vp_w, uint32_t vp_h)
{
    uint32_t bw = vp_w > 1u ? (vp_w >> 1) : 1u;
    uint32_t bh = vp_h > 1u ? (vp_h >> 1) : 1u;
    LnvGpuTextureDesc td;
    LnvGpuTexture zero = {0};
    LnvResult r;
    if (r3d->bloom_a.id != 0u && r3d->bloom_b.id != 0u && r3d->bloom_w == bw && r3d->bloom_h == bh) {
        return LNV_OK;
    }
    lnv_gpu_texture_destroy(r3d->device, r3d->bloom_a);
    lnv_gpu_texture_destroy(r3d->device, r3d->bloom_b);
    r3d->bloom_a = zero;
    r3d->bloom_b = zero;
    r3d->bloom_w = 0u;
    r3d->bloom_h = 0u;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = r3d->caps.hdr_format;
    td.width = bw;
    td.height = bh;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "r3d-bloom-a";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->bloom_a);
    if (r != LNV_OK) return r;
    td.debug_name = "r3d-bloom-b";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->bloom_b);
    if (r != LNV_OK) {
        lnv_gpu_texture_destroy(r3d->device, r3d->bloom_a);
        r3d->bloom_a = zero;
        return r;
    }
    r3d->bloom_w = bw;
    r3d->bloom_h = bh;
    return LNV_OK;
}

LnvResult lnv_r3d_pp_ensure_aa_(LnvRender3D *r3d, uint32_t vp_w, uint32_t vp_h)
{
    LnvGpuTextureDesc td;
    LnvGpuTexture zero = {0};
    LnvResult r;
    if (r3d->aa_ldr.id != 0u && r3d->aa_w == vp_w && r3d->aa_h == vp_h) return LNV_OK;
    lnv_gpu_texture_destroy(r3d->device, r3d->aa_ldr);
    r3d->aa_ldr = zero;
    r3d->aa_w = 0u;
    r3d->aa_h = 0u;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = vp_w;
    td.height = vp_h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "r3d-aa-ldr";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->aa_ldr);
    if (r != LNV_OK) return r;
    r3d->aa_w = vp_w;
    r3d->aa_h = vp_h;
    return LNV_OK;
}

static void r3d_record_pp_pass_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipe,
                                LnvGpuTexture dst_tex, LnvGpuLoadOp load_op, LnvColor clear_color,
                                uint32_t vx, uint32_t vy, uint32_t vw, uint32_t vh,
                                const LnvR3dPpUbo_ *ubo, LnvGpuTexture src_tex)
{
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvGpuBindGroupEntry bg1[2];
    LnvGpuBindGroupDesc bgd;

    memset(&ca, 0, sizeof(ca));
    ca.texture = dst_tex;
    ca.load = load_op;
    ca.store = LNV_GPU_STORE_STORE;
    ca.clear[0] = clear_color.r;
    ca.clear[1] = clear_color.g;
    ca.clear[2] = clear_color.b;
    ca.clear[3] = clear_color.a;
    rp.color = &ca;
    rp.color_count = 1u;

    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_viewport(cmd, (float)vx, (float)vy, (float)vw, (float)vh, 0.0f, 1.0f);
    lnv_gpu_cmd_set_scissor(cmd, vx, vy, vw, vh);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, ubo, (uint32_t)sizeof(*ubo));

    memset(bg1, 0, sizeof(bg1));
    bg1[0].binding = 0u;
    bg1[0].texture = src_tex;
    bg1[1].binding = 1u;
    bg1[1].sampler = r3d->clamp_sampler;
    bgd.entries = bg1;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
}

void lnv_r3d_pp_record_bloom_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, float threshold, float radius)
{
    LnvR3dPpUbo_ ubo;
    LnvColor zero_c = {0.0f, 0.0f, 0.0f, 0.0f};
    float r_scale = radius > 0.0f ? radius : 1.0f;
    float inv_bw = 1.0f / (float)r3d->bloom_w;
    float inv_bh = 1.0f / (float)r3d->bloom_h;

    /* 1. Extract bright pixels (4-tap box downsample from hdr_color -> bloom_a). */
    memset(&ubo, 0, sizeof(ubo));
    ubo.pp_p0[0] = 1.0f / (float)r3d->rt_w;
    ubo.pp_p0[1] = 1.0f / (float)r3d->rt_h;
    ubo.pp_p0[2] = threshold >= 0.0f ? threshold : 1.0f;
    ubo.pp_p0[3] = 0.25f;
    ubo.pp_uv[2] = 1.0f;
    ubo.pp_uv[3] = 1.0f;
    r3d_record_pp_pass_(r3d, cmd, r3d->pipe_bloom_extract, r3d->bloom_a, LNV_GPU_LOAD_DONT_CARE, zero_c,
                        0u, 0u, r3d->bloom_w, r3d->bloom_h, &ubo, r3d->hdr_color);

    /* 2. Horizontal 9-tap Gaussian blur (bloom_a -> bloom_b). */
    ubo.pp_p0[0] = inv_bw * r_scale;
    ubo.pp_p0[1] = 0.0f;
    r3d_record_pp_pass_(r3d, cmd, r3d->pipe_bloom_blur, r3d->bloom_b, LNV_GPU_LOAD_DONT_CARE, zero_c,
                        0u, 0u, r3d->bloom_w, r3d->bloom_h, &ubo, r3d->bloom_a);

    /* 3. Vertical 9-tap Gaussian blur (bloom_b -> bloom_a). */
    ubo.pp_p0[0] = 0.0f;
    ubo.pp_p0[1] = inv_bh * r_scale;
    r3d_record_pp_pass_(r3d, cmd, r3d->pipe_bloom_blur, r3d->bloom_a, LNV_GPU_LOAD_DONT_CARE, zero_c,
                        0u, 0u, r3d->bloom_w, r3d->bloom_h, &ubo, r3d->bloom_b);
}

static LnvResult r3d_get_aa_pipeline_(LnvRender3D *r3d, const LnvR3dAaPipeKey_ *key, LnvGpuPipeline *out_pipe)
{
    size_t i;
    LnvR3dAaPipeEntry_ entry;
    LnvResult r;
    for (i = 0u; i < r3d->aa_pipes.count; ++i) {
        const LnvR3dAaPipeEntry_ *e = LNV_VEC_AT(&r3d->aa_pipes, LnvR3dAaPipeEntry_, i);
        if (memcmp(&e->key, key, sizeof(*key)) == 0) {
            *out_pipe = e->pipe;
            return LNV_OK;
        }
    }
    memset(&entry, 0, sizeof(entry));
    entry.key = *key;
    r = r3d_create_pp_pipe_(r3d, r3d->ps_aa, key->color_format, key->alpha_blend != 0u, "r3d-aa", &entry.pipe);
    if (r != LNV_OK) return r;
    r = lnv_vec_push(&r3d->aa_pipes, &entry);
    if (r != LNV_OK) {
        lnv_gpu_pipeline_destroy(r3d->device, entry.pipe);
        return r;
    }
    *out_pipe = entry.pipe;
    return LNV_OK;
}

LnvResult lnv_r3d_pp_record_aa_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, LnvGpuTexture dst_tex,
                                LnvGpuFormat dst_format, bool dst_is_srgb, bool dst_is_float,
                                LnvGpuLoadOp load_op, LnvColor clear_color,
                                uint32_t vx, uint32_t vy, uint32_t vw, uint32_t vh,
                                LnvR3dAntiAlias mode)
{
    LnvR3dAaPipeKey_ key;
    LnvGpuPipeline pipe = {0};
    LnvR3dPpUbo_ ubo;
    bool alpha_blend = (load_op == LNV_GPU_LOAD_LOAD);
    LnvResult r;
    memset(&key, 0, sizeof(key));
    key.color_format = dst_format;
    key.alpha_blend = alpha_blend ? 1u : 0u;
    r = r3d_get_aa_pipeline_(r3d, &key, &pipe);
    if (r != LNV_OK) return r;

    (void)mode;
    memset(&ubo, 0, sizeof(ubo));
    ubo.pp_p0[0] = 1.0f / (float)vw;
    ubo.pp_p0[1] = 1.0f / (float)vh;
    ubo.pp_p0[2] = 1.0f;
    ubo.pp_p0[3] = (dst_is_srgb || dst_is_float) ? 1.0f : 0.0f;
    ubo.pp_uv[2] = 1.0f;
    ubo.pp_uv[3] = 1.0f;

    r3d_record_pp_pass_(r3d, cmd, pipe, dst_tex, load_op, clear_color, vx, vy, vw, vh, &ubo, r3d->aa_ldr);
    return LNV_OK;
}

/* ==== 3D Particle System (Dual Path: GPU Compute & CPU Fallback) ============================== */

static void r3d_part_record_spawn_gpu_(LnvR3dParticleSystem_ *ps, uint32_t count)
{
    uint32_t room, add;
    if (count == 0u) return;
    /* Saturating add avoids uint32 wraparound on huge burst counts (31#11). */
    room = (ps->desc.max_particles > ps->pending_spawn)
               ? (ps->desc.max_particles - ps->pending_spawn)
               : 0u;
    add = (count < room) ? count : room;
    if (add == 0u) return;

    if (ps->spawn_batch_count > 0u &&
        ps->spawn_batches[ps->spawn_batch_count - 1u].dt_after == 0.0f) {
        ps->spawn_batches[ps->spawn_batch_count - 1u].count += add;
    } else if (ps->spawn_batch_count < LNV_R3D_PART_MAX_SPAWN_BATCHES) {
        ps->spawn_batches[ps->spawn_batch_count].count = add;
        ps->spawn_batches[ps->spawn_batch_count].dt_after = 0.0f;
        ps->spawn_batch_count++;
    } else {
        /* More than 8 batches in one frame (>7 step() calls): merge the oldest two using max dt_after. */
        uint32_t i;
        ps->spawn_batches[0].count += ps->spawn_batches[1].count;
        if (ps->spawn_batches[1].dt_after > ps->spawn_batches[0].dt_after) {
            ps->spawn_batches[0].dt_after = ps->spawn_batches[1].dt_after;
        }
        for (i = 2u; i < LNV_R3D_PART_MAX_SPAWN_BATCHES; ++i) {
            ps->spawn_batches[i - 1u] = ps->spawn_batches[i];
        }
        ps->spawn_batches[LNV_R3D_PART_MAX_SPAWN_BATCHES - 1u].count = add;
        ps->spawn_batches[LNV_R3D_PART_MAX_SPAWN_BATCHES - 1u].dt_after = 0.0f;
    }
    ps->pending_spawn += add;
}

static void r3d_part_spawn_cpu_(LnvR3dParticleSystem_ *ps, uint32_t count)
{
    uint32_t i, seed, room;
    const LnvR3dParticleDesc *d = &ps->desc;
    if (count == 0u) return;
    room = (d->max_particles > ps->cpu_spawned_this_frame)
               ? (d->max_particles - ps->cpu_spawned_this_frame)
               : 0u;
    if (count > room) count = room;
    if (count == 0u) return;
    ps->cpu_spawned_this_frame += count;
    /* Advance rng_state once per frame of spawns and hash per slot to match cs_particle_step exactly. */
    if (!ps->cpu_spawn_seeded) {
        ps->rng_state = r3d_hash_u32_(ps->rng_state + 1u);
        ps->cpu_spawn_seeded = true;
    }
    seed = ps->rng_state & 0x00ffffffu;
    for (i = 0u; i < count; ++i) {
        uint32_t slot = ps->spawn_cursor % d->max_particles;
        LnvR3dParticleRec_ *p = &ps->cpu_recs[slot];
        uint32_t rng = r3d_hash_u32_(slot ^ (seed * 1664525u + 1013904223u));
        float rx = r3d_rand01_(&rng);
        float ry = r3d_rand01_(&rng);
        float rz = r3d_rand01_(&rng);
        float rl = r3d_rand01_(&rng);
        float life = r3d_lerpf_(d->lifetime_min, d->lifetime_max, rl);
        ps->spawn_cursor = (slot + 1u) % d->max_particles;

        p->pos_age[0] = 0.0f; p->pos_age[1] = 0.0f; p->pos_age[2] = 0.0f; p->pos_age[3] = 0.0f;
        p->vel_life[0] = r3d_lerpf_(d->initial_velocity_min.x, d->initial_velocity_max.x, rx);
        p->vel_life[1] = r3d_lerpf_(d->initial_velocity_min.y, d->initial_velocity_max.y, ry);
        p->vel_life[2] = r3d_lerpf_(d->initial_velocity_min.z, d->initial_velocity_max.z, rz);
        p->vel_life[3] = life > 1e-4f ? life : 1e-4f;
        p->color[0] = d->color_start.r;
        p->color[1] = d->color_start.g;
        p->color[2] = d->color_start.b;
        p->color[3] = d->color_start.a;
        p->size_seed[0] = d->size_start;
        p->size_seed[1] = (float)(rng & 0xffffu);
        p->size_seed[2] = 0.0f;
        p->size_seed[3] = 0.0f;
    }
}

static LnvResult r3d_part_upload_dead_gpu_(LnvRender3D *r3d, LnvR3dParticleSystem_ *ps, bool is_create)
{
    size_t bytes = 0u;
    LnvR3dParticleRec_ *init = NULL;
    uint32_t i;
    LnvResult r;
    if (lnv_mul_overflow_size((size_t)ps->desc.max_particles, sizeof(LnvR3dParticleRec_), &bytes)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_particles: buffer size overflow");
    }
    init = (LnvR3dParticleRec_ *)lnv_alloc(r3d->allocator, bytes, LNV_ALIGNOF(LnvR3dParticleRec_));
    if (init == NULL) return lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_particles: out of memory");
    memset(init, 0, bytes);
    for (i = 0u; i < ps->desc.max_particles; ++i) {
        init[i].pos_age[3] = -1.0f; /* dead */
    }
    if (is_create) {
        LnvGpuBufferDesc bd;
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)bytes;
        bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.debug_name = ps->debug_name;
        r = lnv_gpu_buffer_create(r3d->device, &bd, init, &ps->gpu_buf);
    } else {
        r = lnv_gpu_buffer_update(r3d->device, ps->gpu_buf, 0u, init, (uint64_t)bytes);
    }
    lnv_free(r3d->allocator, init, bytes, LNV_ALIGNOF(LnvR3dParticleRec_));
    return r;
}

LnvResult lnv_r3d_particles_create(LnvRender3D *r3d, const LnvR3dParticleDesc *desc, LnvR3dParticleSystem *out_ps)
{
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dParticleSystem_ *ps;
    bool use_gpu;
    uint32_t cap;
    LnvResult r;

    if (out_ps != NULL) out_ps->id = 0u;
    if (r3d == NULL || desc == NULL || out_ps == NULL || desc->size < (uint32_t)sizeof(LnvR3dParticleDesc)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;

    if (desc->max_particles == 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_particles_create: max_particles must be >= 1");
    }
    if (desc->blend != LNV_R3D_PARTICLE_BLEND_ALPHA && desc->blend != LNV_R3D_PARTICLE_BLEND_ADDITIVE) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_particles_create: unknown blend mode %u",
                                (unsigned)desc->blend);
    }
    if (!isfinite(desc->emit_rate) || desc->emit_rate < 0.0f ||
        !isfinite(desc->lifetime_min) || !isfinite(desc->lifetime_max) ||
        desc->lifetime_min <= 0.0f || desc->lifetime_max < desc->lifetime_min ||
        !isfinite(desc->size_start) || !isfinite(desc->size_end) ||
        desc->size_start < 0.0f || desc->size_end < 0.0f ||
        !lnv_r3d_vec3_is_finite_(desc->gravity) ||
        !lnv_r3d_vec3_is_finite_(desc->initial_velocity_min) ||
        !lnv_r3d_vec3_is_finite_(desc->initial_velocity_max)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_particles_create: invalid particle parameters");
    }

    /* RFC-0024 §2.6 / #265: enforce active-path cap (GPU compute vs CPU fallback). */
    use_gpu = desc->prefer_gpu_compute && r3d->caps.gpu_particles_compute;
    cap = use_gpu ? r3d->caps.max_particles_gpu : r3d->caps.max_particles_cpu;
    if (desc->max_particles > cap) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_r3d_particles_create: max_particles %u exceeds active %s cap %u",
                                desc->max_particles, use_gpu ? "GPU" : "CPU", cap);
    }

    if (desc->sprite_texture.id != 0u) {
        LnvGpuTextureDesc td;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        r = lnv_gpu_texture_desc(r3d->device, desc->sprite_texture, &td);
        if (r != LNV_OK) return r;
        if ((td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_particles_create: sprite_texture lacks LNV_GPU_TEXTURE_SAMPLED");
        }
    }

    r = lnv_handle_table_create(&r3d->particles, &handle, &payload);
    if (r != LNV_OK) return r;
    ps = (LnvR3dParticleSystem_ *)payload;
    memset(ps, 0, sizeof(*ps));
    ps->desc = *desc;
    ps->desc.debug_name = NULL;
    ps->use_gpu_compute = use_gpu;
    ps->rng_state = 0x13579bdfu ^ (uint32_t)(handle & 0xffffffffu);
    {
        const char *dn = (desc->debug_name != NULL && desc->debug_name[0] != '\0') ? desc->debug_name : "r3d-particles";
        size_t n = strlen(dn);
        if (n >= LNV_GPU_DEBUG_NAME_MAX) n = LNV_GPU_DEBUG_NAME_MAX - 1u;
        memcpy(ps->debug_name, dn, n);
        ps->debug_name[n] = '\0';
    }

    if (use_gpu) {
        r = r3d_part_upload_dead_gpu_(r3d, ps, true);
    } else {
        size_t bytes = 0u;
        uint32_t i;
        if (lnv_mul_overflow_size((size_t)desc->max_particles, sizeof(LnvR3dParticleRec_), &bytes)) {
            r = lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED, "lnv_r3d_particles_create: CPU buffer overflow");
        } else {
            ps->cpu_recs = (LnvR3dParticleRec_ *)lnv_alloc(r3d->allocator, bytes, LNV_ALIGNOF(LnvR3dParticleRec_));
            if (ps->cpu_recs == NULL) {
                r = lnv_context_fail(r3d->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_particles_create: out of memory");
            } else {
                ps->cpu_recs_bytes = bytes;
                memset(ps->cpu_recs, 0, bytes);
                for (i = 0u; i < desc->max_particles; ++i) ps->cpu_recs[i].pos_age[3] = -1.0f;
                r = LNV_OK;
            }
        }
    }

    if (r != LNV_OK) {
        r3d_part_free_payload_(r3d, ps);
        (void)lnv_handle_table_release(&r3d->particles, handle);
        return r;
    }
    out_ps->id = handle;
    return LNV_OK;
}

LnvResult lnv_r3d_particles_step(LnvRender3D *r3d, LnvR3dParticleSystem ps_handle, float dt_sec)
{
    LnvR3dParticleSystem_ *ps;
    uint32_t to_spawn = 0u;
    LnvResult r;
    if (r3d == NULL || !isfinite(dt_sec) || dt_sec < 0.0f) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    ps = (LnvR3dParticleSystem_ *)lnv_handle_table_get(&r3d->particles, ps_handle.id);
    if (ps == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_particles_step: stale particle handle");
    }

    if (ps->desc.emit_rate > 0.0f && dt_sec > 0.0f) {
        double add = (double)ps->desc.emit_rate * (double)dt_sec;
        double total = (double)ps->emit_accum + add;
        double max_p = (double)ps->desc.max_particles;
        if (!isfinite(total) || total >= max_p) {
            to_spawn = ps->desc.max_particles;
            ps->emit_accum = 0.0f;
        } else if (total >= 1.0) {
            double fl = floor(total);
            to_spawn = (uint32_t)fl;
            ps->emit_accum = (float)(total - fl);
        } else {
            ps->emit_accum = (float)total;
        }
    }

    if (ps->use_gpu_compute) {
        uint32_t bi;
        ps->pending_dt += dt_sec;
        for (bi = 0u; bi < ps->spawn_batch_count; ++bi) {
            ps->spawn_batches[bi].dt_after += dt_sec;
        }
        if (to_spawn > 0u) r3d_part_record_spawn_gpu_(ps, to_spawn);
        return LNV_OK;
    } else {
        uint32_t i;
        const LnvR3dParticleDesc *d = &ps->desc;
        for (i = 0u; i < d->max_particles; ++i) {
            LnvR3dParticleRec_ *p = &ps->cpu_recs[i];
            if (p->pos_age[3] >= 0.0f && p->vel_life[3] > 0.0f) {
                p->pos_age[3] += dt_sec;
                if (p->pos_age[3] >= p->vel_life[3]) {
                    p->pos_age[3] = -1.0f;
                } else {
                    float t = lnv_clampf(p->pos_age[3] / p->vel_life[3], 0.0f, 1.0f);
                    p->vel_life[0] += d->gravity.x * dt_sec;
                    p->vel_life[1] += d->gravity.y * dt_sec;
                    p->vel_life[2] += d->gravity.z * dt_sec;
                    p->pos_age[0] += p->vel_life[0] * dt_sec;
                    p->pos_age[1] += p->vel_life[1] * dt_sec;
                    p->pos_age[2] += p->vel_life[2] * dt_sec;
                    p->color[0] = r3d_lerpf_(d->color_start.r, d->color_end.r, t);
                    p->color[1] = r3d_lerpf_(d->color_start.g, d->color_end.g, t);
                    p->color[2] = r3d_lerpf_(d->color_start.b, d->color_end.b, t);
                    p->color[3] = r3d_lerpf_(d->color_start.a, d->color_end.a, t);
                    p->size_seed[0] = r3d_lerpf_(d->size_start, d->size_end, t);
                }
            }
        }
        if (to_spawn > 0u) r3d_part_spawn_cpu_(ps, to_spawn);
        return LNV_OK;
    }
}

LnvResult lnv_r3d_particles_burst(LnvRender3D *r3d, LnvR3dParticleSystem ps_handle, uint32_t count)
{
    LnvR3dParticleSystem_ *ps;
    LnvResult r;
    if (r3d == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    ps = (LnvR3dParticleSystem_ *)lnv_handle_table_get(&r3d->particles, ps_handle.id);
    if (ps == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "lnv_r3d_particles_burst: stale particle handle");
    }
    if (count == 0u) return LNV_OK;
    if (ps->use_gpu_compute) {
        r3d_part_record_spawn_gpu_(ps, count);
    } else {
        r3d_part_spawn_cpu_(ps, count);
    }
    return LNV_OK;
}

void lnv_r3d_particles_destroy(LnvRender3D *r3d, LnvR3dParticleSystem ps_handle)
{
    LnvR3dParticleSystem_ *ps;
    if (r3d == NULL || ps_handle.id == 0u) return;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) return;
    ps = (LnvR3dParticleSystem_ *)lnv_handle_table_get(&r3d->particles, ps_handle.id);
    if (ps == NULL) return;
    r3d_part_free_payload_(r3d, ps);
    (void)lnv_handle_table_release(&r3d->particles, ps_handle.id);
}

LnvResult lnv_r3d_particles_dispatch_pending_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd)
{
    size_t i;
    bool pass_open = false;

    /* Upload dead-slot resets outside any compute pass (after device recovery). */
    for (i = 0u; i < r3d->frame.particle_draws.count; ++i) {
        const LnvR3dPartDrawItem_ *it = LNV_VEC_AT(&r3d->frame.particle_draws, LnvR3dPartDrawItem_, i);
        LnvR3dParticleSystem_ *ps = (LnvR3dParticleSystem_ *)lnv_handle_table_get(&r3d->particles, it->ps_id);
        if (ps == NULL || !ps->use_gpu_compute || !ps->gpu_needs_clear) continue;
        {
            LnvResult r = r3d_part_upload_dead_gpu_(r3d, ps, false);
            if (r != LNV_OK) return r;
            ps->gpu_needs_clear = false;
        }
    }

    for (i = 0u; i < r3d->frame.particle_draws.count; ++i) {
        const LnvR3dPartDrawItem_ *it = LNV_VEC_AT(&r3d->frame.particle_draws, LnvR3dPartDrawItem_, i);
        LnvR3dParticleSystem_ *ps = (LnvR3dParticleSystem_ *)lnv_handle_table_get(&r3d->particles, it->ps_id);
        LnvR3dPartStepUbo_ ubo;
        LnvGpuBindGroupEntry bg1;
        LnvGpuBindGroupDesc bgd;
        uint32_t groups;
        if (ps == NULL) continue;
        if (!ps->use_gpu_compute) {
            ps->cpu_spawn_seeded = false;
            ps->cpu_spawned_this_frame = 0u;
            continue;
        }
        if (ps->pending_dt <= 0.0f && ps->pending_spawn == 0u) continue;

        if (!pass_open) {
            lnv_gpu_cmd_begin_compute_pass(cmd);
            lnv_gpu_cmd_set_compute_pipeline(cmd, r3d->pipe_part_step);
            pass_open = true;
        }

        if (ps->pending_spawn > 0u) {
            ps->rng_state = r3d_hash_u32_(ps->rng_state + 1u);
        }
        memset(&ubo, 0, sizeof(ubo));
        ubo.pstep0[0] = ps->pending_dt;
        ubo.pstep0[1] = (float)ps->desc.max_particles;
        ubo.pstep0[2] = (float)ps->spawn_cursor;
        ubo.pstep0[3] = (float)ps->pending_spawn;
        ubo.pstep1[0] = (float)(ps->rng_state & 0x00ffffffu);
        ubo.pstep1[1] = ps->desc.lifetime_min;
        ubo.pstep1[2] = ps->desc.lifetime_max;
        ubo.pstep1[3] = ps->desc.size_start;
        ubo.pstep2[0] = ps->desc.size_end;
        ubo.pstep2[1] = (float)ps->spawn_batch_count;
        ubo.pgravity[0] = ps->desc.gravity.x;
        ubo.pgravity[1] = ps->desc.gravity.y;
        ubo.pgravity[2] = ps->desc.gravity.z;
        ubo.pvel_min[0] = ps->desc.initial_velocity_min.x;
        ubo.pvel_min[1] = ps->desc.initial_velocity_min.y;
        ubo.pvel_min[2] = ps->desc.initial_velocity_min.z;
        ubo.pvel_max[0] = ps->desc.initial_velocity_max.x;
        ubo.pvel_max[1] = ps->desc.initial_velocity_max.y;
        ubo.pvel_max[2] = ps->desc.initial_velocity_max.z;
        ubo.pcol_start[0] = ps->desc.color_start.r;
        ubo.pcol_start[1] = ps->desc.color_start.g;
        ubo.pcol_start[2] = ps->desc.color_start.b;
        ubo.pcol_start[3] = ps->desc.color_start.a;
        ubo.pcol_end[0] = ps->desc.color_end.r;
        ubo.pcol_end[1] = ps->desc.color_end.g;
        ubo.pcol_end[2] = ps->desc.color_end.b;
        ubo.pcol_end[3] = ps->desc.color_end.a;
        {
            uint32_t cum = 0u, bi;
            for (bi = 0u; bi < ps->spawn_batch_count && bi < LNV_R3D_PART_MAX_SPAWN_BATCHES; ++bi) {
                cum += ps->spawn_batches[bi].count;
                ubo.pbatch_end[bi] = (float)cum;
                ubo.pbatch_dt[bi] = ps->spawn_batches[bi].dt_after;
            }
        }

        ps->spawn_cursor = (ps->spawn_cursor + ps->pending_spawn) % ps->desc.max_particles;
        ps->pending_dt = 0.0f;
        ps->pending_spawn = 0u;
        ps->spawn_batch_count = 0u;

        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &ubo, (uint32_t)sizeof(ubo));
        memset(&bg1, 0, sizeof(bg1));
        bg1.binding = 0u;
        bg1.buffer = ps->gpu_buf;
        bgd.entries = &bg1;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);

        groups = (ps->desc.max_particles + 63u) / 64u;
        lnv_gpu_cmd_dispatch(cmd, groups, 1u, 1u);
    }
    if (pass_open) {
        lnv_gpu_cmd_end_compute_pass(cmd);
    }
    return LNV_OK;
}

static LnvResult r3d_get_part_pipeline_(LnvRender3D *r3d, const LnvR3dPartPipeKey_ *key, LnvGpuPipeline *out_pipe)
{
    size_t i;
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState ds;
    LnvGpuPipelineDesc pd;
    LnvR3dPartPipeEntry_ entry;
    LnvResult r;

    for (i = 0u; i < r3d->part_pipes.count; ++i) {
        const LnvR3dPartPipeEntry_ *e = LNV_VEC_AT(&r3d->part_pipes, LnvR3dPartPipeEntry_, i);
        if (memcmp(&e->key, key, sizeof(*key)) == 0) {
            *out_pipe = e->pipe;
            return LNV_OK;
        }
    }

    memset(&ct, 0, sizeof(ct));
    ct.format = key->color_format;
    ct.blend.enabled = true;
    ct.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
    ct.blend.dst_color = (key->blend == LNV_R3D_PARTICLE_BLEND_ADDITIVE)
                             ? LNV_GPU_BLEND_ONE
                             : LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    ct.blend.color_op = LNV_GPU_BLEND_OP_ADD;
    ct.blend.src_alpha = LNV_GPU_BLEND_ONE;
    ct.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    ct.blend.alpha_op = LNV_GPU_BLEND_OP_ADD;

    memset(&ds, 0, sizeof(ds));
    ds.format = key->depth_format;
    ds.depth_test = true;
    ds.depth_write = false;
    ds.depth_compare = key->reverse_z != 0u ? LNV_GPU_COMPARE_GREATER_EQUAL : LNV_GPU_COMPARE_LESS_EQUAL;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = key->use_gpu_buf != 0u ? r3d->vs_particle_gpu : r3d->vs_particle_cpu;
    pd.fragment_shader = r3d->ps_particle;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = key->sample_count;
    pd.depth_stencil = &ds;
    pd.debug_name = key->use_gpu_buf != 0u ? "r3d-particles-gpu" : "r3d-particles-cpu";

    memset(&entry, 0, sizeof(entry));
    entry.key = *key;
    r = lnv_gpu_pipeline_create(r3d->device, &pd, &entry.pipe);
    if (r != LNV_OK) return r;
    r = lnv_vec_push(&r3d->part_pipes, &entry);
    if (r != LNV_OK) {
        lnv_gpu_pipeline_destroy(r3d->device, entry.pipe);
        return r;
    }
    *out_pipe = entry.pipe;
    return LNV_OK;
}

LnvResult lnv_r3d_particles_record_draws_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd,
                                          const LnvR3dFrame *frame, LnvR3dStats *stats)
{
    LnvVec3 cam_right = lnv_vec3_normalize(lnv_vec3(frame->camera.view.m[0], frame->camera.view.m[4], frame->camera.view.m[8]));
    LnvVec3 cam_up = lnv_vec3_normalize(lnv_vec3(frame->camera.view.m[1], frame->camera.view.m[5], frame->camera.view.m[9]));
    uint32_t ubo_align = r3d->gpu_caps.uniform_offset_alignment;
    size_t i;
    if (ubo_align == 0u) ubo_align = 256u;

    for (i = 0u; i < frame->particle_draws.count; ++i) {
        const LnvR3dPartDrawItem_ *it = LNV_VEC_AT(&frame->particle_draws, LnvR3dPartDrawItem_, i);
        LnvR3dParticleSystem_ *ps = (LnvR3dParticleSystem_ *)lnv_handle_table_get(&r3d->particles, it->ps_id);
        LnvR3dPartPipeKey_ pk;
        LnvGpuPipeline pipe = {0};
        LnvR3dPartDrawUbo_ dubo;
        LnvGpuBindGroupEntry bg1[2];
        LnvGpuBindGroupDesc bgd;
        LnvResult r;
        if (ps == NULL) continue;

        memset(&pk, 0, sizeof(pk));
        pk.color_format = r3d->caps.hdr_format;
        pk.depth_format = r3d->caps.depth_format;
        pk.sample_count = frame->msaa_samples;
        pk.reverse_z = r3d->caps.reverse_z_active ? 1u : 0u;
        pk.blend = ps->desc.blend;
        pk.use_gpu_buf = ps->use_gpu_compute ? 1u : 0u;
        r = r3d_get_part_pipeline_(r3d, &pk, &pipe);
        if (r != LNV_OK) return r;

        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        memset(&dubo, 0, sizeof(dubo));
        memcpy(dubo.view_proj, frame->view_proj.m, sizeof(dubo.view_proj));
        memcpy(dubo.world, it->world.m, sizeof(dubo.world));
        dubo.cam_right[0] = cam_right.x; dubo.cam_right[1] = cam_right.y; dubo.cam_right[2] = cam_right.z;
        dubo.cam_up[0] = cam_up.x;       dubo.cam_up[1] = cam_up.y;       dubo.cam_up[2] = cam_up.z;
        dubo.flags[0] = (ps->desc.sprite_texture.id != 0u) ? 1.0f : 0.0f;
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &dubo, (uint32_t)sizeof(dubo));
        stats->upload_bytes += sizeof(dubo);

        memset(bg1, 0, sizeof(bg1));
        bg1[0].binding = 0u;
        bg1[0].texture = (ps->desc.sprite_texture.id != 0u) ? ps->desc.sprite_texture : r3d->default_white;
        bg1[1].binding = 1u;
        bg1[1].sampler = (ps->desc.sampler.id != 0u) ? ps->desc.sampler : r3d->clamp_sampler;
        bgd.entries = bg1;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);

        if (ps->use_gpu_compute) {
            LnvGpuBindGroupEntry bg2;
            memset(&bg2, 0, sizeof(bg2));
            bg2.binding = 0u;
            bg2.buffer = ps->gpu_buf;
            bgd.entries = &bg2;
            bgd.entry_count = 1u;
            lnv_gpu_cmd_set_bind_group(cmd, 2u, &bgd);
            lnv_gpu_cmd_draw(cmd, 6u, ps->desc.max_particles, 0u, 0u);
            stats->draw_calls++;
            stats->total_instances += ps->desc.max_particles;
            stats->triangles += ps->desc.max_particles * 2u;
        } else {
            LnvR3dPartBatchUbo_ batch;
            uint32_t batch_n = 0u;
            uint32_t p_idx;
            /* Zero-initialize so tail uploads never read uninitialized stack bytes (31#14). */
            memset(&batch, 0, sizeof(batch));
            for (p_idx = 0u; p_idx < ps->desc.max_particles; ++p_idx) {
                const LnvR3dParticleRec_ *rec = &ps->cpu_recs[p_idx];
                if (rec->pos_age[3] < 0.0f) continue;
                batch.pos_size[batch_n * 4u + 0u] = rec->pos_age[0];
                batch.pos_size[batch_n * 4u + 1u] = rec->pos_age[1];
                batch.pos_size[batch_n * 4u + 2u] = rec->pos_age[2];
                batch.pos_size[batch_n * 4u + 3u] = rec->size_seed[0];
                memcpy(&batch.color[batch_n * 4u], rec->color, 4u * sizeof(float));
                batch_n++;
                if (batch_n == LNV_R3D_PART_CPU_BATCH_MAX) {
                    LnvGpuTransient tr;
                    LnvGpuBindGroupEntry bg2;
                    r = lnv_gpu_frame_alloc(r3d->device, sizeof(batch), ubo_align, &tr);
                    if (r != LNV_OK) return r;
                    memcpy(tr.data, &batch, sizeof(batch));
                    stats->upload_bytes += sizeof(batch);
                    memset(&bg2, 0, sizeof(bg2));
                    bg2.binding = 0u; bg2.buffer = tr.buffer; bg2.offset = tr.offset; bg2.range = sizeof(batch);
                    bgd.entries = &bg2; bgd.entry_count = 1u;
                    lnv_gpu_cmd_set_bind_group(cmd, 2u, &bgd);
                    lnv_gpu_cmd_draw(cmd, 6u, batch_n, 0u, 0u);
                    stats->draw_calls++;
                    stats->total_instances += batch_n;
                    stats->triangles += batch_n * 2u;
                    batch_n = 0u;
                    memset(&batch, 0, sizeof(batch));
                }
            }
            if (batch_n > 0u) {
                LnvGpuTransient tr;
                LnvGpuBindGroupEntry bg2;
                r = lnv_gpu_frame_alloc(r3d->device, sizeof(batch), ubo_align, &tr);
                if (r != LNV_OK) return r;
                memcpy(tr.data, &batch, sizeof(batch));
                stats->upload_bytes += (uint64_t)batch_n * 32u;
                memset(&bg2, 0, sizeof(bg2));
                bg2.binding = 0u; bg2.buffer = tr.buffer; bg2.offset = tr.offset; bg2.range = sizeof(batch);
                bgd.entries = &bg2; bgd.entry_count = 1u;
                lnv_gpu_cmd_set_bind_group(cmd, 2u, &bgd);
                lnv_gpu_cmd_draw(cmd, 6u, batch_n, 0u, 0u);
                stats->draw_calls++;
                stats->total_instances += batch_n;
                stats->triangles += batch_n * 2u;
            }
        }
    }
    return LNV_OK;
}
