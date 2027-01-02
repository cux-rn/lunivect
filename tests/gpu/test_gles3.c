/*
 * Lunivect GPU - OpenGL ES 3.0 / Desktop OpenGL 3.3 Core backend tests (T7-GPU-01 Part 1 / 3a).
 * SPDX-License-Identifier: MIT
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "gles3_gl_defs.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/gpu_gles3.h"
#include "shaders/generated/basic.h"

extern bool lnv_gpu_android_auto_should_try_vulkan_(int api_level, const char **out_reason);
extern const char *lnv_gpu_android_vk_blacklist_reason_(uint32_t vendor_id, const char *device_name,
                                                        uint32_t driver_version);
extern uint32_t lnv_gpu_desktop_auto_candidates_(bool is_windows, bool is_linux, bool is_apple,
                                                 uint32_t avail_mask, LnvGpuBackend out[4]);
extern bool lnv_gpu_set_probe_quiet_(bool quiet);
extern const char *lnv_gpu_probe_last_error_(void);
extern LnvResult lnv_gpu_init_fail_(LnvContext *ctx, LnvResult result, const char *fmt, ...) LNV_PRINTF_FORMAT(3, 4);

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_LINUX)
#  include <dlfcn.h>
#  include <unistd.h>
#endif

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
    LnvGLint timer_bits;             /* of GL_TIMESTAMP */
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
static void LNV_GL_APIENTRY mock_glGetQueryiv(LnvGLenum target, LnvGLenum pname, LnvGLint *data)
{
    *data = target == LNV_GL_TIMESTAMP && pname == LNV_GL_QUERY_COUNTER_BITS ? g_mock_gl.timer_bits : 0;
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
    if (strcmp(name, "glGetQueryiv") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLenum, LnvGLint *) = mock_glGetQueryiv; memcpy(&p, &f, sizeof(p)); return p; }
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
    {
        static const LnvGLint bits[][2] = {{0, 0}, {29, 0}, {30, 30}, {64, 64}, {65, 0}};       /* what it says, what is made of it */
        uint32_t i;
        for (i = 0u; i < LNV_ARRAY_COUNT(bits); ++i) {
            g_mock_gl.timer_bits = bits[i][0];
            LNV_CHECK_OK(lnv_gles3_load_and_probe_(ctx, mock_get_proc, NULL, &procs, &probe));
            LNV_CHECK_EQ_U64(probe.timestamp_bits, (uint64_t)bits[i][1]);
        }
    }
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

static bool gles3_is_wslg_surfaceless_(const LnvGpuDevice *dev, const LnvGpuCaps *caps)
{
#if defined(LNV_PLATFORM_LINUX)
    const char *x_dpy = getenv("DISPLAY");
    const char *wl_dpy = getenv("WAYLAND_DISPLAY");
    if (x_dpy != NULL && x_dpy[0] != '\0' && wl_dpy != NULL && wl_dpy[0] != '\0' &&
        caps != NULL && caps->software && !lnv_gles3_has_window_surface_for_test_(dev)) {
        return true;
    }
#else
    (void)dev;
    (void)caps;
#endif
    return false;
}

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
        const size_t min_sz = (size_t)PITCH * (size_t)(H - 1u) + (size_t)W;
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
        ca.clear[0] = 0.5f;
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
        ca.clear[0] = 1.0f;
        ca.clear[1] = 0.5f;
        ca.clear[2] = 0.0f;
        ca.clear[3] = 2.0f;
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

static void test_gles3_first_instance_base_vertex_and_recovery(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    LnvGpuShaderDesc sd;
    LnvGpuShader vs = {0}, fs = {0};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuPipeline pipe = {0};
    LnvGpuTextureDesc td;
    LnvGpuTexture arr = {0}, rt = {0};
    LnvGpuSamplerDesc smpd;
    LnvGpuSampler smp = {0};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0}, ib = {0}, inst_b = {0}, rb = {0};
    typedef struct G3Vtx_ { float x, y, u, v; } G3Vtx_;
    typedef struct G3Inst_ { float ox, oy, sx, sy, layer; } G3Inst_;
    /* First 4 vertices are dummy offscreen, next 4 vertices (base_vertex = 4) form a full-quad. */
    static const G3Vtx_ k_verts[8] = {
        {-2.0f, -2.0f, 0, 0}, {-2.0f, -2.0f, 0, 0}, {-2.0f, -2.0f, 0, 0}, {-2.0f, -2.0f, 0, 0},
        {-1.0f,  1.0f, 0, 0}, { 1.0f,  1.0f, 1, 0}, { 1.0f, -1.0f, 1, 1}, {-1.0f, -1.0f, 0, 1},
    };
    static const uint16_t k_idx[6] = {0, 1, 2, 0, 2, 3};
    static const G3Inst_ k_inst[3] = {
        {-0.5f,  0.0f, 0.5f, 1.0f, 0.0f}, /* instance 0: red */
        {-0.5f,  0.0f, 0.5f, 1.0f, 1.0f}, /* instance 1 (first_instance=1): green on left half */
        { 0.5f,  0.0f, 0.5f, 1.0f, 2.0f}, /* instance 2 (first_instance=2): blue on right half */
    };
    static const unsigned char k_l0[4] = {255, 0, 0, 255};
    static const unsigned char k_l1[4] = {0, 255, 0, 255};
    static const unsigned char k_l2[4] = {0, 0, 255, 255};
    LnvGpuTextureData init[3];
    static const LnvGpuVertexBufferLayout k_vbl[2] = {
        {sizeof(G3Vtx_), LNV_GPU_STEP_VERTEX},
        {sizeof(G3Inst_), LNV_GPU_STEP_INSTANCE},
    };
    static const LnvGpuVertexAttribute k_va[4] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
        {2u, LNV_GPU_VERTEX_FLOAT4, 0u, 1u},
        {3u, LNV_GPU_VERTEX_FLOAT, 16u, 1u},
    };
    int round;

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);

    LNV_REQUIRE(lnv_shader_basic_vs_array(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    LNV_REQUIRE(lnv_shader_basic_ps_tex_array(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.vertex_buffers = k_vbl;
    pd.vertex_buffer_count = 2u;
    pd.attributes = k_va;
    pd.attribute_count = 4u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 1u;
    td.height = 1u;
    td.array_layers = 3u;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    memset(init, 0, sizeof(init));
    init[0].data = k_l0; init[0].row_pitch = 4u;
    init[1].data = k_l1; init[1].row_pitch = 4u;
    init[2].data = k_l2; init[2].row_pitch = 4u;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, init, &arr) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u;
    td.height = 16u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &smpd, &smp) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_verts);
    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_verts, &vb) == LNV_OK);
    bd.byte_size = sizeof(k_idx);
    bd.usage = LNV_GPU_BUFFER_INDEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_idx, &ib) == LNV_OK);
    bd.byte_size = sizeof(k_inst);
    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_inst, &inst_b) == LNV_OK);
    bd.byte_size = 256u * 16u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* Round 0: direct draw_indexed with base_vertex=4 & first_instance=1/2.
     * Round 1: repeat after simulated device loss + recover (re-uploading data per RFC-0001). */
    for (round = 0; round < 2; ++round) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry bge[2];
        LnvGpuBindGroupDesc bgd;
        LnvGpuTextureRegion reg;
        unsigned char px[256u * 16u];

        if (round == 1) {
            LNV_REQUIRE(lnv_gpu_device_simulate_loss(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_device_recover(dev) == LNV_OK);
            LNV_CHECK_EQ_U64(lnv_gpu_device_generation(dev), 1u);
        }

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        if (round == 1) {
            uint32_t ly;
            LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb, 0u, k_verts, sizeof(k_verts)) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_buffer_update(dev, ib, 0u, k_idx, sizeof(k_idx)) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_buffer_update(dev, inst_b, 0u, k_inst, sizeof(k_inst)) == LNV_OK);
            for (ly = 0u; ly < 3u; ++ly) {
                memset(&reg, 0, sizeof(reg));
                reg.layer = ly;
                reg.width = 1u;
                reg.height = 1u;
                LNV_REQUIRE(lnv_gpu_texture_update(dev, arr, &reg, init[ly].data, 4u) == LNV_OK);
            }
        }
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 1u, inst_b, 0u);
        lnv_gpu_cmd_set_index_buffer(cmd, ib, 0u, LNV_GPU_INDEX_U16);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 1u;
        bge[0].sampler = smp;
        bge[1].binding = 2u;
        bge[1].texture = arr;
        bgd.entries = bge;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        /* Draw instance 1 (green, left) and instance 2 (blue, right) using base_vertex = 4. */
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, 4, 1u);
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, 4, 2u);
        lnv_gpu_cmd_end_render_pass(cmd);

        memset(&reg, 0, sizeof(reg));
        reg.width = 16u;
        reg.height = 16u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, px, sizeof(px)) == LNV_OK);
        /* Left half (x=4, y=8): green from instance 1 */
        LNV_CHECK_EQ_INT((int)px[8u * 256u + 4u * 4u + 0u], 0);
        LNV_CHECK_EQ_INT((int)px[8u * 256u + 4u * 4u + 1u], 255);
        LNV_CHECK_EQ_INT((int)px[8u * 256u + 4u * 4u + 2u], 0);
        /* Right half (x=12, y=8): blue from instance 2 */
        LNV_CHECK_EQ_INT((int)px[8u * 256u + 12u * 4u + 0u], 0);
        LNV_CHECK_EQ_INT((int)px[8u * 256u + 12u * 4u + 1u], 0);
        LNV_CHECK_EQ_INT((int)px[8u * 256u + 12u * 4u + 2u], 255);
    }

    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_buffer_destroy(dev, inst_b);
    lnv_gpu_buffer_destroy(dev, ib);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_texture_destroy(dev, arr);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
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

/* ==== Real 3-platform swapchain pixel-verification tests (PR #327 review #1–#8) =============== */

typedef struct G3ScVtx_ {
    float x, y, z;
    float r, g, b, a;
} G3ScVtx_;

static void g3sc_make_quad_(G3ScVtx_ out[6], float x0, float y0, float x1, float y1, float z,
                            float r, float g, float b, float a)
{
    /* CCW in NDC: (x0,y1) top-left, (x1,y1) top-right, (x1,y0) bottom-right, (x0,y0) bottom-left */
    G3ScVtx_ tl = {x0, y1, z, r, g, b, a};
    G3ScVtx_ tr = {x1, y1, z, r, g, b, a};
    G3ScVtx_ br = {x1, y0, z, r, g, b, a};
    G3ScVtx_ bl = {x0, y0, z, r, g, b, a};
    out[0] = tl; out[1] = bl; out[2] = br;
    out[3] = tl; out[4] = br; out[5] = tr;
}

static bool g3sc_px_near_(const unsigned char *img, uint32_t w, uint32_t h, uint32_t x, uint32_t y,
                          int er, int eg, int eb, int tol)
{
    const unsigned char *p;
    int dr, dg, db;
    if (img == NULL || x >= w || y >= h) return false;
    p = img + ((size_t)y * (size_t)w + (size_t)x) * 4u;
    dr = (int)p[0] - er; if (dr < 0) dr = -dr;
    dg = (int)p[1] - eg; if (dg < 0) dg = -dg;
    db = (int)p[2] - eb; if (db < 0) db = -db;
    if (dr > tol || dg > tol || db > tol) {
        printf("  SWAPCHAIN PIXEL MISMATCH at (%u,%u) in %ux%u: got=(%u,%u,%u,%u) expect=(%d,%d,%d) tol=%d\n",
               x, y, w, h, p[0], p[1], p[2], p[3], er, eg, eb, tol);
        return false;
    }
    return true;
}

#if defined(LNV_PLATFORM_WINDOWS)
typedef struct G3TestWin_ {
    HWND hwnd;
    uint32_t w;
    uint32_t h;
} G3TestWin_;

static bool g3tw_create_(G3TestWin_ *tw, uint32_t w, uint32_t h)
{
    memset(tw, 0, sizeof(*tw));
    tw->hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, (int)w, (int)h,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
    if (tw->hwnd == NULL) return false;
    tw->w = w;
    tw->h = h;
    return true;
}

static void g3tw_destroy_(G3TestWin_ *tw)
{
    if (tw->hwnd != NULL) { DestroyWindow(tw->hwnd); tw->hwnd = NULL; }
}

static bool g3tw_resize_(G3TestWin_ *tw, uint32_t w, uint32_t h)
{
    if (!SetWindowPos(tw->hwnd, NULL, 0, 0, (int)w, (int)h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) return false;
    tw->w = w;
    tw->h = h;
    return true;
}

static LnvNativeSurface g3tw_surface_(const G3TestWin_ *tw)
{
    LnvNativeSurface s;
    memset(&s, 0, sizeof(s));
    s.kind = LNV_NATIVE_SURFACE_WIN32;
    s.window = tw->hwnd;
    return s;
}

/* Read back the presented GL_FRONT buffer of the hidden Win32 HWND (converted to top-down RGBA). */
static bool g3tw_read_presented_(const G3TestWin_ *tw, unsigned char *out_rgba)
{
    typedef HGLRC (WINAPI *PfnWglGetCurCtx)(void);
    typedef HDC (WINAPI *PfnWglGetCurDC)(void);
    typedef BOOL (WINAPI *PfnWglMakeCur)(HDC, HGLRC);
    typedef void (WINAPI *PfnGlReadBuf)(LnvGLenum);
    typedef void (WINAPI *PfnGlPixelStorei)(LnvGLenum, LnvGLint);
    typedef void (WINAPI *PfnGlReadPx)(LnvGLint, LnvGLint, LnvGLsizei, LnvGLsizei, LnvGLenum, LnvGLenum, void *);
    HMODULE gl_dll = GetModuleHandleW(L"opengl32.dll");
    PfnWglGetCurCtx p_get_ctx = NULL;
    PfnWglGetCurDC p_get_dc = NULL;
    PfnWglMakeCur p_make_cur = NULL;
    PfnGlReadBuf p_read_buf = NULL;
    PfnGlPixelStorei p_ps = NULL;
    PfnGlReadPx p_read_px = NULL;
    HGLRC cur_ctx;
    HDC prev_dc, win_dc;
    unsigned char *raw;
    size_t row_bytes = (size_t)tw->w * 4u;
    uint32_t y;
    FARPROC fp;

    if (gl_dll == NULL || tw->hwnd == NULL || out_rgba == NULL) return false;
    fp = GetProcAddress(gl_dll, "wglGetCurrentContext"); memcpy(&p_get_ctx, &fp, sizeof(fp));
    fp = GetProcAddress(gl_dll, "wglGetCurrentDC"); memcpy(&p_get_dc, &fp, sizeof(fp));
    fp = GetProcAddress(gl_dll, "wglMakeCurrent"); memcpy(&p_make_cur, &fp, sizeof(fp));
    fp = GetProcAddress(gl_dll, "glReadBuffer"); memcpy(&p_read_buf, &fp, sizeof(fp));
    fp = GetProcAddress(gl_dll, "glPixelStorei"); memcpy(&p_ps, &fp, sizeof(fp));
    fp = GetProcAddress(gl_dll, "glReadPixels"); memcpy(&p_read_px, &fp, sizeof(fp));
    if (!p_get_ctx || !p_get_dc || !p_make_cur || !p_read_buf || !p_ps || !p_read_px) return false;

    cur_ctx = p_get_ctx();
    prev_dc = p_get_dc();
    if (cur_ctx == NULL) return false;
    win_dc = GetDC(tw->hwnd);
    if (win_dc == NULL) return false;
    if (!p_make_cur(win_dc, cur_ctx)) { ReleaseDC(tw->hwnd, win_dc); return false; }

    raw = (unsigned char *)malloc(row_bytes * (size_t)tw->h);
    if (raw == NULL) {
        p_make_cur(prev_dc, cur_ctx);
        ReleaseDC(tw->hwnd, win_dc);
        return false;
    }
    p_read_buf(0x0404u /* GL_FRONT */);
    p_ps(LNV_GL_PACK_ALIGNMENT, 1);
    p_read_px(0, 0, (LnvGLsizei)tw->w, (LnvGLsizei)tw->h, LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, raw);
    p_read_buf(0x0405u /* GL_BACK */);
    p_make_cur(prev_dc, cur_ctx);
    ReleaseDC(tw->hwnd, win_dc);

    /* GL window FBO 0 has row 0 at bottom and row h-1 at top -> flip to top-down out_rgba. */
    for (y = 0u; y < tw->h; ++y) {
        memcpy(out_rgba + (size_t)y * row_bytes, raw + (size_t)(tw->h - 1u - y) * row_bytes, row_bytes);
    }
    free(raw);
    return true;
}

#elif defined(LNV_PLATFORM_ANDROID)
typedef void G3AImageReader_;
typedef void G3AImage_;
typedef int32_t (*PfnAImgReaderNew)(int32_t w, int32_t h, int32_t fmt, int32_t max_imgs, G3AImageReader_ **out);
typedef void (*PfnAImgReaderDel)(G3AImageReader_ *r);
typedef int32_t (*PfnAImgReaderGetWin)(G3AImageReader_ *r, void **out_win);
typedef int32_t (*PfnAImgReaderAcq)(G3AImageReader_ *r, G3AImage_ **out_img);
typedef void (*PfnAImgDel)(G3AImage_ *img);
typedef int32_t (*PfnAImgGetPlaneData)(const G3AImage_ *img, int plane, uint8_t **data, int *len);
typedef int32_t (*PfnAImgGetPlaneRowStride)(const G3AImage_ *img, int plane, int32_t *stride);
typedef int32_t (*PfnAImgGetPlanePxStride)(const G3AImage_ *img, int plane, int32_t *stride);

typedef struct G3TestWin_ {
    void *lib_media;
    G3AImageReader_ *reader;
    void *anwin;
    uint32_t w;
    uint32_t h;
    PfnAImgReaderDel p_del;
    PfnAImgReaderAcq p_acq;
    PfnAImgDel p_img_del;
    PfnAImgGetPlaneData p_data;
    PfnAImgGetPlaneRowStride p_rstride;
    PfnAImgGetPlanePxStride p_pstride;
} G3TestWin_;

static bool g3tw_create_(G3TestWin_ *tw, uint32_t w, uint32_t h)
{
    PfnAImgReaderNew p_new = NULL;
    PfnAImgReaderGetWin p_get_win = NULL;
    void *s;
    memset(tw, 0, sizeof(*tw));
    tw->lib_media = dlopen("libmediandk.so", RTLD_NOW | RTLD_LOCAL);
    if (tw->lib_media == NULL) return false;
    s = dlsym(tw->lib_media, "AImageReader_new"); memcpy(&p_new, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImageReader_delete"); memcpy(&tw->p_del, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImageReader_getWindow"); memcpy(&p_get_win, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImageReader_acquireLatestImage"); memcpy(&tw->p_acq, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImage_delete"); memcpy(&tw->p_img_del, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImage_getPlaneData"); memcpy(&tw->p_data, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImage_getPlaneRowStride"); memcpy(&tw->p_rstride, &s, sizeof(s));
    s = dlsym(tw->lib_media, "AImage_getPlanePixelStride"); memcpy(&tw->p_pstride, &s, sizeof(s));
    if (!p_new || !tw->p_del || !p_get_win || !tw->p_acq || !tw->p_img_del || !tw->p_data || !tw->p_rstride || !tw->p_pstride) {
        dlclose(tw->lib_media);
        tw->lib_media = NULL;
        return false;
    }
    /* AIMAGE_FORMAT_RGBA_8888 = 1 */
    if (p_new((int32_t)w, (int32_t)h, 1, 4, &tw->reader) != 0 || tw->reader == NULL) {
        dlclose(tw->lib_media);
        tw->lib_media = NULL;
        return false;
    }
    if (p_get_win(tw->reader, &tw->anwin) != 0 || tw->anwin == NULL) {
        tw->p_del(tw->reader);
        dlclose(tw->lib_media);
        memset(tw, 0, sizeof(*tw));
        return false;
    }
    tw->w = w;
    tw->h = h;
    return true;
}

static void g3tw_destroy_(G3TestWin_ *tw)
{
    if (tw->reader != NULL && tw->p_del != NULL) { tw->p_del(tw->reader); tw->reader = NULL; }
    if (tw->lib_media != NULL) { dlclose(tw->lib_media); tw->lib_media = NULL; }
    tw->anwin = NULL;
}

static LnvNativeSurface g3tw_surface_(const G3TestWin_ *tw)
{
    LnvNativeSurface s;
    memset(&s, 0, sizeof(s));
    s.kind = LNV_NATIVE_SURFACE_ANDROID;
    s.window = tw->anwin;
    return s;
}

static bool g3tw_read_presented_(const G3TestWin_ *tw, unsigned char *out_rgba)
{
    G3AImage_ *img = NULL;
    uint8_t *data = NULL;
    int len = 0;
    int32_t rstride = 0, pstride = 0;
    int tries;
    uint32_t y, x;
    for (tries = 0; tries < 60; ++tries) {
        if (tw->p_acq(tw->reader, &img) == 0 && img != NULL) break;
        usleep(5000);
    }
    if (img == NULL) return false;
    if (tw->p_data(img, 0, &data, &len) != 0 || data == NULL ||
        tw->p_rstride(img, 0, &rstride) != 0 || tw->p_pstride(img, 0, &pstride) != 0 ||
        rstride <= 0 || pstride < 4) {
        tw->p_img_del(img);
        return false;
    }
    for (y = 0u; y < tw->h; ++y) {
        const uint8_t *src_row = data + (size_t)y * (size_t)rstride;
        unsigned char *dst_row = out_rgba + (size_t)y * (size_t)tw->w * 4u;
        for (x = 0u; x < tw->w; ++x) {
            const uint8_t *sp = src_row + (size_t)x * (size_t)pstride;
            dst_row[x * 4u + 0u] = sp[0];
            dst_row[x * 4u + 1u] = sp[1];
            dst_row[x * 4u + 2u] = sp[2];
            dst_row[x * 4u + 3u] = sp[3];
        }
    }
    tw->p_img_del(img);
    return true;
}

#elif defined(LNV_PLATFORM_LINUX)
typedef struct G3XImageFuncs_ {
    void *create_image;
    int (*destroy_image)(void *);
    unsigned long (*get_pixel)(void *, int, int);
} G3XImageFuncs_;

typedef struct G3XImage_ {
    int width, height;
    int xoffset;
    int format;
    char *data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask;
    unsigned long green_mask;
    unsigned long blue_mask;
    void *obdata;
    G3XImageFuncs_ f;
} G3XImage_;

typedef void *(*PfnTestXOpenDisplay)(const char *);
typedef int (*PfnTestXCloseDisplay)(void *);
typedef int (*PfnTestXDefaultScreen)(void *);
typedef unsigned long (*PfnTestXRootWindow)(void *, int);
typedef unsigned long (*PfnTestXCreateSimpleWindow)(void *, unsigned long, int, int, unsigned int, unsigned int,
                                                    unsigned int, unsigned long, unsigned long);
typedef int (*PfnTestXDestroyWindow)(void *, unsigned long);
typedef int (*PfnTestXMapWindow)(void *, unsigned long);
typedef int (*PfnTestXResizeWindow)(void *, unsigned long, unsigned int, unsigned int);
typedef int (*PfnTestXSync)(void *, int);
typedef G3XImage_ *(*PfnTestXGetImage)(void *, unsigned long, int, int, unsigned int, unsigned int, unsigned long, int);

typedef struct G3TestWin_ {
    void *lib_x11;
    void *dpy;
    unsigned long win;
    uint32_t w;
    uint32_t h;
    PfnTestXCloseDisplay p_close;
    PfnTestXDestroyWindow p_destroy;
    PfnTestXResizeWindow p_resize;
    PfnTestXSync p_sync;
    PfnTestXGetImage p_get_img;
} G3TestWin_;

static unsigned char g3x_extract_chan_(unsigned long px, unsigned long mask)
{
    unsigned shift = 0u;
    if (mask == 0ul) return 0u;
    while (((mask >> shift) & 1ul) == 0ul && shift < 32u) shift++;
    return (unsigned char)((px & mask) >> shift);
}

static bool g3tw_create_(G3TestWin_ *tw, uint32_t w, uint32_t h)
{
    const char *env_dpy = getenv("DISPLAY");
    PfnTestXOpenDisplay p_open = NULL;
    PfnTestXDefaultScreen p_scr = NULL;
    PfnTestXRootWindow p_root = NULL;
    PfnTestXCreateSimpleWindow p_cwin = NULL;
    PfnTestXMapWindow p_map = NULL;
    void *s;
    memset(tw, 0, sizeof(*tw));
    if (env_dpy == NULL || env_dpy[0] == '\0') return false;
    tw->lib_x11 = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    if (tw->lib_x11 == NULL) return false;
    s = dlsym(tw->lib_x11, "XOpenDisplay"); memcpy(&p_open, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XCloseDisplay"); memcpy(&tw->p_close, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XDefaultScreen"); memcpy(&p_scr, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XRootWindow"); memcpy(&p_root, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XCreateSimpleWindow"); memcpy(&p_cwin, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XDestroyWindow"); memcpy(&tw->p_destroy, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XMapWindow"); memcpy(&p_map, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XResizeWindow"); memcpy(&tw->p_resize, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XSync"); memcpy(&tw->p_sync, &s, sizeof(s));
    s = dlsym(tw->lib_x11, "XGetImage"); memcpy(&tw->p_get_img, &s, sizeof(s));
    if (!p_open || !tw->p_close || !p_scr || !p_root || !p_cwin || !tw->p_destroy || !p_map || !tw->p_resize ||
        !tw->p_sync || !tw->p_get_img) {
        dlclose(tw->lib_x11);
        tw->lib_x11 = NULL;
        return false;
    }
    tw->dpy = p_open(NULL);
    if (tw->dpy == NULL) { dlclose(tw->lib_x11); tw->lib_x11 = NULL; return false; }
    tw->win = p_cwin(tw->dpy, p_root(tw->dpy, p_scr(tw->dpy)), 0, 0, w, h, 0u, 0ul, 0ul);
    if (tw->win == 0ul) { tw->p_close(tw->dpy); dlclose(tw->lib_x11); memset(tw, 0, sizeof(*tw)); return false; }
    p_map(tw->dpy, tw->win);
    tw->p_sync(tw->dpy, 0);
    tw->w = w;
    tw->h = h;
    return true;
}

static void g3tw_destroy_(G3TestWin_ *tw)
{
    if (tw->dpy != NULL) {
        if (tw->win != 0ul && tw->p_destroy != NULL) tw->p_destroy(tw->dpy, tw->win);
        if (tw->p_sync != NULL) tw->p_sync(tw->dpy, 0);
        if (tw->p_close != NULL) tw->p_close(tw->dpy);
    }
    if (tw->lib_x11 != NULL) dlclose(tw->lib_x11);
    memset(tw, 0, sizeof(*tw));
}

static bool g3tw_resize_(G3TestWin_ *tw, uint32_t w, uint32_t h)
{
    if (tw->dpy == NULL || tw->win == 0ul) return false;
    tw->p_resize(tw->dpy, tw->win, w, h);
    tw->p_sync(tw->dpy, 0);
    tw->w = w;
    tw->h = h;
    return true;
}

static LnvNativeSurface g3tw_surface_(const G3TestWin_ *tw)
{
    LnvNativeSurface s;
    memset(&s, 0, sizeof(s));
    s.kind = LNV_NATIVE_SURFACE_XLIB;
    s.display = tw->dpy;
    s.window_id = (uint64_t)tw->win;
    return s;
}

static bool g3tw_read_presented_(const G3TestWin_ *tw, unsigned char *out_rgba)
{
    G3XImage_ *img;
    uint32_t y, x;
    if (tw->dpy == NULL || tw->win == 0ul) return false;
    tw->p_sync(tw->dpy, 0);
    img = tw->p_get_img(tw->dpy, tw->win, 0, 0, tw->w, tw->h, ~0ul, 2 /* ZPixmap */);
    if (img == NULL) return false;
    for (y = 0u; y < tw->h; ++y) {
        for (x = 0u; x < tw->w; ++x) {
            unsigned long px = img->f.get_pixel(img, (int)x, (int)y);
            unsigned char *dp = out_rgba + ((size_t)y * (size_t)tw->w + (size_t)x) * 4u;
            dp[0] = g3x_extract_chan_(px, img->red_mask);
            dp[1] = g3x_extract_chan_(px, img->green_mask);
            dp[2] = g3x_extract_chan_(px, img->blue_mask);
            dp[3] = 255u;
        }
    }
    img->f.destroy_image(img);
    return true;
}
#endif

#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_LINUX)
static void test_gles3_swapchain_render_and_depth_msaa(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    G3TestWin_ win1, win2;
    LnvGpuSwapchain *sc1 = NULL, *sc2 = NULL;
    LnvGpuSwapchainDesc scd;
    LnvGpuShader vs = {0u}, fs_col = {0u}, fs_fc = {0u};
    LnvGpuPipeline pipe_nod = {0u}, pipe_fc = {0u}, pipe_depth = {0u}, pipe_msaa = {0u};
    LnvGpuBuffer vb = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    static const LnvGpuVertexBufferLayout k_vbl[1] = {{sizeof(G3ScVtx_), LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT3, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT4, 12u, 0u},
    };
    static const char k_vs_es[] =
        "#version 300 es\n"
        "uniform highp vec4 u_lnv_ndc_fix;\n"
        "layout(location = 0) in vec3 in_pos;\n"
        "layout(location = 1) in vec4 in_col;\n"
        "out vec4 v_col;\n"
        "void main() {\n"
        "    v_col = in_col;\n"
        "    gl_Position = vec4(in_pos, 1.0);\n"
        "    gl_Position.y *= u_lnv_ndc_fix.x;\n"
        "    gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;\n"
        "}\n";
    static const char k_vs_330[] =
        "#version 330 core\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "layout(location = 0) in vec3 in_pos;\n"
        "layout(location = 1) in vec4 in_col;\n"
        "out vec4 v_col;\n"
        "void main() {\n"
        "    v_col = in_col;\n"
        "    gl_Position = vec4(in_pos, 1.0);\n"
        "    gl_Position.y *= u_lnv_ndc_fix.x;\n"
        "    gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;\n"
        "}\n";
    static const char k_fs_col_es[] =
        "#version 300 es\n"
        "precision highp float;\n"
        "in vec4 v_col;\n"
        "out vec4 out_col;\n"
        "void main() { out_col = v_col; }\n";
    static const char k_fs_col_330[] =
        "#version 330 core\n"
        "in vec4 v_col;\n"
        "out vec4 out_col;\n"
        "void main() { out_col = v_col; }\n";
    /* Fragment shader verifying u_lnv_ndc_fix.w (PR #327 review #2): outputs BLUE when top-down fy in [0, 32),
     * MAGENTA if fy < 0 (catches u_lnv_ndc_fix.w == 0 bug), ORANGE if fy >= 32 (catches Y-flip bug). */
    static const char k_fs_fc_es[] =
        "#version 300 es\n"
        "precision highp float;\n"
        "uniform highp vec4 u_lnv_ndc_fix;\n"
        "in vec4 v_col;\n"
        "out vec4 out_col;\n"
        "void main() {\n"
        "    float fy = (u_lnv_ndc_fix.x > 0.0) ? (u_lnv_ndc_fix.w - gl_FragCoord.y) : gl_FragCoord.y;\n"
        "    if (fy < 0.0) out_col = vec4(1.0, 0.0, 1.0, 1.0);\n"
        "    else if (fy < 32.0) out_col = vec4(0.0, 0.0, 1.0, 1.0);\n"
        "    else out_col = vec4(1.0, 0.5, 0.0, 1.0);\n"
        "}\n";
    static const char k_fs_fc_330[] =
        "#version 330 core\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "in vec4 v_col;\n"
        "out vec4 out_col;\n"
        "void main() {\n"
        "    float fy = (u_lnv_ndc_fix.x > 0.0) ? (u_lnv_ndc_fix.w - gl_FragCoord.y) : gl_FragCoord.y;\n"
        "    if (fy < 0.0) out_col = vec4(1.0, 0.0, 1.0, 1.0);\n"
        "    else if (fy < 32.0) out_col = vec4(0.0, 0.0, 1.0, 1.0);\n"
        "    else out_col = vec4(1.0, 0.5, 0.0, 1.0);\n"
        "}\n";
    bool is_es;
    unsigned char img[96u * 64u * 4u];
    G3ScVtx_ verts[24];

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    if (gles3_is_wslg_surfaceless_(dev, &caps)) {
        printf("  SKIP gpu.gles3.swapchain_render_and_depth_msaa: WSLg-style dual DISPLAY + WAYLAND_DISPLAY with software surfaceless EGL\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }
    if (!g3tw_create_(&win1, 64u, 64u)) {
        printf("  SKIP gpu.gles3.swapchain_render_and_depth_msaa: native test window unavailable (e.g. headless without DISPLAY)\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }

    is_es = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3);

    /* Compile VS + color FS + gl_FragCoord.y check FS */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.stage = LNV_GPU_STAGE_VERTEX;
    sd.format = caps.shader_format;
    sd.code = is_es ? (const void *)k_vs_es : (const void *)k_vs_330;
    sd.code_size = is_es ? (sizeof(k_vs_es) - 1u) : (sizeof(k_vs_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);

    sd.stage = LNV_GPU_STAGE_FRAGMENT;
    sd.code = is_es ? (const void *)k_fs_col_es : (const void *)k_fs_col_330;
    sd.code_size = is_es ? (sizeof(k_fs_col_es) - 1u) : (sizeof(k_fs_col_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs_col) == LNV_OK);

    sd.code = is_es ? (const void *)k_fs_fc_es : (const void *)k_fs_fc_330;
    sd.code_size = is_es ? (sizeof(k_fs_fc_es) - 1u) : (sizeof(k_fs_fc_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs_fc) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs_col;
    pd.vertex_buffers = k_vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_nod) == LNV_OK);

    pd.fragment_shader = fs_fc;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_fc) == LNV_OK);

    {
        LnvGpuDepthStencilState ds;
        memset(&ds, 0, sizeof(ds));
        ds.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
        ds.depth_test = true;
        ds.depth_write = true;
        ds.depth_compare = LNV_GPU_COMPARE_LESS;
        pd.fragment_shader = fs_col;
        pd.depth_stencil = &ds;
        LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_depth) == LNV_OK);
    }

    if (caps.max_msaa_samples >= 4u) {
        pd.depth_stencil = NULL;
        pd.sample_count = 4u;
        LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_msaa) == LNV_OK);
    }

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(verts);
    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &vb) == LNV_OK);

    /* Create swapchain 1 on win1 (64x64) */
    memset(&scd, 0, sizeof(scd));
    scd.size = (uint32_t)sizeof(scd);
    scd.surface = g3tw_surface_(&win1);
    scd.width = 64u;
    scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc1) == LNV_OK);

    /* ---- Subtest A: direct FBO 0 clear + viewport + scissor + gl_FragCoord.y (asymmetric) ---- */
    {
        LnvGpuTexture stex = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;

        g3sc_make_quad_(&verts[0], -1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 1.0f, 0.0f, 0.0f, 1.0f); /* RED */
        g3sc_make_quad_(&verts[6], -1.0f, -1.0f, 1.0f, 1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 1.0f); /* GREEN */
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb, 0u, verts, sizeof(G3ScVtx_) * 12u) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc1, &stex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);

        memset(&ca, 0, sizeof(ca));
        ca.texture = stex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = 20.0f / 255.0f; ca.clear[1] = 20.0f / 255.0f; ca.clear[2] = 20.0f / 255.0f; ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);

        /* Top-left viewport (0, 0, 32, 32): RED */
        lnv_gpu_cmd_set_viewport(cmd, 0.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_nod);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

        /* Top-right viewport (32, 0, 32, 32): gl_FragCoord.y shader -> BLUE only if fy in [0, 32) */
        lnv_gpu_cmd_set_viewport(cmd, 32.0f, 0.0f, 32.0f, 32.0f, 0.0f, 1.0f);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_fc);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

        /* Bottom-right viewport (32, 32, 32, 32) + inner scissor (38, 38, 20, 20): GREEN */
        lnv_gpu_cmd_set_viewport(cmd, 32.0f, 32.0f, 32.0f, 32.0f, 0.0f, 1.0f);
        lnv_gpu_cmd_set_scissor(cmd, 38u, 38u, 20u, 20u);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_nod);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, sizeof(G3ScVtx_) * 6u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);

        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_present(sc1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(img, 0, sizeof(img));
        LNV_REQUIRE(g3tw_read_presented_(&win1, img));
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 16u, 16u, 255, 0, 0, 4));     /* top-left: RED */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 48u, 16u, 0, 0, 255, 4));     /* top-right: BLUE (FragCoord.y OK) */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 16u, 48u, 20, 20, 20, 4));    /* bottom-left: CLEAR GRAY */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 48u, 48u, 0, 255, 0, 4));     /* bottom-right inside scissor: GREEN */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 34u, 34u, 20, 20, 20, 4));    /* bottom-right outside scissor: GRAY */
    }

    /* ---- Subtest B: direct FBO 0 pass -> depth-tested LOAD_LOAD pass (promotion) + MSAA resolve ---- */
    {
        LnvGpuTextureDesc dtd;
        LnvGpuTexture depth_tex = {0u};
        LnvGpuTexture stex = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuDepthStencilAttachment da;
        LnvGpuRenderPassDesc rp;

        memset(&dtd, 0, sizeof(dtd));
        dtd.size = (uint32_t)sizeof(dtd);
        dtd.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
        dtd.width = 64u;
        dtd.height = 64u;
        dtd.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &dtd, NULL, &depth_tex) == LNV_OK);

        /* Quad 0: top half FAR RED (z=0.8), Quad 1: top-left NEAR CYAN (z=0.2), Quad 2: top-left FARTHER MAGENTA (z=0.9) */
        g3sc_make_quad_(&verts[0],  -1.0f, 0.0f, 1.0f, 1.0f, 0.8f, 1.0f, 0.0f, 0.0f, 1.0f);
        g3sc_make_quad_(&verts[6],  -1.0f, 0.0f, 0.0f, 1.0f, 0.2f, 0.0f, 1.0f, 1.0f, 1.0f);
        g3sc_make_quad_(&verts[12], -1.0f, 0.0f, 0.0f, 1.0f, 0.9f, 1.0f, 0.0f, 1.0f, 1.0f);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb, 0u, verts, sizeof(G3ScVtx_) * 18u) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc1, &stex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);

        /* Pass 1: direct FBO 0 clear to YELLOW */
        memset(&ca, 0, sizeof(ca));
        ca.texture = stex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = 1.0f; ca.clear[1] = 1.0f; ca.clear[2] = 0.0f; ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);

        /* Pass 2: LOAD_LOAD swapchain + depth attachment (promotes FBO 0 YELLOW to backing_tex, runs real depth test) */
        ca.load = LNV_GPU_LOAD_LOAD;
        memset(&da, 0, sizeof(da));
        da.texture = depth_tex;
        da.depth_load = LNV_GPU_LOAD_CLEAR;
        da.depth_store = LNV_GPU_STORE_DONT_CARE;
        da.clear_depth = 1.0f;
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_depth);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 18u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_present(sc1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(img, 0, sizeof(img));
        LNV_REQUIRE(g3tw_read_presented_(&win1, img));
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 16u, 16u, 0, 255, 255, 4));   /* top-left: NEAR CYAN wins over 0.8 & 0.9 */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 48u, 16u, 255, 0, 0, 4));     /* top-right: FAR RED */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 32u, 48u, 255, 255, 0, 4));   /* bottom: YELLOW promoted from FBO 0! */

        lnv_gpu_texture_destroy(dev, depth_tex);
    }

    /* MSAA 4x resolve directly to swapchain texture */
    if (pipe_msaa.id != 0u) {
        LnvGpuTextureDesc mtd;
        LnvGpuTexture msaa_tex = {0u};
        LnvGpuTexture stex = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;

        memset(&mtd, 0, sizeof(mtd));
        mtd.size = (uint32_t)sizeof(mtd);
        mtd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        mtd.width = 64u;
        mtd.height = 64u;
        mtd.sample_count = 4u;
        mtd.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &mtd, NULL, &msaa_tex) == LNV_OK);

        g3sc_make_quad_(&verts[0], -1.0f, 0.0f, 1.0f, 1.0f, 0.5f, 1.0f, 1.0f, 1.0f, 1.0f); /* top half WHITE */
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb, 0u, verts, sizeof(G3ScVtx_) * 6u) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc1, &stex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);

        memset(&ca, 0, sizeof(ca));
        ca.texture = msaa_tex;
        ca.resolve_texture = stex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = 128.0f / 255.0f; ca.clear[1] = 0.0f; ca.clear[2] = 200.0f / 255.0f; ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_msaa);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_present(sc1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(img, 0, sizeof(img));
        LNV_REQUIRE(g3tw_read_presented_(&win1, img));
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 32u, 16u, 255, 255, 255, 4)); /* top: WHITE */
        LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 32u, 48u, 128, 0, 200, 4));   /* bottom: PURPLE */
        lnv_gpu_texture_destroy(dev, msaa_tex);
    }

    /* ---- Subtest C: resize, destroy + recreate, and two simultaneous windows ---- */
    {
        LnvGpuTexture st1 = {0u}, st2 = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        uint32_t rw = 96u, rh = 48u;

#if defined(LNV_PLATFORM_ANDROID)
        /* Exercise resize call first, then recreate AImageReader with the new dimensions (AImageReader size is immutable). */
        LNV_REQUIRE(lnv_gpu_swapchain_resize(sc1, rw, rh) == LNV_OK);
        lnv_gpu_swapchain_destroy(sc1);
        sc1 = NULL;
        g3tw_destroy_(&win1);
        LNV_REQUIRE(g3tw_create_(&win1, rw, rh));
        scd.surface = g3tw_surface_(&win1);
        scd.width = rw;
        scd.height = rh;
        LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc1) == LNV_OK);
#else
        LNV_REQUIRE(g3tw_resize_(&win1, rw, rh));
        LNV_REQUIRE(lnv_gpu_swapchain_resize(sc1, rw, rh) == LNV_OK);
        /* Also test destroy + recreate on the same resized window. */
        lnv_gpu_swapchain_destroy(sc1);
        sc1 = NULL;
        scd.surface = g3tw_surface_(&win1);
        scd.width = rw;
        scd.height = rh;
        LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc1) == LNV_OK);
#endif

        /* Create second simultaneous window (48x48) */
        LNV_REQUIRE(g3tw_create_(&win2, 48u, 48u));
        scd.surface = g3tw_surface_(&win2);
        scd.width = 48u;
        scd.height = 48u;
        LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc2) == LNV_OK);

        /* sc1 (96x48): top CYAN, bottom ORANGE; sc2 (48x48): top GREEN, bottom BLUE */
        g3sc_make_quad_(&verts[0], -1.0f, 0.0f, 1.0f, 1.0f, 0.5f, 0.0f, 1.0f, 1.0f, 1.0f); /* CYAN */
        g3sc_make_quad_(&verts[6], -1.0f, 0.0f, 1.0f, 1.0f, 0.5f, 0.0f, 1.0f, 0.0f, 1.0f); /* GREEN */
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb, 0u, verts, sizeof(G3ScVtx_) * 12u) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc1, &st1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc2, &st2) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);

        memset(&ca, 0, sizeof(ca));
        ca.texture = st1;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[0] = 1.0f; ca.clear[1] = 0.5f; ca.clear[2] = 0.0f; ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_nod);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        ca.texture = st2;
        ca.clear[0] = 0.0f; ca.clear[1] = 0.0f; ca.clear[2] = 1.0f; ca.clear[3] = 1.0f;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_nod);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, sizeof(G3ScVtx_) * 6u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_present(sc1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_present(sc2) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(img, 0, sizeof(img));
        LNV_REQUIRE(g3tw_read_presented_(&win1, img));
        LNV_CHECK(g3sc_px_near_(img, rw, rh, 48u, 12u, 0, 255, 255, 4));     /* sc1 top: CYAN */
        LNV_CHECK(g3sc_px_near_(img, rw, rh, 48u, 36u, 255, 128, 0, 4));     /* sc1 bottom: ORANGE */

        memset(img, 0, sizeof(img));
        LNV_REQUIRE(g3tw_read_presented_(&win2, img));
        LNV_CHECK(g3sc_px_near_(img, 48u, 48u, 24u, 12u, 0, 255, 0, 4));     /* sc2 top: GREEN */
        LNV_CHECK(g3sc_px_near_(img, 48u, 48u, 24u, 36u, 0, 0, 255, 4));     /* sc2 bottom: BLUE */

        lnv_gpu_swapchain_destroy(sc2);
        g3tw_destroy_(&win2);
    }

    /* ---- Subtest D: incompatible window rejected cleanly at swapchain_create (PR #327 review #7) ---- */
#if defined(LNV_PLATFORM_WINDOWS)
    {
        HWND bad_hwnd = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 16, 16,
                                        NULL, NULL, GetModuleHandleW(NULL), NULL);
        if (bad_hwnd != NULL) {
            HDC bdc = GetDC(bad_hwnd);
            if (bdc != NULL) {
                PIXELFORMATDESCRIPTOR gpfd;
                int gpf;
                memset(&gpfd, 0, sizeof(gpfd));
                gpfd.nSize = (WORD)sizeof(gpfd);
                gpfd.nVersion = 1;
                gpfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_GDI;
                gpfd.iPixelType = PFD_TYPE_RGBA;
                gpfd.cColorBits = 32;
                gpf = ChoosePixelFormat(bdc, &gpfd);
                if (gpf != 0) {
                    DescribePixelFormat(bdc, gpf, (UINT)sizeof(gpfd), &gpfd);
                    if ((gpfd.dwFlags & PFD_SUPPORT_OPENGL) == 0u && SetPixelFormat(bdc, gpf, &gpfd)) {
                        LnvGpuSwapchain *bad_sc = NULL;
                        LnvGpuSwapchainDesc bscd;
                        memset(&bscd, 0, sizeof(bscd));
                        bscd.size = (uint32_t)sizeof(bscd);
                        bscd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
                        bscd.surface.window = bad_hwnd;
                        bscd.width = 16u;
                        bscd.height = 16u;
                        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(dev, &bscd, &bad_sc), LNV_ERR_UNSUPPORTED);
                        LNV_CHECK(bad_sc == NULL);
                    }
                }
                ReleaseDC(bad_hwnd, bdc);
            }
            DestroyWindow(bad_hwnd);
        }
    }
#elif defined(LNV_PLATFORM_LINUX)
    {
        LnvGpuSwapchain *bad_sc = NULL;
        LnvGpuSwapchainDesc bscd;
        memset(&bscd, 0, sizeof(bscd));
        bscd.size = (uint32_t)sizeof(bscd);
        bscd.surface.kind = LNV_NATIVE_SURFACE_XLIB;
        bscd.surface.display = win1.dpy;
        bscd.surface.window_id = 0x00FFFFFFu;
        bscd.width = 16u;
        bscd.height = 16u;
        LNV_CHECK(lnv_gpu_swapchain_create(dev, &bscd, &bad_sc) != LNV_OK);
        LNV_CHECK(bad_sc == NULL);
    }
#endif

    lnv_gpu_swapchain_destroy(sc1);
    g3tw_destroy_(&win1);
    lnv_gpu_buffer_destroy(dev, vb);
    if (pipe_msaa.id != 0u) lnv_gpu_pipeline_destroy(dev, pipe_msaa);
    lnv_gpu_pipeline_destroy(dev, pipe_depth);
    lnv_gpu_pipeline_destroy(dev, pipe_fc);
    lnv_gpu_pipeline_destroy(dev, pipe_nod);
    lnv_gpu_shader_destroy(dev, fs_fc);
    lnv_gpu_shader_destroy(dev, fs_col);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}
#endif

#if defined(LNV_PLATFORM_LINUX)
/* PR #327 review #7: under Wayland/Weston, mismatched wl_display must return LNV_ERR_UNSUPPORTED cleanly. */
static void test_gles3_swapchain_wayland_mismatch(void)
{
    typedef void *(*PfnWlDisplayConnect)(const char *);
    typedef void (*PfnWlDisplayDisconnect)(void *);
    const char *wl_env = getenv("WAYLAND_DISPLAY");
    void *lib_wl;
    PfnWlDisplayConnect p_connect = NULL;
    PfnWlDisplayDisconnect p_disconnect = NULL;
    void *wl_dpy;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuSwapchainDesc scd;
    void *s;

    if (wl_env == NULL || wl_env[0] == '\0') {
        printf("  SKIP gpu.gles3.swapchain_wayland_mismatch: WAYLAND_DISPLAY not set (run under weston)\n");
        return;
    }
    lib_wl = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
    if (lib_wl == NULL) return;
    s = dlsym(lib_wl, "wl_display_connect"); memcpy(&p_connect, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_display_disconnect"); memcpy(&p_disconnect, &s, sizeof(s));
    if (!p_connect || !p_disconnect) { dlclose(lib_wl); return; }
    wl_dpy = p_connect(NULL);
    LNV_REQUIRE(wl_dpy != NULL);

    if (gles3_open_device_(&ctx, &dev)) {
        memset(&scd, 0, sizeof(scd));
        scd.size = (uint32_t)sizeof(scd);
        scd.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
        scd.surface.display = wl_dpy;
        scd.surface.window = (void *)(uintptr_t)0x1234u; /* non-NULL placeholder rejected before wl_egl_window_create */
        scd.width = 64u;
        scd.height = 64u;
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(dev, &scd, &sc), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(sc == NULL);
        lnv_gpu_device_destroy(dev);
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
        lnv_context_destroy(ctx);
    }
    p_disconnect(wl_dpy);
    dlclose(lib_wl);
}
#endif

/* ==== Part 3c regression tests (PR #327 deferred #1–#7 + cache + invalidate + Wayland + AUTO) = */

typedef struct G3InvCapture_ {
    uint32_t calls;
    LnvGLenum last_target;
    LnvGLsizei last_count;
    LnvGLenum last_atts[8];
} G3InvCapture_;

static void g3_inv_hook_(LnvGLenum target, LnvGLsizei count, const LnvGLenum *atts, void *user)
{
    G3InvCapture_ *c = (G3InvCapture_ *)user;
    LnvGLsizei i;
    c->calls++;
    c->last_target = target;
    c->last_count = count;
    for (i = 0; i < count && i < 8; ++i) c->last_atts[i] = atts[i];
}

static bool g3_inv_has_(const G3InvCapture_ *c, LnvGLenum att)
{
    LnvGLsizei i;
    for (i = 0; i < c->last_count && i < 8; ++i) {
        if (c->last_atts[i] == att) return true;
    }
    return false;
}

/* PR #327 deferred #1: force make_current failure during device loss -> all GL handles zeroed,
 * then recover and verify depth-only shadow pipeline (dummy_fs) and syncs work cleanly. */
static void test_gles3_lost_context_zero_handles_and_recover(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    LnvGpuShaderDesc sd;
    LnvGpuShader vs_d = {0u}, vs_q = {0u}, fs_q = {0u};
    LnvGpuPipeline pipe_shadow = {0u}, pipe_sample = {0u};
    LnvGpuPipelineDesc pd;
    LnvGpuDepthStencilState ds;
    LnvGpuColorTarget ct;
    LnvGpuTextureDesc td;
    LnvGpuTexture depth_tex = {0u}, color_tex = {0u};
    LnvGpuSamplerDesc smpd;
    LnvGpuSampler smp = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb_d = {0u}, vb_q = {0u}, rb = {0u};
    typedef struct P3_ { float x, y, z; } P3_;
    typedef struct Q4_ { float x, y, u, v; } Q4_;
    static const P3_ k_shadow_tri[3] = {
        {-1.0f,  1.0f, 0.25f},
        {-1.0f, -1.0f, 0.25f},
        { 1.0f,  1.0f, 0.25f},
    };
    static const Q4_ k_quad[6] = {
        {-1.0f,  1.0f, 0.0f, 0.0f}, { 1.0f,  1.0f, 1.0f, 0.0f}, {-1.0f, -1.0f, 0.0f, 1.0f},
        {-1.0f, -1.0f, 0.0f, 1.0f}, { 1.0f,  1.0f, 1.0f, 0.0f}, { 1.0f, -1.0f, 1.0f, 1.0f},
    };
    static const char k_vs_d_es[] =
        "#version 300 es\n"
        "uniform highp vec4 u_lnv_ndc_fix;\n"
        "layout(location = 0) in vec3 in_pos;\n"
        "void main() {\n"
        "    gl_Position = vec4(in_pos, 1.0);\n"
        "    gl_Position.y *= u_lnv_ndc_fix.x;\n"
        "    gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;\n"
        "}\n";
    static const char k_vs_d_330[] =
        "#version 330 core\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "layout(location = 0) in vec3 in_pos;\n"
        "void main() {\n"
        "    gl_Position = vec4(in_pos, 1.0);\n"
        "    gl_Position.y *= u_lnv_ndc_fix.x;\n"
        "    gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;\n"
        "}\n";
    static const LnvGpuVertexBufferLayout k_vbl_d[1] = {{sizeof(P3_), LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va_d[1] = {{0u, LNV_GPU_VERTEX_FLOAT3, 0u, 0u}};
    static const LnvGpuVertexBufferLayout k_vbl_q[1] = {{sizeof(Q4_), LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va_q[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
    };
    bool is_es;
    int round;

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    is_es = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3);

    /* Create depth-only pipeline (allocates dummy_fs). */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.stage = LNV_GPU_STAGE_VERTEX;
    sd.format = caps.shader_format;
    sd.code = is_es ? (const void *)k_vs_d_es : (const void *)k_vs_d_330;
    sd.code_size = is_es ? (sizeof(k_vs_d_es) - 1u) : (sizeof(k_vs_d_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs_d) == LNV_OK);

    memset(&ds, 0, sizeof(ds));
    ds.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
    ds.depth_test = true;
    ds.depth_write = true;
    ds.depth_compare = LNV_GPU_COMPARE_LESS;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs_d;
    pd.vertex_buffers = k_vbl_d;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va_d;
    pd.attribute_count = 1u;
    pd.depth_stencil = &ds;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_shadow) == LNV_OK);

    LNV_REQUIRE(lnv_shader_basic_vs_main(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs_q) == LNV_OK);
    LNV_REQUIRE(lnv_shader_basic_ps_tex(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs_q) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs_q;
    pd.fragment_shader = fs_q;
    pd.vertex_buffers = k_vbl_q;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va_q;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_sample) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 16u; td.height = 16u;
    td.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &depth_tex) == LNV_OK);

    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &color_tex) == LNV_OK);

    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &smpd, &smp) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_shadow_tri);
    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_shadow_tri, &vb_d) == LNV_OK);
    bd.byte_size = sizeof(k_quad);
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_quad, &vb_q) == LNV_OK);
    bd.byte_size = 256u * 16u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    for (round = 0; round < 3; ++round) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuDepthStencilAttachment da;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry bge[2];
        LnvGpuBindGroupDesc bgd;
        LnvGpuTextureRegion reg;
        unsigned char px[256u * 16u];

        if (round == 1) {
            /* Force make_current failure during device loss release -> hits else branch. */
            lnv_gles3_force_make_current_fail_for_test_(dev, true);
            LNV_REQUIRE(lnv_gpu_device_simulate_loss(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_device_lost(dev) == LNV_OK);
            LNV_CHECK(lnv_gles3_handles_zero_for_test_(dev));
            lnv_gles3_force_make_current_fail_for_test_(dev, false);
            LNV_REQUIRE(lnv_gpu_device_recover(dev) == LNV_OK);
            LNV_CHECK_EQ_U64(lnv_gpu_device_generation(dev), 1u);
        }

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        if (round == 1) {
            LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb_d, 0u, k_shadow_tri, sizeof(k_shadow_tri)) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb_q, 0u, k_quad, sizeof(k_quad)) == LNV_OK);
        }
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);

        memset(&da, 0, sizeof(da));
        da.texture = depth_tex;
        da.depth_load = LNV_GPU_LOAD_CLEAR;
        da.depth_store = LNV_GPU_STORE_STORE;
        da.clear_depth = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_shadow);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb_d, 0u);
        lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        memset(&ca, 0, sizeof(ca));
        ca.texture = color_tex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_sample);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb_q, 0u);
        {
            static const float k_params[8] = {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
            lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, k_params, sizeof(k_params));
        }
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0u; bge[0].texture = depth_tex;
        bge[1].binding = 1u; bge[1].sampler = smp;
        bgd.entries = bge; bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        memset(&reg, 0, sizeof(reg));
        reg.width = 16u; reg.height = 16u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, color_tex, &reg, rb, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, px, sizeof(px)) == LNV_OK);
        /* Top-left (2, 2) covered by shadow tri (z=0.25 -> ~64); bottom-right (13, 13) clear depth (z=1.0 -> 255). */
        LNV_CHECK(px[2u * 256u + 2u * 4u] < 100u);
        LNV_CHECK(px[13u * 256u + 13u * 4u] > 240u);
    }

    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_buffer_destroy(dev, vb_q);
    lnv_gpu_buffer_destroy(dev, vb_d);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_texture_destroy(dev, color_tex);
    lnv_gpu_texture_destroy(dev, depth_tex);
    lnv_gpu_pipeline_destroy(dev, pipe_sample);
    lnv_gpu_pipeline_destroy(dev, pipe_shadow);
    lnv_gpu_shader_destroy(dev, fs_q);
    lnv_gpu_shader_destroy(dev, vs_q);
    lnv_gpu_shader_destroy(dev, vs_d);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* PR #327 deferred #6: test forced base_vertex fallback emulation (positive, valid negative, invalid negative). */
static void test_gles3_base_vertex_fallback_emulation(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    LnvGpuShaderDesc sd;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuPipeline pipe = {0u};
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0u}, ib = {0u}, rb = {0u};
    typedef struct BVtx_ { float x, y, u, v; } BVtx_;
    /* [0..3]: dummy offscreen; [4..7]: left-half quad; [8..11]: right-half quad */
    static const BVtx_ k_verts[12] = {
        {-2.0f, -2.0f, 0, 0}, {-2.0f, -2.0f, 0, 0}, {-2.0f, -2.0f, 0, 0}, {-2.0f, -2.0f, 0, 0},
        {-1.0f,  1.0f, 0, 0}, { 0.0f,  1.0f, 1, 0}, { 0.0f, -1.0f, 1, 1}, {-1.0f, -1.0f, 0, 1},
        { 0.0f,  1.0f, 0, 0}, { 1.0f,  1.0f, 1, 0}, { 1.0f, -1.0f, 1, 1}, { 0.0f, -1.0f, 0, 1},
    };
    static const uint16_t k_idx[6] = {0, 1, 2, 0, 2, 3};
    static const LnvGpuVertexBufferLayout k_vbl[1] = {{sizeof(BVtx_), LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
    };
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvGpuTextureRegion reg;
    unsigned char px[256u * 16u];

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    if ((caps.features & LNV_GPU_FEATURE_DRAW_BASE_VERTEX) == 0u) {
        printf("  SKIP gpu.gles3.base_vertex_fallback_emulation: device does not advertise DRAW_BASE_VERTEX\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }

    lnv_gles3_force_no_base_vertex_for_test_(dev, true);

    LNV_REQUIRE(lnv_shader_basic_vs_main(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    LNV_REQUIRE(lnv_shader_basic_ps_color(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.vertex_buffers = k_vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u; td.height = 16u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_verts);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_verts, &vb) == LNV_OK);
    bd.byte_size = sizeof(k_idx);
    bd.usage = LNV_GPU_BUFFER_INDEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_idx, &ib) == LNV_OK);
    bd.byte_size = 256u * 16u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* 1. Positive base_vertex = +4 (left half) and valid negative base_vertex = -2 with vb_offset = 10 * sizeof (right half = 8). */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = rt; ca.load = LNV_GPU_LOAD_CLEAR; ca.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_index_buffer(cmd, ib, 0u, LNV_GPU_INDEX_U16);
    {
        float red[8] = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        float green[8] = {0.0f, 1.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, red, sizeof(red));
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, 4, 0u);

        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, (uint64_t)10u * sizeof(BVtx_));
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, green, sizeof(green));
        lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, -2, 0u);
    }
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&reg, 0, sizeof(reg)); reg.width = 16u; reg.height = 16u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, px, sizeof(px)) == LNV_OK);
    LNV_CHECK_EQ_INT((int)px[8u * 256u + 4u * 4u + 0u], 255);
    LNV_CHECK_EQ_INT((int)px[8u * 256u + 4u * 4u + 1u], 0);
    LNV_CHECK_EQ_INT((int)px[8u * 256u + 12u * 4u + 0u], 0);
    LNV_CHECK_EQ_INT((int)px[8u * 256u + 12u * 4u + 1u], 255);

    /* 2. Negative base_vertex = -2 with vb_offset = 0 yields negative offset -> LNV_ERR_INVALID_ARGUMENT. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
    lnv_gpu_cmd_set_index_buffer(cmd, ib, 0u, LNV_GPU_INDEX_U16);
    {
        float blue[8] = {0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, blue, sizeof(blue));
    }
    lnv_gpu_cmd_draw_indexed(cmd, 6u, 1u, 0u, -2, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_CHECK(!lnv_gpu_device_is_lost(dev));

    lnv_gles3_force_no_base_vertex_for_test_(dev, false);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_buffer_destroy(dev, ib);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* Part 3c: state cache hit verification + invalidation + glInvalidateFramebuffer attachment checks. */
static void test_gles3_state_cache_and_invalidate_fb(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    LnvGpuShaderDesc sd;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuPipeline pipe = {0u}, pipe_depth = {0u};
    LnvGpuDepthStencilState ds;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u}, src_tex = {0u}, dtex = {0u};
    LnvGpuSamplerDesc smpd;
    LnvGpuSampler smp = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0u}, rb = {0u};
    typedef struct CVtx_ { float x, y, u, v; } CVtx_;
    static const CVtx_ k_q[6] = {
        {-1.0f,  1.0f, 0, 0}, { 1.0f,  1.0f, 1, 0}, {-1.0f, -1.0f, 0, 1},
        {-1.0f, -1.0f, 0, 1}, { 1.0f,  1.0f, 1, 0}, { 1.0f, -1.0f, 1, 1},
    };
    static const unsigned char k_px_init[4] = {12u, 200u, 88u, 255u};
    LnvGpuTextureData tinit;
    static const LnvGpuVertexBufferLayout k_vbl[1] = {{sizeof(CVtx_), LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
    };
    G3InvCapture_ inv;
    LnvGles3CacheStats_ st;
    unsigned char out_px[256u * 8u];

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);

    LNV_REQUIRE(lnv_shader_basic_vs_main(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    LNV_REQUIRE(lnv_shader_basic_ps_tex(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);
    memset(&ct, 0, sizeof(ct)); ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs; pd.fragment_shader = fs;
    pd.vertex_buffers = k_vbl; pd.vertex_buffer_count = 1u;
    pd.attributes = k_va; pd.attribute_count = 2u;
    pd.color_targets = &ct; pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);
    memset(&ds, 0, sizeof(ds));
    ds.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
    pd.depth_stencil = &ds;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe_depth) == LNV_OK);

    memset(&td, 0, sizeof(td)); td.size = (uint32_t)sizeof(td);
    td.width = 1u; td.height = 1u; td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    memset(&tinit, 0, sizeof(tinit)); tinit.data = k_px_init; tinit.row_pitch = 4u;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &tinit, &src_tex) == LNV_OK);

    td.width = 8u; td.height = 8u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    td.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &dtex) == LNV_OK);

    memset(&smpd, 0, sizeof(smpd)); smpd.size = (uint32_t)sizeof(smpd);
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &smpd, &smp) == LNV_OK);

    memset(&bd, 0, sizeof(bd)); bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_q); bd.usage = LNV_GPU_BUFFER_VERTEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_q, &vb) == LNV_OK);
    bd.byte_size = 256u * 8u; bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    memset(&inv, 0, sizeof(inv));
    lnv_gles3_set_invalidate_fb_hook_for_test_(dev, g3_inv_hook_, &inv);

    /* Warm up cache with pass 1 (color STORE_STORE, depth+stencil STORE_DONT_CARE). */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuDepthStencilAttachment da;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry bge[2];
        LnvGpuBindGroupDesc bgd;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca)); ca.texture = rt; ca.load = LNV_GPU_LOAD_CLEAR; ca.store = LNV_GPU_STORE_STORE;
        memset(&da, 0, sizeof(da)); da.texture = dtex;
        da.depth_load = LNV_GPU_LOAD_CLEAR; da.depth_store = LNV_GPU_STORE_DONT_CARE;
        da.stencil_load = LNV_GPU_LOAD_CLEAR; da.stencil_store = LNV_GPU_STORE_DONT_CARE;
        rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u; rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_depth);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        {
            static const float k_params[8] = {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
            lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, k_params, sizeof(k_params));
        }
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0u; bge[0].texture = src_tex;
        bge[1].binding = 1u; bge[1].sampler = smp;
        bgd.entries = bge; bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_CHECK_EQ_INT((int)inv.calls, 1);
    LNV_CHECK_EQ_INT((int)inv.last_target, (int)LNV_GL_DRAW_FRAMEBUFFER);
    LNV_CHECK(g3_inv_has_(&inv, LNV_GL_DEPTH_STENCIL_ATTACHMENT));
    LNV_CHECK(!g3_inv_has_(&inv, LNV_GL_COLOR_ATTACHMENT0));

    /* Pass 2: exact same state -> zero redundant prog/vao/tex/smp/attrib binds! Also depth-only DONT_CARE. */
    lnv_gles3_cache_stats_reset_for_test_(dev);
    memset(&inv, 0, sizeof(inv));
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuDepthStencilAttachment da;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry bge[2];
        LnvGpuBindGroupDesc bgd;
        LnvGpuTextureRegion reg;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca)); ca.texture = rt; ca.load = LNV_GPU_LOAD_LOAD; ca.store = LNV_GPU_STORE_STORE;
        memset(&da, 0, sizeof(da)); da.texture = dtex;
        da.depth_load = LNV_GPU_LOAD_CLEAR; da.depth_store = LNV_GPU_STORE_DONT_CARE;
        da.stencil_load = LNV_GPU_LOAD_CLEAR; da.stencil_store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u; rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_depth);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        {
            static const float k_params[8] = {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
            lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, k_params, sizeof(k_params));
        }
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0u; bge[0].texture = src_tex;
        bge[1].binding = 1u; bge[1].sampler = smp;
        bgd.entries = bge; bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        memset(&reg, 0, sizeof(reg)); reg.width = 8u; reg.height = 8u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    lnv_gles3_cache_stats_get_for_test_(dev, &st);
    LNV_CHECK_EQ_INT((int)st.prog_binds, 0);
    LNV_CHECK_EQ_INT((int)st.vao_binds, 0);
    LNV_CHECK_EQ_INT((int)st.tex_binds, 0);
    LNV_CHECK_EQ_INT((int)st.smp_binds, 0);
    LNV_CHECK_EQ_INT((int)st.attrib_updates, 0);
    LNV_CHECK_EQ_INT((int)inv.calls, 1);
    LNV_CHECK(g3_inv_has_(&inv, LNV_GL_DEPTH_ATTACHMENT));
    LNV_CHECK(!g3_inv_has_(&inv, LNV_GL_STENCIL_ATTACHMENT));
    LNV_CHECK(!g3_inv_has_(&inv, LNV_GL_COLOR_ATTACHMENT0));

    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, out_px, sizeof(out_px)) == LNV_OK);
    LNV_CHECK_EQ_INT((int)out_px[0], 12);
    LNV_CHECK_EQ_INT((int)out_px[1], 200);
    LNV_CHECK_EQ_INT((int)out_px[2], 88);

    /* Pass 3: after explicit cache invalidation, state re-binds cleanly and color DONT_CARE invalidates COLOR_ATTACHMENT0. */
    lnv_gles3_invalidate_cache_for_test_(dev);
    lnv_gles3_cache_stats_reset_for_test_(dev);
    memset(&inv, 0, sizeof(inv));
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry bge[2];
        LnvGpuBindGroupDesc bgd;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca)); ca.texture = rt; ca.load = LNV_GPU_LOAD_CLEAR; ca.store = LNV_GPU_STORE_DONT_CARE;
        rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        {
            static const float k_params[8] = {1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
            lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, k_params, sizeof(k_params));
        }
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0u; bge[0].texture = src_tex;
        bge[1].binding = 1u; bge[1].sampler = smp;
        bgd.entries = bge; bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    lnv_gles3_cache_stats_get_for_test_(dev, &st);
    LNV_CHECK(st.prog_binds >= 1u);
    LNV_CHECK(st.vao_binds >= 1u);
    LNV_CHECK(st.tex_binds >= 1u);
    LNV_CHECK(st.smp_binds >= 1u);
    LNV_CHECK(st.attrib_updates >= 1u);
    LNV_CHECK(g3_inv_has_(&inv, LNV_GL_COLOR_ATTACHMENT0));

    lnv_gles3_set_invalidate_fb_hook_for_test_(dev, NULL, NULL);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_texture_destroy(dev, dtex);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_texture_destroy(dev, src_tex);
    lnv_gpu_pipeline_destroy(dev, pipe_depth);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* Part 3c: Android AUTO policy (API gate + conservative blacklist) and compatible_surface validation. */
static void test_gles3_android_auto_policy(void)
{
    const char *reason = NULL;
    LNV_CHECK(!lnv_gpu_android_auto_should_try_vulkan_(26, &reason) && reason != NULL);
    LNV_CHECK(!lnv_gpu_android_auto_should_try_vulkan_(27, &reason));
    LNV_CHECK(!lnv_gpu_android_auto_should_try_vulkan_(28, &reason));
    LNV_CHECK(lnv_gpu_android_auto_should_try_vulkan_(29, &reason) && reason == NULL);
    LNV_CHECK(lnv_gpu_android_auto_should_try_vulkan_(33, &reason));
    LNV_CHECK(lnv_gpu_android_auto_should_try_vulkan_(36, &reason));

    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x1010u, "PowerVR Rogue GE8320", 1u) != NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x13B5u, "Mali-T720", 1u) != NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x13B5u, "Mali-T860", 1u) != NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x5143u, "Adreno (TM) 506", 1u) != NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x5143u, "Adreno (TM) 530", 1u) != NULL);

    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x5143u, "Adreno (TM) 650", 1u) == NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x5143u, "Adreno (TM) 750", 1u) == NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x13B5u, "Mali-G78", 1u) == NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x10DEu, "NVIDIA GeForce RTX 4070", 1u) == NULL);
    LNV_CHECK(lnv_gpu_android_vk_blacklist_reason_(0x8086u, "Intel Arc", 1u) == NULL);

    /* compatible_surface with kind WAYLAND requires non-NULL display (window may be NULL). */
    {
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        LnvNativeSurface cs;
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        memset(&cs, 0, sizeof(cs));
        cs.kind = LNV_NATIVE_SURFACE_WAYLAND;
        cs.display = NULL;
        dd.backend = LNV_GPU_BACKEND_GLES3;
        dd.compatible_surface = &cs;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create(ctx, &dd, &dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dev == NULL);
        lnv_context_destroy(ctx);
    }
}

#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_LINUX)
/* PR #327 deferred #2: swapchain surface invalidated before submit/present returns LNV_ERR_BUSY,
 * device and existing resources stay intact, and recreating swapchain on a new window resumes. */
static void test_gles3_swapchain_surface_loss_busy(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    G3TestWin_ win_bad, win_ok;
    LnvGpuSwapchain *sc_bad = NULL, *sc_ok = NULL;
    LnvGpuSwapchainDesc scd;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvGpuTexture stex = {0u};
    LnvGpuTextureRegion reg;
    LnvResult r_sub, r_pres;
    unsigned char px[256u * 4u];
    unsigned char img[32u * 32u * 4u];

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    if (gles3_is_wslg_surfaceless_(dev, &caps)) {
        printf("  SKIP gpu.gles3.swapchain_surface_loss_busy: WSLg-style dual DISPLAY + WAYLAND_DISPLAY with software surfaceless EGL\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }
    if (!g3tw_create_(&win_bad, 32u, 32u)) {
        printf("  SKIP gpu.gles3.swapchain_surface_loss_busy: native test window unavailable\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }

    memset(&td, 0, sizeof(td)); td.size = (uint32_t)sizeof(td);
    td.width = 4u; td.height = 4u; td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    memset(&bd, 0, sizeof(bd)); bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * 4u; bd.usage = LNV_GPU_BUFFER_COPY_DST; bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    /* Seed persistent offscreen RT with (17, 133, 241, 255). */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca)); ca.texture = rt; ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[0] = 17.0f / 255.0f; ca.clear[1] = 133.0f / 255.0f; ca.clear[2] = 241.0f / 255.0f; ca.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    memset(&scd, 0, sizeof(scd)); scd.size = (uint32_t)sizeof(scd);
    scd.surface = g3tw_surface_(&win_bad);
    scd.width = 32u; scd.height = 32u; scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc_bad) == LNV_OK);

    /* Invalidate underlying OS window while swapchain is still live. */
    g3tw_destroy_(&win_bad);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc_bad, &stex) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca)); ca.texture = stex; ca.load = LNV_GPU_LOAD_CLEAR; ca.clear[0] = 1.0f; ca.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    r_sub = lnv_gpu_submit(dev, cmd);
    r_pres = (r_sub == LNV_OK) ? lnv_gpu_swapchain_present(sc_bad) : r_sub;
#if defined(LNV_PLATFORM_ANDROID)
    /* Android BufferQueue behavior on destroyed AImageReader varies by driver (may return BUSY on
     * swapBuffers/makeCurrent or defer error until subsequent frame); never report DEVICE_LOST. */
    if (r_sub == LNV_OK && r_pres == LNV_OK) {
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc_bad, &stex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        r_sub = lnv_gpu_submit(dev, cmd);
        r_pres = (r_sub == LNV_OK) ? lnv_gpu_swapchain_present(sc_bad) : r_sub;
    }
    if (r_sub == LNV_OK && r_pres == LNV_OK) {
        printf("  NOTE gpu.gles3.swapchain_surface_loss_busy: Android driver tolerated destroyed AImageReader without error\n");
    } else {
        LNV_CHECK_EQ_INT(r_pres, LNV_ERR_BUSY);
    }
#else
    LNV_CHECK_EQ_INT(r_pres, LNV_ERR_BUSY);
#endif
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_CHECK(!lnv_gpu_device_is_lost(dev));

    lnv_gpu_swapchain_destroy(sc_bad);

    /* Recreate on a fresh window and verify both persistent RT and new swapchain render intact. */
    LNV_REQUIRE(g3tw_create_(&win_ok, 32u, 32u));
    scd.surface = g3tw_surface_(&win_ok);
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc_ok) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc_ok, &stex) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca)); ca.texture = stex; ca.load = LNV_GPU_LOAD_CLEAR;
    ca.clear[0] = 0.0f; ca.clear[1] = 1.0f; ca.clear[2] = 0.0f; ca.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&reg, 0, sizeof(reg)); reg.width = 4u; reg.height = 4u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &reg, rb, 0u, 256u);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_present(sc_ok) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, px, sizeof(px)) == LNV_OK);
    LNV_CHECK_EQ_INT((int)px[0], 17);
    LNV_CHECK_EQ_INT((int)px[1], 133);
    LNV_CHECK_EQ_INT((int)px[2], 241);
    memset(img, 0, sizeof(img));
    LNV_REQUIRE(g3tw_read_presented_(&win_ok, img));
    LNV_CHECK(g3sc_px_near_(img, 32u, 32u, 16u, 16u, 0, 255, 0, 4));

    lnv_gpu_swapchain_destroy(sc_ok);
    g3tw_destroy_(&win_ok);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* PR #327 deferred #3: sRGB swapchain pixel verification vs UNORM + FBO 0 DONT_CARE GL_COLOR check. */
static void test_gles3_swapchain_srgb(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    LnvGpuFormatFeatures srgb_ff;
    G3TestWin_ win_lin, win_srgb;
    LnvGpuSwapchain *sc_lin = NULL, *sc_srgb = NULL;
    LnvGpuSwapchainDesc scd;
    LnvGpuTexture st = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    G3InvCapture_ inv;
    unsigned char img_lin[32u * 32u * 4u];
    unsigned char img_srgb[32u * 32u * 4u];

    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    if (gles3_is_wslg_surfaceless_(dev, &caps)) {
        printf("  SKIP gpu.gles3.swapchain_srgb: WSLg-style dual DISPLAY + WAYLAND_DISPLAY with software surfaceless EGL\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }
    srgb_ff = lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_RGBA8_UNORM_SRGB);
    if ((srgb_ff & LNV_GPU_FORMAT_FEATURE_SWAPCHAIN) == 0u) {
        printf("  SKIP gpu.gles3.swapchain_srgb: platform does not advertise RGBA8_UNORM_SRGB SWAPCHAIN\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }
    if (!g3tw_create_(&win_lin, 32u, 32u)) {
        printf("  SKIP gpu.gles3.swapchain_srgb: native test window unavailable\n");
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(g3tw_create_(&win_srgb, 32u, 32u));

    memset(&scd, 0, sizeof(scd)); scd.size = (uint32_t)sizeof(scd);
    scd.surface = g3tw_surface_(&win_lin); scd.width = 32u; scd.height = 32u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc_lin) == LNV_OK);

    scd.surface = g3tw_surface_(&win_srgb);
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
    {
        LnvResult sr = lnv_gpu_swapchain_create(dev, &scd, &sc_srgb);
        if (sr == LNV_ERR_UNSUPPORTED) {
            printf("  SKIP gpu.gles3.swapchain_srgb: driver rejected sRGB window surface (%s)\n",
                   lnv_context_last_error(ctx));
            lnv_gpu_swapchain_destroy(sc_lin);
            g3tw_destroy_(&win_srgb);
            g3tw_destroy_(&win_lin);
            lnv_gpu_device_destroy(dev);
            lnv_context_destroy(ctx);
            return;
        }
        LNV_REQUIRE(sr == LNV_OK);
    }

    /* Draw UNORM clear 0.214 -> ~55; verify FBO 0 STORE_DONT_CARE emits GL_COLOR (not GL_COLOR_ATTACHMENT0). */
    memset(&inv, 0, sizeof(inv));
    lnv_gles3_set_invalidate_fb_hook_for_test_(dev, g3_inv_hook_, &inv);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc_lin, &st) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca)); ca.texture = st; ca.load = LNV_GPU_LOAD_CLEAR; ca.store = LNV_GPU_STORE_DONT_CARE;
    ca.clear[0] = 0.214f; ca.clear[1] = 0.214f; ca.clear[2] = 0.214f; ca.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_present(sc_lin) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
    lnv_gles3_set_invalidate_fb_hook_for_test_(dev, NULL, NULL);
    LNV_CHECK_EQ_INT((int)inv.calls, 1);
    LNV_CHECK_EQ_INT((int)inv.last_target, (int)LNV_GL_FRAMEBUFFER);
    LNV_CHECK(g3_inv_has_(&inv, LNV_GL_COLOR));

    /* Draw sRGB clear 0.214 -> ~127 if linear-to-sRGB framebuffer encoding active. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc_srgb, &st) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    ca.texture = st; ca.store = LNV_GPU_STORE_STORE;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_present(sc_srgb) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    memset(img_lin, 0, sizeof(img_lin));
    memset(img_srgb, 0, sizeof(img_srgb));
    LNV_REQUIRE(g3tw_read_presented_(&win_lin, img_lin));
    LNV_REQUIRE(g3tw_read_presented_(&win_srgb, img_srgb));
    {
        unsigned lin_r = img_lin[(16u * 32u + 16u) * 4u];
        unsigned srgb_r = img_srgb[(16u * 32u + 16u) * 4u];
        printf("  sRGB swapchain probe: UNORM(0.214)=%u SRGB(0.214)=%u\n", lin_r, srgb_r);
        LNV_CHECK(lin_r >= 50u && lin_r <= 60u);
        LNV_CHECK(srgb_r >= 120u && srgb_r <= 135u);
    }

    lnv_gpu_swapchain_destroy(sc_srgb);
    lnv_gpu_swapchain_destroy(sc_lin);
    g3tw_destroy_(&win_srgb);
    g3tw_destroy_(&win_lin);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}
#endif

#if defined(LNV_PLATFORM_LINUX)
static void test_gles3_glx_xerr_forwarding(void)
{
    LNV_CHECK(lnv_gles3_glx_test_xerr_forwarding_());
}

/* Minimal Wayland client registry callback via libwayland-client.so.0 (zero link-time dep). */
typedef struct G3WlRegState_ {
    void *compositor;
    const void *comp_iface;
    void *(*marshal_flags)(void *proxy, uint32_t opcode, const void *iface, uint32_t version, uint32_t flags, ...);
} G3WlRegState_;

static void g3_wl_global_(void *data, void *registry, uint32_t name, const char *iface, uint32_t version)
{
    G3WlRegState_ *st = (G3WlRegState_ *)data;
    if (st->compositor == NULL && iface != NULL && strcmp(iface, "wl_compositor") == 0) {
        uint32_t bind_ver = version < 4u ? version : 4u;
        st->compositor = st->marshal_flags(registry, 0u /* WL_REGISTRY_BIND */, st->comp_iface, bind_ver, 0u,
                                           name, "wl_compositor", bind_ver, NULL);
    }
}
static void g3_wl_global_remove_(void *data, void *registry, uint32_t name)
{
    (void)data; (void)registry; (void)name;
}

/* KI-1000: on Linux X11 with WAYLAND_DISPLAY also set (WSLg / XWayland) and SOFTWARE requested,
 * GLES3 must still acquire a windowed X11 display rather than EGL_MESA_platform_surfaceless. */
static void test_gles3_swapchain_x11_software_with_wayland_env(void)
{
    const char *env_dpy = getenv("DISPLAY");
    const char *prev_wl = getenv("WAYLAND_DISPLAY");
    char saved_wl[256];
    bool had_wl = false;
    G3TestWin_ tw;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuSwapchainDesc scd;
    LnvNativeSurface compat;

    if (env_dpy == NULL || env_dpy[0] == '\0') {
        printf("  SKIP gpu.gles3.swapchain_x11_software_with_wayland_env: DISPLAY not set\n");
        return;
    }
    if (prev_wl != NULL && prev_wl[0] != '\0') {
        had_wl = true;
        (void)snprintf(saved_wl, sizeof(saved_wl), "%s", prev_wl);
    }
    (void)setenv("WAYLAND_DISPLAY", "wayland-0", 1);

    LNV_REQUIRE(g3tw_create_(&tw, 64u, 64u));

    /* Case 1: compatible_surface = NULL (X11 SDL app path). */
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_GLES3;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
    dd.compatible_surface = NULL;
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK && dev != NULL);
    LNV_CHECK(lnv_gles3_has_window_surface_for_test_(dev));
    memset(&scd, 0, sizeof(scd));
    scd.size = (uint32_t)sizeof(scd);
    scd.surface.kind = LNV_NATIVE_SURFACE_XLIB;
    scd.surface.display = tw.dpy;
    scd.surface.window_id = (uint64_t)tw.win;
    scd.width = 64u;
    scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc) == LNV_OK && sc != NULL);
    lnv_gpu_swapchain_destroy(sc);
    sc = NULL;
    lnv_gpu_device_destroy(dev);
    dev = NULL;
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    ctx = NULL;

    /* Case 2: explicit LNV_NATIVE_SURFACE_XLIB compatible_surface (EGL_PLATFORM_X11_KHR). */
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memset(&compat, 0, sizeof(compat));
    compat.kind = LNV_NATIVE_SURFACE_XLIB;
    compat.display = tw.dpy;
    dd = lnv_gpu_device_desc_default();
    dd.backend = LNV_GPU_BACKEND_GLES3;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
    dd.compatible_surface = &compat;
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK && dev != NULL);
    LNV_CHECK(lnv_gles3_has_window_surface_for_test_(dev));
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc) == LNV_OK && sc != NULL);
    lnv_gpu_swapchain_destroy(sc);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);

    g3tw_destroy_(&tw);
    if (had_wl) (void)setenv("WAYLAND_DISPLAY", saved_wl, 1);
    else (void)unsetenv("WAYLAND_DISPLAY");
}

static void test_gles3_swapchain_wayland_compatible_surface(void)
{
    const char *wl_env = getenv("WAYLAND_DISPLAY");
    void *lib_wl;
    void *(*p_connect)(const char *) = NULL;
    void (*p_disconnect)(void *) = NULL;
    int (*p_roundtrip)(void *) = NULL;
    int (*p_add_listener)(void *, void (**)(void), void *) = NULL;
    void (*p_destroy)(void *) = NULL;
    uint32_t (*p_get_version)(void *) = NULL;
    G3WlRegState_ st;
    const void *reg_iface = NULL;
    const void *surf_iface = NULL;
    void *wl_dpy, *wl_reg = NULL, *wl_surf = NULL;
    void (*reg_listener[2])(void);
    void *s;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvNativeSurface compat;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuSwapchainDesc scd;
    LnvGpuCaps caps;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipeline pipe = {0u};
    LnvGpuBuffer vb = {0u};
    LnvGpuTexture depth_tex = {0u};
    unsigned char img[64u * 64u * 4u];
    G3ScVtx_ verts[12];
    LnvResult r;

    if (wl_env == NULL || wl_env[0] == '\0') {
        printf("  SKIP gpu.gles3.swapchain_wayland_compatible_surface: WAYLAND_DISPLAY not set (run under weston)\n");
        return;
    }
    lib_wl = dlopen("libwayland-client.so.0", RTLD_NOW | RTLD_LOCAL);
    if (lib_wl == NULL) {
        printf("  SKIP gpu.gles3.swapchain_wayland_compatible_surface: libwayland-client.so.0 unavailable\n");
        return;
    }
    memset(&st, 0, sizeof(st));
    s = dlsym(lib_wl, "wl_display_connect"); memcpy(&p_connect, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_display_disconnect"); memcpy(&p_disconnect, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_display_roundtrip"); memcpy(&p_roundtrip, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_proxy_add_listener"); memcpy(&p_add_listener, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_proxy_marshal_flags"); memcpy(&st.marshal_flags, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_proxy_destroy"); memcpy(&p_destroy, &s, sizeof(s));
    s = dlsym(lib_wl, "wl_proxy_get_version"); memcpy(&p_get_version, &s, sizeof(s));
    reg_iface = dlsym(lib_wl, "wl_registry_interface");
    st.comp_iface = dlsym(lib_wl, "wl_compositor_interface");
    surf_iface = dlsym(lib_wl, "wl_surface_interface");
    if (!p_connect || !p_disconnect || !p_roundtrip || !p_add_listener || !st.marshal_flags ||
        !p_destroy || !p_get_version || !reg_iface || !st.comp_iface || !surf_iface) {
        dlclose(lib_wl);
        printf("  SKIP gpu.gles3.swapchain_wayland_compatible_surface: missing libwayland-client symbols\n");
        return;
    }
    wl_dpy = p_connect(NULL);
    LNV_REQUIRE(wl_dpy != NULL);
    wl_reg = st.marshal_flags(wl_dpy, 1u /* WL_DISPLAY_GET_REGISTRY */, reg_iface, 1u, 0u, NULL);
    LNV_REQUIRE(wl_reg != NULL);
    {
        void (*f0)(void *, void *, uint32_t, const char *, uint32_t) = g3_wl_global_;
        void (*f1)(void *, void *, uint32_t) = g3_wl_global_remove_;
        memcpy(&reg_listener[0], &f0, sizeof(f0));
        memcpy(&reg_listener[1], &f1, sizeof(f1));
    }
    (void)p_add_listener(wl_reg, reg_listener, &st);
    LNV_REQUIRE(p_roundtrip(wl_dpy) >= 0);
    LNV_REQUIRE(st.compositor != NULL);
    wl_surf = st.marshal_flags(st.compositor, 0u /* WL_COMPOSITOR_CREATE_SURFACE */, surf_iface,
                               p_get_version(st.compositor), 0u, NULL);
    LNV_REQUIRE(wl_surf != NULL);

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    memset(&compat, 0, sizeof(compat));
    compat.kind = LNV_NATIVE_SURFACE_WAYLAND;
    compat.display = wl_dpy;
    dd.backend = LNV_GPU_BACKEND_GLES3;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
    dd.compatible_surface = &compat;
    r = lnv_gpu_device_create(ctx, &dd, &dev);
    LNV_REQUIRE(r == LNV_OK && dev != NULL);
    LNV_CHECK(lnv_gles3_has_window_surface_for_test_(dev));

    memset(&scd, 0, sizeof(scd)); scd.size = (uint32_t)sizeof(scd);
    scd.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
    scd.surface.display = wl_dpy;
    scd.surface.window = wl_surf;
    scd.width = 64u; scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc) == LNV_OK);

    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    {
        static const char k_vs_es[] =
            "#version 300 es\n"
            "uniform highp vec4 u_lnv_ndc_fix;\n"
            "layout(location = 0) in vec3 in_pos;\n"
            "layout(location = 1) in vec4 in_col;\n"
            "out vec4 v_col;\n"
            "void main() {\n"
            "    v_col = in_col;\n"
            "    gl_Position = vec4(in_pos, 1.0);\n"
            "    gl_Position.y *= u_lnv_ndc_fix.x;\n"
            "    gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z;\n"
            "}\n";
        static const char k_fs_es[] =
            "#version 300 es\n"
            "precision highp float;\n"
            "in vec4 v_col;\n"
            "out vec4 out_col;\n"
            "void main() { out_col = v_col; }\n";
        static const LnvGpuVertexBufferLayout k_vbl[1] = {{sizeof(G3ScVtx_), LNV_GPU_STEP_VERTEX}};
        static const LnvGpuVertexAttribute k_va[2] = {
            {0u, LNV_GPU_VERTEX_FLOAT3, 0u, 0u},
            {1u, LNV_GPU_VERTEX_FLOAT4, 12u, 0u},
        };
        LnvGpuShaderDesc sd;
        LnvGpuPipelineDesc pd;
        LnvGpuColorTarget ct;
        LnvGpuDepthStencilState ds;
        LnvGpuBufferDesc bd;
        LnvGpuTextureDesc td;
        int round;

        memset(&sd, 0, sizeof(sd)); sd.size = (uint32_t)sizeof(sd);
        sd.stage = LNV_GPU_STAGE_VERTEX; sd.format = caps.shader_format;
        sd.code = k_vs_es; sd.code_size = sizeof(k_vs_es) - 1u;
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
        sd.stage = LNV_GPU_STAGE_FRAGMENT;
        sd.code = k_fs_es; sd.code_size = sizeof(k_fs_es) - 1u;
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);

        memset(&ct, 0, sizeof(ct)); ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        memset(&ds, 0, sizeof(ds)); ds.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
        ds.depth_test = true; ds.depth_write = true; ds.depth_compare = LNV_GPU_COMPARE_LESS;
        memset(&pd, 0, sizeof(pd)); pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = vs; pd.fragment_shader = fs;
        pd.vertex_buffers = k_vbl; pd.vertex_buffer_count = 1u;
        pd.attributes = k_va; pd.attribute_count = 2u;
        pd.color_targets = &ct; pd.color_target_count = 1u;
        pd.depth_stencil = &ds;
        LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

        memset(&bd, 0, sizeof(bd)); bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(verts); bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &vb) == LNV_OK);

        memset(&td, 0, sizeof(td)); td.size = (uint32_t)sizeof(td);
        td.width = 64u; td.height = 64u; td.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
        td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &depth_tex) == LNV_OK);

        g3sc_make_quad_(&verts[0], -1.0f, 0.0f, 0.0f, 1.0f, 0.3f, 1.0f, 0.0f, 0.0f, 1.0f); /* top-left: RED */
        g3sc_make_quad_(&verts[6],  0.0f, -1.0f, 1.0f, 0.0f, 0.3f, 0.0f, 0.0f, 1.0f, 1.0f); /* bottom-right: BLUE */

        for (round = 0; round < 2; ++round) {
            LnvGpuTexture stex = {0u};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuColorAttachment ca;
            LnvGpuDepthStencilAttachment da;
            LnvGpuRenderPassDesc rp;

            if (round == 1) {
                LNV_REQUIRE(lnv_gpu_device_simulate_loss(dev) == LNV_OK);
                LNV_REQUIRE(lnv_gpu_device_recover(dev) == LNV_OK);
            }

            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_buffer_update(dev, vb, 0u, verts, sizeof(verts)) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &stex) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            memset(&ca, 0, sizeof(ca)); ca.texture = stex; ca.load = LNV_GPU_LOAD_CLEAR;
            ca.clear[0] = 0.0f; ca.clear[1] = 1.0f; ca.clear[2] = 0.0f; ca.clear[3] = 1.0f; /* bg GREEN */
            memset(&da, 0, sizeof(da)); da.texture = depth_tex;
            da.depth_load = LNV_GPU_LOAD_CLEAR; da.depth_store = LNV_GPU_STORE_DONT_CARE; da.clear_depth = 1.0f;
            rp = lnv_gpu_render_pass_desc_default(); rp.color = &ca; rp.color_count = 1u; rp.depth_stencil = &da;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_set_pipeline(cmd, pipe);
            lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
            lnv_gpu_cmd_draw(cmd, 12u, 1u, 0u, 0u);
            lnv_gpu_cmd_end_render_pass(cmd);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
            memset(img, 0, sizeof(img));
            lnv_gles3_capture_next_present_for_test_(dev, img, 64u, 64u);
            LNV_REQUIRE(lnv_gpu_swapchain_present(sc) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

            LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 16u, 16u, 255, 0, 0, 4)); /* top-left: RED */
            LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 48u, 16u, 0, 255, 0, 4)); /* top-right: GREEN */
            LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 16u, 48u, 0, 255, 0, 4)); /* bottom-left: GREEN */
            LNV_CHECK(g3sc_px_near_(img, 64u, 64u, 48u, 48u, 0, 0, 255, 4)); /* bottom-right: BLUE */
        }
    }

    lnv_gpu_texture_destroy(dev, depth_tex);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_swapchain_destroy(sc);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    p_destroy(wl_surf);
    p_destroy(st.compositor);
    p_destroy(wl_reg);
    p_disconnect(wl_dpy);
    dlclose(lib_wl);
}
#endif

static void test_gles3_desktop_auto_fallback_order(void)
{
    LnvGpuBackend out[4];
    uint32_t all_win = (1u << (uint32_t)LNV_GPU_BACKEND_D3D11) |
                       (1u << (uint32_t)LNV_GPU_BACKEND_D3D12) |
                       (1u << (uint32_t)LNV_GPU_BACKEND_VULKAN) |
                       (1u << (uint32_t)LNV_GPU_BACKEND_GLES3);
    uint32_t linux_both = (1u << (uint32_t)LNV_GPU_BACKEND_VULKAN) |
                          (1u << (uint32_t)LNV_GPU_BACKEND_GLES3);
    uint32_t apple_all = (1u << (uint32_t)LNV_GPU_BACKEND_METAL) |
                         (1u << (uint32_t)LNV_GPU_BACKEND_GLES3);
    uint32_t n;

    n = lnv_gpu_desktop_auto_candidates_(true, false, false, all_win, out);
    LNV_CHECK_EQ_INT((int)n, 4);
    LNV_CHECK_EQ_INT((int)out[0], (int)LNV_GPU_BACKEND_D3D11);
    LNV_CHECK_EQ_INT((int)out[1], (int)LNV_GPU_BACKEND_D3D12);
    LNV_CHECK_EQ_INT((int)out[2], (int)LNV_GPU_BACKEND_VULKAN);
    LNV_CHECK_EQ_INT((int)out[3], (int)LNV_GPU_BACKEND_GLES3);

    n = lnv_gpu_desktop_auto_candidates_(true, false, false,
                                         all_win & ~(1u << (uint32_t)LNV_GPU_BACKEND_D3D11), out);
    LNV_CHECK_EQ_INT((int)n, 3);
    LNV_CHECK_EQ_INT((int)out[0], (int)LNV_GPU_BACKEND_D3D12);
    LNV_CHECK_EQ_INT((int)out[1], (int)LNV_GPU_BACKEND_VULKAN);
    LNV_CHECK_EQ_INT((int)out[2], (int)LNV_GPU_BACKEND_GLES3);

    n = lnv_gpu_desktop_auto_candidates_(false, true, false, linux_both, out);
    LNV_CHECK_EQ_INT((int)n, 2);
    LNV_CHECK_EQ_INT((int)out[0], (int)LNV_GPU_BACKEND_VULKAN);
    LNV_CHECK_EQ_INT((int)out[1], (int)LNV_GPU_BACKEND_GLES3);

    n = lnv_gpu_desktop_auto_candidates_(false, true, false, (1u << (uint32_t)LNV_GPU_BACKEND_GLES3), out);
    LNV_CHECK_EQ_INT((int)n, 1);
    LNV_CHECK_EQ_INT((int)out[0], (int)LNV_GPU_BACKEND_GLES3);

    n = lnv_gpu_desktop_auto_candidates_(false, false, true, apple_all, out);
    LNV_CHECK_EQ_INT((int)n, 1);
    LNV_CHECK_EQ_INT((int)out[0], (int)LNV_GPU_BACKEND_METAL);

    n = lnv_gpu_desktop_auto_candidates_(false, true, false, 0u, out);
    LNV_CHECK_EQ_INT((int)n, 0);
}

typedef struct ProbeLogCap_ {
    uint32_t error_count;
    uint32_t debug_count;
} ProbeLogCap_;

static void probe_log_write_(void *user, const LnvLogRecord *record)
{
    ProbeLogCap_ *cap = (ProbeLogCap_ *)user;
    if (cap == NULL || record == NULL) return;
    if (record->level >= LNV_LOG_ERROR) cap->error_count++;
    else if (record->level == LNV_LOG_DEBUG) cap->debug_count++;
}

static void test_gpu_auto_probe_quiet_vs_error(void)
{
    ProbeLogCap_ cap;
    LnvLogSink sink;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    bool prev;
    LnvResult r;

    memset(&cap, 0, sizeof(cap));
    memset(&sink, 0, sizeof(sink));
    sink.size = (uint32_t)sizeof(sink);
    sink.min_level = LNV_LOG_DEBUG;
    sink.write = probe_log_write_;
    sink.user = &cap;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Quiet fallback probe must log DEBUG only and capture the reason for the WARNF fallback log. */
    prev = lnv_gpu_set_probe_quiet_(true);
    r = lnv_gpu_init_fail_(ctx, LNV_ERR_UNSUPPORTED, "probe fallback reason %d", 42);
    (void)lnv_gpu_set_probe_quiet_(prev);
    LNV_CHECK_EQ_INT((int)r, (int)LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(cap.error_count, 0u);
    LNV_CHECK(cap.debug_count >= 1u);
    LNV_CHECK(strstr(lnv_gpu_probe_last_error_(), "probe fallback reason 42") != NULL);

    /* Non-quiet (final candidate / explicit backend) failure must still log ERROR and set last_error. */
    r = lnv_gpu_init_fail_(ctx, LNV_ERR_UNSUPPORTED, "real backend failure");
    LNV_CHECK_EQ_INT((int)r, (int)LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(cap.error_count, 1u);
    LNV_CHECK(strstr(lnv_context_last_error(ctx), "real backend failure") != NULL);

    lnv_context_destroy(ctx);
}

static void test_gles3_embedded_cache_invalidation_and_disable_switch(void)
{
    static const char k_vs_es[] =
        "#version 300 es\n"
        "precision highp float;\n"
        "layout(location=0) in vec2 a_pos;\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "void main(){ gl_Position = vec4(a_pos, 0.0, 1.0); gl_Position.y *= u_lnv_ndc_fix.x;"
        " gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z; }\n";
    static const char k_vs_330[] =
        "#version 330 core\n"
        "layout(location=0) in vec2 a_pos;\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "void main(){ gl_Position = vec4(a_pos, 0.0, 1.0); gl_Position.y *= u_lnv_ndc_fix.x;"
        " gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z; }\n";
    static const char k_fs_es[] =
        "#version 300 es\n"
        "precision mediump float;\n"
        "out vec4 o_col;\n"
        "void main(){ o_col = vec4(0.2, 0.6, 0.9, 1.0); }\n";
    static const char k_fs_330[] =
        "#version 330 core\n"
        "out vec4 o_col;\n"
        "void main(){ o_col = vec4(0.2, 0.6, 0.9, 1.0); }\n";
    static const float k_tri[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
    static const LnvGpuVertexBufferLayout k_vbl[1] = {{8u, LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va[1] = {{0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u}};
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuBufferDesc bd;
    LnvGpuTextureDesc td;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipeline pipe = {0u}, extra_pipe = {0u};
    LnvGpuBuffer vb = {0u}, extra_buf = {0u};
    LnvGpuTexture rt = {0u}, extra_tex = {0u};
    LnvGles3CacheStats_ st;
    int pass;

    if (!gles3_open_device_(&ctx, &dev)) return;
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.format = caps.shader_format;
    sd.stage = LNV_GPU_STAGE_VERTEX;
    sd.code = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? k_vs_es : k_vs_330;
    sd.code_size = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? (sizeof(k_vs_es) - 1u) : (sizeof(k_vs_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    sd.stage = LNV_GPU_STAGE_FRAGMENT;
    sd.code = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? k_fs_es : k_fs_330;
    sd.code_size = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? (sizeof(k_fs_es) - 1u) : (sizeof(k_fs_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.vertex_buffers = k_vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va;
    pd.attribute_count = 1u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_tri);
    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_tri, &vb) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 16u;
    td.height = 16u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    /* Mode 0: cache enabled, non-embedded -> second draw hits cache (0 re-binds).
     * Mode 1: cache disabled -> second draw re-binds program & VAO.
     * Mode 2: cache enabled, embedded -> create/destroy buffer/texture/pipeline invalidates cache. */
    for (pass = 0; pass < 3; ++pass) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        lnv_gles3_set_embedded_for_test_(dev, pass == 2);
        lnv_gles3_set_cache_enabled_for_test_(dev, pass != 1);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        if (pass == 2) {
            /* Buffer/texture/pipeline create & destroy must invalidate state cache while embedded. */
            LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_tri, &extra_buf) == LNV_OK);
            lnv_gpu_buffer_destroy(dev, extra_buf);
            extra_buf.id = 0u;
            LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &extra_tex) == LNV_OK);
            lnv_gpu_texture_destroy(dev, extra_tex);
            extra_tex.id = 0u;
            LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &extra_pipe) == LNV_OK);
            lnv_gpu_pipeline_destroy(dev, extra_pipe);
            extra_pipe.id = 0u;
        }

        lnv_gles3_cache_stats_reset_for_test_(dev);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        cmd = NULL;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        lnv_gles3_cache_stats_get_for_test_(dev, &st);
        if (pass == 0) {
            LNV_CHECK_EQ_INT((int)st.prog_binds, 0);
            LNV_CHECK_EQ_INT((int)st.vao_binds, 0);
        } else {
            LNV_CHECK(st.prog_binds >= 1u);
            LNV_CHECK(st.vao_binds >= 1u);
        }
    }

    lnv_gles3_set_embedded_for_test_(dev, false);
    lnv_gles3_set_cache_enabled_for_test_(dev, true);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static void test_gles3_state_cache_active_texture_on_hit(void)
{
    static const char k_vs_es[] =
        "#version 300 es\n"
        "precision highp float;\n"
        "layout(location=0) in vec2 a_pos;\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "void main(){ gl_Position = vec4(a_pos, 0.0, 1.0); gl_Position.y *= u_lnv_ndc_fix.x;"
        " gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z; }\n";
    static const char k_vs_330[] =
        "#version 330 core\n"
        "layout(location=0) in vec2 a_pos;\n"
        "uniform vec4 u_lnv_ndc_fix;\n"
        "void main(){ gl_Position = vec4(a_pos, 0.0, 1.0); gl_Position.y *= u_lnv_ndc_fix.x;"
        " gl_Position.z = gl_Position.z * u_lnv_ndc_fix.y + gl_Position.w * u_lnv_ndc_fix.z; }\n";
    static const char k_fs_es[] =
        "#version 300 es\n"
        "precision mediump float;\n"
        "uniform sampler2D lnv_s_f_t0_s0;\n"
        "uniform sampler2D lnv_s_f_t1_s1;\n"
        "out vec4 o_col;\n"
        "void main(){ o_col = texture(lnv_s_f_t0_s0, vec2(0.5)) * 0.5 + texture(lnv_s_f_t1_s1, vec2(0.5)) * 0.5; }\n";
    static const char k_fs_330[] =
        "#version 330 core\n"
        "uniform sampler2D lnv_s_f_t0_s0;\n"
        "uniform sampler2D lnv_s_f_t1_s1;\n"
        "out vec4 o_col;\n"
        "void main(){ o_col = texture(lnv_s_f_t0_s0, vec2(0.5)) * 0.5 + texture(lnv_s_f_t1_s1, vec2(0.5)) * 0.5; }\n";
    static const LnvGpuBindingDecl k_fs_binds[4] = {
        {1u, 0u, LNV_GPU_BINDING_TEXTURE, 0u, 0u},
        {1u, 1u, LNV_GPU_BINDING_TEXTURE, 0u, 1u},
        {1u, 2u, LNV_GPU_BINDING_SAMPLER, 0u, 0u},
        {1u, 3u, LNV_GPU_BINDING_SAMPLER, 0u, 1u},
    };
    static const float k_tri[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
    static const LnvGpuVertexBufferLayout k_vbl[1] = {{8u, LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va[1] = {{0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u}};
    static const unsigned char k_red[4] = {255u, 0u, 0u, 255u};
    static const unsigned char k_blue[4] = {0u, 0u, 255u, 255u};
    static const unsigned char k_green[4] = {0u, 255u, 0u, 255u};
    static const unsigned char k_yellow[4] = {255u, 255u, 0u, 255u};
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuBufferDesc bd;
    LnvGpuTextureDesc td;
    LnvGpuSamplerDesc smpd;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipeline pipe = {0u};
    LnvGpuBuffer vb = {0u}, up = {0u}, rb0 = {0u}, rb1 = {0u};
    LnvGpuTexture t0 = {0u}, t1 = {0u}, rt = {0u};
    LnvGpuSampler smp = {0u};
    unsigned char px0[4], px1[4];
    int round;

    if (!gles3_open_device_(&ctx, &dev)) return;
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    lnv_gles3_set_embedded_for_test_(dev, false);
    lnv_gles3_set_cache_enabled_for_test_(dev, true);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.format = caps.shader_format;
    sd.stage = LNV_GPU_STAGE_VERTEX;
    sd.code = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? k_vs_es : k_vs_330;
    sd.code_size = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? (sizeof(k_vs_es) - 1u) : (sizeof(k_vs_330) - 1u);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    sd.stage = LNV_GPU_STAGE_FRAGMENT;
    sd.code = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? k_fs_es : k_fs_330;
    sd.code_size = (caps.shader_format == LNV_GPU_SHADER_GLSL_ES3) ? (sizeof(k_fs_es) - 1u) : (sizeof(k_fs_330) - 1u);
    sd.bindings = k_fs_binds;
    sd.binding_count = 4u;
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.vertex_buffers = k_vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va;
    pd.attribute_count = 1u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &smpd, &smp) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_tri);
    bd.usage = LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_tri, &vb) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u;
    bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &up) == LNV_OK);

    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb0) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb1) == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 1u;
    td.height = 1u;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_RENDER_TARGET;
    {
        LnvGpuTextureData init0 = {k_red, 4u};
        LnvGpuTextureData init1 = {k_blue, 4u};
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init0, &t0) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init1, &t1) == LNV_OK);
    }
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    /* Test both textures so whichever uniform the driver maps to unit 0 hits the cache while
     * GL_ACTIVE_TEXTURE is left on unit 1 right before gles3_upload_subimage_ updates unit 0. */
    for (round = 0; round < 2; ++round) {
        LnvGpuTexture target_tex = (round == 0) ? t0 : t1;
        LnvGpuTexture other_tex = (round == 0) ? t1 : t0;
        const unsigned char *new_col = (round == 0) ? k_green : k_yellow;
        const unsigned char *other_col = (round == 0) ? k_blue : k_red;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry g1[4];
        LnvGpuBindGroupDesc g1d;
        LnvGpuTextureRegion reg;

        memset(&reg, 0, sizeof(reg));
        reg.width = 1u;
        reg.height = 1u;

        /* Submit 1: draw with t0 & t1 so unit 0 is cached and GL_ACTIVE_TEXTURE stays on unit 1. */
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        memset(g1, 0, sizeof(g1));
        g1[0].binding = 0u; g1[0].texture = t0;
        g1[1].binding = 1u; g1[1].texture = t1;
        g1[2].binding = 2u; g1[2].sampler = smp;
        g1[3].binding = 3u; g1[3].sampler = smp;
        g1d.entries = g1;
        g1d.entry_count = 4u;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &g1d);
        lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);

        /* Submit 2 (same frame, cache intact): texture_update runs gles3_upload_subimage_ on unit 0.
         * Without gles3_sc_active_texture_ on cache hit, TexSubImage2D writes unit 1 instead. */
        LNV_REQUIRE(lnv_gpu_texture_update(dev, target_tex, &reg, new_col, 4u) == LNV_OK);
        cmd = NULL;
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, target_tex, &reg, rb0, 0u, 256u);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, other_tex, &reg, rb1, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

        memset(px0, 0, sizeof(px0));
        memset(px1, 0, sizeof(px1));
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb0, 0u, px0, 4u) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb1, 0u, px1, 4u) == LNV_OK);
        LNV_CHECK_EQ_INT((int)memcmp(px0, new_col, 4u), 0);
        LNV_CHECK_EQ_INT((int)memcmp(px1, other_col, 4u), 0);

        /* Restore base colors for round 1. */
        if (round == 0) {
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_texture_update(dev, t0, &reg, k_red, 4u) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_texture_update(dev, t1, &reg, k_blue, 4u) == LNV_OK);
            cmd = NULL;
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        }
    }

    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_texture_destroy(dev, t1);
    lnv_gpu_texture_destroy(dev, t0);
    lnv_gpu_buffer_destroy(dev, rb1);
    lnv_gpu_buffer_destroy(dev, rb0);
    lnv_gpu_buffer_destroy(dev, up);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* ==== RFC-0027: Embedded GLES3 / GL 3.3 Core API tests ======================================== */

static uint32_t g_embed_spy_calls = 0u;
static bool g_embed_spy_allow_gl = true;
static uint32_t g_embed_spy_next_id = 1u;

static LnvGLenum LNV_GL_APIENTRY spy_glGetError(void) { g_embed_spy_calls++; return LNV_GL_NO_ERROR; }
static const LnvGLubyte *LNV_GL_APIENTRY spy_glGetString(LnvGLenum name)
{
    g_embed_spy_calls++;
    return mock_glGetString(name);
}
static const LnvGLubyte *LNV_GL_APIENTRY spy_glGetStringi(LnvGLenum name, LnvGLuint idx)
{
    g_embed_spy_calls++;
    return mock_glGetStringi(name, idx);
}
static void LNV_GL_APIENTRY spy_glGetIntegerv(LnvGLenum pname, LnvGLint *data)
{
    g_embed_spy_calls++;
    mock_glGetIntegerv(pname, data);
}
static void LNV_GL_APIENTRY spy_glGetFloatv(LnvGLenum pname, LnvGLfloat *data)
{
    g_embed_spy_calls++;
    mock_glGetFloatv(pname, data);
}
static void LNV_GL_APIENTRY spy_glGetBooleanv(LnvGLenum pname, LnvGLboolean *data)
{
    g_embed_spy_calls++;
    if (pname == LNV_GL_COLOR_WRITEMASK) {
        data[0] = data[1] = data[2] = data[3] = LNV_GL_TRUE;
        return;
    }
    *data = LNV_GL_FALSE;
}
static void LNV_GL_APIENTRY spy_glGetIntegeri_v(LnvGLenum t, LnvGLuint i, LnvGLint *data)
{
    g_embed_spy_calls++;
    (void)t; (void)i;
    *data = 0;
}
static void LNV_GL_APIENTRY spy_glGetInteger64i_v(LnvGLenum t, LnvGLuint i, LnvGLint64 *data)
{
    g_embed_spy_calls++;
    (void)t; (void)i;
    *data = 0;
}
static LnvGLboolean LNV_GL_APIENTRY spy_glIsEnabled(LnvGLenum cap)
{
    g_embed_spy_calls++;
    (void)cap;
    return LNV_GL_FALSE;
}
static void LNV_GL_APIENTRY spy_glGenOne(LnvGLsizei n, LnvGLuint *ids)
{
    LnvGLsizei i;
    g_embed_spy_calls++;
    for (i = 0; i < n; ++i) ids[i] = g_embed_spy_next_id++;
}
static void LNV_GL_APIENTRY spy_glDeleteIds(LnvGLsizei n, const LnvGLuint *ids)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
    (void)n; (void)ids;
}
static void LNV_GL_APIENTRY spy_glGetInternalformativ(LnvGLenum target, LnvGLenum internalfmt,
                                                      LnvGLenum pname, LnvGLsizei buf_size,
                                                      LnvGLint *params)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
    (void)target; (void)internalfmt;
    if (buf_size > 0 && params != NULL) {
        if (pname == LNV_GL_NUM_SAMPLE_COUNTS) *params = 1;
        else if (pname == LNV_GL_SAMPLES) *params = 4;
        else *params = 0;
    }
}
static void LNV_GL_APIENTRY spy_glActiveTexture(LnvGLenum tex)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
    (void)tex;
}
static void LNV_GL_APIENTRY spy_glBindObj(LnvGLenum target, LnvGLuint obj)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
    (void)target; (void)obj;
}
static void LNV_GL_APIENTRY spy_glBindOne(LnvGLuint obj)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
    (void)obj;
}
static void LNV_GL_APIENTRY spy_glPixelStorei(LnvGLenum pname, LnvGLint param)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
    (void)pname; (void)param;
}
static void LNV_GL_APIENTRY spy_glDummy(void)
{
    g_embed_spy_calls++;
    LNV_CHECK(g_embed_spy_allow_gl);
}

static void *spy_get_proc(const char *name, void *user)
{
    void *p = NULL;
    (void)user;
    if (g_mock_gl.missing_sym != NULL && strcmp(name, g_mock_gl.missing_sym) == 0) return NULL;
    if (strcmp(name, "glIsEnabledi") == 0 || strcmp(name, "glGetBooleani_v") == 0 ||
        strcmp(name, "glClipControl") == 0) {
        return NULL;
    }
    if (strcmp(name, "glGetError") == 0) { LnvGLenum (LNV_GL_APIENTRY *f)(void) = spy_glGetError; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetString") == 0) { const LnvGLubyte *(LNV_GL_APIENTRY *f)(LnvGLenum) = spy_glGetString; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetStringi") == 0) { const LnvGLubyte *(LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLuint) = spy_glGetStringi; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetIntegerv") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLint *) = spy_glGetIntegerv; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetFloatv") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLfloat *) = spy_glGetFloatv; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetBooleanv") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLboolean *) = spy_glGetBooleanv; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetIntegeri_v") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLuint, LnvGLint *) = spy_glGetIntegeri_v; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetInteger64i_v") == 0) { void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLuint, LnvGLint64 *) = spy_glGetInteger64i_v; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glIsEnabled") == 0) { LnvGLboolean (LNV_GL_APIENTRY *f)(LnvGLenum) = spy_glIsEnabled; memcpy(&p, &f, sizeof(p)); return p; }
    if (strcmp(name, "glGetInternalformativ") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLenum, LnvGLenum, LnvGLsizei, LnvGLint *) = spy_glGetInternalformativ;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    if (strcmp(name, "glActiveTexture") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLenum) = spy_glActiveTexture;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    if (strcmp(name, "glBindBuffer") == 0 || strcmp(name, "glBindFramebuffer") == 0 ||
        strcmp(name, "glBindTexture") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLuint) = spy_glBindObj;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    if (strcmp(name, "glUseProgram") == 0 || strcmp(name, "glBindVertexArray") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLuint) = spy_glBindOne;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    if (strcmp(name, "glPixelStorei") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLenum, LnvGLint) = spy_glPixelStorei;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    if (strcmp(name, "glGenFramebuffers") == 0 || strcmp(name, "glGenVertexArrays") == 0 ||
        strcmp(name, "glGenBuffers") == 0 || strcmp(name, "glGenTextures") == 0 ||
        strcmp(name, "glGenSamplers") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLsizei, LnvGLuint *) = spy_glGenOne;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    if (strcmp(name, "glDeleteFramebuffers") == 0 || strcmp(name, "glDeleteVertexArrays") == 0 ||
        strcmp(name, "glDeleteBuffers") == 0 || strcmp(name, "glDeleteTextures") == 0 ||
        strcmp(name, "glDeleteSamplers") == 0) {
        void (LNV_GL_APIENTRY *f)(LnvGLsizei, const LnvGLuint *) = spy_glDeleteIds;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
    {
        void (LNV_GL_APIENTRY *f)(void) = spy_glDummy;
        memcpy(&p, &f, sizeof(p));
        return p;
    }
}

static void test_gles3_embed_validation_and_lost_zero_gl(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuGles3Import imp = lnv_gpu_gles3_import_default();
    LnvGpuGles3TextureImport ti = lnv_gpu_gles3_texture_import_default();
    LnvGpuGles3FboImport fi = lnv_gpu_gles3_fbo_import_default();
    LnvGpuTexture htex = {0u}, hfbo = {0u};
    LnvGpuSwapchainDesc scd;
    LnvGpuSwapchain *sc = NULL;

    mock_gl_reset_valid_es3();
    g_embed_spy_calls = 0u;
    g_embed_spy_allow_gl = true;
    g_embed_spy_next_id = 1u;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Device import argument validation. */
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_gles3(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);
    imp.size = 4u;
    imp.get_proc_address = spy_get_proc;
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_gles3(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);
    imp = lnv_gpu_gles3_import_default();
    imp.get_proc_address = spy_get_proc;
    imp.flags = 0x80u;
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_gles3(ctx, &imp, NULL, &dev), LNV_ERR_INVALID_ARGUMENT);

    /* Valid embedded import. */
    imp.flags = 0u;
    LNV_REQUIRE(lnv_gpu_device_import_gles3(ctx, &imp, NULL, &dev) == LNV_OK);
    LNV_CHECK_EQ_INT((int)lnv_gpu_device_backend(dev), (int)LNV_GPU_BACKEND_GLES3);

    /* Swapchain creation is unsupported on imported devices. */
    memset(&scd, 0, sizeof(scd));
    scd.size = (uint32_t)sizeof(scd);
    scd.width = 64u;
    scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    scd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    scd.surface.window = (void *)(uintptr_t)1;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(dev, &scd, &sc), LNV_ERR_UNSUPPORTED);

    /* Texture import validation. */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_gles3(dev, &ti, &htex), LNV_ERR_INVALID_ARGUMENT);
    ti.texture = 42u;
    ti.width = 16u;
    ti.height = 16u;
    ti.usage = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_gles3(dev, &ti, &htex), LNV_ERR_INVALID_ARGUMENT);
    ti.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET;
    ti.format = LNV_GPU_FORMAT_D32_FLOAT;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_gles3(dev, &ti, &htex), LNV_ERR_UNSUPPORTED);
    ti.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    LNV_REQUIRE(lnv_gpu_texture_import_gles3(dev, &ti, &htex) == LNV_OK);

    /* FBO import validation (sample_count strictly in {0,1,2,4,8} and <= caps.max_msaa_samples). */
    fi.width = 16u;
    fi.height = 16u;
    fi.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    fi.sample_count = 3u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_gles3_fbo(dev, &fi, &hfbo), LNV_ERR_INVALID_ARGUMENT);
    fi.sample_count = 8u; /* mock max_samples = 4 */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_gles3_fbo(dev, &fi, &hfbo), LNV_ERR_UNSUPPORTED);
    fi.sample_count = 0u;
    fi.fbo = 0u; /* FBO 0 is valid */
    LNV_REQUIRE(lnv_gpu_texture_import_gles3_fbo(dev, &fi, &hfbo) == LNV_OK);

    /* Restore before lost must fail with PRECONDITION and make zero GL calls. */
    g_embed_spy_calls = 0u;
    g_embed_spy_allow_gl = false;
    LNV_CHECK_EQ_INT(lnv_gpu_device_restore_gles3(dev, &imp), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(g_embed_spy_calls, 0u);

    /* Lost + destroy imported wrappers must make ZERO GL calls (old context may be dead). */
    LNV_CHECK_OK(lnv_gpu_device_lost(dev));
    LNV_CHECK_EQ_U64(g_embed_spy_calls, 0u);
    /* Restore while old imported wrappers are still alive returns PRECONDITION with zero GL calls. */
    LNV_CHECK_EQ_INT(lnv_gpu_device_restore_gles3(dev, &imp), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_U64(g_embed_spy_calls, 0u);
    lnv_gpu_texture_destroy(dev, htex);
    lnv_gpu_texture_destroy(dev, hfbo);
    LNV_CHECK_EQ_U64(g_embed_spy_calls, 0u);

    /* Failed restore leaves device lost and safe to retry or destroy. */
    g_embed_spy_allow_gl = true;
    g_mock_gl.missing_sym = "glDrawArraysInstanced";
    LNV_CHECK_EQ_INT(lnv_gpu_device_restore_gles3(dev, &imp), LNV_ERR_UNSUPPORTED);
    g_mock_gl.missing_sym = NULL;
    LNV_CHECK_OK(lnv_gpu_device_restore_gles3(dev, &imp));
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(dev), 1u);

    /* Second loss + destroy with GL forbidden makes zero GL calls. */
    g_embed_spy_calls = 0u;
    g_embed_spy_allow_gl = false;
    LNV_CHECK_OK(lnv_gpu_device_lost(dev));
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(g_embed_spy_calls, 0u);

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

static bool embed_create_host_gl_ctx_(LnvContext *ctx, LnvGlPlatformCtx_ **out_ctx)
{
    *out_ctx = NULL;
#if defined(LNV_PLATFORM_WINDOWS)
    return lnv_gles3_ctx_create_wgl_(ctx, 0u, out_ctx) == LNV_OK;
#elif defined(LNV_PLATFORM_ANDROID)
    return lnv_gles3_ctx_create_egl_(ctx, 0u, NULL, out_ctx) == LNV_OK;
#elif defined(LNV_PLATFORM_LINUX)
    if (lnv_gles3_ctx_create_egl_(ctx, 0u, NULL, out_ctx) == LNV_OK) return true;
    return lnv_gles3_ctx_create_glx_(ctx, 0u, out_ctx) == LNV_OK;
#else
    LNV_UNUSED(ctx);
    return false;
#endif
}

static void embed_make_host_fbo_(const LnvGlProcs_ *gl, uint32_t w, uint32_t h,
                                 LnvGLuint *out_tex, LnvGLuint *out_fbo)
{
    gl->GenTextures(1, out_tex);
    gl->BindTexture(LNV_GL_TEXTURE_2D, *out_tex);
    gl->TexImage2D(LNV_GL_TEXTURE_2D, 0, (LnvGLint)LNV_GL_RGBA8, (LnvGLsizei)w, (LnvGLsizei)h, 0,
                   LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, NULL);
    gl->TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MIN_FILTER, (LnvGLint)LNV_GL_NEAREST);
    gl->TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MAG_FILTER, (LnvGLint)LNV_GL_NEAREST);
    gl->GenFramebuffers(1, out_fbo);
    gl->BindFramebuffer(LNV_GL_FRAMEBUFFER, *out_fbo);
    gl->FramebufferTexture2D(LNV_GL_FRAMEBUFFER, LNV_GL_COLOR_ATTACHMENT0, LNV_GL_TEXTURE_2D, *out_tex, 0);
    LNV_CHECK_EQ_U64(gl->CheckFramebufferStatus(LNV_GL_FRAMEBUFFER), LNV_GL_FRAMEBUFFER_COMPLETE);
    gl->BindFramebuffer(LNV_GL_FRAMEBUFFER, 0u);
    gl->BindTexture(LNV_GL_TEXTURE_2D, 0u);
}

static void test_gles3_embed_host_state_and_fbo_render(void)
{
    LnvContext *ctx = NULL;
    LnvGlPlatformCtx_ *host_ctx = NULL, *host_ctx2 = NULL;
    LnvGlProcs_ hgl;
    LnvGlProbe_ hpr;
    LnvGLboolean (LNV_GL_APIENTRY *pIsTexture)(LnvGLuint) = NULL;
    LnvGLboolean (LNV_GL_APIENTRY *pIsFramebuffer)(LnvGLuint) = NULL;
    LnvGpuGles3Import imp = lnv_gpu_gles3_import_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuGles3TextureImport ti = lnv_gpu_gles3_texture_import_default();
    LnvGpuGles3FboImport fi = lnv_gpu_gles3_fbo_import_default();
    LnvGpuTexture tex_a = {0u}, tex_b = {0u}, host_tex_h = {0u}, depth_h = {0u};
    LnvGpuTextureDesc td;
    LnvGpuShaderDesc sd;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuPipeline pipe = {0u};
    LnvGpuSamplerDesc smpd;
    LnvGpuSampler smp = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuRenderPassDesc rp;
    LnvGpuColorAttachment ca;
    LnvGpuDepthStencilAttachment da;
    LnvGpuBindGroupEntry bge[2];
    LnvGpuBindGroupDesc bgd;
    LnvGpuBindingDecl fs_bindings[2];
    LnvGLuint fbo_a_tex = 0u, fbo_a = 0u, fbo_b_tex = 0u, fbo_b = 0u, src_tex = 0u;
    LnvGLuint host_vao = 0u, host_bufs[6] = {0u}, host_ubo = 0u, host_unit_tex = 0u, host_smp = 0u;
    LnvGLuint host_vs = 0u, host_fs = 0u, host_prog = 0u;
    LnvGLint v4[4] = {0}, sc4[4] = {0}, got_i = 0, expected_st_ref = 0;
    LnvGLint64 got_i64 = 0;
    LnvGLfloat f4[4] = {0};
    LnvGLboolean b4[4] = {0}, got_b = 0;
    unsigned char px_src[4 * 4 * 4];
    unsigned char px_out[4 * 4 * 4];
    size_t i;
    LnvResult r;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    if (!embed_create_host_gl_ctx_(ctx, &host_ctx)) {
        printf("  skipping embed_host_state_and_fbo_render: no host GL context available\n");
        lnv_context_destroy(ctx);
        return;
    }
    LNV_REQUIRE(lnv_gles3_load_and_probe_(ctx, host_ctx->get_proc, host_ctx->get_proc_user, &hgl, &hpr) == LNV_OK);
    {
        void *pt = host_ctx->get_proc("glIsTexture", host_ctx->get_proc_user);
        void *pf = host_ctx->get_proc("glIsFramebuffer", host_ctx->get_proc_user);
        if (pt != NULL) memcpy(&pIsTexture, &pt, sizeof(pt));
        if (pf != NULL) memcpy(&pIsFramebuffer, &pf, sizeof(pf));
    }

    /* Build independent host FBOs (simulating two QOpenGLWidgets) and a host RGBA8 texture. */
    embed_make_host_fbo_(&hgl, 4u, 4u, &fbo_a_tex, &fbo_a);
    embed_make_host_fbo_(&hgl, 4u, 4u, &fbo_b_tex, &fbo_b);
    for (i = 0u; i < 16u; ++i) {
        px_src[i * 4u + 0u] = 17u;
        px_src[i * 4u + 1u] = 200u;
        px_src[i * 4u + 2u] = 99u;
        px_src[i * 4u + 3u] = 255u;
    }
    hgl.GenTextures(1, &src_tex);
    hgl.BindTexture(LNV_GL_TEXTURE_2D, src_tex);
    hgl.TexImage2D(LNV_GL_TEXTURE_2D, 0, (LnvGLint)LNV_GL_RGBA8, 4, 4, 0,
                   LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, px_src);
    hgl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_BASE_LEVEL, 0);
    hgl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MAX_LEVEL, 0);
    hgl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MIN_FILTER, (LnvGLint)LNV_GL_NEAREST);
    hgl.TexParameteri(LNV_GL_TEXTURE_2D, LNV_GL_TEXTURE_MAG_FILTER, (LnvGLint)LNV_GL_NEAREST);
    hgl.BindTexture(LNV_GL_TEXTURE_2D, 0u);

    /* Create distinct non-default host GL objects and state (ADR-0020 §6.2). */
    hgl.GenVertexArrays(1, &host_vao);
    hgl.GenBuffers(6, host_bufs);
    hgl.GenBuffers(1, &host_ubo);
    hgl.BindVertexArray(host_vao);
    hgl.BindBuffer(LNV_GL_ARRAY_BUFFER, host_bufs[0]);
    hgl.BindBuffer(LNV_GL_ELEMENT_ARRAY_BUFFER, host_bufs[1]);
    hgl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, host_bufs[2]);
    hgl.BindBuffer(LNV_GL_PIXEL_UNPACK_BUFFER, host_bufs[3]);
    hgl.BindBuffer(LNV_GL_COPY_READ_BUFFER, host_bufs[4]);
    hgl.BindBuffer(LNV_GL_COPY_WRITE_BUFFER, host_bufs[5]);
    hgl.BindBuffer(LNV_GL_UNIFORM_BUFFER, host_ubo);
    hgl.BufferData(LNV_GL_UNIFORM_BUFFER, 512, NULL, LNV_GL_STATIC_DRAW);
    hgl.BindBufferRange(LNV_GL_UNIFORM_BUFFER, 0u, host_ubo, 256, 256);

    hgl.GenTextures(1, &host_unit_tex);
    hgl.GenSamplers(1, &host_smp);
    hgl.ActiveTexture(LNV_GL_TEXTURE0);
    hgl.BindTexture(LNV_GL_TEXTURE_2D, host_unit_tex);
    hgl.BindSampler(0u, host_smp);
    hgl.ActiveTexture(LNV_GL_TEXTURE0 + 3u);

    {
        const char *vs_src = hpr.is_es ? "#version 300 es\nvoid main(){gl_Position=vec4(0.0);}\n"
                                       : "#version 330 core\nvoid main(){gl_Position=vec4(0.0);}\n";
        const char *fs_src = hpr.is_es ? "#version 300 es\nprecision mediump float;out vec4 c;void main(){c=vec4(1.0);}\n"
                                       : "#version 330 core\nout vec4 c;void main(){c=vec4(1.0);}\n";
        host_vs = hgl.CreateShader(LNV_GL_VERTEX_SHADER);
        hgl.ShaderSource(host_vs, 1, &vs_src, NULL);
        hgl.CompileShader(host_vs);
        host_fs = hgl.CreateShader(LNV_GL_FRAGMENT_SHADER);
        hgl.ShaderSource(host_fs, 1, &fs_src, NULL);
        hgl.CompileShader(host_fs);
        host_prog = hgl.CreateProgram();
        hgl.AttachShader(host_prog, host_vs);
        hgl.AttachShader(host_prog, host_fs);
        hgl.LinkProgram(host_prog);
        hgl.UseProgram(host_prog);
    }

    hgl.BindFramebuffer(LNV_GL_DRAW_FRAMEBUFFER, fbo_b);
    hgl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, fbo_a);
    hgl.Viewport(3, 5, 17, 19);
    hgl.Enable(LNV_GL_SCISSOR_TEST);
    hgl.Scissor(2, 4, 11, 13);
    hgl.Enable(LNV_GL_BLEND);
    hgl.BlendFuncSeparate(LNV_GL_SRC_ALPHA, LNV_GL_ONE_MINUS_SRC_ALPHA, LNV_GL_ONE, LNV_GL_ZERO);
    hgl.BlendEquationSeparate(LNV_GL_FUNC_SUBTRACT, LNV_GL_FUNC_ADD);
    hgl.BlendColor(0.2f, 0.4f, 0.6f, 0.8f);
    hgl.ColorMask(LNV_GL_TRUE, LNV_GL_FALSE, LNV_GL_TRUE, LNV_GL_FALSE);
    hgl.Enable(LNV_GL_CULL_FACE);
    hgl.CullFace(LNV_GL_FRONT);
    hgl.FrontFace(LNV_GL_CW);
    hgl.Enable(LNV_GL_DEPTH_TEST);
    hgl.DepthFunc(LNV_GL_GREATER);
    hgl.DepthMask(LNV_GL_FALSE);
    hgl.Enable(LNV_GL_STENCIL_TEST);
    hgl.StencilFuncSeparate(LNV_GL_FRONT, LNV_GL_NOTEQUAL, 7, 0x55u);
    hgl.StencilMaskSeparate(LNV_GL_FRONT, 0x33u);
    /* OpenGL ES 3.x clamps GL_STENCIL_REF to [0, 2^s - 1] for the bound draw FBO (s=0 on color-only fbo_b). */
    hgl.GetIntegerv(LNV_GL_STENCIL_REF, &expected_st_ref);
    if (!hpr.is_es) LNV_CHECK_EQ_INT(expected_st_ref, 7);
    hgl.PixelStorei(LNV_GL_PACK_ALIGNMENT, 2);
    hgl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, 13);
    hgl.PixelStorei(LNV_GL_UNPACK_ALIGNMENT, 8);
    hgl.PixelStorei(LNV_GL_UNPACK_ROW_LENGTH, 29);
    if (!hpr.is_es) hgl.Enable(LNV_GL_FRAMEBUFFER_SRGB);

    /* Import host context with full state preservation (flags = 0). */
    imp.get_proc_address = host_ctx->get_proc;
    imp.get_proc_user = host_ctx->get_proc_user;
    imp.flags = 0u;
    LNV_REQUIRE(lnv_gpu_device_import_gles3(ctx, &imp, NULL, &dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);

    /* Seed a pre-existing host GL error so Debug active-context drain path is exercised. */
    hgl.Enable(0x1234u);

    /* Import two host FBOs and one host 2D texture. */
    fi.fbo = fbo_a; fi.width = 4u; fi.height = 4u; fi.format = LNV_GPU_FORMAT_RGBA8_UNORM; fi.y_up = true;
    LNV_REQUIRE(lnv_gpu_texture_import_gles3_fbo(dev, &fi, &tex_a) == LNV_OK);
    fi.fbo = fbo_b;
    LNV_REQUIRE(lnv_gpu_texture_import_gles3_fbo(dev, &fi, &tex_b) == LNV_OK);
    ti.texture = src_tex; ti.width = 4u; ti.height = 4u; ti.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    ti.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC;
    ti.y_up = true;
    LNV_REQUIRE(lnv_gpu_texture_import_gles3(dev, &ti, &host_tex_h) == LNV_OK);

    /* Pairing an imported FBO with a Lunivect depth texture must return LNV_ERR_UNSUPPORTED. */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_D32_FLOAT;
    td.width = 4u; td.height = 4u; td.mip_levels = 1u; td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &depth_h) == LNV_OK);

    {
        static const char k_embed_vs_es[] =
            "#version 300 es\n"
            "uniform vec4 u_lnv_ndc_fix;\n"
            "out vec2 v_uv;\n"
            "void main() {\n"
            "  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);\n"
            "  v_uv = p * 0.5 + 0.5;\n"
            "  gl_Position = vec4(p.x, p.y * u_lnv_ndc_fix.x, 0.0, 1.0);\n"
            "}\n";
        static const char k_embed_vs_330[] =
            "#version 330 core\n"
            "uniform vec4 u_lnv_ndc_fix;\n"
            "out vec2 v_uv;\n"
            "void main() {\n"
            "  vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);\n"
            "  v_uv = p * 0.5 + 0.5;\n"
            "  gl_Position = vec4(p.x, p.y * u_lnv_ndc_fix.x, 0.0, 1.0);\n"
            "}\n";
        static const char k_embed_fs_es[] =
            "#version 300 es\n"
            "precision mediump float;\n"
            "uniform sampler2D lnv_s_f_t0_s1;\n"
            "in vec2 v_uv;\n"
            "out vec4 o_col;\n"
            "void main() { o_col = texture(lnv_s_f_t0_s1, v_uv); }\n";
        static const char k_embed_fs_330[] =
            "#version 330 core\n"
            "uniform sampler2D lnv_s_f_t0_s1;\n"
            "in vec2 v_uv;\n"
            "out vec4 o_col;\n"
            "void main() { o_col = texture(lnv_s_f_t0_s1, v_uv); }\n";
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.stage = LNV_GPU_STAGE_VERTEX;
        sd.format = caps.shader_format;
        sd.code = hpr.is_es ? (const void *)k_embed_vs_es : (const void *)k_embed_vs_330;
        sd.code_size = hpr.is_es ? (sizeof(k_embed_vs_es) - 1u) : (sizeof(k_embed_vs_330) - 1u);
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);

        memset(fs_bindings, 0, sizeof(fs_bindings));
        fs_bindings[0].group = 0u; fs_bindings[0].binding = 0u;
        fs_bindings[0].kind = LNV_GPU_BINDING_TEXTURE; fs_bindings[0].slot = 0u;
        fs_bindings[1].group = 0u; fs_bindings[1].binding = 1u;
        fs_bindings[1].kind = LNV_GPU_BINDING_SAMPLER; fs_bindings[1].slot = 1u;
        sd.stage = LNV_GPU_STAGE_FRAGMENT;
        sd.code = hpr.is_es ? (const void *)k_embed_fs_es : (const void *)k_embed_fs_330;
        sd.code_size = hpr.is_es ? (sizeof(k_embed_fs_es) - 1u) : (sizeof(k_embed_fs_330) - 1u);
        sd.bindings = fs_bindings;
        sd.binding_count = 2u;
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);
    }
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    ct.write_mask = 0xFu;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs; pd.fragment_shader = fs;
    pd.color_target_count = 1u; pd.color_targets = &ct;
    pd.topology = LNV_GPU_TOPOLOGY_TRIANGLE_LIST;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);
    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    LNV_REQUIRE(lnv_gpu_sampler_create(dev, &smpd, &smp) == LNV_OK);

    /* Verify depth + imported host FBO fails cleanly. */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = tex_a; ca.load = LNV_GPU_LOAD_CLEAR; ca.store = LNV_GPU_STORE_STORE;
    ca.clear[0] = 1.0f; ca.clear[3] = 1.0f;
    memset(&da, 0, sizeof(da));
    da.texture = depth_h; da.depth_load = LNV_GPU_LOAD_CLEAR; da.depth_store = LNV_GPU_STORE_DONT_CARE;
    da.clear_depth = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color_count = 1u; rp.color = &ca; rp.depth_stencil = &da;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    r = lnv_gpu_submit(dev, cmd);
    LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    /* Draw imported host texture (17, 200, 99, 255) into fboA and clear fboB to blue (0, 0, 255, 255). */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    rp = lnv_gpu_render_pass_desc_default();
    rp.color_count = 1u; rp.color = &ca;
    ca.texture = tex_a; ca.load = LNV_GPU_LOAD_CLEAR; ca.store = LNV_GPU_STORE_STORE;
    ca.clear[0] = 1.0f; ca.clear[1] = 0.0f; ca.clear[2] = 0.0f; ca.clear[3] = 1.0f;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u; bge[0].texture = host_tex_h;
    bge[1].binding = 1u; bge[1].sampler = smp;
    memset(&bgd, 0, sizeof(bgd));
    bgd.entries = bge; bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);

    ca.texture = tex_b;
    ca.clear[0] = 0.0f; ca.clear[1] = 0.0f; ca.clear[2] = 1.0f; ca.clear[3] = 1.0f;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));

    /* Verify EVERY saved host GL state field is preserved bit-for-bit. */
    hgl.GetIntegerv(LNV_GL_VERTEX_ARRAY_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_vao);
    hgl.GetIntegerv(LNV_GL_CURRENT_PROGRAM, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_prog);
    hgl.GetIntegerv(LNV_GL_DRAW_FRAMEBUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)fbo_b);
    hgl.GetIntegerv(LNV_GL_READ_FRAMEBUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)fbo_a);
    hgl.GetIntegerv(LNV_GL_ARRAY_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_bufs[0]);
    hgl.GetIntegerv(LNV_GL_ELEMENT_ARRAY_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_bufs[1]);
    hgl.GetIntegerv(LNV_GL_PIXEL_PACK_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_bufs[2]);
    hgl.GetIntegerv(LNV_GL_PIXEL_UNPACK_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_bufs[3]);
    hgl.GetIntegerv(LNV_GL_COPY_READ_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_bufs[4]);
    hgl.GetIntegerv(LNV_GL_COPY_WRITE_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_bufs[5]);
    hgl.GetIntegerv(LNV_GL_UNIFORM_BUFFER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_ubo);
    hgl.GetIntegeri_v(LNV_GL_UNIFORM_BUFFER_BINDING, 0u, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_ubo);
    hgl.GetInteger64i_v(LNV_GL_UNIFORM_BUFFER_START, 0u, &got_i64); LNV_CHECK_EQ_U64((uint64_t)got_i64, 256u);
    hgl.GetInteger64i_v(LNV_GL_UNIFORM_BUFFER_SIZE, 0u, &got_i64); LNV_CHECK_EQ_U64((uint64_t)got_i64, 256u);
    hgl.GetIntegerv(LNV_GL_ACTIVE_TEXTURE, &got_i); LNV_CHECK_EQ_INT(got_i, (int)(LNV_GL_TEXTURE0 + 3u));
    hgl.ActiveTexture(LNV_GL_TEXTURE0);
    hgl.GetIntegerv(LNV_GL_TEXTURE_BINDING_2D, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_unit_tex);
    hgl.GetIntegerv(LNV_GL_SAMPLER_BINDING, &got_i); LNV_CHECK_EQ_INT(got_i, (int)host_smp);
    hgl.GetIntegerv(LNV_GL_VIEWPORT, v4);
    LNV_CHECK(v4[0] == 3 && v4[1] == 5 && v4[2] == 17 && v4[3] == 19);
    LNV_CHECK(hgl.IsEnabled(LNV_GL_SCISSOR_TEST) == LNV_GL_TRUE);
    hgl.GetIntegerv(LNV_GL_SCISSOR_BOX, sc4);
    LNV_CHECK(sc4[0] == 2 && sc4[1] == 4 && sc4[2] == 11 && sc4[3] == 13);
    LNV_CHECK(hgl.IsEnabled(LNV_GL_BLEND) == LNV_GL_TRUE);
    hgl.GetIntegerv(LNV_GL_BLEND_SRC_RGB, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_SRC_ALPHA);
    hgl.GetIntegerv(LNV_GL_BLEND_DST_RGB, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_ONE_MINUS_SRC_ALPHA);
    hgl.GetIntegerv(LNV_GL_BLEND_EQUATION_RGB, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_FUNC_SUBTRACT);
    hgl.GetFloatv(LNV_GL_BLEND_COLOR, f4);
    LNV_CHECK(f4[0] > 0.19f && f4[0] < 0.21f && f4[3] > 0.79f && f4[3] < 0.81f);
    hgl.GetBooleanv(LNV_GL_COLOR_WRITEMASK, b4);
    LNV_CHECK(b4[0] == LNV_GL_TRUE && b4[1] == LNV_GL_FALSE && b4[2] == LNV_GL_TRUE && b4[3] == LNV_GL_FALSE);
    LNV_CHECK(hgl.IsEnabled(LNV_GL_DITHER) == LNV_GL_TRUE);   /* nobody touched it: on by default */
    LNV_CHECK(hgl.IsEnabled(LNV_GL_CULL_FACE) == LNV_GL_TRUE);
    hgl.GetIntegerv(LNV_GL_CULL_FACE_MODE, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_FRONT);
    hgl.GetIntegerv(LNV_GL_FRONT_FACE, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_CW);
    LNV_CHECK(hgl.IsEnabled(LNV_GL_DEPTH_TEST) == LNV_GL_TRUE);
    hgl.GetIntegerv(LNV_GL_DEPTH_FUNC, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_GREATER);
    hgl.GetBooleanv(LNV_GL_DEPTH_WRITEMASK, &got_b); LNV_CHECK(got_b == LNV_GL_FALSE);
    LNV_CHECK(hgl.IsEnabled(LNV_GL_STENCIL_TEST) == LNV_GL_TRUE);
    hgl.GetIntegerv(LNV_GL_STENCIL_FUNC, &got_i); LNV_CHECK_EQ_INT(got_i, (int)LNV_GL_NOTEQUAL);
    hgl.GetIntegerv(LNV_GL_STENCIL_REF, &got_i); LNV_CHECK_EQ_INT(got_i, expected_st_ref);
    hgl.GetIntegerv(LNV_GL_STENCIL_VALUE_MASK, &got_i); LNV_CHECK_EQ_INT(got_i, 0x55);
    hgl.GetIntegerv(LNV_GL_STENCIL_WRITEMASK, &got_i); LNV_CHECK_EQ_INT(got_i, 0x33);
    hgl.GetIntegerv(LNV_GL_PACK_ALIGNMENT, &got_i); LNV_CHECK_EQ_INT(got_i, 2);
    hgl.GetIntegerv(LNV_GL_PACK_ROW_LENGTH, &got_i); LNV_CHECK_EQ_INT(got_i, 13);
    hgl.GetIntegerv(LNV_GL_UNPACK_ALIGNMENT, &got_i); LNV_CHECK_EQ_INT(got_i, 8);
    hgl.GetIntegerv(LNV_GL_UNPACK_ROW_LENGTH, &got_i); LNV_CHECK_EQ_INT(got_i, 29);
    if (!hpr.is_es) LNV_CHECK(hgl.IsEnabled(LNV_GL_FRAMEBUFFER_SRGB) == LNV_GL_TRUE);

    /* Read back fboA (sampled hostTex: 17, 200, 99, 255) and fboB (blue: 0, 0, 255, 255). */
    hgl.BindBuffer(LNV_GL_PIXEL_PACK_BUFFER, 0u);
    hgl.PixelStorei(LNV_GL_PACK_ALIGNMENT, 1);
    hgl.PixelStorei(LNV_GL_PACK_ROW_LENGTH, 0);
    hgl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, fbo_a);
    memset(px_out, 0, sizeof(px_out));
    hgl.ReadPixels(0, 0, 4, 4, LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, px_out);
    LNV_CHECK(px_out[0] >= 15u && px_out[0] <= 19u && px_out[1] >= 198u && px_out[1] <= 202u &&
              px_out[2] >= 97u && px_out[2] <= 101u && px_out[3] >= 250u);
    hgl.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, fbo_b);
    memset(px_out, 0, sizeof(px_out));
    hgl.ReadPixels(0, 0, 4, 4, LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, px_out);
    LNV_CHECK(px_out[0] <= 5u && px_out[1] <= 5u && px_out[2] >= 250u && px_out[3] >= 250u);

    /* Destroying imported wrappers MUST NOT delete host GL objects. */
    lnv_gpu_texture_destroy(dev, tex_a);
    lnv_gpu_texture_destroy(dev, tex_b);
    lnv_gpu_texture_destroy(dev, host_tex_h);
    if (pIsFramebuffer != NULL) {
        LNV_CHECK(pIsFramebuffer(fbo_a) == LNV_GL_TRUE);
        LNV_CHECK(pIsFramebuffer(fbo_b) == LNV_GL_TRUE);
    }
    if (pIsTexture != NULL) {
        LNV_CHECK(pIsTexture(src_tex) == LNV_GL_TRUE);
    }

    /* Lost -> destroy old context -> restore onto a brand new host context (ASSUME_DIRTY). */
    LNV_CHECK_OK(lnv_gpu_device_lost(dev));
    hgl.DeleteProgram(host_prog);
    hgl.DeleteShader(host_vs);
    hgl.DeleteShader(host_fs);
    hgl.DeleteSamplers(1, &host_smp);
    hgl.DeleteTextures(1, &host_unit_tex);
    hgl.DeleteTextures(1, &src_tex);
    hgl.DeleteFramebuffers(1, &fbo_a);
    hgl.DeleteTextures(1, &fbo_a_tex);
    hgl.DeleteFramebuffers(1, &fbo_b);
    hgl.DeleteTextures(1, &fbo_b_tex);
    hgl.DeleteBuffers(1, &host_ubo);
    hgl.DeleteBuffers(6, host_bufs);
    hgl.DeleteVertexArrays(1, &host_vao);
    host_ctx->destroy(host_ctx);
    host_ctx = NULL;

    if (embed_create_host_gl_ctx_(ctx, &host_ctx2)) {
        LnvGlProcs_ hgl2;
        LnvGlProbe_ hpr2;
        LnvGLuint fbo2_tex = 0u, fbo2 = 0u;
        LnvGpuTexture tex2 = {0u};
        LNV_REQUIRE(lnv_gles3_load_and_probe_(ctx, host_ctx2->get_proc, host_ctx2->get_proc_user, &hgl2, &hpr2) == LNV_OK);
        imp.get_proc_address = host_ctx2->get_proc;
        imp.get_proc_user = host_ctx2->get_proc_user;
        imp.flags = LNV_GPU_GLES3_IMPORT_ASSUME_DIRTY;
        LNV_REQUIRE(lnv_gpu_device_restore_gles3(dev, &imp) == LNV_OK);
        LNV_CHECK_EQ_U64(lnv_gpu_device_generation(dev), 1u);

        embed_make_host_fbo_(&hgl2, 4u, 4u, &fbo2_tex, &fbo2);
        fi.fbo = fbo2;
        LNV_REQUIRE(lnv_gpu_texture_import_gles3_fbo(dev, &fi, &tex2) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        ca.texture = tex2;
        ca.clear[0] = 0.0f; ca.clear[1] = 1.0f; ca.clear[2] = 0.0f; ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color_count = 1u; rp.color = &ca; rp.depth_stencil = NULL;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK(hgl2.IsEnabled(LNV_GL_DITHER) == LNV_GL_FALSE);   /* it was off while we drew, and nothing is put back */

        hgl2.BindFramebuffer(LNV_GL_READ_FRAMEBUFFER, fbo2);
        memset(px_out, 0, sizeof(px_out));
        hgl2.ReadPixels(0, 0, 4, 4, LNV_GL_RGBA, LNV_GL_UNSIGNED_BYTE, px_out);
        LNV_CHECK(px_out[0] <= 5u && px_out[1] >= 250u && px_out[2] <= 5u && px_out[3] >= 250u);

        lnv_gpu_texture_destroy(dev, tex2);
        lnv_gpu_sampler_destroy(dev, smp);
        lnv_gpu_pipeline_destroy(dev, pipe);
        lnv_gpu_shader_destroy(dev, fs);
        lnv_gpu_shader_destroy(dev, vs);
        lnv_gpu_texture_destroy(dev, depth_h);
        lnv_gpu_device_destroy(dev);

        hgl2.DeleteFramebuffers(1, &fbo2);
        hgl2.DeleteTextures(1, &fbo2_tex);
        host_ctx2->destroy(host_ctx2);
    } else {
        lnv_gpu_sampler_destroy(dev, smp);
        lnv_gpu_pipeline_destroy(dev, pipe);
        lnv_gpu_shader_destroy(dev, fs);
        lnv_gpu_shader_destroy(dev, vs);
        lnv_gpu_texture_destroy(dev, depth_h);
        lnv_gpu_device_destroy(dev);
    }

    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}

/* Batch 4 (40#1, #3, #4, #6, #7, #15): unaligned initial row_pitch, depth copy Read/DrawBuffer NONE,
 * pixel-store UNPACK_SKIP_IMAGES/IMAGE_HEIGHT + PACK_SKIP_* reset, R32_UINT clear bounds,
 * sRGB blit isolation (FRAMEBUFFER_SRGB disabled), and self-created lost-device ERROR log once. */
static void test_gles3_b4_pitch_depth_srgb_pixel_store_and_lost_log(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_GLES3;
    if (lnv_gpu_device_create(ctx, &dd, &dev) != LNV_OK) {
        printf("  skipping test_gles3_b4_pitch_depth_srgb_pixel_store_and_lost_log: no GLES3 device\n");
        lnv_context_destroy(ctx);
        return;
    }

    /* 40#1: 3x2 RGBA8 initial upload with non-bpp-multiple row_pitch = 14 bytes. */
    {
        unsigned char src[28];
        unsigned char rb_out[2u * 256u];
        LnvGpuTexture tex = {0u};
        LnvGpuBuffer rb = {0u};
        LnvGpuTextureData init_d;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;
        uint32_t i;
        memset(src, 0xCC, sizeof(src));
        for (i = 0u; i < 12u; ++i) {
            src[i] = (unsigned char)(10u + i);
            src[14u + i] = (unsigned char)(100u + i);
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 3u; td.height = 2u; td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.usage = LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
        memset(&init_d, 0, sizeof(init_d));
        init_d.data = src;
        init_d.row_pitch = 14u;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_d, &tex) == LNV_OK);
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(rb_out);
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = 3u; reg.height = 2u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, tex, &reg, rb, 0u, 256u);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);
        memset(rb_out, 0, sizeof(rb_out));
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, rb_out, sizeof(rb_out)) == LNV_OK);
        LNV_CHECK(memcmp(rb_out, src, 12u) == 0);
        LNV_CHECK(memcmp(rb_out + 256u, src + 14u, 12u) == 0);
        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, tex);
    }

    /* 40#3: D32_FLOAT -> D32_FLOAT copy sets ReadBuffer/DrawBuffers(GL_NONE). */
    {
        LnvGpuTexture ds = {0u}, dd_tex = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuRenderPassDesc rp;
        LnvGpuDepthStencilAttachment da;
        LnvGpuTextureRegion reg;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 4u; td.height = 4u; td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_D32_FLOAT;
        td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &ds) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &dd_tex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&da, 0, sizeof(da));
        da.texture = ds;
        da.depth_load = LNV_GPU_LOAD_CLEAR;
        da.depth_store = LNV_GPU_STORE_STORE;
        da.clear_depth = 0.5f;
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.depth_stencil = &da;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        memset(&reg, 0, sizeof(reg));
        reg.width = 4u; reg.height = 4u;
        lnv_gpu_cmd_copy_texture(cmd, ds, &reg, dd_tex, &reg);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        lnv_gpu_texture_destroy(dev, dd_tex);
        lnv_gpu_texture_destroy(dev, ds);
    }

    /* 40#6: R32_UINT clear rejects negative and >= 2^32 finite floats. */
    {
        LnvGpuTexture u32_tex = {0u};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 4u; td.height = 4u; td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.format = LNV_GPU_FORMAT_R32_UINT;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &u32_tex) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = u32_tex;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        ca.clear[0] = -1.0f; ca.clear[1] = 1e20f; ca.clear[2] = 0.0f; ca.clear[3] = 0.0f;
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_EQ_INT((int)lnv_gpu_submit(dev, cmd), (int)LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        lnv_gpu_texture_destroy(dev, u32_tex);
    }

    /* 40#7: after an sRGB render pass leaves FRAMEBUFFER_SRGB enabled, SRGB -> SRGB copy stays raw bytes. */
    {
        unsigned char grad[256u * 4u];
        unsigned char rb_out[256u * 4u];
        LnvGpuTexture t_srgb1 = {0u}, t_srgb2 = {0u}, t_srgb_rt = {0u};
        LnvGpuBuffer rb = {0u};
        LnvGpuTextureData init_d;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment ca;
        LnvGpuRenderPassDesc rp;
        LnvGpuTextureRegion reg;
        uint32_t i;
        for (i = 0u; i < 256u; ++i) {
            grad[i * 4u + 0u] = (unsigned char)i;
            grad[i * 4u + 1u] = (unsigned char)i;
            grad[i * 4u + 2u] = (unsigned char)i;
            grad[i * 4u + 3u] = 255u;
        }
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.width = 256u; td.height = 1u; td.mip_levels = 1u; td.array_layers = 1u; td.sample_count = 1u;
        td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
        memset(&init_d, 0, sizeof(init_d));
        init_d.data = grad;
        init_d.row_pitch = 256u * 4u;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, &init_d, &t_srgb1) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &t_srgb2) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &t_srgb_rt) == LNV_OK);
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(rb_out);
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = t_srgb_rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        memset(&reg, 0, sizeof(reg));
        reg.width = 256u; reg.height = 1u;
        lnv_gpu_cmd_copy_texture(cmd, t_srgb1, &reg, t_srgb2, &reg);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, t_srgb2, &reg, rb, 0u, 256u * 4u);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        memset(rb_out, 0xAA, sizeof(rb_out));
        LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, rb_out, sizeof(rb_out)) == LNV_OK);
        LNV_CHECK(memcmp(rb_out, grad, sizeof(grad)) == 0);

        lnv_gpu_buffer_destroy(dev, rb);
        lnv_gpu_texture_destroy(dev, t_srgb_rt);
        lnv_gpu_texture_destroy(dev, t_srgb2);
        lnv_gpu_texture_destroy(dev, t_srgb1);
    }

    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);

    /* 40#4: imported GLES3 device preserves UNPACK_SKIP_IMAGES/IMAGE_HEIGHT and ignores host PACK_SKIP_*. */
    {
        LnvContext *ectx = NULL;
        LnvGlPlatformCtx_ *hctx = NULL;
        LnvGlProcs_ hgl;
        LnvGlProbe_ hpr;
        LnvGpuGles3Import imp = lnv_gpu_gles3_import_default();
        LnvGpuDevice *edev = NULL;
        LNV_REQUIRE(lnv_context_create(NULL, &ectx) == LNV_OK);
        if (embed_create_host_gl_ctx_(ectx, &hctx)) {
            unsigned char arr_l0[2u * 2u * 4u], arr_l1[2u * 2u * 4u];
            unsigned char r8_px[4u * 4u], rb_r8[6u * 256u];
            LnvGpuTextureData arr_init[2];
            LnvGpuTextureData r8_init;
            LnvGpuTexture t_arr = {0u}, t_r8 = {0u};
            LnvGpuBuffer rb = {0u};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuTextureRegion reg;
            LnvGLint got_skip_img = 0, got_img_h = 0, got_pack_sr = 0, got_pack_sp = 0;
            uint32_t i;
            LNV_REQUIRE(lnv_gles3_load_and_probe_(ectx, hctx->get_proc, hctx->get_proc_user, &hgl, &hpr) == LNV_OK);
            imp.get_proc_address = hctx->get_proc;
            imp.get_proc_user = hctx->get_proc_user;
            LNV_REQUIRE(lnv_gpu_device_import_gles3(ectx, &imp, NULL, &edev) == LNV_OK);

            for (i = 0u; i < sizeof(arr_l0); ++i) {
                arr_l0[i] = (unsigned char)(1u + i);
                arr_l1[i] = (unsigned char)(50u + i);
            }
            for (i = 0u; i < sizeof(r8_px); ++i) r8_px[i] = (unsigned char)(17u + i * 3u);

            hgl.PixelStorei(LNV_GL_UNPACK_SKIP_IMAGES, 1);
            hgl.PixelStorei(LNV_GL_UNPACK_IMAGE_HEIGHT, 8);
            hgl.PixelStorei(LNV_GL_PACK_SKIP_ROWS, 1);
            hgl.PixelStorei(LNV_GL_PACK_SKIP_PIXELS, 1);

            memset(&td, 0, sizeof(td));
            td.size = (uint32_t)sizeof(td);
            td.width = 2u; td.height = 2u; td.mip_levels = 1u; td.array_layers = 2u; td.sample_count = 1u;
            td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
            td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            td.usage = LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
            memset(arr_init, 0, sizeof(arr_init));
            arr_init[0].data = arr_l0; arr_init[0].row_pitch = 8u;
            arr_init[1].data = arr_l1; arr_init[1].row_pitch = 8u;
            LNV_REQUIRE(lnv_gpu_texture_create(edev, &td, arr_init, &t_arr) == LNV_OK);

            td.width = 4u; td.height = 4u; td.array_layers = 1u;
            td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
            td.format = LNV_GPU_FORMAT_R8_UNORM;
            memset(&r8_init, 0, sizeof(r8_init));
            r8_init.data = r8_px; r8_init.row_pitch = 4u;
            LNV_REQUIRE(lnv_gpu_texture_create(edev, &td, &r8_init, &t_r8) == LNV_OK);

            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = sizeof(rb_r8);
            bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
            LNV_REQUIRE(lnv_gpu_buffer_create(edev, &bd, NULL, &rb) == LNV_OK);

            LNV_REQUIRE(lnv_gpu_begin_frame(edev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(edev, &cmd) == LNV_OK);
            memset(&reg, 0, sizeof(reg));
            reg.width = 2u; reg.height = 2u; reg.layer = 1u;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, t_arr, &reg, rb, 0u, 256u);
            memset(&reg, 0, sizeof(reg));
            reg.width = 4u; reg.height = 4u;
            lnv_gpu_cmd_copy_texture_to_buffer(cmd, t_r8, &reg, rb, 512u, 256u);
            LNV_CHECK_OK(lnv_gpu_submit(edev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(edev));
            LNV_CHECK_OK(lnv_gpu_wait_idle(edev));

            memset(rb_r8, 0, sizeof(rb_r8));
            LNV_REQUIRE(lnv_gpu_buffer_read(edev, rb, 0u, rb_r8, sizeof(rb_r8)) == LNV_OK);
            LNV_CHECK(memcmp(rb_r8, arr_l1, 8u) == 0);
            LNV_CHECK(memcmp(rb_r8 + 256u, arr_l1 + 8u, 8u) == 0);
            LNV_CHECK(memcmp(rb_r8 + 512u, r8_px, 4u) == 0);
            LNV_CHECK(memcmp(rb_r8 + 768u, r8_px + 4u, 4u) == 0);

            hgl.GetIntegerv(LNV_GL_UNPACK_SKIP_IMAGES, &got_skip_img);
            hgl.GetIntegerv(LNV_GL_UNPACK_IMAGE_HEIGHT, &got_img_h);
            hgl.GetIntegerv(LNV_GL_PACK_SKIP_ROWS, &got_pack_sr);
            hgl.GetIntegerv(LNV_GL_PACK_SKIP_PIXELS, &got_pack_sp);
            LNV_CHECK_EQ_INT(got_skip_img, 1);
            LNV_CHECK_EQ_INT(got_img_h, 8);
            LNV_CHECK_EQ_INT(got_pack_sr, 1);
            LNV_CHECK_EQ_INT(got_pack_sp, 1);

            lnv_gpu_buffer_destroy(edev, rb);
            lnv_gpu_texture_destroy(edev, t_r8);
            lnv_gpu_texture_destroy(edev, t_arr);
            lnv_gpu_device_destroy(edev);
            hctx->destroy(hctx);
        }
        LNV_CHECK_EQ_U64(lnv_context_live_objects(ectx), 0u);
        lnv_context_destroy(ectx);
    }

    /* 40#15: self-created device whose plat_ctx->make_current fails marks is_lost once (<= 1 ERROR). */
    {
        ProbeLogCap_ cap;
        LnvLogSink sink;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *lctx = NULL;
        LnvGpuDevice *ldev = NULL;
        LnvGpuBuffer bufs[6];
        uint32_t i;
        memset(&cap, 0, sizeof(cap));
        memset(&sink, 0, sizeof(sink));
        sink.size = (uint32_t)sizeof(sink);
        sink.min_level = LNV_LOG_ERROR;
        sink.write = probe_log_write_;
        sink.user = &cap;
        cd.log = &sink;
        LNV_REQUIRE(lnv_context_create(&cd, &lctx) == LNV_OK);
        if (lnv_gpu_device_create(lctx, &dd, &ldev) == LNV_OK) {
            memset(&bd, 0, sizeof(bd));
            bd.size = (uint32_t)sizeof(bd);
            bd.byte_size = 64u;
            bd.usage = LNV_GPU_BUFFER_COPY_DST;
            for (i = 0u; i < 6u; ++i) {
                bufs[i].id = 0u;
                LNV_REQUIRE(lnv_gpu_buffer_create(ldev, &bd, NULL, &bufs[i]) == LNV_OK);
            }
            lnv_gles3_set_plat_make_current_fail_for_test_(ldev);
            LNV_CHECK_OK(lnv_gpu_device_lost(ldev));
            LNV_CHECK(cap.error_count <= 1u);
            /* PR #375 review #1: non-embedded device must clear is_lost on recover and recreate resources. */
            LNV_CHECK_OK(lnv_gpu_device_recover(ldev));
            {
                LnvGpuBuffer after_rec = {0u};
                LNV_CHECK_OK(lnv_gpu_buffer_create(ldev, &bd, NULL, &after_rec));
                if (after_rec.id != 0u) lnv_gpu_buffer_destroy(ldev, after_rec);
            }
            for (i = 0u; i < 6u; ++i) lnv_gpu_buffer_destroy(ldev, bufs[i]);
            lnv_gpu_device_destroy(ldev);
        }
        LNV_CHECK_EQ_U64(lnv_context_live_objects(lctx), 0u);
        lnv_context_destroy(lctx);
    }
}

#if defined(LNV_PLATFORM_LINUX)
typedef struct G3X11VisInfo_ {
    void *visual;
    unsigned long visualid;
    int screen, depth, cls;
    unsigned long red_mask, green_mask, blue_mask;
    int colormap_size, bits_per_rgb;
} G3X11VisInfo_;

typedef struct G3X11SetAttr_ {
    unsigned long background_pixmap, background_pixel;
    unsigned long border_pixmap, border_pixel;
    int bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    long event_mask, do_not_propagate_mask;
    int override_redirect;
    unsigned long colormap, cursor;
} G3X11SetAttr_;

/* Batch 28 Item 4 (RFC-0030 §4.2): Linux GLES3 (GLX/EGL) transparent swapchain cap, 24-bit rejection,
 * and 32-bit ARGB X11 translucent draw + ARGB pixel readback. */
static void test_gles3_transparent_swapchain_linux(void)
{
    typedef void *(*PfnOpen)(const char *);
    typedef int (*PfnClose)(void *);
    typedef int (*PfnScr)(void *);
    typedef unsigned long (*PfnRoot)(void *, int);
    typedef G3X11VisInfo_ *(*PfnGetVis)(void *, long, G3X11VisInfo_ *, int *);
    typedef unsigned long (*PfnCreateCmap)(void *, unsigned long, void *, int);
    typedef int (*PfnFreeCmap)(void *, unsigned long);
    typedef unsigned long (*PfnCreateWin)(void *, unsigned long, int, int, unsigned int, unsigned int,
                                          unsigned int, int, unsigned int, void *, unsigned long, void *);
    typedef int (*PfnDestroyWin)(void *, unsigned long);
    typedef int (*PfnMap)(void *, unsigned long);
    typedef int (*PfnSync)(void *, int);
    typedef int (*PfnFree)(void *);
    typedef G3XImage_ *(*PfnGetImg)(void *, unsigned long, int, int, unsigned int, unsigned int, unsigned long, int);

    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    G3TestWin_ opaque_win;
    void *lx = NULL, *dpy = NULL;
    PfnOpen p_open = NULL;
    PfnClose p_close = NULL;
    PfnScr p_scr = NULL;
    PfnRoot p_root = NULL;
    PfnGetVis p_get_vis = NULL;
    PfnCreateCmap p_create_cmap = NULL;
    PfnFreeCmap p_free_cmap = NULL;
    PfnCreateWin p_create_win = NULL;
    PfnDestroyWin p_destroy_win = NULL;
    PfnMap p_map = NULL;
    PfnSync p_sync = NULL;
    PfnFree p_free = NULL;
    PfnGetImg p_get_img = NULL;
    int screen, nvis = 0, i;
    unsigned long root, argb_win = 0ul, cmap = 0ul;
    G3X11VisInfo_ tmpl, *vlist = NULL, chosen;
    G3X11SetAttr_ sattr;
    LnvGpuSwapchainDesc scd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuShaderDesc sd;
    LnvGpuShader vs = {0u}, fs = {0u};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuPipeline pipe = {0u};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0u};
    typedef struct G3TVtx_ { float x, y, u, v; } G3TVtx_;
    static const G3TVtx_ k_right[6] = {
        {0.0f,  1.0f, 0, 0}, {1.0f,  1.0f, 1, 0}, {1.0f, -1.0f, 1, 1},
        {0.0f,  1.0f, 0, 0}, {1.0f, -1.0f, 1, 1}, {0.0f, -1.0f, 0, 1},
    };
    static const LnvGpuVertexBufferLayout k_vbl[1] = {{sizeof(G3TVtx_), LNV_GPU_STEP_VERTEX}};
    static const LnvGpuVertexAttribute k_va[2] = {
        {0u, LNV_GPU_VERTEX_FLOAT2, 0u, 0u},
        {1u, LNV_GPU_VERTEX_FLOAT2, 8u, 0u},
    };
    static const float k_half[8] = {0.0f, 0.25f, 0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f};
    LnvGpuTexture back = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    G3XImage_ *img = NULL;

    if (getenv("DISPLAY") == NULL || getenv("DISPLAY")[0] == '\0') {
        printf("  SKIP gpu.gles3.transparent_swapchain_linux: DISPLAY not set\n");
        return;
    }
    if (!gles3_open_device_(&ctx, &dev)) return;
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    LNV_CHECK((caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u);

    /* 1. Opaque 24-bit X11 window MUST reject LNV_GPU_ALPHA_PREMULTIPLIED with LNV_ERR_UNSUPPORTED. */
    memset(&opaque_win, 0, sizeof(opaque_win));
    LNV_REQUIRE(g3tw_create_(&opaque_win, 128u, 64u));
    scd = lnv_gpu_swapchain_desc_default();
    scd.surface = g3tw_surface_(&opaque_win);
    scd.width = 128u;
    scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(dev, &scd, &sc), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(sc == NULL);
    g3tw_destroy_(&opaque_win);

    /* 2. 32-bit ARGB TrueColor X11 window MUST succeed and preserve ARGB alpha through present. */
    lx = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    LNV_REQUIRE(lx != NULL);
    {
        void *s;
        s = dlsym(lx, "XOpenDisplay"); memcpy(&p_open, &s, sizeof(s));
        s = dlsym(lx, "XCloseDisplay"); memcpy(&p_close, &s, sizeof(s));
        s = dlsym(lx, "XDefaultScreen"); memcpy(&p_scr, &s, sizeof(s));
        s = dlsym(lx, "XRootWindow"); memcpy(&p_root, &s, sizeof(s));
        s = dlsym(lx, "XGetVisualInfo"); memcpy(&p_get_vis, &s, sizeof(s));
        s = dlsym(lx, "XCreateColormap"); memcpy(&p_create_cmap, &s, sizeof(s));
        s = dlsym(lx, "XFreeColormap"); memcpy(&p_free_cmap, &s, sizeof(s));
        s = dlsym(lx, "XCreateWindow"); memcpy(&p_create_win, &s, sizeof(s));
        s = dlsym(lx, "XDestroyWindow"); memcpy(&p_destroy_win, &s, sizeof(s));
        s = dlsym(lx, "XMapWindow"); memcpy(&p_map, &s, sizeof(s));
        s = dlsym(lx, "XSync"); memcpy(&p_sync, &s, sizeof(s));
        s = dlsym(lx, "XFree"); memcpy(&p_free, &s, sizeof(s));
        s = dlsym(lx, "XGetImage"); memcpy(&p_get_img, &s, sizeof(s));
    }
    LNV_REQUIRE(p_open && p_close && p_scr && p_root && p_get_vis && p_create_cmap &&
                p_free_cmap && p_create_win && p_destroy_win && p_map && p_sync && p_free && p_get_img);
    dpy = p_open(NULL);
    LNV_REQUIRE(dpy != NULL);
    screen = p_scr(dpy);
    root = p_root(dpy, screen);

    /* 1b. Already-destroyed X11 Window ID MUST return an error cleanly (never trigger Xlib exit()). */
    {
        typedef unsigned long (*PfnSimple)(void *, unsigned long, int, int, unsigned int, unsigned int,
                                           unsigned int, unsigned long, unsigned long);
        PfnSimple p_simple = NULL;
        void *s = dlsym(lx, "XCreateSimpleWindow");
        memcpy(&p_simple, &s, sizeof(s));
        LNV_REQUIRE(p_simple != NULL);
        {
            unsigned long dead_win = p_simple(dpy, root, 0, 0, 64u, 64u, 0u, 0ul, 0ul);
            LNV_REQUIRE(dead_win != 0ul);
            (void)p_destroy_win(dpy, dead_win);
            (void)p_sync(dpy, 0);
            scd = lnv_gpu_swapchain_desc_default();
            scd.surface.kind = LNV_NATIVE_SURFACE_XLIB;
            scd.surface.display = dpy;
            scd.surface.window_id = (uint64_t)dead_win;
            scd.width = 64u;
            scd.height = 64u;
            scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
            scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
            LNV_CHECK(lnv_gpu_swapchain_create(dev, &scd, &sc) != LNV_OK);
            LNV_CHECK(sc == NULL);
        }
    }

    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.screen = screen;
    tmpl.depth = 32;
    tmpl.cls = 4;
    vlist = p_get_vis(dpy, 0x2L | 0x4L | 0x8L, &tmpl, &nvis);
    LNV_REQUIRE(vlist != NULL && nvis > 0);
    chosen = vlist[0];
    for (i = 0; i < nvis; ++i) {
        if (vlist[i].red_mask == 0xFF0000ul && vlist[i].green_mask == 0xFF00ul && vlist[i].blue_mask == 0xFFul) {
            chosen = vlist[i];
            break;
        }
    }
    (void)p_free(vlist);
    cmap = p_create_cmap(dpy, root, chosen.visual, 0);
    LNV_REQUIRE(cmap != 0ul);
    memset(&sattr, 0, sizeof(sattr));
    sattr.background_pixel = 0ul;
    sattr.border_pixel = 0ul;
    sattr.colormap = cmap;
    argb_win = p_create_win(dpy, root, 0, 0, 128u, 64u, 0u, 32, 1u, chosen.visual,
                            (1UL << 1) | (1UL << 3) | (1UL << 13), &sattr);
    LNV_REQUIRE(argb_win != 0ul);
    (void)p_map(dpy, argb_win);
    (void)p_sync(dpy, 0);

    scd = lnv_gpu_swapchain_desc_default();
    scd.surface.kind = LNV_NATIVE_SURFACE_XLIB;
    scd.surface.display = dpy;
    scd.surface.window_id = (uint64_t)argb_win;
    scd.width = 128u;
    scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc) == LNV_OK);

    LNV_REQUIRE(lnv_shader_basic_vs_main(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    LNV_REQUIRE(lnv_shader_basic_ps_color(caps.shader_format, &sd));
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.vertex_buffers = k_vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = k_va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(k_right);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, k_right, &vb) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = back;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.store = LNV_GPU_STORE_STORE;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, k_half, sizeof(k_half));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
    (void)p_sync(dpy, 0);

    img = p_get_img(dpy, argb_win, 0, 0, 128u, 64u, ~0UL, 2 /* ZPixmap */);
    LNV_REQUIRE(img != NULL && img->f.get_pixel != NULL);
    {
        unsigned long amask = ~(img->red_mask | img->green_mask | img->blue_mask) & 0xFFFFFFFFul;
        unsigned long p_left = img->f.get_pixel(img, 32, 32) & 0xFFFFFFFFul;
        unsigned long p_right = img->f.get_pixel(img, 96, 32) & 0xFFFFFFFFul;
        unsigned char lr = g3x_extract_chan_(p_left, img->red_mask);
        unsigned char lg = g3x_extract_chan_(p_left, img->green_mask);
        unsigned char lb = g3x_extract_chan_(p_left, img->blue_mask);
        unsigned char la = g3x_extract_chan_(p_left, amask);
        unsigned char rr = g3x_extract_chan_(p_right, img->red_mask);
        unsigned char rg = g3x_extract_chan_(p_right, img->green_mask);
        unsigned char rb = g3x_extract_chan_(p_right, img->blue_mask);
        unsigned char ra = g3x_extract_chan_(p_right, amask);
        LNV_CHECK_EQ_U64(lr, 0u);
        LNV_CHECK_EQ_U64(lg, 0u);
        LNV_CHECK_EQ_U64(lb, 0u);
        LNV_CHECK_EQ_U64(la, 0u);
        LNV_CHECK(rr <= 3u);
        LNV_CHECK(rg >= 60u && rg <= 68u);
        LNV_CHECK(rb >= 124u && rb <= 132u);
        LNV_CHECK(ra >= 124u && ra <= 132u);
    }
    (void)img->f.destroy_image(img);

    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_swapchain_destroy(sc);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    (void)p_destroy_win(dpy, argb_win);
    (void)p_free_cmap(dpy, cmap);
    (void)p_sync(dpy, 0);
    (void)p_close(dpy);
    dlclose(lx);
}

/* RFC-0055 §10: Linux GLES3/GLX reports SRGB only and rejects Display P3 / scRGB linear. */
static void test_gles3_color_spaces_linux(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    G3TestWin_ win;
    LnvGpuSwapchainDesc scd;
    LnvGpuSwapchain *sc = NULL;
    const uint32_t srgb_only = 1u << LNV_GPU_COLOR_SPACE_SRGB;

    if (getenv("DISPLAY") == NULL || getenv("DISPLAY")[0] == '\0') {
        printf("  SKIP gpu.gles3.color_spaces_linux: DISPLAY not set\n");
        return;
    }
    if (!gles3_open_device_(&ctx, &dev)) return;
    memset(&win, 0, sizeof(win));
    LNV_REQUIRE(g3tw_create_(&win, 128u, 64u));
    scd = lnv_gpu_swapchain_desc_default();
    scd.surface = g3tw_surface_(&win);
    scd.width = 128u;
    scd.height = 64u;
    scd.format = LNV_GPU_FORMAT_RGBA8_UNORM;

    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(dev, &scd.surface), srgb_only);
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &scd, &sc) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(dev, &scd.surface), srgb_only);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_DISPLAY_P3),
                     LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR),
                     LNV_ERR_UNSUPPORTED);

    lnv_gpu_swapchain_destroy(sc);
    g3tw_destroy_(&win);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
}
#endif

/* KI-296: steady-state GLES3 frames make zero Lunivect allocator allocations once upload slots settle.
 * Simulates bench-render2d's frame-0 texture upload (<1 MiB) + >1 MiB transient upload (which splits
 * slot 1 on frame 0 and coalesces it on frame 2), warms up 4 frames, then checks 30 steady frames. */
static void test_gles3_steady_frame_zero_allocs(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuTextureDesc td;
    LnvGpuTexture rt, tex;
    LnvAllocStats before, after;
    unsigned char pixels[64u * 64u * 4u];
    uint32_t f;
    LnvResult r;

    memset(&rt, 0, sizeof(rt));
    memset(&tex, 0, sizeof(tex));
    memset(&before, 0, sizeof(before));
    memset(&after, 0, sizeof(after));

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_GLES3;
#if defined(LNV_PLATFORM_LINUX)
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    r = lnv_gpu_device_create(ctx, &dd, &dev);
#if defined(_WIN32)
    if (r == LNV_ERR_UNSUPPORTED) {
        printf("  gles3 (win32): skipped steady_frame_zero_allocs (%s)\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
#endif
    LNV_REQUIRE(r == LNV_OK);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 64u;
    td.height = 64u;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &tex) == LNV_OK);
    memset(pixels, 0x7F, sizeof(pixels));

    for (f = 0u; f < 34u; ++f) {
        LnvGpuFrameInfo fi;
        LnvGpuTransient tr_big, tr_uni;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuRenderPassDesc rp;
        LnvGpuColorAttachment ca;

        if (f == 4u) lnv_tracking_allocator_stats(&tr, &before);
        memset(&fi, 0, sizeof(fi));
        memset(&tr_big, 0, sizeof(tr_big));
        memset(&tr_uni, 0, sizeof(tr_uni));
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, &fi) == LNV_OK);
        if (f == 0u) {
            LNV_REQUIRE(lnv_gpu_texture_update(dev, tex, NULL, pixels, 64u * 4u) == LNV_OK);
        }
        /* > 1 MiB transient upload (matching bench-render2d's >2 MiB instance upload). */
        LNV_REQUIRE(lnv_gpu_frame_alloc(dev, 1500u * 1024u, 16u, &tr_big) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_frame_alloc(dev, 64u, 16u, &tr_uni) == LNV_OK);
        memset(tr_uni.data, 0, 64u);

        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        memset(&ca, 0, sizeof(ca));
        ca.texture = rt;
        ca.load = LNV_GPU_LOAD_CLEAR;
        ca.store = LNV_GPU_STORE_STORE;
        ca.clear[0] = 0.1f;
        ca.clear[1] = 0.2f;
        ca.clear[2] = 0.3f;
        ca.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &ca;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    }

    lnv_tracking_allocator_stats(&tr, &after);
    LNV_CHECK_EQ_U64(after.total_count - before.total_count, 0u);

    lnv_gpu_wait_idle(dev);
    lnv_gpu_texture_destroy(dev, tex);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_device_destroy(dev);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0u);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_destroy(&tr);
}

LNV_TEST_SUITE(gpu_gles3) = {
    {"gpu.gles3.loader_version_and_limit_rejection", test_gles3_loader_rejection},
    {"gpu.gles3.device_and_caps", test_gles3_device_and_caps},
    {"gpu.gles3.buffer_upload_copy_readback", test_gles3_buffer_upload_copy_readback},
    {"gpu.gles3.texture_clear_upload_readback", test_gles3_texture_clear_upload_readback},
    {"gpu.gles3.array_cube_copy_and_sampler", test_gles3_array_cube_copy_and_sampler},
    {"gpu.gles3.multi_device_and_context_switch", test_gles3_multi_device_and_context_switch},
    {"gpu.gles3.software_flag_and_min_readback_bounds", test_gles3_software_flag_and_min_readback_bounds},
    {"gpu.gles3.first_instance_base_vertex_and_recovery", test_gles3_first_instance_base_vertex_and_recovery},
    {"gpu.gles3.lost_context_zero_handles_and_recover", test_gles3_lost_context_zero_handles_and_recover},
    {"gpu.gles3.base_vertex_fallback_emulation", test_gles3_base_vertex_fallback_emulation},
    {"gpu.gles3.state_cache_and_invalidate_fb", test_gles3_state_cache_and_invalidate_fb},
    {"gpu.gles3.state_cache_active_texture_on_hit", test_gles3_state_cache_active_texture_on_hit},
    {"gpu.gles3.embedded_cache_invalidation_and_disable_switch", test_gles3_embedded_cache_invalidation_and_disable_switch},
    {"gpu.gles3.embed_validation_and_lost_zero_gl", test_gles3_embed_validation_and_lost_zero_gl},
    {"gpu.gles3.embed_host_state_and_fbo_render", test_gles3_embed_host_state_and_fbo_render},
    {"gpu.gles3.b4_pitch_depth_srgb_pixel_store_and_lost_log", test_gles3_b4_pitch_depth_srgb_pixel_store_and_lost_log},
    {"gpu.gles3.android_auto_policy", test_gles3_android_auto_policy},
    {"gpu.gles3.desktop_auto_fallback_order", test_gles3_desktop_auto_fallback_order},
    {"gpu.gles3.auto_probe_quiet_vs_error", test_gpu_auto_probe_quiet_vs_error},
    {"gpu.gles3.steady_frame_zero_allocs", test_gles3_steady_frame_zero_allocs},
#if defined(LNV_PLATFORM_WINDOWS) || defined(LNV_PLATFORM_ANDROID) || defined(LNV_PLATFORM_LINUX)
    {"gpu.gles3.swapchain_render_and_depth_msaa", test_gles3_swapchain_render_and_depth_msaa},
    {"gpu.gles3.swapchain_surface_loss_busy", test_gles3_swapchain_surface_loss_busy},
    {"gpu.gles3.swapchain_srgb", test_gles3_swapchain_srgb},
#endif
#if defined(LNV_PLATFORM_LINUX)
    {"gpu.gles3.glx_context_under_x11", test_gles3_glx_context_under_x11},
    {"gpu.gles3.glx_xerr_forwarding", test_gles3_glx_xerr_forwarding},
    {"gpu.gles3.swapchain_wayland_mismatch", test_gles3_swapchain_wayland_mismatch},
    {"gpu.gles3.swapchain_wayland_compatible_surface", test_gles3_swapchain_wayland_compatible_surface},
    {"gpu.gles3.swapchain_x11_software_with_wayland_env", test_gles3_swapchain_x11_software_with_wayland_env},
    {"gpu.gles3.transparent_swapchain_linux", test_gles3_transparent_swapchain_linux},
    {"gpu.gles3.color_spaces_linux", test_gles3_color_spaces_linux},
#endif
};
LNV_TEST_SUITE_COUNT(gpu_gles3);
