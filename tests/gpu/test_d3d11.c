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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void test_d3d11_device(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuDevice *any = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_D3D11));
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
    lnv_gpu_device_caps(f.dev, &caps);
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

LNV_TEST_SUITE(gpu_d3d11) = {
    {"gpu.d3d11.device", test_d3d11_device},
    {"gpu.d3d11.swapchain", test_d3d11_swapchain},
    {"gpu.d3d11.embed_state", test_d3d11_embed_state},
    {"gpu.d3d11.recover", test_d3d11_recover},
    {"gpu.d3d11.embed_removed", test_d3d11_embed_removed},
    {"gpu.d3d11.texture_import", test_d3d11_texture_import},
    {"gpu.d3d11.yuv_plane_and_mt", test_d3d11_yuv_plane_and_mt},
    {"gpu.d3d11.frame_wait_latency", test_d3d11_frame_wait_latency},
};
LNV_TEST_SUITE_COUNT(gpu_d3d11);
