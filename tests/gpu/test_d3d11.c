/*
 * Tests: Direct3D 11 specifics (T1-GPU-02): device and adapter selection, swapchains, and embedding
 * into a host's device and context. The rendering tests shared with the other backends are in
 * test_render.c (gpu.d3d11.<name>); render_fx.h describes the fixture and its environment switches.
 * SPDX-License-Identifier: MIT
 */
#include "render_fx.h"
#include "lunivect/gpu_d3d11.h"
#include "shaders/generated/basic.h"

#define COBJMACROS
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <d3d11on12.h>
#include <d3d12.h>
#include <dxgi1_4.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_d3d11_device(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuDevice *any = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    const bool had_dcomp = GetModuleHandleW(L"dcomp.dll") != NULL; /* another test of this process has used it (KI-360) */
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    /* RFC-0030: querying caps must NOT load dcomp.dll when no transparent swapchain is created. */
    LNV_CHECK(had_dcomp || GetModuleHandleW(L"dcomp.dll") == NULL);
    printf("  test device: '%s' driver %s (%s)\n", caps.device_name, caps.driver_version, caps.software ? "software" : "hardware");
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11 && caps.shader_format == LNV_GPU_SHADER_DXBC);
    LNV_CHECK((caps.features & (LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
                                LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE)) ==
              (LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
               LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE));
    LNV_CHECK(caps.max_uniform_block_size == LNV_GPU_MAX_UNIFORM_SIZE && caps.max_anisotropy == 16u);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_BGRA8_UNORM) &
               (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
                LNV_GPU_FORMAT_FEATURE_SWAPCHAIN)) ==
              (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
               LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE |
               LNV_GPU_FORMAT_FEATURE_SWAPCHAIN));
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA32_FLOAT) & LNV_GPU_FORMAT_FEATURE_BLENDABLE) == 0u);
    LNV_CHECK(caps.device_name[0] != '\0');
    LNV_CHECK(caps.max_texture_2d == 16384 && caps.uniform_offset_alignment == 256);
    LNV_CHECK(caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO));
    LNV_CHECK(lnv_gpu_d3d11_device(f.dev) != NULL && lnv_gpu_d3d11_context(f.dev) != NULL);
    /* AUTO picks D3D11 on Windows: a hardware adapter if there is one, otherwise WARP with a warning */
    LNV_CHECK_OK(lnv_gpu_device_create(f.ctx, &dd, &any));
    if (any != NULL) {
        caps = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(any, &caps));
        printf("  AUTO: '%s' (%s)\n", caps.device_name, caps.software ? "software" : "hardware");
        LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11);
        lnv_gpu_device_destroy(any);
    }
    f.log.warnings = 0;   /* the WARP fallback warning on machines without a GPU is expected here */
    render_fx_destroy(&f, __LINE__);
}

static LRESULT CALLBACK test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void test_d3d11_swapchain(void)
{
    RenderFx f;
    WNDCLASSW wc;
    HWND hwnd;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc td;
    int i;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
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
        /* frame pacing: the frame-latency object; a second wait keeps the slot and returns at once */
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
        LNV_CHECK(td.width == (i < 3 ? 128u : 64u) && td.format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.clear[1] = 0.5f;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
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
    render_fx_destroy(&f, __LINE__);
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
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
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

    LNV_REQUIRE(render_fx_context(&f));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateVertexShader(dev, lnv_shader_basic_vs_main_dxbc, sizeof(lnv_shader_basic_vs_main_dxbc),
                                                          NULL, &host_vs)));
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreatePixelShader(dev, lnv_shader_basic_ps_color_dxbc, sizeof(lnv_shader_basic_ps_color_dxbc),
                                                         NULL, &host_ps)));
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
    LNV_REQUIRE(render_fx_setup(&f));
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
    render_quad((Vtx *)vt.data, -1, -1, 1, 1);
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 1);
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
    LNV_REQUIRE(render_read_rt(&f, px));   /* and it really drew */
    CHECK_PX(px, 32, 32, 255, 255, 255, 255);
    host_capture(c, c1, &after);
    LNV_CHECK_EQ_INT(host_diff(&before, &after), 0);   /* readback work preserves state too */
    host_release(&after);
    host_release(&before);

    lnv_gpu_texture_destroy(f.dev, tex);
    render_fx_destroy_objects(&f);
    lnv_gpu_device_destroy(f.dev);
    LNV_CHECK_EQ_INT(f.log.warnings, 0);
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

/* ---- device loss recovery (RFC-0001) and texture import ------------------------------------------ */

/* Expected failures are logged as "LNV_ERR_*" records, which the fixture does not count as warnings. */
#define EXPECT_RESULT(expr, code) LNV_CHECK_EQ_INT((expr), (code))

/* One frame: clear f->rt to black and draw a quad over pixels 16..47 in (r, g, b). The frame is
 * ended even when a call fails; returns the first error. */
static LnvResult draw_quad_frame(RenderFx *f, float r, float g, float b)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    LnvResult res = lnv_gpu_begin_frame(f->dev, NULL), e;
    if (res != LNV_OK) return res;
    res = lnv_gpu_frame_alloc(f->dev, 6 * sizeof(Vtx), 16, &vt);
    if (res == LNV_OK) res = lnv_gpu_acquire_command_buffer(f->dev, &cmd);
    if (res == LNV_OK) {
        render_quad((Vtx *)vt.data, -0.5f, -0.5f, 0.5f, 0.5f);
        memset(&att, 0, sizeof(att));
        att.texture = f->rt;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, f->color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        memset(&p, 0, sizeof(p));
        p.color[0] = r;
        p.color[1] = g;
        p.color[2] = b;
        p.color[3] = 1.0f;
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        res = lnv_gpu_submit(f->dev, cmd);
    }
    e = lnv_gpu_end_frame(f->dev);
    return res != LNV_OK ? res : e;
}

/* A created device: simulated loss, then recovery with the same handles on a new device. */
static void test_d3d11_recover(void)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    LNV_CHECK_OK(draw_quad_frame(&f, 1, 0, 0));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 255, 0, 0, 255);
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_DEVICE_LOST);
    EXPECT_RESULT(lnv_gpu_device_restore_d3d11(f.dev, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev) && lnv_gpu_device_generation(f.dev) == 1);
    LNV_CHECK(lnv_gpu_d3d11_device(f.dev) != NULL && lnv_gpu_d3d11_context(f.dev) != NULL);
    LNV_CHECK_OK(draw_quad_frame(&f, 0, 1, 0));   /* pipelines, render target and readback were recreated */
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 0, 255, 0, 255);
    CHECK_PX(px, 4, 4, 0, 0, 0, 255);
    render_fx_destroy(&f, __LINE__);   /* the debug layer of the new device stays quiet too */
}

/* Host for test_d3d11_embed_removed: D3D11 on 12 over a D3D12 WARP device, so that
 * ID3D12Device5::RemoveDevice removes the device for real (no driver reset needed). */
typedef struct Host11On12 {
    ID3D12Device *d12;
    ID3D12CommandQueue *queue;
    ID3D11Device *d11;
    ID3D11DeviceContext *ctx;
} Host11On12;

static void host11on12_destroy(Host11On12 *h)
{
    if (h->ctx != NULL) ID3D11DeviceContext_Release(h->ctx);
    if (h->d11 != NULL) ID3D11Device_Release(h->d11);
    if (h->queue != NULL) ID3D12CommandQueue_Release(h->queue);
    if (h->d12 != NULL) ID3D12Device_Release(h->d12);
    memset(h, 0, sizeof(*h));
}

static bool host11on12_create(Host11On12 *h)
{
    IDXGIFactory4 *factory = NULL;
    IDXGIAdapter *warp = NULL;
    D3D12_COMMAND_QUEUE_DESC qd;
    HRESULT hr;
    memset(h, 0, sizeof(*h));
    hr = CreateDXGIFactory1(&IID_IDXGIFactory4, (void **)&factory);
    if (SUCCEEDED(hr)) hr = IDXGIFactory4_EnumWarpAdapter(factory, &IID_IDXGIAdapter, (void **)&warp);
    if (SUCCEEDED(hr)) hr = D3D12CreateDevice((IUnknown *)warp, D3D_FEATURE_LEVEL_11_0, &IID_ID3D12Device, (void **)&h->d12);
    if (SUCCEEDED(hr)) {
        memset(&qd, 0, sizeof(qd));
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        hr = ID3D12Device_CreateCommandQueue(h->d12, &qd, &IID_ID3D12CommandQueue, (void **)&h->queue);
    }
    if (SUCCEEDED(hr)) {
        hr = D3D11On12CreateDevice((IUnknown *)h->d12, 0, NULL, 0, (IUnknown **)&h->queue, 1, 0, &h->d11, &h->ctx, NULL);
    }
    if (warp != NULL) IDXGIAdapter_Release(warp);
    if (factory != NULL) IDXGIFactory4_Release(factory);
    if (FAILED(hr)) {
        printf("  host setup (D3D12 WARP + D3D11On12) failed: HRESULT 0x%08lX\n", (unsigned long)hr);
        host11on12_destroy(h);
        return false;
    }
    return true;
}

static ULONG com_refs(IUnknown *o)
{
    IUnknown_AddRef(o);
    return IUnknown_Release(o);
}

/* Embedded device removed for real: Lunivect notices, the host reports the loss, tears the old
 * device down, creates a new one and restores Lunivect onto it (05-context §4.2). */
static void test_d3d11_embed_removed(void)
{
    RenderFx f;
    Host11On12 h;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuD3D11Import imp;
    ID3D12Device5 *d5 = NULL;
    ULONG refs_alone;
    LnvResult r;
    LNV_REQUIRE(host11on12_create(&h));
    refs_alone = com_refs((IUnknown *)h.d11);
    LNV_REQUIRE(render_fx_context(&f));
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.device = h.d11;
    imp.immediate_context = h.ctx;
    LNV_REQUIRE(lnv_gpu_device_import_d3d11(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
    LNV_REQUIRE(render_fx_setup(&f));
    LNV_CHECK_OK(draw_quad_frame(&f, 1, 0, 0));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 255, 0, 0, 255);

    LNV_REQUIRE(SUCCEEDED(ID3D12Device_QueryInterface(h.d12, &IID_ID3D12Device5, (void **)&d5)));
    ID3D12Device5_RemoveDevice(d5);
    ID3D12Device5_Release(d5);
    r = draw_quad_frame(&f, 0, 0, 1);
    if (r == LNV_OK) r = lnv_gpu_wait_idle(f.dev);
    LNV_CHECK_EQ_INT(r, LNV_ERR_DEVICE_LOST);
    LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
    EXPECT_RESULT(lnv_gpu_device_recover(f.dev), LNV_ERR_UNSUPPORTED);          /* the host restores an imported device */
    EXPECT_RESULT(lnv_gpu_device_restore_d3d11(f.dev, &imp), LNV_ERR_PRECONDITION);   /* the loss was not reported */
    LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));
    LNV_CHECK_EQ_U64(com_refs((IUnknown *)h.d11), refs_alone);   /* Lunivect let go of the old device */
    host11on12_destroy(&h);

    LNV_REQUIRE(host11on12_create(&h));
    imp.device = h.d11;
    imp.immediate_context = h.ctx;
    LNV_CHECK_OK(lnv_gpu_device_restore_d3d11(f.dev, &imp));
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev) && lnv_gpu_device_generation(f.dev) == 1);
    LNV_CHECK(lnv_gpu_d3d11_device(f.dev) == h.d11);
    LNV_CHECK_OK(draw_quad_frame(&f, 0, 1, 0));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 0, 255, 0, 255);
    CHECK_PX(px, 4, 4, 0, 0, 0, 255);
    render_fx_destroy(&f, __LINE__);
    host11on12_destroy(&h);
}

/* KI-065: exercise repeated D3D11On12 device removals across draw, empty-frame end_frame, and wait_idle
 * paths so removed-device guards before Execute/Signal/SetEventOnCompletion and teardown order stay covered. */
static void test_d3d11_embed_removed_cycles(void)
{
    int cycle;
    for (cycle = 0; cycle < 10; ++cycle) {
        RenderFx f;
        Host11On12 h;
        static unsigned char px[RT_SIZE * RT_SIZE * 4];
        LnvGpuD3D11Import imp;
        ID3D12Device5 *d5 = NULL;
        ULONG refs_alone;
        LnvResult r;
        LNV_REQUIRE(host11on12_create(&h));
        refs_alone = com_refs((IUnknown *)h.d11);
        LNV_REQUIRE(render_fx_context(&f));
        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = h.d11;
        imp.immediate_context = h.ctx;
        LNV_REQUIRE(lnv_gpu_device_import_d3d11(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
        LNV_REQUIRE(render_fx_setup(&f));
        LNV_CHECK_OK(draw_quad_frame(&f, 1, 0, 0));
        /* Drain frame 1 before simulating removal: on Windows Server 2025 d3d10warp.dll 10.0.26100.33648,
         * destroying a D3D12 WARP device while an earlier draw is still running on WARP's thread-pool
         * worker triggers an access violation inside d3d10warp.dll (KI-065). */
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        LNV_REQUIRE(SUCCEEDED(ID3D12Device_QueryInterface(h.d12, &IID_ID3D12Device5, (void **)&d5)));
        ID3D12Device5_RemoveDevice(d5);
        ID3D12Device5_Release(d5);

        if ((cycle % 3) == 0) {
            /* Submit + execute path on an already-removed imported device. */
            r = draw_quad_frame(&f, 0, 0, 1);
            if (r == LNV_OK) r = lnv_gpu_wait_idle(f.dev);
        } else if ((cycle % 3) == 1) {
            /* Empty frame (no submit/execute) reaching end_frame on a removed device. */
            r = lnv_gpu_begin_frame(f.dev, NULL);
            if (r == LNV_OK) r = lnv_gpu_end_frame(f.dev);
        } else {
            /* Direct wait_idle right after RemoveDevice without opening a new frame. */
            r = lnv_gpu_wait_idle(f.dev);
            if (r == LNV_OK) r = draw_quad_frame(&f, 0, 0, 1);
        }
        LNV_CHECK_EQ_INT(r, LNV_ERR_DEVICE_LOST);
        LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));
        LNV_CHECK_EQ_U64(com_refs((IUnknown *)h.d11), refs_alone);
        host11on12_destroy(&h);

        LNV_REQUIRE(host11on12_create(&h));
        imp.device = h.d11;
        imp.immediate_context = h.ctx;
        LNV_CHECK_OK(lnv_gpu_device_restore_d3d11(f.dev, &imp));
        LNV_CHECK_OK(draw_quad_frame(&f, 0, 1, 0));
        LNV_REQUIRE(render_read_rt(&f, px));
        CHECK_PX(px, 32, 32, 0, 255, 0, 255);
        render_fx_destroy(&f, __LINE__);
        host11on12_destroy(&h);
    }
}

static ID3D11Texture2D *host_texture(ID3D11Device *dev, UINT size, UINT bind, D3D11_USAGE usage, UINT cpu, const void *texels)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA init;
    ID3D11Texture2D *t = NULL;
    memset(&td, 0, sizeof(td));
    td.Width = size;
    td.Height = size;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = usage;
    td.BindFlags = bind;
    td.CPUAccessFlags = cpu;
    init.pSysMem = texels;
    init.SysMemPitch = size * 4u;
    init.SysMemSlicePitch = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, texels != NULL ? &init : NULL, &t))) return NULL;
    return t;
}

/* Host textures as a Lunivect render target and sampling source (lnv_gpu_texture_import_d3d11). */
static void test_d3d11_texture_import(void)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static unsigned char blue[8 * 8 * 4];
    ID3D11Device *dev;
    ID3D11DeviceContext *c;
    ID3D11Device *other = NULL;
    ID3D11Texture2D *host_rt, *host_src, *staging, *foreign = NULL;
    D3D11_MAPPED_SUBRESOURCE map;
    LnvGpuD3D11TextureImport ti;
    LnvGpuTexture t_rt = {0}, t_src = {0};
    LnvGpuCommandBuffer *cmd;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc g;
    Params p;
    int i;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    dev = lnv_gpu_d3d11_device(f.dev);
    c = lnv_gpu_d3d11_context(f.dev);
    for (i = 0; i < 8 * 8; ++i) {
        blue[i * 4 + 2] = 255;
        blue[i * 4 + 3] = 255;
    }
    host_rt = host_texture(dev, RT_SIZE, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, NULL);
    host_src = host_texture(dev, 8, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, blue);
    staging = host_texture(dev, RT_SIZE, 0, D3D11_USAGE_STAGING, D3D11_CPU_ACCESS_READ, NULL);
    LNV_REQUIRE(host_rt != NULL && host_src != NULL && staging != NULL);

    memset(&ti, 0, sizeof(ti));
    ti.size = (uint32_t)sizeof(ti);
    ti.texture = host_src;
    ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11(f.dev, &ti, &t_src), LNV_ERR_UNSUPPORTED);   /* no RENDER_TARGET bind flag */
    ti.usage = 0;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11(f.dev, &ti, &t_src), LNV_ERR_INVALID_ARGUMENT);
    if (SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0, NULL, 0, D3D11_SDK_VERSION, &other, NULL, NULL))) {
        foreign = host_texture(other, 8, D3D11_BIND_SHADER_RESOURCE, D3D11_USAGE_DEFAULT, 0, blue);
        ti.texture = foreign;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        EXPECT_RESULT(lnv_gpu_texture_import_d3d11(f.dev, &ti, &t_src), LNV_ERR_INVALID_ARGUMENT);   /* another device */
        if (foreign != NULL) ID3D11Texture2D_Release(foreign);
        ID3D11Device_Release(other);
    }
    ti.texture = host_src;
    ti.usage = LNV_GPU_TEXTURE_SAMPLED;
    ti.debug_name = "host source";
    LNV_REQUIRE(lnv_gpu_texture_import_d3d11(f.dev, &ti, &t_src) == LNV_OK);
    ti.texture = host_rt;
    ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    ti.debug_name = "host target";
    LNV_REQUIRE(lnv_gpu_texture_import_d3d11(f.dev, &ti, &t_rt) == LNV_OK);

    /* Lunivect samples the host texture into its own target, and clears the host's target */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, -1, -1, 1, 1);
    cmd = render_begin_rt_pass(&f, 0, 0, 0, 0);
    LNV_REQUIRE(cmd != NULL);
    lnv_gpu_cmd_set_pipeline(cmd, f.tex);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    memset(e, 0, sizeof(e));
    e[0].binding = 0;
    e[0].texture = t_src;
    e[1].binding = 1;
    e[1].sampler = f.nearest;
    g.entries = e;
    g.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&att, 0, sizeof(att));
    att.texture = t_rt;
    att.clear[0] = 1.0f;
    att.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 10, 50, 0, 0, 255, 255);
    ID3D11DeviceContext_CopyResource(c, (ID3D11Resource *)staging, (ID3D11Resource *)host_rt);
    LNV_REQUIRE(SUCCEEDED(ID3D11DeviceContext_Map(c, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &map)));
    {
        const unsigned char *h = (const unsigned char *)map.pData + 7 * map.RowPitch + 9 * 4;
        LNV_CHECK(h[0] == 255 && h[1] == 0 && h[2] == 0 && h[3] == 255);
    }
    ID3D11DeviceContext_Unmap(c, (ID3D11Resource *)staging, 0);

    /* imported textures belong to the old device: recovery refuses while they exist */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    EXPECT_RESULT(lnv_gpu_device_recover(f.dev), LNV_ERR_PRECONDITION);
    lnv_gpu_texture_destroy(f.dev, t_src);
    lnv_gpu_texture_destroy(f.dev, t_rt);
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    ID3D11Texture2D_Release(staging);
    ID3D11Texture2D_Release(host_src);
    ID3D11Texture2D_Release(host_rt);
    render_fx_destroy(&f, __LINE__);
}

static void test_d3d11_yuv_plane_and_mt(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    ID3D11Device *d = NULL;
    ID3D10Multithread *mt = NULL;
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *nv12_tex = NULL;
    ID3D11Texture2D *nv12_arr = NULL;
    ID3D11Texture2D *nv12_nosrv = NULL;
    ID3D11Texture2D *rgba_tex = NULL;
    LnvGpuD3D11TexturePlaneImport pi;
    LnvGpuTexture ty = {0}, tuv = {0}, bad = {0};
    LnvGpuTextureDesc qd;
    const LnvGpuFormatInfo *fi16, *fig16;
    UINT p010_sup = 0u;

    /* 1. New 16-bit UNORM format table entries (RFC-0019 §2.1). */
    fi16 = lnv_gpu_format_info(LNV_GPU_FORMAT_R16_UNORM);
    fig16 = lnv_gpu_format_info(LNV_GPU_FORMAT_RG16_UNORM);
    LNV_REQUIRE(fi16 != NULL && fig16 != NULL);
    LNV_CHECK(fi16->bytes_per_pixel == 2u && fi16->channels == 1u && fi16->filterable && !fi16->srgb);
    LNV_CHECK(fig16->bytes_per_pixel == 4u && fig16->channels == 2u && fig16->filterable && !fig16->srgb);

    /* 2. Self-created D3D11 device enables ID3D10Multithread protection (RFC-0019 §1.4). */
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    d = lnv_gpu_d3d11_device(f.dev);
    LNV_REQUIRE(d != NULL);
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(d, &IID_ID3D10Multithread, (void **)&mt)));
    LNV_CHECK(ID3D10Multithread_GetMultithreadProtected(mt) == TRUE);
    ID3D10Multithread_Release(mt);
    mt = NULL;

    /* 3. R16_UNORM and RG16_UNORM texture creation + upload + readback. */
    {
        uint16_t src_r16[4] = {0u, 1023u, 32768u, 65535u};
        uint16_t src_rg16[8] = {64u << 6, 512u << 6, 940u << 6, 512u << 6, 128u << 6, 700u << 6, 1023u << 6, 100u << 6};
        uint16_t out_r16[4] = {0};
        uint16_t out_rg16[8] = {0};
        LnvGpuTexture t16 = {0}, trg16 = {0};
        LnvGpuBuffer rb = {0};
        LnvGpuTextureDesc tdesc;
        LnvGpuTextureData init;
        LnvGpuBufferDesc bdesc;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuTextureRegion reg;

        memset(&tdesc, 0, sizeof(tdesc));
        tdesc.size = (uint32_t)sizeof(tdesc);
        tdesc.format = LNV_GPU_FORMAT_R16_UNORM;
        tdesc.width = 4u;
        tdesc.height = 1u;
        tdesc.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_SRC | LNV_GPU_TEXTURE_COPY_DST;
        tdesc.debug_name = "test.r16";
        init.data = src_r16;
        init.row_pitch = (uint32_t)sizeof(src_r16);
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &tdesc, &init, &t16) == LNV_OK);

        tdesc.format = LNV_GPU_FORMAT_RG16_UNORM;
        tdesc.debug_name = "test.rg16";
        init.data = src_rg16;
        init.row_pitch = (uint32_t)sizeof(src_rg16);
        LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &tdesc, &init, &trg16) == LNV_OK);

        memset(&bdesc, 0, sizeof(bdesc));
        bdesc.size = (uint32_t)sizeof(bdesc);
        bdesc.byte_size = 1024u;
        bdesc.usage = LNV_GPU_BUFFER_COPY_DST;
        bdesc.memory = LNV_GPU_MEMORY_READBACK;
        LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bdesc, NULL, &rb) == LNV_OK);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&reg, 0, sizeof(reg));
        reg.width = 4u;
        reg.height = 1u;
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, t16, &reg, rb, 0u, 256u);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, trg16, &reg, rb, 512u, 256u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, out_r16, sizeof(out_r16)));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 512u, out_rg16, sizeof(out_rg16)));
        LNV_CHECK(memcmp(out_r16, src_r16, sizeof(src_r16)) == 0);
        LNV_CHECK(memcmp(out_rg16, src_rg16, sizeof(src_rg16)) == 0);

        lnv_gpu_buffer_destroy(f.dev, rb);
        lnv_gpu_texture_destroy(f.dev, t16);
        lnv_gpu_texture_destroy(f.dev, trg16);
    }

    /* 4. NV12 single-slice planar SRV import + negative checks (RFC-0019 §2.2). */
    LNV_CHECK(caps.external_texture_nv12);
    memset(&td, 0, sizeof(td));
    td.Width = 64u;
    td.Height = 32u;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_NV12;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(d, &td, NULL, &nv12_tex)));

    td.ArraySize = 2u;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(d, &td, NULL, &nv12_arr)));

    td.ArraySize = 1u;
    td.BindFlags = D3D11_BIND_DECODER;
    (void)ID3D11Device_CreateTexture2D(d, &td, NULL, &nv12_nosrv);
    if (nv12_nosrv == NULL) {
        td.BindFlags = 0u;
        td.Usage = D3D11_USAGE_STAGING;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(d, &td, NULL, &nv12_nosrv)));
    }

    memset(&td, 0, sizeof(td));
    td.Width = 16u;
    td.Height = 16u;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_CreateTexture2D(d, &td, NULL, &rgba_tex)));

    memset(&pi, 0, sizeof(pi));
    pi.size = (uint32_t)sizeof(pi);
    pi.texture = nv12_tex;
    pi.plane_index = 0u;
    pi.view_format = LNV_GPU_FORMAT_R8_UNORM;
    pi.debug_name = "test.nv12.y";
    LNV_REQUIRE(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &ty) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, ty, &qd));
    LNV_CHECK(qd.width == 64u && qd.height == 32u && qd.format == LNV_GPU_FORMAT_R8_UNORM);

    pi.plane_index = 1u;
    pi.view_format = LNV_GPU_FORMAT_RG8_UNORM;
    pi.debug_name = "test.nv12.uv";
    LNV_REQUIRE(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &tuv) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, tuv, &qd));
    LNV_CHECK(qd.width == 32u && qd.height == 16u && qd.format == LNV_GPU_FORMAT_RG8_UNORM);

    /* Negative plane import validation. */
    pi.plane_index = 0u;
    pi.view_format = LNV_GPU_FORMAT_RG8_UNORM;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &bad), LNV_ERR_INVALID_ARGUMENT);
    pi.plane_index = 1u;
    pi.view_format = LNV_GPU_FORMAT_R8_UNORM;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &bad), LNV_ERR_INVALID_ARGUMENT);
    pi.plane_index = 2u;
    pi.view_format = LNV_GPU_FORMAT_R8_UNORM;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &bad), LNV_ERR_INVALID_ARGUMENT);

    pi.texture = nv12_arr;
    pi.plane_index = 0u;
    pi.view_format = LNV_GPU_FORMAT_R8_UNORM;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &bad), LNV_ERR_UNSUPPORTED);

    pi.texture = nv12_nosrv;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &bad), LNV_ERR_UNSUPPORTED);

    pi.texture = rgba_tex;
    EXPECT_RESULT(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &bad), LNV_ERR_UNSUPPORTED);

    /* Optional P010 planar import when the adapter supports DXGI_FORMAT_P010 SRV. */
    if (SUCCEEDED(ID3D11Device_CheckFormatSupport(d, DXGI_FORMAT_P010, &p010_sup)) &&
        (p010_sup & (D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) ==
            (D3D11_FORMAT_SUPPORT_TEXTURE2D | D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) {
        ID3D11Texture2D *p010_tex = NULL;
        LnvGpuTexture py = {0}, puv = {0};
        memset(&td, 0, sizeof(td));
        td.Width = 32u;
        td.Height = 16u;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_P010;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(d, &td, NULL, &p010_tex))) {
            pi.texture = p010_tex;
            pi.plane_index = 0u;
            pi.view_format = LNV_GPU_FORMAT_R16_UNORM;
            pi.debug_name = "test.p010.y";
            LNV_CHECK_OK(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &py));
            LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, py, &qd));
            LNV_CHECK(qd.width == 32u && qd.height == 16u && qd.format == LNV_GPU_FORMAT_R16_UNORM);
            pi.plane_index = 1u;
            pi.view_format = LNV_GPU_FORMAT_RG16_UNORM;
            pi.debug_name = "test.p010.uv";
            LNV_CHECK_OK(lnv_gpu_texture_import_d3d11_plane(f.dev, &pi, &puv));
            LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, puv, &qd));
            LNV_CHECK(qd.width == 16u && qd.height == 8u && qd.format == LNV_GPU_FORMAT_RG16_UNORM);
            lnv_gpu_texture_destroy(f.dev, py);
            lnv_gpu_texture_destroy(f.dev, puv);
            ID3D11Texture2D_Release(p010_tex);
        }
    }

    /* Imported plane views block recovery until destroyed; recovered device stays MT-protected. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    EXPECT_RESULT(lnv_gpu_device_recover(f.dev), LNV_ERR_PRECONDITION);
    lnv_gpu_texture_destroy(f.dev, ty);
    lnv_gpu_texture_destroy(f.dev, tuv);
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    d = lnv_gpu_d3d11_device(f.dev);
    LNV_REQUIRE(d != NULL);
    LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(d, &IID_ID3D10Multithread, (void **)&mt)));
    LNV_CHECK(ID3D10Multithread_GetMultithreadProtected(mt) == TRUE);
    ID3D10Multithread_Release(mt);
    mt = NULL;

    ID3D11Texture2D_Release(rgba_tex);
    ID3D11Texture2D_Release(nv12_nosrv);
    ID3D11Texture2D_Release(nv12_arr);
    ID3D11Texture2D_Release(nv12_tex);
    render_fx_destroy(&f, __LINE__);

    /* 5. Imported host D3D11 device: Lunivect must NOT mutate SetMultithreadProtected (RFC-0019 §1.4). */
    {
        ID3D11Device *host_dev = NULL;
        ID3D11DeviceContext *host_ctx = NULL;
        D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
        LnvContext *ctx = NULL;
        LnvGpuDevice *imp_dev = NULL;
        LnvGpuD3D11Import imp;
        LNV_REQUIRE(SUCCEEDED(D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, 0u, &fl, 1u,
                                                D3D11_SDK_VERSION, &host_dev, NULL, &host_ctx)));
        LNV_REQUIRE(SUCCEEDED(ID3D11Device_QueryInterface(host_dev, &IID_ID3D10Multithread, (void **)&mt)));
        LNV_CHECK(ID3D10Multithread_GetMultithreadProtected(mt) == FALSE);
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = host_dev;
        imp.immediate_context = host_ctx;
        LNV_REQUIRE(lnv_gpu_device_import_d3d11(ctx, &imp, NULL, &imp_dev) == LNV_OK);
        LNV_CHECK(ID3D10Multithread_GetMultithreadProtected(mt) == FALSE);
        lnv_gpu_device_destroy(imp_dev);
        lnv_context_destroy(ctx);
        ID3D10Multithread_Release(mt);
        ID3D11DeviceContext_Release(host_ctx);
        ID3D11Device_Release(host_dev);
    }
}

/* KI-058: D3D11 frame fence wait must not stall on 15.6 ms Sleep(1) ticks and must survive recovery. */
static void test_d3d11_frame_wait_latency(void)
{
    RenderFx f;
    LnvGpuTexture rt = {0};
    LnvGpuTextureDesc td;
    int64_t waits[20];
    int i, j;

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 1024u;
    td.height = 1024u;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, NULL, &rt) == LNV_OK);

    /* Warm up 2 frames, then time 20 submit + wait_idle cycles. */
    for (i = -2; i < 20; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        int64_t t0;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = rt;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        att.clear[0] = (float)(i & 15) / 15.0f;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(f.dev, cmd) == LNV_OK);
        t0 = lnv_time_now_ns();
        LNV_REQUIRE(lnv_gpu_end_frame(f.dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
        if (i >= 0) {
            waits[i] = lnv_time_now_ns() - t0;
        }
    }
    for (i = 1; i < 20; ++i) {
        int64_t v = waits[i];
        for (j = i - 1; j >= 0 && waits[j] > v; --j) waits[j + 1] = waits[j];
        waits[j + 1] = v;
    }
    /* Median wait must stay well below the 15.6 ms Windows default timer tick (< 8 ms). */
    LNV_CHECK(waits[10] < 8 * LNV_NS_PER_MS);

    /* Verify D3D11.4 fence recovers cleanly across device loss and subsequent frames complete. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    for (i = 0; i < 5; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = rt;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_REQUIRE(lnv_gpu_submit(f.dev, cmd) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_end_frame(f.dev) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_wait_idle(f.dev) == LNV_OK);
    }

    lnv_gpu_texture_destroy(f.dev, rt);
    render_fx_destroy(&f, __LINE__);
}

/* T4S-TEST-01: D3D11 low-power adapter selection (IDXGIFactory6 MINIMUM_POWER + WARP fallback)
 * and offscreen render + readback verification. */
static void test_d3d11_low_power_adapter(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuCaps caps;
    LnvGpuTextureDesc td;
    LnvGpuBufferDesc bd;
    LnvGpuTexture rt = {0};
    LnvGpuBuffer rb = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTextureRegion region;
    unsigned char px[256 * 16];
    LnvAllocStats stats;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = LNV_GPU_DEVICE_PREFER_LOW_POWER;
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK);
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));
    printf("  low_power: '%s' (%s)\n", caps.device_name, caps.software ? "software" : "hardware");
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11);
    LNV_CHECK(caps.device_name[0] != '\0');
    LNV_CHECK(caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO));

    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 16u;
    td.height = 16u;
    td.mip_levels = 1u;
    td.sample_count = 1u;
    td.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
    LNV_REQUIRE(lnv_gpu_texture_create(dev, &td, NULL, &rt) == LNV_OK);

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(px);
    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    LNV_REQUIRE(lnv_gpu_buffer_create(dev, &bd, NULL, &rb) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = rt;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[0] = 64.0f / 255.0f;
    att.clear[1] = 128.0f / 255.0f;
    att.clear[2] = 192.0f / 255.0f;
    att.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    memset(&region, 0, sizeof(region));
    region.width = 16u;
    region.height = 16u;
    lnv_gpu_cmd_copy_texture_to_buffer(cmd, rt, &region, rb, 0u, 256u);
    LNV_REQUIRE(lnv_gpu_submit(dev, cmd) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_end_frame(dev) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_wait_idle(dev) == LNV_OK);

    memset(px, 0, sizeof(px));
    LNV_REQUIRE(lnv_gpu_buffer_read(dev, rb, 0u, px, sizeof(px)) == LNV_OK);
    LNV_CHECK(abs((int)px[0] - 64) <= 2);
    LNV_CHECK(abs((int)px[1] - 128) <= 2);
    LNV_CHECK(abs((int)px[2] - 192) <= 2);
    LNV_CHECK(px[3] == 255u);

    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_texture_destroy(dev, rt);
    lnv_gpu_device_destroy(dev);

    /* Combining PREFER_LOW_POWER with SOFTWARE must cleanly select WARP. */
    dev = NULL;
    dd.flags = LNV_GPU_DEVICE_PREFER_LOW_POWER | LNV_GPU_DEVICE_SOFTWARE;
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK);
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(dev, &caps));
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11 && caps.software);
    lnv_gpu_device_destroy(dev);

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &stats);
    LNV_CHECK(stats.live_bytes == 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void run_d3d11_present_mode_frames_(RenderFx *f, HWND hwnd, LnvGpuPresentMode mode)
{
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    int i;

    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 96u;
    sd.height = 64u;
    sd.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
    sd.present_mode = mode;
    sd.debug_name = (mode == LNV_GPU_PRESENT_FIFO) ? "test fifo" : "test immediate";
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f->dev, &sd, &sc));
    LNV_REQUIRE(sc != NULL);

    for (i = 0; i < 4; ++i) {
        LnvGpuTexture back = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        if (i == 2) LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 80u, 48u));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
        LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        att.clear[0] = (mode == LNV_GPU_PRESENT_FIFO) ? 0.2f : 0.8f;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    }
    LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
    lnv_gpu_swapchain_destroy(sc);
}

/* T4S-TEST-01: D3D11 FIFO and IMMEDIATE (DXGI tearing) swapchain presentation paths. */
static void test_d3d11_present_modes(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    WNDCLASSW wc;
    HWND hwnd;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO)) != 0u);
    LNV_CHECK(caps.tearing_supported == ((caps.present_modes & (1u << LNV_GPU_PRESENT_IMMEDIATE)) != 0u));

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = test_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectTestPresentModesWindow";
    (void)RegisterClassW(&wc);
    hwnd = CreateWindowExW(0, L"LunivectTestPresentModesWindow", L"lunivect present modes",
                           WS_OVERLAPPEDWINDOW, 0, 0, 160, 120, NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(hwnd != NULL);

    /* 1. FIFO (sync interval 1, always supported). */
    run_d3d11_present_mode_frames_(&f, hwnd, LNV_GPU_PRESENT_FIFO);

    /* 2. IMMEDIATE (sync interval 0 + DXGI_PRESENT_ALLOW_TEARING when supported). */
    if (caps.tearing_supported) {
        run_d3d11_present_mode_frames_(&f, hwnd, LNV_GPU_PRESENT_IMMEDIATE);
        printf("  d3d11 present_modes: FIFO=pass IMMEDIATE=pass(tearing=1)\n");
    } else {
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
        sd.surface.window = hwnd;
        sd.width = 64u;
        sd.height = 64u;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_IMMEDIATE;
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(sc == NULL);
        printf("  d3d11 present_modes: FIFO=pass IMMEDIATE=unsupported(tearing=0)\n");
    }

    /* 3. Invalid present mode enum must be rejected with INVALID_ARGUMENT. */
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 64u;
    sd.height = 64u;
    sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    sd.present_mode = 99u;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(sc == NULL);

    render_fx_destroy(&f, __LINE__);
    DestroyWindow(hwnd);
}

/* T5-QA-01: D3D11 audit regressions (KI-157 readback ordering & drain, KI-158 timeout_ns overflow). */
static void test_d3d11_qa_audit_regressions(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuBufferDesc bd;
    LnvGpuBuffer gpu_buf = {0}, rb = {0};
    unsigned char gpu_init[16];
    unsigned char got[16];
    LnvAllocStats stats;
    uint32_t i;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = render_device_flags(LNV_GPU_BACKEND_D3D11);
    LNV_REQUIRE(lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK);

    memset(gpu_init, 0xAA, sizeof(gpu_init));
    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(gpu_init);
    bd.usage = LNV_GPU_BUFFER_COPY_SRC | LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_GPU;
    bd.debug_name = "qa-gpu-src";
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, gpu_init, &gpu_buf));

    bd.usage = LNV_GPU_BUFFER_COPY_DST;
    bd.memory = LNV_GPU_MEMORY_READBACK;
    bd.debug_name = "qa-rb";
    LNV_CHECK_OK(lnv_gpu_buffer_create(dev, &bd, NULL, &rb));

    /* 1. KI-157a: GPU->READBACK followed by UPLOAD->READBACK in the same command buffer must preserve
     * submission order so the later UPLOAD bytes win when lnv_gpu_buffer_read is called. */
    {
        LnvGpuTransient up;
        LnvGpuCommandBuffer *cmd = NULL;
        LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
        LNV_CHECK_OK(lnv_gpu_frame_alloc(dev, sizeof(gpu_init), 16, &up));
        memset(up.data, 0xBB, sizeof(gpu_init));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
        lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, sizeof(gpu_init));
        lnv_gpu_cmd_copy_buffer(cmd, up.buffer, up.offset, rb, 0, sizeof(gpu_init));
        LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        memset(got, 0, sizeof(got));
        LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0, got, sizeof(got)));
        for (i = 0; i < sizeof(got); ++i) {
            LNV_CHECK_EQ_U64(got[i], 0xBBu);
        }
    }

    /* 2. KI-157b: Repeated GPU->READBACK copies without calling lnv_gpu_buffer_read must drain
     * completed staging objects so memory stays bounded, and final readback sees the last frame. */
    {
        LnvAllocStats stats_mid = {0}, stats_end = {0};
        unsigned char fill[16];
        for (i = 1u; i <= 64u; ++i) {
            LnvGpuCommandBuffer *cmd = NULL;
            memset(fill, (unsigned char)i, sizeof(fill));
            LNV_CHECK_OK(lnv_gpu_begin_frame(dev, NULL));
            LNV_CHECK_OK(lnv_gpu_buffer_update(dev, gpu_buf, 0, fill, sizeof(fill)));
            LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
            lnv_gpu_cmd_copy_buffer(cmd, gpu_buf, 0, rb, 0, sizeof(fill));
            LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));
            LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
            if (i == 8u) {
                lnv_tracking_allocator_stats(&tr, &stats_mid);
            }
        }
        lnv_tracking_allocator_stats(&tr, &stats_end);
        /* Completed pending staging entries must have been drained rather than growing linearly. */
        LNV_CHECK(stats_end.live_bytes == stats_mid.live_bytes);
        memset(got, 0, sizeof(got));
        LNV_CHECK_OK(lnv_gpu_buffer_read(dev, rb, 0, got, sizeof(got)));
        for (i = 0; i < sizeof(got); ++i) {
            LNV_CHECK_EQ_U64(got[i], 64u);
        }
    }

    /* 3. KI-158: swapchain_wait with INT64_MAX must not trigger signed integer overflow. */
    {
        WNDCLASSW wc;
        HWND hwnd;
        LnvGpuSwapchainDesc sd;
        LnvGpuSwapchain *sc = NULL;
        memset(&wc, 0, sizeof(wc));
        wc.lpfnWndProc = test_wndproc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.lpszClassName = L"LunivectTestQaWaitOverflowWindow";
        (void)RegisterClassW(&wc);
        hwnd = CreateWindowExW(0, L"LunivectTestQaWaitOverflowWindow", L"qa wait",
                               WS_OVERLAPPEDWINDOW, 0, 0, 96, 96, NULL, NULL, wc.hInstance, NULL);
        LNV_REQUIRE(hwnd != NULL);
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
        sd.surface.window = hwnd;
        sd.width = 64u;
        sd.height = 64u;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        LNV_CHECK_OK(lnv_gpu_swapchain_create(dev, &sd, &sc));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, INT64_MAX));
        lnv_gpu_swapchain_destroy(sc);
        DestroyWindow(hwnd);
    }

    /* 4. G-17 (KI-168): planar NV12 import with debug names must not overwrite host texture's
       debug name or emit D3D11 debug-layer rename warnings on ID3D11InfoQueue. */
    {
        ID3D11Device *d3d = lnv_gpu_d3d11_device(dev);
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D *nv12 = NULL;
        LnvGpuD3D11TexturePlaneImport pi;
        LnvGpuTexture ty = {0}, tuv = {0};
        ID3D11InfoQueue *iq = NULL;
        static const char host_name[] = "host.nv12.original";
        char read_name[64];
        UINT read_len = (UINT)sizeof(read_name);

        LNV_REQUIRE(d3d != NULL);
        memset(&td, 0, sizeof(td));
        td.Width = 64u;
        td.Height = 64u;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(d3d, &td, NULL, &nv12)) && nv12 != NULL) {
            (void)ID3D11Texture2D_SetPrivateData(nv12, &WKPDID_D3DDebugObjectName,
                                                 (UINT)strlen(host_name), host_name);
            if (SUCCEEDED(ID3D11Device_QueryInterface(d3d, &IID_ID3D11InfoQueue, (void **)&iq)) && iq != NULL) {
                ID3D11InfoQueue_ClearStoredMessages(iq);
            }
            memset(&pi, 0, sizeof(pi));
            pi.size = (uint32_t)sizeof(pi);
            pi.texture = nv12;
            pi.plane_index = 0u;
            pi.view_format = LNV_GPU_FORMAT_R8_UNORM;
            pi.debug_name = "nv12.plane.y";
            LNV_CHECK_OK(lnv_gpu_texture_import_d3d11_plane(dev, &pi, &ty));

            pi.plane_index = 1u;
            pi.view_format = LNV_GPU_FORMAT_RG8_UNORM;
            pi.debug_name = "nv12.plane.uv";
            LNV_CHECK_OK(lnv_gpu_texture_import_d3d11_plane(dev, &pi, &tuv));

            memset(read_name, 0, sizeof(read_name));
            read_len = (UINT)(sizeof(read_name) - 1u);
            LNV_CHECK(SUCCEEDED(ID3D11Texture2D_GetPrivateData(nv12, &WKPDID_D3DDebugObjectName,
                                                               &read_len, read_name)));
            LNV_CHECK(read_len == (UINT)strlen(host_name) && memcmp(read_name, host_name, read_len) == 0);

            if (iq != NULL) {
                UINT64 nmsg = ID3D11InfoQueue_GetNumStoredMessages(iq);
                UINT64 mi;
                UINT64 warn_or_err = 0u;
                for (mi = 0u; mi < nmsg; ++mi) {
                    SIZE_T mlen = 0u;
                    (void)ID3D11InfoQueue_GetMessage(iq, mi, NULL, &mlen);
                    if (mlen > 0u) {
                        D3D11_MESSAGE *msg = (D3D11_MESSAGE *)malloc(mlen);
                        if (msg != NULL) {
                            if (SUCCEEDED(ID3D11InfoQueue_GetMessage(iq, mi, msg, &mlen)) &&
                                msg->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) {
                                warn_or_err++;
                            }
                            free(msg);
                        }
                    }
                }
                LNV_CHECK_EQ_U64(warn_or_err, 0u);
                ID3D11InfoQueue_Release(iq);
            }
            lnv_gpu_texture_destroy(dev, tuv);
            lnv_gpu_texture_destroy(dev, ty);
            ID3D11Texture2D_Release(nv12);
        }
    }

    lnv_gpu_buffer_destroy(dev, gpu_buf);
    lnv_gpu_buffer_destroy(dev, rb);
    lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &stats);
    LNV_CHECK_EQ_U64(stats.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

#include "../../src/core/win32_overlay_bridge.h"
#include "../../src/gpu/common/dcomp_win32.h"

static void test_d3d11_transparent_swapchain(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    WNDCLASSW wc;
    HWND opaque_hwnd = NULL;
    HWND ov_hwnd = NULL;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL, *sc2 = NULL;
    LnvWin32OverlayState_ prop;
    volatile float zero_v = 0.0f;
    float nan_v = zero_v / zero_v;
    int i;
    static const uint32_t k_sizes[12][2] = {
        {128u, 96u}, {140u, 100u}, {160u, 112u}, {192u, 144u},
        {220u, 150u}, {180u, 130u}, {150u, 105u}, {120u, 80u},
        {96u, 72u}, {132u, 99u}, {200u, 150u}, {128u, 96u},
    };

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    if ((caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) == 0u) {
        const char *req = getenv("LNV_TEST_REQUIRE_OVERLAY");
        if (req != NULL && strcmp(req, "1") == 0) {
            lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but DirectComposition unavailable on D3D11");
        } else {
            printf("  skip (T5-OPUS-A): DirectComposition unavailable on this Windows environment\n");
        }
        render_fx_destroy(&f, __LINE__);
        return;
    }

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = test_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectOverlayD3D11Test";
    (void)RegisterClassW(&wc);

    opaque_hwnd = CreateWindowExW(0, wc.lpszClassName, L"opaque", WS_POPUP,
                                  0, 0, 128, 96, NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(opaque_hwnd != NULL);
    sd = lnv_gpu_swapchain_desc_default();
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = opaque_hwnd;
    sd.width = 128u;
    sd.height = 96u;
    sd.debug_name = "d3d11.transp.bad";

    sd.alpha_mode = 99u;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(sc == NULL);

    /* Missing WS_EX_NOREDIRECTIONBITMAP must return LNV_ERR_PRECONDITION (RFC-0030 §2). */
    sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_PRECONDITION);
    LNV_CHECK(sc == NULL);

    ov_hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                              wc.lpszClassName, L"overlay", WS_POPUP,
                              0, 0, 128, 96, NULL, NULL, wc.hInstance, NULL);
    LNV_REQUIRE(ov_hwnd != NULL);
    memset(&prop, 0, sizeof(prop));
    prop.magic = LNV_WIN32_OVERLAY_MAGIC_;
    prop.version = LNV_WIN32_OVERLAY_VERSION_;
    prop.struct_size = (uint32_t)sizeof(prop);
    prop.opacity = 0.45f;
    prop.applied_opacity = 1.0f;
    InitializeSRWLock(&prop.lock);
    LNV_REQUIRE(SetPropW(ov_hwnd, LNV_WIN32_OVERLAY_PROP_NAME_, (HANDLE)&prop));

    sd.surface.window = ov_hwnd;
    sd.debug_name = "d3d11.transp.ok";
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
    AcquireSRWLockExclusive(&prop.lock);
    LNV_REQUIRE(sc != NULL && prop.on_opacity != NULL && prop.gpu_ctx != NULL);
    LNV_CHECK_EQ_U64((uint64_t)prop.applied_alpha_mode, (uint64_t)DXGI_ALPHA_MODE_PREMULTIPLIED);
    LNV_CHECK_EQ_U64((uint64_t)lnv_dcomp_alpha_mode_for_test_((const LnvDCompState_ *)prop.gpu_ctx),
                     (uint64_t)DXGI_ALPHA_MODE_PREMULTIPLIED);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.45f) < 1e-5f);
    LNV_CHECK(fabsf(prop.applied_opacity - 0.45f) < 1e-5f);

    /* Concurrent second transparent swapchain on the same HWND must return LNV_ERR_BUSY. */
    ReleaseSRWLockExclusive(&prop.lock);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc2), LNV_ERR_BUSY);
    LNV_CHECK(sc2 == NULL);

    /* DComp visual opacity callback rejects invalid values without mutating applied opacity. */
    AcquireSRWLockExclusive(&prop.lock);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, nan_v) != 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.45f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, 1.5f) != 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.45f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, 0.8f) == 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.8f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, 0.0f) == 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 0.0f) < 1e-5f);
    LNV_CHECK(prop.on_opacity(prop.gpu_ctx, 1.0f) == 0);
    LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)prop.gpu_ctx) - 1.0f) < 1e-5f);
    ReleaseSRWLockExclusive(&prop.lock);
    LNV_CHECK((GetWindowLongPtrW(ov_hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) == 0);

    /* Simulate 12 rapid resize + premultiplied alpha clear + present cycles (drag-resize smoke). */
    for (i = 0; i < 12; ++i) {
        LnvGpuTexture back = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, k_sizes[i][0], k_sizes[i][1]));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        if ((i & 1) == 0) {
            att.clear[0] = 0.0f; att.clear[1] = 0.0f; att.clear[2] = 0.0f; att.clear[3] = 0.0f;
        } else {
            att.clear[0] = 0.1f; att.clear[1] = 0.4f; att.clear[2] = 0.3f; att.clear[3] = 0.5f;
        }
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    }

    lnv_gpu_swapchain_destroy(sc);
    LNV_CHECK(prop.on_opacity == NULL);
    LNV_CHECK(prop.gpu_ctx == NULL);
    (void)RemovePropW(ov_hwnd, LNV_WIN32_OVERLAY_PROP_NAME_);
    DestroyWindow(ov_hwnd);
    DestroyWindow(opaque_hwnd);
    render_fx_destroy(&f, __LINE__);
    printf("  executed (T5-OPUS-A): gpu.d3d11.transparent_swapchain (DComp PREMULTIPLIED + opacity + 12x resize)\n");
}

/* H6: Two sub-16-byte-aligned index slices allocated from the same upload chunk across two submits
 * in one frame must render accurately without overlapping NO_OVERWRITE updates. */
static void test_d3d11_upload_twin_sub_16b_multi_submit(void)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuBuffer cb_red = {0}, cb_green = {0};
    LnvGpuBufferDesc bd;
    LnvGpuTransient vt, i1, i2;
    LnvGpuCommandBuffer *cmd1 = NULL, *cmd2 = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuBindGroupEntry bge;
    LnvGpuBindGroupDesc bg;
    Params p;
    uint16_t *idx1, *idx2;

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));

    memset(&bd, 0, sizeof(bd));
    bd.size = (uint32_t)sizeof(bd);
    bd.byte_size = sizeof(Params);
    bd.usage = LNV_GPU_BUFFER_UNIFORM;
    bd.memory = LNV_GPU_MEMORY_GPU;
    memset(&p, 0, sizeof(p));
    p.color[0] = 1.0f; p.color[3] = 1.0f;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, &p, &cb_red) == LNV_OK);
    memset(&p, 0, sizeof(p));
    p.color[1] = 1.0f; p.color[3] = 1.0f;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, &p, &cb_green) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);

    /* Allocate 8 vertices (left quad + right quad share the vertex buffer). */
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 8u * sizeof(Vtx), 16u, &vt) == LNV_OK);
    {
        Vtx *v = (Vtx *)vt.data;
        memset(v, 0, 8u * sizeof(Vtx));
        v[0].x = -1.0f; v[0].y = -1.0f;
        v[1].x =  0.0f; v[1].y = -1.0f;
        v[2].x =  0.0f; v[2].y =  1.0f;
        v[3].x = -1.0f; v[3].y =  1.0f;
        v[4].x =  0.0f; v[4].y = -1.0f;
        v[5].x =  1.0f; v[5].y = -1.0f;
        v[6].x =  1.0f; v[6].y =  1.0f;
        v[7].x =  0.0f; v[7].y =  1.0f;
    }

    /* Submit 1: 12-byte (non-16B-aligned) index slice for left red quad. */
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(uint16_t), 4u, &i1) == LNV_OK);
    idx1 = (uint16_t *)i1.data;
    idx1[0] = 0u; idx1[1] = 1u; idx1[2] = 2u; idx1[3] = 0u; idx1[4] = 2u; idx1[5] = 3u;

    cmd1 = render_begin_rt_pass(&f, 0.0f, 0.0f, 0.0f, 1.0f);
    LNV_REQUIRE(cmd1 != NULL);
    lnv_gpu_cmd_set_pipeline(cmd1, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd1, 0u, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_index_buffer(cmd1, i1.buffer, i1.offset, LNV_GPU_INDEX_U16);
    memset(&bge, 0, sizeof(bge));
    bge.binding = 0u; bge.buffer = cb_red; bge.range = sizeof(Params);
    bg.entries = &bge; bg.entry_count = 1u;
    lnv_gpu_cmd_set_bind_group(cmd1, 0u, &bg);
    lnv_gpu_cmd_draw_indexed(cmd1, 6u, 1u, 0u, 0, 0u);
    lnv_gpu_cmd_end_render_pass(cmd1);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd1));

    /* Submit 2 in same frame: second 12-byte slice immediately following i1 (non-16B offset). */
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(uint16_t), 4u, &i2) == LNV_OK);
    LNV_CHECK(i2.buffer.id == i1.buffer.id && (i2.offset & 15u) != 0u);
    idx2 = (uint16_t *)i2.data;
    idx2[0] = 4u; idx2[1] = 5u; idx2[2] = 6u; idx2[3] = 4u; idx2[4] = 6u; idx2[5] = 7u;

    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd2) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = f.rt;
    att.load = LNV_GPU_LOAD_LOAD;
    att.store = LNV_GPU_STORE_STORE;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd2, &rp);
    lnv_gpu_cmd_set_pipeline(cmd2, f.color);
    lnv_gpu_cmd_set_vertex_buffer(cmd2, 0u, vt.buffer, vt.offset);
    lnv_gpu_cmd_set_index_buffer(cmd2, i2.buffer, i2.offset, LNV_GPU_INDEX_U16);
    bge.buffer = cb_green;
    lnv_gpu_cmd_set_bind_group(cmd2, 0u, &bg);
    lnv_gpu_cmd_draw_indexed(cmd2, 6u, 1u, 0u, 0, 0u);
    lnv_gpu_cmd_end_render_pass(cmd2);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd2));

    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 10, 32, 255, 0, 0, 255);
    CHECK_PX(px, 50, 32, 0, 255, 0, 255);

    lnv_gpu_buffer_destroy(f.dev, cb_green);
    lnv_gpu_buffer_destroy(f.dev, cb_red);
    render_fx_destroy(&f, __LINE__);
}

LNV_TEST_SUITE(gpu_d3d11) = {
    {"gpu.d3d11.device", test_d3d11_device},
    {"gpu.d3d11.swapchain", test_d3d11_swapchain},
    {"gpu.d3d11.embed_state", test_d3d11_embed_state},
    {"gpu.d3d11.recover", test_d3d11_recover},
    {"gpu.d3d11.embed_removed", test_d3d11_embed_removed},
    {"gpu.d3d11.embed_removed_cycles", test_d3d11_embed_removed_cycles},
    {"gpu.d3d11.texture_import", test_d3d11_texture_import},
    {"gpu.d3d11.yuv_plane_and_mt", test_d3d11_yuv_plane_and_mt},
    {"gpu.d3d11.frame_wait_latency", test_d3d11_frame_wait_latency},
    {"gpu.d3d11.low_power_adapter", test_d3d11_low_power_adapter},
    {"gpu.d3d11.present_modes", test_d3d11_present_modes},
    {"gpu.d3d11.qa_audit_regressions", test_d3d11_qa_audit_regressions},
    {"gpu.d3d11.transparent_swapchain", test_d3d11_transparent_swapchain},
    {"gpu.d3d11.upload_twin_sub_16b_multi_submit", test_d3d11_upload_twin_sub_16b_multi_submit},
};
LNV_TEST_SUITE_COUNT(gpu_d3d11);
