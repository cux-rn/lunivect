/*
 * The device-test on a Mac: see device.h and device_desk.h. What only a phone has is in device_other.c, and says so. Manual reference counting,
 * as in src/platform (ADR-0012).
 * SPDX-License-Identifier: MIT
 */
#include "device.h"
#include "device_desk.h"

#import <AppKit/AppKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <mach/mach_time.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

static NSWindow *dt_window(const LnvPlatformWindow *window)
{
    LnvNativeSurface s;
    memset(&s, 0, sizeof(s));
    if (lnv_platform_window_native_surface(window, &s) != LNV_OK || s.kind != LNV_NATIVE_SURFACE_COCOA) return nil;
    /* The view that Metal draws into, where there is one. */
    return [(id)s.window isKindOfClass:[NSView class]] ? ((NSView *)s.window).window : (NSWindow *)s.window;
}

static void dt_copy(char *out, size_t cap, NSString *text)
{
    if (text == nil || ![text getCString:out maxLength:cap encoding:NSUTF8StringEncoding]) out[0] = '\0';
}

/* ==== What it is ============================================================================== */

static void dt_sysctl(const char *name, char *out, size_t cap)
{
    size_t len = cap - 1u;
    memset(out, 0, cap);
    if (sysctlbyname(name, out, &len, NULL, 0) != 0) out[0] = '\0';
}

static bool dt_is_virtual(void)
{
    int yes = 0;
    size_t len = sizeof(yes);
    return sysctlbyname("kern.hv_vmm_present", &yes, &len, NULL, 0) == 0 && yes != 0;
}

void dt_device_read(DtDevice *out)
{
    NSProcessInfo *process = [NSProcessInfo processInfo];
    const NSOperatingSystemVersion v = process.operatingSystemVersion;
    NSScreen *screen = [NSScreen mainScreen];
    NSNumber *number = [screen.deviceDescription objectForKey:@"NSScreenNumber"];
    CGDisplayModeRef mode = CGDisplayCopyDisplayMode(number != nil ? (CGDirectDisplayID)number.unsignedIntValue : CGMainDisplayID());
    char kind[64], chip[64];
    memset(out, 0, sizeof(*out));
    dt_sysctl("hw.model", kind, sizeof(kind));
    dt_sysctl("machdep.cpu.brand_string", chip, sizeof(chip));
    out->simulated = dt_is_virtual();
    dt_copy(out->model, sizeof(out->model), [NSString stringWithFormat:@"%.24s，%.20s%@", kind, chip, out->simulated ? @"（虚拟机）" : @""]);
    dt_copy(out->system, sizeof(out->system), [NSString stringWithFormat:@"macOS %ld.%ld.%ld", (long)v.majorVersion, (long)v.minorVersion, (long)v.patchVersion]);
    dt_copy(out->gamut, sizeof(out->gamut), [screen canRepresentDisplayGamut:NSDisplayGamutP3] ? @"P3" : @"sRGB");
    dt_copy(out->build, sizeof(out->build), [[NSBundle mainBundle] objectForInfoDictionaryKey:@"LNVCommit"]);
    if (mode != NULL) {
        out->pixel_w = (uint32_t)CGDisplayModeGetPixelWidth(mode);
        out->pixel_h = (uint32_t)CGDisplayModeGetPixelHeight(mode);
        CGDisplayModeRelease(mode);
    }
    out->scale = (float)screen.backingScaleFactor;
    out->max_fps = (uint32_t)screen.maximumFramesPerSecond;
    out->headroom = (float)screen.maximumPotentialExtendedDynamicRangeColorComponentValue;
    out->low_power = process.lowPowerModeEnabled;
    out->hot = process.thermalState >= NSProcessInfoThermalStateSerious;
    switch (process.thermalState) {
    case NSProcessInfoThermalStateNominal: dt_copy(out->heat, sizeof(out->heat), @"正常"); break;
    case NSProcessInfoThermalStateFair: dt_copy(out->heat, sizeof(out->heat), @"微热"); break;
    case NSProcessInfoThermalStateSerious: dt_copy(out->heat, sizeof(out->heat), @"热"); break;
    default: dt_copy(out->heat, sizeof(out->heat), @"过热"); break;
    }
}

/* Not on the desktop and not in Documents: for those the system asks the user first. */
LnvResult dt_device_documents(LnvStrBuf *out)
{
    NSURL *url = [[NSFileManager defaultManager] URLForDirectory:NSApplicationSupportDirectory inDomain:NSUserDomainMask appropriateForURL:nil create:YES error:NULL];
    url = [url URLByAppendingPathComponent:@"org.lunivect.devicetest" isDirectory:YES];
    if (url == nil || ![[NSFileManager defaultManager] createDirectoryAtURL:url withIntermediateDirectories:YES attributes:nil error:NULL]) return LNV_ERR_IO;
    return lnv_strbuf_append_cstr(out, url.path.fileSystemRepresentation);
}

/* There is no sheet for it: the Finder shows the file, and from there it goes anywhere. */
LnvResult dt_device_share(const LnvPlatformWindow *window, const char *path)
{
    NSURL *url = [NSURL fileURLWithFileSystemRepresentation:path isDirectory:NO relativeToURL:nil];
    LNV_UNUSED(window);
    [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[ url ]];
    return LNV_OK;
}

bool dt_device_listens(void) { return [NSWorkspace sharedWorkspace].voiceOverEnabled; }

/* ==== The clipboard of the user =============================================================== */

#define DT_KEEP_BYTES (64u * 1024u * 1024u)

static NSArray<NSPasteboardItem *> *g_dt_kept;

bool dt_desk_is_one(void) { return true; }

int64_t dt_desk_clip_count(void) { return (int64_t)[NSPasteboard generalPasteboard].changeCount; }

LnvResult dt_desk_clip_keep(bool *out_empty)
{
    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    NSMutableArray<NSPasteboardItem *> *all = [NSMutableArray array];
    size_t bytes = 0u;
    *out_empty = false;
    for (NSPasteboardItem *item in pb.pasteboardItems) {
        NSPasteboardItem *copy = [[[NSPasteboardItem alloc] init] autorelease];
        for (NSPasteboardType type in item.types) {
            NSData *data;
            /* A file that its program makes when it is pasted: that program does not make it for us. */
            if ([type rangeOfString:@"promised" options:NSCaseInsensitiveSearch].location != NSNotFound) return LNV_ERR_UNSUPPORTED;
            data = [item dataForType:type];
            if (data == nil) return LNV_ERR_UNSUPPORTED;                  /* or the user has just said no */
            bytes += data.length;
            if (bytes > DT_KEEP_BYTES || ![copy setData:data forType:type]) return LNV_ERR_UNSUPPORTED;
        }
        [all addObject:copy];
    }
    *out_empty = all.count == 0u;
    [g_dt_kept release];
    g_dt_kept = [all retain];
    return LNV_OK;
}

LnvResult dt_desk_clip_back(void)
{
    NSPasteboard *pb = [NSPasteboard generalPasteboard];
    bool good = true;
    if (g_dt_kept == nil) return LNV_OK;
    [pb clearContents];
    if (g_dt_kept.count > 0u) good = [pb writeObjects:g_dt_kept];
    [g_dt_kept release];
    g_dt_kept = nil;
    return good ? LNV_OK : LNV_ERR_IO;
}

/* ==== Gone and back =========================================================================== */

@interface DtWatcher : NSObject {
@public
    void (*_fn)(void *user, uint32_t what);
    void *_user;
}
@end
@implementation DtWatcher
- (void)heard:(NSNotification *)note
{
    NSString *name = note.name;
    uint32_t what;
    if ([name isEqualToString:@"com.apple.screenIsLocked"]) what = DT_DESK_LOCKED;
    else if ([name isEqualToString:@"com.apple.screenIsUnlocked"]) what = DT_DESK_UNLOCKED;
    else if ([name isEqualToString:NSWorkspaceScreensDidSleepNotification]) what = DT_DESK_DARK;
    else if ([name isEqualToString:NSWorkspaceScreensDidWakeNotification]) what = DT_DESK_LIGHT;
    else if ([name isEqualToString:NSWorkspaceWillSleepNotification]) what = DT_DESK_ASLEEP;
    else what = DT_DESK_AWAKE;
    _fn(_user, what);
}
@end

static DtWatcher *g_dt_watcher;

void dt_desk_watch(void (*fn)(void *user, uint32_t what), void *user)
{
    NSNotificationCenter *work = [NSWorkspace sharedWorkspace].notificationCenter;
    NSDistributedNotificationCenter *all = [NSDistributedNotificationCenter defaultCenter];
    if (g_dt_watcher != nil) {
        [work removeObserver:g_dt_watcher];
        [all removeObserver:g_dt_watcher];
        [g_dt_watcher release];
        g_dt_watcher = nil;
    }
    if (fn == NULL) return;
    g_dt_watcher = [[DtWatcher alloc] init];
    g_dt_watcher->_fn = fn;
    g_dt_watcher->_user = user;
    for (NSNotificationName name in @[ NSWorkspaceScreensDidSleepNotification, NSWorkspaceScreensDidWakeNotification, NSWorkspaceWillSleepNotification,
                                       NSWorkspaceDidWakeNotification ]) {
        [work addObserver:g_dt_watcher selector:@selector(heard:) name:name object:nil];
    }
    /* Apple has not written these two down. If they do not come, the screen that sleeps is enough. */
    for (NSString *name in @[ @"com.apple.screenIsLocked", @"com.apple.screenIsUnlocked" ]) {
        [all addObserver:g_dt_watcher selector:@selector(heard:) name:name object:nil suspensionBehavior:NSNotificationSuspensionBehaviorDeliverImmediately];
    }
}

/* ==== How the picture comes to the display ==================================================== */

static CAMetalLayer *dt_metal(CALayer *in)
{
    if ([in isKindOfClass:[CAMetalLayer class]]) return (CAMetalLayer *)in;
    for (CALayer *one in in.sublayers) {
        CAMetalLayer *found = dt_metal(one);
        if (found != nil) return found;
    }
    return nil;
}

LnvResult dt_desk_numbers(const LnvPlatformWindow *window, bool on)
{
    CAMetalLayer *layer = dt_metal(dt_window(window).contentView.layer);
    if (layer == nil) return LNV_ERR_UNSUPPORTED;
    if (@available(macOS 13.0, *)) {
        layer.developerHUDProperties = on ? @{@"mode" : @"default"} : nil;
        return LNV_OK;
    }
    return LNV_ERR_UNSUPPORTED;
}

LnvResult dt_desk_drop_layer(const LnvPlatformWindow *window, bool on)
{
    uint32_t found = 0u;
    for (NSView *view in dt_window(window).contentView.subviews) {
        if (strncmp(object_getClassName(view), "LnvDropView_", 12u) != 0) continue;
        view.hidden = !on;
        found += 1u;
    }
    return found == 1u ? LNV_OK : LNV_ERR_NOT_FOUND;
}

/* ==== Short waits ============================================================================= */

static int dt_by_size(const void *a, const void *b)
{
    const double d = *(const double *)a - *(const double *)b;
    return d < 0.0 ? -1 : d > 0.0;
}

static void dt_wait_try(void (*tell)(void *user, const char *line), void *user, const char *name, void (^one)(void))
{
    char line[160];
    double t[100];
    int i;
    for (i = 0; i < 100; ++i) {
        const int64_t from = lnv_time_now_ns();
        @autoreleasepool {
            one();
        }
        t[i] = (double)(lnv_time_now_ns() - from) / 1e6;
    }
    qsort(t, 100u, sizeof(t[0]), dt_by_size);
    (void)snprintf(line, sizeof(line), "等 1 毫秒，%s：中位 %.2f，九成不超过 %.2f，最长 %.2f 毫秒", name, t[50], t[90], t[99]);
    tell(user, line);
}

void dt_desk_waits(void (*tell)(void *user, const char *line), void *user)
{
    mach_timebase_info_data_t tb;
    int round;
    (void)mach_timebase_info(&tb);
    for (round = 0; round < 2; ++round) {
        id<NSObject> held = nil;
        if (round == 1) {
            NSActivityOptions how = NSActivityUserInitiated | NSActivityLatencyCritical;
            if (@available(macOS 13.0, *)) how |= NSActivityUserInteractive;
            held = [[NSProcessInfo processInfo] beginActivityWithOptions:how reason:@"measure"];
        }
        dt_wait_try(tell, user, round == 0 ? "nanosleep" : "nanosleep（说了要准）", ^{
            const struct timespec ts = {0, 1000000};
            (void)nanosleep(&ts, NULL);
        });
        dt_wait_try(tell, user, round == 0 ? "mach_wait_until" : "mach_wait_until（说了要准）", ^{
            (void)mach_wait_until(mach_absolute_time() + 1000000ull * tb.denom / tb.numer);
        });
        dt_wait_try(tell, user, round == 0 ? "CFRunLoop" : "CFRunLoop（说了要准）", ^{
            (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.001, true);
        });
        /* Nothing is taken out: what comes is still there for the program. */
        dt_wait_try(tell, user, round == 0 ? "nextEvent" : "nextEvent（说了要准）", ^{
            (void)[NSApp nextEventMatchingMask:NSEventMaskAny untilDate:[NSDate dateWithTimeIntervalSinceNow:0.001] inMode:NSDefaultRunLoopMode dequeue:NO];
        });
        if (held != nil) [[NSProcessInfo processInfo] endActivity:held];
    }
}

/* ==== Live-resize stage times (KI-2412) ======================================================= */

typedef id (*DtRzNextImp_)(id, SEL);
typedef void (*DtRzVoidImp_)(id, SEL);
typedef bool (*DtRzRoomImp_)(id, SEL, int64_t);

@interface DtResizeWatcher : NSObject
@end

static struct {
    DtResizeWatcher *watcher;
    NSWindow *window;
    CAMetalLayer *layer;
    void (*fn)(void *user, bool ended, const DtDeskResizeHw *hw);
    void *user;
    DtRzNextImp_ orig_next;
    DtRzVoidImp_ orig_sched;
    DtRzRoomImp_ orig_room;
    bool hooked_next, hooked_sched, hooked_room;
    bool active;
    int64_t wait_ns, next_ns, sched_ns;
    uint32_t wait_calls, next_calls, sched_calls;
} g_dt_rz;

static id dt_rz_next_(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    id drawable = g_dt_rz.orig_next(self, cmd);
    if (g_dt_rz.active && self == g_dt_rz.layer) {
        g_dt_rz.next_ns += lnv_time_now_ns() - t0;
        g_dt_rz.next_calls += 1u;
    }
    return drawable;
}

static void dt_rz_sched_(id self, SEL cmd)
{
    const int64_t t0 = lnv_time_now_ns();
    g_dt_rz.orig_sched(self, cmd);
    if (g_dt_rz.active) {
        g_dt_rz.sched_ns += lnv_time_now_ns() - t0;
        g_dt_rz.sched_calls += 1u;
    }
}

static bool dt_rz_room_(id self, SEL cmd, int64_t timeout_ns)
{
    const int64_t t0 = lnv_time_now_ns();
    const bool ok = g_dt_rz.orig_room(self, cmd, timeout_ns);
    if (g_dt_rz.active) {
        g_dt_rz.wait_ns += lnv_time_now_ns() - t0;
        g_dt_rz.wait_calls += 1u;
    }
    return ok;
}

static void dt_rz_hook_(CAMetalLayer *layer)
{
    if (!g_dt_rz.hooked_next) {
        Method m = class_getInstanceMethod([CAMetalLayer class], @selector(nextDrawable));
        if (m != NULL) {
            g_dt_rz.orig_next = (DtRzNextImp_)method_setImplementation(m, (IMP)dt_rz_next_);
            g_dt_rz.hooked_next = true;
        }
    }
    if (!g_dt_rz.hooked_sched && layer != nil && layer.device != nil) {
        @autoreleasepool {
            id<MTLCommandQueue> q = [layer.device newCommandQueue];
            id<MTLCommandBuffer> cb = q != nil ? [q commandBuffer] : nil;
            Method m = cb != nil ? class_getInstanceMethod([cb class], @selector(waitUntilScheduled)) : NULL;
            if (m != NULL) {
                g_dt_rz.orig_sched = (DtRzVoidImp_)method_setImplementation(m, (IMP)dt_rz_sched_);
                g_dt_rz.hooked_sched = true;
            }
            [q release];
        }
    }
    if (!g_dt_rz.hooked_room) {
        Class cls = NSClassFromString(@"LnvMtlFeedbackBox_");
        Method m = cls != Nil ? class_getInstanceMethod(cls, @selector(roomWithin:)) : NULL;
        if (m != NULL) {
            g_dt_rz.orig_room = (DtRzRoomImp_)method_setImplementation(m, (IMP)dt_rz_room_);
            g_dt_rz.hooked_room = true;
        }
    }
}

@implementation DtResizeWatcher
- (void)began:(NSNotification *)note
{
    DtDeskResizeHw zero;
    LNV_UNUSED(note);
    memset(&zero, 0, sizeof(zero));
    if (g_dt_rz.layer == nil && g_dt_rz.window != nil) g_dt_rz.layer = dt_metal(g_dt_rz.window.contentView.layer);
    dt_rz_hook_(g_dt_rz.layer);
    g_dt_rz.wait_ns = g_dt_rz.next_ns = g_dt_rz.sched_ns = 0;
    g_dt_rz.wait_calls = g_dt_rz.next_calls = g_dt_rz.sched_calls = 0u;
    g_dt_rz.active = true;
    if (g_dt_rz.fn != NULL) g_dt_rz.fn(g_dt_rz.user, false, &zero);
}
- (void)ended:(NSNotification *)note
{
    DtDeskResizeHw hw;
    LNV_UNUSED(note);
    g_dt_rz.active = false;
    memset(&hw, 0, sizeof(hw));
    hw.wait_calls = g_dt_rz.wait_calls;
    hw.next_calls = g_dt_rz.next_calls;
    hw.sched_calls = g_dt_rz.sched_calls;
    if (hw.wait_calls > 0u) hw.wait_ms = (double)g_dt_rz.wait_ns / hw.wait_calls / 1e6;
    if (hw.next_calls > 0u) hw.next_ms = (double)g_dt_rz.next_ns / hw.next_calls / 1e6;
    if (hw.sched_calls > 0u) hw.sched_ms = (double)g_dt_rz.sched_ns / hw.sched_calls / 1e6;
    if (g_dt_rz.fn != NULL) g_dt_rz.fn(g_dt_rz.user, true, &hw);
}
@end

void dt_desk_resize_watch(const LnvPlatformWindow *window, void (*fn)(void *user, bool ended, const DtDeskResizeHw *hw), void *user)
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    if (g_dt_rz.watcher != nil) {
        [nc removeObserver:g_dt_rz.watcher];
        [g_dt_rz.watcher release];
        g_dt_rz.watcher = nil;
    }
    g_dt_rz.active = false;
    g_dt_rz.window = nil;
    g_dt_rz.layer = nil;
    g_dt_rz.fn = NULL;
    g_dt_rz.user = NULL;
    if (window == NULL || fn == NULL) return;
    g_dt_rz.window = dt_window(window);
    if (g_dt_rz.window == nil) return;
    g_dt_rz.layer = dt_metal(g_dt_rz.window.contentView.layer);
    g_dt_rz.fn = fn;
    g_dt_rz.user = user;
    g_dt_rz.watcher = [[DtResizeWatcher alloc] init];
    [nc addObserver:g_dt_rz.watcher selector:@selector(began:) name:NSWindowWillStartLiveResizeNotification object:g_dt_rz.window];
    [nc addObserver:g_dt_rz.watcher selector:@selector(ended:) name:NSWindowDidEndLiveResizeNotification object:g_dt_rz.window];
}

/* ==== What is nobody's business =============================================================== */

void dt_desk_names(void (*tell)(void *user, const char *name), void *user)
{
    char host[256];
    tell(user, NSHomeDirectory().UTF8String);
    tell(user, NSUserName().UTF8String);
    tell(user, NSFullUserName().UTF8String);
    tell(user, [NSHost currentHost].localizedName.UTF8String);
    if (gethostname(host, sizeof(host)) == 0) {
        char *dot;
        host[sizeof(host) - 1u] = '\0';
        dot = strchr(host, '.');
        if (dot != NULL) *dot = '\0';                         /* "mac.local" */
        tell(user, host);
    }
}
