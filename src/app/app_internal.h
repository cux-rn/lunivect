/*
 * Lunivect App - internal helpers shared between src/app and unit tests (not installed).
 * SPDX-License-Identifier: MIT
 */
#ifndef LUNIVECT_SRC_APP_INTERNAL_H
#define LUNIVECT_SRC_APP_INTERNAL_H

#include "lunivect/app.h"

LNV_EXTERN_C_BEGIN

/* Outer-frame border thicknesses in DIP around the client area (titlebar is `top` above client y). */
typedef struct LnvAppWindowBordersDip_ {
    float top;
    float left;
    float bottom;
    float right;
} LnvAppWindowBordersDip_;

/* Resolved floating-window placement from a DockSpace hint (x/y = RFC-0026 virtual desktop
 * client-area top-left coordinates, w/h = DIP) and a display list (RFC-0023 §2.7 erratum, KI-403). */
typedef struct LnvAppFloatingPlacement_ {
    int32_t desktop_x;
    int32_t desktop_y;
    int32_t width_dip;
    int32_t height_dip;
    float target_content_scale;
    float target_coord_scale;
    bool clamped_to_display;
} LnvAppFloatingPlacement_;

/* Injectable windowing ops for testing move -> resize -> readback-correct without an OS window. */
typedef struct LnvAppFloatingApplyOps_ {
    LnvResult (*set_position)(void *user, int32_t x, int32_t y);
    LnvResult (*get_position)(void *user, int32_t *out_x, int32_t *out_y);
    LnvResult (*set_size)(void *user, int32_t w_dip, int32_t h_dip);
} LnvAppFloatingApplyOps_;

/**
 * Pure placement resolver (no OS/windowing calls): validates and clamps floating-window client-area
 * coordinates against `displays[0..display_count-1]` accounting for outer-frame borders (`borders_dip`;
 * NULL defaults to top=32, left/bottom/right=0) so an off-screen titlebar or removed-display hint is
 * pulled back into the nearest display's usable area with its titlebar inside (`y >= usable_y + top`),
 * while preserving exact virtual desktop coordinates for visible windows and choosing the target
 * display by largest full-window intersection area.
 */
void lnv_app_resolve_floating_placement_(LnvRect hint, float fallback_scale, uint32_t max_texture_2d,
                                         const LnvAppWindowBordersDip_ *borders_dip,
                                         const LnvDisplayInfoEx *displays, uint32_t display_count,
                                         LnvAppFloatingPlacement_ *out);

/**
 * Apply resolved floating geometry: move to `(target_x, target_y)`, re-apply DIP size when
 * `target_scale != created_scale` (or size changed), then read back `get_position` and issue at
 * most 2 correction `set_position` calls if a cross-DPI frame change shifted the client origin.
 */
void lnv_app_apply_floating_geometry_(const LnvAppFloatingApplyOps_ *ops, void *user,
                                      int32_t target_x, int32_t target_y,
                                      int32_t target_w_dip, int32_t target_h_dip,
                                      int32_t created_w_dip, int32_t created_h_dip,
                                      float created_scale, float target_scale);

void lnv_app_set_ack_sync_observer_for_test_(void (*fn)(uint32_t event_type, bool any_sc_alive));
bool lnv_app_swapchain_alive_for_test_(const LnvApp *app, uint32_t window_id);
void lnv_app_dispatch_event_for_test_(LnvApp *app, const LnvEvent *ev);

/* ==== Menu model bridge & macOS NSMenu translator (RFC-0028 §2, T5-WB-02) =================== */

typedef struct LnvAppMenuIdEntry_ {
    uint32_t item_id;
    LnvAppMenuRole role;
    char *command_name;
    size_t command_name_len;
    bool enabled;
    bool checked;
} LnvAppMenuIdEntry_;

typedef struct LnvAppMenuPlan_ {
    const LnvAllocator *alloc;
    LnvAppMenuItem *items;
    uint32_t item_count;
    uint32_t item_cap;
    LnvAppMenuItem *top_menus;
    uint32_t top_count;
    char *str_pool;
    size_t str_len;
    size_t str_cap;
    LnvAppMenuIdEntry_ *id_map;
    uint32_t id_count;
    uint32_t id_cap;
    bool auto_app_menu_added;
} LnvAppMenuPlan_;

typedef struct LnvMenuModel LnvMenuModel;

/**
 * Pure macOS NSMenu translator (no OS/platform calls; testable on every desktop host).
 * Converts `model` + optional active `ui` command registry into a validated `LnvAppMenuItem` tree:
 * - Strips `&` mnemonics (unescapes `&&` -> `&`).
 * - Filters out items whose `platform_mask` excludes `LNV_MENU_PLAT_MACOS`.
 * - If the first visible top menu contains neither `SERVICES` (16) nor `HIDE` (3), prepends an
 *   auto-generated application menu titled `app_name` (default `"App"`), relocates any
 *   `ABOUT` (1), `SETTINGS` (2), `QUIT` (6) items from source menus (collapsing extra separators
 *   and dropping emptied source menus), and inserts `SERVICES`/`HIDE`/`HIDE_OTHERS`/`SHOW_ALL`.
 * - Maps ONLY single-stroke `chords[0]` (expanding `LNV_MOD_PRIMARY` to `LNV_MOD_SUPER`) when
 *   IME-safe and unique across the menu.
 */
LnvResult lnv_app_menu_translate_model_(const LnvAllocator *alloc,
                                        const LnvMenuModel *model,
                                        const LnvUi *ui,
                                        const char *app_name,
                                        LnvAppMenuPlan_ *out_plan);

void lnv_app_menu_plan_destroy_(LnvAppMenuPlan_ *plan);

typedef struct LnvAppMenuBridge_ LnvAppMenuBridge_;
void lnv_app_menu_bridge_destroy_(LnvApp *app);
void lnv_app_menu_bridge_on_window_focus_(LnvApp *app, LnvWindow *w);
void lnv_app_menu_bridge_on_window_destroyed_(LnvApp *app, LnvWindow *w);
void lnv_app_menu_bridge_on_activated_(LnvApp *app, const LnvEvent *ev);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_INTERNAL_H */
