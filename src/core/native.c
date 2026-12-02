/*
 * Lunivect Core - native surface helpers.
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/native.h"

bool lnv_native_surface_is_valid(const LnvNativeSurface *s)
{
    if (s == NULL) return false;
    switch (s->kind) {
    case LNV_NATIVE_SURFACE_WIN32:
    case LNV_NATIVE_SURFACE_COCOA:
    case LNV_NATIVE_SURFACE_UIKIT:
    case LNV_NATIVE_SURFACE_ANDROID: return s->window != NULL;
    case LNV_NATIVE_SURFACE_WAYLAND: return s->display != NULL && s->window != NULL;
    case LNV_NATIVE_SURFACE_XLIB:
    case LNV_NATIVE_SURFACE_XCB: return s->display != NULL && s->window_id != 0;
    default: return false;
    }
}

const char *lnv_native_surface_kind_name(LnvNativeSurfaceKind kind)
{
    static const char *const names[LNV_NATIVE_SURFACE_KIND_COUNT] = {"none", "win32", "cocoa", "uikit",
                                                                      "android", "wayland", "xlib", "xcb"};
    return kind < LNV_NATIVE_SURFACE_KIND_COUNT ? names[kind] : "invalid";
}
