/*
 * Lunivect App - the Standalone glue: platform, one GPU device, windows with swapchains, the main
 * loop and frame scheduling (T1-APP-01, RFC-0003, 09-frame-scheduling).
 * SPDX-License-Identifier: MIT
 *
 * One LnvApp per process (it owns the SDL3 platform). Embedded programs do not use App: they drive
 * GPU (and later UI) from their own loop (05-context-and-embedding).
 *
 * Threading: every function must be called on the thread that created the app, except
 * lnv_app_quit and lnv_app_wake. Callbacks run on that thread.
 * Ownership: the caller owns the app and its windows; windows still alive when the app is
 * destroyed are destroyed with it (reported as leaks). Destroy the app before its context.
 * @stability stable
 */
#ifndef LUNIVECT_APP_H
#define LUNIVECT_APP_H

#include "lunivect/core.h"
#include "lunivect/gpu.h"
#include "lunivect/platform.h"
#include "lunivect/ui.h"

LNV_EXTERN_C_BEGIN

typedef struct LnvApp LnvApp;
typedef struct LnvWindow LnvWindow;

typedef uint32_t LnvFrameMode;
#define LNV_FRAME_ON_DEMAND 0u    /* render when requested: shown, resized, exposed, lnv_window_request_frame */
#define LNV_FRAME_CONTINUOUS 1u   /* render every display refresh */

/* What the frame callback records into. Valid only during the callback. */
typedef struct LnvAppFrame {
    LnvWindow *window;
    void *window_user;             /* LnvWindowDesc::user */
    LnvGpuDevice *device;
    LnvGpuCommandBuffer *cmd;      /* App submits it after the callback: do not submit it yourself */
    LnvGpuTexture target;          /* what to draw into, width x height: the back buffer, or with LnvWindowDesc::color a texture */
    LnvGpuFormat format;           /* of `target`. With LnvWindowDesc::color it can change from one frame to the next */
    uint32_t width, height;        /* pixels */
    float scale;                   /* pixels per DIP */
    uint64_t frame_number;         /* per window, from 1 */
    int64_t present_time_ns;       /* predicted time the frame appears (09 §4): sample animations at it */
    int64_t refresh_interval_ns;   /* estimated display refresh period */
    bool live_resize;              /* rendered from inside the system's modal resize loop */
    /* How to draw into `target` (RFC-0055): pass all three on in LnvRender2DTarget, and `encoding` in LnvR3dTarget. Without that a
     * window with more colours than sRGB is much too dark. */
    /** How `target` stores colours. @stability experimental */
    LnvGpuEncoding encoding;
    /** The brightness of white in cd/m2; 0 = not known. @stability experimental */
    float white_nits;
    /** How many times as bright as white the screen can be in this frame; 1 = no brighter. @stability experimental */
    float headroom;
} LnvAppFrame;

/* Both callbacks run on the app thread (the context's owner thread), only from inside lnv_app_run or
 * lnv_app_poll, including the system's live-resize loop that those calls pump. */
typedef struct LnvAppCallbacks {
    void *user;
    /*
     * Optional. Every platform event after App applied it to its own state, and App's own
     * LNV_EVENT_GPU_DEVICE_LOST / LNV_EVENT_GPU_DEVICE_RESTORED (window_id 0). Return true to skip
     * App's default action: WINDOW_CLOSE_REQUESTED hides the window (and quits when no window is
     * visible any more), QUIT_REQUESTED quits. LNV_EVENT_TERMINATING cannot be cancelled by returning
     * true and always exits the loop (KI-1110).
     */
    bool (*event)(void *user, LnvApp *app, const LnvEvent *event);
    /*
     * Optional when every window has LnvWindowDesc::ui == true; required for non-UI windows.
     * Record one frame of a window into frame->cmd (render passes on frame->target). For UI windows,
     * App runs this first (if non-NULL) and then draws the UI on top with LNV_GPU_LOAD_LOAD; when
     * NULL, App clears to the active theme's "window.background" token before drawing the UI.
     * Return true to get another frame (animation); otherwise an ON_DEMAND window sleeps until the
     * next request or UI deadline.
     */
    bool (*frame)(void *user, LnvApp *app, const LnvAppFrame *frame);
} LnvAppCallbacks;

/**
 * App-level automatic system preference flags (RFC-0026 §6.2).
 * High contrast, reduced motion and the size of text (where the system has one) default ON (opt out with NO_AUTO_*).
 * Accent color and RTL mirroring are opt-in so existing apps and Goldens never change unexpectedly.
 * @stability experimental
 */
typedef uint32_t LnvAppPrefsFlags;
#define LNV_APP_PREFS_NO_AUTO_HIGH_CONTRAST  0x1u
#define LNV_APP_PREFS_NO_AUTO_REDUCED_MOTION 0x2u
#define LNV_APP_PREFS_FOLLOW_SYSTEM_ACCENT   0x4u
#define LNV_APP_PREFS_FOLLOW_SYSTEM_RTL      0x8u
#define LNV_APP_PREFS_NO_AUTO_FONT_SCALE     0x10u     /* Android and iOS: text stays as large as the application has it */
#define LNV_APP_PREFS_NO_AUTO_AUDIO_INTERRUPT 0x20u    /* the function of lnv_app_set_audio_suspend_hook is not called */

typedef struct LnvAppDesc {
    uint32_t size;                      /* = sizeof(LnvAppDesc) */
    const char *app_name;               /* optional, copied */
    const LnvGpuDeviceDesc *gpu;        /* NULL = defaults */
    LnvAppCallbacks callbacks;
    uint32_t frame_stats_capacity;      /* frames kept for lnv_app_frame_stats, 88 bytes each; 0 = 600 */
    LnvTheme *theme;                    /* retained; NULL = follow system light/dark (built-in themes) */
    const LnvBuiltinThemeOptions *theme_options; /* NULL = default accent and density, which is COMFORTABLE on Android and iOS and
                                                  * REGULAR elsewhere; copied during create */
    LnvAppPrefsFlags prefs_flags;       /* tail extension (RFC-0026 §6.2, default 0; @stability experimental) */
    const LnvSingleInstanceDesc *single_instance; /* tail extension (RFC-0032 §2.2, NULL = disabled; @stability experimental) */
    const char *app_id;                 /* as LnvPlatformDesc::app_id; NULL = single_instance->app_id, if there is one (@stability experimental) */
} LnvAppDesc;

LNV_INLINE LnvAppDesc lnv_app_desc_default(void)
{
    LnvAppDesc d;
    d.size = (uint32_t)sizeof(LnvAppDesc);
    d.app_name = NULL;
    d.gpu = NULL;
    d.callbacks.user = NULL;
    d.callbacks.event = NULL;
    d.callbacks.frame = NULL;
    d.frame_stats_capacity = 0;
    d.theme = NULL;
    d.theme_options = NULL;
    d.prefs_flags = 0u;
    d.single_instance = NULL;
    d.app_id = NULL;
    return d;
}

/**
 * Create the platform (SDL3) and the GPU device.
 * If `desc->single_instance` is non-NULL, acquires the lock before initializing SDL or GPU; when a
 * primary instance is already running and forwarding succeeds, returns LNV_ERR_ALREADY_EXISTS with
 * `*out_app = NULL` so main() can exit 0 cleanly (RFC-0032 §2.2).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (desc->size too small, or a bad app_id), LNV_ERR_ALREADY_EXISTS (secondary
 *         single-instance forwarded to primary),
 *         LNV_ERR_TIMEOUT / LNV_ERR_ACCESS_DENIED / LNV_ERR_IO / LNV_ERR_LIMIT_EXCEEDED
 *         (propagated from lnv_single_instance_acquire when desc->single_instance is non-NULL),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, LNV_ERR_BUSY (an app or SDL3 platform exists),
 *         LNV_ERR_UNSUPPORTED (no platform backend with windows in this build, no display, or no GPU
 *         backend: the message says which), or the GPU device's error.
 * @ownership Caller owns the app; destroy it with lnv_app_destroy.
 * @thread owner thread of `ctx`; becomes the app's thread (SDL wants the main thread)
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_app_create(LnvContext *ctx, const LnvAppDesc *desc, LnvApp **out_app);
/** Destroys remaining windows (reported as leaks), the device and the platform. Accepts NULL. @thread app thread @ownership Consumes `app`. @return None. */
LNV_API void lnv_app_destroy(LnvApp *app);

/**
 * Run the main loop until lnv_app_quit, LNV_EVENT_TERMINATING (non-cancellable), a QUIT_REQUESTED
 * event, or the last visible window is closed (default actions, see LnvAppCallbacks::event).
 * Returns at once if there is no window.
 * @return LNV_OK; LNV_ERR_DEVICE_LOST (the device was lost and this backend cannot recover);
 *         LNV_ERR_PRECONDITION (called from inside a callback); LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `app`.
 * @thread app thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_app_run(LnvApp *app);
/**
 * One iteration without sleeping: handle the pending events and render the windows that need a
 * frame (rendering may still wait for the display, see lnv_gpu_swapchain_wait).
 * @param out_quit optional: true once the app should quit (always set after LNV_EVENT_TERMINATING).
 * @ownership Borrows `app`; writes optional `*out_quit`.
 * @return as lnv_app_run.
 * @thread app thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_app_poll(LnvApp *app, bool *out_quit);
/**
 * Make lnv_app_run return after the current iteration. On Windows and macOS a drag of a control that has left its window is cancelled for
 * that, within about 15 ms (macOS: when its picture has flown back, about 0.6 s); one that the application has begun itself with lnv_platform_start_drag is not (see lnv_platform_cancel_drag).
 * @thread any-thread
 * @ownership Borrows `app`.
 * @return None.
 */
LNV_API void lnv_app_quit(LnvApp *app);
/** Wake a sleeping lnv_app_run (e.g. after work on another thread changed what to draw). @thread any-thread @ownership Borrows `app`. @return None. */
LNV_API void lnv_app_wake(LnvApp *app);

/** Called by the app on its thread; `now_ns` is lnv_time_now_ns. @stability experimental */
typedef void (*LnvAppTimerFn)(LnvApp *app, int64_t now_ns, void *user);

/**
 * Call `fn` about every `interval_ns`, whatever becomes of the windows: also while they are minimized or covered, and in the background of
 * a phone for as long as the system lets the program run (RFC-0025 §8.5.2). It is for what has to go on without a picture: to look after
 * a player, to begin the next song. Not for animation, and no frame is drawn because of it. Calls that come too late are not made up for.
 * The app has one timer: another call replaces it, `fn` NULL ends it. Inside `fn` everything is allowed that is in LnvAppCallbacks::event.
 * @param interval_ns at least 1 ms, and 200 ms to 1 s for a player: each call wakes the processor
 * @thread app thread
 * @ownership Borrows `user` until the timer is replaced or ended, or the app is destroyed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_timer(LnvApp *app, int64_t interval_ns, LnvAppTimerFn fn, void *user);

/** Pause what plays (`suspend`), or let go on what was paused for that. @stability experimental */
typedef void (*LnvAppAudioSuspendFn)(void *user, bool suspend);

/**
 * Hear that the system takes the sound (RFC-0025 §8.5.2). An LnvAudioOutput stops and goes on by itself; this is for the player and its
 * buttons, which should show it. `fn(user, true)`: a call or an alarm begins, or the headphones are gone. `fn(user, false)`: it is over,
 * the system says to go on, and fn(user, true) came before; never after headphones. LnvAppCallbacks::event comes first: if it returns true
 * for LNV_EVENT_AUDIO_INTERRUPTION or LNV_EVENT_AUDIO_ROUTE_CHANGED, `fn` is not called. Desktops and Android send neither.
 * @thread app thread
 * @ownership Borrows `user` until `fn` is replaced (NULL: none) or the app is destroyed.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_audio_suspend_hook(LnvApp *app, LnvAppAudioSuspendFn fn, void *user);

/** Return the owning context of `app`. @thread app thread @ownership Borrowed from `app`. @return Non-NULL context pointer (or NULL if `app == NULL`). */
LNV_API LnvContext *lnv_app_context(const LnvApp *app);
/**
 * The platform App created: use it for clipboard, dialogs, displays, and to push LNV_EVENT_USER events.
 * On Android, `LnvApp` owns sync acks for `LNV_EVENT_SURFACE_DESTROYED` and `LNV_EVENT_DID_ENTER_BACKGROUND`;
 * if the application polls and consumes `LNV_EVENT_SURFACE_DESTROYED` directly from this platform, `LnvApp`
 * will not send the ack (which can block `onNativeWindowDestroyed` and trigger an ANR).
 * @thread app thread @ownership Borrowed from `app`. @return Platform pointer (or NULL if `app == NULL`).
 */
LNV_API LnvPlatform *lnv_app_platform(const LnvApp *app);
/** Return the GPU device owned by `app`. @thread app thread @ownership Borrowed from `app`. @return Device pointer (or NULL if `app == NULL`). */
LNV_API LnvGpuDevice *lnv_app_device(const LnvApp *app);

/**
 * Shared Render2D (one per GPU device), created with the first window that has a UI or LnvWindowDesc::color; NULL before that.
 * @return Borrowed LnvRender2D pointer, or NULL.
 * @ownership Owned by `app`; destroyed with it.
 * @thread app thread
 * @stability stable
 */
LNV_API LnvRender2D *lnv_app_render2d(LnvApp *app);

/**
 * Shared TextEngine created with the first UI window (with system fonts), or NULL before any UI window is created.
 * @return Borrowed LnvTextEngine pointer, or NULL.
 * @ownership Owned by `app`; destroyed after the last UI window.
 * @thread app thread
 * @stability stable
 */
LNV_API LnvTextEngine *lnv_app_text_engine(LnvApp *app);

/**
 * Set the theme applied to all UI windows (`NULL` follows the system light/dark preference using built-in themes).
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Retains `theme` if non-NULL; releases any previously retained app theme.
 * @thread app thread
 * @stability stable
 */
LNV_API LnvResult lnv_app_set_theme(LnvApp *app, LnvTheme *theme);

typedef struct LnvAppCounters {
    uint64_t wakeups;              /* loop iterations that slept and woke (B-IDLE) */
    uint64_t frames;               /* frames presented, all windows */
    uint64_t live_resize_frames;   /* of them, rendered inside a modal resize loop */
    uint64_t device_recoveries;
} LnvAppCounters;
/** Copy diagnostic loop counters into `*out_counters`. @thread app thread @ownership Borrows `app`; writes caller-owned `*out_counters`. @return None. */
LNV_API void lnv_app_counters(const LnvApp *app, LnvAppCounters *out_counters);

/* ==== Frame statistics (09 §10) =============================================================== */

#define LNV_FRAME_STATS_LIVE_RESIZE 0x1u

/* Times are lnv_time_now_ns, except gpu_time_ns which is a GPU duration from lnv_gpu_frame_timing
 * (RFC-0005; -1 when not measured yet or unsupported). When the image was seen is known only later than
 * this is written: lnv_window_set_present_callback tells it, with the same frame_number. */
typedef struct LnvFrameStats {
    uint32_t window_id;
    uint32_t flags;                     /* LNV_FRAME_STATS_* */
    uint64_t frame_number;              /* per window */
    int64_t t_wait_end_ns;              /* the swapchain had room (lnv_gpu_swapchain_wait returned) */
    int64_t t_input_ns;                 /* events were sampled */
    int64_t t_record_begin_ns;          /* the frame callback was called */
    int64_t t_record_end_ns;            /* it returned */
    int64_t t_submit_end_ns;
    int64_t t_present_end_ns;           /* lnv_gpu_swapchain_present returned (not when the image appeared) */
    int64_t t_present_predicted_ns;     /* LnvAppFrame::present_time_ns */
    int64_t gpu_time_ns;                /* -1 = not measured (yet) (RFC-0005) */
} LnvFrameStats;

/**
 * Copy up to `max` of the most recent frames, oldest first.
 * @ownership Borrows `app`; writes caller-owned `out`.
 * @return the number copied.
 * @thread app thread
 */
LNV_API uint32_t lnv_app_frame_stats(const LnvApp *app, LnvFrameStats *out, uint32_t max);
/**
 * Write every kept frame as CSV (a header line, then one line per frame, oldest first).
 * @ownership Borrows `app` and `path`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_IO, LNV_ERR_OUT_OF_MEMORY.
 * @thread app thread
 */
LNV_API LnvResult lnv_app_write_frame_stats_csv(const LnvApp *app, const char *path);

/* ==== Windows ================================================================================= */

/** Per-window software frame rate cap mode (RFC-0033 §2.1). @stability experimental */
typedef uint32_t LnvFrameRateCapMode;
#define LNV_FRAME_RATE_CAP_NONE           0u /* no extra software frame cap (default, zero overhead) */
#define LNV_FRAME_RATE_CAP_FOLLOW_DISPLAY 1u /* follow the refresh rate of the window's display */
#define LNV_FRAME_RATE_CAP_FIXED          2u /* cap to custom fps in [1.0f, 1000.0f] */

/**
 * How many colours, and how much light, a window may use (RFC-0055). Static, never freed. NULL stands for sRGB.
 * @stability experimental
 */
typedef struct LnvWindowColor LnvWindowColor;
/**
 * The colours that the display has, and light above white as long as something in the window needs it: HDR video, HDR pictures, and
 * colours brighter than white, drawn by the UI or with lnv_app_render2d. If you are not sure, use this one.
 * @return A static description. @ownership Never freed. @thread any-thread @stability experimental
 */
LNV_API const LnvWindowColor *lnv_window_color_auto(void);
/**
 * The colours that the display has, but nothing brighter than white.
 * @return A static description. @ownership Never freed. @thread any-thread @stability experimental
 */
LNV_API const LnvWindowColor *lnv_window_color_wide(void);
/**
 * The colours that the display has, and light above white all the time. On phones and Macs that costs power even while nothing uses
 * it. For windows that draw their light with a Render2D or Render3D of their own, which lnv_window_color_auto does not see.
 * @return A static description. @ownership Never freed. @thread any-thread @stability experimental
 */
LNV_API const LnvWindowColor *lnv_window_color_hdr(void);

typedef struct LnvWindowDesc {
    uint32_t size;                      /* = sizeof(LnvWindowDesc) */
    const char *title;                  /* UTF-8, copied */
    int32_t width, height;              /* DIP, > 0 */
    LnvPlatformWindowFlags flags;       /* LNV_PLATFORM_WINDOW_*; shown unless HIDDEN */
    LnvFrameMode frame_mode;
    LnvGpuPresentMode present_mode;     /* FIFO (vsync) is always supported */
    LnvGpuFormat format;                /* swapchain format; 0 = BGRA8_UNORM */
    void *user;                         /* LnvAppFrame::window_user */
    bool ui;                            /* App creates an LnvUi for this window (RFC-0011 §15.1) */
    /* Tail extensions (RFC-0026 §2.1, read via LNV_DESC_HAS; @stability experimental). */
    LnvWindow *parent;                  /* default NULL */
    int32_t min_width;                  /* default 0 (DIP) */
    int32_t min_height;                 /* default 0 (DIP) */
    int32_t max_width;                  /* default 0 (DIP) */
    int32_t max_height;                 /* default 0 (DIP) */
    /* Tail extensions (RFC-0033 §2.1, read via LNV_DESC_HAS; @stability experimental). */
    LnvFrameRateCapMode frame_rate_cap_mode; /* default LNV_FRAME_RATE_CAP_NONE */
    float frame_rate_cap_fps;           /* default 0.0f; used only when FIXED ([1.0f, 1000.0f]) */
    /* Tail extension (RFC-0054 §4, read via LNV_DESC_HAS; @stability experimental): what the system draws under the window. Where
     * the system or the GPU backend cannot do it the window is an ordinary one, which is not an error: lnv_window_material tells.
     * App does not draw the window background of the theme on it, except with a high-contrast theme, and gives it a light or a
     * dark look like the theme. A `callbacks.frame` clears the window with a transparent colour while it has a material. */
    LnvWindowMaterial material;         /* default LNV_WINDOW_MATERIAL_NONE */
    /* Tail extension (RFC-0055, read via LNV_DESC_HAS; @stability experimental): lnv_window_color_auto() for more colours than sRGB
     * and light above white where the display has them. App looks at the display, follows it when the window is moved or the user
     * changes a setting, and converts at the end of each frame. Where the display, the system or the GPU backend has no more than
     * sRGB the window is an ordinary one at no cost, which is not an error: lnv_window_color_state tells. `format` must be 0. The
     * floating windows of a DockSpace are like the window they belong to. */
    /** default NULL: sRGB. @stability experimental */
    const LnvWindowColor *color;
} LnvWindowDesc;

LNV_INLINE LnvWindowDesc lnv_window_desc_default(void)
{
    LnvWindowDesc d;
    d.size = (uint32_t)sizeof(LnvWindowDesc);
    d.title = "Lunivect";
    d.width = 800;
    d.height = 600;
    d.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    d.frame_mode = LNV_FRAME_ON_DEMAND;
    d.present_mode = LNV_GPU_PRESENT_FIFO;
    d.format = LNV_GPU_FORMAT_UNDEFINED;
    d.user = NULL;
    d.ui = false;
    d.parent = NULL;
    d.min_width = 0;
    d.min_height = 0;
    d.max_width = 0;
    d.max_height = 0;
    d.frame_rate_cap_mode = LNV_FRAME_RATE_CAP_NONE;
    d.frame_rate_cap_fps = 0.0f;
    d.material = LNV_WINDOW_MATERIAL_NONE;
    d.color = NULL;
    return d;
}

/**
 * Create a window with a swapchain; its first frame is requested.
 * Note: `LnvApp` implements the `create_floating_window` UI host callback so `DockSpace` floating
 * secondary viewports work automatically on desktop platforms.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or the
 *         error of the platform window or the swapchain (e.g. LNV_ERR_UNSUPPORTED for a present mode).
 * @ownership Destroy with lnv_window_destroy before the app.
 * @thread app thread
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_window_create(LnvApp *app, const LnvWindowDesc *desc, LnvWindow **out_window);
/**
 * Accepts NULL. Allowed inside callbacks (the window is then destroyed at the end of the iteration). While Windows runs a drag of a
 * control (lnv_app_enable_drag_drop) that end comes when the user lets go; until then the window is hidden.
 * @thread app thread
 * @ownership Consumes `window`.
 * @return None.
 */
LNV_API void lnv_window_destroy(LnvWindow *window);
/** The id in LnvEvent::window_id. @thread app thread @ownership Borrows `window`. @return Window id, or 0 if `window == NULL`. */
LNV_API uint32_t lnv_window_id(const LnvWindow *window);
/** The live window with this id, or NULL. @thread app thread @ownership Borrowed from `app`. @return Window pointer or NULL. */
LNV_API LnvWindow *lnv_window_from_id(LnvApp *app, uint32_t id);
/** The platform window, for lnv_platform_window_* (title, size, cursor, text input). Do not destroy it. @thread app thread @ownership Borrowed from `window`. @return Platform window pointer or NULL. */
LNV_API LnvPlatformWindow *lnv_window_platform(const LnvWindow *window);
/**
 * The LnvUi hosted by this window, or NULL unless LnvWindowDesc::ui was true.
 * @return Borrowed LnvUi pointer, or NULL.
 * @ownership Owned by `window`; destroyed when `window` is destroyed. Do not destroy it directly.
 * @thread app thread
 * @stability stable
 */
LNV_API LnvUi *lnv_window_ui(const LnvWindow *window);
/** Return `LnvWindowDesc::user` stored on `window`. @thread app thread @ownership Borrowed from caller. @return User pointer or NULL. */
LNV_API void *lnv_window_user(const LnvWindow *window);
/** Render the window in the next iteration (and wake the loop). @thread app thread @ownership Borrows `window`. @return None. */
LNV_API void lnv_window_request_frame(LnvWindow *window);
/** Set window frame scheduling mode. @thread app thread @ownership Borrows `window`. @return None. */
LNV_API void lnv_window_set_frame_mode(LnvWindow *window, LnvFrameMode mode);

/**
 * Give the window another material, or none, from its next frame on (RFC-0054 §4).
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT (NULL, or an unknown material); LNV_ERR_PRECONDITION: the window was created without
 *         LnvWindowDesc::material, or where there are no materials, or is already destroyed; LNV_ERR_WRONG_THREAD.
 *         LNV_WINDOW_MATERIAL_NONE is LNV_OK for every live window.
 * @ownership Borrows `window`.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_material(LnvWindow *window, LnvWindowMaterial material);
/**
 * The material that the window has now: LNV_WINDOW_MATERIAL_NONE where the system or the GPU backend has none, and in a window with
 * LnvWindowDesc::ui while the theme is one with high contrast. A `callbacks.frame` that clears the window asks for this: with a
 * material it clears with a transparent colour, without one with an opaque colour.
 * @return The material; LNV_WINDOW_MATERIAL_NONE for NULL.
 * @ownership Borrows `window`.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvWindowMaterial lnv_window_material(const LnvWindow *window);

/**
 * Give the window more or fewer colours (RFC-0055): what LnvWindowDesc::color does, from the next frame on. NULL: sRGB again.
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT (NULL window); LNV_ERR_PRECONDITION: the window was created with a LnvWindowDesc::format of
 *         its own, or is already destroyed; LNV_ERR_OUT_OF_MEMORY; LNV_ERR_WRONG_THREAD; or the error of creating the Render2D that
 *         converts the frames.
 * @ownership Borrows `window`; `color` is static.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_color(LnvWindow *window, const LnvWindowColor *color);

/** What a window has of what it has asked for. @stability experimental */
typedef struct LnvWindowColorState {
    uint32_t size;                      /* = sizeof(LnvWindowColorState) */
    LnvDisplayColor display;            /* what the display has */
    LnvDisplayColor active;             /* what the window uses: SRGB, WIDE or HDR */
    LnvGpuColorSpace color_space;       /* of its swapchain */
    float white_nits;                   /* the brightness of white in cd/m2; 0 = not known */
    float headroom;                     /* times white; 1 unless `active` is HDR */
} LnvWindowColorState;

/** A state with its size set. @stability experimental */
LNV_INLINE LnvWindowColorState lnv_window_color_state_init(void)
{
    LnvWindowColorState s;
    s.size = (uint32_t)sizeof(LnvWindowColorState);
    s.display = LNV_DISPLAY_COLOR_UNKNOWN;
    s.active = LNV_DISPLAY_COLOR_SRGB;
    s.color_space = LNV_GPU_COLOR_SPACE_SRGB;
    s.white_nits = 0.0f;
    s.headroom = 1.0f;
    return s;
}

/**
 * What the display of the window can show, and what the window makes of it: `active` is as of its last frame.
 * @param out_state `size` must be set (lnv_window_color_state_init); the rest is written, as far as `size` goes.
 * @return LNV_OK; LNV_ERR_INVALID_ARGUMENT; LNV_ERR_PRECONDITION: the window is already destroyed; LNV_ERR_WRONG_THREAD.
 * @ownership Borrows `window`; writes caller-owned `*out_state`.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_color_state(const LnvWindow *window, LnvWindowColorState *out_state);

/**
 * Set per-window frame rate cap (overrides default LNV_FRAME_RATE_CAP_NONE; RFC-0033 §2.1).
 * When `mode != LNV_FRAME_RATE_CAP_FIXED`, `fps` is ignored.
 * On FIFO swapchains, non-divisible targets (e.g. 90 fps on 120 Hz) snap to the nearest vblank
 * via predicted presentation time without altering the swapchain `present_mode`; targets within
 * 1% of an integer multiple of the display refresh period lock to that multiple (e.g. 60 fps on
 * 59.94 Hz or 119.88 Hz displays snaps to 59.94 fps; k == 1 delegates pacing to the swapchain).
 * @ownership Borrows `window`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL, unknown mode, or invalid `fps` when FIXED),
 *         LNV_ERR_PRECONDITION (`window` already destroyed), or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_frame_rate_cap(LnvWindow *window,
                                                LnvFrameRateCapMode mode,
                                                float fps);

/**
 * Query the current frame rate cap configured on `window` (RFC-0033 §2.1).
 * @ownership Borrows `window`; writes non-NULL `out_mode` and/or `out_fps`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL `window`, or both outputs NULL),
 *         LNV_ERR_PRECONDITION (`window` already destroyed), or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_frame_rate_cap(const LnvWindow *window,
                                            LnvFrameRateCapMode *out_mode,
                                            float *out_fps);

/**
 * Flags describing an `LnvPresentInfo` presentation feedback record (RFC-0033 §2.2).
 * @stability experimental
 */
typedef uint32_t LnvPresentInfoFlags;
#define LNV_PRESENT_INFO_DISPLAY_TIME_VALID (1u << 0) /* actual_display_ns comes from hardware/OS timing */
#define LNV_PRESENT_INFO_DROPPED            (1u << 1) /* backend reported frame dropped or superseded */

/**
 * Per-frame presentation notification payload delivered by `LnvPresentCallback` (RFC-0033 §2.2).
 * Naturally aligned, zero internal or trailing padding (48 bytes).
 * @stability experimental
 */
typedef struct LnvPresentInfo {
    uint32_t size;                 /* = sizeof(LnvPresentInfo) */
    uint32_t window_id;
    uint32_t flags;                /* LnvPresentInfoFlags */
    uint32_t reserved;             /* must be 0; eliminates trailing padding */
    uint64_t frame_number;         /* matches LnvFrameStats::frame_number (monotonic per window) */
    int64_t t_submit_end_ns;       /* lnv_gpu_swapchain_present return time (lnv_time_now_ns domain) */
    int64_t actual_display_ns;     /* valid only when flags & DISPLAY_TIME_VALID; otherwise -1 */
    int64_t refresh_period_ns;     /* target or display refresh period; 0 if unknown */
} LnvPresentInfo;

LNV_STATIC_ASSERT(sizeof(LnvPresentInfo) == 48u, "LnvPresentInfo must be 48 bytes with zero padding");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, size) == 0u, "LnvPresentInfo.size offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, window_id) == 4u, "LnvPresentInfo.window_id offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, flags) == 8u, "LnvPresentInfo.flags offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, reserved) == 12u, "LnvPresentInfo.reserved offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, frame_number) == 16u, "LnvPresentInfo.frame_number offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, t_submit_end_ns) == 24u, "LnvPresentInfo.t_submit_end_ns offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, actual_display_ns) == 32u, "LnvPresentInfo.actual_display_ns offset");
LNV_STATIC_ASSERT(offsetof(LnvPresentInfo, refresh_period_ns) == 40u, "LnvPresentInfo.refresh_period_ns offset");

/**
 * Callback invoked on the app thread once per presented frame in ascending `frame_number` order (RFC-0033 §2.2).
 * `info` is valid only for the duration of the call.
 * @stability experimental
 */
typedef void (*LnvPresentCallback)(const LnvPresentInfo *info, void *user);

/**
 * Register or clear (`callback == NULL`) the per-window present notification callback (RFC-0033 §2.2).
 * Invoked on the app thread strictly once per presented frame, in ascending `frame_number` order.
 * Backends without deferred timestamps invoke right after `lnv_gpu_swapchain_present` returns (outside
 * the GPU frame) with `actual_display_ns = -1` and `LNV_PRESENT_INFO_DISPLAY_TIME_VALID` clear.
 * Backends with deferred timestamps (D3D11, D3D12, Metal; on Android also Vulkan with VK_GOOGLE_display_timing and
 * GLES3 with EGL_ANDROID_get_frame_timestamps) invoke when feedback arrives, or with `actual_display_ns = -1` when an
 * ordered later frame arrives first, or once nothing was said for `min(4 * monitor_refresh_ns, 100 ms)` after the last
 * frame, or after the tenth one that followed. Vulkan on Android speaks of a frame only with the fifth to eighth after
 * it, and so never of the last ones of an animation. Vulkan and GLES3 elsewhere report no deferred timestamps.
 * Re-entrancy: calling `lnv_window_destroy` / `lnv_window_set_present_callback` inside the callback
 * follows `LnvApp`'s existing `app->depth` deferred-destroy rules.
 * @ownership Borrows `window` and `user`; `info` is valid only for the duration of the call.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (NULL `window`),
 *         LNV_ERR_PRECONDITION (`window` already destroyed), or LNV_ERR_WRONG_THREAD.
 * @thread app thread
 * @stability experimental
 */
LNV_API LnvResult lnv_window_set_present_callback(LnvWindow *window,
                                                  LnvPresentCallback callback,
                                                  void *user);

/**
 * Return whether the OS accessibility bridge (Windows UIA) is currently active on `window` (RFC-0017 §4.1).
 * Returns false on platforms without a bridge, when LNV_PLATFORM_WINDOW_NO_A11Y is set, when
 * UIAutomationCore.dll is unavailable, or when the UI thread was already initialized as MTA
 * (RPC_E_CHANGED_MODE).
 * @return true if the OS accessibility bridge is active on `window`, false otherwise.
 * @ownership Borrows `window`.
 * @thread app thread
 * @stability stable
 */
LNV_API bool lnv_window_a11y_active(const LnvWindow *window);

/* ==== Optional embedded Win32 UIA helper (RFC-0017 §5) ========================================= */

typedef struct LnvA11yWin32Bridge LnvA11yWin32Bridge;

/**
 * Attach the built-in Windows UIA accessibility bridge to `ui` and host `hwnd` (RFC-0017 §5).
 * Caller thread must be the `ui` owner thread and compatible with COM STA:
 *  - If COM is not yet initialized on the calling thread, this function initializes it as STA
 *    (`COINIT_APARTMENTTHREADED`) and balances it with `CoUninitialize` in `lnv_a11y_win32_destroy`.
 *  - If the thread is already initialized as STA, the existing apartment is reused without uninitializing it.
 *    Hosts that create and destroy multiple bridges sequentially on the same thread after serving UIA clients
 *    should keep an outer STA (`OleInitialize`) alive for the thread lifetime so UIAutomationCore does not
 *    lose its per-thread marshaling state when the STA reference count reaches zero.
 *  - If the thread is already initialized as MTA (`RPC_E_CHANGED_MODE`), returns `LNV_ERR_PRECONDITION`.
 * On non-Windows platforms or when UIAutomationCore.dll is unavailable, returns `LNV_ERR_UNSUPPORTED`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION, LNV_ERR_UNSUPPORTED,
 *         LNV_ERR_OUT_OF_MEMORY, or LNV_ERR_WRONG_THREAD.
 * @ownership Caller owns `*out_bridge`; destroy with lnv_a11y_win32_destroy before `ui` and `hwnd`.
 * @thread ui owner thread (STA)
 * @stability stable
 */
LNV_MUST_CHECK LNV_API LnvResult lnv_a11y_win32_create(LnvUi *ui, void *hwnd, LnvA11yWin32Bridge **out_bridge);

/**
 * Forward a Win32 WM_GETOBJECT message to `bridge` (RFC-0017 §5).
 * Returns the LRESULT from UiaReturnRawElementProvider when `(LONG)lparam == (LONG)UiaRootObjectId`,
 * or 0 to fall through to DefWindowProc.
 * @return Platform LRESULT (0 = fall through).
 * @ownership Borrows `bridge`.
 * @thread ui owner thread
 * @stability stable
 */
LNV_API intptr_t lnv_a11y_win32_handle_get_object(LnvA11yWin32Bridge *bridge, uintptr_t wparam, intptr_t lparam);

/**
 * Detach any semantic observer, disconnect every live UIA provider belonging to this window via
 * UiaDisconnectProvider (never UiaDisconnectAllProviders), and destroy `bridge`. Accepts NULL.
 * @return None.
 * @ownership Consumes `bridge`.
 * @thread ui owner thread
 * @stability stable
 */
LNV_API void lnv_a11y_win32_destroy(LnvA11yWin32Bridge *bridge);

/**
 * Declare whether the application currently holds an internal back-navigation stack (RFC-0025 §6).
 * `LnvApp` computes platform intercept state automatically as:
 *     intercept = (ui_has_open_popup_or_overlay) || (app_has_back_stack)
 * and updates `lnv_platform_window_set_back_intercept` whenever either term changes.
 * @thread app-thread
 * @ownership Borrows `app`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, or LNV_ERR_WRONG_THREAD.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_has_back_stack(LnvApp *app, bool has_back_stack);

/** @stability experimental */
typedef uint32_t LnvAppDragDropFlags;
#define LNV_APP_DRAG_DROP_OLD_EVENTS 0x1u  /* files and text that no control takes still arrive as LNV_EVENT_DROP_* */

/**
 * Turn on drag and drop for every window of the application, also for windows that are created later (RFC-0040, the
 * functions are in ui_drag.h). Call it once, before or after creating windows; calling it again changes the flags.
 * Programs that never call it (or lnv_ui_enable_drag_drop) do not contain the code, and get LNV_EVENT_DROP_* as before.
 *
 * What there is now: dragging between the controls of a window, and on Windows and macOS also between the windows of the application and
 * from and to other programs. On Linux X11 drags of other programs arrive at the controls, too. Elsewhere than on Windows and macOS, and
 * on Windows with a finger or a pen, a drag cannot leave its window yet.
 *
 * On Windows and macOS a drag that has left its window holds this thread until the button is released. Everything goes on inside of it, as when the
 * user pulls at the border of a window: events that were waiting, updates and frames. A window that is destroyed meanwhile ends the drag that
 * comes from it. LNV_EVENT_DRAG_OUT_COMPLETE only comes for drags of lnv_platform_start_drag that the application starts itself; such a
 * drag has no LnvDragDesc.session that a control could understand, so with one no control takes it.
 *
 * On Windows, macOS and Linux X11 LNV_EVENT_DROP_* do not come any more, and what no control takes is refused. With LNV_APP_DRAG_DROP_OLD_EVENTS files and
 * text that no control takes are accepted as a copy, and when they are dropped the events come in the usual order: _BEGIN,
 * _POSITION, one _FILE for every file or one _TEXT for every line, _COMPLETE. On other systems nothing arrives from other programs at
 * the controls yet, and the events come as before, with and without the flag.
 * @thread main-thread
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (a UI can only be read now), LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_WRONG_THREAD. A platform that cannot exchange drags with other programs is not an error.
 * @ownership Borrows `app`.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_enable_drag_drop(LnvApp *app, LnvAppDragDropFlags flags);

/**
 * Let the date controls of all windows, also of those created later, write dates as the system does in `language`, and
 * follow the system when its settings change. Call it again when your program changes its own language.
 * Without this call the controls use English names and ISO order, and programs do not contain the code that asks the system.
 * @param language BCP 47, or NULL for the regional settings of the user. Pass the language of your interface if the user
 *        can choose it in your program: otherwise the names of the months may be in another language than the rest.
 * @return LNV_OK (also if the system does not know the language: the default stays, with a message in the log),
 *         LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (a UI can only be read now), LNV_ERR_OUT_OF_MEMORY,
 *         LNV_ERR_IO (the system does not answer), LNV_ERR_WRONG_THREAD. On error every window keeps the style that it had.
 * @ownership Copies `language`.
 * @thread main-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_date_language(LnvApp *app, const char *language);

typedef struct LnvMenuModel LnvMenuModel;

/**
 * Attach an application-wide declarative menu model to `app` (write once, run on all three desktops).
 * - On Windows / Linux (`caps_ex.app_menu == false`): binds `model` to every `MenuBar` widget in the UI
 *   windows, also to those created later. A `MenuBar` to which the application gave a model of its own
 *   with `lnv_menu_bar_set_model` keeps it. The library NEVER injects nodes into the user's UI
 *   tree; if a UI window has no `MenuBar` node, no in-window menu is rendered and a single warning
 *   is logged once per window.
 * - On macOS (`caps_ex.app_menu == true`): hides in-window `MenuBar` nodes whose
 *   `autoHideOnNativeAppMenu` is true, translates `model` + active window's `LnvUi` commands into
 *   `lnv_platform_set_app_menu`, incrementally updates enabled/checked via
 *   `lnv_platform_app_menu_set_item_state`, and dispatches `LNV_EVENT_APP_MENU_ACTIVATED` once
 *   (honoring RFC-0026 §7.1 target_window_id and focus/document version guards). Changes of the model,
 *   the commands, the focus and the window in front reach the native menu together, after the events
 *   that are waiting.
 * Destroying `model` automatically unbinds `app`. Passing `model == NULL` unbinds and restores
 * default macOS menu / clears bound `MenuBar`s.
 * When the platform refuses the menu (macOS adds an application menu, so 32 top menus are one too many)
 * or memory runs out while binding, the error is returned but `model` stays attached: `MenuBar`s without
 * a native menu stay visible and show it, and a `MenuBar` that could not be bound is tried again.
 * @thread app-thread
 * @ownership Borrows `app` and `model`.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT, LNV_ERR_PRECONDITION (inside callback),
 *         LNV_ERR_OUT_OF_MEMORY, LNV_ERR_WRONG_THREAD, or platform error.
 * @stability experimental
 */
LNV_API LnvResult lnv_app_set_menu_model(LnvApp *app, const LnvMenuModel *model);

LNV_EXTERN_C_END

#endif /* LUNIVECT_APP_H */
