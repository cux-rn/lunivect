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

#include <SDL3/SDL.h>

#include <limits.h>
#include <string.h>

/* One SDL platform per process: SDL keeps process-wide state. */
static LnvAtomicU32 lnv_sdl_in_use_;

typedef struct LnvSdlWindow_ {
    SDL_Window *win;
    SDL_MetalView metal_view;          /* macOS */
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

static LnvResult lnv_sdl_window_create(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    SDL_WindowFlags flags = SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    LnvSdlWindow_ *sw;
    SDL_PropertiesID props = 0;
    float f;
    int pw = 0, ph = 0;
    if (desc->flags & LNV_PLATFORM_WINDOW_RESIZABLE) flags |= SDL_WINDOW_RESIZABLE;
    if (desc->flags & LNV_PLATFORM_WINDOW_BORDERLESS) flags |= SDL_WINDOW_BORDERLESS;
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
    /* The window was created with the size in window coordinates; make it the size in DIP. */
    f = lnv_sdl_coords_per_dip_(sw->win);
    if (f != 1.0f) (void)SDL_SetWindowSize(sw->win, (int)((float)desc->width * f + 0.5f), (int)((float)desc->height * f + 0.5f));
#if defined(_WIN32)
    props = SDL_GetWindowProperties(sw->win);
    w->surface.kind = LNV_NATIVE_SURFACE_WIN32;
    w->surface.window = SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WIN32_HWND_POINTER, NULL);
#elif defined(__APPLE__)
    LNV_UNUSED(props);
    sw->metal_view = SDL_Metal_CreateView(sw->win);
    w->surface.kind = LNV_NATIVE_SURFACE_COCOA;
    w->surface.window = sw->metal_view;
    w->surface.layer = sw->metal_view != NULL ? SDL_Metal_GetLayer(sw->metal_view) : NULL;
#else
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
    SDL_Window *win = lnv_sdl_win_(w)->win;
    float f = lnv_sdl_coords_per_dip_(win);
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
