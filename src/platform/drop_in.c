/*
 * Lunivect Platform - drags of other programs over our windows (RFC-0040 §6). Windows and macOS have them so far.
 * SPDX-License-Identifier: MIT
 */
#include "drop_in.h"
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
#  include "wayland_internal.h"
#endif

LnvResult lnv_platform_set_drop_handler(LnvPlatform *platform, LnvDropFn fn, void *user)
{
    static const char name[] = "lnv_platform_set_drop_handler";
    LnvResult r;
    LNV_VERIFY_ARG(platform != NULL);
    r = lnv_platform_enter_pub_(platform, name);
    if (r != LNV_OK) return r;
    if (platform->in_callback > 0u || platform->host_cb_depth > 0u) {
        return lnv_platform_fail_(platform, LNV_ERR_PRECONDITION, "%s: called inside a handler", name);
    }
#if defined(_WIN32) && defined(LNV_PLATFORM_HAS_SDL3)
    if (platform->kind != LNV_PLATFORM_BACKEND_HOST) return lnv_win32_set_drop_handler_(platform, fn, user, name);
#elif defined(__linux__) && !defined(__ANDROID__) && defined(LNV_PLATFORM_HAS_SDL3)
    if (platform->kind != LNV_PLATFORM_BACKEND_HOST) {
        if (lnv_wl_is_wayland_driver_()) return lnv_wl_set_drop_handler_(platform, fn, user, name);
        return lnv_x11_set_drop_handler_(platform, fn, user, name);
    }
#endif
#if defined(__APPLE__) && defined(LNV_PLATFORM_HAS_SDL3)
    if (platform->kind != LNV_PLATFORM_BACKEND_HOST) return lnv_cocoa_set_drop_handler_(platform, fn, user, name);
#endif
    LNV_UNUSED(user);
    return fn == NULL ? LNV_OK : LNV_ERR_UNSUPPORTED;      /* App asks everywhere: no error for the log */
}
