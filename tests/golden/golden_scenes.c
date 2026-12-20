/*
 * Lunivect tests - Golden scenes (task T1-GPU-05).
 * SPDX-License-Identifier: MIT
 *
 * Each scene renders offscreen into a 128x128 RGBA8 target through the public GPU API only,
 * reads it back and compares it with tests/golden/ref/<backend>/<scene>.png (golden.h).
 * The scenes are backend-independent and run on every built-in backend (golden.<backend>.<scene>).
 * Warnings logged on the context (Vulkan validation messages, leaks) fail the scene.
 * Environment: LNV_GOLDEN_UPDATE=1 rewrites the references; LNV_GOLDEN_HARDWARE=1 renders on the
 * default hardware adapter instead of the software rasterizer (CI and references use WARP and
 * lavapipe); LNV_TEST_VK_VALIDATION=1 enables the Vulkan validation layer; LNV_GOLDEN_KEEP=1,
 * LNV_GOLDEN_REF_DIR and LNV_GOLDEN_OUT_DIR are described in golden.h.
 */
#include "golden.h"
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "../gpu/shaders/generated/basic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define G_SIZE 128u
#define G_PITCH (G_SIZE * 4u)

typedef struct GLog {
    int warnings;
    char last[1024];
} GLog;

typedef struct GCtx {
    LnvContext *ctx;
    LnvLogSink sink;
    GLog log;                      /* warnings and validation messages fail the scene */
    LnvGpuDevice *dev;
    const char *backend;
    LnvGpuShader vs, ps_color, ps_tex, ps_tint, vs_array, ps_array;
    LnvGpuPipeline color, blend, tex, tint, tex_array;
    LnvGpuSampler nearest, linear;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
} GCtx;

typedef struct GVtx { float x, y, u, v; } GVtx;
typedef struct GArrayInst { float ox, oy, sx, sy, layer; } GArrayInst;
typedef struct GParams { float color[4]; float offset[4]; } GParams;
typedef bool (*GShaderFn)(LnvGpuShaderFormat, LnvGpuShaderDesc *);

static const LnvGpuVertexBufferLayout g_vb = {16, LNV_GPU_STEP_VERTEX};
static const LnvGpuVertexAttribute g_attrs[] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};
static const LnvGpuVertexBufferLayout g_arr_vbs[2] = {{16, LNV_GPU_STEP_VERTEX}, {20, LNV_GPU_STEP_INSTANCE}};
static const LnvGpuVertexAttribute g_arr_attrs[4] = {
    {0, LNV_GPU_VERTEX_FLOAT2, 0, 0},
    {1, LNV_GPU_VERTEX_FLOAT2, 8, 0},
    {2, LNV_GPU_VERTEX_FLOAT4, 0, 1},
    {3, LNV_GPU_VERTEX_FLOAT, 16, 1},
};

static LnvGpuShader g_shader(GCtx *g, GShaderFn fn)
{
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuShaderDesc d;
    LnvGpuShader s = {0};
    if (lnv_gpu_device_caps(g->dev, &caps) == LNV_OK && fn(caps.shader_format, &d)) {
        (void)lnv_gpu_shader_create(g->dev, &d, &s);
    }
    return s;
}

static LnvGpuPipeline g_pipeline(GCtx *g, LnvGpuShader fs, bool blend)
{
    LnvGpuPipelineDesc d;
    LnvGpuColorTarget t;
    LnvGpuPipeline p = {0};
    memset(&d, 0, sizeof(d));
    memset(&t, 0, sizeof(t));
    t.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    if (blend) {
        t.blend.enabled = true;
        t.blend.src_color = LNV_GPU_BLEND_SRC_ALPHA;
        t.blend.dst_color = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
        t.blend.src_alpha = LNV_GPU_BLEND_ONE;
        t.blend.dst_alpha = LNV_GPU_BLEND_ONE_MINUS_SRC_ALPHA;
    }
    d.size = (uint32_t)sizeof(d);
    d.vertex_shader = g->vs;
    d.fragment_shader = fs;
    d.vertex_buffers = &g_vb;
    d.vertex_buffer_count = 1;
    d.attributes = g_attrs;
    d.attribute_count = 2;
    d.color_targets = &t;
    d.color_target_count = 1;
    (void)lnv_gpu_pipeline_create(g->dev, &d, &p);
    return p;
}

static LnvGpuTexture g_texture(GCtx *g, uint32_t w, uint32_t h, LnvGpuTextureUsage usage, const void *pixels)
{
    LnvGpuTextureDesc d;
    LnvGpuTextureData init;
    LnvGpuTexture t = {0};
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    d.width = w;
    d.height = h;
    d.usage = usage;
    init.data = pixels;
    init.row_pitch = w * 4u;
    (void)lnv_gpu_texture_create(g->dev, &d, pixels != NULL ? &init : NULL, &t);
    return t;
}

static void g_log_write(void *user, const LnvLogRecord *rec)
{
    GLog *l = (GLog *)user;
    if (strncmp(rec->message, "LNV_ERR_", 8) == 0) return;   /* failed calls are reported by the scene itself */
    l->warnings++;
    (void)snprintf(l->last, sizeof(l->last), "%s", rec->message);
}

static bool g_init_res(GCtx *g, LnvGpuBackend backend, LnvResult *out_res)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuSamplerDesc sd;
    LnvGpuBufferDesc bd;
    LnvResult res;
    const char *hw = getenv("LNV_GOLDEN_HARDWARE");
    const char *validation = getenv("LNV_TEST_VK_VALIDATION");
    if (out_res != NULL) *out_res = LNV_OK;
    memset(g, 0, sizeof(*g));
    g->sink = lnv_log_sink_init();
    g->sink.write = g_log_write;
    g->sink.user = &g->log;
    g->sink.min_level = LNV_LOG_WARN;
    cd.log = &g->sink;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    res = lnv_context_create(&cd, &g->ctx);
    if (res != LNV_OK) {
        if (out_res != NULL) *out_res = res;
        return false;
    }
    dd.backend = backend;
    if (backend == LNV_GPU_BACKEND_METAL) {
        /* Metal has no software device (RFC-0006); API validation is enabled via MTL_DEBUG_LAYER=1. */
        dd.flags = LNV_GPU_DEVICE_DEBUG;
    } else {
        dd.flags = (hw != NULL && hw[0] == '1') ? LNV_GPU_DEVICE_REQUIRE_HARDWARE : LNV_GPU_DEVICE_SOFTWARE;
        if (backend == LNV_GPU_BACKEND_D3D12) dd.flags |= LNV_GPU_DEVICE_DEBUG;
        if (backend == LNV_GPU_BACKEND_VULKAN && validation != NULL && validation[0] == '1') dd.flags |= LNV_GPU_DEVICE_DEBUG;
    }
    res = lnv_gpu_device_create(g->ctx, &dd, &g->dev);
    if (res != LNV_OK) {
        if (out_res != NULL) *out_res = res;
        return false;
    }
    g->backend = lnv_gpu_backend_name(backend);
    g->vs = g_shader(g, lnv_shader_basic_vs_main);
    g->ps_color = g_shader(g, lnv_shader_basic_ps_color);
    g->ps_tex = g_shader(g, lnv_shader_basic_ps_tex);
    g->ps_tint = g_shader(g, lnv_shader_basic_ps_tex_tint);
    g->vs_array = g_shader(g, lnv_shader_basic_vs_array);
    g->ps_array = g_shader(g, lnv_shader_basic_ps_tex_array);
    g->color = g_pipeline(g, g->ps_color, false);
    g->blend = g_pipeline(g, g->ps_color, true);
    g->tex = g_pipeline(g, g->ps_tex, false);
    g->tint = g_pipeline(g, g->ps_tint, true);
    {
        LnvGpuPipelineDesc pd;
        LnvGpuColorTarget ct;
        memset(&pd, 0, sizeof(pd));
        memset(&ct, 0, sizeof(ct));
        ct.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        pd.size = (uint32_t)sizeof(pd);
        pd.vertex_shader = g->vs_array;
        pd.fragment_shader = g->ps_array;
        pd.vertex_buffers = g_arr_vbs;
        pd.vertex_buffer_count = 2;
        pd.attributes = g_arr_attrs;
        pd.attribute_count = 4;
        pd.color_targets = &ct;
        pd.color_target_count = 1;
        (void)lnv_gpu_pipeline_create(g->dev, &pd, &g->tex_array);
    }
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    (void)lnv_gpu_sampler_create(g->dev, &sd, &g->nearest);
    sd.min_filter = sd.mag_filter = sd.mip_filter = LNV_GPU_FILTER_LINEAR;
    (void)lnv_gpu_sampler_create(g->dev, &sd, &g->linear);
    g->rt = g_texture(g, G_SIZE, G_SIZE, LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC, NULL);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = (uint64_t)G_PITCH * G_SIZE;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    (void)lnv_gpu_buffer_create(g->dev, &bd, NULL, &g->rb);
    return g->vs.id && g->ps_color.id && g->ps_tex.id && g->ps_tint.id && g->vs_array.id && g->ps_array.id && g->color.id &&
           g->blend.id && g->tex.id && g->tint.id && g->tex_array.id && g->nearest.id && g->linear.id && g->rt.id && g->rb.id;
}

static bool g_init(GCtx *g, LnvGpuBackend backend)
{
    return g_init_res(g, backend, NULL);
}

static void g_destroy(GCtx *g)
{
    if (g->dev != NULL) {
        lnv_gpu_pipeline_destroy(g->dev, g->color);
        lnv_gpu_pipeline_destroy(g->dev, g->blend);
        lnv_gpu_pipeline_destroy(g->dev, g->tex);
        lnv_gpu_pipeline_destroy(g->dev, g->tint);
        lnv_gpu_pipeline_destroy(g->dev, g->tex_array);
        lnv_gpu_shader_destroy(g->dev, g->vs);
        lnv_gpu_shader_destroy(g->dev, g->ps_color);
        lnv_gpu_shader_destroy(g->dev, g->ps_tex);
        lnv_gpu_shader_destroy(g->dev, g->ps_tint);
        lnv_gpu_shader_destroy(g->dev, g->vs_array);
        lnv_gpu_shader_destroy(g->dev, g->ps_array);
        lnv_gpu_sampler_destroy(g->dev, g->nearest);
        lnv_gpu_sampler_destroy(g->dev, g->linear);
        lnv_gpu_texture_destroy(g->dev, g->rt);
        lnv_gpu_buffer_destroy(g->dev, g->rb);
        lnv_gpu_device_destroy(g->dev);
    }
    lnv_context_destroy(g->ctx);
}

/* ---- drawing helpers --------------------------------------------------------------------------------- */

static void g_pass(LnvGpuCommandBuffer *cmd, LnvGpuTexture target, float r, float gr, float b, float a)
{
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    memset(&att, 0, sizeof(att));
    att.texture = target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[0] = r;
    att.clear[1] = gr;
    att.clear[2] = b;
    att.clear[3] = a;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
}

static void g_params(LnvGpuCommandBuffer *cmd, float r, float gr, float b, float a)
{
    GParams p;
    memset(&p, 0, sizeof(p));
    p.color[0] = r;
    p.color[1] = gr;
    p.color[2] = b;
    p.color[3] = a;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
}

/* Draw `count` vertices from `v` with the current pipeline and uniforms. */
static void g_draw(GCtx *g, LnvGpuCommandBuffer *cmd, const GVtx *v, uint32_t count)
{
    LnvGpuTransient t;
    if (lnv_gpu_frame_alloc(g->dev, count * sizeof(GVtx), 16, &t) != LNV_OK) return;
    memcpy(t.data, v, count * sizeof(GVtx));
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, t.buffer, t.offset);
    lnv_gpu_cmd_draw(cmd, count, 1, 0, 0);
}

/* Axis-aligned quad in NDC; uv (0,0) at the top-left corner. */
static void g_quad(GCtx *g, LnvGpuCommandBuffer *cmd, float x0, float y0, float x1, float y1)
{
    GVtx v[6] = {{x0, y1, 0, 0}, {x1, y1, 1, 0}, {x0, y0, 0, 1}, {x0, y0, 0, 1}, {x1, y1, 1, 0}, {x1, y0, 1, 1}};
    g_draw(g, cmd, v, 6);
}

static void g_bind_texture(LnvGpuCommandBuffer *cmd, LnvGpuTexture tex, LnvGpuSampler smp)
{
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc d;
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].texture = tex;
    e[1].binding = 1;
    e[1].sampler = smp;
    d.entries = e;
    d.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &d);
}

/* ---- scenes ------------------------------------------------------------------------------------------- */

typedef void (*GSceneFn)(GCtx *g, LnvGpuCommandBuffer *cmd);

static void scene_clear(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    g_pass(cmd, g->rt, 0.2f, 0.4f, 0.6f, 1.0f);
    lnv_gpu_cmd_end_render_pass(cmd);
}

static void scene_triangles(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    static const GVtx red[3] = {{-0.9f, -0.8f, 0, 0}, {0.1f, 0.9f, 0, 0}, {0.6f, -0.6f, 0, 0}};
    static const GVtx green[3] = {{-0.5f, 0.7f, 0, 0}, {0.9f, 0.3f, 0, 0}, {-0.2f, -0.9f, 0, 0}};
    static const GVtx blue[3] = {{-0.95f, 0.95f, 0, 0}, {-0.3f, 0.95f, 0, 0}, {-0.95f, 0.2f, 0, 0}};
    g_pass(cmd, g->rt, 0, 0, 0, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->color);
    g_params(cmd, 1, 0, 0, 1);
    g_draw(g, cmd, red, 3);
    g_params(cmd, 0, 1, 0, 1);
    g_draw(g, cmd, green, 3);
    g_params(cmd, 0, 0, 1, 1);
    g_draw(g, cmd, blue, 3);
    lnv_gpu_cmd_end_render_pass(cmd);
}

static unsigned char g_checker[4 * 4 * 4];
static LnvGpuTexture g_scene_tex;

static void scene_texture_nearest(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    g_pass(cmd, g->rt, 0.1f, 0.1f, 0.1f, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->tex);
    g_params(cmd, 1, 1, 1, 1);
    g_bind_texture(cmd, g_scene_tex, g->nearest);
    g_quad(g, cmd, -0.5f, -0.5f, 0.5f, 0.5f);   /* 64x64 pixels: 16 per texel */
    lnv_gpu_cmd_end_render_pass(cmd);
}

static void scene_texture_linear_tint(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    g_pass(cmd, g->rt, 0, 0, 0, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->tint);
    g_params(cmd, 1.0f, 0.75f, 0.5f, 1.0f);
    g_bind_texture(cmd, g_scene_tex, g->linear);
    g_quad(g, cmd, -1, -1, 1, 1);
    lnv_gpu_cmd_end_render_pass(cmd);
}

static void scene_blend(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    g_pass(cmd, g->rt, 1, 1, 1, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->blend);
    g_params(cmd, 1, 0, 0, 0.5f);
    g_quad(g, cmd, -0.8f, -0.8f, 0.3f, 0.3f);
    g_params(cmd, 0, 0, 1, 0.5f);
    g_quad(g, cmd, -0.3f, -0.3f, 0.8f, 0.8f);
    g_params(cmd, 0, 0.6f, 0, 0.25f);
    g_quad(g, cmd, -0.55f, -0.55f, 0.55f, 0.55f);
    lnv_gpu_cmd_end_render_pass(cmd);
}

static void scene_scissor_viewport(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    g_pass(cmd, g->rt, 0, 0, 0, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->color);
    lnv_gpu_cmd_set_viewport(cmd, 64, 64, 64, 64, 0, 1);   /* bottom-right quadrant */
    g_params(cmd, 1, 0.5f, 0, 1);
    g_quad(g, cmd, -1, -1, 1, 1);
    lnv_gpu_cmd_set_viewport(cmd, 0, 0, 128, 128, 0, 1);
    lnv_gpu_cmd_set_scissor(cmd, 16, 8, 40, 100);
    g_params(cmd, 0, 0.5f, 1, 1);
    g_quad(g, cmd, -1, -1, 1, 1);
    lnv_gpu_cmd_end_render_pass(cmd);
}

/* Render into a texture, then sample it: catches upside-down render-to-texture paths (RHI §6). */
static LnvGpuTexture g_rtt;

static void scene_render_to_texture(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    static const GVtx corner[3] = {{-1, 1, 0, 0}, {0, 1, 0, 0}, {-1, 0, 0, 0}};   /* top-left of the offscreen target */
    g_pass(cmd, g_rtt, 0.1f, 0.1f, 0.3f, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->color);
    g_params(cmd, 1, 0, 0, 1);
    g_draw(g, cmd, corner, 3);
    lnv_gpu_cmd_end_render_pass(cmd);
    g_pass(cmd, g->rt, 0, 0, 0, 1);
    lnv_gpu_cmd_set_pipeline(cmd, g->tex);
    g_params(cmd, 1, 1, 1, 1);
    g_bind_texture(cmd, g_rtt, g->nearest);
    g_quad(g, cmd, -1, -1, 1, 1);
    lnv_gpu_cmd_end_render_pass(cmd);
}

/* Render, read back, compare. Returns the pixels for extra checks (static buffer). */
static const unsigned char *g_run(LnvGpuBackend backend, const char *name, GSceneFn fn, void (*prepare)(GCtx *), int line)
{
    static unsigned char px[G_SIZE * G_SIZE * 4];
    GCtx g;
    LnvGpuCommandBuffer *cmd = NULL;
    char msg[512];
    bool ok = false;
    if (!g_init(&g, backend)) {
        lnv_test_failf(__FILE__, line, "%s: device setup failed: %s", name, lnv_context_last_error(g.ctx));
        g_destroy(&g);
        return NULL;
    }
    if (prepare != NULL) prepare(&g);
    if (lnv_gpu_begin_frame(g.dev, NULL) == LNV_OK && lnv_gpu_acquire_command_buffer(g.dev, &cmd) == LNV_OK) {
        fn(&g, cmd);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, g.rt, NULL, g.rb, 0, G_PITCH);
        ok = lnv_gpu_submit(g.dev, cmd) == LNV_OK;
        ok = lnv_gpu_end_frame(g.dev) == LNV_OK && ok;
        ok = ok && lnv_gpu_wait_idle(g.dev) == LNV_OK && lnv_gpu_buffer_read(g.dev, g.rb, 0, px, sizeof(px)) == LNV_OK;
    }
    if (!ok) {
        lnv_test_failf(__FILE__, line, "%s: rendering failed: %s", name, lnv_context_last_error(g.ctx));
    } else if (!golden_check(g.backend, name, px, G_SIZE, G_SIZE, msg, sizeof(msg))) {
        lnv_test_failf(__FILE__, line, "%s: %s", name, msg);
    }
    lnv_gpu_texture_destroy(g.dev, g_scene_tex);
    lnv_gpu_texture_destroy(g.dev, g_rtt);
    g_scene_tex.id = 0;
    g_rtt.id = 0;
    g_destroy(&g);   /* leaks are logged as warnings too */
    if (g.log.warnings != 0) {
        lnv_test_failf(__FILE__, line, "%s: %d warning(s) or validation message(s); the last: %s", name, g.log.warnings,
                       g.log.last);
    }
    return ok ? px : NULL;
}

static void prepare_checker(GCtx *g)
{
    static const unsigned char a[4] = {230, 60, 40, 255}, b[4] = {40, 120, 230, 255};
    int i;
    for (i = 0; i < 16; ++i) memcpy(g_checker + i * 4, (((i % 4) + (i / 4)) % 2) ? b : a, 4);
    g_scene_tex = g_texture(g, 4, 4, LNV_GPU_TEXTURE_SAMPLED, g_checker);
}

static void prepare_gradient(GCtx *g)
{
    static const unsigned char px[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    g_scene_tex = g_texture(g, 2, 2, LNV_GPU_TEXTURE_SAMPLED, px);
}

static void prepare_rtt(GCtx *g)
{
    g_rtt = g_texture(g, 64, 64, LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED, NULL);
}

/* 4-layer 2D texture array sampled per instance (RFC-0005). */
static void scene_texture_array(GCtx *g, LnvGpuCommandBuffer *cmd)
{
    static const GVtx unit[6] = {{-1, 1, 0, 0}, {1, 1, 1, 0}, {-1, -1, 0, 1},
                                 {-1, -1, 0, 1}, {1, 1, 1, 0}, {1, -1, 1, 1}};
    static const GArrayInst inst[4] = {
        {-0.5f, 0.5f, 0.45f, 0.45f, 0.0f},
        {0.5f, 0.5f, 0.45f, 0.45f, 1.0f},
        {-0.5f, -0.5f, 0.45f, 0.45f, 2.0f},
        {0.5f, -0.5f, 0.45f, 0.45f, 3.0f},
    };
    LnvGpuTransient vt, it;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc d;
    g_pass(cmd, g->rt, 0.08f, 0.08f, 0.1f, 1.0f);
    if (lnv_gpu_frame_alloc(g->dev, sizeof(unit), 16, &vt) != LNV_OK ||
        lnv_gpu_frame_alloc(g->dev, sizeof(inst), 16, &it) != LNV_OK) {
        lnv_gpu_cmd_end_render_pass(cmd);
        return;
    }
    memcpy(vt.data, unit, sizeof(unit));
    memcpy(it.data, inst, sizeof(inst));
    lnv_gpu_cmd_set_pipeline(cmd, g->tex_array);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 1, it.buffer, it.offset);
    memset(e, 0, sizeof(e));
    e[0].binding = 1;
    e[0].sampler = g->nearest;
    e[1].binding = 2;
    e[1].texture = g_scene_tex;
    d.entries = e;
    d.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &d);
    lnv_gpu_cmd_draw(cmd, 6, 4, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
}

static void prepare_texture_array(GCtx *g)
{
    /* Four distinct 2x2 RGBA8 patterns across layers 0..3. */
    static const unsigned char layers[4][16] = {
        {230, 50, 40, 255,   255, 190, 60, 255,  255, 190, 60, 255,  230, 50, 40, 255},
        {40, 190, 70, 255,   40, 190, 70, 255,   20, 90, 40, 255,    20, 90, 40, 255},
        {40, 100, 230, 255,  140, 210, 255, 255, 40, 100, 230, 255,  140, 210, 255, 255},
        {210, 60, 200, 255,  40, 40, 50, 255,    40, 40, 50, 255,    240, 230, 80, 255},
    };
    LnvGpuTextureData init[4];
    LnvGpuTextureDesc td;
    uint32_t i;
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 2;
    td.height = 2;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    td.dimension = LNV_GPU_TEXTURE_DIMENSION_2D_ARRAY;
    td.array_layers = 4;
    for (i = 0; i < 4; ++i) {
        init[i].data = layers[i];
        init[i].row_pitch = 8;
    }
    (void)lnv_gpu_texture_create(g->dev, &td, init, &g_scene_tex);
}

static void t_clear(LnvGpuBackend b) { (void)g_run(b, "clear", scene_clear, NULL, __LINE__); }
static void t_triangles(LnvGpuBackend b) { (void)g_run(b, "triangles", scene_triangles, NULL, __LINE__); }
static void t_texture_nearest(LnvGpuBackend b) { (void)g_run(b, "texture_nearest", scene_texture_nearest, prepare_checker, __LINE__); }
static void t_texture_linear_tint(LnvGpuBackend b)
{
    (void)g_run(b, "texture_linear_tint", scene_texture_linear_tint, prepare_gradient, __LINE__);
}
static void t_blend(LnvGpuBackend b) { (void)g_run(b, "blend", scene_blend, NULL, __LINE__); }
static void t_scissor_viewport(LnvGpuBackend b) { (void)g_run(b, "scissor_viewport", scene_scissor_viewport, NULL, __LINE__); }

static void t_render_to_texture(LnvGpuBackend b)
{
    const unsigned char *px = g_run(b, "render_to_texture", scene_render_to_texture, prepare_rtt, __LINE__);
    if (px == NULL) return;
    /* Independent of the reference: the red corner must stay at the top-left. */
    LNV_CHECK(px[(10u * G_SIZE + 10u) * 4u] == 255 && px[(10u * G_SIZE + 10u) * 4u + 2u] == 0);
    LNV_CHECK(px[(117u * G_SIZE + 117u) * 4u] < 64 && px[(117u * G_SIZE + 117u) * 4u + 2u] > 64);
}

static void t_texture_array(LnvGpuBackend b)
{
    (void)g_run(b, "texture_array", scene_texture_array, prepare_texture_array, __LINE__);
}

/* The comparison itself: a changed pixel beyond the allowance must fail, small noise must pass. */
static void test_compare_rule(void)
{
    static unsigned char a[64 * 64 * 4], b[64 * 64 * 4];
    GoldenStats s;
    unsigned char *back = NULL;
    uint32_t w = 0, h = 0, i;
    char err[128], path[1024];
    for (i = 0; i < sizeof(a); ++i) a[i] = (unsigned char)(i * 7u);
    memcpy(b, a, sizeof(a));
    for (i = 0; i < 64u * 64u; i += 3u) b[i * 4u] = (unsigned char)(b[i * 4u] + 2u);   /* within tolerance */
    s = golden_compare(a, b, 64, 64);
    LNV_CHECK(s.differing == 0 && s.max_delta == 2 && s.allowed == 4);
    for (i = 0; i < 4; ++i) b[(100u + i) * 4u + 1u] = (unsigned char)(b[(100u + i) * 4u + 1u] + 50u);
    s = golden_compare(a, b, 64, 64);
    LNV_CHECK(s.differing == 4 && s.differing <= s.allowed);   /* 4 of 4096 = 0.1%: still passes */
    b[(200u) * 4u + 3u] = (unsigned char)(b[200u * 4u + 3u] + 3u);
    s = golden_compare(a, b, 64, 64);
    LNV_CHECK(s.differing == 5 && s.differing > s.allowed);
    /* PNG round trip through the writer and the reader: a small image, and one whose data spans
     * several 64 KiB stored deflate blocks */
    golden_prepare_out_dir("selftest");
    LNV_REQUIRE(golden_out_path(path, sizeof(path), "selftest/roundtrip.png"));
    LNV_REQUIRE(golden_png_write(path, a, 64, 64));
    LNV_REQUIRE(golden_png_read(path, &back, &w, &h, err, sizeof(err)));
    LNV_CHECK(w == 64 && h == 64 && memcmp(back, a, sizeof(a)) == 0);
    free(back);
    {
        static unsigned char big[300 * 100 * 4];
        for (i = 0; i < sizeof(big); ++i) big[i] = (unsigned char)(i * 13u + (i >> 9));
        LNV_REQUIRE(golden_out_path(path, sizeof(path), "selftest/big.png"));
        LNV_REQUIRE(golden_png_write(path, big, 300, 100));   /* 120 KB of rows */
        back = NULL;
        LNV_REQUIRE(golden_png_read(path, &back, &w, &h, err, sizeof(err)));
        LNV_CHECK(w == 300 && h == 100 && memcmp(back, big, sizeof(big)) == 0);
        free(back);
    }
    LNV_REQUIRE(golden_out_path(path, sizeof(path), "selftest/missing.png"));
    LNV_CHECK(!golden_png_read(path, &back, &w, &h, err, sizeof(err)));
}

LNV_TEST_SUITE(golden_common) = {
    {"golden.compare_rule", test_compare_rule},
};
LNV_TEST_SUITE_COUNT(golden_common);

#define GOLDEN_SCENES(X) \
    X(clear)             \
    X(triangles)         \
    X(texture_nearest)   \
    X(texture_linear_tint) \
    X(blend)             \
    X(scissor_viewport)  \
    X(render_to_texture) \
    X(texture_array)

#if defined(LNV_GOLDEN_D3D11)
#  define D3D11_WRAP(name) static void d3d11_##name(void) { t_##name(LNV_GPU_BACKEND_D3D11); }
GOLDEN_SCENES(D3D11_WRAP)
#  define D3D11_ENTRY(name) {"golden.d3d11." #name, d3d11_##name},
LNV_TEST_SUITE(golden_d3d11) = {GOLDEN_SCENES(D3D11_ENTRY)};
LNV_TEST_SUITE_COUNT(golden_d3d11);
#endif

#if defined(LNV_GOLDEN_D3D12)
#  define D3D12_WRAP(name) static void d3d12_##name(void) { t_##name(LNV_GPU_BACKEND_D3D12); }
GOLDEN_SCENES(D3D12_WRAP)
#  define D3D12_ENTRY(name) {"golden.d3d12." #name, d3d12_##name},
LNV_TEST_SUITE(golden_d3d12) = {GOLDEN_SCENES(D3D12_ENTRY)};
LNV_TEST_SUITE_COUNT(golden_d3d12);
#endif

#if defined(LNV_GOLDEN_VULKAN)
/* LNV_TEST_VK_OPTIONAL=1 (CI runners without a Vulkan loader): skip with a message instead of failing. */
static bool g_vulkan_skip(void)
{
    static int state = -1;
    const char *optional = getenv("LNV_TEST_VK_OPTIONAL");
    if (optional == NULL || optional[0] != '1') return false;
    if (state < 0) {
        GCtx g;
        state = g_init(&g, LNV_GPU_BACKEND_VULKAN) ? 0 : 1;
        if (state == 1) printf("  SKIP Vulkan Golden scenes (LNV_TEST_VK_OPTIONAL=1, T1-GPU-03): %s\n", lnv_context_last_error(g.ctx));
        g_destroy(&g);
    }
    return state == 1;
}
#  define VULKAN_WRAP(name)                                                           \
    static void vulkan_##name(void)                                                   \
    {                                                                                 \
        if (!g_vulkan_skip()) t_##name(LNV_GPU_BACKEND_VULKAN);                       \
    }
GOLDEN_SCENES(VULKAN_WRAP)
#  define VULKAN_ENTRY(name) {"golden.vulkan." #name, vulkan_##name},
LNV_TEST_SUITE(golden_vulkan) = {GOLDEN_SCENES(VULKAN_ENTRY)};
LNV_TEST_SUITE_COUNT(golden_vulkan);
#endif

#if defined(LNV_GOLDEN_METAL)
#  define METAL_WRAP(name) static void metal_##name(void) { t_##name(LNV_GPU_BACKEND_METAL); }
GOLDEN_SCENES(METAL_WRAP)
#  define METAL_ENTRY(name) {"golden.metal." #name, metal_##name},
LNV_TEST_SUITE(golden_metal) = {GOLDEN_SCENES(METAL_ENTRY)};
LNV_TEST_SUITE_COUNT(golden_metal);
#endif

#if defined(LNV_GOLDEN_GLES3)
/* Skip when OpenGL 3.3 Core / GLES 3.0 is unavailable (e.g. headless Windows Basic Render Driver),
 * unless LNV_TEST_GLES3_REQUIRED=1 is set (Linux Mesa CI sets it so skips become failures). */
static bool g_gles3_skip(void)
{
    static int state = -1;
    const char *req = getenv("LNV_TEST_GLES3_REQUIRED");
    if (req != NULL && req[0] != '\0' && strcmp(req, "0") != 0) return false;
    if (state < 0) {
        GCtx g;
        LnvResult res = LNV_OK;
        state = (!g_init_res(&g, LNV_GPU_BACKEND_GLES3, &res) && res == LNV_ERR_UNSUPPORTED) ? 1 : 0;
        if (state == 1) {
            printf("  SKIP GLES3 Golden scenes (GL 3.3 unavailable; set LNV_TEST_GLES3_REQUIRED=1 to fail): %s\n",
                   g.ctx != NULL ? lnv_context_last_error(g.ctx) : lnv_result_name(res));
        }
        g_destroy(&g);
    }
    return state == 1;
}
#  define GLES3_WRAP(name)                                                            \
    static void gles3_##name(void)                                                    \
    {                                                                                 \
        if (!g_gles3_skip()) t_##name(LNV_GPU_BACKEND_GLES3);                         \
    }
GOLDEN_SCENES(GLES3_WRAP)
#  define GLES3_ENTRY(name) {"golden.gles3." #name, gles3_##name},
LNV_TEST_SUITE(golden_gles3) = {GOLDEN_SCENES(GLES3_ENTRY)};
LNV_TEST_SUITE_COUNT(golden_gles3);
#endif
