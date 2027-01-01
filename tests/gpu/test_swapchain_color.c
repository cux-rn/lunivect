/*
 * Lunivect tests - colour spaces of real swapchains (RFC-0055) on D3D11, D3D12, Vulkan and, on Android, GLES3.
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

#elif defined(__ANDROID__)

#include "render_fx.h"

#include <dlfcn.h>
#include <stdio.h>
#include <string.h>

/* An AImageReader is the window. Nobody sees it; the system takes its colour space from the same place as that of a real one, and it says
 * what has arrived. What the display does with the colours is for tools/android/device_test.py and for eyes. */
#define COLOR_W 64
#define COLOR_H 48
#define COLOR_AT_WORK 4

typedef struct ColorWindow {
    void *media, *android, *reader, *window;
    bool wide;                                                     /* it takes RGBA16_FLOAT, else RGBA8 */
    int32_t (*acquire)(void *reader, void **out_image);
    void (*release)(void *image);
    void (*close)(void *reader);
    int32_t (*data)(const void *image, int plane, uint8_t **out, int *out_len);
    int32_t (*data_space)(void *window);                           /* API 28 */
} ColorWindow;

static bool color_name(void *lib, const char *name, void *out)
{
    void *s = lib != NULL ? dlsym(lib, name) : NULL;
    memcpy(out, &s, sizeof(s));
    return s != NULL;
}

static bool color_open(ColorWindow *w, bool wide)
{
    int32_t (*make)(int32_t width, int32_t height, int32_t format, int32_t count, void **out) = NULL;
    int32_t (*window)(void *reader, void **out) = NULL;
    memset(w, 0, sizeof(*w));
    w->wide = wide;
    w->media = dlopen("libmediandk.so", RTLD_NOW | RTLD_LOCAL);
    w->android = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    return color_name(w->media, "AImageReader_new", (void *)&make) && color_name(w->media, "AImageReader_getWindow", (void *)&window) &&
           color_name(w->media, "AImageReader_acquireLatestImage", (void *)&w->acquire) &&
           color_name(w->media, "AImage_delete", (void *)&w->release) && color_name(w->media, "AImageReader_delete", (void *)&w->close) &&
           color_name(w->media, "AImage_getPlaneData", (void *)&w->data) &&
           color_name(w->android, "ANativeWindow_getBuffersDataSpace", (void *)&w->data_space) &&
           make(COLOR_W, COLOR_H, wide ? 0x16 : 1, COLOR_AT_WORK, &w->reader) == 0 && window(w->reader, &w->window) == 0 && w->window != NULL;
}

static void color_close(ColorWindow *w)
{
    if (w->reader != NULL) w->close(w->reader);
    if (w->android != NULL) (void)dlclose(w->android);
    if (w->media != NULL) (void)dlclose(w->media);
}

/* A few frames of one colour. *out_pixel: what the last one has, as it is in the buffer; false: it did not get there. */
static bool color_present(RenderFx *f, LnvGpuSwapchain *sc, ColorWindow *w, const float rgba[4], uint8_t out_pixel[8])
{
    bool got = false;
    int i;
    for (i = 0; i < 5; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
        LnvGpuTexture back = {0};
        void *image = NULL;
        uint8_t *data = NULL;
        int len = 0;
        memset(&att, 0, sizeof(att));
        if (lnv_gpu_begin_frame(f->dev, NULL) != LNV_OK) return false;
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f->dev, &cmd));
        if (cmd == NULL) return false;
        att.texture = back;
        memcpy(att.clear, rgba, sizeof(att.clear));
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f->dev));
        if (w->acquire(w->reader, &image) != 0 || image == NULL) continue;
        got = w->data(image, 0, &data, &len) == 0 && data != NULL && len >= 8;
        if (got) memcpy(out_pixel, data, 8u);
        w->release(image);
    }
    return got;
}

/* Half floats, as they are in memory. */
static bool color_is(const uint8_t *at, uint16_t r, uint16_t g, uint16_t b)
{
    uint16_t have[3];
    memcpy(have, at, sizeof(have));
    if (have[0] == r && have[1] == g && have[2] == b) return true;
    printf("  0x%x 0x%x 0x%x\n", (unsigned)have[0], (unsigned)have[1], (unsigned)have[2]);
    return false;
}

static bool color_is_bytes(const uint8_t *at, uint8_t r, uint8_t g, uint8_t b)
{
    if (at[0] == r && at[1] == g && at[2] == b && at[3] == 255u) return true;
    printf("  %u %u %u %u\n", (unsigned)at[0], (unsigned)at[1], (unsigned)at[2], (unsigned)at[3]);
    return false;
}

/* `cs` with a window that has the format for it, and back again. */
static void run_color_space(LnvGpuBackend backend, LnvGpuColorSpace cs)
{
    static const int32_t k_data_space[] = {142671872, 143261696, 406913024};   /* ADATASPACE_SRGB, _DISPLAY_P3, _SCRGB_LINEAR */
    static const float k_color[4] = {0.25f, 0.5f, 0.75f, 1.0f}, k_bright[4] = {-0.25f, 1.0f, 3.0f, 1.0f};
    const bool wide = cs == LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    const LnvGpuColorSpace no = cs == LNV_GPU_COLOR_SPACE_DISPLAY_P3 ? LNV_GPU_COLOR_SPACE_SCRGB_LINEAR : LNV_GPU_COLOR_SPACE_DISPLAY_P3;
    RenderFx f;
    ColorWindow w;
    LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
    LnvGpuSwapchain *sc = NULL;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    uint32_t bits;
    uint8_t p[8] = {0};
    int32_t first;
    if (render_skip(backend)) return;
    if (!color_open(&w, wide)) {
        printf("  SKIP: an AImageReader that says its data space needs Android 9\n");
        color_close(&w);
        return;
    }
    LNV_REQUIRE(render_fx_init(&f, backend));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    sd.surface.kind = LNV_NATIVE_SURFACE_ANDROID;
    sd.surface.window = w.window;
    sd.width = COLOR_W;
    sd.height = COLOR_H;
    sd.debug_name = "color";
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
    LNV_REQUIRE(sc != NULL);
    bits = lnv_gpu_surface_color_spaces(f.dev, &sd.surface);
    printf("  color spaces: 0x%x\n", (unsigned)bits);
    if (bits != (1u << LNV_GPU_COLOR_SPACE_SRGB)) LNV_CHECK((caps.features & LNV_GPU_FEAT_WIDE_SWAPCHAIN) != 0u);
    if (backend == LNV_GPU_BACKEND_GLES3) {
        LNV_CHECK((bits & (1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR)) == 0u);
        LNV_CHECK(!caps.hdr_output);
    }
    if ((bits & (1u << no)) == 0u) LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, no), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(color_present(&f, sc, &w, k_color, p), !wide);
    first = w.data_space(w.window);
    LNV_CHECK(first == k_data_space[0] || first == 0);
    if (!wide) LNV_CHECK(color_is_bytes(p, 64u, 128u, 191u));

    if ((bits & (1u << cs)) == 0u) {
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, cs), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(color_present(&f, sc, &w, k_color, p), !wide);
        LNV_CHECK_EQ_INT(w.data_space(w.window), first);
    } else {
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, cs));
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_format(sc), wide ? LNV_GPU_FORMAT_RGBA16_FLOAT : LNV_GPU_FORMAT_RGBA8_UNORM);
        memset(p, 0, sizeof(p));
        LNV_CHECK(color_present(&f, sc, &w, wide ? k_bright : k_color, p));
        LNV_CHECK_EQ_INT(w.data_space(w.window), k_data_space[cs]);
        if (wide) {
            LNV_CHECK(color_is(p, 0xB400u, 0x3C00u, 0x4200u));     /* -0.25, 1, 3 */
        } else {                                                   /* nobody has applied the curve once more */
            LNV_CHECK(color_is_bytes(p, 64u, 128u, 191u));
        }
        /* the size again, as after the window has moved */
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0u, 0u));
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, COLOR_W, COLOR_H));
        LNV_CHECK(color_present(&f, sc, &w, k_color, p));
        LNV_CHECK_EQ_INT(w.data_space(w.window), k_data_space[cs]);
        /* the device is lost and comes back */
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        f.log.warnings = 0;
        LNV_CHECK(color_present(&f, sc, &w, k_color, p));
        LNV_CHECK_EQ_INT(w.data_space(w.window), k_data_space[lnv_gpu_swapchain_format(sc) == LNV_GPU_FORMAT_RGBA16_FLOAT || !wide ? cs : 0u]);
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB));
        LNV_CHECK_EQ_INT(color_present(&f, sc, &w, k_color, p), !wide);
        LNV_CHECK_EQ_INT(w.data_space(w.window), first);
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_format(sc), LNV_GPU_FORMAT_RGBA8_UNORM);
    }
    lnv_gpu_swapchain_destroy(sc);
    render_fx_destroy(&f, __LINE__);
    color_close(&w);
}

#if defined(LNV_TEST_VULKAN)
static void test_vulkan_p3(void) { run_color_space(LNV_GPU_BACKEND_VULKAN, LNV_GPU_COLOR_SPACE_DISPLAY_P3); }
static void test_vulkan_linear(void) { run_color_space(LNV_GPU_BACKEND_VULKAN, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR); }
#endif
#if defined(LNV_TEST_GLES3)
static void test_gles3_p3(void) { run_color_space(LNV_GPU_BACKEND_GLES3, LNV_GPU_COLOR_SPACE_DISPLAY_P3); }
static void test_gles3_linear(void) { run_color_space(LNV_GPU_BACKEND_GLES3, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR); }
#endif

LNV_TEST_SUITE(gpu_swapchain_color) = {
#if defined(LNV_TEST_VULKAN)
    {"gpu.vulkan.swapchain_p3", test_vulkan_p3},
    {"gpu.vulkan.swapchain_linear", test_vulkan_linear},
#endif
#if defined(LNV_TEST_GLES3)
    {"gpu.gles3.swapchain_p3", test_gles3_p3},
    {"gpu.gles3.swapchain_linear", test_gles3_linear},
#endif
};
LNV_TEST_SUITE_COUNT(gpu_swapchain_color);

#else
typedef int lnv_test_swapchain_color_empty_;   /* a translation unit must not be empty */
#endif
