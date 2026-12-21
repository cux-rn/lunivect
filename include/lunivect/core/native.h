/*
 * Lunivect Core - native window handles as plain data.
 * SPDX-License-Identifier: MIT
 *
 * GPU swapchains take an LnvNativeSurface instead of a Platform window, so GPU never depends
 * on Platform (docs/architecture/04-modules.md §2): an embedding host passes its own window.
 * The struct carries untyped pointers so that public headers include no OS headers; each
 * field's meaning depends on `kind` (table below). All handles are borrowed.
 * @stability stable
 */
#ifndef LUNIVECT_CORE_NATIVE_H
#define LUNIVECT_CORE_NATIVE_H

#include "lunivect/core/base.h"

LNV_EXTERN_C_BEGIN

typedef uint32_t LnvNativeSurfaceKind;
#define LNV_NATIVE_SURFACE_NONE 0u
#define LNV_NATIVE_SURFACE_WIN32 1u     /* window = HWND, display = HINSTANCE (optional) */
#define LNV_NATIVE_SURFACE_COCOA 2u     /* window = NSView*, layer = CAMetalLayer* (optional) */
#define LNV_NATIVE_SURFACE_UIKIT 3u     /* window = UIView*, layer = CAMetalLayer* (optional) */
#define LNV_NATIVE_SURFACE_ANDROID 4u   /* window = ANativeWindow* */
#define LNV_NATIVE_SURFACE_WAYLAND 5u   /* display = wl_display*, window = wl_surface* */
#define LNV_NATIVE_SURFACE_XLIB 6u      /* display = Display*, window_id = Window */
#define LNV_NATIVE_SURFACE_XCB 7u       /* display = xcb_connection_t*, window_id = xcb_window_t */

typedef struct LnvNativeSurface {
    LnvNativeSurfaceKind kind;
    void *display;
    void *window;
    uint64_t window_id;
    void *layer;
} LnvNativeSurface;

/** True if the fields required by `kind` are set. Does not check that the handles are alive. @thread any-thread @ownership Borrows `surface`. @return true if required fields are non-null, false otherwise. */
LNV_API bool lnv_native_surface_is_valid(const LnvNativeSurface *surface);
/** "win32", "cocoa", ... ; "invalid" for unknown kinds. @thread any-thread @ownership None. @return Static NUL-terminated string. */
LNV_API const char *lnv_native_surface_kind_name(LnvNativeSurfaceKind kind);

LNV_EXTERN_C_END

#endif /* LUNIVECT_CORE_NATIVE_H */
