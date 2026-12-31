/*
 * Lunivect Platform - what a screen of a Mac, a phone or a tablet from Apple can show (RFC-0055 section 10.2).
 * SPDX-License-Identifier: MIT
 *
 * Only properties that the system keeps anyway: cheap enough for every frame. The headroom moves by itself, with the brightness of the
 * screen and with the light in the room, and only after a layer has asked for it (src/gpu/metal does that).
 */
#include "window_color_apple.h"

#if defined(LNV_WINDOW_COLOR_APPLE_)

#include <TargetConditionals.h>

#if TARGET_OS_IPHONE

#import <UIKit/UIKit.h>

bool lnv_apple_screen_(const LnvNativeSurface *surface, LnvAppleScreen_ *out)
{
    @autoreleasepool {
        UIView *const view = (UIView *)surface->window;
        UIScreen *const screen = view.window.windowScene.screen;
        if (screen == nil) return false;
        out->wide = screen.traitCollection.displayGamut == UIDisplayGamutP3;
        out->headroom = out->max_headroom = 1.0f;
        if (@available(iOS 16.0, *)) {
            out->headroom = (float)screen.currentEDRHeadroom;
            out->max_headroom = (float)screen.potentialEDRHeadroom;
        }
        return true;
    }
}

#else

#import <AppKit/AppKit.h>

bool lnv_apple_screen_(const LnvNativeSurface *surface, LnvAppleScreen_ *out)
{
    @autoreleasepool {
        NSView *const view = (NSView *)surface->window;
        NSScreen *const screen = view.window.screen;
        if (screen == nil) return false;
        out->wide = [screen canRepresentDisplayGamut:NSDisplayGamutP3] ? true : false;
        out->headroom = (float)screen.maximumExtendedDynamicRangeColorComponentValue;
        out->max_headroom = out->headroom;
        if (@available(macOS 10.15, *)) out->max_headroom = (float)screen.maximumPotentialExtendedDynamicRangeColorComponentValue;
        return true;
    }
}

#endif
#endif /* LNV_WINDOW_COLOR_APPLE_ */
