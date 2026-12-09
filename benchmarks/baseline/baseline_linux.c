/*
 * baseline-linux - the Linux reference program of the benchmarks (docs/performance/01-budget.md §2:
 * "window + device + clear"): a native X11 or Wayland window, a Vulkan device and a FIFO swapchain
 * that is cleared. Zero Lunivect code. B-MEM reports Lunivect's increment over it; B-START and
 * B-SIZE compare against it. Linux only.
 * SPDX-License-Identifier: MIT
 *
 * Matches baseline-d3d11 CLI and markers so tools/bench/bench.py handles both identically:
 *   --frames N         render continuously and quit after N frames
 *   --seconds N        render once, then sleep in poll() on the display fd (idle) for N seconds
 *   --software         prefer a CPU / software Vulkan adapter (lavapipe)
 *   --startup-timings  print CLOCK_MONOTONIC startup milestone breakdown
 * Prints "baseline: first frame presented" right after the first present (B-START's marker) and
 * "baseline: <n> frames" on exit.
 */
#define _POSIX_C_SOURCE 200809L

#define VK_NO_PROTOTYPES
#if defined(LNV_BASELINE_HAS_X11)
#  define VK_USE_PLATFORM_XLIB_KHR
#  include <X11/Xlib.h>
#endif
#if defined(LNV_BASELINE_HAS_WAYLAND)
#  define VK_USE_PLATFORM_WAYLAND_KHR
#  include <wayland-client.h>
#  if defined(LNV_BASELINE_HAS_XDG_SHELL)
#    include "xdg-shell-client-protocol.h"
#  endif
#endif
#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t mono_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

typedef struct StartupTimings {
    bool enabled;
    int64_t t_main;
    int64_t t_window;
    int64_t t_gpu_device;
    int64_t t_swapchain;
    int64_t t_present;
} StartupTimings;

#if defined(LNV_BASELINE_HAS_WAYLAND)
typedef struct WlState {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_surface *surface;
#if defined(LNV_BASELINE_HAS_XDG_SHELL)
    struct xdg_wm_base *wm_base;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    bool configured;
    bool close_requested;
#endif
} WlState;

#if defined(LNV_BASELINE_HAS_XDG_SHELL)
static void xdg_wm_base_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial)
{
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener g_xdg_wm_base_listener = {
    xdg_wm_base_ping,
};

static void xdg_surface_configure(void *data, struct xdg_surface *surface, uint32_t serial)
{
    WlState *ws = (WlState *)data;
    xdg_surface_ack_configure(surface, serial);
    ws->configured = true;
}

static const struct xdg_surface_listener g_xdg_surface_listener = {
    xdg_surface_configure,
};

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *toplevel, int32_t width, int32_t height,
                                   struct wl_array *states)
{
    (void)data;
    (void)toplevel;
    (void)width;
    (void)height;
    (void)states;
}

static void xdg_toplevel_close(void *data, struct xdg_toplevel *toplevel)
{
    WlState *ws = (WlState *)data;
    (void)toplevel;
    ws->close_requested = true;
}

static struct xdg_toplevel_listener g_xdg_toplevel_listener;
#endif

static void wl_reg_global(void *data, struct wl_registry *reg, uint32_t name,
                          const char *iface, uint32_t version)
{
    WlState *ws = (WlState *)data;
    if (strcmp(iface, wl_compositor_interface.name) == 0 && ws->compositor == NULL) {
        uint32_t v = version < 4u ? version : 4u;
        ws->compositor = (struct wl_compositor *)wl_registry_bind(reg, name, &wl_compositor_interface, v);
    }
#if defined(LNV_BASELINE_HAS_XDG_SHELL)
    else if (strcmp(iface, xdg_wm_base_interface.name) == 0 && ws->wm_base == NULL) {
        ws->wm_base = (struct xdg_wm_base *)wl_registry_bind(reg, name, &xdg_wm_base_interface, 1u);
        if (ws->wm_base != NULL) {
            xdg_wm_base_add_listener(ws->wm_base, &g_xdg_wm_base_listener, ws);
        }
    }
#endif
}

static void wl_reg_global_remove(void *data, struct wl_registry *reg, uint32_t name)
{
    (void)data;
    (void)reg;
    (void)name;
}

static const struct wl_registry_listener g_wl_reg_listener = {
    wl_reg_global,
    wl_reg_global_remove,
};
#endif

typedef struct LinuxBaseline {
    bool use_wayland;
    int display_fd;
#if defined(LNV_BASELINE_HAS_X11)
    Display *xdisplay;
    Window xwindow;
    Atom wm_delete;
#endif
#if defined(LNV_BASELINE_HAS_WAYLAND)
    WlState wl;
#endif
    void *vk_lib;
    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
    PFN_vkCreateInstance vkCreateInstance;
    PFN_vkDestroyInstance vkDestroyInstance;
    PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices;
    PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR vkGetPhysicalDeviceSurfaceSupportKHR;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR vkGetPhysicalDeviceSurfaceFormatsKHR;
    PFN_vkCreateDevice vkCreateDevice;
    PFN_vkDestroyDevice vkDestroyDevice;
    PFN_vkGetDeviceQueue vkGetDeviceQueue;
    PFN_vkDestroySurfaceKHR vkDestroySurfaceKHR;
    PFN_vkCreateSwapchainKHR vkCreateSwapchainKHR;
    PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR;
    PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR;
    PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR;
    PFN_vkQueuePresentKHR vkQueuePresentKHR;
    PFN_vkCreateCommandPool vkCreateCommandPool;
    PFN_vkDestroyCommandPool vkDestroyCommandPool;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers;
    PFN_vkResetCommandBuffer vkResetCommandBuffer;
    PFN_vkBeginCommandBuffer vkBeginCommandBuffer;
    PFN_vkEndCommandBuffer vkEndCommandBuffer;
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier;
    PFN_vkCmdClearColorImage vkCmdClearColorImage;
    PFN_vkCreateSemaphore vkCreateSemaphore;
    PFN_vkDestroySemaphore vkDestroySemaphore;
    PFN_vkCreateFence vkCreateFence;
    PFN_vkDestroyFence vkDestroyFence;
    PFN_vkWaitForFences vkWaitForFences;
    PFN_vkResetFences vkResetFences;
    PFN_vkQueueSubmit vkQueueSubmit;
    PFN_vkDeviceWaitIdle vkDeviceWaitIdle;
#if defined(LNV_BASELINE_HAS_X11)
    PFN_vkCreateXlibSurfaceKHR vkCreateXlibSurfaceKHR;
#endif
#if defined(LNV_BASELINE_HAS_WAYLAND)
    PFN_vkCreateWaylandSurfaceKHR vkCreateWaylandSurfaceKHR;
#endif

    VkInstance instance;
    VkPhysicalDevice phys;
    VkDevice device;
    VkQueue queue;
    uint32_t queue_family;
    VkSurfaceKHR surface;
    VkSwapchainKHR swapchain;
    VkImage *images;
    uint32_t image_count;
    VkCommandPool cmd_pool;
    VkCommandBuffer cmd;
    VkSemaphore img_avail;
    VkSemaphore render_done;
    VkFence in_flight;
    unsigned long long frames;
    bool quit;
    StartupTimings st;
} LinuxBaseline;

#define LOAD_INST(b, fn)                                                             \
    do {                                                                             \
        (b)->fn = (PFN_##fn)(b)->vkGetInstanceProcAddr((b)->instance, #fn);          \
        if ((b)->fn == NULL) return false;                                           \
    } while (0)

static bool choose_display_backend(LinuxBaseline *b)
{
    const char *driver = getenv("SDL_VIDEO_DRIVER");
    const char *wl = getenv("WAYLAND_DISPLAY");
    const char *x11 = getenv("DISPLAY");
    (void)wl;
    (void)x11;

    if (driver != NULL && strcmp(driver, "wayland") == 0) {
#if defined(LNV_BASELINE_HAS_WAYLAND)
        b->use_wayland = true;
        return true;
#else
        return false;
#endif
    }
    if (driver != NULL && strcmp(driver, "x11") == 0) {
#if defined(LNV_BASELINE_HAS_X11)
        b->use_wayland = false;
        return true;
#else
        return false;
#endif
    }
#if defined(LNV_BASELINE_HAS_WAYLAND)
    if (wl != NULL && wl[0] != '\0' && (x11 == NULL || x11[0] == '\0')) {
        b->use_wayland = true;
        return true;
    }
#endif
#if defined(LNV_BASELINE_HAS_X11)
    if (x11 != NULL && x11[0] != '\0') {
        b->use_wayland = false;
        return true;
    }
#endif
#if defined(LNV_BASELINE_HAS_WAYLAND)
    if (wl != NULL && wl[0] != '\0') {
        b->use_wayland = true;
        return true;
    }
#endif
    return false;
}

static bool create_window(LinuxBaseline *b)
{
    b->display_fd = -1;
    if (!choose_display_backend(b)) return false;

    if (b->use_wayland) {
#if defined(LNV_BASELINE_HAS_WAYLAND)
        b->wl.display = wl_display_connect(NULL);
        if (b->wl.display == NULL) return false;
        b->wl.registry = wl_display_get_registry(b->wl.display);
        if (b->wl.registry == NULL) return false;
        wl_registry_add_listener(b->wl.registry, &g_wl_reg_listener, &b->wl);
        wl_display_roundtrip(b->wl.display);
        if (b->wl.compositor == NULL) return false;
        b->wl.surface = wl_compositor_create_surface(b->wl.compositor);
        if (b->wl.surface == NULL) return false;
#if defined(LNV_BASELINE_HAS_XDG_SHELL)
        if (b->wl.wm_base != NULL) {
            int round;
            b->wl.xdg_surface = xdg_wm_base_get_xdg_surface(b->wl.wm_base, b->wl.surface);
            if (b->wl.xdg_surface == NULL) return false;
            xdg_surface_add_listener(b->wl.xdg_surface, &g_xdg_surface_listener, &b->wl);
            b->wl.xdg_toplevel = xdg_surface_get_toplevel(b->wl.xdg_surface);
            if (b->wl.xdg_toplevel == NULL) return false;
            g_xdg_toplevel_listener.configure = xdg_toplevel_configure;
            g_xdg_toplevel_listener.close = xdg_toplevel_close;
            xdg_toplevel_add_listener(b->wl.xdg_toplevel, &g_xdg_toplevel_listener, &b->wl);
            xdg_toplevel_set_title(b->wl.xdg_toplevel, "Lunivect benchmark baseline (Linux Vulkan clear)");
            wl_surface_commit(b->wl.surface);
            for (round = 0; round < 5 && !b->wl.configured; ++round) {
                wl_display_roundtrip(b->wl.display);
            }
        }
#endif
        wl_display_flush(b->wl.display);
        b->display_fd = wl_display_get_fd(b->wl.display);
        return true;
#else
        return false;
#endif
    } else {
#if defined(LNV_BASELINE_HAS_X11)
        int screen;
        b->xdisplay = XOpenDisplay(NULL);
        if (b->xdisplay == NULL) return false;
        screen = DefaultScreen(b->xdisplay);
        b->xwindow = XCreateSimpleWindow(b->xdisplay, RootWindow(b->xdisplay, screen),
                                         0, 0, 640u, 480u, 0u,
                                         BlackPixel(b->xdisplay, screen),
                                         BlackPixel(b->xdisplay, screen));
        if (b->xwindow == 0) return false;
        XStoreName(b->xdisplay, b->xwindow, "Lunivect benchmark baseline (Linux Vulkan clear)");
        XSelectInput(b->xdisplay, b->xwindow, StructureNotifyMask);
        b->wm_delete = XInternAtom(b->xdisplay, "WM_DELETE_WINDOW", False);
        XSetWMProtocols(b->xdisplay, b->xwindow, &b->wm_delete, 1);
        XMapWindow(b->xdisplay, b->xwindow);
        XFlush(b->xdisplay);
        b->display_fd = ConnectionNumber(b->xdisplay);
        return true;
#else
        return false;
#endif
    }
}

static bool create_vulkan(LinuxBaseline *b, bool software)
{
    const char *inst_exts[2];
    VkApplicationInfo app_info;
    VkInstanceCreateInfo ici;
    uint32_t dev_count = 0u, i, best_score = 0u;
    VkPhysicalDevice *devs = NULL;
    float qprio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    const char *dev_ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo dci;
    VkSurfaceCapabilitiesKHR caps;
    uint32_t fmt_count = 0u;
    VkSurfaceFormatKHR *fmts = NULL;
    VkSurfaceFormatKHR chosen_fmt;
    VkSwapchainCreateInfoKHR sci;
    VkCommandPoolCreateInfo cpci;
    VkCommandBufferAllocateInfo cbai;
    VkSemaphoreCreateInfo semci;
    VkFenceCreateInfo fci;

    b->vk_lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (b->vk_lib == NULL) b->vk_lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    if (b->vk_lib == NULL) return false;

    {
        void *sym = dlsym(b->vk_lib, "vkGetInstanceProcAddr");
        if (sym == NULL) return false;
        memcpy(&b->vkGetInstanceProcAddr, &sym, sizeof(sym));
    }
    b->vkCreateInstance = (PFN_vkCreateInstance)b->vkGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance");
    if (b->vkCreateInstance == NULL) return false;

    inst_exts[0] = VK_KHR_SURFACE_EXTENSION_NAME;
    inst_exts[1] = b->use_wayland ? VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME : VK_KHR_XLIB_SURFACE_EXTENSION_NAME;

    memset(&app_info, 0, sizeof(app_info));
    app_info.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "baseline-linux";
    app_info.apiVersion = VK_API_VERSION_1_1;

    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app_info;
    ici.enabledExtensionCount = 2u;
    ici.ppEnabledExtensionNames = inst_exts;
    if (b->vkCreateInstance(&ici, NULL, &b->instance) != VK_SUCCESS) return false;

    LOAD_INST(b, vkDestroyInstance);
    LOAD_INST(b, vkEnumeratePhysicalDevices);
    LOAD_INST(b, vkGetPhysicalDeviceProperties);
    LOAD_INST(b, vkGetPhysicalDeviceQueueFamilyProperties);
    LOAD_INST(b, vkGetPhysicalDeviceSurfaceSupportKHR);
    LOAD_INST(b, vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_INST(b, vkGetPhysicalDeviceSurfaceFormatsKHR);
    LOAD_INST(b, vkCreateDevice);
    LOAD_INST(b, vkDestroyDevice);
    LOAD_INST(b, vkGetDeviceQueue);
    LOAD_INST(b, vkDestroySurfaceKHR);
    LOAD_INST(b, vkCreateSwapchainKHR);
    LOAD_INST(b, vkDestroySwapchainKHR);
    LOAD_INST(b, vkGetSwapchainImagesKHR);
    LOAD_INST(b, vkAcquireNextImageKHR);
    LOAD_INST(b, vkQueuePresentKHR);
    LOAD_INST(b, vkCreateCommandPool);
    LOAD_INST(b, vkDestroyCommandPool);
    LOAD_INST(b, vkAllocateCommandBuffers);
    LOAD_INST(b, vkResetCommandBuffer);
    LOAD_INST(b, vkBeginCommandBuffer);
    LOAD_INST(b, vkEndCommandBuffer);
    LOAD_INST(b, vkCmdPipelineBarrier);
    LOAD_INST(b, vkCmdClearColorImage);
    LOAD_INST(b, vkCreateSemaphore);
    LOAD_INST(b, vkDestroySemaphore);
    LOAD_INST(b, vkCreateFence);
    LOAD_INST(b, vkDestroyFence);
    LOAD_INST(b, vkWaitForFences);
    LOAD_INST(b, vkResetFences);
    LOAD_INST(b, vkQueueSubmit);
    LOAD_INST(b, vkDeviceWaitIdle);

    if (b->use_wayland) {
#if defined(LNV_BASELINE_HAS_WAYLAND)
        VkWaylandSurfaceCreateInfoKHR wsci;
        LOAD_INST(b, vkCreateWaylandSurfaceKHR);
        memset(&wsci, 0, sizeof(wsci));
        wsci.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
        wsci.display = b->wl.display;
        wsci.surface = b->wl.surface;
        if (b->vkCreateWaylandSurfaceKHR(b->instance, &wsci, NULL, &b->surface) != VK_SUCCESS) return false;
#else
        return false;
#endif
    } else {
#if defined(LNV_BASELINE_HAS_X11)
        VkXlibSurfaceCreateInfoKHR xsci;
        LOAD_INST(b, vkCreateXlibSurfaceKHR);
        memset(&xsci, 0, sizeof(xsci));
        xsci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        xsci.dpy = b->xdisplay;
        xsci.window = b->xwindow;
        if (b->vkCreateXlibSurfaceKHR(b->instance, &xsci, NULL, &b->surface) != VK_SUCCESS) return false;
#else
        return false;
#endif
    }

    if (b->vkEnumeratePhysicalDevices(b->instance, &dev_count, NULL) != VK_SUCCESS || dev_count == 0u) return false;
    devs = (VkPhysicalDevice *)calloc(dev_count, sizeof(VkPhysicalDevice));
    if (devs == NULL) return false;
    if (b->vkEnumeratePhysicalDevices(b->instance, &dev_count, devs) != VK_SUCCESS) {
        free(devs);
        return false;
    }

    for (i = 0u; i < dev_count; ++i) {
        VkPhysicalDeviceProperties props;
        uint32_t qcount = 0u, q;
        VkQueueFamilyProperties *qprops = NULL;
        uint32_t found_q = UINT32_MAX;
        uint32_t score = 1u;

        b->vkGetPhysicalDeviceProperties(devs[i], &props);
        b->vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qcount, NULL);
        if (qcount == 0u) continue;
        qprops = (VkQueueFamilyProperties *)calloc(qcount, sizeof(VkQueueFamilyProperties));
        if (qprops == NULL) continue;
        b->vkGetPhysicalDeviceQueueFamilyProperties(devs[i], &qcount, qprops);
        for (q = 0u; q < qcount; ++q) {
            VkBool32 sup = VK_FALSE;
            if ((qprops[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0u) continue;
            if (b->vkGetPhysicalDeviceSurfaceSupportKHR(devs[i], q, b->surface, &sup) == VK_SUCCESS && sup) {
                found_q = q;
                break;
            }
        }
        free(qprops);
        if (found_q == UINT32_MAX) continue;

        if (software) {
            score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) ? 100u : 10u;
        } else {
            if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) score = 100u;
            else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) score = 80u;
            else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU) score = 40u;
            else score = 10u;
        }
        if (score > best_score) {
            best_score = score;
            b->phys = devs[i];
            b->queue_family = found_q;
        }
    }
    free(devs);
    if (b->phys == VK_NULL_HANDLE) return false;

    memset(&qci, 0, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = b->queue_family;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &qprio;

    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1u;
    dci.ppEnabledExtensionNames = &dev_ext;
    if (b->vkCreateDevice(b->phys, &dci, NULL, &b->device) != VK_SUCCESS) return false;
    b->vkGetDeviceQueue(b->device, b->queue_family, 0u, &b->queue);
    b->st.t_gpu_device = mono_now_ns();

    if (b->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(b->phys, b->surface, &caps) != VK_SUCCESS) return false;
    if (b->vkGetPhysicalDeviceSurfaceFormatsKHR(b->phys, b->surface, &fmt_count, NULL) != VK_SUCCESS || fmt_count == 0u) {
        return false;
    }
    fmts = (VkSurfaceFormatKHR *)calloc(fmt_count, sizeof(VkSurfaceFormatKHR));
    if (fmts == NULL) return false;
    if (b->vkGetPhysicalDeviceSurfaceFormatsKHR(b->phys, b->surface, &fmt_count, fmts) != VK_SUCCESS) {
        free(fmts);
        return false;
    }
    chosen_fmt = fmts[0];
    for (i = 0u; i < fmt_count; ++i) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM || fmts[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
            chosen_fmt = fmts[i];
            break;
        }
    }
    free(fmts);

    memset(&sci, 0, sizeof(sci));
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = b->surface;
    sci.minImageCount = caps.minImageCount < 2u ? 2u : caps.minImageCount;
    if (caps.maxImageCount > 0u && sci.minImageCount > caps.maxImageCount) sci.minImageCount = caps.maxImageCount;
    sci.imageFormat = chosen_fmt.format;
    sci.imageColorSpace = chosen_fmt.colorSpace;
    sci.imageExtent.width = (caps.currentExtent.width != UINT32_MAX && caps.currentExtent.width > 0u)
                                ? caps.currentExtent.width
                                : 640u;
    sci.imageExtent.height = (caps.currentExtent.height != UINT32_MAX && caps.currentExtent.height > 0u)
                                 ? caps.currentExtent.height
                                 : 480u;
    sci.imageArrayLayers = 1u;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sci.clipped = VK_TRUE;
    if (b->vkCreateSwapchainKHR(b->device, &sci, NULL, &b->swapchain) != VK_SUCCESS) return false;

    if (b->vkGetSwapchainImagesKHR(b->device, b->swapchain, &b->image_count, NULL) != VK_SUCCESS || b->image_count == 0u) {
        return false;
    }
    b->images = (VkImage *)calloc(b->image_count, sizeof(VkImage));
    if (b->images == NULL) return false;
    if (b->vkGetSwapchainImagesKHR(b->device, b->swapchain, &b->image_count, b->images) != VK_SUCCESS) return false;

    memset(&cpci, 0, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = b->queue_family;
    if (b->vkCreateCommandPool(b->device, &cpci, NULL, &b->cmd_pool) != VK_SUCCESS) return false;

    memset(&cbai, 0, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = b->cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;
    if (b->vkAllocateCommandBuffers(b->device, &cbai, &b->cmd) != VK_SUCCESS) return false;

    memset(&semci, 0, sizeof(semci));
    semci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (b->vkCreateSemaphore(b->device, &semci, NULL, &b->img_avail) != VK_SUCCESS ||
        b->vkCreateSemaphore(b->device, &semci, NULL, &b->render_done) != VK_SUCCESS) {
        return false;
    }

    memset(&fci, 0, sizeof(fci));
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (b->vkCreateFence(b->device, &fci, NULL, &b->in_flight) != VK_SUCCESS) return false;

    b->st.t_swapchain = mono_now_ns();
    return true;
}

static bool render_frame(LinuxBaseline *b)
{
    uint32_t img_idx = 0u;
    VkResult vr;
    VkCommandBufferBeginInfo bi;
    VkImageSubresourceRange range;
    VkImageMemoryBarrier to_clear;
    VkImageMemoryBarrier to_present;
    VkClearColorValue clear_val;
    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si;
    VkPresentInfoKHR pi;

    if (b->vkWaitForFences(b->device, 1u, &b->in_flight, VK_TRUE, UINT64_MAX) != VK_SUCCESS) return false;
    if (b->vkResetFences(b->device, 1u, &b->in_flight) != VK_SUCCESS) return false;

    vr = b->vkAcquireNextImageKHR(b->device, b->swapchain, UINT64_MAX, b->img_avail, VK_NULL_HANDLE, &img_idx);
    if (vr != VK_SUCCESS && vr != VK_SUBOPTIMAL_KHR) return false;

    b->vkResetCommandBuffer(b->cmd, 0u);
    memset(&bi, 0, sizeof(bi));
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (b->vkBeginCommandBuffer(b->cmd, &bi) != VK_SUCCESS) return false;

    range.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    range.baseMipLevel = 0u;
    range.levelCount = 1u;
    range.baseArrayLayer = 0u;
    range.layerCount = 1u;

    memset(&to_clear, 0, sizeof(to_clear));
    to_clear.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_clear.srcAccessMask = 0u;
    to_clear.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_clear.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    to_clear.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_clear.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_clear.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_clear.image = b->images[img_idx];
    to_clear.subresourceRange = range;
    b->vkCmdPipelineBarrier(b->cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            0u, 0u, NULL, 0u, NULL, 1u, &to_clear);

    clear_val.float32[0] = 0.0745f;
    clear_val.float32[1] = 0.0941f;
    clear_val.float32[2] = 0.1255f;
    clear_val.float32[3] = 1.0f;
    b->vkCmdClearColorImage(b->cmd, b->images[img_idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                            &clear_val, 1u, &range);

    memset(&to_present, 0, sizeof(to_present));
    to_present.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_present.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    to_present.dstAccessMask = 0u;
    to_present.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_present.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_present.image = b->images[img_idx];
    to_present.subresourceRange = range;
    b->vkCmdPipelineBarrier(b->cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                            0u, 0u, NULL, 0u, NULL, 1u, &to_present);

    if (b->vkEndCommandBuffer(b->cmd) != VK_SUCCESS) return false;

    memset(&si, 0, sizeof(si));
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1u;
    si.pWaitSemaphores = &b->img_avail;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1u;
    si.pCommandBuffers = &b->cmd;
    si.signalSemaphoreCount = 1u;
    si.pSignalSemaphores = &b->render_done;
    if (b->vkQueueSubmit(b->queue, 1u, &si, b->in_flight) != VK_SUCCESS) return false;

    memset(&pi, 0, sizeof(pi));
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1u;
    pi.pWaitSemaphores = &b->render_done;
    pi.swapchainCount = 1u;
    pi.pSwapchains = &b->swapchain;
    pi.pImageIndices = &img_idx;
    vr = b->vkQueuePresentKHR(b->queue, &pi);
    if (vr != VK_SUCCESS && vr != VK_SUBOPTIMAL_KHR) return false;

    if (++b->frames == 1u) {
        b->st.t_present = mono_now_ns();
        if (b->st.enabled) {
            double win_ms = (double)(b->st.t_window - b->st.t_main) * 1e-6;
            double dev_ms = (double)(b->st.t_gpu_device - b->st.t_window) * 1e-6;
            double sc_ms = (double)(b->st.t_swapchain - b->st.t_gpu_device) * 1e-6;
            double pres_ms = (double)(b->st.t_present - b->st.t_swapchain) * 1e-6;
            double main_to_pres_ms = (double)(b->st.t_present - b->st.t_main) * 1e-6;
            printf("startup_timings: proc_to_main_ms=-1.000 platform_init_ms=0.000 gpu_device_ms=%.3f "
                   "app_setup_ms=0.000 window_create_ms=%.3f swapchain_create_ms=%.3f "
                   "first_present_ms=%.3f main_to_present_ms=%.3f total_ms=-1.000\n",
                   dev_ms, win_ms, sc_ms, pres_ms, main_to_pres_ms);
        }
        printf("baseline: first frame presented\n");
        fflush(stdout);
    }
    return true;
}

static void pump_events(LinuxBaseline *b)
{
    if (b->use_wayland) {
#if defined(LNV_BASELINE_HAS_WAYLAND)
        if (b->wl.display != NULL) {
            wl_display_dispatch_pending(b->wl.display);
            wl_display_flush(b->wl.display);
#if defined(LNV_BASELINE_HAS_XDG_SHELL)
            if (b->wl.close_requested) b->quit = true;
#endif
        }
#endif
    } else {
#if defined(LNV_BASELINE_HAS_X11)
        while (b->xdisplay != NULL && XPending(b->xdisplay) > 0) {
            XEvent ev;
            XNextEvent(b->xdisplay, &ev);
            if (ev.type == ClientMessage && (Atom)ev.xclient.data.l[0] == b->wm_delete) {
                b->quit = true;
            }
        }
#endif
    }
}

static void cleanup(LinuxBaseline *b)
{
    if (b->device != VK_NULL_HANDLE) {
        b->vkDeviceWaitIdle(b->device);
        if (b->in_flight != VK_NULL_HANDLE) b->vkDestroyFence(b->device, b->in_flight, NULL);
        if (b->render_done != VK_NULL_HANDLE) b->vkDestroySemaphore(b->device, b->render_done, NULL);
        if (b->img_avail != VK_NULL_HANDLE) b->vkDestroySemaphore(b->device, b->img_avail, NULL);
        if (b->cmd_pool != VK_NULL_HANDLE) b->vkDestroyCommandPool(b->device, b->cmd_pool, NULL);
        if (b->swapchain != VK_NULL_HANDLE) b->vkDestroySwapchainKHR(b->device, b->swapchain, NULL);
        b->vkDestroyDevice(b->device, NULL);
    }
    free(b->images);
    if (b->instance != VK_NULL_HANDLE) {
        if (b->surface != VK_NULL_HANDLE) b->vkDestroySurfaceKHR(b->instance, b->surface, NULL);
        b->vkDestroyInstance(b->instance, NULL);
    }
    if (b->vk_lib != NULL) dlclose(b->vk_lib);

#if defined(LNV_BASELINE_HAS_WAYLAND)
#if defined(LNV_BASELINE_HAS_XDG_SHELL)
    if (b->wl.xdg_toplevel != NULL) xdg_toplevel_destroy(b->wl.xdg_toplevel);
    if (b->wl.xdg_surface != NULL) xdg_surface_destroy(b->wl.xdg_surface);
    if (b->wl.wm_base != NULL) xdg_wm_base_destroy(b->wl.wm_base);
#endif
    if (b->wl.surface != NULL) wl_surface_destroy(b->wl.surface);
    if (b->wl.compositor != NULL) wl_compositor_destroy(b->wl.compositor);
    if (b->wl.registry != NULL) wl_registry_destroy(b->wl.registry);
    if (b->wl.display != NULL) wl_display_disconnect(b->wl.display);
#endif
#if defined(LNV_BASELINE_HAS_X11)
    if (b->xdisplay != NULL) {
        if (b->xwindow != 0) XDestroyWindow(b->xdisplay, b->xwindow);
        XCloseDisplay(b->xdisplay);
    }
#endif
}

int main(int argc, char **argv)
{
    LinuxBaseline b;
    unsigned long long max_frames = 0u;
    double seconds = 0.0;
    bool software = false;
    int arg, code = 0;

    memset(&b, 0, sizeof(b));
    b.display_fd = -1;
    b.st.t_main = mono_now_ns();

    for (arg = 1; arg < argc; ++arg) {
        if (strcmp(argv[arg], "--software") == 0) software = true;
        else if (strcmp(argv[arg], "--startup-timings") == 0) b.st.enabled = true;
        else if (strcmp(argv[arg], "--frames") == 0 && arg + 1 < argc) max_frames = strtoull(argv[++arg], NULL, 10);
        else if (strcmp(argv[arg], "--seconds") == 0 && arg + 1 < argc) seconds = strtod(argv[++arg], NULL);
        else {
            fprintf(stderr, "usage: baseline-linux [--frames N | --seconds N] [--software] [--startup-timings]\n");
            return 2;
        }
    }

    if (!create_window(&b)) {
        fprintf(stderr, "baseline-linux: could not open X11/Wayland display\n");
        cleanup(&b);
        return 1;
    }
    b.st.t_window = mono_now_ns();

    if (!create_vulkan(&b, software)) {
        fprintf(stderr, "baseline-linux: could not create Vulkan device/swapchain\n");
        cleanup(&b);
        return 1;
    }

    if (!render_frame(&b)) {
        code = 1;
    } else if (seconds > 0.0) {
        /* Idle on-demand mode for B-MEM / B-IDLE: sleep in poll() until duration expires. */
        int64_t deadline = mono_now_ns() + (int64_t)(seconds * 1e9);
        while (!b.quit) {
            int64_t rem_ns = deadline - mono_now_ns();
            int timeout_ms;
            struct pollfd pfd;
            if (rem_ns <= 0) break;
            timeout_ms = (int)(rem_ns / 1000000LL);
            if (timeout_ms < 1) timeout_ms = 1;
            pfd.fd = b.display_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (b.use_wayland) {
#if defined(LNV_BASELINE_HAS_WAYLAND)
                while (wl_display_prepare_read(b.wl.display) != 0) {
                    wl_display_dispatch_pending(b.wl.display);
                }
                wl_display_flush(b.wl.display);
                if (poll(&pfd, 1u, timeout_ms) > 0 && (pfd.revents & POLLIN) != 0) {
                    (void)wl_display_read_events(b.wl.display);
                    wl_display_dispatch_pending(b.wl.display);
                } else {
                    wl_display_cancel_read(b.wl.display);
                }
#endif
            } else if (pfd.fd >= 0) {
                (void)poll(&pfd, 1u, timeout_ms);
                pump_events(&b);
            } else {
                struct timespec ts;
                ts.tv_sec = rem_ns / 1000000000LL;
                ts.tv_nsec = rem_ns % 1000000000LL;
                (void)nanosleep(&ts, NULL);
            }
        }
    } else {
        while (!b.quit && (max_frames == 0u || b.frames < max_frames)) {
            pump_events(&b);
            if (b.quit) break;
            if (!render_frame(&b)) {
                code = 1;
                break;
            }
        }
    }

    printf("baseline: %llu frames\n", b.frames);
    fflush(stdout);
    cleanup(&b);
    return code;
}
