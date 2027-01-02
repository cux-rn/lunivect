/*
 * Lunivect Scene3D unit & integration tests (T6-S3D-01, RFC-0024 §3).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/render3d.h"
#include "lunivect/scene3d.h"
#include "../../src/scene3d/s3d_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define S3D_PI_F 3.14159265358979323846f

static uint32_t s3d_list_backends_(LnvGpuBackend out[4])
{
    uint32_t n = 0u;
    LNV_UNUSED(out);   /* without any backend */
#if defined(LNV_TEST_S3D_D3D11)
    out[n++] = LNV_GPU_BACKEND_D3D11;
#endif
#if defined(LNV_TEST_S3D_D3D12)
    out[n++] = LNV_GPU_BACKEND_D3D12;
#endif
#if defined(LNV_TEST_S3D_VULKAN)
    out[n++] = LNV_GPU_BACKEND_VULKAN;
#endif
#if defined(LNV_TEST_S3D_METAL)
    out[n++] = LNV_GPU_BACKEND_METAL;
#endif
    return n;
}

typedef struct S3dCountAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    uint64_t alloc_count;
    uint64_t free_count;
    uint64_t live_bytes;
    int64_t fail_after;
} S3dCountAlloc_;

static void *s3d_ca_alloc_(void *user, size_t size, size_t align)
{
    S3dCountAlloc_ *c = (S3dCountAlloc_ *)user;
    void *p;
    if (c->fail_after == 0) return NULL;
    if (c->fail_after > 0) --c->fail_after;
    p = lnv_alloc(c->inner, size, align);
    if (p != NULL) {
        c->alloc_count++;
        c->live_bytes += (uint64_t)size;
    }
    return p;
}

static void *s3d_ca_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    S3dCountAlloc_ *c = (S3dCountAlloc_ *)user;
    void *p;
    if (c->fail_after == 0) return NULL;
    if (c->fail_after > 0) --c->fail_after;
    p = lnv_realloc(c->inner, ptr, old_size, new_size, align);
    if (p != NULL) {
        c->alloc_count++;
        c->live_bytes = c->live_bytes - (uint64_t)old_size + (uint64_t)new_size;
    }
    return p;
}

static void s3d_ca_free_(void *user, void *ptr, size_t size, size_t align)
{
    S3dCountAlloc_ *c = (S3dCountAlloc_ *)user;
    if (ptr == NULL) return;
    c->free_count++;
    c->live_bytes -= (uint64_t)size;
    lnv_free(c->inner, ptr, size, align);
}

static void s3d_ca_init_(S3dCountAlloc_ *c)
{
    memset(c, 0, sizeof(*c));
    c->fail_after = -1;
    c->inner = lnv_default_allocator();
    c->iface.size = (uint32_t)sizeof(LnvAllocator);
    c->iface.alloc = s3d_ca_alloc_;
    c->iface.realloc = s3d_ca_realloc_;
    c->iface.free = s3d_ca_free_;
    c->iface.user = c;
}

typedef struct S3dFx_ {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvRender3D *r3d;
    LnvScene3D *scene;
    S3dCountAlloc_ alloc;
} S3dFx_;

static bool s3d_fx_init_(S3dFx_ *f, LnvGpuBackend backend)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvResult r;

    memset(f, 0, sizeof(*f));
    s3d_ca_init_(&f->alloc);
    cd.allocator = &f->alloc.iface;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;

    gd.backend = backend;
#if defined(__APPLE__) || defined(__ANDROID__)
    gd.flags = 0u; /* Metal and Android devices have no software rasterizer */
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    r = lnv_gpu_device_create(f->ctx, &gd, &f->dev);
    if (r != LNV_OK) {
        lnv_context_destroy(f->ctx);
        f->ctx = NULL;
        return false;
    }
    if (lnv_r3d_create(f->dev, NULL, &f->r3d) != LNV_OK) {
        lnv_gpu_device_destroy(f->dev);
        f->dev = NULL;
        lnv_context_destroy(f->ctx);
        f->ctx = NULL;
        return false;
    }
    if (lnv_s3d_create(f->r3d, NULL, &f->scene) != LNV_OK) {
        lnv_r3d_destroy(f->r3d);
        f->r3d = NULL;
        lnv_gpu_device_destroy(f->dev);
        f->dev = NULL;
        lnv_context_destroy(f->ctx);
        f->ctx = NULL;
        return false;
    }
    return true;
}

static void s3d_fx_destroy_(S3dFx_ *f)
{
    if (f->scene != NULL) lnv_s3d_destroy(f->scene);
    if (f->r3d != NULL) lnv_r3d_destroy(f->r3d);
    if (f->dev != NULL) lnv_gpu_device_destroy(f->dev);
    if (f->ctx != NULL) lnv_context_destroy(f->ctx);
    LNV_CHECK(f->alloc.live_bytes == 0u);
}

static void test_s3d_hierarchy_and_transforms(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    S3dFx_ f;
    LnvS3dNode root = {0}, child = {0}, grand = {0}, found = {0};
    LnvS3dTransform trs;
    LnvMat4 wm;
    uint32_t i;

    LNV_REQUIRE(s3d_fx_init_(&f, primary));

    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "root", &root) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, root, "child", &child) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, child, "grand", &grand) == LNV_OK);

    LNV_CHECK_OK(lnv_s3d_node_find_by_name(f.scene, "grand", &found));
    LNV_CHECK(found.id == grand.id);
    LNV_CHECK(lnv_s3d_node_find_by_name(f.scene, "missing", &found) == LNV_ERR_NOT_FOUND);

    /* Parent translate (2, 0, 0) + rotZ(90 deg); child local translate (1, 0, 0) -> world (2, 1, 0). */
    trs = lnv_s3d_transform_init();
    trs.translation = lnv_vec3(2.0f, 0.0f, 0.0f);
    trs.rotation = lnv_quat_from_axis_angle(lnv_vec3(0.0f, 0.0f, 1.0f), S3D_PI_F * 0.5f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, root, &trs));

    trs = lnv_s3d_transform_init();
    trs.translation = lnv_vec3(1.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, child, &trs));

    trs = lnv_s3d_transform_init();
    trs.translation = lnv_vec3(0.0f, 0.5f, 0.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, grand, &trs));

    LNV_CHECK_OK(lnv_s3d_node_get_world_matrix(f.scene, child, &wm));
    LNV_CHECK(fabsf(wm.m[12] - 2.0f) < 1e-4f);
    LNV_CHECK(fabsf(wm.m[13] - 1.0f) < 1e-4f);
    LNV_CHECK(fabsf(wm.m[14] - 0.0f) < 1e-4f);

    /* Grand local (0, 0.5, 0) rotated 90 deg Z -> (-0.5, 0, 0) + (2, 1, 0) = (1.5, 1, 0). */
    LNV_CHECK_OK(lnv_s3d_node_get_world_matrix(f.scene, grand, &wm));
    LNV_CHECK(fabsf(wm.m[12] - 1.5f) < 1e-4f);
    LNV_CHECK(fabsf(wm.m[13] - 1.0f) < 1e-4f);

    /* Reparenting cycle checks. */
    LNV_CHECK(lnv_s3d_node_set_parent(f.scene, root, root) == LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(lnv_s3d_node_set_parent(f.scene, root, grand) == LNV_ERR_INVALID_ARGUMENT);

    /* Reparent grand directly to root -> loses child's (1, 0, 0) offset -> (1.5, 0, 0). */
    LNV_CHECK_OK(lnv_s3d_node_set_parent(f.scene, grand, root));
    LNV_CHECK_OK(lnv_s3d_node_get_world_matrix(f.scene, grand, &wm));
    LNV_CHECK(fabsf(wm.m[12] - 1.5f) < 1e-4f);
    LNV_CHECK(fabsf(wm.m[13] - 0.0f) < 1e-4f);

    /* Hierarchy depth cap (LNV_S3D_MAX_HIERARCHY_DEPTH = 128). */
    {
        LnvS3dNode cur = {0}, extra = {0};
        for (i = 0u; i <= LNV_S3D_MAX_HIERARCHY_DEPTH; ++i) {
            LnvS3dNode nxt = {0};
            LNV_REQUIRE(lnv_s3d_node_create(f.scene, cur, NULL, &nxt) == LNV_OK);
            cur = nxt;
        }
        LNV_CHECK(lnv_s3d_node_create(f.scene, cur, NULL, &extra) == LNV_ERR_LIMIT_EXCEEDED);
    }

    /* Destroying root must recursively destroy its subtree (grand). */
    lnv_s3d_node_destroy(f.scene, root);
    LNV_CHECK(lnv_s3d_node_get_world_matrix(f.scene, grand, &wm) == LNV_ERR_STALE_HANDLE);
    LNV_CHECK(lnv_s3d_node_get_world_matrix(f.scene, child, &wm) == LNV_ERR_STALE_HANDLE);

    s3d_fx_destroy_(&f);
}

static void test_s3d_animation_clips_and_blending(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    S3dFx_ f;
    LnvS3dNode n = {0};
    LnvS3dClip clip_lin = {0}, clip_cubic = {0}, clip_b = {0};
    LnvS3dTransform trs;
    double dur = 0.0;

    LNV_REQUIRE(s3d_fx_init_(&f, primary));
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "anim", &n) == LNV_OK);

    /* Clip 1: Linear translation + Slerp rotation + Step scale + Linear morph weights. */
    {
        float t2[2] = {0.0f, 1.0f};
        float pos[6] = {0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f};
        LnvQuat q0 = lnv_quat_identity();
        LnvQuat q1 = lnv_quat_from_axis_angle(lnv_vec3(0.0f, 1.0f, 0.0f), S3D_PI_F * 0.5f);
        float rot[8] = {q0.x, q0.y, q0.z, q0.w, q1.x, q1.y, q1.z, q1.w};
        float scl[6] = {1.0f, 1.0f, 1.0f, 3.0f, 3.0f, 3.0f};
        float mw[4] = {0.0f, 1.0f, 0.8f, 0.2f};
        LnvS3dAnimChannelDesc ch[4];
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        memset(ch, 0, sizeof(ch));
        ch[0].target_node = n; ch[0].path = LNV_S3D_ANIM_TRANSLATION; ch[0].interpolation = LNV_S3D_INTERP_LINEAR;
        ch[0].times_sec = t2; ch[0].values = pos; ch[0].keyframe_count = 2u;
        ch[1].target_node = n; ch[1].path = LNV_S3D_ANIM_ROTATION; ch[1].interpolation = LNV_S3D_INTERP_LINEAR;
        ch[1].times_sec = t2; ch[1].values = rot; ch[1].keyframe_count = 2u;
        ch[2].target_node = n; ch[2].path = LNV_S3D_ANIM_SCALE; ch[2].interpolation = LNV_S3D_INTERP_STEP;
        ch[2].times_sec = t2; ch[2].values = scl; ch[2].keyframe_count = 2u;
        ch[3].target_node = n; ch[3].path = LNV_S3D_ANIM_WEIGHTS; ch[3].interpolation = LNV_S3D_INTERP_LINEAR;
        ch[3].times_sec = t2; ch[3].values = mw; ch[3].keyframe_count = 2u; ch[3].morph_count = 2u;
        cd.name = "walk"; cd.channels = ch; cd.channel_count = 4u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip_lin) == LNV_OK);
    }

    LNV_CHECK_OK(lnv_s3d_clip_duration(f.scene, clip_lin, &dur));
    LNV_CHECK(fabs(dur - 1.0) < 1e-6);

    /* Sample at t=0.5s: pos=(5,0,0), step scale still (1,1,1), rotZ/Y=45deg. */
    LNV_CHECK_OK(lnv_s3d_clip_sample(f.scene, clip_lin, 0.5, 1.0f));
    LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, n, &trs));
    LNV_CHECK(fabsf(trs.translation.x - 5.0f) < 1e-4f);
    LNV_CHECK(fabsf(trs.scale.x - 1.0f) < 1e-4f);
    LNV_CHECK(fabsf(trs.rotation.w - cosf(S3D_PI_F * 0.125f)) < 1e-4f);

    /* Clip 2: CubicSpline translation. */
    {
        float t2[2] = {0.0f, 1.0f};
        float cubic_pos[18] = {
            0.0f, 0.0f, 0.0f,  0.0f, 0.0f, 0.0f,  0.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 0.0f,  4.0f, 0.0f, 0.0f,  0.0f, 0.0f, 0.0f,
        };
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        memset(&ch, 0, sizeof(ch));
        ch.target_node = n; ch.path = LNV_S3D_ANIM_TRANSLATION; ch.interpolation = LNV_S3D_INTERP_CUBICSPLINE;
        ch.times_sec = t2; ch.values = cubic_pos; ch.keyframe_count = 2u;
        cd.channels = &ch; cd.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip_cubic) == LNV_OK);
        LNV_CHECK_OK(lnv_s3d_clip_sample(f.scene, clip_cubic, 0.5, 1.0f));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, n, &trs));
        LNV_CHECK(fabsf(trs.translation.x - 2.0f) < 1e-4f);
    }

    /* Multi-clip weighted blend during playback: clip_lin (at t=0.5 -> x=5, w=0.5) + clip_b (x=9, w=0.5) -> x=7. */
    {
        float t2[2] = {0.0f, 1.0f};
        float pos_b[6] = {9.0f, 0.0f, 0.0f, 9.0f, 0.0f, 0.0f};
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        LnvS3dClipPlayDesc pd = lnv_s3d_clip_play_desc_init();
        memset(&ch, 0, sizeof(ch));
        ch.target_node = n; ch.path = LNV_S3D_ANIM_TRANSLATION; ch.interpolation = LNV_S3D_INTERP_LINEAR;
        ch.times_sec = t2; ch.values = pos_b; ch.keyframe_count = 2u;
        cd.channels = &ch; cd.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip_b) == LNV_OK);

        pd.weight = 0.5f;
        pd.clock = LNV_ANIM_CLOCK_CONTENT;
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip_lin, &pd));
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip_b, &pd));
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.5));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, n, &trs));
        LNV_CHECK(fabsf(trs.translation.x - 7.0f) < 1e-4f);
        LNV_CHECK_OK(lnv_s3d_clip_stop(f.scene, clip_lin));
        LNV_CHECK_OK(lnv_s3d_clip_stop(f.scene, clip_b));
    }

    lnv_s3d_clip_destroy(f.scene, clip_b);
    lnv_s3d_clip_destroy(f.scene, clip_cubic);
    lnv_s3d_clip_destroy(f.scene, clip_lin);
    s3d_fx_destroy_(&f);
}

static void s3d_readback_rgba8_(LnvGpuDevice *dev, LnvGpuTexture rt, uint32_t w, uint32_t h, uint8_t *out_rgba)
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
    reg.width = w; reg.height = h;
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

static void test_s3d_skinning_render_and_zero_alloc(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    uint32_t b, ran = 0u;

    for (b = 0u; b < nb; ++b) {
        S3dFx_ f;
        LnvGpuTexture rt;
        LnvGpuTextureDesc td;
        LnvR3dMesh mesh = {0};
        LnvR3dMaterial mat = {0};
        LnvS3dNode mesh_n = {0}, cam_n = {0}, light_n = {0}, j0 = {0}, j1 = {0};
        LnvS3dSkin skin = {0};
        LnvS3dClip clip = {0};
        LnvR3dTarget tgt = lnv_r3d_target_init();
        uint8_t px[64u * 64u * 4u];
        uint32_t fr, lit = 0u, i;
        uint64_t before_allocs;

        if (!s3d_fx_init_(&f, backends[b])) continue;
        ran++;

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 64u; td.height = 64u; td.mip_levels = 1u; td.sample_count = 1u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

        /* Skinned quad bound to joint 1. */
        {
            LnvVec3 pos[4] = {{-0.6f,-0.6f,0}, {0.6f,-0.6f,0}, {0.6f,0.6f,0}, {-0.6f,0.6f,0}};
            LnvVec3 norm[4] = {{0,0,1},{0,0,1},{0,0,1},{0,0,1}};
            uint16_t jidx[16] = {1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0};
            float jw[16] = {1,0,0,0, 1,0,0,0, 1,0,0,0, 1,0,0,0};
            uint16_t idx[6] = {0,1,2, 0,2,3};
            LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
            md.vertex_count = 4u; md.positions = pos; md.normals = norm;
            md.joints = jidx; md.weights = jw;
            md.index_format = LNV_R3D_INDEX_UINT16; md.indices = idx; md.index_count = 6u;
            LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &md, &mesh) == LNV_OK);
        }
        {
            LnvR3dMaterialDesc mtd = lnv_r3d_material_desc_init();
            mtd.double_sided = true;
            mtd.base_color_factor.r = 0.2f; mtd.base_color_factor.g = 0.85f; mtd.base_color_factor.b = 0.35f;
            mtd.metallic_factor = 0.0f; mtd.roughness_factor = 0.8f;
            LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &mtd, &mat) == LNV_OK);
        }

        LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "mesh", &mesh_n) == LNV_OK);
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, mesh_n, "j0", &j0) == LNV_OK);
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, j0, "j1", &j1) == LNV_OK);
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "cam", &cam_n) == LNV_OK);
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "sun", &light_n) == LNV_OK);

        {
            LnvS3dNode jnodes[2] = {j0, j1};
            LnvS3dSkinDesc skd = lnv_s3d_skin_desc_init();
            skd.joints = jnodes; skd.joint_count = 2u; skd.skeleton_root = mesh_n;
            LNV_REQUIRE(lnv_s3d_skin_create(f.scene, &skd, &skin) == LNV_OK);
        }
        LNV_CHECK_OK(lnv_s3d_node_set_mesh(f.scene, mesh_n, mesh, &mat, 1u));
        LNV_CHECK_OK(lnv_s3d_node_set_skin(f.scene, mesh_n, skin));

        {
            LnvS3dTransform ctr = lnv_s3d_transform_init();
            LnvR3dCamera cam = lnv_r3d_camera_init();
            LnvR3dLight sun = lnv_r3d_light_init();
            ctr.translation = lnv_vec3(0.0f, 0.0f, 3.0f);
            LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, cam_n, &ctr));
            LNV_CHECK_OK(lnv_s3d_node_set_camera(f.scene, cam_n, &cam));

            sun.kind = LNV_R3D_LIGHT_DIRECTIONAL;
            sun.direction = lnv_vec3(0.0f, 0.0f, -1.0f);
            sun.intensity = 3.0f;
            LNV_CHECK_OK(lnv_s3d_node_set_light(f.scene, light_n, &sun));
        }

        /* Loop clip moving j1 slightly. */
        {
            float t2[2] = {0.0f, 1.0f};
            float pos[6] = {0.0f, 0.0f, 0.0f, 0.25f, 0.0f, 0.0f};
            LnvS3dAnimChannelDesc ch;
            LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
            LnvS3dClipPlayDesc pd = lnv_s3d_clip_play_desc_init();
            memset(&ch, 0, sizeof(ch));
            ch.target_node = j1; ch.path = LNV_S3D_ANIM_TRANSLATION; ch.interpolation = LNV_S3D_INTERP_LINEAR;
            ch.times_sec = t2; ch.values = pos; ch.keyframe_count = 2u;
            cd.channels = &ch; cd.channel_count = 1u;
            LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip) == LNV_OK);
            pd.loop = true;
            LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        }

        tgt.color_texture = rt;
        tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;

        /* 3 warm-up frames, then verify steady-state zero heap allocations across update + render. */
        for (fr = 0u; fr < 3u; ++fr) {
            LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.016));
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_CHECK_OK(lnv_s3d_render(f.scene, &tgt, cam_n, NULL, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        before_allocs = f.alloc.alloc_count;
        for (fr = 0u; fr < 4u; ++fr) {
            LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.016));
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_CHECK_OK(lnv_s3d_render(f.scene, &tgt, cam_n, NULL, NULL));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        LNV_CHECK(f.alloc.alloc_count == before_allocs);

        s3d_readback_rgba8_(f.dev, rt, 64u, 64u, px);
        for (i = 0u; i < 64u * 64u; ++i) {
            if (px[i * 4u + 1u] > 100u && px[i * 4u + 1u] > px[i * 4u + 0u]) lit++;
        }
        LNV_CHECK(lit > 100u);

        lnv_s3d_clip_destroy(f.scene, clip);
        lnv_s3d_skin_destroy(f.scene, skin);
        lnv_r3d_material_destroy(f.r3d, mat);
        lnv_r3d_mesh_destroy(f.r3d, mesh);
        lnv_gpu_texture_destroy(f.dev, rt);
        s3d_fx_destroy_(&f);
    }
    LNV_CHECK(ran > 0u);
}

static void test_s3d_submit_visibility_morph_clock(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    S3dFx_ f;
    LnvGpuTexture rt;
    LnvGpuTextureDesc td;
    LnvR3dMesh mesh = {0};
    LnvR3dMaterial mat = {0};
    LnvS3dNode parent_n = {0}, child_n = {0}, cam_n = {0}, anim_n = {0};
    LnvS3dClip clip = {0};
    LnvR3dTarget tgt = lnv_r3d_target_init();
    uint8_t px_vis[64u * 64u * 4u], px_hid[64u * 64u * 4u], px_morph[64u * 64u * 4u];
    uint32_t i, lit_vis = 0u, lit_hid = 0u, morph_diff = 0u;
    float too_many_w[9] = {0};
    float morph_w1 = 1.0f;
    float morph_w0 = 0.0f;

    LNV_REQUIRE(s3d_fx_init_(&f, primary));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 64u; td.height = 64u; td.mip_levels = 1u; td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

    /* Unlit quad with 1 morph target shifting all vertices right by +0.6. */
    {
        static const LnvVec3 k_pos[4] = {
            {-0.35f, -0.35f, 0.0f}, { 0.35f, -0.35f, 0.0f},
            { 0.35f,  0.35f, 0.0f}, {-0.35f,  0.35f, 0.0f},
        };
        static const LnvVec3 k_norm[4] = {
            {0, 0, 1}, {0, 0, 1}, {0, 0, 1}, {0, 0, 1}
        };
        static const uint16_t k_idx[6] = {0u, 1u, 2u, 0u, 2u, 3u};
        static const LnvVec3 k_morph_dp[4] = {
            {0.6f, 0.0f, 0.0f}, {0.6f, 0.0f, 0.0f}, {0.6f, 0.0f, 0.0f}, {0.6f, 0.0f, 0.0f}
        };
        LnvR3dMorphTargetData mt;
        LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
        LnvR3dMaterialDesc matd = lnv_r3d_material_desc_init();
        memset(&mt, 0, sizeof(mt));
        mt.position_deltas = k_morph_dp;
        md.positions = k_pos; md.normals = k_norm; md.vertex_count = 4u;
        md.index_format = LNV_R3D_INDEX_UINT16; md.indices = k_idx; md.index_count = 6u;
        md.morph_targets = &mt; md.morph_target_count = 1u;
        LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &md, &mesh) == LNV_OK);

        matd.kind = LNV_R3D_MATERIAL_UNLIT;
        matd.base_color_factor.r = 0.1f; matd.base_color_factor.g = 0.9f;
        matd.base_color_factor.b = 0.2f; matd.base_color_factor.a = 1.0f;
        matd.double_sided = true;
        LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &matd, &mat) == LNV_OK);
    }

    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "parent", &parent_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, parent_n, "child", &child_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "cam", &cam_n) == LNV_OK);
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "anim", &anim_n) == LNV_OK);

    LNV_CHECK_OK(lnv_s3d_node_set_mesh(f.scene, child_n, mesh, &mat, 1u));
    {
        LnvS3dTransform ctr = lnv_s3d_transform_init();
        LnvR3dCamera cam = lnv_r3d_camera_init();
        ctr.translation = lnv_vec3(0.0f, 0.0f, 2.2f);
        cam.projection = LNV_R3D_PROJ_PERSPECTIVE;
        cam.fov_y_rad = 1.04719755f;
        cam.z_near = 0.1f; cam.z_far = 20.0f;
        LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, cam_n, &ctr));
        LNV_CHECK_OK(lnv_s3d_node_set_camera(f.scene, cam_n, &cam));
    }

    /* 1. lnv_s3d_update_clock drives only the requested clock channel. */
    {
        float t2[2] = {0.0f, 1.0f};
        float pos[6] = {0.0f, 0.0f, 0.0f, 6.0f, 0.0f, 0.0f};
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        LnvS3dClipPlayDesc pd = lnv_s3d_clip_play_desc_init();
        LnvS3dTransform trs;
        memset(&ch, 0, sizeof(ch));
        ch.target_node = anim_n; ch.path = LNV_S3D_ANIM_TRANSLATION; ch.interpolation = LNV_S3D_INTERP_LINEAR;
        ch.times_sec = t2; ch.values = pos; ch.keyframe_count = 2u;
        cd.channels = &ch; cd.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip) == LNV_OK);
        pd.clock = LNV_ANIM_CLOCK_CONTENT;
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_CONTENT, 1000000000LL));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_CONTENT, 1500000000LL));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, anim_n, &trs));
        LNV_CHECK(fabsf(trs.translation.x - 3.0f) < 1e-4f);
    }

    /* 2. lnv_s3d_node_set_morph_weights limit check (> 8 returns LNV_ERR_LIMIT_EXCEEDED). */
    LNV_CHECK(lnv_s3d_node_set_morph_weights(f.scene, child_n, too_many_w, 9u) == LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_s3d_node_set_morph_weights(f.scene, child_n, &morph_w0, 1u));

    tgt.color_texture = rt;
    tgt.clear_color.r = 0.0f; tgt.clear_color.g = 0.0f; tgt.clear_color.b = 0.0f; tgt.clear_color.a = 1.0f;

    /* 3. lnv_s3d_submit into caller-owned LnvR3dFrame (visible parent -> child draws). */
    {
        LnvR3dFrame *frame = NULL;
        LnvR3dCamera cam = lnv_r3d_camera_init();
        cam.projection = LNV_R3D_PROJ_PERSPECTIVE;
        cam.view = lnv_r3d_mat4_look_at(lnv_vec3(0.0f, 0.0f, 2.2f), lnv_vec3(0.0f, 0.0f, 0.0f), lnv_vec3(0.0f, 1.0f, 0.0f));
        cam.fov_y_rad = 1.04719755f;
        cam.z_near = 0.1f; cam.z_far = 20.0f;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_r3d_begin(f.r3d, &tgt, &cam, &frame) == LNV_OK);
        LNV_CHECK_OK(lnv_s3d_submit(f.scene, frame));
        LNV_CHECK_OK(lnv_r3d_end(f.r3d, frame, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        s3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_vis);
    }
    for (i = 0u; i < 64u * 64u; ++i) {
        if (px_vis[i * 4u + 1u] > 100u && px_vis[i * 4u + 1u] > px_vis[i * 4u + 0u]) lit_vis++;
    }
    LNV_CHECK(lit_vis > 100u);

    /* 4. lnv_s3d_node_set_visible(parent, false) hides child subtree too. */
    LNV_CHECK_OK(lnv_s3d_node_set_visible(f.scene, parent_n, false));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_s3d_render(f.scene, &tgt, cam_n, NULL, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    s3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_hid);
    for (i = 0u; i < 64u * 64u; ++i) {
        if (px_hid[i * 4u + 1u] > 10u) lit_hid++;
    }
    LNV_CHECK(lit_hid == 0u);

    /* 5. Re-enable visibility and apply morph weight = 1.0 -> shifted quad changes output. */
    LNV_CHECK_OK(lnv_s3d_node_set_visible(f.scene, parent_n, true));
    LNV_CHECK_OK(lnv_s3d_node_set_morph_weights(f.scene, child_n, &morph_w1, 1u));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_s3d_render(f.scene, &tgt, cam_n, NULL, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    s3d_readback_rgba8_(f.dev, rt, 64u, 64u, px_morph);
    for (i = 0u; i < 64u * 64u; ++i) {
        int d = abs((int)px_morph[i * 4u + 1u] - (int)px_vis[i * 4u + 1u]);
        if (d > 20) morph_diff++;
    }
    LNV_CHECK(morph_diff > 50u);

    lnv_s3d_clip_destroy(f.scene, clip);
    lnv_r3d_material_destroy(f.r3d, mat);
    lnv_r3d_mesh_destroy(f.r3d, mesh);
    lnv_gpu_texture_destroy(f.dev, rt);
    s3d_fx_destroy_(&f);
}

static void test_s3d_batch3_node_cap_fanout_and_anim_fixes(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    S3dFx_ f;
    LnvS3dNode root = {0}, sub = {0}, reparent_dst = {0};
    LnvS3dNode children[300];
    LnvS3dNode extra[700];
    LnvS3dTransform trs = lnv_s3d_transform_init();
    LnvMat4 wm;
    uint32_t i;

    LNV_REQUIRE(s3d_fx_init_(&f, primary));

    /* §0: Default scene must allow > 256 nodes (create 1000+ nodes). */
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "root", &root) == LNV_OK);
    for (i = 0u; i < 300u; ++i) {
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, root, "c", &children[i]) == LNV_OK);
    }
    for (i = 0u; i < 700u; ++i) {
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "e", &extra[i]) == LNV_OK);
    }

    /* 31#1: Moving parent with 300 children must mark & update ALL 300 descendants (head-inserted C0 is at tail). */
    trs.translation = lnv_vec3(10.0f, 2.0f, -3.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, root, &trs));
    for (i = 0u; i < 300u; ++i) {
        LNV_CHECK_OK(lnv_s3d_node_get_world_matrix(f.scene, children[i], &wm));
        LNV_CHECK(fabsf(wm.m[12] - 10.0f) < 1e-4f);
        LNV_CHECK(fabsf(wm.m[13] - 2.0f) < 1e-4f);
        LNV_CHECK(fabsf(wm.m[14] + 3.0f) < 1e-4f);
    }

    /* 31#1: Reparenting a 300-child subtree must update depths and world matrices for all 300 children. */
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "dst", &reparent_dst) == LNV_OK);
    trs.translation = lnv_vec3(5.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, reparent_dst, &trs));
    LNV_CHECK_OK(lnv_s3d_node_set_parent(f.scene, root, reparent_dst));
    for (i = 0u; i < 300u; ++i) {
        LNV_CHECK_OK(lnv_s3d_node_get_world_matrix(f.scene, children[i], &wm));
        LNV_CHECK(fabsf(wm.m[12] - 15.0f) < 1e-4f);
    }

    /* 31#1 / 39#9: Destroy 300-child subtree without heap stack allocation. */
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, root, "sub", &sub) == LNV_OK);
    lnv_s3d_node_destroy(f.scene, root);
    LNV_CHECK(lnv_s3d_node_get_world_matrix(f.scene, children[0], &wm) == LNV_ERR_STALE_HANDLE);
    LNV_CHECK(lnv_s3d_node_get_world_matrix(f.scene, children[299], &wm) == LNV_ERR_STALE_HANDLE);
    lnv_s3d_node_destroy(f.scene, reparent_dst);
    for (i = 0u; i < 700u; ++i) lnv_s3d_node_destroy(f.scene, extra[i]);

    /* §0: initial_nodes > max_nodes must clamp cleanly and enforce max_nodes. */
    {
        LnvS3dDesc sd = lnv_s3d_desc_init();
        LnvScene3D *small_s = NULL;
        LnvS3dNode n0 = {0}, n1 = {0}, n2 = {0};
        sd.max_nodes = 2u;
        sd.initial_nodes = 16u;
        LNV_REQUIRE(lnv_s3d_create(f.r3d, &sd, &small_s) == LNV_OK);
        LNV_CHECK_OK(lnv_s3d_node_create(small_s, (LnvS3dNode){0}, "a", &n0));
        LNV_CHECK_OK(lnv_s3d_node_create(small_s, (LnvS3dNode){0}, "b", &n1));
        LNV_CHECK(lnv_s3d_node_create(small_s, (LnvS3dNode){0}, "c", &n2) == LNV_ERR_LIMIT_EXCEEDED);
        lnv_s3d_destroy(small_s);
    }

    /* 31#9: reject non-finite skin inverseBindMatrices and clip keyframe values. */
    {
        LnvS3dNode jn = {0};
        LnvMat4 bad_ibm = lnv_mat4_identity();
        LnvS3dSkinDesc skd = lnv_s3d_skin_desc_init();
        LnvS3dSkin sk = {0};
        float times[2] = {0.0f, 1.0f};
        float bad_vals[6] = {0.0f, NAN, 0.0f, 10.0f, 0.0f, 0.0f};
        float ok_vals[6] = {0.0f, 0.0f, 0.0f, 10.0f, 0.0f, 0.0f};
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        LnvS3dClip clip = {0};
        LnvS3dClipPlayDesc pd;
        LnvS3dTransform got = lnv_s3d_transform_init();

        LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0}, "anim", &jn) == LNV_OK);
        bad_ibm.m[12] = NAN;
        skd.joints = &jn;
        skd.inverse_bind_matrices = &bad_ibm;
        skd.joint_count = 1u;
        LNV_CHECK(lnv_s3d_skin_create(f.scene, &skd, &sk) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(sk.id == 0u);

        memset(&ch, 0, sizeof(ch));
        ch.target_node = jn;
        ch.path = LNV_S3D_ANIM_TRANSLATION;
        ch.interpolation = LNV_S3D_INTERP_LINEAR;
        ch.times_sec = times;
        ch.values = bad_vals;
        ch.keyframe_count = 2u;
        cd.channels = &ch;
        cd.channel_count = 1u;
        LNV_CHECK(lnv_s3d_clip_create(f.scene, &cd, &clip) == LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(clip.id == 0u);

        /* 31#8: ALTERNATE non-loop holds final frame (10.0), not 0.0. */
        ch.values = ok_vals;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip) == LNV_OK);
        pd = lnv_s3d_clip_play_desc_init();
        pd.direction = LNV_ANIM_DIR_ALTERNATE;
        pd.fill_mode = LNV_ANIM_FILL_BOTH;
        pd.loop = false;
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.99));
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.05));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, jn, &got));
        LNV_CHECK(fabsf(got.translation.x - 10.0f) < 1e-3f);

        /* 31#8: negative speed non-loop plays from duration (10.0) down to 0.0 and stops with FILL_NONE. */
        pd = lnv_s3d_clip_play_desc_init();
        pd.speed = -1.0f;
        pd.fill_mode = LNV_ANIM_FILL_NONE;
        pd.loop = false;
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.25));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, jn, &got));
        LNV_CHECK(fabsf(got.translation.x - 7.5f) < 1e-2f);
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 1.0));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, jn, &got));
        /* Stopped without applying t=0 overwrite after completion; further update does not change it. */
        {
            float after_stop_x = got.translation.x;
            LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.5));
            LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, jn, &got));
            LNV_CHECK(fabsf(got.translation.x - after_stop_x) < 1e-5f);
        }

        /* 31#12: backward clock timestamp must not roll last_clock_ns backward. */
        pd = lnv_s3d_clip_play_desc_init();
        pd.clock = LNV_ANIM_CLOCK_SIMULATION;
        pd.loop = false;
        pd.fill_mode = LNV_ANIM_FILL_BOTH;
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_SIMULATION, 10000000000LL));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_SIMULATION,  5000000000LL));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_SIMULATION, 10100000000LL));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, jn, &got));
        LNV_CHECK(fabsf(got.translation.x - 1.0f) < 0.1f);

        lnv_s3d_clip_destroy(f.scene, clip);
        lnv_s3d_node_destroy(f.scene, jn);
    }

    s3d_fx_destroy_(&f);
}

extern void lnv_s3d_reset_dirty_visits_for_test_(LnvScene3D *scene);
extern uint64_t lnv_s3d_dirty_visits_for_test_(const LnvScene3D *scene);

static void test_s3d_pr330_dirty_skip_and_create_oom(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    S3dFx_ f;
    LnvS3dNode chain[100];
    uint32_t i;
    uint64_t visits_r2l, visits_l2r;
    LnvS3dTransform tr = lnv_s3d_transform_init();

    LNV_REQUIRE(nb > 0u && s3d_fx_init_(&f, backends[0]));
    memset(chain, 0, sizeof(chain));
    for (i = 0u; i < 100u; ++i) {
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, i == 0u ? (LnvS3dNode){0u} : chain[i - 1u], "c", &chain[i]) == LNV_OK);
    }
    LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.0));

    /* Root -> leaf: marking every node on a 100-node chain must stay O(N), not O(N^2). */
    lnv_s3d_reset_dirty_visits_for_test_(f.scene);
    for (i = 0u; i < 100u; ++i) {
        tr.translation.x = (float)i * 0.1f;
        LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, chain[i], &tr));
    }
    visits_r2l = lnv_s3d_dirty_visits_for_test_(f.scene);
    LNV_CHECK(visits_r2l > 0u && visits_r2l <= 300u);

    LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.0));

    /* Leaf -> root: still O(N). */
    lnv_s3d_reset_dirty_visits_for_test_(f.scene);
    for (i = 100u; i > 0u; --i) {
        tr.translation.y = (float)i * 0.1f;
        LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, chain[i - 1u], &tr));
    }
    visits_l2r = lnv_s3d_dirty_visits_for_test_(f.scene);
    LNV_CHECK(visits_l2r > 0u && visits_l2r <= 300u);

    /* OOM on dirty_nodes push during node_create under a dirty parent must roll back cleanly. */
    {
        LnvS3dNode parent = {0u}, child = {0u}, probe = {0u};
        bool saw_oom = false;
        int step;
        LNV_REQUIRE(lnv_s3d_node_create(f.scene, (LnvS3dNode){0u}, "p", &parent) == LNV_OK);
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.0));
        tr.translation.z = 1.0f;
        LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, parent, &tr));
        /* Fill dirty_nodes until next push needs realloc by creating a small burst under clean state first,
         * or sweep fail_after on node_create with name NULL. */
        for (step = 0; step < 3; ++step) {
            LnvResult r;
            f.alloc.fail_after = (int64_t)step;
            child.id = 0u;
            r = lnv_s3d_node_create(f.scene, parent, "oom_child", &child);
            f.alloc.fail_after = -1;
            if (r == LNV_ERR_OUT_OF_MEMORY) {
                saw_oom = true;
                LNV_CHECK(child.id == 0u);
            } else {
                LNV_CHECK_OK(r);
                lnv_s3d_node_destroy(f.scene, child);
            }
        }
        LNV_CHECK(saw_oom);
        LNV_CHECK_OK(lnv_s3d_node_create(f.scene, parent, "ok", &probe));
        LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.0));
        {
            LnvMat4 wm = lnv_mat4_identity();
            LNV_CHECK_OK(lnv_s3d_node_get_world_matrix(f.scene, probe, &wm));
            LNV_CHECK(fabsf(wm.m[14] - 1.0f) < 1e-4f);
        }
        lnv_s3d_node_destroy(f.scene, parent);
    }

    s3d_fx_destroy_(&f);
}

/* ==== Who looks at a scene is told of what changes its picture (RFC-0024 section 5.4) ============ */

typedef struct S3dSeen_ {
    LnvWatch_ watch;
    uint32_t changed;
    uint32_t gone;
} S3dSeen_;

static void s3d_seen_changed_(void *user) { ++((S3dSeen_ *)user)->changed; }
static void s3d_seen_gone_(void *user) { ++((S3dSeen_ *)user)->gone; }

static void s3d_seen_init_(S3dSeen_ *seen, LnvScene3D *scene)
{
    memset(seen, 0, sizeof(*seen));
    seen->watch.changed = s3d_seen_changed_;
    seen->watch.gone = s3d_seen_gone_;
    seen->watch.user = seen;
    lnv_s3d_watch_(scene, &seen->watch);
}

/* Whether the last call was one that the views had to hear of; the next one counts again. */
static bool s3d_told_(S3dSeen_ *seen)
{
    bool told = seen->changed != 0u;
    LNV_CHECK(seen->changed <= 1u);
    LNV_CHECK(seen->watch.told == told);
    seen->changed = 0u;
    seen->watch.told = false;
    return told;
}

static void test_s3d_tells_its_views(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    S3dFx_ f;
    S3dSeen_ a, b;
    LnvS3dNode parent = {0}, node = {0}, other = {0};
    LnvR3dMesh mesh = {0}, unused = {0};
    LnvR3dMaterial mat = {0};
    LnvR3dMaterialDesc matd = lnv_r3d_material_desc_init();
    LnvR3dMeshDesc md = lnv_r3d_mesh_desc_init();
    LnvS3dTransform t = lnv_s3d_transform_init();
    LnvR3dCamera cam = lnv_r3d_camera_init();
    LnvR3dLight light;
    LnvR3dBounds box;
    LnvS3dClip clip = {0};
    LnvVec3 pos[3] = {{-1.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 2.0f, 0.0f}};
    float weights[2] = {0.25f, 0.5f};

    LNV_REQUIRE(nb > 0u && s3d_fx_init_(&f, backends[0]));
    md.vertex_count = 3u;
    md.positions = pos;
    LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &md, &mesh) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_mesh_create(f.r3d, &md, &unused) == LNV_OK);
    LNV_REQUIRE(lnv_r3d_material_create(f.r3d, &matd, &mat) == LNV_OK);
    s3d_seen_init_(&a, f.scene);
    s3d_seen_init_(&b, f.scene);

    LNV_CHECK_EQ_INT(lnv_s3d_bounds(f.scene, &box), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_s3d_bounds(f.scene, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_s3d_bounds(NULL, &box), LNV_ERR_INVALID_ARGUMENT);

    LNV_CHECK_OK(lnv_s3d_node_create(f.scene, parent, "parent", &parent));
    LNV_CHECK_OK(lnv_s3d_node_create(f.scene, parent, "node", &node));
    LNV_CHECK(!s3d_told_(&a)); /* a node without anything is no change of the picture */
    LNV_CHECK_OK(lnv_s3d_node_set_mesh(f.scene, node, mesh, &mat, 1u));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK(s3d_told_(&b));

    /* The same value again is not a change. */
    t.translation = lnv_vec3(5.0f, 0.0f, 0.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, parent, &t));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, parent, &t));
    LNV_CHECK(!s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_bounds(f.scene, &box));
    LNV_CHECK(fabsf(box.min.x - 4.0f) < 1e-5f && fabsf(box.max.x - 6.0f) < 1e-5f && fabsf(box.max.y - 2.0f) < 1e-5f);
    LNV_CHECK_OK(lnv_s3d_node_set_visible(f.scene, parent, true));
    LNV_CHECK(!s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_visible(f.scene, parent, false));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_EQ_INT(lnv_s3d_bounds(f.scene, &box), LNV_ERR_NOT_FOUND); /* hidden with its parent */
    LNV_CHECK(box.max.x == 0.0f);
    LNV_CHECK_OK(lnv_s3d_node_set_visible(f.scene, parent, true));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_morph_weights(f.scene, node, weights, 2u));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_morph_weights(f.scene, node, weights, 2u));
    LNV_CHECK(!s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_morph_weights(f.scene, node, weights, 1u));
    LNV_CHECK(s3d_told_(&a));

    /* The rest of what is in a picture. */
    LNV_CHECK_OK(lnv_s3d_node_set_camera(f.scene, node, &cam));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_camera(f.scene, node, NULL));
    LNV_CHECK(s3d_told_(&a));
    light = lnv_r3d_light_init();
    LNV_CHECK_OK(lnv_s3d_node_set_light(f.scene, node, &light));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_set_light(f.scene, node, NULL));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_s3d_node_create(f.scene, parent, "other", &other));
    LNV_CHECK_OK(lnv_s3d_node_set_parent(f.scene, other, node));
    LNV_CHECK(s3d_told_(&a));
    lnv_s3d_node_destroy(f.scene, other);
    LNV_CHECK(s3d_told_(&a));

    /* What belongs to the renderer. */
    LNV_CHECK_OK(lnv_r3d_material_update(f.r3d, mat, &matd));
    LNV_CHECK(s3d_told_(&a));
    LNV_CHECK_OK(lnv_r3d_mesh_update(f.r3d, mesh, &md));
    LNV_CHECK(s3d_told_(&a));
    lnv_r3d_mesh_destroy(f.r3d, unused);
    LNV_CHECK(s3d_told_(&a));

    /* An animation: from when it is played until it has ended, and no longer, although it holds its last value. */
    {
        float times[2] = {0.0f, 1.0f};
        float values[6] = {5.0f, 0.0f, 0.0f, 5.0f, 3.0f, 0.0f};
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd = lnv_s3d_clip_desc_init();
        LnvS3dClipPlayDesc pd = lnv_s3d_clip_play_desc_init();
        memset(&ch, 0, sizeof(ch));
        ch.target_node = parent;
        ch.path = LNV_S3D_ANIM_TRANSLATION;
        ch.interpolation = LNV_S3D_INTERP_LINEAR;
        ch.times_sec = times;
        ch.values = values;
        ch.keyframe_count = 2u;
        cd.channels = &ch;
        cd.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip) == LNV_OK);
        LNV_CHECK(!s3d_told_(&a));
        pd.clock = LNV_ANIM_CLOCK_UI;
        LNV_CHECK(!lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK(s3d_told_(&a));
        LNV_CHECK(lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        LNV_CHECK(!lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_CONTENT));
        LNV_CHECK(!lnv_s3d_is_playing(NULL, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 1000000000));
        LNV_CHECK(!s3d_told_(&a)); /* the first value is where the node is already */
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 1500000000));
        LNV_CHECK(s3d_told_(&a));
        LNV_CHECK(lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        /* A second view of the same scene comes with the same time. */
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 1500000000));
        LNV_CHECK(!s3d_told_(&a));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 2500000000));
        LNV_CHECK(s3d_told_(&a));
        LNV_CHECK(!lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 3500000000));
        LNV_CHECK(!s3d_told_(&a));
        LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, parent, &t));
        LNV_CHECK(fabsf(t.translation.y - 3.0f) < 1e-5f);
        pd.loop = true;
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 9000000000));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 99000000000));
        LNV_CHECK(lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_OK(lnv_s3d_clip_stop(f.scene, clip));
        LNV_CHECK(!lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        pd.loop = false;
        pd.speed = -1.0f; /* from the end to the beginning */
        LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip, &pd));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 100000000000));
        LNV_CHECK(lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        LNV_CHECK_OK(lnv_s3d_update_clock(f.scene, LNV_ANIM_CLOCK_UI, 102000000000));
        LNV_CHECK(!lnv_s3d_is_playing(f.scene, LNV_ANIM_CLOCK_UI));
        (void)s3d_told_(&a);
    }

    /* Told once and no more, until the view has drawn. One that has left hears nothing. */
    t.translation.x = 6.0f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, parent, &t));
    t.translation.x = 7.0f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, parent, &t));
    LNV_CHECK_EQ_U64(a.changed, 1u);
    (void)s3d_told_(&a);
    b.changed = 0u;
    b.watch.told = false;
    lnv_watch_remove_(&a.watch);
    lnv_watch_remove_(&a.watch);
    t.translation.x = 8.0f;
    LNV_CHECK_OK(lnv_s3d_node_set_trs(f.scene, parent, &t));
    LNV_CHECK_EQ_U64(a.changed, 0u);
    LNV_CHECK_EQ_U64(b.changed, 1u);
    lnv_s3d_watch_(f.scene, &a.watch);

    lnv_s3d_destroy(f.scene);
    f.scene = NULL;
    LNV_CHECK_EQ_U64(a.gone, 1u);
    LNV_CHECK_EQ_U64(b.gone, 1u);
    LNV_CHECK(a.watch.link == NULL && b.watch.link == NULL);
    LNV_CHECK_OK(lnv_r3d_material_update(f.r3d, mat, &matd)); /* and the renderer no longer knows the scene */
    s3d_fx_destroy_(&f);
}

/* R7: Extreme finite keyframes must not overflow float differences / dt*tangent into Inf or NaN. */
static void test_s3d_anim_extreme_float_interpolation(void)
{
    LnvGpuBackend backends[4];
    uint32_t nb = s3d_list_backends_(backends);
    LnvGpuBackend primary = nb > 0u ? backends[0] : LNV_GPU_BACKEND_AUTO;
    S3dFx_ f;
    LnvS3dNode none = {0}, n = {0};
    LnvS3dClip clip_lin = {0}, clip_cubic = {0};
    LnvS3dTransform trs;
    LnvS3dClipPlayDesc pd;

    LNV_REQUIRE(s3d_fx_init_(&f, primary));
    LNV_REQUIRE(lnv_s3d_node_create(f.scene, none, "extreme", &n) == LNV_OK);

    /* Linear: v0 = -3e38, v1 = +3e38 -> float (v1 - v0) overflows to +Inf; midpoint must stay finite near 0. */
    {
        float times[2] = {0.0f, 1.0f};
        float vals[6] = {-3.0e38f, 0.0f, 0.0f, 3.0e38f, 0.0f, 0.0f};
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd;
        memset(&ch, 0, sizeof(ch));
        ch.target_node = n;
        ch.path = LNV_S3D_ANIM_TRANSLATION;
        ch.interpolation = LNV_S3D_INTERP_LINEAR;
        ch.keyframe_count = 2u;
        ch.times_sec = times;
        ch.values = vals;
        cd = lnv_s3d_clip_desc_init();
        cd.name = "lin_extreme";
        cd.channels = &ch;
        cd.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip_lin) == LNV_OK);
    }

    pd = lnv_s3d_clip_play_desc_init();
    LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip_lin, &pd));
    LNV_CHECK_OK(lnv_s3d_update(f.scene, 0.5));
    LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, n, &trs));
    LNV_CHECK(isfinite(trs.translation.x));
    LNV_CHECK(fabsf(trs.translation.x) < 1.0e35f);
    LNV_CHECK_OK(lnv_s3d_clip_stop(f.scene, clip_lin));

    /* CubicSpline: large dt * huge opposite tangents must not overflow float into Inf - Inf = NaN. */
    {
        float times[2] = {0.0f, 1.0e25f};
        float vals[18] = {
            0.0f, 0.0f, 0.0f,  1.0f, 0.0f, 0.0f,  1.0e25f, 0.0f, 0.0f,
            -1.0e25f, 0.0f, 0.0f,  2.0f, 0.0f, 0.0f,  0.0f, 0.0f, 0.0f,
        };
        LnvS3dAnimChannelDesc ch;
        LnvS3dClipDesc cd;
        memset(&ch, 0, sizeof(ch));
        ch.target_node = n;
        ch.path = LNV_S3D_ANIM_TRANSLATION;
        ch.interpolation = LNV_S3D_INTERP_CUBICSPLINE;
        ch.keyframe_count = 2u;
        ch.times_sec = times;
        ch.values = vals;
        cd = lnv_s3d_clip_desc_init();
        cd.name = "cubic_extreme";
        cd.channels = &ch;
        cd.channel_count = 1u;
        LNV_REQUIRE(lnv_s3d_clip_create(f.scene, &cd, &clip_cubic) == LNV_OK);
    }

    pd = lnv_s3d_clip_play_desc_init();
    LNV_CHECK_OK(lnv_s3d_clip_play(f.scene, clip_cubic, &pd));
    LNV_CHECK_OK(lnv_s3d_update(f.scene, 5.0e24));
    LNV_CHECK_OK(lnv_s3d_node_get_trs(f.scene, n, &trs));
    LNV_CHECK(isfinite(trs.translation.x));
    LNV_CHECK_OK(lnv_s3d_clip_stop(f.scene, clip_cubic));

    s3d_fx_destroy_(&f);
}

LNV_TEST_SUITE(scene3d) = {
    {"scene3d.tells_its_views", test_s3d_tells_its_views},
    {"scene3d.hierarchy_and_transforms", test_s3d_hierarchy_and_transforms},
    {"scene3d.animation_clips_and_blending", test_s3d_animation_clips_and_blending},
    {"scene3d.skinning_render_and_zero_alloc", test_s3d_skinning_render_and_zero_alloc},
    {"scene3d.submit_visibility_morph_clock", test_s3d_submit_visibility_morph_clock},
    {"scene3d.batch3_node_cap_fanout_and_anim_fixes", test_s3d_batch3_node_cap_fanout_and_anim_fixes},
    {"scene3d.pr330_dirty_skip_and_create_oom", test_s3d_pr330_dirty_skip_and_create_oom},
    {"scene3d.anim_extreme_float_interpolation", test_s3d_anim_extreme_float_interpolation},
};
LNV_TEST_SUITE_COUNT(scene3d);
