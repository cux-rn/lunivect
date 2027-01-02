/*
 * Lunivect Platform - tests: windows of a Mac that are seen through, and the material under them (RFC-0030, RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 *
 * They look at the screen, where the system lets them without asking (GitHub's Macs do). The mouse moves only with LNV_TEST_MOUSE=1.
 */
#include "lnv_test.h"

#include "lunivect/core/time.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"

#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../../platform/mac_other.h"
#include "../../platform/mac_screen.h"

#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#include <Block.h>
#include <objc/runtime.h>

typedef struct CocoaFx {
    LnvContext *ctx;
    LnvPlatform *p;
    LnvGpuDevice *dev;
    NSWindow *below;             /* blue on the left, white on the right */
    uint32_t pressed;            /* in windows of Lunivect */
    uint32_t moved, left, keys, gained, lost, closes;
    char text[32];
} CocoaFx;

@interface LnvTestBelow_ : NSView {
@public
    uint32_t pressed;
}
@end

@implementation LnvTestBelow_
- (void)drawRect:(NSRect)r
{
    NSRect half = self.bounds;
    (void)r;
    [NSColor.whiteColor setFill];
    NSRectFill(half);
    half.size.width /= 2.0;
    [[NSColor colorWithSRGBRed:0 green:0 blue:1 alpha:1] setFill];
    NSRectFill(half);
}
- (BOOL)acceptsFirstMouse:(NSEvent *)e
{
    (void)e;
    return YES;
}
- (void)mouseDown:(NSEvent *)e
{
    (void)e;
    pressed += 1u;
}
@end

static bool on_(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] == '1';
}

static void fx_run(CocoaFx *f, int ms)
{
    const int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end) {
        LnvEvent e;
        @autoreleasepool {
            if (!lnv_platform_wait_event(f->p, 5 * LNV_NS_PER_MS, &e)) continue;
            f->pressed += e.type == LNV_EVENT_POINTER_DOWN;
            f->moved += e.type == LNV_EVENT_POINTER_MOVE;
            f->left += e.type == LNV_EVENT_WINDOW_POINTER_LEAVE;
            f->keys += e.type == LNV_EVENT_KEY_DOWN;
            f->gained += e.type == LNV_EVENT_WINDOW_FOCUS_GAINED;
            f->lost += e.type == LNV_EVENT_WINDOW_FOCUS_LOST;
            f->closes += e.type == LNV_EVENT_WINDOW_CLOSE_REQUESTED;
            if (e.type == LNV_EVENT_TEXT_INPUT) (void)snprintf(f->text, sizeof(f->text), "%s", e.u.text.text);
        }
    }
}

static bool fx_init(CocoaFx *f)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    memset(f, 0, sizeof(*f));
    if (lnv_context_create(NULL, &f->ctx) != LNV_OK) return false;
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect windows";
    gd.backend = LNV_GPU_BACKEND_METAL;
    if (lnv_platform_create(f->ctx, &pd, &f->p) != LNV_OK || lnv_gpu_device_create(f->ctx, &gd, &f->dev) != LNV_OK) {
        printf("  %s\n", lnv_context_last_error(f->ctx));
        return false;
    }
    f->below = [[NSWindow alloc] initWithContentRect:NSMakeRect(160, 260, 380, 320) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    f->below.releasedWhenClosed = NO;
    f->below.contentView = [[[LnvTestBelow_ alloc] initWithFrame:NSMakeRect(0, 0, 380, 320)] autorelease];
    [f->below orderFrontRegardless];
    return true;
}

static void fx_done(CocoaFx *f)
{
    [f->below close];
    [f->below release];
    lnv_gpu_device_destroy(f->dev);
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
}

/* A window of 300 x 200 in the middle of the one below, 40 from its left and 60 from its bottom. */
static LnvPlatformWindow *fx_window(CocoaFx *f, LnvPlatformWindowFlags flags, NSWindow **ns)
{
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvNativeSurface s;
    d.title = "Seen through";
    d.width = 300;
    d.height = 200;
    d.flags = flags;
    *ns = nil;
    if (lnv_platform_window_create(f->p, &d, &w) != LNV_OK || lnv_platform_window_native_surface(w, &s) != LNV_OK) {
        printf("  %s\n", lnv_context_last_error(f->ctx));
        return NULL;
    }
    *ns = ((NSView *)s.window).window;
    [*ns setFrameOrigin:NSMakePoint(200, 320)];
    [*ns orderFrontRegardless];
    fx_run(f, 100);
    return w;
}

static LnvGpuSwapchain *fx_swapchain(CocoaFx *f, LnvPlatformWindow *w, LnvGpuAlphaMode alpha)
{
    LnvGpuSwapchainDesc d = lnv_gpu_swapchain_desc_default();
    LnvGpuSwapchain *sc = NULL;
    int32_t pw = 0, ph = 0;
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK_OK(lnv_platform_window_native_surface(w, &d.surface));
    d.width = (uint32_t)pw;
    d.height = (uint32_t)ph;
    d.alpha_mode = alpha;
    if (lnv_gpu_swapchain_create(f->dev, &d, &sc) != LNV_OK) printf("  %s\n", lnv_context_last_error(f->ctx));
    return sc;
}

/* The same colour everywhere, premultiplied, often enough to be on the screen. */
static void fx_fill(CocoaFx *f, LnvGpuSwapchain *sc, float r, float g, float b, float a)
{
    int i;
    for (i = 0; i < 3; ++i) {
        LnvGpuTexture back = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2 * LNV_NS_PER_SEC));
        LNV_REQUIRE(lnv_gpu_begin_frame(f->dev, NULL) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f->dev, &cmd) == LNV_OK);
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        att.clear[0] = r;
        att.clear[1] = g;
        att.clear[2] = b;
        att.clear[3] = a;
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        LNV_CHECK_OK(lnv_gpu_submit(f->dev, cmd));
        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
        LNV_CHECK_OK(lnv_gpu_end_frame(f->dev));
    }
    fx_run(f, 400);
}

/* On the screen, where the window is: `x` and `y` from its left and its top, a negative one from the other side. */
static MacPixel fx_see(const CocoaFx *f, NSWindow *w, double x, double y)
{
    const NSRect b = f->below.frame, r = w.frame;
    MacPixel p = {-1, -1, -1, -1};
    CGImageRef img = mac_look(b);
    if (img == NULL) return p;
    x = (x < 0.0 ? NSMaxX(r) + x : NSMinX(r) + x) - NSMinX(b);
    y = NSMaxY(b) - (y < 0.0 ? NSMinY(r) - y : NSMaxY(r) - y);
    p = mac_pixel(img, (x + 0.5) / b.size.width, (y + 0.5) / b.size.height);
    CGImageRelease(img);
    return p;
}

/* For a person: a picture of the window and what is around it, where there is a folder for it. */
static void fx_keep(const CocoaFx *f, NSString *name)
{
    BOOL folder = NO;
    if ([NSFileManager.defaultManager fileExistsAtPath:@"facts" isDirectory:&folder] && folder) {
        CGImageRef img = mac_look(f->below.frame);
        if (img != NULL) {
            NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithCGImage:img] autorelease];
            (void)[[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithFormat:@"facts/%@.png", name] atomically:NO];
            CGImageRelease(img);
        }
    }
}

static bool near_(MacPixel p, int r, int g, int b, int by)
{
    if (abs(p.r - r) <= by && abs(p.g - g) <= by && abs(p.b - b) <= by) return true;
    printf("  (%d %d %d) is not (%d %d %d)\n", p.r, p.g, p.b, r, g, b);
    return false;
}

static void test_cocoa_transparent(void)
{
    CocoaFx f;
    LnvPlatformWindow *w;
    LnvGpuSwapchain *sc;
    NSWindow *ns;
    LNV_REQUIRE(fx_init(&f));
    w = fx_window(&f, LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_BORDERLESS, &ns);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK(!ns.opaque && !ns.hasShadow);
    sc = fx_swapchain(&f, w, LNV_GPU_ALPHA_PREMULTIPLIED);
    LNV_REQUIRE(sc != NULL);
    if (!mac_may_look()) {
        printf("  skip: this system does not let a program look at the screen\n");
    } else {
        fx_fill(&f, sc, 0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK(near_(fx_see(&f, ns, 20, 100), 0, 0, 255, 3));
        LNV_CHECK(near_(fx_see(&f, ns, -20, 100), 255, 255, 255, 3));
        fx_fill(&f, sc, 0.0f, 0.5f, 0.0f, 0.5f);
        LNV_CHECK(near_(fx_see(&f, ns, 20, 100), 0, 128, 127, 4));
        LNV_CHECK(near_(fx_see(&f, ns, -20, 100), 127, 255, 127, 4));
        LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, w, 0.5f));
        fx_run(&f, 300);
        LNV_CHECK(near_(fx_see(&f, ns, 20, 100), 0, 64, 191, 5));
        LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, w, 1.0f));
    }
    lnv_gpu_swapchain_destroy(sc);

    /* The window can be seen through, what is drawn into it says that it cannot. */
    sc = fx_swapchain(&f, w, LNV_GPU_ALPHA_OPAQUE);
    LNV_REQUIRE(sc != NULL);
    if (mac_may_look()) {
        fx_fill(&f, sc, 0.0f, 0.5f, 0.0f, 0.5f);
        LNV_CHECK(near_(fx_see(&f, ns, 20, 100), 0, 128, 0, 4));
    }
    lnv_gpu_swapchain_destroy(sc);
    lnv_platform_window_destroy(w);

    w = fx_window(&f, LNV_PLATFORM_WINDOW_RESIZABLE, &ns);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK(ns.opaque && ns.hasShadow);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_material(f.p, w, LNV_WINDOW_MATERIAL_MAIN, false), LNV_ERR_PRECONDITION);
    LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, w, 0.25f));
    LNV_CHECK(fabs(ns.alphaValue - 0.25) < 0.01);
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

static int light_(MacPixel p)
{
    return (299 * p.r + 587 * p.g + 114 * p.b) / 1000;
}

static bool fx_front(CocoaFx *f, LnvPlatformWindow *w, NSWindow *ns)
{
    int i;
    (void)lnv_platform_window_raise(f->p, w, NULL);
    for (i = 0; i < 20 && !(NSApp.active && ns.keyWindow); ++i) fx_run(f, 100);
    return NSApp.active && ns.keyWindow;
}

/* Another program comes to the front. */
static bool fx_back(CocoaFx *f)
{
    int i;
    [[NSRunningApplication runningApplicationsWithBundleIdentifier:@"com.apple.finder"].firstObject activateWithOptions:0];
    for (i = 0; i < 20 && NSApp.active; ++i) fx_run(f, 100);
    return !NSApp.active;
}

static void test_cocoa_material(void)
{
    static const LnvPlatformWindowFlags k_frames[] = {LNV_PLATFORM_WINDOW_RESIZABLE, LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME,
                                                      LNV_PLATFORM_WINDOW_BORDERLESS};
    static const char *const k_names[] = {"with a title bar", "with its own title bar", "bare"};
    const bool plain = NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceTransparency, look = mac_may_look();
    CocoaFx f;
    size_t i;
    LNV_REQUIRE(fx_init(&f));
    printf("  transparency is %s, %s\n", plain ? "off" : "on", look ? "the screen can be seen" : "the screen cannot be seen");
    for (i = 0u; i < LNV_ARRAY_COUNT(k_frames); ++i) {
        NSWindow *ns;
        LnvPlatformWindow *w = fx_window(&f, k_frames[i] | LNV_PLATFORM_WINDOW_TRANSPARENT, &ns);
        LnvGpuSwapchain *sc;
        NSView *content;
        LnvWindowMaterial m;
        bool front;
        int dark;
        LNV_REQUIRE(w != NULL);
        content = ns.contentView;
        sc = fx_swapchain(&f, w, LNV_GPU_ALPHA_PREMULTIPLIED);
        LNV_REQUIRE(sc != NULL);
        fx_fill(&f, sc, 0.0f, 0.0f, 0.0f, 0.0f);
        front = fx_front(&f, w, ns);
        LNV_CHECK_EQ_U64(content.subviews.count, 1u);      /* that of Metal */
        for (m = LNV_WINDOW_MATERIAL_MAIN; m <= LNV_WINDOW_MATERIAL_TRANSIENT; ++m) {
            for (dark = 0; dark < 2; ++dark) {
                LNV_CHECK_OK(lnv_platform_window_set_material(f.p, w, m, dark != 0));
                LNV_CHECK_EQ_U64(content.subviews.count, 2u);
                LNV_CHECK([content.subviews.lastObject.layer isKindOfClass:[CAMetalLayer class]]);      /* still on top */
                LNV_CHECK([content hitTest:NSMakePoint(50, 50)] == content);
                LNV_CHECK([ns.effectiveAppearance.name isEqualToString:dark != 0 ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua]);
                LNV_CHECK(ns.hasShadow == (i != 2u));
                if (look) {
                    MacPixel blue, white;
                    fx_run(&f, 600);
                    blue = fx_see(&f, ns, 30, 100);
                    white = fx_see(&f, ns, -30, 100);
                    printf("  %s, material %u, %s: over blue (%d %d %d), over white (%d %d %d)\n", k_names[i], (unsigned)m, dark != 0 ? "dark" : "light", blue.r,
                           blue.g, blue.b, white.r, white.g, white.b);
                    LNV_CHECK(abs(white.r - white.g) <= 4 && abs(white.b - white.g) <= 12);
                    if (front && !plain) LNV_CHECK(blue.b - blue.r > 15);
                    if (front) LNV_CHECK(dark != 0 ? light_(white) < 140 : light_(white) > 200);
                    if (i == 0u) {
                        const MacPixel bar = fx_see(&f, ns, 130, 4);       /* under the title bar it goes on */
                        if (front && m != LNV_WINDOW_MATERIAL_TRANSIENT) LNV_CHECK(near_(bar, blue.r, blue.g, blue.b, 12));
                    }
                    if (i == 1u) LNV_CHECK(near_(fx_see(&f, ns, 0, 0), 0, 0, 255, 60));      /* a round corner: outside */
                    if (i == 2u && m != LNV_WINDOW_MATERIAL_TRANSIENT) LNV_CHECK(near_(fx_see(&f, ns, 1, 1), blue.r, blue.g, blue.b, 3));
                    if (i == 2u && !plain) LNV_CHECK(light_(fx_see(&f, ns, 1, 1)) > 30);      /* glass has an edge that shines */
                    if (i != 2u) LNV_CHECK(light_(fx_see(&f, ns, 270, ns.frame.size.height + 3.0)) < 250);      /* a shadow */
                    fx_keep(&f, [NSString stringWithFormat:@"window-%u-%u%s", (unsigned)i, (unsigned)m, dark != 0 ? "-dark" : ""]);
                }
            }
        }
        if (look && front && on_("LNV_TEST_MOUSE")) {
            /* While another program is in front the system shows a plain colour, and takes it back. */
            LNV_CHECK_OK(lnv_platform_window_set_material(f.p, w, LNV_WINDOW_MATERIAL_MAIN, false));
            if (fx_back(&f)) {
                MacPixel blue;
                fx_run(&f, 600);
                [ns orderFrontRegardless];
                fx_run(&f, 200);
                blue = fx_see(&f, ns, 30, 100);
                LNV_CHECK(near_(fx_see(&f, ns, -30, 100), blue.r, blue.g, blue.b, 3) && light_(blue) > 200);
                fx_keep(&f, [NSString stringWithFormat:@"window-%u-back", (unsigned)i]);
            } else {
                printf("  the program does not go to the back\n");
            }
            front = fx_front(&f, w, ns);
            if (front && !plain) {
                /* The system takes its time: mostly half a second, now and then more on a slow machine. */
                MacPixel blue;
                int tries = 0;
                do {
                    fx_run(&f, 250);
                    blue = fx_see(&f, ns, 30, 100);
                } while (blue.b - blue.r <= 15 && ++tries < 20);
                LNV_CHECK(blue.b - blue.r > 15);
            }
        }
        if (look && front) {
            /* What is drawn lies on it. */
            LNV_CHECK_OK(lnv_platform_window_set_material(f.p, w, LNV_WINDOW_MATERIAL_MAIN, false));
            fx_fill(&f, sc, 1.0f, 0.0f, 0.0f, 1.0f);
            LNV_CHECK(near_(fx_see(&f, ns, 30, 100), 255, 0, 0, 3));
            if (i == 1u) LNV_CHECK(near_(fx_see(&f, ns, 0, 0), 0, 0, 255, 60));
            fx_fill(&f, sc, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        /* Larger: it goes along. */
        [ns setContentSize:NSMakeSize(320, 220)];
        fx_run(&f, 200);
        LNV_CHECK(NSMaxX(content.subviews.firstObject.frame) == 320.0);
        LNV_CHECK(content.subviews.firstObject.frame.size.height == ns.frame.size.height);
        LNV_CHECK_OK(lnv_platform_window_set_material(f.p, w, LNV_WINDOW_MATERIAL_NONE, false));
        LNV_CHECK_EQ_U64(content.subviews.count, 1u);
        LNV_CHECK(ns.appearance == nil);
        if (look) {
            fx_run(&f, 400);
            LNV_CHECK(near_(fx_see(&f, ns, 30, 100), 0, 0, 255, 3));
            /* Now the application draws a ground, and it is a window like any other. */
            fx_fill(&f, sc, 0.5f, 0.5f, 0.5f, 1.0f);
            if (i != 2u) LNV_CHECK(light_(fx_see(&f, ns, 290, ns.frame.size.height + 3.0)) < 250);
            fx_keep(&f, [NSString stringWithFormat:@"window-%u-none", (unsigned)i]);
        }
        lnv_gpu_swapchain_destroy(sc);
        lnv_platform_window_destroy(w);
    }
    fx_done(&f);
}

/* In full screen there are no corners, no shadow, and the title bar has a ground of its own again. */
static void size_log(LnvPlatformWindow *w, NSWindow *ns, const char *when)
{
    int32_t dw = 0, dh = 0;
    lnv_platform_window_size(w, &dw, &dh);
    printf("    %s: ours %dx%d, frame %.0fx%.0f at %.0f %.0f, content %.0fx%.0f, style 0x%lx\n", when, (int)dw, (int)dh, ns.frame.size.width, ns.frame.size.height,
           ns.frame.origin.x, ns.frame.origin.y, ns.contentView.bounds.size.width, ns.contentView.bounds.size.height, (unsigned long)ns.styleMask);
}

static void test_cocoa_fullscreen(void)
{
    static const LnvPlatformWindowFlags k_frames[] = {LNV_PLATFORM_WINDOW_RESIZABLE, LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME};
    CocoaFx f;
    size_t i;
    LNV_REQUIRE(fx_init(&f));
    for (i = 0u; i < LNV_ARRAY_COUNT(k_frames); ++i) {
        NSWindow *ns;
        NSPoint was = NSZeroPoint;
        LnvPlatformWindow *w = fx_window(&f, k_frames[i] | LNV_PLATFORM_WINDOW_TRANSPARENT, &ns);
        int k, turn;
        LNV_REQUIRE(w != NULL);
        LNV_CHECK_OK(lnv_platform_window_set_material(f.p, w, LNV_WINDOW_MATERIAL_MAIN, true));
        LNV_CHECK(ns.hasShadow && ns.titlebarAppearsTransparent == (i == 0u));
        LNV_CHECK((ns.contentView.layer.cornerRadius > 0.0) == (i == 1u));
        LNV_CHECK_OK(lnv_platform_window_set_size(w, 340, 230));
        fx_run(&f, i == 0u ? 200 : 2000);
        for (turn = 0; turn < 2; ++turn) {
            const bool full = turn == 0;
            if (i == 1u && !full) LNV_CHECK_OK(lnv_platform_window_set_size(w, 360, 250));      /* this one counts */
            was = full ? ns.frame.origin : was;
            LNV_CHECK_OK(lnv_platform_window_set_fullscreen(w, full));
            for (k = 0; k < 50 && (((ns.styleMask & NSWindowStyleMaskFullScreen) != 0) != full || (full && ns.frame.size.width < 800.0)); ++k) fx_run(&f, 100);
            fx_run(&f, 1000);
            if (((ns.styleMask & NSWindowStyleMaskFullScreen) != 0) != full) {
                printf("  the system does not go %s full screen\n", full ? "into" : "out of");
                break;
            }
            size_log(w, ns, full ? "full screen" : "back");      /* KI-2303 */
            LNV_CHECK(full || (ns.contentView.bounds.size.width == (i == 0u ? 340.0 : 360.0) && ns.contentView.bounds.size.height == (i == 0u ? 230.0 : 250.0)));
            LNV_CHECK(full || i == 1u || NSEqualPoints(ns.frame.origin, was));
            LNV_CHECK(ns.hasShadow == !full);
            LNV_CHECK(ns.titlebarAppearsTransparent == (i == 0u && !full));
            LNV_CHECK((ns.contentView.layer.cornerRadius > 0.0) == (i == 1u && !full));
            LNV_CHECK(NSContainsRect(ns.contentView.subviews.firstObject.frame, ns.contentView.bounds));
            LNV_CHECK_EQ_U64(ns.contentView.subviews.count, 2u);
        }
        lnv_platform_window_destroy(w);
    }
    fx_done(&f);
}

static void fx_click(CocoaFx *f, double x, double y)
{
    mac_mouse(kCGEventMouseMoved, x, y);
    fx_run(f, 100);
    mac_mouse(kCGEventLeftMouseDown, x, y);
    fx_run(f, 50);
    mac_mouse(kCGEventLeftMouseUp, x, y);
    fx_run(f, 200);
}

static void test_cocoa_click_through(void)
{
    static const LnvPlatformWindowFlags k_flags[] = {LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_BORDERLESS, LNV_PLATFORM_WINDOW_BORDERLESS};
    CocoaFx f;
    size_t i;
    LNV_REQUIRE(fx_init(&f));
    for (i = 0u; i < LNV_ARRAY_COUNT(k_flags); ++i) {
        LnvTestBelow_ *below = (LnvTestBelow_ *)f.below.contentView;
        NSWindow *ns;
        LnvPlatformWindow *w = fx_window(&f, k_flags[i], &ns);
        LnvGpuSwapchain *sc;
        LNV_REQUIRE(w != NULL);
        sc = fx_swapchain(&f, w, i == 0u ? LNV_GPU_ALPHA_PREMULTIPLIED : LNV_GPU_ALPHA_OPAQUE);
        LNV_REQUIRE(sc != NULL);
        fx_fill(&f, sc, 0.0f, 0.0f, 0.0f, 0.0f);
        LNV_CHECK(!ns.ignoresMouseEvents);
        LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, w, true));
        LNV_CHECK(ns.ignoresMouseEvents);
        if (!on_("LNV_TEST_MOUSE")) {
            printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        } else {
            const double x = NSMidX(ns.frame), y = NSMidY(ns.frame);
            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, w, false));
            (void)fx_front(&f, w, ns);
            if (i == 0u) {
                /* One that the mouse has not been over and that does not have the keyboard: the click still is not for the window below. */
                NSWindow *ns2;
                LnvPlatformWindow *w2 = fx_window(&f, k_flags[i], &ns2);
                LnvGpuSwapchain *sc2;
                LNV_REQUIRE(w2 != NULL);
                sc2 = fx_swapchain(&f, w2, LNV_GPU_ALPHA_PREMULTIPLIED);
                LNV_REQUIRE(sc2 != NULL);
                [ns orderOut:nil];
                fx_fill(&f, sc2, 0.0f, 0.0f, 0.0f, 0.0f);
                [f.below makeKeyWindow];
                below->pressed = 0u;
                fx_click(&f, x, y);
                LNV_CHECK_EQ_U64(below->pressed, 0u);
                lnv_gpu_swapchain_destroy(sc2);
                lnv_platform_window_destroy(w2);
                [ns orderFrontRegardless];
                (void)fx_front(&f, w, ns);
            }
            f.pressed = below->pressed = 0u;
            fx_click(&f, x, y);
            LNV_CHECK_EQ_U64(f.pressed, 1u);               /* although nothing is drawn there */
            LNV_CHECK_EQ_U64(below->pressed, 0u);
            /* SDL thinks about it again with every move over the window that has the keyboard. */
            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, w, true));
            mac_mouse(kCGEventMouseMoved, x + 5, y);
            fx_run(&f, 50);
            mac_mouse(kCGEventMouseMoved, x - 5, y);
            fx_run(&f, 50);
            LNV_CHECK(ns.ignoresMouseEvents);
            fx_click(&f, x, y);
            LNV_CHECK_EQ_U64(f.pressed, 1u);
            LNV_CHECK_EQ_U64(below->pressed, 1u);
            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, w, false));
            [ns orderFrontRegardless];
            fx_click(&f, x, y);
            LNV_CHECK_EQ_U64(f.pressed, 2u);
            LNV_CHECK_EQ_U64(below->pressed, 1u);
        }
        lnv_gpu_swapchain_destroy(sc);
        lnv_platform_window_destroy(w);
    }
    fx_done(&f);
}

/* A program that is busy while somebody drags and lets go (KI-2315). */
static void test_cocoa_release_behind(void)
{
    CocoaFx f;
    NSWindow *ns;
    LnvPlatformWindow *w;
    LnvVec2 pulled = {-1.0f, -1.0f}, up = {-1.0f, -1.0f};
    uint32_t ups = 0u;
    double x, y;
    int64_t end;
    int i;
    if (!on_("LNV_TEST_MOUSE")) {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        return;
    }
    LNV_REQUIRE(fx_init(&f));
    w = fx_window(&f, LNV_PLATFORM_WINDOW_BORDERLESS, &ns);
    LNV_REQUIRE(w != NULL);
    (void)fx_front(&f, w, ns);
    x = NSMinX(ns.frame) + 20.0;
    y = NSMaxY(ns.frame) - 20.0;
    mac_mouse(kCGEventMouseMoved, x, y);
    fx_run(&f, 100);
    mac_mouse(kCGEventLeftMouseDown, x, y);
    fx_run(&f, 100);
    for (i = 1; i <= 6; ++i) {
        mac_mouse(kCGEventLeftMouseDragged, x + 10.0 * i, y - 15.0 * i);
        lnv_sleep_ns(12 * LNV_NS_PER_MS);
    }
    mac_mouse(kCGEventLeftMouseUp, x + 60.0, y - 90.0);
    lnv_sleep_ns(100 * LNV_NS_PER_MS);
    end = lnv_time_now_ns() + LNV_NS_PER_SEC;
    while (lnv_time_now_ns() < end) {
        LnvEvent e;
        if (!lnv_platform_wait_event(f.p, 5 * LNV_NS_PER_MS, &e)) continue;
        if (e.type == LNV_EVENT_POINTER_MOVE && (e.u.pointer.buttons & LNV_BUTTON_MASK(LNV_BUTTON_LEFT)) != 0u) {
            pulled.x = e.u.pointer.x;
            pulled.y = e.u.pointer.y;
        } else if (e.type == LNV_EVENT_POINTER_UP) {
            up.x = e.u.pointer.x;
            up.y = e.u.pointer.y;
            ups += 1u;
        }
    }
    printf("  pulled to %.1f %.1f, released at %.1f %.1f\n", (double)pulled.x, (double)pulled.y, (double)up.x, (double)up.y);
    LNV_CHECK_EQ_U64(ups, 1u);
    LNV_CHECK(fabs((double)up.x - 80.0) < 1.0 && fabs((double)up.y - 110.0) < 1.0);
    LNV_CHECK(fabs((double)pulled.x - 80.0) < 1.0 && fabs((double)pulled.y - 110.0) < 1.0);       /* there with the button down, too */
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

/* KI-2315: the left button and the right one are held together, and let go one after the other in different places. */
static void test_cocoa_release_behind_two(void)
{
    CocoaFx f;
    NSWindow *ns;
    LnvPlatformWindow *w;
    LnvVec2 left = {-1.0f, -1.0f}, right = {-1.0f, -1.0f};
    uint32_t ups = 0u;
    double x, y;
    int64_t end;
    int i;
    if (!on_("LNV_TEST_MOUSE")) {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        return;
    }
    LNV_REQUIRE(fx_init(&f));
    w = fx_window(&f, LNV_PLATFORM_WINDOW_BORDERLESS, &ns);
    LNV_REQUIRE(w != NULL);
    (void)fx_front(&f, w, ns);
    x = NSMinX(ns.frame) + 20.0;
    y = NSMaxY(ns.frame) - 20.0;
    mac_mouse(kCGEventMouseMoved, x, y);
    fx_run(&f, 100);
    mac_mouse(kCGEventLeftMouseDown, x, y);
    mac_mouse(kCGEventRightMouseDown, x, y);
    fx_run(&f, 100);
    for (i = 1; i <= 6; ++i) {
        mac_mouse(i <= 3 ? kCGEventLeftMouseDragged : kCGEventRightMouseDragged, x + 10.0 * i, y - 15.0 * i);
        lnv_sleep_ns(12 * LNV_NS_PER_MS);
        if (i != 3) continue;
        mac_mouse(kCGEventLeftMouseUp, x + 30.0, y - 45.0);
        lnv_sleep_ns(12 * LNV_NS_PER_MS);       /* or the system may say that it was where the next movement goes */
    }
    mac_mouse(kCGEventRightMouseUp, x + 60.0, y - 90.0);
    lnv_sleep_ns(100 * LNV_NS_PER_MS);
    end = lnv_time_now_ns() + LNV_NS_PER_SEC;
    while (lnv_time_now_ns() < end) {
        LnvEvent e;
        if (!lnv_platform_wait_event(f.p, 5 * LNV_NS_PER_MS, &e) || e.type != LNV_EVENT_POINTER_UP) continue;
        ups += 1u;
        if (e.u.pointer.button == LNV_BUTTON_LEFT) {
            left.x = e.u.pointer.x;
            left.y = e.u.pointer.y;
        } else if (e.u.pointer.button == LNV_BUTTON_RIGHT) {
            right.x = e.u.pointer.x;
            right.y = e.u.pointer.y;
        }
    }
    printf("  released: left at %.1f %.1f, right at %.1f %.1f\n", (double)left.x, (double)left.y, (double)right.x, (double)right.y);
    LNV_CHECK_EQ_U64(ups, 2u);
    LNV_CHECK(fabs((double)left.x - 50.0) < 1.0 && fabs((double)left.y - 65.0) < 1.0);
    LNV_CHECK(fabs((double)right.x - 80.0) < 1.0 && fabs((double)right.y - 110.0) < 1.0);
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

static NSEvent *fx_event(NSWindow *ns, NSEventType type, double x, double y)
{
    return [NSEvent mouseEventWithType:type location:NSMakePoint(x, y) modifierFlags:0 timestamp:NSProcessInfo.processInfo.systemUptime
                          windowNumber:ns.windowNumber context:nil eventNumber:0 clickCount:1 pressure:1.0f];
}

/* KI-2315: the system says that the button is up, but the event of it is still on its way. These events are only of this program, so no button is
 * down for the system at any time. `entered`: what comes before it is not a movement but that the pointer gets into a window. */
static void fx_release_late(bool entered)
{
    CocoaFx f;
    NSWindow *ns;
    LnvPlatformWindow *w;
    LnvVec2 up = {-1.0f, -1.0f};
    uint32_t downs = 0u, ups = 0u;
    int64_t end;
    LNV_REQUIRE(fx_init(&f));
    w = fx_window(&f, LNV_PLATFORM_WINDOW_BORDERLESS, &ns);
    LNV_REQUIRE(w != NULL);
    (void)fx_front(&f, w, ns);
    @autoreleasepool {
        const double h = ns.contentView.frame.size.height;
        NSEvent *const late = fx_event(ns, NSEventTypeLeftMouseUp, 80.0, h - 110.0);
        [NSApp postEvent:fx_event(ns, NSEventTypeLeftMouseDown, 20.0, h - 20.0) atStart:NO];
        [NSApp postEvent:!entered ? fx_event(ns, NSEventTypeLeftMouseDragged, 50.0, h - 65.0)
                                  : [NSEvent enterExitEventWithType:NSEventTypeMouseEntered location:NSMakePoint(50.0, h - 65.0) modifierFlags:0
                                                          timestamp:NSProcessInfo.processInfo.systemUptime windowNumber:ns.windowNumber context:nil
                                                        eventNumber:0 trackingNumber:0 userData:NULL]
                 atStart:NO];
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 10 * LNV_NS_PER_MS), dispatch_get_global_queue(QOS_CLASS_USER_INTERACTIVE, 0u), ^{
            [NSApp postEvent:late atStart:NO];
        });
        end = lnv_time_now_ns() + LNV_NS_PER_SEC / 2;
        while (lnv_time_now_ns() < end) {
            LnvEvent e;
            if (!lnv_platform_wait_event(f.p, 5 * LNV_NS_PER_MS, &e)) continue;
            downs += e.type == LNV_EVENT_POINTER_DOWN ? 1u : 0u;
            if (e.type != LNV_EVENT_POINTER_UP) continue;
            up.x = e.u.pointer.x;
            up.y = e.u.pointer.y;
            ups += 1u;
        }
    }
    printf("  after %s: %u pressed, %u released, at %.1f %.1f\n", entered ? "entering" : "a movement", downs, ups, (double)up.x, (double)up.y);
    LNV_CHECK(downs == 1u && ups == 1u);
    LNV_CHECK(fabs((double)up.x - 80.0) < 1.0 && fabs((double)up.y - 110.0) < 1.0);
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

typedef struct Gone {
    double x, y;                 /* where the button is pressed */
    double to_x, to_y;           /* and let go */
    double in_x, in_y;           /* in the window, where the mouse goes then */
    _Atomic int64_t released;
    atomic_bool done;
} Gone;

static void *gone_hand(void *user)
{
    Gone *g = (Gone *)user;
    int i;
    mac_mouse(kCGEventMouseMoved, g->x, g->y);
    lnv_sleep_ns(100 * LNV_NS_PER_MS);
    mac_mouse(kCGEventLeftMouseDown, g->x, g->y);
    lnv_sleep_ns(300 * LNV_NS_PER_MS);
    for (i = 1; i <= 10; ++i) {
        mac_mouse(kCGEventLeftMouseDragged, g->x + (g->to_x - g->x) * 0.1 * i, g->y + (g->to_y - g->y) * 0.1 * i);
        lnv_sleep_ns(30 * LNV_NS_PER_MS);
    }
    atomic_store(&g->released, lnv_time_now_ns());
    mac_mouse(kCGEventLeftMouseUp, g->to_x, g->to_y);
    for (i = 0; i < 40; ++i) {
        mac_mouse(kCGEventMouseMoved, g->in_x + i, g->in_y);
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
    atomic_store(&g->done, true);
    return NULL;
}

/* The longest that the program has stood still from the release to the first movement that it hears of. */
static int64_t gone_once(CocoaFx *f, LnvPlatformWindow *w, int which)
{
    static const char *const names[3] = {"a menu", "the border", "the title"};
    LnvNativeSurface s;
    NSWindow *ns;
    Gone g;
    NSRect r;
    pthread_t hand;
    int64_t longest = 0;
    uint32_t downs = 0u, ups = 0u, moves = 0u;
    if (lnv_platform_window_native_surface(w, &s) != LNV_OK) return INT64_MAX;
    ns = ((NSView *)s.window).window;
    [ns setFrameOrigin:NSMakePoint(300, 300)];
    (void)fx_front(f, w, ns);
    r = ns.frame;
    memset(&g, 0, sizeof(g));
    g.x = which == 1 ? NSMaxX(r) - 2.0 : NSMidX(r);
    g.y = which == 1 ? NSMinY(r) + 2.0 : which == 2 ? NSMaxY(r) - 10.0 : NSMidY(r);
    g.to_x = which == 0 ? NSMinX(r) - 60.0 : g.x + 40.0;       /* not on an entry of the menu: it closes */
    g.to_y = g.y - 40.0;
    g.in_x = NSMinX(r) + 100.0;
    g.in_y = NSMinY(r) + 60.0;
    if (pthread_create(&hand, NULL, gone_hand, &g) != 0) return INT64_MAX;
    while (!atomic_load(&g.done)) {
        LnvEvent e;
        const int64_t t0 = lnv_time_now_ns();
        int64_t released, now;
        bool got;
        @autoreleasepool {
            got = lnv_platform_wait_event(f->p, 5 * LNV_NS_PER_MS, &e);
        }
        now = lnv_time_now_ns();
        released = atomic_load(&g.released);                    /* before that the system may keep us as long as the button is down */
        if (released != 0 && moves == 0u && now - (released > t0 ? released : t0) > longest) longest = now - (released > t0 ? released : t0);
        if (!got) continue;
        moves += released != 0 && e.type == LNV_EVENT_POINTER_MOVE ? 1u : 0u;
        ups += e.type == LNV_EVENT_POINTER_UP ? 1u : 0u;
        if (e.type != LNV_EVENT_POINTER_DOWN) continue;
        downs += 1u;
        if (which == 0) {
            @autoreleasepool {
                NSMenu *const menu = [[[NSMenu alloc] initWithTitle:@""] autorelease];
                (void)[menu addItemWithTitle:@"One" action:NULL keyEquivalent:@""];
                (void)[menu addItemWithTitle:@"Two" action:NULL keyEquivalent:@""];
                (void)[menu popUpMenuPositioningItem:nil atLocation:NSMakePoint(160, 90) inView:(NSView *)s.window];
            }
        }
    }
    (void)pthread_join(hand, NULL);
    fx_run(f, 100);
    printf("  %s: pressed %u, released %u, moved %u; stood still for %.1f ms at most\n", names[which], downs, ups, moves, (double)longest / 1e6);
    if (which == 0) LNV_CHECK(downs == 1u && ups == 1u);
    LNV_CHECK(moves > 0u);
    return longest;
}

/* KI-2315: the system has the release to itself, and SDL says only with the next movement that the button is up. Nobody waits for the event then. */
static void test_cocoa_release_gone(void)
{
    CocoaFx f;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    int i;
    if (!on_("LNV_TEST_MOUSE")) {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        return;
    }
    LNV_REQUIRE(fx_init(&f));
    d.title = "Gone";
    d.width = 300;
    d.height = 200;
    d.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &w) == LNV_OK);
    for (i = 0; i < 3; ++i) {
        int64_t best = INT64_MAX;
        int tries;
        /* The fastest of three: a busy Mac only makes it longer, and who always waits does so each time. */
        for (tries = 0; tries < 3 && best >= 120 * LNV_NS_PER_MS; ++tries) {
            const int64_t longest = gone_once(&f, w, i);
            if (longest < best) best = longest;
        }
        LNV_CHECK(best < 120 * LNV_NS_PER_MS);
    }
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

static void test_cocoa_release_late(void)
{
    fx_release_late(false);
    fx_release_late(true);
}

/* ==== A window that does not take the keyboard (RFC-0030 section 4.3) ============================================== */

static bool fx_wait_other(CocoaFx *f, Other *o, const char *line)
{
    int i;
    for (i = 0; i < 300 && !other_said(o, line); ++i) fx_run(f, 10);
    if (i == 300) printf("  the other program has not said \"%s\", but: %s\n", line, o->said);
    return i < 300;
}

static void fx_end_other(CocoaFx *f, Other *o)
{
    (void)close(o->in);
    fx_run(f, 100);
    other_gone(o);
}

static void fx_forget(CocoaFx *f, Other *o)
{
    o->len = 0u;
    o->said[0] = '\0';
    f->pressed = f->moved = f->left = f->keys = f->gained = f->lost = f->closes = 0u;
    f->text[0] = '\0';
}

/* Which window is in front at a place, by its number, as the screen has them: +windowNumberAtPoint: looks through what is clear. Not
 * the Dock, which has one over everything. */
static NSInteger fx_top_at(double x, double y)
{
    CFArrayRef all = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    NSInteger number = 0;
    for (NSDictionary *d in (NSArray *)all) {
        CGRect r = CGRectZero;
        if (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)[d objectForKey:(NSString *)kCGWindowBounds], &r)) continue;
        if (!CGRectContainsPoint(r, CGPointMake(x, mac_flip(y))) || [[d objectForKey:(NSString *)kCGWindowLayer] intValue] >= 20) continue;
        number = [[d objectForKey:(NSString *)kCGWindowNumber] integerValue];
        break;
    }
    if (all != NULL) CFRelease(all);
    return number;
}

/* ==== The ground of a window, and its border (KI-301) ============================================== */

typedef struct Pull {
    CocoaFx *f;
    LnvPlatformWindow *w;
    LnvGpuSwapchain *sc;
    uint32_t frames, together;   /* together: with the border */
    double x, y;                 /* the corner at the right and the bottom */
    NSRect around;
    int pictures, sizes, late;   /* how many, of how many different widths, and with how many something not drawn was to be seen */
    int worst;                   /* points of it */
    atomic_bool done;
    bool trace;
} Pull;

static void pull_draw(Pull *u)
{
    LnvGpuTexture back = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    int32_t pw = 0, ph = 0;
    lnv_platform_window_pixel_size(u->w, &pw, &ph);
    {
        LnvNativeSurface s;
        LNV_CHECK_OK(lnv_platform_window_native_surface(u->w, &s));
        u->together += ((CAMetalLayer *)s.layer).presentsWithTransaction;
        if (u->trace) {
            const CAMetalLayer *l = (CAMetalLayer *)s.layer;
            printf("    draws %d, layer %.0f, drawables %.0f, live %d, together %d\n", (int)pw, l.bounds.size.width, l.drawableSize.width, ((NSView *)s.window).window.inLiveResize,
                   l.presentsWithTransaction);
        }
    }
    LNV_CHECK_OK(lnv_gpu_swapchain_wait(u->sc, 2 * LNV_NS_PER_SEC));
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(u->sc, (uint32_t)pw, (uint32_t)ph));
    LNV_REQUIRE(lnv_gpu_begin_frame(u->f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(u->sc, &back) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(u->f->dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = back;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[1] = 0.5f;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(u->f->dev, cmd));
    LNV_CHECK_OK(lnv_gpu_swapchain_present(u->sc));
    LNV_CHECK_OK(lnv_gpu_end_frame(u->f->dev));
    u->frames += 1u;
}

static void pull_live(void *user, LnvPlatform *p, uint32_t window)
{
    Pull *u = (Pull *)user;
    LnvEvent e;
    while (lnv_platform_poll_event(p, &e)) {}              /* the new size is among these */
    if (window == lnv_platform_window_id(u->w)) pull_draw(u);
}

/* Counts in one line of the screen what is drawn (green) and what is the ground (magenta). */
static void pull_look(Pull *u, int *out_drawn, int *out_ground)
{
    static unsigned char px[4096 * 4];
    const NSRect line = NSMakeRect(u->around.origin.x, u->y + 60.0, u->around.size.width, 1.0);
    const size_t n = (size_t)line.size.width;
    CGImageRef img = mac_look(line);
    CGColorSpaceRef cs;
    CGContextRef c;
    size_t i;
    *out_drawn = *out_ground = 0;
    if (img == NULL || n > 4096u) return;
    cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    c = CGBitmapContextCreate(px, n, 1, 8, n * 4u, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    CGContextDrawImage(c, CGRectMake(0, 0, (CGFloat)n, 1), img);
    for (i = 0; i < n; ++i) {
        const unsigned char *q = px + i * 4u;
        *out_drawn += q[1] > q[0] + 60 && q[1] > q[2] + 60;
        *out_ground += q[0] > q[1] + 90 && q[2] > q[1] + 90;
    }
    CGContextRelease(c);
    CGColorSpaceRelease(cs);
    CGImageRelease(img);
}

static void *pull_hand(void *user)
{
    Pull *u = (Pull *)user;
    int i, last = -1;
    mac_mouse(kCGEventMouseMoved, u->x, u->y);
    usleep(200000);
    mac_mouse(kCGEventLeftMouseDown, u->x, u->y);
    usleep(50000);
    for (i = 1; i <= 80; ++i) {
        const double far = (i <= 40 ? i : 80 - i) * 5.0;
        int drawn, ground;
        mac_mouse(kCGEventLeftMouseDragged, u->x + far, u->y - far / 4.0);
        usleep(4000);
        @autoreleasepool { pull_look(u, &drawn, &ground); }
        if (u->trace) printf("  %d: drawn %d, ground %d\n", i, drawn, ground);
        u->pictures += 1;
        u->sizes += drawn + ground != last;
        u->late += ground != 0;
        if (ground > u->worst) u->worst = ground;
        last = drawn + ground;
    }
    mac_mouse(kCGEventLeftMouseUp, u->x, u->y);
    atomic_store(&u->done, true);
    return NULL;
}

static void test_cocoa_ground(void)
{
    CocoaFx f;
    Pull u = {0};
    NSWindow *ns;
    pthread_t hand;
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvNativeSurface s;
    LNV_REQUIRE(fx_init(&f));
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK(cx.window_background);
    [f.below setFrame:NSMakeRect(100, 60, 760, 560) display:YES];
    d.title = "Ground";
    d.width = 300;
    d.height = 200;
    d.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    d.background = lnv_color8(255u, 0u, 255u, 255u);
    LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &u.w) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_native_surface(u.w, &s) == LNV_OK);
    ns = ((NSView *)s.window).window;
    [ns setFrameOrigin:NSMakePoint(200, 300)];
    [ns orderFrontRegardless];
    fx_run(&f, 300);
    if (mac_may_look()) {
        /* Before there is a picture, another colour, and none. */
        LNV_CHECK(near_(fx_see(&f, ns, 150, -60), 255, 0, 255, 8));
        LNV_CHECK_OK(lnv_platform_window_set_background(u.w, lnv_color8(0u, 0u, 200u, 255u)));
        fx_run(&f, 200);
        LNV_CHECK(near_(fx_see(&f, ns, 150, -60), 0, 0, 200, 8));
        LNV_CHECK_OK(lnv_platform_window_set_background(u.w, lnv_color8(0u, 0u, 0u, 0u)));
        fx_run(&f, 200);
        LNV_CHECK(near_(fx_see(&f, ns, 150, -60), 0, 0, 0, 8));
        LNV_CHECK_OK(lnv_platform_window_set_background(u.w, d.background));
        /* A larger window, and no new picture: the old one stays as it is, at the left and the top. */
        u.sc = fx_swapchain(&f, u.w, LNV_GPU_ALPHA_OPAQUE);
        LNV_REQUIRE(u.sc != NULL);
        fx_fill(&f, u.sc, 0.0f, 0.5f, 0.0f, 1.0f);
        LNV_CHECK(near_(fx_see(&f, ns, 260, -40), 0, 188, 0, 80));        /* the corners are round */
        LNV_CHECK_OK(lnv_platform_window_set_size(u.w, 400, 260));
        fx_run(&f, 300);
        LNV_CHECK(near_(fx_see(&f, ns, 290, -70), 0, 188, 0, 80));
        LNV_CHECK(near_(fx_see(&f, ns, 310, -70), 255, 0, 255, 8));
        LNV_CHECK(near_(fx_see(&f, ns, 290, -50), 255, 0, 255, 8));
        fx_keep(&f, @"ground");
    } else {
        printf("  skip: the screen cannot be looked at\n");
    }
    if (on_("LNV_TEST_MOUSE") && mac_may_look() && u.sc != NULL) {
        u.f = &f;
        pull_draw(&u);
        fx_run(&f, 300);
        LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f.p, pull_live, &u));
        u.x = NSMaxX(ns.frame) - 2.0;
        u.y = NSMinY(ns.frame) + 2.0;
        u.around = f.below.frame;
        u.frames = u.together = 0u;
        u.trace = true;
        LNV_CHECK(pthread_create(&hand, NULL, pull_hand, &u) == 0);
        while (!atomic_load(&u.done)) fx_run(&f, 20);
        (void)pthread_join(hand, NULL);
        fx_run(&f, 200);
        printf("  pulled: %d pictures of %d widths, %u frames, %u of them with the border; the ground was to be seen in %d, at most %d points\n", u.pictures, u.sizes, u.frames, u.together, u.late, u.worst);
        LNV_CHECK(u.sizes >= 10);
        LNV_CHECK_EQ_INT(u.late, 0);
        LNV_CHECK(!((CAMetalLayer *)s.layer).presentsWithTransaction);
        LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f.p, NULL, NULL));
    }
    lnv_gpu_swapchain_destroy(u.sc);
    lnv_platform_window_destroy(u.w);
    fx_done(&f);
}

/* ==== Live resize pacing measurement (KI-2412) ====================================================== */

@interface LnvTestFakeDrawable_ : NSObject {
@public
    CFTimeInterval presented_time;
}
- (CFTimeInterval)presentedTime;
@end
@implementation LnvTestFakeDrawable_
- (CFTimeInterval)presentedTime { return presented_time; }
@end

@interface LnvTestPhBox_ : NSObject {
@public
    MTLDrawablePresentedHandler blk;
}
@end
@implementation LnvTestPhBox_
- (void)dealloc
{
    if (blk != nil) Block_release(blk);
    [super dealloc];
}
@end

typedef id (*RpNextImp_)(id, SEL);
typedef void (*RpVoidImp_)(id, SEL);
typedef void (*RpAddPhImp_)(id, SEL, MTLDrawablePresentedHandler);

static struct {
    Method m_next, m_sched, m_present, m_addph;
    RpNextImp_ orig_next;
    RpVoidImp_ orig_sched, orig_present;
    RpAddPhImp_ orig_addph;
    CAMetalLayer *target_layer;
    bool standin;
    int64_t standin_delay_ns;
    int64_t next_ns, sched_ns, present_ns;
    uint32_t next_calls, sched_calls, present_calls;
    atomic_uint ph_added, ph_fired, ph_seen, ph_dropped;
    atomic_bool active;
} g_rp;

typedef struct RpFireArg_ {
    LnvTestPhBox_ *box;
    int64_t delay_ns;
} RpFireArg_;

static void *rp_fire_thread_(void *arg)
{
    RpFireArg_ *a = (RpFireArg_ *)arg;
    lnv_sleep_ns(a->delay_ns);
    @autoreleasepool {
        LnvTestFakeDrawable_ *fake = [[[LnvTestFakeDrawable_ alloc] init] autorelease];
        fake->presented_time = CACurrentMediaTime();
        atomic_fetch_add(&g_rp.ph_fired, 1u);
        atomic_fetch_add(&g_rp.ph_seen, 1u);
        if (a->box->blk != nil) a->box->blk((id<MTLDrawable>)fake);
        [a->box release];
    }
    free(a);
    return NULL;
}

static void rp_fire_standin_(LnvTestPhBox_ *box, int64_t delay_ns)
{
    RpFireArg_ *a = (RpFireArg_ *)malloc(sizeof(*a));
    pthread_t th;
    if (a == NULL) return;
    a->box = [box retain];
    a->delay_ns = delay_ns;
    if (pthread_create(&th, NULL, rp_fire_thread_, a) == 0) {
        (void)pthread_detach(th);
    } else {
        [a->box release];
        free(a);
    }
}

static void rp_swiz_present(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    g_rp.orig_present(self, cmd);
    if (atomic_load(&g_rp.active)) {
        g_rp.present_ns += lnv_time_now_ns() - t0;
        g_rp.present_calls += 1u;
    }
}

static void rp_swiz_addph(id self, SEL cmd, MTLDrawablePresentedHandler block)
{
    if (!atomic_load(&g_rp.active) || block == nil) {
        g_rp.orig_addph(self, cmd, block);
        return;
    }
    atomic_fetch_add(&g_rp.ph_added, 1u);
    if (g_rp.standin) {
        LnvTestPhBox_ *box = [[[LnvTestPhBox_ alloc] init] autorelease];
        const bool with_tx = g_rp.target_layer != nil && g_rp.target_layer.presentsWithTransaction;
        const int64_t delay_ns = g_rp.standin_delay_ns;
        box->blk = Block_copy(block);
        if (with_tx) {
            /* Real Mac: transaction-bound present cannot show until after windowDidResize: returns and CA commits. */
            [box retain];
            CFRunLoopPerformBlock(CFRunLoopGetMain(), kCFRunLoopCommonModes, ^{
                rp_fire_standin_(box, delay_ns);
                [box release];
            });
            CFRunLoopWakeUp(CFRunLoopGetMain());
        } else {
            rp_fire_standin_(box, delay_ns);
        }
        return;
    }
    {
        LnvTestPhBox_ *box = [[[LnvTestPhBox_ alloc] init] autorelease];
        box->blk = Block_copy(block);
        g_rp.orig_addph(self, cmd, ^(id<MTLDrawable> d) {
            atomic_fetch_add(&g_rp.ph_fired, 1u);
            if (d != nil && d.presentedTime > 0.0) atomic_fetch_add(&g_rp.ph_seen, 1u);
            else atomic_fetch_add(&g_rp.ph_dropped, 1u);
            if (box->blk != nil) box->blk(d);
        });
    }
}

static void rp_swiz_sched(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    g_rp.orig_sched(self, cmd);
    if (atomic_load(&g_rp.active)) {
        g_rp.sched_ns += lnv_time_now_ns() - t0;
        g_rp.sched_calls += 1u;
    }
}

static id rp_swiz_next(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    id d = g_rp.orig_next(self, cmd);
    if (atomic_load(&g_rp.active)) {
        g_rp.next_ns += lnv_time_now_ns() - t0;
        g_rp.next_calls += 1u;
    }
    if (d != nil && g_rp.m_addph == NULL) {
        Class cls = [d class];
        g_rp.m_present = class_getInstanceMethod(cls, @selector(present));
        g_rp.m_addph = class_getInstanceMethod(cls, @selector(addPresentedHandler:));
        if (g_rp.m_present != NULL) {
            g_rp.orig_present = (RpVoidImp_)method_setImplementation(g_rp.m_present, (IMP)rp_swiz_present);
        }
        if (g_rp.m_addph != NULL) {
            g_rp.orig_addph = (RpAddPhImp_)method_setImplementation(g_rp.m_addph, (IMP)rp_swiz_addph);
        }
    }
    return d;
}

static void rp_hooks_install(CAMetalLayer *layer)
{
    memset(&g_rp, 0, sizeof(g_rp));
    g_rp.target_layer = layer;
    g_rp.m_next = class_getInstanceMethod([CAMetalLayer class], @selector(nextDrawable));
    if (g_rp.m_next != NULL) {
        g_rp.orig_next = (RpNextImp_)method_setImplementation(g_rp.m_next, (IMP)rp_swiz_next);
    }
    if (layer != nil && layer.device != nil) {
        id<MTLCommandQueue> q = [layer.device newCommandQueue];
        id<MTLCommandBuffer> cb = q != nil ? [q commandBuffer] : nil;
        if (cb != nil) {
            g_rp.m_sched = class_getInstanceMethod([cb class], @selector(waitUntilScheduled));
            if (g_rp.m_sched != NULL) {
                g_rp.orig_sched = (RpVoidImp_)method_setImplementation(g_rp.m_sched, (IMP)rp_swiz_sched);
            }
        }
        [q release];
    }
}

static void rp_hooks_remove(void)
{
    atomic_store(&g_rp.active, false);
    if (g_rp.m_next != NULL && g_rp.orig_next != NULL) (void)method_setImplementation(g_rp.m_next, (IMP)g_rp.orig_next);
    if (g_rp.m_sched != NULL && g_rp.orig_sched != NULL) (void)method_setImplementation(g_rp.m_sched, (IMP)g_rp.orig_sched);
    if (g_rp.m_present != NULL && g_rp.orig_present != NULL) (void)method_setImplementation(g_rp.m_present, (IMP)g_rp.orig_present);
    if (g_rp.m_addph != NULL && g_rp.orig_addph != NULL) (void)method_setImplementation(g_rp.m_addph, (IMP)g_rp.orig_addph);
    memset(&g_rp, 0, sizeof(g_rp));
}

static void rp_hooks_reset(bool standin, int64_t delay_ns)
{
    atomic_store(&g_rp.active, false);
    g_rp.standin = standin;
    g_rp.standin_delay_ns = delay_ns;
    g_rp.next_ns = g_rp.sched_ns = g_rp.present_ns = 0;
    g_rp.next_calls = g_rp.sched_calls = g_rp.present_calls = 0u;
    atomic_store(&g_rp.ph_added, 0u);
    atomic_store(&g_rp.ph_fired, 0u);
    atomic_store(&g_rp.ph_seen, 0u);
    atomic_store(&g_rp.ph_dropped, 0u);
    atomic_store(&g_rp.active, true);
}

typedef struct RpDrag {
    CocoaFx *f;
    LnvPlatformWindow *w;
    LnvGpuSwapchain *sc;
    bool call_wait;
    double x, y;
    atomic_bool done;
    int64_t first_ns, last_ns;
    int64_t sum_gap_ns, max_gap_ns;
    int64_t sum_wait_ns, max_wait_ns;
    int64_t sum_resize_ns, sum_acquire_ns, sum_draw_ns, sum_present_ns, sum_end_ns, max_step_ns;
    uint32_t steps, gaps, together;
    int32_t last_pw, last_ph;
    uint32_t unique_sizes;
} RpDrag;

static void rp_live(void *user, LnvPlatform *p, uint32_t window)
{
    RpDrag *u = (RpDrag *)user;
    LnvEvent e;
    int32_t pw = 0, ph = 0;
    int64_t t0, t1, t2, t3, t4, t5, t6;
    LnvGpuTexture back = {0};
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
    LnvNativeSurface s;
    bool tx = false;
    while (lnv_platform_poll_event(p, &e)) {}
    if (window != lnv_platform_window_id(u->w)) return;

    t0 = lnv_time_now_ns();
    if (u->steps == 0u) {
        u->first_ns = t0;
    } else {
        const int64_t gap = t0 - u->last_ns;
        u->sum_gap_ns += gap;
        if (gap > u->max_gap_ns) u->max_gap_ns = gap;
        u->gaps += 1u;
    }
    u->last_ns = t0;

    lnv_platform_window_pixel_size(u->w, &pw, &ph);
    if (pw != u->last_pw || ph != u->last_ph) {
        u->last_pw = pw;
        u->last_ph = ph;
        u->unique_sizes += 1u;
    }
    if (lnv_platform_window_native_surface(u->w, &s) == LNV_OK && s.layer != NULL) {
        tx = ((CAMetalLayer *)s.layer).presentsWithTransaction ? true : false;
        u->together += tx ? 1u : 0u;
    }

    if (u->call_wait) {
        LNV_CHECK_OK(lnv_gpu_swapchain_wait(u->sc, 2 * LNV_NS_PER_SEC));
    }
    t1 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_gpu_swapchain_resize(u->sc, (uint32_t)pw, (uint32_t)ph));
    t2 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_gpu_begin_frame(u->f->dev, NULL) == LNV_OK);
    LNV_REQUIRE(lnv_gpu_swapchain_acquire(u->sc, &back) == LNV_OK);
    t3 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_gpu_acquire_command_buffer(u->f->dev, &cmd) == LNV_OK);
    memset(&att, 0, sizeof(att));
    att.texture = back;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[1] = 0.5f;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1u;
    lnv_gpu_cmd_begin_render_pass(cmd, &rp);
    lnv_gpu_cmd_end_render_pass(cmd);
    LNV_CHECK_OK(lnv_gpu_submit(u->f->dev, cmd));
    t4 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_gpu_swapchain_present(u->sc));
    t5 = lnv_time_now_ns();
    LNV_CHECK_OK(lnv_gpu_end_frame(u->f->dev));
    t6 = lnv_time_now_ns();

    u->sum_wait_ns += t1 - t0;
    if (t1 - t0 > u->max_wait_ns) u->max_wait_ns = t1 - t0;
    u->sum_resize_ns += t2 - t1;
    u->sum_acquire_ns += t3 - t2;
    u->sum_draw_ns += t4 - t3;
    u->sum_present_ns += t5 - t4;
    u->sum_end_ns += t6 - t5;
    if (t6 - t0 > u->max_step_ns) u->max_step_ns = t6 - t0;
    if (u->steps < 12u) {
        printf("    step %2u (%4dx%4d tx=%d): wait=%.2f acq=%.2f draw=%.2f pres=%.2f end=%.2f total=%.2f ms\n",
               u->steps, (int)pw, (int)ph, tx ? 1 : 0, (double)(t1 - t0) / 1e6, (double)(t3 - t2) / 1e6,
               (double)(t4 - t3) / 1e6, (double)(t5 - t4) / 1e6, (double)(t6 - t5) / 1e6, (double)(t6 - t0) / 1e6);
    }
    u->steps += 1u;
}

static void *rp_hand(void *user)
{
    RpDrag *u = (RpDrag *)user;
    int i;
    mac_mouse(kCGEventMouseMoved, u->x, u->y);
    usleep(150000);
    mac_mouse(kCGEventLeftMouseDown, u->x, u->y);
    usleep(40000);
    for (i = 1; i <= 120; ++i) {
        const double far = (i <= 60 ? i : 120 - i) * 4.0;
        mac_mouse(kCGEventLeftMouseDragged, u->x + far, u->y - far / 4.0);
        usleep(8000);
    }
    mac_mouse(kCGEventLeftMouseUp, u->x, u->y);
    atomic_store(&u->done, true);
    return NULL;
}

static void rp_run_case(CocoaFx *f, LnvPlatformWindow *w, NSWindow *ns, LnvGpuSwapchain *sc,
                        const char *label, bool call_wait, bool standin, int64_t delay_ns, int64_t max_allowed_wait_ns)
{
    RpDrag u;
    pthread_t hand;
    double elapsed_s;
    memset(&u, 0, sizeof(u));
    u.f = f;
    u.w = w;
    u.sc = sc;
    u.call_wait = call_wait;

    /* Warm up normal frames first so standin marks the display as active (not silent). */
    [ns setFrame:NSMakeRect(160, 260, 420, 300) display:YES];
    [ns orderFrontRegardless];
    fx_run(f, 100);
    rp_hooks_reset(standin, delay_ns);
    fx_fill(f, sc, 0.0f, 0.5f, 0.0f, 1.0f);
    fx_run(f, 100);
    rp_hooks_reset(standin, delay_ns);

    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f->p, rp_live, &u));
    u.x = NSMaxX(ns.frame) - 2.0;
    u.y = NSMinY(ns.frame) + 2.0;
    LNV_REQUIRE(pthread_create(&hand, NULL, rp_hand, &u) == 0);
    while (!atomic_load(&u.done)) fx_run(f, 10);
    (void)pthread_join(hand, NULL);
    fx_run(f, 150);
    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f->p, NULL, NULL));
    atomic_store(&g_rp.active, false);

    elapsed_s = u.gaps > 0u ? (double)(u.last_ns - u.first_ns) / 1e9 : 0.0;
    printf("  [%s] steps=%u (uniq=%u, tx=%u) rate=%.1f/s gap(avg=%.2f max=%.2f ms) "
           "wait(avg=%.2f max=%.2f) acq=%.2f nextDrawable=%.2f(%u) draw=%.2f pres=%.2f "
           "waitSched=%.2f(%u) drwPres=%.2f(%u) end=%.2f maxStep=%.2f ms | ph(add=%u fire=%u seen=%u drop=%u)\n",
           label, u.steps, u.unique_sizes, u.together, elapsed_s > 0.0 ? (double)u.gaps / elapsed_s : 0.0,
           u.gaps > 0u ? (double)u.sum_gap_ns / u.gaps / 1e6 : 0.0, (double)u.max_gap_ns / 1e6,
           u.steps > 0u ? (double)u.sum_wait_ns / u.steps / 1e6 : 0.0, (double)u.max_wait_ns / 1e6,
           u.steps > 0u ? (double)u.sum_acquire_ns / u.steps / 1e6 : 0.0,
           g_rp.next_calls > 0u ? (double)g_rp.next_ns / g_rp.next_calls / 1e6 : 0.0, g_rp.next_calls,
           u.steps > 0u ? (double)u.sum_draw_ns / u.steps / 1e6 : 0.0,
           u.steps > 0u ? (double)u.sum_present_ns / u.steps / 1e6 : 0.0,
           g_rp.sched_calls > 0u ? (double)g_rp.sched_ns / g_rp.sched_calls / 1e6 : 0.0, g_rp.sched_calls,
           g_rp.present_calls > 0u ? (double)g_rp.present_ns / g_rp.present_calls / 1e6 : 0.0, g_rp.present_calls,
           u.steps > 0u ? (double)u.sum_end_ns / u.steps / 1e6 : 0.0, (double)u.max_step_ns / 1e6,
           atomic_load(&g_rp.ph_added), atomic_load(&g_rp.ph_fired), atomic_load(&g_rp.ph_seen), atomic_load(&g_rp.ph_dropped));
    LNV_CHECK(u.steps >= 5u);
    LNV_CHECK_EQ_U64(u.together, u.steps);
    if (max_allowed_wait_ns > 0) LNV_CHECK(u.max_wait_ns < max_allowed_wait_ns);
}

static void test_cocoa_resize_pace(void)
{
    CocoaFx f;
    LnvPlatformWindow *w;
    LnvGpuSwapchain *sc;
    NSWindow *ns;
    LnvNativeSurface s;
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LNV_REQUIRE(fx_init(&f));
    if (!on_("LNV_TEST_MOUSE")) {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        fx_done(&f);
        return;
    }
    d.title = "Resize pace";
    d.width = 420;
    d.height = 300;
    d.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &w) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &s) == LNV_OK);
    ns = ((NSView *)s.window).window;
    [ns setFrameOrigin:NSMakePoint(160, 260)];
    [ns orderFrontRegardless];
    fx_run(&f, 200);
    sc = fx_swapchain(&f, w, LNV_GPU_ALPHA_OPAQUE);
    LNV_REQUIRE(sc != NULL);
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &s) == LNV_OK);

    rp_hooks_install((CAMetalLayer *)s.layer);
    /* 1A: raw platform+GPU with swapchain_wait (as in test_cocoa_ground), real VM presentedHandler. */
    rp_run_case(&f, w, ns, sc, "raw+wait vm", true, false, 7 * LNV_NS_PER_MS, 25 * LNV_NS_PER_MS);
    /* 1B: raw platform+GPU with swapchain_wait, stand-in real-display presentedHandler (fires only after tx commit + 18 ms). */
    rp_run_case(&f, w, ns, sc, "raw+wait standin", true, true, 18 * LNV_NS_PER_MS, 15 * LNV_NS_PER_MS);
    /* 1C: raw platform+GPU without swapchain_wait (as in lnv_app_live_resize_), stand-in real-display presentedHandler. */
    rp_run_case(&f, w, ns, sc, "raw-nowait standin", false, true, 18 * LNV_NS_PER_MS, 0);

    /* 1D: color-space switch with stand-in real-display presentedHandler (normal + while presentsWithTransaction is YES). */
    {
        int i;
        int64_t t_wait_sum = 0, t_wait_max = 0, t_pres_sum = 0;
        rp_hooks_reset(true, 18 * LNV_NS_PER_MS);
        fx_fill(&f, sc, 0.0f, 0.5f, 0.0f, 1.0f);
        fx_run(&f, 80);
        for (i = 0; i < 6; ++i) {
            const LnvGpuColorSpace cs = (i % 2 == 0) ? LNV_GPU_COLOR_SPACE_DISPLAY_P3 : LNV_GPU_COLOR_SPACE_SRGB;
            LnvGpuTexture back = {0};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuColorAttachment att;
            LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
            int64_t t0, t1, t2, t3;
            t0 = lnv_time_now_ns();
            LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2 * LNV_NS_PER_SEC));
            t1 = lnv_time_now_ns();
            LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, cs));
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
            memset(&att, 0, sizeof(att));
            att.texture = back;
            att.load = LNV_GPU_LOAD_CLEAR;
            att.store = LNV_GPU_STORE_STORE;
            att.clear[0] = 0.2f;
            att.clear[3] = 1.0f;
            rp.color = &att;
            rp.color_count = 1u;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            t2 = lnv_time_now_ns();
            LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
            t3 = lnv_time_now_ns();
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            t_wait_sum += t1 - t0;
            if (t1 - t0 > t_wait_max) t_wait_max = t1 - t0;
            t_pres_sum += t3 - t2;
        }
        printf("  [color-space standin] 6 switches: wait(avg=%.2f max=%.2f ms) pres(avg=%.2f ms)\n",
               (double)t_wait_sum / 6.0 / 1e6, (double)t_wait_max / 1e6, (double)t_pres_sum / 6.0 / 1e6);
        LNV_CHECK(t_wait_max < 20 * LNV_NS_PER_MS);
        /* Check that set_color_space does not clobber an externally set presentsWithTransaction (live resize). */
        ((CAMetalLayer *)s.layer).presentsWithTransaction = YES;
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_DISPLAY_P3));
        {
            LnvGpuTexture back = {0};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuColorAttachment att;
            LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
            LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
            LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
            memset(&att, 0, sizeof(att));
            att.texture = back;
            att.load = LNV_GPU_LOAD_CLEAR;
            att.store = LNV_GPU_STORE_STORE;
            att.clear[3] = 1.0f;
            rp.color = &att;
            rp.color_count = 1u;
            lnv_gpu_cmd_begin_render_pass(cmd, &rp);
            lnv_gpu_cmd_end_render_pass(cmd);
            LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
            LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
            LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            printf("  [color-space during live-resize] presentsWithTransaction after present: %d\n",
                   ((CAMetalLayer *)s.layer).presentsWithTransaction ? 1 : 0);
            LNV_CHECK(((CAMetalLayer *)s.layer).presentsWithTransaction);
        }
        ((CAMetalLayer *)s.layer).presentsWithTransaction = NO;
        LNV_CHECK_OK(lnv_gpu_swapchain_set_color_space(sc, LNV_GPU_FORMAT_UNDEFINED, LNV_GPU_COLOR_SPACE_SRGB));
        /* Finish the one-shot color-space present, then verify normal (non-transaction) KI-2271 pacing still waits. */
        fx_fill(&f, sc, 0.0f, 0.5f, 0.0f, 1.0f);
        LNV_CHECK(!((CAMetalLayer *)s.layer).presentsWithTransaction);
        rp_hooks_reset(true, 25 * LNV_NS_PER_MS);
        {
            int64_t t0, waited_ns;
            for (i = 0; i < 2; ++i) {
                LnvGpuTexture back = {0};
                LnvGpuCommandBuffer *cmd = NULL;
                LnvGpuColorAttachment att;
                LnvGpuRenderPassDesc rp = lnv_gpu_render_pass_desc_default();
                LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2 * LNV_NS_PER_SEC));
                LNV_REQUIRE(lnv_gpu_begin_frame(f.dev, NULL) == LNV_OK);
                LNV_REQUIRE(lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK);
                LNV_REQUIRE(lnv_gpu_acquire_command_buffer(f.dev, &cmd) == LNV_OK);
                memset(&att, 0, sizeof(att));
                att.texture = back;
                att.load = LNV_GPU_LOAD_CLEAR;
                att.store = LNV_GPU_STORE_STORE;
                att.clear[2] = 0.5f;
                att.clear[3] = 1.0f;
                rp.color = &att;
                rp.color_count = 1u;
                lnv_gpu_cmd_begin_render_pass(cmd, &rp);
                lnv_gpu_cmd_end_render_pass(cmd);
                LNV_CHECK_OK(lnv_gpu_submit(f.dev, cmd));
                LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
                LNV_CHECK_OK(lnv_gpu_end_frame(f.dev));
            }
            t0 = lnv_time_now_ns();
            LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2 * LNV_NS_PER_SEC));
            waited_ns = lnv_time_now_ns() - t0;
            printf("  [normal pacing standin] 3rd frame waited %.2f ms (expect >= 15 ms) | ph(add=%u fire=%u seen=%u)\n",
                   (double)waited_ns / 1e6, atomic_load(&g_rp.ph_added), atomic_load(&g_rp.ph_fired),
                   atomic_load(&g_rp.ph_seen));
            LNV_CHECK_EQ_U64(atomic_load(&g_rp.ph_added), 2u);
            LNV_CHECK(atomic_load(&g_rp.ph_fired) >= 1u);
            LNV_CHECK(waited_ns >= 15 * LNV_NS_PER_MS && waited_ns < 90 * LNV_NS_PER_MS);
            fx_run(&f, 80);
        }
    }

    rp_hooks_remove();
    lnv_gpu_swapchain_destroy(sc);
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

static LnvPlatformWindow *fx_quiet(CocoaFx *f, LnvPlatformWindowFlags flags, LnvPlatformWindow *parent, NSWindow **ns)
{
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvNativeSurface s;
    d.title = "Quiet";
    d.width = 300;
    d.height = 200;
    d.parent = parent;
    d.flags = flags | LNV_PLATFORM_WINDOW_NO_ACTIVATE | LNV_PLATFORM_WINDOW_HIDDEN;
    *ns = nil;
    if (lnv_platform_window_create(f->p, &d, &w) != LNV_OK || lnv_platform_window_native_surface(w, &s) != LNV_OK) {
        printf("  %s\n", lnv_context_last_error(f->ctx));
        return NULL;
    }
    *ns = ((NSView *)s.window).window;
    [*ns setFrameOrigin:NSMakePoint(200, 320)];
    return w;
}

/* A window comes and goes a moment after the call. */
static bool fx_is_top(CocoaFx *f, double x, double y, NSInteger number, bool yes)
{
    int i;
    for (i = 0; i < 20 && (fx_top_at(x, y) == number) != yes; ++i) fx_run(f, 100);
    if (i == 20) {
        printf("  number %d, the one at the place %d, the one below %d;", (int)number, (int)fx_top_at(x, y), (int)f->below.windowNumber);
        mac_say_who(yes ? "it is not on top; at" : "it is still on top; at", x, y);
    }
    return i < 20;
}

/* NSApp.active says yes as soon as a window of ours has the keyboard, also such a one. This is the program that the menu bar belongs to. */
static bool fx_in_front(void)
{
    return NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == getpid();
}

static void fx_who(const CocoaFx *f, Other *o, NSWindow *ns, const char *when)
{
    const char *c;
    other_hear(o);
    printf("  %s: %.0f x %.0f, active %d, key %d, can be %d, style 0x%lx, in front %s, gained %u, lost %u, pressed %u, keys %u, the other one: ", when, ns.contentView.bounds.size.width, ns.contentView.bounds.size.height, NSApp.active, ns.keyWindow, ns.canBecomeKeyWindow,
           (unsigned long)ns.styleMask, NSWorkspace.sharedWorkspace.frontmostApplication.localizedName.UTF8String, f->gained, f->lost, f->pressed, f->keys);
    for (c = o->said; *c != '\0'; ++c) (void)putchar(*c == '\n' ? '|' : *c);
    (void)putchar('\n');
}

static void test_cocoa_no_activate(void)
{
    static const LnvPlatformWindowFlags k_flags[] = {
        LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP,
        0u,
        LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME | LNV_PLATFORM_WINDOW_TRANSPARENT,
    };
    static Other o;
    static const char *const k_other[] = {"keys", "plain", NULL};
    CocoaFx f;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    size_t i;
    LNV_REQUIRE(fx_init(&f));
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK(cx.window_no_activate);
    if (!on_("LNV_TEST_MOUSE")) {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        fx_done(&f);
        return;
    }
    LNV_REQUIRE(other_start(&o, k_other));
    LNV_CHECK(fx_wait_other(&f, &o, "ready") && fx_wait_other(&f, &o, "has the keyboard"));
    LNV_CHECK(!fx_in_front());
    for (i = 0u; i < LNV_ARRAY_COUNT(k_flags); ++i) {
        const int failed = lnv_test_current_failed();
        NSWindow *ns;
        LnvPlatformWindow *w = fx_quiet(&f, k_flags[i], NULL, &ns);
        int32_t width = 0, height = 0;
        int wait;
        double x, y;
        LNV_REQUIRE(w != NULL);
        x = NSMidX(ns.frame);
        y = NSMidY(ns.frame);
        fx_forget(&f, &o);
        lnv_platform_window_size(w, &width, &height);
        LNV_CHECK(width == 300 && height == 200 && ns.contentView.bounds.size.width == 300.0 && ns.contentView.bounds.size.height == 200.0);
        LNV_CHECK([ns.title isEqualToString:@"Quiet"]);
        LNV_CHECK(((ns.styleMask & NSWindowStyleMaskTitled) != 0u) == (i == 1u));
        LNV_CHECK(((ns.styleMask & NSWindowStyleMaskResizable) != 0u) == (i == 2u));
        LNV_CHECK(!ns.visible);

        /* Shown: it lies on top, and the keyboard stays where it is. */
        LNV_CHECK_OK(lnv_platform_window_show(w));
        fx_run(&f, 200);
        LNV_CHECK(ns.visible && fx_is_top(&f, x, y, ns.windowNumber, true));
        LNV_CHECK(!fx_in_front() && !ns.keyWindow);

        /* The mouse: moves and clicks arrive, the first one as well. */
        mac_mouse(kCGEventMouseMoved, x - 20, y);
        fx_run(&f, 100);
        mac_mouse(kCGEventMouseMoved, x + 20, y);
        fx_run(&f, 100);
        LNV_CHECK(f.moved > 0u);
        mac_mouse(kCGEventMouseMoved, x, NSMinY(ns.frame) - 60.0);
        fx_run(&f, 200);
        LNV_CHECK(f.left == 1u);
        fx_click(&f, x, y);
        fx_click(&f, x + 10, y);
        LNV_CHECK_EQ_U64(f.pressed, 2u);
        LNV_CHECK(!fx_in_front() && !ns.keyWindow && f.gained == 0u);
        mac_key(0);
        LNV_CHECK(fx_wait_other(&f, &o, "key a"));
        LNV_CHECK(f.keys == 0u && !other_said(&o, "has lost it"));

        /* Asked for: the keys go to it, and the other program still is the one in front. */
        LNV_CHECK_OK(lnv_platform_window_raise(f.p, w, NULL));
        LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, (LnvRect){10.0f, 10.0f, 1.0f, 16.0f}));
        fx_run(&f, 200);
        fx_who(&f, &o, ns, "raised");
        LNV_CHECK(ns.keyWindow && !fx_in_front() && f.gained == 1u);
        fx_forget(&f, &o);
        mac_key(11);
        fx_run(&f, 300);
        LNV_CHECK(f.keys == 1u && strcmp(f.text, "b") == 0);
        LNV_CHECK(!other_said(&o, "key b"));

        /* The user goes back to the other one. A click here does not take the keyboard again. */
        fx_click(&f, 660, 420);
        fx_who(&f, &o, ns, "the other one clicked");
        LNV_CHECK(!ns.keyWindow && f.lost == 1u);
        LNV_CHECK(fx_wait_other(&f, &o, "down"));
        [ns orderFrontRegardless];
        fx_forget(&f, &o);
        fx_click(&f, x, y);
        fx_who(&f, &o, ns, "clicked again");
        mac_key(8);
        LNV_CHECK(fx_wait_other(&f, &o, "key c"));
        LNV_CHECK(f.pressed == 1u && f.keys == 0u && !ns.keyWindow && !fx_in_front());
        LNV_CHECK(!other_said(&o, "has lost it"));

        /* SDL writes the style anew with all of these. Full screen is a space of its own, and there the program is in front. */
        LNV_CHECK_OK(lnv_platform_window_hide(w));
        fx_run(&f, 100);
        LNV_CHECK(!ns.visible);
        LNV_CHECK_OK(lnv_platform_window_show(w));
        LNV_CHECK_OK(lnv_platform_window_set_size(w, 320, 220));
        fx_run(&f, 200);
        LNV_CHECK(!fx_in_front() && !ns.keyWindow);
        LNV_CHECK_OK(lnv_platform_window_set_fullscreen(w, true));
        fx_run(&f, 1500);
        fx_who(&f, &o, ns, "full screen");
        LNV_CHECK(NSEqualSizes(ns.frame.size, ns.screen.frame.size));
        LNV_CHECK_OK(lnv_platform_window_set_fullscreen(w, false));
        for (wait = 0; wait < 50 && ns.contentView.bounds.size.width != 320.0; ++wait) fx_run(&f, 100);
        fx_run(&f, 500);
        fx_who(&f, &o, ns, "and back");
        LNV_CHECK(ns.contentView.bounds.size.width == 320.0 && ns.contentView.bounds.size.height == 220.0);      /* KI-2303 */
        LNV_CHECK((ns.styleMask & NSWindowStyleMaskNonactivatingPanel) != 0u);
        LNV_CHECK(((ns.styleMask & NSWindowStyleMaskTitled) != 0u) == (i == 1u));
        if (i == 1u) {
            [ns performClose:nil];
            fx_run(&f, 100);
            LNV_CHECK_EQ_U64(f.closes, 1u);
        }
        lnv_platform_window_destroy(w);
        fx_click(&f, 660, 420);                            /* the other program is in front again */
        LNV_CHECK(!fx_in_front());
        if (lnv_test_current_failed() != failed) printf("  in case %d\n", (int)i);
    }

    /* Another window of ours has the keyboard, and keeps it. */
    {
        NSWindow *ns, *ns2, *ns3;
        LnvPlatformWindow *w = fx_window(&f, 0u, &ns), *q, *q2;
        LNV_REQUIRE(w != NULL);
        LNV_CHECK(fx_front(&f, w, ns));
        q = fx_quiet(&f, LNV_PLATFORM_WINDOW_BORDERLESS, w, &ns2);
        q2 = fx_quiet(&f, LNV_PLATFORM_WINDOW_BORDERLESS, NULL, &ns3);
        LNV_REQUIRE(q != NULL && q2 != NULL);
        [ns3 setFrameOrigin:NSMakePoint(200, 80)];
        LNV_CHECK_OK(lnv_platform_window_show(q));
        LNV_CHECK_OK(lnv_platform_window_show(q2));
        fx_forget(&f, &o);
        fx_click(&f, NSMidX(ns2.frame), NSMidY(ns2.frame));
        fx_click(&f, NSMidX(ns3.frame), NSMidY(ns3.frame));
        LNV_CHECK(f.pressed == 2u && ns.keyWindow && NSApp.keyWindow == ns && f.lost == 0u && f.gained == 0u);
        mac_key(0);
        fx_run(&f, 200);
        LNV_CHECK_EQ_U64(f.keys, 1u);
        /* The parent goes first: the child stays, as everywhere, and goes when it is told to. */
        {
            const NSInteger number = ns2.windowNumber;
            lnv_platform_window_destroy(w);
            fx_run(&f, 100);
            LNV_CHECK(ns2.parentWindow == nil && fx_is_top(&f, 350, 420, number, true));
            lnv_platform_window_destroy(q);
            LNV_CHECK(fx_is_top(&f, 350, 420, number, false));
        }
        lnv_platform_window_destroy(q2);
    }
    fx_end_other(&f, &o);
    fx_done(&f);
}

/* Over a window of another program that fills the screen, and on a second screen with twice the pixels. */
static void test_cocoa_no_activate_over(void)
{
    static Other o;
    static const char *const k_other[] = {"keys", "full", NULL}, *const k_plain[] = {"keys", "plain", NULL};
    CocoaFx f;
    NSWindow *ns;
    LnvPlatformWindow *w;
    id second;
    LNV_REQUIRE(fx_init(&f));
    if (!on_("LNV_TEST_MOUSE")) {
        printf("  skip: LNV_TEST_MOUSE=1 lets the mouse move\n");
        fx_done(&f);
        return;
    }
    w = fx_quiet(&f, LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP, NULL, &ns);
    LNV_REQUIRE(w != NULL);
    LNV_REQUIRE(other_start(&o, k_other));
    LNV_CHECK(fx_wait_other(&f, &o, "ready"));
    if (fx_wait_other(&f, &o, "full")) {
        fx_run(&f, 500);
        LNV_CHECK_OK(lnv_platform_window_show(w));
        fx_run(&f, 500);
        LNV_CHECK(fx_top_at(350, 420) == ns.windowNumber && ns.onActiveSpace);
        if (fx_top_at(350, 420) != ns.windowNumber) mac_say_who("over the full screen", 350, 420);
        fx_forget(&f, &o);
        fx_click(&f, 350, 420);
        mac_key(0);
        LNV_CHECK(fx_wait_other(&f, &o, "key a"));
        LNV_CHECK(f.pressed == 1u && !fx_in_front() && !ns.keyWindow);
    }
    fx_end_other(&f, &o);
    fx_run(&f, 1000);
    LNV_REQUIRE(other_start(&o, k_plain));
    LNV_CHECK(fx_wait_other(&f, &o, "has the keyboard"));

    second = mac_screen_add(900u, 600u, true);
    fx_run(&f, 1500);
    printf("  screens: %d\n", (int)NSScreen.screens.count);
    if (second != nil && NSScreen.screens.count > 1u) {
        NSScreen *s = NSScreen.screens.lastObject;
        int32_t pw = 0, ph = 0;
        printf("  the second one: %.0f x %.0f, %.0f pixels to a point\n", s.frame.size.width, s.frame.size.height, s.backingScaleFactor);
        [ns setFrameOrigin:NSMakePoint(NSMinX(s.frame) + 100.0, NSMinY(s.frame) + 100.0)];
        fx_run(&f, 500);
        lnv_platform_window_pixel_size(w, &pw, &ph);
        LNV_CHECK(ns.screen == s);
        LNV_CHECK(pw == (int32_t)(300.0 * s.backingScaleFactor) && ph == (int32_t)(200.0 * s.backingScaleFactor));
        f.pressed = 0u;
        fx_click(&f, NSMidX(ns.frame), NSMidY(ns.frame));
        fx_who(&f, &o, ns, "on the second screen");
        LNV_CHECK(f.pressed == 1u && !fx_in_front() && !ns.keyWindow);
    } else {
        printf("  not tested: there is no second screen here\n");
    }
    fx_end_other(&f, &o);
    lnv_platform_window_destroy(w);
    [second release];
    fx_run(&f, 500);
    fx_done(&f);
}

static void *send_signal(void *sig)
{
    lnv_sleep_ns(500 * LNV_NS_PER_MS);
    (void)kill(getpid(), *(const int *)sig);
    return NULL;
}

/* KI-2305: `kill` ends a program that waits and has nothing to do. Without a window SDL does not wait in AppKit. */
static void test_cocoa_signal(void)
{
    static const int k_signals[] = {SIGTERM, SIGINT};
    CocoaFx f;
    LnvPlatformWindow *w;
    NSWindow *ns = nil;
    size_t i;
    LNV_REQUIRE(fx_init(&f));
    w = fx_quiet(&f, LNV_PLATFORM_WINDOW_BORDERLESS, NULL, &ns);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK_OK(lnv_platform_window_show(w));
    fx_run(&f, 1000);
    for (i = 0u; i < 2u; ++i) {
        const int64_t begin = lnv_time_now_ns();
        int64_t took;
        bool quit = false;
        pthread_t t;
        LNV_REQUIRE(pthread_create(&t, NULL, send_signal, (void *)(uintptr_t)&k_signals[i]) == 0);
        while (!quit && lnv_time_now_ns() - begin < 9000 * LNV_NS_PER_MS) {
            LnvEvent e;
            quit = lnv_platform_wait_event(f.p, 8000 * LNV_NS_PER_MS, &e) && e.type == LNV_EVENT_QUIT_REQUESTED;
        }
        took = lnv_time_now_ns() - begin;
        (void)pthread_join(t, NULL);
        printf("  signal %d: the event came after %d ms\n", k_signals[i], (int)(took / LNV_NS_PER_MS));
        LNV_CHECK(quit && took < 4000 * LNV_NS_PER_MS);
    }
    lnv_platform_window_destroy(w);
    fx_done(&f);
}

LNV_TEST_SUITE(window_cocoa) = {
    {"conformance.platform.cocoa.transparent", test_cocoa_transparent},
    {"conformance.platform.cocoa.material", test_cocoa_material},
    {"conformance.platform.cocoa.fullscreen", test_cocoa_fullscreen},
    {"conformance.platform.cocoa.click_through", test_cocoa_click_through},
    {"conformance.platform.cocoa.release_behind", test_cocoa_release_behind},
    {"conformance.platform.cocoa.release_behind_two", test_cocoa_release_behind_two},
    {"conformance.platform.cocoa.release_late", test_cocoa_release_late},
    {"conformance.platform.cocoa.release_gone", test_cocoa_release_gone},
    {"conformance.platform.cocoa.ground", test_cocoa_ground},
    {"conformance.platform.cocoa.resize_pace", test_cocoa_resize_pace},
    {"conformance.platform.cocoa.no_activate", test_cocoa_no_activate},
    {"conformance.platform.cocoa.no_activate_over", test_cocoa_no_activate_over},
    {"conformance.platform.cocoa.signal", test_cocoa_signal},
};
LNV_TEST_SUITE_COUNT(window_cocoa);
