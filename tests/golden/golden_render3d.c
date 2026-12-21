/*
 * Lunivect tests - Phase 6 Render3D Golden scenes (task T6-R3D-01, RFC-0024).
 * SPDX-License-Identifier: MIT
 *
 * Renders 6 deterministic 200x150 offscreen 3D core scenes across D3D11 (WARP),
 * D3D12 (WARP), Vulkan (lavapipe), and Metal:
 *   1. r3d_unlit_depth  - unlit intersecting geometry & reverse-Z depth occlusion
 *   2. r3d_pbr_matrix   - 4x3 metallic-roughness PBR sphere matrix + directional light + procedural IBL
 *   3. r3d_multi_light  - directional + warm point + cyan spot lights over PBR floor & spheres
 *   4. r3d_csm_shadows  - 3-cascade directional CSM + 9-tap hardware PCF shadows
 *   5. r3d_alpha_sort   - alpha-mask cutout + back-to-front translucent blend sorting
 *   6. r3d_msaa_skybox  - 4x MSAA rotated metallic/dielectric geometry + HDR procedural skybox + AgX
 * References live under tests/golden/ref/<backend>/<scene>.png.
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render3d.h"
#include "../render3d/shaders/generated/custom_pbr_stripe.h"
#include "../render3d/shaders/generated/custom_unlit_glow.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define R3D_G_W 200u
#define R3D_G_H 150u
#define R3D_G_PI 3.14159265358979323846f

static bool r3d_g_env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] != '\0' && strcmp(v, "0") != 0;
}

static uint32_t r3d_g_device_flags(LnvGpuBackend backend)
{
    uint32_t flags = LNV_GPU_DEVICE_DEBUG;
    if (backend == LNV_GPU_BACKEND_D3D11 || backend == LNV_GPU_BACKEND_D3D12) {
        if (!r3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    } else if (backend == LNV_GPU_BACKEND_VULKAN) {
        if (!r3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (!r3d_g_env_on("LNV_TEST_VK_VALIDATION")) flags &= ~LNV_GPU_DEVICE_DEBUG;
    } else if (backend == LNV_GPU_BACKEND_GLES3) {
        if (!r3d_g_env_on("LNV_GOLDEN_HARDWARE")) flags |= LNV_GPU_DEVICE_SOFTWARE;
    }
    return flags;
}

static const char *r3d_g_backend_name(LnvGpuBackend backend)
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

static LnvColor r3d_g_color(float r, float g, float b, float a)
{
    LnvColor c;
    c.r = r; c.g = g; c.b = b; c.a = a;
    return c;
}

static LnvMat4 r3d_g_trs(LnvVec3 t, float ry_rad, float rx_rad, LnvVec3 s)
{
    LnvMat4 mt = lnv_mat4_translate(t);
    LnvMat4 mry = lnv_mat4_from_quat(lnv_quat_from_axis_angle(lnv_vec3(0.0f, 1.0f, 0.0f), ry_rad));
    LnvMat4 mrx = lnv_mat4_from_quat(lnv_quat_from_axis_angle(lnv_vec3(1.0f, 0.0f, 0.0f), rx_rad));
    LnvMat4 ms = lnv_mat4_scale(s);
    return lnv_mat4_mul(mt, lnv_mat4_mul(mry, lnv_mat4_mul(mrx, ms)));
}

/* Unit cube centered at origin, half-extent 0.5, CCW outward faces with per-face normals & UVs. */
static LnvR3dMesh r3d_g_make_cube(LnvRender3D *r3d)
{
    static const LnvVec3 k_pos[24] = {
        /* +Z */ {-0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f},
        /* -Z */ { 0.5f,-0.5f,-0.5f}, {-0.5f,-0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f},
        /* +X */ { 0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f}, { 0.5f, 0.5f, 0.5f},
        /* -X */ {-0.5f,-0.5f,-0.5f}, {-0.5f,-0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f,-0.5f},
        /* +Y */ {-0.5f, 0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, { 0.5f, 0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f},
        /* -Y */ {-0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f, 0.5f}, {-0.5f,-0.5f, 0.5f},
    };
    static const LnvVec3 k_norm[24] = {
        { 0, 0, 1}, { 0, 0, 1}, { 0, 0, 1}, { 0, 0, 1},
        { 0, 0,-1}, { 0, 0,-1}, { 0, 0,-1}, { 0, 0,-1},
        { 1, 0, 0}, { 1, 0, 0}, { 1, 0, 0}, { 1, 0, 0},
        {-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0}, {-1, 0, 0},
        { 0, 1, 0}, { 0, 1, 0}, { 0, 1, 0}, { 0, 1, 0},
        { 0,-1, 0}, { 0,-1, 0}, { 0,-1, 0}, { 0,-1, 0},
    };
    static const LnvVec2 k_uv[24] = {
        {0,1},{1,1},{1,0},{0,0}, {0,1},{1,1},{1,0},{0,0}, {0,1},{1,1},{1,0},{0,0},
        {0,1},{1,1},{1,0},{0,0}, {0,1},{1,1},{1,0},{0,0}, {0,1},{1,1},{1,0},{0,0},
    };
    uint16_t idx[36];
    uint32_t f;
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};

    for (f = 0u; f < 6u; ++f) {
        uint16_t b = (uint16_t)(f * 4u);
        idx[f * 6u + 0u] = (uint16_t)(b + 0u);
        idx[f * 6u + 1u] = (uint16_t)(b + 1u);
        idx[f * 6u + 2u] = (uint16_t)(b + 2u);
        idx[f * 6u + 3u] = (uint16_t)(b + 0u);
        idx[f * 6u + 4u] = (uint16_t)(b + 2u);
        idx[f * 6u + 5u] = (uint16_t)(b + 3u);
    }
    md.vertex_count = 24u;
    md.positions = k_pos;
    md.normals = k_norm;
    md.uv0 = k_uv;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = 36u;
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &mesh));
    return mesh;
}

/* Horizontal ground quad in XZ plane at y = 0, half-extent 1.0, normal +Y. */
static LnvR3dMesh r3d_g_make_plane(LnvRender3D *r3d)
{
    static const LnvVec3 k_pos[4] = {{-1.0f, 0.0f,  1.0f}, { 1.0f, 0.0f,  1.0f}, { 1.0f, 0.0f, -1.0f}, {-1.0f, 0.0f, -1.0f}};
    static const LnvVec3 k_norm[4] = {{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}};
    static const LnvVec2 k_uv[4] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    static const uint16_t k_idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};
    md.vertex_count = 4u;
    md.positions = k_pos;
    md.normals = k_norm;
    md.uv0 = k_uv;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = k_idx;
    md.index_count = 6u;
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &mesh));
    return mesh;
}

/* Vertical XY quad at z = 0, half-extent 1.0, normal +Z. */
static LnvR3dMesh r3d_g_make_quad_xy(LnvRender3D *r3d)
{
    static const LnvVec3 k_pos[4] = {{-1.0f, -1.0f, 0.0f}, { 1.0f, -1.0f, 0.0f}, { 1.0f,  1.0f, 0.0f}, {-1.0f,  1.0f, 0.0f}};
    static const LnvVec3 k_norm[4] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
    static const LnvVec2 k_uv[4] = {{0, 1}, {1, 1}, {1, 0}, {0, 0}};
    static const uint16_t k_idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};
    md.vertex_count = 4u;
    md.positions = k_pos;
    md.normals = k_norm;
    md.uv0 = k_uv;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = k_idx;
    md.index_count = 6u;
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &mesh));
    return mesh;
}

/* Procedural UV sphere (radius 0.5, 24 stacks x 32 slices). */
static LnvR3dMesh r3d_g_make_sphere(LnvRender3D *r3d)
{
    enum { STACKS = 16, SLICES = 24 };
    enum { VCOUNT = (STACKS + 1) * (SLICES + 1), ICOUNT = STACKS * SLICES * 6 };
    LnvVec3 pos[VCOUNT];
    LnvVec3 norm[VCOUNT];
    LnvVec2 uv[VCOUNT];
    uint16_t idx[ICOUNT];
    uint32_t st, sl, vi = 0u, ii = 0u;
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};

    for (st = 0u; st <= STACKS; ++st) {
        float v = (float)st / (float)STACKS;
        float phi = v * R3D_G_PI;
        float sp = sinf(phi);
        float cp = cosf(phi);
        for (sl = 0u; sl <= SLICES; ++sl) {
            float u = (float)sl / (float)SLICES;
            float theta = u * 2.0f * R3D_G_PI;
            float nx = sp * cosf(theta);
            float ny = cp;
            float nz = sp * sinf(theta);
            norm[vi] = lnv_vec3(nx, ny, nz);
            pos[vi] = lnv_vec3(nx * 0.5f, ny * 0.5f, nz * 0.5f);
            uv[vi] = lnv_vec2(u, v);
            vi++;
        }
    }
    for (st = 0u; st < STACKS; ++st) {
        for (sl = 0u; sl < SLICES; ++sl) {
            uint16_t a = (uint16_t)(st * (SLICES + 1u) + sl);
            uint16_t b = (uint16_t)(a + (SLICES + 1u));
            /* CCW outward winding */
            idx[ii++] = a;
            idx[ii++] = (uint16_t)(a + 1u);
            idx[ii++] = b;
            idx[ii++] = (uint16_t)(a + 1u);
            idx[ii++] = (uint16_t)(b + 1u);
            idx[ii++] = b;
        }
    }
    md.vertex_count = VCOUNT;
    md.positions = pos;
    md.normals = norm;
    md.uv0 = uv;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = ICOUNT;
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &mesh));
    return mesh;
}

typedef struct R3dGoldenCtx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender3D *r3d;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
    size_t row_bytes;
    size_t total_bytes;
} R3dGoldenCtx_;

static void r3d_g_begin_ctx(R3dGoldenCtx_ *g, LnvGpuBackend backend, uint32_t shadow_size)
{
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvR3dDesc rd = lnv_r3d_desc_init();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;

    memset(g, 0, sizeof(*g));
    LNV_REQUIRE(lnv_context_create(NULL, &g->ctx) == LNV_OK);
    gd.backend = backend;
    gd.flags = r3d_g_device_flags(backend);
    LNV_REQUIRE(lnv_gpu_device_create(g->ctx, &gd, &g->dev) == LNV_OK);

    rd.shadow_map_size = shadow_size;
    LNV_REQUIRE(lnv_r3d_create(g->dev, &rd, &g->r3d) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = R3D_G_W;
    td.height = R3D_G_H;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(g->dev, &td, NULL, &g->rt) == LNV_OK);

    g->row_bytes = ((size_t)R3D_G_W * 4u + 255u) & ~(size_t)255u;
    g->total_bytes = g->row_bytes * (size_t)R3D_G_H;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)g->total_bytes;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(g->dev, &bd, NULL, &g->rb) == LNV_OK);
}

static void r3d_g_check_and_end_ctx(R3dGoldenCtx_ *g, LnvGpuBackend backend, const char *scene_name)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    unsigned char *rgba = NULL;
    unsigned char *raw = NULL;
    char msg[256];
    uint32_t y;

    LNV_REQUIRE(lnv_gpu_begin_frame(g->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(g->dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = R3D_G_W;
    reg.height = R3D_G_H;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, g->rt, &reg, g->rb, 0u, (uint32_t)g->row_bytes);
    LNV_REQUIRE(lnv_gpu_submit(g->dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g->dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(g->dev) == LNV_OK);

    rgba = (unsigned char *)malloc((size_t)R3D_G_W * (size_t)R3D_G_H * 4u);
    raw = (unsigned char *)malloc(g->total_bytes);
    LNV_REQUIRE(rgba != NULL && raw != NULL);
    LNV_REQUIRE(lnv_gpu_buffer_read(g->dev, g->rb, 0u, raw, (uint64_t)g->total_bytes) == LNV_OK);
    for (y = 0u; y < R3D_G_H; ++y) {
        memcpy(rgba + (size_t)y * (size_t)R3D_G_W * 4u, raw + (size_t)y * g->row_bytes, (size_t)R3D_G_W * 4u);
    }
    free(raw);

    if (!golden_check(r3d_g_backend_name(backend), scene_name, rgba, R3D_G_W, R3D_G_H, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, __LINE__, "%s", msg);
    }
    free(rgba);

    lnv_gpu_buffer_destroy(g->dev, g->rb);
    lnv_gpu_texture_destroy(g->dev, g->rt);
    lnv_r3d_destroy(g->r3d);
    lnv_gpu_device_destroy(g->dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(g->ctx), 0u);
    lnv_context_destroy(g->ctx);
}

/* ---- Scene 1: Unlit geometry & reverse-Z depth occlusion ------------------------------------- */
static void r3d_g_scene_unlit_depth(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh cube;
    LnvR3dMaterial mat_red = {0}, mat_teal = {0}, mat_gold = {0};
    LnvR3dMaterialDesc md;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m1, m2, m3;

    r3d_g_begin_ctx(&g, backend, 512u);
    cube = r3d_g_make_cube(g.r3d);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.base_color_factor = r3d_g_color(0.85f, 0.16f, 0.14f, 1.0f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_red) == LNV_OK);
    md.base_color_factor = r3d_g_color(0.10f, 0.62f, 0.64f, 1.0f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_teal) == LNV_OK);
    md.base_color_factor = r3d_g_color(0.92f, 0.72f, 0.14f, 1.0f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_gold) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 1.4f, 4.2f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    cam.z_near = 0.05f;
    cam.z_far = 0.0f; /* infinite reverse-Z */

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.03f, 0.04f, 0.07f, 1.0f);
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    /* Submit near, far, and intersecting slabs out of depth order to test depth testing. */
    m1 = r3d_g_trs(lnv_vec3(-0.35f, 0.0f, 0.55f), 0.55f, 0.25f, lnv_vec3(1.1f, 1.1f, 1.1f));
    m2 = r3d_g_trs(lnv_vec3( 0.40f, 0.15f,-0.25f),-0.45f, 0.30f, lnv_vec3(1.4f, 1.2f, 1.2f));
    m3 = r3d_g_trs(lnv_vec3( 0.00f,-0.10f, 0.10f), 0.20f,-0.35f, lnv_vec3(2.4f, 0.35f, 0.65f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_red, &m1);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_teal, &m2);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_gold, &m3);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_gold);
    lnv_r3d_material_destroy(g.r3d, mat_teal);
    lnv_r3d_material_destroy(g.r3d, mat_red);
    lnv_r3d_mesh_destroy(g.r3d, cube);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_unlit_depth");
}

/* ---- Scene 2: PBR 4x3 metallic-roughness sphere matrix + procedural IBL ---------------------- */
static void r3d_g_scene_pbr_matrix(LnvGpuBackend backend)
{
    static const float k_metal[4] = {0.0f, 0.33f, 0.67f, 1.0f};
    static const float k_rough[3] = {0.18f, 0.50f, 0.88f};
    R3dGoldenCtx_ g;
    LnvR3dMesh sphere;
    LnvR3dMaterial mats[12];
    LnvR3dEnv env = {0};
    LnvR3dProceduralSkyDesc sky = lnv_r3d_procedural_sky_desc_init();
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    uint32_t r, c;

    r3d_g_begin_ctx(&g, backend, 512u);
    sphere = r3d_g_make_sphere(g.r3d);

    sky.sun_direction = lnv_vec3_normalize(lnv_vec3(0.6f, 0.7f, 0.4f));
    sky.zenith_color = lnv_vec3(0.18f, 0.38f, 0.85f);
    sky.horizon_color = lnv_vec3(0.75f, 0.82f, 0.92f);
    sky.ground_color = lnv_vec3(0.16f, 0.14f, 0.12f);
    sky.sun_intensity = 6.0f;
    sky.cubemap_size = 64u;
    LNV_REQUIRE(lnv_r3d_env_create_procedural_sky(g.r3d, &sky, &env) == LNV_OK);

    for (r = 0u; r < 3u; ++r) {
        for (c = 0u; c < 4u; ++c) {
            LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
            md.base_color_factor = r3d_g_color(0.82f, 0.56f, 0.28f, 1.0f);
            md.metallic_factor = k_metal[c];
            md.roughness_factor = k_rough[r];
            LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mats[r * 4u + c]) == LNV_OK);
        }
    }

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 5.4f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    cam.fov_y_rad = 0.78f;

    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3_normalize(lnv_vec3(-0.6f, -0.7f, -0.4f));
    sun.color = lnv_vec3(1.0f, 0.96f, 0.90f);
    sun.intensity = 3.2f;

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.04f, 0.05f, 0.08f, 1.0f);
    target.env = env;
    target.env_intensity = 1.0f;
    target.post.tone_map = LNV_R3D_TONEMAP_NEUTRAL;

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    for (r = 0u; r < 3u; ++r) {
        for (c = 0u; c < 4u; ++c) {
            float x = ((float)c - 1.5f) * 1.15f;
            float y = (1.0f - (float)r) * 1.15f;
            LnvMat4 m = lnv_mat4_translate(lnv_vec3(x, y, 0.0f));
            lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mats[r * 4u + c], &m);
        }
    }
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    for (r = 0u; r < 12u; ++r) lnv_r3d_material_destroy(g.r3d, mats[r]);
    lnv_r3d_env_destroy(g.r3d, env);
    lnv_r3d_mesh_destroy(g.r3d, sphere);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_pbr_matrix");
}

/* ---- Scene 3: Multi-light (directional + warm point + cyan spot) ----------------------------- */
static void r3d_g_scene_multi_light(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh sphere, plane;
    LnvR3dMaterial mat_floor = {0}, mat_ball = {0};
    LnvR3dMaterialDesc md;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight l_dir = lnv_r3d_light_init();
    LnvR3dLight l_pt = lnv_r3d_light_init();
    LnvR3dLight l_spot = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_floor, m_s0, m_s1, m_s2;

    r3d_g_begin_ctx(&g, backend, 512u);
    sphere = r3d_g_make_sphere(g.r3d);
    plane = r3d_g_make_plane(g.r3d);

    md = lnv_r3d_material_desc_init();
    md.base_color_factor = r3d_g_color(0.70f, 0.72f, 0.76f, 1.0f);
    md.metallic_factor = 0.0f;
    md.roughness_factor = 0.65f;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_floor) == LNV_OK);

    md.base_color_factor = r3d_g_color(0.88f, 0.88f, 0.90f, 1.0f);
    md.metallic_factor = 0.15f;
    md.roughness_factor = 0.35f;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_ball) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 2.2f, 4.6f), lnv_vec3(0.0f, 0.25f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));

    l_dir.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    l_dir.direction = lnv_vec3_normalize(lnv_vec3(0.1f, -1.0f, -0.3f));
    l_dir.color = lnv_vec3(0.35f, 0.40f, 0.55f);
    l_dir.intensity = 0.7f;

    l_pt.kind = LNV_R3D_LIGHT_POINT;
    l_pt.position = lnv_vec3(-1.8f, 1.2f, 1.2f);
    l_pt.color = lnv_vec3(1.0f, 0.42f, 0.10f);
    l_pt.intensity = 16.0f;
    l_pt.range = 8.0f;

    l_spot.kind = LNV_R3D_LIGHT_SPOT;
    l_spot.position = lnv_vec3(1.8f, 2.4f, 1.0f);
    l_spot.direction = lnv_vec3_normalize(lnv_vec3(-0.35f, -1.0f, -0.35f));
    l_spot.color = lnv_vec3(0.12f, 0.85f, 1.0f);
    l_spot.intensity = 28.0f;
    l_spot.range = 10.0f;
    l_spot.inner_cone_rad = 0.28f;
    l_spot.outer_cone_rad = 0.62f;

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.02f, 0.02f, 0.04f, 1.0f);
    target.post.tone_map = LNV_R3D_TONEMAP_ACES;

    m_floor = lnv_mat4_scale(lnv_vec3(4.5f, 1.0f, 4.5f));
    m_s0 = r3d_g_trs(lnv_vec3(-1.35f, 0.55f, 0.0f), 0.0f, 0.0f, lnv_vec3(1.1f, 1.1f, 1.1f));
    m_s1 = r3d_g_trs(lnv_vec3( 0.00f, 0.55f,-0.3f), 0.0f, 0.0f, lnv_vec3(1.1f, 1.1f, 1.1f));
    m_s2 = r3d_g_trs(lnv_vec3( 1.35f, 0.55f, 0.1f), 0.0f, 0.0f, lnv_vec3(1.1f, 1.1f, 1.1f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &l_dir);
    lnv_r3d_frame_add_light(frame, &l_pt);
    lnv_r3d_frame_add_light(frame, &l_spot);
    lnv_r3d_frame_draw_mesh(frame, plane, 0u, mat_floor, &m_floor);
    lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mat_ball, &m_s0);
    lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mat_ball, &m_s1);
    lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mat_ball, &m_s2);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_ball);
    lnv_r3d_material_destroy(g.r3d, mat_floor);
    lnv_r3d_mesh_destroy(g.r3d, plane);
    lnv_r3d_mesh_destroy(g.r3d, sphere);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_multi_light");
}

/* ---- Scene 4: 3-cascade directional CSM + hardware PCF shadows ------------------------------- */
static void r3d_g_scene_csm_shadows(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh plane, cube;
    LnvR3dMaterial mat_ground = {0}, mat_box = {0}, mat_pillar = {0};
    LnvR3dMaterialDesc md;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_ground, m_box1, m_box2, m_pillar;

    r3d_g_begin_ctx(&g, backend, 512u);
    plane = r3d_g_make_plane(g.r3d);
    cube = r3d_g_make_cube(g.r3d);

    md = lnv_r3d_material_desc_init();
    md.base_color_factor = r3d_g_color(0.84f, 0.82f, 0.76f, 1.0f);
    md.metallic_factor = 0.0f;
    md.roughness_factor = 0.85f;
    md.cast_shadows = false;
    md.receive_shadows = true;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_ground) == LNV_OK);

    md.base_color_factor = r3d_g_color(0.76f, 0.24f, 0.20f, 1.0f);
    md.roughness_factor = 0.55f;
    md.cast_shadows = true;
    md.receive_shadows = true;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_box) == LNV_OK);

    md.base_color_factor = r3d_g_color(0.24f, 0.52f, 0.78f, 1.0f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_pillar) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 3.2f, 5.8f), lnv_vec3(0.0f, 0.3f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    cam.z_near = 0.1f;
    cam.z_far = 40.0f;

    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3_normalize(lnv_vec3(0.55f, -0.80f, -0.25f));
    sun.color = lnv_vec3(1.0f, 0.97f, 0.90f);
    sun.intensity = 3.2f;
    sun.cast_shadows = true;

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.08f, 0.11f, 0.16f, 1.0f);
    target.shadows.cascade_count = 3u;
    target.shadows.max_distance = 25.0f;
    target.post.tone_map = LNV_R3D_TONEMAP_NEUTRAL;

    m_ground = lnv_mat4_scale(lnv_vec3(5.5f, 1.0f, 5.5f));
    m_box1 = r3d_g_trs(lnv_vec3(-1.4f, 0.55f, 0.4f), 0.35f, 0.0f, lnv_vec3(1.1f, 1.1f, 1.1f));
    m_box2 = r3d_g_trs(lnv_vec3( 0.2f, 1.20f,-0.4f), 0.15f, 0.2f, lnv_vec3(1.2f, 0.4f, 1.0f));
    m_pillar = r3d_g_trs(lnv_vec3(-0.3f, 1.0f, 1.2f), 0.0f, 0.0f, lnv_vec3(0.45f, 2.0f, 0.45f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    lnv_r3d_frame_draw_mesh(frame, plane, 0u, mat_ground, &m_ground);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_box, &m_box1);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_box, &m_box2);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_pillar, &m_pillar);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_pillar);
    lnv_r3d_material_destroy(g.r3d, mat_box);
    lnv_r3d_material_destroy(g.r3d, mat_ground);
    lnv_r3d_mesh_destroy(g.r3d, cube);
    lnv_r3d_mesh_destroy(g.r3d, plane);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_csm_shadows");
}

/* ---- Scene 5: Alpha-mask cutout + back-to-front translucent blend sorting -------------------- */
static void r3d_g_scene_alpha_sort(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh quad, cube;
    LnvGpuTexture mask_tex = {0};
    LnvGpuSampler nearest = {0};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuSamplerDesc sd;
    uint8_t mask_px[16u * 16u * 4u];
    LnvR3dMaterial mat_back = {0}, mat_mask = {0}, mat_b_far = {0}, mat_b_mid = {0}, mat_b_near = {0};
    LnvR3dMaterialDesc md;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_back, m_mask, m_far, m_mid, m_near;
    uint32_t y, x;

    r3d_g_begin_ctx(&g, backend, 512u);
    quad = r3d_g_make_quad_xy(g.r3d);
    cube = r3d_g_make_cube(g.r3d);

    /* Crisp 4x4 checkerboard alpha mask texture (nearest-sampled so cutout edges are exact). */
    for (y = 0u; y < 16u; ++y) {
        for (x = 0u; x < 16u; ++x) {
            bool keep = (((x >> 2) ^ (y >> 2)) & 1u) == 0u;
            uint32_t off = (y * 16u + x) * 4u;
            mask_px[off + 0u] = 240u;
            mask_px[off + 1u] = 210u;
            mask_px[off + 2u] = 80u;
            mask_px[off + 3u] = keep ? 255u : 0u;
        }
    }
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 16u;
    td.height = 16u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    init.data = mask_px;
    init.row_pitch = 16u * 4u;
    LNV_REQUIRE(lnv_gpu_texture_create(g.dev, &td, &init, &mask_tex) == LNV_OK);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.min_filter = LNV_GPU_FILTER_NEAREST;
    sd.mag_filter = LNV_GPU_FILTER_NEAREST;
    sd.mip_filter = LNV_GPU_FILTER_NEAREST;
    sd.address_u = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_v = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    LNV_REQUIRE(lnv_gpu_sampler_create(g.dev, &sd, &nearest) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.base_color_factor = r3d_g_color(0.18f, 0.26f, 0.42f, 1.0f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_back) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.alpha_mode = LNV_R3D_ALPHA_MASK;
    md.alpha_cutoff = 0.5f;
    md.double_sided = true;
    md.base_color_tex.texture = mask_tex;
    md.base_color_tex.sampler = nearest;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_mask) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.alpha_mode = LNV_R3D_ALPHA_BLEND;
    md.double_sided = true;
    md.base_color_factor = r3d_g_color(0.95f, 0.15f, 0.15f, 0.55f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_b_far) == LNV_OK);
    md.base_color_factor = r3d_g_color(0.15f, 0.90f, 0.25f, 0.55f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_b_mid) == LNV_OK);
    md.base_color_factor = r3d_g_color(0.20f, 0.45f, 0.98f, 0.55f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_b_near) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 4.6f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.05f, 0.06f, 0.09f, 1.0f);
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    m_back = r3d_g_trs(lnv_vec3(-0.9f, 0.0f, -1.2f), 0.25f, 0.15f, lnv_vec3(1.5f, 1.5f, 0.4f));
    m_mask = r3d_g_trs(lnv_vec3(-0.85f, 0.0f, 0.2f), 0.0f, 0.0f, lnv_vec3(0.95f, 0.95f, 1.0f));
    /* Submit blend quads intentionally front-to-back to verify automatic back-to-front sorting! */
    m_near = r3d_g_trs(lnv_vec3( 1.05f, -0.25f, 0.90f), 0.0f, 0.0f, lnv_vec3(0.75f, 0.75f, 1.0f));
    m_mid  = r3d_g_trs(lnv_vec3( 0.70f,  0.00f, 0.20f), 0.0f, 0.0f, lnv_vec3(0.75f, 0.75f, 1.0f));
    m_far  = r3d_g_trs(lnv_vec3( 0.35f,  0.25f,-0.50f), 0.0f, 0.0f, lnv_vec3(0.75f, 0.75f, 1.0f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_back, &m_back);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_mask, &m_mask);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_b_near, &m_near);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_b_mid, &m_mid);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_b_far, &m_far);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_b_near);
    lnv_r3d_material_destroy(g.r3d, mat_b_mid);
    lnv_r3d_material_destroy(g.r3d, mat_b_far);
    lnv_r3d_material_destroy(g.r3d, mat_mask);
    lnv_r3d_material_destroy(g.r3d, mat_back);
    lnv_gpu_sampler_destroy(g.dev, nearest);
    lnv_gpu_texture_destroy(g.dev, mask_tex);
    lnv_r3d_mesh_destroy(g.r3d, cube);
    lnv_r3d_mesh_destroy(g.r3d, quad);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_alpha_sort");
}

/* ---- Scene 6: 4x MSAA + procedural HDR skybox + IBL reflections + AgX tone mapping ----------- */
static void r3d_g_scene_msaa_skybox(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh cube, sphere;
    LnvR3dMaterial mat_gold = {0}, mat_cobalt = {0};
    LnvR3dMaterialDesc md;
    LnvR3dEnv env = {0};
    LnvR3dProceduralSkyDesc sky = lnv_r3d_procedural_sky_desc_init();
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_cube, m_sphere;

    r3d_g_begin_ctx(&g, backend, 512u);
    cube = r3d_g_make_cube(g.r3d);
    sphere = r3d_g_make_sphere(g.r3d);

    sky.sun_direction = lnv_vec3_normalize(lnv_vec3(-0.35f, 0.35f, -0.85f));
    sky.zenith_color = lnv_vec3(0.08f, 0.24f, 0.72f);
    sky.horizon_color = lnv_vec3(0.95f, 0.62f, 0.36f);
    sky.ground_color = lnv_vec3(0.10f, 0.12f, 0.16f);
    sky.sun_intensity = 10.0f;
    sky.cubemap_size = 64u;
    LNV_REQUIRE(lnv_r3d_env_create_procedural_sky(g.r3d, &sky, &env) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.base_color_factor = r3d_g_color(0.98f, 0.76f, 0.32f, 1.0f);
    md.metallic_factor = 1.0f;
    md.roughness_factor = 0.22f;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_gold) == LNV_OK);

    md.base_color_factor = r3d_g_color(0.14f, 0.32f, 0.82f, 1.0f);
    md.metallic_factor = 0.1f;
    md.roughness_factor = 0.30f;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_cobalt) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.55f, 3.6f), lnv_vec3(0.0f, 0.05f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));

    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3_normalize(lnv_vec3(0.35f, -0.35f, 0.85f));
    sun.color = lnv_vec3(1.0f, 0.88f, 0.72f);
    sun.intensity = 2.5f;

    target.color_texture = g.rt;
    target.msaa_samples = 4u;
    target.env = env;
    target.env_intensity = 1.0f;
    target.draw_skybox = true;
    target.post.tone_map = LNV_R3D_TONEMAP_AGX;

    m_cube = r3d_g_trs(lnv_vec3(-0.75f, -0.05f, 0.15f), 0.62f, 0.42f, lnv_vec3(1.25f, 1.25f, 1.25f));
    m_sphere = r3d_g_trs(lnv_vec3( 0.80f,  0.10f,-0.10f), 0.0f, 0.0f, lnv_vec3(1.45f, 1.45f, 1.45f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_gold, &m_cube);
    lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mat_cobalt, &m_sphere);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_cobalt);
    lnv_r3d_material_destroy(g.r3d, mat_gold);
    lnv_r3d_env_destroy(g.r3d, env);
    lnv_r3d_mesh_destroy(g.r3d, sphere);
    lnv_r3d_mesh_destroy(g.r3d, cube);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_msaa_skybox");
}

static void r3d_g_scene_adv_skin_morph_custom(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh ground, sphere, skin_bar = {0};
    LnvR3dMaterial mat_ground = {0}, mat_pbr_c = {0}, mat_unlit_c = {0};
    LnvR3dShader sh_pbr = {0}, sh_unlit = {0};
    LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS];
    LnvR3dShaderDesc sd;
    LnvGpuTexture tex0 = {0};
    LnvR3dMaterialDesc md;
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_ground, m_bar, m_sphere;
    LnvMat4 joints[2];
    float morph_w[1] = {0.45f};
    float u_pbr[8] = {0.15f, 0.92f, 0.45f, 4.0f, 0.25f, 0.35f, 0.15f, 0.0f};
    float u_unlit[8] = {0.15f, 0.25f, 0.85f, 2.2f, 0.95f, 0.75f, 0.20f, 1.0f};

    r3d_g_begin_ctx(&g, backend, 512u);
    ground = r3d_g_make_cube(g.r3d);
    sphere = r3d_g_make_sphere(g.r3d);

    /* Skinned + morphable segmented prism (8 verts, 2 joints, 1 morph target). */
    {
        LnvVec3 pos[8] = {
            {-0.35f, 0.0f, -0.35f}, {0.35f, 0.0f, -0.35f}, {0.35f, 0.0f, 0.35f}, {-0.35f, 0.0f, 0.35f},
            {-0.35f, 1.4f, -0.35f}, {0.35f, 1.4f, -0.35f}, {0.35f, 1.4f, 0.35f}, {-0.35f, 1.4f, 0.35f},
        };
        LnvVec3 norm[8] = {
            {-0.577f, 0.0f, -0.577f}, {0.577f, 0.0f, -0.577f}, {0.577f, 0.0f, 0.577f}, {-0.577f, 0.0f, 0.577f},
            {-0.577f, 0.4f, -0.577f}, {0.577f, 0.4f, -0.577f}, {0.577f, 0.4f, 0.577f}, {-0.577f, 0.4f, 0.577f},
        };
        LnvVec2 uv[8] = {
            {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
            {0.0f, 0.0f}, {1.0f, 0.0f}, {1.0f, 1.0f}, {0.0f, 1.0f},
        };
        uint16_t jidx[8u * 4u] = {
            0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0,
            1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0,
        };
        float jw[8u * 4u] = {
            1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0,
            1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0,
        };
        LnvVec3 m_dp[8] = {
            {0,0,0}, {0,0,0}, {0,0,0}, {0,0,0},
            {-0.35f, 0.25f, -0.35f}, {0.35f, 0.25f, -0.35f}, {0.35f, 0.25f, 0.35f}, {-0.35f, 0.25f, 0.35f},
        };
        LnvR3dMorphTargetData mt;
        uint16_t idx[36] = {
            0,1,5, 0,5,4,  1,2,6, 1,6,5,  2,3,7, 2,7,6,  3,0,4, 3,4,7,
            4,5,6, 4,6,7,  0,3,2, 0,2,1,
        };
        LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
        memset(&mt, 0, sizeof(mt));
        mt.position_deltas = m_dp;
        mdesc.vertex_count = 8u;
        mdesc.positions = pos;
        mdesc.normals = norm;
        mdesc.uv0 = uv;
        mdesc.joints = jidx;
        mdesc.weights = jw;
        mdesc.morph_targets = &mt;
        mdesc.morph_target_count = 1u;
        mdesc.index_format = LNV_R3D_INDEX_UINT16;
        mdesc.indices = idx;
        mdesc.index_count = 36u;
        LNV_REQUIRE(lnv_r3d_mesh_create(g.r3d, &mdesc, &skin_bar) == LNV_OK);
    }

    {
        static const uint8_t k_chk[16] = {
            255u, 255u, 255u, 255u, 170u, 190u, 210u, 255u,
            170u, 190u, 210u, 255u, 255u, 255u, 255u, 255u,
        };
        LnvGpuTextureDesc td;
        LnvGpuTextureData tdata;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 2u; td.height = 2u; td.mip_levels = 1u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        tdata.data = k_chk; tdata.row_pitch = 8u;
        LNV_REQUIRE(lnv_gpu_texture_create(g.dev, &td, &tdata, &tex0) == LNV_OK);
    }

    lnv_r3d_custom_shader_custom_pbr_stripe(frags, &sd);
    LNV_REQUIRE(lnv_r3d_shader_create(g.r3d, &sd, &sh_pbr) == LNV_OK);
    lnv_r3d_custom_shader_custom_unlit_glow(frags, &sd);
    LNV_REQUIRE(lnv_r3d_shader_create(g.r3d, &sd, &sh_unlit) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.base_color_factor = r3d_g_color(0.72f, 0.74f, 0.78f, 1.0f);
    md.metallic_factor = 0.0f;
    md.roughness_factor = 0.85f;
    md.cast_shadows = false;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_ground) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_CUSTOM;
    md.double_sided = true;
    md.custom_shader = sh_pbr;
    md.custom_uniforms = u_pbr;
    md.custom_uniform_size = sizeof(u_pbr);
    md.custom_textures[0].texture = tex0;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_pbr_c) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_CUSTOM;
    md.custom_shader = sh_unlit;
    md.custom_uniforms = u_unlit;
    md.custom_uniform_size = sizeof(u_unlit);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_unlit_c) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 1.65f, 4.4f), lnv_vec3(0.0f, 0.45f, 0.0f),
                                    lnv_vec3(0.0f, 1.0f, 0.0f));
    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3_normalize(lnv_vec3(0.45f, -0.85f, -0.25f));
    sun.color = lnv_vec3(1.0f, 0.96f, 0.90f);
    sun.intensity = 3.2f;
    sun.cast_shadows = true;

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.06f, 0.07f, 0.10f, 1.0f);
    target.shadows.cascade_count = 3u;
    target.shadows.max_distance = 20.0f;

    m_ground = r3d_g_trs(lnv_vec3(0.0f, -0.65f, 0.0f), 0.0f, 0.0f, lnv_vec3(8.0f, 0.2f, 6.0f));
    m_bar = lnv_mat4_translate(lnv_vec3(-0.95f, -0.45f, 0.0f));
    m_sphere = r3d_g_trs(lnv_vec3(1.05f, 0.35f, 0.0f), 0.0f, 0.0f, lnv_vec3(1.35f, 1.35f, 1.35f));

    joints[0] = lnv_mat4_identity();
    joints[1] = lnv_mat4_from_quat(lnv_quat_from_axis_angle(lnv_vec3(0.0f, 0.0f, 1.0f), -0.35f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    lnv_r3d_frame_draw_mesh(frame, ground, 0u, mat_ground, &m_ground);
    lnv_r3d_frame_draw_mesh_skinned(frame, skin_bar, 0u, mat_pbr_c, &m_bar, joints, 2u, morph_w, 1u);
    lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mat_unlit_c, &m_sphere);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_unlit_c);
    lnv_r3d_material_destroy(g.r3d, mat_pbr_c);
    lnv_r3d_material_destroy(g.r3d, mat_ground);
    lnv_r3d_shader_destroy(g.r3d, sh_unlit);
    lnv_r3d_shader_destroy(g.r3d, sh_pbr);
    lnv_gpu_texture_destroy(g.dev, tex0);
    lnv_r3d_mesh_destroy(g.r3d, skin_bar);
    lnv_r3d_mesh_destroy(g.r3d, sphere);
    lnv_r3d_mesh_destroy(g.r3d, ground);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_adv_skin_morph_custom");
}

static void r3d_g_scene_adv_bloom_fxaa_particles(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh sphere, cube;
    LnvR3dMaterial mat_glow = {0}, mat_edge = {0};
    LnvR3dMaterialDesc md;
    LnvR3dParticleDesc pd;
    LnvR3dParticleSystem ps = {0};
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_sphere, m_cube, m_part;

    r3d_g_begin_ctx(&g, backend, 512u);
    sphere = r3d_g_make_sphere(g.r3d);
    cube = r3d_g_make_cube(g.r3d);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.base_color_factor = r3d_g_color(1.0f, 0.9f, 0.7f, 1.0f);
    md.emissive_factor = lnv_vec3(6.0f, 3.0f, 0.8f);
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_glow) == LNV_OK);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_PBR;
    md.base_color_factor = r3d_g_color(0.85f, 0.88f, 0.92f, 1.0f);
    md.metallic_factor = 0.0f;
    md.roughness_factor = 0.6f;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_edge) == LNV_OK);

    pd = lnv_r3d_particle_desc_init();
    pd.max_particles = 48u;
    pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
    pd.lifetime_min = 1.8f;
    pd.lifetime_max = 1.8f;
    pd.size_start = 0.55f;
    pd.size_end = 0.25f;
    pd.color_start = r3d_g_color(1.0f, 0.45f, 0.15f, 1.0f);
    pd.color_end = r3d_g_color(0.15f, 0.75f, 1.0f, 0.0f);
    pd.gravity = lnv_vec3(0.0f, 0.4f, 0.0f);
    pd.initial_velocity_min = lnv_vec3(-0.8f, 0.4f, -0.2f);
    pd.initial_velocity_max = lnv_vec3(0.8f, 1.6f, 0.2f);
    LNV_REQUIRE(lnv_r3d_particles_create(g.r3d, &pd, &ps) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_particles_burst(g.r3d, ps, 24u) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_particles_step(g.r3d, ps, 0.35f) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.4f, 4.2f), lnv_vec3(0.0f, 0.1f, 0.0f),
                                    lnv_vec3(0.0f, 1.0f, 0.0f));
    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3_normalize(lnv_vec3(-0.4f, -0.6f, -0.7f));
    sun.intensity = 2.6f;

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.02f, 0.03f, 0.06f, 1.0f);
    target.post.tone_map = LNV_R3D_TONEMAP_ACES;
    target.post.bloom_enabled = true;
    target.post.bloom_threshold = 1.0f;
    target.post.bloom_intensity = 0.85f;
    target.post.bloom_radius = 1.4f;
    target.post.anti_alias = LNV_R3D_AA_FXAA;

    m_sphere = r3d_g_trs(lnv_vec3(-0.95f, -0.15f, 0.0f), 0.0f, 0.0f, lnv_vec3(0.95f, 0.95f, 0.95f));
    m_cube = r3d_g_trs(lnv_vec3(1.05f, -0.10f, 0.0f), 0.45f, 0.25f, lnv_vec3(1.1f, 1.1f, 1.1f));
    m_part = lnv_mat4_translate(lnv_vec3(0.0f, -0.6f, 0.0f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    lnv_r3d_frame_draw_mesh(frame, sphere, 0u, mat_glow, &m_sphere);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_edge, &m_cube);
    lnv_r3d_frame_draw_particles(frame, ps, &m_part);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_particles_destroy(g.r3d, ps);
    lnv_r3d_material_destroy(g.r3d, mat_edge);
    lnv_r3d_material_destroy(g.r3d, mat_glow);
    lnv_r3d_mesh_destroy(g.r3d, cube);
    lnv_r3d_mesh_destroy(g.r3d, sphere);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_adv_bloom_fxaa_particles");
}

/* ---- Scene 9: Off-frustum caster behind the camera casts CSM shadow onto visible floor (31#2) -- */
static void r3d_g_scene_shadow_offfrustum(LnvGpuBackend backend)
{
    R3dGoldenCtx_ g;
    LnvR3dMesh cube;
    LnvR3dMaterial mat_floor = {0}, mat_caster = {0};
    LnvR3dMaterialDesc md;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_floor, m_caster;

    r3d_g_begin_ctx(&g, backend, 512u);
    cube = r3d_g_make_cube(g.r3d);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_PBR;
    md.base_color_factor = r3d_g_color(0.84f, 0.82f, 0.78f, 1.0f);
    md.metallic_factor = 0.0f;
    md.roughness_factor = 0.85f;
    md.cast_shadows = false;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_floor) == LNV_OK);

    md.base_color_factor = r3d_g_color(0.35f, 0.45f, 0.65f, 1.0f);
    md.cast_shadows = true;
    LNV_REQUIRE(lnv_r3d_material_create(g.r3d, &md, &mat_caster) == LNV_OK);

    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 2.0f, 1.0f), lnv_vec3(0.0f, 0.0f, -2.5f),
                                    lnv_vec3(0.0f, 1.0f, 0.0f));
    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3_normalize(lnv_vec3(0.15f, -0.38f, -0.91f));
    sun.color = lnv_vec3(1.0f, 0.97f, 0.92f);
    sun.intensity = 3.0f;
    sun.cast_shadows = true;

    target.color_texture = g.rt;
    target.clear_color = r3d_g_color(0.10f, 0.14f, 0.22f, 1.0f);
    target.post.tone_map = LNV_R3D_TONEMAP_ACES;
    target.shadows.cascade_count = 3u;
    target.shadows.max_distance = 30.0f;

    m_floor = r3d_g_trs(lnv_vec3(0.0f, -0.1f, -3.0f), 0.0f, 0.0f, lnv_vec3(12.0f, 0.2f, 12.0f));
    /* Caster positioned strictly behind camera (z=+3.0) so it is camera-culled yet casts into view. */
    m_caster = r3d_g_trs(lnv_vec3(-0.3f, 1.6f, 3.0f), 0.3f, 0.0f, lnv_vec3(1.8f, 2.6f, 1.2f));

    LNV_REQUIRE(lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(g.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_floor, &m_floor);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_caster, &m_caster);
    LNV_REQUIRE(lnv_r3d_end(g.r3d, frame, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(g.dev) == LNV_OK);

    lnv_r3d_material_destroy(g.r3d, mat_caster);
    lnv_r3d_material_destroy(g.r3d, mat_floor);
    lnv_r3d_mesh_destroy(g.r3d, cube);
    r3d_g_check_and_end_ctx(&g, backend, "r3d_shadow_offfrustum");
}

#define R3D_G_DEFINE_BACKEND_SUITE(tag, enum_val)                                                        \
    static void test_golden_r3d_unlit_depth_##tag(void)              { r3d_g_scene_unlit_depth(enum_val); }              \
    static void test_golden_r3d_pbr_matrix_##tag(void)               { r3d_g_scene_pbr_matrix(enum_val); }               \
    static void test_golden_r3d_multi_light_##tag(void)              { r3d_g_scene_multi_light(enum_val); }              \
    static void test_golden_r3d_csm_shadows_##tag(void)              { r3d_g_scene_csm_shadows(enum_val); }              \
    static void test_golden_r3d_alpha_sort_##tag(void)               { r3d_g_scene_alpha_sort(enum_val); }               \
    static void test_golden_r3d_msaa_skybox_##tag(void)              { r3d_g_scene_msaa_skybox(enum_val); }              \
    static void test_golden_r3d_adv_skin_morph_custom_##tag(void)    { r3d_g_scene_adv_skin_morph_custom(enum_val); }    \
    static void test_golden_r3d_adv_bloom_fxaa_particles_##tag(void) { r3d_g_scene_adv_bloom_fxaa_particles(enum_val); } \
    static void test_golden_r3d_shadow_offfrustum_##tag(void)        { r3d_g_scene_shadow_offfrustum(enum_val); }        \
    LNV_TEST_SUITE(golden_render3d_##tag) = {                                                                            \
        {"golden." #tag ".r3d_unlit_depth",              test_golden_r3d_unlit_depth_##tag},                             \
        {"golden." #tag ".r3d_pbr_matrix",               test_golden_r3d_pbr_matrix_##tag},                              \
        {"golden." #tag ".r3d_multi_light",              test_golden_r3d_multi_light_##tag},                             \
        {"golden." #tag ".r3d_csm_shadows",              test_golden_r3d_csm_shadows_##tag},                             \
        {"golden." #tag ".r3d_alpha_sort",               test_golden_r3d_alpha_sort_##tag},                              \
        {"golden." #tag ".r3d_msaa_skybox",              test_golden_r3d_msaa_skybox_##tag},                             \
        {"golden." #tag ".r3d_adv_skin_morph_custom",    test_golden_r3d_adv_skin_morph_custom_##tag},                   \
        {"golden." #tag ".r3d_adv_bloom_fxaa_particles", test_golden_r3d_adv_bloom_fxaa_particles_##tag},                \
        {"golden." #tag ".r3d_shadow_offfrustum",        test_golden_r3d_shadow_offfrustum_##tag},                       \
    };                                                                                                                   \
    LNV_TEST_SUITE_COUNT(golden_render3d_##tag)

#if defined(LNV_GOLDEN_D3D11)
R3D_G_DEFINE_BACKEND_SUITE(d3d11, LNV_GPU_BACKEND_D3D11);
#endif
#if defined(LNV_GOLDEN_D3D12)
R3D_G_DEFINE_BACKEND_SUITE(d3d12, LNV_GPU_BACKEND_D3D12);
#endif
#if defined(LNV_GOLDEN_VULKAN)
R3D_G_DEFINE_BACKEND_SUITE(vulkan, LNV_GPU_BACKEND_VULKAN);
#endif
#if defined(LNV_GOLDEN_METAL)
R3D_G_DEFINE_BACKEND_SUITE(metal, LNV_GPU_BACKEND_METAL);
#endif
#if defined(LNV_GOLDEN_GLES3)
static bool r3d_g_gles3_skip_(const char *scene_name)
{
    static int state = -1;
    if (r3d_g_env_on("LNV_TEST_GLES3_REQUIRED")) return false;
    if (state < 0) {
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvResult res;
        if (lnv_context_create(NULL, &ctx) != LNV_OK) return false;
        gd.backend = LNV_GPU_BACKEND_GLES3;
        gd.flags = r3d_g_device_flags(LNV_GPU_BACKEND_GLES3);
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
static void test_golden_r3d_unlit_depth_gles3(void)              { if (!r3d_g_gles3_skip_("r3d_unlit_depth")) r3d_g_scene_unlit_depth(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_pbr_matrix_gles3(void)               { if (!r3d_g_gles3_skip_("r3d_pbr_matrix")) r3d_g_scene_pbr_matrix(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_multi_light_gles3(void)              { if (!r3d_g_gles3_skip_("r3d_multi_light")) r3d_g_scene_multi_light(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_csm_shadows_gles3(void)              { if (!r3d_g_gles3_skip_("r3d_csm_shadows")) r3d_g_scene_csm_shadows(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_alpha_sort_gles3(void)               { if (!r3d_g_gles3_skip_("r3d_alpha_sort")) r3d_g_scene_alpha_sort(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_msaa_skybox_gles3(void)              { if (!r3d_g_gles3_skip_("r3d_msaa_skybox")) r3d_g_scene_msaa_skybox(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_adv_skin_morph_custom_gles3(void)    { if (!r3d_g_gles3_skip_("r3d_adv_skin_morph_custom")) r3d_g_scene_adv_skin_morph_custom(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_adv_bloom_fxaa_particles_gles3(void) { if (!r3d_g_gles3_skip_("r3d_adv_bloom_fxaa_particles")) r3d_g_scene_adv_bloom_fxaa_particles(LNV_GPU_BACKEND_GLES3); }
static void test_golden_r3d_shadow_offfrustum_gles3(void)        { if (!r3d_g_gles3_skip_("r3d_shadow_offfrustum")) r3d_g_scene_shadow_offfrustum(LNV_GPU_BACKEND_GLES3); }
LNV_TEST_SUITE(golden_render3d_gles3) = {
    {"golden.gles3.r3d_unlit_depth",              test_golden_r3d_unlit_depth_gles3},
    {"golden.gles3.r3d_pbr_matrix",               test_golden_r3d_pbr_matrix_gles3},
    {"golden.gles3.r3d_multi_light",              test_golden_r3d_multi_light_gles3},
    {"golden.gles3.r3d_csm_shadows",              test_golden_r3d_csm_shadows_gles3},
    {"golden.gles3.r3d_alpha_sort",               test_golden_r3d_alpha_sort_gles3},
    {"golden.gles3.r3d_msaa_skybox",              test_golden_r3d_msaa_skybox_gles3},
    {"golden.gles3.r3d_adv_skin_morph_custom",    test_golden_r3d_adv_skin_morph_custom_gles3},
    {"golden.gles3.r3d_adv_bloom_fxaa_particles", test_golden_r3d_adv_bloom_fxaa_particles_gles3},
    {"golden.gles3.r3d_shadow_offfrustum",        test_golden_r3d_shadow_offfrustum_gles3},
};
LNV_TEST_SUITE_COUNT(golden_render3d_gles3);
#endif
