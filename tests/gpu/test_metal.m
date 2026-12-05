/*
 * Tests: Metal backend specifics (T2-MTL-01, ADR-0012): Cocoa swapchain (NSView + CAMetalLayer),
 * frame pacing (swapchain_wait), resize / 0x0 minimized, error handling, and device loss recovery.
 * SPDX-License-Identifier: MIT
 */
#include "render_fx.h"

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <QuartzCore/CAMetalLayer.h>

#include <stdio.h>
#include <string.h>

#define LNV_TEST_RELEASE(o) \
    do {                    \
        if ((o) != nil) {   \
            [(o) release];  \
            (o) = nil;      \
        }                   \
    } while (0)

static NSWindow *mtl_test_window(uint32_t w, uint32_t h)
{
    NSApplication *app = [NSApplication sharedApplication];
    NSWindow *win;
    [app setActivationPolicy:NSApplicationActivationPolicyProhibited];
    win = [[NSWindow alloc] initWithContentRect:NSMakeRect(0.0, 0.0, (CGFloat)w, (CGFloat)h)
                                      styleMask:NSWindowStyleMaskBorderless
                                        backing:NSBackingStoreBuffered
                                          defer:NO];
    if (win != nil) [win setReleasedWhenClosed:NO];
    return win;
}

static void mtl_draw_present_frame(LnvGpuDevice *dev, LnvGpuSwapchain *sc, float r, float g, float b)
{
    LnvGpuTexture back = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));   /* slot already ready: returns at once */
    LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = back;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[0] = r;
    att.clear[1] = g;
    att.clear[2] = b;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
}

static void test_metal_swapchain(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    lnv_gpu_device_caps(f.dev, &caps);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO)) != 0);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_IMMEDIATE)) != 0);

    @autoreleasepool {
        NSWindow *win = mtl_test_window(128, 128);
        NSView *view;
        CAMetalLayer *explicit_layer;
        int i;
        LNV_REQUIRE(win != nil);
        view = [win contentView];
        LNV_REQUIRE(view != nil);

        /* Error cases: wrong surface kind and unsupported CAMetalLayer pixel format (RGBA8). */
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_WIN32;
        sd.surface.window = view;
        sd.width = 128;
        sd.height = 128;
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(sc == NULL);

        sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;
        sd.format = LNV_GPU_FORMAT_RGBA8_UNORM;
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(sc == NULL);

        /* Path 1: NSView only (surface.layer == NULL): backend creates and attaches CAMetalLayer. */
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;
        sd.surface.window = view;
        sd.width = 128;
        sd.height = 128;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        sd.debug_name = "metal-nsview";
        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        LNV_CHECK([view.layer isKindOfClass:[CAMetalLayer class]]);
        for (i = 0; i < 4; ++i) {
            mtl_draw_present_frame(f.dev, sc, 0.2f * (float)i, 0.4f, 0.6f);
        }

        /* Resize, 0x0 minimized (acquire -> BUSY, wait -> OK), resize back. */
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 160, 100));
        mtl_draw_present_frame(f.dev, sc, 0.1f, 0.8f, 0.3f);

        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 0));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_BUSY);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 96, 96));
        mtl_draw_present_frame(f.dev, sc, 0.8f, 0.2f, 0.2f);

        /* Device loss + recovery with a live swapchain. */
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_simulate_loss(f.dev));
        LNV_CHECK_OK(lnv_gpu_device_recover(f.dev));
        mtl_draw_present_frame(f.dev, sc, 0.3f, 0.7f, 0.9f);

        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        lnv_gpu_swapchain_destroy(sc);
        sc = NULL;

        /* Path 2: explicit CAMetalLayer (SDL3 path) + IMMEDIATE present mode + BGRA8_UNORM_SRGB. */
        explicit_layer = [[CAMetalLayer alloc] init];
        LNV_REQUIRE(explicit_layer != nil);
        [view setWantsLayer:YES];
        [view setLayer:explicit_layer];
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;
        sd.surface.window = view;
        sd.surface.layer = explicit_layer;
        sd.width = 128;
        sd.height = 128;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
        sd.present_mode = LNV_GPU_PRESENT_IMMEDIATE;
        sd.debug_name = "metal-layer";
        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        for (i = 0; i < 3; ++i) {
            mtl_draw_present_frame(f.dev, sc, 0.5f, 0.2f * (float)i, 0.8f);
        }
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        lnv_gpu_swapchain_destroy(sc);
        /* Host-owned layer must stay attached until the host detaches it. */
        LNV_CHECK(view.layer == explicit_layer);
        [view setLayer:nil];
        [win close];
        LNV_TEST_RELEASE(explicit_layer);
        LNV_TEST_RELEASE(win);
    }

    render_fx_destroy(&f, __LINE__);
}

LNV_TEST_SUITE(gpu_metal) = {
    {"gpu.metal.swapchain", test_metal_swapchain},
};
LNV_TEST_SUITE_COUNT(gpu_metal);
