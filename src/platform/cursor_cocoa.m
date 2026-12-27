/*
 * Lunivect Platform - the two cursors of macOS that SDL does not have: the open and the closed hand (RFC-0043 §18.2).
 * SPDX-License-Identifier: MIT
 *
 * Compiled with -fno-objc-arc (manual reference counting). SDL can only make a cursor of a picture, so this takes the picture of
 * the NSCursor, once for each of the two pixel ratios that screens have.
 */
#include "platform_internal.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX

#import <AppKit/AppKit.h>
#include <SDL3/SDL.h>

/* The picture with `ratio` pixels for a point; NULL: there is none. */
static SDL_Surface *lnv_cocoa_picture_(NSImage *image, int ratio)
{
    const NSSize size = [image size];
    const int w = (int)size.width * ratio, h = (int)size.height * ratio;
    NSBitmapImageRep *rep;
    NSGraphicsContext *context;
    SDL_Surface *out;
    int x, y;
    if (w <= 0 || h <= 0 || w > 512 || h > 512) return NULL;
    rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
                                                  pixelsWide:w
                                                  pixelsHigh:h
                                               bitsPerSample:8
                                             samplesPerPixel:4
                                                    hasAlpha:YES
                                                    isPlanar:NO
                                              colorSpaceName:NSDeviceRGBColorSpace
                                                 bytesPerRow:w * 4
                                                bitsPerPixel:32];
    if (rep == nil) return NULL;
    [rep setSize:size]; /* points: what is drawn in them fills all of the pixels */
    context = [NSGraphicsContext graphicsContextWithBitmapImageRep:rep];
    out = context != nil ? SDL_CreateSurface(w, h, SDL_PIXELFORMAT_ARGB8888) : NULL;
    if (out != NULL) {
        const unsigned char *from;
        [NSGraphicsContext saveGraphicsState];
        [NSGraphicsContext setCurrentContext:context];
        [image drawInRect:NSMakeRect(0.0, 0.0, size.width, size.height)
                 fromRect:NSZeroRect
                operation:NSCompositingOperationCopy
                 fraction:1.0];
        [context flushGraphics];
        [NSGraphicsContext restoreGraphicsState];
        from = [rep bitmapData];
        for (y = 0; y < h; ++y) {
            Uint32 *row = (Uint32 *)(void *)((Uint8 *)out->pixels + (size_t)y * (size_t)out->pitch);
            for (x = 0; x < w; ++x, from += 4) { /* SDL wants it without the alpha in the colors */
                const Uint32 a = from[3];
                const Uint32 half = a / 2u;
                row[x] = a == 0u ? 0u
                                 : (a << 24) | (SDL_min(255u, (from[0] * 255u + half) / a) << 16) |
                                       (SDL_min(255u, (from[1] * 255u + half) / a) << 8) | SDL_min(255u, (from[2] * 255u + half) / a);
            }
        }
    }
    [rep release];
    return out;
}

SDL_Cursor *lnv_cocoa_hand_cursor_(bool closed)
{
    SDL_Cursor *out = NULL;
    @autoreleasepool {
        NSCursor *cursor = closed ? [NSCursor closedHandCursor] : [NSCursor openHandCursor];
        const NSPoint hot = [cursor hotSpot];
        SDL_Surface *one = lnv_cocoa_picture_([cursor image], 1);
        SDL_Surface *two = lnv_cocoa_picture_([cursor image], 2);
        if (one != NULL) {
            if (two != NULL) (void)SDL_AddSurfaceAlternateImage(one, two); /* or it is not sharp on such a screen */
            out = SDL_CreateColorCursor(one, (int)hot.x, (int)hot.y);
        }
        SDL_DestroySurface(two); /* `one` keeps it alive as long as it needs it */
        SDL_DestroySurface(one);
    }
    return out;
}

#endif
