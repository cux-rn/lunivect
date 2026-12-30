/*
 * Lunivect tests - colour spaces of real swapchains (RFC-0055) on D3D11, D3D12 and Vulkan.
 * SPDX-License-Identifier: MIT
 *
 * The window is never shown, and no setting of the display is read or changed: what a swapchain accepts does not depend on them.
 * Where the backend offers a colour space it must work, with real presents; where it does not it must say so and leave the
 * swapchain as it was. D3D always has the linear one (Windows 10 and later).
 */
#if defined(_WIN32)

#include "render_fx.h"

#include <stdio.h>
#include <string.h>

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#if defined(LNV_TEST_VULKAN)
bool test_vulkan_skip_presentation(void);   /* test_vulkan.c */
#endif

static LRESULT CALLBACK color_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND hidden_window(int w, int h)
{
    WNDCLASSW wc;
    RECT r = {0, 0, 0, 0};
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = color_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectColorTestWindow";
    (void)RegisterClassW(&wc);
    r.right = w;
    r.bottom = h;
    (void)AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, L"LunivectColorTestWindow", L"lunivect color test", WS_OVERLAPPEDWINDOW, 0, 0, r.right - r.left,
                           r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
}

/* A few frames; every back buffer must have `format` and the size. */
static void present_some(RenderFx *f, LnvGpuSwapchain *sc, LnvGpuFormat format, uint32_t w, uint32_t h)
{
    int i;
    for (i = 0; i < 3; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LnvGpuTexture back = {0};
        LnvGpuTextureDesc td;
        LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        memset(&td, 0, sizeof(td));
        LNV_CHECK_OK(lnv_gpu_texture_desc(f->dev, back, &td));
        LNV_CHECK_EQ_INT(td.format, format);
        LNV_CHECK(td.width == w && td.height == h);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.clear[0] = 2.0f;   /* above white */
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    }
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_format(sc), format);
}

static void run_color_space(LnvGpuBackend backend)
{
    RenderFx f;
    LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
    LnvGpuSwapchain *sc = NULL;
    LnvGpuFormat ordinary;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    uint32_t before, bits, cs;
    HWND hwnd;
    if (render_skip(backend)) return;
#if defined(LNV_TEST_VULKAN)
    if (backend == LNV_GPU_BACKEND_VULKAN && test_vulkan_skip_presentation()) return;
#endif
    LNV_REQUIRE(render_fx_init(&f, backend));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    hwnd = hidden_window(128, 96);
    LNV_REQUIRE(hwnd != NULL);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 128;
    sd.height = 96;
    sd.debug_name = "color";
    before = lnv_gpu_surface_color_spaces(f.dev, &sd.surface);   /* no swapchain on the window yet */
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
    LNV_REQUIRE(sc != NULL);
    ordinary = lnv_gpu_swapchain_format(sc);
    bits = lnv_gpu_surface_color_spaces(f.dev, &sd.surface);
    printf("  color spaces: 0x%x (0x%x before there was a swapchain)\n", (unsigned)bits, (unsigned)before);
    LNV_CHECK_EQ_U64(before, bits);
    LNV_CHECK((bits & (1u << LNV_GPU_COLOR_SPACE_SRGB)) != 0u);
    if (bits != (1u << LNV_GPU_COLOR_SPACE_SRGB)) LNV_CHECK((caps.features & LNV_GPU_FEAT_WIDE_SWAPCHAIN) != 0u);
    if (backend != LNV_GPU_BACKEND_VULKAN) {
        LNV_CHECK_EQ_U64(bits, (1u << LNV_GPU_COLOR_SPACE_SRGB) | (1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR));
        LNV_CHECK(caps.hdr_output);
    }
    present_some(&f, sc, ordinary, 128, 96);

    for (cs = LNV_GPU_COLOR_SPACE_DISPLAY_P3; cs <= LNV_GPU_COLOR_SPACE_SCRGB_LINEAR; ++cs) {
        LnvResult r = lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, cs);
        LnvGpuFormat format;
        if ((bits & (1u << cs)) == 0u) {
            LNV_CHECK_EQ_INT(r, LNV_ERR_UNSUPPORTED);
            present_some(&f, sc, ordinary, 128, 96);
            continue;
        }
        LNV_CHECK_OK(r);
        format = lnv_gpu_swapchain_format(sc);
        LNV_CHECK(cs != LNV_GPU_COLOR_SPACE_SCRGB_LINEAR || format == LNV_GPU_FORMAT_RGBA16_FLOAT);
        LNV_CHECK(cs != LNV_GPU_COLOR_SPACE_DISPLAY_P3 || format == LNV_GPU_FORMAT_BGRA8_UNORM || format == LNV_GPU_FORMAT_RGBA8_UNORM);
        present_some(&f, sc, format, 128, 96);
        /* a new size keeps it */
        LNV_CHECK(SetWindowPos(hwnd, NULL, 0, 0, 200, 160, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE) != 0);
        {
            RECT rc;
            uint32_t w, h;
            LNV_REQUIRE(GetClientRect(hwnd, &rc) != 0);
            w = (uint32_t)(rc.right - rc.left);
            h = (uint32_t)(rc.bottom - rc.top);
            LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, w, h));
            present_some(&f, sc, format, w, h);
            /* changed while the window has no size, seen when it has one again */
            LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));
            LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB));
            LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, w, h));
            present_some(&f, sc, LNV_GPU_FORMAT_BGRA8_UNORM, w, h);
        }
        {
            RECT r2 = {0, 0, 128, 96};
            (void)AdjustWindowRect(&r2, WS_OVERLAPPEDWINDOW, FALSE);
            (void)SetWindowPos(hwnd, NULL, 0, 0, r2.right - r2.left, r2.bottom - r2.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
            LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 128, 96));
            ordinary = LNV_GPU_FORMAT_BGRA8_UNORM;
        }
    }
    lnv_gpu_swapchain_destroy(sc);
    sc = NULL;

    if ((bits & (1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR)) != 0u) {   /* made with it, and back after the device was lost */
        sd.color_space = LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
        LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
        LNV_REQUIRE(sc != NULL);
        present_some(&f, sc, LNV_GPU_FORMAT_RGBA16_FLOAT, 128, 96);
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        f.log.warnings = 0;   /* the loss is logged */
        present_some(&f, sc, LNV_GPU_FORMAT_RGBA16_FLOAT, 128, 96);
        lnv_gpu_swapchain_destroy(sc);
    }
    DestroyWindow(hwnd);
    render_fx_destroy(&f, __LINE__);
}

#if defined(LNV_TEST_D3D11)
static void test_d3d11_color_space(void) { run_color_space(LNV_GPU_BACKEND_D3D11); }
#endif
#if defined(LNV_TEST_D3D12)
static void test_d3d12_color_space(void) { run_color_space(LNV_GPU_BACKEND_D3D12); }
#endif
#if defined(LNV_TEST_VULKAN)
static void test_vulkan_color_space(void) { run_color_space(LNV_GPU_BACKEND_VULKAN); }
#endif

LNV_TEST_SUITE(gpu_swapchain_color) = {
#if defined(LNV_TEST_D3D11)
    {"gpu.d3d11.swapchain_color_space", test_d3d11_color_space},
#endif
#if defined(LNV_TEST_D3D12)
    {"gpu.d3d12.swapchain_color_space", test_d3d12_color_space},
#endif
#if defined(LNV_TEST_VULKAN)
    {"gpu.vulkan.swapchain_color_space", test_vulkan_color_space},
#endif
};
LNV_TEST_SUITE_COUNT(gpu_swapchain_color);

#else
typedef int lnv_test_swapchain_color_empty_;   /* a translation unit must not be empty */
#endif
