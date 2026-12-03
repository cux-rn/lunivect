/*
 * embed-d3d11 - Lunivect inside a program that already has its own Direct3D 11 device, window and
 * swapchain (Embedded mode, 05-context-and-embedding §4.1). Only Core and GPU are linked: no
 * Platform, no App. Windows only.
 * SPDX-License-Identifier: MIT
 *
 * Each frame the host clears its back buffer and leaves its own pipeline state bound (render
 * target, viewport, rasterizer state, topology). Lunivect, given the host's device and back buffer,
 * draws a spinning quad on top. Then the host checks that its state is exactly as it left it (the
 * PRESERVE_STATE contract of lnv_gpu_device_import_d3d11) and presents.
 *
 * Options: --frames N (quit after N frames; default: run until the window is closed), --software (WARP).
 */
#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#  define COBJMACROS
#endif
#include <windows.h>
#include <d3d11_1.h>
#include <dxgi1_2.h>

#include "lunivect/gpu.h"
#include "lunivect/gpu_d3d11.h"
#include "../hello-quad/shaders/generated/quad.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Vertex { float x, y, r, g, b, a; } Vertex;
typedef struct Params { float xform[4]; } Params;

static const Vertex g_quad[6] = {
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, -0.5f, 0.20f, 0.75f, 0.35f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f},
    {-0.5f, -0.5f, 0.95f, 0.30f, 0.25f, 1.0f}, {0.5f, 0.5f, 0.20f, 0.45f, 0.95f, 1.0f}, {-0.5f, 0.5f, 0.95f, 0.85f, 0.20f, 1.0f},
};

/* ==== The host: plain Win32 + D3D11 ================================================================ */

typedef struct Host {
    HWND hwnd;
    bool closed, resized;
    UINT width, height;
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    IDXGISwapChain1 *swapchain;
    ID3D11Texture2D *back;
    ID3D11RenderTargetView *rtv;
    ID3D11RasterizerState *rs;
} Host;

static Host *g_host;

static LRESULT CALLBACK host_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_host != NULL) {
        if (msg == WM_CLOSE) {
            g_host->closed = true;
            return 0;
        }
        if (msg == WM_SIZE && LOWORD(lp) > 0 && HIWORD(lp) > 0) {
            g_host->width = LOWORD(lp);
            g_host->height = HIWORD(lp);
            g_host->resized = true;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool host_create(Host *h, bool software)
{
    WNDCLASSW wc;
    RECT r = {0, 0, 640, 480};
    IDXGIDevice *dxgi_dev = NULL;
    IDXGIAdapter *adapter = NULL;
    IDXGIFactory2 *factory = NULL;
    DXGI_SWAP_CHAIN_DESC1 sd;
    D3D11_RASTERIZER_DESC rd;
    HRESULT hr;
    memset(h, 0, sizeof(*h));
    g_host = h;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = host_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = L"LunivectEmbedD3D11Host";
    (void)RegisterClassW(&wc);
    (void)AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    h->hwnd = CreateWindowExW(0, wc.lpszClassName, L"Lunivect embed-d3d11 (the host's window)", WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    if (h->hwnd == NULL) return false;
    GetClientRect(h->hwnd, &r);
    h->width = (UINT)(r.right - r.left);
    h->height = (UINT)(r.bottom - r.top);
    hr = D3D11CreateDevice(NULL, software ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                           NULL, 0, D3D11_SDK_VERSION, &h->device, NULL, &h->context);
    if (FAILED(hr)) return false;
    hr = ID3D11Device_QueryInterface(h->device, &IID_IDXGIDevice, (void **)&dxgi_dev);
    if (SUCCEEDED(hr)) hr = IDXGIDevice_GetAdapter(dxgi_dev, &adapter);
    if (SUCCEEDED(hr)) hr = IDXGIAdapter_GetParent(adapter, &IID_IDXGIFactory2, (void **)&factory);
    memset(&sd, 0, sizeof(sd));
    sd.Width = h->width;
    sd.Height = h->height;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (SUCCEEDED(hr)) hr = IDXGIFactory2_CreateSwapChainForHwnd(factory, (IUnknown *)h->device, h->hwnd, &sd, NULL, NULL, &h->swapchain);
    if (factory != NULL) IDXGIFactory2_Release(factory);
    if (adapter != NULL) IDXGIAdapter_Release(adapter);
    if (dxgi_dev != NULL) IDXGIDevice_Release(dxgi_dev);
    if (FAILED(hr)) return false;
    memset(&rd, 0, sizeof(rd));   /* some state of the host's own, which Lunivect must not disturb */
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_FRONT;
    rd.DepthClipEnable = TRUE;
    if (FAILED(ID3D11Device_CreateRasterizerState(h->device, &rd, &h->rs))) return false;
    ShowWindow(h->hwnd, SW_SHOW);
    return true;
}

static bool host_get_back_buffer(Host *h)
{
    if (FAILED(IDXGISwapChain1_GetBuffer(h->swapchain, 0, &IID_ID3D11Texture2D, (void **)&h->back))) return false;
    return SUCCEEDED(ID3D11Device_CreateRenderTargetView(h->device, (ID3D11Resource *)h->back, NULL, &h->rtv));
}

static void host_release_back_buffer(Host *h)
{
    ID3D11DeviceContext_OMSetRenderTargets(h->context, 0, NULL, NULL);
    if (h->rtv != NULL) ID3D11RenderTargetView_Release(h->rtv);
    if (h->back != NULL) ID3D11Texture2D_Release(h->back);
    h->rtv = NULL;
    h->back = NULL;
}

static void host_destroy(Host *h)
{
    host_release_back_buffer(h);
    if (h->rs != NULL) ID3D11RasterizerState_Release(h->rs);
    if (h->swapchain != NULL) IDXGISwapChain1_Release(h->swapchain);
    if (h->context != NULL) ID3D11DeviceContext_Release(h->context);
    if (h->device != NULL) ID3D11Device_Release(h->device);
    if (h->hwnd != NULL) DestroyWindow(h->hwnd);
    g_host = NULL;
}

/* What the host checks after Lunivect drew. */
typedef struct HostState {
    ID3D11RenderTargetView *rtv;
    D3D11_VIEWPORT vp;
    UINT vp_count;
    ID3D11RasterizerState *rs;
    D3D11_PRIMITIVE_TOPOLOGY topology;
} HostState;

static void host_capture(Host *h, HostState *s)
{
    memset(s, 0, sizeof(*s));
    ID3D11DeviceContext_OMGetRenderTargets(h->context, 1, &s->rtv, NULL);
    s->vp_count = 1;
    ID3D11DeviceContext_RSGetViewports(h->context, &s->vp_count, &s->vp);
    ID3D11DeviceContext_RSGetState(h->context, &s->rs);
    ID3D11DeviceContext_IAGetPrimitiveTopology(h->context, &s->topology);
    /* the Get calls AddRef: the comparison below needs only the pointers */
    if (s->rtv != NULL) ID3D11RenderTargetView_Release(s->rtv);
    if (s->rs != NULL) ID3D11RasterizerState_Release(s->rs);
}

/* ==== Lunivect's part ============================================================================== */

typedef struct Lnv {
    LnvContext *ctx;
    LnvGpuDevice *dev;
    LnvGpuShader vs, ps;
    LnvGpuPipeline pipeline;
    LnvGpuTexture target;   /* the host's back buffer */
} Lnv;

static bool lnv_import_target(Lnv *l, Host *h)
{
    LnvGpuD3D11TextureImport ti;
    memset(&ti, 0, sizeof(ti));
    ti.size = (uint32_t)sizeof(ti);
    ti.texture = h->back;
    ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    ti.debug_name = "host back buffer";
    return lnv_gpu_texture_import_d3d11(l->dev, &ti, &l->target) == LNV_OK;
}

static bool lnv_setup(Lnv *l, Host *h)
{
    LnvGpuD3D11Import imp;
    LnvGpuShaderDesc sd;
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    static const LnvGpuVertexBufferLayout vb = {sizeof(Vertex), LNV_GPU_STEP_VERTEX};
    static const LnvGpuVertexAttribute attrs[2] = {{0, LNV_GPU_VERTEX_FLOAT2, 0, 0}, {1, LNV_GPU_VERTEX_FLOAT4, 8, 0}};
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.device = h->device;
    imp.immediate_context = h->context;
    imp.flags = 0;   /* PRESERVE_STATE: Lunivect restores what it changes */
    if (lnv_gpu_device_import_d3d11(l->ctx, &imp, NULL, &l->dev) != LNV_OK) return false;
    if (!lnv_shader_quad_vs_main(LNV_GPU_SHADER_DXBC, &sd) || lnv_gpu_shader_create(l->dev, &sd, &l->vs) != LNV_OK) return false;
    if (!lnv_shader_quad_ps_main(LNV_GPU_SHADER_DXBC, &sd) || lnv_gpu_shader_create(l->dev, &sd, &l->ps) != LNV_OK) return false;
    memset(&pd, 0, sizeof(pd));
    memset(&ct, 0, sizeof(ct));
    ct.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    pd.size = (uint32_t)sizeof(pd);
    pd.vertex_shader = l->vs;
    pd.fragment_shader = l->ps;
    pd.vertex_buffers = &vb;
    pd.vertex_buffer_count = 1;
    pd.attributes = attrs;
    pd.attribute_count = 2;
    pd.color_targets = &ct;
    pd.color_target_count = 1;
    pd.debug_name = "embed-d3d11 quad";
    if (lnv_gpu_pipeline_create(l->dev, &pd, &l->pipeline) != LNV_OK) return false;
    return lnv_import_target(l, h);
}

static bool lnv_draw(Lnv *l, uint32_t width, uint32_t height, double seconds)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    double turns = seconds * 0.25;
    if (lnv_gpu_begin_frame(l->dev, NULL) != LNV_OK) return false;
    if (lnv_gpu_acquire_command_buffer(l->dev, &cmd) != LNV_OK) return false;
    if (lnv_gpu_frame_alloc(l->dev, sizeof(g_quad), 16, &vt) != LNV_OK) return false;
    memcpy(vt.data, g_quad, sizeof(g_quad));
    p.xform[0] = (float)cos(turns * 6.283185307179586);
    p.xform[1] = (float)sin(turns * 6.283185307179586);
    p.xform[2] = (float)height / (float)width;
    p.xform[3] = 0.0f;
    memset(&att, 0, sizeof(att));
    att.texture = l->target;
    att.load = LNV_GPU_LOAD_LOAD;   /* draw over the host's picture */
    att.store = LNV_GPU_STORE_STORE;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, l->pipeline);
    lnv_gpu_cmd_set_viewport(cmd, 0.0f, 0.0f, (float)width, (float)height, 0.0f, 1.0f);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    if (lnv_gpu_submit(l->dev, cmd) != LNV_OK) return false;
    return lnv_gpu_end_frame(l->dev) == LNV_OK;
}

int main(int argc, char **argv)
{
    Host h;
    Lnv l;
    uint64_t frames = 0, max_frames = 0;
    bool software = false, ok = true;
    LARGE_INTEGER freq, t0, now;
    int arg;
    for (arg = 1; arg < argc; ++arg) {
        if (strcmp(argv[arg], "--software") == 0) software = true;
        else if (strcmp(argv[arg], "--frames") == 0 && arg + 1 < argc) max_frames = (uint64_t)_strtoui64(argv[++arg], NULL, 10);
        else {
            fprintf(stderr, "usage: embed-d3d11 [--frames N] [--software]\n");
            return 2;
        }
    }
    memset(&l, 0, sizeof(l));
    if (!host_create(&h, software) || !host_get_back_buffer(&h)) {
        fprintf(stderr, "embed-d3d11: the host could not create its window, device or swapchain\n");
        host_destroy(&h);
        return 1;
    }
    if (lnv_context_create(NULL, &l.ctx) != LNV_OK || !lnv_setup(&l, &h)) {
        fprintf(stderr, "embed-d3d11: Lunivect setup failed: %s\n", l.ctx != NULL ? lnv_context_last_error(l.ctx) : "no context");
        ok = false;
    }
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    while (ok && !h.closed && (max_frames == 0 || frames < max_frames)) {
        MSG msg;
        static const float host_color[4] = {0.16f, 0.16f, 0.24f, 1.0f};
        D3D11_VIEWPORT vp;
        HostState before, after;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (h.closed) break;
        if (h.resized) {   /* the host resizes its swapchain; Lunivect gets the new back buffer */
            /* ResizeBuffers needs every reference to the old buffers gone: Lunivect releases an
             * imported texture once the GPU is done with it, at the start of a frame. */
            lnv_gpu_texture_destroy(l.dev, l.target);
            if (lnv_gpu_wait_idle(l.dev) == LNV_OK && lnv_gpu_begin_frame(l.dev, NULL) == LNV_OK) (void)lnv_gpu_end_frame(l.dev);
            host_release_back_buffer(&h);
            if (FAILED(IDXGISwapChain1_ResizeBuffers(h.swapchain, 0, h.width, h.height, DXGI_FORMAT_UNKNOWN, 0)) ||
                !host_get_back_buffer(&h) || !lnv_import_target(&l, &h)) {
                fprintf(stderr, "embed-d3d11: resize failed\n");
                ok = false;
                break;
            }
            h.resized = false;
        }
        /* the host's own frame: clear, and its own state left bound */
        ID3D11DeviceContext_ClearRenderTargetView(h.context, h.rtv, host_color);
        vp.TopLeftX = 0.0f;
        vp.TopLeftY = 0.0f;
        vp.Width = (float)h.width;
        vp.Height = (float)h.height;
        vp.MinDepth = 0.0f;
        vp.MaxDepth = 1.0f;
        ID3D11DeviceContext_OMSetRenderTargets(h.context, 1, &h.rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(h.context, 1, &vp);
        ID3D11DeviceContext_RSSetState(h.context, h.rs);
        ID3D11DeviceContext_IASetPrimitiveTopology(h.context, D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
        host_capture(&h, &before);
        /* Lunivect draws on the host's device and context */
        QueryPerformanceCounter(&now);
        if (!lnv_draw(&l, h.width, h.height, (double)(now.QuadPart - t0.QuadPart) / (double)freq.QuadPart)) {
            fprintf(stderr, "embed-d3d11: Lunivect frame failed: %s\n", lnv_context_last_error(l.ctx));
            ok = false;
            break;
        }
        host_capture(&h, &after);
        if (before.rtv != after.rtv || before.rs != after.rs || before.topology != after.topology ||
            before.vp_count != after.vp_count || memcmp(&before.vp, &after.vp, sizeof(vp)) != 0) {
            fprintf(stderr, "embed-d3d11: frame %llu: the host's pipeline state changed\n", (unsigned long long)frames);
            ok = false;
            break;
        }
        (void)IDXGISwapChain1_Present(h.swapchain, 1, 0);
        ++frames;
    }
    if (ok) printf("embed-d3d11: %llu frames; the host's state was intact after every Lunivect frame\n", (unsigned long long)frames);
    if (l.dev != NULL) {
        lnv_gpu_texture_destroy(l.dev, l.target);   /* Lunivect's view and reference only */
        lnv_gpu_pipeline_destroy(l.dev, l.pipeline);
        lnv_gpu_shader_destroy(l.dev, l.vs);
        lnv_gpu_shader_destroy(l.dev, l.ps);
        lnv_gpu_device_destroy(l.dev);
    }
    lnv_context_destroy(l.ctx);
    host_destroy(&h);
    return ok ? 0 : 1;
}
