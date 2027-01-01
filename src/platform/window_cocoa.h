/*
 * Lunivect Platform - internal: a window of a Mac that is seen through, and the material that lies under it (RFC-0030 section 4.2,
 * RFC-0054 section 4), and one that does not take the keyboard (RFC-0030 section 4.3).
 * SPDX-License-Identifier: MIT
 * Not installed. platform.c has checked the arguments; the window is SDL's, made with SDL_WINDOW_TRANSPARENT, or a panel that SDL is given.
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

/* The CAMetalLayer of a window. Where nothing has been drawn it shows `color`; a == 0 is black, as SDL has it. A picture of another size
 * stays at the left and the top, and is not stretched. */
void lnv_cocoa_layer_ground_(void *layer, LnvColor8 color);
/* From full screen the window comes back as it was before, also where the system remembers an older frame (KI-2303). NULL: no memory. */
void *lnv_cocoa_back_watch_(void *nswindow);
void lnv_cocoa_back_forget_(void *watch);    /* it gets another place or size while it is in full screen */
void lnv_cocoa_back_free_(void *watch);
/* In the events of SDL. True while the user pulls at the border of the window; what is drawn then goes to the screen together with the border
 * (presentsWithTransaction). `on` is whether that is so now. */
bool lnv_cocoa_layer_pulled_(void *nswindow, void *layer, bool *on);

/* A window that comes to the front without its program and without the keyboard (LNV_PLATFORM_WINDOW_NO_ACTIVATE), for
 * SDL_PROP_WINDOW_CREATE_COCOA_WINDOW_POINTER. In the middle of the first screen, not shown. The size is in points. NULL: no memory.
 * SDL neither closes nor releases it. */
void *lnv_cocoa_panel_create_(const char *title, int32_t width, int32_t height, bool bare, bool resizable);
void lnv_cocoa_panel_destroy_(void *panel);
/* To the front, also while another program is there. */
void lnv_cocoa_panel_show_(void *panel);
/* The same, and the keyboard goes to it. The program in front stays in front. */
void lnv_cocoa_panel_raise_(void *panel);
/* SDL sets the cursor only for views of its own. */
void lnv_cocoa_panel_cursor_(void *panel, LnvSystemCursor cursor);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_WINDOW_COCOA_H */
