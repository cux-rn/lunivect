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

/* For a loop that is not ours, right after lnv_app_poll (lnv_ios_main, RFC-0025 §8.4). When there is something to do again: 0 with the
 * next frame, INT64_MAX when somebody wakes the platform or the system sends something. */
int64_t lnv_app_next_look_(const LnvApp *app, int64_t now_ns);
/* More frames a second than that no window wants; 0: one of them wants as many as the display can show. */
float lnv_app_frame_limit_(const LnvApp *app);
bool lnv_app_has_windows_(const LnvApp *app);

/* Pure virtual-clock frame rate cap scheduler state (RFC-0033 §3.1). */
typedef struct LnvAppFrameCapState_ {
    int64_t period_ns;      /* target frame interval; <= 0 disables cap */
    int64_t refresh_ns;     /* display refresh interval; <= 0 falls back to period_ns */
    int64_t next_target_ns; /* target presentation time; <= 0 means uninitialized */
} LnvAppFrameCapState_;

int64_t lnv_app_frame_cap_period_ns_(float hz);
bool lnv_app_frame_cap_validate_(LnvFrameRateCapMode mode, float fps);
bool lnv_app_frame_cap_check_(const LnvAppFrameCapState_ *st, bool fifo_snap, int64_t now_ns,
                              int64_t *out_wake_ns, int64_t *out_present_time_ns);
int64_t lnv_app_frame_cap_commit_(LnvAppFrameCapState_ *st, bool fifo_snap, int64_t now_ns);
int64_t lnv_app_clamp_ui_time_ns_(int64_t *last_ns, int64_t candidate_ns);

/* Bounded ordered pending presentation feedback queue (RFC-0033 §2.2, capacity = 64). */
#define LNV_APP_PRESENT_QUEUE_CAP 64u
#define LNV_APP_PRESENT_MAX_WAIT_NS (100 * LNV_NS_PER_MS)
#define LNV_APP_PRESENT_LATE_FRAMES 10u    /* Android's Vulkan tells of a frame up to eight frames later (KI-2275) */

typedef struct LnvAppPendingPresent_ {
    uint64_t frame_number;
    uint64_t sc_present;
    int64_t t_submit_end_ns;
    int64_t refresh_period_ns;
    int64_t deadline_ns;
    int64_t actual_display_ns;
    uint32_t flags;
    bool feedback_ready;
} LnvAppPendingPresent_;

typedef struct LnvAppPresentQueue_ {
    LnvAppPendingPresent_ items[LNV_APP_PRESENT_QUEUE_CAP];
    uint32_t head;
    uint32_t count;
    uint64_t overflow_count;
} LnvAppPresentQueue_;

void lnv_app_present_queue_clear_(LnvAppPresentQueue_ *q);
int64_t lnv_app_present_idle_cap_ns_(int64_t refresh_period_ns);
bool lnv_app_present_queue_push_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                 uint64_t frame_number, int64_t t_submit_end_ns,
                                 int64_t refresh_period_ns, LnvPresentInfo *out_evicted);
bool lnv_app_present_queue_push_sc_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                    uint64_t frame_number, uint64_t sc_present,
                                    int64_t t_submit_end_ns, int64_t refresh_period_ns,
                                    int64_t wait_refresh_ns, LnvPresentInfo *out_evicted);
bool lnv_app_present_queue_complete_(LnvAppPresentQueue_ *q, uint64_t frame_number,
                                     int64_t actual_display_ns, uint32_t flags);
bool lnv_app_present_queue_apply_feedback_(LnvAppPresentQueue_ *q, uint64_t sc_present,
                                           int64_t display_ns, uint32_t gpu_flags);
bool lnv_app_present_queue_pop_ready_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                      int64_t now_ns, LnvPresentInfo *out_info);
bool lnv_app_present_queue_pop_force_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                      LnvPresentInfo *out_info);
int64_t lnv_app_present_queue_earliest_deadline_(const LnvAppPresentQueue_ *q, int64_t now_ns);

void lnv_app_set_ack_sync_observer_for_test_(void (*fn)(uint32_t event_type, bool any_sc_alive));
bool lnv_app_swapchain_alive_for_test_(const LnvApp *app, uint32_t window_id);
void lnv_app_dispatch_event_for_test_(LnvApp *app, const LnvEvent *ev);
/* What the platform calls for the drag of another program, on every system. */
void lnv_app_drop_for_test_(LnvApp *app, const LnvDropInput *in, LnvDropReply *out);

typedef struct LnvAppPresentHooksForTest_ {
    LnvResult (*set_feedback)(LnvGpuSwapchain *sc, bool on);
    uint32_t (*poll_feedback)(LnvGpuSwapchain *sc, LnvGpuPresentFeedback *out, uint32_t cap);
    LnvResult (*acquire_swapchain)(LnvGpuSwapchain *sc, LnvGpuTexture *out_texture);
    void (*on_present)(LnvGpuSwapchain *sc, LnvResult r);
    void (*on_wait_event)(int64_t timeout_ns);
    LnvResult (*wait_swapchain)(LnvGpuSwapchain *sc, int64_t timeout_ns);
    /* Instead of lnv_platform_create and lnv_gpu_device_create in lnv_app_create: an App without a window of the system. */
    LnvResult (*create_platform)(LnvContext *ctx, const LnvPlatformDesc *desc, LnvPlatform **out);
    LnvResult (*create_device)(LnvContext *ctx, const LnvGpuDeviceDesc *desc, LnvGpuDevice **out);
} LnvAppPresentHooksForTest_;

void lnv_app_set_present_hooks_for_test_(const LnvAppPresentHooksForTest_ *hooks);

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
 * - Looks commands up from the focused node of `ui`. An item whose command is not found there is disabled,
 *   but keeps the label and shortcut of a command of that name bound elsewhere. An edit role is enabled
 *   whenever a text control has the focus, which takes it before the command.
 * - `QUIT` and `CLOSE_WINDOW` run a command that is found and do their default action otherwise, so `QUIT`
 *   has an `item_id` only with a command (RFC-0026 §7.1).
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
                                        LnvUi *ui,
                                        const char *app_name,
                                        LnvAppMenuPlan_ *out_plan);

void lnv_app_menu_plan_destroy_(LnvAppMenuPlan_ *plan);

typedef struct LnvAppMenuBridge_ LnvAppMenuBridge_;
void lnv_app_menu_bridge_destroy_(LnvApp *app);
void lnv_app_menu_bridge_on_window_focus_(LnvApp *app, LnvWindow *w);
void lnv_app_menu_bridge_on_window_destroyed_(LnvApp *app, LnvWindow *w);
/* Binds the MenuBars that were added to `w` since the last look. Before each update of its UI. */
void lnv_app_menu_bridge_bind_new_bars_(LnvApp *app, LnvWindow *w);
/* Does the same for every window, then replaces or updates the native menu if anything it shows has changed.
 * Once per batch of events: a new menu drops the choices still queued for the old one (RFC-0026 §7.2). */
void lnv_app_menu_bridge_flush_(LnvApp *app);
/* The command of the item behind APP_MENU_ACTIVATED, in the window the user chose it for. False without one. */
bool lnv_app_menu_bridge_find_command_(LnvApp *app, const LnvEvent *ev, LnvUi **out_ui, LnvCommand *out_command);
/* When the native menu is to be tried again after there was no memory for it. INT64_MAX: not at all. */
int64_t lnv_app_menu_bridge_deadline_(const LnvApp *app);
/* Runs that command unless it is disabled, after the events that wait in its window. False when the item has none: the default action
 * is due. */
bool lnv_app_menu_bridge_on_activated_(LnvApp *app, const LnvEvent *ev);

/* Accessors exposed cleanly between app.c and app_menu_bridge.c (must share C linkage in C++ builds). */
LnvContext *lnv_app_get_ctx_internal_(const LnvApp *app);
LnvPlatform *lnv_app_get_platform_internal_(const LnvApp *app);
const LnvAllocator *lnv_app_get_alloc_internal_(const LnvApp *app);
const char *lnv_app_get_name_internal_(const LnvApp *app);
LnvWindow *lnv_app_first_window_internal_(const LnvApp *app);
LnvWindow *lnv_app_next_window_internal_(const LnvWindow *w);
LnvWindow *lnv_app_find_window_internal_(const LnvApp *app, uint32_t window_id);
uint32_t lnv_app_window_id_internal_(const LnvWindow *w);
LnvUi *lnv_app_window_ui_internal_(const LnvWindow *w);
bool lnv_app_window_is_aux_or_dead_internal_(const LnvWindow *w);
LnvWindow *lnv_app_window_main_internal_(LnvWindow *w);          /* owner of a floating window; NULL if gone */
uint32_t *lnv_app_window_menu_bar_seq_internal_(LnvWindow *w);   /* lnv_menu_bar_seq_ at the last binding */
bool lnv_app_window_updates_internal_(const LnvApp *app, const LnvWindow *w);   /* false: what waits in its UI would wait on */
uint32_t lnv_app_focused_window_id_internal_(const LnvApp *app);
LnvAppMenuBridge_ **lnv_app_menu_bridge_slot_(LnvApp *app);
LnvResult lnv_app_enter_for_bridge_(const LnvApp *app, const char *fn);
bool lnv_app_busy_for_bridge_(const LnvApp *app);
/* Between the two no window is freed: binding a MenuBar may run focus handlers of the application. */
void lnv_app_hold_for_bridge_(LnvApp *app);
void lnv_app_release_for_bridge_(LnvApp *app);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_INTERNAL_H */
