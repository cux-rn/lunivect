/*
 * Lunivect Platform - what the display of an Android device can show (RFC-0055 section 10.3).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_WINDOW_COLOR_ANDROID_H
#define LUNIVECT_PLATFORM_WINDOW_COLOR_ANDROID_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvAndroidScreen_ {
    bool wide;                      /* more colours than sRGB */
    bool bright;                    /* it says how bright it is, and a window can ask for more (Android 15) */
    float headroom, max_headroom;   /* times as bright as white: now, and at best (Android 16; 0: it does not say) */
} LnvAndroidScreen_;

/* Ask the system for the display of the activity, and be told from then on when its light changes. False: it does not say. */
bool lnv_android_screen_(LnvPlatform *p, LnvAndroidScreen_ *out);
void lnv_android_display_color_(const LnvAndroidScreen_ *screen, LnvWindowDisplayColor *out);

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_WINDOW_COLOR_ANDROID_H */
