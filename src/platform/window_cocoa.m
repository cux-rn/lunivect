/*
 * Lunivect Platform - a window of a Mac that is seen through, and the material that lies under it (RFC-0030 section 4.2, RFC-0054
 * section 4).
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
    /* Until somebody has said so, a click on a place without colour goes to the window below. */
    lnv_cocoa_click_through_(nswindow, false);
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

#endif
