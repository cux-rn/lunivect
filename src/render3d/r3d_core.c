/*
 * Lunivect Render3D - lifecycle, format selection, caps/stats, render targets, pipeline cache,
 * device-loss recovery, and unimplemented Phase 6b/6e/6f stubs (registered in feature-matrix).
 * SPDX-License-Identifier: MIT
 */
#include "r3d_internal.h"
#include "shaders/generated/r3d_core.h"

static bool r3d_is_pow2_(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

static bool r3d_env_is_one_(const char *name)
{
#if defined(_MSC_VER)
    char buf[8];
    size_t len = 0u;
    if (getenv_s(&len, buf, sizeof(buf), name) != 0 || len == 0u) return false;
    return buf[0] == '1' && buf[1] == '\0';
#else
    const char *v = getenv(name);
    return v != NULL && v[0] == '1' && v[1] == '\0';
#endif
}

static uint32_t r3d_clamp_msaa_(uint32_t req, uint32_t max_msaa)
{
    uint32_t s = req == 0u ? 1u : req;
    if (s > max_msaa) s = max_msaa;
    if (s >= 8u && max_msaa >= 8u) return 8u;
    if (s >= 4u && max_msaa >= 4u) return 4u;
    if (s >= 2u && max_msaa >= 2u) return 2u;
    return 1u;
}

static LnvResult r3d_populate_caps_(LnvRender3D *r3d)
{
    static const LnvGpuFormat k_depth_order[4] = {
        LNV_GPU_FORMAT_D32_FLOAT,
        LNV_GPU_FORMAT_D32_FLOAT_S8_UINT,
        LNV_GPU_FORMAT_D24_UNORM_S8_UINT,
        LNV_GPU_FORMAT_D16_UNORM,
    };
    LnvGpuCaps gc = lnv_gpu_caps_init();
    LnvR3dCaps *c = &r3d->caps;
    LnvGpuFormat chosen_depth = LNV_GPU_FORMAT_UNDEFINED;
    LnvGpuFormat chosen_hdr = LNV_GPU_FORMAT_RGBA8_UNORM;
    LnvGpuFormatFeatures hdr_f, depth_f;
    bool hdr_ok = false;
    uint32_t i;
    LnvResult r;

    r = lnv_gpu_device_caps(r3d->device, &gc);
    if (r != LNV_OK) return r;
    r3d->gpu_caps = gc;

    for (i = 0u; i < 4u; ++i) {
        LnvGpuFormatFeatures ff = lnv_gpu_device_format_features(r3d->device, k_depth_order[i]);
        if ((ff & LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL) != 0u) {
            chosen_depth = k_depth_order[i];
            break;
        }
    }
    if (chosen_depth == LNV_GPU_FORMAT_UNDEFINED) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED,
                                "lnv_r3d_create: GPU device exposes no usable depth/stencil format");
    }

    if ((r3d->desc.flags & LNV_R3D_FLAG_DISABLE_HDR) == 0u) {
        LnvGpuFormatFeatures f16 = lnv_gpu_device_format_features(r3d->device, LNV_GPU_FORMAT_RGBA16_FLOAT);
        const LnvGpuFormatFeatures need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET |
                                          LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                                          LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                                          LNV_GPU_FORMAT_FEATURE_SAMPLED;
        if ((f16 & need) == need) {
            chosen_hdr = LNV_GPU_FORMAT_RGBA16_FLOAT;
            hdr_ok = true;
        }
    }

    hdr_f = lnv_gpu_device_format_features(r3d->device, chosen_hdr);
    depth_f = lnv_gpu_device_format_features(r3d->device, chosen_depth);

    r3d->msaa_missing = 0u;
    memset(c, 0, sizeof(*c));
    c->size = (uint32_t)sizeof(*c);
    c->hdr_format = chosen_hdr;
    c->depth_format = chosen_depth;
    if ((gc.features & LNV_GPU_FEATURE_MSAA_RESOLVE) != 0u &&
        (hdr_f & (LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE)) ==
            (LNV_GPU_FORMAT_FEATURE_MSAA | LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE) &&
        (depth_f & LNV_GPU_FORMAT_FEATURE_MSAA) != 0u) {
        c->max_msaa_samples = gc.max_msaa_samples >= 1u ? gc.max_msaa_samples : 1u;
    } else {
        c->max_msaa_samples = 1u;
    }

    c->max_lights_per_frame = LNV_R3D_MAX_FORWARD_LIGHTS;
    c->max_joints_per_skin = LNV_R3D_MAX_JOINTS;
    c->max_morph_targets = LNV_R3D_MAX_MORPH_TARGETS;
    {
        const LnvGpuFeatureFlags need_part = LNV_GPU_FEATURE_COMPUTE | LNV_GPU_FEATURE_STORAGE_BUFFERS |
                                             LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS;
        c->gpu_particles_compute = ((gc.features & need_part) == need_part) &&
                                   !r3d_env_is_one_("LNV_R3D_FORCE_CPU_PARTICLES");
    }
    c->max_particles_gpu = c->gpu_particles_compute ? LNV_R3D_MAX_PARTICLES : 0u;
    c->max_particles_cpu = LNV_R3D_MAX_PARTICLES_CPU;
    c->reverse_z_active = ((gc.features & LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE) != 0u) &&
                          ((r3d->desc.flags & LNV_R3D_FLAG_FORCE_STANDARD_Z) == 0u);
    c->hdr_active = hdr_ok;
    c->csm_uses_texture_array = (gc.features & LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET) != 0u;
    if (r3d_env_is_one_("LNV_R3D_FORCE_CSM_ATLAS")) {
        c->csm_uses_texture_array = false;
    }
    c->forward_plus_active = false;
    c->gpu_morph_storage = (gc.features & LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS) != 0u;
    if (r3d_env_is_one_("LNV_R3D_FORCE_MORPH_TEX")) {
        c->gpu_morph_storage = false;
    }
    return LNV_OK;
}

static LnvResult r3d_upload_defaults_(LnvRender3D *r3d, bool is_create)
{
    static const uint8_t k_white[4] = {255u, 255u, 255u, 255u};
    static const uint8_t k_normal[4] = {128u, 128u, 255u, 255u};
    static const uint8_t k_black[4] = {0u, 0u, 0u, 255u};
    static const float k_zero4[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    LnvResult r;

    if (is_create) {
        LnvGpuTextureDesc td;
        LnvGpuTextureData data;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 1u;
        td.height = 1u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;

        td.debug_name = "r3d-default-white";
        data.data = k_white;
        data.row_pitch = 4u;
        r = lnv_gpu_texture_create(r3d->device, &td, &data, &r3d->default_white);
        if (r != LNV_OK) return r;

        td.debug_name = "r3d-default-normal";
        data.data = k_normal;
        r = lnv_gpu_texture_create(r3d->device, &td, &data, &r3d->default_normal);
        if (r != LNV_OK) return r;

        td.debug_name = "r3d-default-black";
        data.data = k_black;
        r = lnv_gpu_texture_create(r3d->device, &td, &data, &r3d->default_black);
        if (r != LNV_OK) return r;

        if (r3d->caps.gpu_morph_storage) {
            LnvGpuBufferDesc bd;
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = sizeof(k_zero4);
            bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_COPY_DST;
            bd.memory = LNV_GPU_MEMORY_GPU;
            bd.debug_name = "r3d-default-morph-buf";
            return lnv_gpu_buffer_create(r3d->device, &bd, k_zero4, &r3d->default_morph_buf);
        } else {
            td.format = LNV_GPU_FORMAT_RGBA32_FLOAT;
            td.debug_name = "r3d-default-morph-tex";
            data.data = k_zero4;
            data.row_pitch = (uint32_t)sizeof(k_zero4);
            return lnv_gpu_texture_create(r3d->device, &td, &data, &r3d->default_morph_tex);
        }
    } else {
        LnvGpuTextureRegion reg;
        memset(&reg, 0, sizeof(reg));
        reg.width = 1u;
        reg.height = 1u;
        r = lnv_gpu_texture_update(r3d->device, r3d->default_white, &reg, k_white, 4u);
        if (r != LNV_OK) return r;
        r = lnv_gpu_texture_update(r3d->device, r3d->default_normal, &reg, k_normal, 4u);
        if (r != LNV_OK) return r;
        r = lnv_gpu_texture_update(r3d->device, r3d->default_black, &reg, k_black, 4u);
        if (r != LNV_OK) return r;
        if (r3d->caps.gpu_morph_storage && r3d->default_morph_buf.id != 0u) {
            return lnv_gpu_buffer_update(r3d->device, r3d->default_morph_buf, 0u, k_zero4, sizeof(k_zero4));
        }
        if (!r3d->caps.gpu_morph_storage && r3d->default_morph_tex.id != 0u) {
            return lnv_gpu_texture_update(r3d->device, r3d->default_morph_tex, &reg, k_zero4, (uint32_t)sizeof(k_zero4));
        }
        return LNV_OK;
    }
}

static LnvResult r3d_create_shaders_and_samplers_(LnvRender3D *r3d)
{
    LnvGpuShaderDesc sd;
    LnvGpuSamplerDesc smpd;
    LnvResult r;

    if (!lnv_shader_r3d_core_vs_main(r3d->gpu_caps.shader_format, &sd)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED,
                                "lnv_r3d_create: no built-in Render3D vs_main bytecode for shader format %u",
                                (unsigned)r3d->gpu_caps.shader_format);
    }
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_main);
    if (r != LNV_OK) return r;

    if (!lnv_shader_r3d_core_ps_pbr(r3d->gpu_caps.shader_format, &sd)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing ps_pbr bytecode");
    }
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_pbr);
    if (r != LNV_OK) return r;

    if (!lnv_shader_r3d_core_vs_shadow(r3d->gpu_caps.shader_format, &sd)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing vs_shadow bytecode");
    }
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_shadow);
    if (r != LNV_OK) return r;

    if (r3d->caps.gpu_morph_storage) {
        if (!lnv_shader_r3d_core_vs_skinned(r3d->gpu_caps.shader_format, &sd)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing vs_skinned bytecode");
        }
        r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_skinned);
        if (r != LNV_OK) return r;

        if (!lnv_shader_r3d_core_vs_shadow_skinned(r3d->gpu_caps.shader_format, &sd)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing vs_shadow_skinned bytecode");
        }
        r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_shadow_skinned);
        if (r != LNV_OK) return r;
    } else {
        if (!lnv_shader_r3d_core_vs_skinned_tex(r3d->gpu_caps.shader_format, &sd)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing vs_skinned_tex bytecode");
        }
        r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_skinned);
        if (r != LNV_OK) return r;

        if (!lnv_shader_r3d_core_vs_shadow_skinned_tex(r3d->gpu_caps.shader_format, &sd)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED,
                                    "lnv_r3d_create: missing vs_shadow_skinned_tex bytecode");
        }
        r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_shadow_skinned);
        if (r != LNV_OK) return r;
    }

    if (!lnv_shader_r3d_core_vs_fullscreen(r3d->gpu_caps.shader_format, &sd)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing vs_fullscreen bytecode");
    }
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_fullscreen);
    if (r != LNV_OK) return r;

    if (!lnv_shader_r3d_core_ps_tonemap(r3d->gpu_caps.shader_format, &sd)) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED, "lnv_r3d_create: missing ps_tonemap bytecode");
    }
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_tonemap);
    if (r != LNV_OK) return r;

    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    smpd.min_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mag_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mip_filter = LNV_GPU_FILTER_LINEAR;
    smpd.address_u = LNV_GPU_ADDRESS_REPEAT;
    smpd.address_v = LNV_GPU_ADDRESS_REPEAT;
    smpd.address_w = LNV_GPU_ADDRESS_REPEAT;
    smpd.debug_name = "r3d-default-repeat";
    r = lnv_gpu_sampler_create(r3d->device, &smpd, &r3d->default_sampler);
    if (r != LNV_OK) return r;

    smpd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    smpd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    smpd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    smpd.debug_name = "r3d-clamp-linear";
    return lnv_gpu_sampler_create(r3d->device, &smpd, &r3d->clamp_sampler);
}

static void r3d_targets_free_(LnvRender3D *r3d, LnvR3dTargets_ *t)
{
    if (t->stamp != 0u && t->stamp == r3d->csm_stamp) lnv_r3d_csm_free_target_(r3d);
    lnv_gpu_texture_destroy(r3d->device, t->hdr_color);
    lnv_gpu_texture_destroy(r3d->device, t->hdr_msaa_color);
    lnv_gpu_texture_destroy(r3d->device, t->depth_tex);
    lnv_gpu_texture_destroy(r3d->device, t->bloom_a);
    lnv_gpu_texture_destroy(r3d->device, t->bloom_b);
    lnv_gpu_texture_destroy(r3d->device, t->aa_ldr);
    memset(t, 0, sizeof(*t));
}

uint64_t lnv_r3d_last_stamp_(const LnvRender3D *r3d) { return r3d->rt.stamp; }

void lnv_r3d_release_targets_(LnvRender3D *r3d, uint64_t stamp)
{
    int64_t now = lnv_time_now_ns();
    uint32_t i;
    for (i = 0u; i <= LNV_R3D_PARKED_TARGETS_; ++i) {
        LnvR3dTargets_ *t = i == 0u ? &r3d->rt : &r3d->parked[i - 1u];
        if (t->w == 0u) continue;
        if (t->stamp == stamp || now - t->used_ns > LNV_R3D_TARGETS_KEPT_NS_) r3d_targets_free_(r3d, t);
    }
}

/* Makes `rt` a set of that size. Up to three sizes are kept, so that views of different sizes that are drawn in turn do not make their
 * textures again in every frame; a size that has not been drawn for two seconds goes, so that a window that is being resized does not
 * leave two old ones behind. */
LnvResult lnv_r3d_ensure_targets_(LnvRender3D *r3d, uint32_t w, uint32_t h, uint32_t msaa)
{
    LnvGpuTextureDesc td;
    LnvResult r;
    int64_t now = lnv_time_now_ns();
    uint32_t i, at = 0u;

    if (r3d->rt.w != w || r3d->rt.h != h || r3d->rt.msaa != msaa) {
        for (i = 0u; i < LNV_R3D_PARKED_TARGETS_; ++i) {
            const LnvR3dTargets_ *t = &r3d->parked[i];
            if (t->w == w && t->h == h && t->msaa == msaa) break;
            if (t->used_ns < r3d->parked[at].used_ns) at = i;
        }
        if (i < LNV_R3D_PARKED_TARGETS_) {
            LnvR3dTargets_ t = r3d->parked[i];
            r3d->parked[i] = r3d->rt;
            r3d->rt = t;
        } else if (r3d->rt.w != 0u) {
            r3d_targets_free_(r3d, &r3d->parked[at]);
            r3d->parked[at] = r3d->rt;
            memset(&r3d->rt, 0, sizeof(r3d->rt));
        }
    }
    for (i = 0u; i < LNV_R3D_PARKED_TARGETS_; ++i) {
        if (r3d->parked[i].w != 0u && now - r3d->parked[i].used_ns > LNV_R3D_TARGETS_KEPT_NS_) r3d_targets_free_(r3d, &r3d->parked[i]);
    }
    r3d->rt.used_ns = now;
    r3d->rt.stamp = ++r3d->frames;
    if (r3d->rt.w != 0u) return LNV_OK;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = r3d->caps.hdr_format;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "r3d-hdr-color";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->rt.hdr_color);
    if (r != LNV_OK) {
        r3d_targets_free_(r3d, &r3d->rt);
        return r;
    }

    if (msaa > 1u) {
        td.sample_count = msaa;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        td.debug_name = "r3d-hdr-msaa-color";
        r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->rt.hdr_msaa_color);
        if (r != LNV_OK) {
            r3d_targets_free_(r3d, &r3d->rt);
            return r;
        }
    }

    td.format = r3d->caps.depth_format;
    td.sample_count = msaa;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    td.debug_name = "r3d-depth";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->rt.depth_tex);
    if (r != LNV_OK) {
        r3d_targets_free_(r3d, &r3d->rt);
        return r;
    }

    r3d->rt.w = w;
    r3d->rt.h = h;
    r3d->rt.msaa = msaa;
    return LNV_OK;
}

LnvResult lnv_r3d_get_pbr_pipeline_(LnvRender3D *r3d, const LnvR3dPipeKey_ *key, LnvGpuPipeline *out_pipe)
{
    size_t i;
    LnvGpuVertexBufferLayout vbls[2];
    LnvGpuVertexAttribute attrs[8];
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState ds;
    LnvGpuPipelineDesc pd;
    LnvR3dPipeEntry_ entry;
    LnvResult r;

    for (i = 0u; i < r3d->pbr_pipes.count; ++i) {
        const LnvR3dPipeEntry_ *e = LNV_VEC_AT(&r3d->pbr_pipes, LnvR3dPipeEntry_, i);
        if (memcmp(&e->key, key, sizeof(*key)) == 0) {
            *out_pipe = e->pipe;
            return LNV_OK;
        }
    }

    memset(vbls, 0, sizeof(vbls));
    vbls[0].stride = (uint32_t)sizeof(LnvR3dVertex_);
    vbls[0].step = LNV_GPU_STEP_VERTEX;
    vbls[1].stride = (uint32_t)sizeof(LnvR3dSkinVertex_);
    vbls[1].step = LNV_GPU_STEP_VERTEX;

    memset(attrs, 0, sizeof(attrs));
    attrs[0].location = 0u; attrs[0].format = LNV_GPU_VERTEX_FLOAT3;   attrs[0].offset = (uint32_t)offsetof(LnvR3dVertex_, pos);           attrs[0].buffer = 0u;
    attrs[1].location = 1u; attrs[1].format = LNV_GPU_VERTEX_FLOAT3;   attrs[1].offset = (uint32_t)offsetof(LnvR3dVertex_, normal);        attrs[1].buffer = 0u;
    attrs[2].location = 2u; attrs[2].format = LNV_GPU_VERTEX_FLOAT4;   attrs[2].offset = (uint32_t)offsetof(LnvR3dVertex_, tangent);       attrs[2].buffer = 0u;
    attrs[3].location = 3u; attrs[3].format = LNV_GPU_VERTEX_FLOAT4;   attrs[3].offset = (uint32_t)offsetof(LnvR3dVertex_, uv01);          attrs[3].buffer = 0u;
    attrs[4].location = 4u; attrs[4].format = LNV_GPU_VERTEX_UNORM8X4; attrs[4].offset = (uint32_t)offsetof(LnvR3dVertex_, color);         attrs[4].buffer = 0u;
    attrs[5].location = 5u; attrs[5].format = LNV_GPU_VERTEX_UINT8X4;  attrs[5].offset = (uint32_t)offsetof(LnvR3dSkinVertex_, joints);    attrs[5].buffer = 1u;
    attrs[6].location = 6u; attrs[6].format = LNV_GPU_VERTEX_FLOAT4;   attrs[6].offset = (uint32_t)offsetof(LnvR3dSkinVertex_, weights);   attrs[6].buffer = 1u;
    attrs[7].location = 7u; attrs[7].format = LNV_GPU_VERTEX_UINT32;   attrs[7].offset = (uint32_t)offsetof(LnvR3dSkinVertex_, vertex_id); attrs[7].buffer = 1u;

    memset(&ct, 0, sizeof(ct));
    ct.format = key->color_format;
    if (key->alpha_mode == LNV_R3D_ALPHA_BLEND) {
        ct.blend.enabled = true;
        ct.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
        ct.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        ct.blend.color_op = LNV_GPU_BLEND_OP_ADD;
        ct.blend.src_alpha = LNV_GPU_BLEND_ONE;
        ct.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        ct.blend.alpha_op = LNV_GPU_BLEND_OP_ADD;
    }

    memset(&ds, 0, sizeof(ds));
    ds.format = key->depth_format;
    ds.depth_test = true;
    ds.depth_write = (key->alpha_mode != LNV_R3D_ALPHA_BLEND);
    ds.depth_compare = key->reverse_z != 0u ? LNV_GPU_COMPARE_GREATER_EQUAL : LNV_GPU_COMPARE_LESS_EQUAL;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = key->skinned != 0u ? r3d->vs_skinned : r3d->vs_main;
    if (key->custom_shader_id != 0u) {
        const LnvR3dShader_ *sh = (const LnvR3dShader_ *)lnv_handle_table_get(&r3d->shaders, key->custom_shader_id);
        if (sh == NULL) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_STALE_HANDLE, "r3d: stale custom LnvR3dShader handle");
        }
        pd.fragment_shader = sh->frag_shader;
    } else {
        pd.fragment_shader = r3d->ps_pbr;
    }
    pd.vertex_buffers = vbls;
    pd.vertex_buffer_count = key->skinned != 0u ? 2u : 1u;
    pd.attributes = attrs;
    pd.attribute_count = key->skinned != 0u ? 8u : 5u;
    pd.topology = key->topology;
    pd.cull_mode = key->double_sided != 0u ? LNV_GPU_CULL_NONE : LNV_GPU_CULL_BACK;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = key->sample_count;
    pd.depth_stencil = &ds;
    pd.debug_name = key->skinned != 0u ? "r3d-pbr-skinned" : "r3d-pbr";

    memset(&entry, 0, sizeof(entry));
    entry.key = *key;
    r = lnv_gpu_pipeline_create(r3d->device, &pd, &entry.pipe);
    if (r != LNV_OK) return r;
    r = lnv_vec_push(&r3d->pbr_pipes, &entry);
    if (r != LNV_OK) {
        lnv_gpu_pipeline_destroy(r3d->device, entry.pipe);
        return r;
    }
    *out_pipe = entry.pipe;
    return LNV_OK;
}

LnvResult lnv_r3d_get_post_pipeline_(LnvRender3D *r3d, const LnvR3dPostPipeKey_ *key, LnvGpuPipeline *out_pipe)
{
    size_t i;
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    LnvR3dPostPipeEntry_ entry;
    LnvResult r;

    for (i = 0u; i < r3d->post_pipes.count; ++i) {
        const LnvR3dPostPipeEntry_ *e = LNV_VEC_AT(&r3d->post_pipes, LnvR3dPostPipeEntry_, i);
        if (memcmp(&e->key, key, sizeof(*key)) == 0) {
            *out_pipe = e->pipe;
            return LNV_OK;
        }
    }

    memset(&ct, 0, sizeof(ct));
    ct.format = key->color_format;
    if (key->alpha_blend != 0u) {
        ct.blend.enabled = true;
        ct.blend.src_color = LNV_GPU_BLEND_ONE;
        ct.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        ct.blend.color_op = LNV_GPU_BLEND_OP_ADD;
        ct.blend.src_alpha = LNV_GPU_BLEND_ONE;
        ct.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        ct.blend.alpha_op = LNV_GPU_BLEND_OP_ADD;
    }

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r3d->vs_fullscreen;
    pd.fragment_shader = r3d->ps_tonemap;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = 1u;
    pd.debug_name = "r3d-tonemap";

    memset(&entry, 0, sizeof(entry));
    entry.key = *key;
    r = lnv_gpu_pipeline_create(r3d->device, &pd, &entry.pipe);
    if (r != LNV_OK) return r;
    r = lnv_vec_push(&r3d->post_pipes, &entry);
    if (r != LNV_OK) {
        lnv_gpu_pipeline_destroy(r3d->device, entry.pipe);
        return r;
    }
    *out_pipe = entry.pipe;
    return LNV_OK;
}

LnvResult lnv_r3d_recover_if_needed_(LnvRender3D *r3d)
{
    uint64_t gen = lnv_gpu_device_generation(r3d->device);
    LnvResult r;
    if (gen == r3d->gpu_generation) return LNV_OK;

    /* After lnv_gpu_device_recover, GPU handles stay valid and objects are recreated by GPU,
     * but texture/buffer contents are undefined; re-upload defaults and RETAIN_CPU_COPY meshes. */
    r = r3d_populate_caps_(r3d);
    if (r != LNV_OK) return r;
    r = r3d_upload_defaults_(r3d, false);
    if (r != LNV_OK) return r;
    r = lnv_r3d_mesh_reupload_retained_(r3d, gen);
    if (r != LNV_OK) return r;
    {
        static const uint8_t k_black4[4] = {0u, 0u, 0u, 255u};
        uint32_t face;
        for (face = 0u; face < 6u; ++face) {
            LnvGpuTextureRegion reg;
            memset(&reg, 0, sizeof(reg));
            reg.width = 1u;
            reg.height = 1u;
            reg.layer = face;
            r = lnv_gpu_texture_update(r3d->device, r3d->default_cube_black, &reg, k_black4, 4u);
            if (r != LNV_OK) return r;
        }
    }
    lnv_r3d_ibl_mark_dirty_(r3d);
    lnv_r3d_pp_part_mark_dirty_(r3d);
    r3d->gpu_generation = gen;
    return LNV_OK;
}

LnvResult lnv_r3d_create(LnvGpuDevice *device, const LnvR3dDesc *desc, LnvRender3D **out_r3d)
{
    LnvContext *ctx;
    const LnvAllocator *a;
    LnvR3dDesc d;
    LnvRender3D *r3d;
    LnvResult r;

    if (out_r3d != NULL) *out_r3d = NULL;
    if (device == NULL || out_r3d == NULL) return LNV_ERR_INVALID_ARGUMENT;
    ctx = lnv_gpu_device_context(device);
    if (ctx == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(ctx);
    if (r != LNV_OK) return r;

    d = lnv_r3d_desc_init();
    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(LnvR3dDesc)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_create: invalid LnvR3dDesc size %u", desc->size);
        }
        if ((desc->flags & ~(LNV_R3D_FLAG_DISABLE_HDR | LNV_R3D_FLAG_FORCE_STANDARD_Z |
                             LNV_R3D_FLAG_DISABLE_FORWARD_PLUS)) != 0u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_create: unknown flags 0x%x", (unsigned)desc->flags);
        }
        if (desc->default_msaa_samples != 0u && desc->default_msaa_samples != 1u &&
            desc->default_msaa_samples != 2u && desc->default_msaa_samples != 4u &&
            desc->default_msaa_samples != 8u) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_create: default_msaa_samples must be 0, 1, 2, 4, or 8");
        }
        if (desc->shadow_map_size != 0u &&
            (!r3d_is_pow2_(desc->shadow_map_size) || desc->shadow_map_size < 256u || desc->shadow_map_size > 4096u)) {
            return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_create: shadow_map_size must be a power of two in 256..4096");
        }
        if (desc->max_draw_items > LNV_R3D_MAX_DRAW_ITEMS_HARD) {
            return lnv_context_fail(ctx, LNV_ERR_LIMIT_EXCEEDED,
                                    "lnv_r3d_create: max_draw_items %u exceeds hard cap %u",
                                    desc->max_draw_items, LNV_R3D_MAX_DRAW_ITEMS_HARD);
        }
        d = *desc;
    }

    a = lnv_context_allocator(ctx);
    r3d = (LnvRender3D *)lnv_alloc(a, sizeof(LnvRender3D), LNV_ALIGNOF(LnvRender3D));
    if (r3d == NULL) return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_r3d_create: out of memory");
    memset(r3d, 0, sizeof(*r3d));
    r3d->device = device;
    r3d->ctx = ctx;
    r3d->allocator = a;
    r3d->desc = d;
    r3d->max_draw_items = d.max_draw_items != 0u ? d.max_draw_items : LNV_R3D_DEFAULT_MAX_DRAWS;
    r3d->gpu_generation = lnv_gpu_device_generation(device);
    r3d->last_stats = lnv_r3d_stats_init();
    r3d->frame.r3d = r3d;

    lnv_vec_init(&r3d->pbr_pipes, a, sizeof(LnvR3dPipeEntry_), LNV_ALIGNOF(LnvR3dPipeEntry_));
    lnv_vec_init(&r3d->post_pipes, a, sizeof(LnvR3dPostPipeEntry_), LNV_ALIGNOF(LnvR3dPostPipeEntry_));
    lnv_vec_init(&r3d->frame.items, a, sizeof(LnvR3dDrawItem_), LNV_ALIGNOF(LnvR3dDrawItem_));
    lnv_vec_init(&r3d->frame.instances, a, sizeof(LnvR3dInstanceGpu_), LNV_ALIGNOF(LnvR3dInstanceGpu_));
    lnv_vec_init(&r3d->frame.inst_meta, a, sizeof(LnvR3dInstMeta_), LNV_ALIGNOF(LnvR3dInstMeta_));
    lnv_vec_init(&r3d->frame.order, a, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    lnv_vec_init(&r3d->frame.skin_draws, a, sizeof(LnvR3dSkinDraw_), LNV_ALIGNOF(LnvR3dSkinDraw_));
    lnv_vec_init(&r3d->frame.skin_joints, a, sizeof(float), LNV_ALIGNOF(float));

    lnv_context_object_created(ctx);

    r = lnv_handle_table_init(&r3d->meshes, a, sizeof(LnvR3dMesh_), LNV_ALIGNOF(LnvR3dMesh_),
                              LNV_HANDLE_TAG_R3D_MESH, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&r3d->materials, a, sizeof(LnvR3dMaterial_), LNV_ALIGNOF(LnvR3dMaterial_),
                              LNV_HANDLE_TAG_R3D_MATERIAL, 0u);
    if (r != LNV_OK) goto fail;
    r = lnv_handle_table_init(&r3d->shaders, a, sizeof(LnvR3dShader_), LNV_ALIGNOF(LnvR3dShader_),
                              LNV_HANDLE_TAG_R3D_SHADER, 0u);
    if (r != LNV_OK) goto fail;

    r = lnv_vec_reserve(&r3d->pbr_pipes, 16u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->post_pipes, 8u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->frame.items, 256u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->frame.instances, 256u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->frame.inst_meta, 256u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->frame.order, 256u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->frame.skin_draws, 16u);
    if (r != LNV_OK) goto fail;
    r = lnv_vec_reserve(&r3d->frame.skin_joints, (size_t)LNV_R3D_MAX_JOINTS * 12u);
    if (r != LNV_OK) goto fail;

    r = r3d_populate_caps_(r3d);
    if (r != LNV_OK) goto fail;

    r3d->desc.default_msaa_samples = r3d_clamp_msaa_(d.default_msaa_samples, r3d->caps.max_msaa_samples);

    r = r3d_create_shaders_and_samplers_(r3d);
    if (r != LNV_OK) goto fail;
    r = r3d_upload_defaults_(r3d, true);
    if (r != LNV_OK) goto fail;
    r = lnv_r3d_ibl_init_(r3d);
    if (r != LNV_OK) goto fail;
    r = lnv_r3d_pp_part_init_(r3d);
    if (r != LNV_OK) goto fail;

    *out_r3d = r3d;
    return LNV_OK;

fail:
    lnv_r3d_destroy(r3d);
    return r;
}

void lnv_r3d_destroy(LnvRender3D *r3d)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    size_t i;
    LnvContext *ctx;
    const LnvAllocator *a;

    if (r3d == NULL) return;
    ctx = r3d->ctx;
    a = r3d->allocator;

    if (r3d->frame.active) {
        LNV_LOG_WARNF(ctx, "render3d", "lnv_r3d_destroy called while an LnvR3dFrame is still open");
        r3d->frame.active = false;
    }
    lnv_watch_gone_(&r3d->watching);

    while (lnv_handle_table_next(&r3d->meshes, &cursor, &h, &payload)) {
        lnv_r3d_mesh_free_payload_(r3d, (LnvR3dMesh_ *)payload);
    }
    cursor = 0u;
    h = 0u;
    payload = NULL;
    while (lnv_handle_table_next(&r3d->shaders, &cursor, &h, &payload)) {
        LnvR3dShader_ *sh = (LnvR3dShader_ *)payload;
        lnv_gpu_shader_destroy(r3d->device, sh->frag_shader);
    }
    lnv_handle_table_destroy(&r3d->meshes);
    lnv_handle_table_destroy(&r3d->materials);
    lnv_handle_table_destroy(&r3d->shaders);

    for (i = 0u; i < r3d->pbr_pipes.count; ++i) {
        LnvR3dPipeEntry_ *e = LNV_VEC_AT(&r3d->pbr_pipes, LnvR3dPipeEntry_, i);
        lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
    }
    for (i = 0u; i < r3d->post_pipes.count; ++i) {
        LnvR3dPostPipeEntry_ *e = LNV_VEC_AT(&r3d->post_pipes, LnvR3dPostPipeEntry_, i);
        lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
    }
    lnv_vec_destroy(&r3d->pbr_pipes);
    lnv_vec_destroy(&r3d->post_pipes);
    lnv_vec_destroy(&r3d->frame.items);
    lnv_vec_destroy(&r3d->frame.instances);
    lnv_vec_destroy(&r3d->frame.inst_meta);
    lnv_vec_destroy(&r3d->frame.order);
    lnv_vec_destroy(&r3d->frame.skin_draws);
    lnv_vec_destroy(&r3d->frame.skin_joints);

    r3d_targets_free_(r3d, &r3d->rt);
    for (i = 0u; i < LNV_R3D_PARKED_TARGETS_; ++i) r3d_targets_free_(r3d, &r3d->parked[i]);
    lnv_r3d_pp_part_shutdown_(r3d);
    lnv_r3d_ibl_shutdown_(r3d);
    lnv_gpu_buffer_destroy(r3d->device, r3d->default_morph_buf);
    lnv_gpu_texture_destroy(r3d->device, r3d->default_morph_tex);
    lnv_gpu_texture_destroy(r3d->device, r3d->default_white);
    lnv_gpu_texture_destroy(r3d->device, r3d->default_normal);
    lnv_gpu_texture_destroy(r3d->device, r3d->default_black);
    lnv_gpu_sampler_destroy(r3d->device, r3d->default_sampler);
    lnv_gpu_sampler_destroy(r3d->device, r3d->clamp_sampler);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_main);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_pbr);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_shadow);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_skinned);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_shadow_skinned);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_fullscreen);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_tonemap);

    lnv_context_object_destroyed(ctx);
    lnv_free(a, r3d, sizeof(LnvRender3D), LNV_ALIGNOF(LnvRender3D));
}

LnvResult lnv_r3d_caps(const LnvRender3D *r3d, LnvR3dCaps *out_caps)
{
    uint32_t n;
    if (r3d == NULL || out_caps == NULL || out_caps->size < (uint32_t)sizeof(uint32_t)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    n = out_caps->size < (uint32_t)sizeof(LnvR3dCaps) ? out_caps->size : (uint32_t)sizeof(LnvR3dCaps);
    memcpy(out_caps, &r3d->caps, n);
    out_caps->size = n;
    return LNV_OK;
}

LnvResult lnv_r3d_stats(const LnvRender3D *r3d, LnvR3dStats *out_stats)
{
    uint32_t n;
    LnvResult r;
    if (r3d == NULL || out_stats == NULL || out_stats->size < (uint32_t)sizeof(uint32_t)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    n = out_stats->size < (uint32_t)sizeof(LnvR3dStats) ? out_stats->size : (uint32_t)sizeof(LnvR3dStats);
    memcpy(out_stats, &r3d->last_stats, n);
    out_stats->size = n;
    return LNV_OK;
}

/* ---- Custom 3D Shaders (Phase 6f / T6-R3D-02, RFC-0024 §2.7) ------------------------------- */

LnvResult lnv_r3d_shader_create(LnvRender3D *r3d, const LnvR3dShaderDesc *desc, LnvR3dShader *out_shader)
{
    const LnvGpuShaderDesc *chosen = NULL;
    LnvGpuShader frag = {0};
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dShader_ *sh;
    uint32_t i;
    LnvResult r;

    if (out_shader != NULL) out_shader->id = 0u;
    if (r3d == NULL || desc == NULL || out_shader == NULL || desc->size < (uint32_t)sizeof(LnvR3dShaderDesc)) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;

    if (desc->mode != LNV_R3D_SHADER_SURFACE_PBR && desc->mode != LNV_R3D_SHADER_UNLIT) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_shader_create: unknown shader mode %u",
                                (unsigned)desc->mode);
    }
    if (desc->uniform_size > LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_LIMIT_EXCEEDED,
                                "lnv_r3d_shader_create: uniform_size %u exceeds max %u",
                                desc->uniform_size, LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE);
    }
    if (desc->fragment == NULL || desc->fragment_count == 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_shader_create: fragment descriptor array required");
    }

    for (i = 0u; i < desc->fragment_count; ++i) {
        if (desc->fragment[i].format == r3d->gpu_caps.shader_format) {
            chosen = &desc->fragment[i];
            break;
        }
    }
    if (chosen == NULL) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_UNSUPPORTED,
                                "lnv_r3d_shader_create: no fragment bytecode matches device shader format");
    }
    if (chosen->stage != LNV_GPU_STAGE_FRAGMENT) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_shader_create: shader stage must be LNV_GPU_STAGE_FRAGMENT");
    }

    r = lnv_gpu_shader_create(r3d->device, chosen, &frag);
    if (r != LNV_OK) return r;

    r = lnv_handle_table_create(&r3d->shaders, &handle, &payload);
    if (r != LNV_OK) {
        lnv_gpu_shader_destroy(r3d->device, frag);
        return r;
    }
    sh = (LnvR3dShader_ *)payload;
    memset(sh, 0, sizeof(*sh));
    sh->mode = desc->mode;
    sh->uniform_size = desc->uniform_size;
    sh->frag_shader = frag;
    {
        const char *dn = (desc->debug_name != NULL && desc->debug_name[0] != '\0') ? desc->debug_name : "r3d-custom";
        size_t n = strlen(dn);
        if (n >= LNV_GPU_DEBUG_NAME_MAX) n = LNV_GPU_DEBUG_NAME_MAX - 1u;
        memcpy(sh->debug_name, dn, n);
        sh->debug_name[n] = '\0';
    }
    out_shader->id = handle;
    return LNV_OK;
}

void lnv_r3d_shader_destroy(LnvRender3D *r3d, LnvR3dShader shader)
{
    LnvR3dShader_ *sh;
    size_t i;
    if (r3d == NULL || shader.id == 0u) return;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) return;
    sh = (LnvR3dShader_ *)lnv_handle_table_get(&r3d->shaders, shader.id);
    if (sh == NULL) return;

    /* Evict any cached PBR pipelines that reference this custom shader. */
    i = 0u;
    while (i < r3d->pbr_pipes.count) {
        LnvR3dPipeEntry_ *e = LNV_VEC_AT(&r3d->pbr_pipes, LnvR3dPipeEntry_, i);
        if (e->key.custom_shader_id == shader.id) {
            lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
            *e = *LNV_VEC_AT(&r3d->pbr_pipes, LnvR3dPipeEntry_, r3d->pbr_pipes.count - 1u);
            r3d->pbr_pipes.count--;
        } else {
            i++;
        }
    }

    lnv_gpu_shader_destroy(r3d->device, sh->frag_shader);
    (void)lnv_handle_table_release(&r3d->shaders, shader.id);
    lnv_watch_tell_(r3d->watching);
}

/* Internal cross-module accessors for Lunivect::Scene3D (not exported as LNV_API). */
void lnv_r3d_watch_(LnvRender3D *r3d, LnvWatch_ *watch)
{
    lnv_watch_add_(&r3d->watching, watch);
}

#ifdef __cplusplus
extern "C" {
#endif
LnvContext *lnv_r3d_get_context_(const LnvRender3D *r3d)
{
    return r3d != NULL ? r3d->ctx : NULL;
}

LnvGpuDevice *lnv_r3d_get_device_(const LnvRender3D *r3d)
{
    return r3d != NULL ? r3d->device : NULL;
}
#ifdef __cplusplus
}
#endif
