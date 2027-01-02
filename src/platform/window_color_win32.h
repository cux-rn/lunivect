/*
 * Lunivect Platform - internal: what a display of Windows can show (RFC-0055 section 10.1).
 * SPDX-License-Identifier: MIT
 * Not installed.
 */
#ifndef LUNIVECT_SRC_PLATFORM_WINDOW_COLOR_WIN32_H
#define LUNIVECT_SRC_PLATFORM_WINDOW_COLOR_WIN32_H

#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

#define LNV_WIN32_COLOR_MAX_PATHS_ 32u

/* A display that is on: which picture (source) goes to which screen (target). Two paths with one source are a mirror. */
typedef struct LnvWin32ColorPath_ {
    uint64_t adapter;     /* the LUID: low part in the low half */
    uint32_t source;
    uint32_t target;
} LnvWin32ColorPath_;

/* The calls to the system. `name` is that of the GDI device of a source ("\\.\DISPLAY1"), 32 characters with the end. */
typedef struct LnvWin32ColorSystem_ {
    /* The display that shows most of the window; false: none. */
    bool (*monitor)(void *hwnd, uint16_t name[32]);
    /* The paths that are on now, at most `capacity`; 0 also when the system does not say. */
    uint32_t (*paths)(LnvWin32ColorPath_ *out, uint32_t capacity);
    bool (*source_name)(const LnvWin32ColorPath_ *path, uint16_t name[32]);
    /* DISPLAYCONFIG_ADVANCED_COLOR_MODE (0 SDR, 1 WCG, 2 HDR), type 15; false: this Windows does not know the question. */
    bool (*color_mode)(const LnvWin32ColorPath_ *path, uint32_t *out_mode);
    /* The bits of type 9, for a Windows before 11 24H2. */
    bool (*advanced_color)(const LnvWin32ColorPath_ *path, uint32_t *out_bits);
    /* Type 11: the white of ordinary windows; 1000 = 80 nits. */
    bool (*sdr_white)(const LnvWin32ColorPath_ *path, uint32_t *out_level);
    /* DXGI_OUTPUT_DESC1::MaxLuminance; 0: not known. Slow. */
    float (*max_luminance)(const uint16_t name[32]);
} LnvWin32ColorSystem_;

/* `*io_max_nits`: 0 = ask for the greatest brightness of the display and keep it there. */
void lnv_win32_display_color_(void *hwnd, float *io_max_nits, LnvWindowDisplayColor *out);

/* From now on these calls instead of the system's; NULL: the system's again. */
void lnv_win32_color_use_for_test_(const LnvWin32ColorSystem_ *system);
const LnvWin32ColorSystem_ *lnv_win32_color_real_for_test_(void);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_WINDOW_COLOR_WIN32_H */
