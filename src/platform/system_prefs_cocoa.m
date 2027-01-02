/*
 * Lunivect Platform - native macOS Cocoa system preferences query & notifications (RFC-0026 §6.1).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (manual reference counting). Queries NSWorkspace accessibility
 * display options and NSColor.controlAccentColor (sRGB straight alpha, a=255), and listens for
 * NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification and NSSystemColorsDidChangeNotification.
 * Untested locally on macOS; validated via macOS CI.
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#import <AppKit/AppKit.h>
#import <Foundation/Foundation.h>
#import <SDL3/SDL.h>

#include "lunivect/core/time.h"

#include <signal.h>
#include <string.h>

typedef struct LnvCocoaSysPrefs_ {
    LnvMutex mu;
    bool alive;
    uint32_t wake_type;
    LnvAtomicU32 dirty;
    id holder;
    id ws_observer;
    id color_observer;
    dispatch_source_t signals[2];       /* SIGTERM, SIGINT */
    CFRunLoopObserverRef loops;
    bool other_loop;                    /* since a button was pressed the system has had the events to itself: a menu, a window that is resized */
} LnvCocoaSysPrefs_;

@interface LnvCocoaSysPrefsHolder_ : NSObject {
@public
    LnvMutex _lock;
    bool _lock_ok;
    LnvCocoaSysPrefs_ *_state;
}
- (instancetype)initWithState:(LnvCocoaSysPrefs_ *)st;
- (void)invalidate;
- (void)markDirty;
@end

static void lnv_cocoa_sysprefs_mark_dirty_(LnvCocoaSysPrefs_ *st)
{
    uint32_t wake_type = 0u;
    if (st == NULL) return;
    lnv_atomic_store_u32(&st->dirty, 1u, LNV_ORDER_RELEASE);
    lnv_mutex_lock(&st->mu);
    if (st->alive && st->wake_type != 0u) {
        wake_type = st->wake_type;
    }
    lnv_mutex_unlock(&st->mu);
    if (wake_type != 0u) {
        SDL_Event e;
        SDL_zero(e);
        e.type = wake_type;
        (void)SDL_PushEvent(&e);
    }
}

@implementation LnvCocoaSysPrefsHolder_
- (instancetype)initWithState:(LnvCocoaSysPrefs_ *)st
{
    self = [super init];
    if (self != nil) {
        _lock_ok = (lnv_mutex_init(&_lock) == LNV_OK);
        _state = st;
    }
    return self;
}
- (void)dealloc
{
    if (_lock_ok) {
        lnv_mutex_destroy(&_lock);
        _lock_ok = false;
    }
    [super dealloc];
}
- (void)invalidate
{
    if (!_lock_ok) {
        _state = NULL;
        return;
    }
    lnv_mutex_lock(&_lock);
    _state = NULL;
    lnv_mutex_unlock(&_lock);
}
- (void)markDirty
{
    if (!_lock_ok) return;
    lnv_mutex_lock(&_lock);
    if (_state != NULL) {
        lnv_cocoa_sysprefs_mark_dirty_(_state);
    }
    lnv_mutex_unlock(&_lock);
}
@end

/*
 * KI-2305: SDL notes SIGTERM and SIGINT in a flag that it looks at when it next pumps. Linux comes back from a wait when there is a signal;
 * AppKit does not, so `kill` did not end a program that had nothing to do. This only ends the wait: SDL still makes the event.
 */
static dispatch_source_t lnv_cocoa_wake_at_signal_(int sig, LnvCocoaSysPrefsHolder_ *holder)
{
    dispatch_queue_t main_q = dispatch_get_main_queue();
    dispatch_source_t source = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, (uintptr_t)sig, 0u, main_q);
    if (source == NULL) return NULL;
    dispatch_source_set_event_handler(source, ^{
        /* A little later: SDL's handler may be running on another thread just now. */
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(20 * NSEC_PER_MSEC)), main_q, ^{ [holder markDirty]; });
    });
    dispatch_resume(source);
    return source;
}

static void lnv_cocoa_loop_entered_(CFRunLoopObserverRef observer, CFRunLoopActivity activity, void *info)
{
    LNV_UNUSED(observer);
    LNV_UNUSED(activity);
    ((LnvCocoaSysPrefs_ *)info)->other_loop = true;
}

/* The event of the system that says that `button` (SDL's number) has been released; it stays in the queue. The system tells that the button is up
 * before the event gets here, up to 27 ms on a busy Mac: so this waits a little. Not if somebody else may have taken it (`gone`). Nil: it is not there. */
static NSEvent *lnv_cocoa_release_event_(uint8_t button, bool gone)
{
    const NSEventMask mask = button == SDL_BUTTON_LEFT ? NSEventMaskLeftMouseUp : button == SDL_BUTTON_RIGHT ? NSEventMaskRightMouseUp : NSEventMaskOtherMouseUp;
    const int64_t until = gone ? 0 : lnv_time_now_ns() + 200 * LNV_NS_PER_MS;
    for (;;) {
        NSEvent *const up = [NSApp nextEventMatchingMask:mask untilDate:[NSDate distantPast] inMode:NSDefaultRunLoopMode dequeue:NO];
        /* Of the other buttons only the first event is seen: SDL's number is one more than the system's, but the middle one is 2 for both. */
        if (up != nil && (mask != NSEventMaskOtherMouseUp || up.buttonNumber == (button == SDL_BUTTON_MIDDLE ? 2 : (NSInteger)button - 1))) return up;
        if (lnv_time_now_ns() >= until) return nil;
        lnv_sleep_ns(LNV_NS_PER_MS / 2);
    }
}

/*
 * KI-2315: SDL asks the system which buttons are down now, and says that one has been released before it goes on with the movements that are
 * still waiting, or with the entering of another window: at the place where the pointer was some steps ago. A program that was busy for a moment let go of things there. The event of the
 * release waits behind the movements and has the right place: the pointer goes there first, and is released then. With two buttons held, each
 * has an event of its own.
 */
static bool SDLCALL lnv_cocoa_release_watch_(void *user, SDL_Event *event)
{
    LnvCocoaSysPrefs_ *const st = (LnvCocoaSysPrefs_ *)user;
    if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN) st->other_loop = false;
    if (event->type != SDL_EVENT_MOUSE_BUTTON_UP || event->button.which == SDL_TOUCH_MOUSEID || event->button.which == SDL_PEN_MOUSEID ||
        ![NSThread isMainThread]) {
        return true;
    }
    @autoreleasepool {
        NSEvent *const now = NSApp.currentEvent;
        SDL_Window *const window = SDL_GetWindowFromID(event->button.windowID);
        NSWindow *const ns = (NSWindow *)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
        const uint8_t button = event->button.button;
        NSEvent *up;
        int height = 0;
        if (ns == nil || now == nil || (now.type != NSEventTypeMouseMoved && now.type != NSEventTypeMouseEntered && now.type != NSEventTypeLeftMouseDragged &&
                                        now.type != NSEventTypeRightMouseDragged && now.type != NSEventTypeOtherMouseDragged)) {
            return true;
        }
        up = lnv_cocoa_release_event_(button, st->other_loop);
        if (up != nil && SDL_GetWindowSize(window, NULL, &height)) {
            NSPoint at = up.locationInWindow;       /* on the screen, if it has no window */
            SDL_Event move;
            if (up.window != ns) at = [ns convertPointFromScreen:up.window != nil ? [up.window convertPointToScreen:at] : at];
            SDL_zero(move);
            move.motion.type = SDL_EVENT_MOUSE_MOTION;
            move.motion.timestamp = event->button.timestamp;
            move.motion.windowID = event->button.windowID;
            move.motion.which = event->button.which;
            move.motion.state = SDL_GetMouseState(NULL, NULL) | SDL_BUTTON_MASK(button);
            move.motion.x = (float)at.x;
            move.motion.y = (float)((CGFloat)height - at.y);
            move.motion.xrel = move.motion.x - event->button.x;
            move.motion.yrel = move.motion.y - event->button.y;
            event->button.x = move.motion.x;        /* SDL puts the event into its queue after this */
            event->button.y = move.motion.y;
            if (move.motion.xrel != 0.0f || move.motion.yrel != 0.0f) (void)SDL_PeepEvents(&move, 1, SDL_ADDEVENT, 0u, 0u);
        }
    }
    return true;
}

void *lnv_cocoa_system_prefs_init_(LnvPlatform *p, uint32_t wake_type)
{
    LnvCocoaSysPrefs_ *st;
    NSAutoreleasePool *pool;
    LnvCocoaSysPrefsHolder_ *holder;
    if (p == NULL) return NULL;
    st = (LnvCocoaSysPrefs_ *)lnv_alloc(p->allocator, sizeof(LnvCocoaSysPrefs_), LNV_ALIGNOF(LnvCocoaSysPrefs_));
    if (st == NULL) return NULL;
    memset(st, 0, sizeof(*st));
    if (lnv_mutex_init(&st->mu) != LNV_OK) {
        lnv_free(p->allocator, st, sizeof(LnvCocoaSysPrefs_), LNV_ALIGNOF(LnvCocoaSysPrefs_));
        return NULL;
    }
    st->alive = true;
    st->wake_type = wake_type;

    pool = [[NSAutoreleasePool alloc] init];
    holder = [[LnvCocoaSysPrefsHolder_ alloc] initWithState:st];
    st->holder = holder;
    if (holder != nil && holder->_lock_ok) {
        NSOperationQueue *main_q = [NSOperationQueue mainQueue];
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        NSNotificationCenter *ws_nc = ws != nil ? [ws notificationCenter] : nil;
        NSNotificationCenter *def_nc = [NSNotificationCenter defaultCenter];
        if (ws_nc != nil) {
            id obs = [ws_nc addObserverForName:NSWorkspaceAccessibilityDisplayOptionsDidChangeNotification
                                        object:nil
                                         queue:main_q
                                    usingBlock:^(NSNotification *note) {
                                        (void)note;
                                        [holder markDirty];
                                    }];
            if (obs != nil) st->ws_observer = [obs retain];
        }
        if (def_nc != nil) {
            id obs = [def_nc addObserverForName:NSSystemColorsDidChangeNotification
                                         object:nil
                                          queue:main_q
                                     usingBlock:^(NSNotification *note) {
                                         (void)note;
                                         [holder markDirty];
                                     }];
            if (obs != nil) st->color_observer = [obs retain];
        }
        st->signals[0] = lnv_cocoa_wake_at_signal_(SIGTERM, holder);
        st->signals[1] = lnv_cocoa_wake_at_signal_(SIGINT, holder);
        {
            CFRunLoopObserverContext of_st;
            memset(&of_st, 0, sizeof(of_st));
            of_st.info = st;
            st->loops = CFRunLoopObserverCreate(NULL, kCFRunLoopEntry, true, 0, lnv_cocoa_loop_entered_, &of_st);
        }
        if (st->loops != NULL) {
            CFRunLoopAddObserver(CFRunLoopGetMain(), st->loops, (CFStringRef)NSEventTrackingRunLoopMode);
            CFRunLoopAddObserver(CFRunLoopGetMain(), st->loops, (CFStringRef)NSModalPanelRunLoopMode);
            (void)SDL_AddEventWatch(lnv_cocoa_release_watch_, st);  /* no memory: as SDL does it */
        }
    }
    [pool drain];
    return st;
}

void lnv_cocoa_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LnvCocoaSysPrefs_ *st = (LnvCocoaSysPrefs_ *)state;
    NSAutoreleasePool *pool;
    size_t i;
    if (st == NULL) return;

    SDL_RemoveEventWatch(lnv_cocoa_release_watch_, st);
    if (st->loops != NULL) {
        CFRunLoopObserverInvalidate(st->loops);
        CFRelease(st->loops);
        st->loops = NULL;
    }
    for (i = 0u; i < sizeof(st->signals) / sizeof(st->signals[0]); ++i) {
        if (st->signals[i] == NULL) continue;
        dispatch_source_cancel(st->signals[i]);
        dispatch_release(st->signals[i]);
    }
    lnv_mutex_lock(&st->mu);
    st->alive = false;
    st->wake_type = 0u;
    lnv_mutex_unlock(&st->mu);

    pool = [[NSAutoreleasePool alloc] init];
    if (st->holder != nil) {
        [(LnvCocoaSysPrefsHolder_ *)st->holder invalidate];
    }
    if (st->ws_observer != nil) {
        [[[NSWorkspace sharedWorkspace] notificationCenter] removeObserver:st->ws_observer];
        [st->ws_observer release];
        st->ws_observer = nil;
    }
    if (st->color_observer != nil) {
        [[NSNotificationCenter defaultCenter] removeObserver:st->color_observer];
        [st->color_observer release];
        st->color_observer = nil;
    }
    if (st->holder != nil) {
        [st->holder release];
        st->holder = nil;
    }
    [pool drain];

    lnv_mutex_destroy(&st->mu);
    lnv_free(p->allocator, st, sizeof(LnvCocoaSysPrefs_), LNV_ALIGNOF(LnvCocoaSysPrefs_));
}

bool lnv_cocoa_system_prefs_take_dirty_(void *state)
{
    LnvCocoaSysPrefs_ *st = (LnvCocoaSysPrefs_ *)state;
    if (st == NULL) return false;
    return lnv_atomic_exchange_u32(&st->dirty, 0u, LNV_ORDER_ACQ_REL) != 0u;
}

LnvResult lnv_cocoa_system_prefs_query_(LnvSystemPrefs *out)
{
    NSAutoreleasePool *pool;
    if (out == NULL) return LNV_ERR_INVALID_ARGUMENT;
    pool = [[NSAutoreleasePool alloc] init];
    {
        NSWorkspace *ws = [NSWorkspace sharedWorkspace];
        if (ws != nil) {
            if ([ws respondsToSelector:@selector(accessibilityDisplayShouldIncreaseContrast)]) {
                out->high_contrast = ws.accessibilityDisplayShouldIncreaseContrast ? true : false;
                out->known_mask |= LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
            }
            if ([ws respondsToSelector:@selector(accessibilityDisplayShouldReduceMotion)]) {
                out->reduced_motion = ws.accessibilityDisplayShouldReduceMotion ? true : false;
                out->known_mask |= LNV_SYS_PREF_REDUCED_MOTION_KNOWN;
            }
            if ([ws respondsToSelector:@selector(accessibilityDisplayShouldReduceTransparency)]) {
                out->reduced_transparency = ws.accessibilityDisplayShouldReduceTransparency ? true : false;
                out->known_mask |= LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN;
            }
        }
        if (@available(macOS 10.14, *)) {
            NSColor *accent = [NSColor controlAccentColor];
            if (accent != nil) {
                NSColor *srgb = [accent colorUsingColorSpace:[NSColorSpace sRGBColorSpace]];
                if (srgb != nil) {
                    CGFloat r = 0.0, g = 0.0, b = 0.0, a = 1.0;
                    [srgb getRed:&r green:&g blue:&b alpha:&a];
                    if (lnv_system_prefs_color_from_srgb_f64_((double)r, (double)g, (double)b,
                                                              &out->accent_color)) {
                        out->known_mask |= LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
                    }
                }
            }
        }
    }
    [pool drain];
    return LNV_OK;
}

#elif defined(__APPLE__)

void *lnv_cocoa_system_prefs_init_(LnvPlatform *p, uint32_t wake_type)
{
    LNV_UNUSED(p);
    LNV_UNUSED(wake_type);
    return NULL;
}

void lnv_cocoa_system_prefs_destroy_(LnvPlatform *p, void *state)
{
    LNV_UNUSED(p);
    LNV_UNUSED(state);
}

bool lnv_cocoa_system_prefs_take_dirty_(void *state)
{
    LNV_UNUSED(state);
    return false;
}

LnvResult lnv_cocoa_system_prefs_query_(LnvSystemPrefs *out)
{
    LNV_UNUSED(out);
    return LNV_OK;
}

#endif /* __APPLE__ */
