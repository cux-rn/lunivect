/*
 * Lunivect Render3D - split-sum IBL (BRDF LUT, equirect/cubemap/procedural sky prefilter,
 * skybox) and directional Cascaded Shadow Maps (CSM + hardware PCF) (T6-R3D-01 Part 2, RFC-0024).
 * SPDX-License-Identifier: MIT
 */
#include "r3d_internal.h"
#include "shaders/generated/r3d_ibl.h"

static bool r3d_ibl_is_pow2_(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

static LnvResult r3d_create_ibl_pipe_(LnvRender3D *r3d, LnvGpuShader ps, LnvGpuFormat fmt, const char *name,
                                      LnvGpuPipeline *out_pipe)
{
    LnvGpuColorTarget ct;
    LnvGpuPipelineDesc pd;
    memset(&ct, 0, sizeof(ct));
    ct.format = fmt;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r3d->vs_ibl_quad;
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

static void r3d_env_free_payload_(LnvRender3D *r3d, LnvR3dEnv_ *e)
{
    LnvGpuTexture zero = {0};
    if (e == NULL) return;
    lnv_gpu_texture_destroy(r3d->device, e->radiance_cube);
    lnv_gpu_texture_destroy(r3d->device, e->irradiance_cube);
    lnv_gpu_texture_destroy(r3d->device, e->prefilter_cube);
    e->radiance_cube = zero;
    e->irradiance_cube = zero;
    e->prefilter_cube = zero;
}

LnvResult lnv_r3d_ibl_init_(LnvRender3D *r3d)
{
    static const LnvGpuFormat k_shadow_order[4] = {
        LNV_GPU_FORMAT_D32_FLOAT,
        LNV_GPU_FORMAT_D24_UNORM_S8_UINT,
        LNV_GPU_FORMAT_D16_UNORM,
        LNV_GPU_FORMAT_D32_FLOAT_S8_UINT,
    };
    static const uint8_t k_black4[4] = {0u, 0u, 0u, 255u};
    LnvGpuShaderDesc sd;
    LnvGpuSamplerDesc smpd;
    LnvGpuTextureDesc td;
    LnvGpuTextureData cube_init[6];
    uint32_t i;
    LnvResult r;

    r = lnv_handle_table_init(&r3d->envs, r3d->allocator, sizeof(LnvR3dEnv_), LNV_ALIGNOF(LnvR3dEnv_),
                              LNV_HANDLE_TAG_R3D_ENV, 0u);
    if (r != LNV_OK) return r;

    lnv_vec_init(&r3d->shadow_pipes, r3d->allocator, sizeof(LnvR3dShadowPipeEntry_),
                 LNV_ALIGNOF(LnvR3dShadowPipeEntry_));
    lnv_vec_init(&r3d->skybox_pipes, r3d->allocator, sizeof(LnvR3dSkyboxPipeEntry_),
                 LNV_ALIGNOF(LnvR3dSkyboxPipeEntry_));
    r = lnv_vec_reserve(&r3d->shadow_pipes, 8u);
    if (r != LNV_OK) return r;
    r = lnv_vec_reserve(&r3d->skybox_pipes, 8u);
    if (r != LNV_OK) return r;

    /* Shadow depth format (must support DEPTH_STENCIL | SAMPLED). */
    r3d->shadow_depth_format = LNV_GPU_FORMAT_UNDEFINED;
    for (i = 0u; i < 4u; ++i) {
        LnvGpuFormatFeatures ff = lnv_gpu_device_format_features(r3d->device, k_shadow_order[i]);
        if ((ff & (LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL | LNV_GPU_FORMAT_FEATURE_SAMPLED)) ==
            (LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL | LNV_GPU_FORMAT_FEATURE_SAMPLED)) {
            r3d->shadow_depth_format = k_shadow_order[i];
            break;
        }
    }
    r3d->shadow_map_size = r3d->desc.shadow_map_size != 0u ? r3d->desc.shadow_map_size : LNV_R3D_DEFAULT_SHADOW_SIZE;

    /* BRDF LUT format: prefer RG16_FLOAT, else HDR format. */
    {
        LnvGpuFormatFeatures fg = lnv_gpu_device_format_features(r3d->device, LNV_GPU_FORMAT_RG16_FLOAT);
        const LnvGpuFormatFeatures need = LNV_GPU_FORMAT_FEATURE_RENDER_TARGET |
                                          LNV_GPU_FORMAT_FEATURE_SAMPLED |
                                          LNV_GPU_FORMAT_FEATURE_FILTERABLE;
        r3d->brdf_lut_format = ((fg & need) == need) ? LNV_GPU_FORMAT_RG16_FLOAT : r3d->caps.hdr_format;
    }

    /* Compile IBL + Skybox shaders. */
    if (!lnv_shader_r3d_ibl_vs_ibl_quad(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_ibl_quad);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_brdf_lut(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_brdf_lut);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_equirect_to_cube(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_equirect_to_cube);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_cube_copy(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_cube_copy);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_procedural_sky(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_procedural_sky);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_irradiance(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_irradiance);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_prefilter(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_prefilter);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_vs_skybox(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->vs_skybox);
    if (r != LNV_OK) return r;
    if (!lnv_shader_r3d_ibl_ps_skybox(r3d->gpu_caps.shader_format, &sd)) return LNV_ERR_UNSUPPORTED;
    r = lnv_gpu_shader_create(r3d->device, &sd, &r3d->ps_skybox);
    if (r != LNV_OK) return r;

    /* Pipelines for IBL baking. */
    r = r3d_create_ibl_pipe_(r3d, r3d->ps_brdf_lut, r3d->brdf_lut_format, "r3d-brdf-lut", &r3d->pipe_brdf_lut);
    if (r != LNV_OK) return r;
    r = r3d_create_ibl_pipe_(r3d, r3d->ps_equirect_to_cube, r3d->caps.hdr_format, "r3d-eq2cube",
                             &r3d->pipe_equirect_to_cube);
    if (r != LNV_OK) return r;
    r = r3d_create_ibl_pipe_(r3d, r3d->ps_cube_copy, r3d->caps.hdr_format, "r3d-cubecopy", &r3d->pipe_cube_copy);
    if (r != LNV_OK) return r;
    r = r3d_create_ibl_pipe_(r3d, r3d->ps_procedural_sky, r3d->caps.hdr_format, "r3d-procsky",
                             &r3d->pipe_procedural_sky);
    if (r != LNV_OK) return r;
    r = r3d_create_ibl_pipe_(r3d, r3d->ps_irradiance, r3d->caps.hdr_format, "r3d-irradiance", &r3d->pipe_irradiance);
    if (r != LNV_OK) return r;
    r = r3d_create_ibl_pipe_(r3d, r3d->ps_prefilter, r3d->caps.hdr_format, "r3d-prefilter", &r3d->pipe_prefilter);
    if (r != LNV_OK) return r;

    /* Samplers: trilinear clamp for IBL cubemaps/LUT + hardware LESS_EQUAL comparison sampler for CSM PCF. */
    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    smpd.min_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mag_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mip_filter = LNV_GPU_FILTER_LINEAR;
    smpd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    smpd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    smpd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    smpd.debug_name = "r3d-ibl-sampler";
    r = lnv_gpu_sampler_create(r3d->device, &smpd, &r3d->ibl_sampler);
    if (r != LNV_OK) return r;

    smpd.mip_filter = LNV_GPU_FILTER_NEAREST;
    smpd.compare = LNV_GPU_COMPARE_LESS_EQUAL;
    smpd.debug_name = "r3d-csm-cmp-sampler";
    r = lnv_gpu_sampler_create(r3d->device, &smpd, &r3d->csm_cmp_sampler);
    if (r != LNV_OK) return r;

    /* Default 1x1 black cubemap (bound when env == {0}). */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 1u;
    td.height = 1u;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE;
    td.array_layers = 6u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "r3d-default-cube";
    for (i = 0u; i < 6u; ++i) {
        cube_init[i].data = k_black4;
        cube_init[i].row_pitch = 4u;
    }
    r = lnv_gpu_texture_create(r3d->device, &td, cube_init, &r3d->default_cube_black);
    if (r != LNV_OK) return r;

    /* BRDF LUT texture (baked on first frame or recovery). */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = r3d->brdf_lut_format;
    td.width = LNV_R3D_BRDF_LUT_SIZE;
    td.height = LNV_R3D_BRDF_LUT_SIZE;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "r3d-brdf-lut";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->brdf_lut);
    if (r != LNV_OK) return r;
    r3d->brdf_lut_dirty = true;

    /* Dummy 4x4x1 depth array and 4x4 2D atlas depth texture (bound for whichever CSM path is inactive). */
    if (r3d->shadow_depth_format != LNV_GPU_FORMAT_UNDEFINED) {
        bool hw_arr_rt = (r3d->gpu_caps.features & LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET) != 0u;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = r3d->shadow_depth_format;
        td.width = 4u;
        td.height = 4u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
        td.array_layers = 1u;
        td.usage = hw_arr_rt ? (LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED) : LNV_GPU_TEXTURE_SAMPLED;
        td.debug_name = "r3d-csm-dummy";
        r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->csm_dummy);
        if (r != LNV_OK) return r;

        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.array_layers = 1u;
        td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;
        td.debug_name = "r3d-csm-atlas-dummy";
        r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->csm_atlas_dummy);
        if (r != LNV_OK) return r;
        r3d->csm_dummy_dirty = true;
    }
    return LNV_OK;
}

void lnv_r3d_ibl_shutdown_(LnvRender3D *r3d)
{
    uint32_t cursor = 0u;
    uint64_t h = 0u;
    void *payload = NULL;
    size_t i;

    while (lnv_handle_table_next(&r3d->envs, &cursor, &h, &payload)) {
        r3d_env_free_payload_(r3d, (LnvR3dEnv_ *)payload);
    }
    lnv_handle_table_destroy(&r3d->envs);

    for (i = 0u; i < r3d->shadow_pipes.count; ++i) {
        LnvR3dShadowPipeEntry_ *e = LNV_VEC_AT(&r3d->shadow_pipes, LnvR3dShadowPipeEntry_, i);
        lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
    }
    for (i = 0u; i < r3d->skybox_pipes.count; ++i) {
        LnvR3dSkyboxPipeEntry_ *e = LNV_VEC_AT(&r3d->skybox_pipes, LnvR3dSkyboxPipeEntry_, i);
        lnv_gpu_pipeline_destroy(r3d->device, e->pipe);
    }
    lnv_vec_destroy(&r3d->shadow_pipes);
    lnv_vec_destroy(&r3d->skybox_pipes);

    lnv_gpu_texture_destroy(r3d->device, r3d->csm_depth);
    lnv_gpu_texture_destroy(r3d->device, r3d->csm_dummy);
    lnv_gpu_texture_destroy(r3d->device, r3d->csm_atlas_dummy);
    lnv_gpu_texture_destroy(r3d->device, r3d->brdf_lut);
    lnv_gpu_texture_destroy(r3d->device, r3d->default_cube_black);

    lnv_gpu_sampler_destroy(r3d->device, r3d->ibl_sampler);
    lnv_gpu_sampler_destroy(r3d->device, r3d->csm_cmp_sampler);

    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_brdf_lut);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_equirect_to_cube);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_cube_copy);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_procedural_sky);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_irradiance);
    lnv_gpu_pipeline_destroy(r3d->device, r3d->pipe_prefilter);

    lnv_gpu_shader_destroy(r3d->device, r3d->vs_ibl_quad);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_brdf_lut);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_equirect_to_cube);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_cube_copy);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_procedural_sky);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_irradiance);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_prefilter);
    lnv_gpu_shader_destroy(r3d->device, r3d->vs_skybox);
    lnv_gpu_shader_destroy(r3d->device, r3d->ps_skybox);
}

static void r3d_record_ibl_pass_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, LnvGpuPipeline pipe,
                                 LnvGpuTexture dst_tex, uint32_t mip, uint32_t layer, uint32_t size,
                                 const LnvR3dIblParamsUbo_ *params, LnvGpuTexture src_tex, bool bind_src)
{
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    memset(&ca, 0, sizeof(ca));
    ca.texture = dst_tex;
    ca.mip_level = mip;
    ca.array_layer = layer;
    ca.load = LNV_GPU_LOAD_DONT_CARE;
    ca.store = LNV_GPU_STORE_STORE;
    rp.color = &ca;
    rp.color_count = 1u;

    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_viewport(cmd, 0.0f, 0.0f, (float)size, (float)size, 0.0f, 1.0f);
    lnv_gpu_cmd_set_scissor(cmd, 0u, 0u, size, size);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    if (params != NULL) {
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, params, (uint32_t)sizeof(*params));
    }
    if (bind_src) {
        LnvGpuBindGroupEntry bg1[2];
        LnvGpuBindGroupDesc bgd;
        memset(bg1, 0, sizeof(bg1));
        bg1[0].binding = 0u;
        bg1[0].texture = src_tex;
        bg1[1].binding = 1u;
        bg1[1].sampler = r3d->ibl_sampler;
        bgd.entries = bg1;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    }
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
}

static void r3d_record_env_convolve_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, const LnvR3dEnv_ *e)
{
    uint32_t face, mip;
    LnvR3dIblParamsUbo_ ubo;

    /* 1. Diffuse irradiance cubemap (6 faces x 32x32). */
    memset(&ubo, 0, sizeof(ubo));
    ubo.ibl_p0[2] = (float)e->cubemap_size;
    for (face = 0u; face < 6u; ++face) {
        ubo.ibl_p0[0] = (float)face;
        r3d_record_ibl_pass_(r3d, cmd, r3d->pipe_irradiance, e->irradiance_cube, 0u, face,
                             LNV_R3D_IBL_IRRADIANCE_SIZE, &ubo, e->radiance_cube, true);
    }

    /* 2. GGX specular prefiltered cubemap (prefilter_mips mips x 6 faces). */
    for (mip = 0u; mip < e->prefilter_mips; ++mip) {
        uint32_t msize = e->prefilter_size >> mip;
        if (msize < 1u) msize = 1u;
        ubo.ibl_p0[1] = (e->prefilter_mips > 1u) ? ((float)mip / (float)(e->prefilter_mips - 1u)) : 0.0f;
        for (face = 0u; face < 6u; ++face) {
            ubo.ibl_p0[0] = (float)face;
            r3d_record_ibl_pass_(r3d, cmd, r3d->pipe_prefilter, e->prefilter_cube, mip, face,
                                 msize, &ubo, e->radiance_cube, true);
        }
    }
}

void lnv_r3d_ibl_mark_dirty_(LnvRender3D *r3d)
{
    r3d->brdf_lut_dirty = true;
    r3d->csm_dummy_dirty = true;
}

LnvResult lnv_r3d_ibl_ensure_ready_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd)
{
    if (r3d->brdf_lut_dirty) {
        r3d_record_ibl_pass_(r3d, cmd, r3d->pipe_brdf_lut, r3d->brdf_lut, 0u, 0u,
                             LNV_R3D_BRDF_LUT_SIZE, NULL, r3d->default_white, false);
        r3d->brdf_lut_dirty = false;

        /* Also re-bake procedural sky environments after device-loss recovery. */
        {
            uint32_t cursor = 0u;
            uint64_t h = 0u;
            void *payload = NULL;
            while (lnv_handle_table_next(&r3d->envs, &cursor, &h, &payload)) {
                LnvR3dEnv_ *e = (LnvR3dEnv_ *)payload;
                if (e->is_procedural_sky) {
                    LnvR3dIblParamsUbo_ ubo;
                    uint32_t face;
                    memset(&ubo, 0, sizeof(ubo));
                    ubo.ibl_sun[0] = e->sky_desc.sun_direction.x;
                    ubo.ibl_sun[1] = e->sky_desc.sun_direction.y;
                    ubo.ibl_sun[2] = e->sky_desc.sun_direction.z;
                    ubo.ibl_sun[3] = e->sky_desc.sun_intensity;
                    ubo.ibl_zenith[0] = e->sky_desc.zenith_color.x;
                    ubo.ibl_zenith[1] = e->sky_desc.zenith_color.y;
                    ubo.ibl_zenith[2] = e->sky_desc.zenith_color.z;
                    ubo.ibl_horizon[0] = e->sky_desc.horizon_color.x;
                    ubo.ibl_horizon[1] = e->sky_desc.horizon_color.y;
                    ubo.ibl_horizon[2] = e->sky_desc.horizon_color.z;
                    ubo.ibl_ground[0] = e->sky_desc.ground_color.x;
                    ubo.ibl_ground[1] = e->sky_desc.ground_color.y;
                    ubo.ibl_ground[2] = e->sky_desc.ground_color.z;
                    for (face = 0u; face < 6u; ++face) {
                        ubo.ibl_p0[0] = (float)face;
                        r3d_record_ibl_pass_(r3d, cmd, r3d->pipe_procedural_sky, e->radiance_cube, 0u, face,
                                             e->cubemap_size, &ubo, r3d->default_white, false);
                    }
                    r3d_record_env_convolve_(r3d, cmd, e);
                }
            }
        }
    }
    if (r3d->csm_dummy_dirty) {
        bool hw_arr_rt = (r3d->gpu_caps.features & LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET) != 0u;
        if (hw_arr_rt && r3d->csm_dummy.id != 0u) {
            LnvGpuDepthStencilAttachment dsa;
            LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
            memset(&dsa, 0, sizeof(dsa));
            dsa.texture = r3d->csm_dummy;
            dsa.depth_load = LNV_GPU_LOAD_CLEAR;
            dsa.depth_store = LNV_GPU_STORE_STORE;
            dsa.clear_depth = 1.0f;
            dsa.stencil_load = LNV_GPU_LOAD_DONT_CARE;
            dsa.stencil_store = LNV_GPU_STORE_DONT_CARE;
            rp.depth_stencil = &dsa;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
        }
        if (r3d->csm_atlas_dummy.id != 0u) {
            LnvGpuDepthStencilAttachment dsa;
            LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
            memset(&dsa, 0, sizeof(dsa));
            dsa.texture = r3d->csm_atlas_dummy;
            dsa.depth_load = LNV_GPU_LOAD_CLEAR;
            dsa.depth_store = LNV_GPU_STORE_STORE;
            dsa.clear_depth = 1.0f;
            dsa.stencil_load = LNV_GPU_LOAD_DONT_CARE;
            dsa.stencil_store = LNV_GPU_STORE_DONT_CARE;
            rp.depth_stencil = &dsa;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
        }
        r3d->csm_dummy_dirty = false;
    }
    return LNV_OK;
}

static LnvResult r3d_env_alloc_textures_(LnvRender3D *r3d, uint32_t cube_size, uint32_t pref_size,
                                         const char *debug_name, LnvR3dEnv_ *e)
{
    LnvGpuTextureDesc td;
    uint32_t mips = 1u;
    uint32_t s = pref_size;
    LnvResult r;

    while (mips < LNV_R3D_IBL_PREFILTER_MIPS && s > 4u) {
        s >>= 1u;
        mips++;
    }

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = r3d->caps.hdr_format;
    td.width = cube_size;
    td.height = cube_size;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE;
    td.array_layers = 6u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = debug_name != NULL ? debug_name : "r3d-env-radiance";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &e->radiance_cube);
    if (r != LNV_OK) goto fail;

    td.width = LNV_R3D_IBL_IRRADIANCE_SIZE;
    td.height = LNV_R3D_IBL_IRRADIANCE_SIZE;
    td.mip_levels = 1u;
    td.debug_name = "r3d-env-irradiance";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &e->irradiance_cube);
    if (r != LNV_OK) goto fail;

    td.width = pref_size;
    td.height = pref_size;
    td.mip_levels = mips;
    td.debug_name = "r3d-env-prefilter";
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &e->prefilter_cube);
    if (r != LNV_OK) goto fail;

    e->cubemap_size = cube_size;
    e->prefilter_size = pref_size;
    e->prefilter_mips = mips;
    return LNV_OK;

fail:
    r3d_env_free_payload_(r3d, e);
    return r;
}

static LnvResult r3d_env_bake_and_submit_(LnvRender3D *r3d, const LnvR3dEnv_ *e, LnvGpuPipeline src_pipe,
                                          const LnvR3dIblParamsUbo_ *src_ubo, LnvGpuTexture src_tex, bool bind_src)
{
    bool own_frame = (lnv_gpu_current_frame(r3d->device) == 0u);
    LnvGpuCommandBuffer *cmd = NULL;
    LnvR3dIblParamsUbo_ ubo;
    uint32_t face;
    LnvResult r;

    if (own_frame) {
        r = lnv_gpu_begin_frame(r3d->device, NULL);
        if (r != LNV_OK) return r;
    }
    r = lnv_gpu_acquire_command_buffer(r3d->device, &cmd);
    if (r != LNV_OK) {
        if (own_frame) (void)lnv_gpu_end_frame(r3d->device);
        return r;
    }

    (void)lnv_r3d_ibl_ensure_ready_(r3d, cmd);

    ubo = *src_ubo;
    for (face = 0u; face < 6u; ++face) {
        ubo.ibl_p0[0] = (float)face;
        r3d_record_ibl_pass_(r3d, cmd, src_pipe, e->radiance_cube, 0u, face, e->cubemap_size, &ubo, src_tex, bind_src);
    }
    r3d_record_env_convolve_(r3d, cmd, e);

    r = lnv_gpu_submit(r3d->device, cmd);
    if (own_frame) {
        LnvResult er = lnv_gpu_end_frame(r3d->device);
        if (r == LNV_OK) r = er;
        if (r == LNV_OK) r = lnv_gpu_wait_idle(r3d->device);
    }
    return r;
}

static LnvResult r3d_parse_env_desc_(LnvRender3D *r3d, const LnvR3dEnvDesc *desc,
                                     uint32_t *out_cube, uint32_t *out_pref, const char **out_name)
{
    uint32_t cs = 256u;
    uint32_t ps = 128u;
    const char *nm = NULL;
    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(LnvR3dEnvDesc)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_r3d_env_create: invalid LnvR3dEnvDesc");
        }
        if (desc->cubemap_size != 0u) {
            if (!r3d_ibl_is_pow2_(desc->cubemap_size) || desc->cubemap_size < 64u || desc->cubemap_size > 1024u) {
                return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_r3d_env_create: cubemap_size must be pow2 in 64..1024");
            }
            cs = desc->cubemap_size;
        }
        if (desc->prefilter_size != 0u) {
            if (!r3d_ibl_is_pow2_(desc->prefilter_size) || desc->prefilter_size < 32u || desc->prefilter_size > 512u) {
                return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                        "lnv_r3d_env_create: prefilter_size must be pow2 in 32..512");
            }
            ps = desc->prefilter_size;
        }
        nm = desc->debug_name;
    }
    *out_cube = cs;
    *out_pref = ps;
    *out_name = nm;
    return LNV_OK;
}

LnvResult lnv_r3d_env_create_from_equirect(LnvRender3D *r3d, LnvGpuTexture equirect_2d,
                                           const LnvR3dEnvDesc *desc, LnvR3dEnv *out_env)
{
    LnvGpuTextureDesc td;
    uint32_t cs, ps;
    const char *nm = NULL;
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dEnv_ *e;
    LnvR3dIblParamsUbo_ ubo;
    LnvResult r;

    if (out_env != NULL) out_env->id = 0u;
    if (r3d == NULL || out_env == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    if (r3d->frame.active) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_PRECONDITION,
                                "lnv_r3d_env_create_from_equirect: cannot create env while an LnvR3dFrame is open");
    }
    r = r3d_parse_env_desc_(r3d, desc, &cs, &ps, &nm);
    if (r != LNV_OK) return r;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    r = lnv_gpu_texture_desc(r3d->device, equirect_2d, &td);
    if (r != LNV_OK) return r;
    if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_2D || (td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_env_create_from_equirect: texture must be 2D SAMPLED");
    }

    r = lnv_handle_table_create(&r3d->envs, &handle, &payload);
    if (r != LNV_OK) return r;
    e = (LnvR3dEnv_ *)payload;
    r = r3d_env_alloc_textures_(r3d, cs, ps, nm, e);
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&r3d->envs, handle);
        return r;
    }

    memset(&ubo, 0, sizeof(ubo));
    r = r3d_env_bake_and_submit_(r3d, e, r3d->pipe_equirect_to_cube, &ubo, equirect_2d, true);
    if (r != LNV_OK) {
        r3d_env_free_payload_(r3d, e);
        (void)lnv_handle_table_release(&r3d->envs, handle);
        return r;
    }
    out_env->id = handle;
    return LNV_OK;
}

LnvResult lnv_r3d_env_create_from_cubemap(LnvRender3D *r3d, LnvGpuTexture cubemap,
                                          const LnvR3dEnvDesc *desc, LnvR3dEnv *out_env)
{
    LnvGpuTextureDesc td;
    uint32_t cs, ps;
    const char *nm = NULL;
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dEnv_ *e;
    LnvR3dIblParamsUbo_ ubo;
    LnvResult r;

    if (out_env != NULL) out_env->id = 0u;
    if (r3d == NULL || out_env == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    if (r3d->frame.active) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_PRECONDITION,
                                "lnv_r3d_env_create_from_cubemap: cannot create env while an LnvR3dFrame is open");
    }
    r = r3d_parse_env_desc_(r3d, desc, &cs, &ps, &nm);
    if (r != LNV_OK) return r;

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    r = lnv_gpu_texture_desc(r3d->device, cubemap, &td);
    if (r != LNV_OK) return r;
    if (td.dimension != LNV_GPU_TEXTURE_DIMENSION_CUBE || (td.usage & LNV_GPU_TEXTURE_SAMPLED) == 0u) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_r3d_env_create_from_cubemap: texture must be CUBE SAMPLED");
    }

    r = lnv_handle_table_create(&r3d->envs, &handle, &payload);
    if (r != LNV_OK) return r;
    e = (LnvR3dEnv_ *)payload;
    r = r3d_env_alloc_textures_(r3d, cs, ps, nm, e);
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&r3d->envs, handle);
        return r;
    }

    memset(&ubo, 0, sizeof(ubo));
    r = r3d_env_bake_and_submit_(r3d, e, r3d->pipe_cube_copy, &ubo, cubemap, true);
    if (r != LNV_OK) {
        r3d_env_free_payload_(r3d, e);
        (void)lnv_handle_table_release(&r3d->envs, handle);
        return r;
    }
    out_env->id = handle;
    return LNV_OK;
}

LnvResult lnv_r3d_env_create_procedural_sky(LnvRender3D *r3d, const LnvR3dProceduralSkyDesc *desc,
                                            LnvR3dEnv *out_env)
{
    LnvR3dProceduralSkyDesc sd;
    uint32_t cs;
    uint64_t handle = 0u;
    void *payload = NULL;
    LnvR3dEnv_ *e;
    LnvR3dIblParamsUbo_ ubo;
    float slen;
    LnvResult r;

    if (out_env != NULL) out_env->id = 0u;
    if (r3d == NULL || out_env == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_context_check_thread(r3d->ctx);
    if (r != LNV_OK) return r;
    if (r3d->frame.active) {
        return lnv_context_fail(r3d->ctx, LNV_ERR_PRECONDITION,
                                "lnv_r3d_env_create_procedural_sky: cannot create env while an LnvR3dFrame is open");
    }

    sd = lnv_r3d_procedural_sky_desc_init();
    if (desc != NULL) {
        if (desc->size < (uint32_t)sizeof(LnvR3dProceduralSkyDesc)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_env_create_procedural_sky: invalid LnvR3dProceduralSkyDesc");
        }
        if (!lnv_r3d_vec3_is_finite_(desc->sun_direction) || !lnv_r3d_vec3_is_finite_(desc->zenith_color) ||
            !lnv_r3d_vec3_is_finite_(desc->horizon_color) || !lnv_r3d_vec3_is_finite_(desc->ground_color) ||
            !(desc->sun_intensity >= 0.0f)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_env_create_procedural_sky: invalid sky parameters");
        }
        if (desc->cubemap_size != 0u &&
            (!r3d_ibl_is_pow2_(desc->cubemap_size) || desc->cubemap_size < 64u || desc->cubemap_size > 1024u)) {
            return lnv_context_fail(r3d->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "lnv_r3d_env_create_procedural_sky: cubemap_size must be pow2 in 64..1024");
        }
        sd = *desc;
    }
    slen = lnv_vec3_length(sd.sun_direction);
    sd.sun_direction = (slen > 1e-6f) ? lnv_vec3_scale(sd.sun_direction, 1.0f / slen) : lnv_vec3(0.0f, 1.0f, 0.0f);
    cs = sd.cubemap_size != 0u ? sd.cubemap_size : 256u;

    r = lnv_handle_table_create(&r3d->envs, &handle, &payload);
    if (r != LNV_OK) return r;
    e = (LnvR3dEnv_ *)payload;
    r = r3d_env_alloc_textures_(r3d, cs, 128u, "r3d-procedural-sky", e);
    if (r != LNV_OK) {
        (void)lnv_handle_table_release(&r3d->envs, handle);
        return r;
    }
    e->is_procedural_sky = true;
    e->sky_desc = sd;

    memset(&ubo, 0, sizeof(ubo));
    ubo.ibl_sun[0] = sd.sun_direction.x;
    ubo.ibl_sun[1] = sd.sun_direction.y;
    ubo.ibl_sun[2] = sd.sun_direction.z;
    ubo.ibl_sun[3] = sd.sun_intensity;
    ubo.ibl_zenith[0] = sd.zenith_color.x;
    ubo.ibl_zenith[1] = sd.zenith_color.y;
    ubo.ibl_zenith[2] = sd.zenith_color.z;
    ubo.ibl_horizon[0] = sd.horizon_color.x;
    ubo.ibl_horizon[1] = sd.horizon_color.y;
    ubo.ibl_horizon[2] = sd.horizon_color.z;
    ubo.ibl_ground[0] = sd.ground_color.x;
    ubo.ibl_ground[1] = sd.ground_color.y;
    ubo.ibl_ground[2] = sd.ground_color.z;

    r = r3d_env_bake_and_submit_(r3d, e, r3d->pipe_procedural_sky, &ubo, r3d->default_white, false);
    if (r != LNV_OK) {
        r3d_env_free_payload_(r3d, e);
        (void)lnv_handle_table_release(&r3d->envs, handle);
        return r;
    }
    out_env->id = handle;
    return LNV_OK;
}

void lnv_r3d_env_destroy(LnvRender3D *r3d, LnvR3dEnv env)
{
    LnvR3dEnv_ *e;
    if (r3d == NULL || env.id == 0u) return;
    if (lnv_context_check_thread(r3d->ctx) != LNV_OK) return;
    e = (LnvR3dEnv_ *)lnv_handle_table_get(&r3d->envs, env.id);
    if (e == NULL) return;
    r3d_env_free_payload_(r3d, e);
    (void)lnv_handle_table_release(&r3d->envs, env.id);
    lnv_watch_tell_(r3d->watching);
}

/* ==== Skybox & Shadow Pipelines =============================================================== */

LnvResult lnv_r3d_get_skybox_pipeline_(LnvRender3D *r3d, const LnvR3dSkyboxPipeKey_ *key, LnvGpuPipeline *out_pipe)
{
    size_t i;
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState ds;
    LnvGpuPipelineDesc pd;
    LnvR3dSkyboxPipeEntry_ entry;
    LnvResult r;

    for (i = 0u; i < r3d->skybox_pipes.count; ++i) {
        const LnvR3dSkyboxPipeEntry_ *e = LNV_VEC_AT(&r3d->skybox_pipes, LnvR3dSkyboxPipeEntry_, i);
        if (memcmp(&e->key, key, sizeof(*key)) == 0) {
            *out_pipe = e->pipe;
            return LNV_OK;
        }
    }

    memset(&ct, 0, sizeof(ct));
    ct.format = key->color_format;
    memset(&ds, 0, sizeof(ds));
    ds.format = key->depth_format;
    ds.depth_test = true;
    ds.depth_write = false;
    ds.depth_compare = key->reverse_z != 0u ? LNV_GPU_COMPARE_GREATER_EQUAL : LNV_GPU_COMPARE_LESS_EQUAL;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = r3d->vs_skybox;
    pd.fragment_shader = r3d->ps_skybox;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    pd.cull_mode = LNV_GPU_CULL_NONE;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    pd.sample_count = key->sample_count;
    pd.depth_stencil = &ds;
    pd.debug_name = "r3d-skybox";

    memset(&entry, 0, sizeof(entry));
    entry.key = *key;
    r = lnv_gpu_pipeline_create(r3d->device, &pd, &entry.pipe);
    if (r != LNV_OK) return r;
    r = lnv_vec_push(&r3d->skybox_pipes, &entry);
    if (r != LNV_OK) {
        lnv_gpu_pipeline_destroy(r3d->device, entry.pipe);
        return r;
    }
    *out_pipe = entry.pipe;
    return LNV_OK;
}

void lnv_r3d_record_skybox_(LnvRender3D *r3d, LnvGpuCommandBuffer *cmd, const LnvR3dEnv_ *env,
                            const LnvR3dCamera *cam, float aspect, float env_intensity, uint32_t msaa)
{
    LnvR3dSkyboxPipeKey_ sk;
    LnvGpuPipeline pipe = {0};
    LnvR3dSkyboxUbo_ ubo;
    LnvGpuBindGroupEntry bg1[2];
    LnvGpuBindGroupDesc bgd;
    LnvVec3 right, up, fwd;
    float tan_y, tan_x;

    memset(&sk, 0, sizeof(sk));
    sk.color_format = r3d->caps.hdr_format;
    sk.depth_format = r3d->caps.depth_format;
    sk.sample_count = msaa;
    sk.reverse_z = r3d->caps.reverse_z_active ? 1u : 0u;
    if (lnv_r3d_get_skybox_pipeline_(r3d, &sk, &pipe) != LNV_OK) return;

    /* Extract world-space camera basis directly from orthonormal view rows. */
    right = lnv_vec3_normalize(lnv_vec3(cam->view.m[0], cam->view.m[4], cam->view.m[8]));
    up = lnv_vec3_normalize(lnv_vec3(cam->view.m[1], cam->view.m[5], cam->view.m[9]));
    fwd = lnv_vec3_normalize(lnv_vec3(-cam->view.m[2], -cam->view.m[6], -cam->view.m[10]));

    if (cam->projection == LNV_R3D_PROJ_PERSPECTIVE) {
        tan_y = tanf(cam->fov_y_rad * 0.5f);
        tan_x = tan_y * aspect;
    } else {
        tan_y = 0.25f;
        tan_x = 0.25f * aspect;
    }

    memset(&ubo, 0, sizeof(ubo));
    ubo.sky_fwd[0] = fwd.x; ubo.sky_fwd[1] = fwd.y; ubo.sky_fwd[2] = fwd.z;
    ubo.sky_fwd[3] = r3d->caps.reverse_z_active ? 0.0f : 1.0f;
    ubo.sky_right[0] = right.x * tan_x; ubo.sky_right[1] = right.y * tan_x; ubo.sky_right[2] = right.z * tan_x;
    ubo.sky_right[3] = env_intensity;
    ubo.sky_up[0] = up.x * tan_y; ubo.sky_up[1] = up.y * tan_y; ubo.sky_up[2] = up.z * tan_y;

    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &ubo, (uint32_t)sizeof(ubo));
    memset(bg1, 0, sizeof(bg1));
    bg1[0].binding = 0u;
    bg1[0].texture = env->radiance_cube;
    bg1[1].binding = 1u;
    bg1[1].sampler = r3d->ibl_sampler;
    bgd.entries = bg1;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
}

/* ==== Cascaded Shadow Maps (CSM) ============================================================== */

void lnv_r3d_csm_free_target_(LnvRender3D *r3d)
{
    lnv_gpu_texture_destroy(r3d->device, r3d->csm_depth);
    r3d->csm_depth.id = 0u;
    r3d->csm_cascades = 0u;
    r3d->csm_tile_size = 0u;
}

LnvResult lnv_r3d_csm_ensure_target_(LnvRender3D *r3d, uint32_t cascades)
{
    LnvGpuTextureDesc td;
    uint32_t tile;
    LnvResult r;
    if (r3d->shadow_depth_format == LNV_GPU_FORMAT_UNDEFINED) return LNV_ERR_UNSUPPORTED;
    r3d->csm_stamp = r3d->rt.stamp;
    if (r3d->csm_depth.id != 0u && r3d->csm_cascades == cascades) return LNV_OK;

    lnv_r3d_csm_free_target_(r3d);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = r3d->shadow_depth_format;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;

    if (r3d->caps.csm_uses_texture_array) {
        tile = r3d->shadow_map_size;
        td.width = tile;
        td.height = tile;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
        td.array_layers = cascades;
        td.debug_name = "r3d-csm-depth";
    } else {
        /* 2x2 2D depth atlas fallback for devices without 2D_ARRAY render targets (e.g. GLES 3.0). */
        uint32_t max_2d = r3d->gpu_caps.max_texture_2d >= 512u ? r3d->gpu_caps.max_texture_2d : 4096u;
        tile = r3d->shadow_map_size;
        while (tile * 2u > max_2d && tile > 256u) tile >>= 1u;
        td.width = tile * 2u;
        td.height = tile * 2u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.array_layers = 1u;
        td.debug_name = "r3d-csm-atlas";
    }
    r = lnv_gpu_texture_create(r3d->device, &td, NULL, &r3d->csm_depth);
    if (r != LNV_OK) return r;
    r3d->csm_cascades = cascades;
    r3d->csm_tile_size = tile;
    return LNV_OK;
}

LnvResult lnv_r3d_get_shadow_pipeline_(LnvRender3D *r3d, const LnvR3dShadowPipeKey_ *key, LnvGpuPipeline *out_pipe)
{
    size_t i;
    LnvGpuVertexBufferLayout vbls[2];
    LnvGpuVertexAttribute attrs[4];
    LnvGpuDepthStencilState ds;
    LnvGpuPipelineDesc pd;
    LnvR3dShadowPipeEntry_ entry;
    LnvResult r;

    for (i = 0u; i < r3d->shadow_pipes.count; ++i) {
        const LnvR3dShadowPipeEntry_ *e = LNV_VEC_AT(&r3d->shadow_pipes, LnvR3dShadowPipeEntry_, i);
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
    attrs[0].location = 0u; attrs[0].format = LNV_GPU_VERTEX_FLOAT3;  attrs[0].offset = (uint32_t)offsetof(LnvR3dVertex_, pos);           attrs[0].buffer = 0u;
    attrs[1].location = 1u; attrs[1].format = LNV_GPU_VERTEX_UINT8X4; attrs[1].offset = (uint32_t)offsetof(LnvR3dSkinVertex_, joints);    attrs[1].buffer = 1u;
    attrs[2].location = 2u; attrs[2].format = LNV_GPU_VERTEX_FLOAT4;  attrs[2].offset = (uint32_t)offsetof(LnvR3dSkinVertex_, weights);   attrs[2].buffer = 1u;
    attrs[3].location = 3u; attrs[3].format = LNV_GPU_VERTEX_UINT32;  attrs[3].offset = (uint32_t)offsetof(LnvR3dSkinVertex_, vertex_id); attrs[3].buffer = 1u;

    memset(&ds, 0, sizeof(ds));
    ds.format = key->depth_format;
    ds.depth_test = true;
    ds.depth_write = true;
    ds.depth_compare = LNV_GPU_COMPARE_LESS_EQUAL;
    ds.depth_bias = 1;
    ds.depth_bias_slope_scale = 1.5f;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = key->skinned != 0u ? r3d->vs_shadow_skinned : r3d->vs_shadow;
    pd.vertex_buffers = vbls;
    pd.vertex_buffer_count = key->skinned != 0u ? 2u : 1u;
    pd.attributes = attrs;
    pd.attribute_count = key->skinned != 0u ? 4u : 1u;
    pd.topology = key->topology;
    pd.cull_mode = key->double_sided != 0u ? LNV_GPU_CULL_NONE : LNV_GPU_CULL_BACK;
    pd.front_face = LNV_GPU_FRONT_CCW;
    pd.color_target_count = 0u;
    pd.sample_count = 1u;
    pd.depth_stencil = &ds;
    pd.debug_name = key->skinned != 0u ? "r3d-csm-shadow-skinned" : "r3d-csm-shadow";

    memset(&entry, 0, sizeof(entry));
    entry.key = *key;
    r = lnv_gpu_pipeline_create(r3d->device, &pd, &entry.pipe);
    if (r != LNV_OK) return r;
    r = lnv_vec_push(&r3d->shadow_pipes, &entry);
    if (r != LNV_OK) {
        lnv_gpu_pipeline_destroy(r3d->device, entry.pipe);
        return r;
    }
    *out_pipe = entry.pipe;
    return LNV_OK;
}

void lnv_r3d_compute_csm_(const LnvR3dCamera *cam, float aspect, LnvVec3 light_dir,
                          const LnvR3dShadowConfig *cfg, uint32_t shadow_map_size,
                          LnvMat4 out_vp[LNV_R3D_MAX_CSM_CASCADES], float out_splits[LNV_R3D_MAX_CSM_CASCADES],
                          uint32_t *out_cascade_count)
{
    uint32_t count = (cfg != NULL && cfg->size != 0u && cfg->cascade_count != 0u) ? cfg->cascade_count : 3u;
    float max_dist = (cfg != NULL && cfg->size != 0u && cfg->max_distance > 0.0f) ? cfg->max_distance : 100.0f;
    float lambda = (cfg != NULL && cfg->size != 0u) ? lnv_clampf(cfg->split_lambda, 0.0f, 1.0f) : 0.75f;
    float near_d = cam->z_near > 0.001f ? cam->z_near : 0.1f;
    float far_d = max_dist;
    LnvVec3 cam_pos = lnv_r3d_camera_pos_from_view_(&cam->view);
    LnvVec3 cam_right = lnv_vec3_normalize(lnv_vec3(cam->view.m[0], cam->view.m[4], cam->view.m[8]));
    LnvVec3 cam_up = lnv_vec3_normalize(lnv_vec3(cam->view.m[1], cam->view.m[5], cam->view.m[9]));
    LnvVec3 cam_fwd = lnv_vec3_normalize(lnv_vec3(-cam->view.m[2], -cam->view.m[6], -cam->view.m[10]));
    LnvVec3 ldir = lnv_vec3_normalize(light_dir);
    LnvVec3 lup;
    uint32_t ci;

    if (count > LNV_R3D_MAX_CSM_CASCADES) count = LNV_R3D_MAX_CSM_CASCADES;
    if (cam->z_far > near_d && cam->z_far < far_d) far_d = cam->z_far;
    if (far_d <= near_d + 0.1f) far_d = near_d + 10.0f;
    if (lnv_vec3_length(ldir) < 1e-6f) ldir = lnv_vec3(0.0f, -1.0f, 0.0f);
    lup = (fabsf(ldir.y) > 0.99f) ? lnv_vec3(0.0f, 0.0f, 1.0f) : lnv_vec3(0.0f, 1.0f, 0.0f);

    for (ci = 0u; ci < LNV_R3D_MAX_CSM_CASCADES; ++ci) {
        out_vp[ci] = lnv_mat4_identity();
        out_splits[ci] = far_d;
    }

    for (ci = 0u; ci < count; ++ci) {
        float prev_split = (ci == 0u) ? near_d : out_splits[ci - 1u];
        float p = (float)(ci + 1u) / (float)count;
        float log_s = near_d * powf(far_d / near_d, p);
        float lin_s = near_d + (far_d - near_d) * p;
        float cur_split = lambda * log_s + (1.0f - lambda) * lin_s;
        LnvVec3 corners[8];
        LnvVec3 center = lnv_vec3(0.0f, 0.0f, 0.0f);
        float radius = 0.0f;
        uint32_t k;
        LnvMat4 lview, lproj;
        float texel_size;

        out_splits[ci] = cur_split;

        /* 8 world-space frustum corners for slice [prev_split, cur_split]. */
        {
            float hn, wn, hf, wf;
            if (cam->projection == LNV_R3D_PROJ_PERSPECTIVE) {
                float ty = tanf(cam->fov_y_rad * 0.5f);
                hn = prev_split * ty;
                wn = hn * aspect;
                hf = cur_split * ty;
                wf = hf * aspect;
            } else {
                float ow = cam->ortho_width > 0.0f ? cam->ortho_width * 0.5f : 1.0f;
                float oh = cam->ortho_height > 0.0f ? cam->ortho_height * 0.5f : (ow / aspect);
                wn = wf = ow;
                hn = hf = oh;
            }
            {
                LnvVec3 cn = lnv_vec3_add(cam_pos, lnv_vec3_scale(cam_fwd, prev_split));
                LnvVec3 cf = lnv_vec3_add(cam_pos, lnv_vec3_scale(cam_fwd, cur_split));
                corners[0] = lnv_vec3_add(lnv_vec3_sub(cn, lnv_vec3_scale(cam_right, wn)), lnv_vec3_scale(cam_up, hn));
                corners[1] = lnv_vec3_add(lnv_vec3_add(cn, lnv_vec3_scale(cam_right, wn)), lnv_vec3_scale(cam_up, hn));
                corners[2] = lnv_vec3_sub(lnv_vec3_sub(cn, lnv_vec3_scale(cam_right, wn)), lnv_vec3_scale(cam_up, hn));
                corners[3] = lnv_vec3_sub(lnv_vec3_add(cn, lnv_vec3_scale(cam_right, wn)), lnv_vec3_scale(cam_up, hn));
                corners[4] = lnv_vec3_add(lnv_vec3_sub(cf, lnv_vec3_scale(cam_right, wf)), lnv_vec3_scale(cam_up, hf));
                corners[5] = lnv_vec3_add(lnv_vec3_add(cf, lnv_vec3_scale(cam_right, wf)), lnv_vec3_scale(cam_up, hf));
                corners[6] = lnv_vec3_sub(lnv_vec3_sub(cf, lnv_vec3_scale(cam_right, wf)), lnv_vec3_scale(cam_up, hf));
                corners[7] = lnv_vec3_sub(lnv_vec3_add(cf, lnv_vec3_scale(cam_right, wf)), lnv_vec3_scale(cam_up, hf));
            }
        }

        for (k = 0u; k < 8u; ++k) center = lnv_vec3_add(center, corners[k]);
        center = lnv_vec3_scale(center, 0.125f);
        for (k = 0u; k < 8u; ++k) {
            float d = lnv_vec3_length(lnv_vec3_sub(corners[k], center));
            if (d > radius) radius = d;
        }
        radius = ceilf(radius * 16.0f) / 16.0f;
        if (radius < 1.0f) radius = 1.0f;

        /* Texel-snapped light view matrix (prevents shadow swimming on camera translation). */
        texel_size = (2.0f * radius) / (float)(shadow_map_size > 0u ? shadow_map_size : 1024u);
        {
            LnvVec3 eye = lnv_vec3_sub(center, lnv_vec3_scale(ldir, radius * 3.0f));
            LnvMat4 raw_v = lnv_r3d_mat4_look_at(eye, center, lup);
            LnvVec4 origin_ls = lnv_mat4_transform(raw_v, lnv_vec4(0.0f, 0.0f, 0.0f, 1.0f));
            float snap_x = floorf(origin_ls.x / texel_size + 0.5f) * texel_size - origin_ls.x;
            float snap_y = floorf(origin_ls.y / texel_size + 0.5f) * texel_size - origin_ls.y;
            lview = raw_v;
            lview.m[12] += snap_x;
            lview.m[13] += snap_y;
        }
        /* Standard-Z [0, 1] orthographic shadow volume (pulled back 3*radius for off-frustum casters). */
        lproj = lnv_mat4_ortho(-radius, radius, -radius, radius, 0.0f, radius * 5.0f);
        out_vp[ci] = lnv_mat4_mul(lproj, lview);
    }

    *out_cascade_count = count;
}
