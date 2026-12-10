/*
 * Lunivect Platform - the SDL3 backend (T1-PLAT-01, ADR-0004, RFC-0002): Windows, macOS, Linux
 * (X11 and Wayland).
 * SPDX-License-Identifier: MIT
 *
 * Coordinates: SDL's window coordinates are pixels on Windows and X11 and points on macOS; its
 * "display scale" is pixels per DIP and its "pixel density" pixels per window coordinate, so
 * window coordinates per DIP = display scale / pixel density.
 * Timestamps: SDL stamps events with SDL_GetTicksNS when it receives them; an offset measured at
 * start-up maps them onto lnv_time_now_ns (LNV_EVENT_TIME_RECEIVED).
 * File dialogs: SDL may call back on another thread, so the callback only packs the result and
 * posts it as an SDL event; the platform thread turns it into LNV_EVENT_FILE_DIALOG.
 */
#include "platform_internal.h"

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
#endif

#include <SDL3/SDL.h>

#include <limits.h>
#include <string.h>

/* One SDL platform per process: SDL keeps process-wide state. */
static LnvAtomicU32 lnv_sdl_in_use_;

typedef struct LnvSdlWindow_ {
    SDL_Window *win;
    SDL_MetalView metal_view;          /* macOS */
#if defined(_WIN32)
    HWND hwnd;
    bool win32_subclass;
    bool nc_tracking;
#endif
    bool custom_chrome;
    int32_t last_w, last_h, last_pw, last_ph;   /* last size reported in a RESIZED event */
    float last_scale;
} LnvSdlWindow_;

typedef struct LnvSdl_ {
    Uint32 wake_type;                  /* SDL event type posted by lnv_platform_wake */
    Uint32 dialog_type;                /* SDL event type carrying a dialog result */
    int64_t clock_offset;              /* lnv_time_now_ns - SDL_GetTicksNS */
    SDL_Cursor *cursors[LNV_CURSOR_COUNT];
    float pen_pressure;
} LnvSdl_;

/* A dialog request; filters must stay valid until SDL calls back. Allocated with SDL_malloc. */
typedef struct LnvSdlDialog_ {
    uint64_t request_id;
    Uint32 event_type;                 /* LnvSdl_::dialog_type, for the callback */
    int filter_count;
    SDL_DialogFileFilter *filters;     /* points into `strings` */
    char *strings;
} LnvSdlDialog_;

/* A dialog result posted from SDL's callback: header, then the paths (NUL-separated). */
typedef struct LnvSdlDialogResult_ {
    LnvSdlDialog_ *request;
    int filter;
    int count;                         /* -1: the dialog failed */
    char error[200];
} LnvSdlDialogResult_;

static LnvSdl_ *lnv_sdl_(LnvPlatform *p) { return (LnvSdl_ *)p->be_state; }
static LnvSdlWindow_ *lnv_sdl_win_(const LnvPlatformWindow *w) { return (LnvSdlWindow_ *)w->backend; }

static LnvResult lnv_sdl_fail_(LnvPlatform *p, LnvResult r, const char *what)
{
    const char *why = SDL_GetError();
    /* SDL does not always set an error (Wayland without a seat fails the clipboard silently). */
    return lnv_platform_fail_(p, r, "SDL3: %s failed: %s", what, why != NULL && why[0] != '\0' ? why : "SDL gave no reason");
}

/* Window coordinates per DIP. */
static float lnv_sdl_coords_per_dip_(SDL_Window *win)
{
    float scale = SDL_GetWindowDisplayScale(win), density = SDL_GetWindowPixelDensity(win);
    if (!(scale > 0.0f)) scale = 1.0f;
    if (!(density > 0.0f)) density = 1.0f;
    return scale / density;
}

static int64_t lnv_sdl_time_(LnvPlatform *p, Uint64 sdl_ns)
{
    return sdl_ns != 0 ? (int64_t)sdl_ns + lnv_sdl_(p)->clock_offset : lnv_time_now_ns();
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
    float f = lnv_sdl_coords_per_dip_(sw->win);
    float scale = SDL_GetWindowDisplayScale(sw->win);
    LnvEvent ev;
    int32_t dw, dh;
    (void)SDL_GetWindowSize(sw->win, &cw, &ch);
    (void)SDL_GetWindowSizeInPixels(sw->win, &pw, &ph);
    if (!(scale > 0.0f)) scale = 1.0f;
    dw = (int32_t)((float)cw / f + 0.5f);
    dh = (int32_t)((float)ch / f + 0.5f);
    memset(&ev, 0, sizeof(ev));
    ev.window_id = w->id;
    ev.timestamp_ns = lnv_sdl_time_(p, sdl_ns);
    if (scale != sw->last_scale) {
        ev.type = LNV_EVENT_WINDOW_SCALE_CHANGED;
        ev.u.window.scale = scale;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
        sw->last_scale = scale;
    }
    if (dw != sw->last_w || dh != sw->last_h || pw != sw->last_pw || ph != sw->last_ph) {
        ev.type = LNV_EVENT_WINDOW_RESIZED;
        ev.u.window.width = dw;
        ev.u.window.height = dh;
        ev.u.window.pixel_width = pw;
        ev.u.window.pixel_height = ph;
        ev.u.window.scale = scale;
        (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
        sw->last_w = dw;
        sw->last_h = dh;
        sw->last_pw = pw;
        sw->last_ph = ph;
    }
}

static void lnv_sdl_dialog_result_(LnvPlatform *p, const SDL_Event *e)
{
    LnvSdlDialogResult_ *res = (LnvSdlDialogResult_ *)e->user.data1;
    LnvSdlDialog_ *req = res->request;
    LnvEvent ev;
    const char **paths = NULL;
    int i;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_FILE_DIALOG;
    ev.timestamp_ns = lnv_sdl_time_(p, e->common.timestamp);
    ev.u.dialog.request_id = req->request_id;
    ev.u.dialog.filter = res->filter;
    ev.u.dialog.result = LNV_OK;
    if (res->count < 0) {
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
    SDL_free(res);
}

static void lnv_sdl_pointer_(LnvPlatform *p, LnvPlatformWindow *w, LnvEventType type, Uint64 ts, float x, float y)
{
    LnvEvent ev;
    float f = lnv_sdl_coords_per_dip_(lnv_sdl_win_(w)->win);
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.window_id = w->id;
    ev.timestamp_ns = lnv_sdl_time_(p, ts);
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.x = x / f;
    ev.u.pointer.y = y / f;
    ev.u.pointer.pressure = 1.0f;
    ev.u.pointer.mods = lnv_sdl_mods_(SDL_GetModState());
    (void)lnv_platform_queue_event_(p, &ev, NULL, 0);
}

/* Translate one SDL event into zero or more queued events. */
static void lnv_sdl_translate_(LnvPlatform *p, const SDL_Event *e)
{
    LnvSdl_ *s = lnv_sdl_(p);
    LnvPlatformWindow *w = NULL;
    LnvEvent ev;
    const char *str = NULL;
    memset(&ev, 0, sizeof(ev));
    ev.timestamp_ns = lnv_sdl_time_(p, e->common.timestamp);
    if (e->type == s->wake_type) {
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
            float f = lnv_sdl_coords_per_dip_(lnv_sdl_win_(w)->win);
            ev.type = LNV_EVENT_WINDOW_MOVED;
            ev.u.window.x = (int32_t)((float)e->window.data1 / f);
            ev.u.window.y = (int32_t)((float)e->window.data2 / f);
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
            if (w->cursor < LNV_CURSOR_COUNT) {   /* SDL's cursor is global: re-apply this window's */
                if (w->cursor == LNV_CURSOR_HIDDEN) (void)SDL_HideCursor();
                else if (s->cursors[w->cursor] != NULL) {
                    (void)SDL_SetCursor(s->cursors[w->cursor]);
                    (void)SDL_ShowCursor();
                }
            }
            break;
        case SDL_EVENT_WINDOW_MOUSE_LEAVE: ev.type = LNV_EVENT_WINDOW_POINTER_LEAVE; break;
        case SDL_EVENT_WINDOW_FOCUS_GAINED: ev.type = LNV_EVENT_WINDOW_FOCUS_GAINED; break;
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
    case SDL_EVENT_TEXT_INPUT:
        w = lnv_sdl_window_by_sdl_id_(p, e->text.windowID);
        ev.type = LNV_EVENT_TEXT_INPUT;
        str = e->text.text;
        break;
    case SDL_EVENT_TEXT_EDITING:
        w = lnv_sdl_window_by_sdl_id_(p, e->edit.windowID);
        ev.type = LNV_EVENT_TEXT_EDITING;
        str = e->edit.text;
        ev.u.editing.cursor = lnv_sdl_utf8_offset_(e->edit.text, e->edit.start);
        if (ev.u.editing.cursor >= 0 && e->edit.length > 0) {
            ev.u.editing.selection_length =
                lnv_sdl_utf8_offset_(e->edit.text + ev.u.editing.cursor, e->edit.length);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (e->motion.which == SDL_TOUCH_MOUSEID || e->motion.which == SDL_PEN_MOUSEID) return;   /* see FINGER/PEN */
        w = lnv_sdl_window_by_sdl_id_(p, e->motion.windowID);
        if (w == NULL) return;
        lnv_sdl_pointer_(p, w, LNV_EVENT_POINTER_MOVE, e->common.timestamp, e->motion.x, e->motion.y);
        {
            LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, p->queue.count - 1u);
            q->event.u.pointer.buttons = (uint32_t)e->motion.state;   /* SDL's mask matches LNV_BUTTON_MASK */
        }
        return;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e->button.which == SDL_TOUCH_MOUSEID || e->button.which == SDL_PEN_MOUSEID) return;
        w = lnv_sdl_window_by_sdl_id_(p, e->button.windowID);
        if (w == NULL) return;
        lnv_sdl_pointer_(p, w, e->button.down ? LNV_EVENT_POINTER_DOWN : LNV_EVENT_POINTER_UP, e->common.timestamp,
                         e->button.x, e->button.y);
        {
            LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, p->queue.count - 1u);
            q->event.u.pointer.button = (LnvPointerButton)e->button.button;   /* 1..5 as in SDL */
            q->event.u.pointer.clicks = e->button.clicks;
            q->event.u.pointer.buttons = (uint32_t)SDL_GetMouseState(NULL, NULL);
        }
        return;
    case SDL_EVENT_MOUSE_WHEEL:
        if (e->wheel.which == SDL_TOUCH_MOUSEID) return;
        w = lnv_sdl_window_by_sdl_id_(p, e->wheel.windowID);
        if (w == NULL) return;
        lnv_sdl_pointer_(p, w, LNV_EVENT_POINTER_WHEEL, e->common.timestamp, e->wheel.mouse_x, e->wheel.mouse_y);
        {
            LnvQueuedEvent_ *q = LNV_VEC_AT(&p->queue, LnvQueuedEvent_, p->queue.count - 1u);
            float sign = e->wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -1.0f : 1.0f;
            q->event.u.pointer.wheel_x = e->wheel.x * sign;
            q->event.u.pointer.wheel_y = e->wheel.y * sign;
        }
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
}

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
    if (e->type == SDL_EVENT_WINDOW_EXPOSED && e->window.data1 == 1 && p->live_fn != NULL && !p->in_live) {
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

static void lnv_sdl_destroy(LnvPlatform *p)
{
    LnvSdl_ *s = lnv_sdl_(p);
    SDL_Event e;
    int i;
    SDL_RemoveEventWatch(lnv_sdl_watch_, p);
    while (SDL_PollEvent(&e)) {   /* free pending dialog results */
        if (e.type == s->dialog_type) lnv_sdl_dialog_result_(p, &e);
    }
    for (i = 0; i < (int)LNV_CURSOR_COUNT; ++i) {
        if (s->cursors[i] != NULL) SDL_DestroyCursor(s->cursors[i]);
    }
    SDL_Quit();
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

static void lnv_sdl_pump(LnvPlatform *p, int64_t timeout_ns)
{
    SDL_Event e;
    if (timeout_ns != 0 && lnv_platform_queue_empty_(p)) {
        Sint32 ms = -1;
        if (timeout_ns > 0) {
            int64_t m = (timeout_ns + 999999) / 1000000;
            ms = m > INT_MAX ? INT_MAX : (Sint32)m;
        }
        if (SDL_WaitEventTimeout(&e, ms)) lnv_sdl_translate_(p, &e);
    }
    while (SDL_PollEvent(&e)) lnv_sdl_translate_(p, &e);
}

static void lnv_sdl_wake(LnvPlatform *p)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = lnv_sdl_(p)->wake_type;
    (void)SDL_PushEvent(&e);   /* thread-safe */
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

static LRESULT CALLBACK lnv_sdl_win32_subclass_proc_(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                                     UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
    LnvPlatformWindow *w = (LnvPlatformWindow *)dwRefData;
    LnvSdlWindow_ *sw = (w != NULL) ? lnv_sdl_win_(w) : NULL;
    LNV_UNUSED(uIdSubclass);
    /* RFC-0017 §4.1: Windows UIA root provider hook (UiaRootObjectId == -25). */
    if (msg == WM_GETOBJECT && w != NULL && w->a11y_get_object_fn != NULL &&
        (LONG)lParam == (LONG)-25) {
        intptr_t lr = w->a11y_get_object_fn(w->a11y_get_object_user, w->id, (uintptr_t)wParam, (intptr_t)lParam);
        if (lr != 0) return (LRESULT)lr;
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

static LnvResult lnv_sdl_window_create(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    LnvSdlWindow_ *sw;
    SDL_PropertiesID props = 0;
    float f;
    int pw = 0, ph = 0;
    bool want_custom_chrome = (desc->flags & LNV_PLATFORM_WINDOW_CUSTOM_CHROME) != 0;
    if (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) flags |= SDL_WINDOW_RESIZABLE;
    if (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS) flags |= SDL_WINDOW_BORDERLESS;
#if !defined(_WIN32)
    if (want_custom_chrome) flags |= SDL_WINDOW_BORDERLESS;
#endif
#if defined(__APPLE__)
    flags |= SDL_WINDOW_METAL;
#endif
    sw = (LnvSdlWindow_ *)lnv_alloc(p->allocator, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
    if (sw == NULL) return lnv_platform_fail_(p, LNV_ERR_OUT_OF_MEMORY, "lnv_platform_window_create: out of memory");
    memset(sw, 0, sizeof(*sw));
    sw->win = SDL_CreateWindow(w->title, desc->width, desc->height, flags);
    if (sw->win == NULL) {
        lnv_free(p->allocator, sw, sizeof(LnvSdlWindow_), LNV_ALIGNOF(LnvSdlWindow_));
        return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_CreateWindow");
    }
    w->backend = sw;
    f = lnv_sdl_coords_per_dip_(sw->win);
#if defined(_WIN32)
    props = SDL_GetWindowProperties(sw->win);
    w->surface.kind = LNV_NATIVE_SURFACE_WIN32;
    w->surface.window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
    sw->hwnd = (HWND)w->surface.window;
    if (want_custom_chrome && sw->hwnd != NULL &&
        SetWindowSubclass(sw->hwnd, lnv_sdl_win32_subclass_proc_, 1u, (DWORD_PTR)w)) {
        MARGINS margins = {0, 0, 0, 1};
        int want_w = (int)((float)desc->width * f + 0.5f);
        int want_h = (int)((float)desc->height * f + 0.5f);
        sw->win32_subclass = true;
        sw->custom_chrome = true;
        (void)DwmExtendFrameIntoClientArea(sw->hwnd, &margins);
        /* Re-apply exact client dimensions after WM_NCCALCSIZE=0 removes the standard frame. */
        (void)SetWindowPos(sw->hwnd, NULL, 0, 0, want_w, want_h,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    } else if (f != 1.0f) {
        (void)SDL_SetWindowSize(sw->win, (int)((float)desc->width * f + 0.5f), (int)((float)desc->height * f + 0.5f));
    }
#elif defined(__APPLE__)
    LNV_UNUSED(props);
    if (f != 1.0f) (void)SDL_SetWindowSize(sw->win, (int)((float)desc->width * f + 0.5f), (int)((float)desc->height * f + 0.5f));
    if (want_custom_chrome) {
        if (SDL_SetWindowHitTest(sw->win, lnv_sdl_hit_test_, w)) {
            sw->custom_chrome = true;
        } else if (!(desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS)) {
            (void)SDL_SetWindowBordered(sw->win, true);
        }
    }
    sw->metal_view = SDL_Metal_CreateView(sw->win);
    w->surface.kind = LNV_NATIVE_SURFACE_COCOA;
    w->surface.window = sw->metal_view;
    w->surface.layer = sw->metal_view != NULL ? SDL_Metal_GetLayer(sw->metal_view) : NULL;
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
    }
#endif
    if (desc->flags & LNV_PLATFORM_WINDOW_FULLSCREEN) (void)SDL_SetWindowFullscreen(sw->win, true);
    if (!(desc->flags & LNV_PLATFORM_WINDOW_HIDDEN)) (void)SDL_ShowWindow(sw->win);
    /* Initial state; later changes arrive as RESIZED / SCALE_CHANGED events. */
    {
        int cw = 0, ch = 0;
        (void)SDL_GetWindowSize(sw->win, &cw, &ch);
        (void)SDL_GetWindowSizeInPixels(sw->win, &pw, &ph);
        f = lnv_sdl_coords_per_dip_(sw->win);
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
    }
    return LNV_OK;
}

static void lnv_sdl_window_destroy(LnvPlatform *p, LnvPlatformWindow *w)
{
    LnvSdlWindow_ *sw = lnv_sdl_win_(w);
    if (sw == NULL) return;
#if defined(_WIN32)
    if (sw->win32_subclass && sw->hwnd != NULL) {
        (void)RemoveWindowSubclass(sw->hwnd, lnv_sdl_win32_subclass_proc_, 1u);
        sw->win32_subclass = false;
    }
#endif
#if defined(__APPLE__)
    if (sw->metal_view != NULL) SDL_Metal_DestroyView(sw->metal_view);
#endif
    SDL_DestroyWindow(sw->win);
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
    if (sw->win32_subclass && sw->hwnd != NULL &&
        !(SDL_GetWindowFlags(win) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED))) {
        int pw = (int)((float)width * f + 0.5f);
        int ph = (int)((float)height * f + 0.5f);
        if (!SetWindowPos(sw->hwnd, NULL, 0, 0, pw, ph, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
            return lnv_platform_fail_(p, LNV_ERR_IO, "lnv_platform_window_set_size: SetWindowPos failed");
        }
        return LNV_OK;
    }
#endif
    if (!SDL_SetWindowSize(win, (int)((float)width * f + 0.5f), (int)((float)height * f + 0.5f))) {
        return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetWindowSize");
    }
    return LNV_OK;
}

static LnvResult lnv_sdl_show(LnvPlatform *p, LnvPlatformWindow *w, bool show)
{
    bool ok = show ? SDL_ShowWindow(lnv_sdl_win_(w)->win) : SDL_HideWindow(lnv_sdl_win_(w)->win);
    return ok ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, show ? "SDL_ShowWindow" : "SDL_HideWindow");
}

static LnvResult lnv_sdl_set_fullscreen(LnvPlatform *p, LnvPlatformWindow *w, bool fullscreen)
{
    return SDL_SetWindowFullscreen(lnv_sdl_win_(w)->win, fullscreen) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetWindowFullscreen");
}

static LnvResult lnv_sdl_set_text_input(LnvPlatform *p, LnvPlatformWindow *w, bool enabled, LnvRect caret)
{
    SDL_Window *win = lnv_sdl_win_(w)->win;
    if (enabled) {
        float f = lnv_sdl_coords_per_dip_(win);
        SDL_Rect r;
        r.x = (int)(caret.x * f);
        r.y = (int)(caret.y * f);
        r.w = (int)(caret.w * f + 0.5f);
        r.h = (int)(caret.h * f + 0.5f);
        /*
         * `caret` is the caret rectangle itself (full line height), not a wider text-box rect.
         * Passing cursor=0 anchors the OS candidate window at r.x (caret.x) and uses r as the
         * exclusion area so the candidate window sits below the line without covering composition.
         */
        if (!SDL_SetTextInputArea(win, &r, 0)) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetTextInputArea");
        if (!SDL_StartTextInput(win)) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_StartTextInput");
        return LNV_OK;
    }
    return SDL_StopTextInput(win) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_StopTextInput");
}

static LnvResult lnv_sdl_set_cursor(LnvPlatform *p, LnvPlatformWindow *w, LnvSystemCursor cursor)
{
    static const SDL_SystemCursor map[LNV_CURSOR_HIDDEN] = {
        SDL_SYSTEM_CURSOR_DEFAULT, SDL_SYSTEM_CURSOR_TEXT, SDL_SYSTEM_CURSOR_WAIT, SDL_SYSTEM_CURSOR_CROSSHAIR,
        SDL_SYSTEM_CURSOR_PROGRESS, SDL_SYSTEM_CURSOR_NWSE_RESIZE, SDL_SYSTEM_CURSOR_NESW_RESIZE, SDL_SYSTEM_CURSOR_EW_RESIZE,
        SDL_SYSTEM_CURSOR_NS_RESIZE, SDL_SYSTEM_CURSOR_MOVE, SDL_SYSTEM_CURSOR_NOT_ALLOWED, SDL_SYSTEM_CURSOR_POINTER};
    LnvSdl_ *s = lnv_sdl_(p);
    w->cursor = cursor;
    if (SDL_GetMouseFocus() != lnv_sdl_win_(w)->win) return LNV_OK;   /* applied when the pointer enters */
    if (cursor == LNV_CURSOR_HIDDEN) return SDL_HideCursor() ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_HideCursor");
    if (s->cursors[cursor] == NULL) {
        s->cursors[cursor] = SDL_CreateSystemCursor(map[cursor]);
        if (s->cursors[cursor] == NULL) return lnv_sdl_fail_(p, LNV_ERR_UNSUPPORTED, "SDL_CreateSystemCursor");
    }
    if (!SDL_SetCursor(s->cursors[cursor])) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetCursor");
    return SDL_ShowCursor() ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_ShowCursor");
}

static LnvResult lnv_sdl_clipboard_set(LnvPlatform *p, const char *utf8)
{
    return SDL_SetClipboardText(utf8) ? LNV_OK : lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_SetClipboardText");
}

static LnvResult lnv_sdl_clipboard_get(LnvPlatform *p, LnvStrBuf *out)
{
    char *text = SDL_GetClipboardText();
    LnvResult r;
    if (text == NULL) return lnv_sdl_fail_(p, LNV_ERR_IO, "SDL_GetClipboardText");
    r = lnv_strbuf_append_cstr(out, text);
    SDL_free(text);
    if (r != LNV_OK) return lnv_platform_fail_(p, r, "lnv_platform_clipboard_get_text: out of memory");
    return LNV_OK;
}

/* Runs on whatever thread SDL chooses: pack the result and post it. */
static void SDLCALL lnv_sdl_dialog_callback_(void *userdata, const char *const *filelist, int filter)
{
    LnvSdlDialog_ *req = (LnvSdlDialog_ *)userdata;
    LnvSdlDialogResult_ *res;
    size_t total = 0;
    int i, count = 0;
    SDL_Event e;
    if (filelist != NULL) {
        for (i = 0; filelist[i] != NULL; ++i) total += strlen(filelist[i]) + 1u;
        count = i;
    }
    res = (LnvSdlDialogResult_ *)SDL_malloc(sizeof(LnvSdlDialogResult_) + total);
    if (res == NULL) return;   /* the request leaks; nothing else can be done here */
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
    SDL_zero(e);
    e.user.type = req->event_type;
    e.user.data1 = res;
    if (!SDL_PushEvent(&e)) {
        SDL_free(req->strings);
        SDL_free(req);
        SDL_free(res);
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
    w->hit_test_fn = fn;
    w->hit_test_user = user;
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
};

LnvResult lnv_platform_sdl3_init_(LnvPlatform *p, const LnvPlatformDesc *desc)
{
    LnvSdl_ *s;
    uint32_t expected = 0;
    Uint32 first;
    if (!lnv_atomic_cas_u32(&lnv_sdl_in_use_, &expected, 1u, LNV_ORDER_ACQ_REL)) {
        return lnv_platform_fail_(p, LNV_ERR_BUSY, "lnv_platform_create: an SDL3 platform already exists in this process");
    }
    if (desc->app_name != NULL) (void)SDL_SetAppMetadata(desc->app_name, NULL, NULL);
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
    s->wake_type = first;
    s->dialog_type = first + 1u;
    s->clock_offset = lnv_time_now_ns() - (int64_t)SDL_GetTicksNS();
    s->pen_pressure = 1.0f;
    p->be = &lnv_sdl_iface_;
    p->be_state = s;
    if (!SDL_AddEventWatch(lnv_sdl_watch_, p)) {
        LnvResult r = lnv_sdl_fail_(p, LNV_ERR_OUT_OF_MEMORY, "SDL_AddEventWatch");
        lnv_sdl_destroy(p);
        return r;
    }
    return LNV_OK;
}
