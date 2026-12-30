/*
 * Lunivect Platform - what a screen of a Mac, a phone or a tablet from Apple can show (RFC-0055 section 10.2).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_WINDOW_COLOR_APPLE_H
#define LUNIVECT_PLATFORM_WINDOW_COLOR_APPLE_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

#if defined(__APPLE__) && (defined(LNV_PLATFORM_HAS_SDL3) || defined(LNV_PLATFORM_HAS_IOS))
#  define LNV_WINDOW_COLOR_APPLE_ 1
#endif

typedef struct LnvAppleScreen_ {
    bool wide;                      /* more colours than sRGB */
    float headroom, max_headroom;   /* times as bright as white: now, and at best. 1 where the system does not say. */
} LnvAppleScreen_;

/* Ask the system for the screen that shows the window. False: it is on none. */
bool lnv_apple_screen_(const LnvNativeSurface *surface, LnvAppleScreen_ *out);
void lnv_apple_display_color_(const LnvAppleScreen_ *screen, LnvWindowDisplayColor *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_WINDOW_COLOR_APPLE_H */
