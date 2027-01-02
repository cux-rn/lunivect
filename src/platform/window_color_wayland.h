/*
 * Lunivect Platform - internal: what a display of Wayland can show (RFC-0055 section 10.2).
 * SPDX-License-Identifier: MIT
 * Not installed.
 */
#ifndef LUNIVECT_SRC_PLATFORM_WINDOW_COLOR_WAYLAND_H
#define LUNIVECT_SRC_PLATFORM_WINDOW_COLOR_WAYLAND_H

#include "lunivect/platform.h"

LNV_EXTERN_C_BEGIN

/* The calls to the system (SDL3 Wayland properties + compositor capability). */
typedef struct LnvWaylandColorSystem_ {
    /* True when the compositor advertises wp_color_manager_v1 or frog_color_management_factory_v1. */
    bool (*has_color_manager)(const void *wl_state);
    /* Read SDL_PROP_WINDOW_{SDR_WHITE_LEVEL_FLOAT,HDR_HEADROOM_FLOAT,HDR_ENABLED_BOOLEAN}; false if unavailable. */
    bool (*hdr_props)(void *sdl_window, float *out_sdr_white_level, float *out_hdr_headroom,
                      bool *out_hdr_enabled);
} LnvWaylandColorSystem_;

void lnv_wayland_display_color_(const void *wl_state, void *sdl_window, LnvWindowDisplayColor *out);

/* From now on these calls instead of the system's; NULL: the system's again. */
void lnv_wayland_color_use_for_test_(const LnvWaylandColorSystem_ *system);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_PLATFORM_WINDOW_COLOR_WAYLAND_H */
