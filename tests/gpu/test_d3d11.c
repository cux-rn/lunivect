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

LNV_TEST_SUITE(gpu_d3d11) = {
    {"gpu.d3d11.device", test_d3d11_device},
    {"gpu.d3d11.swapchain", test_d3d11_swapchain},
    {"gpu.d3d11.embed_state", test_d3d11_embed_state},
};
LNV_TEST_SUITE_COUNT(gpu_d3d11);
