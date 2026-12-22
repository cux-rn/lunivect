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

typedef struct LnvAppPresentHooksForTest_ {
    LnvResult (*set_feedback)(LnvGpuSwapchain *sc, bool on);
    uint32_t (*poll_feedback)(LnvGpuSwapchain *sc, LnvGpuPresentFeedback *out, uint32_t cap);
    LnvResult (*acquire_swapchain)(LnvGpuSwapchain *sc, LnvGpuTexture *out_texture);
    void (*on_present)(LnvGpuSwapchain *sc, LnvResult r);
    void (*on_wait_event)(int64_t timeout_ns);
} LnvAppPresentHooksForTest_;

void lnv_app_set_present_hooks_for_test_(const LnvAppPresentHooksForTest_ *hooks);

LNV_EXTERN_C_END

#endif /* LUNIVECT_SRC_APP_INTERNAL_H */
