/*
 * Lunivect Platform - internal: a window of a Mac that is seen through, and the material that lies under it (RFC-0030 section 4.2,
 * RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 * Not installed. platform.c has checked the arguments; the window is SDL's, made with SDL_WINDOW_TRANSPARENT.
 */
#ifndef LUNIVECT_SRC_PLATFORM_WINDOW_COCOA_H
#define LUNIVECT_SRC_PLATFORM_WINDOW_COCOA_H

#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

/* What the window has around what the application draws. */
typedef uint32_t LnvCocoaFrame_;
#define LNV_COCOA_FRAME_SYSTEM_ 0u     /* the title bar of the system */
#define LNV_COCOA_FRAME_OWN_    1u     /* the application draws the title bar (CUSTOM_CHROME): SDL has made a window without a frame */
#define LNV_COCOA_FRAME_BARE_   2u     /* none (BORDERLESS) */

typedef struct LnvCocoaGround_ {
    void *nswindow;                    /* NULL: not a window that is seen through */
    void *view;                        /* the ground, lies under the view that is drawn into and belongs to the window; NULL: none */
    LnvCocoaFrame_ frame;
    bool framed;                       /* has had a material: the shadow, and for LNV_COCOA_FRAME_OWN_ the round corners */
} LnvCocoaGround_;

/* LnvPlatformCapsEx::window_materials. */
#define LNV_COCOA_MATERIALS_ \
    ((1u << LNV_WINDOW_MATERIAL_MAIN) | (1u << LNV_WINDOW_MATERIAL_TABBED) | (1u << LNV_WINDOW_MATERIAL_TRANSIENT))

void lnv_cocoa_ground_init_(LnvCocoaGround_ *g, void *nswindow, LnvCocoaFrame_ frame);
/* False: no memory, and the ground is the one that it was. */
bool lnv_cocoa_ground_set_(LnvCocoaGround_ *g, LnvWindowMaterial material, bool dark);
/* After the events of SDL: it sets some of what was set here to what it thinks is right (every time the mouse moves, and around full screen). */
void lnv_cocoa_ground_keep_(const LnvCocoaGround_ *g, bool click_through);
/* For a window that is not seen through as well. */
void lnv_cocoa_click_through_(void *nswindow, bool enabled);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_WINDOW_COCOA_H */
