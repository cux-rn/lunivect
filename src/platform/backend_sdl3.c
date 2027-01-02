/*
 * Lunivect Platform - the SDL3 backend (T1-PLAT-01, ADR-0004, RFC-0002): Windows, macOS, Linux
 * (X11 and Wayland).
 * SPDX-License-Identifier: MIT
 *
 * Coordinates: SDL's window coordinates are pixels on Windows and X11 and points on macOS; its
 * "display scale" is pixels per DIP and its "pixel density" pixels per window coordinate, so
 * window coordinates per DIP = display scale / pixel density.
 * Timestamps: SDL stamps events with SDL_GetTicksNS when it receives them; how old an event is by
 * that clock, taken from lnv_time_now_ns, is its time (LNV_EVENT_TIME_RECEIVED). The two clocks do
 * not run at the same speed on Linux, so an offset measured once would not stay right (KI-2143).
 * File dialogs: SDL may call back on another thread, so the callback only packs the result and
 * posts it as an SDL event; the platform thread turns it into LNV_EVENT_FILE_DIALOG.
 */
#include "drop_in.h"

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <windowsx.h>
#  include <commctrl.h>
#  include <dwmapi.h>
#  include "window_material_win32.h"
#endif

#include <SDL3/SDL.h>

#include <limits.h>
#include <math.h>
#include <string.h>
#if defined(__APPLE__)
#  include "window_cocoa.h"
#  include <CoreFoundation/CoreFoundation.h>
#  include <TargetConditionals.h>
#  if defined(TARGET_OS_OSX) && TARGET_OS_OSX
#    include <IOKit/pwr_mgt/IOPMLib.h>
#  endif
#endif
#if defined(__linux__)
#  include <dlfcn.h>
#  include <stdlib.h>
#  if !defined(__ANDROID__)
#    include "x11_internal.h"
#    include "wayland_internal.h"
#  endif
#endif

/* One SDL platform per process: SDL keeps process-wide state. */
static LnvAtomicU32 lnv_sdl_in_use_;

#if defined(_WIN32)
#  define LNV_WIN32_OVERLAY_CLASS_ L"LunivectOverlayWindow"
#endif

typedef struct LnvSdlWindow_ {
    SDL_Window *win;
    SDL_MetalView metal_view;          /* macOS */
#if defined(__APPLE__)
    void *nswindow;
    void *back;                        /* lnv_cocoa_back_watch_ */
    LnvCocoaGround_ ground;            /* of a window that is seen through (RFC-0030, RFC-0054) */
    void *panel;                       /* the same window as nswindow, if Platform has made it: NO_ACTIVATE */
    bool panel_after_parent;           /* as destroy_owned_after_parent */
    bool pulled;                       /* the user pulls at the border: lnv_cocoa_layer_pulled_ */
    bool pulled_drawn;                 /* and there has been a frame for where it is now */
#endif
#if defined(_WIN32)
    HWND hwnd;
    HWND owned_hwnd;                   /* non-NULL when Platform created the HWND (SDL_WINDOW_EXTERNAL) */
    void *overlay_state;               /* LnvWin32OverlayState_* attached as HWND prop */
    bool win32_subclass;
    bool nc_tracking;
    bool is_transparent;               /* WS_EX_NOREDIRECTIONBITMAP set at creation (RFC-0030) */
    bool is_no_activate;               /* WS_EX_NOACTIVATE + SW_SHOWNOACTIVATE + MA_NOACTIVATE */
    bool orig_ex_layered;              /* whether WS_EX_LAYERED was set prior to click-through/opacity */
    bool has_layered_alpha;            /* true when non-transparent window uses SetLayeredWindowAttributes */
    bool destroy_owned_after_parent;   /* defer child owned_hwnd destroy until after parent SDL_DestroyWindow */
#elif defined(__linux__) && !defined(__ANDROID__)
    void *owned_x11_dpy;               /* SDL's X11 Display* owning our 32-bit ARGB external window */
    unsigned long owned_x11_win;       /* destroyed after SDL_DestroyWindow (SDL skips SDL_WINDOW_EXTERNAL) */
    unsigned long owned_x11_cmap;
#endif
    bool custom_chrome;
    bool applying_size_limits;         /* re-entrancy guard while re-applying DIP min/max limits */
    int32_t last_w, last_h, last_pw, last_ph;   /* last size reported in a RESIZED event */
    float last_scale;
    float last_coords_per_dip;
    float scale_override_for_test;     /* > 0 only in conformance tests simulating mixed-DPI transitions */
} LnvSdlWindow_;

#if !defined(_WIN32) && !defined(__APPLE__)
typedef struct LnvSdlClipSnapshot_ LnvSdlClipSnapshot_;
#endif

#if defined(__linux__) && !defined(__ANDROID__)
typedef struct LnvSdlDragOutHooks_ {
    void (*pump)(LnvPlatform *p, void *state);
    void (*destroy)(LnvPlatform *p, void *state);
    LnvResult (*cancel)(LnvPlatform *p, void *state, uint64_t drag_id);
    void (*cleanup)(LnvPlatform *p, void *state, uint64_t drag_id);
    unsigned long (*x11_owner_win)(const void *state);
} LnvSdlDragOutHooks_;
#endif

typedef struct LnvSdl_ {
    Uint32 wake_type;                  /* SDL event type posted by lnv_platform_wake */
    Uint32 dialog_type;                /* SDL event type carrying a dialog result */
    int64_t last_event_ns;             /* the time of the last event, on the clock of lnv_time_now_ns */
    SDL_Cursor *cursors[LNV_CURSOR_COUNT];
    float pen_pressure;
    uint32_t detach_fail_mask_for_test;
    void *sys_prefs_state;
#if defined(__linux__) && !defined(__ANDROID__)
    void *dbus_state;                  /* shared LnvLinuxDBus_ for system_prefs + MPRIS2 */
    bool is_wayland;
    LnvSdlDragOutHooks_ drag_hooks;    /* installed on first lnv_platform_start_drag (KI-2408) */
#endif
    void *drag_state;                  /* Cocoa / X11 / Wayland outgoing drag state */
    void *app_menu_state;
    LnvSystemPrefs last_sys_prefs;
    bool has_last_sys_prefs;
#if defined(_WIN32)
    HANDLE win32_power_req;
    bool win32_sys_awake;
    HANDLE wait_timer;                 /* lazy CREATE_WAITABLE_TIMER_HIGH_RESOLUTION (KI-1112) */
    HANDLE wake_event;                 /* manual-reset event signaled by lnv_sdl_wake */
    bool wait_timer_init_failed;
    LnvPlatformWindow *presize_window; /* set while the live-resize callback draws ahead of WM_SIZING */
    int presize_w, presize_h;          /* the client size, in pixels, that window is about to take */
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    IOPMAssertionID keep_awake_id;
    bool has_keep_awake_id;
    char **opened;                     /* what the Finder has asked for, until the next lnv_sdl_opened_send_ */
    uint32_t opened_count, opened_cap;
#endif
    bool ss_disabled;
    int64_t last_precise_wheel_ns;     /* see lnv_platform_measure_wheel_ */
    uint32_t pinch_window;             /* id of the window that a pinch on a touchpad has begun in; 0 = there is none */
    float pinch_total;                 /* see lnv_platform_measure_pinch_ */
#if !defined(_WIN32) && !defined(__APPLE__)
    LnvSdlClipSnapshot_ *active_clip_snap;
#endif
} LnvSdl_;

/* A dialog request; filters must stay valid until SDL calls back. Allocated with SDL_malloc. */
typedef struct LnvSdlDialog_ LnvSdlDialog_;

/* A dialog result posted from SDL's callback: header, then the paths (NUL-separated). */
typedef struct LnvSdlDialogResult_ {
    LnvSdlDialog_ *request;
    int filter;
    int count;                         /* -1: the dialog failed */
    bool embedded;                     /* true: lives in LnvSdlDialog_::fallback_result (do not SDL_free) */
    char error[200];
} LnvSdlDialogResult_;

struct LnvSdlDialog_ {
    uint64_t request_id;
    Uint32 event_type;                 /* LnvSdl_::dialog_type, for the callback */
#if defined(_WIN32)
    DWORD owner_tid;                   /* main thread id for PostThreadMessageW wake */
#endif
    int filter_count;
    SDL_DialogFileFilter *filters;     /* points into `strings` */
    char *strings;
    LnvSdlDialogResult_ fallback_result; /* pre-reserved OOM/overflow result so apps are never stranded */
};

static LnvSdl_ *lnv_sdl_(LnvPlatform *p) { return (LnvSdl_ *)p->be_state; }
static const LnvSdl_ *lnv_sdl_const_(const LnvPlatform *p) { return (const LnvSdl_ *)p->be_state; }
static LnvSdlWindow_ *lnv_sdl_win_(const LnvPlatformWindow *w) { return (LnvSdlWindow_ *)w->backend; }

static LnvResult lnv_sdl_fail_(const LnvPlatform *p, LnvResult r, const char *what)
{
    const char *why = SDL_GetError();
    /* SDL does not always set an error (Wayland without a seat fails the clipboard silently). */
    return lnv_platform_fail_(p, r, "SDL3: %s failed: %s", what, why != NULL && why[0] != '\0' ? why : "SDL gave no reason");
}

/* Window coordinates per DIP. */
static float lnv_sdl_coords_per_dip_(SDL_Window *win)
{
    float scale, density;
#if defined(__linux__) && !defined(__ANDROID__)
    /* On Wayland with SDL_WINDOW_HIGH_PIXEL_DENSITY (when SCALE_TO_DISPLAY is off), SDL window and
     * pointer coordinates are 1:1 surface-local DIP; computing scale / (pixel_w / window_w) drifts
     * on odd widths under fractional scaling (e.g. 101 DIP * 1.5 -> 152 px => 1.5 / (152/101) != 1.0). */
    if (lnv_wl_is_wayland_driver_() &&
        !SDL_GetHintBoolean(SDL_HINT_VIDEO_WAYLAND_SCALE_TO_DISPLAY, false)) {
        return 1.0f;
    }
#endif
    scale = SDL_GetWindowDisplayScale(win);
    density = SDL_GetWindowPixelDensity(win);
    if (!(scale > 0.0f)) scale = 1.0f;
    if (!(density > 0.0f)) density = 1.0f;
    return scale / density;
}

static float lnv_sdl_window_coords_per_dip_(const LnvSdlWindow_ *sw)
{
    if (sw != NULL && sw->scale_override_for_test > 0.0f) return sw->scale_override_for_test;
    return (sw != NULL && sw->win != NULL) ? lnv_sdl_coords_per_dip_(sw->win) : 1.0f;
}

#if defined(_WIN32)
float lnv_sdl_win32_pixels_per_dip_(const LnvPlatformWindow *w)
{
    return lnv_sdl_window_coords_per_dip_(lnv_sdl_win_(w));
}

/* SDL has a drop target on every window as long as one of these is wanted, and a window can only have one. */
void lnv_sdl_win32_accept_drops_(bool on)
{
    SDL_SetEventEnabled(SDL_EVENT_DROP_FILE, on);
    SDL_SetEventEnabled(SDL_EVENT_DROP_TEXT, on);
}
#elif defined(__linux__) && !defined(__ANDROID__)
unsigned long lnv_sdl_x11_drag_owner_win_(const LnvPlatform *p)
{
    const LnvSdl_ *s = (p != NULL && p->kind == LNV_PLATFORM_BACKEND_SDL3) ? lnv_sdl_const_(p) : NULL;
    return (s != NULL && s->drag_state != NULL && s->drag_hooks.x11_owner_win != NULL)
               ? s->drag_hooks.x11_owner_win(s->drag_state)
               : 0ul;
}

void *lnv_sdl_wayland_drag_state_(const LnvPlatform *p)
{
    const LnvSdl_ *s = (p != NULL && p->kind == LNV_PLATFORM_BACKEND_SDL3) ? lnv_sdl_const_(p) : NULL;
    const char *drv = SDL_GetCurrentVideoDriver();
    return (s != NULL && drv != NULL && strcmp(drv, "wayland") == 0) ? s->drag_state : NULL;
}

bool lnv_sdl_window_hdr_props_(void *sdl_window, float *out_sdr_white_level, float *out_hdr_headroom,
                               bool *out_hdr_enabled)
{
    SDL_Window *win = (SDL_Window *)sdl_window;
    SDL_PropertiesID props;
    if (win == NULL) return false;
    props = SDL_GetWindowProperties(win);
    if (props == 0u) return false;
    if (out_sdr_white_level != NULL) {
        *out_sdr_white_level = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT, 1.0f);
    }
    if (out_hdr_headroom != NULL) {
        *out_hdr_headroom = SDL_GetFloatProperty(props, SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT, 1.0f);
    }
    if (out_hdr_enabled != NULL) {
        *out_hdr_enabled = SDL_GetBooleanProperty(props, SDL_PROP_WINDOW_HDR_ENABLED_BOOLEAN, false);
    }
    return true;
}
#endif

static LnvResult lnv_sdl_fail_op_(const LnvPlatform *p, const char *op);

static int lnv_sdl_scale_limit_px_(int32_t dip, float f)
{
    double v;
    if (dip <= 0) return 0;
    v = floor((double)dip * (double)f + 0.5);
    if (v < 1.0) return 1;
    if (v > (double)INT_MAX) return INT_MAX;
    return (int)v;
}

/* Apply DIP min/max size constraints at `f` window coordinates per DIP (KI-180).
 * Orders relaxation before setting new limits so non-overlapping transitions (e.g. 1.0x -> 1.5x
 * where new_min > old_max, or 1.5x -> 1.0x where new_max < old_min) succeed atomically, rolls back
 * on SDL failure, and guards against re-entrant resize loops. */
static LnvResult lnv_sdl_apply_size_limits_(LnvPlatform *p, LnvPlatformWindow *w,
                                            int32_t min_w_dip, int32_t min_h_dip,
                                            int32_t max_w_dip, int32_t max_h_dip,
                                            float f)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    int cur_min_w = 0, cur_min_h = 0, cur_max_w = 0, cur_max_h = 0;
    int active_max_w, active_max_h;
    int new_min_w, new_min_h, new_max_w, new_max_h;
    if (sw == NULL || sw->win == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "SDL3: window has no native handle");
    }
    if (sw->applying_size_limits) return LNV_OK;

    new_min_w = lnv_sdl_scale_limit_px_(min_w_dip, f);
    new_min_h = lnv_sdl_scale_limit_px_(min_h_dip, f);
    new_max_w = lnv_sdl_scale_limit_px_(max_w_dip, f);
    new_max_h = lnv_sdl_scale_limit_px_(max_h_dip, f);
    if (new_min_w > 0 && new_max_w > 0 && new_min_w > new_max_w) new_max_w = new_min_w;
    if (new_min_h > 0 && new_max_h > 0 && new_min_h > new_max_h) new_max_h = new_min_h;

    (void)SDL_GetWindowMinimumSize(sw->win, &cur_min_w, &cur_min_h);
    (void)SDL_GetWindowMaximumSize(sw->win, &cur_max_w, &cur_max_h);
    active_max_w = cur_max_w;
    active_max_h = cur_max_h;

    sw->applying_size_limits = true;

    /* Step 1: if new_min exceeds current max on any axis, relax that max axis to 0 first. */
    if ((cur_max_w > 0 && new_min_w > cur_max_w) || (cur_max_h > 0 && new_min_h > cur_max_h)) {
        int relax_w = (cur_max_w > 0 && new_min_w > cur_max_w) ? 0 : cur_max_w;
        int relax_h = (cur_max_h > 0 && new_min_h > cur_max_h) ? 0 : cur_max_h;
        if (!SDL_SetWindowMaximumSize(sw->win, relax_w, relax_h)) {
            sw->applying_size_limits = false;
            return lnv_sdl_fail_op_(p, "SDL_SetWindowMaximumSize");
        }
        active_max_w = relax_w;
        active_max_h = relax_h;
    }

    /* Step 2: apply new minimum size (guaranteed <= active_max on all constrained axes). */
    if (new_min_w != cur_min_w || new_min_h != cur_min_h) {
        if (!SDL_SetWindowMinimumSize(sw->win, new_min_w, new_min_h)) {
            if (active_max_w != cur_max_w || active_max_h != cur_max_h) {
                (void)SDL_SetWindowMaximumSize(sw->win, cur_max_w, cur_max_h);
            }
            sw->applying_size_limits = false;
            return lnv_sdl_fail_op_(p, "SDL_SetWindowMinimumSize");
        }
    }

    /* Step 3: apply new maximum size (guaranteed >= new_min on all constrained axes). */
    if (new_max_w != active_max_w || new_max_h != active_max_h) {
        if (!SDL_SetWindowMaximumSize(sw->win, new_max_w, new_max_h)) {
            if ((active_max_w > 0 && cur_min_w > active_max_w) || (active_max_h > 0 && cur_min_h > active_max_h)) {
                (void)SDL_SetWindowMaximumSize(sw->win, 0, 0);
            }
            (void)SDL_SetWindowMinimumSize(sw->win, cur_min_w, cur_min_h);
            (void)SDL_SetWindowMaximumSize(sw->win, cur_max_w, cur_max_h);
            sw->applying_size_limits = false;
            return lnv_sdl_fail_op_(p, "SDL_SetWindowMaximumSize");
        }
    }

    sw->last_coords_per_dip = f;
    sw->applying_size_limits = false;
    return LNV_OK;
}

static int64_t lnv_sdl_time_(LnvPlatform *p, Uint64 sdl_ns)
{
    const int64_t sdl_now = (int64_t)SDL_GetTicksNS();   /* this one first: the event can only seem younger, not later than now */
    return lnv_platform_event_time_(lnv_time_now_ns(), sdl_now, (int64_t)sdl_ns, &lnv_sdl_(p)->last_event_ns);
}

static int lnv_sdl_clamp_coord_i32_(double v)
{
    if (!(v == v)) return 0;
    if (v > 1000000.0) return 1000000;
    if (v < -1000000.0) return -1000000;
    return (int)llround(v);
}

static SDL_Rect lnv_sdl_caret_to_rect_(LnvSdlWindow_ *sw, LnvRect caret)
{
    float f = lnv_sdl_window_coords_per_dip_(sw);
    SDL_Rect r;
    r.x = lnv_sdl_clamp_coord_i32_((double)caret.x * (double)f);
    r.y = lnv_sdl_clamp_coord_i32_((double)caret.y * (double)f);
    r.w = lnv_sdl_clamp_coord_i32_((double)caret.w * (double)f);
    r.h = lnv_sdl_clamp_coord_i32_((double)caret.h * (double)f);
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static LnvResult lnv_sdl_update_text_input_area(LnvPlatform *p, LnvPlatformWindow *w, LnvRect caret)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    SDL_Rect r;
    if (sw == NULL || sw->win == NULL) return LNV_ERR_IO;
    r = lnv_sdl_caret_to_rect_(sw, caret);
    return SDL_SetTextInputArea(sw->win, &r, 0) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetTextInputArea");
}

static LnvPlatformWindow *lnv_sdl_window_by_sdl_id_(LnvPlatform *p, SDL_WindowID id)
{
    SDL_Window *win = SDL_GetWindowFromID(id);
    LnvPlatformWindow *w;
    if (win == NULL) return NULL;
    for (w = p->windows; w != NULL; w = w->next) {
        if (lnv_sdl_win_(w)->win == win) return w;
    }
    return NULL;
}

static LnvKeyMods lnv_sdl_mods_(SDL_Keymod m)
{
    LnvKeyMods r = 0;
    if (m & SDL_KMOD_SHIFT) r |= LNV_MOD_SHIFT;
    if (m & SDL_KMOD_CTRL) r |= LNV_MOD_CTRL;
    if (m & SDL_KMOD_ALT) r |= LNV_MOD_ALT;
    if (m & SDL_KMOD_GUI) r |= LNV_MOD_SUPER;
    if (m & SDL_KMOD_CAPS) r |= LNV_MOD_CAPS;
    if (m & SDL_KMOD_NUM) r |= LNV_MOD_NUM;
    return r;
}

/* Byte offset of the `chars`-th code point of a UTF-8 string (SDL reports composition positions in characters). */
static int32_t lnv_sdl_utf8_offset_(const char *s, Sint32 chars)
{
    int32_t i = 0;
    if (chars < 0 || s == NULL) return -1;
    while (chars > 0 && s[i] != '\0') {
        ++i;
        while (((unsigned char)s[i] & 0xC0u) == 0x80u) ++i;   /* continuation bytes */
        --chars;
    }
    return i;
}

/* Current size and scale of a window; queues RESIZED (and SCALE_CHANGED) when they changed. */
static void lnv_sdl_report_size_(LnvPlatform *p, LnvPlatformWindow *w, Uint64 sdl_ns)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    int cw = 0, ch = 0, pw = 0, ph = 0;
    float f;
    float scale;
    LnvEvent ev;
    int32_t dw, dh;
    if (sw == NULL || sw->win == NULL) return;
    f = lnv_sdl_window_coords_per_dip_(sw);
    if (!sw->applying_size_limits && fabsf(f - sw->last_coords_per_dip) > 1e-4f) {
        sw->last_coords_per_dip = f;
        if (w->min_width > 0 || w->min_height > 0 || w->max_width > 0 || w->max_height > 0) {
            if (lnv_sdl_apply_size_limits_(p, w, w->min_width, w->min_height, w->max_width, w->max_height, f) != LNV_OK) {
                LNV_LOG_WARNF(p->ctx, "platform",
                              "window %u: failed to reapply DIP size limits after coords_per_dip changed to %.3f",
                              (unsigned)w->id, (double)f);
            }
            f = lnv_sdl_window_coords_per_dip_(sw);
        }
        /* RFC-0026 §2.3 #6: refresh IME candidate area when coords_per_dip changes without pumping. */
        if (w->text_input_active) {
            (void)lnv_sdl_update_text_input_area(p, w, w->last_caret_dip);
        }
    }
    scale = SDL_GetWindowDisplayScale(sw->win);
    (void)SDL_GetWindowSize(sw->win, &cw, &ch);
    (void)SDL_GetWindowSizeInPixels(sw->win, &pw, &ph);
#if defined(_WIN32)
    if (lnv_sdl_(p)->presize_window == w) {   /* SDL window coordinates are pixels on Windows */
        cw = pw = lnv_sdl_(p)->presize_w;
        ch = ph = lnv_sdl_(p)->presize_h;
    }
#endif
    if (!(scale > 0.0f)) scale = 1.0f;
    dw = (int32_t)((float)cw / f + 0.5f);
    dh = (int32_t)((float)ch / f + 0.5f);
    memset(&ev, 0, sizeof(ev));
    ev.window_id = w->id;
    ev.timestamp_ns = lnv_sdl_time_(p, sdl_ns);
    if (scale != sw->last_scale) {
        ev.type = LNV_EVENT_WINDOW_SCALE_CHANGED;
        ev.u.window.scale = scale;
        if (lnv_platform_queue_event_(p, &ev, NULL, 0) == LNV_OK) {
            sw->last_scale = scale;
        }
        if (w->text_input_active) {
            (void)lnv_sdl_update_text_input_area(p, w, w->last_caret_dip);
        }
    }
    if (dw != sw->last_w || dh != sw->last_h || pw != sw->last_pw || ph != sw->last_ph) {
        ev.type = LNV_EVENT_WINDOW_RESIZED;
        ev.u.window.width = dw;
        ev.u.window.height = dh;
        ev.u.window.pixel_width = pw;
        ev.u.window.pixel_height = ph;
        ev.u.window.scale = scale;
        if (lnv_platform_queue_event_(p, &ev, NULL, 0) == LNV_OK) {
            sw->last_w = dw;
            sw->last_h = dh;
            sw->last_pw = pw;
            sw->last_ph = ph;
        }
    }
}

static void lnv_sdl_dialog_result_(LnvPlatform *p, const SDL_Event *e)
{
    LnvSdlDialogResult_ *res = (LnvSdlDialogResult_ *)e->user.data1;
    LnvSdlDialog_ *req = res->request;
    bool embedded = res->embedded;
    LnvEvent ev;
    const char **paths = NULL;
    int i;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_FILE_DIALOG;
    ev.timestamp_ns = lnv_sdl_time_(p, e->common.timestamp);
    ev.u.dialog.request_id = req->request_id;
    ev.u.dialog.filter = res->filter;
    ev.u.dialog.result = LNV_OK;
    if (embedded) {
        ev.u.dialog.result = LNV_ERR_OUT_OF_MEMORY;
    } else if (res->count < 0) {
        ev.u.dialog.result = LNV_ERR_IO;
        LNV_LOG_WARNF(p->ctx, "platform", "file dialog %llu failed: %s", (unsigned long long)req->request_id, res->error);
    } else if (res->count > 0) {
        const char *s = (const char *)(res + 1);
        paths = (const char **)SDL_malloc((size_t)res->count * sizeof(const char *));
        if (paths == NULL) {
            ev.u.dialog.result = LNV_ERR_OUT_OF_MEMORY;
        } else {
            for (i = 0; i < res->count; ++i) {
                paths[i] = s;
                s += strlen(s) + 1u;
            }
        }
    }
    (void)lnv_platform_queue_event_(p, &ev, paths, paths != NULL ? (uint32_t)res->count : 0u);
    SDL_free(paths);
    SDL_free(req->strings);
    SDL_free(req);
    if (!embedded) SDL_free(res);
}

/* Fill a mouse pointer event; the caller adds the type-specific fields and queues it. (Queueing
 * first and then patching queue[count - 1] wrote out of bounds, or over the previous event, when
 * queueing ran out of memory.) */
static void lnv_sdl_pointer_(LnvPlatform *p, LnvPlatformWindow *w, LnvEventType type, Uint64 ts, float x, float y,
                             LnvEvent *ev)
{
    float f = lnv_sdl_coords_per_dip_(lnv_sdl_win_(w)->win);
    memset(ev, 0, sizeof(*ev));
    ev->type = type;
    ev->window_id = w->id;
    ev->timestamp_ns = lnv_sdl_time_(p, ts);
    ev->u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev->u.pointer.x = x / f;
    ev->u.pointer.y = y / f;
    ev->u.pointer.pressure = 1.0f;
    ev->u.pointer.mods = lnv_sdl_mods_(SDL_GetModState());
}

#if !defined(SDL_PLATFORM_IOS) && !defined(SDL_PLATFORM_ANDROID) /* there it is made of the fingers */
/* A pinch on a touchpad: macOS, Wayland and X11 (with XInput 2.4) have it. SDL says nothing of the fingers, nor whether the
 * system has taken the gesture back, and it reports neither rotating nor swiping. */
static LnvPlatformWindow *lnv_sdl_pinch_(LnvPlatform *p, const SDL_PinchFingerEvent *e, LnvEvent *ev)
{
    LnvSdl_ *s = lnv_sdl_(p);
    LnvPlatformWindow *w;
    if (e->type == SDL_EVENT_PINCH_BEGIN) { /* on macOS it does not say where */
        SDL_Window *under = SDL_GetMouseFocus();
        w = lnv_sdl_window_by_sdl_id_(p, e->windowID != 0u || under == NULL ? e->windowID : SDL_GetWindowID(under));
    } else {
        w = lnv_platform_find_window_(p, s->pinch_window);
    }
    s->pinch_window = w != NULL && e->type != SDL_EVENT_PINCH_END ? w->id : 0u;
    if (w == NULL) return NULL;
    ev->type = LNV_EVENT_GESTURE_PINCH;
    ev->u.gesture.phase = e->type == SDL_EVENT_PINCH_BEGIN    ? LNV_GESTURE_BEGIN
                          : e->type == SDL_EVENT_PINCH_UPDATE ? LNV_GESTURE_UPDATE
                                                              : LNV_GESTURE_END;
    ev->u.gesture.finger_count = 2u;
    ev->u.gesture.center_x = (float)w->width * 0.5f;
    ev->u.gesture.center_y = (float)w->height * 0.5f;
    if (SDL_GetMouseFocus() == lnv_sdl_win_(w)->win) {
        const float f = lnv_sdl_coords_per_dip_(lnv_sdl_win_(w)->win);
        float x = 0.0f, y = 0.0f;
        (void)SDL_GetMouseState(&x, &y);
        ev->u.gesture.center_x = x / f;
        ev->u.gesture.center_y = y / f;
    }
#if defined(__APPLE__)
    lnv_platform_measure_pinch_(ev, e->scale, false, &s->pinch_total);
#else
    lnv_platform_measure_pinch_(ev, e->scale, true, &s->pinch_total); /* SDL 3.4 passes on what the system says */
#endif
    return w;
}
#endif

#if defined(_WIN32)
/* The system setting for one direction. Reading it costs next to nothing, so a change needs no attention. */
static float lnv_win32_wheel_notch_dip_(UINT which, int32_t page)
{
    UINT lines = 3u;
    if (!SystemParametersInfoW(which, 0u, &lines, 0u)) lines = 3u;
    if (lines == WHEEL_PAGESCROLL) return (float)page;
    if (lines == 0u) return 1e-6f; /* the wheel must not scroll; 0 would mean that the distance is not known */
    return (float)(lines < 1000u ? lines : 1000u) * LNV_WHEEL_LINE_DIP;
}
#endif

static LnvWheelUnits_ lnv_sdl_wheel_units_(const LnvPlatformWindow *w)
{
    LnvWheelUnits_ u;
    u.notch_x = u.notch_y = 3.0f * LNV_WHEEL_LINE_DIP;
    u.precise = 0.0f;
#if defined(_WIN32)
    u.notch_x = lnv_win32_wheel_notch_dip_(SPI_GETWHEELSCROLLCHARS, w->width);
    u.notch_y = lnv_win32_wheel_notch_dip_(SPI_GETWHEELSCROLLLINES, w->height);
#else
    {
        const char *drv = SDL_GetCurrentVideoDriver();
        (void)w;
        /* These report how far the fingers moved; SDL divides it by 10. */
        if (drv != NULL && (strcmp(drv, "cocoa") == 0 || strcmp(drv, "wayland") == 0)) u.precise = 10.0f;
    }
#endif
    return u;
}

/* Translate one SDL event into zero or more queued events. */
static bool lnv_sdl_tray_supported_(void);
static LnvResult lnv_sdl_set_cursor(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor);
static bool lnv_sdl_is_headless_(void);
static LnvSystemTheme lnv_sdl_system_theme(LnvPlatform *p);
static LnvResult lnv_sdl_system_prefs(LnvPlatform *p, LnvSystemPrefs *out_prefs);

static void lnv_sdl_check_system_prefs_changed_(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    LnvSystemPrefs cur;
    (void)lnv_sdl_system_prefs(p, &cur);
    lnv_system_prefs_emit_if_changed_(p, &s->last_sys_prefs, &s->has_last_sys_prefs, &cur);
}

#if defined(__APPLE__)
/* The Finder asks for one file after the other. For the application, what the user has chosen is one event. */
static void lnv_sdl_opened_(LnvPlatform *p, const char *path)
{
    LnvSdl_ *s = lnv_sdl_(p);
    if (s->opened_count == s->opened_cap) {
        const uint32_t cap = s->opened_cap != 0u ? s->opened_cap * 2u : 8u;
        char **more = (char **)SDL_realloc(s->opened, cap * sizeof(*more));
        if (more == NULL) goto lost;
        s->opened = more;
        s->opened_cap = cap;
    }
    s->opened[s->opened_count] = SDL_strdup(path);
    if (s->opened[s->opened_count] == NULL) goto lost;
    s->opened_count += 1u;
    return;
lost:
    LNV_LOG_ERRORF(p->ctx, "platform", "%s", "out of memory: a file that was to be opened is lost");
}

static void lnv_sdl_opened_forget_(LnvSdl_ *s)
{
    while (s->opened_count != 0u) SDL_free(s->opened[--s->opened_count]);
    SDL_free(s->opened);
    s->opened = NULL;
    s->opened_cap = 0u;
}

static void lnv_sdl_opened_send_(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    const size_t n = s->opened_count;
    const char **strings;
    LnvEvent ev;
    LnvResult r;
    size_t i;
    if (n == 0u) return;
    strings = (const char **)SDL_malloc((n + 2u) * sizeof(*strings));
    if (strings == NULL) return;                 /* again with the next events */
    strings[0] = "";                             /* there is no folder to start from, and no token */
    strings[1] = "";
    for (i = 0; i < n; ++i) strings[i + 2u] = s->opened[i];
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_OPEN_FILES;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.open_files.count = (uint32_t)n;
    r = lnv_platform_queue_event_(p, &ev, strings, (uint32_t)n + 2u);
    SDL_free((void *)strings);
    if (r != LNV_ERR_OUT_OF_MEMORY) lnv_sdl_opened_forget_(s);      /* else again with the next events */
}
#endif

static void lnv_sdl_translate_(LnvPlatform *p, const SDL_Event *e)
{
    LnvSdl_ *s = lnv_sdl_(p);
    LnvPlatformWindow *w = NULL;
    LnvEvent ev;
    const char *str = NULL;
    memset(&ev, 0, sizeof(ev));
#if defined(__APPLE__)
    if (lnv_cocoa_app_menu_filter_sdl_event_(s->app_menu_state, e)) return;
#endif
    ev.timestamp_ns = lnv_sdl_time_(p, e->common.timestamp);
    if (e->type == s->wake_type) {
#if defined(__linux__) && !defined(__ANDROID__)
        if (s->is_wayland) lnv_wayland_drain_wake_pipe_(s->drag_state);
#endif
        p->woken = true;
        return;
    }
    if (e->type == s->dialog_type) {
        lnv_sdl_dialog_result_(p, e);
        return;
    }
    if (e->type >= SDL_EVENT_WINDOW_FIRST && e->type <= SDL_EVENT_WINDOW_LAST) {
        w = lnv_sdl_window_by_sdl_id_(p, e->window.windowID);
        if (w == NULL) return;
        ev.window_id = w->id;
        switch (e->type) {
        case SDL_EVENT_WINDOW_SHOWN: ev.type = LNV_EVENT_WINDOW_SHOWN; break;
        case SDL_EVENT_WINDOW_HIDDEN: ev.type = LNV_EVENT_WINDOW_HIDDEN; break;
        case SDL_EVENT_WINDOW_EXPOSED:
            /* data1 = 1: SDL's live-resize tick, already handled by the callback (lnv_sdl_watch_) */
            if (e->window.data1 == 1 && p->live_fn != NULL) return;
            ev.type = LNV_EVENT_WINDOW_EXPOSED;
            break;
        case SDL_EVENT_WINDOW_MOVED: {
            LnvSdlWindow_ *sw = lnv_sdl_win_(w);
            float f = lnv_sdl_window_coords_per_dip_(sw);
            ev.type = LNV_EVENT_WINDOW_MOVED;
            ev.u.window.x = (int32_t)lroundf((float)e->window.data1 / f);
            ev.u.window.y = (int32_t)lroundf((float)e->window.data2 / f);
            if (w->text_input_active) {
                (void)lnv_sdl_update_text_input_area(p, w, w->last_caret_dip);
            }
            break;
        }
        case SDL_EVENT_WINDOW_RESIZED:
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
            lnv_sdl_report_size_(p, w, e->common.timestamp);
            return;
        case SDL_EVENT_WINDOW_MINIMIZED: ev.type = LNV_EVENT_WINDOW_MINIMIZED; break;
        case SDL_EVENT_WINDOW_MAXIMIZED: ev.type = LNV_EVENT_WINDOW_MAXIMIZED; break;
        case SDL_EVENT_WINDOW_RESTORED: ev.type = LNV_EVENT_WINDOW_RESTORED; break;
        case SDL_EVENT_WINDOW_MOUSE_ENTER:
            ev.type = LNV_EVENT_WINDOW_POINTER_ENTER;
            (void)lnv_sdl_set_cursor(p, w, w->cursor); /* SDL's cursor is global: this window's again */
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: ev.type = LNV_EVENT_WINDOW_POINTER_LEAVE; break;
        case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
        case SDL_EVENT_WINDOW_HDR_STATE_CHANGED:   /* on macOS whenever the headroom moves (NSApplicationDidChangeScreenParameters...) */
            if (w->display_color_changed != NULL) w->display_color_changed(p, w);
            return;
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
            if (w->display_color_changed != NULL) w->display_color_changed(p, w);   /* the settings of Windows were in front */
            ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED;
            break;
        case SDL_EVENT_WINDOW_FOCUS_LOST: ev.type = LNV_EVENT_WINDOW_FOCUS_LOST; break;
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED: ev.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED; break;
        case SDL_EVENT_WINDOW_ENTER_FULLSCREEN: ev.type = LNV_EVENT_WINDOW_ENTER_FULLSCREEN; break;
        case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN: ev.type = LNV_EVENT_WINDOW_LEAVE_FULLSCREEN; break;
        default: return;
        }
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
        return;
    }
    switch (e->type) {
    case SDL_EVENT_QUIT: ev.type = LNV_EVENT_QUIT_REQUESTED; break;
    case SDL_EVENT_TERMINATING: ev.type = LNV_EVENT_TERMINATING; break;
    case SDL_EVENT_SYSTEM_THEME_CHANGED: ev.type = LNV_EVENT_THEME_CHANGED; break;
    case SDL_EVENT_LOCALE_CHANGED: ev.type = LNV_EVENT_LOCALE_CHANGED; break;
    case SDL_EVENT_KEYMAP_CHANGED:
        if (p->hotkeys != NULL) p->hotkeys_layout_changed(p);
        return;
    case SDL_EVENT_CLIPBOARD_UPDATE: ev.type = LNV_EVENT_CLIPBOARD_CHANGED; break;
    case SDL_EVENT_DISPLAY_ADDED:
    case SDL_EVENT_DISPLAY_REMOVED:
    case SDL_EVENT_DISPLAY_MOVED:
    case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
    case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED: ev.type = LNV_EVENT_DISPLAYS_CHANGED; break;
    case SDL_EVENT_KEY_DOWN:
    case SDL_EVENT_KEY_UP:
        w = lnv_sdl_window_by_sdl_id_(p, e->key.windowID);
        ev.type = e->type == SDL_EVENT_KEY_DOWN ? LNV_EVENT_KEY_DOWN : LNV_EVENT_KEY_UP;
        ev.u.key.key = (LnvKey)e->key.key;   /* same code scheme (USB HID / SDL) */
        ev.u.key.scancode = (uint32_t)e->key.scancode;
        ev.u.key.mods = lnv_sdl_mods_(e->key.mod);
        ev.u.key.repeat = e->key.repeat;
        break;
    case SDL_EVENT_TEXT_INPUT: {
        bool should_stop_stale = false;
        w = lnv_sdl_window_by_sdl_id_(p, e->text.windowID);
        if (w == NULL) return;
        if (!lnv_platform_ime_accept_backend_event_(p, w, ev.timestamp_ns, &should_stop_stale)) {
            if (should_stop_stale) {
                LnvSdlWindow_ *sw = lnv_sdl_win_(w);
                if (sw != NULL && sw->win != NULL && SDL_TextInputActive(sw->win)) {
                    (void)SDL_StopTextInput(sw->win);
                }
            }
            return;
        }
        ev.type = LNV_EVENT_TEXT_INPUT;
        str = e->text.text;
        break;
    }
    case SDL_EVENT_TEXT_EDITING: {
        bool should_stop_stale = false;
        w = lnv_sdl_window_by_sdl_id_(p, e->edit.windowID);
        if (w == NULL) return;
        if (!lnv_platform_ime_accept_backend_event_(p, w, ev.timestamp_ns, &should_stop_stale)) {
            if (should_stop_stale) {
                LnvSdlWindow_ *sw = lnv_sdl_win_(w);
                if (sw != NULL && sw->win != NULL && SDL_TextInputActive(sw->win)) {
                    (void)SDL_StopTextInput(sw->win);
                }
            }
            return;
        }
        ev.type = LNV_EVENT_TEXT_EDITING;
        str = e->edit.text;
        ev.u.editing.cursor = lnv_sdl_utf8_offset_(e->edit.text, e->edit.start);
        if (ev.u.editing.cursor >= 0 && e->edit.length > 0) {
            ev.u.editing.selection_length =
                lnv_sdl_utf8_offset_(e->edit.text + ev.u.editing.cursor, e->edit.length);
        }
        break;
    }
    case SDL_EVENT_MOUSE_MOTION:
        if (e->motion.which == SDL_TOUCH_MOUSEID || e->motion.which == SDL_PEN_MOUSEID) return;   /* see FINGER/PEN */
        w = lnv_sdl_window_by_sdl_id_(p, e->motion.windowID);
        if (w == NULL) return;
        lnv_sdl_pointer_(p, w, LNV_EVENT_POINTER_MOVE, e->common.timestamp, e->motion.x, e->motion.y, &ev);
        ev.u.pointer.buttons = (uint32_t)e->motion.state;   /* SDL's mask matches LNV_BUTTON_MASK */
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0);   /* out of memory: dropped (error recorded) */
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.which == SDL_TOUCH_MOUSEID || e->button.which == SDL_PEN_MOUSEID) return;
        w = lnv_sdl_window_by_sdl_id_(p, e->button.windowID);
        if (w == NULL) return;
        lnv_sdl_pointer_(p, w, e->button.down ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP, e->common.timestamp,
                         e->button.x, e->button.y, &ev);
        ev.u.pointer.button = (LnvPointerButton)e->button.button;   /* 1..5 as in SDL */
        ev.u.pointer.clicks = e->button.clicks;
        ev.u.pointer.buttons = (uint32_t)SDL_GetMouseState(NULL, NULL);
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
        return;
    case SDL_EVENT_MOUSE_WHEEL:
        if (e->wheel.which == SDL_TOUCH_MOUSEID) return;
        w = lnv_sdl_window_by_sdl_id_(p, e->wheel.windowID);
        if (w == NULL) return;
        lnv_sdl_pointer_(p, w, LNV_EVENT_POINTER_WHEEL, e->common.timestamp, e->wheel.mouse_x, e->wheel.mouse_y, &ev);
        /* SDL_MOUSEWHEEL_FLIPPED only tells that the user has chosen "natural scrolling": the values are what the
         * content is to do in either case (KI-311). */
        ev.u.pointer.wheel_x = e->wheel.x;
        ev.u.pointer.wheel_y = e->wheel.y;
        {
            LnvWheelUnits_ units = lnv_sdl_wheel_units_(w);
            lnv_platform_measure_wheel_(&ev, &units, &((LnvSdl_ *)p->be_state)->last_precise_wheel_ns);
        }
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
        return;
    case SDL_EVENT_FINGER_DOWN:
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_MOTION:
    case SDL_EVENT_FINGER_CANCELED:
        w = lnv_sdl_window_by_sdl_id_(p, e->tfinger.windowID);
        if (w == NULL) return;
        ev.type = e->type == SDL_EVENT_FINGER_DOWN ? LNV_EVENT_POINTER_DOWN
                : e->type == SDL_EVENT_FINGER_UP   ? LNV_EVENT_POINTER_UP
                : e->type == SDL_EVENT_FINGER_MOTION ? LNV_EVENT_POINTER_MOVE
                                                      : LNV_EVENT_POINTER_CANCEL;
        ev.u.pointer.pointer_type = LNV_POINTER_TOUCH;
        ev.u.pointer.pointer_id = (uint64_t)e->tfinger.fingerID;
        ev.u.pointer.x = e->tfinger.x * (float)w->width;    /* normalized to the window */
        ev.u.pointer.y = e->tfinger.y * (float)w->height;
        ev.u.pointer.pressure = e->tfinger.pressure;
        if (e->type == SDL_EVENT_FINGER_DOWN || e->type == SDL_EVENT_FINGER_UP) ev.u.pointer.button = LNV_BUTTON_LEFT;
        if (e->type != SDL_EVENT_FINGER_UP && e->type != SDL_EVENT_FINGER_CANCELED) ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        break;
    case SDL_EVENT_PINCH_BEGIN:
    case SDL_EVENT_PINCH_UPDATE:
    case SDL_EVENT_PINCH_END:
#if defined(SDL_PLATFORM_IOS) || defined(SDL_PLATFORM_ANDROID)
        return; /* the same fingers come as FINGER events */
#else
        w = lnv_sdl_pinch_(p, &e->pinch, &ev);
        if (w == NULL) return;
        break;
#endif
    case SDL_EVENT_PEN_AXIS:
        if (e->paxis.axis == SDL_PEN_AXIS_PRESSURE) s->pen_pressure = e->paxis.value;
        return;
    case SDL_EVENT_PEN_DOWN:
    case SDL_EVENT_PEN_UP:
    case SDL_EVENT_PEN_MOTION: {
        float f, x, y;
        bool down;
        if (e->type == SDL_EVENT_PEN_MOTION) {
            w = lnv_sdl_window_by_sdl_id_(p, e->pmotion.windowID);
            x = e->pmotion.x;
            y = e->pmotion.y;
            down = (e->pmotion.pen_state & SDL_PEN_INPUT_DOWN) != 0;
            ev.u.pointer.pointer_id = (uint64_t)e->pmotion.which;
        } else {
            w = lnv_sdl_window_by_sdl_id_(p, e->ptouch.windowID);
            x = e->ptouch.x;
            y = e->ptouch.y;
            down = e->ptouch.down;
            ev.u.pointer.pointer_id = (uint64_t)e->ptouch.which;
        }
        if (w == NULL) return;
        f = lnv_sdl_coords_per_dip_(lnv_sdl_win_(w)->win);
        ev.type = e->type == SDL_EVENT_PEN_DOWN ? LNV_EVENT_POINTER_DOWN
                : e->type == SDL_EVENT_PEN_UP   ? LNV_EVENT_POINTER_UP
                                                : LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.pointer_type = LNV_POINTER_PEN;
        ev.u.pointer.x = x / f;
        ev.u.pointer.y = y / f;
        ev.u.pointer.pressure = s->pen_pressure;
        if (e->type != SDL_EVENT_PEN_MOTION) ev.u.pointer.button = LNV_BUTTON_LEFT;
        if (down) ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        break;
    }
    case SDL_EVENT_DROP_BEGIN:
    case SDL_EVENT_DROP_FILE:
    case SDL_EVENT_DROP_TEXT:
    case SDL_EVENT_DROP_POSITION:
    case SDL_EVENT_DROP_COMPLETE: {
        float f;
#if defined(__APPLE__)
        if (e->drop.windowID == 0) {             /* the Finder opens it with this program: no drag, and there need not be a window */
            if (e->type == SDL_EVENT_DROP_FILE && e->drop.data != NULL) lnv_sdl_opened_(p, e->drop.data);
            return;
        }
#endif
        w = lnv_sdl_window_by_sdl_id_(p, e->drop.windowID);
        if (w == NULL) return;
        f = lnv_sdl_coords_per_dip_(lnv_sdl_win_(w)->win);
        ev.type = e->type == SDL_EVENT_DROP_BEGIN      ? LNV_EVENT_DROP_BEGIN
                : e->type == SDL_EVENT_DROP_FILE       ? LNV_EVENT_DROP_FILE
                : e->type == SDL_EVENT_DROP_TEXT       ? LNV_EVENT_DROP_TEXT
                : e->type == SDL_EVENT_DROP_POSITION   ? LNV_EVENT_DROP_POSITION
                                                       : LNV_EVENT_DROP_COMPLETE;
        ev.u.drop.x = e->drop.x / f;
        ev.u.drop.y = e->drop.y / f;
        if (e->type == SDL_EVENT_DROP_FILE || e->type == SDL_EVENT_DROP_TEXT) str = e->drop.data != NULL ? e->drop.data : "";
        break;
    }
    default:
        if (e->type >= SDL_EVENT_USER && e->type <= SDL_EVENT_LAST) return;   /* other SDL users' events */
        return;
    }
    if (w != NULL) ev.window_id = w->id;
    (void)lnv_platform_queue_event_(p, &ev, str != NULL ? &str : NULL, str != NULL ? 1u : 0u);
    if (ev.type == LNV_EVENT_THEME_CHANGED) {
        lnv_sdl_check_system_prefs_changed_(p);
    }
}

#if defined(__APPLE__)
void lnv_sdl_catch_up_(LnvPlatform *p)
{
    SDL_Event e;
    while (SDL_PeepEvents(&e, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) lnv_sdl_translate_(p, &e);
}
#endif

/*
 * Live resize. In a modal loop (Windows: dragging a window border) SDL keeps sending
 * SDL_EVENT_WINDOW_EXPOSED with data1 = 1 from the main thread (SDL_OnWindowLiveResizeUpdate),
 * and it calls event watchers before queuing an event. The watch moves what SDL has queued so far
 * into the platform queue without pumping (SDL_PeepEvents), reports the current size, and calls
 * the application's callback. Watchers can run on any thread for other events: only this event
 * type, which SDL sends on the main thread, touches the platform.
 */
static bool SDLCALL lnv_sdl_watch_(void *userdata, SDL_Event *e)
{
    LnvPlatform *p = (LnvPlatform *)userdata;
    bool live = e->type == SDL_EVENT_WINDOW_EXPOSED && e->window.data1 == 1;
#if defined(__APPLE__)
    /* Before the system shows the new border it tells the window: what is drawn now is seen together with it. Between two such steps SDL's
     * timer asks for frames, and would only draw the same again. */
    if ((live || e->type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) && p->live_fn != NULL && !p->in_live) {
        LnvPlatformWindow *w = lnv_sdl_window_by_sdl_id_(p, e->window.windowID);
        LnvSdlWindow_ *sw = w != NULL ? lnv_sdl_win_(w) : NULL;
        if (sw != NULL && w->surface.layer != NULL) {
            const bool pulled = lnv_cocoa_layer_pulled_(sw->nswindow, w->surface.layer, &sw->pulled);
            const bool drawn = sw->pulled_drawn;
            sw->pulled_drawn = pulled && !live;
            live = live ? !(pulled && drawn) : pulled;
        }
    }
#endif
    if (live && p->live_fn != NULL && !p->in_live) {
        LnvPlatformWindow *w = lnv_sdl_window_by_sdl_id_(p, e->window.windowID);
        SDL_Event q;
        if (w != NULL) {
            while (SDL_PeepEvents(&q, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) lnv_sdl_translate_(p, &q);
            lnv_sdl_report_size_(p, w, e->common.timestamp);
            lnv_platform_live_resize_(p, w);
        }
    }
    return true;
}

/* ==== Backend functions ========================================================================== */

#if !defined(_WIN32) && !defined(__APPLE__)
static void lnv_sdl_clip_snapshot_free_(LnvSdlClipSnapshot_ *snap);
#endif

static void lnv_sdl_destroy(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    SDL_Event e;
    int i;
    SDL_RemoveEventWatch(lnv_sdl_watch_, p);
#if defined(_WIN32)
    lnv_win32_system_prefs_destroy_(p, s->sys_prefs_state);
    s->sys_prefs_state = NULL;
    /* Destroy only our private HWND_MESSAGE clipboard owner; NEVER clear the OS clipboard (KI-404). */
    lnv_win32_clipboard_destroy_(p);
    (void)UnregisterClassW(LNV_WIN32_OVERLAY_CLASS_, GetModuleHandleW(NULL));
#elif defined(__APPLE__)
    lnv_cocoa_drag_destroy_(p, s->drag_state);
    s->drag_state = NULL;
    lnv_cocoa_app_menu_destroy_(p, s->app_menu_state);
    s->app_menu_state = NULL;
    lnv_cocoa_system_prefs_destroy_(p, s->sys_prefs_state);
    s->sys_prefs_state = NULL;
    lnv_sdl_opened_forget_(s);
#elif defined(__linux__) && !defined(__ANDROID__)
    {
        const char *drv = SDL_GetCurrentVideoDriver();
        if (drv != NULL && strcmp(drv, "x11") == 0) {
            if (p->drop_in_end != NULL) p->drop_in_end(p);
            if (p->x11_clip != NULL) lnv_x11_clip_destroy_(p);
            if (s->drag_hooks.destroy != NULL) s->drag_hooks.destroy(p, s->drag_state);
        } else if (drv != NULL && strcmp(drv, "wayland") == 0) {
            if (p->drop_in_end != NULL) p->drop_in_end(p);
            if (p->wl_clip != NULL) lnv_wl_clip_destroy_(p);
            lnv_wayland_drag_destroy_(p, s->drag_state);
        }
        s->drag_state = NULL;
        memset(&s->drag_hooks, 0, sizeof(s->drag_hooks));
    }
    /* Stop and join the shared D-Bus worker BEFORE freeing sys_prefs_state so no in-flight
     * callback can dereference freed state (PR #398 item 1). */
    if (s->dbus_state != NULL) {
        lnv_linux_dbus_destroy_(p, (LnvLinuxDBus_ *)s->dbus_state);
        s->dbus_state = NULL;
    }
    lnv_linux_system_prefs_detach_bus_(s->sys_prefs_state);
    lnv_linux_system_prefs_destroy_(p, s->sys_prefs_state);
    s->sys_prefs_state = NULL;
#endif
    while (SDL_PollEvent(&e)) {   /* free pending dialog results */
        if (e.type == s->dialog_type) lnv_sdl_dialog_result_(p, &e);
    }
    for (i = 0; i < (int)LNV_CURSOR_COUNT; ++i) {
        if (s->cursors[i] != NULL) SDL_DestroyCursor(s->cursors[i]);
    }
    /* SDL_VideoQuit calls SDL_CancelClipboardData(0) which runs cleanup_cb once while p->allocator
     * and s are still alive, without touching the system clipboard (KI-404). */
    SDL_Quit();
#if defined(_WIN32)
    if (s->win32_power_req != NULL && s->win32_power_req != INVALID_HANDLE_VALUE) {
        if (s->win32_sys_awake) {
            (void)PowerClearRequest(s->win32_power_req, PowerRequestSystemRequired);
            s->win32_sys_awake = false;
        }
        CloseHandle(s->win32_power_req);
        s->win32_power_req = NULL;
    }
    if (s->wait_timer != NULL) {
        (void)CloseHandle(s->wait_timer);
        s->wait_timer = NULL;
    }
    if (s->wake_event != NULL) {
        (void)CloseHandle(s->wake_event);
        s->wake_event = NULL;
    }
#endif
#if !defined(_WIN32) && !defined(__APPLE__)
    LNV_ASSERT(s->active_clip_snap == NULL);
    if (s->active_clip_snap != NULL) {
        LnvSdlClipSnapshot_ *leftover = s->active_clip_snap;
        s->active_clip_snap = NULL;
        lnv_sdl_clip_snapshot_free_(leftover);
    }
#endif
    lnv_free(p->allocator, s, sizeof(LnvSdl_), LNV_ALIGNOF(LnvSdl_));
    lnv_atomic_store_u32(&lnv_sdl_in_use_, 0, LNV_ORDER_RELEASE);
}

static void lnv_sdl_caps(const LnvPlatform *p, LnvPlatformCaps *out)
{
    const char *driver = SDL_GetCurrentVideoDriver();
    size_t n = 0;
    LNV_UNUSED(p);
    if (driver != NULL) {
        while (n + 1u < sizeof(out->video_driver) && driver[n] != '\0') ++n;
        memcpy(out->video_driver, driver, n);
    }
    out->video_driver[n] = '\0';
    out->event_time = LNV_EVENT_TIME_RECEIVED;
    out->windows = true;
    out->clipboard = true;
    out->file_dialogs = true;
    out->cursors = true;
    out->text_input = true;
    out->fullscreen = true;
}

static void lnv_sdl_pump_drag_and_prefs_(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    bool dirty = false;
#if defined(_WIN32)
    dirty = lnv_win32_system_prefs_take_dirty_(s->sys_prefs_state);
    if (lnv_win32_system_prefs_take_locale_changed_(s->sys_prefs_state)) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_LOCALE_CHANGED;
        ev.timestamp_ns = lnv_time_now_ns();
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0u);
    }
    if (p->mc_pump != NULL) p->mc_pump(p);
#elif defined(__APPLE__)
    {
        LnvPlatformWindow *w;
        for (w = p->windows; w != NULL; w = w->next) {
            LnvSdlWindow_ *sw = lnv_sdl_win_(w);
            if (sw == NULL || sw->win == NULL) continue;
            lnv_cocoa_ground_keep_(&sw->ground, w->click_through);
            if (sw->pulled) (void)lnv_cocoa_layer_pulled_(sw->nswindow, w->surface.layer, &sw->pulled);      /* let go */
        }
    }
    lnv_sdl_opened_send_(p);
    lnv_cocoa_app_menu_end_pump_(s->app_menu_state);
    lnv_cocoa_drag_pump_(p, s->drag_state);
    if (p->clip_offer_look != NULL) p->clip_offer_look(p);
    dirty = lnv_cocoa_system_prefs_take_dirty_(s->sys_prefs_state);
#elif defined(__linux__) && !defined(__ANDROID__)
    {
        const char *drv = SDL_GetCurrentVideoDriver();
        if (drv != NULL && strcmp(drv, "x11") == 0) {
            if (p->x11_clip != NULL) lnv_x11_clip_pump_(p);
            if (p->drop_in_pump != NULL) p->drop_in_pump(p);
            if (s->drag_hooks.pump != NULL) s->drag_hooks.pump(p, s->drag_state);
        } else if (drv != NULL && strcmp(drv, "wayland") == 0) {
            lnv_wayland_drag_pump_(p, s->drag_state);
            if (p->wl_clip != NULL) lnv_wl_clip_pump_(p);
            if (p->drop_in_pump != NULL) p->drop_in_pump(p);
        }
    }
    dirty = lnv_linux_system_prefs_take_dirty_(s->sys_prefs_state);
    if (p->mc_pump != NULL) p->mc_pump(p);
#endif
    if (dirty) {
        lnv_sdl_check_system_prefs_changed_(p);
    }
}

static bool lnv_sdl_drag_needs_short_wait_(const LnvPlatform *p)
{
    if (p->active_drag_id != 0ull) return true;
#if defined(__linux__) && !defined(__ANDROID__)
    {
        const char *drv = SDL_GetCurrentVideoDriver();
        if (drv != NULL && strcmp(drv, "x11") == 0) {
            if (p->x11_clip != NULL && lnv_x11_clip_has_pending_(p)) return true;
            if (p->drop_in_busy != NULL && p->drop_in_busy(p)) return true;
        } else if (drv != NULL && strcmp(drv, "wayland") == 0) {
            if (p->wl_clip != NULL && lnv_wl_clip_has_pending_(p)) return true;
            if (p->drop_in_busy != NULL && p->drop_in_busy(p)) return true;
            return lnv_wayland_drag_has_pending_work_(lnv_sdl_const_(p)->drag_state);
        }
    }
#endif
    return false;
}

#if defined(_WIN32)
#  ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#    define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#  endif

static HANDLE lnv_sdl_win32_get_wait_timer_(LnvSdl_ *s)
{
    if (s->wait_timer != NULL) return s->wait_timer;
    if (s->wait_timer_init_failed) return NULL;
    s->wait_timer = CreateWaitableTimerExW(
        NULL, NULL,
        CREATE_WAITABLE_TIMER_MANUAL_RESET | CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_MODIFY_STATE | SYNCHRONIZE);
    if (s->wait_timer == NULL) s->wait_timer_init_failed = true;
    return s->wait_timer;
}
#endif

static void lnv_sdl_pump(LnvPlatform *p, int64_t timeout_ns)
{
    SDL_Event e;
    bool has_deadline = (timeout_ns > 0);
    int64_t deadline = has_deadline ? (lnv_time_now_ns() + timeout_ns) : 0;
    if (timeout_ns != 0 && lnv_platform_queue_empty_(p)) {
#if defined(_WIN32)
        LnvSdl_ *s = lnv_sdl_(p);
        const char *drv = SDL_GetCurrentVideoDriver();
        bool use_win32_timer = (drv != NULL && strcmp(drv, "windows") == 0);
        HANDLE timer = (use_win32_timer && (has_deadline || lnv_sdl_drag_needs_short_wait_(p)))
                           ? lnv_sdl_win32_get_wait_timer_(s)
                           : NULL;
        if (timer != NULL) {
            for (;;) {
                bool short_wait = lnv_sdl_drag_needs_short_wait_(p);
                int64_t rem_ns;
                LARGE_INTEGER due;
                HANDLE handles[2];
                DWORD n_handles = 1u;
                DWORD wr;
                if (s->wake_event != NULL) (void)ResetEvent(s->wake_event);
                while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
                lnv_sdl_pump_drag_and_prefs_(p);
                if (!lnv_platform_queue_empty_(p) || p->woken) break;
                if (has_deadline) {
                    rem_ns = deadline - lnv_time_now_ns();
                    if (rem_ns <= 0) break;
                } else {
                    rem_ns = 20 * LNV_NS_PER_MS;
                }
                if (short_wait && rem_ns > 20 * LNV_NS_PER_MS) rem_ns = 20 * LNV_NS_PER_MS;
                {
                    int64_t ticks_100ns = (rem_ns > (INT64_MAX - 99)) ? (INT64_MAX / 100) : ((rem_ns + 99) / 100);
                    if (ticks_100ns < 1) ticks_100ns = 1;
                    due.QuadPart = -(LONGLONG)ticks_100ns;
                }
                if (!SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
                    int64_t m = rem_ns / 1000000 + (rem_ns % 1000000 != 0);
                    Sint32 ms = m > INT_MAX ? INT_MAX : (Sint32)m;
                    if (SDL_WaitEventTimeout(&e, ms)) lnv_sdl_translate_(p, &e);
                    while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
                    lnv_sdl_pump_drag_and_prefs_(p);
                    break;
                }
                handles[0] = timer;
                if (s->wake_event != NULL) handles[n_handles++] = s->wake_event;
                wr = MsgWaitForMultipleObjectsEx(n_handles, handles, INFINITE, QS_ALLINPUT, 0u);
                while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
                lnv_sdl_pump_drag_and_prefs_(p);
                if (!lnv_platform_queue_empty_(p) || p->woken) break;
                if (wr == WAIT_OBJECT_0 || wr == WAIT_FAILED) break;
                if (!short_wait && (!has_deadline || lnv_time_now_ns() >= deadline)) break;
            }
            return;
        }
#endif
        for (;;) {
            Sint32 ms = -1;
            bool short_wait = lnv_sdl_drag_needs_short_wait_(p);
            if (has_deadline) {
                int64_t rem = deadline - lnv_time_now_ns();
                if (rem <= 0) break;
                {
                    int64_t m = rem / 1000000 + (rem % 1000000 != 0);
                    ms = m > INT_MAX ? INT_MAX : (Sint32)m;
                }
            }
            if (short_wait && (ms < 0 || ms > 20)) ms = 20;
#if defined(__linux__) && !defined(__ANDROID__)
            if (lnv_sdl_(p)->is_wayland && lnv_wayland_is_hovering_(lnv_sdl_(p)->drag_state)) {
                int32_t hms = (ms < 0 || ms > 20) ? 20 : ms;
                lnv_wayland_hover_pump_(p, lnv_sdl_(p)->drag_state, hms);
                while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
                lnv_sdl_pump_drag_and_prefs_(p);
                if (!lnv_platform_queue_empty_(p) || p->woken) break;
                if (has_deadline && lnv_time_now_ns() >= deadline) break;
                continue;
            }
#endif
            if (SDL_WaitEventTimeout(&e, ms)) lnv_sdl_translate_(p, &e);
            while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
            lnv_sdl_pump_drag_and_prefs_(p);
            if (!lnv_platform_queue_empty_(p) || p->woken) break;
            if (!short_wait) break;
            if (has_deadline && lnv_time_now_ns() >= deadline) break;
        }
        return;
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_sdl_(p)->is_wayland && lnv_wayland_is_hovering_(lnv_sdl_(p)->drag_state)) {
        lnv_wayland_hover_pump_(p, lnv_sdl_(p)->drag_state, 0);
    }
#endif
    while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
    lnv_sdl_pump_drag_and_prefs_(p);
}

static void lnv_sdl_wake(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    SDL_Event e;
    SDL_zero(e);
    e.type = s->wake_type;
    (void)SDL_PushEvent(&e);   /* thread-safe */
#if defined(_WIN32)
    if (s->wake_event != NULL) (void)SetEvent(s->wake_event);
#elif defined(__linux__) && !defined(__ANDROID__)
    if (s->is_wayland) lnv_wayland_wake_pipe_(s->drag_state);
#endif
}

#if defined(_WIN32)
/*
 * Windows custom title bar (RFC-0011 §15.2, ADR-0004 decision 6):
 * Keeps standard WS_OVERLAPPEDWINDOW chrome so DWM rounded corners, shadow and Windows 11 Snap
 * Layouts stay active, removes the standard frame via WM_NCCALCSIZE=0 (with maximized work-area
 * inset), handles resize borders directly at max(SM_CXFRAME + SM_CXPADDEDBORDER, 8 DIP), and
 * delegates caption/button regions to the window's LnvPlatformHitTestFn.
 */
static void lnv_sdl_win32_emit_nc_pointer_(LnvPlatformWindow *w, HWND hwnd, UINT msg, LPARAM lParam)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    POINT pt;
    float f;
    LnvEvent ev;
    pt.x = GET_X_LPARAM(lParam);
    pt.y = GET_Y_LPARAM(lParam);
    ScreenToClient(hwnd, &pt);
    f = lnv_sdl_coords_per_dip_(sw->win);
    memset(&ev, 0, sizeof(ev));
    ev.window_id = w->id;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = (float)pt.x / f;
    ev.u.pointer.y = (float)pt.y / f;
    if (msg == WM_NCMOUSEMOVE) {
        ev.type = LNV_EVENT_POINTER_MOVE;
        ev.u.pointer.button = LNV_BUTTON_NONE;
        ev.u.pointer.buttons = (GetKeyState(VK_LBUTTON) < 0) ? LNV_BUTTON_MASK(LNV_BUTTON_LEFT) : 0u;
    } else if (msg == WM_NCLBUTTONDOWN || msg == WM_NCLBUTTONDBLCLK) {
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
        ev.u.pointer.clicks = (msg == WM_NCLBUTTONDBLCLK) ? 2u : 1u;
        ev.u.pointer.pressure = 1.0f;
    } else {
        ev.type = LNV_EVENT_POINTER_UP;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.buttons = 0u;
        ev.u.pointer.clicks = 1u;
    }
    (void)lnv_platform_queue_event_(w->platform, &ev, NULL, 0);
}

/*
 * WM_SIZING arrives before the window takes the size in `outer`. Drawing the frame for that size now
 * lets the compositor show the new content and the new border together. Drawing after the window has
 * grown is one frame late, and the uncovered edge flickers (KI-300). With "show window contents while
 * dragging" off the window keeps its size until the button is released, so nothing is drawn ahead.
 */
static void lnv_sdl_win32_presize_(LnvPlatformWindow *w, HWND hwnd, const RECT *outer)
{
    LnvPlatform *p = w->platform;
    LnvSdl_ *s = lnv_sdl_(p);
    RECT wr, cr;
    SDL_Event q;
    BOOL full_windows = TRUE;
    int cw, ch;
    if (!p->resize_ahead || p->live_fn == NULL || p->in_live || outer == NULL) return;
    if (SystemParametersInfoW(SPI_GETDRAGFULLWINDOWS, 0, &full_windows, 0) && !full_windows) return;
    if (!GetWindowRect(hwnd, &wr) || !GetClientRect(hwnd, &cr)) return;
    cw = (outer->right - outer->left) - ((wr.right - wr.left) - cr.right);
    ch = (outer->bottom - outer->top) - ((wr.bottom - wr.top) - cr.bottom);
    if (cw <= 0 || ch <= 0 || (cw == cr.right && ch == cr.bottom)) return;
    while (SDL_PeepEvents(&q, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) lnv_sdl_translate_(p, &q);
    s->presize_window = w;
    s->presize_w = cw;
    s->presize_h = ch;
    lnv_sdl_report_size_(p, w, 0);
    lnv_platform_live_resize_(p, w);
    s->presize_window = NULL;   /* the callback may have destroyed `w`: do not touch it here */
}

static LRESULT CALLBACK lnv_sdl_win32_subclass_proc_(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                     UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    LnvPlatformWindow *w = (LnvPlatformWindow *)dwRefData;
    LnvSdlWindow_ *sw = (w != NULL) ? lnv_sdl_win_(w) : NULL;
    LNV_UNUSED(uIdSubclass);
    /* RFC-0030 §3.1: prevent click-activation on NO_ACTIVATE overlay windows. */
    if (sw != NULL && sw->is_no_activate && msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    /* RFC-0017 §4.1: Windows UIA root provider hook (UiaRootObjectId == -25). */
    if (msg == WM_GETOBJECT && w != NULL && w->a11y_get_object_fn != NULL &&
        (LONG)lParam == (LONG)-25) {
        intptr_t lr = w->a11y_get_object_fn(w->a11y_get_object_user, w->id, (uintptr_t)wParam, (intptr_t)lParam);
        if (lr != 0) return (LRESULT)lr;
    }
    if (sw != NULL && msg == WM_ERASEBKGND && w->background.a != 0u && !sw->is_transparent) {
        HDC dc = (HDC)wParam;
        RECT rc;
        if (dc != NULL && GetClientRect(hwnd, &rc)) {
            (void)SetDCBrushColor(dc, RGB(w->background.r, w->background.g, w->background.b));
            (void)FillRect(dc, &rc, (HBRUSH)GetStockObject(DC_BRUSH));
            return 1;
        }
    }
    if (sw != NULL && (msg == WM_DISPLAYCHANGE || msg == WM_SETTINGCHANGE) && w->display_color_changed != NULL) {
        LnvPlatform *p = w->platform;
        w->display_color_changed(p, w);   /* HDR switched on or off, another profile, ... (RFC-0055) */
        if (!lnv_platform_queue_empty_(p)) lnv_sdl_wake(p);
    }
    if (sw != NULL && msg == WM_SETTINGCHANGE && w->material != LNV_WINDOW_MATERIAL_NONE) {
        LRESULT lr = DefSubclassProc(hwnd, msg, wParam, lParam);
        lnv_win32_material_shade_(hwnd, w->material_dark);   /* SDL has just made it like the system is now (RFC-0054 §4) */
        return lr;
    }
    if (sw != NULL && msg == WM_SIZING) {
        LRESULT lr = DefSubclassProc(hwnd, msg, wParam, lParam);   /* SDL may adjust the rectangle */
        lnv_sdl_win32_presize_(w, hwnd, (const RECT *)lParam);
        return lr;
    }
    if (sw != NULL && msg == WM_EXITSIZEMOVE) {
        /* A size announced by WM_SIZING may never have been taken (Esc): report the real one. */
        LRESULT lr = DefSubclassProc(hwnd, msg, wParam, lParam);
        LnvPlatform *p = w->platform;
        SDL_Event q;   /* earlier events first */
        while (SDL_PeepEvents(&q, 1, SDL_GETEVENT, SDL_EVENT_FIRST, SDL_EVENT_LAST) == 1) lnv_sdl_translate_(p, &q);
        lnv_sdl_report_size_(p, w, 0);
        /* This runs inside SDL's own wait, which would go back to sleep over the queue just emptied. */
        if (p->woken || !lnv_platform_queue_empty_(p)) lnv_sdl_wake(p);
        return lr;
    }
    if (sw != NULL && sw->custom_chrome) {
        switch (msg) {
        case WM_NCCALCSIZE:
            if (wParam == TRUE) {
                if (IsZoomed(hwnd) && !(SDL_GetWindowFlags(sw->win) & SDL_WINDOW_FULLSCREEN)) {
                    NCCALCSIZE_PARAMS *nc = (NCCALCSIZE_PARAMS *)lParam;
                    UINT dpi = GetDpiForWindow(hwnd);
                    int pad;
                    HMONITOR mon;
                    MONITORINFO mi;
                    if (dpi == 0u) dpi = 96u;
                    pad = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                    nc->rgrc[0].left += pad;
                    nc->rgrc[0].top += pad;
                    nc->rgrc[0].right -= pad;
                    nc->rgrc[0].bottom -= pad;
                    mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                    memset(&mi, 0, sizeof(mi));
                    mi.cbSize = sizeof(mi);
                    if (mon != NULL && GetMonitorInfoW(mon, &mi)) {
                        if (nc->rgrc[0].left < mi.rcWork.left) nc->rgrc[0].left = mi.rcWork.left;
                        if (nc->rgrc[0].top < mi.rcWork.top) nc->rgrc[0].top = mi.rcWork.top;
                        if (nc->rgrc[0].right > mi.rcWork.right) nc->rgrc[0].right = mi.rcWork.right;
                        if (nc->rgrc[0].bottom > mi.rcWork.bottom) nc->rgrc[0].bottom = mi.rcWork.bottom;
                    }
                }
                return 0;
            }
            break;

        case WM_NCHITTEST: {
            POINT pt;
            RECT crc;
            int cw, ch;
            pt.x = GET_X_LPARAM(lParam);
            pt.y = GET_Y_LPARAM(lParam);
            ScreenToClient(hwnd, &pt);
            GetClientRect(hwnd, &crc);
            cw = crc.right - crc.left;
            ch = crc.bottom - crc.top;
            if ((w->flags & LNV_PLATFORM_WINDOW_RESIZABLE) && !IsZoomed(hwnd) &&
                !(SDL_GetWindowFlags(sw->win) & SDL_WINDOW_FULLSCREEN)) {
                UINT dpi = GetDpiForWindow(hwnd);
                int sys_b, dip8, b;
                bool left, right, top, bottom;
                if (dpi == 0u) dpi = 96u;
                sys_b = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
                dip8 = (int)(8.0f * ((float)dpi / 96.0f) + 0.5f);
                b = sys_b > dip8 ? sys_b : dip8;
                left = pt.x < b;
                right = pt.x >= cw - b;
                top = pt.y < b;
                bottom = pt.y >= ch - b;
                if (top && left) return HTTOPLEFT;
                if (top && right) return HTTOPRIGHT;
                if (bottom && left) return HTBOTTOMLEFT;
                if (bottom && right) return HTBOTTOMRIGHT;
                if (top) return HTTOP;
                if (bottom) return HTBOTTOM;
                if (left) return HTLEFT;
                if (right) return HTRIGHT;
            }
            if (w->hit_test_fn != NULL) {
                float f = lnv_sdl_coords_per_dip_(sw->win);
                LnvWindowHit hit = w->hit_test_fn(w->hit_test_user, w->id, (float)pt.x / f, (float)pt.y / f);
                switch (hit) {
                case LNV_WINDOW_HIT_CAPTION: return HTCAPTION;
                case LNV_WINDOW_HIT_MINIMIZE: return HTMINBUTTON;
                case LNV_WINDOW_HIT_MAXIMIZE: return HTMAXBUTTON;
                case LNV_WINDOW_HIT_CLOSE: return HTCLOSE;
                default: return HTCLIENT;
                }
            }
            return HTCLIENT;
        }

        case WM_NCMOUSEMOVE:
            if (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) {
                if (!sw->nc_tracking) {
                    TRACKMOUSEEVENT tme;
                    memset(&tme, 0, sizeof(tme));
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE | TME_NONCLIENT;
                    tme.hwndTrack = hwnd;
                    (void)TrackMouseEvent(&tme);
                    sw->nc_tracking = true;
                }
                lnv_sdl_win32_emit_nc_pointer_(w, hwnd, msg, lParam);
                return 0;
            }
            if (sw->nc_tracking) {
                /* Pointer moved from a caption button onto another non-client area (e.g. HTCAPTION):
                 * forward a move so UI clears the button hover state. */
                lnv_sdl_win32_emit_nc_pointer_(w, hwnd, msg, lParam);
            }
            break;

        case WM_NCMOUSELEAVE:
            sw->nc_tracking = false;
            {
                POINT pt;
                RECT crc;
                bool in_client = false;
                if (GetCursorPos(&pt) && GetClientRect(hwnd, &crc)) {
                    ScreenToClient(hwnd, &pt);
                    in_client = PtInRect(&crc, pt) != 0;
                }
                if (!in_client) {
                    LnvEvent ev;
                    memset(&ev, 0, sizeof(ev));
                    ev.type = LNV_EVENT_WINDOW_POINTER_LEAVE;
                    ev.window_id = w->id;
                    ev.timestamp_ns = lnv_time_now_ns();
                    (void)lnv_platform_queue_event_(w->platform, &ev, NULL, 0);
                }
            }
            return 0;

        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
        case WM_NCLBUTTONUP:
            if (wParam == HTMINBUTTON || wParam == HTMAXBUTTON || wParam == HTCLOSE) {
                /* Suppress DefWindowProcW classic caption button rendering and route click to UI. */
                lnv_sdl_win32_emit_nc_pointer_(w, hwnd, msg, lParam);
                return 0;
            }
            break;

        default:
            break;
        }
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}
#else
/* Linux / macOS custom title bar (RFC-0011 §15.2): resize borders + SDL_SetWindowHitTest. */
static SDL_HitTestResult SDLCALL lnv_sdl_hit_test_(SDL_Window *win, const SDL_Point *pt, void *userdata)
{
    LnvPlatformWindow *w = (LnvPlatformWindow *)userdata;
    float f;
    if (w == NULL) return SDL_HITTEST_NORMAL;
    f = lnv_sdl_coords_per_dip_(win);
    if ((w->flags & LNV_PLATFORM_WINDOW_RESIZABLE) &&
        !(SDL_GetWindowFlags(win) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))) {
        int cw = 0, ch = 0;
        int b = (int)(8.0f * f + 0.5f);
        bool left, right, top, bottom;
        if (b < 8) b = 8;
        (void)SDL_GetWindowSize(win, &cw, &ch);
        left = pt->x < b;
        right = pt->x >= cw - b;
        top = pt->y < b;
        bottom = pt->y >= ch - b;
        if (top && left) return SDL_HITTEST_RESIZE_TOPLEFT;
        if (top && right) return SDL_HITTEST_RESIZE_TOPRIGHT;
        if (bottom && left) return SDL_HITTEST_RESIZE_BOTTOMLEFT;
        if (bottom && right) return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (top) return SDL_HITTEST_RESIZE_TOP;
        if (bottom) return SDL_HITTEST_RESIZE_BOTTOM;
        if (left) return SDL_HITTEST_RESIZE_LEFT;
        if (right) return SDL_HITTEST_RESIZE_RIGHT;
    }
    if (w->hit_test_fn != NULL) {
        LnvWindowHit hit = w->hit_test_fn(w->hit_test_user, w->id, (float)pt->x / f, (float)pt->y / f);
        if (hit == LNV_WINDOW_HIT_CAPTION) return SDL_HITTEST_DRAGGABLE;
    }
    return SDL_HITTEST_NORMAL;
}
#endif

#if defined(__APPLE__)
static bool lnv_sdl_is_cocoa_driver_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && strcmp(drv, "cocoa") == 0;
}
#endif

#if defined(_WIN32)
#  include "../core/win32_overlay_bridge.h"

static bool lnv_sdl_is_win32_driver_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && strcmp(drv, "windows") == 0;
}

static bool lnv_sdl_win32_register_overlay_class_(void)
{
    HINSTANCE hinst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    if (GetClassInfoExW(hinst, LNV_WIN32_OVERLAY_CLASS_, &wc)) {
        return true;
    }
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = (UINT)sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(NULL, MAKEINTRESOURCEW(32512)); /* IDC_ARROW */
    wc.lpszClassName = LNV_WIN32_OVERLAY_CLASS_;
    if (RegisterClassExW(&wc) != 0) return true;
    return GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
}

static HWND lnv_sdl_win32_create_overlay_hwnd_(const LnvPlatformWindowDesc *desc,
                                               bool want_transparent,
                                               bool want_no_activate,
                                               bool want_custom_chrome)
{
    DWORD ex_style;
    DWORD style;
    RECT rc;
    if (!lnv_sdl_win32_register_overlay_class_()) return NULL;
    ex_style = (desc->flags & LNV_PLATFORM_WINDOW_UTILITY) ? WS_EX_TOOLWINDOW : WS_EX_APPWINDOW;
    if (want_transparent) ex_style |= WS_EX_NOREDIRECTIONBITMAP;
    if (want_no_activate) ex_style |= WS_EX_NOACTIVATE;
    if (desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) ex_style |= WS_EX_TOPMOST;
    if (want_custom_chrome || (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS)) {
        style = WS_POPUP;
    } else if (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) {
        style = WS_OVERLAPPEDWINDOW;
    } else {
        style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    }
    rc.left = 0;
    rc.top = 0;
    rc.right = desc->width;
    rc.bottom = desc->height;
    (void)AdjustWindowRectExForDpi(&rc, style, FALSE, ex_style, 96u);
    {
        int win_w = rc.right - rc.left;
        int win_h = rc.bottom - rc.top;
        int x = CW_USEDEFAULT;
        int y = CW_USEDEFAULT;
        RECT work;
        if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
            x = work.left + ((work.right - work.left) - win_w) / 2;
            y = work.top + ((work.bottom - work.top) - win_h) / 2;
        }
        return CreateWindowExW(ex_style, LNV_WIN32_OVERLAY_CLASS_, L"", style,
                               x, y, win_w, win_h,
                               NULL, NULL, GetModuleHandleW(NULL), NULL);
    }
}
#endif

static void lnv_sdl_window_destroy(LnvPlatform *p, LnvPlatformWindow *w);
static void lnv_sdl_caps_ex(const LnvPlatform *p, LnvPlatformCapsEx *out);

static LnvResult lnv_sdl_window_create(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvSdlWindow_ *sw;
    SDL_PropertiesID props = 0;
    float f;
    int pw = 0, ph = 0;
    bool want_custom_chrome = (desc->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0;
    bool want_transparent = (desc->flags & LNV_PLATFORM_WINDOW_TRANSPARENT) != 0;
    bool want_no_activate = (desc->flags & LNV_PLATFORM_WINDOW_NO_ACTIVATE) != 0;
    lnv_sdl_caps_ex(p, &cx);
    if ((desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) != 0u && !cx.window_always_on_top) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP is unsupported on this SDL3 video driver");
    }
    if ((desc->parent != NULL || (desc->flags & LNV_PLATFORM_WINDOW_MODAL) != 0u) && !cx.window_parent_modal) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: parent/modal windows are unsupported on this SDL3 video driver");
    }
    if (want_transparent && !cx.window_transparent) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: LNV_PLATFORM_WINDOW_TRANSPARENT is unsupported on this SDL3 video driver");
    }
    if (want_no_activate && !cx.window_no_activate) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: LNV_PLATFORM_WINDOW_NO_ACTIVATE is unsupported on this SDL3 video driver");
    }
    if (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) flags |= SDL_WINDOW_RESIZABLE;
    if (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS) flags |= SDL_WINDOW_BORDERLESS;
    if (desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) flags |= SDL_WINDOW_ALWAYS_ON_TOP;
    if (desc->flags & LNV_PLATFORM_WINDOW_UTILITY) flags |= SDL_WINDOW_UTILITY;
#if !defined(_WIN32)
    if (want_custom_chrome) flags |= SDL_WINDOW_BORDERLESS;
#endif
#if defined(__APPLE__)
    flags |= SDL_WINDOW_METAL;
    if (want_transparent) flags |= SDL_WINDOW_TRANSPARENT;
#elif defined(__linux__) && !defined(__ANDROID__)
    if (want_transparent) flags |= SDL_WINDOW_TRANSPARENT;
    if (want_no_activate) flags |= SDL_WINDOW_NOT_FOCUSABLE;
#endif
    sw = (LnvSdlWindow_ *)lnv_alloc(p->allocator, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
    if (sw == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_window_create: out of memory");
    memset(sw, 0, sizeof(*sw));
#if defined(_WIN32)
    if (want_transparent || want_no_activate) {
        /* SDL3 3.4.22 lacks SDL_PROP_WINDOW_CREATE_WIN32_STYLE_EX_NUMBER and its
         * SDL_WINDOW_TRANSPARENT uses DwmEnableBlurBehindWindow instead of WS_EX_NOREDIRECTIONBITMAP.
         * Create the HWND directly and wrap it via SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER (RFC-0030 §4.1). */
        HWND ov_hwnd = lnv_sdl_win32_create_overlay_hwnd_(desc, want_transparent, want_no_activate,
                                                          want_custom_chrome);
        SDL_PropertiesID wp;
        if (ov_hwnd == NULL) {
            lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_window_create: CreateWindowExW failed for overlay window");
        }
        sw->owned_hwnd = ov_hwnd;
        sw->hwnd = ov_hwnd;
        sw->is_transparent = want_transparent;
        sw->is_no_activate = want_no_activate;
        sw->orig_ex_layered = (GetWindowLongPtrW(ov_hwnd, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;
        wp = SDL_CreateProperties();
        if (wp == 0) {
            (void)DestroyWindow(ov_hwnd);
            lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_window_create: SDL_CreateProperties failed");
        }
        (void)SDL_SetPointerProperty(wp, SDL_PROP_WINDOW_CREATE_WIN32_HWND_POINTER, ov_hwnd);
        (void)SDL_SetStringProperty(wp, SDL_PROP_WINDOW_CREATE_TITLE_STRING, w->title);
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
        if (desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) {
            (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_ALWAYS_ON_TOP_BOOLEAN, true);
        }
        if (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS) {
            (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, true);
        }
        if (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) {
            (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
        }
        if (want_no_activate) {
            (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
        }
        sw->win = SDL_CreateWindowWithProperties(wp);
        SDL_DestroyProperties(wp);
        if (sw->win == NULL) {
            (void)DestroyWindow(ov_hwnd);
            lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
            return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_CreateWindowWithProperties(HWND)");
        }
        (void)SDL_SetWindowTitle(sw->win, w->title);
        if (want_transparent) {
            LnvWin32OverlayState_ *ov = (LnvWin32OverlayState_ *)lnv_alloc(
                p->allocator, sizeof(LnvWin32OverlayState_), LNV_ALIGNOF(LnvWin32OverlayState_));
            if (ov == NULL) {
                w->backend = sw;
                lnv_sdl_window_destroy(p, w);
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_window_create: out of memory");
            }
            memset(ov, 0, sizeof(*ov));
            ov->magic = LNV_WIN32_OVERLAY_MAGIC_;
            ov->version = LNV_WIN32_OVERLAY_VERSION_;
            ov->struct_size = (uint32_t)sizeof(LnvWin32OverlayState_);
            ov->opacity = 1.0f;
            ov->applied_opacity = 1.0f;
            InitializeSRWLock(&ov->lock);
            if (!SetPropW(ov_hwnd, LNV_WIN32_OVERLAY_PROP_NAME_, (HANDLE)ov)) {
                lnv_free(p->allocator, ov, sizeof(LnvWin32OverlayState_), LNV_ALIGNOF(LnvWin32OverlayState_));
                w->backend = sw;
                lnv_sdl_window_destroy(p, w);
                return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_create: SetPropW failed");
            }
            sw->overlay_state = ov;
        }
    } else {
        sw->win = SDL_CreateWindow(w->title, desc->width, desc->height, flags);
    }
#elif defined(__APPLE__)
    if (want_no_activate) {
        /* A click on a window brings its program to the front unless the window is an NSPanel, and SDL makes none (RFC-0030 §4.3). */
        const bool bare = (flags & SDL_WINDOW_BORDERLESS) != 0;
        const SDL_PropertiesID wp = SDL_CreateProperties();
        sw->panel = lnv_cocoa_panel_create_(w->title, desc->width, desc->height, bare, (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) != 0u);
        if (wp != 0 && sw->panel != NULL && SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, (Sint64)(flags | SDL_WINDOW_HIDDEN)) &&
            SDL_SetPointerProperty(wp, SDL_PROP_WINDOW_CREATE_COCOA_WINDOW_POINTER, sw->panel)) {
            sw->win = SDL_CreateWindowWithProperties(wp);
        }
        SDL_DestroyProperties(wp);
        if (sw->win == NULL) lnv_cocoa_panel_destroy_(sw->panel);
        /* SDL has read the style, and does not know a window without a frame that is a panel. */
        else if (bare) (void)SDL_SetWindowBordered(sw->win, false);
    } else {
        sw->win = SDL_CreateWindow(w->title, desc->width, desc->height, flags);
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    if (want_transparent && lnv_x11c_is_x11_driver_()) {
        /* Lunivect builds SDL3 without OpenGL/EGL, so X11_CreateWindow ignores SDL_WINDOW_TRANSPARENT
         * and SDL_HINT_VIDEO_X11_WINDOW_VISUALID (SDL_x11window.c:601). Create the 32-bit ARGB window
         * on SDL's Display* and wrap it via SDL_PROP_WINDOW_CREATE_X11_WINDOW_NUMBER (RFC-0030 §4.2). */
        const bool want_borderless = want_custom_chrome || (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS) != 0u;
        const bool want_resizable = (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) != 0u;
        const bool want_on_top = (desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) != 0u;
        SDL_PropertiesID wp;
        if (!lnv_x11_create_argb32_window_(desc->width, desc->height, desc->flags,
                                           &sw->owned_x11_dpy, &sw->owned_x11_win, &sw->owned_x11_cmap)) {
            lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_window_create: failed to create 32-bit ARGB X11 window");
        }
        wp = SDL_CreateProperties();
        if (wp == 0) {
            lnv_x11_destroy_argb32_window_(sw->owned_x11_dpy, sw->owned_x11_win, sw->owned_x11_cmap);
            lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                      "lnv_platform_window_create: SDL_CreateProperties failed");
        }
        (void)SDL_SetNumberProperty(wp, SDL_PROP_WINDOW_CREATE_X11_WINDOW_NUMBER, (Sint64)sw->owned_x11_win);
        (void)SDL_SetStringProperty(wp, SDL_PROP_WINDOW_CREATE_TITLE_STRING, w->title);
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_HIDDEN_BOOLEAN, true);
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_HIGH_PIXEL_DENSITY_BOOLEAN, true);
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_TRANSPARENT_BOOLEAN, true);
        /* Seed BORDERLESS/RESIZABLE/ALWAYS_ON_TOP inverted so the post-create SDL_SetWindow* calls
         * always see want != have and write _MOTIF_WM_HINTS, WM_NORMAL_HINTS, and _NET_WM_STATE
         * (SDL3's X11_CreateWindow skips property setup when wrapping an external X11 window). */
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_BORDERLESS_BOOLEAN, !want_borderless);
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, !want_resizable);
        (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_ALWAYS_ON_TOP_BOOLEAN, !want_on_top);
        if (desc->flags & LNV_PLATFORM_WINDOW_UTILITY) {
            (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_UTILITY_BOOLEAN, true);
        }
        if (want_no_activate) {
            (void)SDL_SetBooleanProperty(wp, SDL_PROP_WINDOW_CREATE_FOCUSABLE_BOOLEAN, false);
        }
        sw->win = SDL_CreateWindowWithProperties(wp);
        SDL_DestroyProperties(wp);
        if (sw->win == NULL) {
            lnv_x11_destroy_argb32_window_(sw->owned_x11_dpy, sw->owned_x11_win, sw->owned_x11_cmap);
            lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
            return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_CreateWindowWithProperties(X11 ARGB32)");
        }
        (void)SDL_SetWindowTitle(sw->win, w->title);
        (void)SDL_SetWindowBordered(sw->win, !want_borderless);
        (void)SDL_SetWindowResizable(sw->win, want_resizable);
        (void)SDL_SetWindowAlwaysOnTop(sw->win, want_on_top);
    } else {
        sw->win = SDL_CreateWindow(w->title, desc->width, desc->height, flags);
    }
#else
    sw->win = SDL_CreateWindow(w->title, desc->width, desc->height, flags);
#endif
    if (sw->win == NULL) {
        lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
        return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_CreateWindow");
    }
    w->backend = sw;
    if ((desc->flags & LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP) != 0u &&
        (SDL_GetWindowFlags(sw->win) & SDL_WINDOW_ALWAYS_ON_TOP) == 0u) {
        lnv_sdl_window_destroy(p, w);
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_create: SDL3 driver did not honor LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP");
    }
    f = lnv_sdl_window_coords_per_dip_(sw);
#if defined(_WIN32)
    props = SDL_GetWindowProperties(sw->win);
    w->surface.kind = LNV_NATIVE_SURFACE_WIN32;
    w->surface.window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    sw->hwnd = (HWND)w->surface.window;
    if (sw->hwnd != NULL && SetWindowSubclass(sw->hwnd, lnv_sdl_win32_subclass_proc_, 1u, (DWORD_PTR)w)) {
        sw->win32_subclass = true;
    }
    if (want_custom_chrome && sw->win32_subclass) {
        MARGINS margins = {0, 0, 0, 1};
        int want_w = (int)((float)desc->width * f + 0.5f);
        int want_h = (int)((float)desc->height * f + 0.5f);
        sw->custom_chrome = true;
        if (!want_transparent) {
            (void)DwmExtendFrameIntoClientArea(sw->hwnd, &margins);
        }
        /* Re-apply exact client dimensions after WM_NCCALCSIZE=0 removes the standard frame. */
        (void)SetWindowPos(sw->hwnd, NULL, 0, 0, want_w, want_h,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    } else if (f != 1.0f) {
        (void)SDL_SetWindowSize(sw->win, (int)((float)desc->width * f + 0.5f), (int)((float)desc->height * f + 0.5f));
    }
#elif defined(__APPLE__)
    props = SDL_GetWindowProperties(sw->win);
    sw->nswindow = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, NULL);
    if (sw->nswindow != NULL) sw->back = lnv_cocoa_back_watch_(sw->nswindow);
    if (f != 1.0f) (void)SDL_SetWindowSize(sw->win, (int)((float)desc->width * f + 0.5f), (int)((float)desc->height * f + 0.5f));
    if (want_custom_chrome) {
        if (SDL_SetWindowHitTest(sw->win, lnv_sdl_hit_test_, w)) {
            sw->custom_chrome = true;
        } else if (!(desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS)) {
            (void)SDL_SetWindowBordered(sw->win, true);
        }
    }
    sw->metal_view = SDL_Metal_CreateView(sw->win);
    if (sw->metal_view == NULL) {
        LnvResult out_r = lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_Metal_CreateView");
        lnv_sdl_window_destroy(p, w);
        return out_r;
    }
    {
        void *metal_layer = SDL_Metal_GetLayer(sw->metal_view);
        if (metal_layer == NULL) {
            LnvResult out_r = lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_Metal_GetLayer");
            lnv_sdl_window_destroy(p, w);
            return out_r;
        }
        w->surface.kind = LNV_NATIVE_SURFACE_COCOA;
        w->surface.window = sw->metal_view;
        w->surface.layer = metal_layer;
    }
    if (!want_transparent) lnv_cocoa_layer_ground_(w->surface.layer, desc->background);
    if (want_transparent && sw->nswindow != NULL) {
        lnv_cocoa_ground_init_(&sw->ground, sw->nswindow,
                               sw->custom_chrome                                         ? LNV_COCOA_FRAME_OWN_
                               : (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS) != 0u ? LNV_COCOA_FRAME_BARE_
                                                                                        : LNV_COCOA_FRAME_SYSTEM_);
    }
#else
    if (f != 1.0f) (void)SDL_SetWindowSize(sw->win, (int)((float)desc->width * f + 0.5f), (int)((float)desc->height * f + 0.5f));
    if (want_custom_chrome) {
        if (SDL_SetWindowHitTest(sw->win, lnv_sdl_hit_test_, w)) {
            sw->custom_chrome = true;
        } else if (!(desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS)) {
            (void)SDL_SetWindowBordered(sw->win, true);
        }
    }
    props = SDL_GetWindowProperties(sw->win);
    if (strcmp(SDL_GetCurrentVideoDriver(), "wayland") == 0) {
        w->surface.kind = LNV_NATIVE_SURFACE_WAYLAND;
        w->surface.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, NULL);
        w->surface.window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, NULL);
    } else if (strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0) {
        w->surface.kind = LNV_NATIVE_SURFACE_XLIB;
        w->surface.display = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
        w->surface.window_id = (uint64_t)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
#if defined(__linux__) && !defined(__ANDROID__)
        if (want_transparent && !lnv_x11_window_has_depth32_(w)) {
            lnv_sdl_window_destroy(p, w);
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_window_create: X11 window did not obtain a 32-bit ARGB visual");
        }
        if (want_no_activate) lnv_x11_window_set_no_activate_hints_(w);
        if (desc->background.a != 0u) (void)lnv_x11_window_set_background_(p, w, desc->background);
#endif
    }
#endif
    if (desc->parent != NULL) {
        if (!SDL_SetWindowParent(sw->win, lnv_sdl_win_(desc->parent)->win)) {
            const char *err = SDL_GetError();
            LnvResult r = (err != NULL && strstr(err, "not supported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_IO;
            LnvResult out_r = lnv_sdl_fail_(p, r, "SDL_SetWindowParent");
            lnv_sdl_window_destroy(p, w);
            return out_r;
        }
    }
    if ((desc->flags & LNV_PLATFORM_WINDOW_MODAL) != 0u) {
        if (!SDL_SetWindowModal(sw->win, true)) {
            const char *err = SDL_GetError();
            LnvResult r = (err != NULL && strstr(err, "not supported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_IO;
            LnvResult out_r = lnv_sdl_fail_(p, r, "SDL_SetWindowModal");
            lnv_sdl_window_destroy(p, w);
            return out_r;
        }
    }
    if (desc->min_width > 0 || desc->min_height > 0 || desc->max_width > 0 || desc->max_height > 0) {
        LnvResult lr = lnv_sdl_apply_size_limits_(p, w, desc->min_width, desc->min_height,
                                                  desc->max_width, desc->max_height, f);
        if (lr != LNV_OK) {
            lnv_sdl_window_destroy(p, w);
            return lr;
        }
    }
    if (desc->flags & LNV_PLATFORM_WINDOW_FULLSCREEN) (void)SDL_SetWindowFullscreen(sw->win, true);
    /* Always go through SDL_ShowWindow: WIN_ShowWindow detects WS_EX_NOACTIVATE and uses
     * SetWindowPos(SWP_SHOWWINDOW | SWP_NOACTIVATE) with showing_window=true so SDL_OnWindowShown
     * does not trigger ShowWindow(SW_RESTORE) and steal focus. */
    if (!(desc->flags & LNV_PLATFORM_WINDOW_HIDDEN)) {
#if defined(__linux__) && !defined(__ANDROID__)
        unsigned long prev_focus = 0ul;
        int prev_revert = 0;
        bool x11_no_act = want_no_activate && lnv_x11c_is_x11_driver_();
        if (x11_no_act) lnv_x11_window_before_show_no_activate_(w, &prev_focus, &prev_revert);
#endif
        (void)SDL_ShowWindow(sw->win);
#if defined(__linux__) && !defined(__ANDROID__)
        if (x11_no_act) lnv_x11_window_after_show_no_activate_(w, prev_focus, prev_revert);
#endif
#if defined(__APPLE__)
        if (sw->panel != NULL) lnv_cocoa_panel_show_(sw->panel);
#endif
    }
    /* Initial state; later changes arrive as RESIZED / SCALE_CHANGED events. */
    {
        int cw = 0, ch = 0;
        (void)SDL_GetWindowSize(sw->win, &cw, &ch);
        (void)SDL_GetWindowSizeInPixels(sw->win, &pw, &ph);
        f = lnv_sdl_window_coords_per_dip_(sw);
        w->width = (int32_t)((float)cw / f + 0.5f);
        w->height = (int32_t)((float)ch / f + 0.5f);
        w->pixel_width = pw;
        w->pixel_height = ph;
        w->scale = SDL_GetWindowDisplayScale(sw->win);
        if (!(w->scale > 0.0f)) w->scale = 1.0f;
        sw->last_w = w->width;
        sw->last_h = w->height;
        sw->last_pw = pw;
        sw->last_ph = ph;
        sw->last_scale = w->scale;
        sw->last_coords_per_dip = f;
    }
    return LNV_OK;
}

static bool lnv_sdl_is_descendant_(SDL_Window *candidate, SDL_Window *ancestor)
{
    SDL_Window *slow = candidate != NULL ? SDL_GetWindowParent(candidate) : NULL;
    SDL_Window *fast = slow;
    while (slow != NULL) {
        if (slow == ancestor) return true;
        slow = SDL_GetWindowParent(slow);
        if (fast != NULL) {
            fast = SDL_GetWindowParent(fast);
            if (fast == ancestor) return true;
            if (fast != NULL) {
                fast = SDL_GetWindowParent(fast);
                if (fast == ancestor) return true;
            }
            if (fast == slow) break; /* defensive cycle guard; no fixed depth truncation */
        }
    }
    return false;
}

static void lnv_sdl_teardown_native_hooks_(LnvPlatform *p, LnvSdlWindow_ *sw)
{
    LNV_UNUSED(p);
    LNV_UNUSED(sw);
#if defined(_WIN32)
    if (sw->overlay_state != NULL) {
        LnvWin32OverlayState_ *ov = (LnvWin32OverlayState_ *)sw->overlay_state;
        if (sw->hwnd != NULL && IsWindow(sw->hwnd)) {
            (void)RemovePropW(sw->hwnd, LNV_WIN32_OVERLAY_PROP_NAME_);
        }
        AcquireSRWLockExclusive(&ov->lock);
        ov->on_opacity = NULL;
        ov->gpu_ctx = NULL;
        ReleaseSRWLockExclusive(&ov->lock);
        lnv_free(p->allocator, sw->overlay_state, sizeof(LnvWin32OverlayState_),
                 LNV_ALIGNOF(LnvWin32OverlayState_));
        sw->overlay_state = NULL;
    }
    if (sw->win32_subclass && sw->hwnd != NULL) {
        (void)RemoveWindowSubclass(sw->hwnd, lnv_sdl_win32_subclass_proc_, 1u);
        sw->win32_subclass = false;
    }
    sw->hwnd = NULL;
#endif
#if defined(__APPLE__)
    lnv_cocoa_back_free_(sw->back);
    sw->back = NULL;
    if (sw->metal_view != NULL) {
        SDL_Metal_DestroyView(sw->metal_view);
        sw->metal_view = NULL;
    }
#endif
}

static void lnv_sdl_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (sw == NULL) return;
    if (sw->win != NULL) {
        LnvPlatformWindow *c;
        /* SDL_DestroyWindow recursively destroys every still-attached child SDL_Window*
         * (SDL_video.c:4518-4522). Before destroying `sw->win`, invalidate any live Lunivect
         * descendant whose native SDL window is still attached to `sw->win` so later ops or
         * lnv_platform_window_destroy(child) never dereference or double-destroy it (KI-180). */
        for (c = p->windows; c != NULL; c = c->next) {
            LnvSdlWindow_ *c_sw;
            if (c == w) continue;
            c_sw = lnv_sdl_win_(c);
            if (c_sw != NULL && c_sw->win != NULL && lnv_sdl_is_descendant_(c_sw->win, sw->win)) {
                if (p->drop_window != NULL) (void)p->drop_window(p, c, false);
                lnv_sdl_teardown_native_hooks_(p, c_sw);
                c_sw->win = NULL;
#if defined(_WIN32)
                /* Keep child owned_hwnd alive until SDL_DestroyWindow(parent) finishes CleanupWindowData. */
                if (c_sw->owned_hwnd != NULL) {
                    c_sw->destroy_owned_after_parent = true;
                }
#elif defined(__APPLE__)
                if (c_sw->panel != NULL) c_sw->panel_after_parent = true;
#endif
                c->native_lost = true;
                c->parent = NULL;
                c->modal = false;
                memset(&c->surface, 0, sizeof(c->surface));
                lnv_platform_drop_window_events_(p, c->id);
            }
        }
        if (p->drop_window != NULL) (void)p->drop_window(p, w, false);
        lnv_sdl_teardown_native_hooks_(p, sw);
        SDL_DestroyWindow(sw->win);
        sw->win = NULL;
#if defined(_WIN32)
        for (c = p->windows; c != NULL; c = c->next) {
            LnvSdlWindow_ *c_sw;
            if (c == w) continue;
            c_sw = lnv_sdl_win_(c);
            if (c_sw != NULL && c_sw->destroy_owned_after_parent) {
                c_sw->destroy_owned_after_parent = false;
                if (c_sw->owned_hwnd != NULL) {
                    if (IsWindow(c_sw->owned_hwnd)) (void)DestroyWindow(c_sw->owned_hwnd);
                    c_sw->owned_hwnd = NULL;
                }
            }
        }
#elif defined(__APPLE__)
        for (c = p->windows; c != NULL; c = c->next) {
            LnvSdlWindow_ *c_sw = c != w ? lnv_sdl_win_(c) : NULL;
            if (c_sw == NULL || !c_sw->panel_after_parent) continue;
            c_sw->panel_after_parent = false;
            lnv_cocoa_panel_destroy_(c_sw->panel);
            c_sw->panel = NULL;
        }
#endif
    } else {
        lnv_sdl_teardown_native_hooks_(p, sw);
    }
#if defined(_WIN32)
    /* SDL3 skips DestroyWindow for SDL_WINDOW_EXTERNAL HWNDs (SDL_windowswindow.c:602). */
    if (sw->owned_hwnd != NULL) {
        if (IsWindow(sw->owned_hwnd)) (void)DestroyWindow(sw->owned_hwnd);
        sw->owned_hwnd = NULL;
    }
#elif defined(__APPLE__)
    lnv_cocoa_panel_destroy_(sw->panel);       /* nor an NSWindow that it was given */
#elif defined(__linux__) && !defined(__ANDROID__)
    if (sw->owned_x11_win != 0ul || sw->owned_x11_cmap != 0ul) {
        lnv_x11_destroy_argb32_window_(sw->owned_x11_dpy, sw->owned_x11_win, sw->owned_x11_cmap);
        sw->owned_x11_dpy = NULL;
        sw->owned_x11_win = 0ul;
        sw->owned_x11_cmap = 0ul;
    }
#endif
    lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
    w->backend = NULL;
}

static LnvResult lnv_sdl_set_title(LnvPlatform *p, LnvPlatformWindow *w, const char *title)
{
    return SDL_SetWindowTitle(lnv_sdl_win_(w)->win, title) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetWindowTitle");
}

static LnvResult lnv_sdl_set_size(LnvPlatform *p, LnvPlatformWindow *w, int32_t width, int32_t height)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    SDL_Window *win = sw->win;
    float f = lnv_sdl_coords_per_dip_(win);
#if defined(_WIN32)
    /* Only custom chrome has no frame, so only there is the outer size the client size. */
    if (sw->custom_chrome && sw->hwnd != NULL &&
        !(SDL_GetWindowFlags(win) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED))) {
        int pw = (int)((float)width * f + 0.5f);
        int ph = (int)((float)height * f + 0.5f);
        if (!SetWindowPos(sw->hwnd, NULL, 0, 0, pw, ph, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_set_size: SetWindowPos failed");
        }
        return LNV_OK;
    }
#endif
#if defined(__APPLE__)
    lnv_cocoa_back_forget_(sw->back);
#endif
    if (!SDL_SetWindowSize(win, (int)((float)width * f + 0.5f), (int)((float)height * f + 0.5f))) {
        return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetWindowSize");
    }
    return LNV_OK;
}

static LnvResult lnv_sdl_show(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
#if defined(__linux__) && !defined(__ANDROID__)
    unsigned long prev_focus = 0ul;
    int prev_revert = 0;
    bool x11_no_act = show && ((w->flags & LNV_PLATFORM_WINDOW_NO_ACTIVATE) != 0u) && lnv_x11c_is_x11_driver_();
    if (x11_no_act) lnv_x11_window_before_show_no_activate_(w, &prev_focus, &prev_revert);
#endif
    /* Always go through SDL_ShowWindow: WIN_ShowWindow honors WS_EX_NOACTIVATE and keeps
     * SDL's internal showing_window flag in sync (calling ShowWindow directly causes
     * SDL_OnWindowShown -> WIN_RestoreWindow -> SW_RESTORE to steal foreground focus). */
    bool ok = show ? SDL_ShowWindow(sw->win) : SDL_HideWindow(sw->win);
#if defined(__linux__) && !defined(__ANDROID__)
    if (x11_no_act && ok) lnv_x11_window_after_show_no_activate_(w, prev_focus, prev_revert);
    if (show && ok && w->click_through && lnv_sdl_(p)->is_wayland) {
        /* Re-apply empty wl_region after hide->show in case the shell recreated role state. */
        (void)lnv_wl_window_set_click_through_(p, lnv_sdl_(p)->drag_state, w, true);
    }
#endif
#if defined(__APPLE__)
    if (show && ok && sw->panel != NULL) lnv_cocoa_panel_show_(sw->panel);       /* SDL puts it under the windows of the program in front */
#endif
    return ok ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, show ? "SDL_ShowWindow" : "SDL_HideWindow");
}

static LnvResult lnv_sdl_set_fullscreen(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen)
{
    return SDL_SetWindowFullscreen(lnv_sdl_win_(w)->win, fullscreen) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetWindowFullscreen");
}

static LnvResult lnv_sdl_set_text_input(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    SDL_Window *win = sw->win;
    if (enabled) {
        SDL_Rect r = lnv_sdl_caret_to_rect_(sw, caret);
        /*
         * `caret` is the caret rectangle itself (full line height), not a wider text-box rect.
         * Passing cursor=0 anchors the OS candidate window at r.x (caret.x) and uses r as the
         * exclusion area so the candidate window sits below the line without covering composition.
         */
        if (!SDL_SetTextInputArea(win, &r, 0)) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetTextInputArea");
        if (!w->text_input_active || !SDL_TextInputActive(win)) {
            if (!SDL_StartTextInput(win)) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_StartTextInput");
        }
        sw->last_coords_per_dip = lnv_sdl_window_coords_per_dip_(sw);
        return LNV_OK;
    }
    return SDL_StopTextInput(win) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_StopTextInput");
}

static LnvResult lnv_sdl_set_cursor(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor)
{
    static const SDL_SystemCursor map[LNV_CURSOR_COUNT] = {
        SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_WAIT, SDL_SYSTEM_CURSOR_CROSSHAIR,
        SDL_SYSTEM_CURSOR_PROGRESS, SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE, SDL_SYSTEM_CURSOR_EW_RESIZE,
        SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NOT_ALLOWED, SDL_SYSTEM_CURSOR_POINTER,
        SDL_SYSTEM_CURSOR_DEFAULT /* hidden: never used */,
        SDL_SYSTEM_CURSOR_POINTER /* grab */, SDL_SYSTEM_CURSOR_MOVE /* grabbing: the nearest that there is */};
    LnvSdl_ *s = lnv_sdl_(p);
    w->cursor = cursor;
    if (SDL_GetMouseFocus() != lnv_sdl_win_(w)->win) return LNV_OK;   /* applied when the pointer enters */
#if defined(__APPLE__)
    if (lnv_sdl_win_(w)->panel != NULL) lnv_cocoa_panel_cursor_(lnv_sdl_win_(w)->panel, cursor);
#endif
    if (cursor == LNV_CURSOR_HIDDEN) return SDL_HideCursor() ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_HideCursor");
    if (s->cursors[cursor] == NULL) {
#if defined(__APPLE__)
        if (cursor >= LNV_CURSOR_GRAB) s->cursors[cursor] = lnv_cocoa_hand_cursor_(cursor == LNV_CURSOR_GRABBING);
        if (s->cursors[cursor] == NULL)
#endif
        s->cursors[cursor] = SDL_CreateSystemCursor(map[cursor]);
        if (s->cursors[cursor] == NULL) return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_CreateSystemCursor");
    }
    if (!SDL_SetCursor(s->cursors[cursor])) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetCursor");
    return SDL_ShowCursor() ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_ShowCursor");
}

#if defined(_WIN32)

static LnvResult lnv_sdl_clipboard_set(LnvPlatform *p, const char *utf8)
{
    return lnv_win32_clipboard_set_text_(p, utf8);
}

static LnvResult lnv_sdl_clipboard_get(LnvPlatform *p, LnvStrBuf *out)
{
    return lnv_win32_clipboard_get_text_(p, out);
}

static LnvResult lnv_sdl_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    return lnv_win32_clipboard_set_data_(p, items, count);
}

static LnvResult lnv_sdl_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
    return lnv_win32_clipboard_get_data_(p, mime_type, out_data, out_size);
}

static bool lnv_sdl_clipboard_has_format(LnvPlatform *p, const char *mime_type)
{
    return lnv_win32_clipboard_has_format_(p, mime_type);
}

static LnvResult lnv_sdl_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    return lnv_win32_clipboard_list_formats_(p, out_nul_separated, out_count);
}

static LnvResult lnv_sdl_clipboard_clear(LnvPlatform *p)
{
    return lnv_win32_clipboard_clear_(p);
}

#else /* __APPLE__ (native Cocoa write + SDL read) or Linux X11/Wayland (SDL3) */

static LnvResult lnv_sdl_clipboard_set(LnvPlatform *p, const char *utf8)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_set_text_(p, utf8);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_set_text_(p, utf8);
#endif
    return SDL_SetClipboardText(utf8) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetClipboardText");
}

static LnvResult lnv_sdl_clipboard_get(LnvPlatform *p, LnvStrBuf *out)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_get_text_(p, out);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_get_text_(p, out);
#endif
    char *text = SDL_GetClipboardText();
    LnvResult r;
    if (text == NULL) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_GetClipboardText");
    r = lnv_strbuf_append_cstr(out, text);
    SDL_free(text);
    if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: out of memory");
    return LNV_OK;
}

static bool lnv_sdl_mime_matches_(const char *advertised, const char *mime_type, const char *canon)
{
    char mcanon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    if (strcmp(advertised, mime_type) == 0 || (canon != NULL && strcmp(advertised, canon) == 0)) return true;
    if (canon == NULL || !lnv_platform_mime_canonicalize_(advertised, mcanon, NULL)) return false;
    if (strcmp(mcanon, canon) == 0) return true;
    return lnv_platform_mime_is_plain_utf8_(canon) && lnv_platform_mime_is_plain_utf8_(mcanon);
}

#if !defined(__APPLE__)

typedef struct LnvSdlClipItem_ {
    const char *mime;                  /* canonical NUL-terminated MIME string inside snapshot slab */
    const uint8_t *data;               /* payload bytes inside snapshot slab (NULL when size == 0) */
    size_t size;
} LnvSdlClipItem_;

struct LnvSdlClipSnapshot_ {
    const LnvAllocator *alloc;
    size_t total_alloc_size;
    LnvSdlClipSnapshot_ **owner_slot;  /* points to LnvSdl_::active_clip_snap */
    bool *freed_flag;                  /* non-NULL only during SDL_SetClipboardData */
    bool invalidated;                  /* set if SDL_SetClipboardData failed without invoking cleanup */
    uint32_t count;
    LnvSdlClipItem_ *items;
    const char **mime_ptrs;
};

static const uint8_t lnv_sdl_clip_empty_sentinel_[1] = {0u};

static bool lnv_sdl_align_up_(size_t val, size_t align, size_t *out)
{
    size_t tmp = 0u;
    if (align <= 1u) {
        *out = val;
        return true;
    }
    if (lnv_add_overflow_size(val, align - 1u, &tmp)) return false;
    *out = tmp & ~(align - 1u);
    return true;
}

static void lnv_sdl_clip_snapshot_free_(LnvSdlClipSnapshot_ *snap)
{
    const LnvAllocator *alloc;
    size_t sz;
    if (snap == NULL) return;
    if (snap->freed_flag != NULL) *snap->freed_flag = true;
    if (snap->owner_slot != NULL && *snap->owner_slot == snap) *snap->owner_slot = NULL;
    alloc = snap->alloc;
    sz = snap->total_alloc_size;
    lnv_free(alloc, snap, sz, LNV_ALIGNOF(LnvSdlClipSnapshot_));
}

static const LnvSdlClipItem_ *lnv_sdl_snap_find_item_(const LnvSdlClipSnapshot_ *snap,
                                                      const char *mime_type, const char *canon)
{
    uint32_t i;
    if (snap == NULL || snap->invalidated || mime_type == NULL) return NULL;
    for (i = 0u; i < snap->count; ++i) {
        if (lnv_sdl_mime_matches_(snap->items[i].mime, mime_type, canon)) {
            return &snap->items[i];
        }
    }
    return NULL;
}

static bool lnv_sdl_clip_mime_advertised_(const char *mime_type, const char *canon)
{
    size_t num_mimes = 0u, i;
    char **mimes = SDL_GetClipboardMimeTypes(&num_mimes);
    bool found = false;
    if (mimes == NULL) return false;
    for (i = 0u; i < num_mimes && mimes[i] != NULL; ++i) {
        if (lnv_sdl_mime_matches_(mimes[i], mime_type, canon)) {
            found = true;
            break;
        }
    }
    SDL_free(mimes);
    return found;
}

static const void *SDLCALL lnv_sdl_clip_data_cb_(void *userdata, const char *mime_type, size_t *size)
{
    const LnvSdlClipSnapshot_ *snap = (const LnvSdlClipSnapshot_ *)userdata;
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    const LnvSdlClipItem_ *it;
    if (size != NULL) *size = 0u;
    if (snap == NULL || snap->invalidated || mime_type == NULL) return NULL;
    it = lnv_sdl_snap_find_item_(snap, mime_type,
                                 lnv_platform_mime_canonicalize_(mime_type, canon, NULL) ? canon : NULL);
    if (it != NULL) {
        if (size != NULL) *size = it->size;
        return it->size > 0u ? (const void *)it->data : (const void *)lnv_sdl_clip_empty_sentinel_;
    }
    return NULL;
}

static void SDLCALL lnv_sdl_clip_cleanup_cb_(void *userdata)
{
    lnv_sdl_clip_snapshot_free_((LnvSdlClipSnapshot_ *)userdata);
}

static LnvResult lnv_sdl_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_set_data_(p, items, count);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_set_data_(p, items, count);
#endif
    LnvSdl_ *s = lnv_sdl_(p);
    size_t off = sizeof(LnvSdlClipSnapshot_);
    size_t items_off = 0u, ptrs_off = 0u, strings_off = 0u, data_off = 0u, total_sz = 0u;
    size_t items_bytes = 0u, ptrs_bytes = 0u, strings_bytes = 0u, data_bytes = 0u;
    uint32_t i;
    uint8_t *slab;
    LnvSdlClipSnapshot_ *snap;
    bool cleaned_up = false;
    bool ok;

    if (lnv_mul_overflow_size((size_t)count, sizeof(LnvSdlClipItem_), &items_bytes) ||
        lnv_mul_overflow_size((size_t)count, sizeof(const char *), &ptrs_bytes)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: snapshot table overflow");
    }
    for (i = 0u; i < count; ++i) {
        char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        size_t clen = 0u, need = 0u;
        if (!lnv_platform_mime_canonicalize_(items[i].mime_type, canon, &clen)) {
            return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_clipboard_set_data: invalid MIME");
        }
        if (lnv_add_overflow_size(clen, 1u, &need) ||
            lnv_add_overflow_size(strings_bytes, need, &strings_bytes) ||
            lnv_add_overflow_size(data_bytes, items[i].size, &data_bytes)) {
            return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: snapshot size overflow");
        }
    }
    if (!lnv_sdl_align_up_(off, LNV_ALIGNOF(LnvSdlClipItem_), &items_off) ||
        lnv_add_overflow_size(items_off, items_bytes, &off) ||
        !lnv_sdl_align_up_(off, LNV_ALIGNOF(const char *), &ptrs_off) ||
        lnv_add_overflow_size(ptrs_off, ptrs_bytes, &off) ||
        lnv_add_overflow_size(off, 0u, &strings_off) ||
        lnv_add_overflow_size(strings_off, strings_bytes, &data_off) ||
        lnv_add_overflow_size(data_off, data_bytes, &total_sz)) {
        return lnv_platform_fail_(p, LNV_ERR_OVERFLOW, "lnv_platform_clipboard_set_data: snapshot layout overflow");
    }

    slab = (uint8_t *)lnv_alloc(p->allocator, total_sz, LNV_ALIGNOF(LnvSdlClipSnapshot_));
    if (slab == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_set_data: out of memory");
    }
    snap = (LnvSdlClipSnapshot_ *)(void *)slab;
    memset(snap, 0, sizeof(*snap));
    snap->alloc = p->allocator;
    snap->total_alloc_size = total_sz;
    snap->owner_slot = &s->active_clip_snap;
    snap->count = count;
    snap->items = (LnvSdlClipItem_ *)(void *)(slab + items_off);
    snap->mime_ptrs = (const char **)(void *)(slab + ptrs_off);

    {
        char *str_cur = (char *)(slab + strings_off);
        uint8_t *dat_cur = slab + data_off;
        for (i = 0u; i < count; ++i) {
            char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            size_t clen = 0u;
            (void)lnv_platform_mime_canonicalize_(items[i].mime_type, canon, &clen);
            memcpy(str_cur, canon, clen + 1u);
            snap->items[i].mime = str_cur;
            snap->mime_ptrs[i] = str_cur;
            str_cur += clen + 1u;
            snap->items[i].size = items[i].size;
            if (items[i].size > 0u) {
                memcpy(dat_cur, items[i].data, items[i].size);
                snap->items[i].data = dat_cur;
                dat_cur += items[i].size;
            } else {
                snap->items[i].data = NULL;
            }
        }
    }

    snap->freed_flag = &cleaned_up;
    ok = SDL_SetClipboardData(lnv_sdl_clip_data_cb_, lnv_sdl_clip_cleanup_cb_, snap,
                              (const char *const *)snap->mime_ptrs, (size_t)snap->count);
    if (!cleaned_up) snap->freed_flag = NULL;
    if (!ok) {
        if (!cleaned_up) {
            /* SDL installs userdata before calling _this->SetClipboardData and does not call cleanup
             * on backend failure. Never call SDL_ClearClipboardData() (which would wipe external
             * clipboard data); keep the snapshot invalidated so SDL_CancelClipboardData(0) on the
             * next write or SDL_Quit releases it cleanly once (KI-404). */
            snap->invalidated = true;
            s->active_clip_snap = snap;
        }
        return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetClipboardData");
    }
    if (!cleaned_up) s->active_clip_snap = snap;
    return LNV_OK;
}

#else /* __APPLE__ */

static LnvResult lnv_sdl_clipboard_set_data(LnvPlatform *p, const LnvClipboardItem *items, uint32_t count)
{
    return lnv_cocoa_clipboard_set_data_(p, items, count);
}

#endif /* !__APPLE__ */

static const char *lnv_sdl_clipboard_resolve_mime_(const char *mime_type, const char *canon,
                                                   char resolved_buf[LNV_CLIPBOARD_MAX_MIME_LEN + 1u])
{
    if (SDL_HasClipboardData(mime_type)) return mime_type;
    if (canon != NULL) {
        size_t num_mimes = 0u, i;
        char **mimes;
        if (strcmp(canon, mime_type) != 0 && SDL_HasClipboardData(canon)) {
            return canon;
        }
        if (lnv_platform_mime_is_plain_utf8_(canon)) {
            if (SDL_HasClipboardData("text/plain;charset=utf-8")) return "text/plain;charset=utf-8";
            if (SDL_HasClipboardData("text/plain")) return "text/plain";
        }
        /* Match external non-canonical spellings using the same canonicalizer as list_formats. */
        mimes = SDL_GetClipboardMimeTypes(&num_mimes);
        if (mimes != NULL) {
            for (i = 0u; i < num_mimes && mimes[i] != NULL; ++i) {
                const size_t mlen = strlen(mimes[i]);
                if (mlen <= LNV_CLIPBOARD_MAX_MIME_LEN &&
                    lnv_sdl_mime_matches_(mimes[i], mime_type, canon) &&
                    SDL_HasClipboardData(mimes[i])) {
                    memcpy(resolved_buf, mimes[i], mlen + 1u);
                    SDL_free(mimes);
                    return resolved_buf;
                }
            }
            SDL_free(mimes);
        }
    }
    return NULL;
}

static LnvResult lnv_sdl_clipboard_get_data(LnvPlatform *p, const char *mime_type, uint8_t **out_data, size_t *out_size)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_get_data_(p, mime_type, out_data, out_size);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_get_data_(p, mime_type, out_data, out_size);
#endif
#if defined(__APPLE__)
    {
        bool found = false;
        LnvResult cr = lnv_cocoa_clipboard_get_data_(p, mime_type, out_data, out_size, &found);
        if (found) return cr;
    }
#else
    LnvSdl_ *s = lnv_sdl_(p);
#endif
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char resolved[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    const char *canon_ptr = lnv_platform_mime_canonicalize_(mime_type, canon, NULL) ? canon : NULL;
    const char *query_mime = lnv_sdl_clipboard_resolve_mime_(mime_type, canon_ptr, resolved);
    size_t sdl_size = 0u;
    void *raw;
    uint8_t *buf;
    if (query_mime == NULL) {
#if !defined(__APPLE__)
        /* SDL3 X11_HasClipboardData returns `length > 0` (SDL_x11clipboard.c:292), hiding 0-byte items
         * even while SDL_GetClipboardMimeTypes still advertises our active snapshot's MIME entry. */
        const LnvSdlClipItem_ *own = lnv_sdl_snap_find_item_(s->active_clip_snap, mime_type, canon_ptr);
        if (own != NULL && own->size == 0u && lnv_sdl_clip_mime_advertised_(mime_type, canon_ptr)) {
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
#endif
        return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND,
                                  "lnv_platform_clipboard_get_data: format '%s' is not on the clipboard", mime_type);
    }
    SDL_ClearError();
    raw = SDL_GetClipboardData(query_mime, &sdl_size);
    if (raw == NULL) {
#if !defined(__APPLE__)
        const LnvSdlClipItem_ *own = lnv_sdl_snap_find_item_(s->active_clip_snap, mime_type, canon_ptr);
        if (sdl_size == 0u && own != NULL && own->size == 0u && lnv_sdl_clip_mime_advertised_(mime_type, canon_ptr)) {
            *out_data = NULL;
            *out_size = 0u;
            return LNV_OK;
        }
#endif
        if (!SDL_HasClipboardData(query_mime)) {
            return lnv_platform_fail_(p, LNV_ERR_NOT_FOUND,
                                      "lnv_platform_clipboard_get_data: format '%s' is no longer on the clipboard",
                                      mime_type);
        }
        return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_GetClipboardData");
    }
    /* RFC-0026 §3.1: enforce 64 MiB limit immediately on SDL return before copying to LnvAllocator. */
    if (sdl_size > (size_t)LNV_CLIPBOARD_MAX_BYTES) {
        SDL_free(raw);
        return lnv_platform_fail_(p, LNV_ERR_LIMIT_EXCEEDED,
                                  "lnv_platform_clipboard_get_data: payload (%zu bytes) exceeds %u byte limit",
                                  sdl_size, (unsigned)LNV_CLIPBOARD_MAX_BYTES);
    }
    if (sdl_size == 0u) {
        SDL_free(raw);
        *out_data = NULL;
        *out_size = 0u;
        return LNV_OK;
    }
    buf = (uint8_t *)lnv_platform_clip_alloc_(p, sdl_size, 1u);
    if (buf == NULL) {
        SDL_free(raw);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_clipboard_get_data: out of memory");
    }
    memcpy(buf, raw, sdl_size);
    SDL_free(raw);
    *out_data = buf;
    *out_size = sdl_size;
    return LNV_OK;
}

static bool lnv_sdl_clipboard_has_format(LnvPlatform *p, const char *mime_type)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_has_format_(p, mime_type);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_has_format_(p, mime_type);
#endif
    char canon[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char resolved[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    const char *canon_ptr = lnv_platform_mime_canonicalize_(mime_type, canon, NULL) ? canon : NULL;
#if defined(__APPLE__)
    if (lnv_cocoa_clipboard_has_format_(p, mime_type)) return true;
#else
    LnvSdl_ *s = lnv_sdl_(p);
#endif
    if (lnv_sdl_clipboard_resolve_mime_(mime_type, canon_ptr, resolved) != NULL) return true;
#if !defined(__APPLE__)
    {
        const LnvSdlClipItem_ *own = lnv_sdl_snap_find_item_(s->active_clip_snap, mime_type, canon_ptr);
        if (own != NULL && own->size == 0u && lnv_sdl_clip_mime_advertised_(mime_type, canon_ptr)) {
            return true;
        }
    }
#endif
    return false;
}

static LnvResult lnv_sdl_clipboard_list_formats(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_list_formats_(p, out_nul_separated, out_count);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_list_formats_(p, out_nul_separated, out_count);
#endif
#if defined(__APPLE__)
    return lnv_cocoa_clipboard_list_formats_(p, out_nul_separated, out_count);
#else
    size_t num_mimes = 0u, i;
    char **mimes;
    LnvClipListBuilder_ b;
    SDL_ClearError();
    mimes = SDL_GetClipboardMimeTypes(&num_mimes);
    if (mimes == NULL) {
        return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_GetClipboardMimeTypes");
    }
    lnv_platform_clip_list_init_(&b, out_nul_separated);
    for (i = 0u; i < num_mimes && mimes[i] != NULL; ++i) {
        LnvResult r = lnv_platform_clip_list_add_(&b, mimes[i]);
        if (r != LNV_OK) {
            SDL_free(mimes);
            return lnv_platform_fail_(p, r, "lnv_platform_clipboard_list_formats: out of memory");
        }
    }
    SDL_free(mimes);
    *out_count = b.count;
    return LNV_OK;
#endif
}

static LnvResult lnv_sdl_clipboard_clear(LnvPlatform *p)
{
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) return lnv_x11_clip_clear_(p);
    if (lnv_wl_is_wayland_driver_()) return lnv_wl_clip_clear_(p);
#endif
#if defined(__APPLE__)
    return lnv_cocoa_clipboard_clear_(p);
#else
    return SDL_ClearClipboardData() ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_ClearClipboardData");
#endif
}

#endif /* !_WIN32 */

/* Runs on whatever thread SDL chooses: pack the result and post it. */
static void lnv_sdl_post_dialog_oom_(LnvSdlDialog_ *req, int filter)
{
    SDL_Event e;
#if defined(_WIN32)
    DWORD owner_tid = req->owner_tid; /* copy before push: main thread may free req immediately */
#endif
    SDL_zerop(&req->fallback_result);
    req->fallback_result.request = req;
    req->fallback_result.filter = filter;
    req->fallback_result.embedded = true;
    SDL_zero(e);
    e.user.type = req->event_type;
    e.user.data1 = &req->fallback_result;
    if (!SDL_PushEvent(&e)) {
        SDL_free(req->strings);
        SDL_free(req);
    } else {
#if defined(_WIN32)
        if (owner_tid != 0u) (void)PostThreadMessageW(owner_tid, WM_NULL, 0, 0);
#endif
    }
}

static void SDLCALL lnv_sdl_dialog_callback_(void *userdata, const char *const *filelist, int filter)
{
    LnvSdlDialog_ *req = (LnvSdlDialog_ *)userdata;
    LnvSdlDialogResult_ *res;
    size_t total = 0u;
    size_t alloc_size = 0u;
    int i, count = 0;
    SDL_Event e;
    if (filelist != NULL) {
        for (i = 0; filelist[i] != NULL; ++i) {
            size_t len = strlen(filelist[i]);
            size_t entry_size = 0u;
            if (i == INT_MAX ||
                lnv_add_overflow_size(len, 1u, &entry_size) ||
                lnv_add_overflow_size(total, entry_size, &total)) {
                lnv_sdl_post_dialog_oom_(req, filter);
                return;
            }
        }
        count = i;
    }
    if (lnv_add_overflow_size(sizeof(LnvSdlDialogResult_), total, &alloc_size)) {
        lnv_sdl_post_dialog_oom_(req, filter);
        return;
    }
    res = (LnvSdlDialogResult_ *)SDL_malloc(alloc_size);
    if (res == NULL) {
        lnv_sdl_post_dialog_oom_(req, filter);
        return;
    }
    SDL_zerop(res);
    res->request = req;
    res->filter = filter;
    res->count = filelist != NULL ? count : -1;
    if (filelist == NULL) SDL_strlcpy(res->error, SDL_GetError(), sizeof(res->error));
    else {
        char *dst = (char *)(res + 1);
        for (i = 0; i < count; ++i) {
            size_t n = strlen(filelist[i]) + 1u;
            memcpy(dst, filelist[i], n);
            dst += n;
        }
    }
    {
#if defined(_WIN32)
        DWORD owner_tid = req->owner_tid; /* copy before push: main thread may free req immediately */
#endif
        SDL_zero(e);
        e.user.type = req->event_type;
        e.user.data1 = res;
        if (!SDL_PushEvent(&e)) {
            SDL_free(req->strings);
            SDL_free(req);
            SDL_free(res);
        } else {
#if defined(_WIN32)
            if (owner_tid != 0u) (void)PostThreadMessageW(owner_tid, WM_NULL, 0, 0);
#endif
        }
    }
}

static LnvResult lnv_sdl_show_file_dialog(LnvPlatform *p, const LnvFileDialogDesc *desc)
{
    LnvSdl_ *s = lnv_sdl_(p);
    LnvSdlDialog_ *req;
    size_t total = (size_t)desc->filter_count * sizeof(SDL_DialogFileFilter), off = 0;
    uint32_t i;
    SDL_Window *parent = desc->parent != NULL ? lnv_sdl_win_(desc->parent)->win : NULL;
    for (i = 0; i < desc->filter_count; ++i) {
        total += strlen(desc->filters[i].name) + 1u + strlen(desc->filters[i].pattern) + 1u;
    }
    if (desc->default_location != NULL) total += strlen(desc->default_location) + 1u;
    req = (LnvSdlDialog_ *)SDL_malloc(sizeof(LnvSdlDialog_));
    if (req == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_show_file_dialog: out of memory");
    SDL_zerop(req);
    req->strings = (char *)SDL_malloc(total + 1u);
    if (req->strings == NULL) {
        SDL_free(req);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_show_file_dialog: out of memory");
    }
    req->event_type = s->dialog_type;
#if defined(_WIN32)
    req->owner_tid = GetCurrentThreadId();
#endif
    /* Layout of `strings` (SDL_malloc'ed, so suitably aligned): the filter array, then the strings. */
    req->filters = (SDL_DialogFileFilter *)(void *)req->strings;
    off += (size_t)desc->filter_count * sizeof(SDL_DialogFileFilter);
    for (i = 0; i < desc->filter_count; ++i) {
        size_t n = strlen(desc->filters[i].name) + 1u, m = strlen(desc->filters[i].pattern) + 1u;
        memcpy(req->strings + off, desc->filters[i].name, n);
        req->filters[i].name = req->strings + off;
        off += n;
        memcpy(req->strings + off, desc->filters[i].pattern, m);
        req->filters[i].pattern = req->strings + off;
        off += m;
    }
    {
        const char *loc = NULL;
        if (desc->default_location != NULL) {
            size_t n = strlen(desc->default_location) + 1u;
            memcpy(req->strings + off, desc->default_location, n);
            loc = req->strings + off;
        }
        req->request_id = desc->request_id;
        req->filter_count = (int)desc->filter_count;
        switch (desc->kind) {
        case LNV_FILE_DIALOG_OPEN:
            SDL_ShowOpenFileDialog(lnv_sdl_dialog_callback_, req, parent, req->filter_count != 0 ? req->filters : NULL,
                                   req->filter_count, loc, desc->allow_many);
            break;
        case LNV_FILE_DIALOG_SAVE:
            SDL_ShowSaveFileDialog(lnv_sdl_dialog_callback_, req, parent, req->filter_count != 0 ? req->filters : NULL,
                                   req->filter_count, loc);
            break;
        default: SDL_ShowOpenFolderDialog(lnv_sdl_dialog_callback_, req, parent, loc, desc->allow_many); break;
        }
    }
    return LNV_OK;
}

static uint32_t lnv_sdl_display_count(LnvPlatform *p)
{
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n);
    LNV_UNUSED(p);
    SDL_free(ids);
    return n > 0 ? (uint32_t)n : 0u;
}

static LnvResult lnv_sdl_display_info(LnvPlatform *p, uint32_t index, LnvDisplayInfo *out)
{
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n), id;
    SDL_Rect b, u;
    const SDL_DisplayMode *mode;
    const char *name;
    float scale;
    if (ids == NULL || (int)index >= n) {
        SDL_free(ids);
        return lnv_sdl_fail_(p, LNV_ERR_INVALID_ARGUMENT, "SDL_GetDisplays");
    }
    id = ids[index];
    SDL_free(ids);
    if (!SDL_GetDisplayBounds(id, &b) || !SDL_GetDisplayUsableBounds(id, &u)) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_GetDisplayBounds");
    scale = SDL_GetDisplayContentScale(id);
    if (!(scale > 0.0f)) scale = 1.0f;
    out->id = (uint32_t)id;
    name = SDL_GetDisplayName(id);
    SDL_strlcpy(out->name, name != NULL ? name : "", sizeof(out->name));
#if defined(__APPLE__)
    /* points are already DIP on macOS */
    out->bounds = lnv_rect((float)b.x, (float)b.y, (float)b.w, (float)b.h);
    out->usable_bounds = lnv_rect((float)u.x, (float)u.y, (float)u.w, (float)u.h);
#else
    out->bounds = lnv_rect((float)b.x / scale, (float)b.y / scale, (float)b.w / scale, (float)b.h / scale);
    out->usable_bounds = lnv_rect((float)u.x / scale, (float)u.y / scale, (float)u.w / scale, (float)u.h / scale);
#endif
    mode = SDL_GetCurrentDisplayMode(id);
    out->content_scale = mode != NULL && mode->pixel_density > 0.0f ? scale * mode->pixel_density : scale;
    out->refresh_rate = mode != NULL ? mode->refresh_rate : 0.0f;
    return LNV_OK;
}

static LnvSystemTheme lnv_sdl_system_theme(LnvPlatform *p)
{
    LNV_UNUSED(p);
    switch (SDL_GetSystemTheme()) {
    case SDL_SYSTEM_THEME_LIGHT: return LNV_THEME_LIGHT;
    case SDL_SYSTEM_THEME_DARK: return LNV_THEME_DARK;
    default: return LNV_THEME_UNKNOWN;
    }
}

static LnvResult lnv_sdl_set_hit_test(LnvPlatform *p, LnvPlatformWindow *w, LnvPlatformHitTestFn fn, void *user)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
#if !defined(_WIN32)
    if ((w->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0) {
        if (!sw->custom_chrome || !SDL_SetWindowHitTest(sw->win, lnv_sdl_hit_test_, w)) {
            return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_SetWindowHitTest");
        }
    }
#else
    LNV_UNUSED(p);
    if ((w->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0 && !sw->win32_subclass) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_hit_test: Win32 subclass unavailable");
    }
#endif
    w->hit_test_fn = fn;
    w->hit_test_user = user;
    return LNV_OK;
}

static LnvResult lnv_sdl_open_url(LnvPlatform *p, const char *url)
{
    return SDL_OpenURL(url) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_OpenURL");
}

static LnvResult lnv_sdl_window_minimize(LnvPlatform *p, LnvPlatformWindow *w)
{
    return SDL_MinimizeWindow(lnv_sdl_win_(w)->win) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_MinimizeWindow");
}

static LnvResult lnv_sdl_window_maximize(LnvPlatform *p, LnvPlatformWindow *w)
{
    return SDL_MaximizeWindow(lnv_sdl_win_(w)->win) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_MaximizeWindow");
}

static LnvResult lnv_sdl_window_restore(LnvPlatform *p, LnvPlatformWindow *w)
{
    return SDL_RestoreWindow(lnv_sdl_win_(w)->win) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_RestoreWindow");
}

static bool lnv_sdl_window_is_maximized(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    return (SDL_GetWindowFlags(lnv_sdl_win_(w)->win) & SDL_WINDOW_MAXIMIZED) != 0u;
}

static LnvResult lnv_sdl_set_a11y_get_object(LnvPlatform *p, LnvPlatformWindow *w,
                                             LnvPlatformA11yGetObjectFn fn, void *user)
{
#if defined(_WIN32)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (sw == NULL || sw->hwnd == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_a11y_get_object: Win32 HWND unavailable");
    }
    if (fn != NULL && !sw->win32_subclass) {
        if (!SetWindowSubclass(sw->hwnd, lnv_sdl_win32_subclass_proc_, 1u, (DWORD_PTR)w)) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_window_set_a11y_get_object: SetWindowSubclass failed");
        }
        sw->win32_subclass = true;
    }
    w->a11y_get_object_fn = fn;
    w->a11y_get_object_user = fn != NULL ? user : NULL;
    return LNV_OK;
#else
    LNV_UNUSED(w);
    LNV_UNUSED(fn);
    LNV_UNUSED(user);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_a11y_get_object: supported only on Windows");
#endif
}

static bool lnv_sdl_is_wayland_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && strcmp(drv, "wayland") == 0;
}

static bool lnv_sdl_is_headless_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && (strcmp(drv, "dummy") == 0 || strcmp(drv, "offscreen") == 0);
}

/* Only Windows and X11 expose genuine per-window icons in SDL3 (KI-180):
 * - Cocoa_SetWindowIcon (SDL_cocoawindow.m:2629) mutates [NSApp setApplicationIconImage:], overwriting
 *   the global application Dock icon when called on a floating/tool window.
 * - Wayland_SetWindowIcon (SDL_waylandwindow.c:3060) relies on the optional xdg_toplevel_icon_v1
 *   compositor protocol which SDL3 does not expose for upfront capability probing. */
static bool lnv_sdl_supports_window_icon_(void)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    return drv != NULL && (strcmp(drv, "windows") == 0 || strcmp(drv, "x11") == 0);
}

static LnvResult lnv_sdl_fail_op_(const LnvPlatform *p, const char *op)
{
    const char *err = SDL_GetError();
    LnvResult r = (err != NULL && strstr(err, "not supported") != NULL) ? LNV_ERR_UNSUPPORTED : LNV_ERR_IO;
    return lnv_sdl_fail_(p, r, op);
}

static void lnv_sdl_caps_ex(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    bool is_wayland = lnv_sdl_is_wayland_();
    bool is_headless = lnv_sdl_is_headless_();
    LNV_UNUSED(p);
    out->window_position = !is_wayland && !is_headless;
    out->window_icon = lnv_sdl_supports_window_icon_();
    out->window_always_on_top = !is_wayland && !is_headless;
    out->window_parent_modal = !is_headless;
    out->clipboard_mime = true;
    out->multi_window = true;
#if defined(_WIN32)
    out->outgoing_dnd = !is_headless;
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    out->outgoing_dnd = !is_headless && lnv_sdl_const_(p)->drag_state != NULL;
#elif defined(__linux__) && !defined(__ANDROID__)
    {
        const char *drv = SDL_GetCurrentVideoDriver();
        if (!is_headless && drv != NULL && strcmp(drv, "x11") == 0) {
            out->outgoing_dnd = (lnv_x11c_api_() != NULL);
        } else if (!is_headless && drv != NULL && strcmp(drv, "wayland") == 0) {
            out->outgoing_dnd = lnv_wayland_drag_supported_(lnv_sdl_const_(p)->drag_state);
        } else {
            out->outgoing_dnd = false;
        }
    }
#else
    out->outgoing_dnd = false;
#endif
    out->tray = lnv_sdl_tray_supported_();
#if defined(__APPLE__)
    out->app_menu = ((const LnvSdl_ *)p->be_state)->app_menu_state != NULL;
#else
    out->app_menu = false;
#endif
    out->system_prefs = true;
    out->system_locale = true;
#if defined(_WIN32)
    {
        bool win_drv = lnv_sdl_is_win32_driver_();
        out->window_transparent = win_drv;
        out->window_click_through = win_drv;
        out->window_opacity = win_drv;
        out->window_no_activate = win_drv;
        out->window_background = win_drv;
        out->resize_ahead = win_drv;
        out->window_materials = win_drv ? lnv_win32_materials_() : 0u;
        out->window_display_color = win_drv;
    }
#elif defined(__APPLE__)
    {
        const bool cocoa = lnv_sdl_is_cocoa_driver_();
        out->window_transparent = cocoa;
        out->window_click_through = cocoa;
        out->window_opacity = cocoa;
        out->window_no_activate = cocoa;
        out->window_background = cocoa;
        out->window_materials = cocoa ? LNV_COCOA_MATERIALS_ : 0u;
        out->window_display_color = true;
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    if (!is_headless && lnv_x11c_is_x11_driver_()) {
        bool cm = lnv_x11_has_compositor_();
        out->window_transparent = cm && (lnv_x11_find_argb32_visual_() != 0ul);
        out->window_click_through = lnv_x11_has_shape_ext_();
        out->window_opacity = cm;
        out->window_no_activate = true;
        out->window_background = true;
        out->window_materials = 0u; /* RFC-0054 §4: 1.0 returns UNSUPPORTED on Linux */
    } else if (!is_headless && is_wayland) {
        const void *wds = lnv_sdl_const_(p)->drag_state;
        out->window_transparent = true;
        out->window_click_through = lnv_wl_has_compositor_(wds);
        out->window_opacity = lnv_wl_has_alpha_modifier_(wds);
        out->window_no_activate = false; /* RFC-0030 §4.2: requires wlr-layer-shell (not in 1.0) */
        out->window_materials = 0u;      /* RFC-0054 §4: 1.0 returns UNSUPPORTED on Linux */
        out->window_display_color = lnv_wl_has_color_manager_(wds);
    }
#endif
}

static LnvResult lnv_sdl_window_set_click_through(LnvPlatform *p, LnvPlatformWindow *w, bool enabled)
{
#if defined(_WIN32)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    LONG_PTR ex, new_ex;
    if (!lnv_sdl_is_win32_driver_() || sw == NULL || sw->hwnd == NULL || !IsWindow(sw->hwnd)) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_click_through: unsupported on this SDL3 video driver");
    }
    ex = GetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE);
    if (enabled) {
        new_ex = ex | WS_EX_LAYERED | WS_EX_TRANSPARENT;
    } else {
        new_ex = ex & ~(LONG_PTR)WS_EX_TRANSPARENT;
        if (!sw->orig_ex_layered && !sw->has_layered_alpha) {
            new_ex &= ~(LONG_PTR)WS_EX_LAYERED;
        }
    }
    SetLastError(0);
    if (SetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE, new_ex) == 0 && GetLastError() != 0) {
        return lnv_platform_fail_(p, LNV_ERR_IO,
                                  "lnv_platform_window_set_click_through: SetWindowLongPtrW failed");
    }
    if (enabled && !sw->is_transparent && !sw->orig_ex_layered && !sw->has_layered_alpha) {
        /* A normal WS_EX_LAYERED window stays invisible until SetLayeredWindowAttributes or
         * UpdateLayeredWindow is called. RFC-0030 forbids SLWA only on DComp TRANSPARENT windows. */
        if (!SetLayeredWindowAttributes(sw->hwnd, 0, 255u, LWA_ALPHA)) {
            SetLastError(0);
            (void)SetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE, ex);
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_window_set_click_through: SetLayeredWindowAttributes(255) failed");
        }
    }
    /* Refresh frame/hit-testing without activating or resizing. */
    (void)SetWindowPos(sw->hwnd, NULL, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    return LNV_OK;
#elif defined(__APPLE__)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (!lnv_sdl_is_cocoa_driver_() || sw == NULL || sw->nswindow == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_click_through: the window has no NSWindow");
    }
    lnv_cocoa_click_through_(sw->nswindow, enabled);
    return LNV_OK;
#elif defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) {
        return lnv_x11_window_set_click_through_(p, w, enabled);
    }
    if (lnv_sdl_is_wayland_()) {
        return lnv_wl_window_set_click_through_(p, lnv_sdl_(p)->drag_state, w, enabled);
    }
    LNV_UNUSED(w);
    LNV_UNUSED(enabled);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_click_through: unsupported on this Linux video driver");
#else
    LNV_UNUSED(w);
    LNV_UNUSED(enabled);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_click_through: not implemented on this platform yet (RFC-0030 Part 2)");
#endif
}

static LnvResult lnv_sdl_window_set_background(LnvPlatform *p, LnvPlatformWindow *w, LnvColor8 color)
{
#if defined(_WIN32)
    LNV_UNUSED(color);   /* stored by the caller; WM_ERASEBKGND reads it */
    if (!lnv_sdl_win_(w)->win32_subclass) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_background: unsupported on this SDL3 video driver");
    }
    return LNV_OK;
#elif defined(__APPLE__)
    const LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (!lnv_sdl_is_cocoa_driver_() || w->surface.layer == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_background: unsupported on this SDL3 video driver");
    }
    if (sw->ground.nswindow == NULL) lnv_cocoa_layer_ground_(w->surface.layer, color);
    return LNV_OK;
#elif defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) {
        return lnv_x11_window_set_background_(p, w, color);
    }
    LNV_UNUSED(w);
    LNV_UNUSED(color);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_background: unsupported on this Linux video driver");
#else
    LNV_UNUSED(w);
    LNV_UNUSED(color);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_background: not implemented on this platform yet (KI-301)");
#endif
}

#if defined(_WIN32)
/* A transparent window with CUSTOM_CHROME was made without a frame, and a window without one has no shadow, no round corners and
 * no Snap Layouts. The size stays: WM_NCCALCSIZE gives the frame no room. */
static void lnv_sdl_win32_give_frame_(LnvSdlWindow_ *sw)
{
    RECT r;
    if (!sw->custom_chrome || (SDL_GetWindowFlags(sw->win) & SDL_WINDOW_BORDERLESS) == 0u) return;
    if (!GetWindowRect(sw->hwnd, &r) || !SDL_SetWindowBordered(sw->win, true)) return;   /* it does without */
    (void)SetWindowPos(sw->hwnd, NULL, r.left, r.top, r.right - r.left, r.bottom - r.top,
                       SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}
#endif

static LnvResult lnv_sdl_window_set_material(LnvPlatform *p, LnvPlatformWindow *w, LnvWindowMaterial material, bool dark)
{
#if defined(_WIN32)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    LnvWin32MaterialFrame_ frame = LNV_WIN32_MATERIAL_FRAME_SYSTEM_;
    int32_t hr;
    if (sw == NULL || sw->hwnd == NULL || !IsWindow(sw->hwnd)) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_material: the window has no HWND");
    }
    if (sw->custom_chrome) {
        frame = LNV_WIN32_MATERIAL_FRAME_OWN_;
        lnv_sdl_win32_give_frame_(sw);
    } else if ((w->flags & LNV_PLATFORM_WINDOW_BORDERLESS) != 0u) {
        frame = LNV_WIN32_MATERIAL_FRAME_BARE_;
    }
    hr = lnv_win32_material_set_(sw->hwnd, frame, w->material, material, dark);
    if (hr >= 0) return LNV_OK;
    return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_set_material: the system has refused (0x%08lx)", (unsigned long)hr);
#elif defined(__APPLE__)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (sw == NULL || sw->ground.nswindow == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_material: the window has no NSWindow");
    }
    if (lnv_cocoa_ground_set_(&sw->ground, material, dark)) return LNV_OK;
    return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_window_set_material: out of memory");
#else
    LNV_UNUSED(w);
    LNV_UNUSED(material);
    LNV_UNUSED(dark);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_material: not on this system");
#endif
}

static LnvResult lnv_sdl_window_set_opacity(LnvPlatform *p, LnvPlatformWindow *w, float opacity)
{
#if defined(_WIN32)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (!lnv_sdl_is_win32_driver_() || sw == NULL || sw->hwnd == NULL || !IsWindow(sw->hwnd)) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_opacity: unsupported on this SDL3 video driver");
    }
    if (sw->is_transparent) {
        /* RFC-0030 §2 / §4.2: DirectComposition root visual carries opacity; never call
         * SetLayeredWindowAttributes on WS_EX_NOREDIRECTIONBITMAP windows. */
        LnvWin32OverlayState_ *ov = (LnvWin32OverlayState_ *)sw->overlay_state;
        float prev;
        int32_t hr = 0;
        if (ov == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION,
                                      "lnv_platform_window_set_opacity: overlay state missing");
        }
        AcquireSRWLockExclusive(&ov->lock);
        prev = ov->opacity;
        ov->opacity = opacity;
        if (ov->on_opacity != NULL) {
            hr = ov->on_opacity(ov->gpu_ctx, opacity);
            if (hr != 0) {
                ov->opacity = prev;
            } else {
                ov->applied_opacity = opacity;
            }
        }
        ReleaseSRWLockExclusive(&ov->lock);
        if (hr != 0) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_window_set_opacity: DComp SetOpacity failed (0x%08lx)",
                                      (unsigned long)hr);
        }
        return LNV_OK;
    }
    {
        LONG_PTR ex = GetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE);
        if (opacity < 1.0f) {
            BYTE alpha = (BYTE)(opacity * 255.0f + 0.5f);
            if ((ex & WS_EX_LAYERED) == 0) {
                SetLastError(0);
                if (SetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED) == 0 && GetLastError() != 0) {
                    return lnv_platform_fail_(p, LNV_ERR_IO,
                                              "lnv_platform_window_set_opacity: SetWindowLongPtrW failed");
                }
            }
            if (!SetLayeredWindowAttributes(sw->hwnd, 0, alpha, LWA_ALPHA)) {
                if ((ex & WS_EX_LAYERED) == 0) {
                    SetLastError(0);
                    (void)SetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE, ex);
                }
                return lnv_platform_fail_(p, LNV_ERR_IO,
                                          "lnv_platform_window_set_opacity: SetLayeredWindowAttributes failed");
            }
            sw->has_layered_alpha = true;
        } else if (sw->has_layered_alpha) {
            if (!SetLayeredWindowAttributes(sw->hwnd, 0, 255u, LWA_ALPHA)) {
                return lnv_platform_fail_(p, LNV_ERR_IO,
                                          "lnv_platform_window_set_opacity: SetLayeredWindowAttributes(255) failed");
            }
            sw->has_layered_alpha = false;
            if (!w->click_through && !sw->orig_ex_layered) {
                SetLastError(0);
                (void)SetWindowLongPtrW(sw->hwnd, GWL_EXSTYLE, ex & ~(LONG_PTR)WS_EX_LAYERED);
            }
        }
        return LNV_OK;
    }
#elif defined(__APPLE__)
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (!lnv_sdl_is_cocoa_driver_() || sw == NULL || sw->win == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED, "lnv_platform_window_set_opacity: the window has no NSWindow");
    }
    if (!SDL_SetWindowOpacity(sw->win, opacity)) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetWindowOpacity");
    return LNV_OK;
#elif defined(__linux__) && !defined(__ANDROID__)
    if (lnv_x11c_is_x11_driver_()) {
        return lnv_x11_window_set_opacity_(p, w, opacity);
    }
    if (lnv_sdl_is_wayland_()) {
        LnvSdlWindow_ *sw = lnv_sdl_win_(w);
        void *wds = lnv_sdl_(p)->drag_state;
        if (!lnv_wl_has_alpha_modifier_(wds)) {
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_window_set_opacity: Wayland compositor lacks wp_alpha_modifier_v1");
        }
        if (sw == NULL || sw->win == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_PRECONDITION, "lnv_platform_window_set_opacity: dead window");
        }
        if (!SDL_SetWindowOpacity(sw->win, opacity)) {
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_window_set_opacity: SDL_SetWindowOpacity unsupported (%s)",
                                      SDL_GetError());
        }
        /* wp_alpha_modifier_surface_v1.set_multiplier is double-buffered; SDL3 does not commit. */
        lnv_wl_window_commit_(wds, w);
        return LNV_OK;
    }
    LNV_UNUSED(w);
    LNV_UNUSED(opacity);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_opacity: unsupported on this Linux video driver");
#else
    LNV_UNUSED(w);
    LNV_UNUSED(opacity);
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_window_set_opacity: not implemented on this platform yet (RFC-0030 Part 2)");
#endif
}

static LnvResult lnv_sdl_window_get_position(const LnvPlatform *p, const LnvPlatformWindow *w,
                                             int32_t *out_x, int32_t *out_y)
{
    int x = 0, y = 0;
    if (lnv_sdl_is_wayland_() || lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_get_position: global window position is unsupported on this SDL3 video driver");
    }
    if (!SDL_GetWindowPosition(lnv_sdl_win_(w)->win, &x, &y)) {
        return lnv_sdl_fail_op_(p, "SDL_GetWindowPosition");
    }
    *out_x = (int32_t)x;
    *out_y = (int32_t)y;
    return LNV_OK;
}

static LnvResult lnv_sdl_window_set_position(LnvPlatform *p, LnvPlatformWindow *w, int32_t x, int32_t y)
{
    if (lnv_sdl_is_wayland_() || lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_position: global window position is unsupported on this SDL3 video driver");
    }
#if defined(__APPLE__)
    lnv_cocoa_back_forget_(lnv_sdl_win_(w)->back);
#endif
    if (!SDL_SetWindowPosition(lnv_sdl_win_(w)->win, (int)x, (int)y)) {
        return lnv_sdl_fail_op_(p, "SDL_SetWindowPosition");
    }
    return LNV_OK;
}

static LnvResult lnv_sdl_window_set_min_size(LnvPlatform *p, LnvPlatformWindow *w,
                                             int32_t min_w_dip, int32_t min_h_dip)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    float f = lnv_sdl_window_coords_per_dip_(sw);
    return lnv_sdl_apply_size_limits_(p, w, min_w_dip, min_h_dip, w->max_width, w->max_height, f);
}

static LnvResult lnv_sdl_window_set_max_size(LnvPlatform *p, LnvPlatformWindow *w,
                                             int32_t max_w_dip, int32_t max_h_dip)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    float f = lnv_sdl_window_coords_per_dip_(sw);
    return lnv_sdl_apply_size_limits_(p, w, w->min_width, w->min_height, max_w_dip, max_h_dip, f);
}

static SDL_Surface *lnv_sdl_icon_surface_(const LnvPlatformIcon *icon)
{
    SDL_Surface *surf = SDL_CreateSurface((int)icon->width, (int)icon->height, SDL_PIXELFORMAT_RGBA32);
    uint32_t y;
    size_t row_bytes;
    if (surf == NULL) return NULL;
    row_bytes = (size_t)icon->width * 4u;
    for (y = 0u; y < icon->height; ++y) {
        memcpy((uint8_t *)surf->pixels + (size_t)y * (size_t)surf->pitch,
               icon->rgba8 + (size_t)y * row_bytes, row_bytes);
    }
    return surf;
}

static LnvResult lnv_sdl_window_set_icon(LnvPlatform *p, LnvPlatformWindow *w,
                                         const LnvPlatformIcon *icons, uint32_t count)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    SDL_Surface *primary = NULL;
    uint32_t i;
    bool ok;
    if (!lnv_sdl_supports_window_icon_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_icon: per-window icon is unsupported on this SDL3 video driver");
    }
    if (count == 0u) {
#if defined(_WIN32)
        if (sw->hwnd != NULL) {
            (void)SendMessageW(sw->hwnd, WM_SETICON, ICON_SMALL, 0);
            (void)SendMessageW(sw->hwnd, WM_SETICON, ICON_BIG, 0);
            return LNV_OK;
        }
#elif defined(__linux__)
        if (strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0) {
            SDL_PropertiesID props = SDL_GetWindowProperties(sw->win);
            void *x11_dpy = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, NULL);
            unsigned long x11_win = (unsigned long)SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
            if (x11_dpy != NULL && x11_win != 0ul) {
                void *lib = dlopen("libX11.so.6", RTLD_NOLOAD | RTLD_LAZY);
                if (lib == NULL) lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
                if (lib != NULL) {
                    typedef unsigned long (*PfnXInternAtom_)(void *, const char *, int);
                    typedef int (*PfnXDeleteProperty_)(void *, unsigned long, unsigned long);
                    typedef int (*PfnXFlush_)(void *);
                    void *s_intern = dlsym(lib, "XInternAtom");
                    void *s_del = dlsym(lib, "XDeleteProperty");
                    void *s_flush = dlsym(lib, "XFlush");
                    PfnXInternAtom_ p_intern = NULL;
                    PfnXDeleteProperty_ p_del = NULL;
                    PfnXFlush_ p_flush = NULL;
                    memcpy(&p_intern, &s_intern, sizeof(p_intern));
                    memcpy(&p_del, &s_del, sizeof(p_del));
                    memcpy(&p_flush, &s_flush, sizeof(p_flush));
                    if (p_intern != NULL && p_del != NULL) {
                        unsigned long atom = p_intern(x11_dpy, "_NET_WM_ICON", 1);
                        if (atom != 0ul) (void)p_del(x11_dpy, x11_win, atom);
                        if (p_flush != NULL) (void)p_flush(x11_dpy);
                        dlclose(lib);
                        return LNV_OK;
                    }
                    dlclose(lib);
                }
            }
        }
#endif
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_icon: restoring default icon is unsupported on this SDL3 video driver");
    }
    primary = lnv_sdl_icon_surface_(&icons[0]);
    if (primary == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_window_set_icon: SDL_CreateSurface failed");
    }
    for (i = 1u; i < count; ++i) {
        SDL_Surface *alt = lnv_sdl_icon_surface_(&icons[i]);
        if (alt == NULL) {
            SDL_DestroySurface(primary);
            return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY,
                                      "lnv_platform_window_set_icon: SDL_CreateSurface failed");
        }
        if (!SDL_AddSurfaceAlternateImage(primary, alt)) {
            SDL_DestroySurface(alt);
            SDL_DestroySurface(primary);
            return lnv_sdl_fail_op_(p, "SDL_AddSurfaceAlternateImage");
        }
        SDL_DestroySurface(alt);
    }
    ok = SDL_SetWindowIcon(sw->win, primary);
    SDL_DestroySurface(primary);
    return ok ? LNV_OK : lnv_sdl_fail_op_(p, "SDL_SetWindowIcon");
}

static LnvResult lnv_sdl_window_set_always_on_top(LnvPlatform *p, LnvPlatformWindow *w, bool on_top)
{
    if (lnv_sdl_is_wayland_() || lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_always_on_top: unsupported on this SDL3 video driver");
    }
    if (!SDL_SetWindowAlwaysOnTop(lnv_sdl_win_(w)->win, on_top)) {
        return lnv_sdl_fail_op_(p, "SDL_SetWindowAlwaysOnTop");
    }
    return LNV_OK;
}

static bool lnv_sdl_window_is_always_on_top(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    if (lnv_sdl_is_wayland_() || lnv_sdl_is_headless_()) return false;
    return (SDL_GetWindowFlags(lnv_sdl_win_(w)->win) & SDL_WINDOW_ALWAYS_ON_TOP) != 0u;
}

static LnvResult lnv_sdl_window_set_parent(LnvPlatform *p, LnvPlatformWindow *w, LnvPlatformWindow *parent)
{
    SDL_Window *pw = parent != NULL ? lnv_sdl_win_(parent)->win : NULL;
    if (lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_parent: unsupported on headless SDL3 video driver");
    }
    if (parent == NULL && (lnv_sdl_(p)->detach_fail_mask_for_test & 2u) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "SDL3: injected window_set_parent(NULL) failure");
    }
    if (!SDL_SetWindowParent(lnv_sdl_win_(w)->win, pw)) {
        return lnv_sdl_fail_op_(p, "SDL_SetWindowParent");
    }
    return LNV_OK;
}

static LnvResult lnv_sdl_window_set_modal(LnvPlatform *p, LnvPlatformWindow *w, bool modal)
{
    if (lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_set_modal: unsupported on headless SDL3 video driver");
    }
    if (!modal && (lnv_sdl_(p)->detach_fail_mask_for_test & 1u) != 0u) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "SDL3: injected window_set_modal(false) failure");
    }
    if (!SDL_SetWindowModal(lnv_sdl_win_(w)->win, modal)) {
        return lnv_sdl_fail_op_(p, "SDL_SetWindowModal");
    }
    return LNV_OK;
}

static uint32_t lnv_sdl_window_display_id(const LnvPlatform *p, const LnvPlatformWindow *w)
{
    LNV_UNUSED(p);
    return (uint32_t)SDL_GetDisplayForWindow(lnv_sdl_win_(w)->win);
}

static LnvResult lnv_sdl_window_coord_frame(const LnvPlatform *p, const LnvPlatformWindow *w,
                                            int32_t *out_origin_x, int32_t *out_origin_y, float *out_coord_scale)
{
    SDL_Window *win = lnv_sdl_win_(w)->win;
    int x = 0, y = 0;
    if (lnv_sdl_is_wayland_() || lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_coord_frame: global window position is unsupported on this SDL3 video driver");
    }
    if (!SDL_GetWindowPosition(win, &x, &y)) {
        return lnv_sdl_fail_op_(p, "SDL_GetWindowPosition");
    }
    *out_origin_x = (int32_t)x;
    *out_origin_y = (int32_t)y;
    *out_coord_scale = lnv_sdl_window_coords_per_dip_(lnv_sdl_win_(w));
    return LNV_OK;
}

static LnvResult lnv_sdl_display_info_ex(LnvPlatform *p, uint32_t index, LnvDisplayInfoEx *out)
{
    int n = 0;
    SDL_DisplayID *ids = SDL_GetDisplays(&n), id, primary_id;
    SDL_Rect b, u;
    const SDL_DisplayMode *mode;
    const char *name;
    float scale, pixel_density;
    if (ids == NULL || (int)index >= n) {
        SDL_free(ids);
        return lnv_sdl_fail_(p, LNV_ERR_INVALID_ARGUMENT, "SDL_GetDisplays");
    }
    id = ids[index];
    SDL_free(ids);
    if (!SDL_GetDisplayBounds(id, &b) || !SDL_GetDisplayUsableBounds(id, &u)) {
        return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_GetDisplayBounds");
    }
    scale = SDL_GetDisplayContentScale(id);
    if (!(scale > 0.0f)) scale = 1.0f;
    mode = SDL_GetCurrentDisplayMode(id);
    pixel_density = (mode != NULL && mode->pixel_density > 0.0f) ? mode->pixel_density : 1.0f;
    primary_id = SDL_GetPrimaryDisplay();

    out->id = (uint32_t)id;
    name = SDL_GetDisplayName(id);
    SDL_strlcpy(out->name, name != NULL ? name : "", sizeof(out->name));
    out->desktop_x = (int32_t)b.x;
    out->desktop_y = (int32_t)b.y;
    out->desktop_w = (int32_t)b.w;
    out->desktop_h = (int32_t)b.h;
    out->usable_x = (int32_t)u.x;
    out->usable_y = (int32_t)u.y;
    out->usable_w = (int32_t)u.w;
    out->usable_h = (int32_t)u.h;
    out->pixel_w = (mode != NULL && mode->w > 0) ? (int32_t)((float)mode->w * pixel_density + 0.5f) : (int32_t)b.w;
    out->pixel_h = (mode != NULL && mode->h > 0) ? (int32_t)((float)mode->h * pixel_density + 0.5f) : (int32_t)b.h;
    out->content_scale = scale * pixel_density;
#if defined(__APPLE__)
    out->coord_scale = 1.0f;
#else
    out->coord_scale = scale;
#endif
    out->refresh_rate = mode != NULL ? mode->refresh_rate : 0.0f;
    out->primary = (id != 0 && id == primary_id);
    return LNV_OK;
}

static bool lnv_sdl_window_get_borders_dip(const LnvPlatform *p, const LnvPlatformWindow *w,
                                           float *out_top, float *out_left, float *out_bottom, float *out_right)
{
    int t = 0, l = 0, b = 0, r = 0;
    float f;
    LNV_UNUSED(p);
    if ((w->flags & LNV_PLATFORM_WINDOW_BORDERLESS) != 0u) {
        *out_top = *out_left = *out_bottom = *out_right = 0.0f;
        return true;
    }
    if (lnv_sdl_is_wayland_() || lnv_sdl_is_headless_()) return false;
    if (!SDL_GetWindowBordersSize(lnv_sdl_win_(w)->win, &t, &l, &b, &r)) return false;
    if (t <= 0 && l <= 0 && b <= 0 && r <= 0) return false; /* unmapped X11 window without WM frame extents */
    f = lnv_sdl_window_coords_per_dip_(lnv_sdl_win_(w));
    if (!(f > 0.0f)) f = 1.0f;
    *out_top = (t > 0) ? ((float)t / f) : 0.0f;
    *out_left = (l > 0) ? ((float)l / f) : 0.0f;
    *out_bottom = (b > 0) ? ((float)b / f) : 0.0f;
    *out_right = (r > 0) ? ((float)r / f) : 0.0f;
    return true;
}

static bool lnv_sdl_native_display(const LnvPlatform *p, LnvNativeSurface *out_surface)
{
    LNV_UNUSED(p);
#if !defined(_WIN32) && !defined(__APPLE__)
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver != NULL && strcmp(driver, "wayland") == 0) {
        void *wl_dpy = SDL_GetPointerProperty(SDL_GetGlobalProperties(),
                                              SDL_PROP_GLOBAL_VIDEO_WAYLAND_WL_DISPLAY_POINTER, NULL);
        if (wl_dpy != NULL) {
            out_surface->kind = LNV_NATIVE_SURFACE_WAYLAND;
            out_surface->display = wl_dpy;
            return true;
        }
    }
#endif
    LNV_UNUSED(out_surface);
    return false;
}

static LnvResult lnv_sdl_preferred_locales(LnvPlatform *p, LnvStrBuf *out_nul_separated, uint32_t *out_count)
{
    const char *hint = SDL_GetHint(SDL_HINT_PREFERRED_LOCALES);
    if (hint != NULL) {
        if (hint[0] == '\0') {
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_preferred_locales: SDL_HINT_PREFERRED_LOCALES is empty");
        }
        {
            LnvResult r = lnv_locale_from_bcp47_csv_(hint, out_nul_separated, out_count, false);
            if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_preferred_locales: out of memory");
            return LNV_OK;
        }
    }
#if defined(_WIN32)
    /* Native Windows BCP-47 query (preserves script subtags dropped by SDL3 3.4.22; KI-297). */
    {
        ULONG num_langs = 0u;
        ULONG wlen = 0u;
        if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &num_langs, NULL, &wlen) &&
            wlen > 0u && wlen <= 4096u) {
            ULONG alloc_wlen = wlen;
            WCHAR *wbuf = (WCHAR *)lnv_alloc_array(p->allocator, alloc_wlen, sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            if (wbuf == NULL) {
                return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_preferred_locales: out of memory");
            }
            if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &num_langs, wbuf, &wlen)) {
                uint32_t count = 0u;
                LnvResult r = lnv_locale_from_win32_multisz_((const uint16_t *)wbuf, (size_t)wlen,
                                                               out_nul_separated, &count);
                lnv_free(p->allocator, wbuf, (size_t)alloc_wlen * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
                if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_preferred_locales: out of memory");
                if (count > 0u) {
                    if (out_count != NULL) *out_count = count;
                    return LNV_OK;
                }
            } else {
                lnv_free(p->allocator, wbuf, (size_t)alloc_wlen * sizeof(WCHAR), LNV_ALIGNOF(WCHAR));
            }
        }
    }
#elif defined(__APPLE__)
    /* Native macOS / iOS BCP-47 list via CoreFoundation (preserves tags verbatim, KI-297). */
    {
        CFArrayRef langs = CFLocaleCopyPreferredLanguages();
        if (langs != NULL) {
            CFIndex n = CFArrayGetCount(langs);
            CFIndex i;
            size_t orig_len = out_nul_separated->len;
            size_t appended = 0u;
            uint32_t count = 0u;
            for (i = 0; i < n && count < LNV_LOCALE_MAX_TAGS; ++i) {
                CFTypeRef item = CFArrayGetValueAtIndex(langs, i);
                char buf[LNV_LOCALE_TAG_MAX_LEN];
                if (item != NULL && CFGetTypeID(item) == CFStringGetTypeID() &&
                    CFStringGetCString((CFStringRef)item, buf, (CFIndex)sizeof(buf), kCFStringEncodingUTF8)) {
                    LnvResult r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len,
                                                                  &appended, &count, buf, true);
                    if (r != LNV_OK) {
                        CFRelease(langs);
                        return lnv_platform_fail_(p, r, "lnv_platform_preferred_locales: out of memory");
                    }
                }
            }
            CFRelease(langs);
            if (count > 0u) {
                if (out_count != NULL) *out_count = count;
                return LNV_OK;
            }
        }
    }
#elif defined(__linux__) && !defined(__ANDROID__)
    /* Native POSIX env precedence: LANGUAGE (unless effective locale is C/POSIX) -> LC_ALL -> LC_MESSAGES -> LANG. */
    {
        uint32_t count = 0u;
        bool explicit_c = false;
        LnvResult r = lnv_locale_from_posix_env_(getenv("LANGUAGE"), getenv("LC_ALL"),
                                                 getenv("LC_MESSAGES"), getenv("LANG"),
                                                 out_nul_separated, &count, &explicit_c);
        if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_preferred_locales: out of memory");
        if (explicit_c || count > 0u) {
            if (out_count != NULL) *out_count = count;
            return LNV_OK;
        }
    }
#endif
    /* Last-resort fallback via SDL3 (may drop script subtags on multi-'_' tags; KI-297). */
    {
        int n = 0;
        SDL_Locale **locales = SDL_GetPreferredLocales(&n);
        size_t orig_len = out_nul_separated->len;
        size_t appended = 0u;
        uint32_t count = 0u;
        int i;
        if (locales == NULL) {
            return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                      "lnv_platform_preferred_locales: SDL_GetPreferredLocales unavailable (%s)",
                                      SDL_GetError());
        }
        for (i = 0; locales[i] != NULL && (n <= 0 || i < n); ++i) {
            char combined[LNV_LOCALE_TAG_MAX_LEN];
            const char *lang = locales[i]->language;
            const char *ctry = locales[i]->country;
            LnvResult r;
            if (lang == NULL || lang[0] == '\0') continue;
            if (ctry != NULL && ctry[0] != '\0') {
                size_t l1 = strlen(lang);
                size_t l2 = strlen(ctry);
                if (l1 + 1u + l2 >= sizeof(combined)) continue;
                memcpy(combined, lang, l1);
                combined[l1] = '-';
                memcpy(combined + l1 + 1u, ctry, l2);
                combined[l1 + 1u + l2] = '\0';
                r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len,
                                                    &appended, &count, combined, false);
            } else {
                r = lnv_locale_append_unique_bcp47_(out_nul_separated, orig_len,
                                                    &appended, &count, lang, false);
            }
            if (r != LNV_OK) {
                SDL_free(locales);
                return lnv_platform_fail_(p, r, "lnv_platform_preferred_locales: out of memory");
            }
        }
        SDL_free(locales);
        if (out_count != NULL) *out_count = count;
        return LNV_OK;
    }
}

static LnvResult lnv_sdl_system_prefs(LnvPlatform *p, LnvSystemPrefs *out_prefs)
{
    LnvSdl_ *s = lnv_sdl_(p);
    LNV_UNUSED(s);
    *out_prefs = lnv_system_prefs_default();
    out_prefs->theme = lnv_sdl_system_theme(p);
    if (lnv_sdl_is_headless_()) return LNV_OK;
#if defined(_WIN32)
    return lnv_win32_system_prefs_query_(out_prefs);
#elif defined(__APPLE__)
    return lnv_cocoa_system_prefs_query_(out_prefs);
#elif defined(__linux__) && !defined(__ANDROID__)
    return lnv_linux_system_prefs_query_(s->sys_prefs_state, out_prefs);
#else
    return LNV_OK;
#endif
}

static bool lnv_sdl_tray_supported_(void)
{
    if (lnv_sdl_is_headless_()) return false;
#if defined(_WIN32)
    return true;
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    return true;
#elif defined(__linux__) && !defined(__ANDROID__)
    static int g_probe = -1;
    if (g_probe < 0) {
        void *h = dlopen("libayatana-appindicator3.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (h == NULL) h = dlopen("libappindicator3.so.1", RTLD_LAZY | RTLD_LOCAL);
        g_probe = (h != NULL) ? 1 : 0;
    }
    return g_probe == 1;
#else
    return false;
#endif
}

static SDL_Surface *lnv_sdl_surface_from_icon_(const LnvPlatformIcon *icon)
{
    SDL_Surface *surf;
    uint32_t y;
    size_t row_bytes;
    if (icon == NULL || icon->rgba8 == NULL || icon->width == 0u || icon->height == 0u) return NULL;
    surf = SDL_CreateSurface((int)icon->width, (int)icon->height, SDL_PIXELFORMAT_RGBA32);
    if (surf == NULL) return NULL;
    row_bytes = (size_t)icon->width * 4u;
    for (y = 0u; y < icon->height; ++y) {
        memcpy((uint8_t *)surf->pixels + (size_t)y * (size_t)surf->pitch,
               icon->rgba8 + (size_t)y * row_bytes, row_bytes);
    }
    return surf;
}

static void SDLCALL lnv_sdl_tray_cb_(void *userdata, SDL_TrayEntry *entry)
{
    LnvTrayMirrorNode_ *node = (LnvTrayMirrorNode_ *)userdata;
    LnvEvent ev;
    bool checked = false;
    if (node == NULL || node->platform == NULL) return;
    if (node->kind == LNV_TRAY_ITEM_CHECKBOX && entry != NULL) {
        checked = SDL_GetTrayEntryChecked(entry);
        node->checked = checked;
    }
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TRAY_ACTIVATED;
    ev.window_id = 0u;
    ev.timestamp_ns = lnv_time_now_ns();
    ev.u.tray.tray_id = node->tray_id;
    ev.u.tray.item_id = node->item_id;
    ev.u.tray.checked = checked;
    (void)lnv_platform_queue_event_(node->platform, &ev, NULL, 0u);
    lnv_platform_wake(node->platform);
}

static void lnv_sdl_tray_clear_menu_(SDL_TrayMenu *menu)
{
    int count = 0;
    const SDL_TrayEntry **entries;
    if (menu == NULL) return;
    entries = SDL_GetTrayEntries(menu, &count);
    while (entries != NULL && count > 0) {
        /* SDL_GetTrayEntries yields const handles even though SDL_RemoveTrayEntry mutates them. */
        SDL_TrayEntry *ent = NULL;
        memcpy(&ent, &entries[count - 1], sizeof(ent));
        SDL_RemoveTrayEntry(ent);
        entries = SDL_GetTrayEntries(menu, &count);
    }
}

static bool lnv_sdl_tray_populate_level_(SDL_TrayMenu *menu, const LnvTrayMenuMirror_ *m,
                                         uint32_t first_idx, uint32_t count)
{
    uint32_t i;
    for (i = 0u; i < count; ++i) {
        LnvTrayMirrorNode_ *node = &m->nodes[first_idx + i];
        const char *label = (node->kind == LNV_TRAY_ITEM_SEPARATOR) ? NULL : (m->strings + node->label_offset);
        SDL_TrayEntryFlags flags = SDL_TRAYENTRY_BUTTON;
        SDL_TrayEntry *entry;
        if (node->kind == LNV_TRAY_ITEM_CHECKBOX) flags = SDL_TRAYENTRY_CHECKBOX;
        else if (node->kind == LNV_TRAY_ITEM_SUBMENU) flags = SDL_TRAYENTRY_SUBMENU;
        if (node->kind != LNV_TRAY_ITEM_SEPARATOR && !node->enabled) flags |= SDL_TRAYENTRY_DISABLED;
        if (node->kind == LNV_TRAY_ITEM_CHECKBOX && node->checked) flags |= SDL_TRAYENTRY_CHECKED;
        entry = SDL_InsertTrayEntryAt(menu, -1, label, flags);
        if (entry == NULL) return false;
        if (node->kind == LNV_TRAY_ITEM_SUBMENU) {
            SDL_TrayMenu *sub = SDL_CreateTraySubmenu(entry);
            if (sub == NULL) return false;
            if (node->child_count > 0u) {
                if (!lnv_sdl_tray_populate_level_(sub, m, node->first_child, node->child_count)) return false;
            }
        } else if (node->kind == LNV_TRAY_ITEM_BUTTON || node->kind == LNV_TRAY_ITEM_CHECKBOX) {
            SDL_SetTrayEntryCallback(entry, lnv_sdl_tray_cb_, node);
        }
    }
    return true;
}

static LnvResult lnv_sdl_tray_create(LnvPlatform *p, LnvPlatformTray *tray,
                                     const LnvPlatformIcon *icon, const char *tooltip)
{
    SDL_Surface *surf = NULL;
    SDL_Tray *st;
    if (lnv_sdl_is_headless_()) {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_tray_create: unsupported on headless SDL3 video driver");
    }
    if (icon != NULL) {
        surf = lnv_sdl_surface_from_icon_(icon);
        if (surf == NULL) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_CreateSurfaceFrom");
    }
    st = SDL_CreateTray(surf, tooltip != NULL ? tooltip : ""); /* on Windows it takes the length of NULL (KI-2126) */
    if (surf != NULL) SDL_DestroySurface(surf);
    if (st == NULL) {
        const char *err = SDL_GetError();
        LnvResult rc = (err != NULL &&
                        (strstr(err, "not supported") != NULL ||
                         strstr(err, "AppIndicator") != NULL ||
                         strstr(err, "Could not load") != NULL))
                           ? LNV_ERR_UNSUPPORTED
                           : LNV_ERR_IO;
        return lnv_sdl_fail_(p, rc, "SDL_CreateTray");
    }
    tray->backend = st;
    return LNV_OK;
}

static void lnv_sdl_tray_destroy(LnvPlatform *p, LnvPlatformTray *tray)
{
    LNV_UNUSED(p);
    if (tray != NULL && tray->backend != NULL) {
        SDL_DestroyTray((SDL_Tray *)tray->backend);
        tray->backend = NULL;
    }
}

static LnvResult lnv_sdl_tray_set_icon(LnvPlatform *p, LnvPlatformTray *tray, const LnvPlatformIcon *icon)
{
    SDL_Surface *surf = NULL;
    if (icon != NULL) {
        surf = lnv_sdl_surface_from_icon_(icon);
        if (surf == NULL) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_CreateSurfaceFrom");
    }
    SDL_SetTrayIcon((SDL_Tray *)tray->backend, surf);
    if (surf != NULL) SDL_DestroySurface(surf);
    return LNV_OK;
}

static LnvResult lnv_sdl_tray_set_tooltip(LnvPlatform *p, LnvPlatformTray *tray, const char *tooltip)
{
    LNV_UNUSED(p);
    SDL_SetTrayTooltip((SDL_Tray *)tray->backend, tooltip);
    return LNV_OK;
}

static LnvResult lnv_sdl_tray_set_menu(LnvPlatform *p, LnvPlatformTray *tray,
                                       const LnvTrayMenuMirror_ *new_menu,
                                       const LnvTrayMenuMirror_ *old_menu)
{
    SDL_Tray *st = (SDL_Tray *)tray->backend;
    SDL_TrayMenu *menu = SDL_GetTrayMenu(st);
    if (menu == NULL) menu = SDL_CreateTrayMenu(st);
    if (menu == NULL) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_CreateTrayMenu");
    lnv_sdl_tray_clear_menu_(menu);
    if (new_menu != NULL && new_menu->root_count > 0u) {
        if (!lnv_sdl_tray_populate_level_(menu, new_menu, 0u, new_menu->root_count)) {
            lnv_sdl_tray_clear_menu_(menu);
            if (old_menu != NULL && old_menu->root_count > 0u) {
                (void)lnv_sdl_tray_populate_level_(menu, old_menu, 0u, old_menu->root_count);
            }
            return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_InsertTrayEntryAt");
        }
    }
    return LNV_OK;
}

#if !defined(_WIN32) && defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
LnvResult lnv_sdl_cocoa_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id, LnvDragPayload_ *payload, bool *out_is_sync)
{
    return lnv_cocoa_start_drag_(p, lnv_sdl_(p)->drag_state, src, drag_id, payload, out_is_sync);
}
static LnvResult lnv_sdl_cocoa_cancel_drag_wrap_(LnvPlatform *p, uint64_t drag_id)
{
    return lnv_cocoa_cancel_drag_(p, lnv_sdl_(p)->drag_state, drag_id);
}
static void lnv_sdl_cocoa_cleanup_drag_wrap_(LnvPlatform *p, uint64_t drag_id)
{
    lnv_cocoa_cleanup_drag_(p, lnv_sdl_(p)->drag_state, drag_id);
}
#elif defined(__linux__) && !defined(__ANDROID__)
static void *lnv_sdl_x11_ensure_drag_state_(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    if (s->drag_state == NULL && !lnv_sdl_is_headless_()) {
        s->drag_state = lnv_x11_drag_init_(p, s->wake_type);
        if (s->drag_state != NULL) {
            s->drag_hooks.pump = lnv_x11_drag_pump_;
            s->drag_hooks.destroy = lnv_x11_drag_destroy_;
            s->drag_hooks.cancel = lnv_x11_cancel_drag_;
            s->drag_hooks.cleanup = lnv_x11_cleanup_drag_;
            s->drag_hooks.x11_owner_win = lnv_x11_drag_owner_window_;
        }
    }
    return s->drag_state;
}

LnvResult lnv_sdl_linux_start_drag_(LnvPlatform *p, LnvPlatformWindow *src, uint64_t drag_id,
                                    LnvDragPayload_ *payload, bool *out_is_sync)
{
    const char *drv = SDL_GetCurrentVideoDriver();
    if (drv != NULL && strcmp(drv, "x11") == 0) {
        return lnv_x11_start_drag_(p, lnv_sdl_x11_ensure_drag_state_(p), src, drag_id, payload, out_is_sync);
    }
    if (drv != NULL && strcmp(drv, "wayland") == 0) {
        LnvSdl_ *s = lnv_sdl_(p);
        s->drag_hooks.cancel = lnv_wayland_cancel_drag_;
        s->drag_hooks.cleanup = lnv_wayland_cleanup_drag_;
        return lnv_wayland_start_drag_(p, s->drag_state, src, drag_id, payload, out_is_sync);
    }
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_start_drag: unsupported SDL3 video driver '%s'",
                              drv != NULL ? drv : "");
}
static LnvResult lnv_sdl_linux_cancel_drag_wrap_(LnvPlatform *p, uint64_t drag_id)
{
    LnvSdl_ *s = lnv_sdl_(p);
    return (s->drag_hooks.cancel != NULL) ? s->drag_hooks.cancel(p, s->drag_state, drag_id) : LNV_ERR_UNSUPPORTED;
}
static void lnv_sdl_linux_cleanup_drag_wrap_(LnvPlatform *p, uint64_t drag_id)
{
    LnvSdl_ *s = lnv_sdl_(p);
    if (s->drag_hooks.cleanup != NULL) s->drag_hooks.cleanup(p, s->drag_state, drag_id);
}
#endif

#if defined(__APPLE__)
static LnvResult lnv_sdl_set_app_menu(LnvPlatform *p, const LnvAppMenuItem *top_menus, uint32_t count,
                                      const LnvAppMenuMirror_ *new_mirror, uint64_t next_epoch)
{
    LNV_UNUSED(top_menus);
    LNV_UNUSED(count);
    return lnv_cocoa_app_menu_set_(p, lnv_sdl_(p)->app_menu_state, new_mirror, next_epoch);
}

static LnvResult lnv_sdl_set_app_menu_item_state(LnvPlatform *p, uint32_t item_id, bool enabled, bool checked)
{
    return lnv_cocoa_app_menu_set_item_state_(lnv_sdl_(p)->app_menu_state, item_id, enabled, checked);
}

static void lnv_sdl_app_menu_destroy(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    lnv_cocoa_app_menu_destroy_(p, s->app_menu_state);
    s->app_menu_state = NULL;
}
#endif

static LnvResult lnv_sdl_window_raise(LnvPlatform *p, LnvPlatformWindow *w, const char *activation_token)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (sw == NULL || sw->win == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "lnv_platform_window_raise: dead window");
    }
#if defined(__linux__) && !defined(__ANDROID__)
    if (lnv_wl_is_wayland_driver_()) {
        return lnv_wl_window_raise_(p, lnv_sdl_(p)->drag_state, w, activation_token);
    }
    if (lnv_x11c_is_x11_driver_()) {
        return lnv_x11_window_raise_(p, w, activation_token);
    }
    if (activation_token != NULL && activation_token[0] != '\0') {
        return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                                  "lnv_platform_window_raise: activation_token unsupported on this Linux video driver");
    }
#else
    LNV_UNUSED(activation_token);
#endif
#if defined(_WIN32)
    if (sw->hwnd != NULL && IsWindow(sw->hwnd)) {
        if (IsIconic(sw->hwnd)) (void)ShowWindow(sw->hwnd, SW_RESTORE);
        (void)SetForegroundWindow(sw->hwnd);
    }
#endif
#if defined(__APPLE__)
    if (sw->panel != NULL) {                       /* SDL would bring the program to the front */
        lnv_cocoa_panel_raise_(sw->panel);
        return LNV_OK;
    }
#endif
    if (!SDL_RaiseWindow(sw->win)) {
        return lnv_sdl_fail_op_(p, "SDL_RaiseWindow");
    }
    return LNV_OK;
}

static void lnv_sdl_release_system_keep_awake_(LnvSdl_ *s)
{
#if defined(_WIN32)
    if (s->win32_sys_awake && s->win32_power_req != NULL && s->win32_power_req != INVALID_HANDLE_VALUE) {
        (void)PowerClearRequest(s->win32_power_req, PowerRequestSystemRequired);
        s->win32_sys_awake = false;
    }
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    if (s->has_keep_awake_id) {
        (void)IOPMAssertionRelease(s->keep_awake_id);
        s->keep_awake_id = 0;
        s->has_keep_awake_id = false;
    }
#else
    LNV_UNUSED(s);
#endif
}

static LnvResult lnv_sdl_set_keep_awake(LnvPlatform *p, LnvKeepAwake kind)
{
    LnvSdl_ *s = lnv_sdl_(p);
    if (kind == LNV_KEEP_AWAKE_OFF) {
        if (s->ss_disabled) {
            (void)SDL_EnableScreenSaver();
            s->ss_disabled = false;
        }
        lnv_sdl_release_system_keep_awake_(s);
        return LNV_OK;
    }
    if (kind == LNV_KEEP_AWAKE_DISPLAY) {
        /* Unify DISPLAY keep-awake on SDL_DisableScreenSaver across Windows, macOS, iOS, and Linux.
         * SYSTEM uses PowerCreateRequest on Windows and IOPMAssertion on macOS, so neither fights
         * SDL's per-thread SetThreadExecutionState / display assertion state. */
        if (!SDL_DisableScreenSaver()) {
            return lnv_sdl_fail_op_(p, "SDL_DisableScreenSaver");
        }
        s->ss_disabled = true;
        lnv_sdl_release_system_keep_awake_(s);
        return LNV_OK;
    }
    /* LNV_KEEP_AWAKE_SYSTEM: platform-native idle-sleep inhibition only. */
#if defined(_WIN32)
    if (s->win32_power_req == NULL || s->win32_power_req == INVALID_HANDLE_VALUE) {
        static WCHAR k_keep_awake_reason[] = L"Lunivect keep-awake";
        REASON_CONTEXT rc;
        memset(&rc, 0, sizeof(rc));
        rc.Version = POWER_REQUEST_CONTEXT_VERSION;
        rc.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
        rc.Reason.SimpleReasonString = k_keep_awake_reason;
        s->win32_power_req = PowerCreateRequest(&rc);
        if (s->win32_power_req == NULL || s->win32_power_req == INVALID_HANDLE_VALUE) {
            s->win32_power_req = NULL;
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_set_keep_awake: PowerCreateRequest failed (%lu)",
                                      (unsigned long)GetLastError());
        }
    }
    if (!s->win32_sys_awake) {
        if (!PowerSetRequest(s->win32_power_req, PowerRequestSystemRequired)) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_set_keep_awake: PowerSetRequest failed (%lu)",
                                      (unsigned long)GetLastError());
        }
        s->win32_sys_awake = true;
    }
    if (s->ss_disabled) {
        (void)SDL_EnableScreenSaver();
        s->ss_disabled = false;
    }
    return LNV_OK;
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    if (!s->has_keep_awake_id) {
        IOPMAssertionID aid = 0;
        IOReturn rc = IOPMAssertionCreateWithName(kIOPMAssertionTypeNoIdleSleep,
                                                  kIOPMAssertionLevelOn,
                                                  CFSTR("Lunivect keep-awake"), &aid);
        if (rc != kIOReturnSuccess) {
            return lnv_platform_fail_(p, LNV_ERR_IO,
                                      "lnv_platform_set_keep_awake: IOPMAssertionCreateWithName failed (%d)",
                                      (int)rc);
        }
        s->keep_awake_id = aid;
        s->has_keep_awake_id = true;
    }
    if (s->ss_disabled) {
        (void)SDL_EnableScreenSaver();
        s->ss_disabled = false;
    }
    return LNV_OK;
#else
    return lnv_platform_fail_(p, LNV_ERR_UNSUPPORTED,
                              "lnv_platform_set_keep_awake: LNV_KEEP_AWAKE_SYSTEM is unsupported on this platform");
#endif
}

static const LnvPlatformBackendIface lnv_sdl_iface_ = {
    "sdl3",
    lnv_sdl_destroy,
    lnv_sdl_caps,
    lnv_sdl_pump,
    lnv_sdl_wake,
    lnv_sdl_window_create,
    lnv_sdl_window_destroy,
    lnv_sdl_set_title,
    lnv_sdl_set_size,
    lnv_sdl_show,
    lnv_sdl_set_fullscreen,
    lnv_sdl_set_text_input,
    lnv_sdl_set_cursor,
    lnv_sdl_clipboard_set,
    lnv_sdl_clipboard_get,
    lnv_sdl_show_file_dialog,
    lnv_sdl_display_count,
    lnv_sdl_display_info,
    lnv_sdl_system_theme,
    lnv_sdl_set_hit_test,
    lnv_sdl_open_url,
    lnv_sdl_window_minimize,
    lnv_sdl_window_maximize,
    lnv_sdl_window_restore,
    lnv_sdl_window_is_maximized,
    lnv_sdl_set_a11y_get_object,
    lnv_sdl_caps_ex,
    lnv_sdl_window_get_position,
    lnv_sdl_window_set_position,
    lnv_sdl_window_set_min_size,
    lnv_sdl_window_set_max_size,
    lnv_sdl_window_set_icon,
    lnv_sdl_window_set_always_on_top,
    lnv_sdl_window_is_always_on_top,
    lnv_sdl_window_set_parent,
    lnv_sdl_window_set_modal,
    lnv_sdl_window_display_id,
    lnv_sdl_window_coord_frame,
    lnv_sdl_display_info_ex,
    lnv_sdl_update_text_input_area,
    NULL,   /* now_ns: events are on the clock of lnv_time_now_ns */
    lnv_sdl_clipboard_set_data,
    lnv_sdl_clipboard_get_data,
    lnv_sdl_clipboard_has_format,
    lnv_sdl_clipboard_list_formats,
    lnv_sdl_clipboard_clear,
    lnv_sdl_window_get_borders_dip,
    lnv_sdl_native_display,
    lnv_sdl_preferred_locales,
    lnv_sdl_system_prefs,
    lnv_sdl_tray_create,
    lnv_sdl_tray_destroy,
    lnv_sdl_tray_set_icon,
    lnv_sdl_tray_set_tooltip,
    lnv_sdl_tray_set_menu,
#if defined(_WIN32)
    NULL,   /* start_drag: lnv_platform_start_drag calls lnv_win32_start_drag_ itself */
    lnv_win32_cancel_drag_,
    lnv_win32_cleanup_drag_,
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    NULL,   /* start_drag: lnv_platform_start_drag calls lnv_sdl_cocoa_start_drag_ itself */
    lnv_sdl_cocoa_cancel_drag_wrap_,
    lnv_sdl_cocoa_cleanup_drag_wrap_,
#elif defined(__linux__) && !defined(__ANDROID__)
    NULL,   /* start_drag: lnv_platform_start_drag calls lnv_sdl_linux_start_drag_ itself */
    lnv_sdl_linux_cancel_drag_wrap_,
    lnv_sdl_linux_cleanup_drag_wrap_,
#else
    NULL,   /* start_drag: unsupported platform */
    NULL,   /* cancel_drag */
    NULL,   /* cleanup_drag */
#endif
    NULL,   /* window_get_insets: desktop zero insets */
    NULL,   /* window_set_text_input_ex: falls back to window_set_text_input */
    NULL,   /* window_set_preferred_orientation */
    NULL,   /* window_trigger_haptic */
    NULL,   /* window_set_back_intercept */
#if defined(__APPLE__)
    lnv_sdl_set_app_menu,
    lnv_sdl_set_app_menu_item_state,
    lnv_sdl_app_menu_destroy,
#else
    NULL,   /* set_app_menu: non-macOS */
    NULL,   /* set_app_menu_item_state */
    NULL,   /* app_menu_destroy */
#endif
    lnv_sdl_window_raise,
    lnv_sdl_set_keep_awake,
    lnv_sdl_window_set_click_through,
    lnv_sdl_window_set_opacity,
    lnv_sdl_window_set_background,
    lnv_sdl_window_set_material,
    NULL,   /* window_display_color: window_color.c (Windows, macOS) */
    NULL,   /* window_request_headroom: nothing to ask for on Windows; on macOS the layer asks */
    NULL,   /* file_open: the dialogs give paths */
    NULL,   /* file_name */
    NULL,   /* file_token */
    NULL,   /* set_audio_session */
#if defined(__APPLE__)
    true,   /* display_color_live */
#else
    false,
#endif
    NULL,   /* frame_drawn */
    false,  /* file_paths */
};

LnvResult lnv_platform_sdl3_init_(LnvPlatform *p, const LnvPlatformDesc *desc)
{
    LnvSdl_ *s;
    uint32_t expected = 0;
    Uint32 first;
    if (!lnv_atomic_cas_u32(&lnv_sdl_in_use_, &expected, 1u, LNV_ORDER_ACQ_REL)) {
        return lnv_platform_fail_(p, LNV_ERR_BUSY, "lnv_platform_create: an SDL3 platform already exists in this process");
    }
    /* The identifier becomes the app_id of Wayland windows and the class of X11 windows. */
    if (desc->app_name != NULL || desc->app_id != NULL) (void)SDL_SetAppMetadata(desc->app_name, NULL, desc->app_id);
    /*
     * Enable inline IME composition events (SDL_EVENT_TEXT_EDITING) while keeping the OS candidate
     * window (KI-047, ADR-0004). Must be set before SDL_Init / window creation: verified on Windows
     * IMM32 (avoids fallback to a floating system composition box and char-by-char commits);
     * untested on Linux (IBus/Fcitx/XIM).
     */
    (void)SDL_SetHint(SDL_HINT_IME_IMPLEMENTED_UI, "composition");
    /*
     * Disable SDL3's internal Windows raw keyboard registration so it never conflicts with
     * Lunivect's dedicated raw input channel (RFC-0018 §3.3, RegisterRawInputDevices is per-process).
     */
    (void)SDL_SetHint(SDL_HINT_WINDOWS_RAW_KEYBOARD, "0");
    /*
     * Allow the OS screensaver by default (KI-1095). SDL3 disables it unless
     * SDL_HINT_VIDEO_ALLOW_SCREENSAVER is true before SDL_Init (SDL_video.c:731-732),
     * which would stop displays from sleeping while a desktop app is idle.
     * Opt-in keep-awake control requires a separate RFC (T5-OPUS-T).
     */
    if (SDL_GetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER) == NULL) {
        (void)SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    }
    /*
     * Disable SDL3's unconditional timeBeginPeriod(1) on Windows (KI-1112, T5-PERF-07) so idle
     * apps never raise the OS timer tick / power draw; lnv_sdl_pump uses a high-resolution
     * waitable timer with MsgWaitForMultipleObjectsEx for timed waits. Respect an app-set hint.
     */
    if (SDL_GetHint(SDL_HINT_TIMER_RESOLUTION) == NULL) {
        (void)SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "0");
    }
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        LnvResult r = lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_Init(VIDEO) (is there a display?)");
        SDL_Quit();
        lnv_atomic_store_u32(&lnv_sdl_in_use_, 0, LNV_ORDER_RELEASE);
        return r;
    }
    first = SDL_RegisterEvents(2);
    s = (LnvSdl_ *)lnv_alloc(p->allocator, sizeof(LnvSdl_), LNV_ALIGNOF(LnvSdl_));
    if (first == 0 || s == NULL) {
        if (s != NULL) lnv_free(p->allocator, s, sizeof(LnvSdl_), LNV_ALIGNOF(LnvSdl_));
        SDL_Quit();
        lnv_atomic_store_u32(&lnv_sdl_in_use_, 0, LNV_ORDER_RELEASE);
        return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_create: out of memory or SDL event types");
    }
    memset(s, 0, sizeof(*s));
#if defined(_WIN32)
    s->wake_event = CreateEventW(NULL, TRUE, FALSE, NULL);
#endif
    s->wake_type = first;
    s->dialog_type = first + 1u;
    s->pen_pressure = 1.0f;
    p->be = &lnv_sdl_iface_;
    p->be_state = s;
    if (!SDL_AddEventWatch(lnv_sdl_watch_, p)) {
        LnvResult r = lnv_sdl_fail_(p, LNV_ERR_OUT_OF_MEMORY, "SDL_AddEventWatch");
        lnv_sdl_destroy(p);
        return r;
    }
    if (!lnv_sdl_is_headless_()) {
#if defined(_WIN32)
        s->sys_prefs_state = lnv_win32_system_prefs_init_(p, false, first);
#elif defined(__APPLE__)
        s->sys_prefs_state = lnv_cocoa_system_prefs_init_(p, first);
#  if defined(TARGET_OS_OSX) && TARGET_OS_OSX
        s->drag_state = lnv_cocoa_drag_init_(p, first);
#  endif
        s->app_menu_state = lnv_cocoa_app_menu_init_(p);
#elif defined(__linux__) && !defined(__ANDROID__)
        if (s->dbus_state == NULL) {
            s->dbus_state = lnv_linux_sdl_ensure_dbus_(p, first);
        }
        if (s->dbus_state != NULL) {
            s->sys_prefs_state = lnv_linux_system_prefs_init_shared_(p, s->dbus_state, first);
        }
        {
            const char *drv = SDL_GetCurrentVideoDriver();
            if (drv != NULL && strcmp(drv, "wayland") == 0) {
                s->is_wayland = true;
                s->drag_state = lnv_wayland_drag_init_(p, first);
            } else if (lnv_x11c_is_x11_driver_()) {
                /* This keeps libX11 loaded. SDL_Quit would unload it, and libX11 does not free its tables of the locale then:
                 * 50 KB for every platform that is made and destroyed. */
                (void)lnv_x11c_api_();
            }
        }
#endif
    }
    (void)lnv_sdl_system_prefs(p, &s->last_sys_prefs);
    s->has_last_sys_prefs = true;
    return LNV_OK;
}

void lnv_sdl_set_scale_override_for_test_(LnvPlatformWindow *w, float coords_per_dip)
{
    LnvSdlWindow_ *sw = (w != NULL) ? lnv_sdl_win_(w) : NULL;
    if (sw != NULL) sw->scale_override_for_test = coords_per_dip;
}

void lnv_sdl_set_detach_fail_for_test_(LnvPlatform *p, uint32_t mask)
{
    LnvSdl_ *s = (p != NULL && p->kind == LNV_PLATFORM_BACKEND_SDL3) ? lnv_sdl_(p) : NULL;
    if (s != NULL) s->detach_fail_mask_for_test = mask;
}

void *lnv_sdl_window_handle_(const LnvPlatformWindow *w)
{
    LnvSdlWindow_ *sw = (w != NULL) ? lnv_sdl_win_(w) : NULL;
    return sw != NULL ? (void *)sw->win : NULL;
}

void *lnv_sdl_tray_handle_for_test_(const LnvPlatformTray *t)
{
    return t != NULL ? t->backend : NULL;
}

void lnv_sdl_get_keep_awake_state_for_test_(const LnvPlatform *p, bool *out_ss_disabled, bool *out_sys_active)
{
    const LnvSdl_ *s = (p != NULL && p->kind == LNV_PLATFORM_BACKEND_SDL3) ? lnv_sdl_const_(p) : NULL;
    if (out_ss_disabled != NULL) *out_ss_disabled = s != NULL ? s->ss_disabled : false;
    if (out_sys_active != NULL) {
#if defined(_WIN32)
        *out_sys_active = s != NULL ? s->win32_sys_awake : false;
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
        *out_sys_active = s != NULL ? s->has_keep_awake_id : false;
#else
        *out_sys_active = false;
#endif
    }
}

#if defined(__linux__) && !defined(__ANDROID__)
void *lnv_linux_sdl_ensure_dbus_(LnvPlatform *p, uint32_t wake_type)
{
    LnvSdl_ *s;
    if (p == NULL || p->kind != LNV_PLATFORM_BACKEND_SDL3) return NULL;
    s = lnv_sdl_(p);
    if (s->dbus_state == NULL) {
        uint32_t wt = wake_type != 0u ? wake_type : s->wake_type;
        s->dbus_state = lnv_linux_dbus_create_(p, wt);
    }
    return s->dbus_state;
}

void *lnv_linux_sdl_sys_prefs_state_for_test_(const LnvPlatform *p)
{
    if (p == NULL || p->kind != LNV_PLATFORM_BACKEND_SDL3) return NULL;
    return lnv_sdl_const_(p)->sys_prefs_state;
}

void *lnv_sdl_drag_state_for_test_(const LnvPlatform *p)
{
    if (p == NULL || p->kind != LNV_PLATFORM_BACKEND_SDL3) return NULL;
    {
        const LnvSdl_ *s = lnv_sdl_const_(p);
        const char *drv = SDL_GetCurrentVideoDriver();
        if (s->drag_state == NULL && drv != NULL && strcmp(drv, "x11") == 0) {
            return lnv_sdl_x11_ensure_drag_state_((LnvPlatform *)(uintptr_t)p);
        }
        return s->drag_state;
    }
}
#endif

void *lnv_sdl_dialog_make_req_for_test_(LnvPlatform *p, uint64_t request_id)
{
    LnvSdl_ *s = (p != NULL && p->kind == LNV_PLATFORM_BACKEND_SDL3) ? lnv_sdl_(p) : NULL;
    LnvSdlDialog_ *req;
    if (s == NULL) return NULL;
    req = (LnvSdlDialog_ *)SDL_malloc(sizeof(LnvSdlDialog_));
    if (req == NULL) return NULL;
    SDL_zerop(req);
    req->request_id = request_id;
    req->event_type = s->dialog_type;
#if defined(_WIN32)
    req->owner_tid = GetCurrentThreadId();
#endif
    return req;
}

void lnv_sdl_dialog_fire_cb_for_test_(void *req, const char *const *filelist, int filter)
{
    if (req != NULL) lnv_sdl_dialog_callback_(req, filelist, filter);
}
