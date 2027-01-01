/*
 * What macOS does where Apple's documentation says nothing: asked of the system itself, on GitHub's Mac (task T7-MAC-01).
 * SPDX-License-Identifier: MIT
 *
 * It opens windows, moves the mouse and clicks, so it is for a machine without a person:
 *     gh workflow run macos.yml --ref <branch> -f some="lnv_macos_facts all"
 * Groups: system capture material title focus drag types cancel board wait. Nothing in Lunivect depends on it; what it has answered is in
 * docs/rfc/0040 section 16.2 and docs/rfc/0030 section 8.
 */
#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>
#import <dlfcn.h>
#import <mach/mach_time.h>
#import <objc/message.h>
#import <objc/runtime.h>
#import <pthread.h>
#import <signal.h>
#import <spawn.h>
#import <sys/stat.h>

#if defined(LNV_FACTS_SDL3)
#  import <SDL3/SDL.h>
#endif

extern char **environ;

static const char *g_self;
static double g_screen_h;
static double g_scale = 1.0;
static pid_t g_other;

static double now_s(void)
{
    return [NSProcessInfo processInfo].systemUptime;
}

static void pump(double seconds)
{
    const double end = now_s() + seconds;
    while (now_s() < end) {
        @autoreleasepool {
            NSEvent *ev = [NSApp nextEventMatchingMask:NSEventMaskAny
                                             untilDate:[NSDate dateWithTimeIntervalSinceNow:0.01]
                                                inMode:NSDefaultRunLoopMode
                                               dequeue:YES];
            if (ev != nil) [NSApp sendEvent:ev];
        }
    }
}

/* ==== Pictures ================================================================================= */

typedef CGImageRef (*CaptureFn)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);

static CGImageRef shot(NSRect r, CGWindowListOption option, CGWindowID id)
{
    CaptureFn fn = (CaptureFn)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    if (fn == NULL) return NULL;
    return fn(CGRectMake(r.origin.x, g_screen_h - NSMaxY(r), r.size.width, r.size.height), option, id, kCGWindowImageDefault);
}

/* The colour at a share of the picture, 0 .. 1 from the left and the top. */
static NSString *at(CGImageRef img, double fx, double fy)
{
    unsigned char px[4] = {0};
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = CGBitmapContextCreate(px, 1, 1, 8, 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    const double w = (double)CGImageGetWidth(img), h = (double)CGImageGetHeight(img);
    CGContextDrawImage(c, CGRectMake(-floor(fx * w), -(h - 1.0 - floor(fy * h)), w, h), img);
    CGContextRelease(c);
    CGColorSpaceRelease(cs);
    return [NSString stringWithFormat:@"(%u %u %u %u)", px[0], px[1], px[2], px[3]];
}

static void save(CGImageRef img, NSString *name)
{
    NSBitmapImageRep *rep;
    if (img == NULL) return;
    (void)mkdir("facts", 0777);
    rep = [[[NSBitmapImageRep alloc] initWithCGImage:img] autorelease];
    [[rep representationUsingType:NSBitmapImageFileTypePNG properties:@{}] writeToFile:[NSString stringWithFormat:@"facts/%@.png", name] atomically:NO];
}

/* ==== Windows ================================================================================== */

static NSWindow *plain(NSRect r, NSColor *color, NSWindowStyleMask mask)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:r styleMask:mask backing:NSBackingStoreBuffered defer:NO];
    w.releasedWhenClosed = NO;
    w.backgroundColor = color;
    w.opaque = color.alphaComponent >= 1.0;
    w.hasShadow = NO;
    return w;
}

@interface Half : NSView            /* blue on the left, white on the right */
@end
@implementation Half
- (void)drawRect:(NSRect)r
{
    (void)r;
    [[NSColor colorWithSRGBRed:0 green:0 blue:1 alpha:1] setFill];
    NSRectFill(NSMakeRect(0, 0, self.bounds.size.width / 2.0, self.bounds.size.height));
    [[NSColor whiteColor] setFill];
    NSRectFill(NSMakeRect(self.bounds.size.width / 2.0, 0, self.bounds.size.width / 2.0, self.bounds.size.height));
}
@end

/* ==== The mouse ================================================================================ */

static void mouse(CGEventType type, double x, double y)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(x, g_screen_h - y), kCGMouseButtonLeft);
    if (type != kCGEventMouseMoved) CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static void click(double x, double y)
{
    mouse(kCGEventMouseMoved, x, y);
    pump(0.1);
    mouse(kCGEventLeftMouseDown, x, y);
    pump(0.05);
    mouse(kCGEventLeftMouseUp, x, y);
    pump(0.4);
}

/* ==== system =================================================================================== */

static void facts_system(void)
{
    NSString *v = [NSProcessInfo processInfo].operatingSystemVersionString;
    typedef bool (*Ask)(void);
    Ask capture = (Ask)dlsym(RTLD_DEFAULT, "CGPreflightScreenCaptureAccess"), post = (Ask)dlsym(RTLD_DEFAULT, "CGPreflightPostEventAccess");
    Ask listen = (Ask)dlsym(RTLD_DEFAULT, "CGPreflightListenEventAccess"), trusted = (Ask)dlsym(RTLD_DEFAULT, "AXIsProcessTrusted");
    printf("== system\n  %s, screen %.0f x %.0f at %.0f\n", v.UTF8String, NSScreen.mainScreen.frame.size.width, g_screen_h, g_scale);
    printf("  may capture %d, post events %d, listen %d, trusted %d\n", capture != NULL && capture(), post != NULL && post(),
           listen != NULL && listen(), trusted != NULL && trusted());
    printf("  reduce transparency %d, contrast %d, dark %s\n", NSWorkspace.sharedWorkspace.accessibilityDisplayShouldReduceTransparency,
           NSWorkspace.sharedWorkspace.accessibilityDisplayShouldIncreaseContrast, NSApp.effectiveAppearance.name.UTF8String);
    printf("  CGWindowListCreateImage %d, NSGlassEffectView %d, NSGlassEffectContainerView %d\n", dlsym(RTLD_DEFAULT, "CGWindowListCreateImage") != NULL,
           NSClassFromString(@"NSGlassEffectView") != nil, NSClassFromString(@"NSGlassEffectContainerView") != nil);
    if ([NSPasteboard.generalPasteboard respondsToSelector:NSSelectorFromString(@"accessBehavior")]) {
        printf("  the clipboard may be read: accessBehavior %ld\n", (long)[[NSPasteboard.generalPasteboard valueForKey:@"accessBehavior"] integerValue]);
    }
    printf("  active %d, front %s\n", NSApp.active, NSWorkspace.sharedWorkspace.frontmostApplication.localizedName.UTF8String);
}

/* ==== capture ================================================================================== */

static void facts_capture(void)
{
    const NSRect r = NSMakeRect(200, 300, 200, 200);
    NSWindow *below = plain(r, [NSColor colorWithSRGBRed:0 green:0 blue:1 alpha:1], NSWindowStyleMaskBorderless), *above;
    CAMetalLayer *metal = [CAMetalLayer layer];
    CGImageRef img;
    printf("== capture: a window that lets half of a blue one through\n");
    above = plain(r, NSColor.clearColor, NSWindowStyleMaskBorderless);
    above.contentView.wantsLayer = YES;
    above.contentView.layer.backgroundColor = [NSColor colorWithSRGBRed:1 green:0 blue:0 alpha:0.5].CGColor;
    [below orderFrontRegardless];
    [above orderFrontRegardless];
    pump(0.5);
    img = shot(r, kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    printf("  the screen there: %s\n", img != NULL ? at(img, 0.5, 0.5).UTF8String : "no picture");
    save(img, @"capture-screen");
    if (img != NULL) CGImageRelease(img);
    img = shot(r, kCGWindowListOptionIncludingWindow, (CGWindowID)above.windowNumber);
    printf("  the window alone: %s\n", img != NULL ? at(img, 0.5, 0.5).UTF8String : "no picture");
    if (img != NULL) CGImageRelease(img);

    /* the same with a Metal layer that has been drawn to */
    {
        typedef id (*Create)(void);
        Create create = (Create)dlsym(RTLD_DEFAULT, "MTLCreateSystemDefaultDevice");
        id<MTLDevice> device = create != NULL ? create() : nil;
        id<MTLCommandQueue> queue = [device newCommandQueue];
        int i;
        metal.device = device;
        metal.opaque = NO;
        metal.framebufferOnly = YES;
        metal.frame = above.contentView.bounds;
        metal.drawableSize = CGSizeMake(200 * g_scale, 200 * g_scale);
        above.contentView.layer.backgroundColor = NSColor.clearColor.CGColor;
        [above.contentView.layer addSublayer:metal];
        for (i = 0; i < 3; ++i) {
            @autoreleasepool {
                id<CAMetalDrawable> d = [metal nextDrawable];
                MTLRenderPassDescriptor *pass = [MTLRenderPassDescriptor renderPassDescriptor];
                id<MTLCommandBuffer> cmd = [queue commandBuffer];
                pass.colorAttachments[0].texture = d.texture;
                pass.colorAttachments[0].loadAction = MTLLoadActionClear;
                pass.colorAttachments[0].storeAction = MTLStoreActionStore;
                pass.colorAttachments[0].clearColor = MTLClearColorMake(0, 0.5, 0, 0.5);       /* premultiplied */
                [[cmd renderCommandEncoderWithDescriptor:pass] endEncoding];
                [cmd presentDrawable:d];
                [cmd commit];
                [cmd waitUntilCompleted];
            }
            pump(0.1);
        }
        pump(0.3);
        img = shot(r, kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        printf("  Metal, half of green over blue: %s\n", img != NULL ? at(img, 0.5, 0.5).UTF8String : "no picture");
        save(img, @"capture-metal");
        if (img != NULL) CGImageRelease(img);
        above.alphaValue = 0.5;
        pump(0.3);
        img = shot(r, kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
        printf("  the same at alphaValue 0.5: %s\n", img != NULL ? at(img, 0.5, 0.5).UTF8String : "no picture");
        if (img != NULL) CGImageRelease(img);
        [queue release];
        [device release];
    }
    [above close];
    [below close];
    [above release];
    [below release];
}

/* ==== material ================================================================================= */

static void material_shot(const char *name, NSView *effect, NSWindow *above, NSRect r)
{
    CGImageRef img;
    effect.frame = above.contentView.bounds;
    effect.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    [above.contentView addSubview:effect];
    pump(0.5);
    img = shot(r, kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    if (img != NULL) {
        printf("  %-28s over blue %s, over white %s, corner %s\n", name, at(img, 0.25, 0.5).UTF8String, at(img, 0.75, 0.5).UTF8String,
               at(img, 0.005, 0.005).UTF8String);
        save(img, [NSString stringWithFormat:@"material-%s", name]);
        CGImageRelease(img);
    } else {
        printf("  %-28s no picture\n", name);
    }
    [effect removeFromSuperview];
}

static void facts_material(void)
{
    static const struct { const char *name; NSInteger material; } k_all[] = {
        {"titlebar", 3}, {"menu", 5}, {"popover", 6}, {"sidebar", 7}, {"header", 10}, {"sheet", 11}, {"window", 12}, {"hud", 13},
        {"fullscreen-ui", 15}, {"tooltip", 17}, {"content", 18}, {"under-window", 21}, {"under-page", 22}};
    const NSRect r = NSMakeRect(200, 300, 300, 200);
    NSWindow *below = plain(r, NSColor.whiteColor, NSWindowStyleMaskBorderless), *above = plain(r, NSColor.clearColor, NSWindowStyleMaskBorderless);
    Class glass = NSClassFromString(@"NSGlassEffectView");
    size_t i;
    int dark;
    below.contentView = [[[Half alloc] initWithFrame:NSMakeRect(0, 0, 300, 200)] autorelease];
    [below orderFrontRegardless];
    [above orderFrontRegardless];
    for (dark = 0; dark < 2; ++dark) {
        printf("== material, %s\n", dark ? "dark" : "light");
        above.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        for (i = 0; i < sizeof(k_all) / sizeof(k_all[0]); ++i) {
            NSVisualEffectView *v = [[NSVisualEffectView alloc] initWithFrame:NSZeroRect];
            char name[64];
            v.material = (NSVisualEffectMaterial)k_all[i].material;
            v.blendingMode = NSVisualEffectBlendingModeBehindWindow;
            v.state = NSVisualEffectStateActive;
            (void)snprintf(name, sizeof(name), "%s%s", k_all[i].name, dark ? "-dark" : "");
            material_shot(name, v, above, r);
            if (k_all[i].material == 21) {
                v.state = NSVisualEffectStateInactive;
                (void)snprintf(name, sizeof(name), "%s%s-inactive", k_all[i].name, dark ? "-dark" : "");
                material_shot(name, v, above, r);
            }
            [v release];
        }
        if (glass != nil) {
            NSInteger style;
            for (style = 0; style < 2; ++style) {
                NSView *v = [[glass alloc] initWithFrame:NSZeroRect];
                char name[64];
                [v setValue:@(style) forKey:@"style"];
                [v setValue:@(0) forKey:@"cornerRadius"];
                (void)snprintf(name, sizeof(name), "glass-%ld%s", (long)style, dark ? "-dark" : "");
                material_shot(name, v, above, r);
                [v release];
            }
        }
    }
    [above close];
    [below close];
    [above release];
    [below release];
}

/* ==== title ==================================================================================== */

/* A window with a title bar whose ground is a material: what becomes of the bar. */
static void facts_title(void)
{
    static const char *const k_names[] = {"opaque", "clear, no material", "clear, material in the content", "clear, material reaches under the bar",
                                          "clear, bar transparent", "clear, glass reaches under the bar"};
    const NSRect r = NSMakeRect(200, 300, 300, 200);
    NSWindow *below = plain(NSMakeRect(180, 280, 340, 260), NSColor.whiteColor, NSWindowStyleMaskBorderless);
    int kind, dark;
    below.contentView = [[[Half alloc] initWithFrame:NSMakeRect(0, 0, 340, 260)] autorelease];
    [below orderFrontRegardless];
    printf("== title\n");
    for (dark = 0; dark < 2; ++dark) {
        for (kind = 0; kind < 6; ++kind) {
            NSWindow *w = plain(r, kind == 0 ? NSColor.windowBackgroundColor : NSColor.clearColor,
                                NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskResizable);
            NSRect f, bar;
            CGImageRef img;
            w.title = @"Title";
            w.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
            w.hasShadow = YES;
            w.contentView.wantsLayer = YES;
            f = w.contentView.bounds;
            bar = f;
            bar.size.height += w.frame.size.height - f.size.height;
            if (kind == 4) w.titlebarAppearsTransparent = YES;
            if (kind >= 2) {
                NSView *v;
                if (kind == 5) {
                    v = [[NSClassFromString(@"NSGlassEffectView") alloc] initWithFrame:bar];
                    [v setValue:@(0) forKey:@"cornerRadius"];
                } else {
                    NSVisualEffectView *e = [[NSVisualEffectView alloc] initWithFrame:kind == 2 ? f : bar];
                    e.material = (NSVisualEffectMaterial)21;
                    e.state = NSVisualEffectStateActive;
                    v = e;
                }
                [w.contentView addSubview:v];
                [v release];
            }
            [w makeKeyAndOrderFront:nil];
            pump(0.6);
            img = shot(NSMakeRect(180, 280, 340, 260), kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
            if (img != NULL) {
                const double y = 1.0 - (w.frame.origin.y + w.frame.size.height - 6.0 - 280.0) / 260.0;
                printf("  %-40s%s bar over blue %s, over white %s; content %s, %s\n", k_names[kind], dark ? " dark" : "     ", at(img, 0.35, y).UTF8String,
                       at(img, 0.8, y).UTF8String, at(img, 0.35, 0.6).UTF8String, at(img, 0.8, 0.6).UTF8String);
                save(img, [NSString stringWithFormat:@"title-%d%s", kind, dark ? "-dark" : ""]);
                CGImageRelease(img);
            }
            [w close];
            [w release];
        }
    }
    [below close];
    [below release];
}

/* ==== Another program ========================================================================== */

@interface Target : NSView {
@public
    int downs;
    int seen;
    bool can_first;
}
@end

static void say_drag(NSString *what, id<NSDraggingInfo> info)
{
    NSPoint p = info.draggingLocation;
    printf("  [%.3f %s] %s at %.0f %.0f, mask 0x%lx, main thread %d, mode %s, types %lu\n", now_s(), g_other == 0 ? "other" : "self",
           what.UTF8String, p.x, p.y, (unsigned long)info.draggingSourceOperationMask, [NSThread isMainThread],
           [NSRunLoop currentRunLoop].currentMode.UTF8String, (unsigned long)info.draggingPasteboard.types.count);
    fflush(stdout);
}

@implementation Target
- (BOOL)acceptsFirstMouse:(NSEvent *)e
{
    (void)e;
    return can_first;
}
- (void)mouseDown:(NSEvent *)e
{
    (void)e;
    downs += 1;
}
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
    NSPasteboard *pb = info.draggingPasteboard;
    const double t = now_s();
    NSString *early;
    say_drag(@"entered", info);
    for (NSString *type in pb.types) printf("    type %s\n", type.UTF8String);
    early = [pb stringForType:@"org.lunivect.facts"];
    printf("    read before it is released: %s, %.1f ms\n", early != nil ? early.UTF8String : "nothing", (now_s() - t) * 1e3);
    fflush(stdout);
    seen = 1;
    return (info.draggingSourceOperationMask & NSDragOperationCopy) != 0 ? NSDragOperationCopy : NSDragOperationGeneric;
}
- (NSDragOperation)draggingUpdated:(id<NSDraggingInfo>)info
{
    seen += 1;
    return (info.draggingSourceOperationMask & NSDragOperationCopy) != 0 ? NSDragOperationCopy : NSDragOperationGeneric;
}
- (void)draggingExited:(id<NSDraggingInfo>)info { say_drag([NSString stringWithFormat:@"exited after %d", seen], info); }
- (BOOL)prepareForDragOperation:(id<NSDraggingInfo>)info { say_drag([NSString stringWithFormat:@"prepare after %d", seen], info); return YES; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)info
{
    NSPasteboard *pb = info.draggingPasteboard;
    say_drag(@"perform", info);
    for (NSURL *u in [pb readObjectsForClasses:@[ NSURL.class ] options:nil]) printf("    a file: %s\n", u.path.UTF8String);
    printf("    read on the main thread: %s\n", [pb stringForType:@"org.lunivect.facts.two"].UTF8String);
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        const double t = now_s();
        NSString *s = [pb stringForType:@"org.lunivect.facts.three"];
        printf("    read on another thread while the main one waits: %s, %.1f ms\n", s != nil ? s.UTF8String : "nothing", (now_s() - t) * 1e3);
        fflush(stdout);
        dispatch_semaphore_signal(done);
    });
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 3 * NSEC_PER_SEC)) != 0) printf("    it has not come in 3 seconds\n");
    fflush(stdout);
    return YES;
}
@end

static int run_other(void)
{
    NSWindow *w;
    Target *t;
    dispatch_source_t front;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp finishLaunching];
    w = plain(NSMakeRect(700, 300, 200, 200), NSColor.greenColor, NSWindowStyleMaskBorderless);
    t = [[Target alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)];
    [t registerForDraggedTypes:@[ @"org.lunivect.facts", NSPasteboardTypeString, NSPasteboardTypeFileURL ]];
    w.contentView = t;
    [w orderFrontRegardless];
    (void)signal(SIGUSR1, SIG_IGN);
    front = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGUSR1, 0, dispatch_get_main_queue());
    dispatch_source_set_event_handler(front, ^{ [NSApp activateIgnoringOtherApps:YES]; [w orderFrontRegardless]; });
    dispatch_resume(front);
    [NSApp activateIgnoringOtherApps:YES];
    pump(120.0);
    return 0;
}

static void start_other(void)
{
    char *const argv[] = {(char *)(uintptr_t)g_self, (char *)(uintptr_t)"other", NULL};
    if (g_other > 0) return;
    if (posix_spawn(&g_other, g_self, NULL, NULL, argv, environ) != 0) g_other = -1;
    pump(2.0);
}

static bool other_is_front(void)
{
    return NSWorkspace.sharedWorkspace.frontmostApplication.processIdentifier == g_other;
}

static void other_to_front(void)
{
    NSRunningApplication *a = [NSRunningApplication runningApplicationWithProcessIdentifier:g_other];
    int i;
    [a activateWithOptions:0];
    (void)kill(g_other, SIGUSR1);
    for (i = 0; i < 20 && !(other_is_front() && !NSApp.active); ++i) pump(0.1);
}

/* ==== focus ==================================================================================== */

@interface Quiet : Target        /* does not want the click to bring the program to the front */
@end
@implementation Quiet
- (BOOL)shouldDelayWindowOrderingForEvent:(NSEvent *)e { (void)e; return YES; }
- (void)mouseDown:(NSEvent *)e { [super mouseDown:e]; [NSApp preventWindowOrdering]; }
@end

static void focus_try(const char *name, NSWindow *w, Target *t)
{
    NSRect r = w.frame;
    t->downs = 0;
    t->can_first = true;
    other_to_front();
    printf("  %-34s before: other in front %d, we active %d;", name, other_is_front(), NSApp.active);
    [w orderFrontRegardless];
    pump(0.3);
    printf(" shown: active %d, key %d;", NSApp.active, w.keyWindow);
    click(NSMidX(r), NSMidY(r));
    printf(" clicked: downs %d, active %d, key %d, other in front %d\n", t->downs, NSApp.active, w.keyWindow, other_is_front());
    fflush(stdout);
    [w orderOut:nil];
    pump(0.2);
}

static void facts_focus(void)
{
    const NSRect r = NSMakeRect(250, 350, 200, 150);
    const NSWindowStyleMask panel = NSWindowStyleMaskNonactivatingPanel;
    NSWindow *w;
    Target *t;
    printf("== focus: a click on a window of a program in the background\n");
    start_other();

    w = plain(r, NSColor.redColor, NSWindowStyleMaskBorderless);
    w.contentView = t = [[[Target alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)] autorelease];
    focus_try("NSWindow", w, t);
    w.contentView = t = [[[Quiet alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)] autorelease];
    focus_try("NSWindow, preventWindowOrdering", w, t);
    @try {
        w.styleMask = w.styleMask | panel;
        printf("  NSWindow takes NonactivatingPanel: mask 0x%lx\n", (unsigned long)w.styleMask);
    } @catch (NSException *e) {
        printf("  NSWindow does not take NonactivatingPanel: %s\n", e.reason.UTF8String);
    }
    w.contentView = t = [[[Target alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)] autorelease];
    focus_try("NSWindow with that bit", w, t);
    [w close];
    [w release];

    w = [[NSPanel alloc] initWithContentRect:r styleMask:panel backing:NSBackingStoreBuffered defer:NO];
    w.contentView = t = [[[Target alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)] autorelease];
    ((NSPanel *)w).becomesKeyOnlyIfNeeded = YES;
    w.hidesOnDeactivate = NO;
    focus_try("NSPanel, nonactivating", w, t);
    w.ignoresMouseEvents = YES;
    {
        NSWindow *under = plain(r, NSColor.blueColor, NSWindowStyleMaskBorderless);
        Target *ut = [[[Target alloc] initWithFrame:NSMakeRect(0, 0, 200, 150)] autorelease];
        ut->can_first = true;
        under.contentView = ut;
        [under orderFrontRegardless];
        [w orderFrontRegardless];
        pump(0.2);
        t->downs = 0;
        click(NSMidX(r), NSMidY(r));
        printf("  ignoresMouseEvents: the window above got %d, the one below %d\n", t->downs, ut->downs);
        [under close];
        [under release];
    }
    [w close];

#if defined(LNV_FACTS_SDL3)
    {
        SDL_Window *sw;
        int kind;
        (void)SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        if (!SDL_Init(SDL_INIT_VIDEO)) {
            printf("  SDL: %s\n", SDL_GetError());
            return;
        }
        for (kind = 0; kind < 4; ++kind) {
            static const char *const k_names[] = {"SDL window", "SDL, NOT_FOCUSABLE", "SDL with the bit of a panel", "SDL around our NSPanel"};
            NSWindow *nsw;
            SDL_PropertiesID props = SDL_CreateProperties();
            NSPanel *own = nil;
            (void)SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, 200);
            (void)SDL_SetNumberProperty(props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, 150);
            (void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
            (void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
            if (kind == 1) (void)SDL_SetBooleanProperty(props, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
            if (kind == 3) {
                own = [[NSPanel alloc] initWithContentRect:r styleMask:panel backing:NSBackingStoreBuffered defer:NO];
                own.hidesOnDeactivate = NO;
                own.becomesKeyOnlyIfNeeded = YES;
                (void)SDL_SetPointerProperty(props, SDL_PROP_WINDOW_CREATE_COCOA_WINDOW_POINTER, (void *)own);
            }
            sw = SDL_CreateWindowWithProperties(props);
            SDL_DestroyProperties(props);
            if (sw == NULL) {
                printf("  %s: %s\n", k_names[kind], SDL_GetError());
                continue;
            }
            nsw = (NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(sw), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
            if (kind == 2) {
                @try {
                    nsw.styleMask = nsw.styleMask | panel;
                } @catch (NSException *e) {
                    printf("  %s: %s\n", k_names[kind], e.reason.UTF8String);
                }
            }
            if (kind == 0) {
                NSView *v = nsw.contentView;
                printf("  SDL: %s, its view %s, subviews %lu, registered for %lu types, hit %s\n", object_getClassName(nsw), object_getClassName(v),
                       (unsigned long)v.subviews.count, (unsigned long)v.registeredDraggedTypes.count,
                       object_getClassName([v hitTest:NSMakePoint(5, 5)]));
            }
            [nsw setFrameOrigin:r.origin];
            {
                SDL_Event e;
                int downs = 0, i;
                other_to_front();
                printf("  %-34s before: other in front %d, we active %d;", k_names[kind], other_is_front(), NSApp.active);
                (void)SDL_ShowWindow(sw);
                pump(0.3);
                printf(" shown: active %d, key %d;", NSApp.active, nsw.keyWindow);
                while (SDL_PollEvent(&e)) {}
                mouse(kCGEventMouseMoved, NSMidX(r), NSMidY(r));
                for (i = 0; i < 10; ++i) { while (SDL_PollEvent(&e)) {} SDL_Delay(10); }
                mouse(kCGEventLeftMouseDown, NSMidX(r), NSMidY(r));
                for (i = 0; i < 5; ++i) { while (SDL_PollEvent(&e)) downs += e.type == SDL_EVENT_MOUSE_BUTTON_DOWN; SDL_Delay(10); }
                mouse(kCGEventLeftMouseUp, NSMidX(r), NSMidY(r));
                for (i = 0; i < 40; ++i) { while (SDL_PollEvent(&e)) downs += e.type == SDL_EVENT_MOUSE_BUTTON_DOWN; SDL_Delay(10); }
                printf(" clicked: downs %d, active %d, key %d, other in front %d\n", downs, NSApp.active, nsw.keyWindow, other_is_front());
                fflush(stdout);
            }
            SDL_DestroyWindow(sw);
            [own close];
        }
        SDL_Quit();
    }
#endif
}

/* ==== drag ===================================================================================== */

@interface Giver : NSObject <NSPasteboardItemDataProvider>
@end
@implementation Giver
- (void)pasteboard:(NSPasteboard *)pb item:(NSPasteboardItem *)item provideDataForType:(NSPasteboardType)type
{
    (void)pb;
    printf("    [%d] asked for %s on %s, mode %s\n", getpid(), type.UTF8String, [NSThread isMainThread] ? "the main thread" : "ANOTHER thread",
           [NSRunLoop currentRunLoop].currentMode.UTF8String);
    fflush(stdout);
    (void)[item setString:[NSString stringWithFormat:@"content of %@", type] forType:type];
}
- (void)pasteboardFinishedWithDataProvider:(NSPasteboard *)pb
{
    (void)pb;
    printf("    [%d] finished with the provider, main thread %d\n", getpid(), [NSThread isMainThread]);
    fflush(stdout);
}
@end

@interface Source : NSView <NSDraggingSource> {
@public
    NSEvent *press;
    int moves, start_after;
    bool ended, started;
    double began, last_tick;
    int ticks;
    NSMutableString *modes;
}
@end
@implementation Source
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)mouseDown:(NSEvent *)e { press = [e retain]; moves = 0; }
- (void)mouseDragged:(NSEvent *)e
{
    (void)e;
    moves += 1;
    if (!started && press != nil && moves >= start_after) {
        NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
        NSDraggingItem *di;
        NSDraggingSession *s;
        NSImage *img = [[[NSImage alloc] initWithSize:NSMakeSize(20, 20)] autorelease];
        started = true;
        (void)[item setDataProvider:[[[Giver alloc] init] autorelease] forTypes:@[ @"org.lunivect.facts", @"org.lunivect.facts.two", @"org.lunivect.facts.three", NSPasteboardTypeString ]];
        di = [[[NSDraggingItem alloc] initWithPasteboardWriter:item] autorelease];
        [di setDraggingFrame:NSMakeRect(0, 0, 20, 20) contents:img];
        began = now_s();
        s = [self beginDraggingSessionWithItems:@[ di ] event:press source:self];
        printf("    the session starts after %d moves with the press of %.0f ms before: %s, returned after %.1f ms\n", moves,
               (now_s() - press.timestamp) * 1e3, s != nil ? "yes" : "no", (now_s() - began) * 1e3);
        fflush(stdout);
    }
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c
{
    (void)s;
    return c == NSDraggingContextOutsideApplication ? NSDragOperationCopy : NSDragOperationCopy | NSDragOperationMove | NSDragOperationGeneric;
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op
{
    (void)s;
    ended = true;
    printf("    ended at %.0f %.0f, operation 0x%lx, %.0f ms, ticks %d, modes %s\n", p.x, p.y, (unsigned long)op, (now_s() - began) * 1e3, ticks, modes.UTF8String);
    fflush(stdout);
}
- (void)tick:(NSTimer *)t
{
    NSString *m = [NSRunLoop currentRunLoop].currentMode;
    (void)t;
    if (!started || ended) return;
    ticks += 1;
    if (m != nil && [modes rangeOfString:m].location == NSNotFound) [modes appendFormat:@"%@ ", m];
}
@end

typedef struct Path { double x0, y0, x1, y1; } Path;

static void *drive(void *arg)
{
    const Path p = *(const Path *)arg;
    int i;
    mouse(kCGEventMouseMoved, p.x0, p.y0);
    usleep(150000);
    mouse(kCGEventLeftMouseDown, p.x0, p.y0);
    usleep(50000);
    for (i = 1; i <= 50; ++i) {
        mouse(kCGEventLeftMouseDragged, p.x0 + (p.x1 - p.x0) * i / 50.0, p.y0 + (p.y1 - p.y0) * i / 50.0);
        usleep(16000);
    }
    usleep(300000);
    mouse(kCGEventLeftMouseUp, p.x1, p.y1);
    return NULL;
}

static void drag_try(const char *name, int start_after, double x1, double y1)
{
    NSWindow *w = plain(NSMakeRect(200, 300, 200, 200), NSColor.redColor, NSWindowStyleMaskBorderless);
    Source *s = [[[Source alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
    Path path = {300, 400, x1, y1};
    NSTimer *timer;
    pthread_t th;
    int i, returned = 0;
    printf(" - %s\n", name);
    fflush(stdout);
    s->start_after = start_after;
    s->modes = [[NSMutableString alloc] init];
    w.contentView = s;
    [w orderFrontRegardless];
    timer = [NSTimer timerWithTimeInterval:1.0 / 60.0 target:s selector:@selector(tick:) userInfo:nil repeats:YES];
    [[NSRunLoop currentRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
    pump(0.2);
    (void)pthread_create(&th, NULL, drive, &path);
    for (i = 0; i < 300 && !s->ended; ++i) {
        pump(0.01);
        if (s->started && !s->ended) returned += 1;
    }
    (void)pthread_join(th, NULL);
    pump(0.3);
    printf("    started %d, ended %d, our own loop came back %d times while it lasted\n", s->started, s->ended, returned);
    fflush(stdout);
    [timer invalidate];
    [w close];
    [w release];
}

@interface SdlLike : NSWindow <NSDraggingDestination>      /* what SDL's window does: it answers for itself */
@end
@implementation SdlLike
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)i { say_drag(@"THE WINDOW was asked", i); return NSDragOperationCopy; }
- (BOOL)performDragOperation:(id<NSDraggingInfo>)i { say_drag(@"THE WINDOW was given it", i); return YES; }
@end

@interface Through : Target      /* no click ever reaches it */
@end
@implementation Through
- (NSView *)hitTest:(NSPoint)p { (void)p; return nil; }
@end

static void facts_drag(void)
{
    SdlLike *w = [[SdlLike alloc] initWithContentRect:NSMakeRect(450, 300, 200, 200) styleMask:NSWindowStyleMaskBorderless backing:NSBackingStoreBuffered defer:NO];
    NSArray *types = @[ @"org.lunivect.facts", NSPasteboardTypeString, NSPasteboardTypeFileURL ];
    Target *t = [[[Target alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
    Through *over = [[[Through alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
    printf("== drag\n");
    w.backgroundColor = NSColor.blueColor;
    w.releasedWhenClosed = NO;
    [w registerForDraggedTypes:types];
    [w orderFrontRegardless];
    drag_try("only the window is registered", 1, 550, 400);
    [w.contentView addSubview:over];
    [over registerForDraggedTypes:types];
    drag_try("a view that no click reaches lies above", 1, 550, 400);
    [over removeFromSuperview];
    w.contentView = t;
    [t registerForDraggedTypes:types];
    drag_try("the content view is registered, started after 20 moves", 20, 550, 400);
    start_other();
    drag_try("to another program, after 15 moves", 15, 800, 400);
    drag_try("to nobody", 5, 420, 250);
    [w close];
    [w release];
}

/* ==== types ==================================================================================== */

@interface Asked : NSView {
@public
    const char *name;
}
@end
@implementation Asked
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)info
{
    printf("    asked: the one with %s (%s)\n", name, [[info.draggingPasteboard.types componentsJoinedByString:@" "] UTF8String]);
    fflush(stdout);
    return NSDragOperationCopy;
}
@end

@interface Files : NSObject <NSPasteboardItemDataProvider> {
@public
    NSString *path;
}
@end
@implementation Files
- (void)pasteboard:(NSPasteboard *)pb item:(NSPasteboardItem *)item provideDataForType:(NSPasteboardType)type
{
    (void)pb;
    printf("    [%.3f] asked for %s of %s, buttons %lu\n", now_s(), type.UTF8String, path.lastPathComponent.UTF8String, (unsigned long)NSEvent.pressedMouseButtons);
    fflush(stdout);
    (void)[item setString:[NSURL fileURLWithPath:path].absoluteString forType:type];
}
@end

@interface Many : NSView <NSDraggingSource> {
@public
    NSArray<NSPasteboardItem *> *items;
    bool started, ended;
    double first_up;
    double hold;                 /* seconds that the source takes when it first hears of the release */
    bool refuse;                 /* and allows nothing from then on */
    int stop;                    /* 1: an Esc of our own after a second; 2: a release of our own; 3: an Esc for this process only */
}
@end
@implementation Many
- (BOOL)acceptsFirstMouse:(NSEvent *)e { (void)e; return YES; }
- (void)mouseDragged:(NSEvent *)e
{
    NSMutableArray *all = [NSMutableArray array];
    if (started) return;
    started = true;
    for (NSPasteboardItem *item in items) {
        NSDraggingItem *di = [[[NSDraggingItem alloc] initWithPasteboardWriter:item] autorelease];
        [di setDraggingFrame:NSMakeRect(0, 0, 20, 20) contents:[[[NSImage alloc] initWithSize:NSMakeSize(20, 20)] autorelease]];
        [all addObject:di];
    }
    (void)[self beginDraggingSessionWithItems:all event:e source:self];
    if (stop != 0) {
        NSTimer *t = [NSTimer timerWithTimeInterval:0.5 target:self selector:@selector(end:) userInfo:nil repeats:NO];
        [[NSRunLoop currentRunLoop] addTimer:t forMode:NSRunLoopCommonModes];
    }
}
- (void)up:(const char *)what
{
    if (NSEvent.pressedMouseButtons != 0u) return;
    if (first_up == 0.0) {
        first_up = now_s();
        printf("    [%.3f] the source first hears of the release in %s\n", first_up, what);
        if (hold > 0.0) {
            usleep((useconds_t)(hold * 1e6));
            printf("    [%.3f] the source goes on\n", now_s());
        }
        fflush(stdout);
    }
}
- (void)end:(NSTimer *)t
{
    (void)t;
    printf("    [%.3f] the program ends it (%d), buttons %lu\n", now_s(), stop, (unsigned long)NSEvent.pressedMouseButtons);
    fflush(stdout);
    if (stop == 1) {
        NSEvent *e = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint modifierFlags:0 timestamp:now_s() windowNumber:self.window.windowNumber
                                       context:nil characters:@"\033" charactersIgnoringModifiers:@"\033" isARepeat:NO keyCode:53];
        [NSApp postEvent:e atStart:YES];
    } else if (stop == 2) {
        NSEvent *e = [NSEvent mouseEventWithType:NSEventTypeLeftMouseUp location:NSMakePoint(10, 10) modifierFlags:0 timestamp:now_s()
                                    windowNumber:self.window.windowNumber context:nil eventNumber:0 clickCount:1 pressure:0.0f];
        [NSApp postEvent:e atStart:YES];
    } else {
        CGEventRef down = CGEventCreateKeyboardEvent(NULL, 53, true), up = CGEventCreateKeyboardEvent(NULL, 53, false);
        CGEventPostToPid(getpid(), down);
        CGEventPostToPid(getpid(), up);
        CFRelease(down);
        CFRelease(up);
    }
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)s sourceOperationMaskForDraggingContext:(NSDraggingContext)c
{
    (void)s;
    (void)c;
    [self up:"sourceOperationMask"];
    if (refuse && first_up != 0.0) return NSDragOperationNone;
    return NSDragOperationCopy | NSDragOperationMove;
}
- (void)draggingSession:(NSDraggingSession *)s movedToPoint:(NSPoint)p
{
    const NSInteger n = [NSWindow windowNumberAtPoint:NSEvent.mouseLocation belowWindowWithWindowNumber:0];
    static NSInteger last = -1;
    (void)s;
    if (n != last) {
        NSWindow *w = [NSApp windowWithWindowNumber:n];
        printf("    at %.0f %.0f lies window %ld, %s\n", p.x, p.y, (long)n, w != nil ? "ours" : n == 0 ? "none" : "of another program");
        last = n;
    }
    [self up:"movedToPoint"];
}
- (void)draggingSession:(NSDraggingSession *)s endedAtPoint:(NSPoint)p operation:(NSDragOperation)op
{
    const NSInteger n = [NSWindow windowNumberAtPoint:p belowWindowWithWindowNumber:0];
    (void)s;
    [self up:"endedAtPoint"];
    printf("    [%.3f] ended at %.0f %.0f (the mouse is at %.0f %.0f), operation 0x%lx, window %ld there, %s\n", now_s(), p.x, p.y,
           NSEvent.mouseLocation.x, NSEvent.mouseLocation.y, (unsigned long)op, (long)n, [NSApp windowWithWindowNumber:n] != nil ? "ours" : "not ours");
    fflush(stdout);
    ended = true;
}
@end

static void many_try(const char *name, NSArray<NSPasteboardItem *> *items, double x1, double hold, bool refuse, int stop)
{
    NSWindow *w = plain(NSMakeRect(200, 300, 200, 200), NSColor.redColor, NSWindowStyleMaskBorderless);
    Many *s = [[[Many alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
    Path path = {300, 400, x1, 400};
    pthread_t th;
    int i;
    printf(" - %s\n", name);
    fflush(stdout);
    s->items = items;
    s->hold = hold;
    s->refuse = refuse;
    s->stop = stop;
    w.contentView = s;
    [w orderFrontRegardless];
    pump(0.2);
    (void)pthread_create(&th, NULL, drive, &path);
    for (i = 0; i < 300 && !s->ended; ++i) pump(0.01);
    (void)pthread_join(th, NULL);
    pump(0.3);
    [w close];
    [w release];
}

static NSPasteboardItem *item_of(NSString *type)
{
    NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
    printf("    setting %s: %d\n", type.UTF8String, [item setString:@"file:///tmp/a" forType:type]);
    return item;
}

static NSPasteboardItem *file_of(NSString *path)
{
    NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
    Files *f = [[[Files alloc] init] autorelease];
    f->path = [path retain];
    (void)[item setDataProvider:f forTypes:@[ NSPasteboardTypeFileURL ]];
    return item;
}

static void facts_types(void)
{
    static const char *const mimes[] = {"text/plain", "text/html", "text/uri-list", "image/png", "application/json", "application/x-lunivect-drag",
                                        "application/vnd.example.card+json", "text/rtf"};
    static const char *const names[] = {"public.data", "public.item", "public.content", "public.utf8-plain-text and nothing else"};
    NSArray *utis = @[ @"public.url", @"public.file-url", @"public.html", @"public.utf8-plain-text", @"public.plain-text", @"public.utf16-plain-text",
                       @"com.apple.webarchive", @"public.tiff", @"NSFilenamesPboardType", @"org.chromium.web-custom-data" ];
    NSWindow *w[4];
    NSString *dyn = @"";
    size_t i;
    printf("== types\n");
    for (i = 0; i < sizeof(mimes) / sizeof(mimes[0]); ++i) {
        UTType *t = [UTType typeWithTag:[NSString stringWithUTF8String:mimes[i]] tagClass:UTTagClassMIMEType conformingToType:nil];
        printf("  %s -> %s -> %s, public.data %d\n", mimes[i], t.identifier.UTF8String, t.preferredMIMEType.UTF8String, [t conformsToType:UTTypeData]);
        if (i == 6) dyn = t.identifier;
    }
    for (NSString *u in utis) {
        UTType *t = [UTType typeWithIdentifier:u];
        printf("  %s -> %s\n", u.UTF8String, t == nil ? "no such type" : t.preferredMIMEType != nil ? t.preferredMIMEType.UTF8String : "no MIME type");
    }
    for (i = 0; i < 4u; ++i) {
        Asked *a = [[[Asked alloc] initWithFrame:NSMakeRect(0, 0, 90, 200)] autorelease];
        a->name = names[i];
        w[i] = plain(NSMakeRect(420 + 100.0 * (double)i, 300, 90, 200), NSColor.blueColor, NSWindowStyleMaskBorderless);
        w[i].contentView = a;
        [a registerForDraggedTypes:@[ i == 3u ? NSPasteboardTypeString : [NSString stringWithUTF8String:names[i]] ]];
        [w[i] orderFrontRegardless];
    }
    many_try("a type that only has a MIME name", @[ item_of(dyn) ], 790, 0.0, false, 0);
    many_try("a type that nobody has declared", @[ item_of(@"org.lunivect.facts") ], 790, 0.0, false, 0);
    many_try("a picture", @[ item_of(@"public.png") ], 790, 0.0, false, 0);
    many_try("a file", @[ item_of(@"public.file-url") ], 790, 0.0, false, 0);
    many_try("text", @[ item_of(@"public.utf8-plain-text") ], 790, 0.0, false, 0);
    for (i = 0; i < 4u; ++i) {
        [w[i] close];
        [w[i] release];
    }
    start_other();
    many_try("two files that are only named when somebody asks, to another program", @[ file_of(@"/tmp/one.txt"), file_of(@"/tmp/two.txt") ], 800, 0.0, false, 0);
}

/* The address of a file that is made when the button is released. */
@interface Late : NSObject <NSPasteboardItemDataProvider> {
@public
    NSString *path;
    int mode;
}
@end
@implementation Late
- (void)make:(const char *)text
{
    (void)[[NSString stringWithUTF8String:text] writeToFile:path atomically:NO encoding:NSUTF8StringEncoding error:NULL];
}
- (void)pasteboard:(NSPasteboard *)pb item:(NSPasteboardItem *)item provideDataForType:(NSPasteboardType)type
{
    const bool there = [NSFileManager.defaultManager fileExistsAtPath:path];
    (void)pb;
    if (mode == 3 && !there) [self make:""];
    printf("    [%.3f] asked for %s, buttons %lu, the file is %s%s\n", now_s(), type.UTF8String, (unsigned long)NSEvent.pressedMouseButtons,
           there ? "there" : "missing", (mode == 2 || mode == 7) && !there ? ": nothing is given" : "");
    if ((mode != 2 && mode != 7) || there) (void)[item setString:[NSURL fileURLWithPath:path].absoluteString forType:type];
    fflush(stdout);
}
@end

@interface LateMany : Many {
@public
    Late *late;
}
@end
@implementation LateMany
- (void)draggingSession:(NSDraggingSession *)s movedToPoint:(NSPoint)p
{
    (void)p;
    if (NSEvent.pressedMouseButtons != 0u || first_up != 0.0) return;
    first_up = now_s();
    if ((late->mode >= 1 && late->mode <= 4) || late->mode == 7) [late make:"made late"];
    if (late->mode == 4 || late->mode == 7) {
        NSPasteboardItem *item = s.draggingPasteboard.pasteboardItems.firstObject;
        printf("    setting it again: %d\n", [item setString:[NSURL fileURLWithPath:late->path].absoluteString forType:NSPasteboardTypeFileURL]);
    }
    if (late->mode == 5) {
        [late make:"made late"];
        [s.draggingPasteboard clearContents];
        printf("    writing it again: %d\n", [s.draggingPasteboard writeObjects:@[ [NSURL fileURLWithPath:late->path] ]]);
    }
    printf("    [%.3f] released, and the file is there\n", now_s());
    fflush(stdout);
}
@end

static const char *const g_late_names[] = {
    "the file is there from the beginning", "its address is given at once, the file comes when it is released", "nothing is given before it is released",
    "an empty file is there first", "the address is set again when it is released", "everything is written again when it is released",
    "the address of a file that is never there, as plain data", "nothing is given, and the address is set when it is released"};

static void late_try(int mode, const Path *to)
{
    NSString *path = [NSString stringWithFormat:@"/tmp/lnv-late-%d.txt", mode];
    NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
    NSWindow *w = plain(NSMakeRect(200, 300, 200, 200), NSColor.redColor, NSWindowStyleMaskBorderless);
    LateMany *s = [[[LateMany alloc] initWithFrame:NSMakeRect(0, 0, 200, 200)] autorelease];
    Late *l = [[[Late alloc] init] autorelease];
    pthread_t th;
    int i;
    (void)unlink(path.UTF8String);
    l->path = path;
    l->mode = mode;
    if (mode == 0) [l make:"there"];
    if (mode == 6) (void)[item setString:[NSURL fileURLWithPath:path].absoluteString forType:NSPasteboardTypeFileURL];
    else (void)[item setDataProvider:l forTypes:@[ NSPasteboardTypeFileURL ]];
    printf(" - %s\n", g_late_names[mode]);
    fflush(stdout);
    s->items = @[ item ];
    s->late = l;
    w.contentView = s;
    [w orderFrontRegardless];
    pump(0.2);
    (void)pthread_create(&th, NULL, drive, (void *)(uintptr_t)to);
    for (i = 0; i < 300 && !s->ended; ++i) pump(0.01);
    (void)pthread_join(th, NULL);
    pump(0.3);
    [w close];
    [w release];
}

/* What the Finder does with it on the desktop: it copies the file there. */
static void facts_finder(void)
{
    static const Path to = {300, 400, 420, 250};
    int mode;
    for (mode = 0; mode < 8; ++mode) {
        NSString *copy = [NSString stringWithFormat:@"%@/Desktop/lnv-late-%d.txt", NSHomeDirectory(), mode];
        NSString *text;
        int i;
        (void)unlink(copy.UTF8String);
        late_try(mode, &to);
        for (i = 0; i < 200 && ![NSFileManager.defaultManager fileExistsAtPath:copy]; ++i) pump(0.01);
        pump(0.3);
        text = [NSString stringWithContentsOfFile:copy encoding:NSUTF8StringEncoding error:NULL];
        printf("    on the desktop: %s\n", text != nil ? text.UTF8String : "nothing");
        (void)unlink(copy.UTF8String);
        (void)unlink([NSString stringWithFormat:@"/tmp/lnv-late-%d.txt", mode].UTF8String);
    }
}

static void facts_later(void)
{
    static const Path to = {300, 400, 800, 400};
    int mode;
    start_other();
    for (mode = 0; mode < 8; ++mode) {
        late_try(mode, &to);
        (void)unlink([NSString stringWithFormat:@"/tmp/lnv-late-%d.txt", mode].UTF8String);
    }
    /* And on a clipboard, which only this process sees. */
    for (mode = 1; mode < 4; ++mode) {
        NSString *path = [NSString stringWithFormat:@"/tmp/lnv-late-%d.txt", mode];
        NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
        NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
        Late *l = [[[Late alloc] init] autorelease];
        int round;
        l->path = path;
        l->mode = mode;
        (void)[item setDataProvider:l forTypes:@[ NSPasteboardTypeFileURL ]];
        [pb clearContents];
        printf(" - a clipboard, %s: written %d\n", g_late_names[mode], [pb writeObjects:@[ item ]]);
        for (round = 0; round < 3; ++round) {
            NSArray *got;
            if (round == 2) [l make:"made late"];
            pump(0.1);
            got = [pb readObjectsForClasses:@[ NSURL.class ] options:nil];
            printf("    %s: types %lu, %lu files, text %s\n", round == 2 ? "the file is there" : "the file is not there", (unsigned long)pb.types.count,
                   (unsigned long)got.count, [pb stringForType:NSPasteboardTypeFileURL].UTF8String);
        }
        [pb releaseGlobally];
        (void)unlink(path.UTF8String);
    }
}

static void facts_cancel(void)
{
    printf("== cancel\n");
    start_other();
    many_try("the source takes half a second when it hears of the release", @[ file_of(@"/tmp/one.txt") ], 800, 0.5, false, 0);
    many_try("and allows nothing any more", @[ file_of(@"/tmp/one.txt") ], 800, 0.1, true, 0);
    many_try("an Esc from our own queue", @[ file_of(@"/tmp/one.txt") ], 800, 0.0, false, 1);
    many_try("a release from our own queue", @[ file_of(@"/tmp/one.txt") ], 800, 0.0, false, 2);
    many_try("an Esc that the system sends to this process", @[ file_of(@"/tmp/one.txt") ], 800, 0.0, false, 3);
}

/* ==== board ==================================================================================== */

static int run_read(const char *name, const char *type)
{
    NSPasteboard *pb = [NSPasteboard pasteboardWithName:[NSString stringWithUTF8String:name]];
    const double t = now_s();
    NSString *s = [pb stringForType:[NSString stringWithUTF8String:type]];
    printf("    [%d] another program read: %s, %.1f ms\n", getpid(), s != nil ? s.UTF8String : "nothing", (now_s() - t) * 1e3);
    return 0;
}

static pid_t start_read(NSPasteboard *pb, const char *type)
{
    char *const argv[] = {(char *)(uintptr_t)g_self, (char *)(uintptr_t)"read", (char *)(uintptr_t)pb.name.UTF8String, (char *)(uintptr_t)type, NULL};
    pid_t pid = -1;
    (void)posix_spawn(&pid, g_self, NULL, NULL, argv, environ);
    return pid;
}

static void put(NSPasteboard *pb)
{
    NSPasteboardItem *item = [[[NSPasteboardItem alloc] init] autorelease];
    (void)[item setDataProvider:[[[Giver alloc] init] autorelease] forTypes:@[ @"org.lunivect.facts", @"org.lunivect.facts.two", NSPasteboardTypeString ]];
    (void)[pb clearContents];
    printf("    written: %d\n", [pb writeObjects:@[ item ]]);
}

static void facts_board(void)
{
    NSPasteboard *pb = [NSPasteboard pasteboardWithUniqueName];
    int status;
    pid_t pid;
    printf("== board (one of our own, not the clipboard)\n");
    put(pb);
    printf(" - another program reads while we take events\n");
    fflush(stdout);
    pid = start_read(pb, "org.lunivect.facts");
    pump(1.0);
    (void)waitpid(pid, &status, 0);
    printf(" - another program reads while we are busy for a second\n");
    fflush(stdout);
    pid = start_read(pb, "org.lunivect.facts.two");
    usleep(1000000);
    printf("    now we take events\n");
    pump(0.5);
    (void)waitpid(pid, &status, 0);
    printf(" - we read it ourselves on another thread, while the main one takes events\n");
    put(pb);
    {
        __block bool done = false;
        int i;
        dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
            const double t = now_s();
            NSString *s = [pb stringForType:@"org.lunivect.facts"];
            printf("    it says: %s, %.1f ms\n", s != nil ? s.UTF8String : "nothing", (now_s() - t) * 1e3);
            done = true;
        });
        for (i = 0; i < 200 && !done; ++i) pump(0.01);
        if (!done) printf("    it has not come in 2 seconds\n");
    }
    printf(" - something else is written over it\n");
    (void)[pb clearContents];
    pump(0.2);
    printf(" - one that never gives: declared, and no owner any more\n");
    {
        NSPasteboardItem *item = [[NSPasteboardItem alloc] init];
        (void)[item setString:@"now" forType:@"org.lunivect.facts"];
        (void)[pb writeObjects:@[ item ]];
        [item release];
        fflush(stdout);
        pid = start_read(pb, "org.lunivect.facts.two");
        (void)waitpid(pid, &status, 0);
    }
    fflush(stdout);
    [pb releaseGlobally];
}

/* ==== wait ===================================================================================== */

static int by_size(const void *a, const void *b)
{
    const double d = *(const double *)a - *(const double *)b;
    return d < 0 ? -1 : d > 0;
}

static void wait_try(const char *name, void (^one)(void))
{
    double t[100];
    int i;
    for (i = 0; i < 100; ++i) {
        const double a = now_s();
        @autoreleasepool { one(); }
        t[i] = (now_s() - a) * 1e3;
    }
    qsort(t, 100, sizeof(t[0]), by_size);
    printf("  %-44s median %6.2f ms, 90 %% below %6.2f, worst %6.2f\n", name, t[50], t[90], t[99]);
}

static void facts_wait(void)
{
    mach_timebase_info_data_t tb;
    int round;
    (void)mach_timebase_info(&tb);
    printf("== wait: one millisecond each\n");
    for (round = 0; round < 2; ++round) {
        id<NSObject> held = nil;
        if (round == 1) {
            held = [[NSProcessInfo processInfo] beginActivityWithOptions:NSActivityUserInteractive | NSActivityLatencyCritical reason:@"measure"];
            printf("  -- with NSActivityLatencyCritical\n");
        }
        wait_try("nanosleep", ^{ struct timespec ts = {0, 1000000}; (void)nanosleep(&ts, NULL); });
        wait_try("mach_wait_until", ^{ (void)mach_wait_until(mach_absolute_time() + 1000000ull * tb.denom / tb.numer); });
        wait_try("CFRunLoopRunInMode", ^{ (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, true); });
        wait_try("nextEventMatchingMask until in 1 ms", ^{
            (void)[NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.001] inMode:NSDefaultRunLoopMode dequeue:YES];
        });
        wait_try("nextEventMatchingMask in the past", ^{
            (void)[NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:YES];
        });
#if defined(LNV_FACTS_SDL3)
        if (SDL_Init(SDL_INIT_VIDEO)) {
            SDL_Window *w = SDL_CreateWindow("w", 100, 100, SDL_WINDOW_HIDDEN);
            wait_try("SDL_WaitEventTimeout(1)", ^{ SDL_Event e; (void)SDL_WaitEventTimeout(&e, 1); });
            wait_try("SDL_DelayNS", ^{ SDL_DelayNS(1000000); });
            SDL_DestroyWindow(w);
            SDL_Quit();
        }
#endif
        if (held != nil) [[NSProcessInfo processInfo] endActivity:held];
    }
}

int main(int argc, char **argv)
{
    int i;
    (void)setvbuf(stdout, NULL, _IOLBF, 0);
    g_self = argv[0];
    @autoreleasepool {
        (void)[NSApplication sharedApplication];
        g_screen_h = NSScreen.screens.firstObject.frame.size.height;
        g_scale = NSScreen.screens.firstObject.backingScaleFactor;
        if (argc == 4 && strcmp(argv[1], "read") == 0) return run_read(argv[2], argv[3]);
        if (argc == 2 && strcmp(argv[1], "other") == 0) return run_other();
        g_other = -1;
        [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
        [NSApp finishLaunching];
        pump(0.5);
        for (i = 1; i < argc; ++i) {
            const bool all = strcmp(argv[i], "all") == 0;
            if (all || strcmp(argv[i], "system") == 0) facts_system();
            if (all || strcmp(argv[i], "wait") == 0) facts_wait();
            if (all || strcmp(argv[i], "capture") == 0) facts_capture();
            if (all || strcmp(argv[i], "material") == 0) facts_material();
            if (all || strcmp(argv[i], "title") == 0) facts_title();
            if (all || strcmp(argv[i], "board") == 0) facts_board();
            if (all || strcmp(argv[i], "focus") == 0) facts_focus();
            if (all || strcmp(argv[i], "drag") == 0) facts_drag();
            if (all || strcmp(argv[i], "types") == 0) facts_types();
            if (all || strcmp(argv[i], "cancel") == 0) facts_cancel();
            if (all || strcmp(argv[i], "later") == 0) facts_later();
            if (strcmp(argv[i], "finder") == 0) facts_finder();
            fflush(stdout);
        }
        if (g_other > 0) (void)kill(g_other, SIGKILL);
    }
    return 0;
}
