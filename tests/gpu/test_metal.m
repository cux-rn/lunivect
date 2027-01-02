/*
 * Tests: Metal backend specifics (T2-MTL-01, ADR-0012, RFC-0006): Cocoa swapchain (NSView +
 * CAMetalLayer), frame pacing, off-main-thread check, native access, Embedded mode (import_metal,
 * set_command_buffer, texture_import_metal, zero-alloc steady state, restore_metal, and errors).
 * SPDX-License-Identifier: MIT
 */
#include "render_fx.h"
#include "lunivect/core/time.h"
#include "lunivect/gpu_metal.h"

#include <TargetConditionals.h>
#if TARGET_OS_OSX
#  import <AppKit/AppKit.h>
#  define MTL_TEST_SURFACE LNV_NATIVE_SURFACE_COCOA
#else
#  import <UIKit/UIKit.h>
#  define MTL_TEST_SURFACE LNV_NATIVE_SURFACE_UIKIT
#endif
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#import <CoreGraphics/CoreGraphics.h>
#import <QuartzCore/CAMetalLayer.h>

#include <stdio.h>
#include <string.h>

/* In the simulator every device is taken: what it says of itself is less than it can do. */
#if defined(TARGET_OS_SIMULATOR) && TARGET_OS_SIMULATOR
#  define LNV_TEST_ANY_DEVICE 1
#else
#  define LNV_TEST_ANY_DEVICE 0
#endif

/* Minimal proxies to deterministically test unsupported GPU family and foreign-device textures
 * on single-GPU macOS CI runners. */
@interface LnvTestUnsupportedDevice_ : NSProxy {
    id<MTLDevice> inner_;
}
- (instancetype)initWithDevice:(id<MTLDevice>)dev;
@end

@implementation LnvTestUnsupportedDevice_
- (instancetype)initWithDevice:(id<MTLDevice>)dev
{
    inner_ = [dev retain];
    return self;
}
- (void)dealloc
{
    [inner_ release];
    [super dealloc];
}
- (BOOL)conformsToProtocol:(Protocol *)p
{
    return p == @protocol(MTLDevice) || [inner_ conformsToProtocol:p];
}
- (BOOL)supportsFamily:(MTLGPUFamily)gpuFamily
{
    LNV_UNUSED(gpuFamily);
    return NO;
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    return [(NSObject *)inner_ methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)inv
{
    [inv invokeWithTarget:inner_];
}
@end

@interface LnvTestForeignTexture_ : NSProxy {
    id<MTLTexture> inner_;
    id other_dev_;
}
- (instancetype)initWithTexture:(id<MTLTexture>)tex otherDevice:(id)other;
@end

@implementation LnvTestForeignTexture_
- (instancetype)initWithTexture:(id<MTLTexture>)tex otherDevice:(id)other
{
    inner_ = [tex retain];
    other_dev_ = [other retain];
    return self;
}
- (void)dealloc
{
    [other_dev_ release];
    [inner_ release];
    [super dealloc];
}
- (BOOL)conformsToProtocol:(Protocol *)p
{
    return p == @protocol(MTLTexture) || [inner_ conformsToProtocol:p];
}
- (id<MTLDevice>)device
{
    return (id<MTLDevice>)other_dev_;
}
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    return [(NSObject *)inner_ methodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)inv
{
    [inv invokeWithTarget:inner_];
}
@end

#define LNV_TEST_RELEASE(o) \
    do {                    \
        if ((o) != nil) {   \
            [(o) release];  \
            (o) = nil;      \
        }                   \
    } while (0)

#if TARGET_OS_OSX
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
#else
/* What the view of an app looks like to the backend. */
@interface LnvTestMetalView_ : UIView
@end
@implementation LnvTestMetalView_
+ (Class)layerClass
{
    return [CAMetalLayer class];
}
@end
#endif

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
    rp = lnv_gpu_render_pass_desc_default();
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(dev));
}

#if TARGET_OS_OSX
/* A loop like that of LnvApp: how many frames a second it gets out, and how long after its input a frame is seen, with `drawables` pictures in
 * the layer. Written down and not judged, as it depends on the display; a machine without one says nothing. */
static void mtl_measure_pace(LnvGpuDevice *dev, LnvGpuSwapchain *sc, CAMetalLayer *layer, NSUInteger drawables)
{
    enum { FRAMES = 120 };
    const uint64_t first = lnv_gpu_swapchain_present_count(sc) + 1u;
    int64_t taken[FRAMES], from = 0, until = 0, lag = 0;
    uint32_t i, k, n, seen = 0u;
    LnvGpuPresentFeedback fb[16];
    layer.maximumDrawableCount = drawables;
    LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, true));
    for (i = 0u; i < (uint32_t)FRAMES + 10u; ++i) {
        if (i < (uint32_t)FRAMES) {
            LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
            taken[i] = lnv_time_now_ns();
            mtl_draw_present_frame(dev, sc, (float)(i % 2u), 0.4f, 0.6f);
        } else {
            lnv_sleep_ns(20 * LNV_NS_PER_MS);              /* the last ones are still on their way */
        }
        n = lnv_gpu_swapchain_poll_present_feedback(sc, fb, 16u);
        for (k = 0u; k < n; ++k) {
            const uint64_t which = fb[k].present - first;
            if ((fb[k].flags & LNV_GPU_PRESENT_FEEDBACK_DROPPED) != 0u || fb[k].display_ns <= 0 || which >= (uint64_t)FRAMES || which < 20u) continue;
            if (seen == 0u) from = fb[k].display_ns;
            until = fb[k].display_ns;
            lag += fb[k].display_ns - taken[which];
            seen++;
        }
    }
    LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, false));
    printf("  [metal-pace] drawables=%u seen=%u fps=%.1f input_to_seen=%.2fms\n", (unsigned)drawables, seen,
           seen > 1u && until > from ? (double)(seen - 1u) * 1e9 / (double)(until - from) : 0.0, seen > 0u ? (double)lag / seen / 1e6 : 0.0);
}

static void test_metal_swapchain(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK((caps.features & (LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
                                LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE)) ==
              (LNV_GPU_FEATURE_INDEPENDENT_BLEND | LNV_GPU_FEATURE_DRAW_BASE_VERTEX |
               LNV_GPU_FEATURE_ANISOTROPY | LNV_GPU_FEATURE_DEPTH_CLIP_ZERO_TO_ONE));
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_BGRA8_UNORM) &
               (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET |
                LNV_GPU_FORMAT_FEATURE_BLENDABLE | LNV_GPU_FORMAT_FEATURE_SWAPCHAIN)) ==
              (LNV_GPU_FORMAT_FEATURE_SAMPLED | LNV_GPU_FORMAT_FEATURE_RENDER_TARGET |
               LNV_GPU_FORMAT_FEATURE_BLENDABLE | LNV_GPU_FORMAT_FEATURE_SWAPCHAIN));
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_RGBA8_UNORM) & LNV_GPU_FORMAT_FEATURE_SWAPCHAIN) == 0u);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_FIFO)) != 0);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_MAILBOX)) == 0);
    LNV_CHECK((caps.present_modes & (1u << LNV_GPU_PRESENT_IMMEDIATE)) != 0);
    LNV_CHECK(caps.present_wait);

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
        LNV_CHECK(((CAMetalLayer *)view.layer).maximumDrawableCount == 3u);   /* with two every other frame has to wait (KI-2271) */
        {
            uint32_t fb_polls = 0u, fb_valid = 0u, fb_dropped = 0u, k;
            LnvGpuPresentFeedback fbs[16];
            uint32_t nfb;
            LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, true));
            for (i = 0; i < 6; ++i) {
                mtl_draw_present_frame(f.dev, sc, 0.15f * (float)i, 0.4f, 0.6f);
                lnv_sleep_ns(20 * LNV_NS_PER_MS);
                nfb = lnv_gpu_swapchain_poll_present_feedback(sc, fbs, 16u);
                fb_polls += nfb;
                for (k = 0u; k < nfb; ++k) {
                    if ((fbs[k].flags & LNV_GPU_PRESENT_FEEDBACK_DROPPED) != 0u) fb_dropped++;
                    else if (fbs[k].display_ns >= 0) fb_valid++;
                }
            }
            lnv_sleep_ns(60 * LNV_NS_PER_MS);
            nfb = lnv_gpu_swapchain_poll_present_feedback(sc, fbs, 16u);
            fb_polls += nfb;
            for (k = 0u; k < nfb; ++k) {
                if ((fbs[k].flags & LNV_GPU_PRESENT_FEEDBACK_DROPPED) != 0u) fb_dropped++;
                else if (fbs[k].display_ns >= 0) fb_valid++;
            }
            printf("  [metal-fb] present_count=%llu polls=%u valid=%u dropped=%u\n",
                   (unsigned long long)lnv_gpu_swapchain_present_count(sc), fb_polls, fb_valid, fb_dropped);
            LNV_CHECK_OK(lnv_gpu_swapchain_set_present_feedback(sc, false));
        }
        {
            CAMetalLayer *layer = (CAMetalLayer *)view.layer;
            const NSUInteger own = layer.maximumDrawableCount;
            [win orderFrontRegardless];
            mtl_measure_pace(f.dev, sc, layer, 2u);
            mtl_measure_pace(f.dev, sc, layer, 3u);
            layer.maximumDrawableCount = own;
            [win orderOut:nil];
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
#else
/* The view of an app, a layer alone, and what is neither. */
static void test_metal_swapchain(void)
{
    RenderFx f;
    LnvGpuCaps caps;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture back = {0};
    int i;

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    caps = lnv_gpu_caps_init();
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK_EQ_U64(caps.present_modes, 1u << LNV_GPU_PRESENT_FIFO);
    LNV_CHECK((lnv_gpu_device_format_features(f.dev, LNV_GPU_FORMAT_BGRA8_UNORM) & LNV_GPU_FORMAT_FEATURE_SWAPCHAIN) != 0u);

    @autoreleasepool {
        const CGRect frame = CGRectMake(0.0, 0.0, 64.0, 64.0);
        UIView *view = [[LnvTestMetalView_ alloc] initWithFrame:frame];
        UIView *plain = [[UIView alloc] initWithFrame:frame];
        CAMetalLayer *layer = [[CAMetalLayer alloc] init];
        LNV_REQUIRE(view != nil && plain != nil && layer != nil);

        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = LNV_NATIVE_SURFACE_COCOA;
        sd.surface.window = view;
        sd.width = 128;
        sd.height = 128;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        sd.debug_name = "metal-uiview";
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
        sd.surface.kind = LNV_NATIVE_SURFACE_UIKIT;
        sd.surface.window = plain;                 /* its layer cannot be changed */
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_INVALID_ARGUMENT);
        sd.surface.window = layer;                 /* no view */
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(sc == NULL);

        sd.surface.window = view;
        view.layer.contentsScale = 3.0;            /* is the business of the view */
        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        LNV_CHECK(((CAMetalLayer *)view.layer).maximumDrawableCount == 3u);   /* with two every other frame has to wait (KI-2271) */
        for (i = 0; i < 4; ++i) mtl_draw_present_frame(f.dev, sc, 0.2f * (float)i, 0.4f, 0.6f);
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 160, 100));
        LNV_CHECK(view.layer.contentsScale == 3.0);
        mtl_draw_present_frame(f.dev, sc, 0.1f, 0.8f, 0.3f);
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_acquire(sc, &back), LNV_ERR_BUSY);
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        lnv_gpu_swapchain_destroy(sc);
        sc = NULL;

        sd.surface.layer = layer;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM_SRGB;
        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        for (i = 0; i < 3; ++i) mtl_draw_present_frame(f.dev, sc, 0.5f, 0.2f * (float)i, 0.8f);
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        lnv_gpu_swapchain_destroy(sc);
        LNV_TEST_RELEASE(layer);
        LNV_TEST_RELEASE(plain);
        LNV_TEST_RELEASE(view);
    }

    render_fx_destroy(&f, __LINE__);
}
#endif

/* ==== Colour spaces (RFC-0055) ================================================================ */

static bool mtl_layer_is_(CAMetalLayer *layer, CFStringRef space, MTLPixelFormat format, BOOL bright)
{
    CFStringRef name = layer.colorspace != NULL ? CGColorSpaceCopyName(layer.colorspace) : NULL;
    bool ok = name != NULL && CFEqual(name, space) && layer.pixelFormat == format && layer.maximumDrawableCount == 3u;
    if (@available(macOS 10.15, iOS 16.0, *)) ok = ok && layer.wantsExtendedDynamicRangeContent == bright;
    if (name != NULL) CFRelease(name);
    return ok;
}

/* The picture that a swapchain gives has this format, and is shown; what is changed at the layer for the first of them is back after it. */
static void mtl_color_frames_(LnvGpuDevice *dev, LnvGpuSwapchain *sc, CAMetalLayer *layer, LnvGpuFormat format, float light)
{
    int i;
    for (i = 0; i < 3; ++i) {
        const uint64_t before = lnv_gpu_swapchain_present_count(sc);
        mtl_draw_present_frame(dev, sc, light, 0.5f * light, 0.0f);
        LNV_CHECK_EQ_U64(lnv_gpu_swapchain_present_count(sc), before + 1u);
        LNV_CHECK(!layer.presentsWithTransaction);
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_format(sc), format);
    }
}

static void test_metal_color_space(void)
{
    const uint32_t srgb = 1u << LNV_GPU_COLOR_SPACE_SRGB, p3 = 1u << LNV_GPU_COLOR_SPACE_DISPLAY_P3, linear = 1u << LNV_GPU_COLOR_SPACE_SCRGB_LINEAR;
    RenderFx f;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LnvNativeSurface other;
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK((caps.features & LNV_GPU_FEAT_WIDE_SWAPCHAIN) != 0u);
    if (@available(macOS 10.15, iOS 16.0, *)) LNV_CHECK(caps.hdr_output);
    else LNV_CHECK(!caps.hdr_output);
    @autoreleasepool {
        LnvGpuSwapchainDesc sd;
        LnvGpuSwapchain *sc = NULL;
        CAMetalLayer *layer = [[CAMetalLayer alloc] init];
#if TARGET_OS_OSX
        NSWindow *win = mtl_test_window(128, 128);
        LNV_REQUIRE(win != nil);
        [win.contentView setWantsLayer:YES];
        [win.contentView setLayer:layer];
#endif
        LNV_REQUIRE(layer != nil);
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = MTL_TEST_SURFACE;
#if TARGET_OS_OSX
        sd.surface.window = win.contentView;
#else
        sd.surface.window = layer;                 /* not looked at: there is a layer */
#endif
        sd.surface.layer = layer;
        sd.width = sd.height = 64;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        sd.debug_name = "metal-color";
        LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(f.dev, &sd.surface), srgb | p3 | (caps.hdr_output ? linear : 0u));
        other = sd.surface;
        other.kind = LNV_NATIVE_SURFACE_WIN32;
        LNV_CHECK_EQ_U64(lnv_gpu_surface_color_spaces(f.dev, &other), srgb);

        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceSRGB, MTLPixelFormatBGRA8Unorm, NO));
        mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_BGRA8_UNORM, 1.0f);

        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_DISPLAY_P3));
        LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceDisplayP3, MTLPixelFormatBGRA8Unorm, NO));
        LNV_CHECK(layer.presentsWithTransaction);   /* the first picture comes with it */
        mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_BGRA8_UNORM, 1.0f);
        if (caps.hdr_output) {
            LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SCRGB_LINEAR));
            LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceExtendedLinearSRGB, MTLPixelFormatRGBA16Float, YES));
            mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_RGBA16_FLOAT, 4.0f);
            LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 96, 80));
            mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_RGBA16_FLOAT, 4.0f);
            LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceExtendedLinearSRGB, MTLPixelFormatRGBA16Float, YES));
        }
        /* What CAMetalLayer does not have is refused, and nothing is different after it. */
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_RGBA8_UNORM, LNV_GPU_COLOR_SPACE_DISPLAY_P3), LNV_ERR_UNSUPPORTED);
        if (caps.hdr_output) LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceExtendedLinearSRGB, MTLPixelFormatRGBA16Float, YES));
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB));
        LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceSRGB, MTLPixelFormatBGRA8Unorm, NO));
        mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_BGRA8_UNORM, 1.0f);

        /* KI-2412: if Platform already set presentsWithTransaction (live resize), a color-space switch must not clear it. */
        layer.presentsWithTransaction = YES;
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_DISPLAY_P3));
        mtl_draw_present_frame(f.dev, sc, 1.0f, 0.5f, 0.0f);
        LNV_CHECK(layer.presentsWithTransaction);
        layer.presentsWithTransaction = NO;
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB));
        mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_BGRA8_UNORM, 1.0f);

        /* Without a picture in between, and also while there is no size. */
        LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 0, 0));
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_DISPLAY_P3));
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        lnv_gpu_swapchain_destroy(sc);             /* the layer is as it was, for whoever has it next */
        sc = NULL;
        LNV_CHECK(!layer.presentsWithTransaction);
        LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceSRGB, MTLPixelFormatBGRA8Unorm, NO));

        /* An application that has said what its layer means is right. */
        {
            CGColorSpaceRef own = CGColorSpaceCreateWithName(kCGColorSpaceAdobeRGB1998);
            layer.colorspace = own;
            CGColorSpaceRelease(own);
        }
        LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
        LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceAdobeRGB1998, MTLPixelFormatBGRA8Unorm, NO));
        mtl_color_frames_(f.dev, sc, layer, LNV_GPU_FORMAT_BGRA8_UNORM, 1.0f);
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));
        lnv_gpu_swapchain_destroy(sc);
        LNV_CHECK(mtl_layer_is_(layer, kCGColorSpaceAdobeRGB1998, MTLPixelFormatBGRA8Unorm, NO));
#if TARGET_OS_OSX
        [win.contentView setLayer:nil];
        [win close];
        LNV_TEST_RELEASE(win);
#endif
        LNV_TEST_RELEASE(layer);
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
        sd.surface.kind = MTL_TEST_SURFACE;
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

/* Whether the system mixes what is drawn with what lies under the layer. What it looks like: tests/conformance/platform/test_window_cocoa.m. */
static void test_metal_transparent(void)
{
    RenderFx f;
    LnvGpuCaps caps = lnv_gpu_caps_init();
    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
    LNV_CHECK((caps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u);
    @autoreleasepool {
        int before, alpha;
        for (before = 0; before < 2; ++before) {
            for (alpha = 0; alpha < 2; ++alpha) {
                CAMetalLayer *layer = [[CAMetalLayer alloc] init];
                LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
                LnvGpuSwapchain *sc = NULL;
                LNV_REQUIRE(layer != nil);
                layer.opaque = before != 0;
                sd.surface.kind = MTL_TEST_SURFACE;
                sd.surface.window = layer;                 /* not looked at: there is a layer */
                sd.surface.layer = layer;
                sd.width = sd.height = 64u;
                sd.alpha_mode = alpha != 0 ? LNV_GPU_ALPHA_PREMULTIPLIED : LNV_GPU_ALPHA_OPAQUE;
                LNV_REQUIRE(lnv_gpu_swapchain_create(f.dev, &sd, &sc) == LNV_OK);
                LNV_CHECK(layer.opaque == (alpha == 0));
                LNV_CHECK_OK(lnv_gpu_swapchain_resize(sc, 80u, 80u));
                mtl_draw_present_frame(f.dev, sc, 0.5f, 0.5f, 0.5f);
                LNV_CHECK(layer.opaque == (alpha == 0));
                lnv_gpu_swapchain_destroy(sc);
                LNV_CHECK(layer.opaque == (before != 0));
                LNV_TEST_RELEASE(layer);
            }
        }
    }
    render_fx_destroy(&f, __LINE__);
}

static void test_metal_swapchain_off_main_thread(void)
{
    @autoreleasepool {
#if TARGET_OS_OSX
        NSWindow *win = mtl_test_window(128, 128);
        NSView *view = [win contentView];
#else
        UIView *view = [[LnvTestMetalView_ alloc] initWithFrame:CGRectMake(0.0, 0.0, 128.0, 128.0)];
#endif
        CAMetalLayer *layer;
        MtlOffThreadArgs_ args;
        LnvThread *th = NULL;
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

        LNV_TEST_RELEASE(layer);
#if TARGET_OS_OSX
        [win close];
        LNV_TEST_RELEASE(win);
#else
        LNV_TEST_RELEASE(view);
#endif
    }
}

/* ==== RFC-0006: Native access, Embedded mode, texture import, zero-alloc, restore ================ */

static id<MTLTexture> mtl_make_tex2d(id<MTLDevice> dev, MTLPixelFormat pf, uint32_t w, uint32_t h,
                                     MTLTextureUsage usage, MTLStorageMode storage)
{
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:pf
                                                                                  width:(NSUInteger)w
                                                                                 height:(NSUInteger)h
                                                                              mipmapped:NO];
    td.usage = usage;
    td.storageMode = storage;
    return [dev newTextureWithDescriptor:td];
}

static void test_metal_native_access(void)
{
    RenderFx f;
    LnvGpuMetalImport imp;
    LnvGpuMetalTextureImport ti;
    LnvGpuTexture imp_tex = {0};

    LNV_CHECK(lnv_gpu_metal_device(NULL) == NULL);
    LNV_CHECK(lnv_gpu_metal_command_queue(NULL) == NULL);

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));
    LNV_CHECK(lnv_gpu_metal_device(f.dev) != NULL);
    LNV_CHECK(lnv_gpu_metal_command_queue(f.dev) != NULL);

    @autoreleasepool {
        id<MTLDevice> dev = (id<MTLDevice>)lnv_gpu_metal_device(f.dev);
        id<MTLCommandQueue> q = (id<MTLCommandQueue>)lnv_gpu_metal_command_queue(f.dev);
        id<MTLCommandBuffer> cb = [q commandBuffer];
        id<MTLTexture> tex = mtl_make_tex2d(dev, MTLPixelFormatRGBA8Unorm, 16, 16,
                                            MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead,
                                            MTLStorageModePrivate);
        LNV_REQUIRE(cb != nil && tex != nil);

        /* Standalone device rejects embedded-only operations. */
        LNV_CHECK_EQ_INT(lnv_gpu_metal_set_command_buffer(f.dev, cb), LNV_ERR_INVALID_ARGUMENT);
        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = dev;
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_UNSUPPORTED);

        /* Texture import works on standalone Metal devices too (RFC-0006). */
        memset(&ti, 0, sizeof(ti));
        ti.size = (uint32_t)sizeof(ti);
        ti.texture = tex;
        ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_SAMPLED;
        ti.debug_name = "standalone-import";
        LNV_CHECK_OK(lnv_gpu_texture_import_metal(f.dev, &ti, &imp_tex));
        LNV_CHECK(imp_tex.id != 0);
        lnv_gpu_texture_destroy(f.dev, imp_tex);
        LNV_TEST_RELEASE(tex);
    }

    render_fx_destroy(&f, __LINE__);
}

static void test_metal_embed(void)
{
    RenderFx f;
    LnvGpuMetalImport imp;
    LnvGpuMetalTextureImport ti;
    LnvGpuCaps caps;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuTexture t_src = {0}, t_rt = {0};
    LnvGpuFrameInfo fi;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LnvGpuTransient vt;
    LnvGpuBindGroupEntry e[2];
    LnvGpuBindGroupDesc g;
    Params params;
    unsigned char src_px[4 * 4 * 4];
    unsigned char px[RT_SIZE * RT_SIZE * 4];
    int k;

    LNV_REQUIRE(render_fx_context(&f));

    @autoreleasepool {
        id<MTLDevice> host_dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> host_q;
        LnvTestUnsupportedDevice_ *bad_dev = nil;
        CAMetalLayer *own_layer;
        id<MTLTexture> host_src, host_rt;
        id<MTLCommandBuffer> cb1, cb2;
        LNV_REQUIRE(host_dev != nil);
        host_q = [host_dev newCommandQueue];
        LNV_REQUIRE(host_q != nil);

        /* Device import error checks. */
        memset(&imp, 0, sizeof(imp));
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev), LNV_ERR_INVALID_ARGUMENT);
        imp.size = (uint32_t)sizeof(imp);
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev), LNV_ERR_INVALID_ARGUMENT);
        imp.device = host_dev;
        imp.flags = 1u;
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev), LNV_ERR_INVALID_ARGUMENT);
        imp.flags = 0u;
        imp.device = @"not-an-mtl-device";
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev), LNV_ERR_INVALID_ARGUMENT);
#if !LNV_TEST_ANY_DEVICE
        bad_dev = [[LnvTestUnsupportedDevice_ alloc] initWithDevice:host_dev];
        imp.device = bad_dev;
        LNV_CHECK_EQ_INT(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(f.dev == NULL);
        LNV_TEST_RELEASE(bad_dev);
#else
        LNV_UNUSED(bad_dev);
#endif

        /* Valid import. */
        imp.device = host_dev;
        LNV_REQUIRE(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
        LNV_CHECK(lnv_gpu_metal_device(f.dev) == (void *)host_dev);
        LNV_CHECK(lnv_gpu_metal_command_queue(f.dev) == NULL);
        caps = lnv_gpu_caps_init();
        LNV_CHECK_OK(lnv_gpu_device_caps(f.dev, &caps));
        LNV_CHECK_EQ_U64(caps.present_modes, 0u);
        LNV_CHECK_EQ_INT(lnv_gpu_device_recover(f.dev), LNV_ERR_UNSUPPORTED);

        /* Swapchains are unsupported on imported Metal devices. */
        own_layer = [[CAMetalLayer alloc] init];
        LNV_REQUIRE(own_layer != nil);
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        sd.surface.kind = MTL_TEST_SURFACE;
        sd.surface.window = own_layer;     /* not looked at when there is a layer */
        sd.surface.layer = own_layer;
        sd.width = 64;
        sd.height = 64;
        sd.format = LNV_GPU_FORMAT_BGRA8_UNORM;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        LNV_CHECK_EQ_INT(lnv_gpu_swapchain_create(f.dev, &sd, &sc), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(sc == NULL);
        LNV_TEST_RELEASE(own_layer);

        /* set_command_buffer requires an open frame. */
        cb1 = [host_q commandBuffer];
        LNV_REQUIRE(cb1 != nil);
        LNV_CHECK_EQ_INT(lnv_gpu_metal_set_command_buffer(f.dev, cb1), LNV_ERR_PRECONDITION);

        LNV_REQUIRE(render_fx_setup(&f));

        /* Create host source texture (4x4, uploaded via Lunivect COPY_DST) and host render target (RT_SIZE). */
        host_src = mtl_make_tex2d(host_dev, MTLPixelFormatRGBA8Unorm, 4, 4,
                                  MTLTextureUsageShaderRead, MTLStorageModePrivate);
        host_rt = mtl_make_tex2d(host_dev, MTLPixelFormatRGBA8Unorm, RT_SIZE, RT_SIZE,
                                 MTLTextureUsageRenderTarget, MTLStorageModePrivate);
        LNV_REQUIRE(host_src != nil && host_rt != nil);

        memset(&ti, 0, sizeof(ti));
        ti.size = (uint32_t)sizeof(ti);
        ti.texture = host_src;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED | LNV_GPU_TEXTURE_COPY_DST;
        ti.debug_name = "host-src";
        LNV_REQUIRE(lnv_gpu_texture_import_metal(f.dev, &ti, &t_src) == LNV_OK);

        ti.texture = host_rt;
        ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        ti.debug_name = "host-rt";
        LNV_REQUIRE(lnv_gpu_texture_import_metal(f.dev, &ti, &t_rt) == LNV_OK);

        for (k = 0; k < 16; ++k) {
            src_px[k * 4 + 0] = 40;
            src_px[k * 4 + 1] = 200;
            src_px[k * 4 + 2] = 80;
            src_px[k * 4 + 3] = 255;
        }

        /* Open frame 1: submit before set_command_buffer must fail with PRECONDITION; already-committed CB -> INVALID_ARGUMENT. */
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &fi) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_gpu_metal_set_command_buffer(f.dev, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_gpu_metal_set_command_buffer(f.dev, @"not-a-cb"), LNV_ERR_INVALID_ARGUMENT);
        {
            id<MTLCommandBuffer> committed_cb = [host_q commandBuffer];
            LNV_REQUIRE(committed_cb != nil);
            [committed_cb commit];
            LNV_CHECK_EQ_INT(lnv_gpu_metal_set_command_buffer(f.dev, committed_cb), LNV_ERR_INVALID_ARGUMENT);
            [committed_cb waitUntilCompleted];
        }

        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = t_rt;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        att.clear[0] = 0.0f;
        att.clear[1] = 0.0f;
        att.clear[2] = 0.0f;
        att.clear[3] = 1.0f;
        rp = lnv_gpu_render_pass_desc_default();
        rp.color = &att;
        rp.color_count = 1;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_EQ_INT(lnv_gpu_submit(f.dev, cmd), LNV_ERR_PRECONDITION);
        LNV_CHECK(strstr(lnv_context_last_error(f.ctx), "lnv_gpu_metal_set_command_buffer") != NULL);

        /* Record pass 1 on cb1: upload host_src and draw textured quad across full host_rt (green). */
        cb1 = [host_q commandBuffer];
        LNV_REQUIRE(cb1 != nil);
        LNV_CHECK_OK(lnv_gpu_metal_set_command_buffer(f.dev, cb1));
        LNV_CHECK_OK(lnv_gpu_texture_update(f.dev, t_src, NULL, src_px, 4u * 4u));

        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
        memset(&params, 0, sizeof(params));

        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, f.tex);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &params, sizeof(params));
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
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));

        /* Mid-frame switch to cb2: draw a blue quad over the right half of host_rt, then copy to f.rb. */
        cb2 = [host_q commandBuffer];
        LNV_REQUIRE(cb2 != nil);
        LNV_CHECK_OK(lnv_gpu_metal_set_command_buffer(f.dev, cb2));

        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, 0.0f, -1.0f, 1.0f, 1.0f);
        memset(&params, 0, sizeof(params));
        params.color[2] = 1.0f;
        params.color[3] = 1.0f;

        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
        att.load = LNV_GPU_LOAD_LOAD;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_set_pipeline(cmd, f.color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &params, sizeof(params));
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, t_rt, NULL, f.rb, 0, RT_SIZE * 4u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        /* Lunivect must not commit either command buffer, and wait_idle returns BUSY until host reports. */
        LNV_CHECK(cb1.status == MTLCommandBufferStatusNotEnqueued);
        LNV_CHECK(cb2.status == MTLCommandBufferStatusNotEnqueued);
        LNV_CHECK_EQ_INT(lnv_gpu_wait_idle(f.dev), LNV_ERR_BUSY);

        [cb1 commit];
        [cb2 commit];
        [cb2 waitUntilCompleted];
        LNV_CHECK(cb1.status == MTLCommandBufferStatusCompleted);
        LNV_CHECK(cb2.status == MTLCommandBufferStatusCompleted);
        lnv_gpu_frame_completed(f.dev, fi.frame);
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(px, 0, sizeof(px));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, f.rb, 0, px, sizeof(px)));
        /* Left half came from cb1 sampling host_src (40, 200, 80, 255); right half from cb2 blue. */
        CHECK_PX(px, 8, 32, 40, 200, 80, 255);
        CHECK_PX(px, 48, 32, 0, 0, 255, 255);

        lnv_gpu_texture_destroy(f.dev, t_src);
        lnv_gpu_texture_destroy(f.dev, t_rt);
        LNV_TEST_RELEASE(host_src);
        LNV_TEST_RELEASE(host_rt);
        LNV_TEST_RELEASE(host_q);
        LNV_TEST_RELEASE(host_dev);
    }

    render_fx_destroy(&f, __LINE__);
}

static void test_metal_texture_import_errors(void)
{
    RenderFx f;
    LnvGpuMetalTextureImport ti;
    LnvGpuTexture out_tex = {0};

    LNV_REQUIRE(render_fx_init(&f, LNV_GPU_BACKEND_METAL));

    @autoreleasepool {
        id<MTLDevice> dev = (id<MTLDevice>)lnv_gpu_metal_device(f.dev);
        id<MTLTexture> base_tex = mtl_make_tex2d(dev, MTLPixelFormatRGBA8Unorm, 16, 16,
                                                 MTLTextureUsageShaderRead, MTLStorageModePrivate);
        id<MTLTexture> rt_only_tex = mtl_make_tex2d(dev, MTLPixelFormatRGBA8Unorm, 16, 16,
                                                    MTLTextureUsageRenderTarget, MTLStorageModePrivate);
        id<MTLTexture> unk_fmt_tex = mtl_make_tex2d(dev, MTLPixelFormatRGB10A2Unorm, 16, 16,
                                                    MTLTextureUsageShaderRead, MTLStorageModePrivate);
        MTLTextureDescriptor *td;
        id<MTLTexture> arr_tex, msaa_tex;
        NSObject *dummy_dev = [[NSObject alloc] init];
        LnvTestForeignTexture_ *foreign_tex;
        CAMetalLayer *layer;
        id<CAMetalDrawable> drawable;

        LNV_REQUIRE(base_tex != nil && rt_only_tex != nil && unk_fmt_tex != nil && dummy_dev != nil);

        /* Invalid arguments: small size, NULL texture, empty/unknown usage, non-MTLTexture object. */
        memset(&ti, 0, sizeof(ti));
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_INVALID_ARGUMENT);
        ti.size = (uint32_t)sizeof(ti);
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_INVALID_ARGUMENT);
        ti.texture = base_tex;
        ti.usage = 0u;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_INVALID_ARGUMENT);
        ti.usage = LNV_GPU_TEXTURE_STORAGE;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_INVALID_ARGUMENT);
        ti.texture = @"not-a-texture";
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_INVALID_ARGUMENT);

        /* Another device's texture -> UNSUPPORTED. */
        foreign_tex = [[LnvTestForeignTexture_ alloc] initWithTexture:base_tex otherDevice:dummy_dev];
        ti.texture = foreign_tex;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(out_tex.id == 0);
        LNV_TEST_RELEASE(foreign_tex);

        /* 2DArray texture -> UNSUPPORTED. */
        td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                width:16
                                                               height:16
                                                            mipmapped:NO];
        td.textureType = MTLTextureType2DArray;
        td.arrayLength = 2u;
        td.usage = MTLTextureUsageShaderRead;
        td.storageMode = MTLStorageModePrivate;
        arr_tex = [dev newTextureWithDescriptor:td];
        LNV_REQUIRE(arr_tex != nil);
        ti.texture = arr_tex;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);
        LNV_TEST_RELEASE(arr_tex);

        /* Multisampled texture -> UNSUPPORTED. */
        if ([dev supportsTextureSampleCount:4u]) {
            td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                    width:16
                                                                   height:16
                                                                mipmapped:NO];
            td.textureType = MTLTextureType2DMultisample;
            td.sampleCount = 4u;
            td.usage = MTLTextureUsageRenderTarget;
            td.storageMode = MTLStorageModePrivate;
            msaa_tex = [dev newTextureWithDescriptor:td];
            LNV_REQUIRE(msaa_tex != nil);
            ti.texture = msaa_tex;
            ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
            LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);
            LNV_TEST_RELEASE(msaa_tex);
        }

        /* Unknown pixel format -> UNSUPPORTED. */
        ti.texture = unk_fmt_tex;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);

        /* Usage mismatch: ShaderRead-only requested as RENDER_TARGET; RenderTarget-only as SAMPLED. */
        ti.texture = base_tex;
        ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);
        ti.texture = rt_only_tex;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);

        /* framebufferOnly texture (CAMetalLayer drawable): allows RENDER_TARGET only, rejects SAMPLED/COPY_SRC. */
        layer = [[CAMetalLayer alloc] init];
        LNV_REQUIRE(layer != nil);
        layer.device = dev;
        layer.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer.framebufferOnly = YES;
        layer.drawableSize = CGSizeMake(64.0, 64.0);
        drawable = [layer nextDrawable];
        LNV_REQUIRE(drawable != nil && drawable.texture != nil && drawable.texture.framebufferOnly);

        ti.texture = drawable.texture;
        ti.usage = LNV_GPU_TEXTURE_SAMPLED;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);
        ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET | LNV_GPU_TEXTURE_COPY_SRC;
        LNV_CHECK_EQ_INT(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex), LNV_ERR_UNSUPPORTED);
        ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_CHECK_OK(lnv_gpu_texture_import_metal(f.dev, &ti, &out_tex));
        LNV_CHECK(out_tex.id != 0);
        lnv_gpu_texture_destroy(f.dev, out_tex);

        LNV_TEST_RELEASE(layer);
        LNV_TEST_RELEASE(dummy_dev);
        LNV_TEST_RELEASE(unk_fmt_tex);
        LNV_TEST_RELEASE(rt_only_tex);
        LNV_TEST_RELEASE(base_tex);
    }

    render_fx_destroy(&f, __LINE__);
}

static void test_metal_embed_zero_alloc(void)
{
    LnvTrackingAllocator trk;
    LnvContextDesc cd;
    LnvContext *ctx = NULL;
    LnvGpuDevice *dev = NULL;
    LnvGpuMetalImport imp;
    LnvAllocStats st_before, st_after, st_end;

    LNV_REQUIRE(lnv_tracking_allocator_init(&trk, NULL) == LNV_OK);
    memset(&cd, 0, sizeof(cd));
    cd.size = (uint32_t)sizeof(cd);
    cd.allocator = &trk.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    @autoreleasepool {
        id<MTLDevice> host_dev = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> host_q;
        id<MTLTexture> host_rt;
        int frame_idx;
        LNV_REQUIRE(host_dev != nil);
        host_q = [host_dev newCommandQueue];
        host_rt = mtl_make_tex2d(host_dev, MTLPixelFormatBGRA8Unorm, 32, 32,
                                 MTLTextureUsageRenderTarget, MTLStorageModePrivate);
        LNV_REQUIRE(host_q != nil && host_rt != nil);

        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = host_dev;
        LNV_REQUIRE(lnv_gpu_device_import_metal(ctx, &imp, NULL, &dev) == LNV_OK);

        /* Warm up 4 frames, then measure 20 steady-state frames of import + draw + destroy. */
        memset(&st_before, 0, sizeof(st_before));
        for (frame_idx = 0; frame_idx < 24; ++frame_idx) {
            LnvGpuFrameInfo fi;
            LnvGpuMetalTextureImport ti;
            LnvGpuTexture tex = {0};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuColorAttachment att;
            LnvGpuRenderPassDesc rp;
            id<MTLCommandBuffer> cb;

            if (frame_idx == 4) {
                lnv_tracking_allocator_stats(&trk, &st_before);
            }
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, &fi) == LNV_OK);
            cb = [host_q commandBuffer];
            LNV_REQUIRE(cb != nil);
            LNV_CHECK_OK(lnv_gpu_metal_set_command_buffer(dev, cb));

            memset(&ti, 0, sizeof(ti));
            ti.size = (uint32_t)sizeof(ti);
            ti.texture = host_rt;
            ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
            LNV_REQUIRE(lnv_gpu_texture_import_metal(dev, &ti, &tex) == LNV_OK);

            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(dev, &cmd) == LNV_OK);
            memset(&att, 0, sizeof(att));
            att.texture = tex;
            att.load = LNV_GPU_LOAD_CLEAR;
            att.store = LNV_GPU_STORE_STORE;
            att.clear[0] = 0.25f;
            att.clear[3] = 1.0f;
            rp = lnv_gpu_render_pass_desc_default();
            rp.color = &att;
            rp.color_count = 1;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
            LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));

            lnv_gpu_texture_destroy(dev, tex);
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));

            [cb commit];
            [cb waitUntilCompleted];
            lnv_gpu_frame_completed(dev, fi.frame);
        }

        lnv_tracking_allocator_stats(&trk, &st_after);
        LNV_CHECK_EQ_U64(st_after.total_count, st_before.total_count);
        LNV_CHECK_EQ_U64(st_after.live_bytes, st_before.live_bytes);

        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        lnv_gpu_device_destroy(dev);
        dev = NULL;
        LNV_TEST_RELEASE(host_rt);
        LNV_TEST_RELEASE(host_q);
        LNV_TEST_RELEASE(host_dev);
    }

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&trk, &st_end);
    LNV_CHECK_EQ_U64(st_end.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&trk);
}

static void test_metal_embed_restore(void)
{
    RenderFx f;
    LnvGpuMetalImport imp;
    LnvGpuMetalTextureImport ti;
    LnvGpuTexture imp_tex = {0};
    LnvGpuFrameInfo fi;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuTransient vt;
    Params params;
    unsigned char px[RT_SIZE * RT_SIZE * 4];
    uint64_t gen_before;

    LNV_REQUIRE(render_fx_context(&f));

    @autoreleasepool {
        id<MTLDevice> dev1 = MTLCreateSystemDefaultDevice();
        id<MTLDevice> dev2 = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> q2;
        id<MTLTexture> host_tex;
        LnvTestUnsupportedDevice_ *bad_dev = nil;
        id<MTLCommandBuffer> cb;
        LNV_REQUIRE(dev1 != nil && dev2 != nil);
        q2 = [dev2 newCommandQueue];
        host_tex = mtl_make_tex2d(dev1, MTLPixelFormatRGBA8Unorm, 16, 16,
                                  MTLTextureUsageRenderTarget, MTLStorageModePrivate);
        LNV_REQUIRE(q2 != nil && host_tex != nil);

        memset(&imp, 0, sizeof(imp));
        imp.size = (uint32_t)sizeof(imp);
        imp.device = dev1;
        LNV_REQUIRE(lnv_gpu_device_import_metal(f.ctx, &imp, NULL, &f.dev) == LNV_OK);
        LNV_REQUIRE(render_fx_setup(&f));

        /* Import a host texture to verify restore rejects while imported textures are alive. */
        memset(&ti, 0, sizeof(ti));
        ti.size = (uint32_t)sizeof(ti);
        ti.texture = host_tex;
        ti.usage = LNV_GPU_TEXTURE_RENDER_TARGET;
        LNV_REQUIRE(lnv_gpu_texture_import_metal(f.dev, &ti, &imp_tex) == LNV_OK);

        /* restore before lnv_gpu_device_lost -> PRECONDITION. */
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_PRECONDITION);

        gen_before = lnv_gpu_device_generation(f.dev);
        LNV_CHECK_OK(lnv_gpu_device_lost(f.dev));

        /* Still has a live imported texture -> PRECONDITION. */
        imp.device = dev2;
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_PRECONDITION);
        lnv_gpu_texture_destroy(f.dev, imp_tex);
        imp_tex.id = 0;

        /* Invalid arguments and unsupported replacement device (must stay lost, leak nothing). */
        imp.size = 0;
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_INVALID_ARGUMENT);
        imp.size = (uint32_t)sizeof(imp);
        imp.device = NULL;
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_INVALID_ARGUMENT);
        imp.device = dev2;
        imp.flags = 1u;
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_INVALID_ARGUMENT);
        imp.flags = 0u;

#if !LNV_TEST_ANY_DEVICE
        bad_dev = [[LnvTestUnsupportedDevice_ alloc] initWithDevice:dev2];
        imp.device = bad_dev;
        LNV_CHECK_EQ_INT(lnv_gpu_device_restore_metal(f.dev, &imp), LNV_ERR_UNSUPPORTED);
        LNV_TEST_RELEASE(bad_dev);
#else
        LNV_UNUSED(bad_dev);
#endif
        /* Still lost: begin_frame must report DEVICE_LOST. */
        LNV_CHECK_EQ_INT(lnv_gpu_begin_frame(f.dev, NULL), LNV_ERR_DEVICE_LOST);

        /* Restore on dev2: existing pipelines/textures/buffers must all be recreated. */
        imp.device = dev2;
        LNV_CHECK_OK(lnv_gpu_device_restore_metal(f.dev, &imp));
        LNV_CHECK_EQ_U64(lnv_gpu_device_generation(f.dev), gen_before + 1u);
        LNV_CHECK(lnv_gpu_metal_device(f.dev) == (void *)dev2);
        LNV_CHECK(lnv_gpu_metal_command_queue(f.dev) == NULL);

        /* Render a green quad into surviving f.rt using surviving f.color pipeline and read back via f.rb. */
        LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, &fi) == LNV_OK);
        cb = [q2 commandBuffer];
        LNV_REQUIRE(cb != nil);
        LNV_CHECK_OK(lnv_gpu_metal_set_command_buffer(f.dev, cb));

        LNV_REQUIRE(lnv_gpu_frame_alloc(f.dev, 6u * sizeof(Vtx), 16, &vt) == LNV_OK);
        render_quad((Vtx *)vt.data, -1.0f, -1.0f, 1.0f, 1.0f);
        memset(&params, 0, sizeof(params));
        params.color[1] = 1.0f;
        params.color[3] = 1.0f;

        cmd = render_begin_rt_pass(&f, 1.0f, 0.0f, 0.0f, 1.0f);
        LNV_REQUIRE(cmd != NULL);
        lnv_gpu_cmd_set_pipeline(cmd, f.color);
        lnv_gpu_cmd_set_vertex_buffer(cmd, 0, vt.buffer, vt.offset);
        lnv_gpu_cmd_push_uniforms(cmd, 0, 0, &params, sizeof(params));
        lnv_gpu_cmd_draw(cmd, 6, 1, 0, 0);
        lnv_gpu_cmd_end_render_pass(cmd);
        lnv_gpu_cmd_copy_texture_to_buffer(cmd, f.rt, NULL, f.rb, 0, RT_SIZE * 4u);
        LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
        LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));

        [cb commit];
        [cb waitUntilCompleted];
        lnv_gpu_frame_completed(f.dev, fi.frame);
        LNV_CHECK_OK(lnv_gpu_wait_idle(f.dev));

        memset(px, 0, sizeof(px));
        LNV_CHECK_OK(lnv_gpu_buffer_read(f.dev, f.rb, 0, px, sizeof(px)));
        CHECK_PX(px, 32, 32, 0, 255, 0, 255);

        LNV_TEST_RELEASE(host_tex);
        LNV_TEST_RELEASE(q2);
        LNV_TEST_RELEASE(dev2);
        LNV_TEST_RELEASE(dev1);
    }

    render_fx_destroy(&f, __LINE__);
}

LNV_TEST_SUITE(gpu_metal) = {
    {"gpu.metal.swapchain", test_metal_swapchain},
    {"gpu.metal.color_space", test_metal_color_space},
    {"gpu.metal.transparent", test_metal_transparent},
    {"gpu.metal.swapchain_off_main_thread", test_metal_swapchain_off_main_thread},
    {"gpu.metal.native_access", test_metal_native_access},
    {"gpu.metal.embed", test_metal_embed},
    {"gpu.metal.texture_import_errors", test_metal_texture_import_errors},
    {"gpu.metal.embed_zero_alloc", test_metal_embed_zero_alloc},
    {"gpu.metal.embed_restore", test_metal_embed_restore},
};
LNV_TEST_SUITE_COUNT(gpu_metal);
