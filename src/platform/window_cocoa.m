/*
 * Lunivect Platform - a window of a Mac that is seen through, and the material that lies under it (RFC-0030 section 4.2, RFC-0054
 * section 4), and one that does not take the keyboard (RFC-0030 section 4.3).
 * SPDX-License-Identifier: MIT
 *
 * The material is a view of the system under the view that Metal draws into. That it turns into a plain colour while another program is
 * in front, or when the user has turned transparency off, is the system's doing.
 */
#include "window_cocoa.h"

#include <string.h>

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

#if defined(LNV_PLATFORM_HAS_SDL3) && defined(__APPLE__) && TARGET_OS_OSX

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>

/* The round corners of a window of the system; there is no asking for them. */
#define LNV_COCOA_CORNER_26_ 16.0
#define LNV_COCOA_CORNER_    10.0

@interface LnvCocoaGroundView_ : NSView
@end

@implementation LnvCocoaGroundView_
- (NSView *)hitTest:(NSPoint)point
{
    (void)point;
    return nil;        /* clicks are for the view of SDL that it lies in */
}
@end

static CGFloat lnv_cocoa_corner_(void)
{
    if (@available(macOS 26.0, *)) return LNV_COCOA_CORNER_26_;
    return LNV_COCOA_CORNER_;
}

/* Glass is for what floats over the rest; Apple does not want it for the ground of a main window. */
static NSView *lnv_cocoa_material_view_(LnvWindowMaterial material, CGFloat corner, NSView *now)
{
    Class glass = material == LNV_WINDOW_MATERIAL_TRANSIENT ? NSClassFromString(@"NSGlassEffectView") : Nil;      /* macOS 26 */
    NSVisualEffectView *v;
    if (glass != Nil) {
        NSView *g = [[[glass alloc] initWithFrame:NSZeroRect] autorelease];
        if ([g respondsToSelector:NSSelectorFromString(@"setCornerRadius:")]) [g setValue:@(corner) forKey:@"cornerRadius"];
        return g;
    }
    v = [now isKindOfClass:[NSVisualEffectView class]] ? (NSVisualEffectView *)now : [[[NSVisualEffectView alloc] initWithFrame:NSZeroRect] autorelease];
    v.blendingMode = NSVisualEffectBlendingModeBehindWindow;
    v.state = NSVisualEffectStateFollowsWindowActiveState;
    v.material = material == LNV_WINDOW_MATERIAL_MAIN     ? NSVisualEffectMaterialUnderWindowBackground
                 : material == LNV_WINDOW_MATERIAL_TABBED ? NSVisualEffectMaterialTitlebar
                                                          : NSVisualEffectMaterialPopover;
    return v;
}

static void lnv_cocoa_clip_(NSView *view, BOOL clip)
{
    /* In the headers since the SDK of macOS 14, in the system long before. */
    if ([view respondsToSelector:NSSelectorFromString(@"setClipsToBounds:")]) [view setValue:@(clip) forKey:@"clipsToBounds"];
}

void lnv_cocoa_click_through_(void *nswindow, bool enabled)
{
    @autoreleasepool {
        ((NSWindow *)nswindow).ignoresMouseEvents = enabled ? YES : NO;
    }
}

void lnv_cocoa_ground_init_(LnvCocoaGround_ *g, void *nswindow, LnvCocoaFrame_ frame)
{
    memset(g, 0, sizeof(*g));
    g->nswindow = nswindow;
    g->frame = frame;
}

void lnv_cocoa_ground_keep_(const LnvCocoaGround_ *g, bool click_through)
{
    if (g->nswindow == NULL) return;
    @autoreleasepool {
        NSWindow *const w = (NSWindow *)g->nswindow;
        NSView *const content = w.contentView, *const view = (NSView *)g->view;
        const BOOL full = (w.styleMask & NSWindowStyleMaskFullScreen) != 0, shadow = g->framed && !full;
        if (w.ignoresMouseEvents != (click_through ? YES : NO)) w.ignoresMouseEvents = click_through ? YES : NO;
        if (w.hasShadow != shadow) w.hasShadow = shadow;
        if (g->frame == LNV_COCOA_FRAME_OWN_ && g->framed) {
            const CGFloat corner = full ? 0.0 : lnv_cocoa_corner_();
            if (content.layer.cornerRadius != corner) content.layer.cornerRadius = corner;
        }
        if (g->frame == LNV_COCOA_FRAME_SYSTEM_) {
            const BOOL clear = view != nil && !full;       /* in full screen the bar comes down over what the application draws */
            if (w.titlebarAppearsTransparent != clear) w.titlebarAppearsTransparent = clear;
        }
        if (view != nil) {
            NSRect r = content.bounds;
            r.size.height += w.frame.size.height - [w contentRectForFrameRect:w.frame].size.height;      /* under the title bar, too */
            if (!NSEqualRects(view.frame, r)) view.frame = r;
        }
    }
}

bool lnv_cocoa_ground_set_(LnvCocoaGround_ *g, LnvWindowMaterial material, bool dark)
{
    @autoreleasepool {
        NSWindow *const w = (NSWindow *)g->nswindow;
        NSView *const content = w.contentView;
        NSView *view = (NSView *)g->view;
        if (material == LNV_WINDOW_MATERIAL_NONE) {
            [view removeFromSuperview];
            g->view = NULL;
            w.appearance = nil;
        } else {
            NSView *const now = view.subviews.firstObject;
            NSView *const inner = lnv_cocoa_material_view_(material, g->frame == LNV_COCOA_FRAME_OWN_ ? lnv_cocoa_corner_() : 0.0, now);
            if (view == nil) view = [[[LnvCocoaGroundView_ alloc] initWithFrame:content.bounds] autorelease];
            if (view == nil || inner == nil) return false;
            if (inner != now) {
                [now removeFromSuperview];
                inner.frame = view.bounds;
                inner.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
                [view addSubview:inner];
            }
            if (g->view == NULL) {
                lnv_cocoa_clip_(content, g->frame == LNV_COCOA_FRAME_OWN_);
                [content addSubview:view positioned:NSWindowBelow relativeTo:nil];
                g->view = (void *)view;
            }
            g->framed = g->frame != LNV_COCOA_FRAME_BARE_;
            w.appearance = [NSAppearance appearanceNamed:dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua];
        }
        lnv_cocoa_ground_keep_(g, w.ignoresMouseEvents);
        [w invalidateShadow];
        return true;
    }
}

/* ==== back from full screen (KI-2303) ============================================================ */

@interface LnvCocoaBack_ : NSObject {
  @public
    NSRect content;    /* not the frame: SDL has given the window another one by now, with a title bar */
    BOOL known;
}
@end

@implementation LnvCocoaBack_
- (void)enters:(NSNotification *)note
{
    NSWindow *w = (NSWindow *)note.object;
    content = [w contentRectForFrameRect:w.frame];
    known = YES;
}

/* SDL has heard of it before: it has put back the style, and what it was told meanwhile. */
- (void)left:(NSNotification *)note
{
    NSWindow *w = (NSWindow *)note.object;
    const BOOL put = known && !NSEqualRects([w contentRectForFrameRect:w.frame], content);
    known = NO;
    if (!put) return;
    for (NSScreen *s in NSScreen.screens) {
        if (!NSIntersectsRect(s.visibleFrame, content)) continue;     /* that screen may have gone */
        [w setFrame:[w frameRectForContentRect:content] display:YES];
        return;
    }
}

- (void)dealloc
{
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [super dealloc];
}
@end

void *lnv_cocoa_back_watch_(void *nswindow)
{
    @autoreleasepool {
        NSNotificationCenter *c = NSNotificationCenter.defaultCenter;
        LnvCocoaBack_ *b = [[LnvCocoaBack_ alloc] init];
        if (b == nil) return NULL;
        [c addObserver:b selector:@selector(enters:) name:NSWindowWillEnterFullScreenNotification object:(NSWindow *)nswindow];
        [c addObserver:b selector:@selector(left:) name:NSWindowDidExitFullScreenNotification object:(NSWindow *)nswindow];
        return b;
    }
}

void lnv_cocoa_back_forget_(void *watch)
{
    if (watch != NULL) ((LnvCocoaBack_ *)watch)->known = NO;
}

void lnv_cocoa_back_free_(void *watch)
{
    [(LnvCocoaBack_ *)watch release];
}

/* ==== the ground of a window, and its border (KI-301) ============================================ */

void lnv_cocoa_layer_ground_(void *layer, LnvColor8 color)
{
    @autoreleasepool {
        CAMetalLayer *l = (CAMetalLayer *)layer;
        NSColor *c = color.a == 0u ? NSColor.blackColor
                                   : [NSColor colorWithSRGBRed:color.r / 255.0 green:color.g / 255.0 blue:color.b / 255.0 alpha:1.0];
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        l.backgroundColor = c.CGColor;
        l.contentsGravity = kCAGravityTopLeft;
        [CATransaction commit];
    }
}

bool lnv_cocoa_layer_pulled_(void *nswindow, void *layer, bool *on)
{
    const bool pulled = ((NSWindow *)nswindow).inLiveResize;
    CAMetalLayer *l = (CAMetalLayer *)layer;
    if (pulled) {
        if (!l.presentsWithTransaction) l.presentsWithTransaction = YES;
    } else if (*on) {
        l.presentsWithTransaction = NO;
    }
    *on = pulled;
    return pulled;
}

/* ==== a window without the keyboard (RFC-0030 section 4.3) ======================================= */

@interface LnvCocoaPanel_ : NSPanel {
@public
    BOOL wanted;                       /* the application has asked for the keyboard: lnv_platform_window_raise */
}
@end

@implementation LnvCocoaPanel_
- (void)dealloc
{
    [NSNotificationCenter.defaultCenter removeObserver:self];
    [super dealloc];
}
- (BOOL)canBecomeKeyWindow
{
    return wanted;
}
- (BOOL)canBecomeMainWindow
{
    return NO;
}
/* The next click does not bring it back. Not in -resignKeyWindow: when the keyboard goes to another program AppKit only says so. */
- (void)keyLost:(NSNotification *)n
{
    (void)n;
    wanted = NO;
}
/* SDL writes the whole of both of these when the frame changes and around full screen. */
- (void)setStyleMask:(NSWindowStyleMask)mask
{
    [super setStyleMask:mask | NSWindowStyleMaskNonactivatingPanel];
}
- (void)setCollectionBehavior:(NSWindowCollectionBehavior)b
{
    /* So that it can lie over a window that fills the screen. */
    if ((b & NSWindowCollectionBehaviorFullScreenPrimary) == 0u) {
        b = (b & ~(NSWindowCollectionBehavior)NSWindowCollectionBehaviorFullScreenNone) | NSWindowCollectionBehaviorFullScreenAuxiliary;
    }
    [super setCollectionBehavior:b];
}
/* No beep for a key that nothing takes. */
- (void)doCommandBySelector:(SEL)what
{
    (void)what;
}
@end

/* What the view of SDL does in a window that SDL makes. */
@interface LnvCocoaPanelView_ : NSView {
@public
    NSCursor *cursor;
}
@end

@implementation LnvCocoaPanelView_
- (void)dealloc
{
    [cursor release];
    [super dealloc];
}
- (BOOL)acceptsFirstMouse:(NSEvent *)e
{
    (void)e;
    return YES;
}
- (BOOL)mouseDownCanMoveWindow
{
    return YES;                        /* only while SDL has the window moved by its ground */
}
- (BOOL)needsPanelToBecomeKey
{
    return NO;                         /* with becomesKeyOnlyIfNeeded: a click is no wish for the keyboard */
}
- (void)rightMouseDown:(NSEvent *)e
{
    [self.nextResponder rightMouseDown:e];
}
- (void)updateTrackingAreas
{
    const NSTrackingAreaOptions o = NSTrackingMouseEnteredAndExited | NSTrackingMouseMoved | NSTrackingCursorUpdate | NSTrackingActiveAlways |
                                    NSTrackingInVisibleRect;
    [super updateTrackingAreas];
    if (self.trackingAreas.count != 0u) return;
    [self addTrackingArea:[[[NSTrackingArea alloc] initWithRect:NSZeroRect options:o owner:self userInfo:nil] autorelease]];
}
/* SDL looks where the mouse is whenever it moves, and takes only such an event. Without the one at the end it would stay over the window. */
- (void)crossed:(NSEvent *)e
{
    NSEvent *m = [NSEvent mouseEventWithType:NSEventTypeMouseMoved location:e.locationInWindow modifierFlags:e.modifierFlags timestamp:e.timestamp
                                windowNumber:e.windowNumber context:nil eventNumber:0 clickCount:0 pressure:0.0f];
    if (m != nil) [self.nextResponder mouseMoved:m];
}
- (void)mouseEntered:(NSEvent *)e
{
    [self crossed:e];
}
- (void)mouseExited:(NSEvent *)e
{
    [self crossed:e];
}
- (void)resetCursorRects
{
    if (cursor != nil) [self addCursorRect:self.bounds cursor:cursor];
}
/* A window without the keyboard has no cursor rectangles. */
- (void)cursorUpdate:(NSEvent *)e
{
    (void)e;
    if (!self.window.keyWindow) [cursor set];
}
@end

void *lnv_cocoa_panel_create_(const char *title, int32_t width, int32_t height, bool bare, bool resizable)
{
    @autoreleasepool {
        const NSRect screen = NSScreen.screens.count != 0u ? NSScreen.screens.firstObject.frame : NSZeroRect;
        const NSRect r = NSMakeRect(floor(NSMidX(screen) - width / 2.0), floor(NSMidY(screen) - height / 2.0), width, height);
        const NSWindowStyleMask mask = NSWindowStyleMaskNonactivatingPanel | NSWindowStyleMaskMiniaturizable |
                                       (bare ? 0u : NSWindowStyleMaskTitled | NSWindowStyleMaskClosable) | (resizable ? NSWindowStyleMaskResizable : 0u);
        LnvCocoaPanel_ *w = [[LnvCocoaPanel_ alloc] initWithContentRect:r styleMask:mask backing:NSBackingStoreBuffered defer:NO];
        LnvCocoaPanelView_ *v = [[[LnvCocoaPanelView_ alloc] initWithFrame:NSMakeRect(0, 0, width, height)] autorelease];
        NSString *name = title != NULL ? [NSString stringWithUTF8String:title] : nil;
        if (w == nil || v == nil) {
            [w release];
            return NULL;
        }
        [NSNotificationCenter.defaultCenter addObserver:w selector:@selector(keyLost:) name:NSWindowDidResignKeyNotification object:w];
        w.releasedWhenClosed = NO;
        w.hidesOnDeactivate = NO;
        w.becomesKeyOnlyIfNeeded = YES;
        w.colorSpace = NSColorSpace.sRGBColorSpace;
        w.tabbingMode = NSWindowTabbingModeDisallowed;
        w.collectionBehavior = NSWindowCollectionBehaviorFullScreenAuxiliary;
        w.contentView = v;
        if (name != nil) w.title = name;
        return w;
    }
}

void lnv_cocoa_panel_destroy_(void *panel)
{
    @autoreleasepool {
        LnvCocoaPanel_ *w = (LnvCocoaPanel_ *)panel;
        if (w == nil) return;
        [w.parentWindow removeChildWindow:w];
        [w orderOut:nil];
        w.contentView = nil;
        [w close];
        [w release];
    }
}

void lnv_cocoa_panel_show_(void *panel)
{
    @autoreleasepool {
        [(LnvCocoaPanel_ *)panel orderFrontRegardless];
    }
}

void lnv_cocoa_panel_raise_(void *panel)
{
    @autoreleasepool {
        LnvCocoaPanel_ *w = (LnvCocoaPanel_ *)panel;
        if (w.miniaturized) [w deminiaturize:nil];
        [w orderFrontRegardless];
        w->wanted = YES;
        [w makeKeyWindow];
        if (!w.keyWindow) w->wanted = NO;
    }
}

static NSCursor *lnv_cocoa_panel_shape_(LnvSystemCursor cursor)
{
    switch (cursor) {
    case LNV_CURSOR_TEXT: return NSCursor.IBeamCursor;
    case LNV_CURSOR_CROSSHAIR: return NSCursor.crosshairCursor;
    case LNV_CURSOR_RESIZE_EW: return NSCursor.resizeLeftRightCursor;
    case LNV_CURSOR_RESIZE_NS: return NSCursor.resizeUpDownCursor;
    case LNV_CURSOR_NOT_ALLOWED: return NSCursor.operationNotAllowedCursor;
    case LNV_CURSOR_POINTER: return NSCursor.pointingHandCursor;
    case LNV_CURSOR_GRAB: return NSCursor.openHandCursor;
    case LNV_CURSOR_GRABBING: return NSCursor.closedHandCursor;
    case LNV_CURSOR_HIDDEN:
        return [[[NSCursor alloc] initWithImage:[[[NSImage alloc] initWithSize:NSMakeSize(1, 1)] autorelease] hotSpot:NSZeroPoint] autorelease];
    default: return NSCursor.arrowCursor;
    }
}

void lnv_cocoa_panel_cursor_(void *panel, LnvSystemCursor cursor)
{
    @autoreleasepool {
        LnvCocoaPanel_ *w = (LnvCocoaPanel_ *)panel;
        LnvCocoaPanelView_ *v = (LnvCocoaPanelView_ *)w.contentView;
        NSCursor *shape = [lnv_cocoa_panel_shape_(cursor) retain];
        [v->cursor release];
        v->cursor = shape;
        if (w.keyWindow) [w invalidateCursorRectsForView:v];
        else [shape set];
    }
}

#endif
