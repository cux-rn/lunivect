/*
 * Lunivect Platform - internal: what the X11 parts share (drag_out_x11.c, hotkeys_x11.c).
 * SPDX-License-Identifier: MIT
 * Not installed. The headers of Xlib are not used: their macros (None, Bool, Status) would reach the whole single-file build.
 */
#ifndef LUNIVECT_SRC_PLATFORM_X11_INTERNAL_H
#define LUNIVECT_SRC_PLATFORM_X11_INTERNAL_H

#include "lunivect/config.h"

#if defined(__linux__) && !defined(__ANDROID__)

#include <stdbool.h>
#include <stdint.h>

LNV_EXTERN_C_BEGIN

#define LNV_X11_KEY_PRESS_   2
#define LNV_X11_KEY_RELEASE_ 3

typedef unsigned long LnvX11Xid_;

typedef struct LnvX11KeyEvent_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    LnvX11Xid_ window;
    LnvX11Xid_ root;
    LnvX11Xid_ subwindow;
    unsigned long time;
    int x, y;
    int x_root, y_root;
    unsigned int state;
    unsigned int keycode;
    int same_screen;
} LnvX11KeyEvent_;

typedef struct LnvX11ErrorEvent_ {
    int type;
    void *display;
    LnvX11Xid_ resourceid;
    unsigned long serial;
    unsigned char error_code;
    unsigned char request_code;
    unsigned char minor_code;
} LnvX11ErrorEvent_;

typedef int (*LnvX11ErrorHandlerFn_)(void *dpy, LnvX11ErrorEvent_ *ev);

/*
 * SDL has room for one function that sees every X11 event before it does (SDL_SetX11EventHook), so x11_hook.c shares it out.
 * The functions are asked in the order of the numbers, until one returns false: then neither the others nor SDL see the
 * event. `xevent` is an XEvent. NULL takes a function away. Platform thread only.
 */
#define LNV_X11_HOOK_HOTKEYS_ 0u
#define LNV_X11_HOOK_DRAG_    1u
#define LNV_X11_HOOK_COUNT_   2u
typedef bool (*LnvX11HookFn_)(void *user, const void *xevent);
void lnv_x11_hook_set_(uint32_t who, LnvX11HookFn_ fn, void *user);

LNV_EXTERN_C_END

#endif

#endif /* LUNIVECT_SRC_PLATFORM_X11_INTERNAL_H */
