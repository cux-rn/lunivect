/*
 * Tests: GPU common layer (T1-GPU-01) on the CPU test backend.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "test_backend.h"

#include <stdio.h>
#include <string.h>

/* ---- fixture ---------------------------------------------------------------------------------- */

typedef struct LogCapture {
    int errors;
    char last[512];
    char all[4096];
} LogCapture;

static void capture_log(void *user, const LnvLogRecord *rec)
{
    LogCapture *c = (LogCapture *)user;
    size_t used = strlen(c->all);
    if (rec->level >= LNV_LOG_ERROR) c->errors++;
    (void)snprintf(c->last, sizeof(c->last), "%s", rec->message);
    if (used + rec->message_len + 2u < sizeof(c->all)) {
        memcpy(c->all + used, rec->message, rec->message_len);
        c->all[used + rec->message_len] = '\n';
        c->all[used + rec->message_len + 1u] = '\0';
    }
}

typedef struct Fx {
    LnvContext *ctx;
    LnvLogSink sink;
    LogCapture log;
    TestBackend tb;
    LnvGpuDevice *dev;
} Fx;

static bool fx_init_ex(Fx *f, uint32_t frames, bool host_completion, uint32_t ring, const LnvAllocator *allocator)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    memset(f, 0, sizeof(*f));
    f->sink.write = capture_log;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    cd.allocator = allocator;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    tb_init(&f->tb, host_completion);
    dd.frames_in_flight = frames;
    dd.upload_ring_size = ring;
    return lnv_gpu_device_create_custom(f->ctx, &dd, &f->tb.iface, &f->tb, &f->dev) == LNV_OK;
}

static bool fx_init(Fx *f) { return fx_init_ex(f, 2, false, 0, NULL); }

static void fx_destroy(Fx *f)
{
    lnv_gpu_device_destroy(f->dev);
    tb_free(&f->tb);
    lnv_context_destroy(f->ctx);
}

static const char *fx_err(const Fx *f) { return lnv_context_last_error(f->ctx); }

/* Result must be `code` and the context's error message must contain `fragment`. */
#define EXPECT_FAIL(f, expr, code, fragment)                                                             \
    do {                                                                                                 \
        LnvResult r_ = (expr);                                                                           \
        LNV_CHECK_EQ_INT(r_, (code));                                                                    \
        if (strstr(fx_err(f), (fragment)) == NULL)                                                       \
            lnv_test_failf(__FILE__, __LINE__, "message '%s' lacks '%s'", fx_err(f), (fragment));        \
    } while (0)

static LnvGpuTexture mk_texture(Fx *f, uint32_t w, uint32_t h, LnvGpuFormat fmt, LnvGpuTextureUsage usage)
{
    LnvGpuTextureDesc d;
    LnvGpuTexture t = {0};
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.format = fmt;
    d.width = w;
    d.height = h;
    d.usage = usage;
    d.debug_name = "tex";
    (void)lnv_gpu_texture_create(f->dev, &d, NULL, &t);
    return t;
}

static LnvGpuBuffer mk_buffer(Fx *f, uint64_t size, LnvGpuBufferUsage usage, LnvGpuMemory memory, const char *name)
{
    LnvGpuBufferDesc d;
    LnvGpuBuffer b = {0};
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.byte_size = size;
    d.usage = usage;
    d.memory = memory;
    d.debug_name = name;
    (void)lnv_gpu_buffer_create(f->dev, &d, NULL, &b);
    return b;
}

static LnvGpuShaderDesc shader_desc(LnvGpuShaderStage stage, const LnvGpuBindingDecl *b, uint32_t n)
{
    LnvGpuShaderDesc d;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.stage = stage;
    d.format = LNV_GPU_SHADER_SPIRV;
    d.code = tb_spirv_stub;
    d.code_size = sizeof(tb_spirv_stub);
    d.bindings = b;
    d.binding_count = n;
    return d;
}

static LnvGpuShader mk_shader(Fx *f, LnvGpuShaderStage stage, const LnvGpuBindingDecl *b, uint32_t n)
{
    LnvGpuShaderDesc d = shader_desc(stage, b, n);
    LnvGpuShader s = {0};
    (void)lnv_gpu_shader_create(f->dev, &d, &s);
    return s;
}

/* Standard test pipeline: one vertex buffer (float2 pos, float2 uv), RGBA8 target with alpha blending,
 * uniform buffer at (0,0) in the vertex shader, texture (1,0) and sampler (1,1) in the fragment shader. */
static const LnvGpuBindingDecl k_vs_bindings[] = {{0, 0, LNV_GPU_BINDING_UNIFORM_BUFFER, 64, 0}};
static const LnvGpuBindingDecl k_fs_bindings[] = {{1, 0, LNV_GPU_BINDING_TEXTURE, 0, 0}, {1, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}};
static const LnvGpuVertexBufferLayout k_vb = {16, LNV_GPU_STEP_VERTEX};
static const LnvGpuVertexAttribute k_attrs[] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};

static LnvGpuPipelineDesc pipeline_desc(LnvGpuShader vs, LnvGpuShader fs, LnvGpuColorTarget *target)
{
    LnvGpuPipelineDesc d;
    memset(&d, 0, sizeof(d));
    memset(target, 0, sizeof(*target));
    target->format = LNV_GPU_FORMAT_RGBA8_UNORM;
    target->blend.enabled = true;
    target->blend.src_color = LNV_GPU_BLEND_ONE;
    target->blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    target->blend.src_alpha = LNV_GPU_BLEND_ONE;
    target->blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    d.size = (uint32_t)sizeof(d);
    d.vertex_shader = vs;
    d.fragment_shader = fs;
    d.vertex_buffers = &k_vb;
    d.vertex_buffer_count = 1;
    d.attributes = k_attrs;
    d.attribute_count = 2;
    d.color_targets = target;
    d.color_target_count = 1;
    d.debug_name = "pipe";
    return d;
}

typedef struct Scene {
    LnvGpuShader vs, fs;
    LnvGpuPipeline pipe;
    LnvGpuTexture rt, tex;
    LnvGpuSampler sampler;
    LnvGpuBuffer vbuf, ibuf, ubuf;
} Scene;

static bool scene_init(Fx *f, Scene *s)
{
    LnvGpuColorTarget target;
    LnvGpuPipelineDesc pd;
    LnvGpuSamplerDesc sd;
    memset(s, 0, sizeof(*s));
    s->vs = mk_shader(f, LNV_GPU_STAGE_VERTEX, k_vs_bindings, 1);
    s->fs = mk_shader(f, LNV_GPU_STAGE_FRAGMENT, k_fs_bindings, 2);
    pd = pipeline_desc(s->vs, s->fs, &target);
    if (lnv_gpu_pipeline_create(f->dev, &pd, &s->pipe) != LNV_OK) return false;
    s->rt = mk_texture(f, 64, 32, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC);
    s->tex = mk_texture(f, 8, 8, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    if (lnv_gpu_sampler_create(f->dev, &sd, &s->sampler) != LNV_OK) return false;
    s->vbuf = mk_buffer(f, 16 * 6, LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_GPU, "vertices");
    s->ibuf = mk_buffer(f, 12, LNV_GPU_BUFFER_INDEX, LNV_GPU_MEMORY_GPU, "indices");
    s->ubuf = mk_buffer(f, 512, LNV_GPU_BUFFER_UNIFORM, LNV_GPU_MEMORY_GPU, "uniforms");
    return s->rt.id && s->tex.id && s->vbuf.id && s->ibuf.id && s->ubuf.id && s->vs.id && s->fs.id;
}

static void scene_destroy(Fx *f, Scene *s)
{
    lnv_gpu_pipeline_destroy(f->dev, s->pipe);
    lnv_gpu_shader_destroy(f->dev, s->vs);
    lnv_gpu_shader_destroy(f->dev, s->fs);
    lnv_gpu_texture_destroy(f->dev, s->rt);
    lnv_gpu_texture_destroy(f->dev, s->tex);
    lnv_gpu_sampler_destroy(f->dev, s->sampler);
    lnv_gpu_buffer_destroy(f->dev, s->vbuf);
    lnv_gpu_buffer_destroy(f->dev, s->ibuf);
    lnv_gpu_buffer_destroy(f->dev, s->ubuf);
}

static LnvGpuColorAttachment attachment(LnvGpuTexture t, float r, float g, float b, float a)
{
    LnvGpuColorAttachment c;
    memset(&c, 0, sizeof(c));
    c.texture = t;
    c.load = LNV_GPU_LOAD_CLEAR;
    c.clear[0] = r;
    c.clear[1] = g;
    c.clear[2] = b;
    c.clear[3] = a;
    return c;
}

static void begin_pass(LnvGpuCommandBuffer *cmd, const LnvGpuColorAttachment *att)
{
    LnvGpuRenderPassDesc rp;
    rp.color = att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
}

/* A complete valid draw with every binding of the standard pipeline set. */
static void record_draw(Fx *f, Scene *s, LnvGpuCommandBuffer *cmd)
{
    LnvGpuColorAttachment att = attachment(s->rt, 0, 0, 0, 1);
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc g;
    float uniforms[16] = {1.0f};
    (void)f;
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s->pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, s->vbuf, 0);
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, uniforms, sizeof(uniforms));
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].texture = s->tex;
    e[1].binding = 1;
    e[1].sampler = s->sampler;
    g.entries = e;
    g.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
}

/* ---- validation: device and resources --------------------------------------------------------- */

static void test_device_create(void)
{
    Fx f;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = (LnvGpuDevice *)(uintptr_t)1;
    LnvGpuCaps caps;
    TestBackend tb2;
    LNV_REQUIRE(fx_init(&f));
    lnv_gpu_device_caps(f.dev, &caps);
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_CUSTOM && caps.shader_format == LNV_GPU_SHADER_SPIRV);
    LNV_CHECK(lnv_gpu_device_backend(f.dev) == LNV_GPU_BACKEND_CUSTOM && lnv_gpu_device_context(f.dev) == f.ctx);
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev));

    /* built-in backends not compiled into this build: explicit NOT_IMPLEMENTED, never a fake device
     * (the compiled ones are covered by tests/gpu/test_d3d11.c, test_vulkan.c, and test_render.c) */
#if !defined(LNV_TEST_D3D11) && !defined(LNV_TEST_VULKAN) && !defined(LNV_TEST_METAL)
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, NULL, &dev), LNV_ERR_NOT_IMPLEMENTED, "no GPU backend");
    LNV_CHECK(dev == NULL);
#endif
#if !defined(LNV_TEST_VULKAN)
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_NOT_IMPLEMENTED, "vulkan backend is not implemented");
#endif
    dd.backend = LNV_GPU_BACKEND_D3D11;
#if defined(LNV_TEST_D3D11)
    /* covered by tests/gpu/test_d3d11.c */
#elif defined(LNV_PLATFORM_WINDOWS)
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_NOT_IMPLEMENTED, "d3d11");
#else
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_UNSUPPORTED, "not available on this platform");
#endif
    dd.backend = LNV_GPU_BACKEND_METAL;
#if defined(LNV_TEST_METAL)
    /* covered by gpu.metal.* in tests/gpu/test_render.c */
#elif defined(LNV_PLATFORM_APPLE)
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_NOT_IMPLEMENTED, "metal");
#else
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_UNSUPPORTED, "not available on this platform");
#endif
    dd.backend = LNV_GPU_BACKEND_AUTO;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE | LNV_GPU_DEVICE_REQUIRE_HARDWARE;
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_INVALID_ARGUMENT, "contradicts");
    dd.flags = 0;
    dd.backend = LNV_GPU_BACKEND_CUSTOM;
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_device_create_custom");
    dd.backend = 77;
    EXPECT_FAIL(&f, lnv_gpu_device_create(f.ctx, &dd, &dev), LNV_ERR_INVALID_ARGUMENT, "unknown backend");

    /* descriptor and backend interface checks */
    tb_init(&tb2, false);
    dd = lnv_gpu_device_desc_default();
    dd.frames_in_flight = 4;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, &dd, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT, "frames_in_flight");
    dd = lnv_gpu_device_desc_default();
    dd.flags = 0x100;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, &dd, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT, "unknown flags");
    tb2.iface.execute = NULL;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, NULL, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT,
                "required member execute");
    tb_init(&tb2, false);
    tb2.iface.wait_frame = NULL;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, NULL, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT,
                "completed_frame and wait_frame");
    tb_init(&tb2, false);
    tb2.iface.swapchain_present = NULL;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, NULL, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT, "all or nothing");
    tb_init(&tb2, false);
    tb2.caps.uniform_offset_alignment = 48;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, NULL, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT,
                "uniform_offset_alignment");
    tb_init(&tb2, false);
    tb2.caps.shader_format = LNV_GPU_SHADER_NONE;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, NULL, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT, "shader_format");
    tb_init(&tb2, false);
    tb2.iface.size = 8;
    EXPECT_FAIL(&f, lnv_gpu_device_create_custom(f.ctx, NULL, &tb2.iface, &tb2, &dev), LNV_ERR_INVALID_ARGUMENT,
                "backend interface size");
    LNV_CHECK(!tb2.destroyed);   /* on failure the caller keeps the backend */
    tb_free(&tb2);
    fx_destroy(&f);
    LNV_CHECK(f.tb.destroyed);
}

static void test_buffer_validation(void)
{
    Fx f;
    LnvGpuBufferDesc d;
    LnvGpuBuffer b = {0};
    char init[16] = {0};
    LNV_REQUIRE(fx_init(&f));
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.byte_size = 64;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "usage is empty");
    d.usage = 0x80;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "unknown usage bits");
    d.usage = LNV_GPU_BUFFER_STORAGE;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_NOT_IMPLEMENTED, "Phase 6");
    d.usage = LNV_GPU_BUFFER_VERTEX;
    d.byte_size = 0;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "non-zero multiple of 4");
    d.byte_size = 6;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "non-zero multiple of 4");
    d.byte_size = (uint64_t)3u << 30;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_LIMIT_EXCEEDED, "2 GiB");
    d.byte_size = 20;
    d.usage = LNV_GPU_BUFFER_UNIFORM;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "multiple of 16");
    d.byte_size = 64;
    d.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_VERTEX;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "UNIFORM cannot be combined");
    d.byte_size = 64;
    d.usage = LNV_GPU_BUFFER_VERTEX;
    d.memory = LNV_GPU_MEMORY_UPLOAD;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "lnv_gpu_frame_alloc");
    d.memory = LNV_GPU_MEMORY_READBACK;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "exactly COPY_DST");
    d.usage = LNV_GPU_BUFFER_COPY_DST;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, init, &b), LNV_ERR_INVALID_ARGUMENT, "no initial data");
    d.memory = 9;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "unknown memory");
    d.memory = LNV_GPU_MEMORY_GPU;
    d.size = 8;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_INVALID_ARGUMENT, "too small");
    LNV_CHECK(b.id == 0);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 0);   /* nothing reached the backend */

    /* backend failure is propagated and leaves no handle */
    d.size = (uint32_t)sizeof(d);
    f.tb.next_create_result = LNV_ERR_OUT_OF_MEMORY;
    EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_OUT_OF_MEMORY, "test backend reported");
    LNV_CHECK(b.id == 0);
    fx_destroy(&f);
}

static void test_texture_validation(void)
{
    Fx f;
    LnvGpuTextureDesc d;
    LnvGpuTexture t = {0};
    LnvGpuTextureData init;
    char pixels[64] = {0};
    LNV_REQUIRE(fx_init(&f));
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.width = 4;
    d.height = 4;
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "unknown format");
    d.format = 99;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "unknown format 99");
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.height = 0;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "zero dimension");
    d.height = 8193;   /* test device limit is 8192 */
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_LIMIT_EXCEEDED, "exceeds the limit 8192");
    d.height = 4;
    d.mip_levels = 4;   /* a 4x4 texture has 3 */
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "mip levels");
    d.mip_levels = 3;
    d.sample_count = 4;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_NOT_IMPLEMENTED, "Phase 2");
    d.sample_count = 0;
    d.usage = 0;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "usage is empty");
    d.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_NOT_IMPLEMENTED, "Phase 6");
    d.usage = 0x40;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "unknown usage");
    d.usage = LNV_GPU_TEXTURE_SAMPLED;
    init.data = pixels;
    init.row_pitch = 15;   /* needs 16 */
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, &init, &t), LNV_ERR_INVALID_ARGUMENT, "row_pitch >= 16");
    init.row_pitch = 16;
    LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &d, &init, &t));
    LNV_CHECK(t.id != 0 && lnv_handle_type_tag(t.id) == LNV_HANDLE_TAG_GPU_TEXTURE);
    {
        LnvGpuTextureDesc got;
        LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, t, &got));
        LNV_CHECK(got.mip_levels == 3 && got.sample_count == 1 && got.dimension == LNV_GPU_TEXTURE_DIMENSION_2D &&
                  got.array_layers == 1 && strcmp(got.debug_name, "") == 0);
    }
    lnv_gpu_texture_destroy(f.dev, t);

    /* RFC-0005: 2D_ARRAY validation, backward-compatible desc->size, region.layer and binding mismatch */
    {
        LnvGpuTextureDesc old_d;
        LnvGpuTexture old_t = {0}, arr = {0}, tex2d = {0}, rt = {0};
        LnvGpuTextureData arr_init[2];
        LnvGpuTextureRegion reg;
        LnvGpuBuffer rb = {0}, vb = {0};
        LnvGpuSampler smp = {0};
        LnvGpuShader vs = {0}, fs_2d = {0}, fs_arr = {0};
        LnvGpuPipeline pipe_2d = {0}, pipe_arr = {0};
        LnvGpuPipelineDesc pd;
        LnvGpuColorTarget ct;
        LnvGpuSamplerDesc smpd;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuBindGroupEntry bge[2];
        LnvGpuBindGroupDesc bgd;
        LnvGpuBindingDecl arr_b[2] = {{1, 0, LNV_GPU_BINDING_TEXTURE_ARRAY, 0, 0}, {1, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}};
        LnvGpuBindingDecl clash_b[2] = {{1, 0, LNV_GPU_BINDING_TEXTURE, 0, 0}, {1, 2, LNV_GPU_BINDING_TEXTURE_ARRAY, 0, 0}};
        LnvGpuShaderDesc shd;
        float uniforms[16] = {1.0f};

        /* Old caller passing desc->size before RFC-0005 fields gets 2D with 1 layer. */
        memset(&old_d, 0, sizeof(old_d));
        old_d.size = (uint32_t)offsetof(LnvGpuTextureDesc, dimension);
        old_d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        old_d.width = 4;
        old_d.height = 4;
        old_d.usage = LNV_GPU_TEXTURE_SAMPLED;
        old_d.dimension = 99u;      /* outside desc->size: must not be read */
        old_d.array_layers = 99u;
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &old_d, NULL, &old_t));
        {
            LnvGpuTextureDesc got;
            LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, old_t, &got));
            LNV_CHECK(got.dimension == LNV_GPU_TEXTURE_DIMENSION_2D && got.array_layers == 1);
        }
        lnv_gpu_texture_destroy(f.dev, old_t);

        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        d.width = 4;
        d.height = 4;
        d.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_COPY_SRC;
        d.dimension = 2u;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "unknown texture dimension");
        d.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        d.array_layers = 2;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "array_layers 0 or 1");
        d.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
        d.array_layers = 257;   /* test device limit is 256 */
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_LIMIT_EXCEEDED, "exceeds the limit 256");
        d.array_layers = 2;
        d.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_NOT_IMPLEMENTED, "2D_ARRAY render targets");
        d.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_COPY_SRC;
        arr_init[0].data = pixels;
        arr_init[0].row_pitch = 16;
        arr_init[1].data = NULL;
        arr_init[1].row_pitch = 16;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, arr_init, &t), LNV_ERR_INVALID_ARGUMENT, "initial[1]");
        arr_init[1].data = pixels;
        arr_init[1].row_pitch = 8;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, arr_init, &t), LNV_ERR_INVALID_ARGUMENT, "initial[1]");
        arr_init[1].row_pitch = 16;
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &d, arr_init, &arr));
        {
            LnvGpuTextureDesc got;
            LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, arr, &got));
            LNV_CHECK(got.dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY && got.array_layers == 2);
        }

        /* 2D_ARRAY with array_layers == 0 normalizes to 1 layer (still a 2D_ARRAY). */
        d.array_layers = 0;
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &d, NULL, &t));
        {
            LnvGpuTextureDesc got;
            LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, t, &got));
            LNV_CHECK(got.dimension == LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY && got.array_layers == 1);
        }
        lnv_gpu_texture_destroy(f.dev, t);

        /* Texture2D and Texture2DArray share texture slots (t#): duplicate slot rejected. */
        memset(&shd, 0, sizeof(shd));
        shd.size = (uint32_t)sizeof(shd);
        shd.stage = LNV_GPU_STAGE_FRAGMENT;
        shd.format = LNV_GPU_SHADER_SPIRV;
        shd.code = tb_spirv_stub;
        shd.code_size = sizeof(tb_spirv_stub);
        shd.bindings = clash_b;
        shd.binding_count = 2;
        EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &shd, &fs_arr), LNV_ERR_INVALID_ARGUMENT, "texture slot 0");

        /* Out-of-bounds region.layer on update and copy_texture_to_buffer + binding kind mismatch. */
        tex2d = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM,
                           LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_COPY_SRC);
        rt = mk_texture(&f, 16, 16, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
        rb = mk_buffer(&f, 256u * 4u, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "rb");
        vb = mk_buffer(&f, 16 * 6, LNV_GPU_BUFFER_VERTEX, LNV_GPU_MEMORY_GPU, "vb");
        memset(&smpd, 0, sizeof(smpd));
        smpd.size = (uint32_t)sizeof(smpd);
        LNV_REQUIRE(lnv_gpu_sampler_create(f.dev, &smpd, &smp) == LNV_OK);
        vs = mk_shader(&f, LNV_GPU_STAGE_VERTEX, k_vs_bindings, 1);
        fs_2d = mk_shader(&f, LNV_GPU_STAGE_FRAGMENT, k_fs_bindings, 2);
        fs_arr = mk_shader(&f, LNV_GPU_STAGE_FRAGMENT, arr_b, 2);
        pd = pipeline_desc(vs, fs_2d, &ct);
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_2d) == LNV_OK);
        pd = pipeline_desc(vs, fs_arr, &ct);
        LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe_arr) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.layer = 1;   /* 2D texture has only layer 0 */
        EXPECT_FAIL(&f, lnv_gpu_texture_update(f.dev, tex2d, &reg, pixels, 16), LNV_ERR_INVALID_ARGUMENT, "outside texture");
        reg.layer = 2;   /* 2-layer array has layers 0..1 */
        EXPECT_FAIL(&f, lnv_gpu_texture_update(f.dev, arr, &reg, pixels, 16), LNV_ERR_INVALID_ARGUMENT, "outside texture");
        reg.layer = 1;
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, arr, &reg, pixels, 16));

        /* copy_texture_to_buffer with out-of-bounds layer -> recording error */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        reg.layer = 2;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, arr, &reg, rb, 0, 256);
        LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_INVALID_ARGUMENT);
        EXPECT_FAIL(&f, lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT, "outside texture");

        /* Binding a 2D texture where the pipeline expects TEXTURE_ARRAY -> recording error */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        att = attachment(rt, 0, 0, 0, 1);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_arr);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vb, 0);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, uniforms, sizeof(uniforms));
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0;
        bge[0].texture = tex2d;
        bge[1].binding = 1;
        bge[1].sampler = smp;
        bgd.entries = bge;
        bgd.entry_count = 2;
        lnv_gpu_cmd_set_bind_group(cmd, 1, &bgd);
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_INVALID_ARGUMENT);
        EXPECT_FAIL(&f, lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT, "expects a texture array but a texture is bound");

        /* Binding a 2D_ARRAY texture where the pipeline expects TEXTURE -> recording error */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_2d);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vb, 0);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, uniforms, sizeof(uniforms));
        bge[0].texture = arr;
        lnv_gpu_cmd_set_bind_group(cmd, 1, &bgd);
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_INVALID_ARGUMENT);
        EXPECT_FAIL(&f, lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT, "expects a texture but a texture array is bound");

        /* Matching 2D_ARRAY binding succeeds */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_set_pipeline(cmd, pipe_arr);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vb, 0);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, uniforms, sizeof(uniforms));
        bge[0].texture = arr;
        lnv_gpu_cmd_set_bind_group(cmd, 1, &bgd);
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        lnv_gpu_pipeline_destroy(f.dev, pipe_arr);
        lnv_gpu_pipeline_destroy(f.dev, pipe_2d);
        lnv_gpu_shader_destroy(f.dev, fs_arr);
        lnv_gpu_shader_destroy(f.dev, fs_2d);
        lnv_gpu_shader_destroy(f.dev, vs);
        lnv_gpu_sampler_destroy(f.dev, smp);
        lnv_gpu_buffer_destroy(f.dev, vb);
        lnv_gpu_buffer_destroy(f.dev, rb);
        lnv_gpu_texture_destroy(f.dev, rt);
        lnv_gpu_texture_destroy(f.dev, tex2d);
        lnv_gpu_texture_destroy(f.dev, arr);
    }
    fx_destroy(&f);
}

static void test_sampler_shader_validation(void)
{
    Fx f;
    LnvGpuSamplerDesc sd;
    LnvGpuSampler s = {0};
    LnvGpuShaderDesc d;
    LnvGpuShader sh = {0};
    LnvGpuBindingDecl dup[2] = {{0, 1, LNV_GPU_BINDING_TEXTURE, 0, 0}, {0, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}};
    LnvGpuBindingDecl bad_group = {4, 0, LNV_GPU_BINDING_TEXTURE, 0, 0};
    LnvGpuBindingDecl bad_kind = {0, 0, 9, 0, 0};
    static const unsigned char dxbc[32] = {'D', 'X', 'B', 'C'};
    uint32_t not_spirv[5] = {1, 2, 3, 4, 5};
    LNV_REQUIRE(fx_init(&f));
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.max_anisotropy = 8;
    EXPECT_FAIL(&f, lnv_gpu_sampler_create(f.dev, &sd, &s), LNV_ERR_INVALID_ARGUMENT, "needs LINEAR");
    sd.min_filter = sd.mag_filter = sd.mip_filter = LNV_GPU_FILTER_LINEAR;
    sd.max_anisotropy = 17;
    EXPECT_FAIL(&f, lnv_gpu_sampler_create(f.dev, &sd, &s), LNV_ERR_INVALID_ARGUMENT, "exceeds 16");
    sd.max_anisotropy = 16;
    sd.min_lod = 2.0f;
    sd.max_lod = 1.0f;
    EXPECT_FAIL(&f, lnv_gpu_sampler_create(f.dev, &sd, &s), LNV_ERR_INVALID_ARGUMENT, "min_lod <= max_lod");
    sd.min_lod = 0.0f;
    sd.address_u = 3;
    EXPECT_FAIL(&f, lnv_gpu_sampler_create(f.dev, &sd, &s), LNV_ERR_INVALID_ARGUMENT, "address mode");
    sd.address_u = LNV_GPU_ADDRESS_REPEAT;
    sd.mag_filter = 2;
    EXPECT_FAIL(&f, lnv_gpu_sampler_create(f.dev, &sd, &s), LNV_ERR_INVALID_ARGUMENT, "unknown filter");
    sd.mag_filter = LNV_GPU_FILTER_LINEAR;
    LNV_CHECK_OK(lnv_gpu_sampler_create(f.dev, &sd, &s));
    lnv_gpu_sampler_destroy(f.dev, s);

    d = shader_desc(LNV_GPU_STAGE_VERTEX, NULL, 0);
    d.stage = LNV_GPU_STAGE_VERTEX | LNV_GPU_STAGE_FRAGMENT;
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "exactly VERTEX or FRAGMENT");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, NULL, 0);
    d.format = LNV_GPU_SHADER_DXBC;
    d.code = dxbc;
    d.code_size = sizeof(dxbc);
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "takes SPIR-V bytecode, not DXBC");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, NULL, 0);
    d.code = not_spirv;
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_DATA, "bad header");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, NULL, 0);
    d.code_size = 18;
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_DATA, "bad header");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, NULL, 0);
    d.entry_point = "";
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "entry_point");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, dup, 2);
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "declared twice");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, &bad_group, 1);
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "is outside 4 groups");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, &bad_kind, 1);
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "unknown kind");
    d = shader_desc(LNV_GPU_STAGE_VERTEX, NULL, 3);
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "without bindings array");
    {
        LnvGpuBindingDecl slots[2] = {{0, 0, LNV_GPU_BINDING_UNIFORM_BUFFER, 0, 14}, {0, 1, LNV_GPU_BINDING_SAMPLER, 0, 3}};
        d = shader_desc(LNV_GPU_STAGE_VERTEX, slots, 1);   /* b14 does not exist on D3D11 */
        EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "uses slot 14; uniform buffers have 14 slots");
        slots[0].slot = 3;   /* same number, different kind: fine */
        d = shader_desc(LNV_GPU_STAGE_VERTEX, slots, 2);
        LNV_CHECK_OK(lnv_gpu_shader_create(f.dev, &d, &sh));
        lnv_gpu_shader_destroy(f.dev, sh);
        sh.id = 0;
        slots[1].kind = LNV_GPU_BINDING_UNIFORM_BUFFER;   /* two uniform buffers on b3 */
        d = shader_desc(LNV_GPU_STAGE_VERTEX, slots, 2);
        EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "both use uniform buffer slot 3");
    }
    LNV_CHECK(sh.id == 0);
    fx_destroy(&f);
}

static void test_pipeline_validation(void)
{
    Fx f;
    LnvGpuShader vs, fs, fs_conflict;
    LnvGpuColorTarget target;
    LnvGpuPipelineDesc d;
    LnvGpuPipeline p = {0};
    LnvGpuVertexAttribute attrs[2];
    LnvGpuVertexBufferLayout vb;
    LnvGpuBindingDecl conflict = {0, 0, LNV_GPU_BINDING_TEXTURE, 0, 0};
    LNV_REQUIRE(fx_init(&f));
    vs = mk_shader(&f, LNV_GPU_STAGE_VERTEX, k_vs_bindings, 1);
    fs = mk_shader(&f, LNV_GPU_STAGE_FRAGMENT, k_fs_bindings, 2);
    fs_conflict = mk_shader(&f, LNV_GPU_STAGE_FRAGMENT, &conflict, 1);
    LNV_REQUIRE(vs.id && fs.id && fs_conflict.id);

    d = pipeline_desc(vs, fs, &target);
    LNV_CHECK_OK(lnv_gpu_pipeline_create(f.dev, &d, &p));
    lnv_gpu_pipeline_destroy(f.dev, p);

    d = pipeline_desc(fs, vs, &target);
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "wrong stage");
    d = pipeline_desc(vs, fs_conflict, &target);
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT,
                "binding (0, 0) is a texture in the fragment shader but a uniform buffer in the other");
    d = pipeline_desc(vs, fs, &target);
    memcpy(attrs, k_attrs, sizeof(attrs));
    attrs[1].offset = 12;   /* float2 at 12 overruns a 16-byte stride */
    d.attributes = attrs;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "does not fit in the stride 16");
    attrs[1].offset = 8;
    attrs[1].buffer = 1;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "only 1 are declared");
    attrs[1].buffer = 0;
    attrs[1].location = 0;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "used twice");
    attrs[1].location = 1;
    attrs[1].format = 42;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "unknown format");
    d = pipeline_desc(vs, fs, &target);
    vb.stride = 18;
    vb.step = LNV_GPU_STEP_VERTEX;
    d.vertex_buffers = &vb;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "multiple of 4");
    d = pipeline_desc(vs, fs, &target);
    d.color_target_count = 0;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "color_target_count");
    d = pipeline_desc(vs, fs, &target);
    target.format = LNV_GPU_FORMAT_RGBA32_FLOAT;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "RGBA32_FLOAT is not blendable");
    target.blend.enabled = false;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(f.dev, &d, &p));   /* fine without blending */
    lnv_gpu_pipeline_destroy(f.dev, p);
    d = pipeline_desc(vs, fs, &target);
    target.write_mask = LNV_GPU_WRITE_NONE | LNV_GPU_WRITE_R;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "write_mask");
    d = pipeline_desc(vs, fs, &target);
    target.blend.dst_color = 10;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "unknown blend factor");
    d = pipeline_desc(vs, fs, &target);
    d.topology = 5;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_INVALID_ARGUMENT, "unknown topology");
    d = pipeline_desc(vs, fs, &target);
    d.sample_count = 4;
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_NOT_IMPLEMENTED, "Phase 2");
    d = pipeline_desc(vs, fs, &target);
    lnv_gpu_shader_destroy(f.dev, fs);
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_STALE_HANDLE, "fragment shader handle is invalid");
    LNV_CHECK(p.id == 0);
    lnv_gpu_shader_destroy(f.dev, vs);
    lnv_gpu_shader_destroy(f.dev, fs_conflict);
    fx_destroy(&f);
}

/* ---- validation: recording ------------------------------------------------------------------------ */

static LnvGpuCommandBuffer *frame_cmd(Fx *f)
{
    LnvGpuCommandBuffer *cmd = NULL;
    (void)lnv_gpu_acquire_command_buffer(f->dev, &cmd);
    return cmd;
}

/* Run `body`-like scenarios: each case gets a fresh command buffer and must fail at submit. */
static void expect_submit_fail(Fx *f, LnvGpuCommandBuffer *cmd, LnvResult code, const char *fragment, int line)
{
    uint32_t executes = f->tb.executes;
    LnvResult r = lnv_gpu_submit(f->dev, cmd);
    if (r != code) lnv_test_failf(__FILE__, line, "submit returned %s, expected %s", lnv_result_name(r), lnv_result_name(code));
    if (strstr(fx_err(f), fragment) == NULL) lnv_test_failf(__FILE__, line, "message '%s' lacks '%s'", fx_err(f), fragment);
    if (f->tb.executes != executes) lnv_test_failf(__FILE__, line, "a failed command buffer reached the backend");
}

static void test_recording_validation(void)
{
    Fx f;
    Scene s;
    LnvGpuCommandBuffer *cmd;
    LnvGpuColorAttachment att, atts[2];
    LnvGpuRenderPassDesc rp;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc g;
    LnvGpuTexture other, sampled_rt;
    LnvGpuBuffer rb;
    float u[16] = {0};
    LNV_REQUIRE(fx_init(&f));
    LNV_REQUIRE(scene_init(&f, &s));
    other = mk_texture(&f, 32, 32, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
    sampled_rt = mk_texture(&f, 64, 32, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED);
    rb = mk_buffer(&f, 65536, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "readback");
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);

    /* the valid reference draw */
    cmd = frame_cmd(&f);
    record_draw(&f, &s, cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_EQ_U64(f.tb.draws, 1);

    cmd = frame_cmd(&f);
    att = attachment(s.tex, 0, 0, 0, 1);   /* SAMPLED only */
    begin_pass(cmd, &att);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "lacks RENDER_TARGET usage", __LINE__);

    cmd = frame_cmd(&f);
    atts[0] = attachment(s.rt, 0, 0, 0, 1);
    atts[1] = attachment(other, 0, 0, 0, 1);
    rp.color = atts;
    rp.color_count = 2;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "is 32x32 but attachment 0 is 64x32", __LINE__);

    cmd = frame_cmd(&f);
    atts[1] = attachment(s.rt, 0, 0, 0, 1);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "attached twice", __LINE__);

    cmd = frame_cmd(&f);
    att = attachment(s.rt, 0, 0, 0, 1);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_draw(cmd, 3, 1, 0, 0);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "no pipeline is set", __LINE__);

    {   /* pipeline format must match the attachment */
        LnvGpuTexture bgra = mk_texture(&f, 16, 16, LNV_GPU_FORMAT_BGRA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
        cmd = frame_cmd(&f);
        att = attachment(bgra, 0, 0, 0, 1);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
        expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "target 0 is RGBA8_UNORM but attachment 0 is BGRA8_UNORM", __LINE__);
        lnv_gpu_texture_destroy(f.dev, bgra);
    }

    att = attachment(s.rt, 0, 0, 0, 1);
    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
    lnv_gpu_cmd_draw(cmd, 3, 1, 0, 0);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "vertex buffer slot 0, which is not set", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, s.vbuf, 0);
    lnv_gpu_cmd_draw(cmd, 7, 1, 0, 0);   /* 7 vertices x 16 bytes > 96 */
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "vertex slot 0 needs 112 bytes", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, s.vbuf, 0);
    lnv_gpu_cmd_draw_indexed(cmd, 3, 1, 0, 0, 0);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "no index buffer", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, s.vbuf, 0);
    lnv_gpu_cmd_set_index_buffer(cmd, s.ibuf, 0, LNV_GPU_INDEX_U16);
    lnv_gpu_cmd_draw_indexed(cmd, 7, 1, 0, 0, 0);   /* 7 x 2 bytes > 12 */
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "indices [0, 7) exceed", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, s.vbuf, 0);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "binding (0, 0), a uniform buffer, which is not set", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, s.vbuf, 0);
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, u, sizeof(u));
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].sampler = s.sampler;   /* the shader wants a texture here */
    e[1].binding = 1;
    e[1].sampler = s.sampler;
    g.entries = e;
    g.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "binding (1, 0) expects a texture but a sampler is bound", __LINE__);

    cmd = frame_cmd(&f);
    att = attachment(sampled_rt, 0, 0, 0, 1);
    begin_pass(cmd, &att);
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].texture = sampled_rt;
    g.entry_count = 1;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "render target of this pass and cannot be sampled", __LINE__);

    cmd = frame_cmd(&f);
    att = attachment(s.rt, 0, 0, 0, 1);
    begin_pass(cmd, &att);
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].buffer = s.ubuf;
    e[0].offset = 128;   /* alignment is 256 */
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "must be a multiple of 256", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    e[0].offset = 0;
    e[0].texture = s.tex;   /* two kinds in one entry */
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "exactly one of buffer, texture, sampler", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_viewport(cmd, 0, 0, 65, 32, 0, 1);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "inside the 64x32 attachment", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_set_scissor(cmd, 60, 0, 8, 8);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "outside the 64x32 attachment", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_copy_buffer(cmd, s.vbuf, 0, rb, 0, 16);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "not allowed inside a render pass", __LINE__);

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, s.rt, NULL, rb, 0, 200);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "row_pitch must be a multiple of 256", __LINE__);

    {   /* texture-to-buffer copies are for readback only (D3D11 cannot copy a texture into a GPU buffer) */
        LnvGpuBuffer gpu = mk_buffer(&f, 65536, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_GPU, "gpu-dst");
        cmd = frame_cmd(&f);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, s.rt, NULL, gpu, 0, 256);
        expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "is not a READBACK buffer", __LINE__);
        lnv_gpu_buffer_destroy(f.dev, gpu);
    }

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, s.rt, NULL, rb, 256, 256);
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "dst_offset a multiple of 512", __LINE__);

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, s.rt, NULL, rb, 512, 256);   /* 512 + 256*31 + 256 > 8192? no: 65536 is enough */
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, s.tex, NULL, rb, 0, 256);    /* tex lacks COPY_SRC */
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "lacks COPY_SRC usage", __LINE__);

    cmd = frame_cmd(&f);
    begin_pass(cmd, &att);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "render pass was not ended", __LINE__);

    /* The first error sticks; later valid calls are ignored and the original error is reported. */
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_PRECONDITION);
    record_draw(&f, &s, cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_PRECONDITION);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "only valid inside a render pass", __LINE__);

    /* destroyed after being bound: rejected at the draw */
    {
        LnvGpuBuffer tmp = mk_buffer(&f, 96, LNV_GPU_BUFFER_VERTEX, LNV_GPU_MEMORY_GPU, "tmp");
        cmd = frame_cmd(&f);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_set_pipeline(cmd, s.pipe);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, tmp, 0);
        lnv_gpu_buffer_destroy(f.dev, tmp);
        lnv_gpu_cmd_draw(cmd, 3, 1, 0, 0);
        expect_submit_fail(&f, cmd, LNV_ERR_STALE_HANDLE, "vertex slot 0 was destroyed", __LINE__);
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(f.tb.draws, 1);   /* only the valid draw ever reached the backend */
    lnv_gpu_texture_destroy(f.dev, other);
    lnv_gpu_texture_destroy(f.dev, sampled_rt);
    lnv_gpu_buffer_destroy(f.dev, rb);
    scene_destroy(&f, &s);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

static void test_frame_state_errors(void)
{
    Fx f;
    LnvGpuCommandBuffer *cmd = NULL, *cmds[LNV_GPU_MAX_COMMAND_BUFFERS];
    LnvGpuTransient tr;
    LnvGpuBuffer b;
    uint32_t data = 7, i;
    LNV_REQUIRE(fx_init(&f));
    b = mk_buffer(&f, 64, LNV_GPU_BUFFER_VERTEX | LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_GPU, "b");
    EXPECT_FAIL(&f, lnv_gpu_end_frame(f.dev), LNV_ERR_PRECONDITION, "no open frame");
    EXPECT_FAIL(&f, lnv_gpu_acquire_command_buffer(f.dev, &cmd), LNV_ERR_PRECONDITION, "no open frame");
    EXPECT_FAIL(&f, lnv_gpu_buffer_update(f.dev, b, 0, &data, 4), LNV_ERR_PRECONDITION, "no open frame");
    EXPECT_FAIL(&f, lnv_gpu_frame_alloc(f.dev, 16, 0, &tr), LNV_ERR_PRECONDITION, "no open frame");
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    EXPECT_FAIL(&f, lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_PRECONDITION, "is still open");
    EXPECT_FAIL(&f, lnv_gpu_frame_alloc(f.dev, 16, 3, &tr), LNV_ERR_INVALID_ARGUMENT, "power of two");
    EXPECT_FAIL(&f, lnv_gpu_frame_alloc(f.dev, (uint64_t)300 << 20, 0, &tr), LNV_ERR_LIMIT_EXCEEDED, "256 MiB");
    EXPECT_FAIL(&f, lnv_gpu_buffer_update(f.dev, b, 62, &data, 4), LNV_ERR_INVALID_ARGUMENT, "multiples of 4");
    EXPECT_FAIL(&f, lnv_gpu_buffer_update(f.dev, b, 64, &data, 4), LNV_ERR_INVALID_ARGUMENT, "outside buffer 'b'");
    for (i = 0; i < LNV_GPU_MAX_COMMAND_BUFFERS; ++i) LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f.dev, &cmds[i]));
    EXPECT_FAIL(&f, lnv_gpu_acquire_command_buffer(f.dev, &cmd), LNV_ERR_LIMIT_EXCEEDED, "already in use");
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmds[0]));   /* empty command buffer is fine */
    EXPECT_FAIL(&f, lnv_gpu_end_frame(f.dev), LNV_ERR_PRECONDITION, "15 command buffer(s) were not submitted");
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));   /* the frame was closed anyway */
    LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f.dev, &cmd));
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    lnv_gpu_buffer_destroy(f.dev, b);
    lnv_gpu_buffer_destroy(f.dev, b);   /* stale handle: silently ignored */
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.double_destroys, 0);
}

LNV_TEST_SUITE(gpu_validate) = {
    {"gpu.validate.device", test_device_create},
    {"gpu.validate.buffer", test_buffer_validation},
    {"gpu.validate.texture", test_texture_validation},
    {"gpu.validate.sampler_shader", test_sampler_shader_validation},
    {"gpu.validate.pipeline", test_pipeline_validation},
    {"gpu.validate.recording", test_recording_validation},
    {"gpu.validate.frame_state", test_frame_state_errors},
};
LNV_TEST_SUITE_COUNT(gpu_validate);

/* ---- frames, lifetime, upload memory ------------------------------------------------------------- */

static void clear_and_submit(Fx *f, LnvGpuTexture t)
{
    LnvGpuCommandBuffer *cmd = frame_cmd(f);
    LnvGpuColorAttachment att = attachment(t, 1, 0, 0, 1);
    begin_pass(cmd, &att);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
}

static void test_deferred_destruction(void)
{
    Fx f;
    LnvGpuTexture t, never_used;
    LnvGpuBuffer b;
    LnvGpuTextureDesc d;
    LnvGpuFrameInfo info;
    LNV_REQUIRE(fx_init(&f));   /* 2 frames in flight, completion only when waited for or tb_complete */

    /* never used by the GPU: released at once */
    never_used = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_SAMPLED);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 1);
    lnv_gpu_texture_destroy(f.dev, never_used);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 0);

    /* frame 1 uses T, which is destroyed during frame 1 */
    t = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK(info.frame == 1 && info.completed_frame == 0);
    clear_and_submit(&f, t);
    lnv_gpu_texture_destroy(f.dev, t);
    LNV_CHECK_EQ_INT(lnv_gpu_texture_desc(f.dev, t, &d), LNV_ERR_STALE_HANDLE);   /* handle invalid at once */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 1);                       /* GPU object kept */
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* frame 2: frame 1 still running, nothing may be released */
    b = mk_buffer(&f, 16, LNV_GPU_BUFFER_VERTEX, LNV_GPU_MEMORY_GPU, "b");
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK(info.frame == 2 && info.completed_frame == 0);
    LNV_CHECK_EQ_U64(f.tb.wait_calls, 0);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 1);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    lnv_gpu_buffer_destroy(f.dev, b);   /* between frames, never used: retire frame 2 */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 1);

    /* GPU finishes frame 1 on its own; the next begin_frame releases T */
    tb_complete(&f.tb, 1);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK(info.frame == 3 && info.completed_frame == 1);
    LNV_CHECK_EQ_U64(f.tb.wait_calls, 0);   /* frame 1 was already complete */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 0);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 1);   /* waits for frame 2 */
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* frame 4 needs frame 2 complete: begin_frame waits */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK(f.tb.wait_calls == 1 && info.completed_frame >= 2);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 0);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys, 0);
    LNV_CHECK_EQ_U64(f.tb.use_after_free, 0);
}

static void test_host_completion(void)
{
    Fx f;
    LnvGpuTexture t;
    LNV_REQUIRE(fx_init_ex(&f, 2, true, 0, NULL));
    t = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    clear_and_submit(&f, t);
    lnv_gpu_texture_destroy(f.dev, t);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    EXPECT_FAIL(&f, lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_BUSY, "frame 1 has not been reported complete");
    EXPECT_FAIL(&f, lnv_gpu_wait_idle(f.dev), LNV_ERR_BUSY, "reported by the host");
    lnv_gpu_frame_completed(f.dev, 99);   /* beyond the last ended frame: ignored */
    EXPECT_FAIL(&f, lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_BUSY, "frame 1");
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 1);
    tb_complete(&f.tb, 1);                /* the real GPU finished ... */
    lnv_gpu_frame_completed(f.dev, 1);    /* ... and the host tells us */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 0);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    tb_complete(&f.tb, 3);                /* host idle before destroying the device (05-context §4.1) */
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free, 0);
}

/* RFC-0009: lnv_gpu_current_frame / lnv_gpu_completed_frame, for both completion models. */
static void test_frame_queries(void)
{
    Fx f;
    LNV_CHECK_EQ_U64(lnv_gpu_current_frame(NULL), 0);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(NULL), 0);

    /* Backend-reported completion: polled, never waited for. */
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 0, NULL));
    LNV_CHECK_EQ_U64(lnv_gpu_current_frame(f.dev), 0);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 0);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_EQ_U64(lnv_gpu_current_frame(f.dev), 1);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_current_frame(f.dev), 0);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 0);   /* the GPU has not finished frame 1 */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_EQ_U64(lnv_gpu_current_frame(f.dev), 2);
    tb_complete(&f.tb, 1);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 1);   /* seen without waiting, inside a frame */
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    tb_complete(&f.tb, 2);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 2);
    fx_destroy(&f);

    /* Host-reported completion: only what the host reported. */
    LNV_REQUIRE(fx_init_ex(&f, 2, true, 0, NULL));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 0);
    tb_complete(&f.tb, 1);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 0);   /* finished, but not reported yet */
    lnv_gpu_frame_completed(f.dev, 1);
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 1);

    /* After a loss, every ended frame counts as completed. */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 1);
    LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 2);
    tb_complete(&f.tb, 2);
    fx_destroy(&f);
}

static void test_upload_and_readback(void)
{
    Fx f;
    LnvGpuTexture rt, img;
    LnvGpuBuffer src, dst, rb;
    LnvGpuCommandBuffer *cmd;
    LnvGpuTextureRegion region;
    LnvGpuTransient tr;
    unsigned char pixels[4 * 4 * 4], out[256 * 4];
    uint32_t words[8] = {1, 2, 3, 4, 5, 6, 7, 8}, back[8];
    int i, bad = 0;
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 4096, NULL));
    rt = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC);
    img = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM,
                     LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST | LNV_GPU_TEXTURE_COPY_SRC);
    src = mk_buffer(&f, 32, LNV_GPU_BUFFER_COPY_DST | LNV_GPU_BUFFER_COPY_SRC, LNV_GPU_MEMORY_GPU, "src");
    dst = mk_buffer(&f, 32, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "dst");
    rb = mk_buffer(&f, 2048, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "rb");
    for (i = 0; i < (int)sizeof(pixels); ++i) pixels[i] = (unsigned char)(i * 3);

    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, src, 0, words, sizeof(words)));
    memset(&region, 0, sizeof(region));
    region.mip = 0;
    region.x = 1;
    region.y = 1;
    region.width = 2;
    region.height = 2;
    LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, img, &region, pixels, 16));   /* rows 16 bytes apart in the source */
    LNV_CHECK_OK(lnv_gpu_frame_alloc(f.dev, 100, 64, &tr));
    LNV_CHECK(tr.data != NULL && (tr.offset % 64u) == 0 && tr.buffer.id != 0);
    lnv_gpu_buffer_destroy(f.dev, tr.buffer);   /* per-frame memory is not the caller's to destroy */
    LNV_CHECK(strstr(fx_err(&f), "not destroyed by the caller") != NULL);

    cmd = frame_cmd(&f);
    {
        LnvGpuColorAttachment att = attachment(rt, 1.0f, 0.0f, 0.5f, 1.0f);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_end_render_pass(cmd);
    }
    lnv_gpu_cmd_copy_buffer(cmd, src, 0, dst, 0, 32);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, NULL, rb, 0, 256);
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, img, NULL, rb, 1024, 256);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    /* pending updates go first in the stream that reaches the backend */
    LNV_CHECK(f.tb.last_stream_count >= 2 && f.tb.last_stream[0] == LNV_GPU_CMD_COPY_BUFFER &&
              f.tb.last_stream[1] == LNV_GPU_CMD_COPY_BUFFER_TO_TEXTURE);
    LNV_CHECK(f.tb.flushes >= 1);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(f.dev, dst, 0, back, sizeof(back)), LNV_ERR_BUSY);   /* GPU not done */
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(f.dev, dst, 0, back, sizeof(back)), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, dst, 0, back, sizeof(back)));
    LNV_CHECK(memcmp(back, words, sizeof(words)) == 0);
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0, out, sizeof(out)));
    for (i = 0; i < 4; ++i) {   /* cleared to (1, 0, 0.5, 1) */
        const unsigned char *p = out + i * 256;
        int x;
        for (x = 0; x < 4; ++x) {
            if (p[x * 4] != 255 || p[x * 4 + 1] != 0 || p[x * 4 + 2] != 128 || p[x * 4 + 3] != 255) bad++;
        }
    }
    LNV_CHECK_EQ_INT(bad, 0);
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 1024, out, sizeof(out)));
    for (i = 0; i < 4; ++i) {   /* only the 2x2 region at (1,1) was written, from the source rows */
        int x;
        for (x = 0; x < 4; ++x) {
            const unsigned char *p = out + i * 256 + x * 4;
            bool inside = i >= 1 && i <= 2 && x >= 1 && x <= 2;
            unsigned char expect0 = (unsigned char)(inside ? pixels[(i - 1) * 16 + (x - 1) * 4] : 0);
            if (p[0] != expect0) bad++;
        }
    }
    LNV_CHECK_EQ_INT(bad, 0);
    EXPECT_FAIL(&f, lnv_gpu_buffer_read(f.dev, src, 0, back, 4), LNV_ERR_INVALID_ARGUMENT, "not a READBACK buffer");
    EXPECT_FAIL(&f, lnv_gpu_buffer_read(f.dev, dst, 16, back, 32), LNV_ERR_INVALID_ARGUMENT, "range");

    lnv_gpu_texture_destroy(f.dev, rt);
    lnv_gpu_texture_destroy(f.dev, img);
    lnv_gpu_buffer_destroy(f.dev, src);
    lnv_gpu_buffer_destroy(f.dev, dst);
    lnv_gpu_buffer_destroy(f.dev, rb);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

/* Upload memory is reused only after its frame completed, and a frame that outgrew its memory gets
 * one larger chunk next time instead of a chain of chunks every frame. The simulated GPU performs
 * copies when a frame completes, so memory reused too early would show up as wrong data. No frame
 * waits explicitly here: only begin_frame's own frames-in-flight wait orders the reuse. */
#define RING_FRAMES 8u
static void test_upload_ring_reuse_and_growth(void)
{
    Fx f;
    LnvGpuBuffer dst[RING_FRAMES], rb[RING_FRAMES];
    uint32_t frame, k, bad = 0;
    static uint32_t data[RING_FRAMES][1024];
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 1024, NULL));
    for (frame = 0; frame < RING_FRAMES; ++frame) {
        LnvGpuCommandBuffer *cmd;
        dst[frame] = mk_buffer(&f, 4096, LNV_GPU_BUFFER_COPY_DST | LNV_GPU_BUFFER_COPY_SRC, LNV_GPU_MEMORY_GPU, "d");
        rb[frame] = mk_buffer(&f, 4096, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "rb");
        for (k = 0; k < 1024; ++k) data[frame][k] = frame * 100000u + k;
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        /* two 2 KiB updates through a 1 KiB ring: the first frames of each slot need two chunks */
        LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, dst[frame], 0, data[frame], 2048));
        LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, dst[frame], 2048, data[frame] + 512, 2048));
        cmd = frame_cmd(&f);
        lnv_gpu_cmd_copy_buffer(cmd, dst[frame], 0, rb[frame], 0, 4096);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        if (frame == 1) {
            /* both slots used two 2 KiB chunks so far */
            LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 2 * (frame + 1) + 4);
        }
    }
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    for (frame = 0; frame < RING_FRAMES; ++frame) {
        uint32_t back[1024];
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb[frame], 0, back, sizeof(back)));
        for (k = 0; k < 1024; ++k) {
            if (back[k] != data[frame][k]) bad++;
        }
    }
    LNV_CHECK_EQ_U64(bad, 0);
    /* user buffers + exactly one (consolidated, 4 KiB) upload chunk per frame slot */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 2 * RING_FRAMES + 2);
    for (frame = 0; frame < RING_FRAMES; ++frame) {
        lnv_gpu_buffer_destroy(f.dev, dst[frame]);
        lnv_gpu_buffer_destroy(f.dev, rb[frame]);
    }
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

/* RHI §11: no CPU heap allocation in steady-state frames. */
static void test_steady_state_no_allocations(void)
{
    Fx f;
    Scene s;
    LnvTrackingAllocator tracking;
    LnvAllocStats before, after;
    int frame;
    memset(&before, 0, sizeof(before));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tracking, NULL) == LNV_OK);
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 0, &tracking.iface));
    LNV_REQUIRE(scene_init(&f, &s));
    for (frame = 0; frame < 1100; ++frame) {
        LnvGpuCommandBuffer *cmd;
        LnvGpuTransient tr;
        uint32_t texels[8 * 8] = {0};   /* the whole 8x8 RGBA8 texture, 32-byte rows */
        if (frame == 100) lnv_tracking_allocator_stats(&tracking, &before);
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_frame_alloc(f.dev, 4096, 16, &tr));
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, s.tex, NULL, texels, 32));
        cmd = frame_cmd(&f);
        record_draw(&f, &s, cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.total_count - before.total_count, 0);
    LNV_CHECK_EQ_U64(f.tb.draws, 1100);
    scene_destroy(&f, &s);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free, 0);
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.live_count, 0);
    lnv_tracking_allocator_destroy(&tracking);
}

/* RHI §11: 100k frames creating and destroying a temporary texture with 2 frames in flight keep
 * the number of live GPU textures bounded, and nothing is released while the GPU may use it. */
static void test_temporary_textures_100k_frames(void)
{
    Fx f;
    uint32_t frame, peak = 0;
    LNV_REQUIRE(fx_init(&f));
    for (frame = 0; frame < 100000u; ++frame) {
        LnvGpuTexture t;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        t = mk_texture(&f, 16, 16, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
        clear_and_submit(&f, t);
        lnv_gpu_texture_destroy(f.dev, t);
        LNV_REQUIRE(lnv_gpu_end_frame(f.dev) == LNV_OK);
        if (f.tb.live[LNV_GPU_OBJECT_TEXTURE] > peak) peak = f.tb.live[LNV_GPU_OBJECT_TEXTURE];
    }
    LNV_CHECK(peak <= 3u);
    LNV_CHECK(f.tb.count >= 100000u);   /* every frame really created a backend texture */
    LNV_CHECK(f.tb.wait_calls >= 99990u);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 0);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

static void test_device_lost(void)
{
    Fx f;
    LnvGpuTexture t;
    LnvGpuCommandBuffer *cmd;
    LNV_REQUIRE(fx_init(&f));
    t = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_RENDER_TARGET);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    cmd = frame_cmd(&f);
    f.tb.next_execute_result = LNV_ERR_DEVICE_LOST;
    EXPECT_FAIL(&f, lnv_gpu_submit(f.dev, cmd), LNV_ERR_DEVICE_LOST, "reported LNV_ERR_DEVICE_LOST");
    LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
    EXPECT_FAIL(&f, lnv_gpu_acquire_command_buffer(f.dev, &cmd), LNV_ERR_DEVICE_LOST, "device is lost");
    EXPECT_FAIL(&f, lnv_gpu_end_frame(f.dev), LNV_ERR_DEVICE_LOST, "device is lost");   /* still closes the frame */
    EXPECT_FAIL(&f, lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_DEVICE_LOST, "device is lost");
    {
        LnvGpuBufferDesc d;
        LnvGpuBuffer b;
        memset(&d, 0, sizeof(d));
        d.size = (uint32_t)sizeof(d);
        d.byte_size = 16;
        d.usage = LNV_GPU_BUFFER_VERTEX;
        EXPECT_FAIL(&f, lnv_gpu_buffer_create(f.dev, &d, NULL, &b), LNV_ERR_DEVICE_LOST, "device is lost");
    }
    lnv_gpu_texture_destroy(f.dev, t);   /* destroy keeps working on a lost device */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 0);
    fx_destroy(&f);
    LNV_CHECK(f.tb.destroyed);
}

static uint32_t tb_live_total(const TestBackend *tb)
{
    uint32_t t, n = 0;
    for (t = 0; t < 8u; ++t) n += tb->live[t];
    return n;
}

/* A live backend object named `name` (the debug name was set again after recreation). */
static bool tb_has_named(TestBackend *tb, const char *name)
{
    uint32_t i;
    for (i = 0; i < tb->count; ++i) {
        if (tb->objects[i].alive && strcmp(tb->objects[i].name, name) == 0) return true;
    }
    return false;
}

/* RFC-0001: after loss every object is recreated from its descriptor and every handle stays valid. */
static void test_device_recovery(void)
{
    Fx f;
    Scene s;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuBuffer readback;
    LnvGpuTexture gone, back = {0};
    LnvGpuCommandBuffer *cmd;
    LnvGpuFrameInfo info;
    LnvGpuTextureDesc td;
    uint64_t frame_before;
    unsigned char px[4] = {0};
    LNV_REQUIRE(fx_init(&f));
    LNV_REQUIRE(scene_init(&f, &s));
    lnv_gpu_shader_destroy(f.dev, s.vs);   /* the pipeline must still be recreatable */
    lnv_gpu_shader_destroy(f.dev, s.fs);
    readback = mk_buffer(&f, 64 * 32 * 4, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "readback");
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.width = 320;
    sd.height = 200;
    sd.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
    sd.surface.window = (void *)(uintptr_t)0x1000;
    sd.surface.display = (void *)(uintptr_t)0x2000;
    sd.debug_name = "window";
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
    EXPECT_FAIL(&f, lnv_gpu_device_recover(f.dev), LNV_ERR_PRECONDITION, "not lost");
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), 0);

    /* a frame in flight with a destroyed texture still queued, then the device is lost mid-frame */
    gone = mk_texture(&f, 4, 4, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_TEXTURE_SAMPLED);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    cmd = frame_cmd(&f);
    record_draw(&f, &s, cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    lnv_gpu_texture_destroy(f.dev, gone);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    EXPECT_FAIL(&f, lnv_gpu_device_simulate_loss(f.dev), LNV_ERR_PRECONDITION, "still open");
    cmd = frame_cmd(&f);
    f.tb.next_execute_result = LNV_ERR_DEVICE_LOST;
    EXPECT_FAIL(&f, lnv_gpu_submit(f.dev, cmd), LNV_ERR_DEVICE_LOST, "reported LNV_ERR_DEVICE_LOST");
    EXPECT_FAIL(&f, lnv_gpu_device_recover(f.dev), LNV_ERR_PRECONDITION, "call lnv_gpu_end_frame first");
    EXPECT_FAIL(&f, lnv_gpu_end_frame(f.dev), LNV_ERR_DEVICE_LOST, "device is lost");
    frame_before = 2;

    /* the new device cannot be created yet: stays lost, nothing leaks, the backend saw a clean release */
    f.tb.next_recreate_result = LNV_ERR_UNSUPPORTED;
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
    LNV_CHECK_EQ_U64(f.tb.device_releases, 1);
    LNV_CHECK_EQ_U64(tb_live_total(&f.tb), 0);
    LNV_CHECK_EQ_U64(f.tb.released_with_live, 0);
    EXPECT_FAIL(&f, lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_DEVICE_LOST, "device is lost");

    /* recovered: same handles, objects recreated and named again, frames continue */
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), 1);
    LNV_CHECK_EQ_U64(f.tb.device_recreates, 1);
    LNV_CHECK_EQ_U64(f.tb.created_while_released, 0);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_PIPELINE], 1);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SHADER], 0);    /* temporary shaders were destroyed again */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SAMPLER], 1);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 4);    /* vertices, indices, uniforms, readback */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_TEXTURE], 4);   /* rt, tex, two swapchain images */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 1);
    LNV_CHECK(tb_has_named(&f.tb, "pipe") && tb_has_named(&f.tb, "readback") && tb_has_named(&f.tb, "tex"));
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, s.rt, &td));
    LNV_CHECK(td.width == 64 && td.height == 32);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK(info.frame > frame_before);
    LNV_CHECK_EQ_U64(info.completed_frame, frame_before);
    cmd = frame_cmd(&f);
    record_draw(&f, &s, cmd);
    {
        LnvGpuColorAttachment att = attachment(s.rt, 1.0f, 0.5f, 0.0f, 1.0f);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_end_render_pass(cmd);
    }
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, s.rt, NULL, readback, 0, 64 * 4);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    clear_and_submit(&f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, readback, 0, px, 4));
    LNV_CHECK(px[0] == 255 && px[1] == 128 && px[2] == 0 && px[3] == 255);

    /* simulated loss and the embedded-style report work the same way */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));   /* releases now */
    LNV_CHECK_EQ_U64(tb_live_total(&f.tb), 0);
    LNV_CHECK(!f.tb.device_alive);
    LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));   /* again: nothing to do */
    lnv_gpu_buffer_destroy(f.dev, readback);     /* destroying while released is fine */
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), 2);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 3);

    /* a backend that cannot recover says so and stays usable for destruction */
    f.tb.iface.device_recreate = NULL;
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    EXPECT_FAIL(&f, lnv_gpu_device_recover(f.dev), LNV_ERR_NOT_IMPLEMENTED, "cannot recover from device loss");
    LNV_CHECK(f.tb.device_alive);   /* nothing was released for a recovery that cannot happen */

    lnv_gpu_swapchain_destroy(sc);
    scene_destroy(&f, &s);
    f.log.all[0] = '\0';
    lnv_gpu_device_destroy(f.dev);
    f.dev = NULL;
    LNV_CHECK(strstr(f.log.all, "leak") == NULL);
    LNV_CHECK_EQ_U64(tb_live_total(&f.tb), 0);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys, 0);
    LNV_CHECK_EQ_U64(f.tb.use_after_free, 0);
    LNV_CHECK_EQ_U64(f.tb.double_destroys, 0);
    fx_destroy(&f);
}

static void test_leak_report(void)
{
    Fx f;
    LnvGpuBuffer b;
    LnvGpuBufferDesc got;
    char long_name[80];
    LNV_REQUIRE(fx_init(&f));
    memset(long_name, 'x', sizeof(long_name) - 1u);
    long_name[sizeof(long_name) - 1u] = '\0';
    b = mk_buffer(&f, 16, LNV_GPU_BUFFER_VERTEX, LNV_GPU_MEMORY_GPU, long_name);
    LNV_CHECK_OK(lnv_gpu_buffer_desc(f.dev, b, &got));
    LNV_CHECK_EQ_U64(strlen(got.debug_name), LNV_GPU_DEBUG_NAME_MAX - 1u);   /* stored copy, truncated */
    LNV_CHECK_EQ_U64(strlen(tb_obj(&f.tb, 1)->name), LNV_GPU_DEBUG_NAME_MAX - 1u);   /* forwarded to the backend */
    (void)mk_buffer(&f, 16, LNV_GPU_BUFFER_VERTEX, LNV_GPU_MEMORY_GPU, "leaky");
    lnv_gpu_buffer_destroy(f.dev, b);
    f.log.all[0] = '\0';
    lnv_gpu_device_destroy(f.dev);
    f.dev = NULL;
    LNV_CHECK(strstr(f.log.all, "leak: buffer 'leaky' was not destroyed") != NULL);
    LNV_CHECK(strstr(f.log.all, "1 GPU resource(s) leaked") != NULL);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_BUFFER], 0);   /* released anyway */
    fx_destroy(&f);
}

static void test_swapchain(void)
{
    Fx f;
    LnvGpuSwapchainDesc d;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuCommandBuffer *cmd;
    LnvGpuColorAttachment att;
    LnvGpuTextureDesc td;
    LNV_REQUIRE(fx_init(&f));
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.width = 320;
    d.height = 200;
    d.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
    d.surface.window = (void *)(uintptr_t)0x1000;   /* display missing */
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_INVALID_ARGUMENT, "a wayland surface without the handles");
    d.surface.display = (void *)(uintptr_t)0x2000;
    d.format = LNV_GPU_FORMAT_R32_UINT;
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_INVALID_ARGUMENT, "R32_UINT cannot be presented");
    d.format = 0;
    d.present_mode = LNV_GPU_PRESENT_IMMEDIATE;   /* test device: FIFO and MAILBOX only */
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_UNSUPPORTED, "present mode 2 is not supported");
    d.present_mode = LNV_GPU_PRESENT_MAILBOX;
    d.debug_name = "main window";
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &d, &sc));
    LNV_REQUIRE(sc != NULL);
    EXPECT_FAIL(&f, lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_PRECONDITION, "no open frame");

    /* frame pacing: outside frames only; a timeout is passed through without an error message */
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, -1));
    LNV_CHECK_EQ_U64(f.tb.swapchain_waits, 1);
    f.tb.next_wait_result = LNV_ERR_TIMEOUT;
    lnv_context_clear_error(f.ctx);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_wait(sc, 0), LNV_ERR_TIMEOUT);
    LNV_CHECK(lnv_context_last_error(f.ctx) == NULL || lnv_context_last_error(f.ctx)[0] == '\0');
    f.tb.next_wait_result = LNV_ERR_DEVICE_LOST;   /* a backend error makes the device lost */
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_wait(sc, 0), LNV_ERR_DEVICE_LOST);
    LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    {
        LnvResult (*wait_fn)(void *, LnvGpuNative, int64_t) = f.tb.iface.swapchain_wait;
        f.tb.iface.swapchain_wait = NULL;   /* a backend without frame pacing: nothing to wait for */
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, -1));
        LNV_CHECK_EQ_U64(f.tb.swapchain_waits, 3);
        f.tb.iface.swapchain_wait = wait_fn;
    }

    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    EXPECT_FAIL(&f, lnv_gpu_swapchain_wait(sc, 0), LNV_ERR_PRECONDITION, "inside a frame");
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
    LNV_CHECK(td.format == LNV_GPU_FORMAT_BGRA8_UNORM && td.width == 320 && td.height == 200);
    {
        LnvGpuTexture again;   /* a failed acquire clears its output */
        EXPECT_FAIL(&f, lnv_gpu_swapchain_acquire(sc, &again), LNV_ERR_PRECONDITION, "already acquired");
        LNV_CHECK(again.id == 0);
    }
    EXPECT_FAIL(&f, lnv_gpu_swapchain_resize(sc, 100, 100), LNV_ERR_PRECONDITION, "present it first");
    lnv_gpu_texture_destroy(f.dev, back);   /* belongs to the swapchain */
    LNV_CHECK(strstr(fx_err(&f), "belong to their swapchain") != NULL);
    clear_and_submit(&f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_EQ_U64(f.tb.presents, 1);
    cmd = frame_cmd(&f);   /* the image is gone after present */
    att = attachment(back, 0, 0, 0, 1);
    begin_pass(cmd, &att);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "swapchain image that is not acquired", __LINE__);
    EXPECT_FAIL(&f, lnv_gpu_swapchain_present(sc), LNV_ERR_PRECONDITION, "no image acquired");
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));   /* minimized */
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, -1));       /* returns at once, without the backend */
    LNV_CHECK_EQ_U64(f.tb.swapchain_waits, 3);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    EXPECT_FAIL(&f, lnv_gpu_swapchain_resize(sc, 0, 10), LNV_ERR_INVALID_ARGUMENT, "0x0 or 1..");
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 640, 480));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
    LNV_CHECK(td.width == 640 && td.height == 480);
    clear_and_submit(&f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    lnv_gpu_swapchain_destroy(sc);
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 1);   /* frames 3 may still present from it */
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 0);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

static void test_counters_and_names(void)
{
    Fx f;
    Scene s;
    LnvDiagSample samples[16];
    size_t n, i;
    uint64_t draws = 0, submits = 0;
    LnvGpuCommandBuffer *cmd;
    LNV_REQUIRE(fx_init(&f));
    LNV_REQUIRE(scene_init(&f, &s));
    LNV_CHECK(strcmp(tb_obj(&f.tb, 1)->name, "") == 0);   /* shaders were created without a debug name */
    LNV_CHECK(strcmp(tb_obj(&f.tb, 3)->name, "pipe") == 0);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    cmd = frame_cmd(&f);
    record_draw(&f, &s, cmd);
    record_draw(&f, &s, cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    n = lnv_diag_snapshot(f.ctx, samples, 16);
    for (i = 0; i < n && i < 16; ++i) {
        if (strcmp(samples[i].name, "gpu.draw_calls") == 0) draws = samples[i].value;
        if (strcmp(samples[i].name, "gpu.submits") == 0) submits = samples[i].value;
    }
    LNV_CHECK_EQ_U64(draws, 2);
    LNV_CHECK_EQ_U64(submits, 1);
    scene_destroy(&f, &s);
    fx_destroy(&f);
}

/* RFC-0005: GPU timing common layer — SPI validation, lifecycle, scopes, empty frames, errors,
 * history ring, disjoint intervals, device loss recovery, and steady-state zero heap allocations. */
static void test_timing(void)
{
    Fx f;
    Scene s;
    LnvGpuFrameInfo info;
    LnvGpuFrameTiming ft;
    LnvGpuTimingScope scopes[LNV_GPU_MAX_TIMING_SCOPES];
    LnvGpuCommandBuffer *cmd;
    uint32_t i;

    /* 1. Backend contract: NULL timing SPI + caps.timestamp_queries == true must be rejected. */
    {
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        TestBackend tb;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        tb_init(&tb, false);
        tb_disable_timing(&tb);
        tb.caps.timestamp_queries = true;   /* inconsistent: SPI is NULL */
        LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dev == NULL);
        /* Partial timing SPI group is also rejected. */
        tb_init(&tb, false);
        tb.iface.timing_read = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dev == NULL);
        /* Consistent unsupported backend: timestamp_queries == false, set_timing(true) -> UNSUPPORTED. */
        tb_init(&tb, false);
        tb_disable_timing(&tb);
        LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_set_timing(dev, true), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_OK(lnv_gpu_set_timing(dev, false));
        lnv_gpu_device_destroy(dev);
        tb_free(&tb);
        lnv_context_destroy(ctx);
    }

    /* 2. Enabled timing lifecycle on TestBackend. */
    LNV_REQUIRE(fx_init(&f));
    LNV_REQUIRE(scene_init(&f, &s));

    /* Timing off by default: scopes are no-ops, completed frame returns NOT_FOUND. */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK_EQ_U64(info.frame, 1);
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "ignored");
    record_draw(&f, &s, cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    /* Turning timing on mid-frame takes effect on the NEXT begin_frame. */
    LNV_CHECK_OK(lnv_gpu_set_timing(f.dev, true));
    LNV_CHECK_EQ_U64(f.tb.timing_creates, 1);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(f.tb.timing_begins, 0);
    LNV_CHECK_EQ_U64(f.tb.timing_ends, 0);
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 1, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    tb_complete(&f.tb, 1);
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 1, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 0, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 1, &ft, NULL, 1), LNV_ERR_INVALID_ARGUMENT);

    /* 3. Frame 2: nested scopes across two command buffers + recording errors do not pollute frame. */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK_EQ_U64(info.frame, 2);
    /* Recording errors: begin inside pass, end inside pass, end without begin, unclosed scope at submit. */
    cmd = frame_cmd(&f);
    {
        LnvGpuColorAttachment att = attachment(s.rt, 0, 0, 0, 1);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_begin_timing(cmd, "bad_in_pass");
        lnv_gpu_cmd_end_render_pass(cmd);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_PRECONDITION);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "inside a render pass", __LINE__);

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "outer_bad");
    {
        LnvGpuColorAttachment att = attachment(s.rt, 0, 0, 0, 1);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_end_timing(cmd);
        lnv_gpu_cmd_end_render_pass(cmd);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_PRECONDITION);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "inside a render pass", __LINE__);

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_PRECONDITION);
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "no open timing scope", __LINE__);

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "unclosed");
    expect_submit_fail(&f, cmd, LNV_ERR_PRECONDITION, "was not ended", __LINE__);

    /* Valid nested scopes across two submits. */
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "outer");
    lnv_gpu_cmd_begin_timing(cmd, "inner_a");
    record_draw(&f, &s, cmd);
    lnv_gpu_cmd_end_timing(cmd);
    lnv_gpu_cmd_begin_timing(cmd, "inner_b");
    record_draw(&f, &s, cmd);
    record_draw(&f, &s, cmd);
    lnv_gpu_cmd_end_timing(cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));

    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "second_cb");
    record_draw(&f, &s, cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 2, &ft, scopes, LNV_GPU_MAX_TIMING_SCOPES), LNV_ERR_BUSY);
    tb_complete(&f.tb, 2);
    /* Capacity smaller than scope_count truncates cleanly while reporting full scope_count. */
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, 2, &ft, scopes, 2));
    LNV_CHECK_EQ_U64(ft.frame, 2);
    LNV_CHECK(ft.gpu_ns > 0);
    LNV_CHECK_EQ_U64(ft.scope_count, 4);
    LNV_CHECK_EQ_U64(ft.dropped_scopes, 0);
    LNV_CHECK(strcmp(scopes[0].label, "outer") == 0 && scopes[0].depth == 0);
    LNV_CHECK(strcmp(scopes[1].label, "inner_a") == 0 && scopes[1].depth == 1);
    /* Full read: verify begin order, nesting, and monotonic timestamps. */
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, 2, &ft, scopes, LNV_GPU_MAX_TIMING_SCOPES));
    LNV_CHECK_EQ_U64(ft.scope_count, 4);
    LNV_CHECK(strcmp(scopes[2].label, "inner_b") == 0 && scopes[2].depth == 1);
    LNV_CHECK(strcmp(scopes[3].label, "second_cb") == 0 && scopes[3].depth == 0);
    for (i = 0; i < 4; ++i) {
        LNV_CHECK(scopes[i].begin_ns <= scopes[i].end_ns);
        LNV_CHECK(scopes[i].end_ns <= ft.gpu_ns);
    }
    LNV_CHECK(scopes[0].begin_ns <= scopes[1].begin_ns && scopes[1].end_ns <= scopes[2].begin_ns &&
              scopes[2].end_ns <= scopes[0].end_ns);
    LNV_CHECK((scopes[2].end_ns - scopes[2].begin_ns) > (scopes[1].end_ns - scopes[1].begin_ns));

    /* 4. Frame 3: empty frame (RFC-0005 revision) — 0 submits -> BUSY before complete,
     * OK with gpu_ns = 0 & scope_count = 0 after complete, and backend timing SPI NOT called. */
    {
        uint32_t b0 = f.tb.timing_begins, e0 = f.tb.timing_ends, r0 = f.tb.timing_reads;
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
        LNV_CHECK_EQ_U64(info.frame, 3);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 3, &ft, NULL, 0), LNV_ERR_BUSY);
        tb_complete(&f.tb, 3);
        LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, 3, &ft, scopes, LNV_GPU_MAX_TIMING_SCOPES));
        LNV_CHECK_EQ_U64(ft.frame, 3);
        LNV_CHECK_EQ_U64(ft.gpu_ns, 0);
        LNV_CHECK_EQ_U64(ft.scope_count, 0);
        LNV_CHECK_EQ_U64(ft.dropped_scopes, 0);
        LNV_CHECK_EQ_U64(f.tb.timing_begins, b0);
        LNV_CHECK_EQ_U64(f.tb.timing_ends, e0);
        LNV_CHECK_EQ_U64(f.tb.timing_reads, r0);
    }

    /* 5. Frame 4: dropped_scopes when exceeding LNV_GPU_MAX_TIMING_SCOPES (both single CB and across CBs). */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK_EQ_U64(info.frame, 4);
    cmd = frame_cmd(&f);
    for (i = 0; i < LNV_GPU_MAX_TIMING_SCOPES + 3u; ++i) {
        lnv_gpu_cmd_begin_timing(cmd, "many");
        lnv_gpu_cmd_end_timing(cmd);
    }
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "overflow_cb2");
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    tb_complete(&f.tb, 4);
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, 4, &ft, scopes, LNV_GPU_MAX_TIMING_SCOPES));
    LNV_CHECK_EQ_U64(ft.scope_count, LNV_GPU_MAX_TIMING_SCOPES);
    LNV_CHECK_EQ_U64(ft.dropped_scopes, 4);

    /* 6. Frame 5: disjoint interval from backend -> LNV_ERR_NOT_FOUND. */
    f.tb.timing_next_disjoint = true;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
    LNV_CHECK_EQ_U64(info.frame, 5);
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_begin_timing(cmd, "disjoint");
    record_draw(&f, &s, cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    tb_complete(&f.tb, 5);
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 5, &ft, NULL, 0), LNV_ERR_NOT_FOUND);

    /* 7. History ring eviction: frames older than LNV_GPU_TIMING_HISTORY completed frames -> NOT_FOUND. */
    for (i = 0; i < LNV_GPU_TIMING_HISTORY; ++i) {
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
        cmd = frame_cmd(&f);
        lnv_gpu_cmd_begin_timing(cmd, "ring");
        record_draw(&f, &s, cmd);
        lnv_gpu_cmd_end_timing(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        tb_complete(&f.tb, info.frame);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 2, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, 4, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, NULL, 0));
    LNV_CHECK_EQ_U64(ft.frame, info.frame);
    LNV_CHECK(ft.gpu_ns > 0);

    /* 8. Device loss discards history and unread frames; recovery recreates timing queries. */
    {
        uint64_t lost_frame = info.frame;
        uint32_t creates_before = f.tb.timing_creates;
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, lost_frame, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_EQ_U64(f.tb.timing_creates, creates_before + 1u);
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
        cmd = frame_cmd(&f);
        lnv_gpu_cmd_begin_timing(cmd, "post_recover");
        record_draw(&f, &s, cmd);
        lnv_gpu_cmd_end_timing(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        tb_complete(&f.tb, info.frame);
        LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 4));
        LNV_CHECK(ft.gpu_ns > 0 && ft.scope_count == 1 && strcmp(scopes[0].label, "post_recover") == 0);
    }

    LNV_CHECK_EQ_U64(f.tb.timing_bad_calls, 0);
    scene_destroy(&f, &s);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.timing_destroys, f.tb.timing_creates);
}

/* RFC-0005: steady-state frames with GPU timing enabled perform zero CPU heap allocations. */
static void test_timing_steady_state_no_allocations(void)
{
    Fx f;
    Scene s;
    LnvTrackingAllocator tracking;
    LnvAllocStats before, after;
    int frame;
    memset(&before, 0, sizeof(before));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tracking, NULL) == LNV_OK);
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 0, &tracking.iface));
    LNV_REQUIRE(scene_init(&f, &s));
    LNV_CHECK_OK(lnv_gpu_set_timing(f.dev, true));
    for (frame = 0; frame < 200; ++frame) {
        LnvGpuFrameInfo info;
        LnvGpuCommandBuffer *cmd;
        LnvGpuFrameTiming ft;
        LnvGpuTimingScope scopes[4];
        if (frame == 20) lnv_tracking_allocator_stats(&tracking, &before);
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, &info));
        if (info.completed_frame >= 1) {
            LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.completed_frame, &ft, scopes, 4));
            LNV_CHECK(ft.gpu_ns > 0 && ft.scope_count == 2);
        }
        cmd = frame_cmd(&f);
        lnv_gpu_cmd_begin_timing(cmd, "frame");
        lnv_gpu_cmd_begin_timing(cmd, "draw");
        record_draw(&f, &s, cmd);
        lnv_gpu_cmd_end_timing(cmd);
        lnv_gpu_cmd_end_timing(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.total_count - before.total_count, 0);
    LNV_CHECK_EQ_U64(f.tb.timing_bad_calls, 0);
    scene_destroy(&f, &s);
    fx_destroy(&f);
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.live_bytes, 0);
    lnv_tracking_allocator_destroy(&tracking);
}

LNV_TEST_SUITE(gpu_frames) = {
    {"gpu.frames.deferred_destruction", test_deferred_destruction},
    {"gpu.frames.host_completion", test_host_completion},
    {"gpu.frames.frame_queries", test_frame_queries},
    {"gpu.frames.upload_and_readback", test_upload_and_readback},
    {"gpu.frames.upload_ring_reuse", test_upload_ring_reuse_and_growth},
    {"gpu.frames.steady_state_no_alloc", test_steady_state_no_allocations},
    {"gpu.frames.temp_textures_100k", test_temporary_textures_100k_frames},
    {"gpu.frames.device_lost", test_device_lost},
    {"gpu.frames.device_recovery", test_device_recovery},
    {"gpu.frames.leak_report", test_leak_report},
    {"gpu.frames.swapchain", test_swapchain},
    {"gpu.frames.counters", test_counters_and_names},
    {"gpu.frames.timing", test_timing},
    {"gpu.frames.timing_steady_state_no_alloc", test_timing_steady_state_no_allocations},
};
LNV_TEST_SUITE_COUNT(gpu_frames);
