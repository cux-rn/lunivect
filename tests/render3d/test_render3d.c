/*
 * Unit tests for Lunivect::Render3D Part 1 (T6-R3D-01, RFC-0024):
 * math/camera/reverse-Z/standard-Z, caps/stats/sticky errors/stale handles, unlit & depth occlusion,
 * glTF 2.0 PBR & multi-light (dir/point/spot), alpha mask/blend sorting, GPU instancing & frustum
 * culling, MSAA & tone mapping (None/Neutral/ACES/AgX), device-loss recovery, steady-state zero alloc.
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/core/thread.h"
#include "lunivect/gpu.h"
#include "lunivect/render3d.h"
#include "shaders/generated/custom_pbr_stripe.h"
#include "shaders/generated/custom_unlit_glow.h"
#include "../../src/render3d/r3d_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct R3dCountAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint64_t alloc_count;
    uint64_t free_count;
    uint64_t live_bytes;
} R3dCountAlloc_;

static void *r3d_ca_alloc_(void *user, size_t size, size_t align)
{
    R3dCountAlloc_ *c = (R3dCountAlloc_ *)user;
    void *p = lnv_alloc(c->inner, size, align);
    if (p != NULL) {
        c->alloc_count++;
        c->live_bytes += (uint64_t)size;
    }
    return p;
}

static void *r3d_ca_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    R3dCountAlloc_ *c = (R3dCountAlloc_ *)user;
    void *p = lnv_realloc(c->inner, ptr, old_size, new_size, align);
    if (p != NULL) {
        c->alloc_count++;
        c->live_bytes = c->live_bytes - (uint64_t)old_size + (uint64_t)new_size;
    }
    return p;
}

static void r3d_ca_free_(void *user, void *ptr, size_t size, size_t align)
{
    R3dCountAlloc_ *c = (R3dCountAlloc_ *)user;
    if (ptr == NULL) return;
    c->free_count++;
    c->live_bytes -= (uint64_t)size;
    lnv_free(c->inner, ptr, size, align);
}

static void r3d_ca_init_(R3dCountAlloc_ *c)
{
    memset(c, 0, sizeof(*c));
    c->inner = lnv_default_allocator();
    c->iface.size = (uint32_t)sizeof(LnvAllocator);
    c->iface.alloc = r3d_ca_alloc_;
    c->iface.realloc = r3d_ca_realloc_;
    c->iface.free = r3d_ca_free_;
    c->iface.user = c;
}

typedef struct R3dFx_ {
    R3dCountAlloc_ alloc;
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender3D *r3d;
} R3dFx_;

static LnvGpuBackend r3d_test_backends_(uint32_t *out_count)
{
    /* Returns primary backend; helper list below covers all compiled-in desktop backends. */
    *out_count = 0u;
    return LNV_GPU_BACKEND_AUTO;
}

static uint32_t r3d_list_backends_(LnvGpuBackend out[5])
{
    uint32_t n = 0u;
    (void)r3d_test_backends_;
    LNV_UNUSED(out);   /* without any backend */
#if defined(LNV_TEST_R3D_D3D11)
    out[n++] = LNV_GPU_BACKEND_D3D11;
#endif
#if defined(LNV_TEST_R3D_D3D12)
    out[n++] = LNV_GPU_BACKEND_D3D12;
#endif
#if defined(LNV_TEST_R3D_VULKAN)
    out[n++] = LNV_GPU_BACKEND_VULKAN;
#endif
#if defined(LNV_TEST_R3D_METAL)
    out[n++] = LNV_GPU_BACKEND_METAL;
#endif
#if defined(LNV_TEST_R3D_GLES3)
    out[n++] = LNV_GPU_BACKEND_GLES3;
#endif
    return n;
}

static bool r3d_fx_init_(R3dFx_ *f, LnvGpuBackend backend, const LnvR3dDesc *r3d_desc)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    memset(f, 0, sizeof(*f));
    r3d_ca_init_(&f->alloc);
    cd.allocator = &f->alloc.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;

    dd.backend = backend;
#if defined(__APPLE__) || defined(__ANDROID__)
    dd.flags = 0u; /* Metal and Android devices have no software rasterizer */
#else
    {
        const char *hw = getenv("LNV_GOLDEN_HARDWARE");
        bool use_hw = (hw != NULL && hw[0] != '\0' && strcmp(hw, "0") != 0);
        dd.flags = (use_hw && backend == LNV_GPU_BACKEND_GLES3) ? LNV_GPU_DEVICE_DEBUG
                                                               : (LNV_GPU_DEVICE_SOFTWARE | LNV_GPU_DEVICE_DEBUG);
    }
#endif
    {
        LnvResult cr = lnv_gpu_device_create(f->ctx, &dd, &f->dev);
        if (cr != LNV_OK) {
            const char *req_gles3 = getenv("LNV_TEST_GLES3_REQUIRED");
            bool gles3_req = (req_gles3 != NULL && req_gles3[0] != '\0' && strcmp(req_gles3, "0") != 0);
            if (backend == LNV_GPU_BACKEND_VULKAN && cr == LNV_ERR_UNSUPPORTED) {
                printf("  SKIP render3d: Vulkan unavailable (%s)\n", lnv_context_last_error(f->ctx));
            } else if (backend == LNV_GPU_BACKEND_GLES3 && cr == LNV_ERR_UNSUPPORTED && !gles3_req) {
                printf("  SKIP render3d: GLES3 unavailable (%s)\n", lnv_context_last_error(f->ctx));
            } else {
                lnv_test_failf(__FILE__, __LINE__, "render3d: device create failed on %s (%s): %s",
                               lnv_gpu_backend_name(backend), lnv_result_name(cr),
                               lnv_context_last_error(f->ctx));
            }
            lnv_context_destroy(f->ctx);
            f->ctx = NULL;
            return false;
        }
    }
    if (lnv_r3d_create(f->dev, r3d_desc, &f->r3d) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "render3d: lnv_r3d_create failed on %s: %s",
                       lnv_gpu_backend_name(backend), lnv_context_last_error(f->ctx));
        lnv_gpu_device_destroy(f->dev);
        lnv_context_destroy(f->ctx);
        f->dev = NULL;
        f->ctx = NULL;
        return false;
    }
    return true;
}

static bool r3d_fx_init_primary_(R3dFx_ *f, const LnvGpuBackend *backends, uint32_t nb, const LnvR3dDesc *r3d_desc)
{
    uint32_t i;
    if (nb == 0u) return r3d_fx_init_(f, LNV_GPU_BACKEND_AUTO, r3d_desc);
    for (i = 0u; i < nb; ++i) {
        if (r3d_fx_init_(f, backends[i], r3d_desc)) return true;
    }
    return false;
}

static void r3d_fx_destroy_(R3dFx_ *f)
{
    lnv_r3d_destroy(f->r3d);
    f->r3d = NULL;
    lnv_gpu_device_destroy(f->dev);
    f->dev = NULL;
    lnv_context_destroy(f->ctx);
    f->ctx = NULL;
    LNV_CHECK(f->alloc.alloc_count > 0u);
    LNV_CHECK_EQ_U64(f->alloc.live_bytes, 0u);
}

static LnvGpuTexture r3d_make_rt_(LnvGpuDevice *dev, uint32_t w, uint32_t h, LnvGpuFormat fmt)
{
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0};
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = fmt;
    td.width = w;
    td.height = h;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_SAMPLED;
    td.debug_name = "test-r3d-rt";
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &tex));
    return tex;
}

static void r3d_readback_rgba8_(LnvGpuDevice *dev, LnvGpuTexture rt, uint32_t w, uint32_t h, uint8_t *out_rgba)
{
    uint32_t pitch = ((w * 4u) + 255u) & ~255u;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint8_t *tmp = (uint8_t *)malloc((size_t)pitch * (size_t)h);
    uint32_t y;

    LNV_REQUIRE(tmp != NULL);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * (uint64_t)h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = w;
    reg.height = h;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, tmp, (uint64_t)pitch * (uint64_t)h));

    for (y = 0u; y < h; ++y) {
        memcpy(out_rgba + (size_t)y * (size_t)w * 4u, tmp + (size_t)y * (size_t)pitch, (size_t)w * 4u);
    }
    lnv_gpu_buffer_destroy(dev, rb);
    free(tmp);
}

static LnvR3dMesh r3d_make_quad_mesh_(LnvRender3D *r3d, float half_size, LnvR3dMeshFlags flags)
{
    LnvVec3 pos[4] = {
        {-half_size, -half_size, 0.0f},
        { half_size, -half_size, 0.0f},
        { half_size,  half_size, 0.0f},
        {-half_size,  half_size, 0.0f},
    };
    LnvVec3 norm[4] = {
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f},
        {0.0f, 0.0f, 1.0f},
    };
    LnvVec4 tang[4] = {
        {1.0f, 0.0f, 0.0f, 1.0f},
        {1.0f, 0.0f, 0.0f, 1.0f},
        {1.0f, 0.0f, 0.0f, 1.0f},
        {1.0f, 0.0f, 0.0f, 1.0f},
    };
    LnvVec2 uv0[4] = {
        {0.0f, 1.0f},
        {1.0f, 1.0f},
        {1.0f, 0.0f},
        {0.0f, 0.0f},
    };
    uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};

    md.vertex_count = 4u;
    md.positions = pos;
    md.normals = norm;
    md.tangents = tang;
    md.uv0 = uv0;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = 6u;
    md.flags = flags;
    md.debug_name = "test-quad";
    LNV_CHECK_OK(lnv_r3d_mesh_create(r3d, &md, &mesh));
    return mesh;
}

static LnvR3dCamera r3d_front_camera_(float z_dist)
{
    LnvR3dCamera cam = lnv_r3d_camera_init();
    cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, z_dist), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    cam.fov_y_rad = 1.04719755f;
    cam.z_near = 0.1f;
    cam.z_far = 100.0f;
    return cam;
}

/* ==== 1. Math & Camera tests ================================================================== */

static void test_r3d_math_and_camera(void)
{
    LnvMat4 v = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 5.0f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
    LnvVec4 origin_cam = lnv_mat4_transform(v, lnv_vec4(0.0f, 0.0f, 0.0f, 1.0f));
    LnvVec4 right_cam = lnv_mat4_transform(v, lnv_vec4(1.0f, 0.0f, 0.0f, 1.0f));
    LnvVec4 up_cam = lnv_mat4_transform(v, lnv_vec4(0.0f, 1.0f, 0.0f, 1.0f));
    LNV_CHECK(fabsf(origin_cam.x) < 1e-5f && fabsf(origin_cam.y) < 1e-5f && fabsf(origin_cam.z + 5.0f) < 1e-5f);
    LNV_CHECK(fabsf(right_cam.x - 1.0f) < 1e-5f && fabsf(up_cam.y - 1.0f) < 1e-5f);

    /* Degenerate inputs fall back to identity. */
    {
        LnvMat4 d1 = lnv_r3d_mat4_look_at(lnv_vec3(1.0f, 2.0f, 3.0f), lnv_vec3(1.0f, 2.0f, 3.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
        LnvMat4 d2 = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
        LNV_CHECK(fabsf(d1.m[0] - 1.0f) < 1e-5f && fabsf(d1.m[15] - 1.0f) < 1e-5f);
        LNV_CHECK(fabsf(d2.m[0] - 1.0f) < 1e-5f && fabsf(d2.m[15] - 1.0f) < 1e-5f);
    }
}

/* ==== 2. Caps (any-thread), stats, contracts, sticky errors, stale textures =================== */

typedef struct R3dThreadCapsArg_ {
    const LnvRender3D *r3d;
    LnvResult caps_res;
    LnvResult stats_res;
    bool rev_z;
} R3dThreadCapsArg_;

static void r3d_caps_thread_fn_(void *arg)
{
    R3dThreadCapsArg_ *a = (R3dThreadCapsArg_ *)arg;
    LnvR3dCaps c = lnv_r3d_caps_init();
    LnvR3dStats s = lnv_r3d_stats_init();
    a->caps_res = lnv_r3d_caps(a->r3d, &c);
    a->rev_z = c.reverse_z_active;
    a->stats_res = lnv_r3d_stats(a->r3d, &s);
}

static void test_r3d_caps_and_contracts(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dCaps caps = lnv_r3d_caps_init();
    LnvR3dStats stats = lnv_r3d_stats_init();
    LnvR3dParticleSystem ps = {0};
    LnvR3dShader sh = {0};
    LnvR3dMesh mesh;
    LnvR3dMaterial mat = {0};
    LnvGpuTexture rt, user_tex;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(3.0f);
    LnvR3dFrame *frame = NULL;
    LnvMat4 id = lnv_mat4_identity();

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));

    /* Class-2 prefix-written caps & stats + any-thread check on caps vs owner-thread on stats. */
    LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
    LNV_CHECK_EQ_U64(caps.size, (uint64_t)sizeof(LnvR3dCaps));
    LNV_CHECK(caps.depth_format != LNV_GPU_FORMAT_UNDEFINED);
    {
        LnvGpuCaps gc = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &gc));
        LNV_CHECK(caps.reverse_z_active == ((gc.features & LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE) != 0u));
    }
    LNV_CHECK(caps.max_lights_per_frame == LNV_R3D_MAX_FORWARD_LIGHTS);

    {
        /* Truncated output struct must write only min(size, sizeof) bytes without overflow. */
        struct {
            uint32_t size;
            LnvGpuFormat hdr_format;
            uint32_t sentinel;
        } small_caps;
        small_caps.size = (uint32_t)(sizeof(uint32_t) + sizeof(LnvGpuFormat));
        small_caps.hdr_format = LNV_GPU_FORMAT_UNDEFINED;
        small_caps.sentinel = 0xDEADBEEFu;
        LNV_CHECK_OK(lnv_r3d_caps(f.r3d, (LnvR3dCaps *)&small_caps));
        LNV_CHECK(small_caps.hdr_format == caps.hdr_format);
        LNV_CHECK(small_caps.sentinel == 0xDEADBEEFu);
    }

    {
        R3dThreadCapsArg_ arg;
        LnvThread *th = NULL;
        memset(&arg, 0, sizeof(arg));
        arg.r3d = f.r3d;
        LNV_REQUIRE(lnv_thread_create(lnv_context_allocator(f.ctx), r3d_caps_thread_fn_, &arg, "r3d-caps", &th) == LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_OK(arg.caps_res);
        LNV_CHECK(arg.rev_z == caps.reverse_z_active);
        LNV_CHECK(arg.stats_res == LNV_ERR_WRONG_THREAD);
    }

    LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));

    /* Particle caps + unimplemented Phase 6f custom shader honest stub. */
    LNV_CHECK(caps.max_particles_cpu == LNV_R3D_MAX_PARTICLES_CPU);
    if (caps.gpu_particles_compute) {
        LNV_CHECK(caps.max_particles_gpu == LNV_R3D_MAX_PARTICLES);
    } else {
        LNV_CHECK(caps.max_particles_gpu == 0u);
    }
    LNV_CHECK(lnv_r3d_particles_create(f.r3d, NULL, &ps) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(ps.id == 0u);
    LNV_CHECK(lnv_r3d_shader_create(f.r3d, NULL, &sh) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(sh.id == 0u);

    /* Invalid mesh index out of bounds rejected cleanly. */
    {
        LnvVec3 p[3] = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        uint16_t bad_idx[3] = {0u, 1u, 99u};
        LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
        LnvR3dMesh bad_m = {0};
        md.vertex_count = 3u;
        md.positions = p;
        md.index_format = LNV_R3D_INDEX_UINT16;
        md.indices = bad_idx;
        md.index_count = 3u;
        LNV_CHECK(lnv_r3d_mesh_create(f.r3d, &md, &bad_m) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(bad_m.id == 0u);
    }

    /* Borrowed GPU texture destruction must trigger LNV_ERR_STALE_HANDLE at draw time (no UAF). */
    mesh = r3d_make_quad_mesh_(f.r3d, 1.0f, 0u);
    user_tex = r3d_make_rt_(f.dev, 4u, 4u, LNV_GPU_FORMAT_RGBA8_UNORM);
    {
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        md.base_color_tex.texture = user_tex;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat) == LNV_OK);
    }
    lnv_gpu_texture_destroy(f.dev, user_tex);

    rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;

    /* Outside GPU frame -> LNV_ERR_PRECONDITION. */
    LNV_CHECK(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_ERR_PRECONDITION);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, mesh, 0u, mat, &id);
    LNV_CHECK(lnv_r3d_frame_error(frame) == LNV_ERR_STALE_HANDLE);
    LNV_CHECK(lnv_r3d_end(f.r3d, frame, NULL) == LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* Destroyed mesh handle -> LNV_ERR_STALE_HANDLE on bounds & draw. */
    {
        LnvR3dBounds b;
        LNV_CHECK_OK(lnv_r3d_mesh_bounds(f.r3d, mesh, &b));
        LNV_CHECK(fabsf(b.min.x + 1.0f) < 1e-5f && fabsf(b.max.y - 1.0f) < 1e-5f);
        lnv_r3d_mesh_destroy(f.r3d, mesh);
        LNV_CHECK(lnv_r3d_mesh_bounds(f.r3d, mesh, &b) == LNV_ERR_STALE_HANDLE);
    }

    lnv_r3d_material_destroy(f.r3d, mat);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* ==== 3. Unlit + Reverse-Z & Standard-Z depth occlusion + Ortho + Sub-rect LOAD =============== */

static void test_r3d_depth_modes_and_viewport(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t bi, mode;
    uint32_t ran = 0u;

    for (bi = 0u; bi < nb; ++bi) {
        for (mode = 0u; mode < 2u; ++mode) {
            R3dFx_ f;
            LnvR3dDesc rd = lnv_r3d_desc_init();
            LnvR3dCaps caps = lnv_r3d_caps_init();
            LnvR3dMesh quad;
            LnvR3dMaterial mat_red = {0}, mat_green = {0};
            LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
            LnvGpuTexture rt;
            LnvR3dTarget target = lnv_r3d_target_init();
            LnvR3dCamera cam = r3d_front_camera_(4.0f);
            LnvR3dFrame *frame = NULL;
            LnvMat4 m_near = lnv_mat4_translate(lnv_vec3(0.0f, 0.0f, 1.0f));
            LnvMat4 m_far = lnv_mat4_translate(lnv_vec3(0.0f, 0.0f, -1.0f));
            uint8_t px[32u * 32u * 4u];
            const uint8_t *center;

            if (mode == 1u) rd.flags = LNV_R3D_FLAG_FORCE_STANDARD_Z;
            if (!r3d_fx_init_(&f, backends[bi], &rd)) continue;
            ran++;

            LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
            {
                LnvGpuCaps gc = lnv_gpu_caps_init();
                bool has_zero_to_one;
                LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &gc));
                has_zero_to_one = (gc.features & LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE) != 0u;
                LNV_CHECK(caps.reverse_z_active == (mode == 0u && has_zero_to_one));
            }

            quad = r3d_make_quad_mesh_(f.r3d, 2.0f, 0u);
            md.kind = LNV_R3D_MATERIAL_UNLIT;
            md.base_color_factor.r = 1.0f; md.base_color_factor.g = 0.0f; md.base_color_factor.b = 0.0f;
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_red) == LNV_OK);
            md.base_color_factor.r = 0.0f; md.base_color_factor.g = 1.0f; md.base_color_factor.b = 0.0f;
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_green) == LNV_OK);

            rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
            target.color_texture = rt;
            target.post.tone_map = LNV_R3D_TONEMAP_NONE;
            cam.z_far = 0.0f; /* Test infinite reverse-Z (mode 0) and standard-Z clamp (mode 1) */

            /* Draw NEAR green first, then FAR red: near green MUST win depth test in both Z modes! */
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_green, &m_near);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_red, &m_far);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

            r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
            center = px + (16u * 32u + 16u) * 4u;
            LNV_CHECK(center[0] < 10u && center[1] > 240u && center[2] < 10u);

            /* Sub-rect viewport with LOAD preserves outside green while drawing red inside [0..16, 0..16]. */
            target.load = LNV_GPU_LOAD_LOAD;
            target.viewport_px = lnv_rect(0.0f, 0.0f, 16.0f, 16.0f);
            cam.projection = LNV_R3D_PROJ_ORTHOGRAPHIC;
            cam.ortho_width = 4.0f;
            cam.ortho_height = 4.0f;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_red, &m_near);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

            r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
            /* Inside [0..16, 0..16] is red; outside at (24,24) remains green. */
            LNV_CHECK(px[(8u * 32u + 8u) * 4u + 0u] > 240u && px[(8u * 32u + 8u) * 4u + 1u] < 10u);
            LNV_CHECK(px[(24u * 32u + 24u) * 4u + 0u] < 10u && px[(24u * 32u + 24u) * 4u + 1u] > 240u);

            lnv_r3d_material_destroy(f.r3d, mat_green);
            lnv_r3d_material_destroy(f.r3d, mat_red);
            lnv_r3d_mesh_destroy(f.r3d, quad);
            lnv_gpu_texture_destroy(f.dev, rt);
            r3d_fx_destroy_(&f);
        }
    }
    LNV_CHECK(ran > 0u);
}

/* ==== 4. PBR Metallic-Roughness + Directional / Point / Spot Lights + UV Transform ============ */

static void test_r3d_pbr_and_lights(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t bi;
    uint32_t ran = 0u;

    for (bi = 0u; bi < nb; ++bi) {
        R3dFx_ f;
        LnvR3dMesh quad;
        LnvR3dMaterial mat_dielectric = {0}, mat_metal = {0}, mat_tex = {0};
        LnvR3dMaterialDesc md;
        LnvGpuTexture rt, chk_tex = {0};
        LnvR3dTarget target = lnv_r3d_target_init();
        LnvR3dCamera cam = r3d_front_camera_(3.0f);
        LnvR3dFrame *frame = NULL;
        LnvR3dLight light;
        LnvMat4 m_left = lnv_mat4_translate(lnv_vec3(-1.2f, 0.0f, 0.0f));
        LnvMat4 m_right = lnv_mat4_translate(lnv_vec3(1.2f, 0.0f, 0.0f));
        uint8_t px[64u * 32u * 4u];
        const uint8_t *p_left;
        const uint8_t *p_right;

        if (!r3d_fx_init_(&f, backends[bi], NULL)) continue;
        ran++;

        quad = r3d_make_quad_mesh_(f.r3d, 1.0f, 0u);

        /* Dielectric white vs metallic gold under front directional + point light. */
        md = lnv_r3d_material_desc_init();
        md.base_color_factor.r = 0.8f; md.base_color_factor.g = 0.8f; md.base_color_factor.b = 0.8f;
        md.metallic_factor = 0.0f;
        md.roughness_factor = 0.6f;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_dielectric) == LNV_OK);

        md.base_color_factor.r = 1.0f; md.base_color_factor.g = 0.75f; md.base_color_factor.b = 0.2f;
        md.metallic_factor = 1.0f;
        md.roughness_factor = 0.45f;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_metal) == LNV_OK);

        rt = r3d_make_rt_(f.dev, 64u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
        target.color_texture = rt;

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);

        light = lnv_r3d_light_init();
        light.kind = LNV_R3D_LIGHT_DIRECTIONAL;
        light.direction = lnv_vec3(0.0f, 0.0f, -1.0f); /* shines toward -Z onto +Z-facing quads */
        light.intensity = 2.5f;
        lnv_r3d_frame_add_light(frame, &light);

        light = lnv_r3d_light_init();
        light.kind = LNV_R3D_LIGHT_POINT;
        light.position = lnv_vec3(2.2f, 0.0f, 2.0f);
        light.color = lnv_vec3(1.0f, 0.9f, 0.7f);
        light.intensity = 10.0f;
        light.range = 10.0f;
        lnv_r3d_frame_add_light(frame, &light);

        light = lnv_r3d_light_init();
        light.kind = LNV_R3D_LIGHT_SPOT;
        light.position = lnv_vec3(-1.2f, 0.0f, 2.0f);
        light.direction = lnv_vec3(0.0f, 0.0f, -1.0f);
        light.color = lnv_vec3(0.4f, 0.6f, 1.0f);
        light.intensity = 5.0f;
        light.range = 10.0f;
        light.inner_cone_rad = 0.2f;
        light.outer_cone_rad = 0.6f;
        lnv_r3d_frame_add_light(frame, &light);

        lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_dielectric, &m_left);
        lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_metal, &m_right);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        r3d_readback_rgba8_(f.dev, rt, 64u, 32u, px);
        p_left = px + (16u * 64u + 16u) * 4u;
        p_right = px + (16u * 64u + 48u) * 4u;
        /* Left dielectric quad receives blue-tinted spotlight + white dir light -> well-lit, B >= R. */
        LNV_CHECK(p_left[0] > 100u && p_left[2] > p_left[0]);
        /* Right gold metal quad reflects warm specular -> R > G > B. */
        LNV_CHECK(p_right[0] > 120u && p_right[0] > p_right[1] && p_right[1] > p_right[2]);

        /* Verify KHR_texture_transform offset selects the red half of a 2x1 texture. */
        {
            static const uint8_t k_2x1[8] = {0u, 0u, 255u, 255u, 255u, 0u, 0u, 255u}; /* left blue, right red */
            LnvGpuTextureDesc td;
            LnvGpuTextureData tdata;
            LnvMat4 m_center = lnv_mat4_identity();
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
            td.width = 2u;
            td.height = 1u;
            td.mip_levels = 1u;
            td.sample_count = 1u;
            td.usage = LNV_GPU_TEXTURE_SAMPLED;
            tdata.data = k_2x1;
            tdata.row_pitch = 8u;
            LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &tdata, &chk_tex) == LNV_OK);

            md = lnv_r3d_material_desc_init();
            md.kind = LNV_R3D_MATERIAL_UNLIT;
            md.base_color_tex.texture = chk_tex;
            md.base_color_tex.transform.offset = lnv_vec2(0.70f, 0.0f);
            md.base_color_tex.transform.scale = lnv_vec2(0.1f, 0.1f);
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_tex) == LNV_OK);

            target.post.tone_map = LNV_R3D_TONEMAP_NONE;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_tex, &m_center);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

            r3d_readback_rgba8_(f.dev, rt, 64u, 32u, px);
            LNV_CHECK(px[(16u * 64u + 32u) * 4u + 0u] > 230u && px[(16u * 64u + 32u) * 4u + 2u] < 20u);
        }

        lnv_r3d_material_destroy(f.r3d, mat_tex);
        lnv_r3d_material_destroy(f.r3d, mat_metal);
        lnv_r3d_material_destroy(f.r3d, mat_dielectric);
        lnv_r3d_mesh_destroy(f.r3d, quad);
        lnv_gpu_texture_destroy(f.dev, chk_tex);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* ==== 5. Alpha Mask & Back-to-Front Transparent Sorting ======================================= */

static void test_r3d_alpha_and_sorting(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dMesh quad;
    LnvR3dMaterial mat_mask = {0}, mat_front_red = {0}, mat_back_green = {0};
    LnvR3dMaterialDesc md;
    LnvGpuTexture rt;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(4.0f);
    LnvR3dFrame *frame = NULL;
    LnvMat4 m_front = lnv_mat4_translate(lnv_vec3(0.0f, 0.0f, 1.0f));
    LnvMat4 m_back = lnv_mat4_translate(lnv_vec3(0.0f, 0.0f, -1.0f));
    uint8_t px[32u * 32u * 4u];
    const uint8_t *c;

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    quad = r3d_make_quad_mesh_(f.r3d, 2.0f, 0u);

    /* Alpha mask with alpha 0.2 < cutoff 0.5 must discard and show clear blue background. */
    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.alpha_mode = LNV_R3D_ALPHA_MASK;
    md.alpha_cutoff = 0.5f;
    md.base_color_factor.r = 1.0f; md.base_color_factor.g = 0.0f; md.base_color_factor.b = 0.0f; md.base_color_factor.a = 0.2f;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_mask) == LNV_OK);

    /* Transparent front (50% red) and back (50% green): submit FRONT first; sorter draws back first! */
    md.alpha_mode = LNV_R3D_ALPHA_BLEND;
    md.base_color_factor.r = 1.0f; md.base_color_factor.g = 0.0f; md.base_color_factor.b = 0.0f; md.base_color_factor.a = 0.5f;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_front_red) == LNV_OK);

    md.base_color_factor.r = 0.0f; md.base_color_factor.g = 1.0f; md.base_color_factor.b = 0.0f; md.base_color_factor.a = 0.5f;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_back_green) == LNV_OK);

    rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;
    target.clear_color.r = 0.0f; target.clear_color.g = 0.0f; target.clear_color.b = 1.0f; target.clear_color.a = 1.0f;
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_mask, &m_front);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
    c = px + (16u * 32u + 16u) * 4u;
    LNV_CHECK(c[0] < 10u && c[2] > 240u);

    /* Blend over black clear: back green (0, 0.5, 0) then front red (0.5, 0.25, 0) -> R > G! */
    target.clear_color.b = 0.0f;
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_front_red, &m_front);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_back_green, &m_back);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
    c = px + (16u * 32u + 16u) * 4u;
    /* Linear (0.5, 0.25, 0) encoded to sRGB is approximately (188, 137, 0): R clearly > G > 100. */
    LNV_CHECK(c[0] > c[1] + 25u && c[1] > 100u && c[2] < 10u);

    lnv_r3d_material_destroy(f.r3d, mat_back_green);
    lnv_r3d_material_destroy(f.r3d, mat_front_red);
    lnv_r3d_material_destroy(f.r3d, mat_mask);
    lnv_r3d_mesh_destroy(f.r3d, quad);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* ==== 6. GPU Instancing (explicit + auto-batching) & Frustum Culling ========================== */

static void test_r3d_instancing_and_culling(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dMesh quad;
    LnvR3dMaterial mat = {0};
    LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
    LnvGpuTexture rt;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(5.0f);
    LnvR3dFrame *frame = NULL;
    LnvR3dStats stats = lnv_r3d_stats_init();
    LnvR3dInstance insts[4];
    LnvMat4 off_frustum_behind = lnv_mat4_translate(lnv_vec3(0.0f, 0.0f, 20.0f));
    LnvMat4 off_frustum_side = lnv_mat4_translate(lnv_vec3(100.0f, 0.0f, 0.0f));
    uint8_t px[64u * 64u * 4u];

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    quad = r3d_make_quad_mesh_(f.r3d, 0.6f, 0u);
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat) == LNV_OK);
    rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    /* 4 tinted instances in 4 quadrants + 2 off-frustum draws that must be culled. */
    memset(insts, 0, sizeof(insts));
    insts[0].world = lnv_mat4_translate(lnv_vec3(-1.2f,  1.2f, 0.0f)); insts[0].tint.r = 1.0f; insts[0].tint.a = 1.0f;
    insts[1].world = lnv_mat4_translate(lnv_vec3( 1.2f,  1.2f, 0.0f)); insts[1].tint.g = 1.0f; insts[1].tint.a = 1.0f;
    insts[2].world = lnv_mat4_translate(lnv_vec3(-1.2f, -1.2f, 0.0f)); insts[2].tint.b = 1.0f; insts[2].tint.a = 1.0f;
    insts[3].world = lnv_mat4_translate(lnv_vec3( 1.2f, -1.2f, 0.0f)); insts[3].tint.r = 1.0f; insts[3].tint.g = 1.0f; insts[3].tint.a = 1.0f;

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh_instanced(frame, quad, 0u, mat, insts, 4u);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &off_frustum_behind);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &off_frustum_side);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));
    LNV_CHECK_EQ_U64(stats.draw_calls, 1u);
    LNV_CHECK_EQ_U64(stats.instanced_batches, 1u);
    LNV_CHECK_EQ_U64(stats.total_instances, 4u);
    LNV_CHECK_EQ_U64(stats.culled_items, 2u);
    LNV_CHECK_EQ_U64(stats.triangles, 8u);

    r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
    LNV_CHECK(px[(16u * 64u + 16u) * 4u + 0u] > 230u && px[(16u * 64u + 16u) * 4u + 1u] < 15u); /* TL red */
    LNV_CHECK(px[(16u * 64u + 48u) * 4u + 1u] > 230u && px[(16u * 64u + 48u) * 4u + 0u] < 15u); /* TR green */
    LNV_CHECK(px[(48u * 64u + 16u) * 4u + 2u] > 230u && px[(48u * 64u + 16u) * 4u + 0u] < 15u); /* BL blue */
    LNV_CHECK(px[(48u * 64u + 48u) * 4u + 0u] > 230u && px[(48u * 64u + 48u) * 4u + 1u] > 230u); /* BR yellow */

    /* Auto-batching: 4 separate draw_mesh calls with same (mesh, mat) collapse into 1 instanced draw! */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &insts[0].world);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &insts[1].world);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &insts[2].world);
    lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &insts[3].world);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));
    LNV_CHECK_EQ_U64(stats.draw_calls, 1u);
    LNV_CHECK_EQ_U64(stats.instanced_batches, 1u);
    LNV_CHECK_EQ_U64(stats.total_instances, 4u);

    lnv_r3d_material_destroy(f.r3d, mat);
    lnv_r3d_mesh_destroy(f.r3d, quad);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* ==== 7. MSAA Resolve & Tone Mappers (None / Neutral / ACES / AgX) ============================ */

static void test_r3d_msaa_and_tonemapping(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dCaps caps = lnv_r3d_caps_init();
    LnvR3dMesh tri = {0};
    LnvR3dMaterial mat_hdr = {0};
    LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
    LnvGpuTexture rt;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(3.0f);
    LnvR3dFrame *frame = NULL;
    LnvMat4 id = lnv_mat4_identity();
    uint8_t px[32u * 32u * 4u];
    uint8_t tm_r[4];
    uint32_t tm;

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));

    /* Diagonal triangle to test 4x MSAA edge antialiasing + HDR > 1.0 emissive tone mapping. */
    {
        LnvVec3 pos[3] = {{-2.0f, -2.0f, 0.0f}, {2.0f, -2.0f, 0.0f}, {2.0f, 2.0f, 0.0f}};
        LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
        mdesc.vertex_count = 3u;
        mdesc.positions = pos;
        LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &mdesc, &tri) == LNV_OK);
    }

    md.kind = LNV_R3D_MATERIAL_PBR;
    md.base_color_factor.r = 0.0f; md.base_color_factor.g = 0.0f; md.base_color_factor.b = 0.0f;
    md.emissive_factor = lnv_vec3(2.5f, 0.8f, 0.2f);
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_hdr) == LNV_OK);

    rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;
    target.msaa_samples = caps.max_msaa_samples >= 4u ? 4u : 1u;

    for (tm = 0u; tm < 4u; ++tm) {
        target.post.tone_map = tm;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_draw_mesh(frame, tri, 0u, mat_hdr, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
        /* Bottom-right corner (26, 26) is inside the triangle. */
        tm_r[tm] = px[(26u * 32u + 26u) * 4u + 0u];
        LNV_CHECK(tm_r[tm] > 180u);
    }
    /* NONE clamps 2.5 -> 255; Neutral/ACES/AgX compress highlights below hard-clipped 255 (when HDR active). */
    LNV_CHECK(tm_r[LNV_R3D_TONEMAP_NONE] == 255u);
    if (caps.hdr_active) {
        LNV_CHECK(tm_r[LNV_R3D_TONEMAP_NEUTRAL] < 255u);
        LNV_CHECK(tm_r[LNV_R3D_TONEMAP_ACES] < 255u);
        LNV_CHECK(tm_r[LNV_R3D_TONEMAP_AGX] < 255u);
    }
    /* If 4x MSAA is active, diagonal pixels should show intermediate coverage values (0 < R < tm_r[3]). */
    if (caps.max_msaa_samples >= 4u) {
        uint32_t partial = 0u, y, x;
        for (y = 1u; y < 31u; ++y) {
            for (x = 1u; x < 31u; ++x) {
                uint8_t rv = px[(y * 32u + x) * 4u + 0u];
                if (rv > 15u && rv + 15u < tm_r[3]) partial++;
            }
        }
        LNV_CHECK(partial > 0u);
    }

    lnv_r3d_material_destroy(f.r3d, mat_hdr);
    lnv_r3d_mesh_destroy(f.r3d, tri);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* 2, 4 and 8 samples: a device need not have every number below its largest one. What it does not have is not an error of the frame. */
static void test_r3d_msaa_counts(void)
{
    LnvGpuBackend backends[5];
    const uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, n, y, x;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvVec3 pos[3] = {{-2.0f, -2.0f, 0.0f}, {2.0f, -2.0f, 0.0f}, {2.0f, 2.0f, 0.0f}};
        LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        LnvR3dMesh tri = {0};
        LnvR3dMaterial mat = {0};
        LnvR3dTarget target = lnv_r3d_target_init();
        LnvR3dCamera cam = r3d_front_camera_(3.0f);
        LnvMat4 id = lnv_mat4_identity();
        LnvGpuTexture rt;
        uint8_t px[32u * 32u * 4u];
        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
        mdesc.vertex_count = 3u;
        mdesc.positions = pos;
        md.kind = LNV_R3D_MATERIAL_UNLIT;
        LNV_CHECK_OK(lnv_r3d_mesh_create(f.r3d, &mdesc, &tri));
        LNV_CHECK_OK(lnv_r3d_material_create(f.r3d, &md, &mat));
        rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
        target.color_texture = rt;
        for (n = 2u; n <= 8u; n *= 2u) {
            LnvR3dFrame *frame = NULL;
            uint32_t partial = 0u, got;
            target.msaa_samples = n;
            LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
            LNV_CHECK_OK(lnv_r3d_begin(f.r3d, &target, &cam, &frame));
            if (frame == NULL) break;
            lnv_r3d_frame_draw_mesh(frame, tri, 0u, mat, &id);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            got = f.r3d->frame.msaa_samples;
            printf("  %s: %u samples asked for, %u drawn\n", lnv_gpu_backend_name(backends[b]), (unsigned)n, (unsigned)got);
            LNV_CHECK_EQ_U64(got, lnv_r3d_pick_msaa_(f.r3d, n));
            LNV_CHECK(got == n || (f.r3d->msaa_missing & n) != 0u || n > caps.max_msaa_samples);
            LNV_CHECK(got > 1u || caps.max_msaa_samples == 1u);
            r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
            LNV_CHECK(px[(26u * 32u + 26u) * 4u] > 180u);
            for (y = 0u; y < 32u; ++y) {
                for (x = 0u; x < 32u; ++x) partial += px[(y * 32u + x) * 4u] > 0u && px[(y * 32u + x) * 4u] + 2u < px[(26u * 32u + 26u) * 4u];
            }
            LNV_CHECK((partial >= 8u) == (got > 1u));
        }
        /* A device that has only some of them. */
        f.r3d->caps.max_msaa_samples = 8u;
        f.r3d->msaa_missing = 2u;
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 2u), 4u);
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 1u), 1u);
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 8u), 8u);
        f.r3d->msaa_missing = 2u | 4u;
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 2u), 8u);
        f.r3d->msaa_missing = 8u;
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 8u), 4u);
        f.r3d->caps.max_msaa_samples = 4u;
        f.r3d->msaa_missing = 4u;
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 8u), 2u);
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 4u), 2u);
        f.r3d->msaa_missing = 2u | 4u;
        LNV_CHECK_EQ_U64(lnv_r3d_pick_msaa_(f.r3d, 2u), 1u);
        f.r3d->caps = caps;
        f.r3d->msaa_missing = 0u;
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
}

/* ==== 8. Device-Loss Recovery (RETAIN_CPU_COPY vs unretained, RFC-0024 OQ-4) ================== */

static void test_r3d_device_loss_recovery(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dMesh mesh_retained, mesh_plain;
    LnvR3dMaterial mat = {0};
    LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
    LnvGpuTexture rt;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(3.0f);
    LnvR3dFrame *frame = NULL;
    LnvMat4 id = lnv_mat4_identity();
    uint8_t before_px[32u * 32u * 4u];
    uint8_t after_px[32u * 32u * 4u];

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    mesh_retained = r3d_make_quad_mesh_(f.r3d, 2.0f, LNV_R3D_MESH_RETAIN_CPU_COPY);
    mesh_plain = r3d_make_quad_mesh_(f.r3d, 2.0f, 0u);

    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.base_color_factor.r = 0.25f; md.base_color_factor.g = 0.75f; md.base_color_factor.b = 0.5f;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat) == LNV_OK);

    rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, mesh_retained, 0u, mat, &id);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    r3d_readback_rgba8_(f.dev, rt, 32u, 32u, before_px);

    /* Simulate device loss & recover. */
    LNV_REQUIRE(lnv_gpu_device_simulate_loss(f.dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_device_recover(f.dev) == LNV_OK);

    /* Retained mesh auto-reuploads on next begin and renders bit-identical! */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, mesh_retained, 0u, mat, &id);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    r3d_readback_rgba8_(f.dev, rt, 32u, 32u, after_px);
    LNV_CHECK(memcmp(before_px, after_px, sizeof(before_px)) == 0);

    /* Unretained mesh must report LNV_ERR_DEVICE_LOST until caller calls lnv_r3d_mesh_update. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, mesh_plain, 0u, mat, &id);
    LNV_CHECK(lnv_r3d_end(f.r3d, frame, NULL) == LNV_ERR_DEVICE_LOST);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    {
        LnvVec3 pos[3] = {{-1.0f, -1.0f, 0.0f}, {1.0f, -1.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
        LnvR3dMeshDesc udesc = lnv_r3d_mesh_desc_init();
        udesc.vertex_count = 3u;
        udesc.positions = pos;
        LNV_CHECK_OK(lnv_r3d_mesh_update(f.r3d, mesh_plain, &udesc));
    }

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, mesh_plain, 0u, mat, &id);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    lnv_r3d_material_destroy(f.r3d, mat);
    lnv_r3d_mesh_destroy(f.r3d, mesh_plain);
    lnv_r3d_mesh_destroy(f.r3d, mesh_retained);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* ==== 9. Steady-State Zero Heap Allocation (RFC-0024 §6.2) ==================================== */

static void test_r3d_steady_state_zero_alloc(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dMesh quad;
    LnvR3dMaterial mat = {0};
    LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
    LnvGpuTexture rt;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(4.0f);
    LnvR3dLight light = lnv_r3d_light_init();
    LnvMat4 id = lnv_mat4_identity();
    uint64_t allocs_after_warmup;
    uint32_t fi;

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    quad = r3d_make_quad_mesh_(f.r3d, 1.0f, 0u);
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat) == LNV_OK);
    rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;

    /* 2 warm-up frames populate cached targets, pipelines, and GPU upload rings. */
    for (fi = 0u; fi < 2u; ++fi) {
        LnvR3dFrame *frame = NULL;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_add_light(frame, &light);
        lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }

    allocs_after_warmup = f.alloc.alloc_count;

    /* 10 steady-state frames must perform strictly ZERO heap allocations! */
    for (fi = 0u; fi < 10u; ++fi) {
        LnvR3dFrame *frame = NULL;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_add_light(frame, &light);
        lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }
    LNV_CHECK_EQ_U64(f.alloc.alloc_count, allocs_after_warmup);

    lnv_r3d_material_destroy(f.r3d, mat);
    lnv_r3d_mesh_destroy(f.r3d, quad);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* ==== 10. IBL Procedural Sky, Skybox & Device-Loss Recovery =================================== */

static void test_r3d_ibl_procedural_sky_and_skybox(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t bi;
    uint32_t ran = 0u;

    for (bi = 0u; bi < nb; ++bi) {
        R3dFx_ f;
        LnvR3dProceduralSkyDesc skyd = lnv_r3d_procedural_sky_desc_init();
        LnvR3dEnv env = {0};
        LnvR3dMesh quad;
        LnvR3dMaterial mat_metal = {0};
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        LnvGpuTexture rt;
        LnvR3dTarget target = lnv_r3d_target_init();
        LnvR3dCamera cam = r3d_front_camera_(4.0f);
        LnvR3dFrame *frame = NULL;
        LnvMat4 id = lnv_mat4_identity();
        uint8_t px[64u * 64u * 4u];
        uint8_t no_ibl_luma, ibl_luma;

        if (!r3d_fx_init_(&f, backends[bi], NULL)) continue;
        ran++;

        skyd.cubemap_size = 64u;
        skyd.zenith_color = lnv_vec3(0.05f, 0.25f, 0.95f);
        skyd.horizon_color = lnv_vec3(0.35f, 0.55f, 0.90f);
        skyd.ground_color = lnv_vec3(0.45f, 0.20f, 0.05f);
        skyd.sun_direction = lnv_vec3(0.0f, 0.3f, 0.95f);
        skyd.sun_intensity = 3.0f;
        LNV_REQUIRE(lnv_r3d_env_create_procedural_sky(f.r3d, &skyd, &env) == LNV_OK);
        LNV_CHECK(env.id != 0u);

        quad = r3d_make_quad_mesh_(f.r3d, 0.8f, LNV_R3D_MESH_RETAIN_CPU_COPY);
        md.base_color_factor.r = 0.9f; md.base_color_factor.g = 0.9f; md.base_color_factor.b = 0.9f;
        md.metallic_factor = 0.85f;
        md.roughness_factor = 0.3f;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_metal) == LNV_OK);

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        target.color_texture = rt;

        /* 1. Render metal quad WITHOUT IBL and without lights -> dark ambient fallback. */
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_metal, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
        no_ibl_luma = px[(32u * 64u + 32u) * 4u + 2u];

        /* 2. Render metal quad + skybox WITH procedural sky IBL (still 0 direct lights!). */
        target.env = env;
        target.draw_skybox = true;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_metal, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);

        /* Top skybox pixel (32, 4) is blue sky (B > R + 40); bottom (32, 60) is warm ground (R > B). */
        LNV_CHECK(px[(4u * 64u + 32u) * 4u + 2u] > px[(4u * 64u + 32u) * 4u + 0u] + 40u);
        LNV_CHECK(px[(60u * 64u + 32u) * 4u + 0u] > px[(60u * 64u + 32u) * 4u + 2u]);
        /* Center metal quad is illuminated dramatically brighter by IBL than the dark ambient fallback. */
        ibl_luma = px[(32u * 64u + 32u) * 4u + 2u];
        LNV_CHECK(ibl_luma > no_ibl_luma + 60u);

        lnv_r3d_env_destroy(f.r3d, env);
        lnv_r3d_material_destroy(f.r3d, mat_metal);
        lnv_r3d_mesh_destroy(f.r3d, quad);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* ==== 11. IBL From Equirectangular 2D & Cubemap =============================================== */

static void test_r3d_ibl_equirect_and_cubemap(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvGpuTexture eq_tex = {0}, cube_tex = {0}, rt;
    LnvR3dEnv env_eq = {0}, env_cube = {0};
    LnvR3dEnvDesc ed = lnv_r3d_env_desc_init();
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(3.0f);
    LnvR3dFrame *frame = NULL;
    uint8_t eq_pixels[8u * 4u * 4u];
    uint8_t px[32u * 32u * 4u];
    uint32_t i;

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    ed.cubemap_size = 64u;
    ed.prefilter_size = 32u;

    /* Solid red-orange equirectangular 2D texture -> immediately destroy source after env_create. */
    for (i = 0u; i < 8u * 4u; ++i) {
        eq_pixels[i * 4u + 0u] = 240u;
        eq_pixels[i * 4u + 1u] = 80u;
        eq_pixels[i * 4u + 2u] = 20u;
        eq_pixels[i * 4u + 3u] = 255u;
    }
    {
        LnvGpuTextureDesc td;
        LnvGpuTextureData tdata;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
        td.width = 8u;
        td.height = 4u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED;
        tdata.data = eq_pixels;
        tdata.row_pitch = 8u * 4u;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &tdata, &eq_tex) == LNV_OK);
    }
    LNV_REQUIRE(lnv_r3d_env_create_from_equirect(f.r3d, eq_tex, &ed, &env_eq) == LNV_OK);
    lnv_gpu_texture_destroy(f.dev, eq_tex); /* safe immediately because bake already completed */

    /* Solid green 6-face cubemap texture. */
    {
        static const uint8_t k_green[4] = {20u, 220u, 30u, 255u};
        LnvGpuTextureDesc td;
        LnvGpuTextureData faces[6];
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
        td.width = 1u;
        td.height = 1u;
        td.mip_levels = 1u;
        td.sample_count = 1u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE;
        td.array_layers = 6u;
        td.usage = LNV_GPU_TEXTURE_SAMPLED;
        for (i = 0u; i < 6u; ++i) {
            faces[i].data = k_green;
            faces[i].row_pitch = 4u;
        }
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, faces, &cube_tex) == LNV_OK);
    }
    LNV_REQUIRE(lnv_r3d_env_create_from_cubemap(f.r3d, cube_tex, &ed, &env_cube) == LNV_OK);
    lnv_gpu_texture_destroy(f.dev, cube_tex);

    rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;
    target.draw_skybox = true;

    target.env = env_eq;
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
    LNV_CHECK(px[(16u * 32u + 16u) * 4u + 0u] > 180u && px[(16u * 32u + 16u) * 4u + 2u] < 60u);

    target.env = env_cube;
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    r3d_readback_rgba8_(f.dev, rt, 32u, 32u, px);
    LNV_CHECK(px[(16u * 32u + 16u) * 4u + 1u] > 180u && px[(16u * 32u + 16u) * 4u + 0u] < 60u);

    lnv_r3d_env_destroy(f.r3d, env_cube);
    lnv_r3d_env_destroy(f.r3d, env_eq);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* ==== 12. Directional Cascaded Shadow Maps (CSM) + Hardware PCF =============================== */

static void r3d_set_env_(const char *name, const char *val)
{
#if defined(_WIN32)
    (void)_putenv_s(name, val != NULL ? val : "");
#else
    if (val != NULL && val[0] != '\0') {
        (void)setenv(name, val, 1);
    } else {
        (void)unsetenv(name);
    }
#endif
}

static void test_r3d_csm_shadows_and_pcf(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t bi;
    int mode;
    uint32_t ran = 0u;

    /* mode 0: native 2D_ARRAY CSM; mode 1: forced 2x2 2D shadow atlas fallback (GLES 3.0 path). */
    for (mode = 0; mode < 2; ++mode) {
        r3d_set_env_("LNV_R3D_FORCE_CSM_ATLAS", mode == 1 ? "1" : NULL);
        for (bi = 0u; bi < nb; ++bi) {
            R3dFx_ f;
            LnvR3dDesc rd = lnv_r3d_desc_init();
            LnvR3dCaps rc = lnv_r3d_caps_init();
            LnvR3dMesh ground_mesh = {0}, caster_mesh = {0};
            LnvR3dMaterial mat_recv = {0}, mat_cast = {0};
            LnvR3dMaterialDesc md;
            LnvGpuTexture rt;
            LnvR3dTarget target = lnv_r3d_target_init();
            LnvR3dCamera cam = lnv_r3d_camera_init();
            LnvR3dLight sun = lnv_r3d_light_init();
            LnvR3dStats stats = lnv_r3d_stats_init();
            LnvR3dFrame *frame = NULL;
            LnvMat4 m_ground = lnv_mat4_identity();
            LnvMat4 m_caster = lnv_mat4_translate(lnv_vec3(-1.2f, 1.2f, 0.0f));
            uint8_t px[64u * 64u * 4u];
            uint8_t shadow_px, lit_px, no_recv_px;

            rd.shadow_map_size = 512u;
            if (!r3d_fx_init_(&f, backends[bi], &rd)) continue;
            ran++;

            LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &rc));
            if (mode == 1) {
                LNV_CHECK(!rc.csm_uses_texture_array);
            }

            /* Horizontal ground plane at y = 0 (normal +Y, CCW from above). */
            {
                LnvVec3 pos[4] = {{-4.0f, 0.0f,  4.0f}, { 4.0f, 0.0f,  4.0f}, { 4.0f, 0.0f, -4.0f}, {-4.0f, 0.0f, -4.0f}};
                LnvVec3 norm[4] = {{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}};
                uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
                LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
                mdesc.vertex_count = 4u; mdesc.positions = pos; mdesc.normals = norm;
                mdesc.index_format = LNV_R3D_INDEX_UINT16; mdesc.indices = idx; mdesc.index_count = 6u;
                LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &mdesc, &ground_mesh) == LNV_OK);
            }
            /* Smaller horizontal caster quad centered at x = -1.2, y = 1.2 (blocks sun over left side of ground). */
            {
                LnvVec3 pos[4] = {{-0.8f, 0.0f,  0.8f}, { 0.8f, 0.0f,  0.8f}, { 0.8f, 0.0f, -0.8f}, {-0.8f, 0.0f, -0.8f}};
                LnvVec3 norm[4] = {{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}};
                uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
                LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
                mdesc.vertex_count = 4u; mdesc.positions = pos; mdesc.normals = norm;
                mdesc.index_format = LNV_R3D_INDEX_UINT16; mdesc.indices = idx; mdesc.index_count = 6u;
                LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &mdesc, &caster_mesh) == LNV_OK);
            }

            md = lnv_r3d_material_desc_init();
            md.base_color_factor.r = 0.85f; md.base_color_factor.g = 0.85f; md.base_color_factor.b = 0.85f;
            md.metallic_factor = 0.0f;
            md.roughness_factor = 0.85f;
            md.cast_shadows = false;
            md.receive_shadows = true;
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_recv) == LNV_OK);

            md.cast_shadows = true;
            md.receive_shadows = false;
            md.double_sided = true;
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_cast) == LNV_OK);

            /* Camera at (0, 1.6, 4.8) looking down at (0, 0, 0): ground at (-1.2, 0, 0) is visible below caster. */
            cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 1.6f, 4.8f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
            cam.z_near = 0.1f;
            cam.z_far = 50.0f;

            sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
            sun.direction = lnv_vec3(0.0f, -1.0f, 0.0f); /* straight down */
            sun.intensity = 3.0f;
            sun.cast_shadows = true;

            rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
            target.color_texture = rt;
            target.shadows.cascade_count = 3u;
            target.shadows.max_distance = 25.0f;

            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_add_light(frame, &sun);
            lnv_r3d_frame_draw_mesh(frame, ground_mesh, 0u, mat_recv, &m_ground);
            lnv_r3d_frame_draw_mesh(frame, caster_mesh, 0u, mat_cast, &m_caster);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

            LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));
            /* Cascade 0 ends near view_depth=2.57 and legitimately culls the caster at z=0 (31#2). */
            LNV_CHECK_EQ_U64(stats.shadow_draw_calls, 2u);

            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
            /* Ground (-1.2, 0, 0) projects to ~(18, 32) directly under caster -> in shadow;
             * ground (+1.2, 0, 0) projects to ~(46, 32) -> sunlit! */
            shadow_px = px[(32u * 64u + 18u) * 4u + 0u];
            lit_px = px[(32u * 64u + 46u) * 4u + 0u];
            LNV_CHECK(lit_px > 150u);
            LNV_CHECK(lit_px > shadow_px + 60u);

            /* Turning off receive_shadows on ground material removes the shadow at (18, 32). */
            md.cast_shadows = false;
            md.receive_shadows = false;
            md.double_sided = false;
            LNV_CHECK_OK(lnv_r3d_material_update(f.r3d, mat_recv, &md));

            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_add_light(frame, &sun);
            lnv_r3d_frame_draw_mesh(frame, ground_mesh, 0u, mat_recv, &m_ground);
            lnv_r3d_frame_draw_mesh(frame, caster_mesh, 0u, mat_cast, &m_caster);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
            no_recv_px = px[(32u * 64u + 18u) * 4u + 0u];
            LNV_CHECK(no_recv_px > shadow_px + 60u);

            lnv_r3d_material_destroy(f.r3d, mat_cast);
            lnv_r3d_material_destroy(f.r3d, mat_recv);
            lnv_r3d_mesh_destroy(f.r3d, caster_mesh);
            lnv_r3d_mesh_destroy(f.r3d, ground_mesh);
            lnv_gpu_texture_destroy(f.dev, rt);
            r3d_fx_destroy_(&f);
        }
    }
    r3d_set_env_("LNV_R3D_FORCE_CSM_ATLAS", NULL);
    LNV_CHECK(ran > 0u);
}

/* ==== 13. GPU Skeletal Skinning + Morph Targets (Phase 6d / T6-R3D-02) ======================== */

static void test_r3d_skinning_and_morph_targets(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t bi;
    int morph_mode;
    uint32_t ran = 0u;

    /* morph_mode 0: ByteAddressBuffer storage path; morph_mode 1: forced 2D RGBA32_FLOAT texture fallback. */
    for (morph_mode = 0; morph_mode < 2; ++morph_mode) {
        r3d_set_env_("LNV_R3D_FORCE_MORPH_TEX", morph_mode == 1 ? "1" : NULL);
        for (bi = 0u; bi < nb; ++bi) {
            R3dFx_ f;
            LnvR3dDesc rd = lnv_r3d_desc_init();
            LnvR3dCaps rc = lnv_r3d_caps_init();
            LnvR3dMesh skin_mesh = {0}, ground_mesh = {0}, caster_mesh = {0};
            LnvR3dMaterial mat_unlit = {0}, mat_recv = {0}, mat_cast = {0};
            LnvR3dMaterialDesc md;
            LnvGpuTexture rt;
            LnvR3dTarget target = lnv_r3d_target_init();
            LnvR3dCamera cam = lnv_r3d_camera_init();
            LnvR3dFrame *frame = NULL;
            LnvMat4 ident = lnv_mat4_identity();
            LnvMat4 joints[2];
            float morph_w[1];
            uint8_t px[64u * 64u * 4u];
            uint32_t iter;

            rd.shadow_map_size = 512u;
            if (!r3d_fx_init_(&f, backends[bi], &rd)) continue;
            ran++;

            LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &rc));
            if (morph_mode == 1) {
                LNV_CHECK(!rc.gpu_morph_storage);
            }

            /* Quad centered at origin (half-extent 0.55), left verts -> joint 0, right verts -> joint 1;
             * morph target 0 shifts all vertices by (+1.6, 0, 0). */
            {
                LnvVec3 pos[4] = {{-0.55f, -0.55f, 0.0f}, { 0.55f, -0.55f, 0.0f},
                                  { 0.55f,  0.55f, 0.0f}, {-0.55f,  0.55f, 0.0f}};
                LnvVec3 norm[4] = {{0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}};
                uint16_t jidx[16] = {
                    0u, 0u, 0u, 0u,
                    1u, 0u, 0u, 0u,
                    1u, 0u, 0u, 0u,
                    0u, 0u, 0u, 0u,
                };
                float jw[16] = {
                    1.0f, 0.0f, 0.0f, 0.0f,
                    1.0f, 0.0f, 0.0f, 0.0f,
                    1.0f, 0.0f, 0.0f, 0.0f,
                    1.0f, 0.0f, 0.0f, 0.0f,
                };
                LnvVec3 dp0[4] = {{1.6f, 0.0f, 0.0f}, {1.6f, 0.0f, 0.0f},
                                  {1.6f, 0.0f, 0.0f}, {1.6f, 0.0f, 0.0f}};
                LnvR3dMorphTargetData mtd;
                uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
                LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
                memset(&mtd, 0, sizeof(mtd));
                mtd.position_deltas = dp0;
                mdesc.vertex_count = 4u;
                mdesc.positions = pos;
                mdesc.normals = norm;
                mdesc.joints = jidx;
                mdesc.weights = jw;
                mdesc.morph_targets = &mtd;
                mdesc.morph_target_count = 1u;
                mdesc.index_format = LNV_R3D_INDEX_UINT16;
                mdesc.indices = idx;
                mdesc.index_count = 6u;
                mdesc.flags = LNV_R3D_MESH_RETAIN_CPU_COPY;
                LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &mdesc, &skin_mesh) == LNV_OK);
            }

            md = lnv_r3d_material_desc_init();
            md.kind = LNV_R3D_MATERIAL_UNLIT;
            md.base_color_factor.r = 0.95f; md.base_color_factor.g = 0.12f; md.base_color_factor.b = 0.12f;
            md.double_sided = true;
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_unlit) == LNV_OK);

            rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
            cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 5.0f), lnv_vec3(0.0f, 0.0f, 0.0f),
                                            lnv_vec3(0.0f, 1.0f, 0.0f));
            target.color_texture = rt;
            target.clear_color.r = 0.0f; target.clear_color.g = 0.0f; target.clear_color.b = 0.0f; target.clear_color.a = 1.0f;
            target.post.tone_map = LNV_R3D_TONEMAP_NONE;

            /* 1. Contract checks (on first iteration only). */
            if (morph_mode == 0 && bi == 0u) {
                float bad_nan = 0.0f;
                bad_nan = (float)nan("");
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, NULL, 1u, NULL, 0u);
                LNV_CHECK(lnv_r3d_frame_error(frame) == LNV_ERR_INVALID_ARGUMENT);
                LNV_CHECK(lnv_r3d_end(f.r3d, frame, NULL) == LNV_ERR_INVALID_ARGUMENT);
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints,
                                                LNV_R3D_MAX_JOINTS + 1u, NULL, 0u);
                LNV_CHECK(lnv_r3d_end(f.r3d, frame, NULL) == LNV_ERR_LIMIT_EXCEEDED);
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, NULL, 0u, &bad_nan, 1u);
                LNV_CHECK(lnv_r3d_end(f.r3d, frame, NULL) == LNV_ERR_INVALID_ARGUMENT);
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }

            /* 2. Bind pose: center (32,32) bright red; left (14,32) and right (50,32) dark. */
            joints[0] = ident;
            joints[1] = ident;
            morph_w[0] = 0.0f;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints, 2u, morph_w, 1u);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
            LNV_CHECK(px[(32u * 64u + 32u) * 4u + 0u] > 200u);
            LNV_CHECK(px[(32u * 64u + 14u) * 4u + 0u] < 20u);
            LNV_CHECK(px[(32u * 64u + 50u) * 4u + 0u] < 20u);

            /* 3. GPU Skinning: translate both bones to x = -1.6 -> quad shifts left to ~(14, 32). */
            joints[0] = lnv_mat4_translate(lnv_vec3(-1.6f, 0.0f, 0.0f));
            joints[1] = lnv_mat4_translate(lnv_vec3(-1.6f, 0.0f, 0.0f));
            morph_w[0] = 0.0f;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints, 2u, morph_w, 1u);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
            LNV_CHECK(px[(32u * 64u + 14u) * 4u + 0u] > 200u);
            LNV_CHECK(px[(32u * 64u + 32u) * 4u + 0u] < 20u);

            /* 4. Morph target: identity joints + morph_w = 1.0 -> quad shifts right to ~(50, 32). */
            joints[0] = ident;
            joints[1] = ident;
            morph_w[0] = 1.0f;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints, 2u, morph_w, 1u);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
            LNV_CHECK(px[(32u * 64u + 50u) * 4u + 0u] > 200u);
            LNV_CHECK(px[(32u * 64u + 32u) * 4u + 0u] < 20u);

            /* 5. Steady-state zero CPU heap allocations for skinned+morphed draws. */
            {
                uint64_t before_allocs;
                /* Warm all GPU frames-in-flight upload rings first. */
                for (iter = 0u; iter < 3u; ++iter) {
                    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                    lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints, 2u, morph_w, 1u);
                    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                }
                before_allocs = f.alloc.alloc_count;
                for (iter = 0u; iter < 6u; ++iter) {
                    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                    lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints, 2u, morph_w, 1u);
                    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                }
                LNV_CHECK_EQ_U64(f.alloc.alloc_count, before_allocs);
            }

            /* 6. Device-loss recovery retains skin_vb and morph buffer/texture via RETAIN_CPU_COPY. */
            if (bi == 0u) {
                LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
                LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_mesh_skinned(frame, skin_mesh, 0u, mat_unlit, &ident, joints, 2u, morph_w, 1u);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
                LNV_CHECK(px[(32u * 64u + 50u) * 4u + 0u] > 200u);
            }

            /* 7. Skinned shadow caster deforms CSM shadow (caster starts at x=+1.5, bone moves it to x=-1.2). */
            {
                LnvVec3 gpos[4] = {{-4.0f, 0.0f,  4.0f}, { 4.0f, 0.0f,  4.0f},
                                   { 4.0f, 0.0f, -4.0f}, {-4.0f, 0.0f, -4.0f}};
                LnvVec3 gnorm[4] = {{0, 1, 0}, {0, 1, 0}, {0, 1, 0}, {0, 1, 0}};
                LnvVec3 cpos[4] = {{0.7f, 1.2f,  0.8f}, {2.3f, 1.2f,  0.8f},
                                   {2.3f, 1.2f, -0.8f}, {0.7f, 1.2f, -0.8f}};
                uint16_t cjidx[16] = {0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0};
                float cjw[16] = {1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0};
                uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
                LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
                LnvR3dLight sun = lnv_r3d_light_init();
                LnvR3dCamera scam = lnv_r3d_camera_init();
                LnvR3dTarget stgt = lnv_r3d_target_init();
                LnvMat4 bone_shift = lnv_mat4_translate(lnv_vec3(-2.7f, 0.0f, 0.0f));
                uint8_t sh_px, lit_px;

                mdesc.vertex_count = 4u; mdesc.positions = gpos; mdesc.normals = gnorm;
                mdesc.index_format = LNV_R3D_INDEX_UINT16; mdesc.indices = idx; mdesc.index_count = 6u;
                LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &mdesc, &ground_mesh) == LNV_OK);

                mdesc.positions = cpos; mdesc.joints = cjidx; mdesc.weights = cjw;
                LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &mdesc, &caster_mesh) == LNV_OK);

                md = lnv_r3d_material_desc_init();
                md.base_color_factor.r = 0.85f; md.base_color_factor.g = 0.85f; md.base_color_factor.b = 0.85f;
                md.metallic_factor = 0.0f; md.roughness_factor = 0.85f;
                md.cast_shadows = false; md.receive_shadows = true;
                LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_recv) == LNV_OK);

                md.cast_shadows = true; md.receive_shadows = false; md.double_sided = true;
                LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_cast) == LNV_OK);

                scam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 1.6f, 4.8f), lnv_vec3(0.0f, 0.0f, 0.0f),
                                                 lnv_vec3(0.0f, 1.0f, 0.0f));
                scam.z_near = 0.1f; scam.z_far = 50.0f;
                sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
                sun.direction = lnv_vec3(0.0f, -1.0f, 0.0f);
                sun.intensity = 3.0f; sun.cast_shadows = true;
                stgt.color_texture = rt;
                stgt.shadows.cascade_count = 3u; stgt.shadows.max_distance = 25.0f;

                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &stgt, &scam, &frame) == LNV_OK);
                lnv_r3d_frame_add_light(frame, &sun);
                lnv_r3d_frame_draw_mesh(frame, ground_mesh, 0u, mat_recv, &ident);
                lnv_r3d_frame_draw_mesh_skinned(frame, caster_mesh, 0u, mat_cast, &ident, &bone_shift, 1u, NULL, 0u);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

                r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
                sh_px = px[(32u * 64u + 18u) * 4u + 0u];
                lit_px = px[(32u * 64u + 46u) * 4u + 0u];
                LNV_CHECK(lit_px > 150u);
                LNV_CHECK(lit_px > sh_px + 60u);

                lnv_r3d_material_destroy(f.r3d, mat_cast);
                lnv_r3d_material_destroy(f.r3d, mat_recv);
                lnv_r3d_mesh_destroy(f.r3d, caster_mesh);
                lnv_r3d_mesh_destroy(f.r3d, ground_mesh);
            }

            lnv_r3d_material_destroy(f.r3d, mat_unlit);
            lnv_r3d_mesh_destroy(f.r3d, skin_mesh);
            lnv_gpu_texture_destroy(f.dev, rt);
            r3d_fx_destroy_(&f);
        }
    }
    r3d_set_env_("LNV_R3D_FORCE_MORPH_TEX", NULL);
    LNV_CHECK(ran > 0u);
}

static void test_r3d_postprocess_bloom_and_aa(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;

    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvGpuTexture rt;
        LnvR3dMesh small_quad, big_quad;
        LnvR3dMaterial mat_emissive = {0}, mat_white = {0};
        LnvR3dMaterialDesc md;
        LnvR3dCamera cam = r3d_front_camera_(4.0f);
        LnvMat4 ident = lnv_mat4_identity();
        LnvMat4 rot_diag = lnv_mat4_from_quat(lnv_quat_from_axis_angle(lnv_vec3(0.0f, 0.0f, 1.0f), 0.35f));
        uint8_t px_no_bloom[64u * 64u * 4u];
        uint8_t px_bloom[64u * 64u * 4u];
        uint8_t px_none[64u * 64u * 4u];
        uint8_t px_fxaa[64u * 64u * 4u];
        uint32_t i, halo_no = 0u, halo_yes = 0u;
        uint32_t fxaa_smooth = 0u, none_mid = 0u;

        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        ran++;

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        small_quad = r3d_make_quad_mesh_(f.r3d, 0.35f, 0u);
        big_quad = r3d_make_quad_mesh_(f.r3d, 1.15f, 0u);

        md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_PBR;
        md.double_sided = true;
        md.base_color_factor.r = 0.0f; md.base_color_factor.g = 0.0f; md.base_color_factor.b = 0.0f;
        md.emissive_factor = lnv_vec3(8.0f, 4.0f, 1.0f);
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_emissive) == LNV_OK);

        md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_UNLIT;
        md.double_sided = true;
        md.base_color_factor.r = 1.0f; md.base_color_factor.g = 1.0f; md.base_color_factor.b = 1.0f;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_white) == LNV_OK);

        /* 1. Bloom disabled vs enabled on HDR emissive quad. */
        {
            LnvR3dTarget tgt = lnv_r3d_target_init();
            LnvR3dFrame *frame = NULL;
            tgt.color_texture = rt;
            tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;
            tgt.post.bloom_enabled = false;

            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh(frame, small_quad, 0u, mat_emissive, &ident);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_no_bloom);

            tgt.post.bloom_enabled = true;
            tgt.post.bloom_threshold = 1.0f;
            tgt.post.bloom_intensity = 1.2f;
            tgt.post.bloom_radius = 1.5f;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh(frame, small_quad, 0u, mat_emissive, &ident);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_bloom);

            /* Count halo pixels outside the small quad (where no_bloom is black but bloom glows). */
            for (i = 0u; i < 64u * 64u; ++i) {
                uint8_t r0 = px_no_bloom[i * 4u + 0u];
                uint8_t r1 = px_bloom[i * 4u + 0u];
                if (r0 == 0u && r1 > 20u) halo_yes++;
                if (r0 > 20u) halo_no++;
            }
            LNV_CHECK(halo_no > 20u);
            LNV_CHECK(halo_yes > 40u);
        }

        /* 2. Diagonal edge: AA_NONE vs AA_FXAA; AA_SMAA honestly returns LNV_ERR_NOT_IMPLEMENTED. */
        {
            LnvR3dAntiAlias modes[2] = {LNV_R3D_AA_NONE, LNV_R3D_AA_FXAA};
            uint8_t *bufs[2] = {px_none, px_fxaa};
            uint32_t m;
            for (m = 0u; m < 2u; ++m) {
                LnvR3dTarget tgt = lnv_r3d_target_init();
                LnvR3dFrame *frame = NULL;
                tgt.color_texture = rt;
                tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;
                tgt.msaa_samples = 1u;
                tgt.post.anti_alias = modes[m];

                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_mesh(frame, big_quad, 0u, mat_white, &rot_diag);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                r3d_readback_rgba8_(f.dev, rt, 64u, 64u, bufs[m]);
            }

            /* Interior white and corner black must stay intact under FXAA. */
            LNV_CHECK(px_fxaa[(32u * 64u + 32u) * 4u + 0u] > 200u);
            LNV_CHECK(px_fxaa[(2u * 64u + 2u) * 4u + 0u] < 10u);

            /* FXAA must introduce smooth intermediate pixels along the aliased diagonal edge. */
            for (i = 0u; i < 64u * 64u; ++i) {
                uint8_t v0 = px_none[i * 4u + 0u];
                uint8_t vf = px_fxaa[i * 4u + 0u];
                if (v0 > 15u && v0 < 240u) none_mid++;
                if (vf > 15u && vf < 240u) fxaa_smooth++;
            }
            LNV_CHECK(fxaa_smooth > none_mid + 10u);

            /* SMAA is not implemented yet and must fail honestly rather than falling back to FXAA. */
            {
                LnvR3dTarget tgt = lnv_r3d_target_init();
                LnvR3dFrame *frame = NULL;
                tgt.color_texture = rt;
                tgt.post.size = (uint32_t)sizeof(tgt.post);
                tgt.post.anti_alias = LNV_R3D_AA_SMAA;
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_CHECK(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_ERR_NOT_IMPLEMENTED);
                LNV_CHECK(frame == NULL);
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
        }

        lnv_r3d_material_destroy(f.r3d, mat_white);
        lnv_r3d_material_destroy(f.r3d, mat_emissive);
        lnv_r3d_mesh_destroy(f.r3d, big_quad);
        lnv_r3d_mesh_destroy(f.r3d, small_quad);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

static void test_r3d_particles_gpu_and_cpu(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t mode, b, ran = 0u;

    /* mode 0: default (GPU compute when supported); mode 1: forced CPU fallback. */
    for (mode = 0u; mode < 2u; ++mode) {
        r3d_set_env_("LNV_R3D_FORCE_CPU_PARTICLES", mode == 1u ? "1" : NULL);
        for (b = 0u; b < nb; ++b) {
            R3dFx_ f;
            LnvR3dCaps caps = lnv_r3d_caps_init();
            LnvGpuTexture rt, sprite_tex;
            LnvR3dParticleDesc pd;
            LnvR3dParticleSystem ps = {0}, ps_over = {0};
            LnvR3dCamera cam = r3d_front_camera_(4.0f);
            LnvR3dTarget tgt = lnv_r3d_target_init();
            LnvMat4 ident = lnv_mat4_identity();
            uint8_t px_t0[64u * 64u * 4u];
            uint8_t px_t1[64u * 64u * 4u];
            uint8_t px_dead[64u * 64u * 4u];
            uint32_t cap, i;
            uint32_t left_t0 = 0u, right_t0 = 0u, left_t1 = 0u, right_t1 = 0u, dead_lit = 0u;

            if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
            ran++;

            LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
            if (mode == 1u) {
                LNV_CHECK(!caps.gpu_particles_compute);
                LNV_CHECK(caps.max_particles_gpu == 0u);
            }
            cap = caps.gpu_particles_compute ? caps.max_particles_gpu : caps.max_particles_cpu;
            LNV_CHECK(cap >= LNV_R3D_MAX_PARTICLES_CPU);

            /* RFC-0024 §2.6 / #265: max_particles > active path cap -> LNV_ERR_LIMIT_EXCEEDED. */
            pd = lnv_r3d_particle_desc_init();
            pd.max_particles = cap + 1u;
            LNV_CHECK(lnv_r3d_particles_create(f.r3d, &pd, &ps_over) == LNV_ERR_LIMIT_EXCEEDED);
            LNV_CHECK(ps_over.id == 0u);

            /* Explicit prefer_gpu_compute = false always enforces CPU cap. */
            pd.prefer_gpu_compute = false;
            pd.max_particles = caps.max_particles_cpu + 1u;
            LNV_CHECK(lnv_r3d_particles_create(f.r3d, &pd, &ps_over) == LNV_ERR_LIMIT_EXCEEDED);

            /* Create custom 2x2 solid sprite texture and particle system moving along +X. */
            {
                static const uint8_t k_sprite[16] = {
                    255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u,
                    255u, 255u, 255u, 255u, 255u, 255u, 255u, 255u,
                };
                LnvGpuTextureDesc td;
                LnvGpuTextureData tdata;
                memset(&td, 0, sizeof(td));
                td.size = (uint32_t)sizeof(td);
                td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
                td.width = 2u; td.height = 2u; td.mip_levels = 1u; td.sample_count = 1u;
                td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
                tdata.data = k_sprite; tdata.row_pitch = 8u;
                LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &tdata, &sprite_tex) == LNV_OK);
            }

            rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
            tgt.color_texture = rt;
            tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;

            pd = lnv_r3d_particle_desc_init();
            pd.max_particles = 32u;
            pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
            pd.emit_rate = 0.0f;
            pd.lifetime_min = 1.0f;
            pd.lifetime_max = 1.0f;
            pd.size_start = 0.7f;
            pd.size_end = 0.7f;
            pd.color_start.r = 1.0f; pd.color_start.g = 0.2f; pd.color_start.b = 0.1f; pd.color_start.a = 1.0f;
            pd.color_end.r = 0.1f; pd.color_end.g = 1.0f; pd.color_end.b = 0.2f; pd.color_end.a = 1.0f;
            pd.gravity = lnv_vec3(0.0f, 0.0f, 0.0f);
            pd.initial_velocity_min = lnv_vec3(2.2f, 0.0f, 0.0f);
            pd.initial_velocity_max = lnv_vec3(2.2f, 0.0f, 0.0f);
            pd.prefer_gpu_compute = true;
            LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps) == LNV_OK);

            /* Frame 1: burst at origin -> bright red/orange centered around x = 32. */
            LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps, 8u));
            {
                LnvR3dFrame *frame = NULL;
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_particles(frame, ps, &ident);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_t0);

            /* Frame 2: step 0.45s -> particles move right (+X) and shift color toward green. */
            LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps, 0.45f));
            {
                LnvR3dFrame *frame = NULL;
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_particles(frame, ps, &ident);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_t1);

            for (i = 0u; i < 64u * 64u; ++i) {
                uint32_t x = i % 64u;
                uint32_t c0 = (uint32_t)px_t0[i * 4u + 0u] + (uint32_t)px_t0[i * 4u + 1u];
                uint32_t c1 = (uint32_t)px_t1[i * 4u + 0u] + (uint32_t)px_t1[i * 4u + 1u];
                if (x < 32u) { left_t0 += c0; left_t1 += c1; }
                else         { right_t0 += c0; right_t1 += c1; }
            }
            LNV_CHECK(left_t0 + right_t0 > 4000u);
            LNV_CHECK(right_t1 > left_t1 + 4000u);

            /* Frame 3: step past lifetime -> all particles expire, screen returns to black. */
            LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps, 1.0f));
            {
                LnvR3dFrame *frame = NULL;
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_particles(frame, ps, &ident);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
            r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_dead);
            for (i = 0u; i < 64u * 64u; ++i) {
                if (px_dead[i * 4u + 0u] > 5u || px_dead[i * 4u + 1u] > 5u) dead_lit++;
            }
            LNV_CHECK(dead_lit == 0u);

            /* Steady-state zero heap allocations with alpha-blended sprite particles. */
            {
                LnvR3dParticleSystem ps_alpha = {0};
                uint64_t before_allocs;
                uint32_t fr;
                pd.blend = LNV_R3D_PARTICLE_BLEND_ALPHA;
                pd.sprite_texture = sprite_tex;
                pd.emit_rate = 10.0f;
                LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_alpha) == LNV_OK);
                LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_alpha, 8u));
                for (fr = 0u; fr < 3u; ++fr) {
                    LnvR3dFrame *frame = NULL;
                    LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_alpha, 0.016f));
                    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                    lnv_r3d_frame_draw_particles(frame, ps_alpha, &ident);
                    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                }
                before_allocs = f.alloc.alloc_count;
                for (fr = 0u; fr < 4u; ++fr) {
                    LnvR3dFrame *frame = NULL;
                    LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_alpha, 0.016f));
                    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                    lnv_r3d_frame_draw_particles(frame, ps_alpha, &ident);
                    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                }
                LNV_CHECK(f.alloc.alloc_count == before_allocs);

                /* Device-loss recovery: simulate loss, recover device, and re-burst cleanly. */
                LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
                LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
                LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_alpha, 4u));
                {
                    LnvR3dFrame *frame = NULL;
                    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
                    lnv_r3d_frame_draw_particles(frame, ps_alpha, &ident);
                    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
                }
                lnv_r3d_particles_destroy(f.r3d, ps_alpha);
            }

            lnv_r3d_particles_destroy(f.r3d, ps);
            LNV_CHECK(lnv_r3d_particles_step(f.r3d, ps, 0.016f) == LNV_ERR_STALE_HANDLE);
            lnv_gpu_texture_destroy(f.dev, rt);
            lnv_gpu_texture_destroy(f.dev, sprite_tex);
            r3d_fx_destroy_(&f);
        }
    }
    r3d_set_env_("LNV_R3D_FORCE_CPU_PARTICLES", NULL);
    LNV_CHECK(ran > 0u);
}

static void test_r3d_custom_shaders(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;

    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvGpuTexture rt, tex0;
        LnvR3dMesh quad;
        LnvGpuShaderDesc frags[LNV_SHADERC_MAX_FORMATS];
        LnvR3dShaderDesc sd;
        LnvR3dShader sh_pbr = {0}, sh_unlit = {0}, sh_bad = {0};
        LnvR3dMaterial mat_pbr = {0}, mat_unlit = {0};
        LnvR3dMaterialDesc md;
        LnvR3dCamera cam = r3d_front_camera_(3.0f);
        LnvR3dTarget tgt = lnv_r3d_target_init();
        LnvR3dLight sun = lnv_r3d_light_init();
        LnvMat4 left_m = lnv_mat4_translate(lnv_vec3(-0.75f, 0.0f, 0.0f));
        LnvMat4 right_m = lnv_mat4_translate(lnv_vec3(0.75f, 0.0f, 0.0f));
        float u_pbr[8] = {0.2f, 0.9f, 0.3f, 3.0f, 0.1f, 0.5f, 0.25f, 0.0f};
        float u_unlit[8] = {0.9f, 0.2f, 0.1f, 2.0f, 0.2f, 0.4f, 1.0f, 1.0f};
        uint8_t px[64u * 64u * 4u];
        uint32_t fr;
        uint64_t before_allocs;

        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        ran++;

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        quad = r3d_make_quad_mesh_(f.r3d, 0.65f, 0u);

        {
            static const uint8_t k_tex[16] = {
                255u, 255u, 255u, 255u, 200u, 200u, 200u, 255u,
                200u, 200u, 200u, 255u, 255u, 255u, 255u, 255u,
            };
            LnvGpuTextureDesc td;
            LnvGpuTextureData tdata;
            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            td.width = 2u; td.height = 2u; td.mip_levels = 1u; td.sample_count = 1u;
            td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
            tdata.data = k_tex; tdata.row_pitch = 8u;
            LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &tdata, &tex0) == LNV_OK);
        }

        lnv_r3d_custom_shader_custom_pbr_stripe(frags, &sd);
        LNV_REQUIRE(lnv_r3d_shader_create(f.r3d, &sd, &sh_pbr) == LNV_OK);

        /* Oversized uniform_size (> 256) rejected with LNV_ERR_LIMIT_EXCEEDED. */
        sd.uniform_size = LNV_R3D_MAX_CUSTOM_UNIFORM_SIZE + 1u;
        LNV_CHECK(lnv_r3d_shader_create(f.r3d, &sd, &sh_bad) == LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(sh_bad.id == 0u);

        lnv_r3d_custom_shader_custom_unlit_glow(frags, &sd);
        LNV_REQUIRE(lnv_r3d_shader_create(f.r3d, &sd, &sh_unlit) == LNV_OK);

        md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_CUSTOM;
        md.double_sided = true;
        md.custom_shader = sh_pbr;
        md.custom_uniforms = u_pbr;
        md.custom_uniform_size = sizeof(u_pbr);
        md.custom_textures[0].texture = tex0;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_pbr) == LNV_OK);

        md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_CUSTOM;
        md.double_sided = true;
        md.custom_shader = sh_unlit;
        md.custom_uniforms = u_unlit;
        md.custom_uniform_size = sizeof(u_unlit);
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_unlit) == LNV_OK);

        sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
        sun.direction = lnv_vec3(0.0f, 0.0f, -1.0f);
        sun.intensity = 2.5f;
        tgt.color_texture = rt;
        tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;

        /* Warm-up 3 frames, then verify steady-state zero heap allocations. */
        for (fr = 0u; fr < 3u; ++fr) {
            LnvR3dFrame *frame = NULL;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_add_light(frame, &sun);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_pbr, &left_m);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_unlit, &right_m);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        before_allocs = f.alloc.alloc_count;
        for (fr = 0u; fr < 3u; ++fr) {
            LnvR3dFrame *frame = NULL;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_add_light(frame, &sun);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_pbr, &left_m);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_unlit, &right_m);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        LNV_CHECK(f.alloc.alloc_count == before_allocs);

        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
        /* Left quad (PBR green stripe): G > R and G > B; right quad (Unlit warm core): R > G. */
        {
            uint32_t lx = 20u, ly = 32u, rx = 44u, ry = 32u;
            const uint8_t *lp = &px[(ly * 64u + lx) * 4u];
            const uint8_t *rp = &px[(ry * 64u + rx) * 4u];
            LNV_CHECK(lp[1] > 80u && lp[1] > lp[0] && lp[1] > lp[2]);
            LNV_CHECK(rp[0] > 120u && rp[0] > rp[1]);
        }

        /* Destroying custom shader must make subsequent draw with mat_unlit fail with LNV_ERR_STALE_HANDLE. */
        lnv_r3d_shader_destroy(f.r3d, sh_unlit);
        {
            LnvR3dFrame *frame = NULL;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat_unlit, &right_m);
            LNV_CHECK(lnv_r3d_frame_error(frame) == LNV_ERR_STALE_HANDLE);
            LNV_CHECK(lnv_r3d_end(f.r3d, frame, NULL) == LNV_ERR_STALE_HANDLE);
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }

        lnv_r3d_material_destroy(f.r3d, mat_unlit);
        lnv_r3d_material_destroy(f.r3d, mat_pbr);
        lnv_r3d_shader_destroy(f.r3d, sh_pbr);
        lnv_r3d_mesh_destroy(f.r3d, quad);
        lnv_gpu_texture_destroy(f.dev, tex0);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* ==== 17. Batch 3 PR F regressions (31#2, #4, #6, #7, #10, #11, #14) ========================= */
static LnvR3dMesh r3d_make_cube_mesh_(LnvRender3D *r3d)
{
    static const LnvVec3 k_pos[24] = {
        {-0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f},
        { 0.5f,-0.5f,-0.5f}, {-0.5f,-0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f},
        { 0.5f,-0.5f, 0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f, 0.5f,-0.5f}, { 0.5f, 0.5f, 0.5f},
        {-0.5f,-0.5f,-0.5f}, {-0.5f,-0.5f, 0.5f}, {-0.5f, 0.5f, 0.5f}, {-0.5f, 0.5f,-0.5f},
        {-0.5f, 0.5f, 0.5f}, { 0.5f, 0.5f, 0.5f}, { 0.5f, 0.5f,-0.5f}, {-0.5f, 0.5f,-0.5f},
        {-0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f,-0.5f}, { 0.5f,-0.5f, 0.5f}, {-0.5f,-0.5f, 0.5f},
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
    uint32_t fi;
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};
    for (fi = 0u; fi < 6u; ++fi) {
        uint16_t b = (uint16_t)(fi * 4u);
        idx[fi * 6u + 0u] = (uint16_t)(b + 0u);
        idx[fi * 6u + 1u] = (uint16_t)(b + 1u);
        idx[fi * 6u + 2u] = (uint16_t)(b + 2u);
        idx[fi * 6u + 3u] = (uint16_t)(b + 0u);
        idx[fi * 6u + 4u] = (uint16_t)(b + 2u);
        idx[fi * 6u + 5u] = (uint16_t)(b + 3u);
    }
    md.vertex_count = 24u;
    md.positions = k_pos;
    md.normals = k_norm;
    md.uv0 = k_uv;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = 36u;
    if (lnv_r3d_mesh_create(r3d, &md, &mesh) != LNV_OK) return mesh;
    return mesh;
}

static void test_r3d_batch3_fixes(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dMesh cube = {0}, floor_m = {0};
    LnvR3dMaterial floor_mat = {0}, caster_mat = {0}, uv_mat = {0}, norm_mat = {0};
    LnvR3dMaterialDesc md;
    LnvGpuTexture rt = {0}, uv_tex = {0}, norm_tex = {0};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuSampler smp = {0};
    LnvGpuSamplerDesc sd;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvR3dStats stats = lnv_r3d_stats_init();
    uint8_t px[64u * 64u * 4u];

    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));

    /* 31#10: reject non-finite submesh bounds at mesh creation. */
    {
        static const LnvVec3 k_pos[3] = {{0,0,0},{1,0,0},{0,1,0}};
        LnvR3dSubmesh sub;
        LnvR3dMeshDesc mdesc = lnv_r3d_mesh_desc_init();
        LnvR3dMesh bad_m = {0};
        memset(&sub, 0, sizeof(sub));
        sub.index_count = 3u;
        sub.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
        sub.bounds.min = lnv_vec3(NAN, 0.0f, 0.0f);
        sub.bounds.max = lnv_vec3(1.0f, 1.0f, 1.0f);
        mdesc.vertex_count = 3u;
        mdesc.positions = k_pos;
        mdesc.submeshes = &sub;
        mdesc.submesh_count = 1u;
        LNV_CHECK(lnv_r3d_mesh_create(f.r3d, &mdesc, &bad_m) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(bad_m.id == 0u);
    }

    /* 31#11 / 31#14: particle burst saturation + CPU tail batch clean draw. */
    {
        LnvR3dParticleDesc pd = lnv_r3d_particle_desc_init();
        LnvR3dParticleSystem ps = {0};
        pd.max_particles = 16u;
        pd.lifetime_min = 2.0f;
        pd.lifetime_max = 2.0f;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps) == LNV_OK);
        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps, 10u));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps, UINT32_MAX - 5u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps, 0.1f));
        lnv_r3d_particles_destroy(f.r3d, ps);
    }

    /* Create unit cube (no tangents for 31#4 check) and large floor quad at y=0. */
    cube = r3d_make_cube_mesh_(f.r3d);
    LNV_REQUIRE(cube.id != 0u);
    floor_m = r3d_make_quad_mesh_(f.r3d, 10.0f, 0u);
    rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);

    /* 31#2: off-frustum caster behind the camera must STILL cast shadow onto floor in front of camera. */
    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_PBR;
    md.base_color_factor.r = 0.85f; md.base_color_factor.g = 0.85f; md.base_color_factor.b = 0.85f;
    md.metallic_factor = 0.0f; md.roughness_factor = 0.8f;
    md.cast_shadows = false;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &floor_mat) == LNV_OK);
    md.cast_shadows = true;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &caster_mat) == LNV_OK);

    {
        LnvMat4 m_floor = lnv_mat4_mul(lnv_mat4_translate(lnv_vec3(0.0f, 0.0f, -2.0f)),
                                       lnv_mat4_from_quat(lnv_quat_from_axis_angle(lnv_vec3(1.0f, 0.0f, 0.0f), -1.5707963f)));
        LnvMat4 m_caster = lnv_mat4_translate(lnv_vec3(0.0f, 1.5f, 3.0f)); /* behind camera at z=1 */
        uint8_t px_noshad[64u * 64u * 4u];
        uint32_t dark_cnt = 0u, i;

        cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 2.0f, 1.0f), lnv_vec3(0.0f, 0.0f, -2.0f),
                                        lnv_vec3(0.0f, 1.0f, 0.0f));
        sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
        sun.direction = lnv_vec3_normalize(lnv_vec3(0.0f, -0.35f, -0.94f));
        sun.intensity = 3.0f;
        sun.cast_shadows = true;

        target.color_texture = rt;
        target.post.tone_map = LNV_R3D_TONEMAP_ACES;
        target.shadows.cascade_count = 3u;
        target.shadows.max_distance = 30.0f;

        /* Baseline without caster. */
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_add_light(frame, &sun);
        lnv_r3d_frame_draw_mesh(frame, floor_m, 0u, floor_mat, &m_floor);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_noshad);

        /* With caster strictly behind camera (culled from main view, kept for Pass 0 CSM). */
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_add_light(frame, &sun);
        lnv_r3d_frame_draw_mesh(frame, floor_m, 0u, floor_mat, &m_floor);
        lnv_r3d_frame_draw_mesh(frame, cube, 0u, caster_mat, &m_caster);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));
        LNV_CHECK_EQ_U64(stats.culled_items, 1u);
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
        for (i = 0u; i < 64u * 64u; ++i) {
            if ((int)px_noshad[i * 4u] - (int)px[i * 4u] > 25) dark_cnt++;
        }
        LNV_CHECK(dark_cnt > 20u);
    }

    /* 31#7: KHR_texture_transform rotation matches Khronos TextureTransformTest:
     * rotation = 0.3926991 rad, uv = (0.42095, 1.01627) -> ~(0.778, 0.778) (not (0.0, 1.1)). */
    {
        uint8_t quad_px[16u * 16u * 4u];
        uint32_t y, x;
        LnvR3dCamera ocam = lnv_r3d_camera_init();
        LnvMat4 id = lnv_mat4_identity();
        LnvR3dMesh uvq = {0};
        static const LnvVec3 qp[4] = {{-1,-1,0},{1,-1,0},{1,1,0},{-1,1,0}};
        static const LnvVec2 qu[4] = {
            {0.42095f, 1.01627f}, {0.42095f, 1.01627f}, {0.42095f, 1.01627f}, {0.42095f, 1.01627f}
        };
        static const uint16_t qi[6] = {0,1,2,0,2,3};
        LnvR3dMeshDesc qd = lnv_r3d_mesh_desc_init();
        for (y = 0u; y < 16u; ++y) {
            for (x = 0u; x < 16u; ++x) {
                bool hi = (x >= 10u && y >= 10u);
                quad_px[(y * 16u + x) * 4u + 0u] = hi ? 255u : 0u;
                quad_px[(y * 16u + x) * 4u + 1u] = hi ? 255u : 0u;
                quad_px[(y * 16u + x) * 4u + 2u] = 0u;
                quad_px[(y * 16u + x) * 4u + 3u] = 255u;
            }
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td); td.width = 16u; td.height = 16u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        init.data = quad_px; init.row_pitch = 64u;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &uv_tex) == LNV_OK);
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.min_filter = sd.mag_filter = sd.mip_filter = LNV_GPU_FILTER_NEAREST;
        sd.address_u = sd.address_v = sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
        LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &sd, &smp) == LNV_OK);

        qd.vertex_count = 4u; qd.positions = qp; qd.uv0 = qu;
        qd.index_format = LNV_R3D_INDEX_UINT16; qd.indices = qi; qd.index_count = 6u;
        LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &qd, &uvq) == LNV_OK);

        md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_UNLIT;
        md.base_color_tex.texture = uv_tex;
        md.base_color_tex.sampler = smp;
        md.base_color_tex.transform.scale = lnv_vec2(1.0f, 1.0f);
        md.base_color_tex.transform.rotation = 0.3926991f;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &uv_mat) == LNV_OK);

        ocam.view = lnv_r3d_mat4_look_at(lnv_vec3(0,0,2), lnv_vec3(0,0,0), lnv_vec3(0,1,0));
        target.shadows = (LnvR3dShadowConfig){0};
        target.post.tone_map = LNV_R3D_TONEMAP_NONE;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &ocam, &frame) == LNV_OK);
        lnv_r3d_frame_draw_mesh(frame, uvq, 0u, uv_mat, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
        /* (0.778, 0.778) lands in texel (12, 12) which is yellow (255,255,0). */
        LNV_CHECK(px[(32u * 64u + 32u) * 4u + 0u] > 200u && px[(32u * 64u + 32u) * 4u + 1u] > 200u);
        lnv_r3d_mesh_destroy(f.r3d, uvq);
    }

    /* 31#4: normal-mapped cube without tangents (+X face collinear with default tangent (1,0,0)) + Bloom must not produce NaN black pixels. */
    {
        uint8_t flat_n[4] = {128u, 128u, 255u, 255u};
        LnvR3dCamera ncam = lnv_r3d_camera_init();
        LnvMat4 id = lnv_mat4_identity();
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td); td.width = 1u; td.height = 1u;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        init.data = flat_n; init.row_pitch = 4u;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &norm_tex) == LNV_OK);
        md = lnv_r3d_material_desc_init();
        md.kind = LNV_R3D_MATERIAL_PBR;
        md.base_color_factor.r = 0.8f; md.base_color_factor.g = 0.4f; md.base_color_factor.b = 0.2f;
        md.normal_tex.texture = norm_tex;
        md.normal_tex.sampler = smp;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &norm_mat) == LNV_OK);

        ncam.view = lnv_r3d_mat4_look_at(lnv_vec3(2.5f, 0.0f, 0.0f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
        sun.direction = lnv_vec3(-1.0f, 0.0f, 0.0f);
        sun.cast_shadows = false;
        target.post.bloom_enabled = true;
        target.post.tone_map = LNV_R3D_TONEMAP_ACES;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &ncam, &frame) == LNV_OK);
        lnv_r3d_frame_add_light(frame, &sun);
        lnv_r3d_frame_draw_mesh(frame, cube, 0u, norm_mat, &id);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
        LNV_CHECK(px[(32u * 64u + 32u) * 4u + 0u] > 100u);
    }

    lnv_r3d_material_destroy(f.r3d, norm_mat);
    lnv_r3d_material_destroy(f.r3d, uv_mat);
    lnv_r3d_material_destroy(f.r3d, caster_mat);
    lnv_r3d_material_destroy(f.r3d, floor_mat);
    lnv_gpu_sampler_destroy(f.dev, smp);
    lnv_gpu_texture_destroy(f.dev, norm_tex);
    lnv_gpu_texture_destroy(f.dev, uv_tex);
    lnv_gpu_texture_destroy(f.dev, rt);
    lnv_r3d_mesh_destroy(f.r3d, floor_m);
    lnv_r3d_mesh_destroy(f.r3d, cube);
    r3d_fx_destroy_(&f);
}

static void test_r3d_pr330_shadow_only_budget_and_no_light(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    R3dFx_ f;
    LnvR3dDesc rd = lnv_r3d_desc_init();
    LnvR3dMesh cube = {0};
    LnvR3dMaterial mat_opaque = {0}, mat_blend = {0};
    LnvR3dMaterialDesc md;
    LnvGpuTexture rt = {0};
    LnvR3dCamera cam = r3d_front_camera_(4.0f);
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dLight sun = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvR3dStats stats = lnv_r3d_stats_init();
    LnvMat4 vis_m = lnv_mat4_identity();
    uint32_t i;
    uint8_t px[64u * 64u * 4u];

    rd.max_draw_items = 8u;
    (void)primary;
    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, &rd));
    cube = r3d_make_cube_mesh_(f.r3d);
    rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);

    md = lnv_r3d_material_desc_init();
    md.kind = LNV_R3D_MATERIAL_UNLIT;
    md.base_color_factor.r = 0.2f; md.base_color_factor.g = 0.9f; md.base_color_factor.b = 0.3f;
    md.cast_shadows = true;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_opaque) == LNV_OK);
    md.alpha_mode = LNV_R3D_ALPHA_BLEND;
    md.base_color_factor.a = 0.5f;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat_blend) == LNV_OK);

    target.color_texture = rt;
    target.clear_color.r = 0.0f; target.clear_color.g = 0.0f; target.clear_color.b = 0.0f; target.clear_color.a = 1.0f;
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    /* 1. max_draw_items = 8: 1 visible + 20 off-frustum casters + 4 off-frustum blended must succeed. */
    sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    sun.direction = lnv_vec3(0.0f, -1.0f, 0.0f);
    sun.intensity = 2.0f;
    sun.cast_shadows = true;
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &sun);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_opaque, &vis_m);
    for (i = 0u; i < 4u; ++i) {
        LnvMat4 off = lnv_mat4_translate(lnv_vec3(80.0f + (float)i * 4.0f, 0.0f, 20.0f));
        lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_blend, &off);
    }
    for (i = 0u; i < 20u; ++i) {
        LnvMat4 off = lnv_mat4_translate(lnv_vec3(40.0f + (float)i * 4.0f, 0.0f, 20.0f));
        lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_opaque, &off);
    }
    LNV_CHECK_OK(lnv_r3d_frame_error(frame));
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
    LNV_CHECK(px[(32u * 64u + 32u) * 4u + 1u] > 180u);

    /* 2. Frame with NO shadow-casting light: off-frustum casters must produce zero draws. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_opaque, &vis_m);
    for (i = 0u; i < 10u; ++i) {
        LnvMat4 off = lnv_mat4_translate(lnv_vec3(40.0f + (float)i * 4.0f, 0.0f, 20.0f));
        lnv_r3d_frame_draw_mesh(frame, cube, 0u, mat_opaque, &off);
    }
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_r3d_stats(f.r3d, &stats));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(stats.draw_calls, 1u);

    lnv_r3d_material_destroy(f.r3d, mat_blend);
    lnv_r3d_material_destroy(f.r3d, mat_opaque);
    lnv_r3d_mesh_destroy(f.r3d, cube);
    lnv_gpu_texture_destroy(f.dev, rt);
    r3d_fx_destroy_(&f);
}

/* KI-298 regression: same-frame burst()+step(dt) must integrate dt identically on GPU compute and CPU paths. */
static void test_r3d_particles_same_frame_burst_step_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;

    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.0f);
        LnvR3dTarget tgt = lnv_r3d_target_init();
        LnvMat4 ident = lnv_mat4_identity();
        uint8_t px_gpu[64u * 64u * 4u];
        uint8_t px_cpu[64u * 64u * 4u];
        uint32_t left_gpu = 0u, right_gpu = 0u, left_cpu = 0u, right_cpu = 0u;
        uint32_t max_diff = 0u, i;

        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
        if (!caps.gpu_particles_compute) {
            r3d_fx_destroy_(&f);
            continue;
        }
        ran++;

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt.color_texture = rt;
        tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;

        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 16u;
        pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
        pd.emit_rate = 0.0f;
        pd.lifetime_min = 1.0f;
        pd.lifetime_max = 1.0f;
        pd.size_start = 0.7f;
        pd.size_end = 0.35f;
        pd.color_start.r = 1.0f; pd.color_start.g = 0.2f; pd.color_start.b = 0.1f; pd.color_start.a = 1.0f;
        pd.color_end.r = 0.1f; pd.color_end.g = 1.0f; pd.color_end.b = 0.2f; pd.color_end.a = 1.0f;
        pd.gravity = lnv_vec3(0.0f, -0.5f, 0.0f);
        pd.initial_velocity_min = lnv_vec3(2.2f, 0.4f, 0.0f);
        pd.initial_velocity_max = lnv_vec3(2.2f, 0.4f, 0.0f);

        pd.prefer_gpu_compute = true;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_gpu) == LNV_OK);
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_cpu) == LNV_OK);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_gpu, 8u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_gpu, 0.45f));
        {
            LnvR3dFrame *frame = NULL;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_particles(frame, ps_gpu, &ident);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_gpu);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_cpu, 8u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_cpu, 0.45f));
        {
            LnvR3dFrame *frame = NULL;
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
            lnv_r3d_frame_draw_particles(frame, ps_cpu, &ident);
            LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        r3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_cpu);

        for (i = 0u; i < 64u * 64u; ++i) {
            uint32_t x = i % 64u;
            uint32_t cg = (uint32_t)px_gpu[i * 4u + 0u] + (uint32_t)px_gpu[i * 4u + 1u];
            uint32_t cc = (uint32_t)px_cpu[i * 4u + 0u] + (uint32_t)px_cpu[i * 4u + 1u];
            uint32_t c;
            if (x < 32u) { left_gpu += cg; left_cpu += cc; }
            else         { right_gpu += cg; right_cpu += cc; }
            for (c = 0u; c < 4u; ++c) {
                int d = (int)px_gpu[i * 4u + c] - (int)px_cpu[i * 4u + c];
                uint32_t ad = (uint32_t)(d < 0 ? -d : d);
                if (ad > max_diff) max_diff = ad;
            }
        }
        LNV_CHECK(right_gpu > left_gpu + 4000u);
        LNV_CHECK(right_cpu > left_cpu + 4000u);
        LNV_CHECK(max_diff <= 2u);

        lnv_r3d_particles_destroy(f.r3d, ps_cpu);
        lnv_r3d_particles_destroy(f.r3d, ps_gpu);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

static uint32_t r3d_max_rgba_diff_(const uint8_t *a, const uint8_t *b, uint32_t pixels)
{
    uint32_t i, max_d = 0u;
    for (i = 0u; i < pixels * 4u; ++i) {
        int d = (int)a[i] - (int)b[i];
        uint32_t ad = (uint32_t)(d < 0 ? -d : d);
        if (ad > max_d) max_d = ad;
    }
    return max_d;
}

static void r3d_part_draw_read_(R3dFx_ *f, LnvGpuTexture rt, const LnvR3dTarget *tgt,
                                const LnvR3dCamera *cam, LnvR3dParticleSystem ps, uint8_t *out_px)
{
    LnvMat4 ident = lnv_mat4_identity();
    LnvR3dFrame *frame = NULL;
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f->r3d, tgt, cam, &frame) == LNV_OK);
    lnv_r3d_frame_draw_particles(frame, ps, &ident);
    LNV_CHECK_OK(lnv_r3d_end(f->r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    r3d_readback_rgba8_(f->dev, rt, 64u, 64u, out_px);
}

/* KI-298 rev: step()+burst() must leave newly spawned particles at the origin on both paths. */
static void test_r3d_particles_step_then_burst_origin_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.0f);
        LnvR3dTarget tgt = lnv_r3d_target_init();
        uint8_t px_gpu[64u * 64u * 4u], px_cpu[64u * 64u * 4u];
        uint32_t left_g = 0u, right_g = 0u, i;

        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
        if (!caps.gpu_particles_compute) { r3d_fx_destroy_(&f); continue; }
        ran++;

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt.color_texture = rt;
        tgt.clear_color.a = 1.0f;

        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 16u;
        pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
        pd.lifetime_min = 1.0f; pd.lifetime_max = 1.0f;
        pd.size_start = 0.7f; pd.size_end = 0.35f;
        pd.color_start.r = 1.0f; pd.color_start.g = 0.3f; pd.color_start.b = 0.1f; pd.color_start.a = 1.0f;
        pd.color_end.r = 0.1f; pd.color_end.g = 1.0f; pd.color_end.b = 0.2f; pd.color_end.a = 1.0f;
        pd.initial_velocity_min = lnv_vec3(2.2f, 0.0f, 0.0f);
        pd.initial_velocity_max = lnv_vec3(2.2f, 0.0f, 0.0f);

        pd.prefer_gpu_compute = true;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_gpu) == LNV_OK);
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_cpu) == LNV_OK);

        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_gpu, 0.45f));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_gpu, 8u));
        r3d_part_draw_read_(&f, rt, &tgt, &cam, ps_gpu, px_gpu);

        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_cpu, 0.45f));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_cpu, 8u));
        r3d_part_draw_read_(&f, rt, &tgt, &cam, ps_cpu, px_cpu);

        for (i = 0u; i < 64u * 64u; ++i) {
            uint32_t c = (uint32_t)px_gpu[i * 4u] + (uint32_t)px_gpu[i * 4u + 1u];
            if ((i % 64u) < 32u) left_g += c; else right_g += c;
        }
        /* Particles remain centered at origin (symmetric left/right), matching CPU. */
        LNV_CHECK(left_g > 2000u && right_g > 2000u);
        LNV_CHECK(left_g > right_g / 2u && right_g > left_g / 2u);
        LNV_CHECK(r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u) <= 2u);

        lnv_r3d_particles_destroy(f.r3d, ps_cpu);
        lnv_r3d_particles_destroy(f.r3d, ps_gpu);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* KI-298 rev: emit_rate > 0 across 3 consecutive step() frames must match CPU frame-by-frame. */
static void test_r3d_particles_emit_rate_three_frames_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.0f);
        LnvR3dTarget tgt = lnv_r3d_target_init();
        uint8_t px_gpu[64u * 64u * 4u], px_cpu[64u * 64u * 4u];
        uint32_t fr;

        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
        if (!caps.gpu_particles_compute) { r3d_fx_destroy_(&f); continue; }
        ran++;

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt.color_texture = rt;
        tgt.clear_color.a = 1.0f;

        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 32u;
        pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
        pd.emit_rate = 10.0f;
        pd.lifetime_min = 2.0f; pd.lifetime_max = 2.0f;
        pd.size_start = 0.6f; pd.size_end = 0.25f;
        pd.color_start.r = 1.0f; pd.color_start.g = 0.35f; pd.color_start.b = 0.1f; pd.color_start.a = 1.0f;
        pd.color_end.r = 0.1f; pd.color_end.g = 0.9f; pd.color_end.b = 0.3f; pd.color_end.a = 1.0f;
        pd.gravity = lnv_vec3(0.0f, -0.4f, 0.0f);
        pd.initial_velocity_min = lnv_vec3(1.8f, 0.3f, 0.0f);
        pd.initial_velocity_max = lnv_vec3(1.8f, 0.3f, 0.0f);

        pd.prefer_gpu_compute = true;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_gpu) == LNV_OK);
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_cpu) == LNV_OK);

        for (fr = 0u; fr < 3u; ++fr) {
            LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_gpu, 0.25f));
            r3d_part_draw_read_(&f, rt, &tgt, &cam, ps_gpu, px_gpu);
            LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_cpu, 0.25f));
            r3d_part_draw_read_(&f, rt, &tgt, &cam, ps_cpu, px_cpu);
            LNV_CHECK(r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u) <= 2u);
        }

        lnv_r3d_particles_destroy(f.r3d, ps_cpu);
        lnv_r3d_particles_destroy(f.r3d, ps_gpu);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* KI-298 rev: burst -> step -> burst -> step in one frame must match CPU per batch. */
static void test_r3d_particles_interleaved_burst_step_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.0f);
        LnvR3dTarget tgt = lnv_r3d_target_init();
        uint8_t px_gpu[64u * 64u * 4u], px_cpu[64u * 64u * 4u];

        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
        if (!caps.gpu_particles_compute) { r3d_fx_destroy_(&f); continue; }
        ran++;

        rt = r3d_make_rt_(f.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt.color_texture = rt;
        tgt.clear_color.a = 1.0f;

        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 32u;
        pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
        pd.lifetime_min = 2.0f; pd.lifetime_max = 2.0f;
        pd.size_start = 0.55f; pd.size_end = 0.25f;
        pd.color_start.r = 1.0f; pd.color_start.g = 0.3f; pd.color_start.b = 0.1f; pd.color_start.a = 1.0f;
        pd.color_end.r = 0.2f; pd.color_end.g = 0.9f; pd.color_end.b = 1.0f; pd.color_end.a = 1.0f;
        /* Zero gravity isolates exact per-batch dt_after matching (multiple non-zero gravity steps in
         * one frame fold into a single Euler integration on GPU, differing by g*dt1*dt2). */
        pd.gravity = lnv_vec3(0.0f, 0.0f, 0.0f);
        pd.initial_velocity_min = lnv_vec3(2.0f, 0.4f, 0.0f);
        pd.initial_velocity_max = lnv_vec3(2.0f, 0.4f, 0.0f);

        pd.prefer_gpu_compute = true;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_gpu) == LNV_OK);
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f.r3d, &pd, &ps_cpu) == LNV_OK);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_gpu, 4u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_gpu, 0.25f));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_gpu, 4u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_gpu, 0.20f));
        r3d_part_draw_read_(&f, rt, &tgt, &cam, ps_gpu, px_gpu);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_cpu, 4u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_cpu, 0.25f));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f.r3d, ps_cpu, 4u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f.r3d, ps_cpu, 0.20f));
        r3d_part_draw_read_(&f, rt, &tgt, &cam, ps_cpu, px_cpu);

        {
            uint32_t md = r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u);
            if (md > 2u) {
                fprintf(stderr, "interleaved backend=%u max_diff=%u\n", (unsigned)backends[b], (unsigned)md);
            }
            LNV_CHECK(md <= 2u);
        }

        lnv_r3d_particles_destroy(f.r3d, ps_cpu);
        lnv_r3d_particles_destroy(f.r3d, ps_gpu);
        lnv_gpu_texture_destroy(f.dev, rt);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* KI-298 rev: random velocity (min != max) with burst+step must match CPU via shared slot-hash RNG. */
static void test_r3d_particles_random_velocity_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f_gpu, f_cpu;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt_g, rt_c;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.2f);
        LnvR3dTarget tgt_g = lnv_r3d_target_init(), tgt_c = lnv_r3d_target_init();
        uint8_t px_gpu[64u * 64u * 4u], px_cpu[64u * 64u * 4u];

        if (!r3d_fx_init_(&f_gpu, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f_gpu.r3d, &caps));
        if (!caps.gpu_particles_compute) { r3d_fx_destroy_(&f_gpu); continue; }
        LNV_REQUIRE(r3d_fx_init_(&f_cpu, backends[b], NULL));
        ran++;

        rt_g = r3d_make_rt_(f_gpu.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        rt_c = r3d_make_rt_(f_cpu.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt_g.color_texture = rt_g; tgt_g.clear_color.a = 1.0f;
        tgt_c.color_texture = rt_c; tgt_c.clear_color.a = 1.0f;

        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 48u;
        pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
        pd.lifetime_min = 0.9f; pd.lifetime_max = 2.1f;
        pd.size_start = 0.55f; pd.size_end = 0.25f;
        pd.color_start.r = 1.0f; pd.color_start.g = 0.45f; pd.color_start.b = 0.15f; pd.color_start.a = 1.0f;
        pd.color_end.r = 0.15f; pd.color_end.g = 0.75f; pd.color_end.b = 1.0f; pd.color_end.a = 0.0f;
        pd.gravity = lnv_vec3(0.0f, 0.4f, 0.0f);
        pd.initial_velocity_min = lnv_vec3(-0.8f, 0.4f, -0.2f);
        pd.initial_velocity_max = lnv_vec3(0.8f, 1.6f, 0.2f);

        /* Separate Render3D instances ensure both systems receive the same first handle and RNG seed. */
        pd.prefer_gpu_compute = true;
        LNV_REQUIRE(lnv_r3d_particles_create(f_gpu.r3d, &pd, &ps_gpu) == LNV_OK);
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f_cpu.r3d, &pd, &ps_cpu) == LNV_OK);
        LNV_CHECK_EQ_U64(ps_gpu.id, ps_cpu.id);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, 24u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_gpu.r3d, ps_gpu, 0.35f));
        r3d_part_draw_read_(&f_gpu, rt_g, &tgt_g, &cam, ps_gpu, px_gpu);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f_cpu.r3d, ps_cpu, 24u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, 0.35f));
        r3d_part_draw_read_(&f_cpu, rt_c, &tgt_c, &cam, ps_cpu, px_cpu);

        LNV_CHECK(r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u) <= 2u);

        /* Also exercise >8 batches merge path without crashing or failing. */
        {
            uint32_t k;
            for (k = 0u; k < 10u; ++k) {
                LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, 1u));
                LNV_CHECK_OK(lnv_r3d_particles_step(f_gpu.r3d, ps_gpu, 0.01f));
            }
            r3d_part_draw_read_(&f_gpu, rt_g, &tgt_g, &cam, ps_gpu, px_gpu);
        }

        lnv_r3d_particles_destroy(f_cpu.r3d, ps_cpu);
        lnv_r3d_particles_destroy(f_gpu.r3d, ps_gpu);
        lnv_gpu_texture_destroy(f_cpu.dev, rt_c);
        lnv_gpu_texture_destroy(f_gpu.dev, rt_g);
        r3d_fx_destroy_(&f_cpu);
        r3d_fx_destroy_(&f_gpu);
    }
    LNV_CHECK(ran > 0u);
}

/* PR #358 follow-up: skipping draw for 2 frames keeps CPU cpu_spawn_seeded aligned with GPU dispatch. */
static void test_r3d_particles_skip_draw_two_frames_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f_gpu, f_cpu;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt_g, rt_c;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.2f);
        LnvR3dTarget tgt_g = lnv_r3d_target_init(), tgt_c = lnv_r3d_target_init();
        uint8_t px_gpu[64u * 64u * 4u], px_cpu[64u * 64u * 4u];

        if (!r3d_fx_init_(&f_gpu, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f_gpu.r3d, &caps));
        if (!caps.gpu_particles_compute) { r3d_fx_destroy_(&f_gpu); continue; }
        LNV_REQUIRE(r3d_fx_init_(&f_cpu, backends[b], NULL));
        ran++;

        rt_g = r3d_make_rt_(f_gpu.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        rt_c = r3d_make_rt_(f_cpu.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt_g.color_texture = rt_g; tgt_g.clear_color.a = 1.0f;
        tgt_c.color_texture = rt_c; tgt_c.clear_color.a = 1.0f;

        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 48u;
        pd.blend = LNV_R3D_PARTICLE_BLEND_ADDITIVE;
        pd.lifetime_min = 1.0f; pd.lifetime_max = 2.2f;
        pd.size_start = 0.55f; pd.size_end = 0.25f;
        pd.color_start.r = 1.0f; pd.color_start.g = 0.45f; pd.color_start.b = 0.15f; pd.color_start.a = 1.0f;
        pd.color_end.r = 0.15f; pd.color_end.g = 0.75f; pd.color_end.b = 1.0f; pd.color_end.a = 0.0f;
        /* Zero gravity isolates RNG/spawn-seed parity across skipped-draw frames. */
        pd.gravity = lnv_vec3(0.0f, 0.0f, 0.0f);
        pd.initial_velocity_min = lnv_vec3(-0.9f, -0.5f, -0.2f);
        pd.initial_velocity_max = lnv_vec3(0.9f, 1.4f, 0.2f);

        pd.prefer_gpu_compute = true;
        LNV_REQUIRE(lnv_r3d_particles_create(f_gpu.r3d, &pd, &ps_gpu) == LNV_OK);
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f_cpu.r3d, &pd, &ps_cpu) == LNV_OK);
        LNV_CHECK_EQ_U64(ps_gpu.id, ps_cpu.id);

        /* Two frames of burst+step with draw skipped, then draw on frame 3. */
        LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, 8u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_gpu.r3d, ps_gpu, 0.10f));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, 8u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_gpu.r3d, ps_gpu, 0.15f));
        r3d_part_draw_read_(&f_gpu, rt_g, &tgt_g, &cam, ps_gpu, px_gpu);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f_cpu.r3d, ps_cpu, 8u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, 0.10f));
        LNV_CHECK_OK(lnv_r3d_particles_burst(f_cpu.r3d, ps_cpu, 8u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, 0.15f));
        r3d_part_draw_read_(&f_cpu, rt_c, &tgt_c, &cam, ps_cpu, px_cpu);
        LNV_CHECK(r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u) <= 2u);

        /* Frame 4 verifies cpu_spawn_seeded reset during frame 3's dispatch_pending_. */
        LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, 6u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_gpu.r3d, ps_gpu, 0.12f));
        r3d_part_draw_read_(&f_gpu, rt_g, &tgt_g, &cam, ps_gpu, px_gpu);

        LNV_CHECK_OK(lnv_r3d_particles_burst(f_cpu.r3d, ps_cpu, 6u));
        LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, 0.12f));
        r3d_part_draw_read_(&f_cpu, rt_c, &tgt_c, &cam, ps_cpu, px_cpu);
        LNV_CHECK(r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u) <= 2u);

        lnv_r3d_particles_destroy(f_cpu.r3d, ps_cpu);
        lnv_r3d_particles_destroy(f_gpu.r3d, ps_gpu);
        lnv_gpu_texture_destroy(f_cpu.dev, rt_c);
        lnv_gpu_texture_destroy(f_gpu.dev, rt_g);
        r3d_fx_destroy_(&f_cpu);
        r3d_fx_destroy_(&f_gpu);
    }
    LNV_CHECK(ran > 0u);
}

/* Batch 4 (40#12, 40#13 part 2): emit_rate*dt overflow never sticks emit_accum at NaN;
 * same-frame burst(max) -> step(lifetime_max) -> burst(max) matches between CPU and GPU. */
static void test_r3d_b4_particles_emit_inf_and_cpu_gpu_cap_parity(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t b, ran = 0u;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f_gpu, f_cpu;
        LnvR3dCaps caps = lnv_r3d_caps_init();
        LnvGpuTexture rt_g, rt_c;
        LnvR3dParticleDesc pd;
        LnvR3dParticleSystem ps_gpu = {0}, ps_cpu = {0};
        LnvR3dCamera cam = r3d_front_camera_(4.2f);
        LnvR3dTarget tgt_g = lnv_r3d_target_init(), tgt_c = lnv_r3d_target_init();
        uint8_t px_gpu[64u * 64u * 4u], px_cpu[64u * 64u * 4u];
        uint32_t i;
        bool any_nonzero = false;

        if (!r3d_fx_init_(&f_gpu, backends[b], NULL)) continue;
        LNV_CHECK_OK(lnv_r3d_caps(f_gpu.r3d, &caps));
        LNV_REQUIRE(r3d_fx_init_(&f_cpu, backends[b], NULL));
        ran++;

        rt_g = r3d_make_rt_(f_gpu.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        rt_c = r3d_make_rt_(f_cpu.dev, 64u, 64u, LNV_GPU_FORMAT_RGBA8_UNORM);
        tgt_g.color_texture = rt_g; tgt_g.clear_color.a = 1.0f;
        tgt_c.color_texture = rt_c; tgt_c.clear_color.a = 1.0f;

        /* 40#12: overflow in emit_rate * dt_sec must still emit on subsequent step. */
        pd = lnv_r3d_particle_desc_init();
        pd.max_particles = 16u;
        pd.emit_rate = 1e35f;
        pd.lifetime_min = 1.0f; pd.lifetime_max = 1.0f;
        pd.size_start = 1.5f; pd.size_end = 1.5f;
        pd.color_start.r = 1.0f; pd.color_start.g = 1.0f; pd.color_start.b = 1.0f; pd.color_start.a = 1.0f;
        pd.color_end = pd.color_start;
        pd.prefer_gpu_compute = false;
        LNV_REQUIRE(lnv_r3d_particles_create(f_cpu.r3d, &pd, &ps_cpu) == LNV_OK);
        LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, 1e5f));
        /* Draw once to reset the per-frame spawn cap, then advance past the 1s lifetime of batch 1.
         * Before the fix, emit_accum became NaN (inf - inf) so batch 2 emitted zero particles. */
        r3d_part_draw_read_(&f_cpu, rt_c, &tgt_c, &cam, ps_cpu, px_cpu);
        LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, 2.0f));
        r3d_part_draw_read_(&f_cpu, rt_c, &tgt_c, &cam, ps_cpu, px_cpu);
        for (i = 0u; i < 64u * 64u; ++i) {
            if (px_cpu[i * 4u + 0u] > 10u || px_cpu[i * 4u + 1u] > 10u || px_cpu[i * 4u + 2u] > 10u) {
                any_nonzero = true;
                break;
            }
        }
        LNV_CHECK(any_nonzero);
        lnv_r3d_particles_destroy(f_cpu.r3d, ps_cpu);

        /* 40#13 part 2: same-frame burst(max) -> step(lifetime_max) -> burst(max) leaves 0 alive on both. */
        if (caps.gpu_particles_compute) {
            pd = lnv_r3d_particle_desc_init();
            pd.max_particles = 16u;
            pd.lifetime_min = 0.5f; pd.lifetime_max = 0.5f;
            pd.size_start = 1.5f; pd.size_end = 1.5f;
            pd.color_start.r = 1.0f; pd.color_start.g = 0.5f; pd.color_start.b = 0.2f; pd.color_start.a = 1.0f;
            pd.color_end = pd.color_start;
            pd.prefer_gpu_compute = true;
            LNV_REQUIRE(lnv_r3d_particles_create(f_gpu.r3d, &pd, &ps_gpu) == LNV_OK);
            pd.prefer_gpu_compute = false;
            LNV_REQUIRE(lnv_r3d_particles_create(f_cpu.r3d, &pd, &ps_cpu) == LNV_OK);

            LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, pd.max_particles));
            LNV_CHECK_OK(lnv_r3d_particles_step(f_gpu.r3d, ps_gpu, pd.lifetime_max));
            LNV_CHECK_OK(lnv_r3d_particles_burst(f_gpu.r3d, ps_gpu, pd.max_particles));
            r3d_part_draw_read_(&f_gpu, rt_g, &tgt_g, &cam, ps_gpu, px_gpu);

            LNV_CHECK_OK(lnv_r3d_particles_burst(f_cpu.r3d, ps_cpu, pd.max_particles));
            LNV_CHECK_OK(lnv_r3d_particles_step(f_cpu.r3d, ps_cpu, pd.lifetime_max));
            LNV_CHECK_OK(lnv_r3d_particles_burst(f_cpu.r3d, ps_cpu, pd.max_particles));
            r3d_part_draw_read_(&f_cpu, rt_c, &tgt_c, &cam, ps_cpu, px_cpu);

            LNV_CHECK(r3d_max_rgba_diff_(px_gpu, px_cpu, 64u * 64u) <= 2u);
            for (i = 0u; i < 64u * 64u; ++i) {
                LNV_CHECK(px_cpu[i * 4u + 0u] <= 2u && px_cpu[i * 4u + 1u] <= 2u && px_cpu[i * 4u + 2u] <= 2u);
            }
            lnv_r3d_particles_destroy(f_cpu.r3d, ps_cpu);
            lnv_r3d_particles_destroy(f_gpu.r3d, ps_gpu);
        }

        lnv_gpu_texture_destroy(f_cpu.dev, rt_c);
        lnv_gpu_texture_destroy(f_gpu.dev, rt_g);
        r3d_fx_destroy_(&f_cpu);
        r3d_fx_destroy_(&f_gpu);
    }
    LNV_CHECK(ran > 0u);
}

/* RFC-0055 section 4.5: in half floats with the curve of sRGB the picture is that of eight bits, for every tone map and with FXAA, and so
 * is what the clear colour fills beside the viewport. */
static float r3d_from_half_(uint16_t h)
{
    int e = (h >> 10) & 31, m = h & 1023;
    float v = e == 0 ? ldexpf((float)m, -24) : ldexpf((float)(m + 1024), e - 25);
    return (h & 0x8000u) != 0u ? -v : v;
}

static void r3d_readback_rgba16f_(LnvGpuDevice *dev, LnvGpuTexture rt, float *out, uint32_t w, uint32_t h)
{
    uint32_t pitch = ((w * 8u) + 255u) & ~255u, x, y;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTextureRegion reg;
    uint16_t *tmp = (uint16_t *)malloc((size_t)pitch * h);
    LNV_REQUIRE(tmp != NULL);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)pitch * h;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&reg, 0, sizeof(reg));
    reg.width = w;
    reg.height = h;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, pitch);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0u, tmp, (uint64_t)pitch * h));
    for (y = 0u; y < h; ++y) {
        for (x = 0u; x < w * 4u; ++x) out[(size_t)y * w * 4u + x] = r3d_from_half_(tmp[(size_t)y * (pitch / 2u) + x]);
    }
    lnv_gpu_buffer_destroy(dev, rb);
    free(tmp);
}

static void test_r3d_extended_target(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends), b;
    for (b = 0u; b < nb; ++b) {
        R3dFx_ f;
        LnvR3dMesh quad;
        LnvR3dMaterial mat = {0};
        LnvR3dMaterialDesc md = lnv_r3d_material_desc_init();
        LnvGpuTexture rt[2];
        LnvR3dCamera cam = r3d_front_camera_(3.0f);
        LnvR3dTarget target = lnv_r3d_target_init();
        LnvR3dFrame *frame = NULL;
        LnvMat4 id = lnv_mat4_identity();
        static uint8_t px[32u * 32u * 4u];
        static float wide[32u * 32u * 4u];
        uint32_t tm, i;
        if (!r3d_fx_init_(&f, backends[b], NULL)) continue;
        quad = r3d_make_quad_mesh_(f.r3d, 0.7f, 0u);
        md.kind = LNV_R3D_MATERIAL_UNLIT;
        md.base_color_factor.r = 0.8f;
        md.base_color_factor.g = 0.3f;
        md.base_color_factor.b = 0.02f;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &md, &mat) == LNV_OK);
        rt[0] = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
        rt[1] = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA16_FLOAT);
        target.viewport_px = lnv_rect(0.0f, 0.0f, 32.0f, 24.0f);
        target.clear_color.r = target.clear_color.g = 0.2f;
        target.clear_color.b = 0.6f;
        target.msaa_samples = 1u;
        for (tm = 0u; tm < 5u; ++tm) {
            float worst = 0.0f;
            uint32_t k;
            target.post.tone_map = tm < 4u ? tm : LNV_R3D_TONEMAP_NEUTRAL;
            target.post.anti_alias = tm < 4u ? LNV_R3D_AA_NONE : LNV_R3D_AA_FXAA;
            for (k = 0u; k < 2u; ++k) {
                target.color_texture = rt[k];
                target.encoding = k == 1u ? LNV_GPU_ENCODING_EXTENDED_SRGB : LNV_GPU_ENCODING_FROM_FORMAT;
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
                lnv_r3d_frame_draw_mesh(frame, quad, 0u, mat, &id);
                LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
            r3d_readback_rgba8_(f.dev, rt[0], 32u, 32u, px);
            r3d_readback_rgba16f_(f.dev, rt[1], wide, 32u, 32u);
            for (i = 0u; i < 32u * 32u * 4u; ++i) worst = lnv_maxf(worst, fabsf(wide[i] * 255.0f - (float)px[i]));
            if (!(worst < 1.0f)) {
                lnv_test_failf(__FILE__, __LINE__, "%s, tone map %u: %.2f steps apart", lnv_gpu_backend_name(backends[b]), (unsigned)tm,
                               (double)worst);
            }
            if (tm == LNV_R3D_TONEMAP_NONE) {
                const uint8_t *beside = px + (28u * 32u + 16u) * 4u;
                if (abs((int)beside[0] - 124) > 1 || abs((int)beside[2] - 203) > 1) {
                    lnv_test_failf(__FILE__, __LINE__, "0.2, 0.2, 0.6 beside the viewport became %u %u %u", (unsigned)beside[0],
                                   (unsigned)beside[1], (unsigned)beside[2]);
                }
            }
        }
        target.color_texture = rt[0];
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_ERR_INVALID_ARGUMENT);   /* of eight bits */
        target.color_texture = rt[1];
        target.encoding = 2u;
        LNV_CHECK(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        lnv_gpu_texture_destroy(f.dev, rt[0]);
        lnv_gpu_texture_destroy(f.dev, rt[1]);
        lnv_r3d_material_destroy(f.r3d, mat);
        lnv_r3d_mesh_destroy(f.r3d, quad);
        r3d_fx_destroy_(&f);
    }
}

/* ==== Targets of several sizes, and pictures that one can see through (RFC-0024 section 5.5) ===== */

/* What one picture is made of here: a triangle with an edge from corner to corner, that only gives light. */
typedef struct R3dClearFx_ {
    LnvR3dMesh mesh;
    LnvR3dMaterial mat;
    LnvR3dTarget target;
    LnvR3dCamera cam;
} R3dClearFx_;

static void r3d_clear_draw_(R3dFx_ *f, R3dClearFx_ *c, bool with_mesh)
{
    LnvR3dFrame *frame = NULL;
    LnvMat4 id = lnv_mat4_identity();
    LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f->r3d, &c->target, &c->cam, &frame) == LNV_OK);
    if (with_mesh) lnv_r3d_frame_draw_mesh(frame, c->mesh, 0u, c->mat, &id);
    LNV_CHECK_OK(lnv_r3d_end(f->r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
}

static void r3d_clear_init_(R3dFx_ *f, R3dClearFx_ *c, float size, LnvVec3 light)
{
    LnvVec3 pos[3];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMaterialDesc mat = lnv_r3d_material_desc_init();
    memset(c, 0, sizeof(*c));
    pos[0] = lnv_vec3(-size, -size, 0.0f);
    pos[1] = lnv_vec3(size, -size, 0.0f);
    pos[2] = lnv_vec3(size, size, 0.0f);
    md.vertex_count = 3u;
    md.positions = pos;
    LNV_REQUIRE(lnv_r3d_mesh_create(f->r3d, &md, &c->mesh) == LNV_OK);
    mat.base_color_factor.r = mat.base_color_factor.g = mat.base_color_factor.b = 0.0f;
    mat.emissive_factor = light;
    LNV_REQUIRE(lnv_r3d_material_create(f->r3d, &mat, &c->mat) == LNV_OK);
    c->target = lnv_r3d_target_init();
    memset(&c->target.clear_color, 0, sizeof(c->target.clear_color));
    c->cam = r3d_front_camera_(3.0f);
}

static void test_r3d_targets_of_several_sizes(void)
{
    static const uint32_t k_sizes[4] = {16u, 24u, 32u, 48u};
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    R3dFx_ f;
    R3dClearFx_ c;
    LnvGpuTexture rt[4];
    uint64_t made[4] = {0u, 0u, 0u, 0u};
    uint32_t i, round;

    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    r3d_clear_init_(&f, &c, 2.0f, lnv_vec3(0.5f, 0.5f, 0.5f));
    c.target.msaa_samples = 1u;
    c.target.post.bloom_enabled = true;
    c.target.post.anti_alias = LNV_R3D_AA_FXAA;
    for (i = 0u; i < 4u; ++i) rt[i] = r3d_make_rt_(f.dev, k_sizes[i], k_sizes[i], LNV_GPU_FORMAT_RGBA8_UNORM);

    /* Three views that are drawn in turn: each comes back to its own textures, the small ones too. */
    for (round = 0u; round < 3u; ++round) {
        for (i = 0u; i < 3u; ++i) {
            c.target.color_texture = rt[i];
            r3d_clear_draw_(&f, &c, true);
            LNV_CHECK_EQ_U64(f.r3d->rt.w, k_sizes[i]);
            LNV_CHECK_EQ_U64(f.r3d->rt.bloom_w, k_sizes[i] / 2u);
            if (round == 0u) made[i] = f.r3d->rt.hdr_color.id ^ f.r3d->rt.depth_tex.id ^ f.r3d->rt.bloom_b.id ^ f.r3d->rt.aa_ldr.id;
            LNV_CHECK_EQ_U64(f.r3d->rt.hdr_color.id ^ f.r3d->rt.depth_tex.id ^ f.r3d->rt.bloom_b.id ^ f.r3d->rt.aa_ldr.id, made[i]);
        }
    }
    /* A fourth takes the place of the one that has waited longest, which is that of 16. */
    f.r3d->parked[0].used_ns -= f.r3d->parked[0].w == 16u ? 1000000 : 0;
    f.r3d->parked[1].used_ns -= f.r3d->parked[1].w == 16u ? 1000000 : 0;
    c.target.color_texture = rt[3];
    r3d_clear_draw_(&f, &c, true);
    LNV_CHECK_EQ_U64(f.r3d->rt.w, 48u);
    LNV_CHECK_EQ_U64(f.r3d->parked[0].w + f.r3d->parked[1].w, 24u + 32u);

    /* What nobody has drawn for two seconds goes with the next frame. */
    for (i = 0u; i < LNV_R3D_PARKED_TARGETS_; ++i) {
        if (f.r3d->parked[i].w == 24u) f.r3d->parked[i].used_ns -= LNV_R3D_TARGETS_KEPT_NS_ + 1000000;
    }
    r3d_clear_draw_(&f, &c, true);
    LNV_CHECK_EQ_U64(f.r3d->rt.w, 48u);
    LNV_CHECK_EQ_U64(f.r3d->parked[0].w + f.r3d->parked[1].w, 32u);

    /* A view that lets go takes its size along, and the rest stays. The next frame makes it again. */
    lnv_r3d_release_targets_(f.r3d, 0u);
    LNV_CHECK_EQ_U64(f.r3d->rt.w, 48u);
    lnv_r3d_release_targets_(f.r3d, lnv_r3d_last_stamp_(f.r3d) - 1u); /* somebody else has drawn in it since */
    LNV_CHECK_EQ_U64(f.r3d->rt.w, 48u);
    lnv_r3d_release_targets_(f.r3d, lnv_r3d_last_stamp_(f.r3d));
    LNV_CHECK_EQ_U64(f.r3d->rt.w, 0u);
    LNV_CHECK_EQ_U64(f.r3d->rt.hdr_color.id, 0u);
    LNV_CHECK_EQ_U64(f.r3d->parked[0].w + f.r3d->parked[1].w, 32u);
    r3d_clear_draw_(&f, &c, true);
    LNV_CHECK_EQ_U64(f.r3d->rt.w, 48u);

    for (i = 0u; i < 4u; ++i) lnv_gpu_texture_destroy(f.dev, rt[i]);
    r3d_fx_destroy_(&f);
}

static float r3d_u8_linear_(uint8_t v) { return lnv_srgb_to_linear((float)v / 255.0f); }

static void r3d_see_through_on_(LnvGpuBackend backend)
{
    enum { N = 32 };
    R3dFx_ f;
    R3dClearFx_ c;
    LnvR3dCaps caps = lnv_r3d_caps_init();
    static uint8_t px[N * N * 4], over[N * N * 4];
    uint32_t pass, i, edge, wrong;

    if (!r3d_fx_init_(&f, backend, NULL)) return;
    LNV_CHECK_OK(lnv_r3d_caps(f.r3d, &caps));
    r3d_clear_init_(&f, &c, 2.0f, lnv_vec3(0.8f, 0.3f, 0.05f));
    c.target.msaa_samples = caps.max_msaa_samples >= 4u ? 4u : 1u;

    /* At the edge the colour is that of the body times what the body covers, as 2D takes a texture: in the values that are stored, or in
     * linear light when the format does the encoding. With and without the anti-aliasing at the end. */
    for (pass = 0u; pass < 4u; ++pass) {
        bool srgb = (pass & 1u) != 0u;
        LnvGpuTexture rt = r3d_make_rt_(f.dev, N, N, srgb ? LNV_GPU_FORMAT_RGBA8_UNORM_SRGB : LNV_GPU_FORMAT_RGBA8_UNORM);
        const uint8_t *full = px + (26u * N + 26u) * 4u;
        c.target.color_texture = rt;
        c.target.post.anti_alias = (pass & 2u) != 0u ? LNV_R3D_AA_FXAA : LNV_R3D_AA_NONE;
        r3d_clear_draw_(&f, &c, true);
        r3d_readback_rgba8_(f.dev, rt, N, N, px);
        LNV_CHECK(full[0] > 200u && full[3] == 255u);
        LNV_CHECK_EQ_U64(px[(4u * N + 4u) * 4u] + px[(4u * N + 4u) * 4u + 3u], 0u);
        edge = wrong = 0u;
        for (i = 0u; i < N * N; ++i) {
            const uint8_t *p = px + i * 4u;
            float a = (float)p[3] / 255.0f;
            float off;
            if (p[3] < 40u || p[3] > 215u) continue;
            ++edge;
            off = srgb ? r3d_u8_linear_(p[0]) - r3d_u8_linear_(full[0]) * a : ((float)p[0] - (float)full[0] * a) / 255.0f;
            if (fabsf(off) > 0.016f) ++wrong;
        }
        LNV_CHECK(edge >= 8u || c.target.msaa_samples == 1u);
        LNV_CHECK_EQ_U64(wrong, 0u);
        if (wrong != 0u) printf("  pass %u: %u of %u pixels at the edge\n", pass, wrong, edge);
        lnv_gpu_texture_destroy(f.dev, rt);
    }

    /* Over what is in the target already: the same picture, and what it lets through. */
    c.target.post.anti_alias = LNV_R3D_AA_NONE;
    c.target.post.tone_map = LNV_R3D_TONEMAP_NONE;
    {
        LnvGpuTexture rt = r3d_make_rt_(f.dev, N, N, LNV_GPU_FORMAT_RGBA8_UNORM);
        c.target.color_texture = rt;
        r3d_clear_draw_(&f, &c, true);
        r3d_readback_rgba8_(f.dev, rt, N, N, px);
        c.target.clear_color.r = c.target.clear_color.g = c.target.clear_color.b = c.target.clear_color.a = 1.0f;
        r3d_clear_draw_(&f, &c, false);
        memset(&c.target.clear_color, 0, sizeof(c.target.clear_color));
        c.target.load = LNV_GPU_LOAD_LOAD;
        r3d_clear_draw_(&f, &c, true);
        r3d_readback_rgba8_(f.dev, rt, N, N, over);
        for (i = wrong = 0u; i < N * N * 4u; ++i) {
            int want = (int)px[i] + 255 - (int)px[i / 4u * 4u + 3u];
            if (abs(want - (int)over[i]) > 2) ++wrong;
        }
        LNV_CHECK_EQ_U64(wrong, 0u);

        /* The clear colour is not premultiplied, and what is stored is; outside of the viewport too. */
        c.target.load = LNV_GPU_LOAD_CLEAR;
        c.target.clear_color.r = 1.0f;
        c.target.clear_color.a = 0.5f;
        c.target.viewport_px.w = c.target.viewport_px.h = 16.0f;
        r3d_clear_draw_(&f, &c, false);
        r3d_readback_rgba8_(f.dev, rt, N, N, px);
        for (i = 0u; i < 2u; ++i) {
            const uint8_t *p = px + (i == 0u ? (4u * N + 4u) : (24u * N + 24u)) * 4u;
            LNV_CHECK(abs((int)p[0] - 128) <= 1 && p[1] == 0u && abs((int)p[3] - 128) <= 1);
        }
        lnv_gpu_texture_destroy(f.dev, rt);
    }
    lnv_r3d_mesh_destroy(f.r3d, c.mesh);
    lnv_r3d_material_destroy(f.r3d, c.mat);

    /* A glow over nothing is light without a body. Less contrast does not make a veil of it where no light is. */
    r3d_clear_init_(&f, &c, 0.4f, lnv_vec3(6.0f, 6.0f, 6.0f));
    {
        LnvGpuTexture rt = r3d_make_rt_(f.dev, N, N, LNV_GPU_FORMAT_RGBA8_UNORM);
        uint32_t glow = 0u;
        c.target.color_texture = rt;
        c.target.post.bloom_enabled = true;
        c.target.post.bloom_intensity = 1.0f;
        c.target.post.contrast = 0.6f;
        r3d_clear_draw_(&f, &c, true);
        r3d_readback_rgba8_(f.dev, rt, N, N, px);
        for (i = 0u; i < N * N; ++i) {
            if (px[i * 4u + 3u] == 0u && px[i * 4u] > 20u) ++glow;
        }
        LNV_CHECK(!caps.hdr_active || glow > 20u);
        LNV_CHECK_EQ_U64(px[0] + px[3], 0u);
        lnv_gpu_texture_destroy(f.dev, rt);
    }
    r3d_fx_destroy_(&f);
}

static void test_r3d_see_through(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t i;
    for (i = 0u; i < nb; ++i) r3d_see_through_on_(backends[i]);
}

/* KI-376: adjacent vertices with opposite normals interpolate to length 0 across the midline;
 * ps_pbr must not produce NaN / black pixels along that seam on any backend. */
static void test_r3d_opposite_vertex_normals(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    uint32_t bi, ran = 0u;

    for (bi = 0u; bi < nb; ++bi) {
        enum { N = 127 };
        R3dFx_ f;
        LnvVec3 pos[4] = {
            {-1.0f, -1.0f, 0.0f},
            { 1.0f, -1.0f, 0.0f},
            { 1.0f,  1.0f, 0.0f},
            {-1.0f,  1.0f, 0.0f},
        };
        LnvVec3 norm[4] = {
            {0.0f, 0.0f,  1.0f},
            {0.0f, 0.0f,  1.0f},
            {0.0f, 0.0f, -1.0f},
            {0.0f, 0.0f, -1.0f},
        };
        uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        LnvR3dMeshDesc meshd = lnv_r3d_mesh_desc_init();
        LnvR3dMesh mesh = {0};
        LnvR3dMaterialDesc matd = lnv_r3d_material_desc_init();
        LnvR3dMaterial mat = {0};
        LnvGpuTexture rt;
        LnvR3dTarget target = lnv_r3d_target_init();
        LnvR3dCamera cam = lnv_r3d_camera_init();
        LnvR3dFrame *frame = NULL;
        LnvR3dLight light = lnv_r3d_light_init();
        LnvMat4 ident = lnv_mat4_identity();
        uint8_t *px;
        uint32_t x, y, black = 0u;

        if (!r3d_fx_init_(&f, backends[bi], NULL)) continue;
        ran++;

        cam.projection = LNV_R3D_PROJ_ORTHOGRAPHIC;
        cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 2.0f), lnv_vec3(0.0f, 0.0f, 0.0f),
                                        lnv_vec3(0.0f, 1.0f, 0.0f));
        cam.ortho_width = 2.0f;
        cam.ortho_height = 2.0f;
        cam.z_near = 0.1f;
        cam.z_far = 10.0f;

        meshd.vertex_count = 4u;
        meshd.positions = pos;
        meshd.normals = norm;
        meshd.index_format = LNV_R3D_INDEX_UINT16;
        meshd.indices = idx;
        meshd.index_count = 6u;
        meshd.debug_name = "opposite-normals-quad";
        LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &meshd, &mesh) == LNV_OK);

        matd.kind = LNV_R3D_MATERIAL_PBR;
        matd.base_color_factor.r = 0.85f;
        matd.base_color_factor.g = 0.85f;
        matd.base_color_factor.b = 0.85f;
        matd.metallic_factor = 0.0f;
        matd.roughness_factor = 0.8f;
        matd.double_sided = true;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &matd, &mat) == LNV_OK);

        rt = r3d_make_rt_(f.dev, N, N, LNV_GPU_FORMAT_RGBA8_UNORM);
        target.color_texture = rt;
        target.msaa_samples = 1u;
        target.env_intensity = 4.0f;
        target.post.tone_map = LNV_R3D_TONEMAP_NONE;

        light.kind = LNV_R3D_LIGHT_DIRECTIONAL;
        light.direction = lnv_vec3(0.0f, 0.0f, -1.0f);
        light.color = lnv_vec3(1.0f, 1.0f, 1.0f);
        light.intensity = 1.5f;

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
        lnv_r3d_frame_add_light(frame, &light);
        lnv_r3d_frame_draw_mesh(frame, mesh, 0u, mat, &ident);
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        px = (uint8_t *)malloc((size_t)N * N * 4u);
        LNV_REQUIRE(px != NULL);
        r3d_readback_rgba8_(f.dev, rt, N, N, px);
        for (y = 0u; y < (uint32_t)N; ++y) {
            for (x = 0u; x < (uint32_t)N; ++x) {
                const uint8_t *p = px + (y * (uint32_t)N + x) * 4u;
                if (p[0] < 20u && p[1] < 20u && p[2] < 20u) black++;
            }
        }
        if (black != 0u) {
            lnv_test_failf(__FILE__, __LINE__, "opposite_vertex_normals: %u black/NaN pixels on backend=%u",
                           (unsigned)black, (unsigned)backends[bi]);
        }
        free(px);
        lnv_gpu_texture_destroy(f.dev, rt);
        lnv_r3d_material_destroy(f.r3d, mat);
        lnv_r3d_mesh_destroy(f.r3d, mesh);
        r3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

/* Updating a mesh mid-frame to fewer submeshes or dropping skinning must not read mesh->submeshes
 * out of bounds or bind a zero skin_vb during shadow/main pass flush in lnv_r3d_end. */
static void test_r3d_mesh_update_mid_frame(void)
{
    LnvGpuBackend backends[5];
    uint32_t nb = r3d_list_backends_(backends);
    R3dFx_ f;
    LnvVec3 pos[4] = {
        {-1.0f, -1.0f, 0.0f},
        { 1.0f, -1.0f, 0.0f},
        { 1.0f,  1.0f, 0.0f},
        {-1.0f,  1.0f, 0.0f},
    };
    uint16_t idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
    uint16_t jidx[4 * 4];
    float jw[4 * 4];
    LnvR3dSubmesh subs[2];
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvR3dMeshDesc small_md = lnv_r3d_mesh_desc_init();
    LnvR3dMesh mesh = {0};
    LnvR3dMaterialDesc matd = lnv_r3d_material_desc_init();
    LnvR3dMaterial mat = {0};
    LnvGpuTexture rt;
    LnvR3dTarget target = lnv_r3d_target_init();
    LnvR3dCamera cam = r3d_front_camera_(3.0f);
    LnvR3dLight light = lnv_r3d_light_init();
    LnvR3dFrame *frame = NULL;
    LnvMat4 ident = lnv_mat4_identity();
    uint32_t i;

    LNV_REQUIRE(r3d_fx_init_primary_(&f, backends, nb, NULL));
    memset(jidx, 0, sizeof(jidx));
    memset(jw, 0, sizeof(jw));
    for (i = 0u; i < 4u; ++i) jw[i * 4u] = 1.0f;
    memset(subs, 0, sizeof(subs));
    subs[0].index_offset = 0u;
    subs[0].index_count = 3u;
    subs[0].topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    subs[1].index_offset = 3u;
    subs[1].index_count = 3u;
    subs[1].topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;

    md.vertex_count = 4u;
    md.positions = pos;
    md.index_format = LNV_R3D_INDEX_UINT16;
    md.indices = idx;
    md.index_count = 6u;
    md.submeshes = subs;
    md.submesh_count = 2u;
    md.joints = jidx;
    md.weights = jw;
    LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &md, &mesh) == LNV_OK);

    matd.kind = LNV_R3D_MATERIAL_PBR;
    matd.cast_shadows = true;
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &matd, &mat) == LNV_OK);

    rt = r3d_make_rt_(f.dev, 32u, 32u, LNV_GPU_FORMAT_RGBA8_UNORM);
    target.color_texture = rt;
    target.post.tone_map = LNV_R3D_TONEMAP_NONE;

    light.kind = LNV_R3D_LIGHT_DIRECTIONAL;
    light.direction = lnv_vec3(0.0f, 0.0f, -1.0f);
    light.color = lnv_vec3(1.0f, 1.0f, 1.0f);
    light.intensity = 1.0f;
    light.cast_shadows = true;

    small_md.vertex_count = 4u;
    small_md.positions = pos;
    small_md.index_format = LNV_R3D_INDEX_UINT16;
    small_md.indices = idx;
    small_md.index_count = 3u;
    small_md.submeshes = subs;
    small_md.submesh_count = 1u;

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_begin(f.r3d, &target, &cam, &frame) == LNV_OK);
    lnv_r3d_frame_add_light(frame, &light);
    lnv_r3d_frame_draw_mesh(frame, mesh, 1u, mat, &ident);
    lnv_r3d_frame_draw_mesh_skinned(frame, mesh, 0u, mat, &ident, &ident, 1u, NULL, 0u);
    /* Shrink submesh_count from 2 -> 1 and drop skinning while draws are already queued. */
    LNV_REQUIRE(lnv_r3d_mesh_update(f.r3d, mesh, &small_md) == LNV_OK);
    LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    lnv_gpu_texture_destroy(f.dev, rt);
    lnv_r3d_material_destroy(f.r3d, mat);
    lnv_r3d_mesh_destroy(f.r3d, mesh);
    r3d_fx_destroy_(&f);
}

LNV_TEST_SUITE(render3d) = {
    {"render3d.math_and_camera", test_r3d_math_and_camera},
    {"render3d.caps_and_contracts", test_r3d_caps_and_contracts},
    {"render3d.depth_modes_and_viewport", test_r3d_depth_modes_and_viewport},
    {"render3d.pbr_and_lights", test_r3d_pbr_and_lights},
    {"render3d.alpha_and_sorting", test_r3d_alpha_and_sorting},
    {"render3d.instancing_and_culling", test_r3d_instancing_and_culling},
    {"render3d.msaa_and_tonemapping", test_r3d_msaa_and_tonemapping},
    {"render3d.msaa_counts", test_r3d_msaa_counts},
    {"render3d.extended_target", test_r3d_extended_target},
    {"render3d.targets_of_several_sizes", test_r3d_targets_of_several_sizes},
    {"render3d.see_through", test_r3d_see_through},
    {"render3d.device_loss_recovery", test_r3d_device_loss_recovery},
    {"render3d.steady_state_zero_alloc", test_r3d_steady_state_zero_alloc},
    {"render3d.ibl_procedural_sky_and_skybox", test_r3d_ibl_procedural_sky_and_skybox},
    {"render3d.ibl_equirect_and_cubemap", test_r3d_ibl_equirect_and_cubemap},
    {"render3d.csm_shadows_and_pcf", test_r3d_csm_shadows_and_pcf},
    {"render3d.skinning_and_morph_targets", test_r3d_skinning_and_morph_targets},
    {"render3d.postprocess_bloom_and_aa", test_r3d_postprocess_bloom_and_aa},
    {"render3d.particles_gpu_and_cpu", test_r3d_particles_gpu_and_cpu},
    {"render3d.particles_same_frame_burst_step_parity", test_r3d_particles_same_frame_burst_step_parity},
    {"render3d.particles_step_then_burst_origin_parity", test_r3d_particles_step_then_burst_origin_parity},
    {"render3d.particles_emit_rate_three_frames_parity", test_r3d_particles_emit_rate_three_frames_parity},
    {"render3d.particles_interleaved_burst_step_parity", test_r3d_particles_interleaved_burst_step_parity},
    {"render3d.particles_random_velocity_parity", test_r3d_particles_random_velocity_parity},
    {"render3d.particles_skip_draw_two_frames_parity", test_r3d_particles_skip_draw_two_frames_parity},
    {"render3d.b4_particles_emit_inf_and_cpu_gpu_cap_parity", test_r3d_b4_particles_emit_inf_and_cpu_gpu_cap_parity},
    {"render3d.custom_shaders", test_r3d_custom_shaders},
    {"render3d.batch3_fixes", test_r3d_batch3_fixes},
    {"render3d.pr330_shadow_only_budget_and_no_light", test_r3d_pr330_shadow_only_budget_and_no_light},
    {"render3d.opposite_vertex_normals", test_r3d_opposite_vertex_normals},
    {"render3d.mesh_update_mid_frame", test_r3d_mesh_update_mid_frame},
};
LNV_TEST_SUITE_COUNT(render3d);
