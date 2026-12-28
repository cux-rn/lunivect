/*
 * Lunivect Platform - internal: the materials that Windows puts under a window (RFC-0054 section 4).
 * SPDX-License-Identifier: MIT
 * Not installed. platform.c has checked the arguments; backend_sdl3.c sees to the frame of the window and to the messages.
 */
#ifndef LUNIVECT_SRC_PLATFORM_WINDOW_MATERIAL_WIN32_H
#define LUNIVECT_SRC_PLATFORM_WINDOW_MATERIAL_WIN32_H

#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

#define LNV_WIN32_MATERIAL_BUILD_ 22621u    /* the first Windows with DWMWA_SYSTEMBACKDROP_TYPE */

/* What the window has around what the application draws. */
typedef uint32_t LnvWin32MaterialFrame_;
#define LNV_WIN32_MATERIAL_FRAME_SYSTEM_ 0u     /* the title bar and the borders of the system */
#define LNV_WIN32_MATERIAL_FRAME_OWN_    1u     /* a frame whose title bar the application draws (CUSTOM_CHROME) */
#define LNV_WIN32_MATERIAL_FRAME_BARE_   2u     /* none (BORDERLESS) */

/* The calls to the system. The two that change something return an HRESULT. */
typedef struct LnvWin32MaterialSystem_ {
    uint32_t (*build)(void);
    int32_t (*set_attribute)(void *hwnd, uint32_t attribute, uint32_t value);
    int32_t (*extend_frame)(void *hwnd, int32_t left, int32_t right, int32_t top, int32_t bottom);
} LnvWin32MaterialSystem_;

/* LnvPlatformCapsEx::window_materials of this Windows. */
uint32_t lnv_win32_materials_(void);
/* Put `to` in the place of `from`. An HRESULT; when it is an error the window still has `from`. */
int32_t lnv_win32_material_set_(void *hwnd, LnvWin32MaterialFrame_ frame, LnvWindowMaterial from, LnvWindowMaterial to, bool dark);
/* Only light or dark. */
void lnv_win32_material_shade_(void *hwnd, bool dark);

/* From now on these calls instead of the system's; NULL: the system's again. */
void lnv_win32_material_use_for_test_(const LnvWin32MaterialSystem_ *system);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_WINDOW_MATERIAL_WIN32_H */
