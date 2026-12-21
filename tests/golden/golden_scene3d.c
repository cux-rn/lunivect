/*
 * Lunivect tests - Phase 6 Scene3D Golden scenes (task T6-S3D-01, RFC-0024 §3).
 * SPDX-License-Identifier: MIT
 *
 * Renders deterministic 200x150 offscreen Scene3D scenes across D3D11 (WARP),
 * D3D12 (WARP), Vulkan (lavapipe), and Metal:
 *   1. s3d_hierarchy_blend - hierarchical nodes, 2-joint skinning, weighted 2-clip animation blend,
 *                            node camera & directional light, procedural IBL.
 * References live under tests/golden/ref/<backend>/<scene>.png.
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#if defined(LNV_GOLDEN_MODEL_IMPORT)
#  include "lunivect/ext/model_import.h"
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define S3D_G_W 200u
#define S3D_G_H 150u
#define S3D_G_PI 3.14159265358979323846f

static bool s3d_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t s3d_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11 || backend == LNV_GPU_BACKEND_D3D12) {
        if (!s3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!s3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!s3d_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    } else if (backend == LNV_GPU_BACKEND_GLES3) {
        if (!s3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    }
    return flags;
}

static const char *s3d_g_backend_name(LnvGpuBackend backend)
{
    switch (backend) {
    case LNV_GPU_BACKEND_D3D11:  return "d3d11";
    case LNV_GPU_BACKEND_D3D12:  return "d3d12";
    case LNV_GPU_BACKEND_VULKAN: return "vulkan";
    case LNV_GPU_BACKEND_METAL:  return "metal";
    case LNV_GPU_BACKEND_GLES3:  return "gles3";
    default:                     return "unknown";
    }
}

static LnvColor s3d_g_color(float r, float g, float b, float a)
{
    LnvColor c;
    c.r = r; c.g = g; c.b = b; c.a = a;
    return c;
}

static LnvR3dMesh s3d_g_make_cube(LnvRender3D *r3d)
{
    static const LnvVec3 k_pos[24] = {
        {-0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f},
        { 0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f},
        { 0.5f, -0.5f,  0.5f}, { 0.5f, -0.5f, -0.5f}, { 0.5f,  0.5f, -0.5f}, { 0.5f,  0.5f,  0.5f},
        {-0.5f, -0.5f, -0.5f}, {-0.5f, -0.5f,  0.5f}, {-0.5f,  0.5f,  0.5f}, {-0.5f,  0.5f, -0.5f},
        {-0.5f,  0.5f,  0.5f}, { 0.5f,  0.5f,  0.5f}, { 0.5f,  0.5f, -0.5f}, {-0.5f,  0.5f, -0.5f},
        {-0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f, -0.5f}, { 0.5f, -0.5f,  0.5f}, {-0.5f, -0.5f,  0.5f},
    };
    static const LnvVec3 k_nrm[6] = {
        { 0.0f,  0.0f,  1.0f}, { 0.0f,  0.0f, -1.0f},
        { 1.0f,  0.0f,  0.0f}, {-1.0f,  0.0f,  0.0f},
        { 0.0f,  1.0f,  0.0f}, { 0.0f, -1.0f,  0.0f},
    };
    static const LnvVec4 k_tan[6] = {
        { 1.0f, 0.0f,  0.0f, 1.0f}, {-1.0f, 0.0f, 0.0f, 1.0f},
        { 0.0f, 0.0f, -1.0f, 1.0f}, { 0.0f, 0.0f, 1.0f, 1.0f},
        { 1.0f, 0.0f,  0.0f, 1.0f}, { 1.0f, 0.0f, 0.0f, 1.0f},
    };
    static const LnvVec2 k_uv[4] = {
        {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f}
    };
    LnvVec3 pos[24], nrm[24];
    LnvVec4 tan[24];
    LnvVec2 uv[24];
    uint16_t idx[36];
    uint32_t f, c;
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh m = {0};

    for (f = 0u; f < 6u; ++f) {
        for (c = 0u; c < 4u; ++c) {
            uint32_t vi = f * 4u + c;
            pos[vi] = k_pos[vi];
            nrm[vi] = k_nrm[f];
            tan[vi] = k_tan[f];
            uv[vi] = k_uv[c];
        }
        idx[f * 6u + 0u] = (uint16_t)(f * 4u + 0u);
        idx[f * 6u + 1u] = (uint16_t)(f * 4u + 1u);
        idx[f * 6u + 2u] = (uint16_t)(f * 4u + 2u);
        idx[f * 6u + 3u] = (uint16_t)(f * 4u + 0u);
        idx[f * 6u + 4u] = (uint16_t)(f * 4u + 2u);
        idx[f * 6u + 5u] = (uint16_t)(f * 4u + 3u);
    }
    md.positions = pos;
    md.normals = nrm;
    md.tangents = tan;
    md.uv0 = uv;
    md.uv1 = uv;
    md.vertex_count = 24u;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = 36u;
    if (lnv_r3d_mesh_create(r3d, &md, &m) != LNV_OK) LNV_CHECK(0);
    return m;
}

static LnvR3dMesh s3d_g_make_skinned_banner(LnvRender3D *r3d)
{
    /* 3x2 grid (6 vertices, 4 triangles): bottom row bound to j0, top row bound to j1. */
    static const LnvVec3 k_pos[6] = {
        {-0.7f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}, {0.7f, 0.0f, 0.0f},
        {-0.7f, 1.4f, 0.0f}, {0.0f, 1.4f, 0.0f}, {0.7f, 1.4f, 0.0f},
    };
    static const LnvVec3 k_nrm[6] = {
        {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}
    };
    static const LnvVec4 k_tan[6] = {
        {1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}, {1, 0, 0, 1}
    };
    static const LnvVec2 k_uv[6] = {
        {0.0f, 1.0f}, {0.5f, 1.0f}, {1.0f, 1.0f},
        {0.0f, 0.0f}, {0.5f, 0.0f}, {1.0f, 0.0f},
    };
    static const uint16_t k_idx[12] = {
        0u, 1u, 4u, 0u, 4u, 3u,
        1u, 2u, 5u, 1u, 5u, 4u,
    };
    static const uint16_t k_joints[24] = {
        0, 0, 0, 0,  0, 0, 0, 0,  0, 0, 0, 0,
        1, 0, 0, 0,  1, 0, 0, 0,  1, 0, 0, 0,
    };
    static const float k_weights[24] = {
        1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f, 0.0f,
        0.75f, 0.25f, 0.0f, 0.0f,  0.75f, 0.25f, 0.0f, 0.0f,  0.75f, 0.25f, 0.0f, 0.0f,
    };
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh m = {0};
    md.positions = k_pos;
    md.normals = k_nrm;
    md.tangents = k_tan;
    md.uv0 = k_uv;
    md.uv1 = k_uv;
    md.vertex_count = 6u;
    md.joints = k_joints;
    md.weights = k_weights;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = k_idx;
    md.index_count = 12u;
    if (lnv_r3d_mesh_create(r3d, &md, &m) != LNV_OK) LNV_CHECK(0);
    return m;
}

static void s3d_g_run(LnvGpuBackend backend)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender3D *r3d = NULL;
    LnvScene3D *scene = NULL;
    LnvGpuTexture rt = {0};
    LnvGpuTextureDesc td;
    LnvR3dEnv env = {0};
    LnvR3dMesh cube = {0}, banner = {0};
    LnvR3dMaterial floor_mat = {0}, gold_mat = {0}, blue_mat = {0}, banner_mat = {0};
    LnvS3dNode floor_n = {0}, pivot_n = {0}, child_n = {0}, banner_n = {0};
    LnvS3dNode j0 = {0}, j1 = {0}, cam_n = {0}, light_n = {0};
    LnvS3dSkin skin = {0};
    LnvS3dClip clip_a = {0}, clip_b = {0};
    LnvR3dTarget tgt = lnv_r3d_target_init();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t pitch = ((S3D_G_W * 4u) + 255u) & ~255u;
    uint8_t *tmp = NULL;
    uint8_t *rgba = NULL;
    uint32_t y;
    char msg[256];
    const char *bname = s3d_g_backend_name(backend);

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    dd.backend = backend;
    dd.flags = s3d_g_device_flags(backend);
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK) {
        printf("  golden.%s.s3d_hierarchy_blend: skipping (%s)\n", bname, lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }

    LNV_REQUIRE(lnv_r3d_create(dev, NULL, &r3d) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_create(r3d, NULL, &scene) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = S3D_G_W; td.height = S3D_G_H;
    td.mip_levels = 1u; td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    {
        LnvR3dProceduralSkyDesc sk = lnv_r3d_procedural_sky_desc_init();
        sk.sun_direction = lnv_vec3(0.45f, 0.75f, 0.5f);
        sk.sun_intensity = 3.0f;
        LNV_REQUIRE(lnv_r3d_env_create_procedural_sky(r3d, &sk, &env) == LNV_OK);
    }

    cube = s3d_g_make_cube(r3d);
    banner = s3d_g_make_skinned_banner(r3d);

    {
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_PBR;
        md.base_color_factor = s3d_g_color(0.24f, 0.27f, 0.32f, 1.0f);
        md.metallic_factor = 0.0f;
        md.roughness_factor = 0.72f;
        LNV_REQUIRE(lnv_r3d_material_create(r3d, &md, &floor_mat) == LNV_OK);

        md.base_color_factor = s3d_g_color(0.95f, 0.74f, 0.24f, 1.0f);
        md.metallic_factor = 0.90f;
        md.roughness_factor = 0.22f;
        LNV_REQUIRE(lnv_r3d_material_create(r3d, &md, &gold_mat) == LNV_OK);

        md.base_color_factor = s3d_g_color(0.20f, 0.56f, 0.94f, 1.0f);
        md.metallic_factor = 0.10f;
        md.roughness_factor = 0.35f;
        LNV_REQUIRE(lnv_r3d_material_create(r3d, &md, &blue_mat) == LNV_OK);

        md.base_color_factor = s3d_g_color(0.90f, 0.28f, 0.30f, 1.0f);
        md.metallic_factor = 0.0f;
        md.roughness_factor = 0.45f;
        md.double_sided = true;
        LNV_REQUIRE(lnv_r3d_material_create(r3d, &md, &banner_mat) == LNV_OK);
    }

    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "floor", &floor_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "pivot", &pivot_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, pivot_n, "child", &child_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "j0", &j0) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, j0, "j1", &j1) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "banner", &banner_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "cam", &cam_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "light", &light_n) == LNV_OK);

    {
        LnvS3dTransform t = lnv_s3d_transform_init();
        t.translation = lnv_vec3(0.0f, -0.65f, 0.0f);
        t.scale = lnv_vec3(6.0f, 0.2f, 6.0f);
        LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, floor_n, &t));
        LNV_CHECK_OK(lnv_s3d_node_set_mesh(scene, floor_n, cube, &floor_mat, 1u));

        t = lnv_s3d_transform_init();
        t.translation = lnv_vec3(-0.75f, 0.1f, 0.0f);
        t.rotation = lnv_quat_from_axis_angle(lnv_vec3(0.0f, 1.0f, 0.0f), 0.45f);
        LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, pivot_n, &t));
        LNV_CHECK_OK(lnv_s3d_node_set_mesh(scene, pivot_n, cube, &gold_mat, 1u));

        t = lnv_s3d_transform_init();
        t.translation = lnv_vec3(1.15f, 0.45f, 0.2f);
        t.scale = lnv_vec3(0.65f, 0.65f, 0.65f);
        LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, child_n, &t));
        LNV_CHECK_OK(lnv_s3d_node_set_mesh(scene, child_n, cube, &blue_mat, 1u));

        t = lnv_s3d_transform_init();
        t.translation = lnv_vec3(1.05f, -0.5f, -0.35f);
        LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, j0, &t));
        LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, banner_n, &t));

        {
            LnvS3dNode joints[2] = {j0, j1};
            LnvMat4 ibms[2] = {lnv_mat4_identity(), lnv_mat4_identity()};
            LnvS3dSkinDesc sd = lnv_s3d_skin_desc_init();
            sd.joints = joints;
            sd.inverse_bind_matrices = ibms;
            sd.joint_count = 2u;
            LNV_REQUIRE(lnv_s3d_skin_create(scene, &sd, &skin) == LNV_OK);
            LNV_CHECK_OK(lnv_s3d_node_set_mesh(scene, banner_n, banner, &banner_mat, 1u));
            LNV_CHECK_OK(lnv_s3d_node_set_skin(scene, banner_n, skin));
        }

        {
            LnvR3dCamera cam = lnv_r3d_camera_init();
            LnvR3dLight sun = lnv_r3d_light_init();
            t = lnv_s3d_transform_init();
            t.translation = lnv_vec3(0.15f, 1.35f, 4.1f);
            t.rotation = lnv_quat_from_axis_angle(lnv_vec3(1.0f, 0.0f, 0.0f), -0.26f);
            LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, cam_n, &t));
            cam.projection = LNV_R3D_PROJ_PERSPECTIVE;
            cam.fov_y_rad = 45.0f * (S3D_G_PI / 180.0f);
            cam.z_near = 0.1f; cam.z_far = 50.0f;
            LNV_CHECK_OK(lnv_s3d_node_set_camera(scene, cam_n, &cam));

            sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
            sun.direction = lnv_vec3(-0.45f, -0.75f, -0.5f);
            sun.color = lnv_vec3(1.0f, 0.96f, 0.90f);
            sun.intensity = 3.2f;
            LNV_CHECK_OK(lnv_s3d_node_set_light(scene, light_n, &sun));
        }
    }

    /* Two clips blended at t=0.5s: clip_a (weight 0.65) + clip_b (weight 0.35) bending j1. */
    {
        float times[2] = {0.0f, 1.0f};
        LnvQuat q0 = lnv_quat_identity();
        LnvQuat qa = lnv_quat_from_axis_angle(lnv_vec3(0.0f, 0.0f, 1.0f), 0.70f);
        LnvQuat qb = lnv_quat_from_axis_angle(lnv_vec3(1.0f, 0.0f, 0.0f), 0.55f);
        float rot_a[8] = {q0.x, q0.y, q0.z, q0.w, qa.x, qa.y, qa.z, qa.w};
        float rot_b[8] = {q0.x, q0.y, q0.z, q0.w, qb.x, qb.y, qb.z, qb.w};
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc clip_d = lnv_s3d_clip_desc_init();
        LnvS3dClipPlayDesc pd = lnv_s3d_clip_play_desc_init();

        memset(&ch, 0, sizeof(ch));
        ch.target_node = j1; ch.path = LNV_S3D_ANIM_ROTATION; ch.interpolation = LNV_S3D_INTERP_LINEAR;
        ch.times_sec = times; ch.values = rot_a; ch.keyframe_count = 2u;
        clip_d.channels = &ch; clip_d.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(scene, &clip_d, &clip_a) == LNV_OK);

        ch.values = rot_b;
        LNV_REQUIRE(lnv_s3d_clip_create(scene, &clip_d, &clip_b) == LNV_OK);

        pd.weight = 0.65f;
        LNV_CHECK_OK(lnv_s3d_clip_play(scene, clip_a, &pd));
        pd.weight = 0.35f;
        LNV_CHECK_OK(lnv_s3d_clip_play(scene, clip_b, &pd));
        LNV_CHECK_OK(lnv_s3d_update(scene, 0.5));
    }

    tgt.color_texture = rt;
    tgt.env = env;
    tgt.clear_color.r = 0.08f; tgt.clear_color.g = 0.11f; tgt.clear_color.b = 0.16f; tgt.clear_color.a = 1.0f;

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_s3d_render(scene, &tgt, cam_n, NULL, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)S3D_G_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = S3D_G_W; reg.height = S3D_G_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));

    tmp = (uint8_t *)malloc((size_t)pitch * (size_t)S3D_G_H);
    rgba = (uint8_t *)malloc((size_t)S3D_G_W * (size_t)S3D_G_H * 4u);
    LNV_REQUIRE(tmp != NULL && rgba != NULL);
    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, tmp, (uint64_t)pitch * (uint64_t)S3D_G_H));
    for (y = 0u; y < S3D_G_H; ++y) {
        memcpy(rgba + (size_t)y * (size_t)S3D_G_W * 4u, tmp + (size_t)y * (size_t)pitch, (size_t)S3D_G_W * 4u);
    }

    LNV_CHECK(golden_check(bname, "s3d_hierarchy_blend", rgba, S3D_G_W, S3D_G_H, msg, sizeof(msg)));

    free(rgba);
    free(tmp);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_s3d_clip_destroy(scene, clip_b);
    lnv_s3d_clip_destroy(scene, clip_a);
    lnv_s3d_skin_destroy(scene, skin);
    lnv_r3d_material_destroy(r3d, banner_mat);
    lnv_r3d_material_destroy(r3d, blue_mat);
    lnv_r3d_material_destroy(r3d, gold_mat);
    lnv_r3d_material_destroy(r3d, floor_mat);
    lnv_r3d_mesh_destroy(r3d, banner);
    lnv_r3d_mesh_destroy(r3d, cube);
    lnv_r3d_env_destroy(r3d, env);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_s3d_destroy(scene);
    lnv_r3d_destroy(r3d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}

#if defined(LNV_GOLDEN_MODEL_IMPORT)
/* 64x64 4-quadrant RGBA PNG: TL=red (235,40,40), TR=green (40,210,60),
 * BL=blue (40,90,235), BR=yellow (245,215,40). */
static const uint8_t k_s3d_g_quad_png_[174] = {
    0x89u, 0x50u, 0x4eu, 0x47u, 0x0du, 0x0au, 0x1au, 0x0au, 0x00u, 0x00u, 0x00u, 0x0du, 0x49u, 0x48u, 0x44u, 0x52u,
    0x00u, 0x00u, 0x00u, 0x40u, 0x00u, 0x00u, 0x00u, 0x40u, 0x08u, 0x06u, 0x00u, 0x00u, 0x00u, 0xaau, 0x69u, 0x71u,
    0xdeu, 0x00u, 0x00u, 0x00u, 0x75u, 0x49u, 0x44u, 0x41u, 0x54u, 0x78u, 0xdau, 0xedu, 0xd0u, 0x21u, 0x01u, 0x00u,
    0x20u, 0x10u, 0x04u, 0x30u, 0xe2u, 0x5cu, 0x08u, 0x92u, 0x10u, 0x1bu, 0x43u, 0x08u, 0x34u, 0x1au, 0x62u, 0xbcu,
    0x60u, 0x62u, 0x05u, 0xd6u, 0x76u, 0x72u, 0x2bu, 0x65u, 0xf6u, 0x52u, 0x4du, 0x80u, 0x00u, 0x01u, 0x02u, 0x04u,
    0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x00u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x00u, 0x01u,
    0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x00u, 0x01u, 0x02u, 0x04u, 0x08u, 0xf8u, 0x20u, 0x20u, 0x63u,
    0xdfu, 0x4au, 0x67u, 0xa5u, 0x94u, 0x00u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x00u, 0x01u,
    0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u, 0x00u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u,
    0x00u, 0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0xf0u, 0x41u, 0xc0u, 0x03u, 0x27u, 0x3au, 0x3au, 0x4au, 0xc1u, 0x5cu,
    0xaau, 0xf1u, 0x00u, 0x00u, 0x00u, 0x00u, 0x49u, 0x45u, 0x4eu, 0x44u, 0xaeu, 0x42u, 0x60u, 0x82u,
};

typedef struct S3dGMemEntry_ {
    const char *name;
    const void *data;
    size_t size;
} S3dGMemEntry_;

typedef struct S3dGMemFile_ {
    const S3dGMemEntry_ *entry;
    size_t pos;
} S3dGMemFile_;

typedef struct S3dGMemFs_ {
    const S3dGMemEntry_ *entries;
    size_t count;
} S3dGMemFs_;

static LnvResult s3d_g_fs_open_(void *user, const char *path, LnvFile **out_file)
{
    const S3dGMemFs_ *mfs = (const S3dGMemFs_ *)user;
    size_t i;
    for (i = 0u; i < mfs->count; ++i) {
        if (strcmp(mfs->entries[i].name, path) == 0) {
            S3dGMemFile_ *f = (S3dGMemFile_ *)malloc(sizeof(*f));
            if (f == NULL) return LNV_ERR_OUT_OF_MEMORY;
            f->entry = &mfs->entries[i];
            f->pos = 0u;
            *out_file = (LnvFile *)f;
            return LNV_OK;
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static void s3d_g_fs_close_(void *user, LnvFile *file)
{
    (void)user;
    free(file);
}

static LnvResult s3d_g_fs_read_(void *user, LnvFile *file, void *buf, size_t max_bytes, size_t *out_read)
{
    S3dGMemFile_ *f = (S3dGMemFile_ *)file;
    size_t rem = f->entry->size - f->pos;
    size_t n = max_bytes < rem ? max_bytes : rem;
    (void)user;
    if (n > 0u) memcpy(buf, (const uint8_t *)f->entry->data + f->pos, n);
    f->pos += n;
    *out_read = n;
    return LNV_OK;
}

static LnvResult s3d_g_fs_size_(void *user, LnvFile *file, uint64_t *out_size)
{
    S3dGMemFile_ *f = (S3dGMemFile_ *)file;
    (void)user;
    *out_size = (uint64_t)f->entry->size;
    return LNV_OK;
}

static void s3d_g_run_obj_textured_quad(LnvGpuBackend backend)
{
    static const char k_obj[] =
        "mtllib quad.mtl\n"
        "usemtl Quad #1\n"
        "v -1.0 -1.0 0.0\n"
        "v  1.0 -1.0 0.0\n"
        "v  1.0  1.0 0.0\n"
        "v -1.0  1.0 0.0\n"
        "vt 0.0 0.0\n"
        "vt 1.0 0.0\n"
        "vt 1.0 1.0\n"
        "vt 0.0 1.0\n"
        "vn 0.0 0.0 1.0\n"
        "f 1/1/1 2/2/1 3/3/1 4/4/1\n";
    static const char k_mtl[] =
        "newmtl Quad #1\n"
        "Kd 1.0 1.0 1.0\n"
        "Ns 10.0\n"
        "map_Kd quad#1.png\n";
    S3dGMemEntry_ entries[2];
    S3dGMemFs_ mfs;
    LnvFileSystem fs = lnv_file_system_init();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvRender3D *r3d = NULL;
    LnvScene3D *scene = NULL;
    LnvGpuTexture rt = {0};
    LnvGpuTextureDesc td;
    LnvR3dEnv env = {0};
    LnvS3dAsset asset = {0};
    LnvS3dNode cam_n = {0}, light_n = {0};
    LnvModelImportOptions opts = lnv_model_import_options_init();
    LnvModelImportStats stats = lnv_model_import_stats_init();
    LnvR3dTarget tgt = lnv_r3d_target_init();
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint32_t pitch = ((S3D_G_W * 4u) + 255u) & ~255u;
    uint8_t *tmp = NULL, *rgba = NULL;
    uint32_t y;
    char msg[256];
    const char *bname = s3d_g_backend_name(backend);

    entries[0].name = "quad.mtl";   entries[0].data = k_mtl;            entries[0].size = sizeof(k_mtl) - 1u;
    entries[1].name = "quad#1.png"; entries[1].data = k_s3d_g_quad_png_; entries[1].size = sizeof(k_s3d_g_quad_png_);
    mfs.entries = entries;
    mfs.count = 2u;
    fs.user = &mfs;
    fs.open_read = s3d_g_fs_open_;
    fs.close = s3d_g_fs_close_;
    fs.read = s3d_g_fs_read_;
    fs.file_size = s3d_g_fs_size_;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    dd.backend = backend;
    dd.flags = s3d_g_device_flags(backend);
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK) {
        printf("  golden.%s.s3d_obj_textured_quad: skipping (%s)\n", bname, lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(lnv_r3d_create(dev, NULL, &r3d) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_create(r3d, NULL, &scene) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = S3D_G_W; td.height = S3D_G_H;
    td.mip_levels = 1u; td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    {
        LnvR3dProceduralSkyDesc sk = lnv_r3d_procedural_sky_desc_init();
        sk.sun_direction = lnv_vec3(0.0f, 0.2f, 1.0f);
        sk.sun_intensity = 2.0f;
        LNV_REQUIRE(lnv_r3d_env_create_procedural_sky(r3d, &sk, &env) == LNV_OK);
    }

    opts.allow_external_files = true;
    opts.decode_textures = true;
    LNV_REQUIRE(lnv_model_import_obj_memory(
                    scene, k_obj, sizeof(k_obj) - 1u, &fs, NULL, &opts, &asset, &stats) == LNV_OK);
    LNV_CHECK(stats.textures_created == 1u);

    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "cam", &cam_n) == LNV_OK);
    {
        LnvS3dTransform t = lnv_s3d_transform_init();
        LnvR3dCamera cam = lnv_r3d_camera_init();
        t.translation = lnv_vec3(0.0f, 0.0f, 3.0f);
        LNV_CHECK_OK(lnv_s3d_node_set_trs(scene, cam_n, &t));
        cam.projection = LNV_R3D_PROJ_ORTHOGRAPHIC;
        cam.ortho_width = 3.2f;
        cam.ortho_height = 2.4f;
        cam.z_near = 0.1f;
        cam.z_far = 20.0f;
        LNV_CHECK_OK(lnv_s3d_node_set_camera(scene, cam_n, &cam));
    }
    LNV_REQUIRE(lnv_s3d_node_create(scene, (LnvS3dNode){0}, "sun", &light_n) == LNV_OK);
    {
        LnvR3dLight lt = lnv_r3d_light_init();
        lt.kind = LNV_R3D_LIGHT_DIRECTIONAL;
        lt.direction = lnv_vec3(0.0f, 0.0f, -1.0f);
        lt.color = lnv_vec3(1.0f, 1.0f, 1.0f);
        lt.intensity = 3.0f;
        LNV_CHECK_OK(lnv_s3d_node_set_light(scene, light_n, &lt));
    }
    LNV_CHECK_OK(lnv_s3d_update(scene, 0.0));

    tgt.color_texture = rt;
    tgt.env = env;
    tgt.clear_color = s3d_g_color(0.08f, 0.09f, 0.12f, 1.0f);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_s3d_render(scene, &tgt, cam_n, NULL, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)S3D_G_H;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = S3D_G_W; reg.height = S3D_G_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));

    tmp = (uint8_t *)malloc((size_t)pitch * (size_t)S3D_G_H);
    rgba = (uint8_t *)malloc((size_t)S3D_G_W * (size_t)S3D_G_H * 4u);
    LNV_REQUIRE(tmp != NULL && rgba != NULL);
    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, tmp, (uint64_t)pitch * (uint64_t)S3D_G_H));
    for (y = 0u; y < S3D_G_H; ++y) {
        memcpy(rgba + (size_t)y * (size_t)S3D_G_W * 4u, tmp + (size_t)y * (size_t)pitch, (size_t)S3D_G_W * 4u);
    }

    /* Verify corner quadrant dominance directly (catches V-axis upside-down flip):
     * TL (75, 45)=red, TR (125, 45)=green, BL (75, 105)=blue, BR (125, 105)=yellow. */
    {
        const uint8_t *tl = rgba + (45u * S3D_G_W + 75u) * 4u;
        const uint8_t *tr = rgba + (45u * S3D_G_W + 125u) * 4u;
        const uint8_t *bl = rgba + (105u * S3D_G_W + 75u) * 4u;
        const uint8_t *br = rgba + (105u * S3D_G_W + 125u) * 4u;
        LNV_CHECK(tl[0] > tl[1] + 60u && tl[0] > tl[2] + 60u);
        LNV_CHECK(tr[1] > tr[0] + 60u && tr[1] > tr[2] + 60u);
        LNV_CHECK(bl[2] > bl[0] + 60u && bl[2] > bl[1] + 60u);
        LNV_CHECK(br[0] > br[2] + 60u && br[1] > br[2] + 60u);
    }

    LNV_CHECK(golden_check(bname, "s3d_obj_textured_quad", rgba, S3D_G_W, S3D_G_H, msg, sizeof(msg)));

    free(rgba);
    free(tmp);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_s3d_asset_destroy(scene, asset);
    lnv_r3d_env_destroy(r3d, env);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_s3d_destroy(scene);
    lnv_r3d_destroy(r3d);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
}
#endif /* LNV_GOLDEN_MODEL_IMPORT */

#if defined(LNV_GOLDEN_D3D11)
static void test_s3d_g_d3d11(void) { s3d_g_run(LNV_GPU_BACKEND_D3D11); }
#if defined(LNV_GOLDEN_MODEL_IMPORT)
static void test_s3d_g_obj_d3d11(void) { s3d_g_run_obj_textured_quad(LNV_GPU_BACKEND_D3D11); }
#endif
LNV_TEST_SUITE(golden_scene3d_d3d11) = {
    {"golden.d3d11.s3d_hierarchy_blend", test_s3d_g_d3d11},
#if defined(LNV_GOLDEN_MODEL_IMPORT)
    {"golden.d3d11.s3d_obj_textured_quad", test_s3d_g_obj_d3d11},
#endif
};
LNV_TEST_SUITE_COUNT(golden_scene3d_d3d11);
#endif

#if defined(LNV_GOLDEN_D3D12)
static void test_s3d_g_d3d12(void) { s3d_g_run(LNV_GPU_BACKEND_D3D12); }
#if defined(LNV_GOLDEN_MODEL_IMPORT)
static void test_s3d_g_obj_d3d12(void) { s3d_g_run_obj_textured_quad(LNV_GPU_BACKEND_D3D12); }
#endif
LNV_TEST_SUITE(golden_scene3d_d3d12) = {
    {"golden.d3d12.s3d_hierarchy_blend", test_s3d_g_d3d12},
#if defined(LNV_GOLDEN_MODEL_IMPORT)
    {"golden.d3d12.s3d_obj_textured_quad", test_s3d_g_obj_d3d12},
#endif
};
LNV_TEST_SUITE_COUNT(golden_scene3d_d3d12);
#endif

#if defined(LNV_GOLDEN_VULKAN)
static void test_s3d_g_vulkan(void) { s3d_g_run(LNV_GPU_BACKEND_VULKAN); }
#if defined(LNV_GOLDEN_MODEL_IMPORT)
static void test_s3d_g_obj_vulkan(void) { s3d_g_run_obj_textured_quad(LNV_GPU_BACKEND_VULKAN); }
#endif
LNV_TEST_SUITE(golden_scene3d_vulkan) = {
    {"golden.vulkan.s3d_hierarchy_blend", test_s3d_g_vulkan},
#if defined(LNV_GOLDEN_MODEL_IMPORT)
    {"golden.vulkan.s3d_obj_textured_quad", test_s3d_g_obj_vulkan},
#endif
};
LNV_TEST_SUITE_COUNT(golden_scene3d_vulkan);
#endif

#if defined(LNV_GOLDEN_METAL)
static void test_s3d_g_metal(void) { s3d_g_run(LNV_GPU_BACKEND_METAL); }
#if defined(LNV_GOLDEN_MODEL_IMPORT)
static void test_s3d_g_obj_metal(void) { s3d_g_run_obj_textured_quad(LNV_GPU_BACKEND_METAL); }
#endif
LNV_TEST_SUITE(golden_scene3d_metal) = {
    {"golden.metal.s3d_hierarchy_blend", test_s3d_g_metal},
#if defined(LNV_GOLDEN_MODEL_IMPORT)
    {"golden.metal.s3d_obj_textured_quad", test_s3d_g_obj_metal},
#endif
};
LNV_TEST_SUITE_COUNT(golden_scene3d_metal);
#endif

#if defined(LNV_GOLDEN_GLES3)
static bool s3d_g_gles3_skip_(const char *scene_name)
{
    static int state = -1;
    if (s3d_g_env_on("LNV_TEST_GLES3_REQUIRED")) return false;
    if (state < 0) {
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvResult res;
        if (lnv_context_create(NULL, &ctx) != LNV_OK) return false;
        gd.backend = LNV_GPU_BACKEND_GLES3;
        gd.flags = s3d_g_device_flags(LNV_GPU_BACKEND_GLES3);
        res = lnv_gpu_device_create(ctx, &gd, &dev);
        if (res != LNV_OK && res == LNV_ERR_UNSUPPORTED) {
            printf("  SKIP golden.gles3.%s (GL 3.3 unavailable; set LNV_TEST_GLES3_REQUIRED=1 to fail): %s\n",
                   scene_name, lnv_context_last_error(ctx));
            state = 1;
        } else {
            state = 0;
        }
        if (dev != NULL) lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
    } else if (state == 1) {
        printf("  SKIP golden.gles3.%s (GL 3.3 unavailable)\n", scene_name);
    }
    return state == 1;
}
static void test_s3d_g_gles3(void) { if (!s3d_g_gles3_skip_("s3d_hierarchy_blend")) s3d_g_run(LNV_GPU_BACKEND_GLES3); }
#if defined(LNV_GOLDEN_MODEL_IMPORT)
static void test_s3d_g_obj_gles3(void) { if (!s3d_g_gles3_skip_("s3d_obj_textured_quad")) s3d_g_run_obj_textured_quad(LNV_GPU_BACKEND_GLES3); }
#endif
LNV_TEST_SUITE(golden_scene3d_gles3) = {
    {"golden.gles3.s3d_hierarchy_blend", test_s3d_g_gles3},
#if defined(LNV_GOLDEN_MODEL_IMPORT)
    {"golden.gles3.s3d_obj_textured_quad", test_s3d_g_obj_gles3},
#endif
};
LNV_TEST_SUITE_COUNT(golden_scene3d_gles3);
#endif
