/*
 * Tests: Direct3D 11 backend (T1-GPU-02), rendering on WARP and reading pixels back.
 * SPDX-License-Identifier: MIT
 *
 * Shaders are compiled at test time with d3dcompiler_47.dll (part of Windows); the library itself
 * never compiles HLSL at run time. When the D3D11 debug layer is installed ("Graphics Tools"),
 * every test also requires it to report no warning or error.
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/gpu_d3d11.h"

#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <d3d11sdklayers.h>
#include <d3dcompiler.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- shader compilation ---------------------------------------------------------------------- */

static const char k_hlsl[] =
    "cbuffer Params : register(b0) { float4 color; float4 offset; };\n"
    "struct VSIn { float2 pos : TEXCOORD0; float2 uv : TEXCOORD1; };\n"
    "struct VSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };\n"
    "VSOut vs_main(VSIn i) { VSOut o; o.pos = float4(i.pos + offset.xy, 0, 1); o.uv = i.uv; return o; }\n"
    "float4 ps_color(VSOut i) : SV_Target { return color; }\n"
    "Texture2D tex : register(t0);\n"
    "SamplerState smp : register(s0);\n"
    "float4 ps_tex(VSOut i) : SV_Target { return tex.Sample(smp, i.uv); }\n";

static ID3DBlob *compile_hlsl(const char *entry, const char *target)
{
    static pD3DCompile compile_fn;
    ID3DBlob *code = NULL, *errors = NULL;
    HRESULT hr;
    if (compile_fn == NULL) {
        HMODULE m = LoadLibraryExW(L"d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
        FARPROC p = m != NULL ? GetProcAddress(m, "D3DCompile") : NULL;
        if (p == NULL) return NULL;
        memcpy(&compile_fn, &p, sizeof(compile_fn));
    }
    hr = compile_fn(k_hlsl, sizeof(k_hlsl) - 1u, "test.hlsl", NULL, NULL, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
                    &code, &errors);
    if (FAILED(hr)) {
        if (errors != NULL) fprintf(stderr, "%s\n", (const char *)ID3D10Blob_GetBufferPointer(errors));
        code = NULL;
    }
    if (errors != NULL) ID3D10Blob_Release(errors);
    return code;
}

/* ---- fixture -------------------------------------------------------------------------------------- */

typedef struct DLog {
    int warnings;
    char last[512];
} DLog;

static void dlog_write(void *user, const LnvLogRecord *rec)
{
    DLog *l = (DLog *)user;
    l->warnings++;
    (void)snprintf(l->last, sizeof(l->last), "%s", rec->message);
}

typedef struct DFx {
    LnvContext *ctx;
    LnvLogSink sink;
    DLog log;
    LnvGpuDevice *dev;
    ID3DBlob *vs, *ps_color, *ps_tex;
    LnvGpuShader vs_h, ps_color_h, ps_tex_h;
    LnvGpuPipeline color, color_blend, tex;
    LnvGpuSampler nearest;
    LnvGpuTexture rt;
    LnvGpuBuffer rb;
} DFx;

static const LnvGpuBindingDecl k_ub = {0, 0, LNV_GPU_BINDING_UNIFORM_BUFFER, 32, 0};
static const LnvGpuBindingDecl k_tex_bindings[] = {{1, 0, LNV_GPU_BINDING_TEXTURE, 0, 0}, {1, 1, LNV_GPU_BINDING_SAMPLER, 0, 0}};
static const LnvGpuVertexBufferLayout k_vb_layout = {16, LNV_GPU_STEP_VERTEX};
static const LnvGpuVertexAttribute k_attrs[] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT2, 8, 0}};

static LnvGpuShader dfx_shader(DFx *f, ID3DBlob *blob, LnvGpuShaderStage stage, const LnvGpuBindingDecl *b, uint32_t n)
{
    LnvGpuShaderDesc d;
    LnvGpuShader s = {0};
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.stage = stage;
    d.format = LNV_GPU_SHADER_DXBC;
    d.code = ID3D10Blob_GetBufferPointer(blob);
    d.code_size = ID3D10Blob_GetBufferSize(blob);
    d.bindings = b;
    d.binding_count = n;
    (void)lnv_gpu_shader_create(f->dev, &d, &s);
    return s;
}

static LnvGpuPipeline dfx_pipeline(DFx *f, LnvGpuShader fs, bool blend)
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
    d.vertex_shader = f->vs_h;
    d.fragment_shader = fs;
    d.vertex_buffers = &k_vb_layout;
    d.vertex_buffer_count = 1;
    d.attributes = k_attrs;
    d.attribute_count = 2;
    d.color_targets = &t;
    d.color_target_count = 1;
    d.debug_name = blend ? "blend" : "solid";
    (void)lnv_gpu_pipeline_create(f->dev, &d, &p);
    return p;
}

/* Create the standard objects; `import` NULL = create a WARP device (debug layer when installed). */
static bool dfx_setup(DFx *f)
{
    LnvGpuTextureDesc td;
    LnvGpuSamplerDesc sd;
    LnvGpuBufferDesc bd;
    f->vs = compile_hlsl("vs_main", "vs_5_0");
    f->ps_color = compile_hlsl("ps_color", "ps_5_0");
    f->ps_tex = compile_hlsl("ps_tex", "ps_5_0");
    if (f->vs == NULL || f->ps_color == NULL || f->ps_tex == NULL) return false;
    f->vs_h = dfx_shader(f, f->vs, LNV_GPU_STAGE_VERTEX, &k_ub, 1);
    f->ps_color_h = dfx_shader(f, f->ps_color, LNV_GPU_STAGE_FRAGMENT, &k_ub, 1);
    f->ps_tex_h = dfx_shader(f, f->ps_tex, LNV_GPU_STAGE_FRAGMENT, k_tex_bindings, 2);
    f->color = dfx_pipeline(f, f->ps_color_h, false);
    f->color_blend = dfx_pipeline(f, f->ps_color_h, true);
    f->tex = dfx_pipeline(f, f->ps_tex_h, false);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.debug_name = "nearest";
    (void)lnv_gpu_sampler_create(f->dev, &sd, &f->nearest);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 64;
    td.height = 64;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    td.debug_name = "rt";
    (void)lnv_gpu_texture_create(f->dev, &td, NULL, &f->rt);
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * 64u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "readback";
    (void)lnv_gpu_buffer_create(f->dev, &bd, NULL, &f->rb);
    return f->vs_h.id && f->ps_color_h.id && f->ps_tex_h.id && f->color.id && f->color_blend.id && f->tex.id &&
           f->nearest.id && f->rt.id && f->rb.id;
}

static bool dfx_init(DFx *f)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    memset(f, 0, sizeof(*f));
    f->sink.write = dlog_write;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE | LNV_GPU_DEVICE_DEBUG;
    {   /* LNV_TEST_D3D11_HARDWARE=1 runs the same tests on the default hardware adapter */
        char buf[8];
        if (GetEnvironmentVariableA("LNV_TEST_D3D11_HARDWARE", buf, sizeof(buf)) > 0 && buf[0] == '1') {
            dd.flags = LNV_GPU_DEVICE_REQUIRE_HARDWARE | LNV_GPU_DEVICE_DEBUG;
        }
    }
    if (lnv_gpu_device_create(f->ctx, &dd, &f->dev) != LNV_OK) {
        fprintf(stderr, "  device: %s\n", lnv_context_last_error(f->ctx));
        return false;
    }
    return dfx_setup(f);
}

/* Fails the test for every warning or error the D3D11 debug layer stored (if it is active). */
static void check_debug_layer(LnvGpuDevice *dev, int line)
{
    ID3D11Device *d3d = lnv_gpu_d3d11_device(dev);
    ID3D11InfoQueue *q = NULL;
    UINT64 i, n;
    if (d3d == NULL || FAILED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&q))) return;
    n = ID3D11InfoQueue_GetNumStoredMessages(q);
    for (i = 0; i < n; ++i) {
        SIZE_T len = 0;
        D3D11_MESSAGE *m;
        (void)ID3D11InfoQueue_GetMessage(q, i, NULL, &len);
        m = (D3D11_MESSAGE *)malloc(len);
        if (m == NULL) break;
        if (SUCCEEDED(ID3D11InfoQueue_GetMessage(q, i, m, &len)) && m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
            lnv_test_failf(__FILE__, line, "D3D11 debug layer: %.*s", (int)m->DescriptionByteLength, m->pDescription);
        }
        free(m);
    }
    ID3D11InfoQueue_ClearStoredMessages(q);
    ID3D11InfoQueue_Release(q);
}

static void dfx_destroy_objects(DFx *f)
{
    lnv_gpu_pipeline_destroy(f->dev, f->color);
    lnv_gpu_pipeline_destroy(f->dev, f->color_blend);
    lnv_gpu_pipeline_destroy(f->dev, f->tex);
    lnv_gpu_shader_destroy(f->dev, f->vs_h);
    lnv_gpu_shader_destroy(f->dev, f->ps_color_h);
    lnv_gpu_shader_destroy(f->dev, f->ps_tex_h);
    lnv_gpu_sampler_destroy(f->dev, f->nearest);
    lnv_gpu_texture_destroy(f->dev, f->rt);
    lnv_gpu_buffer_destroy(f->dev, f->rb);
    if (f->vs != NULL) ID3D10Blob_Release(f->vs);
    if (f->ps_color != NULL) ID3D10Blob_Release(f->ps_color);
    if (f->ps_tex != NULL) ID3D10Blob_Release(f->ps_tex);
    f->vs = f->ps_color = f->ps_tex = NULL;
}

static void dfx_destroy(DFx *f, int line)
{
    if (f->dev != NULL) {
        (void)lnv_gpu_wait_idle(f->dev);
        check_debug_layer(f->dev, line);
    }
    dfx_destroy_objects(f);
    lnv_gpu_device_destroy(f->dev);
    lnv_context_destroy(f->ctx);
}

/* ---- helpers ------------------------------------------------------------------------------------- */

typedef struct Vtx { float x, y, u, v; } Vtx;
typedef struct Params { float color[4]; float offset[4]; } Params;

/* Two triangles covering [x0,x1] x [y0,y1] in NDC; uv (0,0) at the top-left corner. */
static void quad(Vtx *v, float x0, float y0, float x1, float y1)
{
    Vtx tl = {x0, y1, 0, 0}, tr = {x1, y1, 1, 0}, bl = {x0, y0, 0, 1}, br = {x1, y0, 1, 1};
    v[0] = tl; v[1] = tr; v[2] = bl;
    v[3] = bl; v[4] = tr; v[5] = br;
}

static LnvGpuCommandBuffer *begin_rt_pass(DFx *f, float r, float g, float b, float a)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    if (lnv_gpu_acquire_command_buffer(f->dev, &cmd) != LNV_OK) return NULL;
    memset(&att, 0, sizeof(att));
    att.texture = f->rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.clear[0] = r;
    att.clear[1] = g;
    att.clear[2] = b;
    att.clear[3] = a;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    return cmd;
}

/* Copy the 64x64 render target to `px` (RGBA8, tightly packed) through the readback buffer. */
static bool read_rt(DFx *f, unsigned char *px)
{
    LnvGpuCommandBuffer *cmd = NULL;
    static unsigned char raw[256 * 64];
    int y;
    if (lnv_gpu_begin_frame(f->dev, NULL) != LNV_OK || lnv_gpu_acquire_command_buffer(f->dev, &cmd) != LNV_OK) return false;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, f->rt, NULL, f->rb, 0, 256);
    if (lnv_gpu_submit(f->dev, cmd) != LNV_OK || lnv_gpu_end_frame(f->dev) != LNV_OK) return false;
    if (lnv_gpu_buffer_read(f->dev, f->rb, 0, raw, sizeof(raw)) != LNV_ERR_BUSY) {
        /* WARP may finish immediately; either way the read below must succeed after waiting */
    }
    if (lnv_gpu_wait_idle(f->dev) != LNV_OK) return false;
    if (lnv_gpu_buffer_read(f->dev, f->rb, 0, raw, sizeof(raw)) != LNV_OK) return false;
    for (y = 0; y < 64; ++y) memcpy(px + y * 256, raw + y * 256, 256);
    return true;
}

static bool px_near(const unsigned char *px, int x, int y, int r, int g, int b, int a)
{
    const unsigned char *p = px + (y * 64 + x) * 4;
    int d0 = p[0] - r, d1 = p[1] - g, d2 = p[2] - b, d3 = p[3] - a;
    return d0 >= -1 && d0 <= 1 && d1 >= -1 && d1 <= 1 && d2 >= -1 && d2 <= 1 && d3 >= -1 && d3 <= 1;
}

#define CHECK_PX(px, x, y, r, g, b, a)                                                                        \
    do {                                                                                                     \
        if (!px_near((px), (x), (y), (r), (g), (b), (a))) {                                                  \
            const unsigned char *p_ = (px) + ((y) * 64 + (x)) * 4;                                           \
            lnv_test_failf(__FILE__, __LINE__, "pixel (%d,%d) = (%d,%d,%d,%d), expected (%d,%d,%d,%d)", (x), (y), \
                           p_[0], p_[1], p_[2], p_[3], (r), (g), (b), (a));                                  \
        }                                                                                                    \
    } while (0)

/* ---- tests --------------------------------------------------------------------------------------------- */

static void test_d3d11_device(void)
{
    DFx f;
    LnvGpuCaps caps;
    LnvGpuDevice *any = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LNV_REQUIRE(dfx_init(&f));
    lnv_gpu_device_caps(f.dev, &caps);
    printf("  test device: '%s' driver %s (%s)\n", caps.device_name, caps.driver_version, caps.software ? "software" : "hardware");
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11 && caps.shader_format == LNV_GPU_SHADER_DXBC);
    LNV_CHECK(caps.device_name[0] != '\0');
    LNV_CHECK(caps.max_texture_2d == 16384 && caps.uniform_offset_alignment == 256);
    LNV_CHECK(caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO));
    LNV_CHECK(lnv_gpu_d3d11_device(f.dev) != NULL && lnv_gpu_d3d11_context(f.dev) != NULL);
    /* AUTO picks D3D11 on Windows: a hardware adapter if there is one, otherwise WARP with a warning */
    LNV_CHECK_OK(lnv_gpu_device_create(f.ctx, &dd, &any));
    if (any != NULL) {
        lnv_gpu_device_caps(any, &caps);
        printf("  AUTO: '%s' (%s)\n", caps.device_name, caps.software ? "software" : "hardware");
        LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11);
        lnv_gpu_device_destroy(any);
    }
    dfx_destroy(&f, __LINE__);
}

static void test_d3d11_clear(void)
{
    DFx f;
    static unsigned char px[64 * 64 * 4];
    LnvGpuCommandBuffer *cmd;
    LNV_REQUIRE(dfx_init(&f));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = begin_rt_pass(&f, 0.25f, 0.5f, 0.75f, 1.0f);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(read_rt(&f, px));
    CHECK_PX(px, 0, 0, 64, 128, 191, 255);
    CHECK_PX(px, 63, 63, 64, 128, 191, 255);
    dfx_destroy(&f, __LINE__);
}

static void test_d3d11_uniform_quad(void)
{
    DFx f;
    static unsigned char px[64 * 64 * 4];
    LnvGpuCommandBuffer *cmd;
    LnvGpuTransient vt;
    Params p;
    LNV_REQUIRE(dfx_init(&f));
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    quad((Vtx *)vt.data, -0.5f, -0.5f, 0.5f, 0.5f);   /* pixels 16..47 */
    cmd = begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    p.color[0] = 1.0f;
    p.color[3] = 1.0f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    /* second draw: same vertices moved up-right by 0.5 NDC (16 px), green */
    p.color[0] = 0.0f;
    p.color[1] = 1.0f;
    p.offset[0] = 0.5f;
    p.offset[1] = 0.5f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(read_rt(&f, px));
    CHECK_PX(px, 2, 2, 0, 0, 0, 255);          /* outside both */
    CHECK_PX(px, 20, 44, 255, 0, 0, 255);      /* red only (bottom-left part) */
    CHECK_PX(px, 40, 24, 0, 255, 0, 255);      /* green drawn last over red */
    CHECK_PX(px, 60, 4, 0, 255, 0, 255);       /* green only (top-right) */
    CHECK_PX(px, 60, 60, 0, 0, 0, 255);
    dfx_destroy(&f, __LINE__);
}

static void test_d3d11_texture(void)
{
    DFx f;
    static unsigned char px[64 * 64 * 4];
    static const unsigned char texels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    static const unsigned char black[4] = {0, 0, 0, 255};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuTextureRegion one;
    LnvGpuTexture tex = {0};
    int round;
    LNV_REQUIRE(dfx_init(&f));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 2;
    td.height = 2;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "2x2";
    init.data = texels;
    init.row_pitch = 8;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &tex) == LNV_OK);
    for (round = 0; round < 2; ++round) {
        LnvGpuCommandBuffer *cmd;
        LnvGpuTransient vt;
        LnvGpuBindGroupEntry e[2];
        LnvGpuBindGroupDesc g;
        Params p;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        if (round == 1) {   /* replace the bottom-right texel */
            one.mip = 0;
            one.x = 1;
            one.y = 1;
            one.width = 1;
            one.height = 1;
            LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, tex, &one, black, 4));
        }
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
        quad((Vtx *)vt.data, -1, -1, 1, 1);
        cmd = begin_rt_pass(&f, 0, 0, 0, 0);
        LNV_REQUIRE(cmd != NULL);
        lnv_gpu_cmd_set_pipeline(cmd, f.tex);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        memset(&p, 0, sizeof(p));
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
        memset(e, 0, sizeof(e));
        e[0].binding = 0;
        e[0].texture = tex;
        e[1].binding = 1;
        e[1].sampler = f.nearest;
        g.entries = e;
        g.entry_count = 2;
        lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_REQUIRE(read_rt(&f, px));
        CHECK_PX(px, 16, 16, 255, 0, 0, 255);
        CHECK_PX(px, 48, 16, 0, 255, 0, 255);
        CHECK_PX(px, 16, 48, 0, 0, 255, 255);
        if (round == 0) CHECK_PX(px, 48, 48, 255, 255, 255, 255);
        else CHECK_PX(px, 48, 48, 0, 0, 0, 255);
    }
    lnv_gpu_texture_destroy(f.dev, tex);
    dfx_destroy(&f, __LINE__);
}

static void test_d3d11_indexed_scissor_blend(void)
{
    DFx f;
    static unsigned char px[64 * 64 * 4];
    static const Vtx verts[4] = {{-1, 1, 0, 0}, {1, 1, 1, 0}, {1, -1, 1, 1}, {-1, -1, 0, 1}};
    static const uint16_t idx[6] = {0, 1, 2, 0, 2, 3};
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0}, ib = {0};
    LnvGpuCommandBuffer *cmd;
    Params p;
    LNV_REQUIRE(dfx_init(&f));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(verts);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    bd.debug_name = "quad-vb";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, verts, &vb) == LNV_OK);
    bd.byte_size = sizeof(idx);
    bd.usage = LNV_GPU_BUFFER_INDEX;
    bd.debug_name = "quad-ib";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, idx, &ib) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    cmd = begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color_blend);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vb, 0);
    lnv_gpu_cmd_set_index_buffer(cmd, ib, 0, LNV_GPU_INDEX_U16);
    lnv_gpu_cmd_set_scissor(cmd, 0, 0, 32, 64);   /* left half */
    memset(&p, 0, sizeof(p));
    p.color[0] = p.color[1] = p.color[2] = 1.0f;
    p.color[3] = 0.5f;
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw_indexed(cmd, 6, 1, 0, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(read_rt(&f, px));
    CHECK_PX(px, 10, 30, 128, 128, 128, 255);   /* white at 50% over black; alpha 0.5 + 1 x 0.5 */
    CHECK_PX(px, 31, 63, 128, 128, 128, 255);
    CHECK_PX(px, 32, 0, 0, 0, 0, 255);          /* outside the scissor */
    CHECK_PX(px, 50, 30, 0, 0, 0, 255);
    lnv_gpu_buffer_destroy(f.dev, vb);
    lnv_gpu_buffer_destroy(f.dev, ib);
    dfx_destroy(&f, __LINE__);
}

/* A uniform buffer in GPU memory, bound at offset 256 (constant-buffer offsetting), filled by an update. */
static void test_d3d11_gpu_uniforms_and_copies(void)
{
    DFx f;
    static unsigned char px[64 * 64 * 4];
    LnvGpuBufferDesc bd;
    LnvGpuBuffer ub = {0}, src = {0}, back = {0};
    LnvGpuBindGroupEntry e;
    LnvGpuBindGroupDesc g;
    LnvGpuTransient vt;
    LnvGpuCommandBuffer *cmd;
    Params p;
    uint32_t data[64], out[64], i;
    LNV_REQUIRE(dfx_init(&f));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 272;   /* not a multiple of 256: the backend rounds its constant buffer up */
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_DST;
    bd.debug_name = "ubo";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ub) == LNV_OK);
    bd.byte_size = sizeof(data);
    bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    bd.debug_name = "src";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &src) == LNV_OK);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "back";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &back) == LNV_OK);
    for (i = 0; i < 64; ++i) data[i] = 0xC0FFEE00u + i;

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    memset(&p, 0, sizeof(p));
    p.color[2] = 1.0f;
    p.color[3] = 1.0f;
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, ub, 256, &p, 16));   /* only `color`: offset stays 0 */
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, src, 0, data, sizeof(data)));
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    quad((Vtx *)vt.data, -1, -1, 1, 1);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    lnv_gpu_cmd_copy_buffer(cmd, src, 0, back, 0, sizeof(data));
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    cmd = begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&e, 0, sizeof(e));
    e.binding = 0;
    e.buffer = ub;
    e.offset = 256;
    e.range = 16;   /* the shader reads 32: rejected below, then fixed */
    g.entries = &e;
    g.entry_count = 1;
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "binds 16 bytes; the shader reads 32") != NULL);
    cmd = begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    e.range = 0;   /* to the end: 16 bytes are left after 256 ... */
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_INVALID_ARGUMENT);   /* ... still less than 32 */
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, back, 0, out, sizeof(out)));
    LNV_CHECK(memcmp(out, data, sizeof(data)) == 0);
    lnv_gpu_buffer_destroy(f.dev, ub);

    /* now a buffer large enough: 512 bytes, color at 256, offset zeros after it */
    bd.byte_size = 512;
    bd.usage = LNV_GPU_BUFFER_UNIFORM | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.debug_name = "ubo2";
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ub) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_buffer_update(f.dev, ub, 256, &p, sizeof(p)));
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    quad((Vtx *)vt.data, -1, -1, 1, 1);
    cmd = begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    e.buffer = ub;
    e.range = 32;
    lnv_gpu_cmd_set_bind_group(cmd, 0, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(read_rt(&f, px));
    CHECK_PX(px, 32, 32, 0, 0, 255, 255);
    lnv_gpu_buffer_destroy(f.dev, ub);
    lnv_gpu_buffer_destroy(f.dev, src);
    lnv_gpu_buffer_destroy(f.dev, back);
    dfx_destroy(&f, __LINE__);
}

/* Many frames with temporary render targets and readbacks: exercises event queries, deferred
 * destruction on the real backend and staging readbacks. */
static void test_d3d11_frames(void)
{
    DFx f;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer rb = {0};
    uint32_t frame, bad = 0;
    LNV_REQUIRE(dfx_init(&f));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    td.width = 16;
    td.height = 16;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = 256u * 16u;
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb) == LNV_OK);
    for (frame = 1; frame <= 300; ++frame) {
        LnvGpuTexture t = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &t) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = t;
        att.clear[0] = (float)(frame % 256u) / 255.0f;   /* red channel encodes the frame */
        att.clear[3] = 1.0f;
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        if (frame % 50u == 0) lnv_gpu_cmd_copy_texture_to_buffer(cmd, t, NULL, rb, 0, 256);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        lnv_gpu_texture_destroy(f.dev, t);   /* still used by this frame: released later */
        LNV_REQUIRE(lnv_gpu_end_frame(f.dev) == LNV_OK);
        if (frame % 50u == 0) {
            unsigned char texel[4];
            LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_buffer_read(f.dev, rb, 256u * 7u + 4u * 9u, texel, 4) == LNV_OK);
            if (texel[2] != (unsigned char)(frame % 256u) || texel[3] != 255) bad++;   /* BGRA */
        }
    }
    LNV_CHECK_EQ_U64(bad, 0);
    lnv_gpu_buffer_destroy(f.dev, rb);
    dfx_destroy(&f, __LINE__);
}

static LRESULT CALLBACK test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void test_d3d11_swapchain(void)
{
    DFx f;
    WNDCLASSW wc;
    HWND hwnd;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc td;
    int i;
    LNV_REQUIRE(dfx_init(&f));
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = test_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectTestWindow";
    (void)RegisterClassW(&wc);
    hwnd = CreateWindowExW(0, L"LunivectTestWindow", L"lunivect test", WS_OVERLAPPEDWINDOW, 0, 0, 200, 150, NULL, NULL,
                           wc.hInstance, NULL);   /* never shown */
    LNV_REQUIRE(hwnd != NULL);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 128;
    sd.height = 96;
    sd.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;   /* flip model: UNORM buffers with an sRGB view */
    sd.present_mode = LNV_GPU_PRESENT_MAILBOX;
    sd.debug_name = "test window";
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
    LNV_REQUIRE(sc != NULL);
    for (i = 0; i < 6; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        if (i == 3) LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 64, 48));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
        LNV_CHECK(td.width == (i < 3 ? 128u : 64u) && td.format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.clear[1] = 0.5f;
        att.clear[3] = 1.0f;
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));   /* minimized */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    lnv_gpu_swapchain_destroy(sc);
    sd.surface.kind = LNV_NATIVE_SURFACE_WAYLAND;   /* not a D3D11 surface */
    sd.surface.display = hwnd;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "need a win32 surface") != NULL);
    dfx_destroy(&f, __LINE__);
    DestroyWindow(hwnd);
}

/* ---- Embedded mode: host state must be identical after Lunivect rendered (05-context §4.1) ---------- */

typedef struct HostState {
    ID3D11InputLayout *layout;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    ID3D11Buffer *vb[4];
    UINT stride[4], offset[4];
    ID3D11Buffer *ib;
    DXGI_FORMAT ib_format;
    UINT ib_offset;
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11GeometryShader *gs;
    ID3D11Buffer *vs_cb[14], *ps_cb[14];
    UINT vs_first[14], vs_num[14], ps_first[14], ps_num[14];
    ID3D11ShaderResourceView *vs_srv[16], *ps_srv[16];
    ID3D11SamplerState *vs_smp[16], *ps_smp[16];
    ID3D11RasterizerState *rs;
    UINT nvp, nsc;
    D3D11_VIEWPORT vp[16];
    D3D11_RECT sc[16];
    ID3D11BlendState *bs;
    FLOAT factor[4];
    UINT mask;
    ID3D11DepthStencilState *dss;
    UINT ref;
    ID3D11RenderTargetView *rtv[8];
    ID3D11DepthStencilView *dsv;
} HostState;

static void host_capture(ID3D11DeviceContext *c, ID3D11DeviceContext1 *c1, HostState *s)
{
    memset(s, 0, sizeof(*s));
    ID3D11DeviceContext_IAGetInputLayout(c, &s->layout);
    ID3D11DeviceContext_IAGetPrimitiveTopology(c, &s->topology);
    ID3D11DeviceContext_IAGetVertexBuffers(c, 0, 4, s->vb, s->stride, s->offset);
    ID3D11DeviceContext_IAGetIndexBuffer(c, &s->ib, &s->ib_format, &s->ib_offset);
    ID3D11DeviceContext_VSGetShader(c, &s->vs, NULL, NULL);
    ID3D11DeviceContext_PSGetShader(c, &s->ps, NULL, NULL);
    ID3D11DeviceContext_GSGetShader(c, &s->gs, NULL, NULL);
    ID3D11DeviceContext1_VSGetConstantBuffers1(c1, 0, 14, s->vs_cb, s->vs_first, s->vs_num);
    ID3D11DeviceContext1_PSGetConstantBuffers1(c1, 0, 14, s->ps_cb, s->ps_first, s->ps_num);
    ID3D11DeviceContext_VSGetShaderResources(c, 0, 16, s->vs_srv);
    ID3D11DeviceContext_PSGetShaderResources(c, 0, 16, s->ps_srv);
    ID3D11DeviceContext_VSGetSamplers(c, 0, 16, s->vs_smp);
    ID3D11DeviceContext_PSGetSamplers(c, 0, 16, s->ps_smp);
    ID3D11DeviceContext_RSGetState(c, &s->rs);
    s->nvp = 16;
    ID3D11DeviceContext_RSGetViewports(c, &s->nvp, s->vp);
    s->nsc = 16;
    ID3D11DeviceContext_RSGetScissorRects(c, &s->nsc, s->sc);
    ID3D11DeviceContext_OMGetBlendState(c, &s->bs, s->factor, &s->mask);
    ID3D11DeviceContext_OMGetDepthStencilState(c, &s->dss, &s->ref);
    ID3D11DeviceContext_OMGetRenderTargets(c, 8, s->rtv, &s->dsv);
}

#define HS_RELEASE(p) do { if ((p) != NULL) { IUnknown_Release((IUnknown *)(p)); (p) = NULL; } } while (0)

static void host_release(HostState *s)
{
    int i;
    HS_RELEASE(s->layout);
    for (i = 0; i < 4; ++i) HS_RELEASE(s->vb[i]);
    HS_RELEASE(s->ib);
    HS_RELEASE(s->vs);
    HS_RELEASE(s->ps);
    HS_RELEASE(s->gs);
    for (i = 0; i < 14; ++i) {
        HS_RELEASE(s->vs_cb[i]);
        HS_RELEASE(s->ps_cb[i]);
    }
    for (i = 0; i < 16; ++i) {
        HS_RELEASE(s->vs_srv[i]);
        HS_RELEASE(s->ps_srv[i]);
        HS_RELEASE(s->vs_smp[i]);
        HS_RELEASE(s->ps_smp[i]);
    }
    HS_RELEASE(s->rs);
    HS_RELEASE(s->bs);
    HS_RELEASE(s->dss);
    for (i = 0; i < 8; ++i) HS_RELEASE(s->rtv[i]);
    HS_RELEASE(s->dsv);
}

/* Compare everything except the reference-counted pointers' counts. */
static int host_diff(const HostState *a, const HostState *b)
{
    int diffs = 0, i;
#define HS_CMP(field) if (memcmp(&a->field, &b->field, sizeof(a->field)) != 0) { fprintf(stderr, "  state differs: %s\n", #field); diffs++; }
    HS_CMP(layout) HS_CMP(topology) HS_CMP(vb) HS_CMP(stride) HS_CMP(offset) HS_CMP(ib) HS_CMP(ib_format) HS_CMP(ib_offset)
    HS_CMP(vs) HS_CMP(ps) HS_CMP(gs) HS_CMP(vs_cb) HS_CMP(ps_cb) HS_CMP(vs_first) HS_CMP(vs_num) HS_CMP(ps_first) HS_CMP(ps_num)
    HS_CMP(vs_srv) HS_CMP(ps_srv) HS_CMP(vs_smp) HS_CMP(ps_smp) HS_CMP(rs) HS_CMP(nvp) HS_CMP(nsc) HS_CMP(bs) HS_CMP(factor)
    HS_CMP(mask) HS_CMP(dss) HS_CMP(ref) HS_CMP(rtv) HS_CMP(dsv)
#undef HS_CMP
    for (i = 0; i < (int)a->nvp && i < 16; ++i) {
        if (memcmp(&a->vp[i], &b->vp[i], sizeof(a->vp[i])) != 0) diffs++;
    }
    for (i = 0; i < (int)a->nsc && i < 16; ++i) {
        if (memcmp(&a->sc[i], &b->sc[i], sizeof(a->sc[i])) != 0) diffs++;
    }
    return diffs;
}

static void test_d3d11_embed_state(void)
{
    DFx f;
    static unsigned char px[64 * 64 * 4];
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *c = NULL;
    ID3D11DeviceContext1 *c1 = NULL;
    ID3D11Texture2D *host_rt_tex = NULL, *host_tex = NULL;
    ID3D11RenderTargetView *host_rtv = NULL;
    ID3D11ShaderResourceView *host_srv = NULL;
    ID3D11SamplerState *host_smp = NULL;
    ID3D11RasterizerState *host_rs = NULL;
    ID3D11BlendState *host_bs = NULL;
    ID3D11Buffer *host_cb = NULL, *host_vb = NULL, *host_ib = NULL;
    ID3D11VertexShader *host_vs = NULL;
    ID3D11PixelShader *host_ps = NULL;
    D3D11_TEXTURE2D_DESC td;
    D3D11_BUFFER_DESC bd;
    D3D11_SAMPLER_DESC smd;
    D3D11_RASTERIZER_DESC rd;
    D3D11_BLEND_DESC bld;
    D3D11_VIEWPORT vp = {1, 2, 30, 28, 0.1f, 0.9f};
    D3D11_RECT scissor = {3, 4, 23, 25};
    FLOAT factor[4] = {0.1f, 0.2f, 0.3f, 0.4f};
    UINT stride = 12, offset = 4, first = 16, num = 16;
    HostState before, after;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvGpuD3D11Import imp;
    LnvGpuCommandBuffer *cmd;
    LnvGpuTransient vt;
    Params p;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc g;
    LnvGpuTextureDesc ltd;
    LnvGpuTextureData init;
    LnvGpuTexture tex = {0};
    static const unsigned char white[4] = {255, 255, 255, 255};
    ULONG refs_before, refs_after;

    /* the host's own device and a busy pipeline state */
    LNV_REQUIRE(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &dev, NULL, &c)));
    LNV_REQUIRE(SUCCEEDED(ID3D11DeviceContext_QueryInterface(c, &IID_ID3D11DeviceContext1, (void **)&c1)));
    memset(&td, 0, sizeof(td));
    td.Width = 32;
    td.Height = 32;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &host_rt_tex)));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &host_tex)));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)host_rt_tex, NULL, &host_rtv)));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)host_tex, NULL, &host_srv)));
    memset(&smd, 0, sizeof(smd));
    smd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smd.AddressU = smd.AddressV = smd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    smd.MaxLOD = D3D11_FLOAT32_MAX;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateSamplerState(dev, &smd, &host_smp)));
    memset(&rd, 0, sizeof(rd));
    rd.FillMode = D3D11_FILL_WIREFRAME;
    rd.CullMode = D3D11_CULL_BACK;
    rd.ScissorEnable = TRUE;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateRasterizerState(dev, &rd, &host_rs)));
    memset(&bld, 0, sizeof(bld));
    bld.RenderTarget[0].BlendEnable = TRUE;
    bld.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    bld.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bld.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO;
    bld.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bld.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateBlendState(dev, &bld, &host_bs)));
    memset(&bd, 0, sizeof(bd));
    bd.ByteWidth = 512;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &host_cb)));
    bd.ByteWidth = 256;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &host_vb)));
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &host_ib)));

    memset(&f, 0, sizeof(f));
    f.sink.write = dlog_write;
    f.sink.user = &f.log;
    f.sink.min_level = LNV_LOG_WARN;
    cd.log = &f.sink;
    LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
    f.vs = compile_hlsl("vs_main", "vs_5_0");
    f.ps_color = compile_hlsl("ps_color", "ps_5_0");
    LNV_REQUIRE(f.vs != NULL && f.ps_color != NULL);
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(f.vs), ID3D10Blob_GetBufferSize(f.vs),
                                                          NULL, &host_vs)));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(f.ps_color),
                                                         ID3D10Blob_GetBufferSize(f.ps_color), NULL, &host_ps)));
    ID3D11DeviceContext_OMSetRenderTargets(c, 1, &host_rtv, NULL);
    ID3D11DeviceContext_RSSetViewports(c, 1, &vp);
    ID3D11DeviceContext_RSSetScissorRects(c, 1, &scissor);
    ID3D11DeviceContext_RSSetState(c, host_rs);
    ID3D11DeviceContext_OMSetBlendState(c, host_bs, factor, 0x0F0Fu);
    ID3D11DeviceContext1_VSSetConstantBuffers1(c1, 5, 1, &host_cb, &first, &num);
    ID3D11DeviceContext_PSSetShaderResources(c, 3, 1, &host_srv);
    ID3D11DeviceContext_PSSetShaderResources(c, 0, 1, &host_srv);   /* the slot Lunivect uses */
    ID3D11DeviceContext_PSSetSamplers(c, 2, 1, &host_smp);
    ID3D11DeviceContext_IASetPrimitiveTopology(c, D3D11_PRIMITIVE_TOPOLOGY_POINTLIST);
    ID3D11DeviceContext_IASetVertexBuffers(c, 1, 1, &host_vb, &stride, &offset);
    ID3D11DeviceContext_IASetIndexBuffer(c, host_ib, DXGI_FORMAT_R32_UINT, 8);
    ID3D11DeviceContext_VSSetShader(c, host_vs, NULL, 0);
    ID3D11DeviceContext_PSSetShader(c, host_ps, NULL, 0);
    host_capture(c, c1, &before);

    /* Lunivect renders a textured quad with uniforms on the host's context */
    ID3D11Device_AddRef(dev);
    refs_before = ID3D11Device_Release(dev);
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.device = (struct ID3D11Device *)dev;
    imp.immediate_context = (struct ID3D11DeviceContext *)c;
    LNV_REQUIRE(lnv_gpu_device_import_d3d11(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
    LNV_CHECK(lnv_gpu_d3d11_device(f.dev) == (struct ID3D11Device *)dev);
    ID3D10Blob_Release(f.vs);
    ID3D10Blob_Release(f.ps_color);
    f.vs = f.ps_color = NULL;
    LNV_REQUIRE(dfx_setup(&f));
    memset(&ltd, 0, sizeof(ltd));
    ltd.size = (uint32_t)sizeof(ltd);
    ltd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    ltd.width = 1;
    ltd.height = 1;
    ltd.usage = LNV_GPU_TEXTURE_SAMPLED;
    init.data = white;
    init.row_pitch = 4;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &ltd, &init, &tex) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    quad((Vtx *)vt.data, -1, -1, 1, 1);
    cmd = begin_rt_pass(&f, 0, 0, 0, 1);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.tex);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].texture = tex;
    e[1].binding = 1;
    e[1].sampler = f.nearest;
    g.entries = e;
    g.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    host_capture(c, c1, &after);
    LNV_CHECK_EQ_INT(host_diff(&before, &after), 0);
    host_release(&after);
    LNV_REQUIRE(read_rt(&f, px));   /* and it really drew */
    CHECK_PX(px, 32, 32, 255, 255, 255, 255);
    host_capture(c, c1, &after);
    LNV_CHECK_EQ_INT(host_diff(&before, &after), 0);   /* readback work preserves state too */
    host_release(&after);
    host_release(&before);

    lnv_gpu_texture_destroy(f.dev, tex);
    dfx_destroy_objects(&f);
    lnv_gpu_device_destroy(f.dev);
    lnv_context_destroy(f.ctx);
    ID3D11Device_AddRef(dev);
    refs_after = ID3D11Device_Release(dev);
    LNV_CHECK_EQ_U64(refs_after, refs_before);   /* Lunivect gave back every reference it took */
    HS_RELEASE(host_vs);
    HS_RELEASE(host_ps);
    HS_RELEASE(host_cb);
    HS_RELEASE(host_vb);
    HS_RELEASE(host_ib);
    HS_RELEASE(host_bs);
    HS_RELEASE(host_rs);
    HS_RELEASE(host_smp);
    HS_RELEASE(host_srv);
    HS_RELEASE(host_rtv);
    HS_RELEASE(host_tex);
    HS_RELEASE(host_rt_tex);
    HS_RELEASE(c1);
    ID3D11DeviceContext_ClearState(c);
    HS_RELEASE(c);
    HS_RELEASE(dev);
}

LNV_TEST_SUITE(gpu_d3d11) = {
    {"gpu.d3d11.device", test_d3d11_device},
    {"gpu.d3d11.clear", test_d3d11_clear},
    {"gpu.d3d11.uniform_quad", test_d3d11_uniform_quad},
    {"gpu.d3d11.texture", test_d3d11_texture},
    {"gpu.d3d11.indexed_scissor_blend", test_d3d11_indexed_scissor_blend},
    {"gpu.d3d11.gpu_uniforms_and_copies", test_d3d11_gpu_uniforms_and_copies},
    {"gpu.d3d11.frames", test_d3d11_frames},
    {"gpu.d3d11.swapchain", test_d3d11_swapchain},
    {"gpu.d3d11.embed_state", test_d3d11_embed_state},
};
LNV_TEST_SUITE_COUNT(gpu_d3d11);
