/*
 * For tests on a Mac without a person: what the screen shows, and a mouse of our own.
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_TESTS_PLATFORM_MAC_SCREEN_H
#define LUNIVECT_TESTS_PLATFORM_MAC_SCREEN_H

#import <AppKit/AppKit.h>

#include <dlfcn.h>
#include <math.h>
#include <objc/message.h>
#include <stdatomic.h>
#include <unistd.h>

typedef struct MacPixel { int r, g, b, a; } MacPixel;

/* Where the y of a window starts at the bottom, that of a picture and of the mouse starts at the top. */
static inline double mac_flip(double y)
{
    return NSMaxY(NSScreen.screens.firstObject.frame) - y;
}

/* Without the permission the picture would be the wallpaper, and asking for it opens a dialog. */
static inline bool mac_may_look(void)
{
    bool (*ask)(void) = (bool (*)(void))dlsym(RTLD_DEFAULT, "CGPreflightScreenCaptureAccess");
    return ask != NULL && ask() && dlsym(RTLD_DEFAULT, "CGWindowListCreateImage") != NULL;
}

/* What is on the screen in `r`, NULL if it cannot be had. The SDK does not declare the function any more; the system has it. */
static inline CGImageRef mac_look(NSRect r)
{
    typedef CGImageRef (*Look)(CGRect, CGWindowListOption, CGWindowID, CGWindowImageOption);
    Look look = (Look)dlsym(RTLD_DEFAULT, "CGWindowListCreateImage");
    if (look == NULL) return NULL;
    return look(CGRectMake(r.origin.x, mac_flip(NSMaxY(r)), r.size.width, r.size.height), kCGWindowListOptionOnScreenOnly, kCGNullWindowID,
                kCGWindowImageDefault);
}

/* A pixel of the picture; x and y go from 0 to 1, from the left and from the top. */
static inline MacPixel mac_pixel(CGImageRef img, double x, double y)
{
    unsigned char px[4] = {0};
    const double w = (double)CGImageGetWidth(img), h = (double)CGImageGetHeight(img);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = CGBitmapContextCreate(px, 1, 1, 8, 4, cs, (CGBitmapInfo)kCGImageAlphaPremultipliedLast);
    MacPixel p;
    CGContextDrawImage(c, CGRectMake(-floor(x * w), -(h - 1.0 - floor(y * h)), w, h), img);
    CGContextRelease(c);
    CGColorSpaceRelease(cs);
    p.r = px[0];
    p.g = px[1];
    p.b = px[2];
    p.a = px[3];
    return p;
}

/* x and y as a window has them. */
static inline void mac_mouse(CGEventType type, double x, double y)
{
    CGEventRef e = CGEventCreateMouseEvent(NULL, type, CGPointMake(x, mac_flip(y)), kCGMouseButtonLeft);
    if (type != kCGEventMouseMoved) CGEventSetIntegerValueField(e, kCGMouseEventClickState, 1);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

/* A key of the American keyboard, by its number there: a 0, b 11, c 8, esc 53. */
static inline void mac_key(unsigned short code)
{
    int i;
    for (i = 0; i < 2; ++i) {
        CGEventRef e = CGEventCreateKeyboardEvent(NULL, code, i == 0);
        CGEventSetFlags(e, 0);                   /* else it has what the system believes to be held: Ctrl, after some tests */
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        usleep(20000);
    }
}

/*
 * A second screen that nobody sees, as long as what this returns lives (the caller releases it); nil if there is none to be had.
 * `twice`: two pixels for every point. The system has this for itself and does not declare it.
 */
static inline id mac_screen_add(unsigned width, unsigned height, bool twice)
{
    Class dc = NSClassFromString(@"CGVirtualDisplayDescriptor"), mc = NSClassFromString(@"CGVirtualDisplayMode");
    Class sc = NSClassFromString(@"CGVirtualDisplaySettings"), vc = NSClassFromString(@"CGVirtualDisplay");
    id d, m, s, v;
    const unsigned k = twice ? 2u : 1u;
    if (dc == Nil || mc == Nil || sc == Nil || vc == Nil) return nil;
    @try {
        d = [[[dc alloc] init] autorelease];
        [d setValue:dispatch_get_main_queue() forKey:@"queue"];
        [d setValue:@"Lunivect test" forKey:@"name"];
        [d setValue:@(width * k) forKey:@"maxPixelsWide"];
        [d setValue:@(height * k) forKey:@"maxPixelsHigh"];
        [d setValue:[NSValue valueWithSize:NSMakeSize(width * 0.25, height * 0.25)] forKey:@"sizeInMillimeters"];
        [d setValue:@0x1234 forKey:@"productID"];
        [d setValue:@0x3456 forKey:@"vendorID"];
        [d setValue:@1 forKey:@"serialNum"];
        m = ((id (*)(id, SEL, unsigned, unsigned, double))objc_msgSend)([mc alloc], NSSelectorFromString(@"initWithWidth:height:refreshRate:"), width, height, 60.0);
        s = [[[sc alloc] init] autorelease];
        [s setValue:@(twice ? 1u : 0u) forKey:@"hiDPI"];
        [s setValue:@[ [m autorelease] ] forKey:@"modes"];
        v = ((id (*)(id, SEL, id))objc_msgSend)([vc alloc], NSSelectorFromString(@"initWithDescriptor:"), d);
        if (v == nil) return nil;
        if (!((BOOL (*)(id, SEL, id))objc_msgSend)(v, NSSelectorFromString(@"applySettings:"), s)) {
            [v release];
            return nil;
        }
        return v;
    } @catch (NSException *e) {
        printf("  no second screen: %s\n", e.reason.UTF8String);
        return nil;
    }
}

/* For a test that has failed: whose windows are at a place, from the front to the back. */
static inline void mac_say_who(const char *what, double x, double y)
{
    CFArrayRef all = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    CFIndex i;
    printf("  %s (%.0f %.0f):", what, x, y);
    for (i = 0; all != NULL && i < CFArrayGetCount(all); ++i) {
        NSDictionary *d = (NSDictionary *)CFArrayGetValueAtIndex(all, i);
        CGRect r = CGRectZero;
        if (!CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)[d objectForKey:(NSString *)kCGWindowBounds], &r)) continue;
        if (!CGRectContainsPoint(r, CGPointMake(x, mac_flip(y)))) continue;
        printf(" %s/%d#%d;", [[d objectForKey:(NSString *)kCGWindowOwnerName] UTF8String], [[d objectForKey:(NSString *)kCGWindowLayer] intValue],
               [[d objectForKey:(NSString *)kCGWindowNumber] intValue]);
    }
    printf("\n");
    if (all != NULL) CFRelease(all);
}

/* A drag. It runs on a thread of its own (mac_hand): while something is dragged, the main one belongs to the system. */
typedef struct MacPath {
    double x0, y0, x1, y1;
    int hold_ms;                 /* over the target, before the button is released */
    bool esc;                    /* pressed then */
    bool waits;                  /* after the first steps, until `begun`, at most five seconds: a program that has just started is slow */
    atomic_bool begun, done;
} MacPath;

static inline void *mac_hand(void *path)
{
    MacPath *m = (MacPath *)path;
    int i, k;
    mac_mouse(kCGEventMouseMoved, m->x0, m->y0);
    usleep(100000);
    mac_mouse(kCGEventLeftMouseDown, m->x0, m->y0);
    usleep(50000);
    for (i = 1; i <= 30; ++i) {
        mac_mouse(kCGEventLeftMouseDragged, m->x0 + (m->x1 - m->x0) * i / 30.0, m->y0 + (m->y1 - m->y0) * i / 30.0);
        usleep(12000);
        for (k = 0; i == 5 && m->waits && !atomic_load(&m->begun) && k < 500; ++k) usleep(10000);
    }
    usleep((useconds_t)m->hold_ms * 1000u);
    for (i = 0; m->esc && i < 2; ++i) {
        CGEventRef e = CGEventCreateKeyboardEvent(NULL, 53, i == 0);
        CGEventPost(kCGHIDEventTap, e);
        CFRelease(e);
        usleep(i == 0 ? 50000u : 900000u);       /* the picture flies back first */
    }
    mac_mouse(kCGEventLeftMouseUp, m->x1, m->y1);
    atomic_store(&m->done, true);
    return NULL;
}

#endif
