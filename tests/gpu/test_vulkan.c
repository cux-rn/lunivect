/*
 * Tests: Vulkan specifics (T1-GPU-03): device selection and caps, swapchains (Win32), and embedding
 * into a host's Vulkan device (embed_vulkan). The rendering tests shared with D3D11 are in
 * test_render.c (gpu.vulkan.<name>). render_fx.h lists the environment switches; by default the
 * tests run on lavapipe, and with LNV_TEST_VK_VALIDATION=1 every message of the validation layer
 * (including synchronization validation) fails the test.
 * SPDX-License-Identifier: MIT
 */
#include "render_fx.h"
#include "lunivect/gpu_vulkan.h"
#include "lnv_volk.h"
#include "shaders/generated/basic.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#if defined(__ANDROID__)
#  include <android/hardware_buffer.h>
#  include <dlfcn.h>
#elif defined(LNV_PLATFORM_LINUX)
#  include <dlfcn.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool env_is(const char *name, const char *value)
{
    const char *v = getenv(name);
    return v != NULL && strcmp(v, value) == 0;
}

#if defined(__ANDROID__)
/* KI-2288: whoever comes into the driver of the GPU with Vulkan has been there with EGL before, which only one thread at a time can be. */
static void test_vulkan_egl_first(void)
{
    typedef void *(*GetDisplay)(void *);
    typedef const char *(*QueryString)(void *, int32_t);
    void *lib = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL), *sym;
    GetDisplay get = NULL;
    QueryString query = NULL;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LNV_REQUIRE(lib != NULL);
    sym = dlsym(lib, "eglGetDisplay");
    memcpy(&get, &sym, sizeof(get));
    sym = dlsym(lib, "eglQueryString");
    memcpy(&query, &sym, sizeof(query));
    LNV_REQUIRE(get != NULL && query != NULL);
    if (query(get(NULL), 0x3054) != NULL) printf("  EGL was there before: this says nothing\n");      /* EGL_VERSION */
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    if (lnv_gpu_device_create(ctx, &dd, &dev) == LNV_OK) lnv_gpu_device_destroy(dev);
    lnv_context_destroy(ctx);
    LNV_CHECK(query(get(NULL), 0x3054) != NULL);
}
#endif

static void test_vulkan_device(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuDevice *any = NULL;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    printf("  test device: '%s' driver %s (%s)\n", caps.device_name, caps.driver_version, caps.software ? "software" : "hardware");
    LNV_CHECK(caps.backend == LNV_GPU_BACKEND_VULKAN && caps.shader_format == LNV_GPU_SHADER_SPIRV);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_DRAW_BASE_VERTEX) != 0u);
    LNV_CHECK((caps.features & LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE) != 0u);
    LNV_CHECK(caps.max_uniform_block_size >= 16384u && caps.max_uniform_blocks_per_stage >= 12u);
    LNV_CHECK(caps.max_sampled_textures_per_stage >= 16u && caps.max_samplers_per_stage >= 16u);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM) &
               (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
                LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE)) ==
              (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_FILTERABLE |
               LNV_GPU_FORMAT_FEATURE_RENDER_TARGET | LNV_GPU_FORMAT_FEATURE_BLENDABLE));
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_R32_UINT) & LNV_GPU_FORMAT_FEATURE_BLENDABLE) == 0u);
    LNV_CHECK(caps.device_name[0] != '\0');
    LNV_CHECK(caps.max_texture_2d >= 4096 && caps.max_texture_2d <= LNV_GPU_TEXTURE_SIZE_LIMIT);
    LNV_CHECK(caps.uniform_offset_alignment >= 1 && caps.uniform_offset_alignment <= 256);
    LNV_CHECK(caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO));
    LNV_CHECK(caps.software == !env_is("LNV_TEST_VK_HARDWARE", "1"));
    LNV_CHECK(lnv_gpu_vulkan_instance(f.dev) != VK_NULL_HANDLE && lnv_gpu_vulkan_device(f.dev) != VK_NULL_HANDLE);
    LNV_CHECK(lnv_gpu_vulkan_physical_device(f.dev) != VK_NULL_HANDLE && lnv_gpu_vulkan_queue_family(f.dev) != UINT32_MAX);
    /* AUTO: D3D11 where it is compiled in (Windows), Vulkan elsewhere */
    if (lnv_gpu_device_create(f.ctx, &dd, &any) == LNV_OK) {
        caps = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(any, &caps));
        printf("  AUTO: %s '%s'\n", lnv_gpu_backend_name(caps.backend), caps.device_name);
#if defined(LNV_TEST_D3D11)
        LNV_CHECK(caps.backend == LNV_GPU_BACKEND_D3D11);
#else
        LNV_CHECK(caps.backend == LNV_GPU_BACKEND_VULKAN);
#endif
        lnv_gpu_device_destroy(any);
    }
    f.log.warnings = 0;   /* AUTO may warn about falling back to a software rasterizer */
    /* not Vulkan devices */
    LNV_CHECK(lnv_gpu_vulkan_device(NULL) == VK_NULL_HANDLE && lnv_gpu_vulkan_queue_family(NULL) == UINT32_MAX);
    /* Simulated loss without recovery: the lost device can still be destroyed cleanly.
     * Full recovery is tested in gpu.vulkan.recover. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK(lnv_gpu_device_is_lost(f.dev));
    render_fx_destroy(&f, __LINE__);
}

#if defined(_WIN32)
static LRESULT CALLBACK test_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* A hidden window whose client area is w x h. */
static HWND test_window(int w, int h)
{
    WNDCLASSW wc;
    RECT r = {0, 0, 0, 0};
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = test_wndproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"LunivectVulkanTestWindow";
    (void)RegisterClassW(&wc);
    r.right = w;
    r.bottom = h;
    (void)AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    return CreateWindowExW(0, L"LunivectVulkanTestWindow", L"lunivect vulkan test", WS_OVERLAPPEDWINDOW, 0, 0, r.right - r.left,
                           r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
}

/*
 * KI-035: some sandboxed command runners start processes on a desktop of their own (for example
 * "exebox-..."), not on the interactive "Default" desktop. A window there is never displayed, and
 * lavapipe's Win32 swapchain then reports LNV_ERR_SWAPCHAIN_OUT_OF_DATE from present and acquire.
 * The swapchain test needs a window that can be presented to. Like the other optional parts of the
 * tests, it is skipped only when the machine says so: LNV_TEST_VK_PRESENT_OPTIONAL=1 (render_fx.h).
 * Without it the test runs and fails there, so a CI runner that is not on "Default" cannot lose the
 * swapchain coverage silently (CI does not show the output of passing tests).
 */
bool test_vulkan_skip_presentation(void);   /* also for test_swapchain_color.c */
bool test_vulkan_skip_presentation(void)
{
    wchar_t name[128];
    DWORD needed = 0;
    HDESK desk = GetThreadDesktop(GetCurrentThreadId());
    if (desk == NULL || !GetUserObjectInformationW(desk, UOI_NAME, name, (DWORD)sizeof(name), &needed)) {
        return false;   /* unknown: run the test */
    }
    if (lstrcmpiW(name, L"Default") == 0) return false;
    if (env_is("LNV_TEST_VK_PRESENT_OPTIONAL", "1")) {
        printf("  SKIP gpu.vulkan.swapchain (KI-035, LNV_TEST_VK_PRESENT_OPTIONAL=1): the thread's desktop is '%ls', "
               "not the interactive 'Default'\n",
               name);
        return true;
    }
    printf("  note (KI-035): the thread's desktop is '%ls', not the interactive 'Default'. Windows there are never "
           "displayed, so presenting is expected to fail; set LNV_TEST_VK_PRESENT_OPTIONAL=1 to skip this test\n",
           name);
    return false;
}

static void test_vulkan_swapchain(void)
{
    RenderFx f;
    HWND hwnd;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc td;
    int i;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    if (test_vulkan_skip_presentation()) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    hwnd = test_window(256, 192);
    LNV_REQUIRE(hwnd != NULL);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 256;
    sd.height = 192;
    sd.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
    sd.present_mode = LNV_GPU_PRESENT_MAILBOX;   /* falls back to FIFO where the surface lacks it */
    sd.debug_name = "vulkan test window";
    LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));
    LNV_REQUIRE(sc != NULL);
    for (i = 0; i < 6; ++i) {
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        if (i == 3) {   /* on Win32 the images follow the window's client area (Windows keeps a minimum width) */
            RECT r = {0, 0, 160, 120};
            (void)AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
            (void)SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
            LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 160, 120));
        }
        /* frame pacing: vkWaitForPresentKHR where the device has present_wait, otherwise nothing */
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
        LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
        LNV_CHECK_EQ_U64(td.width, i < 3 ? 256u : 160u);
        LNV_CHECK_EQ_U64(td.height, i < 3 ? 192u : 120u);
        LNV_CHECK(td.format == LNV_GPU_FORMAT_BGRA8_UNORM_SRGB);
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
    /* acquired and presented without rendering: the image still goes through its layouts */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));   /* minimized */
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_BUSY);
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    lnv_gpu_swapchain_destroy(sc);
    sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;   /* no such surface in this build */
    sd.surface.window = hwnd;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "no surface support for cocoa") != NULL);
    render_fx_destroy(&f, __LINE__);
    DestroyWindow(hwnd);
}

void lnv_vk_set_acquire_hook_for_test_(LnvGpuDevice *device, bool disable_present_wait,
                                       PFN_vkAcquireNextImageKHR hook,
                                       PFN_vkAcquireNextImageKHR *out_orig);

typedef struct VkAcquireHookState_ {
    PFN_vkAcquireNextImageKHR orig;
    uint32_t calls;
    uint64_t last_timeout;
    bool inject_once;
    VkResult inject_result;
    bool force_suboptimal_once;
} VkAcquireHookState_;

static VkAcquireHookState_ g_vk_acq_hook_;

static VKAPI_ATTR VkResult VKAPI_CALL test_vk_acquire_hook_(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout,
                                                            VkSemaphore semaphore, VkFence fence, uint32_t *pImageIndex)
{
    VkResult vr;
    g_vk_acq_hook_.calls++;
    g_vk_acq_hook_.last_timeout = timeout;
    if (g_vk_acq_hook_.inject_once) {
        g_vk_acq_hook_.inject_once = false;
        return g_vk_acq_hook_.inject_result;
    }
    vr = g_vk_acq_hook_.orig(device, swapchain, timeout, semaphore, fence, pImageIndex);
    if (vr == VK_SUCCESS && g_vk_acq_hook_.force_suboptimal_once) {
        g_vk_acq_hook_.force_suboptimal_once = false;
        return VK_SUBOPTIMAL_KHR;
    }
    return vr;
}

static void test_vulkan_ki2162_swapchain_wait_no_present_wait(void)
{
    RenderFx f;
    HWND hwnd;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    LnvGpuTextureDesc td;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    RECT r;

    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    if (test_vulkan_skip_presentation()) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    memset(&g_vk_acq_hook_, 0, sizeof(g_vk_acq_hook_));
    lnv_vk_set_acquire_hook_for_test_(f.dev, true, test_vk_acquire_hook_, &g_vk_acq_hook_.orig);
    LNV_REQUIRE(g_vk_acq_hook_.orig != NULL);

    hwnd = test_window(256, 192);
    LNV_REQUIRE(hwnd != NULL);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
    sd.surface.window = hwnd;
    sd.width = 256u;
    sd.height = 192u;
    sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
    sd.present_mode = LNV_GPU_PRESENT_FIFO;
    sd.debug_name = "vulkan ki2162";
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);

    /* 1. Busy swapchain with timeout 0 must return LNV_ERR_TIMEOUT without blocking. */
    g_vk_acq_hook_.calls = 0u;
    g_vk_acq_hook_.last_timeout = UINT64_MAX;
    g_vk_acq_hook_.inject_once = true;
    g_vk_acq_hook_.inject_result = VK_NOT_READY;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_wait(sc, 0), LNV_ERR_TIMEOUT);
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.last_timeout, 0u);

    g_vk_acq_hook_.inject_once = true;
    g_vk_acq_hook_.inject_result = VK_TIMEOUT;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_wait(sc, 0), LNV_ERR_TIMEOUT);
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 2u);
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.last_timeout, 0u);

    /* 2. Ready image is stashed by swapchain_wait(0), idempotent on repeat wait, and consumed by acquire. */
    g_vk_acq_hook_.calls = 0u;
    g_vk_acq_hook_.last_timeout = UINT64_MAX;
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.last_timeout, 0u);
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = back;
    att.clear[2] = 0.75f;
    att.clear[3] = 1.0f;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* 3. VK_SUBOPTIMAL_KHR during wait keeps the stashed image usable for this acquire and recreates on the next frame. */
    g_vk_acq_hook_.calls = 0u;
    g_vk_acq_hook_.force_suboptimal_once = true;
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 16000000));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.last_timeout, 16000000u);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* Next wait sees needs_recreate set by acquire's suboptimal handling, so acquire rebuilds and acquires. */
    g_vk_acq_hook_.calls = 0u;
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 0u);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* 4. Stash followed by resize discards the stashed image and acquires from the rebuilt swapchain. */
    g_vk_acq_hook_.calls = 0u;
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    r.left = 0;
    r.top = 0;
    r.right = 160;
    r.bottom = 120;
    (void)AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    (void)SetWindowPos(hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 160u, 120u));
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 2u);
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, back, &td));
    LNV_CHECK_EQ_U64(td.width, 160u);
    LNV_CHECK_EQ_U64(td.height, 120u);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* 5. OUT_OF_DATE during wait marks needs_recreate and returns LNV_OK so acquire rebuilds. */
    g_vk_acq_hook_.calls = 0u;
    g_vk_acq_hook_.inject_once = true;
    g_vk_acq_hook_.inject_result = VK_ERROR_OUT_OF_DATE_KHR;
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 1u);
    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.calls, 2u);
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

    /* 6. Stashing an image and destroying the swapchain without acquiring cleans up without validation errors. */
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, -1));
    LNV_CHECK_EQ_U64(g_vk_acq_hook_.last_timeout, UINT64_MAX);
    lnv_vk_set_acquire_hook_for_test_(f.dev, false, g_vk_acq_hook_.orig, NULL);
    lnv_gpu_swapchain_destroy(sc);
    render_fx_destroy(&f, __LINE__);
    DestroyWindow(hwnd);
}
#endif

/* ---- embed_vulkan: Lunivect records into a host's command buffer (05-context §4.1) ------------------------- */

typedef struct HostLog {
    int messages;
    char last[1024];
} HostLog;

static VKAPI_ATTR VkBool32 VKAPI_CALL host_debug_cb(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
                                                   VkDebugUtilsMessageTypeFlagsEXT types,
                                                   const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
    HostLog *l = (HostLog *)user;
    (void)severity;
    (void)types;
    l->messages++;
    (void)snprintf(l->last, sizeof(l->last), "%s", data->pMessage != NULL ? data->pMessage : "");
    return VK_FALSE;
}

typedef struct Host {
    PFN_vkGetInstanceProcAddr gipa;
    struct VolkInstanceTable it;
    struct VolkDeviceTable dt;
    VkInstance instance;
    VkDebugUtilsMessengerEXT messenger;
    VkPhysicalDevice phys;
    uint32_t qf;
    VkDevice device;
    VkQueue queue;
    VkImage image;
    VkDeviceMemory image_mem;
    VkBuffer buffer;
    VkDeviceMemory buffer_mem;
    unsigned char *mapped;
    VkCommandPool pool;
    VkCommandBuffer cb;
    VkFence fence;
    HostLog log;
} Host;

static uint32_t host_memory_type(Host *h, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t i;
    h->it.vkGetPhysicalDeviceMemoryProperties(h->phys, &mp);
    for (i = 0; i < mp.memoryTypeCount; ++i) {
        if ((bits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) return i;
    }
    return UINT32_MAX;
}

/* Instance (with validation when requested), a device with dynamic rendering, a 64x64 RGBA8 render
 * target, a readback buffer, a command buffer and a fence: what a host application owns. */
static bool host_create(Host *h)
{
    PFN_vkCreateInstance create_instance;
    VkApplicationInfo app;
    VkInstanceCreateInfo ici;
    const char *layers[1] = {"VK_LAYER_KHRONOS_validation"};
    const char *exts[1] = {VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    bool validation = env_is("LNV_TEST_VK_VALIDATION", "1"), hardware = env_is("LNV_TEST_VK_HARDWARE", "1");
    VkPhysicalDevice phys[16];
    uint32_t n = 16, i;
    float prio = 1.0f;
    VkDeviceQueueCreateInfo qi;
    VkPhysicalDeviceVulkan13Features f13;
    VkDeviceCreateInfo dci;
    VkImageCreateInfo ii;
    VkBufferCreateInfo bi;
    VkMemoryRequirements mr;
    VkMemoryAllocateInfo mai;
    VkCommandPoolCreateInfo cpi;
    VkCommandBufferAllocateInfo cai;
    VkFenceCreateInfo fi;
    void *mapped = NULL;
    memset(h, 0, sizeof(*h));
    if (lnv_volk_load_loader(&h->gipa) != VK_SUCCESS) return false;
    create_instance = (PFN_vkCreateInstance)h->gipa(VK_NULL_HANDLE, "vkCreateInstance");
    memset(&app, 0, sizeof(app));
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "lunivect embed_vulkan host";
    app.apiVersion = VK_API_VERSION_1_3;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    if (validation) {
        ici.enabledLayerCount = 1;
        ici.ppEnabledLayerNames = layers;
        ici.enabledExtensionCount = 1;
        ici.ppEnabledExtensionNames = exts;
    }
    if (create_instance(&ici, NULL, &h->instance) != VK_SUCCESS) return false;
    lnv_volk_load_tables(h->gipa, h->instance, VK_NULL_HANDLE, &h->it, NULL);
    if (validation) {
        VkDebugUtilsMessengerCreateInfoEXT mi;
        memset(&mi, 0, sizeof(mi));
        mi.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        mi.pfnUserCallback = host_debug_cb;
        mi.pUserData = &h->log;
        if (h->it.vkCreateDebugUtilsMessengerEXT(h->instance, &mi, NULL, &h->messenger) != VK_SUCCESS) return false;
    }
    if (h->it.vkEnumeratePhysicalDevices(h->instance, &n, phys) < 0) return false;
    for (i = 0; i < n && h->phys == VK_NULL_HANDLE; ++i) {
        VkPhysicalDeviceProperties p;
        VkQueueFamilyProperties qfp[16];
        uint32_t nq = 16, q;
        h->it.vkGetPhysicalDeviceProperties(phys[i], &p);
        if (p.apiVersion < VK_API_VERSION_1_3 || (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) == hardware) continue;
        h->it.vkGetPhysicalDeviceQueueFamilyProperties(phys[i], &nq, qfp);
        for (q = 0; q < nq; ++q) {
            if (qfp[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
                h->phys = phys[i];
                h->qf = q;
                break;
            }
        }
    }
    if (h->phys == VK_NULL_HANDLE) return false;
    memset(&qi, 0, sizeof(qi));
    qi.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qi.queueFamilyIndex = h->qf;
    qi.queueCount = 1;
    qi.pQueuePriorities = &prio;
    memset(&f13, 0, sizeof(f13));
    f13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    f13.dynamicRendering = VK_TRUE;
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.pNext = &f13;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qi;
    if (h->it.vkCreateDevice(h->phys, &dci, NULL, &h->device) != VK_SUCCESS) return false;
    lnv_volk_load_tables(h->gipa, h->instance, h->device, NULL, &h->dt);
    h->dt.vkGetDeviceQueue(h->device, h->qf, 0, &h->queue);

    memset(&ii, 0, sizeof(ii));
    ii.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = VK_FORMAT_R8G8B8A8_UNORM;
    ii.extent.width = RT_SIZE;
    ii.extent.height = RT_SIZE;
    ii.extent.depth = 1;
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (h->dt.vkCreateImage(h->device, &ii, NULL, &h->image) != VK_SUCCESS) return false;
    h->dt.vkGetImageMemoryRequirements(h->device, h->image, &mr);
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = host_memory_type(h, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX) mai.memoryTypeIndex = host_memory_type(h, mr.memoryTypeBits, 0);
    if (h->dt.vkAllocateMemory(h->device, &mai, NULL, &h->image_mem) != VK_SUCCESS) return false;
    if (h->dt.vkBindImageMemory(h->device, h->image, h->image_mem, 0) != VK_SUCCESS) return false;

    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bi.size = (VkDeviceSize)RT_SIZE * RT_SIZE * 4u;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (h->dt.vkCreateBuffer(h->device, &bi, NULL, &h->buffer) != VK_SUCCESS) return false;
    h->dt.vkGetBufferMemoryRequirements(h->device, h->buffer, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex =
        host_memory_type(h, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mai.memoryTypeIndex == UINT32_MAX) return false;
    if (h->dt.vkAllocateMemory(h->device, &mai, NULL, &h->buffer_mem) != VK_SUCCESS) return false;
    if (h->dt.vkBindBufferMemory(h->device, h->buffer, h->buffer_mem, 0) != VK_SUCCESS) return false;
    if (h->dt.vkMapMemory(h->device, h->buffer_mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS) return false;
    h->mapped = (unsigned char *)mapped;

    memset(&cpi, 0, sizeof(cpi));
    cpi.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpi.queueFamilyIndex = h->qf;
    if (h->dt.vkCreateCommandPool(h->device, &cpi, NULL, &h->pool) != VK_SUCCESS) return false;
    memset(&cai, 0, sizeof(cai));
    cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cai.commandPool = h->pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    if (h->dt.vkAllocateCommandBuffers(h->device, &cai, &h->cb) != VK_SUCCESS) return false;
    memset(&fi, 0, sizeof(fi));
    fi.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    return h->dt.vkCreateFence(h->device, &fi, NULL, &h->fence) == VK_SUCCESS;
}

static void host_destroy(Host *h)
{
    if (h->device != VK_NULL_HANDLE) {
        (void)h->dt.vkDeviceWaitIdle(h->device);
        if (h->fence != VK_NULL_HANDLE) h->dt.vkDestroyFence(h->device, h->fence, NULL);
        if (h->pool != VK_NULL_HANDLE) h->dt.vkDestroyCommandPool(h->device, h->pool, NULL);
        if (h->buffer != VK_NULL_HANDLE) h->dt.vkDestroyBuffer(h->device, h->buffer, NULL);
        if (h->buffer_mem != VK_NULL_HANDLE) h->dt.vkFreeMemory(h->device, h->buffer_mem, NULL);
        if (h->image != VK_NULL_HANDLE) h->dt.vkDestroyImage(h->device, h->image, NULL);
        if (h->image_mem != VK_NULL_HANDLE) h->dt.vkFreeMemory(h->device, h->image_mem, NULL);
        h->dt.vkDestroyDevice(h->device, NULL);
    }
    if (h->instance != VK_NULL_HANDLE) {
        if (h->messenger != VK_NULL_HANDLE) h->it.vkDestroyDebugUtilsMessengerEXT(h->instance, h->messenger, NULL);
        h->it.vkDestroyInstance(h->instance, NULL);
    }
}

static void host_image_barrier(Host *h, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags src_stage, VkAccessFlags src,
                               VkPipelineStageFlags dst_stage, VkAccessFlags dst)
{
    VkImageMemoryBarrier b;
    memset(&b, 0, sizeof(b));
    b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b.srcAccessMask = src;
    b.dstAccessMask = dst;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = h->image;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.levelCount = 1;
    b.subresourceRange.layerCount = 1;
    h->dt.vkCmdPipelineBarrier(h->cb, src_stage, dst_stage, 0, 0, NULL, 0, NULL, 1, &b);
}

static void test_vulkan_embed(void)
{
    RenderFx f;
    Host h;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static const unsigned char white[4] = {255, 255, 255, 255};
    LnvGpuVulkanImport imp;
    LnvGpuVulkanImageImport img;
    LnvGpuTexture target = {0}, tex = {0};
    LnvGpuCaps caps;
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    uint32_t frame;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_context(&f));
    if (!host_create(&h)) {
        host_destroy(&h);
        lnv_test_failf(__FILE__, __LINE__, "the test host could not create its Vulkan instance and device");
        render_fx_destroy(&f, __LINE__);
        return;
    }
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.get_instance_proc_addr = h.gipa;
    imp.instance = h.instance;
    imp.physical_device = h.phys;
    imp.device = h.device;
    imp.queue_family = h.qf;
    imp.api_version = VK_API_VERSION_1_3;
    imp.flags = 0;   /* without DYNAMIC_RENDERING the import is refused */
    LNV_CHECK_EQ_INT(lnv_gpu_device_import_vulkan(f.ctx, &imp, NULL, &f.dev), LNV_ERR_UNSUPPORTED);
    imp.flags = LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING;
    LNV_REQUIRE(lnv_gpu_device_import_vulkan(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
    LNV_CHECK(lnv_gpu_vulkan_device(f.dev) == h.device);
    LNV_REQUIRE(render_fx_setup(&f));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    if (caps.timestamp_queries) {
        LNV_CHECK_OK(lnv_gpu_set_timing(f.dev, true));
    } else {
        LNV_CHECK_EQ_INT(lnv_gpu_set_timing(f.dev, true), LNV_ERR_UNSUPPORTED);
        if (env_is("LNV_TEST_TIMESTAMPS_OPTIONAL", "1")) {
            printf("  SKIP gpu.vulkan.embed_vulkan timing (RFC-0005, LNV_TEST_TIMESTAMPS_OPTIONAL=1): "
                   "timestamp_queries is false\n");
        } else {
            lnv_test_failf(__FILE__, __LINE__,
                           "timestamp_queries is false; set LNV_TEST_TIMESTAMPS_OPTIONAL=1 on devices without timestamp queries");
        }
    }

    /* the host's image as a render target; a texture of Lunivect's own with initial data */
    memset(&img, 0, sizeof(img));
    img.size = (uint32_t)sizeof(img);
    img.image = h.image;
    img.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    img.width = RT_SIZE;
    img.height = RT_SIZE;
    img.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
    img.initial_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    img.final_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    img.debug_name = "host target";
    /* G-17 (KI-168): mip_levels above max_mips(width, height) must be rejected. */
    {
        LnvGpuTexture bad_mip = {0};
        img.mip_levels = 10u; /* RT_SIZE = 32 -> max mips is 6 */
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_vulkan(f.dev, &img, &bad_mip), LNV_ERR_INVALID_ARGUMENT);
        img.mip_levels = 0u;
    }
    LNV_REQUIRE(lnv_gpu_texture_import_vulkan(f.dev, &img, &target) == LNV_OK);
    LNV_CHECK_OK(lnv_gpu_texture_desc(f.dev, target, &td));
    LNV_CHECK(td.width == RT_SIZE && td.usage == LNV_GPU_TEXTURE_RENDER_TARGET);
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 1;
    td.height = 1;
    td.usage = LNV_GPU_TEXTURE_SAMPLED;
    init.data = white;
    init.row_pitch = 4;
    LNV_REQUIRE(lnv_gpu_texture_create(f.dev, &td, &init, &tex) == LNV_OK);

    for (frame = 1; frame <= 3; ++frame) {
        VkCommandBufferBeginInfo cbi;
        VkBufferImageCopy copy;
        VkSubmitInfo si;
        LnvGpuFrameInfo info;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LnvGpuTransient vt;
        LnvGpuBindGroupEntry e[2];
        LnvGpuBindGroupDesc g;
        Params p;
        memset(&cbi, 0, sizeof(cbi));
        cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        LNV_REQUIRE(h.dt.vkBeginCommandBuffer(h.cb, &cbi) == VK_SUCCESS);
        /* the host keeps the image in COLOR_ATTACHMENT_OPTIMAL between frames, as it declared */
        host_image_barrier(&h, frame == 1 ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);

        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &info) == LNV_OK);
        LNV_CHECK_EQ_U64(info.frame, frame);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = target;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        if (frame == 1) {   /* recording without a host command buffer is refused */
            LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_PRECONDITION);
            LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_gpu_vulkan_set_command_buffer") != NULL);
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
        }
        LNV_CHECK_OK(lnv_gpu_vulkan_set_command_buffer(f.dev, h.cb));
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));   /* the clear, in a submit of its own */
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6 * sizeof(Vtx), 16, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1, -1, 0, 1);   /* left half */
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        att.load = LNV_GPU_LOAD_LOAD;
        lnv_gpu_cmd_begin_timing(cmd, "embed_draw");
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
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
        {
            uint32_t d;
            for (d = 0; d < 64u; ++d) lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        }
        lnv_gpu_cmd_end_render_pass(cmd);
        lnv_gpu_cmd_end_timing(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        /* the host reads its image back, submits, waits and reports completion */
        host_image_barrier(&h, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                           VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
        memset(&copy, 0, sizeof(copy));
        copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        copy.imageSubresource.layerCount = 1;
        copy.imageExtent.width = RT_SIZE;
        copy.imageExtent.height = RT_SIZE;
        copy.imageExtent.depth = 1;
        h.dt.vkCmdCopyImageToBuffer(h.cb, h.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, h.buffer, 1, &copy);
        {
            VkMemoryBarrier mb;
            memset(&mb, 0, sizeof(mb));
            mb.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
            mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            h.dt.vkCmdPipelineBarrier(h.cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        }
        LNV_REQUIRE(h.dt.vkEndCommandBuffer(h.cb) == VK_SUCCESS);
        memset(&si, 0, sizeof(si));
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &h.cb;
        LNV_REQUIRE(h.dt.vkQueueSubmit(h.queue, 1, &si, h.fence) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkWaitForFences(h.device, 1, &h.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkResetFences(h.device, 1, &h.fence) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkResetCommandBuffer(h.cb, 0) == VK_SUCCESS);
        if (caps.timestamp_queries) {
            LnvGpuFrameTiming ft;
            LnvGpuTimingScope scopes[4];
            LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 4), LNV_ERR_BUSY);
            lnv_gpu_frame_completed(f.dev, info.frame);
            LNV_CHECK_OK(lnv_gpu_frame_timing(f.dev, info.frame, &ft, scopes, 4));
            LNV_CHECK_EQ_U64(ft.frame, info.frame);
            LNV_CHECK(ft.gpu_ns > 0);
            LNV_CHECK_EQ_U64(ft.scope_count, 1);
            LNV_CHECK(strcmp(scopes[0].label, "embed_draw") == 0 && scopes[0].depth == 0);
            LNV_CHECK(scopes[0].begin_ns <= scopes[0].end_ns && scopes[0].end_ns <= ft.gpu_ns);
        } else {
            lnv_gpu_frame_completed(f.dev, info.frame);
        }
        memcpy(px, h.mapped, sizeof(px));
        CHECK_PX(px, 16, 32, 255, 255, 255, 255);   /* left half: the white texture */
        CHECK_PX(px, 48, 32, 0, 0, 0, 255);         /* right half: cleared */
    }

    /* Unwritten end timestamp (e.g. external_cb swapped before end_frame to an unsubmitted CB):
     * vkGetQueryPoolResults without WAIT returns VK_NOT_READY -> LNV_ERR_NOT_FOUND without blocking. */
    if (caps.timestamp_queries) {
        VkCommandBufferAllocateInfo cai;
        VkCommandBuffer unsubmitted_cb = VK_NULL_HANDLE;
        VkCommandBufferBeginInfo cbi;
        VkSubmitInfo si;
        LnvGpuFrameInfo info;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LnvGpuFrameTiming ft;
        memset(&cai, 0, sizeof(cai));
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = h.pool;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        LNV_REQUIRE(h.dt.vkAllocateCommandBuffers(h.device, &cai, &unsubmitted_cb) == VK_SUCCESS);
        memset(&cbi, 0, sizeof(cbi));
        cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        LNV_REQUIRE(h.dt.vkBeginCommandBuffer(h.cb, &cbi) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkBeginCommandBuffer(unsubmitted_cb, &cbi) == VK_SUCCESS);
        host_image_barrier(&h, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                           VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &info) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_vulkan_set_command_buffer(f.dev, h.cb));
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = target;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        /* Redirect end_frame's timestamp 1 into a CB that is never submitted. */
        LNV_CHECK_OK(lnv_gpu_vulkan_set_command_buffer(f.dev, unsubmitted_cb));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_REQUIRE(h.dt.vkEndCommandBuffer(unsubmitted_cb) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkEndCommandBuffer(h.cb) == VK_SUCCESS);
        memset(&si, 0, sizeof(si));
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &h.cb;
        LNV_REQUIRE(h.dt.vkQueueSubmit(h.queue, 1, &si, h.fence) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkWaitForFences(h.device, 1, &h.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkResetFences(h.device, 1, &h.fence) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkResetCommandBuffer(h.cb, 0) == VK_SUCCESS);
        h.dt.vkFreeCommandBuffers(h.device, h.pool, 1, &unsubmitted_cb);
        lnv_gpu_frame_completed(f.dev, info.frame);
        LNV_CHECK_EQ_INT(lnv_gpu_frame_timing(f.dev, info.frame, &ft, NULL, 0), LNV_ERR_NOT_FOUND);
    }

    lnv_gpu_texture_destroy(f.dev, tex);
    lnv_gpu_texture_destroy(f.dev, target);   /* releases Lunivect's views, not the host's image */
    /* Imported Vulkan device recovery requires a host-restore public API (out of scope for T2-GPU-01 step 1):
     * lnv_gpu_device_recover must return LNV_ERR_UNSUPPORTED, while lnv_gpu_device_lost releases Lunivect's
     * VMA allocator and pools cleanly without destroying the host's VkDevice. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));
    render_fx_destroy(&f, __LINE__);          /* the host is idle, as the import contract requires */
    if (h.log.messages != 0) {
        lnv_test_failf(__FILE__, __LINE__, "%d validation message(s); the last: %s", h.log.messages, h.log.last);
    }
    host_destroy(&h);
}

/* ---- device loss recovery (T2-GPU-01 step 1, RFC-0001) ------------------------------------------ */

/* One frame: clear f->rt to black and draw a centered quad over pixels 16..47 in (r, g, b).
 * Ends the frame even when a call fails; returns the first error. `host_cb`: of an imported device, otherwise NULL. */
static LnvResult vk_draw_quad_frame(RenderFx *f, VkCommandBuffer host_cb, float r, float g, float b)
{
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    Params p;
    LnvResult res = lnv_gpu_begin_frame(f->dev, NULL), e;
    if (res != LNV_OK) return res;
    memset(&vt, 0, sizeof(vt));
    if (host_cb != VK_NULL_HANDLE) res = lnv_gpu_vulkan_set_command_buffer(f->dev, host_cb);
    if (res == LNV_OK) res = lnv_gpu_frame_alloc(f->dev, 6 * sizeof(Vtx), 16, &vt);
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

/* ---- an index that is not in the vertex buffer (KI-015) --------------------------------------------- */

void lnv_vk_choose_features_for_test_(const VkPhysicalDeviceFeatures *have, VkPhysicalDeviceFeatures *want);

/* What the driver has and we use is asked for, and nothing that it does not have. */
static void test_vulkan_device_features(void)
{
    VkPhysicalDeviceFeatures have, want;
    memset(&have, 0, sizeof(have));
    memset(&want, 0, sizeof(want));
    lnv_vk_choose_features_for_test_(&have, &want);
    LNV_CHECK(memcmp(&have, &want, sizeof(want)) == 0);
    have.robustBufferAccess = have.independentBlend = have.geometryShader = VK_TRUE;
    lnv_vk_choose_features_for_test_(&have, &want);
    LNV_CHECK(want.robustBufferAccess == VK_TRUE && want.independentBlend == VK_TRUE);
    LNV_CHECK(want.geometryShader == VK_FALSE && want.samplerAnisotropy == VK_FALSE);
}

/* The mesh of somebody else: the picture is nobody's business, but the device is there afterwards and draws as before. */
static void test_vulkan_index_out_of_range(void)
{
    static const uint32_t indices[12] = {0u, 1u, 6u, 2u, 65535u, 1000000u, 0x7FFFFFFFu, 5u, 4u, 0u, 1u, 2u};
    RenderFx f;
    Vtx v[6];
    LnvGpuBufferDesc bd;
    LnvGpuBuffer vb = {0}, ib = {0};
    LnvGpuCommandBuffer *cmd;
    Params p;
    unsigned char px[RT_SIZE * RT_SIZE * 4];
    int i;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    render_quad(v, -0.5f, -0.5f, 0.5f, 0.5f);
    bd = lnv_gpu_buffer_desc_default();
    bd.byte_size = sizeof(v);
    bd.usage = LNV_GPU_BUFFER_VERTEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, v, &vb) == LNV_OK);
    bd.byte_size = sizeof(indices);
    bd.usage = LNV_GPU_BUFFER_INDEX;
    LNV_REQUIRE(lnv_gpu_buffer_create(f.dev, &bd, indices, &ib) == LNV_OK);
    memset(&p, 0, sizeof(p));
    p.color[1] = p.color[3] = 1.0f;
    for (i = 0; i < 3; ++i) {
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        cmd = render_begin_rt_pass(&f, 0.0f, 0.0f, 0.0f, 1.0f);
        LNV_REQUIRE(cmd != NULL);
        lnv_gpu_cmd_set_pipeline(cmd, f.color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &p, sizeof(p));
        if (i < 2) {
            lnv_gpu_cmd_set_index_buffer(cmd, ib, 0u, LNV_GPU_INDEX_U32);
            lnv_gpu_cmd_draw_indexed(cmd, 12u, 1u, 0u, i == 0 ? 0 : 0x10000000, 0u);
        } else {
            lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        }
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK(render_read_rt(&f, px));
    }
    CHECK_PX(px, 32, 32, 0, 255, 0, 255);
    CHECK_PX(px, 4, 4, 0, 0, 0, 255);
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev));
    lnv_gpu_buffer_destroy(f.dev, ib);
    lnv_gpu_buffer_destroy(f.dev, vb);
    render_fx_destroy(&f, __LINE__);
}

/* ---- the descriptor pools of a frame (KI-2407) ------------------------------------------------------ */

enum { POOLS_MOST = 32 };

typedef struct PoolWatch {
    PFN_vkGetInstanceProcAddr gipa;
    PFN_vkGetDeviceProcAddr gdpa;
    PFN_vkAllocateDescriptorSets allocate;
    PFN_vkResetDescriptorPool reset;
    VkDescriptorPool pools[POOLS_MOST];
    uint32_t sets[POOLS_MOST];   /* given out since the last reset */
    uint32_t count, total, most;
} PoolWatch;

static PoolWatch g_pools;

static uint32_t pools_find(VkDescriptorPool pool)
{
    uint32_t i;
    for (i = 0; i < g_pools.count; ++i) {
        if (g_pools.pools[i] == pool) return i;
    }
    if (g_pools.count == POOLS_MOST) return 0;
    g_pools.pools[g_pools.count] = pool;
    return g_pools.count++;
}

static VKAPI_ATTR VkResult VKAPI_CALL pools_allocate(VkDevice device, const VkDescriptorSetAllocateInfo *info, VkDescriptorSet *sets)
{
    const VkResult vr = g_pools.allocate(device, info, sets);
    if (vr == VK_SUCCESS) {
        uint32_t *alive = &g_pools.sets[pools_find(info->descriptorPool)];
        *alive += info->descriptorSetCount;
        g_pools.total += info->descriptorSetCount;
        if (*alive > g_pools.most) g_pools.most = *alive;
    }
    return vr;
}

static VKAPI_ATTR VkResult VKAPI_CALL pools_reset(VkDevice device, VkDescriptorPool pool, VkDescriptorPoolResetFlags flags)
{
    g_pools.sets[pools_find(pool)] = 0;
    return g_pools.reset(device, pool, flags);
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pools_gdpa(VkDevice device, const char *name)
{
    PFN_vkVoidFunction fn = g_pools.gdpa(device, name);
    if (strcmp(name, "vkAllocateDescriptorSets") == 0) {
        g_pools.allocate = (PFN_vkAllocateDescriptorSets)fn;
        return (PFN_vkVoidFunction)pools_allocate;
    }
    if (strcmp(name, "vkResetDescriptorPool") == 0) {
        g_pools.reset = (PFN_vkResetDescriptorPool)fn;
        return (PFN_vkVoidFunction)pools_reset;
    }
    return fn;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL pools_gipa(VkInstance instance, const char *name)
{
    PFN_vkVoidFunction fn = g_pools.gipa(instance, name);
    if (strcmp(name, "vkGetDeviceProcAddr") == 0) {
        g_pools.gdpa = (PFN_vkGetDeviceProcAddr)fn;
        return (PFN_vkVoidFunction)pools_gdpa;
    }
    return fn;
}

/* A frame starts with empty pools. The last one in use was left as it was, and a driver that does not stop at the size a pool was made for
 * (lavapipe) gave out more and more sets, for as long as the program ran. */
static void test_vulkan_descriptor_pools_reset(void)
{
    RenderFx f;
    Host h;
    LnvGpuVulkanImport imp;
    uint32_t frame, first = 0;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_context(&f));
    if (!host_create(&h)) {
        host_destroy(&h);
        lnv_test_failf(__FILE__, __LINE__, "the test host could not create its Vulkan instance and device");
        render_fx_destroy(&f, __LINE__);
        return;
    }
    memset(&g_pools, 0, sizeof(g_pools));
    g_pools.gipa = h.gipa;
    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.get_instance_proc_addr = pools_gipa;
    imp.instance = h.instance;
    imp.physical_device = h.phys;
    imp.device = h.device;
    imp.queue_family = h.qf;
    imp.api_version = VK_API_VERSION_1_3;
    imp.flags = LNV_GPU_VULKAN_IMPORT_DYNAMIC_RENDERING;
    LNV_REQUIRE(lnv_gpu_device_import_vulkan(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
    LNV_REQUIRE(render_fx_setup(&f));
    for (frame = 1; frame <= 40u; ++frame) {
        VkCommandBufferBeginInfo cbi;
        VkSubmitInfo si;
        memset(&cbi, 0, sizeof(cbi));
        cbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        cbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        LNV_REQUIRE(h.dt.vkBeginCommandBuffer(h.cb, &cbi) == VK_SUCCESS);
        LNV_CHECK_OK(vk_draw_quad_frame(&f, h.cb, 1.0f, 0.5f, 0.0f));
        LNV_REQUIRE(h.dt.vkEndCommandBuffer(h.cb) == VK_SUCCESS);
        memset(&si, 0, sizeof(si));
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &h.cb;
        LNV_REQUIRE(h.dt.vkQueueSubmit(h.queue, 1, &si, h.fence) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkWaitForFences(h.device, 1, &h.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkResetFences(h.device, 1, &h.fence) == VK_SUCCESS);
        LNV_REQUIRE(h.dt.vkResetCommandBuffer(h.cb, 0) == VK_SUCCESS);
        lnv_gpu_frame_completed(f.dev, frame);
        if (frame == 1u) first = g_pools.total;
    }
    LNV_CHECK(first > 0);
    LNV_CHECK_EQ_U64(g_pools.total, 40u * first);
    LNV_CHECK_EQ_U64(g_pools.most, first);
    render_fx_destroy(&f, __LINE__);          /* the host is idle, as the import contract requires */
    if (h.log.messages != 0) lnv_test_failf(__FILE__, __LINE__, "%d validation message(s); the last: %s", h.log.messages, h.log.last);
    host_destroy(&h);
}

/* Simulation method: call lnv_gpu_device_simulate_loss() on a standalone Vulkan device created by
 * Lunivect (no OS driver reset required), then call lnv_gpu_device_recover(). The backend keeps
 * VkInstance and recreates VkDevice, queue, VMA allocator, command/descriptor pools and fences,
 * while the common layer recreates all live buffers, textures, samplers, shaders and pipelines
 * under their original handles. Verified twice in a row with validation layers enabled. */
static void test_vulkan_recover(void)
{
    RenderFx f;
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    static const unsigned char white[16] = {255, 255, 255, 255, 255, 255, 255, 255,
                                            255, 255, 255, 255, 255, 255, 255, 255};
    LnvGpuTextureDesc td;
    LnvGpuTextureData init;
    LnvGpuTexture extra = {0};
    VkInstance inst_before;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    inst_before = lnv_gpu_vulkan_instance(f.dev);
    LNV_REQUIRE(inst_before != VK_NULL_HANDLE);

    /* Create a texture with pending initial data to verify staging cleanup on device loss. */
    memset(&td, 0, sizeof(td));
    td.size = (uint32_t)sizeof(td);
    td.format = LNV_GPU_FORMAT_RGBA8_UNORM;
    td.width = 2;
    td.height = 2;
    td.mip_levels = 1;
    td.sample_count = 1;
    td.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
    td.debug_name = "recover extra";
    init.data = white;
    init.row_pitch = 8;
    LNV_CHECK_OK(lnv_gpu_texture_create(f.dev, &td, &init, &extra));

    LNV_CHECK_OK(vk_draw_quad_frame(&f, VK_NULL_HANDLE, 1, 0, 0));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 255, 0, 0, 255);

    /* First simulated loss + recovery: original handles draw green on the recreated VkDevice. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_DEVICE_LOST);
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev) && lnv_gpu_device_generation(f.dev) == 1);
    LNV_CHECK(lnv_gpu_vulkan_instance(f.dev) == inst_before);
    LNV_CHECK(lnv_gpu_vulkan_device(f.dev) != VK_NULL_HANDLE && lnv_gpu_vulkan_physical_device(f.dev) != VK_NULL_HANDLE);
    LNV_CHECK(lnv_gpu_vulkan_queue_family(f.dev) != UINT32_MAX);
    LNV_CHECK_OK(vk_draw_quad_frame(&f, VK_NULL_HANDLE, 0, 1, 0));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 0, 255, 0, 255);
    CHECK_PX(px, 4, 4, 0, 0, 0, 255);

    /* Second consecutive simulated loss + recovery: generation advances and blue draws cleanly. */
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
    LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
    LNV_CHECK(!lnv_gpu_device_is_lost(f.dev) && lnv_gpu_device_generation(f.dev) == 2);
    LNV_CHECK(lnv_gpu_vulkan_instance(f.dev) == inst_before);
    LNV_CHECK_OK(vk_draw_quad_frame(&f, VK_NULL_HANDLE, 0, 0, 1));
    LNV_REQUIRE(render_read_rt(&f, px));
    CHECK_PX(px, 32, 32, 0, 0, 255, 255);
    CHECK_PX(px, 4, 4, 0, 0, 0, 255);

    lnv_gpu_texture_destroy(f.dev, extra);
    render_fx_destroy(&f, __LINE__);   /* validation layer must stay silent across both recoveries */
}

static void test_vulkan_ahb_plane(void)
{
    RenderFx f;
    LnvGpuVulkanAhbPlaneImport imp;
    LnvGpuTexture out = {0};
    int dummy_ahb = 0;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));

    memset(&imp, 0, sizeof(imp));
    imp.size = (uint32_t)sizeof(imp);
    imp.ahardware_buffer = NULL;
    imp.view_format = LNV_GPU_FORMAT_R8_UNORM;
    imp.plane_index = 0u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &out), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(out.id == 0u);

    imp.ahardware_buffer = &dummy_ahb;
    imp.plane_index = 2u;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &out), LNV_ERR_INVALID_ARGUMENT);

    imp.plane_index = 0u;
    imp.view_format = LNV_GPU_FORMAT_RG8_UNORM;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &out), LNV_ERR_INVALID_ARGUMENT);

    imp.plane_index = 0u;
    imp.view_format = LNV_GPU_FORMAT_R8_UNORM;
    LNV_CHECK_EQ_INT(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &out), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(out.id == 0u);

    render_fx_destroy(&f, __LINE__);
}

#if defined(__ANDROID__)
#define PIC_W 160u
#define PIC_H 112u

static uint8_t pic_y(uint32_t x, uint32_t y) { return (uint8_t)(16u + (x * 3u + y * 7u) % 200u); }
static uint8_t pic_u(uint32_t x, uint32_t y) { return (uint8_t)(20u + (x * 5u + y * 3u) % 200u); }
static uint8_t pic_v(uint32_t x, uint32_t y) { return (uint8_t)(30u + (x * 2u + y * 9u) % 200u); }

/* Writes the picture above into the buffer, however its planes lie. AHardwareBuffer_lockPlanes is of API 29. */
static bool pic_fill(AHardwareBuffer *b)
{
    typedef struct Plane { void *data; uint32_t pixel, row; } Plane;
    typedef struct Planes { uint32_t count; Plane planes[4]; } Planes;
    typedef int (*LockPlanes)(AHardwareBuffer *, uint64_t, int32_t, const ARect *, Planes *);
    LockPlanes lock = NULL;
    void *sym = dlsym(RTLD_DEFAULT, "AHardwareBuffer_lockPlanes");
    Planes p;
    uint32_t x, y;
    memcpy(&lock, &sym, sizeof(lock));
    memset(&p, 0, sizeof(p));
    if (lock == NULL || lock(b, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, NULL, &p) != 0) return false;
    if (p.count == 3u) {
        for (y = 0u; y < PIC_H; ++y) {
            for (x = 0u; x < PIC_W; ++x) ((uint8_t *)p.planes[0].data)[y * p.planes[0].row + x * p.planes[0].pixel] = pic_y(x, y);
        }
        for (y = 0u; y < PIC_H / 2u; ++y) {
            for (x = 0u; x < PIC_W / 2u; ++x) {
                ((uint8_t *)p.planes[1].data)[y * p.planes[1].row + x * p.planes[1].pixel] = pic_u(x, y);
                ((uint8_t *)p.planes[2].data)[y * p.planes[2].row + x * p.planes[2].pixel] = pic_v(x, y);
            }
        }
    }
    return AHardwareBuffer_unlock(b, NULL) == 0 && p.count == 3u;
}

/* The upper left 64 x 64 of `t` into `px`, pixel for pixel. */
static bool pic_read(RenderFx *f, LnvGpuTexture t, uint32_t w, uint32_t h, unsigned char *px)
{
    LnvGpuCommandBuffer *cmd;
    LnvGpuTransient vt;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc g;
    Params p;
    const float x1 = -1.0f + 2.0f * (float)w / (float)RT_SIZE, y0 = 1.0f - 2.0f * (float)h / (float)RT_SIZE;
    if (lnv_gpu_begin_frame(f->dev, NULL) != LNV_OK || lnv_gpu_frame_alloc(f->dev, 6 * sizeof(Vtx), 16, &vt) != LNV_OK) return false;
    render_quad((Vtx *)vt.data, -1.0f, y0, x1, 1.0f);
    cmd = render_begin_rt_pass(f, 0, 0, 0, 0);
    if (cmd == NULL) return false;
    lnv_gpu_cmd_set_pipeline(cmd, f->tex);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
    memset(&p, 0, sizeof(p));
    lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &p, sizeof(p));
    memset(e, 0, sizeof(e));
    e[0].texture = t;
    e[1].binding = 1;
    e[1].sampler = f->nearest;
    g.entries = e;
    g.entry_count = 2;
    lnv_gpu_cmd_set_bind_group(cmd, 1, &g);
    lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
    lnv_gpu_cmd_end_render_pass(cmd);
    return lnv_gpu_submit(f->dev, cmd) == LNV_OK && lnv_gpu_end_frame(f->dev) == LNV_OK && render_read_rt(f, px);
}

/* A picture as decoders give it: with the driver's own layout or not, whole and a part of it, with 8 and with 16 bits (KI-2172). */
static void test_vulkan_ahb_pictures(void)
{
    static const uint32_t crops[3][4] = {{0u, 0u, 0u, 0u}, {0u, 0u, 160u, 90u}, {6u, 4u, 50u, 40u}};
    static const LnvGpuFormat formats[2][2] = {{LNV_GPU_FORMAT_R8_UNORM, LNV_GPU_FORMAT_RG8_UNORM},
                                               {LNV_GPU_FORMAT_R16_UNORM, LNV_GPU_FORMAT_RG16_UNORM}};
    static unsigned char px[RT_SIZE * RT_SIZE * 4];
    LnvGpuCaps caps = lnv_gpu_caps_init();
    AHardwareBuffer_Desc bd;
    AHardwareBuffer *ahb = NULL;
    RenderFx f;
    uint32_t c, deep, plane, x, y, copied = 0u;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    memset(&bd, 0, sizeof(bd));
    bd.width = PIC_W;
    bd.height = PIC_H;
    bd.layers = 1u;
    bd.format = AHARDWAREBUFFER_FORMAT_Y8Cb8Cr8_420;
    bd.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    if (lnv_gpu_device_caps(f.dev, &caps) != LNV_OK || !caps.external_texture_nv12 || AHardwareBuffer_allocate(&bd, &ahb) != 0 || !pic_fill(ahb)) {
        printf("  SKIP gpu.vulkan.ahb_pictures: this device has no such buffers, or they cannot be written\n");
        if (ahb != NULL) AHardwareBuffer_release(ahb);
        render_fx_destroy(&f, __LINE__);
        return;
    }
    for (c = 0u; c < 3u; ++c) {
        for (deep = 0u; deep < 2u; ++deep) {
            const uint32_t w = crops[c][2] != 0u ? crops[c][2] : PIC_W, h = crops[c][3] != 0u ? crops[c][3] : PIC_H;
            LnvGpuTexture t[2] = {{0}, {0}};
            uint32_t bad = 0u;
            LnvResult r = LNV_OK;
            for (plane = 0u; plane < 2u && r == LNV_OK; ++plane) {
                LnvGpuVulkanAhbPlaneImport imp;
                memset(&imp, 0, sizeof(imp));
                imp.size = (uint32_t)sizeof(imp);
                imp.ahardware_buffer = ahb;
                imp.view_format = formats[deep][plane];
                imp.plane_index = plane;
                imp.crop_x = crops[c][0];
                imp.crop_y = crops[c][1];
                imp.width = crops[c][2];
                imp.height = crops[c][3];
                r = lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &t[plane]);
            }
            if (deep == 1u && r == LNV_ERR_INVALID_ARGUMENT) {   /* it is an NV12 that is read where it is */
                f.log.warnings = 0;
                continue;
            }
            LNV_CHECK_OK(r);
            copied++;
            for (plane = 0u; plane < 2u && r == LNV_OK; ++plane) {
                const uint32_t pw = plane == 0u ? w : (w + 1u) / 2u, ph = plane == 0u ? h : (h + 1u) / 2u;
                LNV_REQUIRE(pic_read(&f, t[plane], pw, ph, px));
                for (y = 0u; y < ph && y < RT_SIZE; ++y) {
                    for (x = 0u; x < pw && x < RT_SIZE; ++x) {
                        const unsigned char *at = px + (y * RT_SIZE + x) * 4u;
                        const uint32_t sx = x + crops[c][0] / (plane + 1u), sy = y + crops[c][1] / (plane + 1u);
                        const int first = plane == 0u ? pic_y(sx, sy) : pic_u(sx, sy), second = plane == 0u ? 0 : pic_v(sx, sy);
                        if (abs((int)at[0] - first) > 1 || abs((int)at[1] - second) > 1) {
                            if (bad++ == 0u) {
                                lnv_test_failf(__FILE__, __LINE__, "crop %u, %u bits, plane %u, (%u, %u): %d %d, not %d %d", (unsigned)c,
                                               deep != 0u ? 16u : 8u, (unsigned)plane, (unsigned)x, (unsigned)y, at[0], at[1], first, second);
                            }
                        }
                    }
                }
            }
            lnv_gpu_texture_destroy(f.dev, t[0]);
            lnv_gpu_texture_destroy(f.dev, t[1]);
        }
    }
    LNV_CHECK(copied >= 3u);
    {   /* outside of it; and one that is destroyed before any command has been submitted */
        LnvGpuVulkanAhbPlaneImport imp;
        LnvGpuTexture t = {0};
        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.ahardware_buffer = ahb;
        imp.view_format = LNV_GPU_FORMAT_R8_UNORM;
        imp.crop_x = 10u;
        imp.width = PIC_W;
        imp.height = PIC_H;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &t), LNV_ERR_INVALID_ARGUMENT);
        imp.crop_x = 0u;
        imp.height = 40u;
        LNV_CHECK_OK(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &t));
        lnv_gpu_texture_destroy(f.dev, t);
        LNV_CHECK_OK(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &t));
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));     /* the same, with a device that goes */
        lnv_gpu_texture_destroy(f.dev, t);
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        LNV_CHECK_OK(lnv_gpu_texture_import_vulkan_ahb_plane(f.dev, &imp, &t));
        LNV_CHECK(pic_read(&f, t, PIC_W, 40u, px) && px[0] == pic_y(0u, 0u));
        lnv_gpu_texture_destroy(f.dev, t);
    }
    AHardwareBuffer_release(ahb);
    render_fx_destroy(&f, __LINE__);
}
#endif

/* T5-QA-01: Vulkan audit regressions (KI-155 mid-pass OOM clean end_rendering + init preservation,
 * KI-156 Path B unpresented swapchain acquire semaphore recycling). */
typedef struct VkFailAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    bool fail_alloc;
} VkFailAlloc_;

static void *vk_fail_alloc_(void *u, size_t size, size_t align)
{
    VkFailAlloc_ *fa = (VkFailAlloc_ *)u;
    if (fa->fail_alloc) return NULL;
    return lnv_alloc(fa->inner, size, align);
}

static void *vk_fail_realloc_(void *u, void *ptr, size_t old_size, size_t new_size, size_t align)
{
    VkFailAlloc_ *fa = (VkFailAlloc_ *)u;
    if (fa->fail_alloc) return NULL;
    return lnv_realloc(fa->inner, ptr, old_size, new_size, align);
}

static void vk_fail_free_(void *u, void *ptr, size_t size, size_t align)
{
    VkFailAlloc_ *fa = (VkFailAlloc_ *)u;
    lnv_free(fa->inner, ptr, size, align);
}

static void test_vulkan_qa_audit_regressions(void)
{
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;

    /* 1. KI-155: OOM inside lnv_vk_bind_sets_ (during a render pass) must close dynamic rendering
     * cleanly, not submit a half-recorded command buffer, and preserve pending initial_data. */
    {
        VkFailAlloc_ fa;
        RenderFx f;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LnvGpuBuffer vb = {0}, ub = {0}, init_buf = {0}, rb = {0};
        LnvGpuBufferDesc bd;
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        LnvGpuBindGroupEntry bge;
        LnvGpuBindGroupDesc bgd;
        const unsigned char init_bytes[16] = {
            0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
            0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x01
        };
        unsigned char got[16];
        LnvResult sr;
        uint32_t warm;

        memset(&fa, 0, sizeof(fa));
        fa.inner = lnv_default_allocator();
        fa.iface.size = (uint32_t)sizeof(LnvAllocator);
        fa.iface.alloc = vk_fail_alloc_;
        fa.iface.realloc = vk_fail_realloc_;
        fa.iface.free = vk_fail_free_;
        fa.iface.user = &fa;

        memset(&f, 0, sizeof(f));
        cd.allocator = &fa.iface;
        cd.flags = LNV_CONTEXT_CHECK_THREAD;
        LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
        dd.backend = LNV_GPU_BACKEND_VULKAN;
        dd.flags = render_device_flags(LNV_GPU_BACKEND_VULKAN);
        LNV_REQUIRE(lnv_gpu_device_create(f.ctx, &dd, &f.dev) == LNV_OK);
        LNV_REQUIRE(render_fx_setup(&f));

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(Vtx) * 3u;
        bd.usage = LNV_GPU_BUFFER_VERTEX;
        bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_CHECK_OK(lnv_gpu_buffer_create(f.dev, &bd, NULL, &vb));

        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(Params);
        bd.usage = LNV_GPU_BUFFER_UNIFORM;
        bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_CHECK_OK(lnv_gpu_buffer_create(f.dev, &bd, NULL, &ub));

        /* Warm up device->scratch and f->cbs on both frame slots with clear-only submits
         * (no bind groups), so f->pools stays NULL and fail_realloc hits lnv_vk_bind_sets_
         * mid-pass! */
        for (warm = 0; warm < 2u; ++warm) {
            LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
            LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f.dev, &cmd));
            memset(&att, 0, sizeof(att));
            att.texture = f.rt;
            att.load = LNV_GPU_LOAD_CLEAR;
            att.store = LNV_GPU_STORE_STORE;
            rp = lnv_gpu_render_pass_desc_default();
            rp.color = &att;
            rp.color_count = 1u;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_set_pipeline(cmd, f.color);
            lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
            lnv_gpu_cmd_set_viewport(cmd, 0.0f, 0.0f, (float)RT_SIZE, (float)RT_SIZE, 0.0f, 1.0f);
            lnv_gpu_cmd_set_scissor(cmd, 0u, 0u, RT_SIZE, RT_SIZE);
            lnv_gpu_cmd_end_render_pass(cmd);
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        /* Create a buffer with initial data right before the failing submit to verify its init
         * copy is NOT lost when the submit fails mid-pass on OOM. */
        memset(&bd, 0, sizeof(bd));
        bd.size = (uint32_t)sizeof(bd);
        bd.byte_size = sizeof(init_bytes);
        bd.usage = LNV_GPU_BUFFER_COPY_SRC;
        bd.memory = LNV_GPU_MEMORY_GPU;
        LNV_CHECK_OK(lnv_gpu_buffer_create(f.dev, &bd, init_bytes, &init_buf));

        bd.usage = LNV_GPU_BUFFER_COPY_DST;
        bd.memory = LNV_GPU_MEMORY_READBACK;
        LNV_CHECK_OK(lnv_gpu_buffer_create(f.dev, &bd, NULL, &rb));

        LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f.dev, &cmd));
        memset(&att, 0, sizeof(att));
        att.texture = f.rt;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, f.color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vb, 0u);
        memset(&bge, 0, sizeof(bge));
        bge.binding = 0u;
        bge.buffer = ub;
        bge.range = sizeof(Params);
        bgd.entries = &bge;
        bgd.entry_count = 1u;
        lnv_gpu_cmd_set_bind_group(cmd, 0u, &bgd);
        lnv_gpu_cmd_draw(cmd, 3u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);

        fa.fail_alloc = true;
        sr = lnv_gpu_submit(f.dev, cmd);
        fa.fail_alloc = false;
        LNV_CHECK_EQ_INT(sr, LNV_ERR_OUT_OF_MEMORY);

        /* Copy init_buf -> rb in a succeeding submit: init_bytes must still be uploaded! */
        LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(f.dev, &cmd));
        lnv_gpu_cmd_copy_buffer(cmd, init_buf, 0u, rb, 0u, sizeof(init_bytes));
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        memset(got, 0, sizeof(got));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, rb, 0u, got, sizeof(got)));
        LNV_CHECK(memcmp(got, init_bytes, sizeof(init_bytes)) == 0);

        lnv_gpu_buffer_destroy(f.dev, rb);
        lnv_gpu_buffer_destroy(f.dev, init_buf);
        lnv_gpu_buffer_destroy(f.dev, ub);
        lnv_gpu_buffer_destroy(f.dev, vb);
        render_fx_destroy(&f, __LINE__);
    }

#if defined(_WIN32)
    /* 2. KI-156 Path B: acquiring a swapchain image without presenting across > LNV_VK_ACQUIRE_RING
     * consecutive frames must recycle semaphores cleanly without validation errors or exhausting images. */
    if (!test_vulkan_skip_presentation()) {
        RenderFx f;
        HWND hwnd;
        LnvGpuSwapchainDesc sd;
        LnvGpuSwapchain *sc = NULL;
        int i;

        LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
        hwnd = test_window(128, 128);
        LNV_REQUIRE(hwnd != NULL);
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
        sd.surface.window = hwnd;
        sd.width = 128u;
        sd.height = 128u;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        LNV_CHECK_OK(lnv_gpu_swapchain_create(f.dev, &sd, &sc));

        for (i = 0; i < 6; ++i) {
            LnvGpuTexture back = {0};
            LNV_CHECK_OK(lnv_gpu_begin_frame(f.dev, NULL));
            LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
            /* Intentionally do not submit or present this frame. */
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        }
        /* The common layer logs one warning per unpresented frame on the following acquire (5 total);
         * verify there were no extra warnings/errors (e.g. Vulkan validation semaphore errors). */
        LNV_CHECK_EQ_INT(f.log.warnings, 5);
        f.log.warnings = 0;
        lnv_gpu_swapchain_destroy(sc);
        DestroyWindow(hwnd);
        render_fx_destroy(&f, __LINE__);
    }
#endif
}

void lnv_vk_choose_transform_and_extent_for_test_(const VkSurfaceCapabilitiesKHR *sc,
                                                 uint32_t req_w, uint32_t req_h,
                                                 VkSurfaceTransformFlagBitsKHR *out_transform,
                                                 VkExtent2D *out_extent);

static void test_vulkan_pretransform_and_extent(void)
{
    VkSurfaceCapabilitiesKHR sc;
    VkSurfaceTransformFlagBitsKHR pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    VkExtent2D ext = {0u, 0u};

    /* 1. Desktop identity surface stays unchanged. */
    memset(&sc, 0, sizeof(sc));
    sc.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sc.supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sc.currentExtent.width = 1280u;
    sc.currentExtent.height = 720u;
    sc.minImageExtent = sc.currentExtent;
    sc.maxImageExtent = sc.currentExtent;
    lnv_vk_choose_transform_and_extent_for_test_(&sc, 1280u, 720u, &pre, &ext);
    LNV_CHECK_EQ_INT((int)pre, (int)VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    LNV_CHECK_EQ_U64(ext.width, 1280u);
    LNV_CHECK_EQ_U64(ext.height, 720u);

    /* 2. Rotated Android landscape surface with IDENTITY supported swaps physical extent to logical. */
    memset(&sc, 0, sizeof(sc));
    sc.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    sc.supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR;
    sc.currentExtent.width = 1080u;
    sc.currentExtent.height = 2274u;
    sc.minImageExtent.width = 1u;
    sc.minImageExtent.height = 1u;
    sc.maxImageExtent.width = 4096u;
    sc.maxImageExtent.height = 4096u;
    lnv_vk_choose_transform_and_extent_for_test_(&sc, 2274u, 1080u, &pre, &ext);
    LNV_CHECK_EQ_INT((int)pre, (int)VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    LNV_CHECK_EQ_U64(ext.width, 2274u);
    LNV_CHECK_EQ_U64(ext.height, 1080u);

    /* 3. Strict min/max bounds prevent swapping out of range. */
    sc.maxImageExtent.width = 1080u;
    sc.maxImageExtent.height = 2274u;
    lnv_vk_choose_transform_and_extent_for_test_(&sc, 2274u, 1080u, &pre, &ext);
    LNV_CHECK_EQ_INT((int)pre, (int)VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    LNV_CHECK_EQ_U64(ext.width, 1080u);
    LNV_CHECK_EQ_U64(ext.height, 2274u);

    /* 4. When IDENTITY is unsupported, preserve currentTransform and currentExtent. */
    sc.supportedTransforms = VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    sc.currentTransform = VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR;
    sc.maxImageExtent.width = 4096u;
    sc.maxImageExtent.height = 4096u;
    lnv_vk_choose_transform_and_extent_for_test_(&sc, 2274u, 1080u, &pre, &ext);
    LNV_CHECK_EQ_INT((int)pre, (int)VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR);
    LNV_CHECK_EQ_U64(ext.width, 1080u);
    LNV_CHECK_EQ_U64(ext.height, 2274u);

    /* 5. Special UINT32_MAX extent (Wayland) clamps requested size. */
    sc.supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sc.currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    sc.currentExtent.width = UINT32_MAX;
    sc.currentExtent.height = UINT32_MAX;
    sc.minImageExtent.width = 64u;
    sc.minImageExtent.height = 64u;
    sc.maxImageExtent.width = 1920u;
    sc.maxImageExtent.height = 1080u;
    lnv_vk_choose_transform_and_extent_for_test_(&sc, 32u, 2000u, &pre, &ext);
    LNV_CHECK_EQ_INT((int)pre, (int)VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
    LNV_CHECK_EQ_U64(ext.width, 64u);
    LNV_CHECK_EQ_U64(ext.height, 1080u);
}

/* One device gives it, the next takes it (RFC-0060), and draws the same. */
static void test_vulkan_pipeline_cache(void)
{
    static unsigned char first[RT_SIZE * RT_SIZE * 4], second[RT_SIZE * RT_SIZE * 4];
    static const Params green = {{0.25f, 1.0f, 0.5f, 1.0f}, {0.0f, 0.0f, 0.0f, 0.0f}};
    void *kept = NULL;
    size_t len = 0u, cap = 0u;
    uint32_t run;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    for (run = 0u; run < 2u; ++run) {
        RenderFx f;
        LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
        LnvGpuCaps caps = lnv_gpu_caps_init();
        LnvGpuCommandBuffer *cmd;
        LnvGpuTransient vt;
        LNV_REQUIRE(render_fx_context(&f));
        dd.backend = LNV_GPU_BACKEND_VULKAN;
        dd.flags = render_device_flags(LNV_GPU_BACKEND_VULKAN);
        LNV_REQUIRE(lnv_gpu_device_create(f.ctx, &dd, &f.dev) == LNV_OK);
        LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
        LNV_CHECK((caps.features & LNV_GPU_FEAT_PIPELINE_CACHE) != 0u);
        if (run == 1u) LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_load(f.dev, kept, len));
        LNV_REQUIRE(render_fx_setup(&f));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16u, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -0.5f, -0.5f, 0.5f, 0.5f);
        cmd = render_begin_rt_pass(&f, 0.1f, 0.2f, 0.3f, 1.0f);
        LNV_REQUIRE(cmd != NULL);
        lnv_gpu_cmd_set_pipeline(cmd, f.color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
        lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &green, sizeof(green));
        lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK(render_read_rt(&f, run == 0u ? first : second));
        if (run == 0u) {
            LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_save(f.dev, NULL, 0u, &cap));
            LNV_REQUIRE(caps.software ? cap >= 96u : cap > 96u);      /* lavapipe keeps its head and nothing else */
            kept = malloc(cap);
            LNV_REQUIRE(kept != NULL);
            LNV_CHECK_OK(lnv_gpu_device_pipeline_cache_save(f.dev, kept, cap, &len));
            printf("  %u bytes\n", (unsigned)len);
        }
        render_fx_destroy(&f, __LINE__);
    }
    LNV_CHECK(memcmp(first, second, sizeof(first)) == 0);
    CHECK_PX(first, 32, 32, 64, 255, 128, 255);
    free(kept);
}

/* A number of samples below caps.max_msaa_samples may still be missing (lavapipe has 1 and 4): that is an error that says which. */
static void test_vulkan_samples(void)
{
    static const LnvGpuFormat formats[2] = {LNV_GPU_FORMAT_RGBA16_FLOAT, LNV_GPU_FORMAT_D32_FLOAT};
    RenderFx f;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    uint32_t i, n;
    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    for (i = 0u; i < 2u; ++i) {
        for (n = 2u; n <= caps.max_msaa_samples && n <= 8u; n *= 2u) {
            LnvGpuTextureDesc d = lnv_gpu_texture_desc_default();
            LnvGpuTexture t = {0u};
            LnvResult r;
            char want[32];
            d.format = formats[i];
            d.width = d.height = 16u;
            d.sample_count = n;
            d.usage = i == 0u ? LNV_GPU_TEXTURE_RENDER_TARGET : LNV_GPU_TEXTURE_DEPTH_STENCIL;
            r = lnv_gpu_texture_create(f.dev, &d, NULL, &t);
            LNV_CHECK(r == LNV_OK || r == LNV_ERR_UNSUPPORTED);
            snprintf(want, sizeof(want), "%u MSAA samples", (unsigned)n);
            if (r == LNV_ERR_UNSUPPORTED) LNV_CHECK(strstr(lnv_context_last_error(f.ctx), want) != NULL);
            printf("  %s, %u samples: %s\n", lnv_gpu_format_info(d.format)->name, (unsigned)n, lnv_result_name(r));
            if (t.id != 0u) lnv_gpu_texture_destroy(f.dev, t);
        }
    }
    render_fx_destroy(&f, __LINE__);
}

#if defined(LNV_PLATFORM_LINUX)
typedef struct VkX11VisInfo_ {
    void *visual;
    unsigned long visualid;
    int screen;
    int depth;
    int cls;
    unsigned long red_mask, green_mask, blue_mask;
    int colormap_size, bits_per_rgb;
} VkX11VisInfo_;

typedef struct VkX11SetAttr_ {
    unsigned long background_pixmap, background_pixel;
    unsigned long border_pixmap, border_pixel;
    int bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    long event_mask, do_not_propagate_mask;
    int override_redirect;
    unsigned long colormap, cursor;
} VkX11SetAttr_;

typedef struct VkX11Img_ {
    int width, height, xoffset, format;
    char *data;
    int byte_order, bitmap_unit, bitmap_bit_order, bitmap_pad, depth, bytes_per_line, bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
    void *obdata;
    struct {
        void *(*create_image)(void);
        int (*destroy_image)(struct VkX11Img_ *);
        unsigned long (*get_pixel)(struct VkX11Img_ *, int, int);
        int (*put_pixel)(struct VkX11Img_ *, int, int, unsigned long);
        struct VkX11Img_ *(*sub_image)(struct VkX11Img_ *, int, int, unsigned int, unsigned int);
        int (*add_pixel)(struct VkX11Img_ *, long);
    } f;
} VkX11Img_;

static unsigned char vk_x11_chan_(unsigned long px, unsigned long mask)
{
    unsigned long v;
    int shift = 0;
    if (mask == 0ul) return 0u;
    while (((mask >> shift) & 1ul) == 0ul && shift < 32) shift++;
    v = (px & mask) >> shift;
    return (unsigned char)(v & 0xFFul);
}

/* Batch 28 Item 4 (RFC-0030 §4.2): Linux Vulkan transparent swapchain cap, 24-bit rejection,
 * and 32-bit ARGB X11 translucent draw + ARGB pixel readback. */
static void test_vulkan_transparent_swapchain_linux(void)
{
    typedef void *(*PfnOpen)(const char *);
    typedef int (*PfnClose)(void *);
    typedef int (*PfnScr)(void *);
    typedef unsigned long (*PfnRoot)(void *, int);
    typedef unsigned long (*PfnSimple)(void *, unsigned long, int, int, unsigned int, unsigned int,
                                       unsigned int, unsigned long, unsigned long);
    typedef VkX11VisInfo_ *(*PfnGetVis)(void *, long, VkX11VisInfo_ *, int *);
    typedef unsigned long (*PfnCreateCmap)(void *, unsigned long, void *, int);
    typedef int (*PfnFreeCmap)(void *, unsigned long);
    typedef unsigned long (*PfnCreateWin)(void *, unsigned long, int, int, unsigned int, unsigned int,
                                          unsigned int, int, unsigned int, void *, unsigned long, void *);
    typedef int (*PfnDestroyWin)(void *, unsigned long);
    typedef int (*PfnMap)(void *, unsigned long);
    typedef int (*PfnSync)(void *, int);
    typedef int (*PfnFree)(void *);
    typedef VkX11Img_ *(*PfnGetImg)(void *, unsigned long, int, int, unsigned int, unsigned int, unsigned long, int);

    void *lx = NULL, *dpy = NULL;
    PfnOpen p_open = NULL;
    PfnClose p_close = NULL;
    PfnScr p_scr = NULL;
    PfnRoot p_root = NULL;
    PfnSimple p_simple = NULL;
    PfnGetVis p_get_vis = NULL;
    PfnCreateCmap p_create_cmap = NULL;
    PfnFreeCmap p_free_cmap = NULL;
    PfnCreateWin p_create_win = NULL;
    PfnDestroyWin p_destroy_win = NULL;
    PfnMap p_map = NULL;
    PfnSync p_sync = NULL;
    PfnFree p_free = NULL;
    PfnGetImg p_get_img = NULL;
    int screen, nvis = 0, i;
    unsigned long root, opaque_win = 0ul, argb_win = 0ul, cmap = 0ul;
    VkX11VisInfo_ tmpl, *vlist = NULL, chosen;
    VkX11SetAttr_ sattr;
    RenderFx f;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvGpuSwapchainDesc scd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuFormat sc_fmt;
    LnvGpuPipeline pipe = {0u};
    LnvGpuPipelineDesc pd;
    LnvGpuColorTarget ct;
    LnvGpuVertexBufferLayout vbl;
    LnvGpuVertexAttribute va[2];
    LnvGpuTexture back = {0u};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment ca;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    static const Params k_half = {{0.0f, 0.25f, 0.5f, 0.5f}, {0.0f, 0.0f, 0.0f, 0.0f}};
    VkX11Img_ *img = NULL;

    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    if (getenv("DISPLAY") == NULL || getenv("DISPLAY")[0] == '\0') {
        printf("  SKIP gpu.vulkan.transparent_swapchain_linux: DISPLAY not set\n");
        return;
    }
    lx = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    LNV_REQUIRE(lx != NULL);
    {
        void *s;
        s = dlsym(lx, "XOpenDisplay"); memcpy(&p_open, &s, sizeof(s));
        s = dlsym(lx, "XCloseDisplay"); memcpy(&p_close, &s, sizeof(s));
        s = dlsym(lx, "XDefaultScreen"); memcpy(&p_scr, &s, sizeof(s));
        s = dlsym(lx, "XRootWindow"); memcpy(&p_root, &s, sizeof(s));
        s = dlsym(lx, "XCreateSimpleWindow"); memcpy(&p_simple, &s, sizeof(s));
        s = dlsym(lx, "XGetVisualInfo"); memcpy(&p_get_vis, &s, sizeof(s));
        s = dlsym(lx, "XCreateColormap"); memcpy(&p_create_cmap, &s, sizeof(s));
        s = dlsym(lx, "XFreeColormap"); memcpy(&p_free_cmap, &s, sizeof(s));
        s = dlsym(lx, "XCreateWindow"); memcpy(&p_create_win, &s, sizeof(s));
        s = dlsym(lx, "XDestroyWindow"); memcpy(&p_destroy_win, &s, sizeof(s));
        s = dlsym(lx, "XMapWindow"); memcpy(&p_map, &s, sizeof(s));
        s = dlsym(lx, "XSync"); memcpy(&p_sync, &s, sizeof(s));
        s = dlsym(lx, "XFree"); memcpy(&p_free, &s, sizeof(s));
        s = dlsym(lx, "XGetImage"); memcpy(&p_get_img, &s, sizeof(s));
    }
    LNV_REQUIRE(p_open && p_close && p_scr && p_root && p_simple && p_get_vis &&
                p_create_cmap && p_free_cmap && p_create_win && p_destroy_win &&
                p_map && p_sync && p_free && p_get_img);
    dpy = p_open(NULL);
    LNV_REQUIRE(dpy != NULL);
    screen = p_scr(dpy);
    root = p_root(dpy, screen);

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK((caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u);

    /* 1. Opaque 24-bit X11 window MUST reject LNV_GPU_ALPHA_PREMULTIPLIED with LNV_ERR_UNSUPPORTED. */
    opaque_win = p_simple(dpy, root, 0, 0, 128u, 64u, 0u, 0ul, 0ul);
    LNV_REQUIRE(opaque_win != 0ul);
    (void)p_map(dpy, opaque_win);
    (void)p_sync(dpy, 0);
    scd = lnv_gpu_swapchain_desc_default();
    scd.surface.kind = LNV_NATIVE_SURFACE_XLIB;
    scd.surface.display = dpy;
    scd.surface.window_id = (uint64_t)opaque_win;
    scd.width = 128u;
    scd.height = 64u;
    scd.alpha_mode = 99u;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &scd, &sc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(sc == NULL);
    scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &scd, &sc), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(sc == NULL);

    /* 1b. Already-destroyed X11 Window ID MUST return an error cleanly (never trigger Xlib exit()). */
    {
        unsigned long dead_win = p_simple(dpy, root, 0, 0, 64u, 64u, 0u, 0ul, 0ul);
        LNV_REQUIRE(dead_win != 0ul);
        (void)p_destroy_win(dpy, dead_win);
        (void)p_sync(dpy, 0);
        scd.surface.window_id = (uint64_t)dead_win;
        scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
        LNV_CHECK(lnv_gpu_swapchain_create(f.dev, &scd, &sc) != LNV_OK);
        LNV_CHECK(sc == NULL);
        scd.surface.window_id = (uint64_t)opaque_win;
    }

    /* 2. 32-bit ARGB TrueColor X11 window MUST succeed and preserve ARGB alpha through present. */
    memset(&tmpl, 0, sizeof(tmpl));
    tmpl.screen = screen;
    tmpl.depth = 32;
    tmpl.cls = 4; /* TrueColor */
    vlist = p_get_vis(dpy, 0x2L | 0x4L | 0x8L, &tmpl, &nvis);
    LNV_REQUIRE(vlist != NULL && nvis > 0);
    chosen = vlist[0];
    for (i = 0; i < nvis; ++i) {
        if (vlist[i].red_mask == 0xFF0000ul && vlist[i].green_mask == 0xFF00ul && vlist[i].blue_mask == 0xFFul) {
            chosen = vlist[i];
            break;
        }
    }
    (void)p_free(vlist);
    cmap = p_create_cmap(dpy, root, chosen.visual, 0);
    LNV_REQUIRE(cmap != 0ul);
    memset(&sattr, 0, sizeof(sattr));
    sattr.background_pixel = 0ul;
    sattr.border_pixel = 0ul;
    sattr.colormap = cmap;
    argb_win = p_create_win(dpy, root, 0, 0, 128u, 64u, 0u, 32, 1u, chosen.visual,
                            (1UL << 1) | (1UL << 3) | (1UL << 13), &sattr);
    LNV_REQUIRE(argb_win != 0ul);
    (void)p_map(dpy, argb_win);
    (void)p_sync(dpy, 0);

    scd.surface.window_id = (uint64_t)argb_win;
    scd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &scd, &sc) == LNV_OK);
    sc_fmt = lnv_gpu_swapchain_format(sc);

    memset(&ct, 0, sizeof(ct));
    ct.format = sc_fmt;
    vbl.stride = (uint32_t)sizeof(Vtx);
    vbl.step = LNV_GPU_STEP_VERTEX;
    memset(va, 0, sizeof(va));
    va[0].location = 0u; va[0].format = LNV_GPU_VERTEX_FLOAT2; va[0].offset = 0u;
    va[1].location = 1u; va[1].format = LNV_GPU_VERTEX_FLOAT2; va[1].offset = 8u;
    pd = lnv_gpu_pipeline_desc_default();
    pd.vertex_shader = f.vs;
    pd.fragment_shader = f.ps_color;
    pd.vertex_buffers = &vbl;
    pd.vertex_buffer_count = 1u;
    pd.attributes = va;
    pd.attribute_count = 2u;
    pd.color_targets = &ct;
    pd.color_target_count = 1u;
    LNV_REQUIRE(lnv_gpu_pipeline_create(f.dev, &pd, &pipe) == LNV_OK);

    LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16u, &vt) == LNV_OK);
    render_quad((Vtx *)vt.data, 0.0f, -1.0f, 1.0f, 1.0f); /* right half */
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
    memset(&ca, 0, sizeof(ca));
    ca.texture = back;
    ca.load = LNV_GPU_LOAD_CLEAR;
    ca.store = LNV_GPU_STORE_STORE;
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &ca;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_set_pipeline(cmd, pipe);
    lnv_gpu_cmd_set_vertex_buffer(cmd, 0u, vt.buffer, vt.offset);
    lnv_gpu_cmd_push_uniforms(cmd, 0u, 0u, &k_half, sizeof(k_half));
    lnv_gpu_cmd_draw(cmd, 6u, 1u, 0u, 0u);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
    LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
    (void)p_sync(dpy, 0);

    img = p_get_img(dpy, argb_win, 0, 0, 128u, 64u, ~0UL, 2 /* ZPixmap */);
    LNV_REQUIRE(img != NULL && img->f.get_pixel != NULL);
    {
        unsigned long amask = ~(img->red_mask | img->green_mask | img->blue_mask) & 0xFFFFFFFFul;
        unsigned long p_left = img->f.get_pixel(img, 32, 32) & 0xFFFFFFFFul;
        unsigned long p_right = img->f.get_pixel(img, 96, 32) & 0xFFFFFFFFul;
        unsigned char lr = vk_x11_chan_(p_left, img->red_mask);
        unsigned char lg = vk_x11_chan_(p_left, img->green_mask);
        unsigned char lb = vk_x11_chan_(p_left, img->blue_mask);
        unsigned char la = vk_x11_chan_(p_left, amask);
        unsigned char rr = vk_x11_chan_(p_right, img->red_mask);
        unsigned char rg = vk_x11_chan_(p_right, img->green_mask);
        unsigned char rb = vk_x11_chan_(p_right, img->blue_mask);
        unsigned char ra = vk_x11_chan_(p_right, amask);
        LNV_CHECK_EQ_U64(lr, 0u);
        LNV_CHECK_EQ_U64(lg, 0u);
        LNV_CHECK_EQ_U64(lb, 0u);
        LNV_CHECK_EQ_U64(la, 0u);
        LNV_CHECK(rr <= 3u);
        LNV_CHECK(rg >= 60u && rg <= 68u);
        LNV_CHECK(rb >= 124u && rb <= 132u);
        LNV_CHECK(ra >= 124u && ra <= 132u);
    }
    (void)img->f.destroy_image(img);

    lnv_gpu_pipeline_destroy(f.dev, pipe);
    lnv_gpu_swapchain_destroy(sc);
    render_fx_destroy(&f, __LINE__);
    (void)p_destroy_win(dpy, argb_win);
    (void)p_free_cmap(dpy, cmap);
    (void)p_destroy_win(dpy, opaque_win);
    (void)p_sync(dpy, 0);
    (void)p_close(dpy);
    dlclose(lx);
}

/* RFC-0055 §10: Linux Vulkan color spaces — X11 reports SRGB only and rejects non-sRGB swapchain spaces. */
static void test_vulkan_color_spaces_linux(void)
{
    void *lx;
    void *(*p_open)(const char *) = NULL;
    int (*p_close)(void *) = NULL;
    int (*p_scr)(void *) = NULL;
    unsigned long (*p_root)(void *, int) = NULL;
    unsigned long (*p_simple)(void *, unsigned long, int, int, unsigned int, unsigned int,
                              unsigned int, unsigned long, unsigned long) = NULL;
    int (*p_destroy_win)(void *, unsigned long) = NULL;
    int (*p_map)(void *, unsigned long) = NULL;
    int (*p_sync)(void *, int) = NULL;
    void *dpy;
    unsigned long root, win;
    RenderFx f;
    LnvGpuSwapchainDesc scd;
    LnvGpuSwapchain *sc = NULL;
    uint32_t before, after;
    const uint32_t srgb_only = 1u << LNV_GPU_COLOR_SPACE_SRGB;

    if (render_skip(LNV_GPU_BACKEND_VULKAN)) return;
    if (getenv("DISPLAY") == NULL || getenv("DISPLAY")[0] == '\0') {
        printf("  SKIP gpu.vulkan.color_spaces_linux: DISPLAY not set\n");
        return;
    }
    lx = dlopen("libX11.so.6", RTLD_NOW | RTLD_LOCAL);
    LNV_REQUIRE(lx != NULL);
    {
        void *s;
        s = dlsym(lx, "XOpenDisplay"); memcpy(&p_open, &s, sizeof(s));
        s = dlsym(lx, "XCloseDisplay"); memcpy(&p_close, &s, sizeof(s));
        s = dlsym(lx, "XDefaultScreen"); memcpy(&p_scr, &s, sizeof(s));
        s = dlsym(lx, "XRootWindow"); memcpy(&p_root, &s, sizeof(s));
        s = dlsym(lx, "XCreateSimpleWindow"); memcpy(&p_simple, &s, sizeof(s));
        s = dlsym(lx, "XDestroyWindow"); memcpy(&p_destroy_win, &s, sizeof(s));
        s = dlsym(lx, "XMapWindow"); memcpy(&p_map, &s, sizeof(s));
        s = dlsym(lx, "XSync"); memcpy(&p_sync, &s, sizeof(s));
    }
    LNV_REQUIRE(p_open && p_close && p_scr && p_root && p_simple && p_destroy_win && p_map && p_sync);
    dpy = p_open(NULL);
    LNV_REQUIRE(dpy != NULL);
    root = p_root(dpy, p_scr(dpy));
    win = p_simple(dpy, root, 0, 0, 128u, 64u, 0u, 0ul, 0ul);
    LNV_REQUIRE(win != 0ul);
    (void)p_map(dpy, win);
    (void)p_sync(dpy, 0);

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_VULKAN));
    scd = lnv_gpu_swapchain_desc_default();
    scd.surface.kind = LNV_NATIVE_SURFACE_XLIB;
    scd.surface.display = dpy;
    scd.surface.window_id = (uint64_t)win;
    scd.width = 128u;
    scd.height = 64u;

    before = lnv_gpu_surface_color_spaces(f.dev, &scd.surface);
    LNV_CHECK_EQ_U64(before, srgb_only);
    LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &scd, &sc) == LNV_OK);
    after = lnv_gpu_surface_color_spaces(f.dev, &scd.surface);
    LNV_CHECK_EQ_U64(after, srgb_only);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_DISPLAY_P3),
                     LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR),
                     LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB));

    lnv_gpu_swapchain_destroy(sc);
    render_fx_destroy(&f, __LINE__);
    (void)p_destroy_win(dpy, win);
    (void)p_sync(dpy, 0);
    (void)p_close(dpy);
    dlclose(lx);
}
#endif

LNV_TEST_SUITE(gpu_vulkan) = {
    {"gpu.vulkan.device", test_vulkan_device},
    {"gpu.vulkan.samples", test_vulkan_samples},
    {"gpu.vulkan.pipeline_cache", test_vulkan_pipeline_cache},
#if defined(__ANDROID__)
    {"gpu.vulkan.egl_first", test_vulkan_egl_first},
#endif
    {"gpu.vulkan.recover", test_vulkan_recover},
    {"gpu.vulkan.descriptor_pools_reset", test_vulkan_descriptor_pools_reset},
    {"gpu.vulkan.device_features", test_vulkan_device_features},
    {"gpu.vulkan.index_out_of_range", test_vulkan_index_out_of_range},
#if defined(_WIN32)
    {"gpu.vulkan.swapchain", test_vulkan_swapchain},
    {"gpu.vulkan.ki2162_swapchain_wait_no_present_wait", test_vulkan_ki2162_swapchain_wait_no_present_wait},
#endif
    {"gpu.vulkan.embed_vulkan", test_vulkan_embed},
    {"gpu.vulkan.ahb_plane", test_vulkan_ahb_plane},
#if defined(__ANDROID__)
    {"gpu.vulkan.ahb_pictures", test_vulkan_ahb_pictures},
#endif
    {"gpu.vulkan.qa_audit_regressions", test_vulkan_qa_audit_regressions},
    {"gpu.vulkan.pretransform_and_extent", test_vulkan_pretransform_and_extent},
#if defined(LNV_PLATFORM_LINUX)
    {"gpu.vulkan.transparent_swapchain_linux", test_vulkan_transparent_swapchain_linux},
    {"gpu.vulkan.color_spaces_linux", test_vulkan_color_spaces_linux},
#endif
};
LNV_TEST_SUITE_COUNT(gpu_vulkan);
