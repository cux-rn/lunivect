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
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_MAILBOX)) == 0);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_IMMEDIATE)) != 0);

    @autoreleasepool {
        NSWindow *win = mtl_test_window(128, 128);
        NSView *view;
        NSView *orphan_view;
        CAMetalLayer *explicit_layer;
        CGFloat want_scale;
        int i;
        LNV_REQUIRE(win != nil);
        view = [win contentView];
        LNV_REQUIRE(view != nil);
        want_scale = [win backingScaleFactor];
        if (want_scale <= 0.0) want_scale = 1.0;

        /* Error cases: wrong surface kind, unsupported format (RGBA8), and unsupported MAILBOX mode. */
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

        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_MAILBOX;
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(sc == NULL);

        /* Path 1: NSView only (surface.layer == NULL): backend creates and attaches CAMetalLayer
         * with contentsScale from view.window.backingScaleFactor. */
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
        LNV_CHECK(((CAMetalLayer *)view.layer).contentsScale == want_scale);
        for (i = 0; i < 4; ++i) {
            mtl_draw_present_frame(f.dev, sc, 0.2f * (float)i, 0.4f, 0.6f);
        }

        /* Resize refreshes contentsScale on self-created layer; 0x0 minimized (acquire -> BUSY, wait -> OK). */
        ((CAMetalLayer *)view.layer).contentsScale = 3.5;
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 160, 100));
        LNV_CHECK(((CAMetalLayer *)view.layer).contentsScale == want_scale);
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

        /* Windowless NSView falls back to contentsScale == 1.0. */
        orphan_view = [[NSView alloc] initWithFrame:NSMakeRect(0.0, 0.0, 64.0, 64.0)];
        LNV_REQUIRE(orphan_view != nil);
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;
        sd.surface.window = orphan_view;
        sd.width = 64;
        sd.height = 64;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        LNV_CHECK([orphan_view.layer isKindOfClass:[CAMetalLayer class]]);
        LNV_CHECK(((CAMetalLayer *)orphan_view.layer).contentsScale == 1.0);
        lnv_gpu_swapchain_destroy(sc);
        sc = NULL;
        LNV_TEST_RELEASE(orphan_view);

        /* Path 2: explicit CAMetalLayer (SDL3 path) + IMMEDIATE + BGRA8_UNORM_SRGB.
         * Caller owns contentsScale on an explicit layer; backend must not overwrite it. */
        explicit_layer = [[CAMetalLayer alloc] init];
        LNV_REQUIRE(explicit_layer != nil);
        explicit_layer.contentsScale = 2.0;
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
        LNV_CHECK(explicit_layer.contentsScale == 2.0);
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 144, 144));
        LNV_CHECK(explicit_layer.contentsScale == 2.0);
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

typedef struct MtlOffThreadArgs_ {
    void *view;
    void *layer;
    LnvResult dev_res;
    LnvResult nsview_res;
    LnvResult layer_res;
    bool nsview_sc_null;
    bool has_layer_hint;
} MtlOffThreadArgs_;

static void mtl_off_thread_fn_(void *user)
{
    MtlOffThreadArgs_ *a = (MtlOffThreadArgs_ *)user;
    @autoreleasepool {
        LnvContextDesc cd;
        LnvContext *ctx = NULL;
        LnvGpuDeviceDesc dd;
        LnvGpuDevice *dev = NULL;
        LnvGpuSwapchainDesc sd;
        LnvGpuSwapchain *sc = NULL;
        const char *err;
        memset(&cd, 0, sizeof(cd));
        cd.size = (uint32_t)sizeof(cd);
        a->dev_res = lnv_context_create(&cd, &ctx);
        if (a->dev_res != LNV_OK) return;
        memset(&dd, 0, sizeof(dd));
        dd.size = (uint32_t)sizeof(dd);
        dd.backend = LNV_GPU_BACKEND_METAL;
        dd.flags = LNV_GPU_DEVICE_DEBUG;
        a->dev_res = lnv_gpu_device_create(ctx, &dd, &dev);
        if (a->dev_res != LNV_OK) {
            lnv_context_destroy(ctx);
            return;
        }
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;
        sd.surface.window = a->view;
        sd.width = 128;
        sd.height = 128;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        a->nsview_res = lnv_gpu_swapchain_create(dev, &sd, &sc);
        a->nsview_sc_null = (sc == NULL);
        err = lnv_context_last_error(ctx);
        a->has_layer_hint = (err != NULL && strstr(err, "surface.layer") != NULL);
        if (sc != NULL) {
            lnv_gpu_swapchain_destroy(sc);
            sc = NULL;
        }
        /* Passing surface.layer directly is permitted off the main thread. */
        sd.surface.layer = a->layer;
        a->layer_res = lnv_gpu_swapchain_create(dev, &sd, &sc);
        if (sc != NULL) {
            lnv_gpu_swapchain_destroy(sc);
            sc = NULL;
        }
        lnv_gpu_device_destroy(dev);
        lnv_context_destroy(ctx);
    }
}

static void test_metal_swapchain_off_main_thread(void)
{
    @autoreleasepool {
        NSWindow *win = mtl_test_window(128, 128);
        NSView *view;
        CAMetalLayer *layer;
        MtlOffThreadArgs_ args;
        LnvThread *th = NULL;
        LNV_REQUIRE(win != nil);
        view = [win contentView];
        LNV_REQUIRE(view != nil);
        layer = [[CAMetalLayer alloc] init];
        LNV_REQUIRE(layer != nil);

        memset(&args, 0, sizeof(args));
        args.view = view;
        args.layer = layer;
        LNV_REQUIRE(lnv_thread_create(NULL, mtl_off_thread_fn_, &args, "mtl-offmain", &th) == LNV_OK);
        lnv_thread_join(th);

        LNV_CHECK_OK(args.dev_res);
        LNV_CHECK_EQ_INT(args.nsview_res, LNV_ERR_PRECONDITION);
        LNV_CHECK(args.nsview_sc_null);
        LNV_CHECK(args.has_layer_hint);
        LNV_CHECK_OK(args.layer_res);

        [win close];
        LNV_TEST_RELEASE(layer);
        LNV_TEST_RELEASE(win);
    }
}

LNV_TEST_SUITE(gpu_metal) = {
    {"gpu.metal.swapchain", test_metal_swapchain},
    {"gpu.metal.swapchain_off_main_thread", test_metal_swapchain_off_main_thread},
};
LNV_TEST_SUITE_COUNT(gpu_metal);
