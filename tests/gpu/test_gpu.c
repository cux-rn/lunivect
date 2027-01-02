/*
 * Tests: GPU common layer (T1-GPU-01) on the CPU test backend.
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "test_backend.h"
#include "../../src/gpu/common/gpu_internal.h"
#include "../../src/gpu/common/unseen.h"
#include "../../src/gpu/metal/metal_queue.h"

#include <stdio.h>
#include <stdlib.h>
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
    f->sink = lnv_log_sink_init();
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
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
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
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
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
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_UNSUPPORTED, "exceeds device max_msaa_samples");
    d.sample_count = 0;
    d.usage = 0;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "usage is empty");
    d.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "requires a depth/stencil format");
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
        d.dimension = 99u;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "unknown texture dimension");
        d.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
        d.array_layers = 2;
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_INVALID_ARGUMENT, "array_layers 0 or 1");
        d.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
        d.array_layers = 257;   /* test device limit is 256 */
        EXPECT_FAIL(&f, lnv_gpu_texture_create(f.dev, &d, NULL, &t), LNV_ERR_LIMIT_EXCEEDED, "exceeds the limit 256");
        d.array_layers = 2;
        d.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &d, NULL, &t));
        lnv_gpu_texture_destroy(f.dev, t);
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
    LnvGpuBindingDecl bad_kind = {0, 0, 99, 0, 0};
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
    EXPECT_FAIL(&f, lnv_gpu_shader_create(f.dev, &d, &sh), LNV_ERR_INVALID_ARGUMENT, "VERTEX, FRAGMENT, or COMPUTE");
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
    EXPECT_FAIL(&f, lnv_gpu_pipeline_create(f.dev, &d, &p), LNV_ERR_UNSUPPORTED, "exceeds device max_msaa_samples");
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
    rp = lnv_gpu_render_pass_desc_default();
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
    expect_submit_fail(&f, cmd, LNV_ERR_INVALID_ARGUMENT, "writable attachment of this pass and cannot be sampled", __LINE__);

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

static uint64_t upload_bytes(const Fx *f)
{
    uint64_t sum = 0;
    uint32_t i;
    for (i = 0; i < f->tb.count; ++i) {
        if (f->tb.objects[i].alive && f->tb.objects[i].type == LNV_GPU_OBJECT_BUFFER) sum += f->tb.objects[i].size;
    }
    return sum - (1u << 20);                               /* the one that is written to */
}

static void upload_frames(Fx *f, LnvGpuBuffer dst, uint32_t frames, uint32_t bytes)
{
    static unsigned char data[1u << 20];
    uint32_t i;
    for (i = 0; i < frames; ++i) {
        LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
        if (bytes != 0) LNV_CHECK_OK(lnv_gpu_buffer_update(f->dev, dst, 0, data, bytes));
        LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    }
}

/* KI-2307: what one large picture has needed is given back, and what comes again and again stays. */
static void test_upload_memory_goes_down(void)
{
    enum { SMALL = 4096, LARGE = 1 << 20 };
    LnvTrackingAllocator tracking;
    LnvAllocStats before, after;
    LnvGpuBuffer dst;
    uint32_t k;
    Fx f;
    LNV_REQUIRE(lnv_tracking_allocator_init(&tracking, NULL) == LNV_OK);
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 2 * SMALL, &tracking.iface));
    dst = mk_buffer(&f, LARGE, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_GPU, "d");
    upload_frames(&f, dst, 4, SMALL);
    LNV_CHECK_EQ_U64(upload_bytes(&f), 2 * 2 * SMALL);

    upload_frames(&f, dst, 2, LARGE);
    upload_frames(&f, dst, 2, SMALL);
    LNV_CHECK(upload_bytes(&f) >= 2 * (uint64_t)LARGE);
    upload_frames(&f, dst, 200, SMALL);
    LNV_CHECK_EQ_U64(upload_bytes(&f), 2 * 2 * SMALL);

    /* So does one that is followed by frames that need nothing. */
    upload_frames(&f, dst, 2, LARGE);
    upload_frames(&f, dst, 200, 0);
    LNV_CHECK(upload_bytes(&f) <= 2 * 2 * SMALL);

    /* A film of 24 pictures a second on a display of 120 Hz: nothing is given back and asked for again. */
    for (k = 0; k < 10; ++k) {
        upload_frames(&f, dst, 1, LARGE);
        upload_frames(&f, dst, 4, SMALL);
    }
    lnv_tracking_allocator_stats(&tracking, &before);
    for (k = 0; k < 100; ++k) {
        upload_frames(&f, dst, 1, LARGE);
        upload_frames(&f, dst, 4, SMALL);
        LNV_CHECK(upload_bytes(&f) >= 2 * (uint64_t)LARGE);
    }
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.total_count, before.total_count);
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    lnv_gpu_buffer_destroy(f.dev, dst);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
    lnv_tracking_allocator_destroy(&tracking);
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

/* KI-2306: a device that is lost again and again does not take more memory each time, whether it comes back as it was or as one of two. */
static void test_recovery_keeps_memory(void)
{
    Fx f;
    LnvTrackingAllocator tracking;
    LnvAllocStats before, after;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    uint32_t i;
    memset(&before, 0, sizeof(before));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tracking, NULL) == LNV_OK);
    LNV_REQUIRE(fx_init_ex(&f, 2, false, 0, &tracking.iface));
    for (i = 0u; i < 40u; ++i) {
        if (i == 4u) lnv_tracking_allocator_stats(&tracking, &before);
        f.tb.caps.max_texture_2d = i >= 20u && i % 2u != 0u ? 4096u : 8192u;
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
        LNV_CHECK_EQ_U64(caps.max_texture_2d, f.tb.caps.max_texture_2d);
        if (i == 19u) {
            lnv_tracking_allocator_stats(&tracking, &after);
            LNV_CHECK_EQ_U64(after.live_count, before.live_count);
        }
    }
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.live_count, before.live_count + 1u);      /* what the other one can do */
    fx_destroy(&f);
    lnv_tracking_allocator_stats(&tracking, &after);
    LNV_CHECK_EQ_U64(after.live_count, 0u);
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
    /* KI-152: swapchain_destroy waits synchronously and releases the native swapchain before returning. */
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 0);
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 0);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

/* Colour spaces of swapchains (RFC-0055): checks, what stays after an error, and device loss. */
static LnvGpuSwapchainDesc color_space_desc(void)
{
    LnvGpuSwapchainDesc d = lnv_gpu_swapchain_desc_default();
    d.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.surface.window = (void *)(uintptr_t)0x1000;
    d.width = 320;
    d.height = 200;
    return d;
}

static LnvGpuFormat back_format(Fx *f, LnvGpuSwapchain *sc)
{
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc td;
    memset(&td, 0, sizeof(td));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f->dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_OK(lnv_gpu_texture_desc(f->dev, back, &td));
    clear_and_submit(f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    return td.format;
}

static void test_swapchain_color_space(void)
{
    enum { SRGB = 1u << LNV_GPU_COLOR_SPACE_SRGB, P3 = 1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3, LIN = 1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR };
    Fx f;
    LnvGpuSwapchainDesc d = color_space_desc();
    LnvGpuSwapchain *sc = NULL, *other = NULL;
    LnvGpuTexture back = {0};
    LNV_REQUIRE(fx_init(&f));

    /* a backend that has only sRGB */
    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(NULL, NULL), SRGB);
    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(f.dev, &d.surface), SRGB);
    d.color_space = LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_UNSUPPORTED, "color space");
    LNV_CHECK(sc == NULL && f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN] == 0u);
    d.color_space = LNV_GPU_COLOR_SPACE_SRGB;
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &d, &sc));
    LNV_REQUIRE(sc != NULL);
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SRGB));   /* nothing to do */
    EXPECT_FAIL(&f, lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR), LNV_ERR_UNSUPPORTED, "color space");
    lnv_gpu_swapchain_destroy(sc);
    sc = NULL;

    /* one that has more */
    tb_enable_color_spaces(&f.tb, P3);
    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(f.dev, &d.surface), SRGB | P3);
    LNV_CHECK_EQ_U64(f.tb.color_spaces_asked_with, 0);
    f.tb.color_spaces = LIN | P3 | 0xf000u;   /* bits that mean nothing do not get out */
    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(f.dev, &d.surface), SRGB | P3 | LIN);
    d.color_space = 3u;
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_INVALID_ARGUMENT, "color space 3");
    d.color_space = LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    d.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_INVALID_ARGUMENT, "does not go with");
    d.color_space = LNV_GPU_COLOR_SPACE_DISPLAY_P3;
    d.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
    EXPECT_FAIL(&f, lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_INVALID_ARGUMENT, "does not go with");
    d.color_space = LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    d.format = LNV_GPU_FORMAT_UNDEFINED;
    f.tb.next_color_space_result = LNV_ERR_IO;   /* made, but the colour space cannot be set: nothing is left over */
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &d, &sc), LNV_ERR_IO);
    LNV_CHECK(sc == NULL && f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN] == 0u);
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &d, &sc));
    LNV_REQUIRE(sc != NULL);
    LNV_CHECK_EQ_U64(f.tb.color_space, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_format(sc), LNV_GPU_FORMAT_RGBA16_FLOAT);
    LNV_CHECK_EQ_INT(back_format(&f, sc), LNV_GPU_FORMAT_RGBA16_FLOAT);

    /* the backend is told which swapchain is on the surface */
    (void)lnv_gpu_surface_color_spaces(f.dev, &d.surface);
    LNV_CHECK(f.tb.color_spaces_asked_with != 0);
    {
        LnvNativeSurface elsewhere = d.surface;
        elsewhere.window = (void *)(uintptr_t)0x3000;
        (void)lnv_gpu_surface_color_spaces(f.dev, &elsewhere);
        LNV_CHECK_EQ_U64(f.tb.color_spaces_asked_with, 0);
    }

    /* changing it: 0 picks the format; asking for what is there already does nothing */
    f.tb.preferred_swapchain_format = LNV_GPU_FORMAT_RGBA8_UNORM;
    f.tb.color_space_calls = 0;
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR));
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_RGBA16_FLOAT, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR));
    LNV_CHECK_EQ_U64(f.tb.color_space_calls, 0);
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_DISPLAY_P3));
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_format(sc), LNV_GPU_FORMAT_RGBA8_UNORM);
    LNV_CHECK_EQ_INT(back_format(&f, sc), LNV_GPU_FORMAT_RGBA8_UNORM);
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_BGRA8_UNORM, LNV_GPU_COLOR_SPACE_DISPLAY_P3));
    LNV_CHECK_EQ_INT(back_format(&f, sc), LNV_GPU_FORMAT_BGRA8_UNORM);
    LNV_CHECK_EQ_U64(f.tb.color_space_calls, 2);

    /* errors leave it as it was */
    EXPECT_FAIL(&f, lnv_gpu_swapchain_set_color_space(sc, 0, 7u), LNV_ERR_INVALID_ARGUMENT, "color space 7");
    EXPECT_FAIL(&f, lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_RGBA16_FLOAT, LNV_GPU_COLOR_SPACE_DISPLAY_P3),
                LNV_ERR_INVALID_ARGUMENT, "does not go with");
    EXPECT_FAIL(&f, lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_R32_UINT, LNV_GPU_COLOR_SPACE_SRGB),
                LNV_ERR_INVALID_ARGUMENT, "does not go with");
    LNV_CHECK_EQ_U64(f.tb.color_space_calls, 2);
    f.tb.color_spaces = P3;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(f.tb.swapchain_resizes, 0);
    f.tb.next_color_space_result = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SRGB), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_EQ_U64(f.tb.swapchain_resizes, 1);   /* the images are made anew */
    LNV_CHECK_EQ_INT(back_format(&f, sc), LNV_GPU_FORMAT_BGRA8_UNORM);
    LNV_CHECK_EQ_U64(f.tb.color_space, LNV_GPU_COLOR_SPACE_DISPLAY_P3);
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    EXPECT_FAIL(&f, lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SRGB), LNV_ERR_PRECONDITION, "inside a frame");
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    EXPECT_FAIL(&f, lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SRGB), LNV_ERR_PRECONDITION, "present it first");
    clear_and_submit(&f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(NULL, 0, 0), LNV_ERR_INVALID_ARGUMENT);

    /* a lost device: the swapchain gets its colour space back ... */
    f.tb.next_present_result = LNV_ERR_DEVICE_LOST;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    clear_and_submit(&f, back);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_present(sc), LNV_ERR_DEVICE_LOST);
    (void)lnv_gpu_end_frame(f.dev);
    LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(f.dev, &d.surface), SRGB);
    f.tb.color_space_calls = 0;
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_EQ_U64(f.tb.color_space_calls, 1);
    LNV_CHECK_EQ_U64(f.tb.color_space, LNV_GPU_COLOR_SPACE_DISPLAY_P3);
    LNV_CHECK_EQ_INT(back_format(&f, sc), LNV_GPU_FORMAT_BGRA8_UNORM);
    /* ... or is an ordinary one if the surface does not have it any more; that is no reason to stay lost */
    f.tb.next_present_result = LNV_ERR_DEVICE_LOST;
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    clear_and_submit(&f, back);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_present(sc), LNV_ERR_DEVICE_LOST);
    (void)lnv_gpu_end_frame(f.dev);
    f.tb.color_spaces = 0;
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_EQ_INT(back_format(&f, sc), LNV_GPU_FORMAT_RGBA8_UNORM);
    f.tb.color_space_calls = 0;
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, 0, LNV_GPU_COLOR_SPACE_SRGB));   /* that is what it is now */
    LNV_CHECK_EQ_U64(f.tb.color_space_calls, 0);

    /* a description from before: the field at the end is not read */
    d.size = (uint32_t)offsetof(LnvGpuSwapchainDesc, color_space);
    d.surface.window = (void *)(uintptr_t)0x4000;
    d.color_space = 9u;
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &d, &other));
    lnv_gpu_swapchain_destroy(other);
    lnv_gpu_swapchain_destroy(sc);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);

    {   /* the two functions of a backend go together */
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvGpuDevice *dev = NULL;
        TestBackend tb;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        tb_init(&tb, false);
        tb_enable_color_spaces(&tb, P3);
        tb.iface.surface_color_spaces = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dev == NULL);
        tb_free(&tb);
        lnv_context_destroy(ctx);
    }
}

/* ---- The pipeline cache (RFC-0060) ---- */

#define PC_MADE 500u
#define PC_ALL (LNV_GPU_PIPELINE_CACHE_HEAD_ + PC_MADE)

static bool fx_init_cache(Fx *f, size_t made)
{
    LnvContextDesc cd = lnv_context_desc_default();
    memset(f, 0, sizeof(*f));
    f->sink = lnv_log_sink_init();
    f->sink.write = capture_log;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    tb_init(&f->tb, false);
    tb_enable_pipeline_cache(&f->tb, made);
    return lnv_gpu_device_create_custom(f->ctx, NULL, &f->tb.iface, &f->tb, &f->dev) == LNV_OK;
}

static void pc_seal(uint8_t *file, size_t size)      /* both checksums, after something has been changed */
{
    uint32_t i, sums[2];
    sums[0] = lnv_crc32c(file + LNV_GPU_PIPELINE_CACHE_HEAD_, size - LNV_GPU_PIPELINE_CACHE_HEAD_);
    for (i = 0u; i < 4u; ++i) file[56u + i] = (uint8_t)(sums[0] >> (8u * i));
    sums[1] = lnv_crc32c(file, 60u);
    for (i = 0u; i < 4u; ++i) file[60u + i] = (uint8_t)(sums[1] >> (8u * i));
}

static void test_pipeline_cache(void)
{
    Fx f;
    Scene s;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    uint8_t file[PC_ALL + 1u], bad[PC_ALL + 1u];
    uint8_t *big;
    size_t len = 9u, i;

    LNV_REQUIRE(fx_init(&f));                         /* a backend without one */
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK_EQ_U64(caps.features & LNV_GPU_FEAT_PIPELINE_CACHE, 0u);
    EXPECT_FAIL(&f, lnv_gpu_device_pipeline_cache_save(f.dev, NULL, 0u, &len), LNV_ERR_UNSUPPORTED, "PIPELINE_CACHE");
    LNV_CHECK_EQ_U64(len, 0u);
    EXPECT_FAIL(&f, lnv_gpu_device_pipeline_cache_load(f.dev, file, sizeof(file)), LNV_ERR_UNSUPPORTED, "PIPELINE_CACHE");
    fx_destroy(&f);

    LNV_REQUIRE(fx_init_cache(&f, PC_MADE));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK((caps.features & LNV_GPU_FEAT_PIPELINE_CACHE) != 0u);
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_save(f.dev, file, PC_ALL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_save(f.dev, NULL, 1u, &len), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_load(f.dev, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_save(f.dev, NULL, 0u, &len));
    LNV_CHECK_EQ_U64(len, PC_ALL);
    file[0] = 0u;
    EXPECT_FAIL(&f, lnv_gpu_device_pipeline_cache_save(f.dev, file, PC_ALL - 1u, &len), LNV_ERR_LIMIT_EXCEEDED, "564 bytes");
    LNV_CHECK(len == PC_ALL && file[0] == 0u);
    file[PC_ALL] = 0x5Au;
    LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_save(f.dev, file, sizeof(file), &len));
    LNV_CHECK(len == PC_ALL && file[PC_ALL] == 0x5Au);

    /* whatever is wrong with it: an error, and the driver is not asked */
    for (i = 0u; i < PC_ALL; ++i) {
        memcpy(bad, file, sizeof(bad));
        bad[i] ^= 0x10u;
        if (lnv_gpu_device_pipeline_cache_load(f.dev, bad, PC_ALL) != LNV_ERR_INVALID_DATA) lnv_test_failf(__FILE__, __LINE__, "byte %u changed", (unsigned)i);
        if (lnv_gpu_device_pipeline_cache_load(f.dev, file, i) != LNV_ERR_INVALID_DATA) lnv_test_failf(__FILE__, __LINE__, "%u bytes of it", (unsigned)i);
    }
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_load(f.dev, file, PC_ALL + 1u), LNV_ERR_INVALID_DATA);
    for (i = 4u; i < 56u; ++i) {                      /* not damaged, but for somebody else */
        const LnvResult want = i < 48u ? LNV_ERR_UNSUPPORTED : LNV_ERR_INVALID_DATA;      /* the last is how long it is */
        memcpy(bad, file, sizeof(bad));
        bad[i] ^= 0x10u;
        pc_seal(bad, PC_ALL);
        if (lnv_gpu_device_pipeline_cache_load(f.dev, bad, PC_ALL) != want) lnv_test_failf(__FILE__, __LINE__, "byte %u changed", (unsigned)i);
    }
    big = (uint8_t *)calloc(1u, LNV_GPU_PIPELINE_CACHE_MAX + 1u);
    LNV_REQUIRE(big != NULL);
    f.tb.made_size = LNV_GPU_PIPELINE_CACHE_MAX;      /* the driver has too much: what fits is kept */
    LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_save(f.dev, big, LNV_GPU_PIPELINE_CACHE_MAX + 1u, &len));
    LNV_CHECK_EQ_U64(len, LNV_GPU_PIPELINE_CACHE_MAX);
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_load(f.dev, big, len + 1u), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_U64(f.tb.cache_sets, 0u);
    LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_load(f.dev, big, len));
    LNV_CHECK_EQ_U64(f.tb.given_size, LNV_GPU_PIPELINE_CACHE_MAX - LNV_GPU_PIPELINE_CACHE_HEAD_);
    free(big);
    f.tb.made_size = PC_MADE;

    f.tb.next_cache_result = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_load(f.dev, file, PC_ALL), LNV_ERR_OUT_OF_MEMORY);
    LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_load(f.dev, file, PC_ALL));
    LNV_CHECK(f.tb.given_size == PC_MADE && f.tb.cache_sets == 3u);
    f.tb.next_cache_result = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_EQ_INT(lnv_gpu_device_pipeline_cache_save(f.dev, file, PC_ALL, &len), LNV_ERR_OUT_OF_MEMORY);

    LNV_REQUIRE(scene_init(&f, &s));                  /* too late to load one, never to save it */
    EXPECT_FAIL(&f, lnv_gpu_device_pipeline_cache_load(f.dev, file, PC_ALL), LNV_ERR_PRECONDITION, "first pipeline");
    LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_save(f.dev, file, PC_ALL, &len));
    LNV_CHECK_EQ_U64(f.tb.cache_sets, 3u);
    f.tb.made_size = 0u;
    EXPECT_FAIL(&f, lnv_gpu_device_pipeline_cache_save(f.dev, NULL, 0u, &len), LNV_ERR_UNSUPPORTED, "nothing to keep");
    LNV_CHECK_EQ_U64(len, 0u);
    fx_destroy(&f);

    LNV_REQUIRE(lnv_context_create(NULL, &f.ctx) == LNV_OK);      /* the three functions of a backend go together */
    for (i = 0u; i < 3u; ++i) {
        tb_init(&f.tb, false);
        tb_enable_pipeline_cache(&f.tb, PC_MADE);
        if (i == 0u) f.tb.iface.pipeline_cache_key = NULL;
        else if (i == 1u) f.tb.iface.pipeline_cache_get = NULL;
        else f.tb.iface.pipeline_cache_set = NULL;
        f.dev = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(f.ctx, NULL, &f.tb.iface, &f.tb, &f.dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(f.dev == NULL);
        tb_free(&f.tb);
    }
    lnv_context_destroy(f.ctx);
}

/* Vulkan only promises to refuse what another driver has made. So its own head is looked at as well, before the driver is asked. */
static void test_pipeline_cache_of_vulkan(void)
{
    uint8_t file[LNV_GPU_PIPELINE_CACHE_HEAD_ + 40u], *d = file + LNV_GPU_PIPELINE_CACHE_HEAD_;
    LnvGpuPipelineCacheKey key;
    const char *why = NULL;
    uint32_t i;
    memset(&key, 0, sizeof(key));
    key.vendor_id = 0x5143u;
    key.device_id = 0x43051401u;
    for (i = 0u; i < 16u; ++i) key.uuid[i] = (uint8_t)(0xA0u + i);
    for (i = 0u; i < 40u; ++i) d[i] = (uint8_t)i;
    for (i = 0u; i < 4u; ++i) {
        d[i] = i == 0u ? 32u : 0u;
        d[4u + i] = i == 0u ? 1u : 0u;
        d[8u + i] = (uint8_t)(key.vendor_id >> (8u * i));
        d[12u + i] = (uint8_t)(key.device_id >> (8u * i));
    }
    memcpy(d + 16, key.uuid, 16u);
    lnv_gpu_pipeline_cache_head_(file, LNV_GPU_BACKEND_VULKAN, &key, d, 40u);
    LNV_CHECK_OK(lnv_gpu_pipeline_cache_check_(file, sizeof(file), LNV_GPU_BACKEND_VULKAN, &key, &why));
    LNV_CHECK(why == NULL);
    LNV_CHECK_EQ_INT(lnv_gpu_pipeline_cache_check_(file, sizeof(file), LNV_GPU_BACKEND_D3D12, &key, &why), LNV_ERR_UNSUPPORTED);
    for (i = 0u; i < 32u; ++i) {
        d[i] ^= 0x40u;
        lnv_gpu_pipeline_cache_head_(file, LNV_GPU_BACKEND_VULKAN, &key, d, 40u);      /* somebody has written it so, checksums and all */
        if (lnv_gpu_pipeline_cache_check_(file, sizeof(file), LNV_GPU_BACKEND_VULKAN, &key, &why) != LNV_ERR_INVALID_DATA) {
            lnv_test_failf(__FILE__, __LINE__, "byte %u of the head of the driver changed", (unsigned)i);
        }
        d[i] ^= 0x40u;
    }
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

/* A backend that can only time whole frames: its frames have a time, all scopes are dropped, and it never sees one. */
static void test_timing_of_frames(void)
{
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    TestBackend tb;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuFrameInfo info;
    LnvGpuFrameTiming ft;
    LnvGpuTimingScope scope;
    LnvGpuCommandBuffer *cmd = NULL;
    uint32_t k;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    tb_init(&tb, false);
    tb_disable_timing(&tb);
    tb.caps.features |= LNV_GPU_FEAT_FRAME_TIMING;       /* says so, and cannot */
    LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev), LNV_ERR_INVALID_ARGUMENT);
    tb_init(&tb, false);
    tb.caps.timestamp_queries = true;                    /* who can time scopes can time frames */
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);
    LNV_CHECK(lnv_gpu_device_caps(dev, &caps) == LNV_OK && (caps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u);
    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    tb_init(&tb, false);
    tb.caps.timestamp_queries = false;
    tb.caps.features |= LNV_GPU_FEAT_FRAME_TIMING;
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_set_timing(dev, true));
    LNV_CHECK_OK(lnv_gpu_begin_frame(dev, &info));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    for (k = 0u; k < 2u * LNV_GPU_MAX_TIMING_SCOPES; ++k) lnv_gpu_cmd_begin_timing(cmd, "deep");
    for (k = 0u; k < 2u * LNV_GPU_MAX_TIMING_SCOPES; ++k) lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_cmd_error(cmd));
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_timing(cmd, "outer");
    lnv_gpu_cmd_begin_timing(cmd, "inner");
    lnv_gpu_cmd_end_timing(cmd);
    lnv_gpu_cmd_end_timing(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    tb_complete(&tb, info.frame);
    LNV_CHECK_OK(lnv_gpu_frame_timing(dev, info.frame, &ft, &scope, 1u));
    LNV_CHECK(ft.gpu_ns > 0u && ft.scope_count == 0u && ft.dropped_scopes == 2u);
    LNV_CHECK(tb.timing_stamps == 0u && tb.timing_bad_calls == 0u && tb.timing_reads == 1u);
    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    lnv_context_destroy(ctx);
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

/* ---- RFC-0022 Part 1 (B-01..B-09) common-layer tests --------------------------------------- */

typedef struct AnyThreadCapsArgs_ {
    const LnvGpuDevice *dev;
    LnvResult caps_res;
    LnvGpuFormatFeatures ff;
    LnvGpuBackend backend;
} AnyThreadCapsArgs_;

static void any_thread_caps_worker_(void *arg)
{
    AnyThreadCapsArgs_ *a = (AnyThreadCapsArgs_ *)arg;
    LnvGpuCaps c = lnv_gpu_caps_init();
    a->caps_res = lnv_gpu_device_caps(a->dev, &c);
    a->backend = c.backend;
    a->ff = lnv_gpu_device_format_features(a->dev, LNV_GPU_FORMAT_RGBA8_UNORM);
}

static void test_rfc0022_caps_size_compat(void)
{
    Fx f;
    LnvGpuCaps caps;
    LnvThread *th = NULL;
    AnyThreadCapsArgs_ args;
    LNV_REQUIRE(fx_init(&f));

    /* NULL / size < LNV_GPU_CAPS_SIZE_1_0: returns INVALID_ARGUMENT and writes 0 bytes */
    memset(&caps, 0xCC, sizeof(caps));
    caps.size = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_device_caps(NULL, &caps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_gpu_device_caps(f.dev, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_gpu_device_caps(f.dev, &caps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(caps.backend, 0xCCCCCCCCu);
    caps.size = LNV_GPU_CAPS_SIZE_1_0 - 1u;
    LNV_CHECK_EQ_INT(lnv_gpu_device_caps(f.dev, &caps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(caps.backend, 0xCCCCCCCCu);

    /* Frozen 1.0 baseline size passes and writes back exact prefix size without touching tail padding */
    memset(&caps, 0x55, sizeof(caps));
    caps.size = LNV_GPU_CAPS_SIZE_1_0;
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK_EQ_U64(caps.size, LNV_GPU_CAPS_SIZE_1_0);
    LNV_CHECK_EQ_U64(caps.backend, LNV_GPU_BACKEND_CUSTOM);
    {
        const uint8_t *raw = (const uint8_t *)&caps;
        size_t k;
        for (k = LNV_GPU_CAPS_SIZE_1_0; k < sizeof(LnvGpuCaps); ++k) {
            LNV_CHECK_EQ_U64(raw[k], 0x55u);
        }
    }

    /* Oversized caller buffer: writes only sizeof(LnvGpuCaps) and leaves trailing 0xAA untouched */
    {
        struct {
            LnvGpuCaps caps;
            uint8_t tail[32];
        } ext;
        size_t k;
        memset(&ext, 0xAA, sizeof(ext));
        ext.caps.size = (uint32_t)sizeof(ext);
        LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &ext.caps));
        LNV_CHECK_EQ_U64(ext.caps.size, (uint32_t)sizeof(LnvGpuCaps));
        LNV_CHECK_EQ_U64(ext.caps.max_uniform_block_size, LNV_GPU_MAX_UNIFORM_SIZE);
        for (k = 0u; k < sizeof(ext.tail); ++k) {
            LNV_CHECK_EQ_U64(ext.tail[k], 0xAAu);
        }
    }

    /* @thread any-thread verification for caps and format_features */
    memset(&args, 0, sizeof(args));
    args.dev = f.dev;
    LNV_REQUIRE(lnv_thread_create(NULL, any_thread_caps_worker_, &args, "caps-any-thread", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_OK(args.caps_res);
    LNV_CHECK_EQ_U64(args.backend, LNV_GPU_BACKEND_CUSTOM);
    LNV_CHECK((args.ff & (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET |
                          LNV_GPU_FORMAT_FEATURE_BLENDABLE)) ==
              (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET |
               LNV_GPU_FORMAT_FEATURE_BLENDABLE));

    fx_destroy(&f);
}

static void test_rfc0022_format_features_and_swapchain_format(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    TestBackend tb;
    LnvGpuTextureDesc td;
    LnvGpuTexture tex = {0};
    LnvGpuShader vs = {0}, fs = {0};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuPipeline pipe = {0};
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc back_desc;
    int dummy = 1;

    LNV_CHECK_EQ_U64(lnv_gpu_device_format_features(NULL, LNV_GPU_FORMAT_RGBA8_UNORM), 0u);
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_format(NULL), LNV_GPU_FORMAT_UNDEFINED);

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    tb_init(&tb, false);
    tb.has_format_features_override = true;
    memset(tb.format_features_table, 0, sizeof(tb.format_features_table));
    tb.format_features_table[LNV_GPU_FORMAT_RGBA8_UNORM] =
        LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
        LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
        LNV_GPU_FORMAT_FEATURE_SWAPCHAIN;
    /* RGBA16_FLOAT: sampled + RT, but NOT blendable */
    tb.format_features_table[LNV_GPU_FORMAT_RGBA16_FLOAT] =
        LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    /* R16_UNORM: neither sampled nor RT */
    tb.format_features_table[LNV_GPU_FORMAT_R16_UNORM] = 0u;
    /* Preferred swapchain format is RGBA8_UNORM (simulating Android Vulkan / GLES 3.0) */
    tb.preferred_swapchain_format = LNV_GPU_FORMAT_RGBA8_UNORM;

    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_UNDEFINED), 0u);
    LNV_CHECK_EQ_U64(lnv_gpu_device_format_features(dev, 999u), 0u);
    LNV_CHECK_EQ_U64(lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_R16_UNORM), 0u);

    /* Texture creation respects device format_features */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 16u;
    td.height = 16u;
    td.format = LNV_GPU_FORMAT_R16_UNORM;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &tex), LNV_ERR_UNSUPPORTED);
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &tex), LNV_ERR_UNSUPPORTED);

    /* Pipeline creation respects device format_features (BLENDABLE gated) */
    {
        LnvGpuShaderDesc sh;
        memset(&sh, 0, sizeof(sh));
        sh.size = (uint32_t)sizeof(sh);
        sh.stage = LNV_GPU_STAGE_VERTEX;
        sh.format = LNV_GPU_SHADER_SPIRV;
        sh.code = tb_spirv_stub;
        sh.code_size = sizeof(tb_spirv_stub);
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sh, &vs) == LNV_OK);
        sh.stage = LNV_GPU_STAGE_FRAGMENT;
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sh, &fs) == LNV_OK);
    }
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA16_FLOAT;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe));
    lnv_gpu_pipeline_destroy(dev, pipe);
    ct.blend.enabled = true;
    ct.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
    ct.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    LNV_CHECK_EQ_INT(lnv_gpu_pipeline_create(dev, &pd, &pipe), LNV_ERR_UNSUPPORTED);

    /* B-02: format == 0 picks device preferred swapchain format (RGBA8_UNORM) */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = &dummy;
    sd.width = 64u;
    sd.height = 64u;
    sd.format = LNV_GPU_FORMAT_UNDEFINED;
    LNV_REQUIRE(lnv_gpu_swapchain_create(dev, &sd, &sc) == LNV_OK);
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_format(sc), LNV_GPU_FORMAT_RGBA8_UNORM);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_texture_desc(dev, back, &back_desc) == LNV_OK);
    LNV_CHECK_EQ_U64(back_desc.format, LNV_GPU_FORMAT_RGBA8_UNORM);
    LNV_REQUIRE(lnv_gpu_swapchain_present(sc) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);

    lnv_gpu_swapchain_destroy(sc);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    lnv_context_destroy(ctx);
}

static void test_rfc0022_feature_gates_and_limits(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    TestBackend tb;
    LnvGpuShader vs = {0}, fs = {0}, sh_bad = {0};
    LnvGpuPipeline pipe = {0};
    LnvGpuColorTarget cts[2];
    LnvGpuPipelineDesc pd;
    LnvGpuSamplerDesc smpd;
    LnvGpuSampler smp = {0};
    LnvGpuTexture rt = {0};
    LnvGpuBuffer vb = {0}, ib = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuBindingDecl ubos[13];
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    tb_init(&tb, false);
    /* Simulate constrained GLES 3.0-like device: no INDEPENDENT_BLEND, no DRAW_BASE_VERTEX,
     * no ANISOTROPY, UBO size 16 KiB, 12 UBO slots */
    tb.caps.features = 0u;
    tb.caps.max_uniform_block_size = 16384u;
    tb.caps.max_uniform_blocks_per_stage = 12u;
    tb.caps.max_sampled_textures_per_stage = 16u;
    tb.caps.max_samplers_per_stage = 16u;
    tb.caps.max_anisotropy = 16u; /* must be normalized to 1 when ANISOTROPY bit is 0 */
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);

    {
        LnvGpuCaps caps = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));
        LNV_CHECK_EQ_U64(caps.max_anisotropy, 1u);
        LNV_CHECK_EQ_U64(caps.max_uniform_block_size, 16384u);
    }

    /* B-09: sampler max_anisotropy silently clamped to 1 without error */
    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)sizeof(smpd);
    smpd.min_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mag_filter = LNV_GPU_FILTER_LINEAR;
    smpd.mip_filter = LNV_GPU_FILTER_LINEAR;
    smpd.max_anisotropy = 16u;
    LNV_CHECK_OK(lnv_gpu_sampler_create(dev, &smpd, &smp));
    LNV_CHECK_EQ_U64(tb.last_sampler_max_anisotropy, 1u);
    lnv_gpu_sampler_destroy(dev, smp);

    /* B-05: shader exceeding max_uniform_block_size or max_uniform_blocks_per_stage fails LIMIT_EXCEEDED */
    {
        LnvGpuShaderDesc sd;
        LnvGpuBindingDecl big_ubo;
        memset(&big_ubo, 0, sizeof(big_ubo));
        big_ubo.group = 0u;
        big_ubo.binding = 0u;
        big_ubo.kind = LNV_GPU_BINDING_UNIFORM_BUFFER;
        big_ubo.min_size = 16385u;
        big_ubo.slot = 0u;
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.stage = LNV_GPU_STAGE_VERTEX;
        sd.format = LNV_GPU_SHADER_SPIRV;
        sd.code = tb_spirv_stub;
        sd.code_size = sizeof(tb_spirv_stub);
        sd.bindings = &big_ubo;
        sd.binding_count = 1u;
        LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &sh_bad), LNV_ERR_LIMIT_EXCEEDED);

        for (i = 0u; i < 13u; ++i) {
            memset(&ubos[i], 0, sizeof(ubos[i]));
            ubos[i].group = 0u;
            ubos[i].binding = i;
            ubos[i].kind = LNV_GPU_BINDING_UNIFORM_BUFFER;
            ubos[i].min_size = 16u;
            ubos[i].slot = i;
        }
        sd.bindings = ubos;
        sd.binding_count = 13u;
        LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &sh_bad), LNV_ERR_LIMIT_EXCEEDED);

        sd.bindings = NULL;
        sd.binding_count = 0u;
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
        sd.stage = LNV_GPU_STAGE_FRAGMENT;
        LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);
    }

    /* B-04: INDEPENDENT_BLEND disabled -> identical targets succeed, differing blend/write_mask fail UNSUPPORTED */
    memset(cts, 0, sizeof(cts));
    cts[0].format = LNV_GPU_FORMAT_RGBA8_UNORM;
    cts[1].format = LNV_GPU_FORMAT_RGBA8_UNORM;
    cts[0].write_mask = 0u; /* 0 = all channels */
    cts[1].write_mask = LNV_GPU_WRITE_R | LNV_GPU_WRITE_G | LNV_GPU_WRITE_B | LNV_GPU_WRITE_A;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.color_targets = cts;
    pd.color_target_count = 2u;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe));
    lnv_gpu_pipeline_destroy(dev, pipe);

    cts[1].write_mask = LNV_GPU_WRITE_R;
    LNV_CHECK_EQ_INT(lnv_gpu_pipeline_create(dev, &pd, &pipe), LNV_ERR_UNSUPPORTED);
    cts[1].write_mask = 0u;
    cts[1].blend.enabled = true;
    LNV_CHECK_EQ_INT(lnv_gpu_pipeline_create(dev, &pd, &pipe), LNV_ERR_UNSUPPORTED);

    /* Single-target pipeline for B-05 push_uniforms & B-06 base_vertex checks */
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(dev, &pd, &pipe) == LNV_OK);
    {
        LnvGpuTextureDesc td;
        LnvGpuBufferDesc bd;
        memset(&td, 0, sizeof(td));
        td.size = (uint32_t)sizeof(td);
        td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        td.width = 16u;
        td.height = 16u;
        td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 64u;
        bd.usage = LNV_GPU_BUFFER_VERTEX;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &vb) == LNV_OK);
        bd.usage = LNV_GPU_BUFFER_INDEX;
        LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &ib) == LNV_OK);
    }

    /* B-06: base_vertex == 0 succeeds, base_vertex != 0 fails UNSUPPORTED */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    att = attachment(rt, 0.0f, 0.0f, 0.0f, 1.0f);
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_index_buffer(cmd, ib, 0u, LNV_GPU_INDEX_U16);
    lnv_gpu_cmd_draw_indexed(cmd, 3u, 1u, 0u, 0, 0u);
    LNV_CHECK_OK(lnv_gpu_cmd_error(cmd));
    lnv_gpu_cmd_draw_indexed(cmd, 3u, 1u, 0u, 2, 0u);
    LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_UNSUPPORTED);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_UNSUPPORTED);

    /* B-05: push_uniforms exceeding 16 KiB fails LIMIT_EXCEEDED */
    {
        static uint8_t big_u[16400];
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, big_u, 16384u);
        LNV_CHECK_OK(lnv_gpu_cmd_error(cmd));
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, big_u, sizeof(big_u));
        LNV_CHECK_EQ_INT(lnv_gpu_cmd_error(cmd), LNV_ERR_LIMIT_EXCEEDED);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_LIMIT_EXCEEDED);
    }
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);

    /* B-09: device_recover may return LNV_ERR_BUSY while resetting and succeed on retry */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(dev));
    tb.next_recreate_result = LNV_ERR_BUSY;
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(dev), LNV_ERR_BUSY);
    LNV_CHECK(lnv_gpu_device_is_lost(dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(dev));
    LNV_CHECK(!lnv_gpu_device_is_lost(dev));

    lnv_gpu_buffer_destroy(dev, ib);
    lnv_gpu_buffer_destroy(dev, vb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_pipeline_destroy(dev, pipe);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    lnv_context_destroy(ctx);
}

typedef struct RecoveryCapsReaderArgs_ {
    const LnvGpuDevice *dev;
    LnvAtomicU32 ready;
    LnvAtomicU32 stop;
    uint64_t iterations;
    uint64_t failures;
    bool lost_at_end;
} RecoveryCapsReaderArgs_;

static void recovery_caps_reader_worker_(void *arg)
{
    RecoveryCapsReaderArgs_ *a = (RecoveryCapsReaderArgs_ *)arg;
    const LnvGpuFormatFeatures ff_a = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    const LnvGpuFormatFeatures ff_b = ff_a | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    uint64_t iters = 0u, fails = 0u;
    lnv_atomic_store_u32(&a->ready, 1u, LNV_ORDER_RELEASE);
    while (lnv_atomic_load_u32(&a->stop, LNV_ORDER_ACQUIRE) == 0u || iters < 64u) {
        LnvGpuCaps c = lnv_gpu_caps_init();
        LnvResult r = lnv_gpu_device_caps(a->dev, &c);
        LnvGpuFormatFeatures ff = lnv_gpu_device_format_features(a->dev, LNV_GPU_FORMAT_RGBA8_UNORM);
        LnvGpuBackend be = lnv_gpu_device_backend(a->dev);
        bool caps_a = (c.max_texture_2d == 4096u && c.max_anisotropy == 4u);
        bool caps_b = (c.max_texture_2d == 8192u && c.max_anisotropy == 8u);
        if (r != LNV_OK || c.size != (uint32_t)sizeof(LnvGpuCaps) || c.backend != LNV_GPU_BACKEND_CUSTOM ||
            be != LNV_GPU_BACKEND_CUSTOM || (!caps_a && !caps_b) || (ff != ff_a && ff != ff_b)) {
            fails++;
        }
        (void)lnv_gpu_device_is_lost(a->dev);                  /* any thread may ask: here the thread checker looks (KI-2402) */
        iters++;
        if ((iters & 15u) == 0u) lnv_thread_yield();
    }
    a->iterations = iters;
    a->lost_at_end = lnv_gpu_device_is_lost(a->dev);
    a->failures = fails;
}

static void test_rfc0022_caps_recovery_concurrent(void)
{
    const LnvGpuFormatFeatures ff_a = LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET;
    const LnvGpuFormatFeatures ff_b = ff_a | LNV_GPU_FORMAT_FEATURE_BLENDABLE;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    TestBackend tb;
    RecoveryCapsReaderArgs_ args;
    LnvThread *th = NULL;
    LnvGpuCaps final_caps;
    uint32_t i;

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    tb_init(&tb, false);
    tb.caps.max_texture_2d = 4096u;
    tb.caps.features |= LNV_GPU_FEATURE_ANISOTROPY;
    tb.caps.max_anisotropy = 4u;
    tb.has_format_features_override = true;
    memset(tb.format_features_table, 0, sizeof(tb.format_features_table));
    tb.format_features_table[LNV_GPU_FORMAT_RGBA8_UNORM] = ff_a;
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);

    memset(&args, 0, sizeof(args));
    args.dev = dev;
    LNV_REQUIRE(lnv_thread_create(NULL, recovery_caps_reader_worker_, &args, "caps-recovery-reader", &th) == LNV_OK);
    while (lnv_atomic_load_u32(&args.ready, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_thread_yield();
    }

    for (i = 1u; i <= 32u; ++i) {
        bool use_b = (i & 1u) != 0u;
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(dev));
        tb.caps.max_texture_2d = use_b ? 8192u : 4096u;
        tb.caps.max_anisotropy = use_b ? 8u : 4u;
        tb.format_features_table[LNV_GPU_FORMAT_RGBA8_UNORM] = use_b ? ff_b : ff_a;
        lnv_thread_yield();
        LNV_CHECK_OK(lnv_gpu_device_recover(dev));
        lnv_thread_yield();
    }

    lnv_atomic_store_u32(&args.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(th);

    LNV_CHECK(args.iterations >= 64u);
    LNV_CHECK_EQ_U64(args.failures, 0u);
    LNV_CHECK(!args.lost_at_end);
    LNV_CHECK_EQ_U64(lnv_gpu_device_generation(dev), 32u);
    final_caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &final_caps));
    LNV_CHECK_EQ_U64(final_caps.max_texture_2d, 4096u);
    LNV_CHECK_EQ_U64(final_caps.max_anisotropy, 4u);
    LNV_CHECK_EQ_U64(lnv_gpu_device_format_features(dev, LNV_GPU_FORMAT_RGBA8_UNORM), ff_a);

    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    lnv_context_destroy(ctx);
}

/* ---- T5-QA-01: GPU common-layer audit regressions (KI-152, KI-160, KI-162, KI-163) -------- */

typedef struct ReentrantLeakLogCtx_ {
    LnvGpuDevice *dev;
    LnvGpuBuffer leaked_buf;
    int reentered;
} ReentrantLeakLogCtx_;

static void reentrant_leak_log_(void *user, const LnvLogRecord *rec)
{
    ReentrantLeakLogCtx_ *c = (ReentrantLeakLogCtx_ *)user;
    if (c->dev != NULL && c->leaked_buf.id != 0u && !c->reentered && rec->message != NULL &&
        strstr(rec->message, "leaked_reenter") != NULL) {
        c->reentered = 1;
        lnv_gpu_buffer_destroy(c->dev, c->leaked_buf);
    }
}

typedef struct ReentrantCollectWrap_ {
    TestBackend tb;
    LnvGpuDevice *dev;
    LnvGpuBuffer second_buf;
    void (*orig_buffer_destroy)(void *self, LnvGpuNative n);
    int reentered;
} ReentrantCollectWrap_;

static void reentrant_buffer_destroy_(void *self, LnvGpuNative n)
{
    ReentrantCollectWrap_ *w = (ReentrantCollectWrap_ *)self;
    if (!w->reentered && w->dev != NULL && w->second_buf.id != 0u) {
        w->reentered = 1;
        /* Push a new entry onto dev->retired while lnv_gpu_collect_ is iterating. */
        lnv_gpu_buffer_destroy(w->dev, w->second_buf);
    }
    w->orig_buffer_destroy(&w->tb, n);
}

static void test_qa_audit_regressions(void)
{
    /* 1. KI-152: swapchain_destroy must wait and release the native swapchain before returning
     * so borrowed window/view handles can be destroyed immediately afterward; in-frame destroy
     * must invalidate open command buffers referencing the swapchain image. */
    {
        Fx f;
        LnvGpuSwapchainDesc sd;
        LnvGpuSwapchain *sc = NULL;
        LnvGpuTexture back = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        uint32_t waits_before;

        LNV_REQUIRE(fx_init(&f));
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
        sd.surface.window = (void *)(uintptr_t)0x1000;
        sd.surface.display = (void *)(uintptr_t)0x2000;
        sd.width = 128;
        sd.height = 128;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        sd.debug_name = "qa-sc";
        LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));

        /* 1a. End frame 1 without waiting; swapchain_destroy must drain and release immediately. */
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        clear_and_submit(&f, back);
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 0u);
        waits_before = f.tb.wait_calls;
        lnv_gpu_swapchain_destroy(sc);
        sc = NULL;
        LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 0u);
        LNV_CHECK(f.tb.wait_calls > waits_before);
        LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0u);

        /* 1b. In-frame destroy between acquire and submit must invalidate the recorded cmd buffer. */
        LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        cmd = frame_cmd(&f);
        att = attachment(back, 0.1f, 0.2f, 0.3f, 1.0f);
        begin_pass(cmd, &att);
        lnv_gpu_cmd_end_render_pass(cmd);
        lnv_gpu_swapchain_destroy(sc);
        sc = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_STALE_HANDLE);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_EQ_U64(f.tb.live[LNV_GPU_OBJECT_SWAPCHAIN], 0u);
        LNV_CHECK_EQ_U64(f.tb.use_after_free + f.tb.double_destroys, 0u);
        fx_destroy(&f);
    }

    /* 2. KI-160: failed lnv_gpu_submit must preserve device->pending and not inflate counters. */
    {
        Fx f;
        Scene s;
        LnvGpuBuffer dst, rb;
        LnvGpuCommandBuffer *cmd;
        LnvDiagSample samples[16];
        size_t n, i;
        uint64_t draws = 0, submits = 0;
        unsigned char payload[16];
        unsigned char got[16];

        LNV_REQUIRE(fx_init(&f));
        LNV_REQUIRE(scene_init(&f, &s));
        dst = mk_buffer(&f, 16, LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_GPU, "dst");
        rb = mk_buffer(&f, 16, LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "rb");
        for (i = 0; i < sizeof(payload); ++i) payload[i] = (unsigned char)(0x40u + i);

        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, dst, 0, payload, sizeof(payload)));
        cmd = frame_cmd(&f);
        record_draw(&f, &s, cmd);
        f.tb.next_execute_result = LNV_ERR_PRECONDITION;
        LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_PRECONDITION);

        /* Counters must remain 0 after failed submit. */
        n = lnv_diag_snapshot(f.ctx, samples, 16);
        for (i = 0; i < n && i < 16; ++i) {
            if (strcmp(samples[i].name, "gpu.draw_calls") == 0) draws = samples[i].value;
            if (strcmp(samples[i].name, "gpu.submits") == 0) submits = samples[i].value;
        }
        LNV_CHECK_EQ_U64(submits, 0u);
        LNV_CHECK_EQ_U64(draws, 0u);

        /* Retry submit: pending buffer_update must still run before copy to readback. */
        cmd = frame_cmd(&f);
        lnv_gpu_cmd_copy_buffer(cmd, dst, 0, rb, 0, sizeof(payload));
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        memset(got, 0, sizeof(got));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0, got, sizeof(got)));
        LNV_CHECK(memcmp(got, payload, sizeof(payload)) == 0);

        lnv_gpu_buffer_destroy(f.dev, dst);
        lnv_gpu_buffer_destroy(f.dev, rb);
        scene_destroy(&f, &s);
        fx_destroy(&f);
    }

    /* 3. KI-162: lnv_gpu_swapchain_resize must fail with PRECONDITION anywhere inside a frame. */
    {
        Fx f;
        LnvGpuSwapchainDesc sd;
        LnvGpuSwapchain *sc = NULL;
        LnvGpuTexture back = {0};

        LNV_REQUIRE(fx_init(&f));
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
        sd.surface.window = (void *)(uintptr_t)0x1000;
        sd.surface.display = (void *)(uintptr_t)0x2000;
        sd.width = 200;
        sd.height = 100;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        sd.debug_name = "qa-resize";
        LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));

        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        /* Before acquire inside a frame: must fail. */
        EXPECT_FAIL(&f, lnv_gpu_swapchain_resize(sc, 320, 240), LNV_ERR_PRECONDITION, "inside a frame");
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        clear_and_submit(&f, back);
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        /* After present, still inside a frame: must fail. */
        EXPECT_FAIL(&f, lnv_gpu_swapchain_resize(sc, 320, 240), LNV_ERR_PRECONDITION, "inside a frame");
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        /* Outside frame: succeeds. */
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 320, 240));
        lnv_gpu_swapchain_destroy(sc);
        fx_destroy(&f);
    }

    /* 4a. KI-163: re-entrant destroy from leak log callback must not double-destroy native. */
    {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvLogSink sink = lnv_log_sink_init();
        ReentrantLeakLogCtx_ lctx;
        LnvContext *ctx = NULL;
        TestBackend tb;
        LnvGpuDevice *dev = NULL;
        LnvGpuBufferDesc bd;

        memset(&lctx, 0, sizeof(lctx));
        sink.write = reentrant_leak_log_;
        sink.user = &lctx;
        sink.min_level = LNV_LOG_WARN;
        cd.log = &sink;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        tb_init(&tb, false);
        LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);
        lctx.dev = dev;

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 64;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.debug_name = "leaked_reenter";
        LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &lctx.leaked_buf));

        /* Intentionally leak lctx.leaked_buf: log callback re-enters lnv_gpu_buffer_destroy. */
        lnv_gpu_device_destroy(dev);
        LNV_CHECK_EQ_INT(lctx.reentered, 1);
        LNV_CHECK_EQ_U64(tb.double_destroys, 0u);
        LNV_CHECK_EQ_U64(tb.live[LNV_GPU_OBJECT_BUFFER], 0u);
        tb_free(&tb);
        lnv_context_destroy(ctx);
    }

    /* 4b. KI-163: re-entrant retire during lnv_gpu_collect_ must not lose newly retired objects. */
    {
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        ReentrantCollectWrap_ w;
        LnvGpuBufferDesc bd;
        LnvGpuBuffer b1 = {0}, b2 = {0};

        memset(&w, 0, sizeof(w));
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        tb_init(&w.tb, false);
        w.orig_buffer_destroy = w.tb.iface.buffer_destroy;
        w.tb.iface.buffer_destroy = reentrant_buffer_destroy_;
        LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &w.tb.iface, &w, &w.dev) == LNV_OK);

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = 32;
        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_GPU;
        bd.debug_name = "b1";
        LNV_CHECK_OK(lnv_gpu_buffer_create(w.dev, &bd, NULL, &b1));
        bd.debug_name = "b2";
        LNV_CHECK_OK(lnv_gpu_buffer_create(w.dev, &bd, NULL, &b2));
        w.second_buf = b2;

        /* Frame 1: retire b1 while frame 1 is still in flight; also open/end frame 2 so
         * last_ended == 2 while completed == 1 when frame 3 collects b1. */
        LNV_CHECK_OK(lnv_gpu_begin_frame(w.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(w.dev));
        lnv_gpu_buffer_destroy(w.dev, b1);
        LNV_CHECK_OK(lnv_gpu_begin_frame(w.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(w.dev));

        /* Complete frame 1 only, then open frame 3: lnv_gpu_collect_ releases b1, whose destroy
         * hook retires b2 onto dev->retired for frame 2 (> completed == 1). */
        tb_complete(&w.tb, 1);
        LNV_CHECK_OK(lnv_gpu_begin_frame(w.dev, NULL));
        LNV_CHECK_EQ_INT(w.reentered, 1);
        LNV_CHECK_OK(lnv_gpu_end_frame(w.dev));

        /* Complete frames 2 & 3; frame 4 begin_frame must collect b2 (not lost by retired clear!). */
        tb_complete(&w.tb, 3);
        LNV_CHECK_OK(lnv_gpu_begin_frame(w.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_end_frame(w.dev));
        LNV_CHECK_EQ_U64(w.tb.live[LNV_GPU_OBJECT_BUFFER], 0u);
        LNV_CHECK_EQ_U64(w.tb.double_destroys, 0u);

        lnv_gpu_device_destroy(w.dev);
        tb_free(&w.tb);
        lnv_context_destroy(ctx);
    }
}

/* RFC-0022 Part 2: validation of RenderPassDesc::size, depth/stencil, MSAA + resolve,
 * CUBE / CUBE_ARRAY / 2D_ARRAY RT, comparison samplers, stencil reference, and copy_texture. */
static void test_rfc0022_part2_validation(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    TestBackend tb;
    LnvGpuDevice *dev = NULL;
    LnvGpuShader vs = {0}, fs = {0}, fs_cube = {0};
    LnvGpuShaderDesc sd;
    LnvGpuTextureDesc td;
    LnvGpuTexture color = {0}, color_msaa = {0}, color_u32_msaa = {0}, color_u32_1x = {0};
    LnvGpuTexture depth_only = {0}, depth_stencil = {0}, depth_msaa = {0};
    LnvGpuTexture cube = {0}, cube_arr = {0}, tex_copy_a = {0}, tex_copy_b = {0};
    LnvGpuSampler smp = {0};
    LnvGpuSamplerDesc smpd;
    LnvGpuPipeline pipe_depth_only = {0}, pipe_ro_ok = {0}, pipe_ro_write = {0}, pipe_msaa = {0}, pipe_cube = {0};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuDepthStencilState dss;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuDepthStencilAttachment da;
    LnvGpuRenderPassDesc rp;
    LnvGpuTextureRegion r1, r2;
    LnvGpuBindGroupEntry bge[2];
    LnvGpuBindGroupDesc bgd;
    LnvGpuBindingDecl fs_b[2] = {{1, 0, LNV_GPU_BINDING_TEXTURE, 0, 0}, {1, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}};
    LnvGpuBindingDecl cube_b[2] = {{1, 0, LNV_GPU_BINDING_TEXTURE_CUBE, 0, 0}, {1, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}};
    unsigned char px[16 * 4];

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    tb_init(&tb, false);
    tb.caps.max_msaa_samples = 4u;
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, NULL, &tb.iface, &tb, &dev) == LNV_OK);

    /* Sampler comparison op + backward-compatible size before `compare`. */
    memset(&smpd, 0, sizeof(smpd));
    smpd.size = (uint32_t)offsetof(LnvGpuSamplerDesc, compare);
    smpd.compare = 99u; /* outside size: must not be read */
    LNV_CHECK_OK(lnv_gpu_sampler_create(dev, &smpd, &smp));
    LNV_CHECK_EQ_U64(tb.last_sampler_compare, LNV_GPU_COMPARE_NONE);
    lnv_gpu_sampler_destroy(dev, smp);

    smpd.size = (uint32_t)sizeof(smpd);
    smpd.compare = 99u;
    LNV_CHECK_EQ_INT(lnv_gpu_sampler_create(dev, &smpd, &smp), LNV_ERR_INVALID_ARGUMENT);
    smpd.compare = LNV_GPU_COMPARE_LESS_EQUAL;
    LNV_CHECK_OK(lnv_gpu_sampler_create(dev, &smpd, &smp));
    LNV_CHECK_EQ_U64(tb.last_sampler_compare, LNV_GPU_COMPARE_LESS_EQUAL);

    /* Shaders */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.stage = LNV_GPU_STAGE_VERTEX;
    sd.format = LNV_GPU_SHADER_SPIRV;
    sd.code = tb_spirv_stub;
    sd.code_size = sizeof(tb_spirv_stub);
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &vs) == LNV_OK);
    sd.stage = LNV_GPU_STAGE_FRAGMENT;
    sd.bindings = fs_b;
    sd.binding_count = 2u;
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs) == LNV_OK);
    sd.bindings = cube_b;
    sd.binding_count = 2u;
    LNV_REQUIRE(lnv_gpu_shader_create(dev, &sd, &fs_cube) == LNV_OK);

    /* Depth, MSAA, CUBE, CUBE_ARRAY texture validation */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 16u;
    td.height = 16u;
    td.format = LNV_GPU_FORMAT_D32_FLOAT;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &depth_only), LNV_ERR_INVALID_ARGUMENT);
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL | LNV_GPU_TEXTURE_SAMPLED;
    {
        LnvGpuTextureData init_d = {px, 64u};
        LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, &init_d, &depth_only), LNV_ERR_INVALID_ARGUMENT);
    }
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &depth_only));

    td.format = LNV_GPU_FORMAT_D24_UNORM_S8_UINT;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &depth_stencil));

    td.format = LNV_GPU_FORMAT_D32_FLOAT;
    td.usage = LNV_GPU_TEXTURE_DEPTH_STENCIL;
    td.sample_count = 4u;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &depth_msaa));

    /* Invalid MSAA combinations */
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    td.sample_count = 3u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &color_msaa), LNV_ERR_INVALID_ARGUMENT);
    td.sample_count = 8u; /* exceeds max_msaa_samples = 4 */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &color_msaa), LNV_ERR_UNSUPPORTED);
    td.sample_count = 4u;
    td.mip_levels = 2u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &color_msaa), LNV_ERR_INVALID_ARGUMENT);
    td.mip_levels = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &color_msaa), LNV_ERR_INVALID_ARGUMENT);
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &color_msaa));

    td.format = LNV_GPU_FORMAT_R32_UINT;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &color_u32_msaa));
    td.sample_count = 1u;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &color_u32_1x));

    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &color));

    /* CUBE & CUBE_ARRAY */
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE;
    td.width = 16u;
    td.height = 8u; /* non-square */
    td.array_layers = 6u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &cube), LNV_ERR_INVALID_ARGUMENT);
    td.height = 16u;
    td.array_layers = 4u; /* must be 0 or 6 */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &cube), LNV_ERR_INVALID_ARGUMENT);
    td.array_layers = 0u; /* normalizes to 6 */
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &cube));
    {
        LnvGpuTextureDesc got;
        LNV_CHECK_OK(lnv_gpu_texture_desc(dev, cube, &got));
        LNV_CHECK_EQ_U64(got.array_layers, 6u);
    }
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_CUBE_ARRAY;
    td.array_layers = 7u; /* not multiple of 6 */
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &cube_arr), LNV_ERR_INVALID_ARGUMENT);
    td.array_layers = 12u;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &cube_arr));

    /* Copy textures (4x4 RGBA8) */
    memset(px, 0x5Au, sizeof(px));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 4u;
    td.height = 4u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
    {
        LnvGpuTextureData init_d = {px, 16u};
        LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, &init_d, &tex_copy_a));
    }
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &tex_copy_b));

    /* Pipelines: depth-only, stencil-on-depth-only rejection, read-only depth, MSAA, cube */
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&dss, 0, sizeof(dss));
    dss.format = LNV_GPU_FORMAT_D32_FLOAT;
    dss.depth_test = true;
    dss.depth_write = true;
    dss.stencil_test = true; /* illegal on depth-only D32_FLOAT */
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.color_target_count = 0u;
    pd.depth_stencil = &dss;
    LNV_CHECK_EQ_INT(lnv_gpu_pipeline_create(dev, &pd, &pipe_depth_only), LNV_ERR_INVALID_ARGUMENT);

    dss.stencil_test = false;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe_depth_only));

    /* Null fragment_shader with color targets is rejected */
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_CHECK_EQ_INT(lnv_gpu_pipeline_create(dev, &pd, &pipe_ro_write), LNV_ERR_INVALID_ARGUMENT);

    pd.fragment_shader = fs;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe_ro_write));
    dss.depth_write = false;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe_ro_ok));

    pd.sample_count = 4u;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe_msaa));

    pd.sample_count = 1u;
    pd.depth_stencil = NULL;
    pd.fragment_shader = fs_cube;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &pipe_cube));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);

    /* RenderPassDesc::size checks (0, too small, forward-compat larger) */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = color;
    memset(&rp, 0, sizeof(rp));
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    rp.size = LNV_GPU_RENDER_PASS_DESC_SIZE_1_0 - 4u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    rp = lnv_gpu_render_pass_desc_default();
    rp.size = (uint32_t)sizeof(rp) + 16u; /* forward-compat larger size accepted */
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_stencil_reference(cmd, 0x3Cu);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_EQ_U64(tb.last_stencil_ref, 0x3Cu);

    /* set_stencil_reference outside pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_set_stencil_reference(cmd, 1u);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* Depth-only pass + depth-only pipeline succeeds */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&da, 0, sizeof(da));
    da.texture = depth_only;
    da.depth_load = LNV_GPU_LOAD_CLEAR;
    da.clear_depth = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.depth_stencil = &da;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_depth_only);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));

    /* depth_read_only + LOAD_CLEAR -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    da.depth_read_only = true;
    da.depth_load = LNV_GPU_LOAD_CLEAR;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* depth_read_only + depth_write pipeline -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    da.depth_load = LNV_GPU_LOAD_LOAD;
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_ro_write);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* depth_read_only + depth_write==false + sampling same depth texture -> OK! */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_ro_ok);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = depth_only;
    bge[1].binding = 1u;
    bge[1].sampler = smp;
    bgd.entries = bge;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));

    /* Writable depth attachment sampled in same pass -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    da.depth_read_only = false;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* MSAA resolve: valid RGBA8 succeeds, integer R32_UINT rejected UNSUPPORTED */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = color_msaa;
    ca.resolve_texture = color;
    memset(&da, 0, sizeof(da));
    da.texture = depth_msaa;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    rp.depth_stencil = &da;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_msaa);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    ca.texture = color_u32_msaa;
    ca.resolve_texture = color_u32_1x;
    rp.depth_stencil = NULL;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_UNSUPPORTED);

    /* Dimension binding check: binding 2D texture to TEXTURE_CUBE fails, binding CUBE succeeds */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = color;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_cube);
    bge[0].texture = tex_copy_a; /* 2D != CUBE */
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe_cube);
    bge[0].texture = cube;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));

    /* cmd_copy_texture: overlapping self-copy rejected; non-overlapping self-copy & cross-texture copy succeed */
    memset(&r1, 0, sizeof(r1));
    r1.width = 2u;
    r1.height = 2u;
    memset(&r2, 0, sizeof(r2));
    r2.x = 1u;
    r2.y = 1u;
    r2.width = 2u;
    r2.height = 2u;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture(cmd, tex_copy_a, &r1, tex_copy_a, &r2);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture(cmd, tex_copy_a, NULL, tex_copy_b, NULL);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    r2.x = 2u;
    r2.y = 2u;
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_texture(cmd, tex_copy_a, &r1, tex_copy_a, &r2);
    lnv_gpu_cmd_copy_texture(cmd, tex_copy_a, &r1, tex_copy_b, &r1);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_EQ_U64(tb.copy_textures, 2u);

    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    lnv_gpu_pipeline_destroy(dev, pipe_cube);
    lnv_gpu_pipeline_destroy(dev, pipe_msaa);
    lnv_gpu_pipeline_destroy(dev, pipe_ro_ok);
    lnv_gpu_pipeline_destroy(dev, pipe_ro_write);
    lnv_gpu_pipeline_destroy(dev, pipe_depth_only);
    lnv_gpu_texture_destroy(dev, tex_copy_b);
    lnv_gpu_texture_destroy(dev, tex_copy_a);
    lnv_gpu_texture_destroy(dev, cube_arr);
    lnv_gpu_texture_destroy(dev, cube);
    lnv_gpu_texture_destroy(dev, color);
    lnv_gpu_texture_destroy(dev, color_u32_1x);
    lnv_gpu_texture_destroy(dev, color_u32_msaa);
    lnv_gpu_texture_destroy(dev, color_msaa);
    lnv_gpu_texture_destroy(dev, depth_msaa);
    lnv_gpu_texture_destroy(dev, depth_stencil);
    lnv_gpu_texture_destroy(dev, depth_only);
    lnv_gpu_shader_destroy(dev, fs_cube);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    lnv_context_destroy(ctx);
}

/* RFC-0022 Part 3: compute pipelines, storage buffers/textures, indirect draw/dispatch validation,
 * capability gates, compute-pass state machine, RW/RO hazard rejection, steady-state 0-alloc,
 * and recovery with live compute pipelines. */
static void test_rfc0022_part3_validation(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    TestBackend tb;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuBindingDecl cs_b[4];
    LnvGpuBindingDecl vs_ro_b[1];
    LnvGpuShaderDesc sd;
    LnvGpuComputePipelineDesc cpd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuBufferDesc bd;
    LnvGpuTextureDesc td;
    LnvGpuShader vs = {0}, fs = {0}, vs_ro = {0}, cs = {0}, cs_arr = {0};
    LnvGpuPipeline gpipe = {0};
    LnvGpuComputePipeline cpipe = {0}, cpipe_arr = {0};
    LnvGpuBuffer sbuf_a = {0}, sbuf_b = {0}, ibuf = {0}, plain_buf = {0}, idx_buf = {0};
    LnvGpuTexture rtex = {0}, stex = {0}, stex_arr = {0}, plain_tex = {0};
    LnvGpuSampler smp = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuBindGroupEntry bge[4];
    LnvGpuBindGroupDesc bgd;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvTrackingAllocator tr;
    LnvAllocStats st_before = {0}, st_after = {0};
    int frame_i;

    /* 1. Capability gates: disable each Part 3 feature bit and confirm UNSUPPORTED. */
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    tb_init(&tb, false);
    tb.caps.features &= ~(LNV_GPU_FEATURE_COMPUTE | LNV_GPU_FEATURE_STORAGE_BUFFERS |
                          LNV_GPU_FEATURE_STORAGE_TEXTURES | LNV_GPU_FEATURE_INDIRECT_DRAW |
                          LNV_GPU_FEATURE_VERTEX_STORAGE_BUFFERS);
    tb.caps.storage_offset_alignment = 0u;
    tb.caps.max_storage_buffers_per_stage = 0u;
    tb.caps.max_storage_textures_per_stage = 0u;
    memset(tb.caps.max_compute_workgroup_size, 0, sizeof(tb.caps.max_compute_workgroup_size));
    tb.caps.max_compute_workgroup_invocations = 0u;
    memset(tb.caps.max_compute_workgroups, 0, sizeof(tb.caps.max_compute_workgroups));
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, &dd, &tb.iface, &tb, &dev) == LNV_OK);

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.stage = LNV_GPU_STAGE_COMPUTE;
    sd.format = LNV_GPU_SHADER_SPIRV;
    sd.code = tb_spirv_stub;
    sd.code_size = sizeof(tb_spirv_stub);
    sd.workgroup_size[0] = 4u;
    sd.workgroup_size[1] = 1u;
    sd.workgroup_size[2] = 1u;
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &cs), LNV_ERR_UNSUPPORTED);

    memset(&vs_ro_b, 0, sizeof(vs_ro_b));
    vs_ro_b[0].group = 0u;
    vs_ro_b[0].binding = 0u;
    vs_ro_b[0].kind = LNV_GPU_BINDING_STORAGE_BUFFER_RO;
    sd.stage = LNV_GPU_STAGE_VERTEX;
    memset(sd.workgroup_size, 0, sizeof(sd.workgroup_size));
    sd.bindings = vs_ro_b;
    sd.binding_count = 1u;
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &vs_ro), LNV_ERR_UNSUPPORTED);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 64u;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.usage = LNV_GPU_BUFFER_STORAGE;
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_create(dev, &bd, NULL, &sbuf_a), LNV_ERR_UNSUPPORTED);
    bd.usage = LNV_GPU_BUFFER_INDIRECT;
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_create(dev, &bd, NULL, &ibuf), LNV_ERR_UNSUPPORTED);

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u;
    td.height = 16u;
    td.usage = LNV_GPU_TEXTURE_STORAGE;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &stex), LNV_ERR_UNSUPPORTED);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_UNSUPPORTED);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);

    lnv_gpu_device_destroy(dev);
    dev = NULL;
    tb_free(&tb);
    lnv_context_destroy(ctx);
    ctx = NULL;

    /* 2. Full-feature validation + steady-state 0-alloc + recovery. */
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd = lnv_context_desc_default();
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    tb_init(&tb, false);
    tb.caps.max_msaa_samples = 4u;
    LNV_REQUIRE(lnv_gpu_device_create_custom(ctx, &dd, &tb.iface, &tb, &dev) == LNV_OK);

    /* Shader validation: workgroup_size 0 / overflow, write-only flag, stage restrictions */
    memset(cs_b, 0, sizeof(cs_b));
    cs_b[0].group = 0u;
    cs_b[0].binding = 0u;
    cs_b[0].kind = LNV_GPU_BINDING_STORAGE_BUFFER_RO;
    cs_b[0].slot = 0u;
    cs_b[1].group = 0u;
    cs_b[1].binding = 1u;
    cs_b[1].kind = LNV_GPU_BINDING_STORAGE_BUFFER_RW;
    cs_b[1].slot = 0u;
    cs_b[2].group = 1u;
    cs_b[2].binding = 0u;
    cs_b[2].kind = LNV_GPU_BINDING_STORAGE_TEXTURE;
    cs_b[2].slot = 1u;
    cs_b[3].group = 1u;
    cs_b[3].binding = 1u;
    cs_b[3].kind = LNV_GPU_BINDING_TEXTURE;
    cs_b[3].slot = 1u;

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.stage = LNV_GPU_STAGE_COMPUTE;
    sd.format = LNV_GPU_SHADER_SPIRV;
    sd.code = tb_spirv_stub;
    sd.code_size = sizeof(tb_spirv_stub);
    sd.bindings = cs_b;
    sd.binding_count = 4u;
    /* workgroup_size 0 -> INVALID_ARGUMENT */
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &cs), LNV_ERR_INVALID_ARGUMENT);
    /* workgroup_size exceeding invocations -> LIMIT_EXCEEDED */
    sd.workgroup_size[0] = 64u;
    sd.workgroup_size[1] = 64u;
    sd.workgroup_size[2] = 1u;
    sd.flags = LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY;
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &cs), LNV_ERR_LIMIT_EXCEEDED);
    /* STORAGE_TEXTURE without WRITE_ONLY flag -> UNSUPPORTED (Rev-OQ-3) */
    sd.workgroup_size[0] = 4u;
    sd.workgroup_size[1] = 4u;
    sd.workgroup_size[2] = 1u;
    sd.flags = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &cs), LNV_ERR_UNSUPPORTED);
    /* Valid compute shader */
    sd.flags = LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY;
    LNV_CHECK_OK(lnv_gpu_shader_create(dev, &sd, &cs));

    /* Compute shader with STORAGE_TEXTURE_ARRAY (KI-247: also rejected without WRITE_ONLY flag) */
    cs_b[2].kind = LNV_GPU_BINDING_STORAGE_TEXTURE_ARRAY;
    sd.binding_count = 3u;
    sd.flags = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &cs_arr), LNV_ERR_UNSUPPORTED);
    sd.flags = LNV_GPU_SHADER_FLAG_STORAGE_TEXTURES_WRITE_ONLY;
    LNV_CHECK_OK(lnv_gpu_shader_create(dev, &sd, &cs_arr));

    /* UAV binding in VS or FS is rejected */
    sd.stage = LNV_GPU_STAGE_FRAGMENT;
    sd.bindings = &cs_b[1]; /* STORAGE_BUFFER_RW */
    sd.binding_count = 1u;
    sd.flags = 0u;
    memset(sd.workgroup_size, 0, sizeof(sd.workgroup_size));
    LNV_CHECK_EQ_INT(lnv_gpu_shader_create(dev, &sd, &fs), LNV_ERR_INVALID_ARGUMENT);

    /* Plain VS/FS and VS with STORAGE_BUFFER_RO */
    sd.stage = LNV_GPU_STAGE_VERTEX;
    sd.bindings = NULL;
    sd.binding_count = 0u;
    LNV_CHECK_OK(lnv_gpu_shader_create(dev, &sd, &vs));
    sd.bindings = vs_ro_b;
    sd.binding_count = 1u;
    LNV_CHECK_OK(lnv_gpu_shader_create(dev, &sd, &vs_ro));
    sd.stage = LNV_GPU_STAGE_FRAGMENT;
    sd.bindings = NULL;
    sd.binding_count = 0u;
    LNV_CHECK_OK(lnv_gpu_shader_create(dev, &sd, &fs));

    /* Compute pipeline desc size check & non-compute shader rejection */
    cpd = lnv_gpu_compute_pipeline_desc_default();
    cpd.size = LNV_GPU_COMPUTE_PIPELINE_DESC_SIZE_1_0 - 4u;
    cpd.compute_shader = cs;
    LNV_CHECK_EQ_INT(lnv_gpu_compute_pipeline_create(dev, &cpd, &cpipe), LNV_ERR_INVALID_ARGUMENT);
    cpd = lnv_gpu_compute_pipeline_desc_default();
    cpd.compute_shader = vs;
    LNV_CHECK_EQ_INT(lnv_gpu_compute_pipeline_create(dev, &cpd, &cpipe), LNV_ERR_INVALID_ARGUMENT);
    cpd.compute_shader = cs;
    cpd.debug_name = "test-cpipe";
    LNV_CHECK_OK(lnv_gpu_compute_pipeline_create(dev, &cpd, &cpipe));
    cpd.compute_shader = cs_arr;
    LNV_CHECK_OK(lnv_gpu_compute_pipeline_create(dev, &cpd, &cpipe_arr));

    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = vs;
    pd.fragment_shader = fs;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_CHECK_OK(lnv_gpu_pipeline_create(dev, &pd, &gpipe));

    /* Storage textures: reject sRGB, depth, MSAA; accept RGBA8 2D (2 mips) and 2D_ARRAY */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.width = 16u;
    td.height = 16u;
    td.usage = LNV_GPU_TEXTURE_STORAGE;
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM_SRGB;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &stex), LNV_ERR_UNSUPPORTED);
    td.format = LNV_GPU_FORMAT_D32_FLOAT;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &stex), LNV_ERR_INVALID_ARGUMENT);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.sample_count = 4u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_create(dev, &td, NULL, &stex), LNV_ERR_INVALID_ARGUMENT);

    td.sample_count = 1u;
    td.mip_levels = 2u;
    td.usage = LNV_GPU_TEXTURE_STORAGE | LNV_GPU_TEXTURE_SAMPLED;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &stex));
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = 2u;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &stex_arr));
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D;
    td.array_layers = 1u;
    td.mip_levels = 1u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &plain_tex));
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_CHECK_OK(lnv_gpu_texture_create(dev, &td, NULL, &rtex));

    {
        LnvGpuSamplerDesc smpd;
        memset(&smpd, 0, sizeof(smpd));
        smpd.size = (uint32_t)sizeof(smpd);
        LNV_CHECK_OK(lnv_gpu_sampler_create(dev, &smpd, &smp));
    }

    /* Buffers */
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 128u;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &sbuf_a));
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &sbuf_b));
    bd.usage = LNV_GPU_BUFFER_STORAGE | LNV_GPU_BUFFER_INDIRECT;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &ibuf));
    bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &plain_buf));
    bd.usage = LNV_GPU_BUFFER_INDEX;
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &idx_buf));

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);

    /* Pass-boundary preconditions */
    memset(&ca, 0, sizeof(ca));
    ca.texture = rtex;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;

    /* begin_compute_pass inside render pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* nested begin_compute_pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* end_compute_pass outside compute pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* unclosed compute pass on submit -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* copy inside compute pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_copy_buffer(cmd, plain_buf, 0u, sbuf_a, 0u, 16u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* draw inside compute pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* dispatch outside compute pass -> PRECONDITION */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_PRECONDITION);

    /* RW+RO same buffer hazard in single dispatch -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].buffer = sbuf_a;
    bge[1].binding = 1u;
    bge[1].buffer = sbuf_a; /* same buffer as RO! */
    bgd.entries = bge;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = stex;
    bge[1].binding = 1u;
    bge[1].texture = plain_tex;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* RW+RO same texture hazard in single dispatch -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].buffer = sbuf_a;
    bge[1].binding = 1u;
    bge[1].buffer = sbuf_b;
    bgd.entries = bge;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = stex;
    bge[1].binding = 1u;
    bge[1].texture = stex; /* same texture as STORAGE_TEXTURE! */
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* STORAGE_TEXTURE out-of-range mip_level -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].buffer = sbuf_a;
    bge[1].binding = 1u;
    bge[1].buffer = sbuf_b;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = stex;
    bge[0].mip_level = 2u; /* stex has only 2 mips (0, 1) */
    bge[1].binding = 1u;
    bge[1].texture = plain_tex;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* STORAGE_TEXTURE_ARRAY bound to 2D texture -> INVALID_ARGUMENT */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_arr);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].buffer = sbuf_a;
    bge[1].binding = 1u;
    bge[1].buffer = sbuf_b;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = stex; /* 2D != 2D_ARRAY */
    bgd.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 1u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    /* Indirect buffer validation: missing INDIRECT usage, misaligned offset, out of bounds */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, gpipe);
    lnv_gpu_cmd_draw_indirect(cmd, plain_buf, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, gpipe);
    lnv_gpu_cmd_draw_indirect(cmd, ibuf, 2u); /* not 4-byte aligned */
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, gpipe);
    lnv_gpu_cmd_draw_indirect(cmd, ibuf, 120u); /* 120 + 16 > 128 */
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(dev, cmd), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    /* 3. Valid compute + indirect + render passes across frames (verifies steady-state 0 allocations). */
    for (frame_i = 0; frame_i < 6; ++frame_i) {
        if (frame_i == 4) lnv_tracking_allocator_stats(&tr, &st_before);
        LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_begin_compute_pass(cmd);
        lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0u;
        bge[0].buffer = sbuf_a;
        bge[1].binding = 1u;
        bge[1].buffer = sbuf_b;
        bgd.entries = bge;
        bgd.entry_count = 2u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        memset(bge, 0, sizeof(bge));
        bge[0].binding = 0u;
        bge[0].texture = stex;
        bge[0].mip_level = 1u;
        bge[1].binding = 1u;
        bge[1].texture = plain_tex;
        lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
        lnv_gpu_cmd_dispatch(cmd, 2u, 2u, 1u);
        lnv_gpu_cmd_dispatch_indirect(cmd, ibuf, 64u);
        lnv_gpu_cmd_end_compute_pass(cmd);

        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, gpipe);
        lnv_gpu_cmd_set_index_buffer(cmd, idx_buf, 0u, LNV_GPU_INDEX_U16);
        lnv_gpu_cmd_draw_indirect(cmd, ibuf, 0u);
        lnv_gpu_cmd_draw_indexed_indirect(cmd, ibuf, 32u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        tb_complete(&tb, (uint64_t)(frame_i + 2));
    }
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK_EQ_U64(st_after.total_count, st_before.total_count);
    LNV_CHECK_EQ_U64(tb.dispatches, 12u);
    LNV_CHECK_EQ_U64(tb.indirect_dispatches, 6u);
    LNV_CHECK_EQ_U64(tb.indirect_draws, 12u);
    LNV_CHECK_EQ_U64(tb.use_after_free, 0u);

    /* 4. Simulated device loss & recovery with live compute pipeline and storage resources. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(dev));
    LNV_CHECK_EQ_U64(tb.released_with_live, 0u);
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_begin_compute_pass(cmd);
    lnv_gpu_cmd_set_compute_pipeline(cmd, cpipe_arr);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].buffer = sbuf_a;
    bge[1].binding = 1u;
    bge[1].buffer = sbuf_b;
    bgd.entries = bge;
    bgd.entry_count = 2u;
    lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
    memset(bge, 0, sizeof(bge));
    bge[0].binding = 0u;
    bge[0].texture = stex_arr;
    bgd.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd, 1u, &bgd);
    lnv_gpu_cmd_dispatch(cmd, 1u, 1u, 2u);
    lnv_gpu_cmd_end_compute_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
    LNV_CHECK_EQ_U64(tb.use_after_free, 0u);

    lnv_gpu_compute_pipeline_destroy(dev, cpipe_arr);
    lnv_gpu_compute_pipeline_destroy(dev, cpipe);
    lnv_gpu_pipeline_destroy(dev, gpipe);
    lnv_gpu_shader_destroy(dev, cs_arr);
    lnv_gpu_shader_destroy(dev, cs);
    lnv_gpu_shader_destroy(dev, vs_ro);
    lnv_gpu_shader_destroy(dev, fs);
    lnv_gpu_shader_destroy(dev, vs);
    lnv_gpu_sampler_destroy(dev, smp);
    lnv_gpu_texture_destroy(dev, rtex);
    lnv_gpu_texture_destroy(dev, plain_tex);
    lnv_gpu_texture_destroy(dev, stex_arr);
    lnv_gpu_texture_destroy(dev, stex);
    lnv_gpu_buffer_destroy(dev, idx_buf);
    lnv_gpu_buffer_destroy(dev, plain_buf);
    lnv_gpu_buffer_destroy(dev, ibuf);
    lnv_gpu_buffer_destroy(dev, sbuf_b);
    lnv_gpu_buffer_destroy(dev, sbuf_a);
    lnv_gpu_device_destroy(dev);
    tb_free(&tb);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st_after);
    LNV_CHECK_EQ_U64(st_after.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct QaLowThreadArgs_ {
    LnvGpuDevice *dev;
    LnvGpuBuffer buf;
    LnvGpuTexture tex;
    uint64_t frame_to_complete;
    LnvResult buf_desc_res;
    LnvResult tex_desc_res;
} QaLowThreadArgs_;

static void qa_low_wrong_thread_fn_(void *arg)
{
    QaLowThreadArgs_ *a = (QaLowThreadArgs_ *)arg;
    LnvGpuBufferDesc bd;
    LnvGpuTextureDesc td;
    lnv_gpu_frame_completed(a->dev, a->frame_to_complete);
    a->buf_desc_res = lnv_gpu_buffer_desc(a->dev, a->buf, &bd);
    a->tex_desc_res = lnv_gpu_texture_desc(a->dev, a->tex, &td);
}

static void test_qa_low_audit_regressions(void)
{
    Fx f;
    LnvGpuBuffer gpu_buf, rb;
    LnvGpuTexture tex;
    LnvGpuCommandBuffer *cmd;
    LnvGpuBufferDesc bd;
    LnvGpuTextureDesc td;
    LnvGpuTransient t1, t2, t3;
    uint32_t out_word = 0u;
    uint32_t init_words[4] = {1u, 2u, 3u, 4u};

    /* Host-completed device with 2 frames in flight so we control completion precisely. */
    LNV_REQUIRE(fx_init_ex(&f, 2, true, 0, NULL));
    gpu_buf = mk_buffer(&f, sizeof(init_words), LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_GPU, "src");
    rb = mk_buffer(&f, sizeof(init_words), LNV_GPU_BUFFER_COPY_DST, LNV_GPU_MEMORY_READBACK, "rb");
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 4u;
    td.height = 4u;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "qa_low_tex";
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &tex) == LNV_OK);

    /* G-15 (KI-166): READBACK last_write_frame must NOT advance during recording if discarded/failed. */
    /* 1a. Unsubmitted command buffer discarded at end_frame. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, 16);
    LNV_CHECK_EQ_INT(lnv_gpu_end_frame(f.dev), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0, &out_word, sizeof(out_word)));
    tb_complete(&f.tb, 1);
    lnv_gpu_frame_completed(f.dev, 1);

    /* 1b. Command buffer that later fails recording validation before submit. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, 16);
    lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, 64); /* out of bounds -> cmd error */
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0, &out_word, sizeof(out_word)));
    tb_complete(&f.tb, 2);
    lnv_gpu_frame_completed(f.dev, 2);

    /* 1c. Backend execute failure on submit must not advance last_write_frame. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, 16);
    f.tb.next_execute_result = LNV_ERR_OUT_OF_MEMORY;
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_OUT_OF_MEMORY);
    f.tb.next_execute_result = LNV_OK;
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0, &out_word, sizeof(out_word)));
    tb_complete(&f.tb, 3);
    lnv_gpu_frame_completed(f.dev, 3);

    /* 1d. Successful submit DOES advance last_write_frame (BUSY until frame 4 completes). */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, gpu_buf, 0, init_words, sizeof(init_words)));
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, 16);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(f.dev, rb, 0, &out_word, sizeof(out_word)), LNV_ERR_BUSY);

    /* G-16 (KI-167): off-owner-thread calls to frame_completed / buffer_desc / texture_desc. */
    {
        QaLowThreadArgs_ args;
        LnvThread *th = NULL;
        memset(&args, 0, sizeof(args));
        args.dev = f.dev;
        args.buf = gpu_buf;
        args.tex = tex;
        args.frame_to_complete = 4;
        LNV_REQUIRE(lnv_thread_create(NULL, qa_low_wrong_thread_fn_, &args, "gpu-qa-low-th", &th) == LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(args.buf_desc_res, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(args.tex_desc_res, LNV_ERR_WRONG_THREAD);
        /* Off-thread lnv_gpu_frame_completed must have been ignored. */
        LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 3u);
        LNV_CHECK_EQ_INT(lnv_gpu_buffer_read(f.dev, rb, 0, &out_word, sizeof(out_word)), LNV_ERR_BUSY);
        tb_complete(&f.tb, 4);
        lnv_gpu_frame_completed(f.dev, 4);
        LNV_CHECK_EQ_U64(lnv_gpu_completed_frame(f.dev), 4u);
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0, &out_word, sizeof(out_word)));
        LNV_CHECK_EQ_U64(out_word, 1u);
    }

    /* G-19 (KI-170): single-chunk steady-state lnv_gpu_frame_alloc handle must become stale after end_frame,
       including when the same upload slot is recycled on frame N + frames_in_flight. */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK); /* frame 5, slot 1 */
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 64, 16, &t1) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_buffer_desc(f.dev, t1.buffer, &bd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_desc(f.dev, t1.buffer, &bd), LNV_ERR_STALE_HANDLE);
    tb_complete(&f.tb, 5);
    lnv_gpu_frame_completed(f.dev, 5);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK); /* frame 6, slot 0 */
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 64, 16, &t2) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_desc(f.dev, t1.buffer, &bd), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    tb_complete(&f.tb, 6);
    lnv_gpu_frame_completed(f.dev, 6);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK); /* frame 7, slot 1 recycled (1 chunk) */
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 64, 16, &t3) == LNV_OK);
    LNV_CHECK(t3.buffer.id != t1.buffer.id);
    LNV_CHECK_EQ_INT(lnv_gpu_buffer_desc(f.dev, t1.buffer, &bd), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_gpu_buffer_desc(f.dev, t3.buffer, &bd));
    cmd = frame_cmd(&f);
    lnv_gpu_cmd_copy_buffer(cmd, t1.buffer, 0, rb, 0, 16);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    tb_complete(&f.tb, 7);
    lnv_gpu_frame_completed(f.dev, 7);

    lnv_gpu_texture_destroy(f.dev, tex);
    lnv_gpu_buffer_destroy(f.dev, rb);
    lnv_gpu_buffer_destroy(f.dev, gpu_buf);
    fx_destroy(&f);
    LNV_CHECK_EQ_U64(f.tb.premature_destroys + f.tb.use_after_free + f.tb.double_destroys, 0);
}

static void test_common_present_feedback(void)
{
    Fx f;
    LnvGpuSwapchainDesc d;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuPresentFeedback out[4];
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    TestBackend tb;
    LnvGpuDevice *bad_dev = NULL;

    /* Paired SPI slot validation: exposing only one slot must fail device creation. */
    {
        LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        tb_init(&tb, false);
        tb_enable_present_feedback(&tb);
        tb.iface.swapchain_poll_present_feedback = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(ctx, &gdd, &tb.iface, &tb, &bad_dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(bad_dev == NULL);
        tb_free(&tb);

        tb_init(&tb, false);
        tb_enable_present_feedback(&tb);
        tb.iface.swapchain_set_present_feedback = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_device_create_custom(ctx, &gdd, &tb.iface, &tb, &bad_dev), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(bad_dev == NULL);
        tb_free(&tb);
        lnv_context_destroy(ctx);
    }

    /* Backend without slots returns LNV_ERR_UNSUPPORTED on enable and LNV_OK on disable. */
    LNV_REQUIRE(fx_init(&f));
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.width = 160;
    d.height = 120;
    d.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.surface.window = (void *)(uintptr_t)0x2000;
    d.present_mode = LNV_GPU_PRESENT_FIFO;
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &d, &sc));
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_present_feedback(sc, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, false));
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_poll_present_feedback(sc, out, 4u), 0u);
    lnv_gpu_swapchain_destroy(sc);
    fx_destroy(&f);

    /* Full common-layer contract with feedback slots installed. */
    LNV_REQUIRE(fx_init(&f));
    tb_enable_present_feedback(&f.tb);
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &d, &sc));
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_present_count(sc), 0u);

    /* Successful present increments present_count; failed present must NOT increment it. */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    clear_and_submit(&f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_present_count(sc), 1u);

    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    clear_and_submit(&f, back);
    f.tb.next_present_result = LNV_ERR_BUSY;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_present(sc), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_present_count(sc), 1u);

    /* Enable is idempotent (does not call backend or drop queued results when already enabled). */
    LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, true));
    LNV_CHECK_EQ_U64(f.tb.feedback_set_calls, 1u);
    LNV_CHECK_EQ_U64(f.tb.feedback_last_present_count, 1u);
    f.tb.feedback_queue[0].present = 1u;
    f.tb.feedback_queue[0].display_ns = 123456;
    f.tb.feedback_queue[0].flags = 0u;
    f.tb.feedback_queue[0].reserved = 0u;
    f.tb.feedback_queue_count = 1u;
    LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, true));
    LNV_CHECK_EQ_U64(f.tb.feedback_set_calls, 1u);
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_poll_present_feedback(sc, out, 4u), 1u);
    LNV_CHECK_EQ_U64(out[0].present, 1u);
    LNV_CHECK_EQ_U64((uint64_t)out[0].display_ns, 123456u);

    /* Device recovery must re-enable feedback and pass the exact post-present count. */
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    clear_and_submit(&f, back);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_EQ_U64(lnv_gpu_swapchain_present_count(sc), 2u);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_EQ_U64(f.tb.feedback_set_calls, 2u);
    LNV_CHECK_EQ_U64(f.tb.feedback_last_present_count, 2u);
    LNV_CHECK(f.tb.feedback_enabled);

    lnv_gpu_swapchain_destroy(sc);
    fx_destroy(&f);
}

/* ---- The frames that a Metal layer has not shown yet (KI-2271) --------------------------------- */

static void test_metal_queue(void)
{
    const int64_t ms = LNV_NS_PER_MS;
    LnvMtlQueue_ q;
    uint64_t a, b, c;
    memset(&q, 0, sizeof(q));

    /* One on its way leaves room for the next, two do not, and the first of them that is seen makes room. */
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 0), 0);
    a = lnv_mtl_queue_give_(&q, 1000 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1000 * ms), 0);
    b = lnv_mtl_queue_give_(&q, 1008 * ms);
    LNV_CHECK(b == a + 1u);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1010 * ms), 90 * ms);          /* since `a` was given: nothing has moved since */
    lnv_mtl_queue_gone_(&q, a, true, 1016 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1016 * ms), 0);

    /* The time runs from the last one that left. */
    c = lnv_mtl_queue_give_(&q, 1017 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1017 * ms), 99 * ms);

    /* Nobody spoke of `b`: when `c` is seen it is not on its way either, and what is said of it later changes nothing. */
    lnv_mtl_queue_gone_(&q, c, true, 1033 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1033 * ms), 0);
    a = lnv_mtl_queue_give_(&q, 1034 * ms);
    (void)lnv_mtl_queue_give_(&q, 1035 * ms);
    lnv_mtl_queue_gone_(&q, b, false, 1036 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1036 * ms), 98 * ms);

    /* One that was dropped is gone, too. */
    lnv_mtl_queue_gone_(&q, a, false, 1040 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1040 * ms), 0);

    /* A display that says nothing is asked once, and not for every frame; when it speaks again it counts again. */
    a = lnv_mtl_queue_give_(&q, 1041 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1139 * ms), 1 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1140 * ms), 0);
    b = lnv_mtl_queue_give_(&q, 1141 * ms);
    c = lnv_mtl_queue_give_(&q, 1142 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1142 * ms), 0);
    lnv_mtl_queue_gone_(&q, a, false, 1143 * ms);                            /* dropped: still nobody who sees anything */
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1143 * ms), 0);
    lnv_mtl_queue_gone_(&q, b, true, 1150 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1150 * ms), 0);                 /* only `c` */
    (void)lnv_mtl_queue_give_(&q, 1151 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1151 * ms), 99 * ms);
    lnv_mtl_queue_gone_(&q, c, true, 1158 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 1158 * ms), 0);

    /* After a rest the first frame is not measured from the last one before it. */
    memset(&q, 0, sizeof(q));
    a = lnv_mtl_queue_give_(&q, 10 * ms);
    lnv_mtl_queue_gone_(&q, a, true, 20 * ms);
    (void)lnv_mtl_queue_give_(&q, 9000 * ms);
    (void)lnv_mtl_queue_give_(&q, 9001 * ms);
    LNV_CHECK_EQ_INT(lnv_mtl_queue_wait_(&q, 9001 * ms), 99 * ms);
}

/* ---- The frames that Android has not spoken of yet (KI-2275) ------------------------------------ */

static bool us_told(LnvGpuUnseen_ *u, uint64_t id, int64_t at_ns, uint32_t flags, LnvGpuPresentFeedback *fb)
{
    lnv_gpu_unseen_told_(u, id, at_ns, flags);
    return lnv_gpu_unseen_take_(u, fb, 1u) == 1u;
}

static void test_unseen(void)
{
    LnvGpuUnseen_ u;
    LnvGpuPresentFeedback fb, two[2];
    uint64_t i;
    memset(&u, 0x5a, sizeof(u));
    memset(&fb, 0, sizeof(fb));
    lnv_gpu_unseen_reset_(&u, 40u);                                          /* the swapchain has had 40 before somebody asked */
    lnv_gpu_unseen_report_(&u, true);
    LNV_CHECK_EQ_U64(u.count, 0u);

    /* Told with the fifth after it, each once; the name is not the number. */
    for (i = 1u; i <= 12u; ++i) {
        lnv_gpu_unseen_given_(&u, true, 1000u + i, 1);
        if (i <= 5u) {
            LNV_CHECK(!us_told(&u, 1000u + i + 1u, 1, 0u, &fb));             /* not given yet */
            continue;
        }
        LNV_CHECK(us_told(&u, 1000u + i - 5u, (int64_t)i * 100, 0u, &fb));
        LNV_CHECK_EQ_U64(fb.present, 40u + i - 5u);
        LNV_CHECK_EQ_INT(fb.display_ns, (int64_t)i * 100);
        LNV_CHECK(fb.flags == 0u && fb.reserved == 0u);
        LNV_CHECK_EQ_U64(u.count, 5u);
        LNV_CHECK(!us_told(&u, 1000u + i - 5u, 1, 0u, &fb));
    }

    /* One that is told of ends the waiting for those before it; one that was not seen has no time. */
    LNV_CHECK(us_told(&u, 1010u, -1, LNV_GPU_PRESENT_FEEDBACK_DROPPED, &fb));
    LNV_CHECK_EQ_U64(fb.present, 50u);
    LNV_CHECK(fb.display_ns == -1 && fb.flags == LNV_GPU_PRESENT_FEEDBACK_DROPPED);
    LNV_CHECK(!us_told(&u, 1009u, 1, 0u, &fb));
    LNV_CHECK(us_told(&u, 1011u, -7, 0u, &fb));                              /* it does not know */
    LNV_CHECK(fb.present == 51u && fb.display_ns == -1 && fb.flags == 0u);

    /* A present that has no name (the window was resized under it) counts, and is not waited for. */
    lnv_gpu_unseen_given_(&u, false, 1013u, 1);
    lnv_gpu_unseen_given_(&u, true, 1014u, 1);
    LNV_CHECK_EQ_U64(u.count, 2u);
    LNV_CHECK(!us_told(&u, 1013u, 1, 0u, &fb));
    LNV_CHECK(us_told(&u, 1014u, 5, 0u, &fb));
    LNV_CHECK_EQ_U64(fb.present, 54u);
    LNV_CHECK_EQ_U64(u.count, 0u);

    /* A system that never says anything: the oldest ones are given up. Taken in the order in which they were told. */
    for (i = 1u; i <= LNV_GPU_UNSEEN_MAX_ + 3u; ++i) lnv_gpu_unseen_given_(&u, true, 2000u + i, 1);
    LNV_CHECK_EQ_U64(u.count, LNV_GPU_UNSEEN_MAX_);
    LNV_CHECK(!us_told(&u, 2003u, 1, 0u, &fb));
    lnv_gpu_unseen_told_(&u, 2004u, 1, 0u);
    lnv_gpu_unseen_told_(&u, 2005u, 2, 0u);
    lnv_gpu_unseen_told_(&u, 2000u + LNV_GPU_UNSEEN_MAX_ + 3u, 3, 0u);
    LNV_CHECK_EQ_U64(lnv_gpu_unseen_take_(&u, two, 2u), 2u);
    LNV_CHECK(two[0].present == 58u && two[1].present == 59u);
    LNV_CHECK_EQ_U64(lnv_gpu_unseen_take_(&u, two, 2u), 1u);
    LNV_CHECK_EQ_U64(two[0].present, 57u + LNV_GPU_UNSEEN_MAX_);
    LNV_CHECK_EQ_U64(u.count, 0u);

    /* Nobody wants to have it: nothing is kept. Nobody has taken it for long: the newest are. */
    lnv_gpu_unseen_report_(&u, false);
    lnv_gpu_unseen_given_(&u, true, 3001u, 1);
    LNV_CHECK(!us_told(&u, 3001u, 1, 0u, &fb));
    lnv_gpu_unseen_report_(&u, true);
    for (i = 2u; i <= LNV_GPU_UNSEEN_MAX_ + 3u; ++i) {
        lnv_gpu_unseen_given_(&u, true, 3000u + i, 1);
        lnv_gpu_unseen_told_(&u, 3000u + i, (int64_t)i, 0u);
    }
    LNV_CHECK_EQ_U64(lnv_gpu_unseen_take_(&u, two, 1u), 1u);
    LNV_CHECK_EQ_INT(two[0].display_ns, 4);
}

/* A display with the system in front of it, and a program that draws for it. */
typedef struct UsDisplay_ {
    int64_t refresh, cpu, gpu, need;   /* what a frame takes, and how long before it is seen it has to be ready */
    uint32_t pictures;                 /* the swapchain has */
    uint32_t late;                     /* told with so many after it (Vulkan); 0: when it is seen (EGL) */
    uint64_t stops;                    /* for this frame the program takes four refreshes more */
    int64_t every;                     /* the program itself begins one no sooner than so long after the last */
    bool dark, free;                   /* nothing is told; nobody asks when to begin */
    LnvGpuUnseen_ u;
    int64_t now, gpu_free, shown[80000], begun[80000];
    uint64_t given, told, first;       /* of the first one that the numbers are about */
    int64_t waited;
} UsDisplay_;

static UsDisplay_ us_d;

static void us_start(int64_t refresh, int64_t cpu, int64_t gpu, int64_t need, uint32_t late)
{
    memset(&us_d, 0, sizeof(us_d));
    us_d.refresh = refresh;
    us_d.cpu = cpu;
    us_d.gpu = gpu;
    us_d.need = need;
    us_d.late = late;
    us_d.pictures = 4u;
    us_d.now = 1000 * LNV_NS_PER_MS;
    lnv_gpu_unseen_reset_(&us_d.u, 0u);
}

static void us_tell(UsDisplay_ *d)
{
    while (!d->dark && d->told < d->given && (d->late != 0u ? d->given >= d->told + 1u + d->late : d->now >= d->shown[d->told + 1u])) {
        d->told++;
        lnv_gpu_unseen_told_(&d->u, d->told, d->shown[d->told], 0u);
    }
}

static void us_frames(UsDisplay_ *d, uint32_t n)
{
    uint32_t i;
    d->first = d->given + 1u;
    d->waited = 0;
    for (i = 0u; i < n; ++i) {
        const uint64_t k = d->given + 1u;
        int64_t left, ready, vsync;
        if (d->every != 0 && d->given != 0u && d->now < d->begun[d->given] + d->every) d->now = d->begun[d->given] + d->every;
        if (lnv_gpu_unseen_wants_refresh_(&d->u)) lnv_gpu_unseen_refresh_(&d->u, d->refresh);
        us_tell(d);
        while (!d->free && (left = lnv_gpu_unseen_wait_(&d->u, d->now)) > 0) {
            LNV_CHECK(left <= 4 * d->refresh);
            d->now += left;
            d->waited += left;
            us_tell(d);
        }
        if (k > d->pictures && d->now < d->shown[k - d->pictures]) d->now = d->shown[k - d->pictures];   /* no picture is free */
        d->begun[k] = d->now;
        d->now += d->cpu + (int64_t)(k % 7u) * d->cpu / 20 + (k == d->stops ? 4 * d->refresh : 0);
        ready = (d->now > d->gpu_free ? d->now : d->gpu_free) + d->gpu;
        d->gpu_free = ready;
        vsync = (ready + d->need + d->refresh - 1) / d->refresh * d->refresh;
        d->shown[k] = k > 1u && vsync < d->shown[k - 1u] + d->refresh ? d->shown[k - 1u] + d->refresh : vsync;
        d->given = k;
        lnv_gpu_unseen_given_(&d->u, true, k, d->now);
    }
}

/* Of the last us_frames, from the `skip`th on. */
static uint32_t us_missed(const UsDisplay_ *d, uint32_t skip)
{
    const uint64_t from = d->first + skip;
    return (uint32_t)((d->shown[d->given] - d->shown[from]) / d->refresh) - (uint32_t)(d->given - from);
}

static double us_latency_ms(const UsDisplay_ *d, uint32_t skip)
{
    const uint64_t from = d->first + skip;
    double sum = 0.0;
    uint64_t k;
    for (k = from; k <= d->given; ++k) sum += (double)(d->shown[k] - d->begun[k]);
    return sum / (double)(d->given - from + 1u) * 1e-6;
}

static void test_unseen_queue(void)
{
    const int64_t us = 1000, slow = 16666667, fast = 8333333;
    uint32_t late, missed;
    for (late = 0u; late <= 5u; late += 5u) {
        /* The tablet: 60 Hz, two refreshes are enough. Left alone the frames fill the swapchain; asked, there is one before each, soon. */
        us_start(slow, 2000 * us, 5000 * us, 10000 * us, late);
        us_d.free = true;
        us_frames(&us_d, 200u);
        LNV_CHECK(us_missed(&us_d, 10u) == 0u && us_latency_ms(&us_d, 100u) > 60.0);
        us_start(slow, 2000 * us, 5000 * us, 10000 * us, late);
        us_frames(&us_d, 200u);
        LNV_CHECK_EQ_U64(us_missed(&us_d, 1u), 0u);
        us_frames(&us_d, 400u);
        LNV_CHECK_EQ_U64(us_missed(&us_d, 0u), 0u);
        LNV_CHECK_EQ_U64(us_d.u.level, 1u);
        LNV_CHECK(us_latency_ms(&us_d, 0u) < 35.0);

        /* The phone: 120 Hz, and a frame takes more than two of its refreshes. One before each is tried, and costs too much; the
         * trials become rare: in a minute no more than thirty refreshes go by without a picture. */
        us_start(fast, 1500 * us, 6400 * us, 10300 * us, late);
        us_frames(&us_d, 7200u);
        missed = us_missed(&us_d, 1u);
        LNV_CHECK(missed > 0u && missed <= 30u);
        LNV_CHECK_EQ_U64(us_d.u.base, 2u);
        LNV_CHECK(us_latency_ms(&us_d, 0u) < 26.0);
        us_frames(&us_d, 64800u);                                            /* ten minutes: it is known by now that it does not help */
        missed = us_missed(&us_d, 0u);
        LNV_CHECK_EQ_U64(us_d.u.base, 2u);
        if (missed > 20u) lnv_test_failf(__FILE__, __LINE__, "%u refreshes without a picture in nine minutes", (unsigned)missed);

        /* A frame that takes more than three: two before each cost too much, too. */
        us_start(fast, 1500 * us, 8000 * us, 16000 * us, late);
        us_frames(&us_d, 1000u);
        us_frames(&us_d, 6000u);
        LNV_CHECK_EQ_U64(us_d.u.base, 3u);
        LNV_CHECK(us_missed(&us_d, 0u) <= 60u);

        /* The GPU needs more than a refresh. More frames before each would not help it: it draws as many as without us, and they are
         * seen sooner. */
        us_start(slow, 2000 * us, 18700 * us, 6000 * us, late);
        us_d.free = true;
        us_frames(&us_d, 2000u);
        missed = us_missed(&us_d, 500u);
        LNV_CHECK(us_latency_ms(&us_d, 500u) > 55.0);
        us_start(slow, 2000 * us, 18700 * us, 6000 * us, late);
        us_frames(&us_d, 2000u);
        LNV_CHECK(us_missed(&us_d, 500u) <= missed + missed / 4u);
        LNV_CHECK_EQ_U64(us_d.u.base, 1u);
        LNV_CHECK(us_latency_ms(&us_d, 500u) < 48.0);
    }

    /* While one fewer is tried the program has something else to do once: that is nothing that more frames before each would help with. */
    us_start(slow, 2000 * us, 5000 * us, 10000 * us, 0u);
    us_d.stops = 100u;
    us_frames(&us_d, 95u);
    LNV_CHECK(us_d.u.level == 1u && us_d.u.base == 2u);
    us_frames(&us_d, 40u);
    LNV_CHECK(us_d.u.level == 1u && us_d.u.base == 1u);
    for (late = 0u; late < 2u; ++late) {                                     /* twice within a second: the next picture of it is a big one */
        us_d.stops = us_d.given + 10u;
        us_frames(&us_d, 20u);
    }
    for (late = 0u; late < 120u; ++late) {
        us_frames(&us_d, 1u);
        LNV_CHECK_EQ_U64(us_d.u.level, 1u);
    }

    /* A program that draws one with every second refresh is not held back, and not judged by. */
    us_start(fast, 1500 * us, 3000 * us, 6000 * us, 5u);
    us_d.every = 2 * fast;
    us_frames(&us_d, 500u);
    LNV_CHECK_EQ_INT(us_d.waited, 0);
    LNV_CHECK(us_d.u.level == 2u && us_d.u.frames == 0u);

    /* After a rest the first one begins at once, and the next are not held back by what was seen before it. */
    us_start(slow, 2000 * us, 5000 * us, 10000 * us, 5u);
    us_frames(&us_d, 300u);
    us_d.now += 3 * LNV_NS_PER_SEC;
    us_frames(&us_d, 1u);
    LNV_CHECK_EQ_INT(us_d.waited, 0);
    us_frames(&us_d, 20u);
    LNV_CHECK_EQ_U64(us_missed(&us_d, 0u), 0u);
    LNV_CHECK(us_latency_ms(&us_d, 0u) < 38.0 && us_latency_ms(&us_d, 6u) < 34.0);

    /* The system says nothing any more: nobody waits. It speaks again: they do. */
    us_d.dark = true;
    us_frames(&us_d, 40u);
    us_frames(&us_d, 40u);
    LNV_CHECK_EQ_INT(us_d.waited, 0);
    us_d.dark = false;
    us_frames(&us_d, 40u);
    us_frames(&us_d, 40u);
    LNV_CHECK(us_d.waited > 0 && us_latency_ms(&us_d, 0u) < 35.0);

    /* The display becomes twice as fast: it is noticed, and what was found out for the other one is forgotten. */
    LNV_CHECK_EQ_U64(us_d.u.level, 1u);
    us_d.refresh = fast;
    us_frames(&us_d, 40u);
    LNV_CHECK_EQ_INT(us_d.u.refresh_ns, fast);
    LNV_CHECK_EQ_U64(us_d.u.base, 2u);
    lnv_gpu_unseen_refresh_(&us_d.u, fast + 1000);                           /* a little off is the same */
    lnv_gpu_unseen_refresh_(&us_d.u, fast);
    LNV_CHECK(us_d.u.refresh_ns == fast && us_d.u.frames + us_d.u.round > 0u);

    /* Two refreshes to one that has another before it, of which nothing was said, are not one that was missed. */
    us_start(slow, 2000 * us, 5000 * us, 10000 * us, 0u);
    us_frames(&us_d, 30u);
    us_d.now = us_d.shown[us_d.given];
    us_tell(&us_d);
    late = us_d.u.frames;
    lnv_gpu_unseen_given_(&us_d.u, true, 31u, us_d.now);
    lnv_gpu_unseen_given_(&us_d.u, true, 32u, us_d.now);
    lnv_gpu_unseen_told_(&us_d.u, 32u, us_d.now + 2 * slow, 0u);
    LNV_CHECK(late > 0u && us_d.u.frames == late && us_d.u.missed == 0u);
    lnv_gpu_unseen_given_(&us_d.u, true, 33u, us_d.now);
    lnv_gpu_unseen_told_(&us_d.u, 33u, us_d.now + 3 * slow, 0u);
    LNV_CHECK(us_d.u.frames == late + 1u && us_d.u.missed == 0u);

    /* Somebody who asks twice gets the same answer, and the one after that waits again. It does not say how fast it is: nobody waits. */
    us_start(slow, 2000 * us, 5000 * us, 10000 * us, 0u);
    us_frames(&us_d, 200u);
    LNV_CHECK(lnv_gpu_unseen_wait_(&us_d.u, us_d.now) > 0);
    LNV_CHECK(lnv_gpu_unseen_wait_(&us_d.u, us_d.now) > 0);
    us_d.now += slow;
    LNV_CHECK_EQ_INT(lnv_gpu_unseen_wait_(&us_d.u, us_d.now), 0);
    LNV_CHECK_EQ_INT(lnv_gpu_unseen_wait_(&us_d.u, us_d.now - slow), 0);
    lnv_gpu_unseen_given_(&us_d.u, true, 1000u, us_d.now);
    LNV_CHECK(lnv_gpu_unseen_wait_(&us_d.u, us_d.now) > 0);
    lnv_gpu_unseen_refresh_(&us_d.u, 0);
    LNV_CHECK_EQ_INT(lnv_gpu_unseen_wait_(&us_d.u, us_d.now), 0);
}

/* Device recovery recreates every swapchain from sc->desc, so a prior failed resize (DEVICE_LOST)
 * must not leave sc->needs_resize stuck true and permanently return LNV_ERR_BUSY on acquire. */
static void test_recovery_clears_needs_resize(void)
{
    Fx f;
    LnvGpuSwapchainDesc sd = color_space_desc();
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};

    LNV_REQUIRE(fx_init(&f));
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);

    /* Fail a resize with DEVICE_LOST: sets sc->needs_resize = true and marks the device lost. */
    f.tb.next_resize_result = LNV_ERR_DEVICE_LOST;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_resize(sc, 640u, 480u), LNV_ERR_DEVICE_LOST);

    /* Recovering the device recreates the swapchain cleanly; acquire must now succeed. */
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_OK);
    if (back.id != 0u) {
        clear_and_submit(&f, back);
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    }
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    lnv_gpu_swapchain_destroy(sc);
    fx_destroy(&f);
}

/* H1: Destroying a swapchain while an open render pass uses its image as MSAA resolve_texture
 * must invalidate the command buffer via pass_resolve_textures even if img->native is 0. */
static void test_swapchain_resolve_destroy_invalidates_cmd(void)
{
    Fx f;
    LnvGpuSwapchainDesc sd = color_space_desc();
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture msaa = {0}, back = {0};
    LnvGpuTextureDesc td;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTextureRec_ *img_rec;

    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();

    memset(&f, 0, sizeof(f));
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    tb_init(&f.tb, false);
    f.tb.caps.max_msaa_samples = 4u;
    LNV_REQUIRE(lnv_gpu_device_create_custom(f.ctx, &dd, &f.tb.iface, &f.tb, &f.dev) == LNV_OK);
    sd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    sd.width = 64u;
    sd.height = 64u;
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = sd.format;
    td.width = sd.width;
    td.height = sd.height;
    td.mip_levels = 1u;
    td.array_layers = 1u;
    td.sample_count = 4u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &msaa) == LNV_OK);

    LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = msaa;
    att.resolve_texture = back;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_DONT_CARE;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);

    /* Simulate zero native handle so only the pass_resolve_textures[] handle check can match. */
    img_rec = (LnvGpuTextureRec_ *)lnv_handle_table_get(&f.dev->textures, sc->image.id);
    LNV_REQUIRE(img_rec != NULL);
    img_rec->native = 0;

    lnv_gpu_swapchain_destroy(sc);
    LNV_CHECK_EQ_INT(cmd->error, LNV_ERR_STALE_HANDLE);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_STALE_HANDLE);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    lnv_gpu_texture_destroy(f.dev, msaa);
    fx_destroy(&f);
}

LNV_TEST_SUITE(gpu_frames) = {
    {"gpu.frames.deferred_destruction", test_deferred_destruction},
    {"gpu.frames.host_completion", test_host_completion},
    {"gpu.frames.frame_queries", test_frame_queries},
    {"gpu.frames.upload_and_readback", test_upload_and_readback},
    {"gpu.frames.upload_ring_reuse", test_upload_ring_reuse_and_growth},
    {"gpu.frames.upload_memory_goes_down", test_upload_memory_goes_down},
    {"gpu.frames.steady_state_no_alloc", test_steady_state_no_allocations},
    {"gpu.frames.temp_textures_100k", test_temporary_textures_100k_frames},
    {"gpu.frames.device_lost", test_device_lost},
    {"gpu.frames.device_recovery", test_device_recovery},
    {"gpu.frames.leak_report", test_leak_report},
    {"gpu.frames.swapchain", test_swapchain},
    {"gpu.common.swapchain_color_space", test_swapchain_color_space},
    {"gpu.common.pipeline_cache", test_pipeline_cache},
    {"gpu.common.pipeline_cache_of_vulkan", test_pipeline_cache_of_vulkan},
    {"gpu.common.present_feedback", test_common_present_feedback},
    {"gpu.frames.counters", test_counters_and_names},
    {"gpu.frames.timing", test_timing},
    {"gpu.frames.timing_of_frames", test_timing_of_frames},
    {"gpu.frames.timing_steady_state_no_alloc", test_timing_steady_state_no_allocations},
    {"gpu.common.caps_size_compat", test_rfc0022_caps_size_compat},
    {"gpu.common.format_features_and_swapchain_format", test_rfc0022_format_features_and_swapchain_format},
    {"gpu.common.feature_gates_and_limits", test_rfc0022_feature_gates_and_limits},
    {"gpu.common.caps_recovery_concurrent", test_rfc0022_caps_recovery_concurrent},
    {"gpu.common.recovery_keeps_memory", test_recovery_keeps_memory},
    {"gpu.common.rfc0022_part2_validation", test_rfc0022_part2_validation},
    {"gpu.common.rfc0022_part3_validation", test_rfc0022_part3_validation},
    {"gpu.frames.qa_audit_regressions", test_qa_audit_regressions},
    {"gpu.frames.qa_low_audit_regressions", test_qa_low_audit_regressions},
    {"gpu.frames.metal_queue", test_metal_queue},
    {"gpu.frames.unseen", test_unseen},
    {"gpu.frames.unseen_queue", test_unseen_queue},
    {"gpu.frames.recovery_clears_needs_resize", test_recovery_clears_needs_resize},
    {"gpu.frames.swapchain_resolve_destroy_invalidates_cmd", test_swapchain_resolve_destroy_invalidates_cmd},
};
LNV_TEST_SUITE_COUNT(gpu_frames);
