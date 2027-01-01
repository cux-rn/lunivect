/*
 * Lunivect Platform - drags of other programs over our windows (RFC-0040 §6).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_PLATFORM_DROP_IN_H
#define LUNIVECT_PLATFORM_DROP_IN_H

#include "platform_internal.h"

LNV_EXTERN_C_BEGIN

#if defined(__APPLE__) && defined(LNV_PLATFORM_HAS_SDL3)
LnvResult lnv_cocoa_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name);
#endif
#if defined(_WIN32)
LnvResult lnv_win32_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name);
/* The IDropTarget of the window; NULL: it has none. */
void *lnv_win32_drop_target_for_test_(const LnvPlatformWindow *w);
/* `helper` (IDropTargetHelper, or NULL) instead of the one of Windows; takes over a reference. */
void lnv_win32_drop_picture_for_test_(LnvPlatform *p, void *helper);
/* Clears drop_in->fn without revoking drop targets to test re-entrant callbacks with NULL fn. */
void lnv_win32_drop_clear_fn_for_test_(LnvPlatform *p);
/* backend_sdl3.c */
float lnv_sdl_win32_pixels_per_dip_(const LnvPlatformWindow *w);
void lnv_sdl_win32_accept_drops_(bool on);
#elif defined(__linux__) && !defined(__ANDROID__)
LnvResult lnv_x11_set_drop_handler_(LnvPlatform *p, LnvDropFn fn, void *user, const char *name);
unsigned long lnv_sdl_x11_drag_owner_win_(const LnvPlatform *p);
#endif

LNV_EXTERN_C_END

#endif /* LUNIVECT_PLATFORM_DROP_IN_H */
