/*
 * Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 Core backend tests (T7-GPU-01 Part 1 / 3a).
 * SPDX-License-Identifier: MIT
 */
#include "gles3_gl_defs.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ==== Mock GL context for deterministic loader & version/limit rejection tests ================= */

typedef struct MockGlState_ {
    const char *version;
    const char *renderer;
    const char *vendor;
    LnvGLint major;
    LnvGLint minor;
    LnvGLint profile_mask;
    LnvGLint max_ubo_size;
    LnvGLint max_vertex_attribs;
    LnvGLint max_color_attachments;
    LnvGLint max_draw_buffers;
    LnvGLint max_tex_units;
    LnvGLint ubo_align;
    const char *missing_sym;
} MockGlState_;

static MockGlState_ g_mock_gl;

static LnvGLenum LNV_GL_APIENTRY mock_glGetError(void) { return LNV_GL_NO_ERROR; }
static const LnvGLubyte *LNV_GL_APIENTRY mock_glGetString(LnvGLenum name)
{
    if (name == LNV_GL_VERSION) return (const LnvGLubyte *)g_mock_gl.version;
    if (name == LNV_GL_RENDERER) return (const LnvGLubyte *)g_mock_gl.renderer;
    if (name == LNV_GL_VENDOR) return (const LnvGLubyte *)g_mock_gl.vendor;
    return (const LnvGLubyte *)"";
}
static const LnvGLubyte *LNV_GL_APIENTRY mock_glGetStringi(LnvGLenum name, LnvGLuint idx)
{
    (void)name;
    (void)idx;
    return (const LnvGLubyte *)"";
}
static void LNV_GL_APIENTRY mock_glGetIntegerv(LnvGLenum pname, LnvGLint *data)
{
    switch (pname) {
    case LNV_GL_MAJOR_VERSION: *data = g_mock_gl.major; break;
    case LNV_GL_MINOR_VERSION: *data = g_mock_gl.minor; break;
    case LNV_GL_CONTEXT_PROFILE_MASK: *data = g_mock_gl.profile_mask; break;
    case LNV_GL_MAX_UNIFORM_BLOCK_SIZE: *data = g_mock_gl.max_ubo_size; break;
    case LNV_GL_MAX_VERTEX_ATTRIBS: *data = g_mock_gl.max_vertex_attribs; break;
    case LNV_GL_MAX_COLOR_ATTACHMENTS: *data = g_mock_gl.max_color_attachments; break;
    case LNV_GL_MAX_DRAW_BUFFERS: *data = g_mock_gl.max_draw_buffers; break;
    case LNV_GL_MAX_TEXTURE_IMAGE_UNITS: *data = g_mock_gl.max_tex_units; break;
    case LNV_GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT: *data = g_mock_gl.ubo_align; break;
    case LNV_GL_MAX_TEXTURE_SIZE: *data = 4096; break;
    case LNV_GL_MAX_ARRAY_TEXTURE_LAYERS: *data = 256; break;
    case LNV_GL_MAX_CUBE_MAP_TEXTURE_SIZE: *data = 4096; break;
    case LNV_GL_MAX_VERTEX_UNIFORM_BLOCKS: *data = 12; break;
    case LNV_GL_MAX_FRAGMENT_UNIFORM_BLOCKS: *data = 12; break;
    case LNV_GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS: *data = 16; break;
    case LNV_GL_MAX_SAMPLES: *data = 4; break;
    case LNV_GL_NUM_EXTENSIONS: *data = 0; break;
    default: *data = 0; break;
    }
}
static void LNV_GL_APIENTRY mock_glGetFloatv(LnvGLenum pname, LnvGLfloat *data)
{
    (void)pname;
    *data = 1.0f;
}
static void LNV_GL_APIENTRY mock_glDummy(void) {}

static void *mock_get_proc(const char *name, void *user)
{
    void *p = NULL;
    (void)user;
    if (g_mock_gl.missing_sym != NULL && strcmp(name, g_mock_gl.missing_sym) == 0) return NULL;
    if (strcmp(name, "glGetError") == 0) { LnvGLenum (LNV_GL_APIENTRY *f)(void) = mock_glGetError; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetString") == 0) { const LnvGLubyte *(LNV_GL_APIENTRY *f)(LnvGLenum) = mock_glGetString; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetStringi") == 0) { const LnvGLubyte *(LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLuint) = mock_glGetStringi; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetIntegerv") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLint *) = mock_glGetIntegerv; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetFloatv") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLfloat *) = mock_glGetFloatv; memcpy(&p, &f, sizeof(p)); return p; }
    {
        void (LNV_GL_APIENTRY *f)(void) = mock_glDummy;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
}

static void mock_gl_reset_valid_es3(void)
{
    memset(&g_mock_gl, 0, sizeof(g_mock_gl));
    g_mock_gl.version = "OpenGL ES 3.0 Mock";
    g_mock_gl.renderer = "Mock Adreno";
    g_mock_gl.vendor = "Mock";
    g_mock_gl.major = 3;
    g_mock_gl.minor = 0;
    g_mock_gl.max_ubo_size = 16384;
    g_mock_gl.max_vertex_attribs = 16;
    g_mock_gl.max_color_attachments = 4;
    g_mock_gl.max_draw_buffers = 4;
    g_mock_gl.max_tex_units = 16;
    g_mock_gl.ubo_align = 256;
}

static void test_gles3_loader_rejection(void)
{
    LnvContext *ctx = NULL;
    LnvGlProcs_ procs;
    LnvGlProbe_ probe;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* 1. Valid ES 3.0 succeeds. */
    mock_gl_reset_valid_es3();
    LNV_CHECK_OK(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe));
    LNV_CHECK(probe.is_es);
    LNV_CHECK(!probe.software);
    LNV_CHECK_EQ_INT(probe.major, 3);
    LNV_CHECK_EQ_INT(probe.minor, 0);

    /* 2. OpenGL ES 2.0 rejected (ADR-0020 §2.3). */
    mock_gl_reset_valid_es3();
    g_mock_gl.version = "OpenGL ES 2.0 Mock";
    g_mock_gl.major = 2;
    LNV_CHECK_EQ_INT(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe), LNV_ERR_UNSUPPORTED);

    /* 3. Desktop GL 3.2 rejected. */
    mock_gl_reset_valid_es3();
    g_mock_gl.version = "3.2.0 Core";
    g_mock_gl.major = 3;
    g_mock_gl.minor = 2;
    g_mock_gl.profile_mask = (LnvGLint)LNV_GL_CONTEXT_CORE_PROFILE_BIT;
    LNV_CHECK_EQ_INT(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe), LNV_ERR_UNSUPPORTED);

    /* 4. Desktop GL 3.3 Compatibility Profile (non-Core) rejected. */
    mock_gl_reset_valid_es3();
    g_mock_gl.version = "3.3.0 Compat";
    g_mock_gl.major = 3;
    g_mock_gl.minor = 3;
    g_mock_gl.profile_mask = 0x2; /* compatibility bit only */
    LNV_CHECK_EQ_INT(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe), LNV_ERR_UNSUPPORTED);

    /* 5. Valid Desktop GL 3.3 Core with software renderer recognized as software. */
    mock_gl_reset_valid_es3();
    g_mock_gl.version = "3.3 (Core Profile) Mesa 24.0";
    g_mock_gl.renderer = "llvmpipe (LLVM 17.0)";
    g_mock_gl.major = 3;
    g_mock_gl.minor = 3;
    g_mock_gl.profile_mask = (LnvGLint)LNV_GL_CONTEXT_CORE_PROFILE_BIT;
    LNV_CHECK_OK(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe));
    LNV_CHECK(!probe.is_es);
    LNV_CHECK(probe.software);

    /* 6. Baseline limit checks: UBO < 16384, bad UBO alignment, missing core proc -> LNV_ERR_UNSUPPORTED. */
    mock_gl_reset_valid_es3();
    g_mock_gl.max_ubo_size = 8192;
    LNV_CHECK_EQ_INT(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe), LNV_ERR_UNSUPPORTED);

    mock_gl_reset_valid_es3();
    g_mock_gl.ubo_align = 300;
    LNV_CHECK_EQ_INT(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe), LNV_ERR_UNSUPPORTED);

    mock_gl_reset_valid_es3();
    g_mock_gl.missing_sym = "glFenceSync";
    LNV_CHECK_EQ_INT(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe), LNV_ERR_UNSUPPORTED);

    lnv_context_destroy(ctx);
}

/* ==== Real GLES 3.0 / GL 3.3 Core device tests ================================================ */

static bool gles3_open_device_(LnvContext **out_ctx, LnvGpuDevice **out_dev)
{
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvResult r;
    if (lnv_context_create(NULL, out_ctx) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_context_create failed");
        return false;
    }
    dd.backend = LNV_GPU_BACKEND_GLES3;
#if defined(LNV_PLATFORM_LINUX)
    /* On Linux CI (headless Mesa llvmpipe), allow software renderer. */
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#else
    dd.flags = 0u;
#endif
    r = lnv_gpu_device_create(*out_ctx, &dd, out_dev);
#if defined(_WIN32)
    /* Headless Windows CI runners ship Microsoft GDI Generic GL 1.1 without WGL_ARB_create_context_profile. */
    if (r == LNV_ERR_UNSUPPORTED) {
        printf("  gles3 (win32): skipped device test (%s)\n", lnv_context_last_error(*out_ctx));
        lnv_context_destroy(*out_ctx);
        *out_ctx = NULL;
        *out_dev = NULL;
        return false;
    }
#endif
    if (r != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "lnv_gpu_device_create(GLES3) failed: %s (%s)",
                       lnv_result_name(r), lnv_context_last_error(*out_ctx));
        lnv_context_destroy(*out_ctx);
        *out_ctx = NULL;
        *out_dev = NULL;
        return false;
    }
    return true;
}

static void test_gles3_device_and_caps(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    uint32_t fi;

    if (!gles3_open_device_(&ctx, &dev)) return;
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));

    LNV_CHECK_EQ_INT((int)caps.backend, (int)LNV_GPU_BACKEND_GLES3);
    LNV_CHECK(caps.shader_format == LNV_GPU_SHADER_GLSL_ES3 || caps.shader_format == LNV_GPU_SHADER_GLSL_330);
    LNV_CHECK(caps.max_texture_2d >= 2048u);
    LNV_CHECK(caps.max_uniform_block_size >= 16384u);
    LNV_CHECK(caps.uniform_offset_alignment > 0u && caps.uniform_offset_alignment <= 256u);
    LNV_CHECK((256u % caps.uniform_offset_alignment) == 0u);
    /* ADR-0020 §5: compute, storage, and indirect draw must be honestly reported 0. */
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_COMPUTE) == 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_BUFFERS) == 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_STORAGE_TEXTURES) == 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_INDIRECT_DRAW) == 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_TEXTURE_CUBE_ARRAY) == 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_TEXTURE_2D_ARRAY_RENDER_TARGET) != 0u);

    /* Format features honesty. */
    for (fi = 1u; fi <= 19u; ++fi) {
        LnvGpuFormatFeatures ff = lnv_gpu_device_format_features(dev, (LnvGpuFormat)fi);
        LNV_CHECK((ff & LNV_GPU_FORMAT_FEATURE_STORAGE) == 0u);
    }
    {
        LnvGpuFormatFeatures rgba8 = lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_RGBA8_UNORM);
        LnvGpuFormatFeatures rgba16f = lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_RGBA16_FLOAT);
        LnvGpuFormatFeatures r32u = lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_R32_UINT);
        LnvGpuFormatFeatures d24s8 = lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_D24_UNORM_S8_UINT);
        LNV_CHECK((rgba8 & (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                            LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE)) ==
                  (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                   LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE));
        /* 16F blending is supported whenever 16F render targets are supported (no GL_EXT_float_blend gate). */
        if ((rgba16f & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET) != 0u) {
            LNV_CHECK((rgba16f & LNV_GPU_FORMAT_FEATURE_BLENDABLE) != 0u);
        }
        LNV_CHECK((r32u & LNV_GPU_FORMAT_FEATURE_FILTERABLE) == 0u);
        LNV_CHECK((r32u & LNV_GPU_FORMAT_FEATURE_BLENDABLE) == 0u);
        LNV_CHECK((r32u & LNV_GPU_FORMAT_FEATURE_MSAA_RESOLVE) == 0u);
        LNV_CHECK((d24s8 & LNV_GPU_FORMAT_FEATURE_DEPTH_STENCIL) != 0u);
    }

    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gles3_buffer_upload_copy_readback(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer src = {0u}, mid = {0u}, rb = {0u};
    unsigned char init_data[256];
    unsigned char got[256];
    uint32_t i, f;

    if (!gles3_open_device_(&ctx, &dev)) return;
    for (i = 0u; i < 256u; ++i) init_data[i] = (unsigned char)((i * 37u + 11u) & 0xFFu);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u;
    bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, init_data, &src) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &mid) == LNV_OK);

    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* Initial data -> copy -> readback. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_buffer(cmd, src, 0u, mid, 0u, 256u);
        lnv_gpu_cmd_copy_buffer(cmd, mid, 0u, rb, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    memset(got, 0, sizeof(got));
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, got, 256u) == LNV_OK);
    LNV_CHECK(memcmp(init_data, got, 256u) == 0);

    /* Per-frame upload ring across 4 frames (exercises sync ring wrap & upload_flush via buffer_update). */
    for (f = 0u; f < 4u; ++f) {
        LnvGpuCommandBuffer *cmd = NULL;
        unsigned char expected[128];
        for (i = 0u; i < 128u; ++i) expected[i] = (unsigned char)((f * 53u + i * 7u) & 0xFFu);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_update(dev, mid, 64u, expected, 128u) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_buffer(cmd, mid, 64u, rb, 64u, 128u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(got, 0, sizeof(got));
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 64u, got, 128u) == LNV_OK);
        LNV_CHECK(memcmp(expected, got, 128u) == 0);
    }

    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_buffer_destroy(dev, mid);
    lnv_gpu_buffer_destroy(dev, src);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gles3_texture_clear_upload_readback(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture tex_rgba = {0u}, tex_r8 = {0u}, tex_rg8 = {0u}, tex_u32 = {0u};
    LnvGpuBuffer rb = {0u};
    unsigned char buf[256u * 16u];

    if (!gles3_open_device_(&ctx, &dev)) return;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(buf);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* 1. RGBA8_UNORM with 2 mip levels: clear mip 0 to (200, 100, 50, 255) and mip 1 to (10, 20, 30, 255). */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 8u;
    td.height = 8u;
    td.mip_levels = 2u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST |
               LNV_GPU_TEXTURE_SAMPLED;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex_rgba) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg;

        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = tex_rgba;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        ca.clear[0] = 200.0f / 255.0f;
        ca.clear[1] = 100.0f / 255.0f;
        ca.clear[2] = 50.0f / 255.0f;
        ca.clear[3] = 1.0f;
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        /* Clear mip 1 (4x4). */
        ca.mip_level = 1u;
        ca.clear[0] = 10.0f / 255.0f;
        ca.clear[1] = 20.0f / 255.0f;
        ca.clear[2] = 30.0f / 255.0f;
        ca.clear[3] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        memset(&reg, 0, sizeof(reg));
        reg.width = 8u;
        reg.height = 8u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_rgba, &reg, rb, 0u, 256u);

        reg.mip = 1u;
        reg.width = 4u;
        reg.height = 4u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_rgba, &reg, rb, 256u * 8u, 256u);

        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, buf, sizeof(buf)) == LNV_OK);
    LNV_CHECK_EQ_INT((int)buf[0], 200);
    LNV_CHECK_EQ_INT((int)buf[1], 100);
    LNV_CHECK_EQ_INT((int)buf[2], 50);
    LNV_CHECK_EQ_INT((int)buf[3], 255);
    /* Mip 1 starts at offset 256 * 8. */
    LNV_CHECK_EQ_INT((int)buf[256u * 8u + 0u], 10);
    LNV_CHECK_EQ_INT((int)buf[256u * 8u + 1u], 20);
    LNV_CHECK_EQ_INT((int)buf[256u * 8u + 2u], 30);
    LNV_CHECK_EQ_INT((int)buf[256u * 8u + 3u], 255);

    /* 2. R8_UNORM, RG8_UNORM, and R32_UINT (tests ES3 safe non-RGBA glReadPixels repack path!). */
    {
        unsigned char r8_init[16] = {12u, 34u, 56u, 78u, 90u, 111u, 122u, 133u,
                                     144u, 155u, 166u, 177u, 188u, 199u, 210u, 221u};
        unsigned char rg8_init[32];
        LnvGpuTextureData init_d;
        uint32_t k;
        for (k = 0u; k < 32u; ++k) rg8_init[k] = (unsigned char)(k * 7u + 3u);

        td.width = 4u;
        td.height = 4u;
        td.mip_levels = 1u;
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        memset(&init_d, 0, sizeof(init_d));
        init_d.data = r8_init;
        init_d.row_pitch = 4u;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_d, &tex_r8) == LNV_OK);

        td.format = LNV_GPU_FORMAT_RG8_UNORM;
        init_d.data = rg8_init;
        init_d.row_pitch = 8u;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_d, &tex_rg8) == LNV_OK);

        td.format = LNV_GPU_FORMAT_R32_UINT;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex_u32) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        {
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuColorAttachment ca;
            LnvGpuRenderPassDesc rp;
            LnvGpuTextureRegion reg;
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);

            /* Clear R32_UINT to 4242u. */
            memset(&ca, 0, sizeof(ca));
            ca.texture = tex_u32;
            ca.load = LNV_GPU_LOAD_CLEAR;
            ca.store = LNV_GPU_STORE_STORE;
            ca.clear[0] = 4242.0f;
            memset(&rp, 0, sizeof(rp));
            rp.size = (uint32_t)sizeof(rp);
            rp.color = &ca;
            rp.color_count = 1u;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);

            memset(&reg, 0, sizeof(reg));
            reg.width = 4u;
            reg.height = 4u;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_r8, &reg, rb, 0u, 256u);
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_rg8, &reg, rb, 256u * 4u, 256u);
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex_u32, &reg, rb, 256u * 8u, 256u);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        }
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, buf, sizeof(buf)) == LNV_OK);
        for (k = 0u; k < 4u; ++k) {
            LNV_CHECK(memcmp(buf + k * 256u, r8_init + k * 4u, 4u) == 0);
            LNV_CHECK(memcmp(buf + 256u * 4u + k * 256u, rg8_init + k * 8u, 8u) == 0);
        }
        {
            uint32_t uval = 0u;
            memcpy(&uval, buf + 256u * 8u, sizeof(uval));
            LNV_CHECK_EQ_INT((int)uval, 4242);
        }
    }

    lnv_gpu_texture_destroy(dev, tex_u32);
    lnv_gpu_texture_destroy(dev, tex_rg8);
    lnv_gpu_texture_destroy(dev, tex_r8);
    lnv_gpu_texture_destroy(dev, tex_rgba);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gles3_array_cube_copy_and_sampler(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuSamplerDesc sd;
    LnvGpuTexture arr = {0u}, cube = {0u}, dst = {0u};
    LnvGpuSampler smp = {0u};
    LnvGpuBuffer rb = {0u};
    unsigned char buf[256u * 12u];

    if (!gles3_open_device_(&ctx, &dev)) return;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(buf);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* 2D_ARRAY with 3 layers. */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.width = 4u;
    td.height = 4u;
    td.array_layers = 3u;
    td.mip_levels = 1u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_SAMPLED;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &arr) == LNV_OK);

    /* CUBE (6 faces). */
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE;
    td.array_layers = 6u;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &cube) == LNV_OK);

    /* Destination 2D texture for COPY_TEXTURE blit. */
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &dst) == LNV_OK);

    /* Sampler with anisotropy clamp (B-09). */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.min_filter = LNV_GPU_FILTER_LINEAR;
    sd.mag_filter = LNV_GPU_FILTER_LINEAR;
    sd.mip_filter = LNV_GPU_FILTER_LINEAR;
    sd.address_u = LNV_GPU_ADDRESS_REPEAT;
    sd.address_v = LNV_GPU_ADDRESS_MIRROR_REPEAT;
    sd.address_w = LNV_GPU_ADDRESS_CLAMP_TO_EDGE;
    sd.max_anisotropy = 8u;
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &sd, &smp) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg_s, reg_d;

        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &ca;
        rp.color_count = 1u;

        /* Clear array layer 2 to (30, 180, 90, 255). */
        memset(&ca, 0, sizeof(ca));
        ca.texture = arr;
        ca.array_layer = 2u;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        ca.clear[0] = 30.0f / 255.0f;
        ca.clear[1] = 180.0f / 255.0f;
        ca.clear[2] = 90.0f / 255.0f;
        ca.clear[3] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        /* Clear cube face 5 to (220, 40, 160, 255). */
        ca.texture = cube;
        ca.array_layer = 5u;
        ca.clear[0] = 220.0f / 255.0f;
        ca.clear[1] = 40.0f / 255.0f;
        ca.clear[2] = 160.0f / 255.0f;
        ca.clear[3] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        /* Copy array layer 2 -> dst via COPY_TEXTURE. */
        memset(&reg_s, 0, sizeof(reg_s));
        reg_s.layer = 2u;
        reg_s.width = 4u;
        reg_s.height = 4u;
        memset(&reg_d, 0, sizeof(reg_d));
        reg_d.width = 4u;
        reg_d.height = 4u;
        lnv_gpu_cmd_copy_texture(cmd, arr, &reg_s, dst, &reg_d);

        lnv_gpu_cmd_copy_texture_to_buffer(cmd, dst, &reg_d, rb, 0u, 256u);
        reg_s.layer = 5u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, cube, &reg_s, rb, 256u * 4u, 256u);

        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, buf, sizeof(buf)) == LNV_OK);
    LNV_CHECK_EQ_INT((int)buf[0], 30);
    LNV_CHECK_EQ_INT((int)buf[1], 180);
    LNV_CHECK_EQ_INT((int)buf[2], 90);
    LNV_CHECK_EQ_INT((int)buf[3], 255);
    LNV_CHECK_EQ_INT((int)buf[256u * 4u + 0u], 220);
    LNV_CHECK_EQ_INT((int)buf[256u * 4u + 1u], 40);
    LNV_CHECK_EQ_INT((int)buf[256u * 4u + 2u], 160);
    LNV_CHECK_EQ_INT((int)buf[256u * 4u + 3u], 255);

    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_texture_destroy(dev, dst);
    lnv_gpu_texture_destroy(dev, cube);
    lnv_gpu_texture_destroy(dev, arr);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void gles3_clear_and_read_rgba_(LnvGpuDevice *dev, LnvGpuTexture tex, LnvGpuBuffer rb,
                                       uint8_t r, uint8_t g, uint8_t b, uint8_t a, unsigned char out[4])
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvGpuTextureRegion reg;
    unsigned char raw[256];

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = tex;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[0] = (float)r / 255.0f;
    ca.clear[1] = (float)g / 255.0f;
    ca.clear[2] = (float)b / 255.0f;
    ca.clear[3] = (float)a / 255.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&reg, 0, sizeof(reg));
    reg.width = 4u;
    reg.height = 4u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, 256u);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, raw, 16u) == LNV_OK);
    memcpy(out, raw, 4u);
}

/* PR #326 review #1 & #2: two coexisting devices, interleaved context switching, destroy one -> other still renders. */
static void test_gles3_multi_device_and_context_switch(void)
{
    LnvContext *ctx1 = NULL, *ctx2 = NULL;
    LnvGpuDevice *dev1 = NULL, *dev2 = NULL;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture t1 = {0u}, t2 = {0u};
    LnvGpuBuffer rb1 = {0u}, rb2 = {0u};
    unsigned char px[4];

    if (!gles3_open_device_(&ctx1, &dev1)) return;
    LNV_REQUIRE(gles3_open_device_(&ctx2, &dev2));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 4u;
    td.height = 4u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * 4u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;

    LNV_REQUIRE(lnv_gpu_texture_create(dev1, &td, NULL, &t1) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(dev1, &bd, NULL, &rb1) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_texture_create(dev2, &td, NULL, &t2) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(dev2, &bd, NULL, &rb2) == LNV_OK);

    /* Interleave operations across dev1 and dev2 to force real context switches between calls. */
    gles3_clear_and_read_rgba_(dev1, t1, rb1, 10u, 20u, 30u, 255u, px);
    LNV_CHECK_EQ_INT((int)px[0], 10);
    LNV_CHECK_EQ_INT((int)px[1], 20);
    LNV_CHECK_EQ_INT((int)px[2], 30);

    gles3_clear_and_read_rgba_(dev2, t2, rb2, 40u, 80u, 120u, 255u, px);
    LNV_CHECK_EQ_INT((int)px[0], 40);
    LNV_CHECK_EQ_INT((int)px[1], 80);
    LNV_CHECK_EQ_INT((int)px[2], 120);

    gles3_clear_and_read_rgba_(dev1, t1, rb1, 90u, 100u, 110u, 255u, px);
    LNV_CHECK_EQ_INT((int)px[0], 90);
    LNV_CHECK_EQ_INT((int)px[1], 100);
    LNV_CHECK_EQ_INT((int)px[2], 110);

    /* Destroy dev1 while dev2 is alive: must NOT terminate shared EGLDisplay or break dev2. */
    lnv_gpu_buffer_destroy(dev1, rb1);
    lnv_gpu_texture_destroy(dev1, t1);
    lnv_gpu_device_destroy(dev1);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx1), 0u);
    lnv_context_destroy(ctx1);

    /* dev2 must continue rendering and reading back cleanly after dev1's teardown. */
    gles3_clear_and_read_rgba_(dev2, t2, rb2, 200u, 150u, 50u, 255u, px);
    LNV_CHECK_EQ_INT((int)px[0], 200);
    LNV_CHECK_EQ_INT((int)px[1], 150);
    LNV_CHECK_EQ_INT((int)px[2], 50);
    LNV_CHECK_EQ_INT((int)px[3], 255);

    lnv_gpu_buffer_destroy(dev2, rb2);
    lnv_gpu_texture_destroy(dev2, t2);
    lnv_gpu_device_destroy(dev2);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx2), 0u);
    lnv_context_destroy(ctx2);
}

/* PR #326 review #3 & #5: SOFTWARE flag enforcement + exact minimum readback size & sentinel preservation + 16F readback. */
static void test_gles3_software_flag_and_min_readback_bounds(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;

    if (!gles3_open_device_(&ctx, &dev)) return;
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);

    /* 1. Verify SOFTWARE / REQUIRE_HARDWARE flags are strictly enforced against actual renderer. */
    {
        LnvContext *ctx_chk = NULL;
        LnvGpuDevice *dev_chk = NULL;
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LNV_REQUIRE(lnv_context_create(NULL, &ctx_chk) == LNV_OK);
        dd.backend = LNV_GPU_BACKEND_GLES3;
        dd.flags = caps.software ? LNV_GPU_DEVICE_REQUIRE_HARDWARE : LNV_GPU_DEVICE_SOFTWARE;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create(ctx_chk, &dd, &dev_chk), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(dev_chk == NULL);
        lnv_context_destroy(ctx_chk);
    }

    /* 2. R8_UNORM (non-direct 1-channel repack on ES): exact minimum buffer pitch*(h-1) + row_bytes (no OOB),
     *    and larger sentinel-filled buffer ensuring padding/trailing bytes remain untouched 0xA5. */
    {
        const uint32_t W = 8u, H = 3u, PITCH = 256u;
        const size_t min_sz = (size_t)PITCH * (size_t)(H - 1u) + (size_t)W; /* 520 bytes (multiple of 4, < 768) */
        const size_t big_sz = (size_t)PITCH * (size_t)H + 64u;
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvGpuTexture tex = {0u};
        LnvGpuBuffer rb_min = {0u}, rb_big = {0u}, sent_src = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg;
        unsigned char init_sentinel[256u * 3u + 64u];
        unsigned char out_min[256u * 2u + 8u];
        unsigned char out_big[256u * 3u + 64u];
        uint32_t row, col;

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_R8_UNORM;
        td.width = W;
        td.height = H;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = (uint64_t)min_sz;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb_min) == LNV_OK);

        bd.byte_size = (uint64_t)big_sz;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb_big) == LNV_OK);

        memset(init_sentinel, 0xA5, sizeof(init_sentinel));
        bd.usage = LNV_GPU_BUFFER_COPY_SRC;
        bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, init_sentinel, &sent_src) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_buffer(cmd, sent_src, 0u, rb_big, 0u, (uint64_t)big_sz);
        memset(&ca, 0, sizeof(ca));
        ca.texture = tex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = 0.5f; /* ~128 */
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        memset(&reg, 0, sizeof(reg));
        reg.width = W;
        reg.height = H;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb_min, 0u, PITCH);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb_big, 0u, PITCH);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(out_min, 0, sizeof(out_min));
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb_min, 0u, out_min, (uint64_t)min_sz) == LNV_OK);
        for (row = 0u; row < H; ++row) {
            for (col = 0u; col < W; ++col) {
                unsigned char v = out_min[row * PITCH + col];
                LNV_CHECK(v >= 126u && v <= 129u);
            }
        }

        memset(out_big, 0, sizeof(out_big));
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb_big, 0u, out_big, (uint64_t)big_sz) == LNV_OK);
        for (row = 0u; row < H; ++row) {
            for (col = 0u; col < W; ++col) {
                unsigned char v = out_big[row * PITCH + col];
                LNV_CHECK(v >= 126u && v <= 129u);
            }
            for (col = W; col < PITCH; ++col) {
                LNV_CHECK_EQ_INT((int)out_big[row * PITCH + col], 0xA5);
            }
        }
        for (col = (uint32_t)(PITCH * H); col < (uint32_t)big_sz; ++col) {
            LNV_CHECK_EQ_INT((int)out_big[col], 0xA5);
        }

        lnv_gpu_buffer_destroy(dev, sent_src);
        lnv_gpu_buffer_destroy(dev, rb_big);
        lnv_gpu_buffer_destroy(dev, rb_min);
        lnv_gpu_texture_destroy(dev, tex);
    }

    /* 3. RGBA16_FLOAT readback (exercises ES GL_IMPLEMENTATION_COLOR_READ_TYPE / f32->f16 conversion fallback). */
    if ((lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_RGBA16_FLOAT) & LNV_GPU_FORMAT_FEATURE_RENDER_TARGET) != 0u) {
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        LnvGpuTexture tex = {0u};
        LnvGpuBuffer rb = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg;
        uint16_t halfs[4];

        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
        td.width = 4u;
        td.height = 4u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 256u * 4u;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = tex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = 1.0f;   /* 0x3C00 */
        ca.clear[1] = 0.5f;   /* 0x3800 */
        ca.clear[2] = 0.0f;   /* 0x0000 */
        ca.clear[3] = 2.0f;   /* 0x4000 */
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        memset(&reg, 0, sizeof(reg));
        reg.width = 4u;
        reg.height = 4u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, halfs, sizeof(halfs)) == LNV_OK);
        LNV_CHECK_EQ_INT((int)halfs[0], 0x3C00);
        LNV_CHECK_EQ_INT((int)halfs[1], 0x3800);
        LNV_CHECK_EQ_INT((int)halfs[2], 0x0000);
        LNV_CHECK_EQ_INT((int)halfs[3], 0x4000);

        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, tex);
    }

    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

#if defined(LNV_PLATFORM_LINUX)
/* PR #326 review #6: exercise GLX context creation and Xlib error-handler guard when DISPLAY is set (e.g. Xvfb). */
static void test_gles3_glx_context_under_x11(void)
{
    const char *dpy = getenv("DISPLAY");
    LnvContext *ctx = NULL;
    LnvGlPlatformCtx_ *plat = NULL;
    LnvGlProcs_ gl;
    LnvGlProbe_ probe;
    LnvResult r;

    if (dpy == NULL || dpy[0] == '\0') {
        printf("  SKIP gpu.gles3.glx_context_under_x11: DISPLAY not set (run under xvfb-run to cover GLX)\n");
        return;
    }
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    r = lnv_gles3_ctx_create_glx_(ctx, 0u, &plat);
    LNV_REQUIRE(r == LNV_OK && plat != NULL);
    LNV_CHECK(!plat->is_es);
    LNV_CHECK(plat->is_current != NULL && plat->is_current(plat));
    LNV_REQUIRE(lnv_gles3_load_and_probe_(ctx, plat->get_proc, plat->get_proc_user, &gl, &probe) == LNV_OK);
    LNV_CHECK(!probe.is_es);
    LNV_CHECK(probe.major > 3 || (probe.major == 3 && probe.minor >= 3));
    plat->destroy(plat);
    lnv_context_destroy(ctx);
}
#endif

LNV_TEST_SUITE(gpu_gles3) = {
    {"gpu.gles3.loader_version_and_limit_rejection", test_gles3_loader_rejection},
    {"gpu.gles3.device_and_caps", test_gles3_device_and_caps},
    {"gpu.gles3.buffer_upload_copy_readback", test_gles3_buffer_upload_copy_readback},
    {"gpu.gles3.texture_clear_upload_readback", test_gles3_texture_clear_upload_readback},
    {"gpu.gles3.array_cube_copy_and_sampler", test_gles3_array_cube_copy_and_sampler},
    {"gpu.gles3.multi_device_and_context_switch", test_gles3_multi_device_and_context_switch},
    {"gpu.gles3.software_flag_and_min_readback_bounds", test_gles3_software_flag_and_min_readback_bounds},
#if defined(LNV_PLATFORM_LINUX)
    {"gpu.gles3.glx_context_under_x11", test_gles3_glx_context_under_x11},
#endif
};
LNV_TEST_SUITE_COUNT(gpu_gles3);
