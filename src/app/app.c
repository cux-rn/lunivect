/*
 * Lunivect App - the Standalone main loop (T1-APP-01, RFC-0003, 09-frame-scheduling).
 * SPDX-License-Identifier: MIT
 *
 * One iteration (app_iterate_):
 *   1. For every window that wants a frame, wait outside any GPU frame until its swapchain has
 *      room (lnv_gpu_swapchain_wait). With nothing to render, sleep in lnv_platform_wait_event
 *      without a timeout (no periodic wake-ups, B-IDLE).
 *   2. Sample input: handle every pending platform event. Pumping happens only here, outside GPU
 *      frames, so the Windows modal resize loop it may enter can render (app_live_resize_).
 *   3. Render each window that wants a frame, one GPU frame per window.
 * Windows destroyed from callbacks are only marked dead and freed at the end of the iteration.
 */
#include "lunivect/app.h"
#include "lunivect/ui_drag.h"
#include "lunivect/ui_pickers.h"
#include "a11y_bridge.h"
#include "app_internal.h"
#include "drag_image.h"
#include "window_color.h"
#include "window_material.h"
#include "../core/os_path.h"
#if defined(__ANDROID__)
#  include "lunivect/folders.h"
#  include "pipelines.h"
#endif

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif

LNV_EXTERN_C_BEGIN
/* Internal UI lifecycle & native-event boundary hooks (defined in src/ui/ui_tree.c & ui_events.c;
 * never exported in shared ABI):
 * - lnv_ui_is_in_callback_for_app_: detects direct non-App UI callback/update/layout/draw stacks.
 * - lnv_ui_push_native_event_viewport_for_app_: marks native App/Platform text events with the
 *   UI's active IME session generation so stale inputs are dropped at the boundary or before update. */
bool lnv_ui_is_in_callback_for_app_(const LnvUi *ui);
void lnv_ui_hold_for_app_(LnvUi *ui, bool on);
bool lnv_ui_has_open_popup_for_app_(const LnvUi *ui);
bool lnv_ui_close_top_popup_for_app_(LnvUi *ui);
void lnv_ui_viewport_set_position_(LnvUi *ui, LnvViewportId viewport, float desktop_x, float desktop_y, float units);
void lnv_ui_out_of_view_(LnvUi *ui, LnvViewportId viewport);
LnvResult lnv_ui_push_native_event_viewport_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event);
LnvResult lnv_ui_push_edit_role_for_app_(LnvUi *ui, LnvViewportId viewport, const LnvEvent *event, LnvCommand command);
uint64_t lnv_ui_focus_edit_version_for_app_(const LnvUi *ui);
/* Render2D (render2d.c): the brightest colour since the last call, in times white, and in debug builds the floating-point texture that
 * was drawn into last without LNV_GPU_ENCODING_EXTENDED_SRGB (0: none). */
float lnv_r2d_take_light_(LnvRender2D *r);
uint64_t lnv_r2d_take_plain_(LnvRender2D *r);
/* The two steps of lnv_ui_set_date_style (ui_date_style.c). */
LnvResult lnv_ui_date_style_prepare_(LnvUi *ui, const LnvDateStyle *style, const char *fn);
void lnv_ui_date_style_finish_(LnvUi *ui, bool use);
bool lnv_platform_window_get_borders_dip_(const LnvPlatformWindow *window,
                                          float *out_top_dip, float *out_left_dip,
                                          float *out_bottom_dip, float *out_right_dip);
void lnv_platform_window_bump_focus_edit_gen_(LnvPlatformWindow *window);
uint64_t lnv_platform_window_focus_edit_gen_(const LnvPlatformWindow *window);
bool lnv_platform_last_app_menu_focus_gen_(const LnvPlatform *platform, uint64_t *out_gen);
bool lnv_platform_supports_text_input_ex_(const LnvPlatform *platform);
bool lnv_platform_try_native_display_(const LnvPlatform *platform, LnvNativeSurface *out_surface);
bool lnv_platform_in_callback_(const LnvPlatform *p);
bool lnv_platform_in_drag_(const LnvPlatform *p);
uint64_t lnv_platform_active_drag_id_(const LnvPlatform *p);
void lnv_platform_android_ack_sync_(LnvPlatform *p, uint32_t event_type);
LnvPlatformBackend lnv_platform_kind_(const LnvPlatform *p);
void lnv_platform_frame_drawn_(LnvPlatform *p, float limit);
void lnv_platform_android_set_app_owns_acks_(LnvPlatform *p, bool app_owns);
/* Where the platform can do what a UI wants of a drag that leaves a window (RFC-0040 §6.2). */
#if defined(_WIN32)
#  define LNV_APP_DRAGS_OUT_ 1
#  define lnv_app_covered_ lnv_win32_window_covered_
#elif (defined(__APPLE__) && TARGET_OS_OSX) || (defined(__linux__) && !defined(__ANDROID__))
#  define LNV_APP_DRAGS_OUT_ 1
#  define lnv_app_covered_ lnv_platform_window_covered_
#endif
#if defined(__APPLE__)
/* What Clang makes of @autoreleasepool (its description of ARC, "Runtime support"). */
void *objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void *pool);
#endif
#if defined(LNV_APP_DRAGS_OUT_)
void lnv_uidrag_set_covered_for_app_(LnvUi *ui, bool (*fn)(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours));
bool lnv_app_covered_(const LnvPlatformWindow *w, LnvVec2 at, bool *out_ours);
#endif
LNV_EXTERN_C_END

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <ole2.h>
#  include <wchar.h>
#endif

#define LNV_APP_STATS_DEFAULT 600u /* ten seconds at 60 Hz, 52 KB; whoever measures asks for more */
#define LNV_APP_RETRY_NS (250 * LNV_NS_PER_MS)          /* device recovery retry while the driver resets */
#define LNV_APP_SLOT_WAIT_NS (1000 * LNV_NS_PER_MS)     /* longest wait for a swapchain slot */
#define LNV_APP_CALLED_WAIT_NS (2 * LNV_NS_PER_MS)      /* the same where the display calls: it says a little after its call what it shows */
#define LNV_APP_STUCK_NS (900 * LNV_NS_PER_MS)          /* the display has given no image back for so long: nobody looks at the window */
#define LNV_APP_STUCK_HOLD_NS (500 * LNV_NS_PER_MS)     /* the next try, and twice as long after each that is no better... */
#define LNV_APP_STUCK_HOLD_MOST_NS (4 * LNV_NS_PER_SEC)
#define LNV_APP_STUCK_LOOK_NS (100 * LNV_NS_PER_MS)     /* ...but this often: has the display used one? */
#define LNV_APP_SKIP_NS (500 * LNV_NS_PER_MS)           /* a frame is left out to empty the queue at most this often... */
#define LNV_APP_SKIP_MOST_NS (16 * LNV_NS_PER_SEC)      /* ...and in the end this often if that does not help */

#if defined(LNV_PLATFORM_IOS) || (defined(__APPLE__) && TARGET_OS_OSX) || defined(__ANDROID__)
#  define LNV_APP_HAS_READER_ 1
#endif

struct LnvWindow {
    LnvApp *app;
    LnvWindow *next;
    LnvWindow *owner_window;     /* non-NULL only for floating auxiliary viewport windows (RFC-0023 §2.7.1) */
    LnvPlatformWindow *pw;
    LnvGpuSwapchain *sc;
    LnvUi *ui;                   /* NULL unless LnvWindowDesc::ui (floating aux borrows owner_window->ui) */
    LnvA11yWin32Bridge *a11y;    /* Windows UIA bridge (RFC-0017 §4); NULL when inactive */
#if defined(LNV_APP_HAS_READER_)
    LnvA11yBridge_ *reader;       /* VoiceOver, TalkBack (RFC-0059); NULL with LNV_PLATFORM_WINDOW_NO_A11Y */
#endif
    LnvCommand cmd_minimize;
    LnvCommand cmd_maximize;
    LnvCommand cmd_close;
    uint32_t id;
    LnvViewportId viewport_id;   /* LNV_VIEWPORT_MAIN for normal windows; secondary ID for floating aux */
    uint64_t host_win_id;        /* unique monotonic host_win_id returned by create_floating_window */
    uint64_t focus_edit_version; /* monotonic per-window focus/edit version (RFC-0026 §7.1) */
    uint64_t last_ui_focus_gen;  /* last observed lnv_ui_focus_edit_version_for_app_(ui) */
    uint32_t menu_bar_seq;       /* MenuBars seen by app_menu_bridge.c */
    LnvFrameMode mode;
    LnvGpuFormat format;
    LnvGpuPresentMode present_mode;
    LnvFrameRateCapMode cap_mode; /* RFC-0033 §2.1 */
    float cap_fps;                /* used only when cap_mode == LNV_FRAME_RATE_CAP_FIXED */
    LnvAppFrameCapState_ cap;     /* zero overhead when cap_mode == NONE (period_ns == 0) */
    int64_t cap_wake_ns;          /* earliest due time while deferred in current iteration */
    int64_t skip_next_ns, skip_hold_ns; /* lnv_app_skip_ */
    int64_t stuck_ns, stuck_hold_ns;    /* lnv_app_stuck_: no frame before this time; 0: the display takes them */
    int64_t acquire_retry_ns, acquire_hold_ns; /* KI-377: 16 ms..1 s backoff on non-BUSY/loss acquire errors */
    LnvResult acquire_err;
    bool stuck_slow;                    /* and the last try has taken as long as a system waits */
    int32_t drawn_w, drawn_h;     /* pixels of the last frame */
    LnvPresentCallback present_cb; /* RFC-0033 §2.2; NULL = zero overhead */
    void *present_cb_user;
    LnvAppPresentQueue_ present_q; /* empty unless there is a present_cb or it is back_again */
    bool present_feedback_active;  /* true while swapchain feedback is enabled on w->sc */
    /* The application is back, and the system may not have used the frame that was drawn at once: it is drawn again when the window has the
     * focus, and once more if the display then says that it left it out. */
    bool back;                     /* and has not had the focus since */
    bool back_again;               /* until the display has used a frame: one that is left out is drawn again */
    LnvColor8 platform_bg;       /* last colour given to the platform window (RFC-0003 Rev 2) */
    LnvAppMaterial_ material;    /* RFC-0054 §4; all zero without one */
    LnvAppColor_ *color;         /* RFC-0055; NULL until something else than sRGB is asked for */
    bool own_format;             /* LnvWindowDesc::format was given */
    void *user;
    uint64_t frame_number;
    LnvAtomicU32 ui_frame_requested; /* set from any thread by LnvUiHostServices::request_frame */
    int64_t ui_retry_ns; /* B-IDLE backoff deadline after lnv_ui_update failure (0 = healthy) */
    bool ui_draw_old;    /* until then what there is is drawn: the failure was a lack of memory (KI-398) */
    int64_t t_frame_ns;  /* when the last frame was begun */
    int64_t last_ui_time_ns; /* monotonic floor for lnv_ui_begin_frame time_ns (KI-1117) */
    bool ui_error_logged;
    bool is_floating_aux;/* owned internally by LnvApp on behalf of owner_window->ui */
    bool hidden_with_owner; /* floating aux hidden in lockstep when owner closed/hidden */
    bool dirty;          /* a frame was requested */
    bool animating;      /* the last frame callback asked for another */
    bool visible;
    bool minimized;
#if defined(__APPLE__) && TARGET_OS_OSX
    bool full_screen;    /* has a space of its own, which SDL leaves before it hides the window */
#endif
    bool surface_lost;   /* Android/iOS: native surface detached while GPU device stays alive (RFC-0025 §3.2) */
    bool sc_retire_pending;   /* SURFACE_DESTROYED arrived during an open GPU frame */
    bool pending_surface_ack; /* defer SURFACE_DESTROYED ack until w->sc is destroyed */
    bool blocked;        /* the swapchain could not present (0 x 0): wait for a window event */
    bool dead;           /* destroyed inside a callback: freed at the end of the iteration */
    bool slot_ready;     /* swapchain_wait already succeeded in step 1 of this iteration */
    bool cap_deferred;   /* deferred by frame rate cap before input sampling in step 1 */
    bool skipped;        /* no frame this time, as the queue in front of the display is full: cap_deferred, too */
    bool has_hit_test;   /* installed LnvPlatformHitTestFn on pw */
    bool has_a11y_hook;  /* installed LnvPlatformA11yGetObjectFn on pw */
#if defined(LNV_DEBUG)
    bool plain_logged;   /* the frame callback forgets LnvAppFrame::encoding; said once */
#endif
};

/* What lnv_app_enable_drag_drop adds. The code is only reached through these pointers: a program that does not call it is linked without
 * (RFC-0040 §12). */
typedef struct LnvAppDrag_ {
    LnvResult (*enable)(LnvApp *app, LnvWindow *w);
    void (*cancel)(void *user, uint64_t drag_id);                       /* `user` is the window, as in LnvUiDragHost */
    bool (*finished)(LnvApp *app, const LnvDragOutEventData *end);      /* false: that is a drag of the application itself */
    void (*draw_image)(LnvAppDragImage_ *im, LnvRender2D *render2d, LnvGpuCommandBuffer *cmd, LnvGpuFormat format, float scale);
    void (*tidy_image)(LnvAppDragImage_ *im, bool gone);
    LnvAppDragDropFlags flags;
    bool drop_is_old;             /* no control takes what is dragged over a window, but LNV_EVENT_DROP_* are to tell of it */
    LnvAppDragImage_ image;

    /* The drag that one of our windows has given to the system. */
    uint64_t out_id;              /* 0: none; until LNV_EVENT_DRAG_OUT_COMPLETE */
    LnvWindow *source;            /* the one that has the UI; NULL: it has been destroyed since */
    void *session;
    bool holds_thread;            /* Windows: DoDragDrop runs */
    const uint64_t *running;      /* and this is its drag */
    bool held_thread;             /* since the last time that the main loop has looked at the clock */
    int64_t next_frame_ns;        /* not before that, while it runs */
} LnvAppDrag_;

struct LnvApp {
    LnvContext *ctx;
    const LnvAllocator *allocator;
    LnvPlatform *platform;
    LnvSingleInstance *single_instance; /* RFC-0032 §2.2, NULL unless LnvAppDesc::single_instance */
    LnvGpuDevice *device;
    LnvRender2D *render2d;       /* created lazily with the first UI window */
    LnvTextEngine *text_engine;  /* created lazily with the first UI window */
    LnvTheme *user_theme;        /* retained explicit app theme; NULL = follow system */
    LnvTheme *sys_theme;         /* built-in Light/Dark theme when user_theme == NULL */
    LnvBuiltinThemeOptions theme_options;
    LnvAppPrefsFlags prefs_flags;
    LnvSystemPrefs sys_prefs;
    bool has_sys_prefs;
    bool platform_has_bg;              /* LnvPlatformCapsEx::window_background */
    bool platform_has_window_position; /* LnvPlatformCapsEx::window_position */
    LnvAppCallbacks cb;
    LnvWindow *windows;
    uint32_t focused_window_id;  /* last known focused window ID (0 = none; RFC-0026 §7.1) */
    uint64_t next_host_win_id;
    uint32_t depth;               /* > 0 inside an iteration or a callback */
    bool in_frame;                /* a GPU frame is open */
    LnvAtomicU32 quit;
    bool lost;                    /* the device is lost; recovery pending */
    bool backgrounded;            /* mobile onStop/didEnterBackground: pause GPU submission (RFC-0025 §3.2) */
    bool pending_bg_ack;          /* defer DID_ENTER_BACKGROUND ack until pending swapchains retire */
    bool has_back_stack;          /* app internal navigation stack declared via lnv_app_set_has_back_stack */
    bool back_intercept_applied;  /* last state pushed to lnv_platform_window_set_back_intercept */
    uint8_t back_owner;           /* gesture ownership lock (RFC-0025 §6): 0=none, 1=UI, 2=app */
    int64_t next_recovery_ns;
    LnvResult fatal;              /* returned by run/poll once set */
    int64_t refresh_ns;
    LnvAppCounters counters;
    LnvFrameStats *stats;
    uint64_t *stats_gpu_frame;    /* GPU frame number while gpu_time_ns is pending; 0 = resolved */
    uint32_t stats_cap, stats_head, stats_count;
    bool timing_enabled;
    bool ole_initialized;         /* Windows: paired OleUninitialize on destroy */
    bool com_is_sta;              /* Windows: UI thread is COM STA (required for UIA, RFC-0017 §4.2) */
    char *app_name;               /* copied from LnvAppDesc::app_name (optional, for auto macOS app menu) */
    size_t app_name_len;
    LnvAppMenuBridge_ *menu_bridge; /* RFC-0028 §2, NULL until lnv_app_set_menu_model is called */
    LnvAppDrag_ *drag;            /* NULL until lnv_app_enable_drag_drop */
    /* lnv_app_apply_date_style_ once lnv_app_set_date_language has been called, for the same reason (RFC-0041 §5). */
    LnvResult (*apply_date_style)(LnvApp *app, const char *language, LnvWindow *only);
    char *date_language;          /* NULL: the regional settings of the user */
    LnvAppTimerFn timer_fn;       /* lnv_app_set_timer */
    void *timer_user;
    int64_t timer_every_ns, timer_next_ns;
#if defined(LNV_APP_HAS_READER_)
    bool reader_back;            /* a screen reader wants to go back: with the next events */
#endif
    LnvAppAudioSuspendFn audio_fn; /* lnv_app_set_audio_suspend_hook */
    void *audio_user;
    bool audio_held;              /* fn(user, true) was for an interruption that has not ended */
#if defined(__ANDROID__)
    LnvAppPipelines_ pipelines;   /* RFC-0060 */
#endif
};

static LnvResult lnv_app_enter_(const LnvApp *app, const char *fn)
{
    if (lnv_context_check_thread(app->ctx) != LNV_OK) {
        return lnv_context_fail(app->ctx, LNV_ERR_WRONG_THREAD, "%s: called from a thread that does not own the app", fn);
    }
    return LNV_OK;
}

static bool lnv_app_quitting_(LnvApp *app)
{
    return lnv_atomic_load_u32(&app->quit, LNV_ORDER_ACQUIRE) != 0;
}

static void lnv_app_set_quit_(LnvApp *app)
{
    lnv_atomic_store_u32(&app->quit, 1u, LNV_ORDER_RELEASE);
}

/* Nobody can see the window now: widgets that render by themselves let go of their textures. */
static void lnv_app_out_of_view_(const LnvWindow *w)
{
    if (w->is_floating_aux) {
        if (w->owner_window != NULL && !w->owner_window->dead) lnv_ui_out_of_view_(w->owner_window->ui, w->viewport_id);
    } else {
        lnv_ui_out_of_view_(w->ui, LNV_VIEWPORT_MAIN);
    }
}

static LnvWindow *lnv_app_find_(const LnvApp *app, uint32_t id)
{
    LnvWindow *w;
    if (id == 0) return NULL;
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->id == id && !w->dead) return w;
    }
    return NULL;
}

static LnvWindow *lnv_app_find_any_(const LnvApp *app, uint32_t id)
{
    LnvWindow *w;
    if (id == 0) return NULL;
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->id == id) return w;
    }
    return NULL;
}

static LnvWindow *lnv_app_find_floating_by_vp_(const LnvApp *app, const LnvWindow *owner, LnvViewportId vp)
{
    LnvWindow *w;
    if (app == NULL || owner == NULL || vp == LNV_VIEWPORT_MAIN) return NULL;
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && w->is_floating_aux && w->owner_window == owner && w->viewport_id == vp) {
            return w;
        }
    }
    return NULL;
}

static LnvWindow *lnv_app_find_floating_by_host_id_(const LnvApp *app, const LnvWindow *owner, uint64_t host_win_id)
{
    LnvWindow *w;
    if (app == NULL || owner == NULL || host_win_id == 0ull) return NULL;
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && w->is_floating_aux && w->owner_window == owner && w->host_win_id == host_win_id) {
            return w;
        }
    }
    return NULL;
}

/* If the display would take one. */
static bool lnv_app_has_frame_(const LnvWindow *w, int64_t now_ns)
{
    const LnvWindow *ui_owner;
    if (w->dead || !w->visible || w->minimized || w->surface_lost) return false;
    if (w->app != NULL && w->app->backgrounded) return false;
    ui_owner = w->is_floating_aux ? w->owner_window : w;
    if (ui_owner != NULL && !ui_owner->dead && ui_owner->ui_retry_ns > 0) {
        return now_ns >= ui_owner->ui_retry_ns || (ui_owner->ui_draw_old && w->dirty);
    }
    if (w->dirty || w->animating || w->mode == LNV_FRAME_CONTINUOUS) return true;
    if (ui_owner != NULL && !ui_owner->dead) {
        if (lnv_atomic_load_u32(&ui_owner->ui_frame_requested, LNV_ORDER_ACQUIRE) != 0u) return true;
        if (ui_owner->ui != NULL) {
            int64_t dl = INT64_MAX;
            if (lnv_ui_needs_frame(ui_owner->ui, &dl)) return true;
            if (dl < INT64_MAX && dl <= now_ns) return true;
        }
    }
    return false;
}

static bool lnv_app_wants_frame_(const LnvWindow *w, int64_t now_ns)
{
    return !w->blocked && (w->stuck_ns == 0 || now_ns >= w->stuck_ns) &&
           (w->acquire_retry_ns == 0 || now_ns >= w->acquire_retry_ns) && lnv_app_has_frame_(w, now_ns);
}

static bool lnv_app_ui_owner_has_drawable_(const LnvApp *app, const LnvWindow *owner)
{
    const LnvWindow *w;
    if (owner == NULL || owner->dead || owner->ui == NULL) return false;
    if (owner->visible && !owner->minimized && !owner->blocked && !owner->surface_lost && !app->backgrounded) return true;
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && w->is_floating_aux && w->owner_window == owner &&
            w->visible && !w->minimized && !w->blocked && !w->surface_lost && !app->backgrounded) {
            return true;
        }
    }
    return false;
}

static bool lnv_app_ui_owner_wants_update_(const LnvApp *app, const LnvWindow *owner, int64_t now_ns)
{
    const LnvWindow *w;
    if (owner == NULL || owner->dead || owner->ui == NULL || now_ns < owner->ui_retry_ns) return false;
    if (lnv_app_wants_frame_(owner, now_ns)) return true;
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && w->is_floating_aux && w->owner_window == owner &&
            lnv_app_wants_frame_(w, now_ns)) {
            return true;
        }
    }
    return false;
}

static int64_t lnv_app_earliest_ui_deadline_(const LnvApp *app, int64_t now_ns)
{
    int64_t earliest = INT64_MAX;
    const LnvWindow *w;
    for (w = app->windows; w != NULL; w = w->next) {
        int64_t dl = INT64_MAX;
        int64_t earliest_cap_wake = INT64_MAX;
        bool any_deferred_want = false;
        bool any_undeferred_want = false;
        const LnvWindow *aux;
        if (w->dead || w->is_floating_aux || w->ui == NULL) continue;
        if (!lnv_app_ui_owner_has_drawable_(app, w)) continue;
        if (w->visible && !w->minimized && !w->blocked && !w->surface_lost && !app->backgrounded) {
            if (w->acquire_retry_ns > now_ns && lnv_app_has_frame_(w, now_ns)) {
                any_deferred_want = true;
                if (w->acquire_retry_ns < earliest_cap_wake) earliest_cap_wake = w->acquire_retry_ns;
            } else if (lnv_app_wants_frame_(w, now_ns)) {
                if (w->cap_deferred && w->cap_wake_ns > 0) {
                    any_deferred_want = true;
                    if (w->cap_wake_ns < earliest_cap_wake) earliest_cap_wake = w->cap_wake_ns;
                } else {
                    any_undeferred_want = true;
                }
            }
        }
        for (aux = app->windows; aux != NULL; aux = aux->next) {
            if (aux->dead || !aux->is_floating_aux || aux->owner_window != w) continue;
            if (!aux->visible || aux->minimized || aux->blocked || aux->surface_lost || app->backgrounded) continue;
            if (aux->acquire_retry_ns > now_ns && lnv_app_has_frame_(aux, now_ns)) {
                any_deferred_want = true;
                if (aux->acquire_retry_ns < earliest_cap_wake) earliest_cap_wake = aux->acquire_retry_ns;
            } else if (lnv_app_wants_frame_(aux, now_ns)) {
                if (aux->cap_deferred && aux->cap_wake_ns > 0) {
                    any_deferred_want = true;
                    if (aux->cap_wake_ns < earliest_cap_wake) earliest_cap_wake = aux->cap_wake_ns;
                } else {
                    any_undeferred_want = true;
                }
            }
        }
        if (w->ui_retry_ns > 0) {
            int64_t cand = w->ui_retry_ns;
            if (any_deferred_want && !any_undeferred_want && earliest_cap_wake > cand) {
                cand = earliest_cap_wake;
            }
            if (cand < earliest) earliest = cand;
            continue;
        }
        if (lnv_ui_needs_frame(w->ui, &dl)) {
            int64_t cand = (any_deferred_want && !any_undeferred_want) ? earliest_cap_wake : 0;
            if (cand == 0) return 0;
            if (cand < earliest) earliest = cand;
            continue;
        }
        if (any_deferred_want && !any_undeferred_want && dl < earliest_cap_wake) {
            dl = earliest_cap_wake;
        }
        if (dl < earliest) earliest = dl;
    }
    return earliest;
}

static LnvTheme *lnv_app_active_theme_(const LnvApp *app)
{
    return app->user_theme != NULL ? app->user_theme : app->sys_theme;
}

static LnvColor8 lnv_app_window_bg_(const LnvApp *app)
{
    LnvTheme *th = lnv_app_active_theme_(app);
    LnvValue v;
    if (th != NULL && lnv_theme_token(th, "window.background", &v) == LNV_OK) {
        if (v.type == LNV_VALUE_COLOR) return v.u.color;
        if (v.type == LNV_VALUE_COLOR_WIDE) return v.u.wide.nearest;
    }
    return lnv_color8(246u, 247u, 249u, 255u);
}

/* Keep the colour the system shows in undrawn areas equal to the theme's window background. Only for
 * windows with a UI: elsewhere the application draws everything and App does not know its colour. */
static void lnv_app_sync_platform_bg_(LnvApp *app, LnvWindow *w)
{
    LnvColor8 bg = lnv_app_window_bg_(app);
    if (!app->platform_has_bg) return;
    if (bg.r == w->platform_bg.r && bg.g == w->platform_bg.g && bg.b == w->platform_bg.b && bg.a == w->platform_bg.a) return;
    w->platform_bg = bg;
    (void)lnv_platform_window_set_background(w->pw, bg);   /* cosmetic: a failure is logged, the frame goes on */
}

static void lnv_app_sync_material_(LnvApp *app, LnvWindow *w)
{
    if (!w->material.can) return;
    lnv_app_material_sync_(&w->material, app->platform, w->pw, w->ui, lnv_app_active_theme_(app),
                           lnv_platform_system_theme(app->platform) == LNV_THEME_DARK);
}

static void lnv_app_refresh_sys_prefs_(LnvApp *app)
{
    LnvSystemPrefs prefs = lnv_system_prefs_default();
    LnvPlatformCapsEx can = lnv_platform_caps_ex_default();
    (void)lnv_platform_caps_ex(app->platform, &can);
    if (can.system_prefs && lnv_platform_system_prefs(app->platform, &prefs) == LNV_OK) {     /* to ask in vain would be in the log */
        app->sys_prefs = prefs;
        app->has_sys_prefs = true;
    } else if (!app->has_sys_prefs) {
        app->sys_prefs = lnv_system_prefs_default();
        app->sys_prefs.theme = lnv_platform_system_theme(app->platform);
    }
}

static bool lnv_app_effective_reduced_motion_(const LnvApp *app)
{
    if (app == NULL || (app->prefs_flags & LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION) != 0u) {
        return false;
    }
    return app->has_sys_prefs &&
           (app->sys_prefs.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u &&
           app->sys_prefs.reduced_motion;
}

static void lnv_app_apply_reduced_motion_to_window_(const LnvApp *app, LnvWindow *w)
{
    if (w == NULL || w->dead || w->is_floating_aux || w->ui == NULL) return;
    if ((app->prefs_flags & LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION) != 0u) return;
    if (app->has_sys_prefs && (app->sys_prefs.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u) {
        LnvAnimDriver *drv = lnv_ui_anim_driver(w->ui);
        if (drv != NULL) {
            lnv_anim_driver_set_reduced_motion(drv, lnv_app_effective_reduced_motion_(app));
        }
    }
}

static void lnv_app_apply_reduced_transparency_to_window_(const LnvApp *app, LnvWindow *w)
{
    if (w == NULL || w->dead || w->is_floating_aux || w->ui == NULL || !app->has_sys_prefs) return;
    if ((app->sys_prefs.known_mask & LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN) == 0u) return;
    (void)lnv_ui_set_reduced_transparency(w->ui, app->sys_prefs.reduced_transparency);
}

static void lnv_app_apply_font_scale_to_window_(const LnvApp *app, LnvWindow *w)
{
    if (w == NULL || w->dead || w->is_floating_aux || w->ui == NULL || !app->has_sys_prefs) return;
    if ((app->prefs_flags & LNV_APP_PREFS_NO_AUTO_FONT_SCALE) != 0u) return;
    if ((app->sys_prefs.known_mask & LNV_SYS_PREF_FONT_SCALE_KNOWN) == 0u) return;
    (void)lnv_ui_set_font_scale(w->ui, app->sys_prefs.font_scale);
}

static LnvResult lnv_app_refresh_sys_theme_(LnvApp *app)
{
    LnvSystemTheme st;
    LnvBuiltinTheme bt;
    LnvBuiltinThemeOptions opts;
    LnvTheme *nt = NULL;
    LnvResult r;
    lnv_app_refresh_sys_prefs_(app);
    st = (app->has_sys_prefs && app->sys_prefs.theme != LNV_THEME_UNKNOWN)
             ? app->sys_prefs.theme
             : lnv_platform_system_theme(app->platform);
    if ((app->prefs_flags & LNV_APP_PREFS_NO_AUTO_HIGH_CONTRAST) == 0u &&
        app->has_sys_prefs &&
        (app->sys_prefs.known_mask & LNV_SYS_PREF_HIGH_CONTRAST_KNOWN) != 0u &&
        app->sys_prefs.high_contrast) {
        bt = LNV_BUILTIN_THEME_HIGH_CONTRAST;
    } else {
        bt = (st == LNV_THEME_DARK) ? LNV_BUILTIN_THEME_DARK : LNV_BUILTIN_THEME_LIGHT;
    }
    opts = app->theme_options;
    if ((app->prefs_flags & LNV_APP_PREFS_FOLLOW_SYSTEM_ACCENT) != 0u &&
        opts.accent.a == 0u &&
        app->has_sys_prefs &&
        (app->sys_prefs.known_mask & LNV_SYS_PREF_ACCENT_COLOR_KNOWN) != 0u &&
        app->sys_prefs.accent_color.a != 0u) {
        opts.accent = app->sys_prefs.accent_color;
    }
    r = lnv_theme_create_builtin(app->ctx, bt, &opts, &nt);
    if (r != LNV_OK) return r;
    lnv_theme_release(app->sys_theme);
    app->sys_theme = nt;
    return LNV_OK;
}

static void lnv_app_apply_direction_to_window_(LnvWindow *w, LnvLocaleTextDirection dir)
{
    LnvNode root;
    if (w == NULL || w->dead || w->is_floating_aux || w->ui == NULL) return;
    root = lnv_ui_root(w->ui);
    if (!lnv_node_is_null(root)) {
        (void)lnv_node_set_enum(w->ui, root, LNV_PROP_DIRECTION, (uint32_t)dir);
        w->dirty = true;
    }
}

static LnvResult lnv_app_apply_theme_to_windows_(LnvApp *app)
{
    LnvTheme *th = lnv_app_active_theme_(app);
    LnvWindow *w;
    LnvResult first_err = LNV_OK;
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && w->ui != NULL) {
            LnvResult r = lnv_ui_set_theme(w->ui, th);
            if (r != LNV_OK && first_err == LNV_OK) first_err = r;
            w->dirty = true;
        }
    }
    return first_err;
}

static LnvResult lnv_app_ensure_ui_subsystems_(LnvApp *app)
{
    LnvResult r;
    if (app->text_engine == NULL) {
        r = lnv_text_engine_create(app->ctx, NULL, &app->text_engine);
        if (r != LNV_OK) return r;
    }
    if (app->render2d == NULL) {
        r = lnv_render2d_create(app->device, NULL, &app->render2d);
        if (r != LNV_OK) return r;
    }
    if (app->user_theme == NULL && app->sys_theme == NULL) {
        r = lnv_app_refresh_sys_theme_(app);
        if (r != LNV_OK) return r;
    }
    return LNV_OK;
}

/* ==== UI Host Services, Window Commands & Custom Chrome Hit-Test (RFC-0011 §15.1–§15.2) ========= */

static void lnv_app_handle_event_(LnvApp *app, const LnvEvent *ev);

static LnvResult lnv_app_host_set_clipboard_(void *user, const char *utf8)
{
    LnvWindow *w = (LnvWindow *)user;
    LnvUi *ui;
    LnvResult r;
    if (w == NULL || w->app == NULL) return LNV_ERR_INVALID_ARGUMENT;
    /* What the application has offered before is let go of now, with LnvDataOffer.release, and the control that copies is not done. */
    ui = w->ui;
    if (ui != NULL) lnv_ui_hold_for_app_(ui, true);
    r = lnv_platform_clipboard_set_text(w->app->platform, utf8);
    if (ui != NULL) lnv_ui_hold_for_app_(ui, false);
    return r;
}

static LnvResult lnv_app_host_get_clipboard_(void *user, LnvStrBuf *out)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_clipboard_get_text(w->app->platform, out);
}

static bool lnv_app_host_has_clipboard_(void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    return w != NULL && w->app != NULL && lnv_platform_clipboard_has_format(w->app->platform, "text/plain");
}

static LnvResult lnv_app_host_set_cursor_(void *user, LnvSystemCursor cursor)
{
    LnvWindow *w = (LnvWindow *)user;
    LnvPlatformWindow *pw;
    if (w == NULL || w->dead || w->pw == NULL) return LNV_ERR_INVALID_ARGUMENT;
    pw = w->pw;
    if (w->ui != NULL) {
        LnvViewportId vp = lnv_ui_active_viewport(w->ui);
        if (vp != LNV_VIEWPORT_MAIN) {
            LnvWindow *aux = lnv_app_find_floating_by_vp_(w->app, w, vp);
            if (aux != NULL && aux->pw != NULL) pw = aux->pw;
        }
    }
    return lnv_platform_window_set_cursor(pw, cursor);
}

static LnvResult lnv_app_host_set_text_input_(void *user, bool enabled, LnvRect caret)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->dead || w->pw == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_window_set_text_input(w->pw, enabled, caret);
}

static LnvResult lnv_app_host_set_text_input_viewport_(void *user, LnvViewportId viewport, bool enabled, LnvRect caret)
{
    LnvWindow *owner = (LnvWindow *)user;
    LnvWindow *target;
    if (owner == NULL || owner->dead || owner->pw == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (viewport == LNV_VIEWPORT_MAIN) {
        return lnv_platform_window_set_text_input(owner->pw, enabled, caret);
    }
    target = lnv_app_find_floating_by_vp_(owner->app, owner, viewport);
    if (target == NULL || target->pw == NULL) return LNV_ERR_NOT_FOUND;
    return lnv_platform_window_set_text_input(target->pw, enabled, caret);
}

static LnvResult lnv_app_host_set_text_input_ex_(void *user, LnvViewportId viewport, const LnvTextInputConfig *cfg)
{
    LnvWindow *owner = (LnvWindow *)user;
    LnvWindow *target;
    if (owner == NULL || owner->dead || owner->pw == NULL || cfg == NULL) return LNV_ERR_INVALID_ARGUMENT;
    if (viewport == LNV_VIEWPORT_MAIN) {
        return lnv_platform_window_set_text_input_ex(owner->pw, cfg);
    }
    target = lnv_app_find_floating_by_vp_(owner->app, owner, viewport);
    if (target == NULL || target->pw == NULL) return LNV_ERR_NOT_FOUND;
    return lnv_platform_window_set_text_input_ex(target->pw, cfg);
}

static void lnv_app_sync_window_insets_(LnvWindow *w)
{
    LnvWindowInsets pin;
    LnvUiSafeInsets uin;
    if (w == NULL || w->dead || w->pw == NULL || w->ui == NULL || w->is_floating_aux) return;
    pin = lnv_window_insets_default();
    if (lnv_platform_window_get_insets(w->pw, &pin) != LNV_OK) return;
    uin = lnv_ui_safe_insets_default();
    uin.safe = lnv_thickness(pin.safe_left, pin.safe_top, pin.safe_right, pin.safe_bottom);
    uin.ime = lnv_thickness(pin.ime_left, pin.ime_top, pin.ime_right, pin.ime_bottom);
    uin.gesture = lnv_thickness(pin.gesture_left, 0.0f, pin.gesture_right, pin.gesture_bottom);
    uin.ime_visible = pin.ime_visible;
    (void)lnv_ui_set_safe_insets(w->ui, &uin);
}

static void lnv_app_sync_back_intercept_(LnvApp *app)
{
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvWindow *main_w = NULL;
    LnvWindow *it;
    bool want;
    if (app == NULL || app->platform == NULL) return;
    for (it = app->windows; it != NULL; it = it->next) {
        if (!it->dead && !it->is_floating_aux && it->pw != NULL) {
            main_w = it;
            break;
        }
    }
    if (main_w == NULL) return;
    want = app->has_back_stack || (main_w->ui != NULL && lnv_ui_has_open_popup_for_app_(main_w->ui));
    if (want == app->back_intercept_applied) return;
    /* Update applied state before querying caps_ex so platforms without back_intercept do not re-poll
     * caps_ex every frame while a popup stays open, while still honoring post-create mock backends. */
    app->back_intercept_applied = want;
    (void)lnv_platform_caps_ex(app->platform, &cx);
    if (!cx.back_intercept) return;
    (void)lnv_platform_window_set_back_intercept(main_w->pw, want);
}

static void lnv_window_free_(LnvWindow *w);
static void lnv_app_collect_gpu_times_(LnvApp *app);

static void (*g_lnv_app_ack_sync_observer_)(uint32_t event_type, bool any_sc_alive) = NULL;
static LnvAppPresentHooksForTest_ g_app_present_hooks_for_test_;

void lnv_app_set_present_hooks_for_test_(const LnvAppPresentHooksForTest_ *hooks)
{
    if (hooks == NULL) {
        memset(&g_app_present_hooks_for_test_, 0, sizeof(g_app_present_hooks_for_test_));
    } else {
        g_app_present_hooks_for_test_ = *hooks;
    }
}

static LnvResult lnv_app_set_feedback_(LnvGpuSwapchain *sc, bool on)
{
    if (g_app_present_hooks_for_test_.set_feedback != NULL) {
        return g_app_present_hooks_for_test_.set_feedback(sc, on);
    }
    return lnv_gpu_swapchain_set_present_feedback(sc, on);
}

void lnv_app_set_ack_sync_observer_for_test_(void (*fn)(uint32_t event_type, bool any_sc_alive))
{
    g_lnv_app_ack_sync_observer_ = fn;
}

bool lnv_app_swapchain_alive_for_test_(const LnvApp *app, uint32_t window_id)
{
    const LnvWindow *w = lnv_app_find_any_(app, window_id);
    return w != NULL && w->sc != NULL;
}

static bool lnv_app_any_swapchain_alive_(const LnvApp *app)
{
    const LnvWindow *it;
    for (it = app->windows; it != NULL; it = it->next) {
        if (it->sc != NULL) return true;
    }
    return false;
}

static void lnv_app_ack_sync_(LnvApp *app, uint32_t event_type)
{
    if (g_lnv_app_ack_sync_observer_ != NULL) {
        g_lnv_app_ack_sync_observer_(event_type, lnv_app_any_swapchain_alive_(app));
    }
    lnv_platform_android_ack_sync_(app->platform, event_type);
}

static void lnv_app_ack_background_(LnvApp *app)
{
    if (app->device != NULL && !lnv_gpu_device_is_lost(app->device)) {
        (void)lnv_gpu_wait_idle(app->device);
    }
    lnv_app_ack_sync_(app, LNV_EVENT_DID_ENTER_BACKGROUND);
}

static void lnv_app_maybe_ack_sync_(LnvApp *app, uint32_t window_id, uint32_t event_type)
{
    if (event_type == LNV_EVENT_SURFACE_DESTROYED) {
        LnvWindow *w = lnv_app_find_any_(app, window_id);
        if (w != NULL && w->sc != NULL) {
            w->sc_retire_pending = true;
            w->pending_surface_ack = true;
            return;
        }
        lnv_app_ack_sync_(app, event_type);
    } else if (event_type == LNV_EVENT_DID_ENTER_BACKGROUND) {
        LnvWindow *it;
        bool any_pending = app->in_frame;
        for (it = app->windows; it != NULL; it = it->next) {
            if (it->sc_retire_pending) {
                any_pending = true;
                break;
            }
        }
        if (any_pending) {
            app->pending_bg_ack = true;
            return;
        }
        lnv_app_ack_background_(app);
    }
}

static void lnv_app_poll_present_feedback_(LnvApp *app, LnvWindow *w, int64_t now_ns, bool flush_all);

/* Whether anybody wants to know what became of the frames: the application, or we do for a while. */
static bool lnv_app_listens_(const LnvWindow *w) { return w->present_cb != NULL || w->stuck_slow || w->back_again; }

static void lnv_app_sync_present_feedback_(LnvWindow *w)
{
    if (w == NULL) return;
    if (lnv_app_listens_(w) && w->sc != NULL) {
        if (!w->present_feedback_active) {
            if (lnv_app_set_feedback_(w->sc, true) == LNV_OK) {
                w->present_feedback_active = true;
            }
        }
    } else if (w->sc != NULL && w->present_feedback_active) {
        (void)lnv_app_set_feedback_(w->sc, false);
        w->present_feedback_active = false;
    }
}

/* The window can be drawn again, as far as we know. */
static void lnv_app_free_(LnvWindow *w)
{
    w->blocked = false;
    w->stuck_ns = w->stuck_hold_ns = 0;
    w->acquire_retry_ns = w->acquire_hold_ns = 0;
    w->acquire_err = LNV_OK;
    if (!w->stuck_slow) return;
    w->stuck_slow = false;
    lnv_app_sync_present_feedback_(w);
}

/* KI-377: exponential backoff (16 ms -> 1 s) when swapchain acquire/resize fails with a non-BUSY, non-loss error. */
static void lnv_app_acquire_fail_(LnvApp *app, LnvWindow *w, LnvResult r)
{
    const int64_t prev = w->acquire_hold_ns;
    int64_t hold = prev == 0 ? (16 * LNV_NS_PER_MS) : (2 * prev);
    if (hold > LNV_NS_PER_SEC) hold = LNV_NS_PER_SEC;
    w->acquire_hold_ns = hold;
    w->acquire_retry_ns = lnv_time_now_ns() + hold;
    if (r != w->acquire_err || hold > prev) {
        w->acquire_err = r;
        LNV_LOG_ERRORF(app->ctx, "app", "swapchain acquire failed on window %u (%s); backing off %lld ms",
                       (unsigned)w->id, lnv_result_name(r), (long long)(hold / LNV_NS_PER_MS));
    }
}

/* It is shown, or nobody can tell. */
static void lnv_app_seen_again_(LnvWindow *w)
{
    w->back_again = false;
    if (w->present_cb == NULL) lnv_app_present_queue_clear_(&w->present_q);
    lnv_app_sync_present_feedback_(w);
}

/* What came of asking for an image, after `took_ns`. A window that nobody looks at gets none (it is covered, the display sleeps, the
 * system has not connected it yet), and there need not be an event when that is over. Some systems let us wait for a second each time, and
 * touches with us. So it is asked more and more seldom, until the display says that it has used a frame. */
static void lnv_app_stuck_(LnvWindow *w, bool none, int64_t took_ns, int64_t now_ns)
{
    if (!none && took_ns < LNV_APP_STUCK_NS) {
        if (w->stuck_ns != 0) lnv_app_free_(w);
        return;
    }
    w->stuck_hold_ns = w->stuck_hold_ns == 0 ? LNV_APP_STUCK_HOLD_NS : 2 * w->stuck_hold_ns;
    if (w->stuck_hold_ns > LNV_APP_STUCK_HOLD_MOST_NS) w->stuck_hold_ns = LNV_APP_STUCK_HOLD_MOST_NS;
    w->stuck_ns = now_ns + w->stuck_hold_ns;
    w->stuck_slow = took_ns >= LNV_APP_STUCK_NS;
    lnv_app_sync_present_feedback_(w);
}

static void lnv_app_retire_swapchain_(LnvApp *app, LnvWindow *w)
{
    if (app == NULL || w == NULL || w->sc == NULL) return;
    if (app->in_frame) {
        w->sc_retire_pending = true;
        return;
    }
    if (w->present_q.count > 0u) {
        lnv_app_poll_present_feedback_(app, w, lnv_time_now_ns(), true);
    }
    w->present_feedback_active = false;
    if (w->sc == NULL) return;
#if defined(__APPLE__) && TARGET_OS_OSX
    /* The window is about to be hidden or destroyed, or this would not happen on a Mac. Nobody is to see that its picture goes (KI-2314). */
    if (!w->full_screen) (void)lnv_platform_window_hide(w->pw);
#endif
    lnv_gpu_swapchain_destroy(w->sc);
    w->sc = NULL;
    w->sc_retire_pending = false;
    /* Retire the native swapchain before unmapping/destroying its window so Wayland wl_surface
     * never unmaps while a FIFO Vulkan swapchain is still attached (KI-056). */
    if (!lnv_gpu_device_is_lost(app->device) && lnv_gpu_wait_idle(app->device) == LNV_OK &&
        lnv_gpu_begin_frame(app->device, NULL) == LNV_OK) {
        lnv_app_collect_gpu_times_(app);
        (void)lnv_gpu_end_frame(app->device);
    }
}

static void lnv_app_flush_deferred_retires_(LnvApp *app)
{
    LnvWindow *it;
    bool any_sc_pending = false;
    if (app == NULL || app->in_frame) return;
    for (it = app->windows; it != NULL; it = it->next) {
        if (it->sc_retire_pending) {
            lnv_app_retire_swapchain_(app, it);
            if (it->sc == NULL) {
                it->sc_retire_pending = false;
                if (it->pending_surface_ack) {
                    it->pending_surface_ack = false;
                    lnv_app_ack_sync_(app, LNV_EVENT_SURFACE_DESTROYED);
                }
            } else {
                any_sc_pending = true;
            }
        }
    }
    if (app->pending_bg_ack && !any_sc_pending) {
        app->pending_bg_ack = false;
        lnv_app_ack_background_(app);
    }
}

static LnvAppColorWindow_ lnv_app_color_window_(const LnvApp *app, const LnvWindow *w)
{
    LnvAppColorWindow_ cw;
    cw.ctx = app->ctx;
    cw.platform = app->platform;
    cw.pw = w->pw;
    cw.device = app->device;
    cw.sc = w->sc;
    cw.render2d = app->render2d;
    return cw;
}

/* A window that has not asked for more than sRGB before gets what is needed for it. */
static LnvResult lnv_app_attach_color_(LnvApp *app, LnvWindow *w, const LnvWindowColor *color, const char *fn)
{
    LnvResult r = LNV_OK;
    if (app->render2d == NULL) r = lnv_render2d_create(app->device, NULL, &app->render2d);   /* for the last pass */
    if (r != LNV_OK || w->color != NULL) return r;
    r = color->ops->attach(app->allocator, color, &w->color);
    return r == LNV_OK ? r : lnv_context_fail(app->ctx, r, "%s: out of memory", fn);
}

static LnvResult lnv_app_ensure_swapchain_(LnvApp *app, LnvWindow *w, int32_t pw, int32_t ph)
{
    LnvGpuSwapchainDesc sd;
    LnvResult r;
    if (w->sc != NULL) return LNV_OK;
    if (w->pw == NULL || pw <= 0 || ph <= 0) return LNV_ERR_BUSY;
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    r = lnv_platform_window_native_surface(w->pw, &sd.surface);
    if (r != LNV_OK) return r;
    sd.width = (uint32_t)pw;
    sd.height = (uint32_t)ph;
    sd.format = w->color == NULL ? w->format : LNV_GPU_FORMAT_UNDEFINED;
    sd.present_mode = w->present_mode;
    if (w->material.can) sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    sd.debug_name = w->is_floating_aux ? "Floating" : "Window";
    r = lnv_gpu_swapchain_create(app->device, &sd, &w->sc);
    if (r == LNV_OK) {
        w->format = lnv_gpu_swapchain_format(w->sc);
        if (w->color != NULL) {
            w->color->space = LNV_GPU_COLOR_SPACE_SRGB;
            w->color->stale = true;
        }
        w->present_feedback_active = false;
        lnv_app_sync_present_feedback_(w);
    }
    return r;
}

static int64_t lnv_app_round_sym_i64_(double v)
{
    double r = (v >= 0.0) ? floor(v + 0.5) : ceil(v - 0.5);
    if (r < (double)INT32_MIN) return (int64_t)INT32_MIN;
    if (r > (double)INT32_MAX) return (int64_t)INT32_MAX;
    return (int64_t)r;
}

static void lnv_app_display_usable_rect_(const LnvDisplayInfoEx *d,
                                         int64_t *ux, int64_t *uy, int64_t *uw, int64_t *uh)
{
    if (d->usable_w > 0 && d->usable_h > 0) {
        *ux = (int64_t)d->usable_x;
        *uy = (int64_t)d->usable_y;
        *uw = (int64_t)d->usable_w;
        *uh = (int64_t)d->usable_h;
    } else {
        *ux = (int64_t)d->desktop_x;
        *uy = (int64_t)d->desktop_y;
        *uw = (d->desktop_w > 0) ? (int64_t)d->desktop_w : 1;
        *uh = (d->desktop_h > 0) ? (int64_t)d->desktop_h : 1;
    }
}

static double lnv_app_sanitize_border_dip_(float v)
{
    if (!isfinite(v) || v <= 0.0f) return 0.0;
    return (v > 256.0f) ? 256.0 : (double)v;
}

void lnv_app_resolve_floating_placement_(LnvRect hint, float fallback_scale, uint32_t max_texture_2d,
                                         const LnvAppWindowBordersDip_ *borders_dip,
                                         const LnvDisplayInfoEx *displays, uint32_t display_count,
                                         LnvAppFloatingPlacement_ *out)
{
    double fw = (isfinite(hint.w) && hint.w > 0.0f) ? (double)hint.w : 320.0;
    double fh = (isfinite(hint.h) && hint.h > 0.0f) ? (double)hint.h : 240.0;
    double fx = isfinite(hint.x) ? (double)hint.x : 0.0;
    double fy = isfinite(hint.y) ? (double)hint.y : 0.0;
    double b_top = (borders_dip != NULL) ? lnv_app_sanitize_border_dip_(borders_dip->top) : 32.0;
    double b_left = (borders_dip != NULL) ? lnv_app_sanitize_border_dip_(borders_dip->left) : 0.0;
    double b_bottom = (borders_dip != NULL) ? lnv_app_sanitize_border_dip_(borders_dip->bottom) : 0.0;
    double b_right = (borders_dip != NULL) ? lnv_app_sanitize_border_dip_(borders_dip->right) : 0.0;
    int64_t hx, hy;
    float target_cs = (isfinite(fallback_scale) && fallback_scale > 0.0f) ? fallback_scale : 1.0f;
    float target_coord = target_cs;
    bool clamped = false;
    double max_px, max_dip;

    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (fx < -32768.0) fx = -32768.0;
    else if (fx > 32768.0) fx = 32768.0;
    if (fy < -32768.0) fy = -32768.0;
    else if (fy > 32768.0) fy = 32768.0;
    if (fw < 64.0) fw = 64.0;
    else if (fw > 16384.0) fw = 16384.0;
    if (fh < 64.0) fh = 64.0;
    else if (fh > 16384.0) fh = 16384.0;

    hx = lnv_app_round_sym_i64_(fx);
    hy = lnv_app_round_sym_i64_(fy);

    if (displays != NULL && display_count > 0u) {
        uint32_t i;
        bool visible = false;
        uint32_t vis_fallback_idx = 0u;

        /* Step 1: Visibility check against every display's usable rect.
         * Native titlebar sits ABOVE client origin `hy`: [hx - left, hx + w + right) x [hy - top, hy).
         * Borderless windows (`top == 0`) use a 32 DIP top drag strip inside the client rect. */
        for (i = 0u; i < display_count; ++i) {
            const LnvDisplayInfoEx *d = &displays[i];
            int64_t ux, uy, uw, uh;
            double cs = (isfinite(d->coord_scale) && d->coord_scale > 0.0f) ? (double)d->coord_scale : 1.0;
            int64_t w_desk = lnv_app_round_sym_i64_(fw * cs);
            int64_t bt = lnv_app_round_sym_i64_(b_top * cs);
            int64_t bl = lnv_app_round_sym_i64_(b_left * cs);
            int64_t br = lnv_app_round_sym_i64_(b_right * cs);
            int64_t tb_x0, tb_x1, tb_y0, tb_y1, tb_w, tb_h;
            int64_t min_grab_w = lnv_app_round_sym_i64_(48.0 * cs);
            int64_t min_grab_h = lnv_app_round_sym_i64_(16.0 * cs);
            int64_t ix0, iy0, ix1, iy1;
            if (w_desk < 1) w_desk = 1;
            if (bt > 0) {
                tb_x0 = hx - bl;
                tb_x1 = hx + w_desk + br;
                tb_y0 = hy - bt;
                tb_y1 = hy;
            } else {
                int64_t strip_h = lnv_app_round_sym_i64_(32.0 * cs);
                if (strip_h < 1) strip_h = 1;
                tb_x0 = hx;
                tb_x1 = hx + w_desk;
                tb_y0 = hy;
                tb_y1 = hy + strip_h;
            }
            tb_w = tb_x1 - tb_x0;
            tb_h = tb_y1 - tb_y0;
            if (min_grab_w < 1) min_grab_w = 1;
            if (min_grab_w > tb_w) min_grab_w = tb_w;
            if (min_grab_h < 1) min_grab_h = 1;
            if (min_grab_h > tb_h) min_grab_h = tb_h;

            lnv_app_display_usable_rect_(d, &ux, &uy, &uw, &uh);
            if (min_grab_w > uw) min_grab_w = uw;
            if (min_grab_h > uh) min_grab_h = uh;

            ix0 = (tb_x0 > ux) ? tb_x0 : ux;
            iy0 = (tb_y0 > uy) ? tb_y0 : uy;
            ix1 = (tb_x1 < ux + uw) ? tb_x1 : (ux + uw);
            iy1 = (tb_y1 < uy + uh) ? tb_y1 : (uy + uh);
            if (ix1 > ix0 && iy1 > iy0 && (ix1 - ix0) >= min_grab_w && (iy1 - iy0) >= min_grab_h) {
                if (!visible) {
                    visible = true;
                    vis_fallback_idx = i;
                }
            }
        }

        if (visible) {
            /* Step 2: Pick target display by largest intersection area with the ENTIRE outer window frame. */
            uint32_t best_idx = vis_fallback_idx;
            int64_t best_area = -1;
            for (i = 0u; i < display_count; ++i) {
                const LnvDisplayInfoEx *d = &displays[i];
                double cs = (isfinite(d->coord_scale) && d->coord_scale > 0.0f) ? (double)d->coord_scale : 1.0;
                int64_t w_desk = lnv_app_round_sym_i64_(fw * cs);
                int64_t h_desk = lnv_app_round_sym_i64_(fh * cs);
                int64_t bt = lnv_app_round_sym_i64_(b_top * cs);
                int64_t bl = lnv_app_round_sym_i64_(b_left * cs);
                int64_t bb = lnv_app_round_sym_i64_(b_bottom * cs);
                int64_t br = lnv_app_round_sym_i64_(b_right * cs);
                int64_t ox0 = hx - bl, ox1 = hx + (w_desk > 0 ? w_desk : 1) + br;
                int64_t oy0 = hy - bt, oy1 = hy + (h_desk > 0 ? h_desk : 1) + bb;
                int64_t dx0 = (int64_t)d->desktop_x;
                int64_t dy0 = (int64_t)d->desktop_y;
                int64_t dx1 = dx0 + ((d->desktop_w > 0) ? (int64_t)d->desktop_w : 1);
                int64_t dy1 = dy0 + ((d->desktop_h > 0) ? (int64_t)d->desktop_h : 1);
                int64_t ix0 = (ox0 > dx0) ? ox0 : dx0;
                int64_t iy0 = (oy0 > dy0) ? oy0 : dy0;
                int64_t ix1 = (ox1 < dx1) ? ox1 : dx1;
                int64_t iy1 = (oy1 < dy1) ? oy1 : dy1;
                if (ix1 > ix0 && iy1 > iy0) {
                    int64_t area = (ix1 - ix0) * (iy1 - iy0);
                    if (area > best_area ||
                        (area == best_area && d->primary && !displays[best_idx].primary)) {
                        best_area = area;
                        best_idx = i;
                    }
                }
            }
            {
                const LnvDisplayInfoEx *d = &displays[best_idx];
                if (isfinite(d->content_scale) && d->content_scale > 0.0f) target_cs = d->content_scale;
                target_coord = (isfinite(d->coord_scale) && d->coord_scale > 0.0f) ? d->coord_scale : target_cs;
            }
        } else {
            /* Off-screen titlebar or removed display: pull the entire outer frame into the nearest
             * display's usable rect (prioritizing titlebar visibility: client y >= usable_y + top). */
            uint32_t best_idx = 0u;
            double best_dist2 = -1.0;
            for (i = 0u; i < display_count; ++i) {
                const LnvDisplayInfoEx *d = &displays[i];
                int64_t ux, uy, uw, uh;
                double cs = (isfinite(d->coord_scale) && d->coord_scale > 0.0f) ? (double)d->coord_scale : 1.0;
                double cx = (double)hx + (fw + b_right - b_left) * cs * 0.5;
                double cy = (double)hy + (fh + b_bottom - b_top) * cs * 0.5;
                double dx = 0.0, dy = 0.0, dist2;
                lnv_app_display_usable_rect_(d, &ux, &uy, &uw, &uh);
                if (cx < (double)ux) dx = (double)ux - cx;
                else if (cx > (double)(ux + uw)) dx = cx - (double)(ux + uw);
                if (cy < (double)uy) dy = (double)uy - cy;
                else if (cy > (double)(uy + uh)) dy = cy - (double)(uy + uh);
                dist2 = dx * dx + dy * dy;
                if (best_dist2 < 0.0 || dist2 < best_dist2 ||
                    (dist2 == best_dist2 && d->primary && !displays[best_idx].primary)) {
                    best_dist2 = dist2;
                    best_idx = i;
                }
            }
            {
                const LnvDisplayInfoEx *d = &displays[best_idx];
                int64_t ux, uy, uw, uh;
                double cs = (isfinite(d->coord_scale) && d->coord_scale > 0.0f) ? (double)d->coord_scale : 1.0;
                int64_t w_desk = lnv_app_round_sym_i64_(fw * cs);
                int64_t h_desk = lnv_app_round_sym_i64_(fh * cs);
                int64_t bt = lnv_app_round_sym_i64_(b_top * cs);
                int64_t bl = lnv_app_round_sym_i64_(b_left * cs);
                int64_t bb = lnv_app_round_sym_i64_(b_bottom * cs);
                int64_t br = lnv_app_round_sym_i64_(b_right * cs);
                int64_t min_x, max_x, min_y, max_y;
                if (isfinite(d->content_scale) && d->content_scale > 0.0f) target_cs = d->content_scale;
                target_coord = (float)cs;
                max_px = 16384.0;
                if (max_texture_2d > 0u && (double)max_texture_2d < max_px) max_px = (double)max_texture_2d;
                max_dip = floor(max_px / ((target_cs > 1.0f) ? (double)target_cs : 1.0));
                if (max_dip < 64.0) max_dip = 64.0;
                if (fw > max_dip) fw = max_dip;
                if (fh > max_dip) fh = max_dip;
                w_desk = lnv_app_round_sym_i64_(fw * cs);
                h_desk = lnv_app_round_sym_i64_(fh * cs);
                if (w_desk < 1) w_desk = 1;
                if (h_desk < 1) h_desk = 1;
                lnv_app_display_usable_rect_(d, &ux, &uy, &uw, &uh);
                min_x = ux + bl;
                max_x = ux + uw - w_desk - br;
                if (max_x < min_x) max_x = min_x;
                min_y = uy + bt;
                max_y = uy + uh - h_desk - bb;
                if (max_y < min_y) max_y = min_y;
                if (hx < min_x) hx = min_x;
                else if (hx > max_x) hx = max_x;
                if (hy < min_y) hy = min_y;
                else if (hy > max_y) hy = max_y;
                clamped = true;
            }
        }
    }

    max_px = 16384.0;
    if (max_texture_2d > 0u && (double)max_texture_2d < max_px) max_px = (double)max_texture_2d;
    max_dip = floor(max_px / ((target_cs > 1.0f) ? (double)target_cs : 1.0));
    if (max_dip < 64.0) max_dip = 64.0;
    if (fw > max_dip) fw = max_dip;
    if (fh > max_dip) fh = max_dip;

    out->desktop_x = (int32_t)hx;
    out->desktop_y = (int32_t)hy;
    out->width_dip = (int32_t)lnv_app_round_sym_i64_(fw);
    out->height_dip = (int32_t)lnv_app_round_sym_i64_(fh);
    out->target_content_scale = target_cs;
    out->target_coord_scale = target_coord;
    out->clamped_to_display = clamped;
}

void lnv_app_apply_floating_geometry_(const LnvAppFloatingApplyOps_ *ops, void *user,
                                      int32_t target_x, int32_t target_y,
                                      int32_t target_w_dip, int32_t target_h_dip,
                                      int32_t created_w_dip, int32_t created_h_dip,
                                      float created_scale, float target_scale)
{
    int attempt;
    if (ops == NULL || ops->set_position == NULL) return;
    (void)ops->set_position(user, target_x, target_y);
    if (ops->set_size != NULL &&
        (target_w_dip != created_w_dip || target_h_dip != created_h_dip ||
         (isfinite(target_scale) && target_scale > 0.0f && isfinite(created_scale) && created_scale > 0.0f &&
          fabsf(target_scale - created_scale) > 1e-3f))) {
        (void)ops->set_size(user, target_w_dip, target_h_dip);
    }
    if (ops->get_position == NULL) return;
    for (attempt = 0; attempt < 2; ++attempt) {
        int32_t cur_x = 0, cur_y = 0;
        if (ops->get_position(user, &cur_x, &cur_y) != LNV_OK) break;
        if (cur_x == target_x && cur_y == target_y) break;
        (void)ops->set_position(user, target_x, target_y);
    }
}

static LnvResult lnv_app_plat_apply_set_pos_(void *user, int32_t x, int32_t y)
{
    return lnv_platform_window_set_position((LnvPlatformWindow *)user, x, y);
}

static LnvResult lnv_app_plat_apply_get_pos_(void *user, int32_t *out_x, int32_t *out_y)
{
    return lnv_platform_window_get_position((const LnvPlatformWindow *)user, out_x, out_y);
}

static LnvResult lnv_app_plat_apply_set_size_(void *user, int32_t w_dip, int32_t h_dip)
{
    return lnv_platform_window_set_size((LnvPlatformWindow *)user, w_dip, h_dip);
}

/* Query authoritative window origin in RFC-0026 virtual desktop coordinates.
 * Rejects Win32 minimized sentinel (-32000, -32000). */
static bool lnv_app_window_desktop_origin_(const LnvPlatformWindow *pw, float *out_x, float *out_y)
{
    int32_t ox = 0, oy = 0;
    if (pw == NULL) return false;
    if (lnv_platform_window_get_position(pw, &ox, &oy) != LNV_OK) return false;
#if defined(_WIN32)
    if (ox == -32000 && oy == -32000) return false;
#endif
    if (out_x != NULL) *out_x = (float)ox;
    if (out_y != NULL) *out_y = (float)oy;
    return true;
}

/* Tells the UI that draws in `w` where that is. Without global window positions (Wayland, host) it goes by where the window was asked for. */
static void lnv_app_tell_place_(LnvApp *app, const LnvWindow *w)
{
    const LnvWindow *owner = w->is_floating_aux ? w->owner_window : w;
    float x = 0.0f, y = 0.0f, units = 1.0f;
    int32_t dw = 0, dh = 0;
    if (owner == NULL || owner->dead || owner->ui == NULL || w->pw == NULL || !app->platform_has_window_position) {
        return;
    }
    lnv_platform_window_size(w->pw, &dw, &dh);
#if !defined(__APPLE__)
    units = lnv_platform_window_content_scale(w->pw);
#endif
    if (w->minimized || dw <= 0 || dh <= 0 || !lnv_app_window_desktop_origin_(w->pw, &x, &y)) units = 0.0f;
    lnv_ui_viewport_set_position_(owner->ui, w->is_floating_aux ? w->viewport_id : LNV_VIEWPORT_MAIN, x, y, units);
}

static LnvResult lnv_app_host_create_floating_window_(void *user, const char *title_utf8, LnvRect placement_hint,
                                                      LnvViewportId viewport, uint64_t *out_host_win_id)
{
    static const char fn[] = "lnv_app_host_create_floating_window_";
    LnvWindow *owner = (LnvWindow *)user;
    LnvApp *app;
    LnvWindow *aux;
    LnvWindow *it;
    LnvPlatformWindowDesc pd;
    LnvGpuSwapchainDesc sd;
    LnvAppFloatingPlacement_ pl;
    uint32_t fl_count = 0u;
    int32_t pw = 0, ph = 0;
    LnvResult r;

    if (out_host_win_id != NULL) *out_host_win_id = 0ull;
    if (owner == NULL || owner->dead || owner->app == NULL || owner->ui == NULL ||
        viewport == LNV_VIEWPORT_MAIN || out_host_win_id == NULL) {
        return LNV_ERR_INVALID_ARGUMENT;
    }
    app = owner->app;
    if (app->in_frame) {
        return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "%s: cannot create floating window while a GPU frame is open", fn);
    }
    for (it = app->windows; it != NULL; it = it->next) {
        if (!it->dead && it->is_floating_aux && it->owner_window == owner) fl_count++;
    }
    /* Allow transient staging headroom (retiring windows are destroyed immediately after commit);
     * LnvUi enforces the strict LNV_UI_MAX_VIEWPORTS post-commit cap. */
    if (fl_count >= LNV_UI_MAX_VIEWPORTS * 2u) {
        return lnv_context_fail(app->ctx, LNV_ERR_LIMIT_EXCEEDED, "%s: floating window limit exceeded", fn);
    }

    LnvGpuCaps gcaps;
    LnvDisplayInfoEx displays[32];
    uint32_t disp_count = 0u;
    float oscale = (owner->pw != NULL) ? lnv_platform_window_content_scale(owner->pw) : 1.0f;

    if (!isfinite(placement_hint.x) || !isfinite(placement_hint.y) ||
        !isfinite(placement_hint.w) || !isfinite(placement_hint.h) ||
        placement_hint.w < 0.0f || placement_hint.h < 0.0f) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: invalid placement_hint", fn);
    }
    {
        uint32_t n_raw = lnv_platform_display_count(app->platform), di;
        memset(&gcaps, 0, sizeof(gcaps));
        gcaps.size = (uint32_t)sizeof(gcaps);
        (void)lnv_gpu_device_caps(app->device, &gcaps);
        if (n_raw > 32u) n_raw = 32u;
        for (di = 0u; di < n_raw; ++di) {
            LnvDisplayInfoEx dex = lnv_display_info_ex_default();
            if (lnv_platform_display_info_ex(app->platform, di, &dex) == LNV_OK) {
                displays[disp_count++] = dex;
            }
        }
        /* Preliminary resolution using default borders to obtain initial DIP dimensions for creation. */
        lnv_app_resolve_floating_placement_(placement_hint, oscale, gcaps.max_texture_2d, NULL,
                                            disp_count > 0u ? displays : NULL, disp_count, &pl);
    }

    aux = (LnvWindow *)lnv_alloc(app->allocator, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
    if (aux == NULL) return lnv_context_fail(app->ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(aux, 0, sizeof(*aux));
    aux->app = app;
    aux->is_floating_aux = true;
    aux->owner_window = owner;
    aux->viewport_id = viewport;

    memset(&pd, 0, sizeof(pd));
    pd.size = (uint32_t)sizeof(pd);
    pd.title = (title_utf8 != NULL && title_utf8[0] != '\0') ? title_utf8 : "Floating";
    pd.width = pl.width_dip;
    pd.height = pl.height_dip;
    pd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | (owner->visible ? 0u : LNV_PLATFORM_WINDOW_HIDDEN);
    pd.background = lnv_app_window_bg_(app);
    aux->platform_bg = pd.background;
    r = lnv_platform_window_create(app->platform, &pd, &aux->pw);
    if (r == LNV_OK) {
        LnvPlatformCapsEx caps_ex = lnv_platform_caps_ex_default();
        LnvAppWindowBordersDip_ borders = {32.0f, 0.0f, 0.0f, 0.0f};
        float created_scale = lnv_platform_window_content_scale(aux->pw);
        if (!lnv_platform_window_get_borders_dip_(aux->pw, &borders.top, &borders.left,
                                                  &borders.bottom, &borders.right)) {
            borders.top = 32.0f;
            borders.left = 0.0f;
            borders.bottom = 0.0f;
            borders.right = 0.0f;
        }
        /* Re-resolve using the window's actual outer-frame borders in DIP (KI-403). */
        lnv_app_resolve_floating_placement_(placement_hint, created_scale, gcaps.max_texture_2d, &borders,
                                            disp_count > 0u ? displays : NULL, disp_count, &pl);
        if (lnv_platform_caps_ex(app->platform, &caps_ex) == LNV_OK && caps_ex.window_position) {
            static const LnvAppFloatingApplyOps_ ops = {
                lnv_app_plat_apply_set_pos_,
                lnv_app_plat_apply_get_pos_,
                lnv_app_plat_apply_set_size_
            };
            lnv_app_apply_floating_geometry_(&ops, aux->pw, pl.desktop_x, pl.desktop_y,
                                             pl.width_dip, pl.height_dip, pd.width, pd.height,
                                             created_scale, pl.target_content_scale);
        } else if (pl.width_dip != pd.width || pl.height_dip != pd.height) {
            (void)lnv_platform_window_set_size(aux->pw, pl.width_dip, pl.height_dip);
        }
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        r = lnv_platform_window_native_surface(aux->pw, &sd.surface);
        lnv_platform_window_pixel_size(aux->pw, &pw, &ph);
        if (pw > 16384) pw = 16384;
        if (ph > 16384) ph = 16384;
        sd.width = pw > 0 ? (uint32_t)pw : 1u;
        sd.height = ph > 0 ? (uint32_t)ph : 1u;
        sd.format = owner->color == NULL ? owner->format : LNV_GPU_FORMAT_UNDEFINED;
        sd.present_mode = LNV_GPU_PRESENT_FIFO;
        sd.debug_name = pd.title;
        if (r == LNV_OK && owner->color != NULL && owner->color->want != NULL) {
            r = lnv_app_attach_color_(app, aux, owner->color->want, "create_floating_window");
        }
        if (r == LNV_OK) r = lnv_gpu_swapchain_create(app->device, &sd, &aux->sc);
    }
    if (r != LNV_OK) {
        /* Balance lnv_window_free_'s object_destroyed and preserve Vulkan swapchain retirement order. */
        lnv_context_object_created(app->ctx);
        if (aux->sc != NULL && app->depth != 0) {
            aux->dead = true;
            aux->owner_window = NULL;
            aux->next = app->windows;
            app->windows = aux;
        } else {
            lnv_window_free_(aux);
        }
        return r;
    }

    aux->id = lnv_platform_window_id(aux->pw);
    aux->host_win_id = ++app->next_host_win_id;
    aux->mode = owner->mode;
    aux->format = lnv_gpu_swapchain_format(aux->sc);
    aux->present_mode = LNV_GPU_PRESENT_FIFO;
    aux->visible = owner->visible;
    aux->hidden_with_owner = !owner->visible;
    aux->dirty = owner->visible;
    aux->next = app->windows;
    app->windows = aux;
    lnv_context_object_created(app->ctx);
    owner->dirty = true;
    *out_host_win_id = aux->host_win_id;
    return LNV_OK;
}

static void lnv_app_host_destroy_floating_window_(void *user, uint64_t host_win_id)
{
    LnvWindow *owner = (LnvWindow *)user;
    LnvApp *app;
    LnvWindow *aux;
    if (owner == NULL || owner->app == NULL || host_win_id == 0ull) return;
    app = owner->app;
    aux = lnv_app_find_floating_by_host_id_(app, owner, host_win_id);
    if (aux == NULL) return;
    if (!owner->dead) owner->dirty = true;
    aux->owner_window = NULL;
    aux->visible = false;
    aux->hidden_with_owner = false;
    if (app->depth != 0 || (owner->ui != NULL && lnv_ui_is_in_callback_for_app_(owner->ui))) {
        aux->dead = true;
        if (app->drag != NULL && app->drag->holds_thread) (void)lnv_platform_window_hide(aux->pw);   /* as lnv_app_hide_closed_ */
        return;
    }
    lnv_window_free_(aux);
}

static void lnv_app_host_set_floating_window_title_(void *user, uint64_t host_win_id, const char *title_utf8)
{
    LnvWindow *owner = (LnvWindow *)user;
    LnvWindow *aux;
    if (owner == NULL || owner->app == NULL || host_win_id == 0ull) return;
    aux = lnv_app_find_floating_by_host_id_(owner->app, owner, host_win_id);
    if (aux == NULL || aux->dead || aux->pw == NULL) return;
    (void)lnv_platform_window_set_title(aux->pw, title_utf8 != NULL ? title_utf8 : "");
}

static void lnv_app_hide_owner_floating_(LnvApp *app, LnvWindow *owner)
{
    LnvWindow *aux;
    if (app == NULL || owner == NULL || owner->is_floating_aux) return;
    for (aux = app->windows; aux != NULL; aux = aux->next) {
        if (!aux->dead && aux->is_floating_aux && aux->owner_window == owner) {
            if (aux->visible) {
                lnv_app_retire_swapchain_(app, aux);
                if (lnv_platform_window_hide(aux->pw) == LNV_OK) {
                    aux->visible = false;
                    aux->hidden_with_owner = true;
                } else {
                    aux->dirty = true;
                    LNV_LOG_WARNF(app->ctx, "app",
                                  "window %u: failed to hide floating window %u with owner",
                                  (unsigned)owner->id, (unsigned)aux->id);
                }
            }
        }
    }
}

static void lnv_app_restore_owner_floating_(LnvApp *app, LnvWindow *owner)
{
    LnvWindow *aux;
    if (app == NULL || owner == NULL || owner->is_floating_aux || owner->dead) return;
    for (aux = app->windows; aux != NULL; aux = aux->next) {
        if (!aux->dead && aux->is_floating_aux && aux->owner_window == owner && aux->hidden_with_owner) {
            if (lnv_platform_window_show(aux->pw) == LNV_OK) {
                aux->visible = true;
                aux->hidden_with_owner = false;
                lnv_app_free_(aux);
                aux->dirty = true;
            } else {
                LNV_LOG_WARNF(app->ctx, "app",
                              "window %u: failed to restore floating window %u with owner",
                              (unsigned)owner->id, (unsigned)aux->id);
            }
        }
    }
}

static LnvResult lnv_app_host_open_url_(void *user, const char *url)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return LNV_ERR_INVALID_ARGUMENT;
    return lnv_platform_open_url(w->app->platform, url);
}

static void lnv_app_host_request_frame_(void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    if (w == NULL || w->app == NULL) return;
    lnv_atomic_store_u32(&w->ui_frame_requested, 1u, LNV_ORDER_RELEASE);
    lnv_app_wake(w->app);
}

static LnvWindowHit lnv_app_chrome_hit_test_(void *user, uint32_t window_id, float x_dip, float y_dip)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(window_id);
    if (w == NULL || w->dead || w->ui == NULL) return LNV_WINDOW_HIT_CLIENT;
    return lnv_ui_window_hit_test(w->ui, lnv_vec2(x_dip, y_dip));
}

static void lnv_app_cmd_minimize_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (w != NULL && !w->dead && w->pw != NULL) {
        (void)lnv_platform_window_minimize(w->pw);
    }
}

static void lnv_app_cmd_maximize_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (w != NULL && !w->dead && w->pw != NULL) {
        if (lnv_platform_window_is_maximized(w->pw)) {
            (void)lnv_platform_window_restore(w->pw);
        } else {
            (void)lnv_platform_window_maximize(w->pw);
        }
    }
}

static void lnv_app_cmd_close_(LnvUi *ui, LnvCommand cmd, void *user)
{
    LnvWindow *w = (LnvWindow *)user;
    LnvEvent ev;
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    if (w == NULL || w->dead || w->app == NULL) return;
    /* RFC-0011 §15.2: route through WINDOW_CLOSE_REQUESTED so callbacks.event may veto it. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    ev.window_id = w->id;
    ev.timestamp_ns = lnv_time_now_ns();
    lnv_app_handle_event_(w->app, &ev);
}

/* ==== Per-window frame rate cap (RFC-0033 §2.1 & §3.1) =========================================== */

int64_t lnv_app_frame_cap_period_ns_(float hz)
{
    if (!isfinite(hz) || hz < 1.0f) return 16666667; /* 60 Hz fallback */
    return (int64_t)(1e9 / (double)hz + 0.5);
}

bool lnv_app_frame_cap_validate_(LnvFrameRateCapMode mode, float fps)
{
    if (mode > LNV_FRAME_RATE_CAP_FIXED) return false;
    if (mode == LNV_FRAME_RATE_CAP_FIXED) {
        if (!isfinite(fps) || fps < 1.0f || fps > 1000.0f) return false;
    }
    return true;
}

/* Under FIFO, snap target period to k * refresh_ns when within 1% of an integer multiple (OQ-1 = A).
 * When k == 1, skip deferral and let the FIFO swapchain pace itself without beat-frequency drops. */
static int64_t lnv_app_frame_cap_effective_period_(const LnvAppFrameCapState_ *st, bool fifo_snap,
                                                   bool *out_skip_defer)
{
    int64_t eff = st->period_ns;
    if (out_skip_defer != NULL) *out_skip_defer = false;
    if (!fifo_snap || st->refresh_ns <= 0 || st->period_ns <= 0) return eff;
    {
        double ratio = (double)st->period_ns / (double)st->refresh_ns;
        int64_t k = (int64_t)(ratio + 0.5);
        if (k >= 1 && st->refresh_ns <= INT64_MAX / k) {
            int64_t snapped = k * st->refresh_ns;
            int64_t diff = (st->period_ns >= snapped)
                               ? (st->period_ns - snapped)
                               : (snapped - st->period_ns);
            if (diff <= st->period_ns / 100) {
                if (k == 1 && out_skip_defer != NULL) *out_skip_defer = true;
                return snapped;
            }
        }
    }
    return eff;
}

bool lnv_app_frame_cap_check_(const LnvAppFrameCapState_ *st, bool fifo_snap, int64_t now_ns,
                              int64_t *out_wake_ns, int64_t *out_present_time_ns)
{
    int64_t rns, half_ns, pred, ready_at, target_ns, eff_period;
    bool skip_defer = false;
    if (out_wake_ns != NULL) *out_wake_ns = 0;
    if (st == NULL || st->period_ns <= 0) {
        if (out_present_time_ns != NULL) {
            int64_t fb = (st != NULL && st->refresh_ns > 0) ? st->refresh_ns : 16666667;
            *out_present_time_ns = (now_ns <= INT64_MAX - fb) ? (now_ns + fb) : INT64_MAX;
        }
        return true;
    }
    eff_period = lnv_app_frame_cap_effective_period_(st, fifo_snap, &skip_defer);
    rns = fifo_snap ? ((st->refresh_ns > 0) ? st->refresh_ns : st->period_ns) : 0;
    half_ns = fifo_snap ? (rns / 2) : 0;
    pred = (now_ns <= INT64_MAX - rns) ? (now_ns + rns) : INT64_MAX;
    if (skip_defer || st->next_target_ns <= 0) {
        if (out_present_time_ns != NULL) *out_present_time_ns = pred;
        return true;
    }
    ready_at = (st->next_target_ns > INT64_MIN + half_ns) ? (st->next_target_ns - half_ns) : INT64_MIN;
    if (pred < ready_at) {
        if (out_wake_ns != NULL) {
            int64_t wake = (ready_at > INT64_MIN + rns) ? (ready_at - rns) : INT64_MIN;
            *out_wake_ns = (wake > now_ns) ? wake : (now_ns + 1);
        }
        if (out_present_time_ns != NULL) *out_present_time_ns = st->next_target_ns;
        return false;
    }
    /* Re-anchor if lagging by more than one full period to avoid catch-up burst. */
    target_ns = ((pred - st->next_target_ns) > eff_period) ? pred : st->next_target_ns;
    if (out_present_time_ns != NULL) *out_present_time_ns = target_ns;
    return true;
}

int64_t lnv_app_frame_cap_commit_(LnvAppFrameCapState_ *st, bool fifo_snap, int64_t now_ns)
{
    int64_t rns, pred, target_ns, eff_period;
    bool skip_defer = false;
    if (st == NULL || st->period_ns <= 0) {
        int64_t fb = (st != NULL && st->refresh_ns > 0) ? st->refresh_ns : 16666667;
        return (now_ns <= INT64_MAX - fb) ? (now_ns + fb) : INT64_MAX;
    }
    eff_period = lnv_app_frame_cap_effective_period_(st, fifo_snap, &skip_defer);
    rns = fifo_snap ? ((st->refresh_ns > 0) ? st->refresh_ns : st->period_ns) : 0;
    pred = (now_ns <= INT64_MAX - rns) ? (now_ns + rns) : INT64_MAX;
    if (skip_defer) {
        st->next_target_ns = 0;
        return pred;
    }
    if (st->next_target_ns <= 0 || (pred - st->next_target_ns) > eff_period) {
        target_ns = pred;
    } else {
        target_ns = st->next_target_ns;
    }
    st->next_target_ns = (target_ns <= INT64_MAX - eff_period) ? (target_ns + eff_period) : INT64_MAX;
    return target_ns;
}

int64_t lnv_app_clamp_ui_time_ns_(int64_t *last_ns, int64_t candidate_ns)
{
    int64_t prev = (last_ns != NULL) ? *last_ns : 0;
    int64_t out = (candidate_ns < prev) ? prev : candidate_ns;
    if (last_ns != NULL) *last_ns = out;
    return out;
}

static int64_t lnv_app_query_window_refresh_ns_(LnvApp *app, const LnvWindow *w)
{
    uint32_t did = (w->pw != NULL) ? lnv_platform_window_display_id(w->pw) : 0u;
    if (did != 0u) {
        uint32_t i, count = lnv_platform_display_count(app->platform);
        for (i = 0u; i < count; ++i) {
            LnvDisplayInfoEx ex = lnv_display_info_ex_default();
            if (lnv_platform_display_info_ex(app->platform, i, &ex) == LNV_OK && ex.id == did) {
                if (ex.refresh_rate >= 1.0f) return lnv_app_frame_cap_period_ns_(ex.refresh_rate);
                break;
            }
        }
    }
    return (app->refresh_ns > 0) ? app->refresh_ns : 16666667;
}

static void lnv_app_refresh_window_cap_(LnvApp *app, LnvWindow *w)
{
    if (w->cap_mode == LNV_FRAME_RATE_CAP_NONE) return;
    w->cap.refresh_ns = lnv_app_query_window_refresh_ns_(app, w);
    if (w->cap_mode == LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY) {
        w->cap.period_ns = w->cap.refresh_ns;
    }
}

/* ==== Bounded ordered present feedback queue (RFC-0033 §2.2) ================================== */

void lnv_app_present_queue_clear_(LnvAppPresentQueue_ *q)
{
    if (q == NULL) return;
    q->head = 0u;
    q->count = 0u;
}

int64_t lnv_app_present_idle_cap_ns_(int64_t refresh_period_ns)
{
    int64_t four_r;
    if (refresh_period_ns <= 0) return LNV_APP_PRESENT_MAX_WAIT_NS;
    if (refresh_period_ns > LNV_APP_PRESENT_MAX_WAIT_NS / 4) return LNV_APP_PRESENT_MAX_WAIT_NS;
    four_r = refresh_period_ns * 4;
    return (four_r < LNV_APP_PRESENT_MAX_WAIT_NS) ? four_r : LNV_APP_PRESENT_MAX_WAIT_NS;
}

static void lnv_app_present_fill_info_(const LnvAppPendingPresent_ *e, uint32_t window_id,
                                       bool use_feedback, LnvPresentInfo *out)
{
    memset(out, 0, sizeof(*out));
    out->size = (uint32_t)sizeof(*out);
    out->window_id = window_id;
    out->frame_number = e->frame_number;
    out->t_submit_end_ns = e->t_submit_end_ns;
    out->refresh_period_ns = e->refresh_period_ns;
    if (use_feedback && e->feedback_ready) {
        out->flags = e->flags;
        out->actual_display_ns = e->actual_display_ns;
        if ((out->flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) == 0u || out->actual_display_ns < 0) {
            out->flags &= ~LNV_PRESENT_INFO_DISPLAY_TIME_VALID;
            out->actual_display_ns = -1;
        }
    } else {
        out->flags = 0u;
        out->actual_display_ns = -1;
    }
}

bool lnv_app_present_queue_push_sc_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                    uint64_t frame_number, uint64_t sc_present,
                                    int64_t t_submit_end_ns, int64_t refresh_period_ns,
                                    int64_t wait_refresh_ns, LnvPresentInfo *out_evicted)
{
    bool evicted = false;
    uint32_t tail;
    int64_t wait_cap;
    LnvAppPendingPresent_ *e;
    if (q == NULL) return false;
    if (q->count >= LNV_APP_PRESENT_QUEUE_CAP) {
        /* Drop oldest pending hardware timestamp while emitting an ordered -1 record so
         * the "strictly once per frame in ascending frame_number order" contract holds. */
        if (out_evicted != NULL) {
            lnv_app_present_fill_info_(&q->items[q->head], window_id, false, out_evicted);
        }
        q->head = (q->head + 1u) % LNV_APP_PRESENT_QUEUE_CAP;
        q->count--;
        q->overflow_count++;
        evicted = true;
    }
    tail = (q->head + q->count) % LNV_APP_PRESENT_QUEUE_CAP;
    e = &q->items[tail];
    e->frame_number = frame_number;
    e->sc_present = sc_present;
    e->t_submit_end_ns = t_submit_end_ns;
    e->refresh_period_ns = (refresh_period_ns > 0) ? refresh_period_ns : 0;
    wait_cap = lnv_app_present_idle_cap_ns_((wait_refresh_ns > 0) ? wait_refresh_ns : e->refresh_period_ns);
    e->deadline_ns = (t_submit_end_ns <= INT64_MAX - wait_cap) ? (t_submit_end_ns + wait_cap) : INT64_MAX;
    e->actual_display_ns = -1;
    e->flags = 0u;
    e->feedback_ready = false;
    q->count++;
    return evicted;
}

bool lnv_app_present_queue_push_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                 uint64_t frame_number, int64_t t_submit_end_ns,
                                 int64_t refresh_period_ns, LnvPresentInfo *out_evicted)
{
    return lnv_app_present_queue_push_sc_(q, window_id, frame_number, frame_number,
                                          t_submit_end_ns, refresh_period_ns,
                                          refresh_period_ns, out_evicted);
}

bool lnv_app_present_queue_complete_(LnvAppPresentQueue_ *q, uint64_t frame_number,
                                     int64_t actual_display_ns, uint32_t flags)
{
    uint32_t i;
    if (q == NULL) return false;
    for (i = 0u; i < q->count; ++i) {
        LnvAppPendingPresent_ *e = &q->items[(q->head + i) % LNV_APP_PRESENT_QUEUE_CAP];
        if (e->frame_number == frame_number) {
            e->feedback_ready = true;
            e->flags = flags & (LNV_PRESENT_INFO_DISPLAY_TIME_VALID | LNV_PRESENT_INFO_DROPPED);
            if ((e->flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u && actual_display_ns >= 0) {
                e->actual_display_ns = actual_display_ns;
            } else {
                e->flags &= ~LNV_PRESENT_INFO_DISPLAY_TIME_VALID;
                e->actual_display_ns = -1;
            }
            return true;
        }
    }
    return false;
}

bool lnv_app_present_queue_apply_feedback_(LnvAppPresentQueue_ *q, uint64_t sc_present,
                                           int64_t display_ns, uint32_t gpu_flags)
{
    uint32_t i;
    bool matched = false;
    if (q == NULL || q->count == 0u || sc_present == 0u) return false;
    for (i = 0u; i < q->count; ++i) {
        LnvAppPendingPresent_ *e = &q->items[(q->head + i) % LNV_APP_PRESENT_QUEUE_CAP];
        if (e->sc_present < sc_present) {
            /* RFC-0033 §2.3 rule: feedback for present N guarantees earlier pending presents < N
             * will never receive hardware feedback, so flush them immediately with -1. */
            if (!e->feedback_ready) {
                e->feedback_ready = true;
                e->flags = 0u;
                e->actual_display_ns = -1;
            }
            continue;
        }
        if (e->sc_present == sc_present) {
            uint32_t pf = 0u;
            if ((gpu_flags & LNV_GPU_PRESENT_FEEDBACK_DROPPED) != 0u) {
                pf |= LNV_PRESENT_INFO_DROPPED;
            }
            if ((pf & LNV_PRESENT_INFO_DROPPED) == 0u && display_ns >= 0) {
                pf |= LNV_PRESENT_INFO_DISPLAY_TIME_VALID;
                e->actual_display_ns = display_ns;
            } else {
                e->actual_display_ns = -1;
            }
            e->flags = pf;
            e->feedback_ready = true;
            matched = true;
            break;
        }
        break;
    }
    return matched;
}

/* How long the first one is waited for. As long as others follow it, the display may still speak of it with one of those; after the last one
 * nothing takes longer than that one's own time. */
static int64_t lnv_app_present_queue_patience_(const LnvAppPresentQueue_ *q)
{
    const uint32_t later = q->count - 1u < LNV_APP_PRESENT_LATE_FRAMES ? q->count - 1u : LNV_APP_PRESENT_LATE_FRAMES;
    return q->items[(q->head + later) % LNV_APP_PRESENT_QUEUE_CAP].deadline_ns;
}

bool lnv_app_present_queue_pop_ready_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                      int64_t now_ns, LnvPresentInfo *out_info)
{
    LnvAppPendingPresent_ *e;
    if (q == NULL || q->count == 0u) return false;
    e = &q->items[q->head];
    if (!e->feedback_ready && now_ns < lnv_app_present_queue_patience_(q)) return false;
    if (out_info != NULL) {
        lnv_app_present_fill_info_(e, window_id, e->feedback_ready, out_info);
    }
    q->head = (q->head + 1u) % LNV_APP_PRESENT_QUEUE_CAP;
    q->count--;
    return true;
}

bool lnv_app_present_queue_pop_force_(LnvAppPresentQueue_ *q, uint32_t window_id,
                                      LnvPresentInfo *out_info)
{
    LnvAppPendingPresent_ *e;
    if (q == NULL || q->count == 0u) return false;
    e = &q->items[q->head];
    if (out_info != NULL) {
        lnv_app_present_fill_info_(e, window_id, e->feedback_ready, out_info);
    }
    q->head = (q->head + 1u) % LNV_APP_PRESENT_QUEUE_CAP;
    q->count--;
    return true;
}

int64_t lnv_app_present_queue_earliest_deadline_(const LnvAppPresentQueue_ *q, int64_t now_ns)
{
    const LnvAppPendingPresent_ *e;
    if (q == NULL || q->count == 0u) return INT64_MAX;
    e = &q->items[q->head];
    if (e->feedback_ready) return now_ns;
    return lnv_app_present_queue_patience_(q);
}

static void lnv_app_deliver_present_info_(LnvApp *app, LnvWindow *w, const LnvPresentInfo *info)
{
    LnvPresentCallback cb;
    void *cb_user;
    if (app == NULL || w == NULL || w->dead || w->present_cb == NULL || info == NULL) return;
    cb = w->present_cb;
    cb_user = w->present_cb_user;
    app->depth++;
    cb(info, cb_user);
    app->depth--;
}

static void lnv_app_poll_present_feedback_(LnvApp *app, LnvWindow *w, int64_t now_ns, bool flush_all)
{
    LnvPresentInfo info;
    if (app == NULL || w == NULL || w->dead || !lnv_app_listens_(w)) return;
    if (w->present_q.count == 0u && !w->stuck_slow) return;
    if (w->present_feedback_active && w->sc != NULL) {
        LnvGpuPresentFeedback fb[64];
        uint32_t i, n = g_app_present_hooks_for_test_.poll_feedback != NULL
                            ? g_app_present_hooks_for_test_.poll_feedback(w->sc, fb, 64u)
                            : lnv_gpu_swapchain_poll_present_feedback(w->sc, fb, 64u);
        for (i = 0u; i < n; ++i) {
            if (w->stuck_slow && (fb[i].flags & LNV_GPU_PRESENT_FEEDBACK_DROPPED) == 0u && fb[i].display_ns >= 0) lnv_app_free_(w);
            (void)lnv_app_present_queue_apply_feedback_(&w->present_q, fb[i].present,
                                                        fb[i].display_ns, fb[i].flags);
        }
    }
    while (!w->dead) {
        bool ok = flush_all ? lnv_app_present_queue_pop_force_(&w->present_q, w->id, &info)
                            : lnv_app_present_queue_pop_ready_(&w->present_q, w->id, now_ns, &info);
        if (!ok) break;
        lnv_app_deliver_present_info_(app, w, &info);
        if (w->dead || !w->back_again || flush_all) continue;
        if ((info.flags & LNV_PRESENT_INFO_DISPLAY_TIME_VALID) != 0u) {
            lnv_app_seen_again_(w);
        } else if (info.frame_number == w->frame_number && !lnv_app_has_frame_(w, now_ns)) {   /* nothing else comes after it */
            if ((info.flags & LNV_PRESENT_INFO_DROPPED) != 0u) w->dirty = true;
            lnv_app_seen_again_(w);
        }
    }
}

/* The refresh period of the main display (09 §4 needs a period). 60 Hz when unknown. */
static void lnv_app_update_refresh_(LnvApp *app)
{
    LnvDisplayInfo info;
    app->refresh_ns = 16666667;
    if (lnv_platform_display_count(app->platform) > 0 && lnv_platform_display_info(app->platform, 0, &info) == LNV_OK &&
        info.refresh_rate >= 1.0f) {
        app->refresh_ns = (int64_t)(1e9 / (double)info.refresh_rate + 0.5);
    }
}

/* ==== Events ==================================================================================== */

static bool lnv_app_menu_role_is_focus_scoped_(LnvAppMenuRole role)
{
    return role == LNV_APP_MENU_ROLE_UNDO ||
           role == LNV_APP_MENU_ROLE_REDO ||
           role == LNV_APP_MENU_ROLE_CUT ||
           role == LNV_APP_MENU_ROLE_COPY ||
           role == LNV_APP_MENU_ROLE_PASTE ||
           role == LNV_APP_MENU_ROLE_SELECT_ALL ||
           role == LNV_APP_MENU_ROLE_CLOSE_WINDOW;
}

static void lnv_app_sync_ui_focus_version_(LnvWindow *w)
{
    LnvWindow *owner;
    uint64_t cur_gen;
    if (w == NULL || w->dead) return;
    owner = w->is_floating_aux ? w->owner_window : w;
    if (owner == NULL || owner->dead || owner->ui == NULL) return;
    cur_gen = lnv_ui_focus_edit_version_for_app_(owner->ui);
    if (cur_gen != w->last_ui_focus_gen) {
        w->last_ui_focus_gen = cur_gen;
        w->focus_edit_version++;
        if (w->pw != NULL) lnv_platform_window_bump_focus_edit_gen_(w->pw);
    }
}

static void lnv_app_route_app_menu_(LnvApp *app, const LnvEvent *ev)
{
    LnvAppMenuRole role = ev->u.app_menu.role;
    uint32_t target_wid = ev->u.app_menu.target_window_id;
    LnvWindow *tw;
    uint64_t ev_gen = 0ull;
    if (role == LNV_APP_MENU_ROLE_QUIT) {
        if (!lnv_app_menu_bridge_on_activated_(app, ev)) lnv_app_set_quit_(app);
        return;
    }
    if (!lnv_app_menu_role_is_focus_scoped_(role)) {
        (void)lnv_app_menu_bridge_on_activated_(app, ev);
        return;
    }
    if (target_wid == 0u || app->focused_window_id != target_wid) return;
    tw = lnv_app_find_(app, target_wid);
    if (tw == NULL || tw->pw == NULL) return;
    lnv_app_sync_ui_focus_version_(tw);
    if (!lnv_platform_last_app_menu_focus_gen_(app->platform, &ev_gen) ||
        ev_gen == 0ull || ev_gen != lnv_platform_window_focus_edit_gen_(tw->pw)) {
        return; /* stale focus/edit target generation: drop safely (RFC-0026 §7.1) */
    }
    if (role == LNV_APP_MENU_ROLE_CLOSE_WINDOW) {
        LnvEvent syn;
        if (lnv_app_menu_bridge_on_activated_(app, ev)) return;
        memset(&syn, 0, sizeof(syn));
        syn.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
        syn.window_id = target_wid;
        syn.timestamp_ns = ev->timestamp_ns != 0 ? ev->timestamp_ns : lnv_time_now_ns();
        lnv_app_handle_event_(app, &syn);
        return;
    }
    {
        LnvWindow *owner = tw->is_floating_aux ? tw->owner_window : tw;
        LnvViewportId viewport = tw->is_floating_aux ? tw->viewport_id : LNV_VIEWPORT_MAIN;
        LnvUi *cmd_ui = NULL;
        LnvCommand cmd = {0u};
        LnvEvent syn;
        LnvKeyMods primary =
#if defined(__APPLE__)
            LNV_MOD_SUPER;
#else
            LNV_MOD_CTRL;
#endif
        if (owner == NULL || owner->dead || owner->ui == NULL) return;
        if (lnv_app_menu_bridge_find_command_(app, ev, &cmd_ui, &cmd) && cmd_ui == owner->ui) {
            /* Not as a key: the command may have another shortcut or none, and the key may belong to another command. */
            (void)lnv_ui_push_edit_role_for_app_(owner->ui, viewport, ev, cmd);
            return;
        }
        memset(&syn, 0, sizeof(syn));
        syn.type = LNV_EVENT_KEY_DOWN;
        syn.window_id = target_wid;
        syn.timestamp_ns = ev->timestamp_ns != 0 ? ev->timestamp_ns : lnv_time_now_ns();
        syn.u.key.mods = primary;
        switch (role) {
        case LNV_APP_MENU_ROLE_UNDO: syn.u.key.key = (LnvKey)'z'; break;
        case LNV_APP_MENU_ROLE_REDO: syn.u.key.key = (LnvKey)'z'; syn.u.key.mods |= LNV_MOD_SHIFT; break;
        case LNV_APP_MENU_ROLE_CUT: syn.u.key.key = (LnvKey)'x'; break;
        case LNV_APP_MENU_ROLE_COPY: syn.u.key.key = (LnvKey)'c'; break;
        case LNV_APP_MENU_ROLE_PASTE: syn.u.key.key = (LnvKey)'v'; break;
        case LNV_APP_MENU_ROLE_SELECT_ALL: syn.u.key.key = (LnvKey)'a'; break;
        default: return;
        }
        (void)lnv_ui_push_native_event_viewport_for_app_(owner->ui, viewport, &syn);
        lnv_app_sync_ui_focus_version_(tw);
    }
}

static void lnv_app_audio_event_(LnvApp *app, const LnvEvent *ev)
{
    const bool lost = ev->type == LNV_EVENT_AUDIO_ROUTE_CHANGED;
    bool suspend, go_on;
    if (lost && ev->u.audio_route.reason != LNV_AUDIO_ROUTE_OLD_DEVICE_UNAVAILABLE) return;
    suspend = lost || ev->u.audio_interruption.phase == LNV_AUDIO_INTERRUPTION_BEGAN;
    go_on = !suspend && app->audio_held && ev->u.audio_interruption.should_resume;
    app->audio_held = suspend && !lost;            /* without the headphones, the end of a call does not begin it again */
    if (app->audio_fn == NULL || (app->prefs_flags & LNV_APP_PREFS_NO_AUTO_AUDIO_INTERRUPT) != 0u) return;
    if (!suspend && !go_on) return;
    app->depth++;
    app->audio_fn(app->audio_user, suspend);
    app->depth--;
}

static void lnv_app_timer_(LnvApp *app, int64_t now_ns)
{
    if (app->timer_fn == NULL || now_ns < app->timer_next_ns) return;
    app->timer_next_ns += app->timer_every_ns;
    if (app->timer_next_ns <= now_ns) app->timer_next_ns = now_ns + app->timer_every_ns;
    app->timer_fn(app, now_ns, app->timer_user);
}

static void lnv_app_handle_event_(LnvApp *app, const LnvEvent *ev)
{
    LnvWindow *w = lnv_app_find_(app, ev->window_id);
    bool handled = false;
    if (ev->type == LNV_EVENT_DRAG_OUT_COMPLETE && app->drag != NULL && app->drag->finished(app, &ev->u.drag_out)) return;
#if defined(LNV_APP_HAS_READER_)
    if (ev->type == LNV_EVENT_DID_ENTER_BACKGROUND || ev->type == LNV_EVENT_LOW_MEMORY) {
        LnvWindow *it;
        for (it = app->windows; it != NULL; it = it->next) lnv_a11y_bridge_rest_(it->reader);
    }
#endif
    if (w != NULL) {
        switch (ev->type) {
        case LNV_EVENT_WINDOW_SHOWN:
            w->visible = true;
            lnv_app_free_(w);
            w->dirty = true;
            if (w->is_floating_aux) {
                w->hidden_with_owner = false;
            } else {
                lnv_app_restore_owner_floating_(app, w);
            }
            break;
        case LNV_EVENT_WINDOW_HIDDEN:
            w->visible = false;
            lnv_app_out_of_view_(w);
            if (!w->is_floating_aux) {
                lnv_app_hide_owner_floating_(app, w);
            }
            break;
        case LNV_EVENT_WINDOW_MINIMIZED:
            w->minimized = true;
            lnv_app_out_of_view_(w);
            if (app->device != NULL && !app->lost) (void)lnv_gpu_wait_idle(app->device); /* what has been let go is gone now: no frame comes */
            break;
        case LNV_EVENT_WINDOW_RESTORED:
        case LNV_EVENT_WINDOW_MAXIMIZED:
            w->minimized = false;
            lnv_app_free_(w);
            w->dirty = true;
            break;
        case LNV_EVENT_WINDOW_MOVED:
            if (w->cap_mode != LNV_FRAME_RATE_CAP_NONE) lnv_app_refresh_window_cap_(app, w);
            lnv_app_tell_place_(app, w);
            break;
        case LNV_EVENT_WINDOW_EXPOSED:
        case LNV_EVENT_WINDOW_RESIZED:
        case LNV_EVENT_WINDOW_SCALE_CHANGED:
            if (w->cap_mode != LNV_FRAME_RATE_CAP_NONE) lnv_app_refresh_window_cap_(app, w);
            /* fall through */
        case LNV_EVENT_WINDOW_ENTER_FULLSCREEN:
        case LNV_EVENT_WINDOW_LEAVE_FULLSCREEN:
#if defined(__APPLE__) && TARGET_OS_OSX
            if (ev->type == LNV_EVENT_WINDOW_ENTER_FULLSCREEN || ev->type == LNV_EVENT_WINDOW_LEAVE_FULLSCREEN) {
                w->full_screen = ev->type == LNV_EVENT_WINDOW_ENTER_FULLSCREEN;
            }
#endif
            lnv_app_free_(w);
            w->dirty = true;
            if (w->is_floating_aux && w->owner_window != NULL && !w->owner_window->dead) {
                w->owner_window->dirty = true;
            }
            break;
        case LNV_EVENT_WINDOW_FOCUS_GAINED:
            app->focused_window_id = w->id;
            if (w->back) {
                w->back = false;
                if (w->visible && !w->surface_lost) {
                    w->dirty = w->back_again = true;
                    lnv_app_free_(w);
                    lnv_app_sync_present_feedback_(w);
                }
            }
            w->focus_edit_version++;
            if (w->pw != NULL) lnv_platform_window_bump_focus_edit_gen_(w->pw);
            lnv_app_menu_bridge_on_window_focus_(app, w);
            break;
        case LNV_EVENT_WINDOW_FOCUS_LOST:
            if (app->focused_window_id == w->id) app->focused_window_id = 0u;
            w->focus_edit_version++;
            if (w->pw != NULL) lnv_platform_window_bump_focus_edit_gen_(w->pw);
            break;
        case LNV_EVENT_SURFACE_CREATED:
            w->surface_lost = false;
            lnv_app_free_(w);
            w->dirty = true;
            break;
        case LNV_EVENT_SURFACE_DESTROYED:
            lnv_app_retire_swapchain_(app, w);
            w->surface_lost = true;
            w->blocked = true;
            w->dirty = false;
            break;
        case LNV_EVENT_WINDOW_DISPLAY_COLOR_CHANGED:
            if (w->color == NULL) break;
            w->color->stale = true;
            w->dirty = true;
            break;
        case LNV_EVENT_INSETS_CHANGED:
            lnv_app_sync_window_insets_(w);
            w->dirty = true;
            break;
        default: break;
        }
    } else if (ev->type == LNV_EVENT_SURFACE_DESTROYED) {
        /* Window may already be marked dead inside a callback while its swapchain awaits reap. */
        LnvWindow *dead_w = lnv_app_find_any_(app, ev->window_id);
        if (dead_w != NULL) {
            lnv_app_retire_swapchain_(app, dead_w);
            dead_w->surface_lost = true;
            dead_w->blocked = true;
            dead_w->dirty = false;
        }
    }
    if (ev->type == LNV_EVENT_BACK_REQUESTED) {
        LnvWindow *bw = (ev->window_id != 0u) ? lnv_app_find_(app, ev->window_id) : NULL;
        LnvBackPhase ph = ev->u.back.phase;
        if (bw == NULL || bw->is_floating_aux) {
            LnvWindow *it;
            for (it = app->windows; it != NULL; it = it->next) {
                if (!it->dead && !it->is_floating_aux) {
                    bw = it;
                    break;
                }
            }
        }
        /* Lock gesture ownership at gesture start (or standalone COMMIT; RFC-0025 §6). */
        if (ph == LNV_BACK_PREDICTIVE_START || (ph == LNV_BACK_COMMIT && app->back_owner == 0u)) {
            bool ui_has_overlay = (bw != NULL && bw->ui != NULL && lnv_ui_has_open_popup_for_app_(bw->ui));
            app->back_owner = ui_has_overlay ? 1u : 2u;
        }
        if (app->back_owner == 1u) {
            if (ph == LNV_BACK_COMMIT) {
                if (bw != NULL && bw->ui != NULL) {
                    (void)lnv_ui_close_top_popup_for_app_(bw->ui);
                    bw->dirty = true;
                }
                app->back_owner = 0u;
                lnv_app_sync_back_intercept_(app);
            } else if (ph == LNV_BACK_PREDICTIVE_CANCEL) {
                app->back_owner = 0u;
            }
            return; /* UI owns the full gesture; app receives zero phases */
        }
        if (app->back_owner == 2u) {
            if (app->cb.event != NULL) {
                app->depth++;
                handled = app->cb.event(app->cb.user, app, ev);
                app->depth--;
            }
            if (ph == LNV_BACK_COMMIT) {
                app->back_owner = 0u;
                if (!handled) {
                    LnvWindow *bw_after = (ev->window_id != 0u) ? lnv_app_find_(app, ev->window_id) : NULL;
                    if (bw_after == NULL || bw_after->is_floating_aux) {
                        LnvWindow *it;
                        for (it = app->windows; it != NULL; it = it->next) {
                            if (!it->dead && !it->is_floating_aux) {
                                bw_after = it;
                                break;
                            }
                        }
                    }
                    if (bw_after != NULL && bw_after->pw != NULL) {
                        (void)lnv_platform_window_minimize(bw_after->pw);
                    }
                }
                lnv_app_sync_back_intercept_(app);
            } else if (ph == LNV_BACK_PREDICTIVE_CANCEL) {
                app->back_owner = 0u;
            }
            return;
        }
        return;
    }
    if (ev->type == LNV_EVENT_WILL_ENTER_BACKGROUND) {
        const LnvWindow *it;
        app->backgrounded = true;
        for (it = app->windows; it != NULL; it = it->next) {
            if (!it->dead) lnv_app_out_of_view_(it);
        }
        if (app->device != NULL && !app->lost) {
            (void)lnv_gpu_wait_idle(app->device);
#if defined(__ANDROID__)
            lnv_app_pipelines_keep_(&app->pipelines);      /* the program may end without another word */
#endif
        }
    } else if (ev->type == LNV_EVENT_DID_ENTER_FOREGROUND) {
        LnvWindow *it;
        app->backgrounded = false;
        for (it = app->windows; it != NULL; it = it->next) {
            if (it->dead || !it->visible || it->surface_lost) continue;
            it->dirty = it->back = it->back_again = true;
            lnv_app_free_(it);                         /* what kept it from drawing was on the way out */
            lnv_app_sync_present_feedback_(it);
        }
    }
    if (ev->type == LNV_EVENT_DISPLAYS_CHANGED) {
        LnvWindow *it;
        lnv_app_update_refresh_(app);
        for (it = app->windows; it != NULL; it = it->next) {
            if (!it->dead && it->cap_mode != LNV_FRAME_RATE_CAP_NONE) lnv_app_refresh_window_cap_(app, it);
        }
    }
    if (ev->type == LNV_EVENT_THEME_CHANGED && app->user_theme == NULL && app->render2d != NULL) {
        if (lnv_app_refresh_sys_theme_(app) == LNV_OK) {
            (void)lnv_app_apply_theme_to_windows_(app);
        }
    }
    if (ev->type == LNV_EVENT_SYSTEM_PREFS_CHANGED) {
        if (app->user_theme == NULL && app->render2d != NULL) {
            if (lnv_app_refresh_sys_theme_(app) == LNV_OK) {
                (void)lnv_app_apply_theme_to_windows_(app);
            }
        } else {
            lnv_app_refresh_sys_prefs_(app);
        }
        {
            LnvWindow *it;
            for (it = app->windows; it != NULL; it = it->next) {
                lnv_app_apply_reduced_motion_to_window_(app, it);
                lnv_app_apply_reduced_transparency_to_window_(app, it);
                lnv_app_apply_font_scale_to_window_(app, it);
            }
        }
    }
    if (ev->type == LNV_EVENT_LOCALE_CHANGED && (app->prefs_flags & LNV_APP_PREFS_FOLLOW_SYSTEM_RTL) != 0u) {
        LnvLocaleTextDirection dir = lnv_platform_default_text_direction(app->platform);
        LnvWindow *it;
        for (it = app->windows; it != NULL; it = it->next) {
            lnv_app_apply_direction_to_window_(it, dir);
        }
    }
    if (ev->type == LNV_EVENT_LOCALE_CHANGED && app->apply_date_style != NULL) {
        (void)app->apply_date_style(app, app->date_language, NULL);   /* fails: the windows keep what they have; it is in the log */
    }
    if (app->cb.event != NULL) {
        app->depth++;
        handled = app->cb.event(app->cb.user, app, ev);
        app->depth--;
    }
    if (ev->type == LNV_EVENT_TERMINATING) {
        /* Session end is non-cancellable (event.h); quitting unblocks Android onDestroy pthread_join (KI-1110). */
        lnv_app_set_quit_(app);
    }
    if (handled) {
        lnv_app_maybe_ack_sync_(app, ev->window_id, ev->type);
        return;
    }
    if (ev->type == LNV_EVENT_APP_MENU_ACTIVATED) {
        lnv_app_route_app_menu_(app, ev);
        return;
    }
    if (ev->type == LNV_EVENT_AUDIO_INTERRUPTION || ev->type == LNV_EVENT_AUDIO_ROUTE_CHANGED) {
        lnv_app_audio_event_(app, ev);
        return;
    }
    /* Forward unhandled events to window UI (floating aux windows route to owner->ui + viewport_id;
     * window_id == 0 broadcasts to all UI windows, RFC-0011 §15.1 & RFC-0023 §2.7.1). */
    if (ev->window_id != 0u) {
        w = lnv_app_find_(app, ev->window_id);
        if (w != NULL) {
            if (w->is_floating_aux) {
                if (w->owner_window != NULL && !w->owner_window->dead && w->owner_window->ui != NULL) {
                    (void)lnv_ui_push_native_event_viewport_for_app_(w->owner_window->ui, w->viewport_id, ev);
                    lnv_app_sync_ui_focus_version_(w);
                    if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) {
                        w->dirty = true;
                        w->owner_window->dirty = true;
                        return; /* DockSpace handles secondary viewport close (re-dock & destroy aux) */
                    }
                }
            } else if (w->ui != NULL) {
                (void)lnv_ui_push_native_event_viewport_for_app_(w->ui, LNV_VIEWPORT_MAIN, ev);
                lnv_app_sync_ui_focus_version_(w);
            }
        }
    } else {
        LnvWindow *it;
        for (it = app->windows; it != NULL; it = it->next) {
            if (!it->dead && !it->is_floating_aux && it->ui != NULL) {
                (void)lnv_ui_push_native_event_viewport_for_app_(it->ui, LNV_VIEWPORT_MAIN, ev);
            }
        }
    }
    if (ev->type == LNV_EVENT_QUIT_REQUESTED) {
        lnv_app_set_quit_(app);
    } else if (ev->type == LNV_EVENT_WINDOW_CLOSE_REQUESTED) {
        LnvWindow *it;
        bool any = false;
        w = lnv_app_find_(app, ev->window_id);   /* the callback may have destroyed it */
        if (w != NULL && !w->is_floating_aux) {
            lnv_app_retire_swapchain_(app, w);
            if (lnv_platform_window_hide(w->pw) == LNV_OK) {
                w->visible = false;
                lnv_app_hide_owner_floating_(app, w);
            } else {
                w->dirty = true;
                LNV_LOG_WARNF(app->ctx, "app",
                              "window %u: failed to hide window on close request",
                              (unsigned)w->id);
            }
        }
        for (it = app->windows; it != NULL; it = it->next) {
            any = any || (!it->dead && !it->is_floating_aux && it->visible);
        }
        if (!any) lnv_app_set_quit_(app);
    }
    lnv_app_maybe_ack_sync_(app, ev->window_id, ev->type);
}

void lnv_app_dispatch_event_for_test_(LnvApp *app, const LnvEvent *ev)
{
    lnv_app_handle_event_(app, ev);
}

/* App's own events (device loss) go to the event callback only. */
static void lnv_app_post_(LnvApp *app, LnvEventType type)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.timestamp_ns = lnv_time_now_ns();
    lnv_app_handle_event_(app, &ev);
}

static void lnv_app_drain_events_(LnvApp *app)
{
    LnvEvent ev;
#if defined(LNV_APP_HAS_READER_)
    if (app->reader_back) {
        app->reader_back = false;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_BACK_REQUESTED;
        ev.timestamp_ns = lnv_time_now_ns();
        ev.u.back.phase = LNV_BACK_COMMIT;
        lnv_app_handle_event_(app, &ev);
    }
#endif
    while (lnv_platform_poll_event(app->platform, &ev)) lnv_app_handle_event_(app, &ev);
    lnv_app_flush_deferred_retires_(app);
}

/* ==== Device loss (RFC-0001) ===================================================================== */

/* Called when a GPU call reported loss, and on every iteration while it lasts. */
static void lnv_app_recover_(LnvApp *app)
{
    LnvResult r;
    LnvWindow *w;
    if (!app->lost) {
        app->lost = true;
        app->next_recovery_ns = 0;
        LNV_LOG_WARNF(app->ctx, "app", "GPU device lost; recovering");
        lnv_app_post_(app, LNV_EVENT_GPU_DEVICE_LOST);   /* owners destroy imported textures here */
    }
    if (lnv_time_now_ns() < app->next_recovery_ns) return;
    r = lnv_gpu_device_recover(app->device);
    if (r == LNV_OK) {
        app->lost = false;
        app->counters.device_recoveries++;
        for (w = app->windows; w != NULL; w = w->next) {
            w->dirty = true;
            lnv_app_free_(w);
            if (w->color != NULL) w->color->stale = w->color->renewed = true;
            if (!w->dead) {
                if (w->ui != NULL) lnv_ui_invalidate(w->ui);
                /* Sync feedback state after recovery: covers callbacks registered during device loss
                 * and recovery-time re-enable failures where recovery.c cleared sc->feedback_enabled. */
                w->present_feedback_active = false;
                lnv_app_sync_present_feedback_(w);
            }
        }
        LNV_LOG_INFOF(app->ctx, "app", "GPU device recovered (generation %llu)",
                      (unsigned long long)lnv_gpu_device_generation(app->device));
        lnv_app_post_(app, LNV_EVENT_GPU_DEVICE_RESTORED);
    } else if (r == LNV_ERR_NOT_IMPLEMENTED || r == LNV_ERR_UNSUPPORTED) {
        app->fatal = lnv_context_fail(app->ctx, LNV_ERR_DEVICE_LOST,
                                      "lnv_app: the GPU device was lost and the %s backend cannot recover (%s)",
                                      lnv_gpu_backend_name(lnv_gpu_device_backend(app->device)), lnv_result_name(r));
    } else {
        app->next_recovery_ns = lnv_time_now_ns() + LNV_APP_RETRY_NS;   /* the driver may still be resetting */
    }
}

/* ==== Rendering ================================================================================== */

static void lnv_app_record_stats_(LnvApp *app, const LnvFrameStats *st, uint64_t gpu_frame)
{
    if (app->stats_cap == 0) return;
    app->stats[app->stats_head] = *st;
    app->stats_gpu_frame[app->stats_head] = app->timing_enabled ? gpu_frame : 0u;
    app->stats_head = (app->stats_head + 1u) % app->stats_cap;
    if (app->stats_count < app->stats_cap) app->stats_count++;
}

/* Fill gpu_time_ns for frames that completed before the latest begin_frame (RFC-0005). */
static void lnv_app_collect_gpu_times_(LnvApp *app)
{
    uint32_t i;
    if (!app->timing_enabled || app->stats_count == 0 || app->stats_cap == 0) return;
    for (i = 0; i < app->stats_count; ++i) {
        uint32_t idx = (app->stats_head + app->stats_cap - 1u - i) % app->stats_cap;
        uint64_t gf = app->stats_gpu_frame[idx];
        LnvGpuFrameTiming ft;
        LnvResult r;
        if (gf == 0u) break;
        r = lnv_gpu_frame_timing(app->device, gf, &ft, NULL, 0);
        if (r == LNV_OK) {
            app->stats[idx].gpu_time_ns = ft.gpu_ns > (uint64_t)INT64_MAX ? INT64_MAX : (int64_t)ft.gpu_ns;
            app->stats_gpu_frame[idx] = 0u;
        } else if (r != LNV_ERR_BUSY) {
            app->stats_gpu_frame[idx] = 0u;
        }
    }
}

/* The window and its floating ones are to be drawn. */
static void lnv_app_ui_dirty_(LnvApp *app, LnvWindow *owner)
{
    LnvWindow *aux;
    if (!owner->dead && owner->visible && !owner->minimized) owner->dirty = true;
    for (aux = app->windows; aux != NULL; aux = aux->next) {
        if (!aux->dead && aux->is_floating_aux && aux->owner_window == owner && aux->visible && !aux->minimized) aux->dirty = true;
    }
}

/* Sync per-window DIP size & content scale for every live floating aux viewport of `owner`,
 * then run lnv_ui_begin_frame + lnv_ui_update ONCE outside any GPU frame (RFC-0023 §2.7.1). */
static void lnv_app_update_ui_(LnvApp *app, LnvWindow *owner, int64_t present_time_ns)
{
    int32_t pw = 0, ph = 0, dw = 0, dh = 0;
    float scale;
    LnvUiFrameInfo ufi;
    LnvWindow *aux;
    LnvResult r;
    if (owner == NULL || owner->dead || owner->ui == NULL) return;

    {
        for (aux = app->windows; aux != NULL; aux = aux->next) {
            int32_t apw = 0, aph = 0, adw = 0, adh = 0;
            float ascale;
            LnvUiViewportMetrics vm;
            if (aux->dead || !aux->is_floating_aux || aux->owner_window != owner || aux->pw == NULL) continue;
            lnv_platform_window_pixel_size(aux->pw, &apw, &aph);
            ascale = lnv_platform_window_content_scale(aux->pw);
            if (ascale <= 0.0f) ascale = 1.0f;
            lnv_platform_window_size(aux->pw, &adw, &adh);
            if (adw <= 0 && apw > 0) adw = (int32_t)((float)apw / ascale + 0.5f);
            if (adh <= 0 && aph > 0) adh = (int32_t)((float)aph / ascale + 0.5f);
            vm = lnv_ui_viewport_metrics_default();
            vm.width = adw > 0 ? (float)adw : 0.0f;
            vm.height = adh > 0 ? (float)adh : 0.0f;
            vm.content_scale = ascale;
            (void)lnv_ui_set_viewport_metrics(owner->ui, aux->viewport_id, &vm);
            lnv_app_tell_place_(app, aux);
        }
    }

    lnv_app_tell_place_(app, owner);
    lnv_platform_window_pixel_size(owner->pw, &pw, &ph);
    scale = lnv_platform_window_content_scale(owner->pw);
    if (scale <= 0.0f) scale = 1.0f;
    lnv_platform_window_size(owner->pw, &dw, &dh);
    if (dw <= 0 && pw > 0) dw = (int32_t)((float)pw / scale + 0.5f);
    if (dh <= 0 && ph > 0) dh = (int32_t)((float)ph / scale + 0.5f);

    /* Taken, not only cleared: what a thread has written before it asked is seen from here on. */
    (void)lnv_atomic_exchange_u32(&owner->ui_frame_requested, 0u, LNV_ORDER_ACQ_REL);
    memset(&ufi, 0, sizeof(ufi));
    ufi.size = (uint32_t)sizeof(ufi);
    ufi.width = dw > 0 ? (float)dw : 0.0f;
    ufi.height = dh > 0 ? (float)dh : 0.0f;
    ufi.content_scale = scale;
    ufi.time_ns = lnv_app_clamp_ui_time_ns_(&owner->last_ui_time_ns, present_time_ns);
    app->depth++;
    lnv_app_menu_bridge_bind_new_bars_(app, owner);   /* or a new MenuBar would be empty for a frame */
#if defined(LNV_APP_HAS_READER_)
    lnv_a11y_bridge_hold_(owner->reader);
#endif
    r = lnv_ui_begin_frame(owner->ui, &ufi);
    if (r == LNV_OK) r = lnv_ui_update(owner->ui);
#if defined(LNV_APP_HAS_READER_)
    lnv_a11y_bridge_update_(owner->reader, ufi.time_ns, scale);
#endif
    app->depth--;
    if (r != LNV_OK) {
        if (!owner->ui_error_logged) {
            LNV_LOG_ERRORF(app->ctx, "app", "UI update failed on window %u (%s); backing off",
                           (unsigned)owner->id, lnv_result_name(r));
            owner->ui_error_logged = true;
        }
        owner->ui_retry_ns = lnv_time_now_ns() + LNV_APP_RETRY_NS;
        /* A text that never gets its memory must not keep the rest of the window from being drawn. The tree can always be. */
        owner->ui_draw_old = r == LNV_ERR_OUT_OF_MEMORY;
        if (owner->ui_draw_old) lnv_app_ui_dirty_(app, owner);
        return;
    }
    owner->ui_retry_ns = 0;
    owner->ui_draw_old = false;
    owner->ui_error_logged = false;
    if (app->drag != NULL && app->drag->image.ui == owner->ui) app->drag->tidy_image(&app->drag->image, false);
    lnv_app_sync_back_intercept_(app);
    lnv_app_sync_ui_focus_version_(owner);
    lnv_app_ui_dirty_(app, owner);
}

/* One GPU frame for one window. Returns the first error (LNV_ERR_DEVICE_LOST among them). */
static LnvResult lnv_app_render_(LnvApp *app, LnvWindow *w, bool live, int64_t t_wait_end, int64_t t_input,
                                 int64_t present_time_override)
{
    int32_t pw = 0, ph = 0;
    float scale;
    int64_t present_time_ns = (present_time_override > 0) ? present_time_override : (t_wait_end + app->refresh_ns);   /* 09 §4, third source; see RFC-0003 & RFC-0033 */
    LnvGpuTexture target;
    LnvGpuCommandBuffer *cmd = NULL;
    LnvGpuFrameInfo finfo;
    LnvAppFrame fr;
    LnvFrameStats st;
    LnvUi *draw_ui = NULL;
    LnvViewportId draw_vp = LNV_VIEWPORT_MAIN;
    LnvAppColorWindow_ cw;
    LnvGpuTexture screen;
    LnvResult r, r2;
    bool acquired = false, again = false, recorded = false, wide = false;
    int64_t t_acquire;
    if (w->dead || !w->visible || w->minimized || w->surface_lost || app->backgrounded) {
        w->dirty = false;
        return LNV_OK;
    }
    lnv_platform_window_pixel_size(w->pw, &pw, &ph);
    if (pw <= 0 || ph <= 0) {
        w->blocked = true;
        return LNV_OK;
    }
    scale = lnv_platform_window_content_scale(w->pw);
    if (scale <= 0.0f) scale = 1.0f;

    if (w->is_floating_aux) {
        if (w->owner_window == NULL || w->owner_window->dead || w->owner_window->ui == NULL) {
            w->dirty = false;
            return LNV_OK;
        }
        if (w->owner_window->ui_retry_ns > 0 && !w->owner_window->ui_draw_old) return LNV_OK;
        draw_ui = w->owner_window->ui;
        draw_vp = w->viewport_id;
    } else if (w->ui != NULL) {
        if (w->ui_retry_ns > 0 && !w->ui_draw_old) return LNV_OK;
        draw_ui = w->ui;
        draw_vp = LNV_VIEWPORT_MAIN;
    }
    if (draw_ui != NULL) lnv_app_sync_platform_bg_(app, w);
    lnv_app_sync_material_(app, w);

    if (w->sc == NULL) {
        r = lnv_app_ensure_swapchain_(app, w, pw, ph);
        if (r != LNV_OK) {
            if (r != LNV_ERR_DEVICE_LOST) w->blocked = true;
            return r;
        }
    } else {
        r = lnv_gpu_swapchain_resize(w->sc, (uint32_t)pw, (uint32_t)ph);   /* no-op when unchanged */
        if (r != LNV_OK) {
            if (r != LNV_ERR_DEVICE_LOST && r != LNV_ERR_BUSY) lnv_app_acquire_fail_(app, w, r);
            return r;
        }
    }
    w->drawn_w = pw;
    w->drawn_h = ph;
    if (w->color != NULL) {
        cw = lnv_app_color_window_(app, w);
        w->color->ops->plan(w->color, &cw);
        w->format = lnv_gpu_swapchain_format(w->sc);
        (void)lnv_r2d_take_light_(app->render2d);   /* of this frame only */
#if defined(LNV_DEBUG)
        (void)lnv_r2d_take_plain_(app->render2d);
#endif
    }
    memset(&finfo, 0, sizeof(finfo));
    r = lnv_gpu_begin_frame(app->device, &finfo);
    if (r != LNV_OK) return r;
    lnv_app_collect_gpu_times_(app);
    app->in_frame = true;
    memset(&st, 0, sizeof(st));
    st.gpu_time_ns = -1;
    t_acquire = lnv_time_now_ns();
    r = g_app_present_hooks_for_test_.acquire_swapchain != NULL
            ? g_app_present_hooks_for_test_.acquire_swapchain(w->sc, &target)
            : lnv_gpu_swapchain_acquire(w->sc, &target);
    if (r == LNV_OK || r == LNV_ERR_BUSY) {
        const int64_t now = lnv_time_now_ns();
        lnv_app_stuck_(w, r != LNV_OK, now - t_acquire, now);
    }
    if (r == LNV_OK) {
        w->acquire_retry_ns = w->acquire_hold_ns = 0;
        w->acquire_err = LNV_OK;
    } else if (r != LNV_ERR_BUSY && r != LNV_ERR_DEVICE_LOST) {
        lnv_app_acquire_fail_(app, w, r);
    }
    screen = target;
    if (r == LNV_OK) {
        acquired = true;
        if (w->color != NULL && w->color->active != LNV_DISPLAY_COLOR_SRGB) {
            r = w->color->ops->begin(w->color, &cw, screen, &target);
            wide = r == LNV_OK;
        }
    }
    if (r == LNV_OK) r = lnv_gpu_acquire_command_buffer(app->device, &cmd);
    if (r == LNV_OK) {
        w->frame_number++;
        memset(&fr, 0, sizeof(fr));
        fr.window = w;
        fr.window_user = w->user;
        fr.device = app->device;
        fr.cmd = cmd;
        fr.target = target;
        fr.format = wide ? LNV_GPU_FORMAT_RGBA16_FLOAT : w->format;
        fr.width = (uint32_t)pw;
        fr.height = (uint32_t)ph;
        fr.scale = scale;
        fr.frame_number = w->frame_number;
        fr.refresh_interval_ns = app->refresh_ns;
        fr.present_time_ns = present_time_ns;
        fr.live_resize = live;
        fr.encoding = wide ? LNV_GPU_ENCODING_EXTENDED_SRGB : LNV_GPU_ENCODING_FROM_FORMAT;
        fr.white_nits = w->color != NULL ? w->color->display.white_nits : 0.0f;
        fr.headroom = lnv_app_color_headroom_(w->color);
        w->t_frame_ns = t_wait_end;
        st.window_id = w->id;
        st.flags = live ? LNV_FRAME_STATS_LIVE_RESIZE : 0u;
        st.frame_number = w->frame_number;
        st.t_wait_end_ns = t_wait_end;
        st.t_input_ns = t_input;
        st.t_present_predicted_ns = fr.present_time_ns;
        st.t_record_begin_ns = lnv_time_now_ns();
        if (!w->is_floating_aux && app->cb.frame != NULL) {
            app->depth++;
            again = app->cb.frame(app->cb.user, app, &fr);
            app->depth--;
#if defined(LNV_DEBUG)
            if (wide && !w->dead && !w->plain_logged && lnv_r2d_take_plain_(app->render2d) == target.id) {
                w->plain_logged = true;
                LNV_LOG_WARNF(app->ctx, "app", "window %u: the frame callback drew without LnvAppFrame::encoding, which is too dark: pass "
                              "encoding, white_nits and headroom on in LnvRender2DTarget", (unsigned)w->id);
            }
#endif
        }
        if (!w->dead && draw_ui != NULL && app->render2d != NULL) {
            LnvRender2DTarget rt;
            LnvCanvas *canvas = NULL;
            memset(&rt, 0, sizeof(rt));
            rt.size = (uint32_t)sizeof(rt);
            rt.texture = target;
            rt.load = (!w->is_floating_aux && app->cb.frame != NULL) ? LNV_GPU_LOAD_LOAD : LNV_GPU_LOAD_CLEAR;
            rt.clear_color = w->material.now != LNV_WINDOW_MATERIAL_NONE ? lnv_color8(0u, 0u, 0u, 0u) : lnv_app_window_bg_(app);
            rt.content_scale = scale;
            rt.time_ns = present_time_ns;
            rt.encoding = fr.encoding;
            rt.white_nits = fr.white_nits;
            rt.headroom = fr.headroom;
            r = lnv_render2d_begin(app->render2d, &rt, &canvas);
            if (r == LNV_OK) {
                LnvResult dr;
                app->depth++;
                dr = lnv_ui_draw_viewport(draw_ui, draw_vp, canvas);
                if (dr == lnv_canvas_error(canvas)) dr = LNV_OK;   /* it is in the log; the rest of the window is drawn */
                app->depth--;
                r = lnv_render2d_end(app->render2d, canvas, cmd);
                if (r == LNV_OK) r = dr;
            }
            if (r == LNV_OK && app->drag != NULL && app->drag->image.ui == draw_ui && app->drag->image.viewport == draw_vp) {
                app->depth++;
                app->drag->draw_image(&app->drag->image, app->render2d, cmd, w->format, scale);
                app->depth--;
            }
        }
        if (wide && !w->dead) {   /* also after an error: nothing else fills the back buffer */
            r2 = w->color->ops->end(w->color, &cw, cmd, screen);
            if (r == LNV_OK) r = r2;
        }
        st.t_record_end_ns = lnv_time_now_ns();
        r2 = lnv_gpu_submit(app->device, cmd);   /* the callback's recording error, if any (logged) */
        if (r == LNV_OK || r2 == LNV_ERR_DEVICE_LOST) r = r2;
        st.t_submit_end_ns = lnv_time_now_ns();
        recorded = true;
    }
    if (acquired && !w->dead) {
        r2 = lnv_gpu_swapchain_present(w->sc);
        if (g_app_present_hooks_for_test_.on_present != NULL) {
            g_app_present_hooks_for_test_.on_present(w->sc, r2);
        }
        st.t_present_end_ns = lnv_time_now_ns();
        if (w->frame_number == 1u) {
            /* Benchmark-only trace markers ("app.startup"); message text is not a stable API. */
            lnv_context_log(app->ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "first_present_done");
        }
        if (r == LNV_OK) r = r2;
    }
    r2 = lnv_gpu_end_frame(app->device);
    if (r == LNV_OK || r2 == LNV_ERR_DEVICE_LOST) r = r2;
    app->in_frame = false;
#if defined(__ANDROID__)
    if (acquired && r == LNV_OK) lnv_app_pipelines_shown_(&app->pipelines);
#endif
    lnv_app_flush_deferred_retires_(app);
    if (r == LNV_ERR_BUSY) {   /* not presentable now (e.g. minimized): wait for a window event */
        w->blocked = true;
        return LNV_OK;
    }
    if (recorded) {
        w->dirty = false;
        w->animating = again;
        if (w->color != NULL && w->color->ops->light(w->color, lnv_r2d_take_light_(app->render2d), lnv_time_now_ns())) w->dirty = true;
        if (acquired && !w->dead && r == LNV_OK) {
            app->counters.frames++;
            if (live) app->counters.live_resize_frames++;
            lnv_app_record_stats_(app, &st, finfo.frame);
            lnv_platform_frame_drawn_(app->platform, lnv_app_frame_limit_(app));
            if (w->present_cb == NULL && w->back_again && !w->present_feedback_active) lnv_app_seen_again_(w);
            if (w->present_cb != NULL || w->back_again) {
                /* RFC-0033 §2.2 / §2.3: deliver strictly once per presented frame after end_frame. */
                int64_t refresh_ns = (w->cap_mode != LNV_FRAME_RATE_CAP_NONE && w->cap.period_ns > 0)
                                         ? w->cap.period_ns
                                         : ((w->cap.refresh_ns > 0) ? w->cap.refresh_ns : app->refresh_ns);
                int64_t wait_refresh_ns = (w->cap.refresh_ns > 0) ? w->cap.refresh_ns : app->refresh_ns;
                LnvPresentInfo evicted;
                uint64_t sc_present = w->sc != NULL ? lnv_gpu_swapchain_present_count(w->sc) : 0u;
                if (lnv_app_present_queue_push_sc_(&w->present_q, w->id, w->frame_number,
                                                   sc_present, st.t_present_end_ns,
                                                   refresh_ns, wait_refresh_ns, &evicted)) {
                    lnv_app_deliver_present_info_(app, w, &evicted);
                }
                lnv_app_poll_present_feedback_(app, w, st.t_present_end_ns, !w->present_feedback_active);
            }
        }
    }
    return r;
}

/* After a render or wait error: device loss starts recovery; other errors are already logged. */
static void lnv_app_after_gpu_error_(LnvApp *app, LnvResult r)
{
    if (r == LNV_ERR_DEVICE_LOST || lnv_gpu_device_is_lost(app->device)) lnv_app_recover_(app);
}

/* ==== Window lifetime ============================================================================ */

static void lnv_window_free_(LnvWindow *w)
{
    LnvApp *app = w->app;
    LnvWindow **link;
    if (app->focused_window_id == w->id) app->focused_window_id = 0u;
    w->present_cb = NULL;
    w->present_cb_user = NULL;
    lnv_app_present_queue_clear_(&w->present_q);
    w->present_feedback_active = false;
    for (link = &app->windows; *link != NULL; link = &(*link)->next) {
        if (*link == w) {
            *link = w->next;
            break;
        }
    }
    if (w->has_a11y_hook && w->pw != NULL) {
        (void)lnv_platform_window_set_a11y_get_object(w->pw, NULL, NULL);
        w->has_a11y_hook = false;
    }
    if (w->a11y != NULL) {
        /* RFC-0017 §4.2 #6: disconnect all UIA providers before destroying LnvUi and HWND. */
        lnv_a11y_win32_destroy(w->a11y);
        w->a11y = NULL;
    }
#if defined(LNV_APP_HAS_READER_)
    lnv_a11y_bridge_destroy_(w->reader);
    w->reader = NULL;
#endif
    if (w->has_hit_test && w->pw != NULL) {
        (void)lnv_platform_window_set_hit_test(w->pw, NULL, NULL);
        w->has_hit_test = false;
    }
    if (w->ui != NULL) {
        /* Unsubscribe menu bridge command listener before destroying UI. */
        lnv_app_menu_bridge_on_window_destroyed_(app, w);
        /* Destroy window UI before swapchain and platform window (RFC-0011 §15.1).
         * lnv_ui_destroy notifies host.destroy_floating_window for all secondary viewports. */
        app->depth++;                          /* it can still call the application, which must not destroy the app in there */
        lnv_ui_destroy(w->ui);
        app->depth--;
        if (app->drag != NULL) {
            if (app->drag->source == w) app->drag->source = NULL;
            if (app->drag->image.ui == w->ui) app->drag->tidy_image(&app->drag->image, true);
        }
        w->ui = NULL;
    }
    /* Defensively detach any floating aux window still referencing `w` so none holds a dangling owner. */
    {
        LnvWindow *aux;
        for (aux = app->windows; aux != NULL; aux = aux->next) {
            if (aux->is_floating_aux && aux->owner_window == w) {
                aux->owner_window = NULL;
                aux->dead = true;
                aux->visible = false;
            }
        }
    }
    lnv_app_retire_swapchain_(app, w);
    if (w->pending_surface_ack && w->sc == NULL) {
        w->pending_surface_ack = false;
        lnv_app_ack_sync_(app, LNV_EVENT_SURFACE_DESTROYED);
    }
    if (w->color != NULL) w->color->ops->detach(w->color, app->allocator, app->device);
    lnv_platform_window_destroy(w->pw);
    lnv_free(app->allocator, w, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
    lnv_context_object_destroyed(app->ctx);
    if (app->pending_bg_ack && !app->in_frame) {
        LnvWindow *it;
        bool any_pending = false;
        for (it = app->windows; it != NULL; it = it->next) {
            if (it->sc_retire_pending) {
                any_pending = true;
                break;
            }
        }
        if (!any_pending) {
            app->pending_bg_ack = false;
            lnv_app_ack_background_(app);
        }
    }
}

static bool lnv_app_any_ui_busy_(const LnvApp *app)
{
    const LnvWindow *w;
    if (app == NULL) return false;
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->ui != NULL && lnv_ui_is_in_callback_for_app_(w->ui)) return true;
    }
    return false;
}

static bool lnv_app_busy_(const LnvApp *app)
{
    return app != NULL && (app->depth != 0 || lnv_app_any_ui_busy_(app));
}

static bool lnv_app_window_busy_(const LnvApp *app, const LnvWindow *w)
{
    if (app != NULL && app->depth != 0) return true;
    if (w != NULL && w->ui != NULL && lnv_ui_is_in_callback_for_app_(w->ui)) return true;
    return false;
}

static void lnv_app_reap_(LnvApp *app)
{
    if (app->depth != 0) return;
    /* Restart from the list head after each free: lnv_window_free_ destroys owner->ui, which
     * marks floating auxiliary windows dead for immediate reap in the next pass without UAF.
     * Never reap a window whose LnvUi is still inside a direct non-App callback stack. */
    for (;;) {
        LnvWindow *w = app->windows;
        while (w != NULL && (!w->dead || (w->ui != NULL && lnv_ui_is_in_callback_for_app_(w->ui)))) {
            w = w->next;
        }
        if (w == NULL) break;
        lnv_window_free_(w);
    }
}

static LnvResult lnv_app_wait_slot_(LnvWindow *w, int64_t timeout_ns)
{
    if (g_app_present_hooks_for_test_.wait_swapchain != NULL) return g_app_present_hooks_for_test_.wait_swapchain(w->sc, timeout_ns);
    return lnv_gpu_swapchain_wait(w->sc, timeout_ns);
}

/* Where the display calls for each frame (iOS), a frame too many in front of it stays there: each one after it is seen one refresh later, and
 * nothing makes the queue shorter, as one is drawn for each that is seen. Leaving one out does (KI-2271). If the queue is full again at once the
 * GPU takes that long, and leaving more out would only cost frames: then it is tried more and more seldom. */
static bool lnv_app_skip_(LnvWindow *w, int64_t now_ns)
{
    int32_t pw = 0, ph = 0;
    if (now_ns < w->skip_next_ns) return false;
    lnv_platform_window_pixel_size(w->pw, &pw, &ph);
    if (pw != w->drawn_w || ph != w->drawn_h) return false;   /* the old picture would be seen stretched */
    if (now_ns - w->skip_next_ns >= w->skip_hold_ns) w->skip_hold_ns = LNV_APP_SKIP_NS;
    else if (w->skip_hold_ns < LNV_APP_SKIP_MOST_NS) w->skip_hold_ns *= 2;
    w->skip_next_ns = now_ns + w->skip_hold_ns;
    return true;
}

/* ==== Live resize (Platform callback, RFC-0003 §2) ============================================== */

static LnvResult lnv_app_iterate_(LnvApp *app, bool may_sleep);
static void lnv_app_live_resize_(void *user, LnvPlatform *platform, uint32_t window_id)
{
    LnvApp *app = (LnvApp *)user;
    LnvWindow *w;
    int64_t t;
    LnvResult r;
    if (app->drag != NULL && app->drag->holds_thread) {   /* nobody pulls at a border: whatever wants a frame gets one (RFC-0040 §6.2) */
        /* The main loop would only end when the user lets go. */
        if (lnv_app_quitting_(app)) app->drag->cancel(app->drag->source, *app->drag->running);
        t = lnv_time_now_ns();
        if (app->in_frame || t < app->drag->next_frame_ns) return;
        app->drag->next_frame_ns = t + app->refresh_ns - app->refresh_ns / 10;   /* a timer of 15.6 ms must not miss every other one of 16.7 */
        (void)lnv_app_iterate_(app, false);
        return;
    }
    if (app->in_frame || app->lost || app->fatal != LNV_OK) return;
    app->depth++;
    lnv_app_drain_events_(app);   /* the events received so far; the platform does not pump here */
    w = lnv_app_find_(app, window_id);
    /* In a drag that the application has begun itself the system waits for us: without room in the swapchain there is no frame now. */
    if (w != NULL && w->sc != NULL && lnv_platform_in_drag_(platform) && lnv_app_wait_slot_(w, 0) == LNV_ERR_TIMEOUT) w = NULL;
    if (w != NULL && w->visible && !w->minimized) {
        LnvWindow *ui_owner = w->is_floating_aux ? w->owner_window : w;
        t = lnv_time_now_ns();
        lnv_app_free_(w);
        /* Such a drag can have begun in an event handler of the UI. */
        if (ui_owner != NULL && !ui_owner->dead && ui_owner->ui != NULL && !lnv_ui_is_in_callback_for_app_(ui_owner->ui)) {
            lnv_app_update_ui_(app, ui_owner, t + app->refresh_ns);
        }
        if (!w->dead && w->visible && !w->minimized) {
            r = lnv_app_render_(app, w, true, t, t, 0);
            if (r != LNV_OK) lnv_app_after_gpu_error_(app, r);
        }
    }
    app->depth--;
    lnv_app_reap_(app);
}

/* ==== Main loop ================================================================================== */

/* How long there is nothing to do, if no window wants a frame: until something of the UI, of a window's rate or of a lost device is due.
 * -1: until somebody comes. */
static int64_t lnv_app_idle_timeout_(const LnvApp *app, int64_t now_ns)
{
    const LnvWindow *w;
    int64_t timeout = -1;
    int64_t ui_dl = lnv_app_earliest_ui_deadline_(app, now_ns);
    const int64_t menu_dl = lnv_app_menu_bridge_deadline_(app);
    if (menu_dl < ui_dl) ui_dl = menu_dl;
    if (app->timer_fn != NULL && app->timer_next_ns < ui_dl) ui_dl = app->timer_next_ns;
    if (ui_dl < INT64_MAX) {
        timeout = ui_dl - now_ns;
        if (timeout < 0) timeout = 0;
    }
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->dead) continue;
        if (w->cap_deferred && w->cap_wake_ns > 0) {
            int64_t cap_t = w->cap_wake_ns - now_ns;
            if (cap_t < 0) cap_t = 0;
            if (timeout < 0 || cap_t < timeout) timeout = cap_t;
        }
        if (w->stuck_ns != 0 && lnv_app_has_frame_(w, now_ns)) {
            int64_t look = w->stuck_ns > now_ns ? w->stuck_ns - now_ns : 0;
            if (w->stuck_slow && w->present_feedback_active && look > LNV_APP_STUCK_LOOK_NS) look = LNV_APP_STUCK_LOOK_NS;
            if (timeout < 0 || look < timeout) timeout = look;
        }
        if (w->acquire_retry_ns != 0 && lnv_app_has_frame_(w, now_ns)) {
            int64_t look = w->acquire_retry_ns > now_ns ? w->acquire_retry_ns - now_ns : 0;
            if (timeout < 0 || look < timeout) timeout = look;
        }
        if (w->color != NULL && w->color->off_ns != 0) {
            const int64_t dark = w->color->off_ns > now_ns ? w->color->off_ns - now_ns : 0;
            if (timeout < 0 || dark < timeout) timeout = dark;
        }
        if (w->present_q.count > 0u) {
            int64_t p_dl = lnv_app_present_queue_earliest_deadline_(&w->present_q, now_ns);
            if (p_dl < INT64_MAX) {
                int64_t p_t = p_dl - now_ns;
                if (p_t < 0) p_t = 0;
                if (timeout < 0 || p_t < timeout) timeout = p_t;
            }
        }
    }
    if (app->lost && !app->backgrounded) {
        int64_t rec_t = app->next_recovery_ns - now_ns;
        if (rec_t < 0) rec_t = 0;
        if (timeout < 0 || rec_t < timeout) timeout = rec_t;
    }
    return timeout;
}

static LnvResult lnv_app_turn_(LnvApp *app, bool may_sleep);
static LnvResult lnv_app_iterate_(LnvApp *app, bool may_sleep)
{
#if defined(__APPLE__)
    /* Nearly every call into the system leaves objects for the pool of whoever called. A program in C has none, and then they stay until the
     * thread ends: a few for each frame (KI-2313). */
    void *const pool = objc_autoreleasePoolPush();
    const LnvResult r = lnv_app_turn_(app, may_sleep);
    objc_autoreleasePoolPop(pool);
    return r;
#else
    return lnv_app_turn_(app, may_sleep);
#endif
}

static LnvResult lnv_app_turn_(LnvApp *app, bool may_sleep)
{
    LnvWindow *w;
    LnvEvent ev;
    bool want = false;
    /* The system waits for us during a drag: a window whose swapchain has no room gets its frame with the next call. */
    const bool nested = app->drag != NULL && app->drag->holds_thread;
    /* On iOS it does for every frame, and the touches come on this thread, too. */
    const bool called = !nested && lnv_platform_kind_(app->platform) == LNV_PLATFORM_BACKEND_IOS;
    const int64_t slot_wait_ns = nested ? 0 : called ? LNV_APP_CALLED_WAIT_NS : LNV_APP_SLOT_WAIT_NS;
    int64_t t_wait_end, t_input;
    uint64_t live;
    LnvResult r;
    t_wait_end = lnv_time_now_ns();
    for (w = app->windows; w != NULL; w = w->next) {
        if (!w->dead && lnv_app_listens_(w)) {
            lnv_app_poll_present_feedback_(app, w, t_wait_end, false);
        }
        if (w->stuck_ns != 0 && t_wait_end >= w->stuck_ns) w->blocked = false;       /* another try */
    }
    lnv_app_reap_(app);
    app->depth++;
    if (app->lost && !app->backgrounded) lnv_app_recover_(app);   /* iOS ends a program that uses the GPU there */
    /* 1. wait for room in the swapchains that will render (outside GPU frames), or sleep */
    t_wait_end = lnv_time_now_ns();
    for (w = app->windows; w != NULL; w = w->next) {
        if (!nested) w->slot_ready = false;   /* else the loop outside may have waited for it, and only one wait gets each slot */
        w->cap_deferred = w->skipped = false;
        w->cap_wake_ns = 0;
        if (!w->dead && w->color != NULL && w->color->off_ns != 0 && t_wait_end >= w->color->off_ns) {
            LnvAppColorWindow_ cw = lnv_app_color_window_(app, w);
            if (w->color->ops->tick(w->color, &cw, t_wait_end)) w->dirty = true;
        }
    }
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!lnv_app_wants_frame_(w, t_wait_end)) continue;
            if (w->cap_mode != LNV_FRAME_RATE_CAP_NONE) {
                int64_t wake_ns = 0;
                if (!lnv_app_frame_cap_check_(&w->cap, w->present_mode == LNV_GPU_PRESENT_FIFO,
                                              t_wait_end, &wake_ns, NULL)) {
                    w->cap_deferred = true;
                    w->cap_wake_ns = wake_ns;
                    continue;
                }
            }
            want = true;
            if (w->sc == NULL || w->slot_ready) {
                w->slot_ready = true;
                continue;
            }
            r = lnv_app_wait_slot_(w, slot_wait_ns);
            if (r == LNV_OK) {
                w->slot_ready = true;
            } else if (r != LNV_ERR_TIMEOUT) {
                lnv_app_after_gpu_error_(app, r);
                break;
            } else if (called && lnv_app_skip_(w, lnv_time_now_ns())) {
                w->skipped = w->cap_deferred = true;
                w->cap_wake_ns = t_wait_end;   /* at once: with the next call */
            } else if (called) {
                w->slot_ready = true;          /* acquiring it waits */
            }
        }
    }
    t_wait_end = lnv_time_now_ns();
    if (!want && may_sleep && app->windows != NULL && !lnv_app_quitting_(app) && app->fatal == LNV_OK) {
        const int64_t timeout = lnv_app_idle_timeout_(app, t_wait_end);
        if (g_app_present_hooks_for_test_.on_wait_event != NULL) {
            g_app_present_hooks_for_test_.on_wait_event(timeout);
        }
        if (lnv_platform_wait_event(app->platform, timeout, &ev)) lnv_app_handle_event_(app, &ev);
        app->counters.wakeups++;
        t_wait_end = lnv_time_now_ns();
    }
    /* 2. sample input */
    live = app->counters.live_resize_frames;
    lnv_app_drain_events_(app);
    lnv_app_timer_(app, lnv_time_now_ns());
    t_input = lnv_time_now_ns();
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!w->dead && w->present_q.count > 0u) {
                lnv_app_poll_present_feedback_(app, w, t_input, false);
            }
        }
    }
    /* Decide deferral for every capped window after events were handled: an idle window may want a frame only since then. */
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->cap_mode == LNV_FRAME_RATE_CAP_NONE || w->skipped) continue;
        w->cap_deferred = !lnv_app_frame_cap_check_(&w->cap, w->present_mode == LNV_GPU_PRESENT_FIFO,
                                                    t_input, &w->cap_wake_ns, NULL);
    }
    /* 2.5. update each UI owner ONCE outside GPU frames (syncing all secondary viewport metrics) */
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            bool any_ready;
            int64_t ui_present_ns;
            if (w->dead || w->is_floating_aux || w->ui == NULL) continue;
            if (!lnv_app_ui_owner_wants_update_(app, w, t_input)) continue;
            any_ready = (!w->cap_deferred && lnv_app_wants_frame_(w, t_input));
            if (!any_ready) {
                LnvWindow *aux;
                for (aux = app->windows; aux != NULL; aux = aux->next) {
                    if (!aux->dead && aux->is_floating_aux && aux->owner_window == w &&
                        !aux->cap_deferred && lnv_app_wants_frame_(aux, t_input)) {
                        any_ready = true;
                        break;
                    }
                }
            }
            if (!any_ready) continue;
            ui_present_ns = t_wait_end + app->refresh_ns;
            if (w->cap_mode != LNV_FRAME_RATE_CAP_NONE && !w->cap_deferred) {
                (void)lnv_app_frame_cap_check_(&w->cap, w->present_mode == LNV_GPU_PRESENT_FIFO,
                                               t_input, NULL, &ui_present_ns);
            }
            lnv_app_update_ui_(app, w, ui_present_ns);
            if (app->drag != NULL && app->drag->held_thread && !nested) {   /* a whole drag has run in there */
                app->drag->held_thread = false;
                t_wait_end = t_input = lnv_time_now_ns();
            }
        }
    }
    /* A border was pulled in there, or a handler has begun a drag itself: the time of a frame is not before that of the last one. */
    if (app->counters.live_resize_frames != live) t_wait_end = t_input = lnv_time_now_ns();
    /* 3. render */
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            int64_t present_override = 0;
            uint64_t drawn = w->frame_number;
            if (w->cap_deferred || !lnv_app_wants_frame_(w, t_input)) continue;
            if (w->cap_mode != LNV_FRAME_RATE_CAP_NONE) {
                (void)lnv_app_frame_cap_check_(&w->cap, w->present_mode == LNV_GPU_PRESENT_FIFO,
                                               t_input, NULL, &present_override);
            }
            if (!w->slot_ready && w->sc != NULL) {
                r = lnv_app_wait_slot_(w, slot_wait_ns);
                if (r == LNV_ERR_TIMEOUT && nested) continue;   /* lnv_gpu_swapchain_acquire would wait for it, up to a second */
                if (r != LNV_OK && r != LNV_ERR_TIMEOUT) {
                    lnv_app_after_gpu_error_(app, r);
                    if (app->lost) break;
                    continue;
                }
            }
            w->slot_ready = false;   /* used now; the loop that a drag runs in looks at it again afterwards */
            r = lnv_app_render_(app, w, false, t_wait_end, t_input, present_override);
            if (w->cap_mode != LNV_FRAME_RATE_CAP_NONE && w->frame_number != drawn) {
                (void)lnv_app_frame_cap_commit_(&w->cap, w->present_mode == LNV_GPU_PRESENT_FIFO, t_input);
            }
            if (r != LNV_OK) {
                lnv_app_after_gpu_error_(app, r);
                if (app->lost) break;
            }
        }
    }
    app->depth--;
    lnv_app_reap_(app);
    /* Not earlier: a choice in the queue is for the menu it was made in, and the commands of a window that has just been destroyed are
     * no choice any more. */
    app->depth++;
    lnv_app_menu_bridge_flush_(app);
    app->depth--;
    lnv_app_reap_(app);
    return app->fatal;
}

bool lnv_app_has_windows_(const LnvApp *app)
{
    return app->windows != NULL;
}

float lnv_app_frame_limit_(const LnvApp *app)
{
    const LnvWindow *w;
    int64_t shortest = INT64_MAX;
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->cap_mode != LNV_FRAME_RATE_CAP_FIXED || w->cap.period_ns <= 0) return 0.0f;
        if (w->cap.period_ns < shortest) shortest = w->cap.period_ns;
    }
    return shortest == INT64_MAX ? 0.0f : (float)(1e9 / (double)shortest);
}

int64_t lnv_app_next_look_(const LnvApp *app, int64_t now_ns)
{
    const LnvWindow *w;
    int64_t timeout;
    if (!app->lost && app->fatal == LNV_OK) {
        for (w = app->windows; w != NULL; w = w->next) {
            if (!w->cap_deferred && lnv_app_wants_frame_(w, now_ns)) return 0;
        }
    }
    timeout = lnv_app_idle_timeout_(app, now_ns);
    return timeout < 0 ? INT64_MAX : timeout == 0 ? 0 : now_ns + timeout;
}

LnvResult lnv_app_run(LnvApp *app)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_run");
    if (r != LNV_OK) return r;
    if (lnv_platform_kind_(app->platform) == LNV_PLATFORM_BACKEND_IOS) {
        /* UIKit has the thread: a loop here would keep the touches from it, and iOS ends a program that does not answer. */
        return lnv_context_fail(app->ctx, LNV_ERR_UNSUPPORTED,
                                "lnv_app_run: on iOS the run loop is UIKit's; start the program with lnv_ios_main, which calls lnv_app_poll");
    }
    if (lnv_app_busy_(app)) return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "lnv_app_run: called from inside a callback");
    if (app->fatal != LNV_OK) return app->fatal;
    lnv_app_reap_(app);
    while (app->windows != NULL && !lnv_app_quitting_(app)) {
        r = lnv_app_iterate_(app, true);
        if (r != LNV_OK) return r;
    }
    lnv_atomic_store_u32(&app->quit, 0, LNV_ORDER_RELEASE);   /* consumed: run may be called again */
    return LNV_OK;
}

LnvResult lnv_app_poll(LnvApp *app, bool *out_quit)
{
    LnvResult r;
    if (out_quit != NULL) *out_quit = false;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_poll");
    if (r != LNV_OK) return r;
    if (lnv_app_busy_(app)) return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "lnv_app_poll: called from inside a callback");
    r = app->fatal != LNV_OK ? app->fatal : lnv_app_iterate_(app, false);
    if (out_quit != NULL) *out_quit = lnv_app_quitting_(app);
    return r;
}

void lnv_app_quit(LnvApp *app)
{
    if (app == NULL) return;
    lnv_app_set_quit_(app);
    lnv_platform_wake(app->platform);
}

void lnv_app_wake(LnvApp *app)
{
    if (app != NULL) lnv_platform_wake(app->platform);
}

#define LNV_APP_TIMER_MAX_NS_ (365 * (int64_t)24 * 3600 * LNV_NS_PER_SEC)      /* and then the sum of now and it is always a time */

LnvResult lnv_app_set_timer(LnvApp *app, int64_t interval_ns, LnvAppTimerFn fn, void *user)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL && (fn == NULL || interval_ns >= LNV_NS_PER_MS));
    r = lnv_app_enter_(app, "lnv_app_set_timer");
    if (r != LNV_OK) return r;
    app->timer_fn = fn;
    app->timer_user = user;
    app->timer_every_ns = interval_ns < LNV_APP_TIMER_MAX_NS_ ? interval_ns : LNV_APP_TIMER_MAX_NS_;
    app->timer_next_ns = fn != NULL ? lnv_time_now_ns() + app->timer_every_ns : 0;
    return LNV_OK;
}

LnvResult lnv_app_set_audio_suspend_hook(LnvApp *app, LnvAppAudioSuspendFn fn, void *user)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_set_audio_suspend_hook");
    if (r != LNV_OK) return r;
    app->audio_fn = fn;
    app->audio_user = user;
    app->audio_held = false;                       /* what was paused was paused for another */
    return LNV_OK;
}

/* ==== Creation =================================================================================== */

/* Gives back what lnv_app_create has taken so far. */
static void lnv_app_create_undo_(LnvApp *app)
{
    lnv_theme_release(app->user_theme);
    lnv_theme_release(app->sys_theme);
#if defined(__ANDROID__)
    lnv_app_pipelines_close_(&app->pipelines);
#endif
    lnv_gpu_device_destroy(app->device);
    if (app->single_instance != NULL) (void)lnv_single_instance_attach_platform(app->single_instance, NULL);
    lnv_platform_destroy(app->platform);
    lnv_single_instance_destroy(app->single_instance);
#if defined(_WIN32)
    if (app->ole_initialized) OleUninitialize();
#endif
    if (app->stats_gpu_frame != NULL) {
        lnv_free(app->allocator, app->stats_gpu_frame, (size_t)app->stats_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    }
    if (app->stats != NULL) {
        lnv_free(app->allocator, app->stats, (size_t)app->stats_cap * sizeof(LnvFrameStats), LNV_ALIGNOF(LnvFrameStats));
    }
    if (app->app_name != NULL) lnv_free(app->allocator, app->app_name, app->app_name_len + 1u, 1u);
    if (app->date_language != NULL) lnv_free(app->allocator, app->date_language, strlen(app->date_language) + 1u, 1u);
    lnv_free(app->allocator, app, sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
}

LnvResult lnv_app_create(LnvContext *ctx, const LnvAppDesc *desc, LnvApp **out_app)
{
    static const char fn[] = "lnv_app_create";
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformCaps caps;
    LnvApp *app;
    LnvResult r;
    LNV_VERIFY_ARG(out_app != NULL);
    *out_app = NULL;
    LNV_VERIFY_ARG(ctx != NULL && desc != NULL);
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        return lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "%s: not the context's owner thread", fn);
    }
    if (!LNV_DESC_HAS(desc, LnvAppDesc, frame_stats_capacity)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    if (LNV_DESC_HAS(desc, LnvAppDesc, theme_options) && desc->theme_options != NULL &&
        desc->theme_options->size < sizeof(LnvBuiltinThemeOptions)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                "%s: theme_options->size %u is too small", fn,
                                (unsigned)desc->theme_options->size);
    }
    {
        LnvSingleInstance *si = NULL;
        if (LNV_DESC_HAS(desc, LnvAppDesc, single_instance) && desc->single_instance != NULL) {
            bool is_primary = false;
            r = lnv_single_instance_acquire(ctx, desc->single_instance, &si, &is_primary);
            if (r != LNV_OK) return r;
            if (!is_primary) {
                return lnv_context_fail(ctx, LNV_ERR_ALREADY_EXISTS,
                                        "%s: forwarded arguments to running primary instance", fn);
            }
        }
        app = (LnvApp *)lnv_alloc(lnv_context_allocator(ctx), sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
        if (app == NULL) {
            lnv_single_instance_destroy(si);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memset(app, 0, sizeof(*app));
        app->single_instance = si;
    }
    app->ctx = ctx;
    app->allocator = lnv_context_allocator(ctx);
    app->cb = desc->callbacks;
    app->theme_options = lnv_builtin_theme_options_default();
#if defined(__ANDROID__) || (defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE)
    app->theme_options.density = LNV_DENSITY_COMFORTABLE; /* for fingers (RFC-0025 §8.1) */
#endif
    if (LNV_DESC_HAS(desc, LnvAppDesc, theme) && desc->theme != NULL) {
        lnv_theme_retain(desc->theme);
        app->user_theme = desc->theme;
    }
    if (LNV_DESC_HAS(desc, LnvAppDesc, theme_options) && desc->theme_options != NULL) {
        size_t copy_n = desc->theme_options->size < sizeof(app->theme_options)
                            ? desc->theme_options->size
                            : sizeof(app->theme_options);
        memcpy(&app->theme_options, desc->theme_options, copy_n);
        app->theme_options.size = (uint32_t)sizeof(app->theme_options);
    }
    if (LNV_DESC_HAS(desc, LnvAppDesc, prefs_flags)) {
        app->prefs_flags = desc->prefs_flags;
    }
    if (desc->app_name != NULL && desc->app_name[0] != '\0') {
        app->app_name_len = strlen(desc->app_name);
        app->app_name = (char *)lnv_alloc(app->allocator, app->app_name_len + 1u, 1u);
        if (app->app_name == NULL) {
            lnv_app_create_undo_(app);
            return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
        }
        memcpy(app->app_name, desc->app_name, app->app_name_len + 1u);
    }
    app->stats_cap = desc->frame_stats_capacity != 0 ? desc->frame_stats_capacity : LNV_APP_STATS_DEFAULT;
    app->stats = (LnvFrameStats *)lnv_alloc_array(app->allocator, app->stats_cap, sizeof(LnvFrameStats),
                                                  LNV_ALIGNOF(LnvFrameStats));
    app->stats_gpu_frame = (uint64_t *)lnv_alloc_array(app->allocator, app->stats_cap, sizeof(uint64_t),
                                                       LNV_ALIGNOF(uint64_t));
    if (app->stats == NULL || app->stats_gpu_frame == NULL) {
        lnv_app_create_undo_(app);
        return lnv_context_fail(ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory (%u frame statistics)", fn,
                                (unsigned)(desc->frame_stats_capacity != 0 ? desc->frame_stats_capacity : LNV_APP_STATS_DEFAULT));
    }
#if defined(_WIN32)
    {
        HRESULT hr = OleInitialize(NULL);
        if (hr == S_OK || hr == S_FALSE) {
            app->ole_initialized = true;
            app->com_is_sta = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            LNV_LOG_WARNF(ctx, "app",
                          "UI thread COM apartment is MTA (RPC_E_CHANGED_MODE); Windows UIA bridge disabled (RFC-0017)");
            app->ole_initialized = false;
            app->com_is_sta = false;
        } else {
            LNV_LOG_WARNF(ctx, "app", "OleInitialize failed (0x%08lx); Windows UIA bridge disabled",
                          (unsigned long)hr);
            app->ole_initialized = false;
            app->com_is_sta = false;
        }
    }
#endif
    pd.app_name = desc->app_name;
    if (LNV_DESC_HAS(desc, LnvAppDesc, app_id)) pd.app_id = desc->app_id;
    if (pd.app_id == NULL && app->single_instance != NULL) pd.app_id = desc->single_instance->app_id;
    r = g_app_present_hooks_for_test_.create_platform != NULL ? g_app_present_hooks_for_test_.create_platform(ctx, &pd, &app->platform)
                                                              : lnv_platform_create(ctx, &pd, &app->platform);
    if (r == LNV_OK) {
        lnv_platform_android_set_app_owns_acks_(app->platform, true);
    }
    if (r == LNV_OK && app->single_instance != NULL) {
        r = lnv_single_instance_attach_platform(app->single_instance, app->platform);
    }
    if (r == LNV_OK) {
        /* Benchmark-only trace markers ("app.startup"); message text is not a stable API. */
        lnv_context_log(ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "platform_created");
        lnv_platform_caps(app->platform, &caps);
        if (!caps.windows) {
            r = lnv_context_fail(ctx, LNV_ERR_UNSUPPORTED,
                                 "%s: the %s platform backend cannot create windows (App needs SDL3 in this phase)", fn,
                                 caps.backend_name);
        }
    }
    if (r == LNV_OK) {
        LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
        LnvNativeSurface compat_surf;
        memset(&compat_surf, 0, sizeof(compat_surf));
        if (desc->gpu != NULL) {
            if (!LNV_DESC_HAS(desc->gpu, LnvGpuDeviceDesc, backend)) {
                r = lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT,
                                     "%s: desc->gpu->size %u is too small", fn, (unsigned)desc->gpu->size);
            } else {
                gd.backend = desc->gpu->backend;
                if (LNV_DESC_HAS(desc->gpu, LnvGpuDeviceDesc, flags)) gd.flags = desc->gpu->flags;
                if (LNV_DESC_HAS(desc->gpu, LnvGpuDeviceDesc, frames_in_flight)) gd.frames_in_flight = desc->gpu->frames_in_flight;
                if (LNV_DESC_HAS(desc->gpu, LnvGpuDeviceDesc, upload_ring_size)) gd.upload_ring_size = desc->gpu->upload_ring_size;
                if (LNV_DESC_HAS(desc->gpu, LnvGpuDeviceDesc, compatible_surface)) gd.compatible_surface = desc->gpu->compatible_surface;
            }
        }
        if (r == LNV_OK && gd.compatible_surface == NULL &&
            lnv_platform_try_native_display_(app->platform, &compat_surf)) {
            gd.compatible_surface = &compat_surf;
        }
        if (r == LNV_OK) {
            r = g_app_present_hooks_for_test_.create_device != NULL ? g_app_present_hooks_for_test_.create_device(ctx, &gd, &app->device)
                                                                    : lnv_gpu_device_create(ctx, &gd, &app->device);
        }
    }
    if (r == LNV_OK) {
        LnvGpuCaps gcaps = lnv_gpu_caps_init();
        lnv_context_log(ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "gpu_device_created");
        if (lnv_gpu_device_caps(app->device, &gcaps) == LNV_OK && (gcaps.features & LNV_GPU_FEAT_FRAME_TIMING) != 0u &&
            lnv_gpu_set_timing(app->device, true) == LNV_OK) {
            app->timing_enabled = true;
        }
    }
#if defined(__ANDROID__)
    if (r == LNV_OK) {
        LnvStrBuf folder;
        lnv_strbuf_init(&folder, app->allocator);
        if (lnv_folder_path(app->platform, LNV_FOLDER_CACHE, "lunivect", &folder) == LNV_OK &&
            lnv_strbuf_append_cstr(&folder, "/lunivect") == LNV_OK) {        /* the folder of the application itself: ours is in it */
            lnv_app_pipelines_open_(&app->pipelines, ctx, app->device, folder.data);
        }
        lnv_strbuf_destroy(&folder);
    }
#endif
    if (r == LNV_OK) r = lnv_platform_set_live_resize_callback(app->platform, lnv_app_live_resize_, app);
    if (r == LNV_OK) {
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        LnvGpuCaps gc = lnv_gpu_caps_init();
        (void)lnv_platform_caps_ex(app->platform, &cx);
        app->platform_has_bg = cx.window_background;
        app->platform_has_window_position = cx.window_position;
        /* Only DXGI swapchains can be larger than their window; the others follow its real size. */
        if (cx.resize_ahead && lnv_gpu_device_caps(app->device, &gc) == LNV_OK &&
            (gc.backend == LNV_GPU_BACKEND_D3D11 || gc.backend == LNV_GPU_BACKEND_D3D12)) {
            r = lnv_platform_set_resize_ahead(app->platform, true);
        }
    }
    if (r != LNV_OK) {
        lnv_app_create_undo_(app);
        return r;
    }
    lnv_app_update_refresh_(app);
    lnv_context_object_created(ctx);
    *out_app = app;
    return LNV_OK;
}

void lnv_app_destroy(LnvApp *app)
{
    LnvContext *ctx;
    if (app == NULL) return;
    ctx = app->ctx;
    if (lnv_context_check_thread(ctx) != LNV_OK) {
        (void)lnv_context_fail(ctx, LNV_ERR_WRONG_THREAD, "lnv_app_destroy: called from a thread that does not own the app");
        return;
    }
    if (lnv_app_busy_(app) || lnv_platform_in_callback_(app->platform)) {
        (void)lnv_context_fail(ctx, LNV_ERR_PRECONDITION, "lnv_app_destroy: called from inside a callback");
        return;
    }
    (void)lnv_platform_set_live_resize_callback(app->platform, NULL, NULL);
    lnv_app_menu_bridge_destroy_(app);
    lnv_app_reap_(app);
    while (app->windows != NULL) {
        if (!app->windows->dead && !app->windows->is_floating_aux) {
            LNV_LOG_ERRORF(ctx, "app", "leak: window %u was not destroyed before its app", (unsigned)app->windows->id);
        }
        lnv_window_free_(app->windows);
    }
    /* Destroy shared UI subsystems after the last UI window and before GPU device (RFC-0011 §15.1). */
    lnv_theme_release(app->user_theme);
    lnv_theme_release(app->sys_theme);
    if (app->render2d != NULL) lnv_render2d_destroy(app->render2d);
    if (app->text_engine != NULL) lnv_text_engine_destroy(app->text_engine);
#if defined(__ANDROID__)
    lnv_app_pipelines_close_(&app->pipelines);
#endif
    lnv_gpu_device_destroy(app->device);
    if (app->single_instance != NULL) {
        (void)lnv_single_instance_attach_platform(app->single_instance, NULL);
    }
    lnv_platform_destroy(app->platform);
    lnv_single_instance_destroy(app->single_instance);
#if defined(_WIN32)
    if (app->ole_initialized) OleUninitialize();
#endif
    if (app->app_name != NULL) {
        lnv_free(app->allocator, app->app_name, app->app_name_len + 1u, 1u);
    }
    if (app->date_language != NULL) {
        lnv_free(app->allocator, app->date_language, strlen(app->date_language) + 1u, 1u);
    }
    lnv_free(app->allocator, app->drag, sizeof(LnvAppDrag_), LNV_ALIGNOF(LnvAppDrag_));
    lnv_free(app->allocator, app->stats_gpu_frame, (size_t)app->stats_cap * sizeof(uint64_t), LNV_ALIGNOF(uint64_t));
    lnv_free(app->allocator, app->stats, (size_t)app->stats_cap * sizeof(LnvFrameStats), LNV_ALIGNOF(LnvFrameStats));
    lnv_free(app->allocator, app, sizeof(LnvApp), LNV_ALIGNOF(LnvApp));
    lnv_context_object_destroyed(ctx);
}

LnvContext *lnv_app_context(const LnvApp *app) { return app != NULL ? app->ctx : NULL; }
LnvPlatform *lnv_app_platform(const LnvApp *app) { return app != NULL ? app->platform : NULL; }
LnvGpuDevice *lnv_app_device(const LnvApp *app) { return app != NULL ? app->device : NULL; }
LnvRender2D *lnv_app_render2d(LnvApp *app) { return app != NULL ? app->render2d : NULL; }
LnvTextEngine *lnv_app_text_engine(LnvApp *app) { return app != NULL ? app->text_engine : NULL; }

LnvResult lnv_app_set_theme(LnvApp *app, LnvTheme *theme)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_set_theme");
    if (r != LNV_OK) return r;
    if (theme != NULL) {
        lnv_theme_retain(theme);
        lnv_theme_release(app->user_theme);
        app->user_theme = theme;
    } else {
        /* Build the system theme first so that a failure leaves the user theme in place. */
        r = lnv_app_refresh_sys_theme_(app);
        if (r != LNV_OK) return r;
        lnv_theme_release(app->user_theme);
        app->user_theme = NULL;
    }
    return lnv_app_apply_theme_to_windows_(app);
}

void lnv_app_counters(const LnvApp *app, LnvAppCounters *out_counters)
{
    LNV_VERIFY_ARG_VOID(app != NULL && out_counters != NULL);
    *out_counters = app->counters;
}

/* ==== Frame statistics ============================================================================ */

uint32_t lnv_app_frame_stats(const LnvApp *app, LnvFrameStats *out, uint32_t max)
{
    uint32_t n, first, i;
    LNV_VERIFY_ARG_RET(app != NULL && (out != NULL || max == 0), 0);
    if (lnv_app_enter_(app, "lnv_app_frame_stats") != LNV_OK) return 0;
    n = app->stats_count < max ? app->stats_count : max;
    /* the newest n, oldest first: they end just before stats_head */
    first = (app->stats_head + app->stats_cap - n) % (app->stats_cap != 0 ? app->stats_cap : 1u);
    for (i = 0; i < n; ++i) out[i] = app->stats[(first + i) % app->stats_cap];
    return n;
}

LnvResult lnv_app_write_frame_stats_csv(const LnvApp *app, const char *path)
{
    static const char fn[] = "lnv_app_write_frame_stats_csv";
    LnvStrBuf text;
    LnvResult r;
    uint32_t i, first;
    LNV_VERIFY_ARG(app != NULL && path != NULL && path[0] != '\0');
    if (lnv_app_enter_(app, fn) != LNV_OK) return LNV_ERR_WRONG_THREAD;
    lnv_strbuf_init(&text, lnv_context_allocator(app->ctx));
    r = lnv_strbuf_append_cstr(&text, "window_id,frame,live_resize,t_wait_end_ns,t_input_ns,t_record_begin_ns,t_record_end_ns,"
                                      "t_submit_end_ns,t_present_end_ns,t_present_predicted_ns,gpu_time_ns\n");
    first = (app->stats_head + app->stats_cap - app->stats_count) % (app->stats_cap != 0 ? app->stats_cap : 1u);
    for (i = 0; r == LNV_OK && i < app->stats_count; ++i) {
        const LnvFrameStats *s = &app->stats[(first + i) % app->stats_cap];
        r = lnv_strbuf_appendf(&text, "%u,%llu,%u,%lld,%lld,%lld,%lld,%lld,%lld,%lld,%lld\n", (unsigned)s->window_id,
                               (unsigned long long)s->frame_number, (unsigned)((s->flags & LNV_FRAME_STATS_LIVE_RESIZE) != 0),
                               (long long)s->t_wait_end_ns, (long long)s->t_input_ns, (long long)s->t_record_begin_ns,
                               (long long)s->t_record_end_ns, (long long)s->t_submit_end_ns, (long long)s->t_present_end_ns,
                               (long long)s->t_present_predicted_ns, (long long)s->gpu_time_ns);
    }
    if (r != LNV_OK) {
        r = lnv_context_fail(app->ctx, r, "%s: no memory for the text", fn);
    } else {
        r = lnv_fs_write_all(path, lnv_strbuf_cstr(&text), text.len, LNV_FS_REPLACE | LNV_FS_FOLLOW_LINKS);
        /* Whatever the reason, for the caller it is the file that could not be written. */
        if (r != LNV_OK) {
            r = lnv_context_fail(app->ctx, r == LNV_ERR_OUT_OF_MEMORY ? r : LNV_ERR_IO, "%s: cannot write '%s' (%s)", fn, path, lnv_result_name(r));
        }
    }
    lnv_strbuf_destroy(&text);
    return r;
}

/* ==== Windows ===================================================================================== */

#if defined(LNV_APP_HAS_READER_)
static void lnv_app_reader_kick_(void *user)
{
    lnv_app_wake(((LnvWindow *)user)->app);
}

/* As the button of Android and Esc do it (RFC-0025 §6), but the reader has to be told whether there is anything to go back from. */
static bool lnv_app_reader_back_(void *user)
{
    const LnvWindow *w = (const LnvWindow *)user;
    if (!w->app->has_back_stack && !lnv_ui_has_open_popup_for_app_(w->ui)) return false;
    w->app->reader_back = true;
    lnv_app_wake(w->app);
    return true;
}
#endif

#if defined(_WIN32)
static intptr_t lnv_app_a11y_get_object_(void *user, uint32_t window_id, uintptr_t wparam, intptr_t lparam)
{
    LnvWindow *w = (LnvWindow *)user;
    LNV_UNUSED(window_id);
    if (w == NULL || w->dead || w->a11y == NULL) return 0;
    return lnv_a11y_win32_handle_get_object(w->a11y, wparam, lparam);
}
#endif

LnvResult lnv_window_create(LnvApp *app, const LnvWindowDesc *desc, LnvWindow **out_window)
{
    static const char fn[] = "lnv_window_create";
    LnvPlatformWindowDesc pd;
    LnvGpuSwapchainDesc sd;
    LnvWindow *w;
    int32_t pw = 0, ph = 0;
    LnvFrameRateCapMode cap_mode = LNV_FRAME_RATE_CAP_NONE;
    float cap_fps = 0.0f;
    LnvWindowMaterial material = LNV_WINDOW_MATERIAL_NONE;
    const LnvWindowColor *color = NULL;
    bool want_ui;
    LnvResult r;
    memset(&sd, 0, sizeof(sd));
    LNV_VERIFY_ARG(out_window != NULL);
    *out_window = NULL;
    LNV_VERIFY_ARG(app != NULL && desc != NULL);
    r = lnv_app_enter_(app, fn);
    if (r != LNV_OK) return r;
    if (!LNV_DESC_HAS(desc, LnvWindowDesc, user)) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: desc->size %u is too small", fn, (unsigned)desc->size);
    }
    if (desc->frame_mode > LNV_FRAME_CONTINUOUS) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown frame mode %u", fn, (unsigned)desc->frame_mode);
    }
    if (LNV_DESC_HAS(desc, LnvWindowDesc, frame_rate_cap_mode)) {
        cap_mode = desc->frame_rate_cap_mode;
    }
    if (cap_mode == LNV_FRAME_RATE_CAP_FIXED && LNV_DESC_HAS(desc, LnvWindowDesc, frame_rate_cap_fps)) {
        cap_fps = desc->frame_rate_cap_fps;
    }
    if (!lnv_app_frame_cap_validate_(cap_mode, cap_fps)) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "%s: invalid frame rate cap (mode=%u, fps=%g)", fn, (unsigned)cap_mode, (double)cap_fps);
    }
    if (LNV_DESC_HAS(desc, LnvWindowDesc, material)) material = desc->material;
    if (material > LNV_WINDOW_MATERIAL_TRANSIENT) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown material %u", fn, (unsigned)material);
    }
    if (LNV_DESC_HAS(desc, LnvWindowDesc, color)) color = desc->color;
    if (color != NULL && desc->format != LNV_GPU_FORMAT_UNDEFINED) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: with `color` the format is not for the application to choose", fn);
    }
    want_ui = LNV_DESC_HAS(desc, LnvWindowDesc, ui) && desc->ui;
    if (!want_ui && app->cb.frame == NULL) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "%s: callbacks.frame is required for windows without ui", fn);
    }
    w = (LnvWindow *)lnv_alloc(app->allocator, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
    if (w == NULL) return lnv_context_fail(app->ctx, LNV_ERR_OUT_OF_MEMORY, "%s: out of memory", fn);
    memset(w, 0, sizeof(*w));
    w->app = app;
    pd = lnv_platform_window_desc_default();
    pd.title = desc->title;
    pd.width = desc->width;
    pd.height = desc->height;
    pd.flags = desc->flags;
    if (LNV_DESC_HAS(desc, LnvWindowDesc, parent) && desc->parent != NULL) {
        if (desc->parent->app != app || desc->parent->dead || desc->parent->pw == NULL) {
            lnv_free(app->allocator, w, sizeof(LnvWindow), LNV_ALIGNOF(LnvWindow));
            return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT,
                                    "%s: parent window does not belong to this app or is already destroyed", fn);
        }
        pd.parent = desc->parent->pw;
    }
    if (LNV_DESC_HAS(desc, LnvWindowDesc, min_width)) pd.min_width = desc->min_width;
    if (LNV_DESC_HAS(desc, LnvWindowDesc, min_height)) pd.min_height = desc->min_height;
    if (LNV_DESC_HAS(desc, LnvWindowDesc, max_width)) pd.max_width = desc->max_width;
    if (LNV_DESC_HAS(desc, LnvWindowDesc, max_height)) pd.max_height = desc->max_height;
    if (want_ui) {
        pd.background = lnv_app_window_bg_(app);
        w->platform_bg = pd.background;
    }
    if (lnv_app_material_can_(app->platform, app->device, material)) {
        pd.flags |= LNV_PLATFORM_WINDOW_TRANSPARENT;
        w->material.can = true;
        w->material.want = material;
    }
    r = color != NULL ? lnv_app_attach_color_(app, w, color, fn) : LNV_OK;
    if (r == LNV_OK) r = lnv_platform_window_create(app->platform, &pd, &w->pw);
    if (r == LNV_OK) {
        w->id = lnv_platform_window_id(w->pw);
        lnv_app_sync_material_(app, w);   /* the window may be on the screen already */
        lnv_context_log(app->ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "window_created");
        memset(&sd, 0, sizeof(sd));
        sd.size = (uint32_t)sizeof(sd);
        r = lnv_platform_window_native_surface(w->pw, &sd.surface);
        lnv_platform_window_pixel_size(w->pw, &pw, &ph);
        if (r == LNV_ERR_BUSY) {
            /* Android/mobile: window created before onNativeWindowCreated; wait for SURFACE_CREATED. */
            w->surface_lost = true;
            w->blocked = true;
            r = LNV_OK;
        } else if (r == LNV_OK) {
            sd.width = pw > 0 ? (uint32_t)pw : 1u;
            sd.height = ph > 0 ? (uint32_t)ph : 1u;
            sd.format = desc->format;
            sd.present_mode = desc->present_mode;
            if (w->material.can) sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
            sd.debug_name = desc->title;
            r = lnv_gpu_swapchain_create(app->device, &sd, &w->sc);
            if (r == LNV_OK) {
                lnv_context_log(app->ctx, LNV_LOG_TRACE, "app.startup", __FILE__, __LINE__, "swapchain_created");
            }
        }
    }
    if (r == LNV_OK && want_ui) {
        r = lnv_app_ensure_ui_subsystems_(app);
        if (r == LNV_OK) {
            LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
            LnvUiHostServices host;
            LnvUiDesc ud = lnv_ui_desc_default();
            (void)lnv_platform_caps_ex(app->platform, &cx);
            memset(&host, 0, sizeof(host));
            host.size = (uint32_t)sizeof(host);
            host.user = w;
            host.set_clipboard_text = lnv_app_host_set_clipboard_;
            host.get_clipboard_text = lnv_app_host_get_clipboard_;
            if (cx.clipboard_mime) host.has_clipboard_text = lnv_app_host_has_clipboard_;
            host.set_cursor = lnv_app_host_set_cursor_;
            host.set_text_input = lnv_app_host_set_text_input_;
            host.open_url = lnv_app_host_open_url_;
            host.request_frame = lnv_app_host_request_frame_;
            if (cx.multi_window) {
                host.create_floating_window = lnv_app_host_create_floating_window_;
                host.destroy_floating_window = lnv_app_host_destroy_floating_window_;
                host.set_floating_window_title = lnv_app_host_set_floating_window_title_;
            }
            host.set_text_input_viewport = lnv_app_host_set_text_input_viewport_;
            /* Only expose set_text_input_ex (mirror / TEXT_REPLACE protocol, which suppresses legacy
             * TEXT_INPUT / TEXT_EDITING) when the platform backend actually implements extended IME. */
            if (lnv_platform_supports_text_input_ex_(app->platform)) {
                host.set_text_input_ex = lnv_app_host_set_text_input_ex_;
            }
            ud.render2d = app->render2d;
            ud.text = app->text_engine;
            ud.theme = lnv_app_active_theme_(app);
            ud.host = &host;
            r = lnv_ui_create(app->ctx, &ud, &w->ui);
        }
        if (r == LNV_OK && app->drag != NULL) r = app->drag->enable(app, w);
        if (r == LNV_OK && app->apply_date_style != NULL) r = app->apply_date_style(app, app->date_language, w);
        if (r == LNV_OK) {
            lnv_app_sync_window_insets_(w);
            if (!app->has_sys_prefs) lnv_app_refresh_sys_prefs_(app);
            lnv_app_apply_reduced_motion_to_window_(app, w);
            lnv_app_apply_reduced_transparency_to_window_(app, w);
            lnv_app_apply_font_scale_to_window_(app, w);
            lnv_app_sync_material_(app, w);
        }
        if (r == LNV_OK && (app->prefs_flags & LNV_APP_PREFS_FOLLOW_SYSTEM_RTL) != 0u) {
            lnv_app_apply_direction_to_window_(w, lnv_platform_default_text_direction(app->platform));
        }
        if (r == LNV_OK) {
            /* Pre-register the 3 global window commands (RFC-0011 §15.2). */
            LnvCommandDesc cd;
            memset(&cd, 0, sizeof(cd));
            cd.size = (uint32_t)sizeof(cd);
            cd.user = w;
            cd.name = "window.minimize";
            cd.execute = lnv_app_cmd_minimize_;
            r = lnv_ui_command_create(w->ui, &cd, &w->cmd_minimize);
            if (r == LNV_OK) {
                cd.name = "window.maximize";
                cd.execute = lnv_app_cmd_maximize_;
                r = lnv_ui_command_create(w->ui, &cd, &w->cmd_maximize);
            }
            if (r == LNV_OK) {
                cd.name = "window.close";
                cd.execute = lnv_app_cmd_close_;
                r = lnv_ui_command_create(w->ui, &cd, &w->cmd_close);
            }
        }
        if (r == LNV_OK && (desc->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0u) {
            LnvResult hr = lnv_platform_window_set_hit_test(w->pw, lnv_app_chrome_hit_test_, w);
            if (hr == LNV_OK) {
                w->has_hit_test = true;
            } else if (hr == LNV_ERR_UNSUPPORTED) {
                LNV_LOG_INFOF(app->ctx, "app",
                              "custom window chrome hit-test unsupported on this platform; falling back to system chrome");
            } else {
                r = hr;
            }
        }
#if defined(_WIN32)
        if (r == LNV_OK && (desc->flags & LNV_PLATFORM_WINDOW_NO_A11Y) == 0u && app->com_is_sta &&
            sd.surface.kind == LNV_NATIVE_SURFACE_WIN32 && sd.surface.window != NULL) {
            LnvResult ar = lnv_a11y_win32_create(w->ui, sd.surface.window, &w->a11y);
            if (ar == LNV_OK) {
                LnvResult hr = lnv_platform_window_set_a11y_get_object(w->pw, lnv_app_a11y_get_object_, w);
                if (hr == LNV_OK) {
                    w->has_a11y_hook = true;
                } else {
                    LNV_LOG_WARNF(app->ctx, "app",
                                  "lnv_platform_window_set_a11y_get_object failed (%s); Windows UIA disabled",
                                  lnv_result_name(hr));
                    lnv_a11y_win32_destroy(w->a11y);
                    w->a11y = NULL;
                }
            } else if (ar != LNV_ERR_UNSUPPORTED) {
                LNV_LOG_WARNF(app->ctx, "app",
                              "lnv_a11y_win32_create failed (%s); Windows UIA disabled", lnv_result_name(ar));
            }
        }
#endif
#if defined(LNV_APP_HAS_READER_)
        if (r == LNV_OK && (desc->flags & LNV_PLATFORM_WINDOW_NO_A11Y) == 0u) {
            const LnvA11yHost_ host = {w, lnv_app_reader_kick_, lnv_app_reader_back_};
#  if defined(__ANDROID__)
            void *view = app->platform;                    /* the view may not be there yet; Java finds it */
#  else
            void *view = sd.surface.kind == LNV_NATIVE_SURFACE_UIKIT || sd.surface.kind == LNV_NATIVE_SURFACE_COCOA ? sd.surface.window : NULL;
#  endif
            if (view != NULL) w->reader = lnv_a11y_bridge_create_(w->ui, app->allocator, view, &host);
            if (view != NULL && w->reader == NULL) LNV_LOG_WARNF(app->ctx, "app", "a screen reader finds nothing in window %u", (unsigned)w->id);
        }
#endif
    }
    if (r != LNV_OK) {
        /* Tear down in lnv_window_free_'s order, which retires the swapchain before the platform
         * window goes away (a Vulkan surface must not outlive its native window); it balances this
         * count. Inside a callback the swapchain cannot be retired yet (the GPU frame may be open),
         * so the window is freed with the dead ones at the end of the iteration, as in
         * lnv_window_destroy. */
        lnv_context_object_created(app->ctx);
        if (w->sc != NULL && app->depth != 0) {
            w->dead = true;
            w->next = app->windows;
            app->windows = w;
        } else {
            lnv_window_free_(w);
        }
        return r;
    }
    w->app = app;
    w->mode = desc->frame_mode;
    w->format = w->sc != NULL ? lnv_gpu_swapchain_format(w->sc) : desc->format;
    w->own_format = desc->format != LNV_GPU_FORMAT_UNDEFINED;
    w->present_mode = desc->present_mode;
    w->cap_mode = cap_mode;
    w->cap_fps = (cap_mode == LNV_FRAME_RATE_CAP_FIXED) ? cap_fps : 0.0f;
    if (cap_mode != LNV_FRAME_RATE_CAP_NONE) {
        lnv_app_refresh_window_cap_(app, w);
        if (cap_mode == LNV_FRAME_RATE_CAP_FIXED) {
            w->cap.period_ns = lnv_app_frame_cap_period_ns_(cap_fps);
        }
    }
    w->user = desc->user;
    w->visible = (desc->flags & LNV_PLATFORM_WINDOW_HIDDEN) == 0;
    w->dirty = !w->surface_lost;
    w->next = app->windows;
    app->windows = w;
    lnv_context_object_created(app->ctx);
    *out_window = w;
    return LNV_OK;
}

/* While Windows runs a drag, nothing is destroyed before the user lets go, which can be long: until then nobody is to see it. */
static void lnv_app_hide_closed_(LnvApp *app, LnvWindow *window)
{
    LnvWindow *aux;
    (void)lnv_platform_window_hide(window->pw);
    for (aux = app->windows; aux != NULL; aux = aux->next) {
        if (aux->is_floating_aux && aux->owner_window == window) (void)lnv_platform_window_hide(aux->pw);
    }
}

void lnv_window_destroy(LnvWindow *window)
{
    LnvApp *app;
    if (window == NULL) return;
    app = window->app;
    if (lnv_context_check_thread(app->ctx) != LNV_OK) {
        (void)lnv_context_fail(app->ctx, LNV_ERR_WRONG_THREAD, "lnv_window_destroy: called from a thread that does not own the app");
        return;
    }
    if (window->is_floating_aux) {
        LNV_LOG_WARNF(app->ctx, "app", "lnv_window_destroy: ignoring direct destroy of App-owned floating viewport window %u",
                      (unsigned)window->id);
        return;
    }
    if (lnv_app_window_busy_(app, window)) {
        /* Inside an App callback or a direct non-App UI callback stack (app->depth == 0,
         * ui->callback_depth > 0): defer teardown until lnv_app_reap_() / lnv_app_destroy()
         * so lnv_ui_destroy never runs re-entrantly and host.user stays valid until callbacks exit.
         * Calling lnv_platform_window_hide() here is also avoided to preserve Wayland swapchain
         * teardown order (KI-056). */
        if (!window->dead) {
            window->dead = true;
            window->visible = false;
            if (app->drag != NULL && app->drag->holds_thread) {
                /* The mouse would have to be let go before the window can go. */
                if (app->drag->source == window) app->drag->cancel(window, *app->drag->running);
                lnv_app_hide_closed_(app, window);
            }
        }
        return;
    }
    lnv_window_free_(window);
    /* Reap any floating auxiliary windows marked dead by lnv_ui_destroy during lnv_window_free_. */
    lnv_app_reap_(app);
}

uint32_t lnv_window_id(const LnvWindow *window) { return window != NULL ? window->id : 0u; }

LnvWindow *lnv_window_from_id(LnvApp *app, uint32_t id)
{
    LnvWindow *w;
    LNV_VERIFY_ARG_RET(app != NULL, NULL);
    w = lnv_app_find_(app, id);
    return (w != NULL && !w->is_floating_aux) ? w : NULL;
}

LnvPlatformWindow *lnv_window_platform(const LnvWindow *window) { return window != NULL ? window->pw : NULL; }
LnvUi *lnv_window_ui(const LnvWindow *window) { return window != NULL ? window->ui : NULL; }
void *lnv_window_user(const LnvWindow *window) { return window != NULL ? window->user : NULL; }

void lnv_window_request_frame(LnvWindow *window)
{
    LNV_VERIFY_ARG_VOID(window != NULL);
    if (lnv_app_enter_(window->app, "lnv_window_request_frame") != LNV_OK) return;
    if (window->dead) return;
    window->dirty = true;   /* on this thread the loop is not sleeping: no wake needed */
    if (!window->stuck_slow && window->acquire_retry_ns == 0) lnv_app_free_(window);
}

void lnv_window_set_frame_mode(LnvWindow *window, LnvFrameMode mode)
{
    LNV_VERIFY_ARG_VOID(window != NULL && mode <= LNV_FRAME_CONTINUOUS);
    if (lnv_app_enter_(window->app, "lnv_window_set_frame_mode") != LNV_OK) return;
    if (window->dead) return;
    window->mode = mode;
    window->dirty = true;
}

LnvResult lnv_window_set_material(LnvWindow *window, LnvWindowMaterial material)
{
    static const char fn[] = "lnv_window_set_material";
    LnvResult r;
    if (window == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_app_enter_(window->app, fn);
    if (r != LNV_OK) return r;
    if (window->dead) return lnv_context_fail(window->app->ctx, LNV_ERR_PRECONDITION, "%s: window already destroyed", fn);
    if (material > LNV_WINDOW_MATERIAL_TRANSIENT) {
        return lnv_context_fail(window->app->ctx, LNV_ERR_INVALID_ARGUMENT, "%s: unknown material %u", fn, (unsigned)material);
    }
    if (!window->material.can) {
        if (material == LNV_WINDOW_MATERIAL_NONE) return LNV_OK;
        return lnv_context_fail(window->app->ctx, LNV_ERR_PRECONDITION, "%s: the window was created without a material", fn);
    }
    window->material.want = material;
    window->dirty = true;
    return LNV_OK;
}

LnvWindowMaterial lnv_window_material(const LnvWindow *window)
{
    return window != NULL ? window->material.now : LNV_WINDOW_MATERIAL_NONE;
}

LnvResult lnv_window_set_color(LnvWindow *window, const LnvWindowColor *color)
{
    static const char fn[] = "lnv_window_set_color";
    LnvApp *app;
    LnvWindow *w;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL);
    app = window->app;
    r = lnv_app_enter_(app, fn);
    if (r != LNV_OK) return r;
    if (window->dead) return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "%s: the window is destroyed", fn);
    if (color != NULL && window->own_format) {
        return lnv_context_fail(app->ctx, LNV_ERR_PRECONDITION, "%s: the window was created with a format of its own", fn);
    }
    for (w = app->windows; w != NULL; w = w->next) {   /* and its floating windows */
        const bool first = w->color == NULL;
        if (w->dead || (w != window && !(w->is_floating_aux && w->owner_window == window))) continue;
        if (color != NULL) {
            r = lnv_app_attach_color_(app, w, color, fn);
            if (r != LNV_OK) return r;
        }
        if (w->color == NULL || (!first && w->color->want == color)) continue;
        w->color->want = color;
        w->color->lit = false;    /* the next frame finds out */
        w->color->off_ns = 0;
        w->color->stale = true;
        w->dirty = true;
        lnv_app_free_(w);
    }
    return LNV_OK;
}

LnvResult lnv_window_color_state(const LnvWindow *window, LnvWindowColorState *out_state)
{
    static const char fn[] = "lnv_window_color_state";
    LnvWindowDisplayColor d = lnv_window_display_color_init();
    LnvWindowColorState s = lnv_window_color_state_init();
    LnvContext *ctx;
    size_t n;
    LnvResult r;
    LNV_VERIFY_ARG(window != NULL && out_state != NULL);
    ctx = window->app->ctx;
    r = lnv_app_enter_(window->app, fn);
    if (r != LNV_OK) return r;
    if (out_state->size < (uint32_t)sizeof(uint32_t)) {
        return lnv_context_fail(ctx, LNV_ERR_INVALID_ARGUMENT, "%s: out_state->size %u is too small", fn, (unsigned)out_state->size);
    }
    if (window->dead) return lnv_context_fail(ctx, LNV_ERR_PRECONDITION, "%s: the window is destroyed", fn);
    r = lnv_platform_window_display_color(window->app->platform, window->pw, &d);
    if (r != LNV_OK) return r;
    s.display = d.kind;
    s.white_nits = d.white_nits;
    if (window->color != NULL) {
        s.active = window->color->active;
        s.color_space = window->color->space;
        s.headroom = lnv_app_color_headroom_(window->color);
    }
    n = (size_t)out_state->size < sizeof(s) ? (size_t)out_state->size : sizeof(s);
    s.size = (uint32_t)n;
    memcpy(out_state, &s, n);
    return LNV_OK;
}

LnvResult lnv_window_set_frame_rate_cap(LnvWindow *window, LnvFrameRateCapMode mode, float fps)
{
    LnvResult r;
    if (window == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_app_enter_(window->app, "lnv_window_set_frame_rate_cap");
    if (r != LNV_OK) return r;
    if (window->dead) {
        return lnv_context_fail(window->app->ctx, LNV_ERR_PRECONDITION,
                                "lnv_window_set_frame_rate_cap: window already destroyed");
    }
    if (!lnv_app_frame_cap_validate_(mode, fps)) {
        return lnv_context_fail(window->app->ctx, LNV_ERR_INVALID_ARGUMENT,
                                "lnv_window_set_frame_rate_cap: invalid cap (mode=%u, fps=%g)",
                                (unsigned)mode, (double)fps);
    }
    window->cap_mode = mode;
    window->cap_deferred = false;
    window->cap_wake_ns = 0;
    window->cap.next_target_ns = 0;
    if (mode == LNV_FRAME_RATE_CAP_NONE) {
        window->cap_fps = 0.0f;
        window->cap.period_ns = 0;
        window->cap.refresh_ns = 0;
    } else if (mode == LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY) {
        window->cap_fps = 0.0f;
        lnv_app_refresh_window_cap_(window->app, window);
    } else {
        window->cap_fps = fps;
        lnv_app_refresh_window_cap_(window->app, window);
        window->cap.period_ns = lnv_app_frame_cap_period_ns_(fps);
    }
    return LNV_OK;
}

LnvResult lnv_window_frame_rate_cap(const LnvWindow *window, LnvFrameRateCapMode *out_mode, float *out_fps)
{
    LnvResult r;
    if (window == NULL || (out_mode == NULL && out_fps == NULL)) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_app_enter_(window->app, "lnv_window_frame_rate_cap");
    if (r != LNV_OK) return r;
    if (window->dead) {
        return lnv_context_fail(window->app->ctx, LNV_ERR_PRECONDITION,
                                "lnv_window_frame_rate_cap: window already destroyed");
    }
    if (out_mode != NULL) *out_mode = window->cap_mode;
    if (out_fps != NULL) *out_fps = window->cap_fps;
    return LNV_OK;
}

LnvResult lnv_window_set_present_callback(LnvWindow *window, LnvPresentCallback callback, void *user)
{
    LnvResult r;
    if (window == NULL) return LNV_ERR_INVALID_ARGUMENT;
    r = lnv_app_enter_(window->app, "lnv_window_set_present_callback");
    if (r != LNV_OK) return r;
    if (window->dead) {
        return lnv_context_fail(window->app->ctx, LNV_ERR_PRECONDITION,
                                "lnv_window_set_present_callback: window already destroyed");
    }
    if ((callback == NULL || window->present_cb == NULL) && window->present_q.count > 0u) {   /* not of frames from before */
        lnv_app_present_queue_clear_(&window->present_q);
        if (window->back_again) window->dirty = true;                                          /* nobody would tell of the last one */
    }
    window->present_cb = callback;
    window->present_cb_user = (callback != NULL) ? user : NULL;
    lnv_app_sync_present_feedback_(window);
    return LNV_OK;
}

bool lnv_window_a11y_active(const LnvWindow *window)
{
    return window != NULL && !window->dead && window->a11y != NULL;
}

LnvResult lnv_app_set_has_back_stack(LnvApp *app, bool has_back_stack)
{
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_set_has_back_stack");
    if (r != LNV_OK) return r;
    app->has_back_stack = has_back_stack;
    lnv_app_sync_back_intercept_(app);
    return LNV_OK;
}

static LnvResult lnv_app_push_drop_(LnvApp *app, const LnvDropInput *in, LnvEventType type, const char *text)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = (uint32_t)in->window_id;
    ev.u.drop.x = type == LNV_EVENT_DROP_BEGIN ? 0.0f : in->position.x;
    ev.u.drop.y = type == LNV_EVENT_DROP_BEGIN ? 0.0f : in->position.y;
    ev.u.drop.text = text;
    return lnv_platform_push_event(app->platform, &ev);
}

/* The events that come without lnv_app_enable_drag_drop: one for every file, or for every line of a text that is not empty. */
static LnvResult lnv_app_push_drops_(LnvApp *app, const LnvDropInput *in)
{
    LnvResult r = lnv_app_push_drop_(app, in, LNV_EVENT_DROP_BEGIN, NULL);
    uint32_t i;
    if (r == LNV_OK) r = lnv_app_push_drop_(app, in, LNV_EVENT_DROP_POSITION, NULL);
    for (i = 0u; i < in->file_count && r == LNV_OK; ++i) r = lnv_app_push_drop_(app, in, LNV_EVENT_DROP_FILE, in->files[i]);
    if (in->type != NULL && strcmp(in->type, "text/uri-list") != 0) {
        LnvStrBuf line;
        size_t at = 0u;
        lnv_strbuf_init(&line, lnv_context_allocator(app->ctx));
        for (i = 0u; at < in->data_size && i < LNV_TRANSFER_MAX_FILES && r == LNV_OK;) {
            size_t end = at;
            while (end < in->data_size && in->data[end] != (uint8_t)'\n' && in->data[end] != (uint8_t)'\r') ++end;
            if (end > at) {
                lnv_strbuf_clear(&line);
                r = lnv_strbuf_append(&line, lnv_str_make((const char *)in->data + at, end - at));
                if (r == LNV_OK) r = lnv_app_push_drop_(app, in, LNV_EVENT_DROP_TEXT, lnv_strbuf_cstr(&line));
                ++i;
            }
            at = end + 1u;
        }
        lnv_strbuf_destroy(&line);
    }
    /* Also after an error: whoever has seen the first one waits for this one. */
    {
        const LnvResult last = lnv_app_push_drop_(app, in, LNV_EVENT_DROP_COMPLETE, NULL);
        return r != LNV_OK ? r : last;
    }
}

/* A drag of another program, or one that has left one of our windows, is over a window (RFC-0040 §6.1). The controls come first. */
static void lnv_app_on_drop_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    LnvApp *app = (LnvApp *)user;
    /* Closed while the drag was over it: its UI is still there, and has to hear that the drag has gone. */
    const bool leaves = in->phase == LNV_DROP_PHASE_LEAVE;
    LnvWindow *w = leaves ? lnv_app_find_any_(app, (uint32_t)in->window_id) : lnv_app_find_(app, (uint32_t)in->window_id);
    LnvWindow *owner = w != NULL && w->is_floating_aux ? w->owner_window : w;
    LnvAppDrag_ *drag = app->drag;
    const bool was_old = drag->drop_is_old;
    drag->drop_is_old = false;
    if (in->session != NULL && in->session != drag->session) return;   /* the application has given it to the platform: not for a UI */
    if (owner != NULL && (leaves || !owner->dead) && owner->ui != NULL && !lnv_ui_is_in_callback_for_app_(owner->ui)) {
        const LnvViewportId viewport = w->is_floating_aux ? w->viewport_id : LNV_VIEWPORT_MAIN;
        LnvDropInput ui_in = *in;
        if (was_old && in->phase == LNV_DROP_PHASE_DROP) ui_in.phase = LNV_DROP_PHASE_LEAVE;   /* this is not for the controls */
        (void)lnv_ui_drop_input(owner->ui, viewport, &ui_in, out);
        w = lnv_app_find_(app, (uint32_t)in->window_id);   /* a handler can have closed it */
    }
    if (w == NULL || out->action != LNV_DRAG_ACTION_NONE || (drag->flags & LNV_APP_DRAG_DROP_OLD_EVENTS) == 0u) return;
    if (in->session != NULL) return;
    if (in->phase == LNV_DROP_PHASE_OVER && (in->allowed & LNV_DRAG_ACTION_COPY) != 0u) {
        uint32_t i;
        for (i = 0u; i < in->type_count; ++i) {
            const bool files = strcmp(in->types[i], "text/uri-list") == 0;
            if (!files && (drag->drop_is_old || strcmp(in->types[i], "text/plain") != 0)) continue;
            drag->drop_is_old = true;
            out->action = LNV_DRAG_ACTION_COPY;
            out->type = i;
            if (files) break;                              /* they come before a text */
        }
    } else if (in->phase == LNV_DROP_PHASE_DROP && was_old && in->result == LNV_OK) {
        const LnvResult r = lnv_app_push_drops_(app, in);
        if (r == LNV_OK) out->action = LNV_DRAG_ACTION_COPY;
        else LNV_LOG_ERRORF(app->ctx, "app", "a drop on window %u is lost (%s)", (unsigned)w->id, lnv_result_name(r));
    }
}

void lnv_app_drop_for_test_(LnvApp *app, const LnvDropInput *in, LnvDropReply *out)
{
    out->action = LNV_DRAG_ACTION_NONE;
    out->type = 0u;
    lnv_app_on_drop_(app, in, out);
}

#if defined(LNV_APP_DRAGS_OUT_)
/* ---- Drags that leave a window (RFC-0040 §6.2). */

static LnvWindow *lnv_app_drag_window_(LnvWindow *owner, LnvViewportId viewport)
{
    return viewport == LNV_VIEWPORT_MAIN ? owner : lnv_app_find_floating_by_vp_(owner->app, owner, viewport);
}

static void lnv_app_drag_prepare_(void *user, LnvViewportId viewport)
{
    LnvWindow *owner = (LnvWindow *)user;
    lnv_app_drag_image_want_(&owner->app->drag->image, owner->app->device, owner->ui, viewport);
}

static bool lnv_app_drag_covered_(void *user, LnvViewportId viewport, LnvVec2 at, bool *out_ours)
{
    const LnvWindow *w = lnv_app_drag_window_((LnvWindow *)user, viewport);
    return w != NULL && lnv_app_covered_(w->pw, at, out_ours);
}

static LnvResult lnv_app_drag_start_(void *user, LnvViewportId viewport, const LnvDataOffer *offer, LnvDragAction allowed, void *session,
                                     uint64_t *out_drag_id)
{
    LnvWindow *owner = (LnvWindow *)user;
    LnvWindow *w = lnv_app_drag_window_(owner, viewport);
    LnvWindow *w2;
    LnvApp *app = owner->app;
    LnvAppDrag_ *drag = app->drag;
    LnvDragDesc d = lnv_drag_desc_default();
    LnvPlatformIcon picture;
    uint8_t *pixels;
    size_t bytes = 0u;
    LnvResult r;
    if (w == NULL || w->dead || owner->dead) return LNV_ERR_NOT_FOUND;
    /* It would run inside a frame, or nobody has heard yet how the last one ended. */
    if (app->in_frame || drag->holds_thread || drag->out_id != 0u) return LNV_ERR_BUSY;
    d.allowed_actions = allowed;
    d.offer = offer;
    d.session = session;
    pixels = drag->image.ui == owner->ui ? lnv_app_drag_image_read_(&drag->image, app->allocator, &bytes) : NULL;
    if (pixels != NULL) {
        const float scale = lnv_platform_window_content_scale(w->pw);
        picture.width = drag->image.width;
        picture.height = drag->image.height;
        picture.rgba8 = pixels;
        d.preview_icon = &picture;
        d.preview_hotspot_x_dip = (int32_t)(drag->image.hotspot.x / (scale > 0.0f ? scale : 1.0f) + 0.5f);
        d.preview_hotspot_y_dip = (int32_t)(drag->image.hotspot.y / (scale > 0.0f ? scale : 1.0f) + 0.5f);
    }
    drag->source = owner;
    drag->session = session;
    drag->holds_thread = true;
    drag->running = out_drag_id;           /* the UI has to know the number while it runs, to cancel it */
    drag->next_frame_ns = 0;
    /* The update that this is the end of has taken the preview away: that is to be seen now, not when the drag is over. */
    for (w2 = app->windows; w2 != NULL; w2 = w2->next) {
        if (w2 == owner || w2->owner_window == owner) w2->dirty = true;
    }
    app->depth++;                          /* also if the application updates the UI itself */
    r = lnv_platform_start_drag(app->platform, w->pw, &d, out_drag_id);
    app->depth--;
    drag->holds_thread = false;
    drag->held_thread = true;
    if (r != LNV_ERR_BUSY) lnv_app_drag_image_drop_(&drag->image);     /* else it is still wanted */
    lnv_free(app->allocator, pixels, bytes, 1u);
    drag->out_id = *out_drag_id;
    if (r != LNV_OK) {
        drag->source = NULL;
        drag->session = NULL;
    }
    return r;
}

static void lnv_app_drag_cancel_(void *user, uint64_t drag_id)
{
    LnvApp *app = ((LnvWindow *)user)->app;
    /* Afterwards the end is only waiting to be told; on async backends (Linux) the drag is still live in platform. */
    if ((app->drag->holds_thread && *app->drag->running == drag_id) ||
        (app->drag->out_id == drag_id && lnv_platform_active_drag_id_(app->platform) == drag_id)) {
        (void)lnv_platform_cancel_drag(app->platform, drag_id);
    }
}
#endif

static bool lnv_app_drag_finished_(LnvApp *app, const LnvDragOutEventData *end)
{
    LnvAppDrag_ *drag = app->drag;
    LnvWindow *source = drag->source;
    if (drag->out_id == 0u || drag->out_id != end->drag_id) return false;
    drag->out_id = 0u;
    drag->source = NULL;
    drag->session = NULL;
    if (source != NULL) {
        app->depth++;
        (void)lnv_ui_drag_out_finished(source->ui, end);
        app->depth--;
    }
    return true;
}

static LnvResult lnv_app_drag_enable_(LnvApp *app, LnvWindow *w)
{
    LnvUiDragHost host = lnv_ui_drag_host_default();
    LnvResult r;
    LNV_UNUSED(app);
    host.user = w;
#if defined(LNV_APP_DRAGS_OUT_)
    host.prepare = lnv_app_drag_prepare_;
    host.start = lnv_app_drag_start_;
    host.cancel = lnv_app_drag_cancel_;
#endif
    r = lnv_ui_enable_drag_drop(w->ui, host.start != NULL ? &host : NULL);
#if defined(LNV_APP_DRAGS_OUT_)
    if (r == LNV_OK) lnv_uidrag_set_covered_for_app_(w->ui, lnv_app_drag_covered_);
#endif
    return r;
}

LnvResult lnv_app_enable_drag_drop(LnvApp *app, LnvAppDragDropFlags flags)
{
    LnvAppDrag_ *drag;
    LnvWindow *w;
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_enable_drag_drop");
    if (r != LNV_OK) return r;
    if ((flags & ~LNV_APP_DRAG_DROP_OLD_EVENTS) != 0u) {
        return lnv_context_fail(app->ctx, LNV_ERR_INVALID_ARGUMENT, "lnv_app_enable_drag_drop: unknown flags");
    }
    drag = app->drag;
    if (drag == NULL) {
        drag = (LnvAppDrag_ *)lnv_alloc(app->allocator, sizeof(LnvAppDrag_), LNV_ALIGNOF(LnvAppDrag_));
        if (drag == NULL) return lnv_context_fail(app->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_app_enable_drag_drop: out of memory");
        memset(drag, 0, sizeof(*drag));
        drag->enable = lnv_app_drag_enable_;
        drag->finished = lnv_app_drag_finished_;
#if defined(LNV_APP_DRAGS_OUT_)
        drag->cancel = lnv_app_drag_cancel_;
        drag->draw_image = lnv_app_drag_image_draw_;
        drag->tidy_image = lnv_app_drag_image_tidy_;
#endif
        app->drag = drag;
    }
    for (w = app->windows; w != NULL; w = w->next) {
        if (w->dead || w->is_floating_aux || w->ui == NULL) continue;
        r = drag->enable(app, w);
        if (r != LNV_OK && r != LNV_ERR_ALREADY_EXISTS) return r;
    }
    drag->flags = flags;
    /* It has written into the log what is wrong. Without it there is no drag of another program, but everything else works. */
    r = lnv_platform_set_drop_handler(app->platform, lnv_app_on_drop_, app);
    return r == LNV_ERR_OUT_OF_MEMORY || r == LNV_ERR_PRECONDITION ? r : LNV_OK;
}

/* Give the date controls of `only`, or of all windows, the style of the system for `language`: all of them or, on error, none. */
static LnvResult lnv_app_apply_date_style_(LnvApp *app, const char *language, LnvWindow *only)
{
    LnvDateStyle style;
    LnvStrBuf text;
    LnvWindow *w;
    LnvResult r;
    memset(&style, 0, sizeof(style));
    style.size = (uint32_t)sizeof(style);
    lnv_strbuf_init(&text, app->allocator);
    r = lnv_platform_date_style(app->platform, language, &style, &text);
    if (r == LNV_ERR_NOT_FOUND || r == LNV_ERR_UNSUPPORTED) r = LNV_OK;   /* `style` is the default then, and it is in the log */
    if (r == LNV_ERR_IO && only != NULL) {   /* no reason to do without the new window */
        style = *lnv_date_style_default();
        r = LNV_OK;
    }
    for (w = only != NULL ? only : app->windows; r == LNV_OK && w != NULL; w = only != NULL ? NULL : w->next) {
        if (!w->dead && !w->is_floating_aux && w->ui != NULL) r = lnv_ui_date_style_prepare_(w->ui, &style, "lnv_app_set_date_language");
    }
    for (w = only != NULL ? only : app->windows; w != NULL; w = only != NULL ? NULL : w->next) {
        if (!w->dead && !w->is_floating_aux && w->ui != NULL) lnv_ui_date_style_finish_(w->ui, r == LNV_OK);
    }
    lnv_strbuf_destroy(&text);
    return r;
}

LnvResult lnv_app_set_date_language(LnvApp *app, const char *language)
{
    char *copy = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(app != NULL);
    r = lnv_app_enter_(app, "lnv_app_set_date_language");
    if (r != LNV_OK) return r;
    if (language != NULL) {
        copy = (char *)lnv_alloc(app->allocator, strlen(language) + 1u, 1u);
        if (copy == NULL) return lnv_context_fail(app->ctx, LNV_ERR_OUT_OF_MEMORY, "lnv_app_set_date_language: out of memory");
        memcpy(copy, language, strlen(language) + 1u);
    }
    r = lnv_app_apply_date_style_(app, copy, NULL);
    if (r != LNV_OK) {
        if (copy != NULL) lnv_free(app->allocator, copy, strlen(copy) + 1u, 1u);
        return r;
    }
    if (app->date_language != NULL) lnv_free(app->allocator, app->date_language, strlen(app->date_language) + 1u, 1u);
    app->date_language = copy;
    app->apply_date_style = lnv_app_apply_date_style_;
    return LNV_OK;
}

/* ==== Internal accessors for app_menu_bridge.c =============================================== */

LnvContext *lnv_app_get_ctx_internal_(const LnvApp *app) { return app->ctx; }
LnvPlatform *lnv_app_get_platform_internal_(const LnvApp *app) { return app->platform; }
const LnvAllocator *lnv_app_get_alloc_internal_(const LnvApp *app) { return app->allocator; }
const char *lnv_app_get_name_internal_(const LnvApp *app) { return app->app_name; }
LnvWindow *lnv_app_first_window_internal_(const LnvApp *app) { return app->windows; }
LnvWindow *lnv_app_next_window_internal_(const LnvWindow *w) { return w->next; }
LnvWindow *lnv_app_find_window_internal_(const LnvApp *app, uint32_t window_id) { return lnv_app_find_(app, window_id); }
uint32_t lnv_app_window_id_internal_(const LnvWindow *w) { return w->id; }
LnvUi *lnv_app_window_ui_internal_(const LnvWindow *w) { return w->ui; }
bool lnv_app_window_is_aux_or_dead_internal_(const LnvWindow *w) { return w->dead || w->is_floating_aux; }
LnvWindow *lnv_app_window_main_internal_(LnvWindow *w)
{
    LnvWindow *m = w->is_floating_aux ? w->owner_window : w;
    return (w->dead || m == NULL || m->dead) ? NULL : m;
}
bool lnv_app_window_updates_internal_(const LnvApp *app, const LnvWindow *w)
{
    return !app->lost && app->fatal == LNV_OK && lnv_app_ui_owner_has_drawable_(app, w);
}
uint32_t *lnv_app_window_menu_bar_seq_internal_(LnvWindow *w) { return &w->menu_bar_seq; }
uint32_t lnv_app_focused_window_id_internal_(const LnvApp *app) { return app->focused_window_id; }
LnvAppMenuBridge_ **lnv_app_menu_bridge_slot_(LnvApp *app) { return &app->menu_bridge; }
LnvResult lnv_app_enter_for_bridge_(const LnvApp *app, const char *fn) { return lnv_app_enter_(app, fn); }
bool lnv_app_busy_for_bridge_(const LnvApp *app) { return lnv_app_busy_(app); }
void lnv_app_hold_for_bridge_(LnvApp *app) { app->depth++; }
void lnv_app_release_for_bridge_(LnvApp *app)
{
    app->depth--;
    lnv_app_reap_(app);
}
