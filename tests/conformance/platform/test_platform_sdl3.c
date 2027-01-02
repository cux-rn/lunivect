/*
 * SPDX-License-Identifier: MIT
 * Platform conformance (T1-PLAT-02) on the SDL3 backend: windows created and destroyed 1000 times
 * without leaks, DPI and size queries, scripted event sequences injected with SDL_PushEvent
 * (keyboard, text, composition, pointer, wheel, drop) and their translation, clipboard round trip,
 * waking, and a GPU swapchain on the platform window's native surface (D3D11 on Windows, Vulkan on
 * X11 and Wayland).
 * Needs a display: CI runs it on Windows and on Linux under Xvfb (X11) and weston (Wayland).
 * LNV_TEST_PLATFORM_OPTIONAL=1 turns "no display" into a printed SKIP instead of a failure.
 * LNV_TEST_PLATFORM_NO_CLIPBOARD=1 skips the clipboard round trip, for compositors without a seat
 * (weston's headless backend in CI): Wayland ties the clipboard to a seat's data device.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "lunivect/media_controls.h"
#include "clip_formats.h"
#include "platform_internal.h"
#if defined(LNV_TEST_PLATFORM_GPU)
#  include "lunivect/gpu.h"
#endif

#include <SDL3/SDL.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  include <dwmapi.h>
#  if defined(LNV_TEST_PLATFORM_GPU)
#    define LNV_WIN32_OVERLAY_WANT_LOOKUP_ 1
#    include "../../../src/core/win32_overlay_bridge.h"
#    include "../../../src/gpu/common/dcomp_win32.h"
#  endif
#  ifndef WM_DWMCOLORIZATIONCOLORCHANGED
#    define WM_DWMCOLORIZATIONCOLORCHANGED 0x0320u
#  endif
#  include <wchar.h>
#elif defined(__APPLE__)
#  include <TargetConditionals.h>
#  include <objc/message.h>
#  include <objc/runtime.h>
#elif defined(__linux__)
#  include <dlfcn.h>
#  if !defined(__ANDROID__)
#    include "x11_internal.h"
#    include <errno.h>
#    include <fcntl.h>
#    include <poll.h>
#    include <signal.h>
#    include <sys/stat.h>
#    include <sys/wait.h>
#    include <unistd.h>
#  endif
#endif

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct SdlFx {
    LnvContext *ctx;
    LnvPlatform *p;
} SdlFx;

#if defined(_WIN32)
#  ifndef COBJMACROS
#    define COBJMACROS
#  endif
#  include <ole2.h>
#  include <shlobj.h>
#endif

static bool env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] == '1';
}

/* false with a SKIP message when there is no display and LNV_TEST_PLATFORM_OPTIONAL=1. */
static bool sfx_init(SdlFx *f, bool *skipped)
{
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvResult r;
    *skipped = false;
    memset(f, 0, sizeof(*f));
    if (lnv_context_create(NULL, &f->ctx) != LNV_OK) return false;
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect platform conformance";
    r = lnv_platform_create(f->ctx, &pd, &f->p);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        *skipped = true;
        return false;
    }
    if (r != LNV_OK) printf("  platform: %s\n", lnv_context_last_error(f->ctx));
    return r == LNV_OK;
}

static void sfx_destroy(SdlFx *f)
{
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
}

#define SFX_INIT(f)                                                                         \
    do {                                                                                    \
        bool skipped_;                                                                      \
        if (!sfx_init((f), &skipped_)) {                                                    \
            if (!skipped_) lnv_test_failf(__FILE__, __LINE__, "no SDL3 platform (see above)"); \
            return;                                                                         \
        }                                                                                   \
    } while (0)

/* The desktop learns name and identifier from SDL. */
static void test_app_id_sdl3(void)
{
    static const struct { const char *name, *id; } cases[] = {{NULL, "org.example.lnv-test"}, {"Name", "org.example.other"}, {"Name", NULL}, {NULL, NULL}};
    LnvContext *ctx = NULL;
    size_t i;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    for (i = 0u; i < LNV_ARRAY_COUNT(cases); ++i) {
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatform *p = NULL;
        const char *name, *id;
        pd.backend = LNV_PLATFORM_BACKEND_SDL3;
        pd.app_name = cases[i].name;
        pd.app_id = cases[i].id;
        if (lnv_platform_create(ctx, &pd, &p) != LNV_OK) {
            if (!env_on("LNV_TEST_PLATFORM_OPTIONAL")) lnv_test_failf(__FILE__, __LINE__, "no SDL3 platform: %s", lnv_context_last_error(ctx));
            break;
        }
        name = SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_NAME_STRING);
        id = SDL_GetAppMetadataProperty(SDL_PROP_APP_METADATA_IDENTIFIER_STRING);
        if (cases[i].name != NULL) LNV_CHECK(name != NULL && strcmp(name, cases[i].name) == 0);
        LNV_CHECK(cases[i].id == NULL ? id == NULL : id != NULL && strcmp(id, cases[i].id) == 0);
        lnv_platform_destroy(p);
    }
    lnv_context_destroy(ctx);
}

static LnvPlatformWindow *mk_window(SdlFx *f, int32_t w, int32_t h, LnvPlatformWindowFlags flags)
{
    LnvPlatformWindowDesc d;
    LnvPlatformWindow *win = NULL;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.title = "Lunivect conformance";
    d.width = w;
    d.height = h;
    d.flags = flags;
    if (lnv_platform_window_create(f->p, &d, &win) != LNV_OK) printf("  window: %s\n", lnv_context_last_error(f->ctx));
    return win;
}

/* The SDL window behind our only window (the test pushes SDL events for it). */
static SDL_WindowID only_sdl_window(void)
{
    int n = 0;
    SDL_Window **list = SDL_GetWindows(&n);
    SDL_WindowID id = (list != NULL && n == 1) ? SDL_GetWindowID(list[0]) : 0;
    SDL_free(list);
    return id;
}

/* Drain events until one of `type` arrives or `timeout_ms` passes. */
static bool wait_for(SdlFx *f, LnvEventType type, int timeout_ms, LnvEvent *out)
{
    int64_t deadline = lnv_time_now_ns() + (int64_t)timeout_ms * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < deadline) {
        if (lnv_platform_wait_event(f->p, 10 * LNV_NS_PER_MS, out) && out->type == type) return true;
    }
    return false;
}

static void drain(SdlFx *f)
{
    LnvEvent e;
    while (lnv_platform_poll_event(f->p, &e)) {
    }
}

static void test_caps_and_displays(void)
{
    SdlFx f;
    LnvPlatformCaps caps;
    LnvDisplayInfo info;
    uint32_t n, i;
    SFX_INIT(&f);
    lnv_platform_caps(f.p, &caps);
    printf("  backend %s, video driver %s\n", caps.backend_name, caps.video_driver);
    LNV_CHECK(caps.backend == LNV_PLATFORM_BACKEND_SDL3 && strcmp(caps.backend_name, "sdl3") == 0);
    LNV_CHECK(caps.windows && caps.clipboard && caps.text_input && caps.event_time == LNV_EVENT_TIME_RECEIVED);
    LNV_CHECK(caps.video_driver[0] != '\0');
    n = lnv_platform_display_count(f.p);
    LNV_CHECK(n >= 1);
    for (i = 0; i < n; ++i) {
        LNV_CHECK_OK(lnv_platform_display_info(f.p, i, &info));
        printf("  display %u '%s': %.0fx%.0f DIP at %.2fx, %.1f Hz\n", (unsigned)i, info.name, info.bounds.w, info.bounds.h,
               info.content_scale, info.refresh_rate);
        LNV_CHECK(info.bounds.w > 0 && info.bounds.h > 0 && info.content_scale > 0.0f);
    }
    LNV_CHECK_EQ_INT(lnv_platform_display_info(f.p, n, &info), LNV_ERR_INVALID_ARGUMENT);
    {
        LnvSystemTheme t = lnv_platform_system_theme(f.p);
        LNV_CHECK(t == LNV_THEME_UNKNOWN || t == LNV_THEME_LIGHT || t == LNV_THEME_DARK);
    }
    {   /* only one SDL platform per process */
        LnvPlatform *second = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        pd.backend = LNV_PLATFORM_BACKEND_SDL3;
        LNV_CHECK_EQ_INT(lnv_platform_create(f.ctx, &pd, &second), LNV_ERR_BUSY);
    }
    sfx_destroy(&f);
}

static void test_window_lifecycle_1000(void)
{
    SdlFx f;
    uint64_t live_before;
    int i, n = 0;
    SFX_INIT(&f);
    live_before = lnv_context_live_objects(f.ctx);
    for (i = 0; i < 1000; ++i) {
        LnvPlatformWindow *w = mk_window(&f, 64, 48, LNV_PLATFORM_WINDOW_HIDDEN);
        if (w == NULL) {
            lnv_test_failf(__FILE__, __LINE__, "window %d could not be created", i);
            break;
        }
        lnv_platform_window_destroy(w);
        if ((i & 63) == 0) drain(&f);
    }
    drain(&f);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f.ctx), live_before);
    SDL_free(SDL_GetWindows(&n));
    LNV_CHECK_EQ_INT(n, 0);   /* SDL has no window left either */
    sfx_destroy(&f);
}

static void test_window_size_and_scale(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LnvNativeSurface s;
    LnvPlatformCaps caps;
    LnvEvent e;
    int32_t dw = 0, dh = 0, pw = 0, ph = 0;
    float scale;
    SFX_INIT(&f);
    lnv_platform_caps(f.p, &caps);
    w = mk_window(&f, 320, 200, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
    lnv_platform_window_size(w, &dw, &dh);
    lnv_platform_window_pixel_size(w, &pw, &ph);
    scale = lnv_platform_window_content_scale(w);
    printf("  window %dx%d DIP, %dx%d px, scale %.2f\n", (int)dw, (int)dh, (int)pw, (int)ph, scale);
    LNV_CHECK(dw == 320 && dh == 200);
    LNV_CHECK(scale > 0.0f);
    LNV_CHECK(pw > 0 && ph > 0 && abs(pw - (int32_t)((float)dw * scale + 0.5f)) <= 1);
    LNV_CHECK_OK(lnv_platform_window_native_surface(w, &s));
#if defined(_WIN32)
    LNV_CHECK(s.kind == LNV_NATIVE_SURFACE_WIN32 && s.window != NULL);
#else
    if (strcmp(caps.video_driver, "x11") == 0) LNV_CHECK(s.kind == LNV_NATIVE_SURFACE_XLIB && s.window_id != 0);
    if (strcmp(caps.video_driver, "wayland") == 0) LNV_CHECK(s.kind == LNV_NATIVE_SURFACE_WAYLAND && s.window != NULL);
#endif
    LNV_CHECK_OK(lnv_platform_window_set_title(w, "renamed \xE2\x9C\x93"));
    LNV_CHECK_OK(lnv_platform_window_set_size(w, 400, 300));
    if (wait_for(&f, LNV_EVENT_WINDOW_RESIZED, 2000, &e)) {
        lnv_platform_window_size(w, &dw, &dh);
        LNV_CHECK(e.window_id == lnv_platform_window_id(w));
        LNV_CHECK(dw == 400 && dh == 300);
    } else {
        lnv_test_failf(__FILE__, __LINE__, "no WINDOW_RESIZED after lnv_platform_window_set_size");
    }
    LNV_CHECK_OK(lnv_platform_window_set_cursor(w, LNV_CURSOR_POINTER));
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(10, 10, 2, 18)));
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, false, lnv_rect(0, 0, 0, 0)));
    LNV_CHECK_OK(lnv_platform_window_hide(w));
    LNV_CHECK_OK(lnv_platform_window_show(w));
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

#if defined(_WIN32)
static intptr_t no_a11y_object(void *user, uint32_t window_id, uintptr_t wparam, intptr_t lparam)
{
    (void)user;
    (void)window_id;
    (void)wparam;
    (void)lparam;
    return 0;
}
#endif

/* T5-QA-01 (Gemini [06] backend_sdl3.c:876-885): lnv_sdl_set_size took the SetWindowPos path (which
 * sets the outer size) whenever the window was subclassed. The UIA hook (App installs it on every
 * window) subclasses ordinary windows too, whose frame then ate into the requested client size. */
static void test_set_size_with_a11y_hook(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LnvEvent e;
    int32_t dw = 0, dh = 0;
    LnvResult r;
    SFX_INIT(&f);
    w = mk_window(&f, 320, 200, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
#if defined(_WIN32)
    r = lnv_platform_window_set_a11y_get_object(w, no_a11y_object, NULL);
    LNV_CHECK_OK(r);
#else
    r = LNV_ERR_UNSUPPORTED;   /* the hook exists only on Windows; the size check still runs */
#endif
    drain(&f);
    LNV_CHECK_OK(lnv_platform_window_set_size(w, 400, 300));
    if (wait_for(&f, LNV_EVENT_WINDOW_RESIZED, 2000, &e)) {
        drain(&f);
        lnv_platform_window_size(w, &dw, &dh);
        LNV_CHECK(dw == 400 && dh == 300);
    } else {
        lnv_test_failf(__FILE__, __LINE__, "no WINDOW_RESIZED after lnv_platform_window_set_size");
    }
    if (r == LNV_OK) (void)lnv_platform_window_set_a11y_get_object(w, NULL, NULL);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

/* Scripted input: SDL events pushed for our window come out translated, in order. */
static void test_event_translation(void)
{
    static const char text[] = "h\xC3\xA9llo \xE4\xB8\x96\xE7\x95\x8C";   /* static: SDL keeps the pointer */
    static const char composing[] = "\xE3\x81\xAB\xE3\x81\xBB\xE3\x82\x93";   /* three characters, 9 bytes */
    static const char path[] = "/tmp/lunivect drop.txt";
    SdlFx f;
    LnvPlatformWindow *w;
    SDL_WindowID sid;
    SDL_Event s;
    LnvEvent e;
    uint32_t id;
    float x = 0;
    SFX_INIT(&f);
    w = mk_window(&f, 300, 200, 0);
    LNV_REQUIRE(w != NULL);
    id = lnv_platform_window_id(w);
    sid = only_sdl_window();
    LNV_REQUIRE(sid != 0);
    drain(&f);
    /* Enable text input on w so RFC-0026 §2.3 session gate accepts TEXT_EDITING / TEXT_INPUT. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(10.0f, 10.0f, 2.0f, 18.0f)));

    SDL_zero(s);
    s.type = SDL_EVENT_KEY_DOWN;
    s.key.windowID = sid;
    s.key.key = SDLK_A;
    s.key.scancode = SDL_SCANCODE_A;
    s.key.mod = SDL_KMOD_LSHIFT | SDL_KMOD_LCTRL;
    s.key.down = true;
    LNV_REQUIRE(SDL_PushEvent(&s));
    s.key.key = SDLK_LEFT;
    s.key.scancode = SDL_SCANCODE_LEFT;
    s.key.mod = 0;
    s.key.repeat = true;
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_EDITING;
    s.edit.windowID = sid;
    s.edit.text = composing;
    s.edit.start = 2;     /* characters */
    s.edit.length = 1;
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_INPUT;
    s.text.windowID = sid;
    s.text.text = text;
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    s.button.windowID = sid;
    s.button.which = 1;
    s.button.button = SDL_BUTTON_RIGHT;
    s.button.down = true;
    s.button.clicks = 2;
    s.button.x = 30.0f;
    s.button.y = 40.0f;
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_MOUSE_WHEEL;
    s.wheel.windowID = sid;
    s.wheel.which = 1;
    s.wheel.y = 1.0f;
    s.wheel.direction = SDL_MOUSEWHEEL_FLIPPED;
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_MOUSE_MOTION;
    s.motion.windowID = sid;
    s.motion.which = SDL_TOUCH_MOUSEID;   /* synthesized from touch: dropped (FINGER events carry touch) */
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_DROP_FILE;
    s.drop.windowID = sid;
    s.drop.data = path;
    s.drop.x = 12.0f;
    LNV_REQUIRE(SDL_PushEvent(&s));
    SDL_zero(s);
    s.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    s.window.windowID = sid;
    LNV_REQUIRE(SDL_PushEvent(&s));

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_KEY_DOWN, 1000, &e));
    LNV_CHECK(e.window_id == id && e.u.key.key == 'a' && e.u.key.scancode == LNV_SCANCODE_A);
    LNV_CHECK(e.u.key.mods == (LNV_MOD_SHIFT | LNV_MOD_CTRL) && !e.u.key.repeat);
    LNV_CHECK(e.timestamp_ns > 0 && e.timestamp_ns <= lnv_time_now_ns());
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_KEY_DOWN, 1000, &e));
    LNV_CHECK(e.u.key.key == LNV_KEY_LEFT && e.u.key.scancode == LNV_SCANCODE_LEFT && e.u.key.repeat);
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_EDITING, 1000, &e));
    LNV_CHECK(strcmp(e.u.editing.text, composing) == 0);
    LNV_CHECK(e.u.editing.cursor == 6 && e.u.editing.selection_length == 3);   /* characters -> bytes */
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_INPUT, 1000, &e));
    LNV_CHECK(strcmp(e.u.text.text, text) == 0);
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_POINTER_DOWN, 1000, &e));
    LNV_CHECK(e.u.pointer.pointer_type == LNV_POINTER_MOUSE && e.u.pointer.button == LNV_BUTTON_RIGHT && e.u.pointer.clicks == 2);
    x = e.u.pointer.x;   /* window coordinates / (coordinates per DIP): at most the raw value */
    LNV_CHECK(x > 0.0f && x <= 30.0f && e.u.pointer.y > 0.0f && e.u.pointer.y <= 40.0f);
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_POINTER_WHEEL, 1000, &e));
    LNV_CHECK(e.u.pointer.wheel_y == 1.0f);    /* FLIPPED tells of a setting; the value has it already (KI-311) */
    LNV_CHECK(e.u.pointer.wheel_unit_dip > 0.0f);
    LNV_CHECK_EQ_INT(e.u.pointer.wheel_flags, 0);
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_DROP_FILE, 1000, &e));
    LNV_CHECK(strcmp(e.u.drop.text, path) == 0 && e.u.drop.x > 0.0f && e.u.drop.x <= 12.0f);
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_WINDOW_CLOSE_REQUESTED, 1000, &e));
    LNV_CHECK(e.window_id == id);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

#if !defined(SDL_PLATFORM_IOS) && !defined(SDL_PLATFORM_ANDROID)
static bool push_pinch_(SDL_EventType type, SDL_WindowID window, float scale)
{
    SDL_Event s;
    SDL_zero(s);
    s.type = type;
    s.pinch.windowID = window;
    s.pinch.scale = scale;
    return SDL_PushEvent(&s);
}

/* RFC-0025 §8.4: a pinch on a touchpad. `scale` is what has changed since the last event, whatever the system says. */
static void test_pinch_on_a_touchpad(void)
{
#  if defined(__APPLE__)
    static const float said[2] = {1.5f, 2.0f};
#  else
    static const float said[2] = {1.5f, 3.0f}; /* since the start */
#  endif
    SdlFx f;
    LnvPlatformWindow *w;
    SDL_WindowID sid;
    LnvEvent e;
    uint32_t id, i;
    SFX_INIT(&f);
    w = mk_window(&f, 300, 200, 0);
    LNV_REQUIRE(w != NULL);
    id = lnv_platform_window_id(w);
    sid = only_sdl_window();
    LNV_REQUIRE(sid != 0);
    drain(&f);
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_UPDATE, sid, 7.0f)); /* there is none: nothing comes of it */
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_END, sid, 7.0f));
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_BEGIN, sid, 1.0f));
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_UPDATE, 0u, said[0])); /* it stays with the window in which it has begun */
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_UPDATE, sid, said[1]));
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_END, sid, said[1]));
    for (i = 0u; i < 4u; ++i) {
        static const float by[4] = {1.0f, 1.5f, 2.0f, 1.0f};
        LNV_REQUIRE(wait_for(&f, LNV_EVENT_GESTURE_PINCH, 1000, &e));
        LNV_CHECK(e.window_id == id && e.timestamp_ns > 0 && e.timestamp_ns <= lnv_time_now_ns());
        LNV_CHECK_EQ_U64(e.u.gesture.phase, i == 0u ? LNV_GESTURE_BEGIN : i == 3u ? LNV_GESTURE_END : LNV_GESTURE_UPDATE);
        LNV_CHECK_NEAR(e.u.gesture.scale, by[i], 1e-6f);
        LNV_CHECK_EQ_U64(e.u.gesture.finger_count, 2u);
        LNV_CHECK(isfinite(e.u.gesture.center_x) && isfinite(e.u.gesture.center_y));
    }
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_BEGIN, sid, 1.0f)); /* the window goes away in the middle of it */
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_GESTURE_PINCH, 1000, &e));
    lnv_platform_window_destroy(w);
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_UPDATE, sid, 2.0f));
    LNV_REQUIRE(push_pinch_(SDL_EVENT_PINCH_END, sid, 2.0f));
    LNV_CHECK(!wait_for(&f, LNV_EVENT_GESTURE_PINCH, 50, &e));
    sfx_destroy(&f);
}
#endif

#if defined(_WIN32)
/* Spawn sibling lnv_win32_clip_iso_helper.exe (which creates a private Window Station) and verify
 * our interactive WinSta0 clipboard sequence number never changes (KI-404). */
static void run_win32_clip_iso_suite_(const wchar_t *mode_arg)
{
    wchar_t self_path[MAX_PATH];
    wchar_t helper_path[MAX_PATH];
    wchar_t cmdline[MAX_PATH + 64];
    wchar_t *slash;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD seq_before, seq_after, wait_rc, exit_code = 1u;

    LNV_REQUIRE(GetModuleFileNameW(NULL, self_path, MAX_PATH) != 0u);
    wcscpy(helper_path, self_path);
    slash = wcsrchr(helper_path, L'\\');
    if (slash == NULL) slash = wcsrchr(helper_path, L'/');
    LNV_REQUIRE(slash != NULL);
    wcscpy(slash + 1, L"lnv_win32_clip_iso_helper.exe");
    swprintf(cmdline, MAX_PATH + 64u, L"\"%ls\" %ls", helper_path, mode_arg);

    seq_before = GetClipboardSequenceNumber();
    memset(&si, 0, sizeof(si));
    si.cb = (DWORD)sizeof(si);
    memset(&pi, 0, sizeof(pi));
    LNV_REQUIRE(CreateProcessW(helper_path, cmdline, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi) != 0);
    wait_rc = WaitForSingleObject(pi.hProcess, 120000u);
    if (wait_rc != WAIT_OBJECT_0) (void)TerminateProcess(pi.hProcess, 96u);
    LNV_REQUIRE(wait_rc == WAIT_OBJECT_0);
    LNV_REQUIRE(GetExitCodeProcess(pi.hProcess, &exit_code) != 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    seq_after = GetClipboardSequenceNumber();

    LNV_CHECK_EQ_U64(exit_code, 0u);
    LNV_CHECK_EQ_U64(seq_before, seq_after);
}
#endif

static void test_clipboard_roundtrip(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-text");
#else
    static const char text[] = "Lunivect \xE2\x9C\x93 \xE5\x89\xAA\xE8\xB4\xB4\xE6\x9D\xBF";
    const char *ci_env = getenv("CI");
    SdlFx f;
    LnvPlatformWindow *w;
    LnvStrBuf sb;
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1 (no seat, so no clipboard)\n");
        return;
    }
    if (ci_env == NULL || ci_env[0] == '\0') {
        printf("  SKIP: non-Windows clipboard test requires CI=1 to avoid modifying developer clipboard\n");
        return;
    }
    SFX_INIT(&f);
    w = mk_window(&f, 100, 100, 0);   /* some systems want a window for the clipboard */
    LNV_REQUIRE(w != NULL);
    drain(&f);
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(f.p, text));
    lnv_strbuf_init(&sb, NULL);
    LNV_CHECK_OK(lnv_platform_clipboard_get_text(f.p, &sb));
    if (strcmp(lnv_strbuf_cstr(&sb), text) != 0) {
        lnv_test_failf(__FILE__, __LINE__, "clipboard returned '%s'", lnv_strbuf_cstr(&sb));
    }
    lnv_strbuf_destroy(&sb);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
#endif
}

typedef struct Waker {
    LnvPlatform *p;
} Waker;

static void wake_after(void *user)
{
    lnv_sleep_ns(50 * LNV_NS_PER_MS);
    lnv_platform_wake(((Waker *)user)->p);
}

static void test_wait_and_wake(void)
{
    SdlFx f;
    LnvEvent e;
    LnvThread *t = NULL;
    Waker wk;
    int64_t t0, dt;
    SFX_INIT(&f);
    drain(&f);
    t0 = lnv_time_now_ns();
    while (lnv_platform_wait_event(f.p, 30 * LNV_NS_PER_MS, &e)) {   /* start-up events, then the timeout */
    }
    dt = lnv_time_now_ns() - t0;
    LNV_CHECK(dt >= 25 * LNV_NS_PER_MS);
    wk.p = f.p;
    LNV_REQUIRE(lnv_thread_create(NULL, wake_after, &wk, "waker", &t) == LNV_OK);
    t0 = lnv_time_now_ns();
    while (lnv_platform_wait_event(f.p, -1, &e)) {   /* returns false at the wake */
    }
    dt = lnv_time_now_ns() - t0;
    LNV_CHECK(dt < 5000 * LNV_NS_PER_MS);
    lnv_thread_join(t);
    {   /* posted user events come back */
        LnvEvent u;
        memset(&u, 0, sizeof(u));
        u.type = LNV_EVENT_USER + 1;
        u.u.user.code = 9;
        LNV_CHECK_OK(lnv_platform_push_event(f.p, &u));
        LNV_CHECK(lnv_platform_poll_event(f.p, &e) && e.type == LNV_EVENT_USER + 1 && e.u.user.code == 9);
    }
    sfx_destroy(&f);
}

static void test_file_dialog_args(void)
{
    SdlFx f;
    LnvFileDialogDesc d;
    LnvFileDialogFilter filter = {"Images", NULL};
    SFX_INIT(&f);
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.kind = 3;
    LNV_CHECK_EQ_INT(lnv_platform_show_file_dialog(f.p, &d), LNV_ERR_INVALID_ARGUMENT);
    d.kind = LNV_FILE_DIALOG_OPEN;
    d.filters = &filter;
    d.filter_count = 1;
    LNV_CHECK_EQ_INT(lnv_platform_show_file_dialog(f.p, &d), LNV_ERR_INVALID_ARGUMENT);   /* pattern missing */
    sfx_destroy(&f);
}

#if defined(LNV_TEST_PLATFORM_GPU)
/* The window's native surface works for a GPU swapchain: D3D11 on Windows, Vulkan elsewhere
 * (X11 and Wayland surfaces, KNOWN_ISSUES KI-021). Software rasterizers, as in CI. */
static void test_gpu_swapchain_on_window(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LnvGpuDeviceDesc dd = lnv_gpu_device_desc_default();
    LnvGpuDevice *dev = NULL;
    LnvGpuSwapchainDesc sd;
    LnvGpuSwapchain *sc = NULL;
    LnvGpuCaps caps;
    int frame;
    SFX_INIT(&f);
    w = mk_window(&f, 160, 120, 0);
    LNV_REQUIRE(w != NULL);
#if defined(_WIN32)
    dd.backend = LNV_GPU_BACKEND_D3D11;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#elif defined(__APPLE__)
    dd.backend = LNV_GPU_BACKEND_METAL;
    dd.flags = LNV_GPU_DEVICE_DEBUG;
#else
    dd.backend = LNV_GPU_BACKEND_VULKAN;
    dd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    if (lnv_gpu_device_create(f.ctx, &dd, &dev) != LNV_OK) {
        if (env_on("LNV_TEST_VK_OPTIONAL")) {
            printf("  SKIP GPU part: %s\n", lnv_context_last_error(f.ctx));
            lnv_platform_window_destroy(w);
            sfx_destroy(&f);
            return;
        }
        lnv_test_failf(__FILE__, __LINE__, "device: %s", lnv_context_last_error(f.ctx));
        lnv_platform_window_destroy(w);
        sfx_destroy(&f);
        return;
    }
    caps = lnv_gpu_caps_init();
    LNV_REQUIRE(lnv_gpu_device_caps(dev, &caps) == LNV_OK);
    memset(&sd, 0, sizeof(sd));
    sd.size = (uint32_t)sizeof(sd);
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &sd.surface) == LNV_OK);
    {
        int32_t pw = 0, ph = 0;
        lnv_platform_window_pixel_size(w, &pw, &ph);
        sd.width = (uint32_t)pw;
        sd.height = (uint32_t)ph;
    }
    sd.debug_name = "platform window";
    if (lnv_gpu_swapchain_create(dev, &sd, &sc) != LNV_OK) {
        lnv_test_failf(__FILE__, __LINE__, "swapchain on a %s surface (%s): %s", lnv_native_surface_kind_name(sd.surface.kind),
                       caps.device_name, lnv_context_last_error(f.ctx));
    } else {
        for (frame = 0; frame < 3; ++frame) {
            LnvGpuTexture back = {0};
            LnvGpuCommandBuffer *cmd = NULL;
            LnvGpuColorAttachment att;
            LnvGpuRenderPassDesc rp;
            LnvEvent e;
            while (lnv_platform_poll_event(f.p, &e)) {
            }
            LNV_REQUIRE(lnv_gpu_begin_frame(dev, NULL) == LNV_OK);
            if (lnv_gpu_swapchain_acquire(sc, &back) == LNV_OK) {
                LNV_CHECK_OK(lnv_gpu_acquire_command_buffer(dev, &cmd));
                memset(&att, 0, sizeof(att));
                att.texture = back;
                att.clear[1] = 0.5f;
                att.clear[3] = 1.0f;
                rp = lnv_gpu_render_pass_desc_default();
                rp.color = &att;
                rp.color_count = 1;
                lnv_gpu_cmd_begin_render_pass(cmd, &rp);
                lnv_gpu_cmd_end_render_pass(cmd);
                LNV_CHECK_OK(lnv_gpu_submit(dev, cmd));
                LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
            }
            LNV_CHECK_OK(lnv_gpu_end_frame(dev));
        }
        printf("  presented 3 frames on a %s surface with %s\n", lnv_native_surface_kind_name(sd.surface.kind), caps.device_name);
        LNV_CHECK_OK(lnv_gpu_wait_idle(dev));
        lnv_gpu_swapchain_destroy(sc);
    }
    lnv_gpu_device_destroy(dev);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}
#endif

typedef struct LiveFx {
    uint32_t calls;
    uint32_t window_id;
    int32_t width, height;     /* the last RESIZED event polled inside the callback */
    uint32_t woken;            /* wait_event returned an event although none was queued */
    bool blocked;              /* wait_event inside the callback did not return at once */
} LiveFx;

static void live_cb(void *user, LnvPlatform *p, uint32_t window_id)
{
    LiveFx *lf = (LiveFx *)user;
    LnvEvent e;
    int64_t t0;
    lf->calls++;
    lf->window_id = window_id;
    while (lnv_platform_poll_event(p, &e)) {
        if (e.type == LNV_EVENT_WINDOW_RESIZED) {
            lf->width = e.u.window.width;
            lf->height = e.u.window.height;
        }
    }
    t0 = lnv_time_now_ns();
    if (lnv_platform_wait_event(p, -1, &e)) lf->woken++;   /* inside the modal loop: never waits */
    if (lnv_time_now_ns() - t0 > 200 * LNV_NS_PER_MS) lf->blocked = true;
}

/* Live resize: SDL's modal-loop expose (data1 = 1) reaches the callback from SDL_PushEvent's event
 * watch, with the events received so far; the window is hidden so the OS sends no other exposes. */
static void test_live_resize(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LiveFx lf;
    SDL_Event se;
    LnvEvent e;
    uint32_t exposes = 0;
    SFX_INIT(&f);
    w = mk_window(&f, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);
    drain(&f);
    memset(&lf, 0, sizeof(lf));
    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f.p, live_cb, &lf));
    LNV_CHECK_OK(lnv_platform_window_set_size(w, 260, 180));
    memset(&se, 0, sizeof(se));
    se.type = SDL_EVENT_WINDOW_EXPOSED;
    se.window.windowID = only_sdl_window();
    se.window.data1 = 1;
    LNV_CHECK(SDL_PushEvent(&se));   /* the watch runs the callback before SDL_PushEvent returns */
    LNV_CHECK_EQ_U64(lf.calls, 1);
    LNV_CHECK_EQ_U64(lf.window_id, lnv_platform_window_id(w));
    LNV_CHECK_EQ_U64(lf.woken, 0);
    LNV_CHECK(!lf.blocked);
#if defined(_WIN32)
    /* Win32 resizes synchronously, so the new size is among the events handed to the callback. */
    if (lf.width != 260 || lf.height != 180) {
        lnv_test_failf(__FILE__, __LINE__, "callback saw %dx%d DIP, expected 260x180", (int)lf.width, (int)lf.height);
    }
#endif
    while (lnv_platform_poll_event(f.p, &e)) {
        if (e.type == LNV_EVENT_WINDOW_EXPOSED) exposes++;
    }
    LNV_CHECK_EQ_U64(exposes, 0);   /* handled by the callback, not queued */

    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f.p, NULL, NULL));
    LNV_CHECK(SDL_PushEvent(&se));   /* without a callback: an ordinary expose */
    LNV_CHECK(wait_for(&f, LNV_EVENT_WINDOW_EXPOSED, 1000, &e));
    LNV_CHECK_EQ_U64(lf.calls, 1);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

/*
 * KI-047: SDL3 must enable inline composition UI ("composition") before SDL_Init so Windows IMM32
 * (and Linux IBus/Fcitx/XIM) delivers LNV_EVENT_TEXT_EDITING instead of a floating OS box.
 * Injected SDL events verify the hint, caret update calls, and composition event translation
 * (start -> update -> convert -> clear); real OS IMEs cannot be tested by injection (KI-025).
 */
/* T5-QA-01 (Gemini [06][28#6] backend_sdl3.c lnv_sdl_pointer_/lnv_sdl_translate_): a pointer event
 * was queued, the result ignored, and then queue[count - 1] patched with the button, clicks and
 * wheel data. When queueing ran out of memory that wrote before an empty queue (count - 1 wraps)
 * or overwrote the previous event. Out of memory must drop the event and nothing else. */
static void test_pointer_event_oom(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd;
    SDL_WindowID sid;
    SDL_Event s;
    LnvEvent e;
    LnvResult r;
    int i, got_down = 0;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    r = lnv_platform_create(ctx, &pd, &p);
    if (r != LNV_OK) {
        if (!(r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL"))) {
            lnv_test_failf(__FILE__, __LINE__, "no SDL3 platform: %s", lnv_context_last_error(ctx));
        }
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "Lunivect OOM";
    wd.width = 200;
    wd.height = 100;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    sid = only_sdl_window();
    LNV_REQUIRE(sid != 0);

    /* Nothing has been queued yet, so the queue has no storage: the first event must allocate. */
    SDL_zero(s);
    s.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    s.button.windowID = sid;
    s.button.which = 1;
    s.button.button = SDL_BUTTON_LEFT;
    s.button.down = true;
    s.button.clicks = 1;
    s.button.x = 10.0f;
    s.button.y = 10.0f;
    LNV_REQUIRE(SDL_PushEvent(&s));
    lnv_tracking_allocator_fail_after(&tr, 0);
    while (lnv_platform_poll_event(p, &e)) {
    }
    lnv_tracking_allocator_fail_after(&tr, -1);

    /* With memory back, a button press arrives intact. */
    s.button.button = SDL_BUTTON_RIGHT;
    s.button.clicks = 2;
    LNV_REQUIRE(SDL_PushEvent(&s));
    for (i = 0; i < 100 && !got_down; ++i) {
        while (lnv_platform_poll_event(p, &e)) {
            if (e.type == LNV_EVENT_POINTER_DOWN) {
                got_down = 1;
                LNV_CHECK_EQ_INT(e.u.pointer.button, LNV_BUTTON_RIGHT);
                LNV_CHECK_EQ_INT(e.u.pointer.clicks, 2);
            }
        }
        if (!got_down) lnv_sleep_ns(LNV_NS_PER_MS);
    }
    LNV_CHECK(got_down);

    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

static void test_ime_composition(void)
{
    static const char comp1[] = "\xE3\x81\xAB\xE3\x81\xBB\xE3\x82\x93\xE3\x81\x94"; /* "にほんご" (4 chars, 12 bytes) */
    static const char comp2[] = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E";             /* "日本語" (3 chars, 9 bytes) */
    SdlFx f;
    LnvPlatformWindow *w;
    SDL_WindowID sid;
    SDL_Event s;
    LnvEvent e;
    uint32_t id;
    const char *hint;
    SFX_INIT(&f);
    hint = SDL_GetHint(SDL_HINT_IME_IMPLEMENTED_UI);
    LNV_CHECK(hint != NULL && strstr(hint, "composition") != NULL);

    w = mk_window(&f, 300, 200, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);
    id = lnv_platform_window_id(w);
    sid = only_sdl_window();
    LNV_REQUIRE(sid != 0);
    drain(&f);

    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(40.0f, 80.0f, 2.0f, 20.0f)));
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(76.0f, 80.0f, 2.0f, 20.0f)));

    /* Initial preedit: caret at end (char 4 -> byte 12), no target selection. */
    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_EDITING;
    s.edit.windowID = sid;
    s.edit.text = comp1;
    s.edit.start = 4;
    s.edit.length = 0;
    LNV_REQUIRE(SDL_PushEvent(&s));

    /* Converted target clause: char 0..3 -> byte 0, selection_length 9. */
    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_EDITING;
    s.edit.windowID = sid;
    s.edit.text = comp2;
    s.edit.start = 0;
    s.edit.length = 3;
    LNV_REQUIRE(SDL_PushEvent(&s));

    /* End/cancel composition: empty preedit string. */
    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_EDITING;
    s.edit.windowID = sid;
    s.edit.text = "";
    s.edit.start = 0;
    s.edit.length = 0;
    LNV_REQUIRE(SDL_PushEvent(&s));

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_EDITING, 1000, &e));
    LNV_CHECK(e.window_id == id && strcmp(e.u.editing.text, comp1) == 0);
    LNV_CHECK_EQ_INT(e.u.editing.cursor, 12);
    LNV_CHECK_EQ_INT(e.u.editing.selection_length, 0);

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_EDITING, 1000, &e));
    LNV_CHECK(e.window_id == id && strcmp(e.u.editing.text, comp2) == 0);
    LNV_CHECK_EQ_INT(e.u.editing.cursor, 0);
    LNV_CHECK_EQ_INT(e.u.editing.selection_length, 9);

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_EDITING, 1000, &e));
    LNV_CHECK(e.window_id == id && strcmp(e.u.editing.text, "") == 0);
    LNV_CHECK_EQ_INT(e.u.editing.cursor, 0);
    LNV_CHECK_EQ_INT(e.u.editing.selection_length, 0);

    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, false, lnv_rect(0, 0, 0, 0)));
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

/*
 * KI-047: a multi-character UTF-8 IME commit must arrive as a single LNV_EVENT_TEXT_INPUT carrying
 * the complete string (not split per character). Real OS IMEs cannot be tested by injection (KI-025).
 */
static void test_ime_multichar_commit(void)
{
    static const char commit_ja[] = "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"; /* "日本語" (3 chars, 9 bytes) */
    static const char commit_zh[] = "\xE4\xBD\xA0\xE5\xA5\xBD";             /* "你好" (2 chars, 6 bytes) */
    SdlFx f;
    LnvPlatformWindow *w;
    SDL_WindowID sid;
    SDL_Event s;
    LnvEvent e;
    uint32_t id;
    uint32_t text_events = 0;
    SFX_INIT(&f);
    w = mk_window(&f, 300, 200, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);
    id = lnv_platform_window_id(w);
    sid = only_sdl_window();
    LNV_REQUIRE(sid != 0);
    drain(&f);

    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(40.0f, 80.0f, 2.0f, 20.0f)));

    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_INPUT;
    s.text.windowID = sid;
    s.text.text = commit_ja;
    LNV_REQUIRE(SDL_PushEvent(&s));

    SDL_zero(s);
    s.type = SDL_EVENT_TEXT_INPUT;
    s.text.windowID = sid;
    s.text.text = commit_zh;
    LNV_REQUIRE(SDL_PushEvent(&s));

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_INPUT, 1000, &e));
    LNV_CHECK(e.window_id == id && strcmp(e.u.text.text, commit_ja) == 0);
    text_events++;

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_INPUT, 1000, &e));
    LNV_CHECK(e.window_id == id && strcmp(e.u.text.text, commit_zh) == 0);
    text_events++;

    while (lnv_platform_poll_event(f.p, &e)) {
        if (e.type == LNV_EVENT_TEXT_INPUT) text_events++;
    }
    LNV_CHECK_EQ_U64(text_events, 2);

    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, false, lnv_rect(0, 0, 0, 0)));
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

typedef struct ChromeHitFx {
    uint32_t expected_window_id;
    float width_dip;
    uint32_t calls;
} ChromeHitFx;

static LnvWindowHit chrome_hit_cb(void *user, uint32_t window_id, float x_dip, float y_dip)
{
    ChromeHitFx *cx = (ChromeHitFx *)user;
    cx->calls++;
    if (window_id != cx->expected_window_id) return LNV_WINDOW_HIT_CLIENT;
    if (y_dip >= 0.0f && y_dip < 36.0f) {
        if (x_dip >= cx->width_dip - 46.0f) return LNV_WINDOW_HIT_CLOSE;
        if (x_dip >= cx->width_dip - 92.0f) return LNV_WINDOW_HIT_MAXIMIZE;
        if (x_dip >= cx->width_dip - 138.0f) return LNV_WINDOW_HIT_MINIMIZE;
        return LNV_WINDOW_HIT_CAPTION;
    }
    return LNV_WINDOW_HIT_CLIENT;
}

static void test_open_url_validation(void)
{
    SdlFx f;
    char over_max[8194];
    SFX_INIT(&f);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, ""), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "javascript:alert(1)"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "data:text/plain,hi"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "ftp://example.com"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "file:///tmp/test.txt"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "file://server/share/x"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "FILE:///C:/Windows/notepad.exe"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://example.com/\xFF"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://example.com/\n"), LNV_ERR_INVALID_ARGUMENT);
    memcpy(over_max, "https://a/", 10);
    memset(over_max + 10, 'x', 8193 - 10);
    over_max[8193] = '\0';
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, over_max), LNV_ERR_INVALID_ARGUMENT);
    sfx_destroy(&f);
}

/*
 * T2-PLAT-03 / RFC-0011 §15.2: minimize, maximize, restore, and is_maximized.
 * Note: SDL3 defers maximize/minimize into pending_flags on HIDDEN windows, so we use a shown
 * resizable window (as in window_size_and_scale) and hide it before destroying. On bare Xvfb
 * without a window manager, X11 _NET_WM_STATE is not answered; real WM / Windows / macOS assert
 * the full state and event round-trip.
 */
static void test_window_state_ops(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LnvEvent ev;
    uint32_t id;
    SFX_INIT(&f);
    w = mk_window(&f, 320, 200, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
    id = lnv_platform_window_id(w);
    drain(&f);
    LNV_CHECK(!lnv_platform_window_is_maximized(w));
    LNV_CHECK_OK(lnv_platform_window_maximize(w));
#if defined(_WIN32) || defined(__APPLE__)
    {
        bool got = wait_for(&f, LNV_EVENT_WINDOW_MAXIMIZED, 2000, &ev);
        LNV_CHECK(got);
        if (got) {
            LNV_CHECK_EQ_U64(ev.window_id, id);
            LNV_CHECK(lnv_platform_window_is_maximized(w));
        }
    }

    LNV_CHECK_OK(lnv_platform_window_restore(w));
    {
        bool got = wait_for(&f, LNV_EVENT_WINDOW_RESTORED, 2000, &ev);
        LNV_CHECK(got);
        if (got) {
            LNV_CHECK_EQ_U64(ev.window_id, id);
            LNV_CHECK(!lnv_platform_window_is_maximized(w));
        }
    }

    LNV_CHECK_OK(lnv_platform_window_minimize(w));
    {
        bool got = wait_for(&f, LNV_EVENT_WINDOW_MINIMIZED, 2000, &ev);
        LNV_CHECK(got);
        if (got) {
            LNV_CHECK_EQ_U64(ev.window_id, id);
        }
    }

    LNV_CHECK_OK(lnv_platform_window_restore(w));
    {
        bool got = wait_for(&f, LNV_EVENT_WINDOW_RESTORED, 2000, &ev);
        LNV_CHECK(got);
        if (got) {
            LNV_CHECK_EQ_U64(ev.window_id, id);
            LNV_CHECK(!lnv_platform_window_is_maximized(w));
        }
    }
#else
    if (wait_for(&f, LNV_EVENT_WINDOW_MAXIMIZED, 500, &ev)) {
        LNV_CHECK_EQ_U64(ev.window_id, id);
        LNV_CHECK(lnv_platform_window_is_maximized(w));
        LNV_CHECK_OK(lnv_platform_window_restore(w));
        /* Headless Wayland compositors (Weston) may defer unset_maximized configure until a wl_buffer is committed. */
        if (wait_for(&f, LNV_EVENT_WINDOW_RESTORED, 500, &ev)) {
            LNV_CHECK_EQ_U64(ev.window_id, id);
            LNV_CHECK(!lnv_platform_window_is_maximized(w));
        } else {
            printf("  SKIP restore event assertion: compositor did not ack unset_maximized without a committed buffer\n");
        }
        LNV_CHECK_OK(lnv_platform_window_minimize(w));
        LNV_CHECK_OK(lnv_platform_window_restore(w));
    } else {
        printf("  SKIP maximize/restore state assertion: no window manager answered _NET_WM_STATE\n");
        LNV_CHECK_OK(lnv_platform_window_restore(w));
        LNV_CHECK_OK(lnv_platform_window_minimize(w));
        LNV_CHECK_OK(lnv_platform_window_restore(w));
        LNV_CHECK(!lnv_platform_window_is_maximized(w));
    }
#endif
    (void)lnv_platform_window_hide(w);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

/*
 * T2-PLAT-03 / RFC-0011 §15.2: custom chrome hit-test & maximized work-area clamp.
 * On Windows, injects WM_NCHITTEST and WM_NCLBUTTON* directly into the subclassed HWND and verifies
 * exact client dimensions, resize border precedence, HTCAPTION/HTMINBUTTON/HTMAXBUTTON/HTCLOSE,
 * non-client button pointer routing, and maximized bounds <= MONITORINFO::rcWork.
 * Real Windows 11 Snap Layouts flyout requires manual verification on retail Windows 11 (ADR-0004).
 */
static void test_custom_chrome(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LnvPlatformWindow *plain_w;
    ChromeHitFx cx;
    LnvResult r;
    SFX_INIT(&f);
    plain_w = mk_window(&f, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(plain_w != NULL);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_hit_test(plain_w, chrome_hit_cb, NULL), LNV_ERR_PRECONDITION);
    lnv_platform_window_destroy(plain_w);

    w = mk_window(&f, 400, 300,
                  LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME | LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);
    memset(&cx, 0, sizeof(cx));
    cx.expected_window_id = lnv_platform_window_id(w);
    cx.width_dip = 400.0f;

    r = lnv_platform_window_set_hit_test(w, chrome_hit_cb, &cx);
#if defined(_WIN32)
    LNV_REQUIRE(r == LNV_OK);
    {
        LnvNativeSurface surf;
        HWND hwnd;
        RECT crc;
        float sc;
        int want_w, want_h, cw, ch;
        POINT pt;
        LRESULT ht;
        LnvEvent ev;
        uint32_t calls_before;
        LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
        LNV_REQUIRE(surf.kind == LNV_NATIVE_SURFACE_WIN32 && surf.window != NULL);
        hwnd = (HWND)surf.window;
        sc = lnv_platform_window_content_scale(w);
        want_w = (int)(400.0f * sc + 0.5f);
        want_h = (int)(300.0f * sc + 0.5f);
        LNV_REQUIRE(GetClientRect(hwnd, &crc));
        cw = crc.right - crc.left;
        ch = crc.bottom - crc.top;
        /* Initial client size must match requested DIP without phantom standard frame inflation. */
        LNV_CHECK(cw >= want_w - 2 && cw <= want_w + 2);
        LNV_CHECK(ch >= want_h - 2 && ch <= want_h + 2);

        /* Helper lambda-style block: client (x,y) -> screen LPARAM for WM_NCHITTEST. */
        calls_before = cx.calls;
        pt.x = 1; pt.y = 1; ClientToScreen(hwnd, &pt);
        ht = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
        LNV_CHECK_EQ_INT((int)ht, HTTOPLEFT);

        pt.x = cw - 2; pt.y = ch - 2; ClientToScreen(hwnd, &pt);
        ht = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
        LNV_CHECK_EQ_INT((int)ht, HTBOTTOMRIGHT);

        pt.x = 2; pt.y = ch / 2; ClientToScreen(hwnd, &pt);
        ht = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
        LNV_CHECK_EQ_INT((int)ht, HTLEFT);

        pt.x = cw / 2; pt.y = ch - 2; ClientToScreen(hwnd, &pt);
        ht = SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
        LNV_CHECK_EQ_INT((int)ht, HTBOTTOM);
        /* Resize borders are owned by Platform and must NOT invoke the hit-test callback. */
        LNV_CHECK_EQ_U64(cx.calls, calls_before);

        /* Caption and buttons (well inside resize borders). */
        pt.x = (int)(80.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTCAPTION);

        pt.x = (int)(280.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTMINBUTTON);

        pt.x = (int)(330.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTMAXBUTTON);

        pt.x = (int)(370.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTCLOSE);

        pt.x = cw / 2; pt.y = ch / 2; ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTCLIENT);
        LNV_CHECK(cx.calls >= calls_before + 5u);

        /* Non-client button hover/click routes into Platform pointer events without DefWindowProc chrome. */
        drain(&f);
        pt.x = (int)(330.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCMOUSEMOVE, HTMAXBUTTON, MAKELPARAM(pt.x, pt.y)), 0);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTMAXBUTTON, MAKELPARAM(pt.x, pt.y)), 0);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCLBUTTONUP, HTMAXBUTTON, MAKELPARAM(pt.x, pt.y)), 0);
        LNV_REQUIRE(wait_for(&f, LNV_EVENT_POINTER_MOVE, 1000, &ev));
        LNV_CHECK(ev.window_id == cx.expected_window_id);
        LNV_REQUIRE(wait_for(&f, LNV_EVENT_POINTER_DOWN, 1000, &ev));
        LNV_CHECK(ev.window_id == cx.expected_window_id && ev.u.pointer.button == LNV_BUTTON_LEFT);
        LNV_REQUIRE(wait_for(&f, LNV_EVENT_POINTER_UP, 1000, &ev));
        LNV_CHECK(ev.window_id == cx.expected_window_id && ev.u.pointer.button == LNV_BUTTON_LEFT);

        /*
         * WM_NCMOUSELEAVE when cursor is outside the client rect must emit WINDOW_POINTER_LEAVE
         * so caption button hover state does not get stuck. Move the hidden window away from the
         * live cursor rather than warping the user's cursor.
         */
        {
            POINT cur = {0, 0};
            if (GetCursorPos(&cur)) {
                int nx = cur.x > cw + 100 ? cur.x - (cw + 100) : cur.x + 100;
                int ny = cur.y > ch + 100 ? cur.y - (ch + 100) : cur.y + 100;
                (void)SetWindowPos(hwnd, NULL, nx, ny, 0, 0,
                                   SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            drain(&f);
            pt.x = (int)(370.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
            LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCMOUSEMOVE, HTCLOSE, MAKELPARAM(pt.x, pt.y)), 0);
            LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCMOUSELEAVE, 0, 0), 0);
            LNV_CHECK(wait_for(&f, LNV_EVENT_WINDOW_POINTER_LEAVE, 1000, &ev));
            LNV_CHECK_EQ_U64(ev.window_id, cx.expected_window_id);
        }

        /* Clearing the callback falls back to HTCLIENT for caption/buttons while keeping resize edges. */
        LNV_CHECK_OK(lnv_platform_window_set_hit_test(w, NULL, NULL));
        pt.x = (int)(330.0f * sc); pt.y = (int)(20.0f * sc); ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTCLIENT);
        pt.x = 2; pt.y = ch / 2; ClientToScreen(hwnd, &pt);
        LNV_CHECK_EQ_INT((int)SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y)), HTLEFT);

        /* set_size must also preserve exact client size without standard frame inflation. */
        LNV_CHECK_OK(lnv_platform_window_set_size(w, 500, 360));
        LNV_REQUIRE(GetClientRect(hwnd, &crc));
        want_w = (int)(500.0f * sc + 0.5f);
        want_h = (int)(360.0f * sc + 0.5f);
        LNV_CHECK((crc.right - crc.left) >= want_w - 2 && (crc.right - crc.left) <= want_w + 2);
        LNV_CHECK((crc.bottom - crc.top) >= want_h - 2 && (crc.bottom - crc.top) <= want_h + 2);

        /* Maximized client area must stay within the monitor work area (no off-screen overflow). */
        LNV_CHECK_OK(lnv_platform_window_show(w));
        LNV_CHECK_OK(lnv_platform_window_maximize(w));
        (void)wait_for(&f, LNV_EVENT_WINDOW_MAXIMIZED, 2000, &ev);
        LNV_CHECK(IsZoomed(hwnd) && lnv_platform_window_is_maximized(w));
        {
            POINT tl = {0, 0}, br;
            HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
            MONITORINFO mi;
            memset(&mi, 0, sizeof(mi));
            mi.cbSize = sizeof(mi);
            if (GetClientRect(hwnd, &crc) != 0) {
                bool ok;
                br.x = crc.right;
                br.y = crc.bottom;
                ok = ClientToScreen(hwnd, &tl) != 0 && ClientToScreen(hwnd, &br) != 0 &&
                     mon != NULL && GetMonitorInfoW(mon, &mi) != 0;
                LNV_CHECK(ok);
                if (ok) {
                    LNV_CHECK(tl.x >= mi.rcWork.left && tl.y >= mi.rcWork.top);
                    LNV_CHECK(br.x <= mi.rcWork.right && br.y <= mi.rcWork.bottom);
                    LNV_CHECK(br.x > tl.x && br.y > tl.y);
                }
            } else {
                lnv_test_fail(__FILE__, __LINE__, "GetClientRect failed");
            }
        }
        (void)lnv_platform_window_hide(w);
    }
#else
    /* On Linux/macOS (or headless drivers), hit-test either succeeds or returns LNV_ERR_UNSUPPORTED. */
    LNV_CHECK(r == LNV_OK || r == LNV_ERR_UNSUPPORTED);
    if (r == LNV_OK) {
        LNV_CHECK_OK(lnv_platform_window_set_hit_test(w, NULL, NULL));
    }
#endif
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

#if defined(_WIN32)
typedef struct Win32StallInjectArgs_ {
    HANDLE   start_ev;
    uint32_t pairs;
    int64_t  first_send_ns;
    int64_t  last_send_ns;
} Win32StallInjectArgs_;

static DWORD WINAPI win32_stall_inject_thread_(LPVOID param)
{
    Win32StallInjectArgs_ *a = (Win32StallInjectArgs_ *)param;
    uint32_t i;
    WaitForSingleObject(a->start_ev, 5000u);
    /* Use lnv_sleep_ns (CREATE_WAITABLE_TIMER_HIGH_RESOLUTION on Win10 1803+) so the 4 ms lead-in
     * and 2 ms spacing stay accurate after SDL_HINT_TIMER_RESOLUTION="0" leaves OS tick at 15.6 ms. */
    lnv_sleep_ns(4 * LNV_NS_PER_MS); /* wait until main thread is inside its 45 ms stall */
    for (i = 0u; i < a->pairs; i++) {
        INPUT inp[2];
        int64_t now = lnv_time_now_ns();
        if (i == 0u) a->first_send_ns = now;
        a->last_send_ns = now;
        ZeroMemory(inp, sizeof(inp));
        inp[0].type = INPUT_KEYBOARD;
        inp[0].ki.wVk = VK_F20;
        inp[0].ki.wScan = 0x6Bu;
        inp[1].type = INPUT_KEYBOARD;
        inp[1].ki.wVk = VK_F20;
        inp[1].ki.wScan = 0x6Bu;
        inp[1].ki.dwFlags = KEYEVENTF_KEYUP;
        (void)SendInput(2u, inp, (int)sizeof(INPUT));
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    return 0;
}
#endif

#if defined(_WIN32)
typedef struct PresizeFx {
    uint32_t calls, resized;
    int32_t pw, ph;            /* lnv_platform_window_pixel_size inside the callback */
    LnvPlatformWindow *w;
    bool destroy;              /* destroy `w` inside the callback */
} PresizeFx;

static void presize_cb(void *user, LnvPlatform *p, uint32_t window_id)
{
    PresizeFx *px = (PresizeFx *)user;
    LnvEvent e;
    LNV_UNUSED(window_id);
    px->calls++;
    while (lnv_platform_poll_event(p, &e)) {
        if (e.type == LNV_EVENT_WINDOW_RESIZED) px->resized++;
    }
    lnv_platform_window_pixel_size(px->w, &px->pw, &px->ph);
    if (px->destroy) {
        lnv_platform_window_destroy(px->w);
        px->w = NULL;
    }
}

static LnvPlatform *g_drag_end_platform;

static void CALLBACK drag_end_timer(HWND hwnd, UINT msg, UINT_PTR id, DWORD time)
{
    LNV_UNUSED(msg);
    LNV_UNUSED(time);
    (void)KillTimer(hwnd, id);
    lnv_platform_wake(g_drag_end_platform);
    (void)SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
}

/* The end of a drag takes the events queued so far; a wait it interrupts must still return for them. */
static void drag_end_wake_case(SdlFx *f)
{
    LnvPlatformWindow *w = mk_window(f, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN);
    LnvNativeSurface surf;
    LnvEvent e;
    int64_t t0;
    LNV_REQUIRE(w != NULL);
    drain(f);
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
    g_drag_end_platform = f->p;
    LNV_REQUIRE(SetTimer((HWND)surf.window, 0x4C4Eu, 20u, drag_end_timer) != 0);
    t0 = lnv_time_now_ns();
    while (lnv_platform_wait_event(f->p, INT64_C(5000000000), &e)) {   /* ends without an event when woken */
    }
    LNV_CHECK(lnv_time_now_ns() - t0 < INT64_C(2500000000));
    lnv_platform_window_destroy(w);
}

/* RFC-0003 Rev 2: WM_SIZING draws for the size the window is about to take, before it takes it. */
static void presize_case(SdlFx *f, LnvPlatformWindowFlags extra)
{
    PresizeFx px;
    LnvNativeSurface surf;
    HWND hwnd;
    RECT wr, cr, now;
    SDL_Event se;
    LnvEvent e;
    uint32_t resized = 0;
    memset(&px, 0, sizeof(px));
    px.w = mk_window(f, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN | extra);
    LNV_REQUIRE(px.w != NULL);
    drain(f);
    LNV_REQUIRE(lnv_platform_window_native_surface(px.w, &surf) == LNV_OK);
    hwnd = (HWND)surf.window;
    LNV_REQUIRE(GetWindowRect(hwnd, &wr) && GetClientRect(hwnd, &cr));

    wr.right += 90;
    wr.bottom += 60;
    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&wr);   /* no callback set: nothing happens */
    LNV_CHECK_EQ_U64(px.calls, 0);
    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f->p, presize_cb, &px));
    LNV_CHECK_OK(lnv_platform_set_resize_ahead(f->p, false));
    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&wr);   /* not asked for: nothing happens */
    LNV_CHECK_EQ_U64(px.calls, 0);
    LNV_CHECK_OK(lnv_platform_set_resize_ahead(f->p, true));
    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&wr);
    LNV_CHECK_EQ_U64(px.calls, 1);
    LNV_CHECK_EQ_U64(px.resized, 1);
    LNV_CHECK_EQ_INT(px.pw, cr.right + 90);
    LNV_CHECK_EQ_INT(px.ph, cr.bottom + 60);
    LNV_CHECK(GetClientRect(hwnd, &now) && now.right == cr.right && now.bottom == cr.bottom);   /* still the old size */

    /* The window then takes exactly that size: no second RESIZED event. */
    LNV_CHECK(SetWindowPos(hwnd, NULL, 0, 0, wr.right - wr.left, wr.bottom - wr.top,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE));
    LNV_CHECK(GetClientRect(hwnd, &now) && now.right == cr.right + 90 && now.bottom == cr.bottom + 60);
    while (lnv_platform_poll_event(f->p, &e)) {
        if (e.type == LNV_EVENT_WINDOW_RESIZED) resized++;
    }
    LNV_CHECK_EQ_U64(resized, 0);

    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_BOTTOMRIGHT, (LPARAM)&wr);   /* unchanged size: nothing to draw */
    LNV_CHECK_EQ_U64(px.calls, 1);

    /* A proposed size the window never takes (Esc): the next report is the real size again. */
    wr.right += 40;
    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_RIGHT, (LPARAM)&wr);
    LNV_CHECK_EQ_U64(px.calls, 2);
    LNV_CHECK_EQ_INT(px.pw, cr.right + 130);
    memset(&se, 0, sizeof(se));
    se.type = SDL_EVENT_WINDOW_EXPOSED;
    se.window.windowID = only_sdl_window();
    se.window.data1 = 1;
    LNV_CHECK(SDL_PushEvent(&se));
    LNV_CHECK_EQ_U64(px.calls, 3);
    LNV_CHECK_EQ_INT(px.pw, cr.right + 90);

    /* The same without any later timer tick: the end of the drag reports the real size. */
    wr.right += 20;
    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_RIGHT, (LPARAM)&wr);
    LNV_CHECK_EQ_U64(px.calls, 4);
    LNV_CHECK_EQ_INT(px.pw, cr.right + 150);
    (void)SendMessageW(hwnd, WM_EXITSIZEMOVE, 0, 0);
    while (lnv_platform_poll_event(f->p, &e)) {
    }
    lnv_platform_window_pixel_size(px.w, &px.pw, &px.ph);
    LNV_CHECK_EQ_INT(px.pw, cr.right + 90);

    px.destroy = true;
    wr.right += 10;
    (void)SendMessageW(hwnd, WM_SIZING, WMSZ_RIGHT, (LPARAM)&wr);
    LNV_CHECK_EQ_U64(px.calls, 5);
    LNV_CHECK(px.w == NULL && !IsWindow(hwnd));
    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f->p, NULL, NULL));
}
#endif

static void test_live_presize(void)
{
#if defined(_WIN32)
    SdlFx f;
    BOOL full_windows = TRUE;
    SFX_INIT(&f);
    if (SystemParametersInfoW(SPI_GETDRAGFULLWINDOWS, 0, &full_windows, 0) && !full_windows) {
        printf("  skip (T5-PLAT-04): this session drags outlines only, so nothing is drawn ahead\n");
        sfx_destroy(&f);
        return;
    }
    drag_end_wake_case(&f);
    presize_case(&f, 0u);
    presize_case(&f, LNV_PLATFORM_WINDOW_CUSTOM_CHROME);
    presize_case(&f, LNV_PLATFORM_WINDOW_TRANSPARENT);
    sfx_destroy(&f);
#else
    printf("  skip (KI-301): WM_SIZING exists on Windows only\n");
#endif
}

#if defined(_WIN32)
/* Send WM_ERASEBKGND with a memory DC pre-filled with magenta; return the pixel in the middle. */
static COLORREF erase_pixel(HWND hwnd, LRESULT *out_lr)
{
    HDC screen = GetDC(NULL);
    HDC dc = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, 64, 64);
    HGDIOBJ old = SelectObject(dc, bmp);
    HBRUSH magenta = CreateSolidBrush(RGB(255, 0, 255));
    RECT all = {0, 0, 64, 64};
    COLORREF px;
    (void)FillRect(dc, &all, magenta);
    *out_lr = SendMessageW(hwnd, WM_ERASEBKGND, (WPARAM)dc, 0);
    px = GetPixel(dc, 32, 32);
    (void)DeleteObject(magenta);
    (void)SelectObject(dc, old);
    (void)DeleteObject(bmp);
    (void)DeleteDC(dc);
    (void)ReleaseDC(NULL, screen);
    return px;
}
#elif defined(__linux__) && !defined(__ANDROID__)
static void test_x11_window_background_(SdlFx *f, LnvColor8 teal);
#endif

static void test_window_background(void)
{
    SdlFx f;
    LnvPlatformWindow *w;
    LnvColor8 teal = lnv_color8(10u, 120u, 130u, 255u);
    SFX_INIT(&f);
#if defined(_WIN32)
    {
        LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
        LnvNativeSurface surf;
        LRESULT lr = 0;
        d.width = 200;
        d.height = 150;
        d.flags = LNV_PLATFORM_WINDOW_HIDDEN;
        d.background = lnv_color8(200u, 30u, 40u, 255u);
        LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &w) == LNV_OK);
        LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
        LNV_CHECK(erase_pixel((HWND)surf.window, &lr) == RGB(200, 30, 40));   /* from the descriptor */
        LNV_CHECK(lr == 1);
        LNV_CHECK_OK(lnv_platform_window_set_background(w, teal));
        LNV_CHECK(erase_pixel((HWND)surf.window, &lr) == RGB(10, 120, 130));
        LNV_CHECK(lr == 1);
        LNV_CHECK_OK(lnv_platform_window_set_background(w, lnv_color8(1u, 2u, 3u, 0u)));   /* a = 0 removes it */
        LNV_CHECK(erase_pixel((HWND)surf.window, &lr) != RGB(1, 2, 3));
        lnv_platform_window_destroy(w);

        /* A caller built against the older, shorter descriptor. */
        d.size = (uint32_t)offsetof(LnvPlatformWindowDesc, background);
        LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &w) == LNV_OK);
        LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
        LNV_CHECK(erase_pixel((HWND)surf.window, &lr) != RGB(200, 30, 40));
        lnv_platform_window_destroy(w);

        /* Transparent windows show what is behind them: never painted. */
        w = mk_window(&f, 200, 150, LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_TRANSPARENT);
        LNV_REQUIRE(w != NULL);
        LNV_CHECK_OK(lnv_platform_window_set_background(w, teal));
        LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
        LNV_CHECK(erase_pixel((HWND)surf.window, &lr) != RGB(10, 120, 130));
        lnv_platform_window_destroy(w);
    }
#else
    LNV_CHECK_EQ_INT(lnv_platform_set_resize_ahead(f.p, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_OK(lnv_platform_set_resize_ahead(f.p, false));
#  if defined(__APPLE__)
    w = mk_window(&f, 200, 150, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK_OK(lnv_platform_window_set_background(w, teal));            /* what is seen of it: conformance.platform.cocoa.ground */
    lnv_platform_window_destroy(w);
#  elif defined(__linux__) && !defined(__ANDROID__)
    {
        LnvPlatformCaps caps;
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        lnv_platform_caps(f.p, &caps);
        LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
        if (strcmp(caps.video_driver, "x11") == 0) {
            test_x11_window_background_(&f, teal);
        } else {
            LNV_CHECK(!cx.window_background);
            w = mk_window(&f, 200, 150, LNV_PLATFORM_WINDOW_HIDDEN);
            LNV_REQUIRE(w != NULL);
            LNV_CHECK_EQ_INT(lnv_platform_window_set_background(w, teal), LNV_ERR_UNSUPPORTED);
            lnv_platform_window_destroy(w);
        }
    }
#  else
    w = mk_window(&f, 200, 150, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(w, teal), LNV_ERR_UNSUPPORTED);   /* KI-301 */
    lnv_platform_window_destroy(w);
#  endif
#endif
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(NULL, teal), LNV_ERR_INVALID_ARGUMENT);
    sfx_destroy(&f);
}

static void test_raw_input_conformance(void)
{
    SdlFx f;
    LnvPlatformWindow *w = NULL;
    LnvPlatformRawInputCaps caps;
    LnvRawInputDesc desc;
    LnvRawInputStats st;
    LnvRawInputEvent evs[256];
    uint32_t cnt = 0u;
    uint64_t dropped = 0u;
    uint32_t i;

    SFX_INIT(&f);
    w = mk_window(&f, 320, 240, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(w != NULL);

    /* 1. Caps & host-only inject rejection */
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    LNV_CHECK_OK(lnv_platform_raw_input_caps(f.p, &caps));
    LNV_CHECK_EQ_INT(caps.supported_devices, LNV_RAW_INPUT_KEYBOARD);
    LNV_CHECK_EQ_INT(caps.max_capacity, LNV_RAW_INPUT_MAX_CAPACITY);
#if defined(_WIN32)
    LNV_CHECK_EQ_INT(caps.time_source, LNV_RAW_INPUT_TIME_DEDICATED_THREAD);
    LNV_CHECK(caps.supports_background);
#else
    LNV_CHECK_EQ_INT(caps.time_source, LNV_RAW_INPUT_TIME_PLATFORM_EVENT);
    LNV_CHECK(!caps.supports_background);
#endif

    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.devices = LNV_RAW_INPUT_KEYBOARD;
    desc.capacity = 256u;

#if !defined(_WIN32)
    desc.flags = LNV_RAW_INPUT_BACKGROUND;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(f.p, &desc), LNV_ERR_UNSUPPORTED);
    desc.flags = 0u;
#endif

    /* 2. 100x enable/disable lifecycle stress (no thread/window/memory leak) */
    for (i = 0u; i < 100u; i++) {
        LNV_REQUIRE(lnv_platform_raw_input_enable(f.p, &desc) == LNV_OK);
        lnv_platform_raw_input_disable(f.p);
    }

    /* 3. Coexistence with SDL3 normal keyboard, text input & IME composition */
    LNV_REQUIRE(lnv_platform_raw_input_enable(f.p, &desc) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_inject(f.p, evs, 1u), LNV_ERR_UNSUPPORTED);
    {
        SDL_Event se;
        LnvEvent got;
        SDL_WindowID wid = only_sdl_window();
        drain(&f);
        LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(10.0f, 10.0f, 2.0f, 18.0f)));

        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_KEY_DOWN;
        se.key.windowID = wid;
        se.key.scancode = SDL_SCANCODE_A;
        se.key.key = SDLK_A;
        se.key.down = true;
        LNV_CHECK(SDL_PushEvent(&se));
        se.type = SDL_EVENT_KEY_UP;
        se.key.down = false;
        LNV_CHECK(SDL_PushEvent(&se));

        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_TEXT_EDITING;
        se.edit.windowID = wid;
        se.edit.text = "nihao";
        se.edit.start = 0;
        se.edit.length = 5;
        LNV_CHECK(SDL_PushEvent(&se));

        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_TEXT_INPUT;
        se.text.windowID = wid;
        se.text.text = "\xE4\xBD\xA0\xE5\xA5\xBD";
        LNV_CHECK(SDL_PushEvent(&se));

        LNV_CHECK(wait_for(&f, LNV_EVENT_KEY_DOWN, 1000, &got) && got.u.key.scancode == LNV_SCANCODE_A);
        LNV_CHECK(wait_for(&f, LNV_EVENT_KEY_UP, 1000, &got) && got.u.key.scancode == LNV_SCANCODE_A);
        LNV_CHECK(wait_for(&f, LNV_EVENT_TEXT_EDITING, 1000, &got) && strcmp(got.u.editing.text, "nihao") == 0);
        LNV_CHECK(wait_for(&f, LNV_EVENT_TEXT_INPUT, 1000, &got) && strcmp(got.u.text.text, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);
#if !defined(_WIN32)
        /* On non-Windows PLATFORM_EVENT fallback, SDL key events mirror into the raw ring. */
        LNV_CHECK_OK(lnv_platform_raw_input_drain(f.p, evs, 16u, &cnt, &dropped));
        LNV_CHECK(cnt >= 2u);
        LNV_CHECK_EQ_INT(evs[0].scancode, LNV_SCANCODE_A);
        LNV_CHECK((evs[0].flags & LNV_RAW_INPUT_EVENT_PRESSED) != 0u);
        LNV_CHECK_EQ_INT(evs[1].scancode, LNV_SCANCODE_A);
        LNV_CHECK((evs[1].flags & LNV_RAW_INPUT_EVENT_PRESSED) == 0u);
        memset(&st, 0, sizeof(st));
        st.size = (uint32_t)sizeof(st);
        LNV_CHECK_OK(lnv_platform_raw_input_stats(f.p, &st));
        LNV_CHECK(st.active);
        LNV_CHECK_EQ_INT(st.time_source, LNV_RAW_INPUT_TIME_PLATFORM_EVENT);
        LNV_CHECK(st.received_count >= 2u);
        LNV_CHECK_EQ_INT(st.dropped_count, 0u);
#endif
    }
    lnv_platform_raw_input_disable(f.p);

#if defined(_WIN32)
    /* 4. Windows dedicated Raw Input thread under 40 ms main-thread stall + repeat/focus-loss check */
    {
        LnvNativeSurface surf;
        HWND hwnd = NULL;
        bool has_fg = false;
        LnvRawInputDesc wdesc;
        Win32StallInjectArgs_ args;
        HANDLE th;
        int64_t stall_start_ns, stall_end_ns;
        uint32_t f20_count = 0u;
        uint32_t during_stall_count = 0u;
        int64_t prev_ts = 0;

        memset(&surf, 0, sizeof(surf));
        LNV_CHECK_OK(lnv_platform_window_native_surface(w, &surf));
        hwnd = (HWND)surf.window;
        LNV_CHECK_OK(lnv_platform_window_show(w));
        if (hwnd != NULL) {
            (void)SetForegroundWindow(hwnd);
            (void)SetFocus(hwnd);
            Sleep(30u);
            drain(&f);
            has_fg = (GetForegroundWindow() == hwnd);
        }

        memset(&wdesc, 0, sizeof(wdesc));
        wdesc.size = (uint32_t)sizeof(wdesc);
        wdesc.devices = LNV_RAW_INPUT_KEYBOARD;
        wdesc.capacity = 256u;
        /* Use default foreground mode (dwFlags = 0) when foreground focus succeeded; fall back to
         * explicit BACKGROUND only if running on a locked/headless CI session without foreground focus. */
        wdesc.flags = has_fg ? 0u : LNV_RAW_INPUT_BACKGROUND;
        LNV_REQUIRE(lnv_platform_raw_input_enable(f.p, &wdesc) == LNV_OK);

        memset(&args, 0, sizeof(args));
        args.start_ev = CreateEventW(NULL, TRUE, FALSE, NULL);
        args.pairs = 12u; /* 24 key edges spaced ~2 ms across the 40 ms main-thread stall */
        LNV_REQUIRE(args.start_ev != NULL);
        th = CreateThread(NULL, 0u, win32_stall_inject_thread_, &args, 0u, NULL);
        LNV_REQUIRE(th != NULL);

        stall_start_ns = lnv_time_now_ns();
        SetEvent(args.start_ev);
        lnv_sleep_ns(45 * LNV_NS_PER_MS); /* Deliberate main-thread render stall (45 ms, high-res timer) */
        stall_end_ns = lnv_time_now_ns();

        WaitForSingleObject(th, 5000u);
        CloseHandle(th);
        CloseHandle(args.start_ev);
        Sleep(15u);

        LNV_REQUIRE(lnv_platform_raw_input_drain(f.p, evs, 256u, &cnt, &dropped) == LNV_OK);
        LNV_CHECK_EQ_U64(dropped, 0u);
        for (i = 0u; i < cnt; i++) {
            if (i > 0u) LNV_CHECK(evs[i].timestamp_ns >= prev_ts);
            prev_ts = evs[i].timestamp_ns;
            if (evs[i].scancode == 111u) { /* USB HID F20 */
                f20_count++;
                if (evs[i].timestamp_ns >= stall_start_ns && evs[i].timestamp_ns <= stall_end_ns) {
                    during_stall_count++;
                }
            }
        }
        /* All 24 injected F20 edges must arrive and majority must be stamped DURING the 45 ms stall
         * (proving the dedicated Raw Input thread is decoupled from the blocked main thread). */
        LNV_CHECK_EQ_INT(f20_count, 24u);
        LNV_CHECK(during_stall_count >= 16u);

        /* Verify OS repeat flag & focus-loss bitmap reset: two consecutive DOWNs -> 2nd has REPEAT;
         * then queue FOCUS_LOST -> next DOWN must NOT have REPEAT. */
        {
            INPUT dn;
            INPUT up;
            SDL_Event fev;
            uint32_t saw_first_down = 0u, saw_repeat = 0u, saw_post_focus_down = 0u;
            ZeroMemory(&dn, sizeof(dn));
            dn.type = INPUT_KEYBOARD;
            dn.ki.wVk = VK_F20;
            dn.ki.wScan = 0x6Bu;
            up = dn;
            up.ki.dwFlags = KEYEVENTF_KEYUP;

            (void)SendInput(1u, &dn, (int)sizeof(INPUT));
            Sleep(5u);
            (void)SendInput(1u, &dn, (int)sizeof(INPUT));
            Sleep(15u);
            LNV_REQUIRE(lnv_platform_raw_input_drain(f.p, evs, 64u, &cnt, NULL) == LNV_OK);
            for (i = 0u; i < cnt; i++) {
                if (evs[i].scancode == 111u && (evs[i].flags & LNV_RAW_INPUT_EVENT_PRESSED) != 0u) {
                    if (saw_first_down == 0u) {
                        LNV_CHECK((evs[i].flags & LNV_RAW_INPUT_EVENT_REPEAT) == 0u);
                        saw_first_down = 1u;
                    } else if (saw_repeat == 0u) {
                        LNV_CHECK((evs[i].flags & LNV_RAW_INPUT_EVENT_REPEAT) != 0u);
                        saw_repeat = 1u;
                    }
                }
            }
            LNV_CHECK(saw_first_down == 1u && saw_repeat == 1u);

            /* Inject FOCUS_LOST through SDL so platform increments focus_loss_gen, clearing held_bits. */
            {
                memset(&fev, 0, sizeof(fev));
                fev.type = SDL_EVENT_WINDOW_FOCUS_LOST;
                fev.window.windowID = only_sdl_window();
                LNV_CHECK(SDL_PushEvent(&fev));
                drain(&f);
            }

            (void)SendInput(1u, &dn, (int)sizeof(INPUT));
            Sleep(5u);
            (void)SendInput(1u, &up, (int)sizeof(INPUT));
            Sleep(15u);
            LNV_REQUIRE(lnv_platform_raw_input_drain(f.p, evs, 64u, &cnt, NULL) == LNV_OK);
            for (i = 0u; i < cnt; i++) {
                if (evs[i].scancode == 111u && (evs[i].flags & LNV_RAW_INPUT_EVENT_PRESSED) != 0u) {
                    LNV_CHECK((evs[i].flags & LNV_RAW_INPUT_EVENT_REPEAT) == 0u);
                    saw_post_focus_down = 1u;
                }
            }
            LNV_CHECK(saw_post_focus_down == 1u);
        }

        memset(&st, 0, sizeof(st));
        st.size = (uint32_t)sizeof(st);
        LNV_CHECK_OK(lnv_platform_raw_input_stats(f.p, &st));
        LNV_CHECK(st.active && st.received_count >= 28u && st.dropped_count == 0u);
        lnv_platform_raw_input_disable(f.p);
        (void)lnv_platform_window_hide(w);
    }
#endif

    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

static void test_multiwindow_metadata_and_mixed_dpi(void)
{
    SdlFx f;
    LnvPlatformCaps caps;
    LnvPlatformCapsEx cx;
    LnvPlatformWindow *parent = NULL, *child = NULL, *old_w = NULL;
    uint32_t dcount = 0u, i;
    bool is_wayland;
    bool is_headless;
    bool expect_window_icon;
    bool saw_primary = false;

    SFX_INIT(&f);
    lnv_platform_caps(f.p, &caps);
    is_wayland = (strcmp(caps.video_driver, "wayland") == 0);
    is_headless = (strcmp(caps.video_driver, "dummy") == 0 || strcmp(caps.video_driver, "offscreen") == 0);
    /* Only Win32 and X11 expose true per-window icon support in SDL3 (KI-180): Cocoa mutates
     * the global NSApp Dock icon and Wayland relies on an optional unqueryable protocol. */
    expect_window_icon = (strcmp(caps.video_driver, "windows") == 0 || strcmp(caps.video_driver, "x11") == 0);

    /* 1. Extended caps accurately reflect backend & Wayland/Cocoa/headless degradation. */
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK_EQ_U64(cx.size, sizeof(LnvPlatformCapsEx));
    LNV_CHECK_EQ_INT(cx.window_icon ? 1 : 0, expect_window_icon ? 1 : 0);
    if (is_wayland) {
        LNV_CHECK(!cx.window_position);
        LNV_CHECK(!cx.window_always_on_top);
        LNV_CHECK(!cx.window_icon);
        LNV_CHECK(cx.window_parent_modal);
    } else if (is_headless) {
        LNV_CHECK(!cx.window_position);
        LNV_CHECK(!cx.window_always_on_top);
        LNV_CHECK(!cx.window_icon);
        LNV_CHECK(!cx.window_parent_modal);
    } else {
        LNV_CHECK(cx.window_position);
        LNV_CHECK(cx.window_always_on_top);
        LNV_CHECK(cx.window_parent_modal);
    }
    LNV_CHECK(cx.clipboard_mime && cx.system_prefs && cx.system_locale);
#if defined(__APPLE__)
    if (is_headless) LNV_CHECK(!cx.app_menu);
#else
    LNV_CHECK(!cx.app_menu);
#endif
#if defined(_WIN32) || defined(__APPLE__)
    if (!is_headless) LNV_CHECK(cx.outgoing_dnd);
    else LNV_CHECK(!cx.outgoing_dnd);
#elif defined(__linux__) && !defined(__ANDROID__)
    if (strcmp(caps.video_driver, "x11") == 0) {
        LNV_CHECK(cx.outgoing_dnd);
    } else if (!is_wayland) {
        LNV_CHECK(!cx.outgoing_dnd);
    }
    /* On Wayland, outgoing_dnd depends on compositor wl_seat/wl_data_device_manager;
     * conformance.platform.outgoing_dnd_native_contract verifies both states. */
#else
    LNV_CHECK(!cx.outgoing_dnd);
#endif
#if defined(_WIN32) || defined(__APPLE__)
    if (!is_headless) LNV_CHECK(cx.tray);
    else LNV_CHECK(!cx.tray);
#else
    if (is_headless) LNV_CHECK(!cx.tray);
#endif

    /* 2. Old-ABI LnvPlatformWindowDesc size compatibility. */
    {
        LnvPlatformWindowDesc od;
        memset(&od, 0, sizeof(od));
        od.size = (uint32_t)LNV_SIZE_THROUGH(LnvPlatformWindowDesc, host_scale);
        od.title = "sdl3-old-abi";
        od.width = 240;
        od.height = 180;
        od.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN;
        LNV_CHECK_OK(lnv_platform_window_create(f.p, &od, &old_w));
        LNV_REQUIRE(old_w != NULL);
        lnv_platform_window_destroy(old_w);
    }

    /* 3. Extended displays (LnvDisplayInfoEx): non-overlapping topology & partial-size ABI. */
    dcount = lnv_platform_display_count(f.p);
    for (i = 0u; i < dcount; ++i) {
        LnvDisplayInfoEx di = lnv_display_info_ex_default();
        LnvDisplayInfoEx small_di;
        LNV_CHECK_OK(lnv_platform_display_info_ex(f.p, i, &di));
        LNV_CHECK(di.id != 0u);
        LNV_CHECK(di.desktop_w > 0 && di.desktop_h > 0);
        LNV_CHECK(di.pixel_w > 0 && di.pixel_h > 0);
        LNV_CHECK(di.content_scale > 0.0f && isfinite(di.content_scale));
        LNV_CHECK(di.coord_scale > 0.0f && isfinite(di.coord_scale));
        if (di.primary) saw_primary = true;
        memset(&small_di, 0x5Au, sizeof(small_di));
        small_di.size = (uint32_t)LNV_SIZE_THROUGH(LnvDisplayInfoEx, id);
        LNV_CHECK_OK(lnv_platform_display_info_ex(f.p, i, &small_di));
        LNV_CHECK_EQ_U64(small_di.size, LNV_SIZE_THROUGH(LnvDisplayInfoEx, id));
        LNV_CHECK_EQ_U64(small_di.id, di.id);
    }
    if (dcount > 0u) LNV_CHECK(saw_primary);
    {
        LnvDisplayInfoEx oob = lnv_display_info_ex_default();
        oob.id = 0x12345678u;
        LNV_CHECK_EQ_INT(lnv_platform_display_info_ex(f.p, dcount + 1u, &oob), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(oob.id, 0x12345678u);
    }

    /* 4. Create parent + utility/modal child with min/max constraints, icon, always-on-top, and cycle guard. */
    {
        LnvPlatformWindowDesc pd = lnv_platform_window_desc_default();
        pd.title = "parent-meta";
        pd.width = 360;
        pd.height = 240;
        pd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN;
        pd.min_width = 160;
        pd.min_height = 120;
        pd.max_width = 800;
        pd.max_height = 600;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &pd, &parent) == LNV_OK && parent != NULL);
    }
    LNV_CHECK_OK(lnv_platform_window_set_min_size(parent, 180, 140));
    LNV_CHECK_EQ_INT(lnv_platform_window_set_max_size(parent, 100, 500), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_platform_window_set_max_size(parent, 900, 700));
    LNV_CHECK_OK(lnv_platform_window_set_min_size(parent, 0, 0));
    LNV_CHECK_OK(lnv_platform_window_set_max_size(parent, 0, 0));

    /* 4a. Mixed-DPI DIP min/max re-application on coords_per_dip change (100% -> 150% -> 100% and
     * single-axis unlimited; KI-180). [400..500] x [300..360] forces non-overlapping intervals
     * across 1.0x <-> 1.5x (600 > 500 and 500 < 600) to verify transition ordering. */
    {
        SDL_Window *psdl = (SDL_Window *)lnv_sdl_window_handle_(parent);
        int gw = 0, gh = 0;
        SDL_Event se;
        LnvEvent ev;
        LNV_REQUIRE(psdl != NULL);

        lnv_sdl_set_scale_override_for_test_(parent, 1.0f);
        LNV_CHECK_OK(lnv_platform_window_set_min_size(parent, 400, 300));
        LNV_CHECK_OK(lnv_platform_window_set_max_size(parent, 500, 360));
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 400 && gh == 300);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 500 && gh == 360);

        lnv_sdl_set_scale_override_for_test_(parent, 1.5f);
        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
        se.window.windowID = SDL_GetWindowID(psdl);
        SDL_PushEvent(&se);
        while (lnv_platform_poll_event(f.p, &ev)) {
        }
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 600 && gh == 450);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 750 && gh == 540);

        lnv_sdl_set_scale_override_for_test_(parent, 1.0f);
        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
        se.window.windowID = SDL_GetWindowID(psdl);
        SDL_PushEvent(&se);
        while (lnv_platform_poll_event(f.p, &ev)) {
        }
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 400 && gh == 300);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 500 && gh == 360);

        /* Single-axis unlimited: min=(320, 0), max=(0, 440) across 100% -> 150% -> 100%, then clear. */
        LNV_CHECK_OK(lnv_platform_window_set_min_size(parent, 320, 0));
        LNV_CHECK_OK(lnv_platform_window_set_max_size(parent, 0, 440));
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 320 && gh == 0);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 0 && gh == 440);

        lnv_sdl_set_scale_override_for_test_(parent, 1.5f);
        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
        se.window.windowID = SDL_GetWindowID(psdl);
        SDL_PushEvent(&se);
        while (lnv_platform_poll_event(f.p, &ev)) {
        }
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 480 && gh == 0);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 0 && gh == 660);

        lnv_sdl_set_scale_override_for_test_(parent, 1.0f);
        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
        se.window.windowID = SDL_GetWindowID(psdl);
        SDL_PushEvent(&se);
        while (lnv_platform_poll_event(f.p, &ev)) {
        }
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 320 && gh == 0);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 0 && gh == 440);

        LNV_CHECK_OK(lnv_platform_window_set_min_size(parent, 0, 0));
        LNV_CHECK_OK(lnv_platform_window_set_max_size(parent, 0, 0));
        LNV_CHECK(SDL_GetWindowMinimumSize(psdl, &gw, &gh) && gw == 0 && gh == 0);
        LNV_CHECK(SDL_GetWindowMaximumSize(psdl, &gw, &gh) && gw == 0 && gh == 0);
        lnv_sdl_set_scale_override_for_test_(parent, 0.0f);
    }

    /* Multi-resolution icon (16x16 + 32x32 RGBA8): strict capability vs actual result check (KI-180). */
    {
        uint8_t px16[16u * 16u * 4u];
        uint8_t px32[32u * 32u * 4u];
        LnvPlatformIcon icons[2];
        LnvResult ir;
        memset(px16, 0xCC, sizeof(px16));
        memset(px32, 0x88, sizeof(px32));
        icons[0].width = 16u; icons[0].height = 16u; icons[0].rgba8 = px16;
        icons[1].width = 32u; icons[1].height = 32u; icons[1].rgba8 = px32;
        ir = lnv_platform_window_set_icon(parent, icons, 2u);
        if (cx.window_icon) {
            LNV_CHECK_EQ_INT(ir, LNV_OK);
        } else {
            LNV_CHECK_EQ_INT(ir, LNV_ERR_UNSUPPORTED);
        }
#if defined(_WIN32)
        if (cx.window_icon && ir == LNV_OK) {
            LNV_CHECK_OK(lnv_platform_window_set_icon(parent, NULL, 0u));
        }
#elif defined(__linux__)
        if (cx.window_icon && ir == LNV_OK && strcmp(SDL_GetCurrentVideoDriver(), "x11") == 0) {
            LnvNativeSurface ns;
            memset(&ns, 0, sizeof(ns));
            LNV_CHECK_OK(lnv_platform_window_native_surface(parent, &ns));
            if (ns.kind == LNV_NATIVE_SURFACE_XLIB && ns.display != NULL && ns.window_id != 0u) {
                void *lib = dlopen("libX11.so.6", RTLD_NOLOAD | RTLD_LAZY);
                if (lib == NULL) lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
                LNV_REQUIRE(lib != NULL);
                {
                    typedef unsigned long (*PfnXInternAtom_)(void *, const char *, int);
                    typedef int (*PfnXGetWindowProperty_)(void *, unsigned long, unsigned long, long, long, int,
                                                          unsigned long, unsigned long *, int *, unsigned long *,
                                                          unsigned long *, unsigned char **);
                    typedef int (*PfnXFree_)(void *);
                    void *s_intern = dlsym(lib, "XInternAtom");
                    void *s_get = dlsym(lib, "XGetWindowProperty");
                    void *s_free = dlsym(lib, "XFree");
                    PfnXInternAtom_ p_intern = NULL;
                    PfnXGetWindowProperty_ p_get = NULL;
                    PfnXFree_ p_free = NULL;
                    unsigned long atom;
                    unsigned long actual_type = 0ul, nitems = 0ul, bytes_after = 0ul;
                    int actual_fmt = 0;
                    unsigned char *prop = NULL;
                    memcpy(&p_intern, &s_intern, sizeof(p_intern));
                    memcpy(&p_get, &s_get, sizeof(p_get));
                    memcpy(&p_free, &s_free, sizeof(p_free));
                    LNV_REQUIRE(p_intern != NULL && p_get != NULL && p_free != NULL);
                    atom = p_intern(ns.display, "_NET_WM_ICON", 1);
                    LNV_CHECK(atom != 0ul);
                    if (atom != 0ul) {
                        LNV_CHECK_EQ_INT(p_get(ns.display, (unsigned long)ns.window_id, atom, 0l, 1l, 0,
                                               0ul /* AnyPropertyType */, &actual_type, &actual_fmt, &nitems,
                                               &bytes_after, &prop), 0);
                        LNV_CHECK(actual_type != 0ul && nitems > 0ul);
                        if (prop != NULL) (void)p_free(prop);
                    }
                    LNV_CHECK_OK(lnv_platform_window_set_icon(parent, NULL, 0u));
                    if (atom != 0ul) {
                        actual_type = 0ul; actual_fmt = 0; nitems = 0ul; bytes_after = 0ul; prop = NULL;
                        LNV_CHECK_EQ_INT(p_get(ns.display, (unsigned long)ns.window_id, atom, 0l, 1l, 0,
                                               0ul /* AnyPropertyType */, &actual_type, &actual_fmt, &nitems,
                                               &bytes_after, &prop), 0);
                        LNV_CHECK(actual_type == 0ul && nitems == 0ul);
                        if (prop != NULL) (void)p_free(prop);
                    }
                }
                dlclose(lib);
            }
        }
#endif
    }

    /* Creation vs caps_ex consistency for ALWAYS_ON_TOP (KI-180). */
    {
        LnvPlatformWindowDesc td = lnv_platform_window_desc_default();
        LnvPlatformWindow *top_w = NULL;
        LnvResult tr;
        td.title = "topmost-create";
        td.width = 200;
        td.height = 140;
        td.flags = LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP | LNV_PLATFORM_WINDOW_HIDDEN;
        tr = lnv_platform_window_create(f.p, &td, &top_w);
        if (cx.window_always_on_top) {
            LNV_CHECK_EQ_INT(tr, LNV_OK);
            LNV_REQUIRE(top_w != NULL);
            LNV_CHECK(lnv_platform_window_is_always_on_top(top_w));
            lnv_platform_window_destroy(top_w);
        } else {
            LNV_CHECK_EQ_INT(tr, LNV_ERR_UNSUPPORTED);
            LNV_CHECK(top_w == NULL);
        }
    }

    if (cx.window_always_on_top) {
        LNV_CHECK_OK(lnv_platform_window_set_always_on_top(parent, true));
        LNV_CHECK(lnv_platform_window_is_always_on_top(parent));
        LNV_CHECK_OK(lnv_platform_window_set_always_on_top(parent, false));
        LNV_CHECK(!lnv_platform_window_is_always_on_top(parent));
    } else {
        LNV_CHECK_EQ_INT(lnv_platform_window_set_always_on_top(parent, true), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(!lnv_platform_window_is_always_on_top(parent));
    }

    if (dcount > 0u) {
        uint32_t did = lnv_platform_window_display_id(parent);
        LNV_CHECK(did != 0u || is_wayland);
    }

    /* Child window with parent + modal + utility; verify cycle guard, parent clear clears modal, and parent destroy detaches cleanly. */
    if (cx.window_parent_modal) {
        LnvPlatformWindowDesc cd = lnv_platform_window_desc_default();
        cd.title = "child-modal";
        cd.width = 220;
        cd.height = 140;
        cd.flags = LNV_PLATFORM_WINDOW_UTILITY | LNV_PLATFORM_WINDOW_MODAL | LNV_PLATFORM_WINDOW_HIDDEN;
        cd.parent = parent;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &cd, &child) == LNV_OK && child != NULL);
        /* Ancestor cycle rejected: parent cannot become child of its own child. */
        LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(parent, child), LNV_ERR_INVALID_ARGUMENT);
        /* Clearing parent automatically clears modal state first. */
        LNV_CHECK_OK(lnv_platform_window_set_parent(child, NULL));
        LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(child, true), LNV_ERR_PRECONDITION);
        /* Re-attach parent + modal, then destroy parent FIRST: child must detach safely without UAF. */
        LNV_CHECK_OK(lnv_platform_window_set_parent(child, parent));
        LNV_CHECK_OK(lnv_platform_window_set_modal(child, true));
    } else {
        LnvPlatformWindowDesc cd = lnv_platform_window_desc_default();
        LnvPlatformWindow *bad_c = NULL;
        cd.title = "headless-child-reject";
        cd.width = 180;
        cd.height = 120;
        cd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
        cd.parent = parent;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &cd, &bad_c), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(bad_c == NULL);
    }

    /* 5. Window position & mixed-DPI client<->desktop conversion (incl. negative symmetric rounding & overflow). */
    if (is_wayland) {
        int32_t px = 42, py = 84;
        float fx = 1.25f, fy = 2.5f;
        LNV_CHECK_EQ_INT(lnv_platform_window_get_position(parent, &px, &py), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(px == 42 && py == 84);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_position(parent, 100, 100), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(parent, 10.0f, 20.0f, &px, &py), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(px == 42 && py == 84);
        LNV_CHECK_EQ_INT(lnv_platform_window_desktop_to_client(parent, 100, 200, &fx, &fy), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(fx == 1.25f && fy == 2.5f);
    } else if (cx.window_position) {
        int32_t ox = 0, oy = 0, dx = 0, dy = 0;
        float lx = 0.0f, ly = 0.0f;
        float coord_scale = 1.0f;
        float tol;

        LNV_CHECK_OK(lnv_platform_window_get_position(parent, &ox, &oy));
        /* Derive exact coord_scale via delta of 1000 DIP. */
        {
            int32_t dx0 = 0, dx1000 = 0;
            LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, 0.0f, 0.0f, &dx0, NULL));
            LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, 1000.0f, 0.0f, &dx1000, NULL));
            LNV_CHECK_EQ_INT(dx0, ox);
            coord_scale = (float)(dx1000 - dx0) / 1000.0f;
            LNV_CHECK(coord_scale > 0.0f);
        }
        tol = 0.5f / coord_scale + 1e-4f;

        /* Symmetric half-away-from-zero rounding on positive and negative virtual desktop coordinates.
         * Search even integer bases so exact binary float inputs hit 0-ULP .5 midpoints at any
         * standard scale factor (1.0, 1.25, 1.5, 1.75, 2.0, ...), distinguishing half-away-from-zero
         * from both floor(v + 0.5) and round-half-to-even. */
        {
            int neg_exact_hits = 0, pos_exact_hits = 0;
            int32_t m;
            for (m = -100; m >= -120; m -= 2) {
                double target = (double)m - 0.5;
                float local_x = (float)((target - (double)ox) / (double)coord_scale);
                double exact = (double)ox + (double)local_x * (double)coord_scale;
                if (exact == target) {
                    int32_t got_x = 0;
                    LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, local_x, 0.0f, &got_x, NULL));
                    LNV_CHECK_EQ_INT(got_x, m - 1);
                    neg_exact_hits++;
                }
            }
            for (m = 100; m <= 120; m += 2) {
                double target = (double)m + 0.5;
                float local_x = (float)((target - (double)ox) / (double)coord_scale);
                double exact = (double)ox + (double)local_x * (double)coord_scale;
                if (exact == target) {
                    int32_t got_x = 0;
                    LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, local_x, 0.0f, &got_x, NULL));
                    LNV_CHECK_EQ_INT(got_x, m + 1);
                    pos_exact_hits++;
                }
            }
            LNV_CHECK(neg_exact_hits > 0 && pos_exact_hits > 0);
            /* Sub-half points round toward zero. */
            {
                float lx_neg = (float)((-100.4 - (double)ox) / (double)coord_scale);
                float lx_pos = (float)((100.4 - (double)ox) / (double)coord_scale);
                int32_t gx_neg = 0, gx_pos = 0;
                LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, lx_neg, 0.0f, &gx_neg, NULL));
                LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, lx_pos, 0.0f, &gx_pos, NULL));
                LNV_CHECK_EQ_INT(gx_neg, -100);
                LNV_CHECK_EQ_INT(gx_pos, 100);
            }
        }

        /* LNV_EVENT_WINDOW_MOVED preserves existing DIP semantics (RFC-0026 §2.2). */
        {
            SDL_Event se;
            LnvEvent ev;
            bool saw_moved = false;
            SDL_Window *sw = NULL;
            SDL_Window **wins = SDL_GetWindows(NULL);
            if (wins != NULL) {
                size_t wi;
                for (wi = 0u; wins[wi] != NULL; ++wi) {
                    int wx = 0, wy = 0;
                    if (SDL_GetWindowPosition(wins[wi], &wx, &wy) && wx == ox && wy == oy) {
                        sw = wins[wi];
                        break;
                    }
                }
                SDL_free(wins);
            }
            if (sw != NULL) {
                memset(&se, 0, sizeof(se));
                se.type = SDL_EVENT_WINDOW_MOVED;
                se.window.windowID = SDL_GetWindowID(sw);
                se.window.data1 = 300;
                se.window.data2 = 450;
                SDL_PushEvent(&se);
                while (lnv_platform_poll_event(f.p, &ev)) {
                    if (ev.type == LNV_EVENT_WINDOW_MOVED && ev.window_id == lnv_platform_window_id(parent)) {
                        int32_t exp_x = (int32_t)(300.0f / coord_scale);
                        int32_t exp_y = (int32_t)(450.0f / coord_scale);
                        LNV_CHECK_EQ_INT(ev.u.window.x, exp_x);
                        LNV_CHECK_EQ_INT(ev.u.window.y, exp_y);
                        saw_moved = true;
                        break;
                    }
                }
                LNV_CHECK(saw_moved);
            }
        }

        /* Forward & reverse round-trip error bounds (RFC-0026 §2.2). */
        {
            static const float k_samples[5] = {-250.3f, -12.75f, 0.0f, 37.33f, 512.6f};
            size_t si;
            for (si = 0u; si < 5u; ++si) {
                float sx = k_samples[si], sy = k_samples[4u - si];
                int32_t dxx = 0, dyy = 0;
                LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, sx, sy, &dx, &dy));
                LNV_CHECK_OK(lnv_platform_window_desktop_to_client(parent, dx, dy, &lx, &ly));
                LNV_CHECK(fabsf(lx - sx) <= tol);
                LNV_CHECK(fabsf(ly - sy) <= tol);
                LNV_CHECK_OK(lnv_platform_window_client_to_desktop(parent, lx, ly, &dxx, &dyy));
                LNV_CHECK(abs(dxx - dx) <= 1 && abs(dyy - dy) <= 1);
            }
        }

        /* Non-finite & int32 overflow rejected without touching outputs. */
        dx = 555; dy = 666;
        LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(parent, NAN, 0.0f, &dx, &dy), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(dx == 555 && dy == 666);
        LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(parent, 1e12f, 0.0f, &dx, &dy), LNV_ERR_OVERFLOW);
        LNV_CHECK(dx == 555 && dy == 666);
        LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(parent, -1e12f, 0.0f, &dx, &dy), LNV_ERR_OVERFLOW);
        LNV_CHECK(dx == 555 && dy == 666);
    }

    /* Destroy parent BEFORE child to prove child detachment & clean subsequent destruction. */
    lnv_platform_window_destroy(parent);
    if (child != NULL) {
        SDL_Window *csdl = (SDL_Window *)lnv_sdl_window_handle_(child);
        LNV_CHECK(!child->native_lost);
        LNV_CHECK(csdl != NULL && SDL_GetWindowParent(csdl) == NULL);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(child, true), LNV_ERR_PRECONDITION);
        LNV_CHECK_OK(lnv_platform_window_set_title(child, "detached-child-still-usable"));
        LNV_CHECK_OK(lnv_platform_window_set_min_size(child, 120, 90));
        lnv_platform_window_destroy(child);
    }

    /* Real SDL3 parent-destroy detach failure safety (KI-180): inject modal-clear and
     * parent-clear failures to verify SDL_DestroyWindow's recursive child destruction never
     * leaves a dangling SDL_Window* or causes double-destroy under ASan. */
    if (cx.window_parent_modal) {
        uint32_t mode;
        for (mode = 1u; mode <= 2u; ++mode) {
            LnvPlatformWindow *p2 = NULL, *c2 = NULL;
            LnvPlatformWindowDesc d2 = lnv_platform_window_desc_default();
            d2.title = "sdl3-detach-fail-parent";
            d2.width = 240;
            d2.height = 160;
            d2.flags = LNV_PLATFORM_WINDOW_HIDDEN;
            LNV_REQUIRE(lnv_platform_window_create(f.p, &d2, &p2) == LNV_OK && p2 != NULL);
            d2.title = "sdl3-detach-fail-child";
            d2.parent = p2;
            d2.flags = LNV_PLATFORM_WINDOW_MODAL | LNV_PLATFORM_WINDOW_HIDDEN;
            LNV_REQUIRE(lnv_platform_window_create(f.p, &d2, &c2) == LNV_OK && c2 != NULL);

            lnv_sdl_set_detach_fail_for_test_(f.p, mode);
            lnv_platform_window_destroy(p2);
            lnv_sdl_set_detach_fail_for_test_(f.p, 0u);

            LNV_CHECK(c2->native_lost);
            LNV_CHECK(lnv_sdl_window_handle_(c2) == NULL);
            LNV_CHECK_EQ_INT(lnv_platform_window_set_title(c2, "lost-child"), LNV_ERR_IO);
            LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(c2, 100, 80), LNV_ERR_IO);
            LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(c2, NULL), LNV_ERR_IO);
            LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(c2, false), LNV_ERR_IO);
            lnv_platform_window_destroy(c2);
        }
    }
    sfx_destroy(&f);
}

/* KI-180 (rev 2): real SDL3 deep parent chain (> 256 levels) with non-leaf re-parenting and
 * continuous detach failure must iteratively invalidate every native descendant without hitting
 * 64/256 cutoffs, drop queued events, and avoid dangling SDL_Window* or double-destroy. */
#if defined(__APPLE__)
/* macOS runner WindowServer makes 270 real hidden windows exceed the 300 s CTest timeout (KI-402);
 * iterative teardown is platform-independent and full depth > 256 is covered on Windows and Linux. */
#define LNV_DEEP_CHAIN_LEN 4u
#else
#define LNV_DEEP_CHAIN_LEN 135u
#endif

static void test_deep_parent_chain_detach_failure(void)
{
    SdlFx f;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvPlatformWindow *chain_a[LNV_DEEP_CHAIN_LEN];
    LnvPlatformWindow *chain_b[LNV_DEEP_CHAIN_LEN];
    LnvEvent ev, got;
    uint32_t i;
    const uint32_t last = LNV_DEEP_CHAIN_LEN - 1u;

    SFX_INIT(&f);
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    if (!cx.window_parent_modal) {
        sfx_destroy(&f);
        return;
    }

    for (i = 0u; i < LNV_DEEP_CHAIN_LEN; ++i) {
        LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
        d.title = "sdl3-deep-a";
        d.width = 160;
        d.height = 120;
        d.flags = LNV_PLATFORM_WINDOW_HIDDEN;
        d.parent = (i == 0u) ? NULL : chain_a[i - 1u];
        LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &chain_a[i]) == LNV_OK && chain_a[i] != NULL);
    }
    for (i = 0u; i < LNV_DEEP_CHAIN_LEN; ++i) {
        LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
        d.title = "sdl3-deep-b";
        d.width = 160;
        d.height = 120;
        d.flags = LNV_PLATFORM_WINDOW_HIDDEN;
        d.parent = (i == 0u) ? NULL : chain_b[i - 1u];
        LNV_REQUIRE(lnv_platform_window_create(f.p, &d, &chain_b[i]) == LNV_OK && chain_b[i] != NULL);
    }
    /* Re-parent non-leaf chain_b[0] under chain_a[last] -> 270-level chain on non-macOS (> 256). */
    LNV_REQUIRE(lnv_platform_window_set_parent(chain_b[0], chain_a[last]) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(chain_a[0], chain_b[last]), LNV_ERR_INVALID_ARGUMENT);

    /* Queue pending event for deepest descendant. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_EXPOSED;
    ev.window_id = lnv_platform_window_id(chain_b[last]);
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));

    /* Destroy root while set_parent(NULL) continuously fails. */
    lnv_sdl_set_detach_fail_for_test_(f.p, 2u);
    lnv_platform_window_destroy(chain_a[0]);
    lnv_sdl_set_detach_fail_for_test_(f.p, 0u);

    for (i = 1u; i < LNV_DEEP_CHAIN_LEN; ++i) {
        LNV_CHECK(chain_a[i]->native_lost);
        LNV_CHECK(chain_a[i]->parent == NULL);
        LNV_CHECK(lnv_sdl_window_handle_(chain_a[i]) == NULL);
    }
    for (i = 0u; i < LNV_DEEP_CHAIN_LEN; ++i) {
        LNV_CHECK(chain_b[i]->native_lost);
        LNV_CHECK(chain_b[i]->parent == NULL);
        LNV_CHECK(lnv_sdl_window_handle_(chain_b[i]) == NULL);
    }

    /* Pending event for invalidated deep descendant must not be delivered. */
    while (lnv_platform_poll_event(f.p, &got)) {
        LNV_CHECK(got.window_id != lnv_platform_window_id(chain_b[last]));
    }
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(chain_b[last], "dead-deep"), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(chain_b[last], 100, 80), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(chain_b[last], NULL), LNV_ERR_IO);

    for (i = LNV_DEEP_CHAIN_LEN; i > 0u; --i) lnv_platform_window_destroy(chain_b[i - 1u]);
    for (i = 1u; i < LNV_DEEP_CHAIN_LEN; ++i) lnv_platform_window_destroy(chain_a[i]);
    sfx_destroy(&f);
}

/*
 * T5-PLAT-01 Part 2 (RFC-0026 §2.3): real SDL3 cross-window IME coordination & mixed-DPI
 * candidate rect refresh (Boundary A + Boundary B + fast A -> B -> A + mid-composition destroy).
 */
static void test_cross_window_ime_sdl3(void)
{
    SdlFx f;
    LnvPlatformWindow *wa = NULL, *wb = NULL;
    SDL_Window *sa = NULL, *sb = NULL;
    SDL_WindowID sid_a = 0, sid_b = 0;
    SDL_Event se;
    LnvEvent got;
    SDL_Rect area;
    int cursor_off = -1;
    Uint64 ts_old_sdl = 0;
    uint32_t id_a, id_b;

    SFX_INIT(&f);
    wa = mk_window(&f, 360, 240, LNV_PLATFORM_WINDOW_HIDDEN);
    wb = mk_window(&f, 320, 220, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(wa != NULL && wb != NULL);
    id_a = lnv_platform_window_id(wa);
    id_b = lnv_platform_window_id(wb);
    sa = (SDL_Window *)lnv_sdl_window_handle_(wa);
    sb = (SDL_Window *)lnv_sdl_window_handle_(wb);
    LNV_REQUIRE(sa != NULL && sb != NULL);
    sid_a = SDL_GetWindowID(sa);
    sid_b = SDL_GetWindowID(sb);
    LNV_REQUIRE(sid_a != 0 && sid_b != 0);
    drain(&f);

    /* 1. Inactive window drops SDL TEXT_INPUT / TEXT_EDITING at translation (Boundary B.1). */
    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_INPUT;
    se.text.windowID = sid_a;
    se.text.text = "inactive_sdl_drop";
    LNV_REQUIRE(SDL_PushEvent(&se));
    LNV_CHECK(!wait_for(&f, LNV_EVENT_TEXT_INPUT, 50, &got));

    /* 2. Single active IME window: enabling B stops A cleanly. */
    lnv_sdl_set_scale_override_for_test_(wa, 1.0f);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(100.0f, 50.0f, 2.0f, 20.0f)));
    LNV_CHECK(SDL_TextInputActive(sa));
    LNV_CHECK(!SDL_TextInputActive(sb));
    memset(&area, 0, sizeof(area));
    LNV_CHECK(SDL_GetTextInputArea(sa, &area, &cursor_off));
    LNV_CHECK_EQ_INT(area.x, 100);
    LNV_CHECK_EQ_INT(area.y, 50);
    LNV_CHECK_EQ_INT(area.w, 2);
    LNV_CHECK_EQ_INT(area.h, 20);
    LNV_CHECK_EQ_INT(cursor_off, 0);

    /* 3. Mixed-DPI transition mid-composition (1.0x -> 1.5x -> 2.0x) recalculates SDL_SetTextInputArea
     *    without stopping SDL_TextInputActive or disrupting composition. */
    lnv_sdl_set_scale_override_for_test_(wa, 1.5f);
    SDL_zero(se);
    se.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
    se.window.windowID = sid_a;
    LNV_REQUIRE(SDL_PushEvent(&se));
    drain(&f);
    LNV_CHECK(SDL_TextInputActive(sa));
    memset(&area, 0, sizeof(area));
    LNV_CHECK(SDL_GetTextInputArea(sa, &area, &cursor_off));
    LNV_CHECK_EQ_INT(area.x, 150);
    LNV_CHECK_EQ_INT(area.y, 75);
    LNV_CHECK_EQ_INT(area.w, 3);
    LNV_CHECK_EQ_INT(area.h, 30);

    lnv_sdl_set_scale_override_for_test_(wa, 2.0f);
    SDL_zero(se);
    se.type = SDL_EVENT_WINDOW_MOVED;
    se.window.windowID = sid_a;
    se.window.data1 = 200;
    se.window.data2 = 160;
    LNV_REQUIRE(SDL_PushEvent(&se));
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_WINDOW_MOVED, 500, &got) && got.window_id == id_a);
    LNV_CHECK(SDL_TextInputActive(sa));
    memset(&area, 0, sizeof(area));
    LNV_CHECK(SDL_GetTextInputArea(sa, &area, &cursor_off));
    LNV_CHECK_EQ_INT(area.x, 200);
    LNV_CHECK_EQ_INT(area.y, 100);
    LNV_CHECK_EQ_INT(area.w, 4);
    LNV_CHECK_EQ_INT(area.h, 40);
    lnv_sdl_set_scale_override_for_test_(wa, 0.0f);

    /* 4. Fast A -> B -> A with late SDL event (Boundary B.2: timestamp < text_input_started_ns)
     *    must silently drop the late event and MUST NOT call SDL_StopTextInput(sa)! */
    ts_old_sdl = SDL_GetTicksNS();
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    LNV_CHECK(!SDL_TextInputActive(sa));
    LNV_CHECK(SDL_TextInputActive(sb));

    /* Ensure monotonic clock advances strictly past ts_old_sdl before reopening A. */
    lnv_sleep_ns(2 * LNV_NS_PER_MS);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(40.0f, 60.0f, 2.0f, 18.0f)));
    LNV_CHECK(SDL_TextInputActive(sa));
    LNV_CHECK(!SDL_TextInputActive(sb));

    /* Push stale SDL_EVENT_TEXT_EDITING and SDL_EVENT_TEXT_INPUT carrying ts_old_sdl (< started_ns). */
    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_EDITING;
    se.common.timestamp = ts_old_sdl > 1000000ull ? (ts_old_sdl - 1000000ull) : 1ull;
    se.edit.windowID = sid_a;
    se.edit.text = "stale_sdl_preedit";
    se.edit.start = 0;
    se.edit.length = 5;
    LNV_REQUIRE(SDL_PushEvent(&se));

    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_INPUT;
    se.common.timestamp = ts_old_sdl > 500000ull ? (ts_old_sdl - 500000ull) : 1ull;
    se.text.windowID = sid_a;
    se.text.text = "stale_sdl_commit";
    LNV_REQUIRE(SDL_PushEvent(&se));

    /* Push fresh composition & commit with current SDL timestamp -> must arrive, stale dropped,
     * and SDL_TextInputActive(sa) MUST stay true throughout! */
    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_EDITING;
    se.edit.windowID = sid_a;
    se.edit.text = "fresh_comp";
    se.edit.start = 0;
    se.edit.length = 10;
    LNV_REQUIRE(SDL_PushEvent(&se));

    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_INPUT;
    se.text.windowID = sid_a;
    se.text.text = "fresh_commit";
    LNV_REQUIRE(SDL_PushEvent(&se));

    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_EDITING, 1000, &got));
    LNV_CHECK(got.window_id == id_a && strcmp(got.u.editing.text, "fresh_comp") == 0);
    LNV_CHECK(SDL_TextInputActive(sa));
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_INPUT, 1000, &got));
    LNV_CHECK(got.window_id == id_a && strcmp(got.u.text.text, "fresh_commit") == 0);
    LNV_CHECK(SDL_TextInputActive(sa));

    /* 5. Huge finite caret coordinates clamp safely without float->int UB. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(1e20f, -1e20f, 1e20f, 1e20f)));
    LNV_CHECK(SDL_TextInputActive(sa));

    /* 6. Destroying active IME window mid-composition cleans queue & leaves B intact. */
    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_EDITING;
    se.edit.windowID = sid_a;
    se.edit.text = "destroyed_mid_comp";
    LNV_REQUIRE(SDL_PushEvent(&se));
    lnv_platform_window_destroy(wa);
    wa = NULL;
    while (lnv_platform_poll_event(f.p, &got)) {
        LNV_CHECK(got.window_id != id_a);
    }
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, true, lnv_rect(8.0f, 12.0f, 2.0f, 16.0f)));
    LNV_CHECK(SDL_TextInputActive(sb));
    SDL_zero(se);
    se.type = SDL_EVENT_TEXT_INPUT;
    se.text.windowID = sid_b;
    se.text.text = "after_a_destroyed";
    LNV_REQUIRE(SDL_PushEvent(&se));
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_TEXT_INPUT, 1000, &got));
    LNV_CHECK(got.window_id == id_b && strcmp(got.u.text.text, "after_a_destroyed") == 0);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)));
    lnv_platform_window_destroy(wb);
    sfx_destroy(&f);
}

#if !defined(_WIN32)
static bool mime_list_contains_(const LnvStrBuf *sb, size_t start_off, const char *needle)
{
    size_t pos = start_off;
    while (pos < sb->len) {
        const char *s = sb->data + pos;
        size_t avail = sb->len - pos;
        size_t len = 0u;
        while (len < avail && s[len] != '\0') ++len;
        if (len == strlen(needle) && memcmp(s, needle, len) == 0) return true;
        pos += len + (len < avail ? 1u : 0u);
    }
    return false;
}
#endif

#if defined(LNV_PLATFORM_LINUX)
static const void *SDLCALL sdl3_ext_clip_cb_(void *userdata, const char *mime_type, size_t *size)
{
    LNV_UNUSED(userdata);
    if (mime_type != NULL && strcmp(mime_type, "text/html; charset=utf-8") == 0) {
        *size = 11u;
        return "<b>utf8</b>";
    }
    if (mime_type != NULL && strcmp(mime_type, "Text/HTML") == 0) {
        *size = 11u;
        return "<b>caps</b>";
    }
    *size = 0u;
    return NULL;
}

typedef struct Sdl3ClipReadCap_ {
    bool called;
    LnvResult result;
    char type[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    char body[64];
    size_t size;
} Sdl3ClipReadCap_;

static void sdl3_clip_read_cb_(void *user, LnvResult result, const char *type, const uint8_t *data, size_t size)
{
    Sdl3ClipReadCap_ *cap = (Sdl3ClipReadCap_ *)user;
    cap->called = true;
    cap->result = result;
    cap->size = size;
    if (type != NULL) (void)snprintf(cap->type, sizeof(cap->type), "%s", type);
    else cap->type[0] = '\0';
    if (data != NULL && size > 0u) {
        const size_t n = size < sizeof(cap->body) - 1u ? size : sizeof(cap->body) - 1u;
        memcpy(cap->body, data, n);
        cap->body[n] = '\0';
    } else {
        cap->body[0] = '\0';
    }
}
#endif

static void test_clipboard_mime_sdl3(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-mime");
#else
    const char *ci_env = getenv("CI");
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *w = NULL;
    LnvPlatformCapsEx capex = lnv_platform_caps_ex_default();
    LnvResult r;
    uint8_t *got = NULL;
    size_t got_sz = 0u;

    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1 (no seat, so no clipboard)\n");
        return;
    }
    if (ci_env == NULL || ci_env[0] == '\0') {
        printf("  SKIP: non-Windows MIME clipboard test requires CI=1 to avoid modifying developer clipboard\n");
        return;
    }

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect MIME clipboard conformance";
    r = lnv_platform_create(ctx, &pd, &p);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    LNV_REQUIRE(r == LNV_OK && p != NULL);

    LNV_CHECK_OK(lnv_platform_caps_ex(p, &capex));
    LNV_CHECK(capex.clipboard_mime);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "Lunivect MIME clipboard";
    wd.width = 100;
    wd.height = 100;
    if (lnv_platform_window_create(p, &wd, &w) != LNV_OK || w == NULL) {
        lnv_test_fail(__FILE__, __LINE__, "lnv_platform_window_create(p, &wd, &w) == LNV_OK");
        goto cleanup;
    }
    {
        LnvEvent ev;
        while (lnv_platform_poll_event(p, &ev)) {
        }
    }

    /* 0. text/plain (with or without charset=utf-8) rejects NUL & invalid UTF-8 before touching OS clipboard. */
    {
        static const uint8_t nul_txt[4] = {'a', 0x00u, 'b', 'c'};
        static const uint8_t bad_utf8[2] = {0xFFu, 0xFEu};
        LnvClipboardItem it;
        it.mime_type = "text/plain";
        it.data = nul_txt;
        it.size = sizeof(nul_txt);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &it, 1u), LNV_ERR_INVALID_DATA);
        it.mime_type = "text/plain;charset=utf-8";
        it.data = bad_utf8;
        it.size = sizeof(bad_utf8);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &it, 1u), LNV_ERR_INVALID_DATA);
    }

    /* 1. Eager deep-copy snapshot: caller overwrites and frees source buffers immediately after set_data. */
    {
        static const uint8_t expected_bin[7] = {0x4Cu, 0x00u, 0xFEu, 0xEDu, 0x00u, 0x01u, 0x7Fu};
        static const char expected_txt[] = "Lunivect MIME text";
        uint8_t *src_bin = (uint8_t *)malloc(sizeof(expected_bin));
        char *src_txt = (char *)malloc(sizeof(expected_txt));
        char *src_mime = (char *)malloc(64u);
        LnvClipboardItem items[3];
        if (src_bin == NULL || src_txt == NULL || src_mime == NULL) {
            free(src_bin);
            free(src_txt);
            free(src_mime);
            lnv_test_fail(__FILE__, __LINE__, "malloc source buffers");
            goto cleanup;
        }
        memcpy(src_bin, expected_bin, sizeof(expected_bin));
        memcpy(src_txt, expected_txt, sizeof(expected_txt));
        memcpy(src_mime, "application/x-lunivect-nodes", strlen("application/x-lunivect-nodes") + 1u);

        items[0].mime_type = src_mime;
        items[0].data = src_bin;
        items[0].size = sizeof(expected_bin);
        items[1].mime_type = "TEXT/PLAIN; CHARSET=utf-8";
        items[1].data = (const uint8_t *)src_txt;
        items[1].size = sizeof(expected_txt) - 1u;
        items[2].mime_type = "application/x-empty";
        items[2].data = NULL;
        items[2].size = 0u;

        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, items, 3u));

        /* Poison and free caller buffers before reading back. */
        memset(src_bin, 0xCC, sizeof(expected_bin));
        memset(src_txt, 'X', sizeof(expected_txt));
        memset(src_mime, 'Z', 64u);
        free(src_bin);
        free(src_txt);
        free(src_mime);

        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-lunivect-nodes"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain;charset=utf-8"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "TEXT/PLAIN; CHARSET=utf-8"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-empty"));
        LNV_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-absent"));

        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-lunivect-nodes", &got, &got_sz));
        LNV_CHECK(got != NULL && got_sz == sizeof(expected_bin) && memcmp(got, expected_bin, sizeof(expected_bin)) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz));
        LNV_CHECK(got != NULL && got_sz == sizeof(expected_txt) - 1u && memcmp(got, expected_txt, got_sz) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        got = (uint8_t *)(uintptr_t)0x1u;
        got_sz = 99u;
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-empty", &got, &got_sz));
        LNV_CHECK(got == NULL && got_sz == 0u);
        got = NULL;

        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "application/x-absent", &got, &got_sz), LNV_ERR_NOT_FOUND);
        LNV_CHECK(got == NULL && got_sz == 0u);

        /* list_formats reports canonicalized MIME entries */
        {
            LnvStrBuf flist;
            uint32_t fcnt = 0u;
            lnv_strbuf_init(&flist, &tr.iface);
            LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &flist, &fcnt));
            LNV_CHECK(fcnt >= 2u);
            LNV_CHECK(mime_list_contains_(&flist, 0u, "application/x-lunivect-nodes"));
            LNV_CHECK(mime_list_contains_(&flist, 0u, "application/x-empty"));
            lnv_strbuf_destroy(&flist);
        }
    }

    /* 2. Replacing snapshot releases old snapshot; clear empties clipboard. */
    {
        static const uint8_t v2[4] = {0xDEu, 0xADu, 0xBEu, 0xEFu};
        LnvClipboardItem rep = {"application/x-second", v2, sizeof(v2)};
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &rep, 1u));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-second"));
        LNV_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-lunivect-nodes"));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "application/x-lunivect-nodes", &got, &got_sz),
                         LNV_ERR_NOT_FOUND);
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-second", &got, &got_sz));
        LNV_CHECK(got != NULL && got_sz == sizeof(v2) && memcmp(got, v2, sizeof(v2)) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        LNV_CHECK(!lnv_platform_clipboard_has_format(p, "application/x-second"));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "application/x-second", &got, &got_sz), LNV_ERR_NOT_FOUND);
    }

    /* 2b. Single-item UTF-8 text/plain;charset=utf-8 roundtrip + empty text/plain. */
    {
        static const char single_txt[] = "single-utf8-mime";
        LnvClipboardItem st = {"text/plain;charset=utf-8", (const uint8_t *)single_txt, sizeof(single_txt) - 1u};
        LnvClipboardItem empty_txt = {"text/plain;charset=utf-8", NULL, 0u};
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &st, 1u));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain;charset=utf-8"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain"));
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz));
        LNV_CHECK(got != NULL && got_sz == sizeof(single_txt) - 1u && memcmp(got, single_txt, got_sz) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &empty_txt, 1u));
        got = (uint8_t *)(uintptr_t)0x1u;
        got_sz = 42u;
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz));
        LNV_CHECK(got == NULL && got_sz == 0u);
        got = NULL;
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain"));
        got = (uint8_t *)(uintptr_t)0x1u;
        got_sz = 42u;
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz));
        LNV_CHECK(got == NULL && got_sz == 0u);
        got = NULL;

        {
            LnvClipboardItem empty_plain = {"text/plain", NULL, 0u};
            LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &empty_plain, 1u));
            LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain;charset=utf-8"));
            got = (uint8_t *)(uintptr_t)0x1u;
            got_sz = 42u;
            LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz));
            LNV_CHECK(got == NULL && got_sz == 0u);
            got = NULL;
        }

        /* 2c. Plain-text alias pair: byte-identical merges, differing rejects (35#6). */
        {
            static const uint8_t alias_a[] = "alias-match";
            static const uint8_t alias_b[] = "alias-diff!";
            LnvClipboardItem same[2] = {
                {"text/plain", alias_a, sizeof(alias_a) - 1u},
                {"text/plain;charset=utf-8", alias_a, sizeof(alias_a) - 1u}
            };
            LnvClipboardItem diff[2] = {
                {"text/plain", alias_a, sizeof(alias_a) - 1u},
                {"text/plain;charset=utf-8", alias_b, sizeof(alias_b) - 1u}
            };
            LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, same, 2u));
            LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain;charset=utf-8", &got, &got_sz));
            LNV_CHECK(got != NULL && got_sz == sizeof(alias_a) - 1u && memcmp(got, alias_a, got_sz) == 0);
            lnv_platform_clipboard_free(p, got);
            got = NULL;
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, diff, 2u), LNV_ERR_INVALID_ARGUMENT);
        }

#if defined(LNV_PLATFORM_LINUX)
        /* 2d. External non-canonical MIME spellings (KI-1230): has_format, get_data, and read_async match canonically. */
        {
            static const char *const ext_mimes[2] = {"text/html; charset=utf-8", "Text/HTML"};
            LnvStrBuf flist;
            uint32_t fcnt = 0u;
            Sdl3ClipReadCap_ cap;
            LnvEvent ev;
            LNV_CHECK(SDL_SetClipboardData(sdl3_ext_clip_cb_, NULL, NULL, ext_mimes, 2u));

            lnv_strbuf_init(&flist, &tr.iface);
            LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &flist, &fcnt));
            LNV_CHECK(mime_list_contains_(&flist, 0u, "text/html;charset=utf-8"));
            LNV_CHECK(mime_list_contains_(&flist, 0u, "text/html"));
            lnv_strbuf_destroy(&flist);

            LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/html;charset=utf-8"));
            LNV_CHECK(lnv_platform_clipboard_has_format(p, "TEXT/HTML; CHARSET=utf-8"));
            LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/html"));

            LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/html;charset=utf-8", &got, &got_sz));
            LNV_CHECK(got != NULL && got_sz == 11u && memcmp(got, "<b>utf8</b>", 11u) == 0);
            if (got != NULL) lnv_platform_clipboard_free(p, got);
            got = NULL;

            LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/html", &got, &got_sz));
            LNV_CHECK(got != NULL && got_sz == 11u && memcmp(got, "<b>caps</b>", 11u) == 0);
            if (got != NULL) lnv_platform_clipboard_free(p, got);
            got = NULL;

            memset(&cap, 0, sizeof(cap));
            LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/html;charset=utf-8", sdl3_clip_read_cb_, &cap, NULL));
            while (!cap.called && lnv_platform_wait_event(p, 50 * LNV_NS_PER_MS, &ev)) {}
            LNV_CHECK(cap.called && cap.result == LNV_OK && strcmp(cap.type, "text/html;charset=utf-8") == 0 && strcmp(cap.body, "<b>utf8</b>") == 0);

            memset(&cap, 0, sizeof(cap));
            LNV_CHECK_OK(lnv_platform_clipboard_read_async(p, "text/*", sdl3_clip_read_cb_, &cap, NULL));
            while (!cap.called && lnv_platform_wait_event(p, 50 * LNV_NS_PER_MS, &ev)) {}
            LNV_CHECK(cap.called && cap.result == LNV_OK && cap.size == 11u);
        }
#endif
    }

    /* 3. Leave clipboard populated across lnv_platform_destroy -> zero leaks under tracking allocator,
     *    and on macOS native immediate write persists across platform teardown (KI-404). */
    {
        static const uint8_t tail_bytes[3] = {1u, 2u, 3u};
        LnvClipboardItem tail = {"application/x-teardown-check", tail_bytes, sizeof(tail_bytes)};
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &tail, 1u));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-teardown-check"));
    }

    lnv_platform_window_destroy(w);
    w = NULL;
    lnv_platform_destroy(p);
    p = NULL;

#if defined(__APPLE__)
    /* On macOS, native NSPasteboardItem write persists after lnv_platform_destroy without dangling provider. */
    if (lnv_platform_create(ctx, &pd, &p) == LNV_OK && p != NULL) {
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-teardown-check"));
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-teardown-check", &got, &got_sz));
        LNV_CHECK(got != NULL && got_sz == 3u && got[0] == 1u && got[1] == 2u && got[2] == 3u);
        lnv_platform_clipboard_free(p, got);
        got = NULL;
        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        lnv_platform_destroy(p);
        p = NULL;
    } else {
        lnv_test_fail(__FILE__, __LINE__, "lnv_platform_create(ctx, &pd, &p) == LNV_OK (persistence check)");
    }
#endif

cleanup:
    if (got != NULL && p != NULL) lnv_platform_clipboard_free(p, got);
    if (w != NULL) lnv_platform_window_destroy(w);
    if (p != NULL) lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
#endif
}

/* RFC-0040: files, HTML, and content that is made when it is asked for. Only Windows has it so far. */
static void test_clipboard_files_and_html_win32(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-formats");
#endif
}

static void test_clipboard_offers_win32(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-offers");
#endif
}

static void test_clipboard_reads_win32(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-reads");
#endif
}

static void test_incoming_drops_win32(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-drops");
#endif
}

static void test_drags_out_win32(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-out");
#endif
}

static void test_clipboard_image_sdl3(void)
{
#if defined(_WIN32)
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1\n");
        return;
    }
    run_win32_clip_iso_suite_(L"--suite-image");
#else
    const char *ci_env = getenv("CI");
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *w = NULL;
    LnvClipboardImage img;
    LnvResult r;
    static const uint8_t src_rgba[3 * 2 * 4] = {
        255u, 10u, 20u, 255u,  30u, 255u, 40u, 128u,  50u, 60u, 255u, 0u,
        11u,  22u, 33u, 44u,   55u, 66u,  77u, 88u,   99u, 110u, 121u, 255u
    };
    static const uint8_t png_sig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};

    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1 (no seat, so no clipboard)\n");
        return;
    }
    if (ci_env == NULL || ci_env[0] == '\0') {
        printf("  SKIP: non-Windows image clipboard test requires CI=1 to avoid modifying developer clipboard\n");
        return;
    }

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    pd.app_name = "Lunivect image clipboard conformance";
    r = lnv_platform_create(ctx, &pd, &p);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    LNV_REQUIRE(r == LNV_OK && p != NULL);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "Lunivect image clipboard";
    wd.width = 100;
    wd.height = 100;
    if (lnv_platform_window_create(p, &wd, &w) != LNV_OK || w == NULL) {
        lnv_test_fail(__FILE__, __LINE__, "lnv_platform_window_create(p, &wd, &w) == LNV_OK");
        goto cleanup;
    }
    {
        LnvEvent ev;
        while (lnv_platform_poll_event(p, &ev)) {
        }
    }

    LNV_CHECK_OK(lnv_platform_clipboard_set_image_rgba8(p, 3u, 2u, src_rgba));
    memset(&img, 0, sizeof(img));
    LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
    LNV_CHECK(img.width == 3u && img.height == 2u && img.rgba8 != NULL &&
              memcmp(img.rgba8, src_rgba, sizeof(src_rgba)) == 0);
    lnv_platform_clipboard_free(p, img.rgba8);
    img.rgba8 = NULL;

    {
        LnvClipboardItem png_only = {"image/png", png_sig, sizeof(png_sig)};
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &png_only, 1u));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);
    }

    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_NOT_FOUND);
    LNV_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);

cleanup:
    if (w != NULL) lnv_platform_window_destroy(w);
    if (p != NULL) lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
#endif
}

/* 39#16: lnv_sdl_report_size_ must not update cached last_w/h/pw/ph when queueing RESIZED fails (OOM). */
static void test_report_size_oom(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd;
    SDL_WindowID sid;
    SDL_Event s;
    LnvEvent e;
    LnvResult r;
    int i;
    bool got_resized = false;
    int32_t expected_w = 0, expected_h = 0;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    r = lnv_platform_create(ctx, &pd, &p);
    if (r != LNV_OK) {
        if (!(r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL"))) {
            lnv_test_failf(__FILE__, __LINE__, "no SDL3 platform: %s", lnv_context_last_error(ctx));
        }
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }
    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "Lunivect ReportSize OOM";
    wd.width = 200;
    wd.height = 100;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    sid = only_sdl_window();
    LNV_REQUIRE(sid != 0);

    /* Ensure the event queue starts empty and unallocated; fail allocations while resizing
     * so lnv_platform_queue_event_ returns LNV_ERR_OUT_OF_MEMORY inside lnv_sdl_report_size_. */
    {
        SDL_Window *sw = SDL_GetWindowFromID(sid);
        float scale = 1.0f, density = 1.0f, f = 1.0f;
        int cw = 0, ch = 0;
        LNV_REQUIRE(sw != NULL);
        lnv_tracking_allocator_fail_after(&tr, 0);
        LNV_REQUIRE(lnv_platform_window_set_size(w, 340, 220) == LNV_OK);
        for (i = 0; i < 200; ++i) {
            while (lnv_platform_poll_event(p, &e)) {
            }
            (void)SDL_GetWindowSize(sw, &cw, &ch);
            if (cw != 200 || ch != 100) break;
            lnv_sleep_ns(LNV_NS_PER_MS);
        }
        /* Push one explicit RESIZED event while OOM is still active, then drain. */
        SDL_zero(s);
        s.type = SDL_EVENT_WINDOW_RESIZED;
        s.window.windowID = sid;
        LNV_REQUIRE(SDL_PushEvent(&s));
        while (lnv_platform_poll_event(p, &e)) {
        }
        lnv_tracking_allocator_fail_after(&tr, -1);

        LNV_REQUIRE(cw != 200 || ch != 100);
        scale = SDL_GetWindowDisplayScale(sw);
        density = SDL_GetWindowPixelDensity(sw);
        if (!(scale > 0.0f)) scale = 1.0f;
        if (!(density > 0.0f)) density = 1.0f;
        f = scale / density;
        expected_w = (int32_t)((float)cw / f + 0.5f);
        expected_h = (int32_t)((float)ch / f + 0.5f);
    }

    /* With memory restored, re-reporting the same new size must still emit LNV_EVENT_WINDOW_RESIZED. */
    SDL_zero(s);
    s.type = SDL_EVENT_WINDOW_RESIZED;
    s.window.windowID = sid;
    LNV_REQUIRE(SDL_PushEvent(&s));
    for (i = 0; i < 100 && !got_resized; ++i) {
        while (lnv_platform_poll_event(p, &e)) {
            if (e.type == LNV_EVENT_WINDOW_RESIZED && e.u.window.width == expected_w &&
                e.u.window.height == expected_h) {
                got_resized = true;
            }
        }
        if (!got_resized) lnv_sleep_ns(LNV_NS_PER_MS);
    }
    LNV_CHECK(got_resized);

    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats st;
        lnv_tracking_allocator_stats(&tr, &st);
        LNV_CHECK_EQ_U64(st.live_count, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

static void test_preferred_locales_and_event_sdl3(void)
{
    SdlFx f;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    const char *prev_hint;
    char saved_hint[256];
    bool had_hint = false;
    LnvStrBuf sb;
    uint32_t cnt = 0u;
    SDL_Event s;
    LnvEvent e;

    prev_hint = SDL_GetHint(SDL_HINT_PREFERRED_LOCALES);
    if (prev_hint != NULL) {
        size_t n = strlen(prev_hint);
        if (n >= sizeof(saved_hint)) n = sizeof(saved_hint) - 1u;
        memcpy(saved_hint, prev_hint, n);
        saved_hint[n] = '\0';
        had_hint = true;
    }

    SFX_INIT(&f);
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK(cx.system_locale);

    lnv_strbuf_init(&sb, NULL);
    LNV_CHECK(SDL_SetHint(SDL_HINT_PREFERRED_LOCALES, "ar_EG,en_US,ar_EG"));
    LNV_CHECK_OK(lnv_platform_preferred_locales(f.p, &sb, &cnt));
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK_EQ_U64(sb.len, 12u);
    LNV_CHECK(memcmp(sb.data, "ar-EG\0en-US\0", 12u) == 0);
    LNV_CHECK_EQ_U64(lnv_platform_default_text_direction(f.p), LNV_LOCALE_DIRECTION_RTL);

    sb.len = 0u;
    LNV_CHECK(SDL_SetHint(SDL_HINT_PREFERRED_LOCALES, "ar_Latn_EG,he_IL"));
    LNV_CHECK_OK(lnv_platform_preferred_locales(f.p, &sb, &cnt));
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK(strcmp(sb.data, "ar-Latn-EG") == 0);
    LNV_CHECK_EQ_U64(lnv_platform_default_text_direction(f.p), LNV_LOCALE_DIRECTION_LTR);
    lnv_strbuf_destroy(&sb);

    drain(&f);
    SDL_zero(s);
    s.type = SDL_EVENT_LOCALE_CHANGED;
    LNV_REQUIRE(SDL_PushEvent(&s));
    LNV_CHECK(wait_for(&f, LNV_EVENT_LOCALE_CHANGED, 2000, &e));

    if (had_hint) (void)SDL_SetHint(SDL_HINT_PREFERRED_LOCALES, saved_hint);
    else (void)SDL_ResetHint(SDL_HINT_PREFERRED_LOCALES);
    sfx_destroy(&f);
}

#if defined(_WIN32)
typedef struct Win32SysPrefsWakeArgs_ {
    HWND hwnd;
} Win32SysPrefsWakeArgs_;

static void win32_sysprefs_wake_thread_(void *arg)
{
    Win32SysPrefsWakeArgs_ *a = (Win32SysPrefsWakeArgs_ *)arg;
    lnv_sleep_ns(50 * LNV_NS_PER_MS);
    /* WM_SETTINGCHANGE is sync-only for cross-thread PostMessageW/SendNotifyMessageW (err 1159);
     * WM_DWMCOLORIZATIONCOLORCHANGED triggers the identical dirty + SDL_PushEvent wake path. */
    (void)PostMessageW(a->hwnd, WM_DWMCOLORIZATIONCOLORCHANGED, 0, 0);
}

static HWND win32_find_own_sysprefs_hwnd_(void)
{
    DWORD my_pid = GetCurrentProcessId();
    HWND hw = NULL;
    while ((hw = FindWindowExW(NULL, hw, L"LunivectSysPrefsListener", NULL)) != NULL) {
        DWORD pid = 0u;
        (void)GetWindowThreadProcessId(hw, &pid);
        if (pid == my_pid) return hw;
    }
    return NULL;
}
#endif

#if defined(_WIN32)
/* KI-2111: the regional settings were changed. Windows broadcasts that, often several times; it opens no window here. */
static void test_locale_changed_win32(void)
{
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformCaps caps;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    if (lnv_platform_create(ctx, &pd, &p) != LNV_OK) {
        LNV_CHECK(env_on("LNV_TEST_PLATFORM_OPTIONAL"));
        printf("  SKIP: %s\n", lnv_context_last_error(ctx));
        lnv_context_destroy(ctx);
        return;
    }
    lnv_platform_caps(p, &caps);
    if (strcmp(caps.video_driver, "windows") == 0) {
        static const struct { const WCHAR *what[3]; uint32_t want; } cases[] = {
            {{L"intl", L"intl", L"Intl"}, 1u}, {{L"ImmersiveColorSet", NULL, L"Policy"}, 0u}, {{L"ImmersiveColorSet", L"intl", NULL}, 1u},
        };
        const HWND hwnd = win32_find_own_sysprefs_hwnd_();
        size_t i, k;
        LNV_CHECK(hwnd != NULL);
        for (i = 0u; hwnd != NULL && i < sizeof(cases) / sizeof(cases[0]); ++i) {
            LnvEvent ev;
            uint32_t got = 0u;
            while (lnv_platform_poll_event(p, &ev)) {}
            for (k = 0u; k < 3u; ++k) (void)SendMessageW(hwnd, WM_SETTINGCHANGE, 0, (LPARAM)cases[i].what[k]);
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type != LNV_EVENT_LOCALE_CHANGED) continue;
                LNV_CHECK_EQ_U64(ev.window_id, 0u);
                ++got;
            }
            LNV_CHECK_EQ_U64(got, cases[i].want);
        }
    }
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}
#endif

static void test_system_prefs_smoke_sdl3(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvSystemPrefs prefs = lnv_system_prefs_default();
    uint8_t partial[sizeof(uint32_t) + 4u];
    uint32_t out_sz = 0u;
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    if (lnv_platform_create(ctx, &pd, &p) != LNV_OK) {
        if (env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
            printf("  SKIP: %s\n", lnv_context_last_error(ctx));
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_destroy(&tr);
            return;
        }
        LNV_REQUIRE(false);
    }

    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.system_prefs);

    LNV_CHECK_OK(lnv_platform_system_prefs(p, &prefs));
    LNV_CHECK_EQ_U64(prefs.size, (uint32_t)sizeof(LnvSystemPrefs));
    if ((prefs.known_mask & LNV_SYS_PREF_ACCENT_COLOR_KNOWN) != 0u) {
        LNV_CHECK_EQ_U64(prefs.accent_color.a, 255u);
    }
#if defined(_WIN32)
    {
        LnvPlatformCaps caps;
        lnv_platform_caps(p, &caps);
        if (strcmp(caps.video_driver, "windows") == 0) {
            HWND own_hw;
            DWORD enabled = 1u, cb = (DWORD)sizeof(enabled);
            const bool has = RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                                          L"EnableTransparency", RRF_RT_REG_DWORD, NULL, &enabled, &cb) == ERROR_SUCCESS;
            LNV_CHECK(((prefs.known_mask & LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN) != 0u) == has);
            LNV_CHECK(prefs.reduced_transparency == (enabled == 0u));
            LNV_CHECK((prefs.known_mask & LNV_SYS_PREF_HIGH_CONTRAST_KNOWN) != 0u);
            LNV_CHECK((prefs.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u);
            LNV_CHECK((prefs.known_mask & LNV_SYS_PREF_ACCENT_COLOR_KNOWN) != 0u);
            /* 41#9 / KI-1045: broadcast WM_SETTINGCHANGE wakes idle wait_event promptly via wake_type. */
            own_hw = win32_find_own_sysprefs_hwnd_();
            LNV_REQUIRE(own_hw != NULL);
            {
                LnvEvent ev;
                Win32SysPrefsWakeArgs_ wa;
                LnvThread *wt = NULL;
                int64_t t0, elapsed_ns;
                while (lnv_platform_poll_event(p, &ev)) {}
                wa.hwnd = own_hw;
                LNV_REQUIRE(lnv_thread_create(NULL, win32_sysprefs_wake_thread_, &wa, "sp-wake", &wt) == LNV_OK);
                t0 = lnv_time_now_ns();
                (void)lnv_platform_wait_event(p, 1500 * LNV_NS_PER_MS, &ev);
                elapsed_ns = lnv_time_now_ns() - t0;
                lnv_thread_join(wt);
                LNV_CHECK(elapsed_ns < 500 * LNV_NS_PER_MS);
            }
        }
    }
#endif

    memset(partial, 0xCC, sizeof(partial));
    out_sz = (uint32_t)sizeof(uint32_t);
    memcpy(partial, &out_sz, sizeof(out_sz));
    LNV_CHECK_OK(lnv_platform_system_prefs(p, (LnvSystemPrefs *)partial));
    memcpy(&out_sz, partial, sizeof(out_sz));
    LNV_CHECK_EQ_U64(out_sz, (uint32_t)sizeof(uint32_t));
    LNV_CHECK_EQ_U64(partial[4], 0xCCu);

    lnv_platform_destroy(p);
#if defined(_WIN32)
    /* PR #349 review: verify class unregisters on destroy and second instance receives WM_SETTINGCHANGE. */
    {
        LnvPlatformDesc pd2 = lnv_platform_desc_default();
        LnvPlatform *p2 = NULL;
        WNDCLASSEXW wc;
        HMODULE hmod = NULL;
        void *s1 = NULL, *s2 = NULL;
        HWND hw = NULL;
        pd2.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd2, &p2) == LNV_OK);
        (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                     GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                 (LPCWSTR)(uintptr_t)&lnv_win32_system_prefs_init_, &hmod);
        s1 = lnv_win32_system_prefs_init_(p2, false, 0u);
        LNV_REQUIRE(s1 != NULL);
        hw = FindWindowW(L"LunivectSysPrefsListener", NULL);
        LNV_REQUIRE(hw != NULL);
        LNV_CHECK(!lnv_win32_system_prefs_take_dirty_(s1));
        (void)SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
        LNV_CHECK(lnv_win32_system_prefs_take_dirty_(s1));
        lnv_win32_system_prefs_destroy_(p2, s1);
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = (UINT)sizeof(wc);
        LNV_CHECK(!GetClassInfoExW((HINSTANCE)hmod, L"LunivectSysPrefsListener", &wc));

        s2 = lnv_win32_system_prefs_init_(p2, false, 0u);
        LNV_REQUIRE(s2 != NULL);
        hw = FindWindowW(L"LunivectSysPrefsListener", NULL);
        LNV_REQUIRE(hw != NULL);
        LNV_CHECK(!lnv_win32_system_prefs_take_dirty_(s2));
        (void)SendMessageW(hw, WM_SETTINGCHANGE, 0, 0);
        LNV_CHECK(lnv_win32_system_prefs_take_dirty_(s2));
        lnv_win32_system_prefs_destroy_(p2, s2);
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = (UINT)sizeof(wc);
        LNV_CHECK(!GetClassInfoExW((HINSTANCE)hmod, L"LunivectSysPrefsListener", &wc));

        /* Overlapping instances keep the class registered until the last one is destroyed. */
        s1 = lnv_win32_system_prefs_init_(p2, false, 0u);
        s2 = lnv_win32_system_prefs_init_(p2, false, 0u);
        LNV_REQUIRE(s1 != NULL && s2 != NULL);
        lnv_win32_system_prefs_destroy_(p2, s1);
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = (UINT)sizeof(wc);
        LNV_CHECK(GetClassInfoExW((HINSTANCE)hmod, L"LunivectSysPrefsListener", &wc));
        lnv_win32_system_prefs_destroy_(p2, s2);
        memset(&wc, 0, sizeof(wc));
        wc.cbSize = (UINT)sizeof(wc);
        LNV_CHECK(!GetClassInfoExW((HINSTANCE)hmod, L"LunivectSysPrefsListener", &wc));
        lnv_platform_destroy(p2);
    }
#endif
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static void test_tray_sdl3_lifecycle(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvTrayDesc td = lnv_tray_desc_default();
    LnvPlatformTray *tray = NULL;
    uint8_t px[4 * 4 * 4];
    LnvPlatformIcon icon;
    LnvTrayMenuItem sub[1];
    LnvTrayMenuItem items[4];
    SDL_Tray *sdl_tray;
    SDL_TrayMenu *sdl_menu;
    int entry_count = 0;
    const SDL_TrayEntry **entries;
    LnvEvent ev;
    LnvAllocStats st;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
    if (lnv_platform_create(ctx, &pd, &p) != LNV_OK) {
        if (env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
            printf("  SKIP: %s\n", lnv_context_last_error(ctx));
            lnv_context_destroy(ctx);
            lnv_tracking_allocator_destroy(&tr);
            return;
        }
        LNV_REQUIRE(false);
    }

    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    if (!cx.tray) {
        LNV_CHECK_EQ_INT(lnv_platform_tray_create(p, &td, &tray), LNV_ERR_UNSUPPORTED);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_destroy(&tr);
        return;
    }

    memset(px, 0xCC, sizeof(px));
    icon.width = 4u;
    icon.height = 4u;
    icon.rgba8 = px;
    td.icon = &icon;
    td.tooltip_utf8 = "Lunivect Tray Test";
    LNV_CHECK_OK(lnv_platform_tray_create(p, &td, &tray));
    LNV_REQUIRE(tray != NULL);
    LNV_CHECK(lnv_platform_tray_id(tray) != 0u);

    memset(sub, 0, sizeof(sub));
    sub[0].item_id = 30u;
    sub[0].kind = LNV_TRAY_ITEM_BUTTON;
    sub[0].label_utf8 = "Sub Action";
    sub[0].enabled = true;

    memset(items, 0, sizeof(items));
    items[0].item_id = 10u;
    items[0].kind = LNV_TRAY_ITEM_BUTTON;
    items[0].label_utf8 = "Open";
    items[0].enabled = true;
    items[1].item_id = 20u;
    items[1].kind = LNV_TRAY_ITEM_CHECKBOX;
    items[1].label_utf8 = "Auto";
    items[1].enabled = true;
    items[1].checked = false;
    items[2].kind = LNV_TRAY_ITEM_SEPARATOR;
    items[3].item_id = 40u;
    items[3].kind = LNV_TRAY_ITEM_SUBMENU;
    items[3].label_utf8 = "More";
    items[3].enabled = true;
    items[3].submenu_items = sub;
    items[3].submenu_count = 1u;
    LNV_CHECK_OK(lnv_platform_tray_set_menu(tray, items, 4u));

    /* Verify simulated SDL3 checkbox click emits LNV_EVENT_TRAY_ACTIVATED with toggled state. */
    sdl_tray = (SDL_Tray *)lnv_sdl_tray_handle_for_test_(tray);
    LNV_REQUIRE(sdl_tray != NULL);
    sdl_menu = SDL_GetTrayMenu(sdl_tray);
    LNV_REQUIRE(sdl_menu != NULL);
    entries = SDL_GetTrayEntries(sdl_menu, &entry_count);
    LNV_REQUIRE(entries != NULL && entry_count == 4);
    {
        SDL_TrayEntry *ent = NULL;
        memcpy(&ent, &entries[1], sizeof(ent));
        SDL_ClickTrayEntry(ent);
    }
    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_TRAY_ACTIVATED);
    LNV_CHECK_EQ_U64(ev.window_id, 0u);
    LNV_CHECK_EQ_U64(ev.u.tray.tray_id, lnv_platform_tray_id(tray));
    LNV_CHECK_EQ_U64(ev.u.tray.item_id, 20u);
    LNV_CHECK(ev.u.tray.checked);

    LNV_CHECK_OK(lnv_platform_tray_set_tooltip(tray, NULL));
    LNV_CHECK_OK(lnv_platform_tray_set_icon(tray, NULL));
    LNV_CHECK_OK(lnv_platform_tray_set_menu(tray, NULL, 0u));
    lnv_platform_tray_destroy(tray);

    /* With the defaults: no icon and no tooltip (KI-2126). */
    td = lnv_tray_desc_default();
    tray = NULL;
    LNV_CHECK_OK(lnv_platform_tray_create(p, &td, &tray));
    lnv_platform_tray_destroy(tray);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    LNV_CHECK_EQ_U64(st.live_count, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

#if defined(_WIN32)
static void dnd_mta_thread_fn_(void *user)
{
    LnvResult *out_rc = (LnvResult *)user;
    HRESULT hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvDragDesc dd = lnv_drag_desc_default();
    uint64_t did = 0ull;
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        *out_rc = LNV_ERR_IO;
        return;
    }
    if (lnv_context_create(&cd, &ctx) == LNV_OK) {
        pd.backend = LNV_PLATFORM_BACKEND_SDL3;
        if (lnv_platform_create(ctx, &pd, &p) == LNV_OK) {
            wd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
            wd.width = 64;
            wd.height = 64;
            if (lnv_platform_window_create(p, &wd, &w) == LNV_OK) {
                dd.text_utf8 = "mta-check";
                *out_rc = lnv_platform_start_drag(p, w, &dd, &did);
                lnv_platform_window_destroy(w);
            }
            lnv_platform_destroy(p);
        }
        lnv_context_destroy(ctx);
    }
    if (SUCCEEDED(hr)) CoUninitialize();
}
#endif

#if defined(__linux__) && !defined(__ANDROID__)
typedef unsigned long TstXid_;
typedef unsigned long TstAtom_;
typedef union TstXEvent_ {
    int type;
    struct {
        int type;
        unsigned long serial;
        int send_event;
        void *display;
        TstXid_ window;
        TstAtom_ message_type;
        int format;
        union { char b[20]; short s[10]; long l[5]; } data;
    } xclient;
    struct {
        int type;
        unsigned long serial;
        int send_event;
        void *display;
        TstXid_ requestor;
        TstAtom_ selection;
        TstAtom_ target;
        TstAtom_ property;
        unsigned long time;
    } xselection;
    struct {
        int type;
        unsigned long serial;
        int send_event;
        void *display;
        TstXid_ owner;
        TstXid_ requestor;
        TstAtom_ selection;
        TstAtom_ target;
        TstAtom_ property;
        unsigned long time;
    } xselectionrequest;
    struct {
        int type;
        unsigned long serial;
        int send_event;
        void *display;
        TstXid_ window;
        TstAtom_ atom;
        unsigned long time;
        int state;
    } xproperty;
    long pad[24];
} TstXEvent_;

static bool tst_x11_load_(void *lib, const char *name, void *out)
{
    void *sym = dlsym(lib, name);
    if (sym == NULL) return false;
    memcpy(out, &sym, sizeof(sym));
    return true;
}

typedef struct TstX11ChildInit_ {
    TstXid_ target_win;
    TstXid_ proxied_win;
    TstXid_ proxy_win;
} TstX11ChildInit_;

typedef struct TstX11ChildFn_ {
    int (*close_dpy)(void *);
    TstXid_ (*create_win)(void *, TstXid_, int, int, unsigned int, unsigned int,
                          unsigned int, unsigned long, unsigned long);
    int (*map_win)(void *, TstXid_);
    int (*destroy_win)(void *, TstXid_);
    int (*select_input)(void *, TstXid_, long);
    TstAtom_ (*intern)(void *, const char *, int);
    int (*change_prop)(void *, TstXid_, TstAtom_, TstAtom_, int, int, const unsigned char *, int);
    int (*get_prop)(void *, TstXid_, TstAtom_, long, long, int, TstAtom_,
                    TstAtom_ *, int *, unsigned long *, unsigned long *, unsigned char **);
    int (*convert_sel)(void *, TstAtom_, TstAtom_, TstAtom_, TstXid_, unsigned long);
    int (*send_ev)(void *, TstXid_, int, long, TstXEvent_ *);
    int (*pending)(void *);
    int (*next_ev)(void *, TstXEvent_ *);
    int (*flush)(void *);
    int (*sync)(void *, int);
    int (*free_mem)(void *);
} TstX11ChildFn_;

static bool tst_pipe_write_all_(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0u) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

static bool tst_pipe_read_all_(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len > 0u) {
        ssize_t n = read(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return true;
}

static bool tst_x11_child_wait_ev_(const TstX11ChildFn_ *fn, void *tdpy,
                                   int want_type, TstAtom_ want_msg,
                                   TstXid_ want_prop_win, TstAtom_ want_prop_atom,
                                   TstXEvent_ *out)
{
    int64_t deadline = lnv_time_now_ns() + 2500LL * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < deadline) {
        while (fn->pending(tdpy) > 0) {
            memset(out, 0, sizeof(*out));
            (void)fn->next_ev(tdpy, out);
            if (out->type == want_type) {
                if (want_type == 33 && out->xclient.message_type != want_msg) continue;
                if (want_type == 28 &&
                    (out->xproperty.window != want_prop_win || out->xproperty.atom != want_prop_atom ||
                     out->xproperty.state != 0)) {
                    continue;
                }
                return true;
            }
        }
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    return false;
}

static void tst_x11_fill_large_mime_(uint8_t *buf, size_t len)
{
    size_t i;
    for (i = 0u; i < len; ++i) {
        buf[i] = (uint8_t)((i * 37u + (i >> 8) * 13u + 0x5Au) & 0xFFu);
    }
}

static void tst_x11_child_send_msg_(const TstX11ChildFn_ *fn, void *tdpy,
                                    TstXid_ dst, TstAtom_ mtype,
                                    long l0, long l1, long l2, long l3, long l4)
{
    TstXEvent_ msg;
    memset(&msg, 0, sizeof(msg));
    msg.xclient.type = 33;
    msg.xclient.display = tdpy;
    msg.xclient.window = dst;
    msg.xclient.message_type = mtype;
    msg.xclient.format = 32;
    msg.xclient.data.l[0] = l0;
    msg.xclient.data.l[1] = l1;
    msg.xclient.data.l[2] = l2;
    msg.xclient.data.l[3] = l3;
    msg.xclient.data.l[4] = l4;
    (void)fn->send_ev(tdpy, dst, 0, 0L, &msg);
    (void)fn->sync(tdpy, 0);
}

static int tst_x11_child_main_(int rfd, int wfd, const uint8_t *want_large, size_t want_large_len)
{
    void *lib = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    void *(*p_open)(const char *) = NULL;
    int (*p_screen)(void *) = NULL;
    TstXid_ (*p_root)(void *, int) = NULL;
    TstX11ChildFn_ fn;
    void *tdpy;
    TstXid_ root, target_win, proxied_win, proxy_win, ephem_win, owner_win = 0ul;
    TstAtom_ a_aware, a_proxy, a_enter, a_pos, a_status, a_leave, a_drop, a_fin, a_tlist, a_sel;
    TstAtom_ a_copy, a_link, a_utf8, a_uri, a_custom, a_prop, a_incr;
    long xdnd_ver = 5L;
    TstX11ChildInit_ init;
    TstXEvent_ xev;
    uint8_t step = 0u;
    const char *want_utf8 = "hello\nxdnd";
    const char *want_uri = "file:///tmp/a%20b/%E4%B8%AD%E6%96%87.txt\r\n";

    memset(&fn, 0, sizeof(fn));
    if (lib == NULL) return 10;
    if (!tst_x11_load_(lib, "XOpenDisplay", &p_open) ||
        !tst_x11_load_(lib, "XCloseDisplay", &fn.close_dpy) ||
        !tst_x11_load_(lib, "XDefaultScreen", &p_screen) ||
        !tst_x11_load_(lib, "XRootWindow", &p_root) ||
        !tst_x11_load_(lib, "XCreateSimpleWindow", &fn.create_win) ||
        !tst_x11_load_(lib, "XMapWindow", &fn.map_win) ||
        !tst_x11_load_(lib, "XDestroyWindow", &fn.destroy_win) ||
        !tst_x11_load_(lib, "XSelectInput", &fn.select_input) ||
        !tst_x11_load_(lib, "XInternAtom", &fn.intern) ||
        !tst_x11_load_(lib, "XChangeProperty", &fn.change_prop) ||
        !tst_x11_load_(lib, "XGetWindowProperty", &fn.get_prop) ||
        !tst_x11_load_(lib, "XConvertSelection", &fn.convert_sel) ||
        !tst_x11_load_(lib, "XSendEvent", &fn.send_ev) ||
        !tst_x11_load_(lib, "XPending", &fn.pending) ||
        !tst_x11_load_(lib, "XNextEvent", &fn.next_ev) ||
        !tst_x11_load_(lib, "XFlush", &fn.flush) ||
        !tst_x11_load_(lib, "XSync", &fn.sync) ||
        !tst_x11_load_(lib, "XFree", &fn.free_mem)) {
        return 11;
    }

    tdpy = p_open(NULL);
    if (tdpy == NULL) return 12;
    root = p_root(tdpy, p_screen(tdpy));
    a_aware = fn.intern(tdpy, "XdndAware", 0);
    a_proxy = fn.intern(tdpy, "XdndProxy", 0);
    a_enter = fn.intern(tdpy, "XdndEnter", 0);
    a_pos = fn.intern(tdpy, "XdndPosition", 0);
    a_status = fn.intern(tdpy, "XdndStatus", 0);
    a_leave = fn.intern(tdpy, "XdndLeave", 0);
    a_drop = fn.intern(tdpy, "XdndDrop", 0);
    a_fin = fn.intern(tdpy, "XdndFinished", 0);
    a_tlist = fn.intern(tdpy, "XdndTypeList", 0);
    a_sel = fn.intern(tdpy, "XdndSelection", 0);
    a_copy = fn.intern(tdpy, "XdndActionCopy", 0);
    a_link = fn.intern(tdpy, "XdndActionLink", 0);
    a_utf8 = fn.intern(tdpy, "UTF8_STRING", 0);
    a_uri = fn.intern(tdpy, "text/uri-list", 0);
    a_custom = fn.intern(tdpy, "application/x-lnv-xdnd-test", 0);
    a_prop = fn.intern(tdpy, "LNV_XDND_RECV", 0);
    a_incr = fn.intern(tdpy, "INCR", 0);

    target_win = fn.create_win(tdpy, root, 20, 20, 200u, 200u, 0u, 0ul, 0ul);
    proxied_win = fn.create_win(tdpy, root, 260, 20, 200u, 200u, 0u, 0ul, 0ul);
    proxy_win = fn.create_win(tdpy, root, 500, 20, 16u, 16u, 0u, 0ul, 0ul);
    if (target_win == 0ul || proxied_win == 0ul || proxy_win == 0ul) return 13;

    (void)fn.select_input(tdpy, target_win, 0x400000L /* PropertyChangeMask */);
    (void)fn.change_prop(tdpy, target_win, a_aware, 4ul, 32, 0,
                         (const unsigned char *)&xdnd_ver, 1);
    (void)fn.change_prop(tdpy, proxied_win, a_aware, 4ul, 32, 0,
                         (const unsigned char *)&xdnd_ver, 1);
    (void)fn.change_prop(tdpy, proxied_win, a_proxy, 33ul /* XA_WINDOW */, 32, 0,
                         (const unsigned char *)&proxy_win, 1);
    (void)fn.change_prop(tdpy, proxy_win, a_proxy, 33ul /* XA_WINDOW */, 32, 0,
                         (const unsigned char *)&proxy_win, 1);
    (void)fn.map_win(tdpy, target_win);
    (void)fn.map_win(tdpy, proxied_win);
    (void)fn.map_win(tdpy, proxy_win);
    (void)fn.sync(tdpy, 0);

    init.target_win = target_win;
    init.proxied_win = proxied_win;
    init.proxy_win = proxy_win;
    if (!tst_pipe_write_all_(wfd, &init, sizeof(init))) return 14;

    /* ---- Drag 1: >3 types, Status, wheel scroll ignored, Drop, INCR > 256 KiB,
     *      forged BadAtom, destroyed requestor, idle wait_event(-1) wake on XdndFinished ---- */
    if (!tst_pipe_read_all_(rfd, &owner_win, sizeof(owner_win))) return 20;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_enter, 0ul, 0ul, &xev)) return 21;
    if ((unsigned long)xev.xclient.data.l[0] != owner_win) return 22;
    if ((unsigned long)((xev.xclient.data.l[1] >> 24) & 0xFFL) != 5ul) return 23;
    if ((xev.xclient.data.l[1] & 1L) == 0L) return 24;
    {
        TstAtom_ actual_type = 0ul;
        int actual_fmt = 0;
        unsigned long nitems = 0ul, after = 0ul;
        unsigned char *prop = NULL;
        if (fn.get_prop(tdpy, owner_win, a_tlist, 0L, 32L, 0, 4ul,
                        &actual_type, &actual_fmt, &nitems, &after, &prop) != 0 || prop == NULL) {
            return 25;
        }
        fn.free_mem(prop);
        if (nitems < 7ul) return 26;
    }
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_pos, 0ul, 0ul, &xev)) return 27;
    if ((unsigned long)xev.xclient.data.l[4] != a_copy) return 28;
    tst_x11_child_send_msg_(&fn, tdpy, owner_win, a_status,
                            (long)target_win, 1L, 0L, 0L, (long)a_copy);
    step = 1u;
    if (!tst_pipe_write_all_(wfd, &step, 1u)) return 29;

    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_drop, 0ul, 0ul, &xev)) return 30;
    if ((unsigned long)xev.xclient.data.l[0] != owner_win) return 31;

    /* Normal UTF8_STRING & text/uri-list. */
    {
        const TstAtom_ req_targets[2] = {a_utf8, a_uri};
        size_t ti;
        for (ti = 0u; ti < 2u; ++ti) {
            TstAtom_ actual_type = 0ul;
            int actual_fmt = 0;
            unsigned long nitems = 0ul, after = 0ul;
            unsigned char *prop = NULL;
            const char *want = (ti == 0u) ? want_utf8 : want_uri;
            (void)fn.convert_sel(tdpy, a_sel, req_targets[ti], a_prop, target_win, 1060ul + ti);
            (void)fn.flush(tdpy);
            if (!tst_x11_child_wait_ev_(&fn, tdpy, 31, 0ul, 0ul, 0ul, &xev)) return 32;
            if (xev.xselection.property != a_prop) return 33;
            if (fn.get_prop(tdpy, target_win, a_prop, 0L, 1024L, 1, 0ul,
                            &actual_type, &actual_fmt, &nitems, &after, &prop) != 0 || prop == NULL) {
                return 34;
            }
            if (nitems != strlen(want) || memcmp(prop, want, strlen(want)) != 0) {
                fn.free_mem(prop);
                return 35;
            }
            fn.free_mem(prop);
        }
    }

    /* Large 320 KiB custom MIME via ICCCM INCR. */
    {
        TstAtom_ actual_type = 0ul;
        int actual_fmt = 0;
        unsigned long nitems = 0ul, after = 0ul;
        unsigned char *prop = NULL;
        uint8_t *got = (uint8_t *)malloc(want_large_len + 1u);
        size_t got_len = 0u;
        uint32_t chunks = 0u;
        if (got == NULL) return 36;
        (void)fn.convert_sel(tdpy, a_sel, a_custom, a_prop, target_win, 1070ul);
        (void)fn.flush(tdpy);
        if (!tst_x11_child_wait_ev_(&fn, tdpy, 31, 0ul, 0ul, 0ul, &xev)) {
            free(got);
            return 37;
        }
        if (xev.xselection.property != a_prop) {
            free(got);
            return 38;
        }
        if (fn.get_prop(tdpy, target_win, a_prop, 0L, 16L, 1, 0ul,
                        &actual_type, &actual_fmt, &nitems, &after, &prop) != 0 || prop == NULL) {
            free(got);
            return 39;
        }
        fn.free_mem(prop);
        if (actual_type != a_incr) {
            free(got);
            return 40;
        }
        while (chunks < 64u) {
            if (!tst_x11_child_wait_ev_(&fn, tdpy, 28, 0ul, target_win, a_prop, &xev)) {
                free(got);
                return 41;
            }
            prop = NULL;
            if (fn.get_prop(tdpy, target_win, a_prop, 0L, 1048576L, 1, 0ul,
                            &actual_type, &actual_fmt, &nitems, &after, &prop) != 0) {
                free(got);
                return 42;
            }
            if (nitems == 0ul) {
                if (prop != NULL) fn.free_mem(prop);
                break;
            }
            if (prop == NULL || got_len + (size_t)nitems > want_large_len) {
                if (prop != NULL) fn.free_mem(prop);
                free(got);
                return 43;
            }
            memcpy(got + got_len, prop, (size_t)nitems);
            got_len += (size_t)nitems;
            chunks++;
            fn.free_mem(prop);
        }
        if (chunks < 2u || got_len != want_large_len || memcmp(got, want_large, want_large_len) != 0) {
            free(got);
            return 44;
        }
        free(got);
    }

    /* Forged SelectionRequest with invalid target atom (BadAtom) must not crash/exit source. */
    {
        TstXEvent_ bad_req;
        memset(&bad_req, 0, sizeof(bad_req));
        bad_req.xselectionrequest.type = 30 /* SelectionRequest */;
        bad_req.xselectionrequest.display = tdpy;
        bad_req.xselectionrequest.owner = owner_win;
        bad_req.xselectionrequest.requestor = target_win;
        bad_req.xselectionrequest.selection = a_sel;
        bad_req.xselectionrequest.target = (TstAtom_)0x00DEAD99ul;
        bad_req.xselectionrequest.property = a_prop;
        bad_req.xselectionrequest.time = 1080ul;
        (void)fn.send_ev(tdpy, owner_win, 0, 0L, &bad_req);
        (void)fn.sync(tdpy, 0);
        if (!tst_x11_child_wait_ev_(&fn, tdpy, 31, 0ul, 0ul, 0ul, &xev)) return 45;
        if (xev.xselection.property != 0ul) return 46;
    }

    /* Requestor destroyed right after SelectionRequest (BadWindow) must not crash/exit source. */
    ephem_win = fn.create_win(tdpy, root, 0, 0, 8u, 8u, 0u, 0ul, 0ul);
    if (ephem_win == 0ul) return 47;
    (void)fn.convert_sel(tdpy, a_sel, a_utf8, a_prop, ephem_win, 1081ul);
    (void)fn.destroy_win(tdpy, ephem_win);
    (void)fn.sync(tdpy, 0);

    /* Tell parent we are done with SelectionRequests so it blocks in wait_event(-1). */
    step = 2u;
    if (!tst_pipe_write_all_(wfd, &step, 1u)) return 48;
    lnv_sleep_ns(80 * LNV_NS_PER_MS);
    tst_x11_child_send_msg_(&fn, tdpy, owner_win, a_fin, (long)target_win, 1L, (long)a_copy, 0L, 0L);

    /* ---- Drag 2: disallowed XdndStatus action (Link when COPY|MOVE allowed) -> XdndLeave ---- */
    if (!tst_pipe_read_all_(rfd, &owner_win, sizeof(owner_win))) return 50;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_enter, 0ul, 0ul, &xev)) return 51;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_pos, 0ul, 0ul, &xev)) return 52;
    tst_x11_child_send_msg_(&fn, tdpy, owner_win, a_status,
                            (long)target_win, 1L, 0L, 0L, (long)a_link);
    step = 3u;
    if (!tst_pipe_write_all_(wfd, &step, 1u)) return 53;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_leave, 0ul, 0ul, &xev)) return 54;

    /* ---- Drag 3: cancel during waiting_finished keeps XdndSelection alive + disallowed Finished ---- */
    if (!tst_pipe_read_all_(rfd, &owner_win, sizeof(owner_win))) return 60;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_enter, 0ul, 0ul, &xev)) return 61;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_pos, 0ul, 0ul, &xev)) return 62;
    tst_x11_child_send_msg_(&fn, tdpy, owner_win, a_status,
                            (long)target_win, 1L, 0L, 0L, (long)a_copy);
    step = 4u;
    if (!tst_pipe_write_all_(wfd, &step, 1u)) return 63;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_drop, 0ul, 0ul, &xev)) return 64;
    step = 5u;
    if (!tst_pipe_write_all_(wfd, &step, 1u)) return 65;
    if (!tst_pipe_read_all_(rfd, &step, 1u)) return 66; /* parent called cancel_drag */
    {
        TstAtom_ actual_type = 0ul;
        int actual_fmt = 0;
        unsigned long nitems = 0ul, after = 0ul;
        unsigned char *prop = NULL;
        (void)fn.convert_sel(tdpy, a_sel, a_utf8, a_prop, target_win, 2060ul);
        (void)fn.flush(tdpy);
        if (!tst_x11_child_wait_ev_(&fn, tdpy, 31, 0ul, 0ul, 0ul, &xev)) return 67;
        if (xev.xselection.property != a_prop) return 68;
        if (fn.get_prop(tdpy, target_win, a_prop, 0L, 1024L, 1, 0ul,
                        &actual_type, &actual_fmt, &nitems, &after, &prop) != 0 || prop == NULL) {
            return 69;
        }
        if (nitems != strlen(want_utf8) || memcmp(prop, want_utf8, strlen(want_utf8)) != 0) {
            fn.free_mem(prop);
            return 70;
        }
        fn.free_mem(prop);
    }
    /* Ensure no XdndLeave arrived while waiting_finished. */
    (void)fn.sync(tdpy, 0);
    while (fn.pending(tdpy) > 0) {
        memset(&xev, 0, sizeof(xev));
        (void)fn.next_ev(tdpy, &xev);
        if (xev.type == 33 && xev.xclient.message_type == a_leave) return 71;
    }
    /* Reply XdndFinished with disallowed Link action. */
    tst_x11_child_send_msg_(&fn, tdpy, owner_win, a_fin, (long)target_win, 1L, (long)a_link, 0L, 0L);

    /* ---- Drag 4: XdndProxy receives messages addressed to proxied_win ---- */
    if (!tst_pipe_read_all_(rfd, &owner_win, sizeof(owner_win))) return 80;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_enter, 0ul, 0ul, &xev)) return 81;
    if (xev.xclient.window != proxied_win) return 82;
    if ((unsigned long)xev.xclient.data.l[0] != owner_win) return 83;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_pos, 0ul, 0ul, &xev)) return 84;
    if (xev.xclient.window != proxied_win) return 85;
    step = 6u;
    if (!tst_pipe_write_all_(wfd, &step, 1u)) return 86;
    if (!tst_x11_child_wait_ev_(&fn, tdpy, 33, a_leave, 0ul, 0ul, &xev)) return 87;
    if (xev.xclient.window != proxied_win) return 88;

    (void)fn.destroy_win(tdpy, target_win);
    (void)fn.destroy_win(tdpy, proxied_win);
    (void)fn.destroy_win(tdpy, proxy_win);
    (void)fn.close_dpy(tdpy);
    return 0;
}

static bool tst_x11_pump_until_byte_(LnvPlatform *p, int rfd, uint8_t want)
{
    int64_t deadline = lnv_time_now_ns() + 3000LL * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < deadline) {
        struct pollfd pfd;
        while (lnv_platform_poll_event(p, &ev)) {
        }
        pfd.fd = rfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN) != 0) {
            uint8_t b = 0u;
            if (!tst_pipe_read_all_(rfd, &b, 1u)) return false;
            return b == want;
        }
        lnv_sleep_ns(2 * LNV_NS_PER_MS);
    }
    return false;
}

static void test_linux_x11_xdnd_v5_ipc_(SdlFx *f, LnvTrackingAllocator *tr)
{
    const size_t large_len = 320u * 1024u;
    uint8_t *large_raw = (uint8_t *)malloc(large_len);
    int p2c[2] = {-1, -1};
    int c2p[2] = {-1, -1};
    pid_t pid;
    TstX11ChildInit_ init;
    LnvPlatformWindow *src;
    void *xstate;
    const char *files[1] = {"/tmp/a b/\xE4\xB8\xAD\xE6\x96\x87.txt"};
    LnvClipboardItem mime;
    LnvDragDesc dd = lnv_drag_desc_default();
    uint64_t did = 0ull, did2 = 0ull, did3 = 0ull, did4 = 0ull;
    TstXid_ owner_win;
    LnvEvent ev;
    uint8_t step = 0u;
    bool got_complete = false;
    int status = 0;
    LnvAllocStats ast;

    LNV_REQUIRE(large_raw != NULL);
    tst_x11_fill_large_mime_(large_raw, large_len);
    LNV_REQUIRE(pipe(p2c) == 0 && pipe(c2p) == 0);
    pid = fork();
    LNV_REQUIRE(pid >= 0);
    if (pid == 0) {
        int crc;
        close(p2c[1]);
        close(c2p[0]);
        crc = tst_x11_child_main_(p2c[0], c2p[1], large_raw, large_len);
        close(p2c[0]);
        close(c2p[1]);
        free(large_raw);
        _exit(crc);
    }
    close(p2c[0]);
    close(c2p[1]);

    memset(&init, 0, sizeof(init));
    LNV_REQUIRE(tst_pipe_read_all_(c2p[0], &init, sizeof(init)));

    src = mk_window(f, 64, 64, LNV_PLATFORM_WINDOW_HIDDEN);
    LNV_REQUIRE(src != NULL);
    xstate = lnv_sdl_drag_state_for_test_(f->p);
    LNV_REQUIRE(xstate != NULL);
    lnv_x11_drag_set_no_grab_for_test_(xstate, true);

    memset(&mime, 0, sizeof(mime));
    mime.mime_type = "application/x-lnv-xdnd-test";
    mime.data = large_raw;
    mime.size = large_len;
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.text_utf8 = "hello\nxdnd";
    dd.file_paths_utf8 = files;
    dd.file_count = 1u;
    dd.mime_items = &mime;
    dd.mime_count = 1u;

    /* Drag 1: full multi-process drop + wheel scroll ignored + INCR + BadAtom + BadWindow + idle wake. */
    LNV_CHECK_OK(lnv_platform_start_drag(f->p, src, &dd, &did));
    LNV_CHECK(did != 0ull);
    owner_win = (TstXid_)lnv_x11_drag_owner_window_(xstate);
    LNV_REQUIRE(owner_win != 0ul);
    LNV_REQUIRE(tst_pipe_write_all_(p2c[1], &owner_win, sizeof(owner_win)));
    lnv_x11_drag_dispatch_motion_for_test_(xstate, 100, 100, 1000ul);
    LNV_REQUIRE(tst_x11_pump_until_byte_(f->p, c2p[0], 1u));

    /* Wheel scroll and non-drag button releases must NOT drop or cancel the drag. */
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 4u, 1010ul);
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 5u, 1020ul);
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 3u, 1030ul);
    lnv_sleep_ns(15 * LNV_NS_PER_MS);
    while (lnv_platform_poll_event(f->p, &ev)) {
        LNV_CHECK(ev.type != LNV_EVENT_DRAG_OUT_COMPLETE);
    }

    /* Release primary button (1) -> XdndDrop. */
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 1050ul);
    LNV_REQUIRE(tst_x11_pump_until_byte_(f->p, c2p[0], 2u));

    /* Idle wait_event(-1) must wake promptly when child sends XdndFinished. */
    {
        int64_t t0 = lnv_time_now_ns();
        got_complete = false;
        while (lnv_time_now_ns() - t0 < 1500LL * LNV_NS_PER_MS) {
            if (lnv_platform_wait_event(f->p, -1, &ev) && ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) {
                got_complete = true;
                break;
            }
        }
        LNV_CHECK(lnv_time_now_ns() - t0 < 1000LL * LNV_NS_PER_MS);
    }
    LNV_REQUIRE(got_complete);
    LNV_CHECK_EQ_U64(ev.window_id, 0u);
    LNV_CHECK_EQ_U64(ev.u.drag_out.drag_id, did);
    LNV_CHECK_EQ_U64(ev.u.drag_out.action, LNV_DRAG_ACTION_COPY);
    LNV_CHECK_EQ_INT(ev.u.drag_out.result, LNV_OK);
    LNV_CHECK(ev.u.drag_out.accepted);

    /* Drag 2: disallowed XdndStatus action (Link) -> release cancels and sends XdndLeave. */
    LNV_CHECK_OK(lnv_platform_start_drag(f->p, src, &dd, &did2));
    owner_win = (TstXid_)lnv_x11_drag_owner_window_(xstate);
    LNV_REQUIRE(tst_pipe_write_all_(p2c[1], &owner_win, sizeof(owner_win)));
    lnv_x11_drag_dispatch_motion_for_test_(xstate, 100, 100, 2000ul);
    LNV_REQUIRE(tst_x11_pump_until_byte_(f->p, c2p[0], 3u));
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 2050ul);
    got_complete = false;
    while (lnv_platform_poll_event(f->p, &ev)) {
        if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) {
            got_complete = true;
            LNV_CHECK_EQ_U64(ev.u.drag_out.drag_id, did2);
            LNV_CHECK(!ev.u.drag_out.accepted);
            LNV_CHECK_EQ_U64(ev.u.drag_out.action, LNV_DRAG_ACTION_NONE);
        }
    }
    LNV_CHECK(got_complete);

    /* Drag 3: cancel_drag during waiting_finished keeps selection alive; disallowed Finished -> NONE. */
    dd.allowed_actions = LNV_DRAG_ACTION_COPY;
    LNV_CHECK_OK(lnv_platform_start_drag(f->p, src, &dd, &did3));
    owner_win = (TstXid_)lnv_x11_drag_owner_window_(xstate);
    LNV_REQUIRE(tst_pipe_write_all_(p2c[1], &owner_win, sizeof(owner_win)));
    lnv_x11_drag_dispatch_motion_for_test_(xstate, 100, 100, 3000ul);
    LNV_REQUIRE(tst_x11_pump_until_byte_(f->p, c2p[0], 4u));
    lnv_x11_drag_dispatch_release_button_for_test_(xstate, 1u, 3050ul);
    LNV_REQUIRE(tst_x11_pump_until_byte_(f->p, c2p[0], 5u));
    LNV_CHECK_OK(lnv_platform_cancel_drag(f->p, did3));
    step = 1u;
    LNV_REQUIRE(tst_pipe_write_all_(p2c[1], &step, 1u));
    {
        int64_t deadline = lnv_time_now_ns() + 1500LL * LNV_NS_PER_MS;
        got_complete = false;
        while (lnv_time_now_ns() < deadline) {
            if (lnv_platform_wait_event(f->p, 50 * LNV_NS_PER_MS, &ev) &&
                ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) {
                got_complete = true;
                break;
            }
        }
    }
    LNV_REQUIRE(got_complete);
    LNV_CHECK_EQ_U64(ev.u.drag_out.drag_id, did3);
    LNV_CHECK(!ev.u.drag_out.accepted);
    LNV_CHECK_EQ_U64(ev.u.drag_out.action, LNV_DRAG_ACTION_NONE);

    /* Drag 4: XdndProxy window receives Enter/Position/Leave addressed to proxied_win. */
    LNV_CHECK_OK(lnv_platform_start_drag(f->p, src, &dd, &did4));
    owner_win = (TstXid_)lnv_x11_drag_owner_window_(xstate);
    LNV_REQUIRE(tst_pipe_write_all_(p2c[1], &owner_win, sizeof(owner_win)));
    lnv_x11_drag_dispatch_motion_for_test_(xstate, 360, 100, 4000ul);
    LNV_REQUIRE(tst_x11_pump_until_byte_(f->p, c2p[0], 6u));
    LNV_CHECK_OK(lnv_platform_cancel_drag(f->p, did4));
    got_complete = false;
    while (lnv_platform_poll_event(f->p, &ev)) {
        if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE) {
            got_complete = true;
            LNV_CHECK_EQ_U64(ev.u.drag_out.drag_id, did4);
            LNV_CHECK(!ev.u.drag_out.accepted);
        }
    }
    LNV_CHECK(got_complete);

    close(p2c[1]);
    close(c2p[0]);
    LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
    LNV_CHECK(WIFEXITED(status));
    LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);

    free(large_raw);
    lnv_x11_drag_set_no_grab_for_test_(xstate, false);
    lnv_platform_window_destroy(src);
    lnv_tracking_allocator_stats(tr, &ast);
    LNV_UNUSED(ast);
}

/* Real-grab XI2 end-to-end test against an actual GTK3 drop-target window using XTest input
 * injection (no_grab_for_test=false): covers text, file URI list, wheel scroll during drag,
 * and Escape cancellation (RFC-0026 §4.2). Loads GTK3/GDK3/GObject/GLib/Xtst via dlopen so
 * there is zero new link or header dependency. */
typedef struct TstGtkTargetEntry_ {
    char *target;
    unsigned int flags;
    unsigned int info;
} TstGtkTargetEntry_;

typedef struct TstGtkInit_ {
    unsigned long xid;
    int x, y;
    int w, h;
} TstGtkInit_;

typedef struct TstGtkMsg_ {
    uint32_t info;
    uint32_t len;
    char data[512];
} TstGtkMsg_;

typedef struct TstGtkXWinAttr_ {
    int x, y;
    int width, height;
    int border_width;
    int depth;
    void *visual;
    unsigned long root;
    int cls;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    unsigned long colormap;
    int map_installed;
    int map_state;
    unsigned char pad[128];
} TstGtkXWinAttr_;

static int g_tst_gtk_wfd_ = -1;
static const unsigned char *(*g_tst_gtk_sel_data_)(void *sel) = NULL;
static int (*g_tst_gtk_sel_len_)(void *sel) = NULL;

static void tst_gtk_on_data_received_(void *widget, void *ctx, int x, int y, void *sel,
                                      unsigned int info, unsigned int tm, void *user)
{
    TstGtkMsg_ msg;
    const unsigned char *bytes = NULL;
    int n = 0;
    LNV_UNUSED(widget);
    LNV_UNUSED(ctx);
    LNV_UNUSED(x);
    LNV_UNUSED(y);
    LNV_UNUSED(tm);
    LNV_UNUSED(user);
    memset(&msg, 0, sizeof(msg));
    if (g_tst_gtk_sel_data_ != NULL && g_tst_gtk_sel_len_ != NULL && sel != NULL) {
        bytes = g_tst_gtk_sel_data_(sel);
        n = g_tst_gtk_sel_len_(sel);
    }
    msg.info = info;
    if (bytes != NULL && n > 0) {
        size_t copy_n = (size_t)n;
        if (copy_n > sizeof(msg.data) - 1u) copy_n = sizeof(msg.data) - 1u;
        memcpy(msg.data, bytes, copy_n);
        msg.len = (uint32_t)copy_n;
    }
    if (g_tst_gtk_wfd_ >= 0) {
        (void)tst_pipe_write_all_(g_tst_gtk_wfd_, &msg, sizeof(msg));
    }
}

static int tst_gtk_child_main_(int rfd, int wfd)
{
    void *lgtk, *lgdk, *lgobj, *lglib, *lx11;
    int (*p_gtk_init_check)(int *, char ***) = NULL;
    void *(*p_win_new)(int) = NULL;
    void (*p_win_set_title)(void *, const char *) = NULL;
    void (*p_win_set_size)(void *, int, int) = NULL;
    void (*p_win_move)(void *, int, int) = NULL;
    void (*p_show_all)(void *) = NULL;
    void *(*p_get_win)(void *) = NULL;
    void (*p_drag_dest_set)(void *, int, TstGtkTargetEntry_ *, int, int) = NULL;
    unsigned long (*p_gdk_xid)(void *) = NULL;
    unsigned long (*p_sig_conn)(void *, const char *,
                                void (*)(void *, void *, int, int, void *, unsigned int, unsigned int, void *),
                                void *, void *, int) = NULL;
    int (*p_main_iter)(void *, int) = NULL;
    void *(*p_xopen)(const char *) = NULL;
    int (*p_xclose)(void *) = NULL;
    unsigned long (*p_xroot)(void *) = NULL;
    int (*p_xattr)(void *, unsigned long, TstGtkXWinAttr_ *) = NULL;
    int (*p_xtrans)(void *, unsigned long, unsigned long, int, int, int *, int *, unsigned long *) = NULL;
    unsigned long (*p_xintern)(void *, const char *, int) = NULL;
    int (*p_xgetprop)(void *, unsigned long, unsigned long, long, long, int, unsigned long,
                      unsigned long *, int *, unsigned long *, unsigned long *, unsigned char **) = NULL;
    int (*p_xfree)(void *) = NULL;
    void *win;
    void *gdk_win;
    void *dpy;
    char t0[] = "text/uri-list";
    char t1[] = "text/plain;charset=utf-8";
    char t2[] = "UTF8_STRING";
    TstGtkTargetEntry_ targets[3];
    TstGtkInit_ init;
    TstGtkXWinAttr_ wa;
    unsigned long child_dummy = 0ul;
    unsigned long xdnd_aware_atom = 0ul;
    bool ready = false;
    int64_t end_ns;

    /* Force GTK3 onto X11 even when WAYLAND_DISPLAY is present (WSLg / XWayland). */
    (void)setenv("GDK_BACKEND", "x11", 1);
    lgtk = dlopen("libgtk-3.so.0", RTLD_LAZY | RTLD_LOCAL);
    lgdk = dlopen("libgdk-3.so.0", RTLD_LAZY | RTLD_LOCAL);
    lgobj = dlopen("libgobject-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    lglib = dlopen("libglib-2.0.so.0", RTLD_LAZY | RTLD_LOCAL);
    lx11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (lgtk == NULL || lgdk == NULL || lgobj == NULL || lglib == NULL || lx11 == NULL) {
        return 77;
    }
    if (!tst_x11_load_(lgtk, "gtk_init_check", &p_gtk_init_check) ||
        !tst_x11_load_(lgtk, "gtk_window_new", &p_win_new) ||
        !tst_x11_load_(lgtk, "gtk_window_set_title", &p_win_set_title) ||
        !tst_x11_load_(lgtk, "gtk_window_set_default_size", &p_win_set_size) ||
        !tst_x11_load_(lgtk, "gtk_window_move", &p_win_move) ||
        !tst_x11_load_(lgtk, "gtk_widget_show_all", &p_show_all) ||
        !tst_x11_load_(lgtk, "gtk_widget_get_window", &p_get_win) ||
        !tst_x11_load_(lgtk, "gtk_drag_dest_set", &p_drag_dest_set) ||
        !tst_x11_load_(lgtk, "gtk_selection_data_get_data", &g_tst_gtk_sel_data_) ||
        !tst_x11_load_(lgtk, "gtk_selection_data_get_length", &g_tst_gtk_sel_len_) ||
        !tst_x11_load_(lgdk, "gdk_x11_window_get_xid", &p_gdk_xid) ||
        !tst_x11_load_(lgobj, "g_signal_connect_data", &p_sig_conn) ||
        !tst_x11_load_(lglib, "g_main_context_iteration", &p_main_iter) ||
        !tst_x11_load_(lx11, "XOpenDisplay", &p_xopen) ||
        !tst_x11_load_(lx11, "XCloseDisplay", &p_xclose) ||
        !tst_x11_load_(lx11, "XDefaultRootWindow", &p_xroot) ||
        !tst_x11_load_(lx11, "XGetWindowAttributes", &p_xattr) ||
        !tst_x11_load_(lx11, "XTranslateCoordinates", &p_xtrans) ||
        !tst_x11_load_(lx11, "XInternAtom", &p_xintern) ||
        !tst_x11_load_(lx11, "XGetWindowProperty", &p_xgetprop) ||
        !tst_x11_load_(lx11, "XFree", &p_xfree)) {
        return 77;
    }
    if (!p_gtk_init_check(NULL, NULL)) {
        return 77;
    }

    g_tst_gtk_wfd_ = wfd;
    win = p_win_new(0); /* GTK_WINDOW_TOPLEVEL */
    if (win == NULL) return 2;
    p_win_set_title(win, "lnv-gtk3-dnd-target");
    p_win_set_size(win, 260, 260);
    p_win_move(win, 460, 120);
    targets[0].target = t0; targets[0].flags = 0u; targets[0].info = 1u;
    targets[1].target = t1; targets[1].flags = 0u; targets[1].info = 2u;
    targets[2].target = t2; targets[2].flags = 0u; targets[2].info = 3u;
    p_drag_dest_set(win, 7 /* GTK_DEST_DEFAULT_ALL */, targets, 3, 2 | 4 /* COPY | MOVE */);
    (void)p_sig_conn(win, "drag-data-received", tst_gtk_on_data_received_, NULL, NULL, 0);
    p_show_all(win);

    dpy = p_xopen(NULL);
    if (dpy == NULL) return 3;
    xdnd_aware_atom = p_xintern(dpy, "XdndAware", 0);
    memset(&init, 0, sizeof(init));
    memset(&wa, 0, sizeof(wa));

    /* Deterministic readiness handshake (KI-1002): wait until the GTK3 window is actually mapped
     * (IsViewable) AND XdndAware is published on the X11 window before signaling the parent. */
    end_ns = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < end_ns) {
        while (p_main_iter(NULL, 0)) {}
        gdk_win = p_get_win(win);
        if (gdk_win != NULL) {
            unsigned long xid = p_gdk_xid(gdk_win);
            if (xid != 0ul && p_xattr(dpy, xid, &wa) != 0 &&
                wa.map_state == 2 && wa.width > 0 && wa.height > 0 && xdnd_aware_atom != 0ul) {
                unsigned long actual_type = 0ul, nitems = 0ul, bytes_after = 0ul;
                int actual_fmt = 0;
                unsigned char *prop = NULL;
                int prc = p_xgetprop(dpy, xid, xdnd_aware_atom, 0L, 1L, 0, 0ul /* AnyPropertyType */,
                                     &actual_type, &actual_fmt, &nitems, &bytes_after, &prop);
                if (prop != NULL) (void)p_xfree(prop);
                if (prc == 0 && actual_type != 0ul && nitems >= 1ul) {
                    init.xid = xid;
                    (void)p_xtrans(dpy, init.xid, p_xroot(dpy), 0, 0, &init.x, &init.y, &child_dummy);
                    init.w = wa.width;
                    init.h = wa.height;
                    ready = true;
                    break;
                }
            }
        }
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    (void)p_xclose(dpy);
    if (!ready) return 6;
    if (!tst_pipe_write_all_(wfd, &init, sizeof(init))) return 5;

    for (;;) {
        struct pollfd pfds[1];
        pfds[0].fd = rfd;
        pfds[0].events = POLLIN;
        pfds[0].revents = 0;
        while (p_main_iter(NULL, 0)) {}
        if (poll(pfds, 1, 5) > 0) {
            uint8_t cmd = 0u;
            if (read(rfd, &cmd, 1u) != 1 || cmd == 0u) break;
        }
    }
    return 0;
}

static void tst_gtk_pump_ms_cap_(LnvPlatform *p, int ms, uint64_t drag_id,
                                 bool *io_got_comp, LnvEvent *io_comp)
{
    int64_t end_ns = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < end_ns) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (drag_id != 0ull && io_got_comp != NULL && io_comp != NULL &&
                ev.type == LNV_EVENT_DRAG_OUT_COMPLETE && ev.u.drag_out.drag_id == drag_id) {
                *io_got_comp = true;
                *io_comp = ev;
            }
        }
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
}

static void tst_gtk_pump_ms_(LnvPlatform *p, int ms)
{
    tst_gtk_pump_ms_cap_(p, ms, 0ull, NULL, NULL);
}

static bool tst_gtk_poll_msg_(int fd, TstGtkMsg_ *out_msg)
{
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN) != 0) {
        return tst_pipe_read_all_(fd, out_msg, sizeof(*out_msg));
    }
    return false;
}

typedef struct TstXtestApi_ {
    void *(*xopen)(const char *);
    int (*xclose)(void *);
    int (*xflush)(void *);
    unsigned long (*xroot)(void *);
    int (*xmove)(void *, unsigned long, int, int);
    int (*xattr)(void *, unsigned long, TstGtkXWinAttr_ *);
    int (*xtrans)(void *, unsigned long, unsigned long, int, int, int *, int *, unsigned long *);
    unsigned int (*xkeysym)(void *, unsigned long);
    int (*xt_motion)(void *, int, int, int, unsigned long);
    int (*xt_button)(void *, unsigned int, int, unsigned long);
    int (*xt_key)(void *, unsigned int, int, unsigned long);
} TstXtestApi_;

static void tst_gtk_wait_drag_complete_(LnvPlatform *p, int c2p_fd, int sx, int sy, int tx, int ty,
                                        const TstXtestApi_ *api, void *tdpy,
                                        const LnvDragDesc *dd, LnvPlatformWindow *src,
                                        bool do_wheel, bool do_esc,
                                        bool *out_got_comp, LnvEvent *out_comp,
                                        bool *out_got_msg, TstGtkMsg_ *out_msg)
{
    int64_t deadline;
    uint64_t drag_id = 0ull;
    bool got_down = false, got_move = false;
    bool got_comp = false, got_msg = false;
    LnvEvent ev;
    int step;

    *out_got_comp = false;
    *out_got_msg = false;
    memset(out_comp, 0, sizeof(*out_comp));
    memset(out_msg, 0, sizeof(*out_msg));

    /* Drain stale events before pressing button 1. */
    while (lnv_platform_poll_event(p, &ev)) {}
    (void)api->xt_motion(tdpy, -1, sx, sy, 0ul);
    (void)api->xflush(tdpy);
    tst_gtk_pump_ms_(p, 80);

    /* Real XTest button press -> establishes SDL3's XI2 implicit grab. */
    (void)api->xt_button(tdpy, 1u, 1, 0ul);
    (void)api->xflush(tdpy);
    deadline = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
    while (!got_down && lnv_time_now_ns() < deadline) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_POINTER_DOWN && ev.u.pointer.button == LNV_BUTTON_LEFT) {
                got_down = true;
            }
        }
        if (!got_down) lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK(got_down);

    /* Move past drag threshold before calling start_drag (real grab, NO no_grab_for_test!). */
    (void)api->xt_motion(tdpy, -1, sx + 20, sy, 0ul);
    (void)api->xflush(tdpy);
    deadline = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
    while (!got_move && lnv_time_now_ns() < deadline) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_POINTER_MOVE) got_move = true;
        }
        if (!got_move) lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK(got_move);

    LNV_CHECK_OK(lnv_platform_start_drag(p, src, dd, &drag_id));
    LNV_CHECK(drag_id != 0ull);

    for (step = 1; step <= 4; ++step) {
        int mx = sx + 20 + ((tx - (sx + 20)) * step) / 4;
        int my = sy + ((ty - sy) * step) / 4;
        (void)api->xt_motion(tdpy, -1, mx, my, 0ul);
        (void)api->xflush(tdpy);
        tst_gtk_pump_ms_cap_(p, 60, drag_id, &got_comp, out_comp);
    }

    if (do_wheel) {
        unsigned int wb;
        for (wb = 4u; wb <= 5u; ++wb) {
            (void)api->xt_button(tdpy, wb, 1, 0ul);
            (void)api->xflush(tdpy);
            tst_gtk_pump_ms_cap_(p, 30, drag_id, &got_comp, out_comp);
            (void)api->xt_button(tdpy, wb, 0, 0ul);
            (void)api->xflush(tdpy);
            tst_gtk_pump_ms_cap_(p, 30, drag_id, &got_comp, out_comp);
        }
        LNV_CHECK(!got_comp); /* wheel scroll during drag must not end the drag */
    }

    if (do_esc) {
        unsigned int esc_kc = api->xkeysym(tdpy, 65307ul);
        LNV_CHECK(esc_kc != 0u);
        (void)api->xt_key(tdpy, esc_kc, 1, 0ul);
        (void)api->xflush(tdpy);
        tst_gtk_pump_ms_cap_(p, 60, drag_id, &got_comp, out_comp);
        (void)api->xt_key(tdpy, esc_kc, 0, 0ul);
        (void)api->xflush(tdpy);
        tst_gtk_pump_ms_cap_(p, 150, drag_id, &got_comp, out_comp);
    }

    (void)api->xt_button(tdpy, 1u, 0, 0ul);
    (void)api->xflush(tdpy);

    deadline = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
    while (lnv_time_now_ns() < deadline) {
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_DRAG_OUT_COMPLETE && ev.u.drag_out.drag_id == drag_id) {
                got_comp = true;
                *out_comp = ev;
            }
        }
        if (!got_msg && tst_gtk_poll_msg_(c2p_fd, out_msg)) {
            got_msg = true;
        }
        if (got_comp && (do_esc || got_msg)) break;
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    if (do_esc) {
        /* Wait briefly to confirm GTK3 never receives data after Escape cancellation. */
        int64_t quiet_end = lnv_time_now_ns() + 150LL * LNV_NS_PER_MS;
        while (!got_msg && lnv_time_now_ns() < quiet_end) {
            if (tst_gtk_poll_msg_(c2p_fd, out_msg)) got_msg = true;
            else lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
    }
    *out_got_comp = got_comp;
    *out_got_msg = got_msg;
}

static void test_linux_x11_xi2_gtk3_xtest_(SdlFx *f)
{
    void *lx11, *lxtst;
    TstXtestApi_ api;
    int p2c[2] = {-1, -1};
    int c2p[2] = {-1, -1};
    pid_t pid;
    TstGtkInit_ ginit;
    LnvPlatformWindow *src = NULL;
    void *xstate = NULL;
    void *tdpy = NULL;
    SDL_Window *sdl_win;
    unsigned long src_xid = 0ul;
    TstGtkXWinAttr_ wa;
    int sx0 = 0, sy0 = 0;
    unsigned long dummy = 0ul;
    int sx, sy, tx, ty;
    char tmp_path[128];
    char want_uri[192];
    const char *files[1];
    int tmp_fd;
    LnvDragDesc dd;
    bool got_comp = false, got_msg = false;
    LnvEvent comp;
    TstGtkMsg_ msg;
    uint8_t quit_cmd = 0u;
    int status = 0;
    int64_t deadline;

    memset(&api, 0, sizeof(api));
    lx11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    lxtst = dlopen("libXtst.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (lx11 == NULL || lxtst == NULL ||
        !tst_x11_load_(lx11, "XOpenDisplay", &api.xopen) ||
        !tst_x11_load_(lx11, "XCloseDisplay", &api.xclose) ||
        !tst_x11_load_(lx11, "XFlush", &api.xflush) ||
        !tst_x11_load_(lx11, "XDefaultRootWindow", &api.xroot) ||
        !tst_x11_load_(lx11, "XMoveWindow", &api.xmove) ||
        !tst_x11_load_(lx11, "XGetWindowAttributes", &api.xattr) ||
        !tst_x11_load_(lx11, "XTranslateCoordinates", &api.xtrans) ||
        !tst_x11_load_(lx11, "XKeysymToKeycode", &api.xkeysym) ||
        !tst_x11_load_(lxtst, "XTestFakeMotionEvent", &api.xt_motion) ||
        !tst_x11_load_(lxtst, "XTestFakeButtonEvent", &api.xt_button) ||
        !tst_x11_load_(lxtst, "XTestFakeKeyEvent", &api.xt_key)) {
        printf("  SKIP x11 xi2 gtk3 xtest: libXtst.so.6 unavailable\n");
        return;
    }

    LNV_REQUIRE(pipe(p2c) == 0 && pipe(c2p) == 0);
    pid = fork();
    LNV_REQUIRE(pid >= 0);
    if (pid == 0) {
        int rc;
        close(p2c[1]);
        close(c2p[0]);
        rc = tst_gtk_child_main_(p2c[0], c2p[1]);
        close(p2c[0]);
        close(c2p[1]);
        _exit(rc);
    }
    close(p2c[0]);
    close(c2p[1]);

    memset(&ginit, 0, sizeof(ginit));
    {
        struct pollfd rpfd;
        rpfd.fd = c2p[0];
        rpfd.events = POLLIN;
        rpfd.revents = 0;
        if (poll(&rpfd, 1, 7000) <= 0 || !tst_pipe_read_all_(c2p[0], &ginit, sizeof(ginit))) {
            close(p2c[1]);
            close(c2p[0]);
            (void)waitpid(pid, &status, 0);
            if (WIFEXITED(status) && WEXITSTATUS(status) == 77) {
                printf("  SKIP x11 xi2 gtk3 xtest: libgtk-3.so.0 / X11 GTK unavailable\n");
                return;
            }
            LNV_CHECK(false && "GTK3 drop-target child failed during startup");
            return;
        }
    }

    tdpy = api.xopen(NULL);
    LNV_REQUIRE(tdpy != NULL);
    src = mk_window(f, 200, 200, 0u);
    LNV_REQUIRE(src != NULL);
    xstate = lnv_sdl_drag_state_for_test_(f->p);
    LNV_REQUIRE(xstate != NULL);
    lnv_x11_drag_set_no_grab_for_test_(xstate, false);

    sdl_win = (SDL_Window *)lnv_sdl_window_handle_(src);
    LNV_REQUIRE(sdl_win != NULL);
    src_xid = (unsigned long)SDL_GetNumberProperty(SDL_GetWindowProperties(sdl_win),
                                                    SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0);
    LNV_REQUIRE(src_xid != 0ul);
    (void)api.xmove(tdpy, src_xid, 80, 120);
    (void)api.xflush(tdpy);

    deadline = lnv_time_now_ns() + 5000LL * LNV_NS_PER_MS;
    memset(&wa, 0, sizeof(wa));
    while (lnv_time_now_ns() < deadline) {
        tst_gtk_pump_ms_(f->p, 20);
        if (api.xattr(tdpy, src_xid, &wa) != 0 && wa.map_state == 2) {
            (void)api.xtrans(tdpy, src_xid, api.xroot(tdpy), 0, 0, &sx0, &sy0, &dummy);
            break;
        }
    }
    LNV_REQUIRE(wa.map_state == 2);
    sx = sx0 + wa.width / 2;
    sy = sy0 + wa.height / 2;
    tx = ginit.x + ginit.w / 2;
    ty = ginit.y + ginit.h / 2;

    /* 1. Text drag with real XI2 grab. */
    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.text_utf8 = "hello-xi2-gtk3";
    tst_gtk_wait_drag_complete_(f->p, c2p[0], sx, sy, tx, ty, &api, tdpy, &dd, src,
                                false, false, &got_comp, &comp, &got_msg, &msg);
    LNV_CHECK(got_comp);
    LNV_CHECK(comp.u.drag_out.accepted);
    LNV_CHECK_EQ_U64(comp.u.drag_out.action, LNV_DRAG_ACTION_COPY);
    LNV_CHECK(got_msg);
    LNV_CHECK(strcmp(msg.data, "hello-xi2-gtk3") == 0);

    /* 2. File URI list drag with real XI2 grab (0600 temp file to satisfy CodeQL). */
    (void)snprintf(tmp_path, sizeof(tmp_path), "/tmp/lnv_xi2_dnd_XXXXXX");
    tmp_fd = mkstemp(tmp_path);
    LNV_REQUIRE(tmp_fd >= 0);
    LNV_REQUIRE(write(tmp_fd, "xi2", 3u) == 3);
    (void)close(tmp_fd);
    (void)snprintf(want_uri, sizeof(want_uri), "file://%s\r\n", tmp_path);
    files[0] = tmp_path;
    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.file_paths_utf8 = files;
    dd.file_count = 1u;
    tst_gtk_wait_drag_complete_(f->p, c2p[0], sx, sy, tx, ty, &api, tdpy, &dd, src,
                                false, false, &got_comp, &comp, &got_msg, &msg);
    LNV_CHECK(got_comp);
    LNV_CHECK(comp.u.drag_out.accepted);
    LNV_CHECK_EQ_U64(comp.u.drag_out.action, LNV_DRAG_ACTION_COPY);
    LNV_CHECK(got_msg);
    LNV_CHECK(strcmp(msg.data, want_uri) == 0);
    (void)unlink(tmp_path);

    /* 3. Wheel scroll during drag must not abort; drop still delivers payload. */
    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.text_utf8 = "wheel-still-drops";
    tst_gtk_wait_drag_complete_(f->p, c2p[0], sx, sy, tx, ty, &api, tdpy, &dd, src,
                                true, false, &got_comp, &comp, &got_msg, &msg);
    LNV_CHECK(got_comp);
    LNV_CHECK(comp.u.drag_out.accepted);
    LNV_CHECK(got_msg);
    LNV_CHECK(strcmp(msg.data, "wheel-still-drops") == 0);

    /* 4. Escape cancels the drag; GTK3 receives no payload. */
    dd = lnv_drag_desc_default();
    dd.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    dd.text_utf8 = "esc-cancelled";
    tst_gtk_wait_drag_complete_(f->p, c2p[0], sx, sy, tx, ty, &api, tdpy, &dd, src,
                                false, true, &got_comp, &comp, &got_msg, &msg);
    LNV_CHECK(got_comp);
    LNV_CHECK(!comp.u.drag_out.accepted);
    LNV_CHECK_EQ_U64(comp.u.drag_out.action, LNV_DRAG_ACTION_NONE);
    LNV_CHECK(!got_msg);

    (void)tst_pipe_write_all_(p2c[1], &quit_cmd, 1u);
    close(p2c[1]);
    close(c2p[0]);
    LNV_REQUIRE(waitpid(pid, &status, 0) == pid);
    LNV_CHECK(WIFEXITED(status));
    LNV_CHECK_EQ_INT(WEXITSTATUS(status), 0);

    (void)api.xclose(tdpy);
    lnv_platform_window_destroy(src);
}
#endif

static void test_outgoing_dnd_native_contract(void)
{
#if defined(_WIN32)
    LnvDragPayload_ pl;
    char text[] = "hi\nlnv";
    char path1[] = "C:\\Temp\\one.txt";
    char *paths[1];
    uint8_t custom_bytes[4] = {0xDEu, 0x00u, 0xADu, 0xBEu};
    uint8_t dup_plain[] = "ignored";
    uint8_t preview_px[4u * 4u * 4u];
    LnvDragMimeItem_ mimes[2];
    void *shell;
    IDataObject *dobj;
    IEnumFORMATETC *en = NULL;
    FORMATETC fmt, enum_fmt;
    STGMEDIUM med;
    UINT cf_custom, cf_dup_plain;
    ULONG enum_count = 0u, fetched = 0u;
    uint32_t extra_count = 0u;
    HRESULT ihr;
    int32_t prev_hr;
    LnvResult mta_rc = LNV_OK;
    LnvThread *th = NULL;

    /* 1. Verify IDataObject serves CF_UNICODETEXT (LF->CRLF), CF_HDROP, and raw MIME,
     *    and skips duplicate text/plain;charset=utf-8 when text_utf8 is already provided. */
    memset(&pl, 0, sizeof(pl));
    pl.allowed_actions = LNV_DRAG_ACTION_COPY;
    pl.text_utf8 = text;
    pl.text_bytes = sizeof(text);
    pl.conv = lnv_clip_conv_();
    paths[0] = path1;
    pl.file_paths = paths;
    pl.file_count = 1u;
    memset(mimes, 0, sizeof(mimes));
    strcpy(mimes[0].canon_mime, "application/x-lnv-dnd-test");
    mimes[0].data = custom_bytes;
    mimes[0].size = sizeof(custom_bytes);
    strcpy(mimes[1].canon_mime, "text/plain;charset=utf-8");
    mimes[1].data = dup_plain;
    mimes[1].size = sizeof(dup_plain) - 1u;
    pl.mimes = mimes;
    pl.mime_count = 2u;
    memset(preview_px, 0x80u, sizeof(preview_px));
    pl.preview_w = 4u;
    pl.preview_h = 4u;
    pl.preview_rgba8 = preview_px;
    pl.preview_bytes = sizeof(preview_px);
    pl.preview_hotspot_x_dip = 1;
    pl.preview_hotspot_y_dip = 2;

    shell = lnv_win32_drag_create_shell_for_test_(&pl);
    LNV_REQUIRE(shell != NULL);
    dobj = (IDataObject *)shell;

    cf_dup_plain = RegisterClipboardFormatA("text/plain;charset=utf-8");
    if (cf_dup_plain != 0u) {
        memset(&fmt, 0, sizeof(fmt));
        fmt.cfFormat = (CLIPFORMAT)cf_dup_plain;
        fmt.dwAspect = DVASPECT_CONTENT;
        fmt.lindex = -1;
        fmt.tymed = TYMED_HGLOBAL;
        LNV_CHECK(IDataObject_QueryGetData(dobj, &fmt) == DV_E_FORMATETC);
    }

    /* 1b. Verify IDragSourceHelper::InitializeFromBitmap succeeds and stores helper formats via SetData. */
    ihr = OleInitialize(NULL);
    prev_hr = lnv_win32_drag_attach_preview_for_test_(shell, &pl, 1.5f, &extra_count);
    LNV_CHECK(SUCCEEDED((HRESULT)prev_hr));
    LNV_CHECK(extra_count > 0u);
    if (SUCCEEDED(IDataObject_EnumFormatEtc(dobj, DATADIR_GET, &en)) && en != NULL) {
        while (IEnumFORMATETC_Next(en, 1u, &enum_fmt, &fetched) == S_OK && fetched == 1u) {
            enum_count++;
        }
        IEnumFORMATETC_Release(en);
    }
    LNV_CHECK_EQ_U64(enum_count, 3u + (uint64_t)extra_count);

    memset(&fmt, 0, sizeof(fmt));
    fmt.cfFormat = CF_UNICODETEXT;
    fmt.dwAspect = DVASPECT_CONTENT;
    fmt.lindex = -1;
    fmt.tymed = TYMED_HGLOBAL;
    memset(&med, 0, sizeof(med));
    LNV_CHECK(SUCCEEDED(IDataObject_GetData(dobj, &fmt, &med)));
    {
        const WCHAR *ws = (const WCHAR *)GlobalLock(med.hGlobal);
        LNV_REQUIRE(ws != NULL);
        LNV_CHECK(wcscmp(ws, L"hi\r\nlnv") == 0);
        GlobalUnlock(med.hGlobal);
        ReleaseStgMedium(&med);
    }

    fmt.cfFormat = CF_HDROP;
    memset(&med, 0, sizeof(med));
    LNV_CHECK(SUCCEEDED(IDataObject_GetData(dobj, &fmt, &med)));
    {
        const DROPFILES *df = (const DROPFILES *)GlobalLock(med.hGlobal);
        const WCHAR *fp;
        LNV_REQUIRE(df != NULL && df->fWide);
        fp = (const WCHAR *)((const uint8_t *)df + df->pFiles);
        LNV_CHECK(wcscmp(fp, L"C:\\Temp\\one.txt") == 0);
        GlobalUnlock(med.hGlobal);
        ReleaseStgMedium(&med);
    }

    cf_custom = RegisterClipboardFormatA("application/x-lnv-dnd-test");
    LNV_REQUIRE(cf_custom != 0u);
    fmt.cfFormat = (CLIPFORMAT)cf_custom;
    memset(&med, 0, sizeof(med));
    LNV_CHECK(SUCCEEDED(IDataObject_GetData(dobj, &fmt, &med)));
    {
        const uint8_t *raw = (const uint8_t *)GlobalLock(med.hGlobal);
        LNV_REQUIRE(raw != NULL);
        LNV_CHECK(memcmp(raw, custom_bytes, sizeof(custom_bytes)) == 0);
        GlobalUnlock(med.hGlobal);
        ReleaseStgMedium(&med);
    }

    /* 2. After unbinding payload under lock, readers get DV_E_FORMATETC safely. */
    lnv_win32_drag_unbind_shell_for_test_(shell);
    fmt.cfFormat = CF_UNICODETEXT;
    LNV_CHECK(IDataObject_QueryGetData(dobj, &fmt) == DV_E_FORMATETC);
    memset(&med, 0, sizeof(med));
    LNV_CHECK(IDataObject_GetData(dobj, &fmt, &med) == DV_E_FORMATETC);
    lnv_win32_drag_release_shell_for_test_(shell);
    if (SUCCEEDED(ihr)) OleUninitialize();

    /* 2b. Post-DoDragDrop button-up synthesis posts WM_LBUTTONUP only for newly released buttons. */
    {
        HWND msg_hw = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 16, 16,
                                      NULL, NULL, GetModuleHandleW(NULL), NULL);
        MSG m;
        uint32_t posted;
        LNV_REQUIRE(msg_hw != NULL);
        posted = lnv_win32_drag_post_released_buttons_for_test_(msg_hw, MK_LBUTTON | MK_RBUTTON, MK_RBUTTON);
        LNV_CHECK_EQ_U64(posted, (uint64_t)MK_LBUTTON);
        memset(&m, 0, sizeof(m));
        LNV_CHECK(PeekMessageW(&m, msg_hw, WM_LBUTTONUP, WM_LBUTTONUP, PM_REMOVE) != 0);
        LNV_CHECK_EQ_U64((uint64_t)(m.wParam & (MK_LBUTTON | MK_RBUTTON)), (uint64_t)MK_RBUTTON);
        LNV_CHECK(PeekMessageW(&m, msg_hw, WM_RBUTTONUP, WM_RBUTTONUP, PM_REMOVE) == 0);
        DestroyWindow(msg_hw);
    }

    /* 2c. 41#5 / KI-1043: preview hotspot clamping in double avoids LONG overflow on extreme DIP inputs. */
    {
        int32_t hx = -1, hy = -1;
        lnv_win32_drag_clamp_hotspot_for_test_(1, 2, 1.5f, 4u, 4u, &hx, &hy);
        LNV_CHECK_EQ_INT(hx, 2);
        LNV_CHECK_EQ_INT(hy, 3);
        lnv_win32_drag_clamp_hotspot_for_test_(-5, INT32_MIN, 1.5f, 4u, 4u, &hx, &hy);
        LNV_CHECK_EQ_INT(hx, 0);
        LNV_CHECK_EQ_INT(hy, 0);
        lnv_win32_drag_clamp_hotspot_for_test_(INT32_MAX, 99999, 2.0f, 4u, 4u, &hx, &hy);
        LNV_CHECK_EQ_INT(hx, 3);
        LNV_CHECK_EQ_INT(hy, 3);
        lnv_win32_drag_clamp_hotspot_for_test_(2, 2, (float)NAN, 4u, 4u, &hx, &hy);
        LNV_CHECK_EQ_INT(hx, 0);
        LNV_CHECK_EQ_INT(hy, 0);
    }

    /* 2d. 41#16 / KI-1049: BITMAPV5HEADER image/bmp advertises & serves BOTH CF_DIBV5 and CF_DIB via GetData,
     *     stripping bfOffBits gap bytes and preserving BI_BITFIELDS masks; corrupt BMP fails shell create. */
    {
        uint32_t comp_i;
        for (comp_i = 0u; comp_i < 2u; ++comp_i) {
            static const uint8_t px[16] = {
                0x11u, 0x22u, 0x33u, 0xFFu, 0x44u, 0x55u, 0x66u, 0xFFu,
                0x77u, 0x88u, 0x99u, 0xFFu, 0xAAu, 0xBBu, 0xCCu, 0xFFu
            };
            uint32_t bi_comp = (comp_i == 0u) ? 0u /* BI_RGB */ : 3u /* BI_BITFIELDS */;
            uint32_t mask_sz = (comp_i == 0u) ? 0u : 12u;
            uint32_t off_bits = 14u + 124u + 8u; /* 8-byte gap between V5 header and pixel array */
            uint8_t bmp[14u + 124u + 8u + 16u];
            LnvDragPayload_ bpl;
            LnvDragMimeItem_ bmi;
            void *bshell;
            IDataObject *bdobj;
            FORMATETC bfmt;
            STGMEDIUM bmed;

            memset(bmp, 0, sizeof(bmp));
            bmp[0] = (uint8_t)'B';
            bmp[1] = (uint8_t)'M';
            {
                uint32_t fsz = (uint32_t)sizeof(bmp);
                uint32_t bi_sz = 124u, w = 2u, h = 2u, sz_img = 16u;
                uint16_t planes = 1u, bpp = 32u;
                memcpy(bmp + 2u, &fsz, 4u);
                memcpy(bmp + 10u, &off_bits, 4u);
                memcpy(bmp + 14u, &bi_sz, 4u);
                memcpy(bmp + 18u, &w, 4u);
                memcpy(bmp + 22u, &h, 4u);
                memcpy(bmp + 26u, &planes, 2u);
                memcpy(bmp + 28u, &bpp, 2u);
                memcpy(bmp + 30u, &bi_comp, 4u);
                memcpy(bmp + 34u, &sz_img, 4u);
                if (bi_comp == 3u) {
                    uint32_t rm = 0x00FF0000u, gm = 0x0000FF00u, bm = 0x000000FFu;
                    memcpy(bmp + 14u + 40u, &rm, 4u);
                    memcpy(bmp + 14u + 44u, &gm, 4u);
                    memcpy(bmp + 14u + 48u, &bm, 4u);
                }
            }
            memset(bmp + 14u + 124u, 0x5Au, 8u);
            memcpy(bmp + off_bits, px, sizeof(px));

            memset(&bpl, 0, sizeof(bpl));
            memset(&bmi, 0, sizeof(bmi));
            bpl.allowed_actions = LNV_DRAG_ACTION_COPY;
            strcpy(bmi.canon_mime, "image/bmp");
            bmi.data = bmp;
            bmi.size = sizeof(bmp);
            bpl.mimes = &bmi;
            bpl.mime_count = 1u;

            bshell = lnv_win32_drag_create_shell_for_test_(&bpl);
            LNV_REQUIRE(bshell != NULL);
            bdobj = (IDataObject *)bshell;

            memset(&bfmt, 0, sizeof(bfmt));
            bfmt.dwAspect = DVASPECT_CONTENT;
            bfmt.lindex = -1;
            bfmt.tymed = TYMED_HGLOBAL;

            /* CF_DIBV5 */
            bfmt.cfFormat = CF_DIBV5;
            LNV_CHECK(IDataObject_QueryGetData(bdobj, &bfmt) == S_OK);
            memset(&bmed, 0, sizeof(bmed));
            LNV_CHECK(SUCCEEDED(IDataObject_GetData(bdobj, &bfmt, &bmed)));
            {
                const uint8_t *d = (const uint8_t *)GlobalLock(bmed.hGlobal);
                uint32_t got_bi = 0u;
                LNV_REQUIRE(d != NULL);
                LNV_CHECK(GlobalSize(bmed.hGlobal) >= 124u + sizeof(px));
                memcpy(&got_bi, d, 4u);
                LNV_CHECK_EQ_U64(got_bi, 124u);
                LNV_CHECK(memcmp(d + 124u, px, sizeof(px)) == 0);
                GlobalUnlock(bmed.hGlobal);
                ReleaseStgMedium(&bmed);
            }

            /* CF_DIB (40-byte BITMAPINFOHEADER fallback for targets that only accept CF_DIB) */
            bfmt.cfFormat = CF_DIB;
            LNV_CHECK(IDataObject_QueryGetData(bdobj, &bfmt) == S_OK);
            memset(&bmed, 0, sizeof(bmed));
            LNV_CHECK(SUCCEEDED(IDataObject_GetData(bdobj, &bfmt, &bmed)));
            {
                const uint8_t *d = (const uint8_t *)GlobalLock(bmed.hGlobal);
                uint32_t got_bi = 0u;
                LNV_REQUIRE(d != NULL);
                LNV_CHECK(GlobalSize(bmed.hGlobal) >= 40u + mask_sz + sizeof(px));
                memcpy(&got_bi, d, 4u);
                LNV_CHECK_EQ_U64(got_bi, 40u);
                if (mask_sz == 12u) {
                    LNV_CHECK(memcmp(d + 40u, bmp + 14u + 40u, 12u) == 0);
                }
                LNV_CHECK(memcmp(d + 40u + mask_sz, px, sizeof(px)) == 0);
                GlobalUnlock(bmed.hGlobal);
                ReleaseStgMedium(&bmed);
            }

            lnv_win32_drag_unbind_shell_for_test_(bshell);
            lnv_win32_drag_release_shell_for_test_(bshell);
        }
        {
            uint8_t bad_bmp[16] = {'X', 'X', 0};
            LnvDragPayload_ bpl;
            LnvDragMimeItem_ bmi;
            memset(&bpl, 0, sizeof(bpl));
            memset(&bmi, 0, sizeof(bmi));
            bpl.allowed_actions = LNV_DRAG_ACTION_COPY;
            strcpy(bmi.canon_mime, "image/bmp");
            bmi.data = bad_bmp;
            bmi.size = sizeof(bad_bmp);
            bpl.mimes = &bmi;
            bpl.mime_count = 1u;
            LNV_CHECK(lnv_win32_drag_create_shell_for_test_(&bpl) == NULL);
        }
    }

    /* 3. Calling start_drag on a COM MTA thread returns LNV_ERR_PRECONDITION. */
    LNV_REQUIRE(lnv_thread_create(NULL, dnd_mta_thread_fn_, &mta_rc, "dnd_mta", &th) == LNV_OK);
    lnv_thread_join(th);
    LNV_CHECK_EQ_INT(mta_rc, LNV_ERR_PRECONDITION);
#else
    {
        LnvTrackingAllocator tr;
        LnvContextDesc cd = lnv_context_desc_default();
        SdlFx f;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformCaps caps;
        LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
        LnvPlatformWindow *w = NULL;
        LnvDragDesc dd = lnv_drag_desc_default();
        uint64_t did = 0ull;
        LnvAllocStats ast;

        memset(&f, 0, sizeof(f));
        lnv_tracking_allocator_init(&tr, lnv_default_allocator());
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &f.ctx) == LNV_OK);
        pd.backend = LNV_PLATFORM_BACKEND_SDL3;
        pd.app_name = "Lunivect platform conformance";
        {
            LnvResult r = lnv_platform_create(f.ctx, &pd, &f.p);
            if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
                printf("  SKIP: %s\n", lnv_context_last_error(f.ctx));
                lnv_context_destroy(f.ctx);
                lnv_tracking_allocator_destroy(&tr);
                return;
            }
            LNV_REQUIRE(r == LNV_OK);
        }
        lnv_platform_caps(f.p, &caps);
        LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
#  if defined(__linux__) && !defined(__ANDROID__)
        if (strcmp(caps.video_driver, "x11") == 0) {
            LNV_CHECK(cx.outgoing_dnd);
            test_linux_x11_xdnd_v5_ipc_(&f, &tr);
            test_linux_x11_xi2_gtk3_xtest_(&f);
        } else if (strcmp(caps.video_driver, "wayland") == 0) {
            w = mk_window(&f, 64, 64, LNV_PLATFORM_WINDOW_HIDDEN);
            LNV_REQUIRE(w != NULL);
            dd.text_utf8 = "wayland-no-serial";
            if (cx.outgoing_dnd) {
                /* Strict RFC-0026 §4.2: without a real pointer/touch press serial, return PRECONDITION. */
                LNV_CHECK_EQ_INT(lnv_platform_start_drag(f.p, w, &dd, &did), LNV_ERR_PRECONDITION);
            } else {
                LNV_CHECK_EQ_INT(lnv_platform_start_drag(f.p, w, &dd, &did), LNV_ERR_UNSUPPORTED);
            }
            LNV_CHECK_EQ_U64(did, 0ull);
            lnv_platform_window_destroy(w);
        } else {
            LNV_CHECK(!cx.outgoing_dnd);
            w = mk_window(&f, 64, 64, LNV_PLATFORM_WINDOW_HIDDEN);
            dd.text_utf8 = "unsupported";
            LNV_CHECK_EQ_INT(lnv_platform_start_drag(f.p, w, &dd, &did), LNV_ERR_UNSUPPORTED);
            lnv_platform_window_destroy(w);
        }
#  else
        if (strcmp(caps.video_driver, "dummy") == 0 || strcmp(caps.video_driver, "offscreen") == 0) {
            LNV_CHECK(!cx.outgoing_dnd);
            w = mk_window(&f, 64, 64, LNV_PLATFORM_WINDOW_HIDDEN);
            dd.text_utf8 = "unsupported";
            LNV_CHECK_EQ_INT(lnv_platform_start_drag(f.p, w, &dd, &did), LNV_ERR_UNSUPPORTED);
            lnv_platform_window_destroy(w);
        }
#  endif
        sfx_destroy(&f);
        lnv_tracking_allocator_stats(&tr, &ast);
        LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }
#endif
}

static void test_app_menu_native_contract(void)
{
    SdlFx f;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    uint64_t ep = 0u;
    SFX_INIT(&f);
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
#if defined(__APPLE__)
    if (cx.app_menu) {
        LnvAppMenuItem app_items[6];
        LnvAppMenuItem win_items[3];
        LnvAppMenuItem top[3];
        memset(app_items, 0, sizeof(app_items));
        app_items[0].item_id = 1u;
        app_items[0].kind = LNV_APP_MENU_ITEM_ACTION;
        app_items[0].role = LNV_APP_MENU_ROLE_ABOUT;
        app_items[0].label_utf8 = "About";
        app_items[0].enabled = true;
        app_items[1].kind = LNV_APP_MENU_ITEM_SUBMENU;
        app_items[1].role = LNV_APP_MENU_ROLE_SERVICES;
        app_items[1].label_utf8 = "Services";
        app_items[1].enabled = true;
        app_items[2].kind = LNV_APP_MENU_ITEM_ACTION;
        app_items[2].role = LNV_APP_MENU_ROLE_HIDE;
        app_items[2].label_utf8 = "Hide";
        app_items[2].enabled = true;
        app_items[3].kind = LNV_APP_MENU_ITEM_SEPARATOR;
        app_items[4].item_id = 2u;
        app_items[4].kind = LNV_APP_MENU_ITEM_CHECKBOX;
        app_items[4].label_utf8 = "Auto Check";
        app_items[4].enabled = true;
        app_items[4].checked = true;
        app_items[5].item_id = 3u;
        app_items[5].kind = LNV_APP_MENU_ITEM_ACTION;
        app_items[5].role = LNV_APP_MENU_ROLE_QUIT;
        app_items[5].label_utf8 = "Quit";
        app_items[5].shortcut.key = (LnvKey)'q';
        app_items[5].shortcut.mods = LNV_MOD_SUPER;
        app_items[5].enabled = true;

        memset(win_items, 0, sizeof(win_items));
        win_items[0].kind = LNV_APP_MENU_ITEM_ACTION;
        win_items[0].role = LNV_APP_MENU_ROLE_MINIMIZE;
        win_items[0].label_utf8 = "Minimize";
        win_items[0].enabled = true;
        win_items[1].kind = LNV_APP_MENU_ITEM_ACTION;
        win_items[1].role = LNV_APP_MENU_ROLE_ZOOM;
        win_items[1].label_utf8 = "Zoom";
        win_items[1].enabled = true;
        win_items[2].kind = LNV_APP_MENU_ITEM_ACTION;
        win_items[2].role = LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN;
        win_items[2].label_utf8 = "Full Screen";
        win_items[2].enabled = true;

        memset(top, 0, sizeof(top));
        top[0].kind = LNV_APP_MENU_ITEM_SUBMENU;
        top[0].label_utf8 = "Lunivect";
        top[0].enabled = true;
        top[0].submenu_items = app_items;
        top[0].submenu_count = 6u;
        top[1].kind = LNV_APP_MENU_ITEM_SUBMENU;
        top[1].role = LNV_APP_MENU_ROLE_WINDOW_MENU;
        top[1].label_utf8 = "Window";
        top[1].enabled = true;
        top[1].submenu_items = win_items;
        top[1].submenu_count = 3u;
        top[2].kind = LNV_APP_MENU_ITEM_SUBMENU;
        top[2].role = LNV_APP_MENU_ROLE_HELP_MENU;
        top[2].label_utf8 = "Help";
        top[2].enabled = true;

        LNV_CHECK_OK(lnv_platform_set_app_menu(f.p, top, 3u, &ep));
        LNV_CHECK_EQ_U64(ep, 1u);
        LNV_CHECK_OK(lnv_platform_app_menu_set_item_state(f.p, 2u, false, false));
        LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(f.p), 1u);
        LNV_CHECK_OK(lnv_platform_set_app_menu(f.p, NULL, 0u, &ep));
        LNV_CHECK_EQ_U64(ep, 2u);
    } else {
        LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(f.p, NULL, 0u, &ep), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(f.p), 0u);
    }
#else
    LNV_CHECK(!cx.app_menu);
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(f.p, NULL, 0u, &ep), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_app_menu_set_item_state(f.p, 1u, false, false), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(f.p), 0u);
#endif
    sfx_destroy(&f);
}

static void test_keep_awake_and_raise_sdl3(void)
{
    SdlFx f;
    bool skipped = false;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    bool ss_dis = false, sys_act = false;
    if (!sfx_init(&f, &skipped)) return;

    LNV_CHECK_EQ_INT(lnv_platform_set_keep_awake(f.p, 99u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_DISPLAY));
#if defined(_WIN32)
    {
        EXECUTION_STATE prev = SetThreadExecutionState(ES_CONTINUOUS);
        (void)SetThreadExecutionState(prev);
        LNV_CHECK((prev & ES_DISPLAY_REQUIRED) != 0u);
        lnv_sdl_get_keep_awake_state_for_test_(f.p, &ss_dis, &sys_act);
        LNV_CHECK(ss_dis && !sys_act);
    }
    /* DISPLAY -> SYSTEM: must hold PowerRequestSystemRequired without fighting SDL's thread state. */
    LNV_CHECK_OK(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_SYSTEM));
    {
        EXECUTION_STATE prev = SetThreadExecutionState(ES_CONTINUOUS);
        (void)SetThreadExecutionState(prev);
        LNV_CHECK((prev & ES_DISPLAY_REQUIRED) == 0u);
        lnv_sdl_get_keep_awake_state_for_test_(f.p, &ss_dis, &sys_act);
        LNV_CHECK(!ss_dis && sys_act);
    }
    /* SYSTEM -> DISPLAY: ES_DISPLAY_REQUIRED must remain active after releasing SYSTEM (R1 regression). */
    LNV_CHECK_OK(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_DISPLAY));
    {
        EXECUTION_STATE prev = SetThreadExecutionState(ES_CONTINUOUS);
        (void)SetThreadExecutionState(prev);
        LNV_CHECK((prev & ES_DISPLAY_REQUIRED) != 0u);
        lnv_sdl_get_keep_awake_state_for_test_(f.p, &ss_dis, &sys_act);
        LNV_CHECK(ss_dis && !sys_act);
    }
#elif defined(__APPLE__) && defined(TARGET_OS_OSX) && TARGET_OS_OSX
    LNV_CHECK_OK(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_SYSTEM));
#elif defined(__linux__) && !defined(__ANDROID__)
    LNV_CHECK_EQ_INT(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_SYSTEM), LNV_ERR_UNSUPPORTED);
#endif
    LNV_CHECK_OK(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_OFF));
#if defined(_WIN32)
    {
        EXECUTION_STATE prev = SetThreadExecutionState(ES_CONTINUOUS);
        (void)SetThreadExecutionState(prev);
        LNV_CHECK((prev & (ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED)) == 0u);
        lnv_sdl_get_keep_awake_state_for_test_(f.p, &ss_dis, &sys_act);
        LNV_CHECK(!ss_dis && !sys_act);
    }
#else
    LNV_UNUSED(ss_dis);
    LNV_UNUSED(sys_act);
#endif

    /* Leave DISPLAY active across destroy to exercise auto-release. */
    LNV_CHECK_OK(lnv_platform_set_keep_awake(f.p, LNV_KEEP_AWAKE_DISPLAY));

    wd.width = 160;
    wd.height = 120;
    wd.title = "Raise Test";
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
#if defined(__linux__) && !defined(__ANDROID__)
    {
        LnvPlatformCaps caps;
        LnvResult rr;
        lnv_platform_caps(f.p, &caps);
        rr = lnv_platform_window_raise(f.p, w, "test-token");
        if (strcmp(caps.video_driver, "x11") == 0) {
            LNV_CHECK_OK(rr);
        } else {
            LNV_CHECK(rr == LNV_OK || rr == LNV_ERR_UNSUPPORTED);
        }
    }
    LNV_CHECK_OK(lnv_platform_window_raise(f.p, w, NULL));
#else
    LNV_CHECK_OK(lnv_platform_window_raise(f.p, w, "test-token"));
#endif
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

/* KI-1095: desktop apps must allow the OS screensaver by default (SDL3 disables it unless opted in). */
static void test_screensaver_allowed_by_default(void)
{
    SdlFx f;
    bool skipped = false;
    if (!sfx_init(&f, &skipped)) return;
    LNV_CHECK(SDL_GetHintBoolean(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, false));
    LNV_CHECK(SDL_ScreenSaverEnabled());
    sfx_destroy(&f);
}

#if defined(_WIN32)
static LnvWindowHit ov_sdl_hit_test_(void *user, uint32_t window_id, float x, float y)
{
    LNV_UNUSED(user);
    LNV_UNUSED(window_id);
    if (y < 24.0f && x >= 16.0f && x < 180.0f) return LNV_WINDOW_HIT_CAPTION;
    return LNV_WINDOW_HIT_CLIENT;
}

static LRESULT CALLBACK ov_ct_blue_wndproc_(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND) {
        HDC hdc = (HDC)wp;
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 255));
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        return 1;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 255));
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static WNDPROC g_ov_ct_orig_red_proc_ = NULL;

static LRESULT CALLBACK ov_ct_red_wndproc_(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_ERASEBKGND) {
        HDC hdc = (HDC)wp;
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(255, 0, 0));
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        return 1;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        HBRUSH br = CreateSolidBrush(RGB(255, 0, 0));
        GetClientRect(hwnd, &rc);
        FillRect(hdc, &rc, br);
        DeleteObject(br);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return CallWindowProcW(g_ov_ct_orig_red_proc_, hwnd, msg, wp, lp);
}

/* What is in front of the test's window: the class and the program, never the title (it may be somebody's document). */
static void ov_print_hwnd_(const char *what, HWND hwnd)
{
    wchar_t cls[96] = { 0 }, path[300] = { 0 };
    DWORD pid = 0u, n = 299u;
    HANDLE process;
    RECT r = { 0 };
    const wchar_t *name = path;
    const HWND root = hwnd != NULL ? GetAncestor(hwnd, GA_ROOT) : NULL;
    if (root == NULL) {
        printf("  %s: no window\n", what);
        return;
    }
    (void)GetClassNameW(root, cls, 95);
    (void)GetWindowRect(root, &r);
    (void)GetWindowThreadProcessId(root, &pid);
    process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (process != NULL) {
        if (!QueryFullProcessImageNameW(process, 0u, path, &n)) path[0] = 0;
        CloseHandle(process);
    }
    if (wcsrchr(path, L'\\') != NULL) name = wcsrchr(path, L'\\') + 1;
    printf("  %s: a window of class %ls of %ls at %ld,%ld to %ld,%ld\n", what, cls, name, (long)r.left, (long)r.top, (long)r.right, (long)r.bottom);
}

static bool ov_hwnd_is_own_process_(HWND hwnd)
{
    DWORD pid = 0u;
    if (hwnd == NULL) return false;
    (void)GetWindowThreadProcessId(hwnd, &pid);
    return pid == GetCurrentProcessId();
}

#if defined(LNV_TEST_PLATFORM_GPU)
static bool ov_dcomp_present_clear_(LnvPlatform *p, LnvGpuDevice *dev, LnvGpuSwapchain *sc,
                                    float r, float g, float b, float a)
{
    int frame;
    LnvEvent ev;
    for (frame = 0; frame < 3; ++frame) {
        LnvGpuTexture back = {0};
        LnvGpuCommandBuffer *cmd = NULL;
        LnvGpuColorAttachment att;
        LnvGpuRenderPassDesc rp;
        if (lnv_gpu_swapchain_wait(sc, 2000000000) != LNV_OK) return false;
        if (lnv_gpu_begin_frame(dev, NULL) != LNV_OK) return false;
        if (lnv_gpu_swapchain_acquire(sc, &back) != LNV_OK) {
            (void)lnv_gpu_end_frame(dev);
            return false;
        }
        if (lnv_gpu_acquire_command_buffer(dev, &cmd) != LNV_OK) {
            (void)lnv_gpu_end_frame(dev);
            return false;
        }
        memset(&att, 0, sizeof(att));
        att.texture = back;
        att.load = LNV_GPU_LOAD_CLEAR;
        att.store = LNV_GPU_STORE_STORE;
        att.clear[0] = r; att.clear[1] = g; att.clear[2] = b; att.clear[3] = a;
        memset(&rp, 0, sizeof(rp));
        rp.size = (uint32_t)sizeof(rp);
        rp.color = &att;
        rp.color_count = 1u;
        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
        lnv_gpu_cmd_end_render_pass(cmd);
        if (lnv_gpu_submit(dev, cmd) != LNV_OK) {
            (void)lnv_gpu_end_frame(dev);
            return false;
        }
        if (lnv_gpu_swapchain_present(sc) != LNV_OK) {
            (void)lnv_gpu_end_frame(dev);
            return false;
        }
        if (lnv_gpu_end_frame(dev) != LNV_OK) return false;
    }
    (void)lnv_gpu_wait_idle(dev);
    while (lnv_platform_poll_event(p, &ev)) {}
    GdiFlush();
    (void)DwmFlush();
    (void)DwmFlush();
    lnv_sleep_ns(30 * LNV_NS_PER_MS);
    return true;
}

static bool ov_read_screen_rgb_(int x, int y, unsigned *out_r, unsigned *out_g, unsigned *out_b)
{
    HDC dc = GetDC(NULL);
    COLORREF px;
    if (dc == NULL) return false;
    px = GetPixel(dc, x, y);
    ReleaseDC(NULL, dc);
    if (px == CLR_INVALID) return false;
    *out_r = (unsigned)GetRValue(px);
    *out_g = (unsigned)GetGValue(px);
    *out_b = (unsigned)GetBValue(px);
    return true;
}

/* KI-1106 / RFC-0030 §5: Windows DirectComposition composited pixel readback over a solid blue
 * background for both D3D11 and D3D12 (alpha=0, premul 50% green, opacity 0.5, opacity 1.0, click-through). */
static void ov_dcomp_readback_backend_(LnvContext *ctx, LnvPlatform *p, LnvGpuBackend backend, const char *label)
{
    LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
    LnvGpuDevice *gdev = NULL;
    LnvGpuCaps gcaps = lnv_gpu_caps_init();
    WNDCLASSW bgwc;
    HWND bg_hwnd = NULL, ov_hwnd = NULL, hit = NULL;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *ov_w = NULL;
    LnvNativeSurface surf;
    LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
    LnvGpuSwapchain *sc = NULL;
    RECT work = {0, 0, 800, 600};
    int bx, by;
    POINT pt, bg_pt;
    LnvEvent ev;
    unsigned r = 0u, g = 0u, b = 0u;
    BOOL disable_trans = TRUE;

    gdd.backend = backend;
    if (lnv_gpu_device_create(ctx, &gdd, &gdev) != LNV_OK) {
        gdd.flags |= LNV_GPU_DEVICE_SOFTWARE;
        if (lnv_gpu_device_create(ctx, &gdd, &gdev) != LNV_OK) {
            if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
                lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but %s device creation failed", label);
            } else {
                printf("  skip (KI-1106): %s device unavailable\n", label);
            }
            return;
        }
    }
    LNV_CHECK_OK(lnv_gpu_device_caps(gdev, &gcaps));
    if ((gcaps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) == 0u) {
        if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
            lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but %s lacks TRANSPARENT_SWAPCHAIN", label);
        } else {
            printf("  skip (KI-1106): %s lacks LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN\n", label);
        }
        lnv_gpu_device_destroy(gdev);
        return;
    }

    memset(&bgwc, 0, sizeof(bgwc));
    bgwc.lpfnWndProc = ov_ct_blue_wndproc_;
    bgwc.hInstance = GetModuleHandleW(NULL);
    bgwc.lpszClassName = L"LunivectDCompReadbackBlueBg";
    (void)RegisterClassW(&bgwc);
    (void)SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    bx = work.left + ((work.right - work.left) - 200) / 2;
    by = work.top + ((work.bottom - work.top) - 140) / 2;
    bg_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                              bgwc.lpszClassName, L"dcomp-bg", WS_POPUP,
                              bx, by, 200, 140, NULL, NULL, bgwc.hInstance, NULL);
    LNV_REQUIRE(bg_hwnd != NULL);
    (void)DwmSetWindowAttribute(bg_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable_trans, sizeof(disable_trans));
    ShowWindow(bg_hwnd, SW_SHOWNOACTIVATE);
    (void)RedrawWindow(bg_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);

    wd = lnv_platform_window_desc_default();
    wd.width = 120;
    wd.height = 80;
    wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_BORDERLESS |
               LNV_PLATFORM_WINDOW_NO_ACTIVATE | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP |
               LNV_PLATFORM_WINDOW_HIDDEN;
    wd.title = "DComp Overlay Readback";
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &ov_w) == LNV_OK);
    ov_hwnd = (HWND)ov_w->surface.window;
    LNV_REQUIRE(ov_hwnd != NULL && IsWindow(ov_hwnd));
    (void)DwmSetWindowAttribute(ov_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disable_trans, sizeof(disable_trans));
    (void)SetWindowPos(ov_hwnd, HWND_TOPMOST, bx + 40, by + 30, 120, 80, SWP_NOACTIVATE);
    LNV_CHECK_OK(lnv_platform_window_show(ov_w));
    while (lnv_platform_poll_event(p, &ev)) {}

    LNV_CHECK_OK(lnv_platform_window_native_surface(ov_w, &surf));
    sd.surface = surf;
    sd.width = 120u;
    sd.height = 80u;
    sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
    sd.debug_name = "sdl3.dcomp.readback";
    LNV_REQUIRE(lnv_gpu_swapchain_create(gdev, &sd, &sc) == LNV_OK);

    pt.x = bx + 100;
    pt.y = by + 70;
    bg_pt.x = bx + 15;
    bg_pt.y = by + 15;
    LNV_CHECK(ov_dcomp_present_clear_(p, gdev, sc, 0.0f, 0.0f, 0.0f, 0.0f));
    hit = WindowFromPoint(pt);
    if (!ov_hwnd_is_own_process_(hit)) {
        ov_print_hwnd_("in front", hit);
        if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
            lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but %s DComp readback occluded", label);
        } else {
            printf("  skip (KI-1106): %s DComp pixel readback occluded\n", label);
        }
    } else if (!ov_read_screen_rgb_(bg_pt.x, bg_pt.y, &r, &g, &b) || r > 20u || g > 20u || b < 235u) {
        if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
            lnv_test_failf(__FILE__, __LINE__,
                           "LNV_TEST_REQUIRE_OVERLAY=1 but %s blue background readback got (%u,%u,%u)", label, r, g, b);
        } else {
            printf("  skip (KI-1106): %s screen readback inactive (bg=%u,%u,%u)\n", label, r, g, b);
        }
    } else {
        unsigned r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3, r4, g4, b4;
        /* 1. Clear alpha=0 -> fully transparent over solid blue background. */
        LNV_REQUIRE(ov_read_screen_rgb_(pt.x, pt.y, &r0, &g0, &b0));
        LNV_CHECK(r0 <= 12u && g0 <= 12u && b0 >= 243u);

        /* 2. Premultiplied 50% green (0, 0.5, 0, 0.5) over blue -> ~(0, 128, 127). */
        LNV_CHECK(ov_dcomp_present_clear_(p, gdev, sc, 0.0f, 0.5f, 0.0f, 0.5f));
        LNV_REQUIRE(ov_read_screen_rgb_(pt.x, pt.y, &r1, &g1, &b1));
        LNV_CHECK(r1 <= 12u && g1 >= 116u && g1 <= 140u && b1 >= 115u && b1 <= 139u);

        /* 3. Visual opacity=0.5 over premul 50% green on blue -> ~(0, 64, 191). */
        LNV_CHECK_OK(lnv_platform_window_set_opacity(p, ov_w, 0.5f));
        while (lnv_platform_poll_event(p, &ev)) {}
        GdiFlush();
        (void)DwmFlush();
        (void)DwmFlush();
        lnv_sleep_ns(40 * LNV_NS_PER_MS);
        LNV_REQUIRE(ov_read_screen_rgb_(pt.x, pt.y, &r2, &g2, &b2));
        LNV_CHECK(r2 <= 12u && g2 >= 52u && g2 <= 76u && b2 >= 179u && b2 <= 203u);

        /* 4. Restore opacity=1.0 -> back to ~(0, 128, 127). */
        LNV_CHECK_OK(lnv_platform_window_set_opacity(p, ov_w, 1.0f));
        while (lnv_platform_poll_event(p, &ev)) {}
        GdiFlush();
        (void)DwmFlush();
        (void)DwmFlush();
        lnv_sleep_ns(40 * LNV_NS_PER_MS);
        LNV_REQUIRE(ov_read_screen_rgb_(pt.x, pt.y, &r3, &g3, &b3));
        LNV_CHECK(r3 <= 12u && g3 >= 116u && g3 <= 140u && b3 >= 115u && b3 <= 139u);

        /* 5. Click-through on DComp transparent overlay passes hit to bg_hwnd while visual stays intact. */
        LNV_CHECK_OK(lnv_platform_window_set_click_through(p, ov_w, true));
        while (lnv_platform_poll_event(p, &ev)) {}
        GdiFlush();
        (void)DwmFlush();
        (void)DwmFlush();
        LNV_CHECK(WindowFromPoint(pt) == bg_hwnd);
        LNV_REQUIRE(ov_read_screen_rgb_(pt.x, pt.y, &r4, &g4, &b4));
        LNV_CHECK(r4 <= 12u && g4 >= 116u && g4 <= 140u && b4 >= 115u && b4 <= 139u);
        LNV_CHECK_OK(lnv_platform_window_set_click_through(p, ov_w, false));
        LNV_CHECK(WindowFromPoint(pt) == ov_hwnd);

        printf("  executed (KI-1106 %s DComp readback): a0=(%u,%u,%u) premul50=(%u,%u,%u) op50=(%u,%u,%u) op100=(%u,%u,%u) ct=(%u,%u,%u)\n",
               label, r0, g0, b0, r1, g1, b1, r2, g2, b2, r3, g3, b3, r4, g4, b4);
    }

    lnv_gpu_swapchain_destroy(sc);
    lnv_gpu_device_destroy(gdev);
    lnv_platform_window_destroy(ov_w);
    DestroyWindow(bg_hwnd);
    (void)UnregisterClassW(bgwc.lpszClassName, bgwc.hInstance);
}
#endif
#endif

static void test_overlay_window_sdl3(void)
{
    SdlFx f;
    bool skipped = false;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    if (!sfx_init(&f, &skipped)) return;

    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
#if defined(_WIN32)
    {
        const char *drv = SDL_GetCurrentVideoDriver();
        bool win_drv = drv != NULL && strcmp(drv, "windows") == 0;
        LNV_CHECK(cx.window_transparent == win_drv);
        LNV_CHECK(cx.window_click_through == win_drv);
        LNV_CHECK(cx.window_opacity == win_drv);
        LNV_CHECK(cx.window_no_activate == win_drv);
        if (win_drv) {
            LnvPlatformWindow *fg_win = NULL;
            HWND ov_hwnd = NULL;
            HWND fg_before = NULL;
            LONG_PTR ex = 0;
            COLORREF lwa_key = 0;
            BYTE lwa_alpha = 0;
            DWORD lwa_flags = 0;
            LRESULT ht = 0;
            RECT wrc;
            volatile float zero_v = 0.0f;
            float nan_v = zero_v / zero_v;

            /* Baseline foreground window (best-effort in non-interactive sessions). */
            wd = lnv_platform_window_desc_default();
            wd.width = 200;
            wd.height = 120;
            wd.title = "Overlay FG Baseline";
            LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &fg_win) == LNV_OK);
            (void)lnv_platform_window_raise(f.p, fg_win, NULL);
            {
                LnvEvent ev;
                while (lnv_platform_poll_event(f.p, &ev)) {}
            }
            fg_before = GetForegroundWindow();

            /* Create TRANSPARENT | NO_ACTIVATE | CUSTOM_CHROME | UTILITY | ALWAYS_ON_TOP overlay hidden first. */
            wd = lnv_platform_window_desc_default();
            wd.width = 220;
            wd.height = 140;
            wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE |
                       LNV_PLATFORM_WINDOW_CUSTOM_CHROME | LNV_PLATFORM_WINDOW_UTILITY |
                       LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP | LNV_PLATFORM_WINDOW_HIDDEN;
            wd.title = "Overlay Test";
            LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
            ov_hwnd = (HWND)w->surface.window;
            LNV_REQUIRE(ov_hwnd != NULL && IsWindow(ov_hwnd));
            {
                HWND fg_create = GetForegroundWindow();
                if (fg_create != fg_before) {
                    printf("  diag: fg changed on create: before=%p after=%p fg_win=%p ov=%p\n",
                           (void *)fg_before, (void *)fg_create, (void *)fg_win->surface.window, (void *)ov_hwnd);
                }
            }
            ex = GetWindowLongPtrW(ov_hwnd, GWL_EXSTYLE);
            LNV_CHECK((ex & WS_EX_NOREDIRECTIONBITMAP) != 0);
            LNV_CHECK((ex & WS_EX_NOACTIVATE) != 0);
            LNV_CHECK((ex & WS_EX_TOOLWINDOW) != 0);
            LNV_CHECK((ex & WS_EX_TOPMOST) != 0);
            LNV_CHECK(lnv_platform_window_is_always_on_top(w));
            LNV_CHECK((ex & WS_EX_LAYERED) == 0);

            LNV_CHECK_OK(lnv_platform_window_set_hit_test(w, ov_sdl_hit_test_, NULL));
            LNV_CHECK_OK(lnv_platform_window_show(w));
            {
                HWND fg_show = GetForegroundWindow();
                LNV_CHECK(fg_show != ov_hwnd);
                if (fg_before != NULL && fg_before == (HWND)fg_win->surface.window) {
                    LNV_CHECK(fg_show == fg_before);
                } else {
                    printf("  skip (T5-OPUS-A): foreground baseline unavailable (fg_before=%p fg_win=%p)\n",
                           (void *)fg_before, (void *)fg_win->surface.window);
                }
            }
            LNV_CHECK(SendMessageW(ov_hwnd, WM_MOUSEACTIVATE, (WPARAM)ov_hwnd,
                                   MAKELPARAM(HTCLIENT, WM_LBUTTONDOWN)) == MA_NOACTIVATE);

            /* Invalid opacity rejected without changing state. */
            LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, w, nan_v), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, w, 1.5f), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK(w->opacity == 1.0f);

            /* Pre-swapchain opacity stored in bridge without calling SetLayeredWindowAttributes. */
            LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, w, 0.45f));
            LNV_CHECK(w->opacity == 0.45f);
            LNV_CHECK(!GetLayeredWindowAttributes(ov_hwnd, &lwa_key, &lwa_alpha, &lwa_flags));

            /* Click-through toggles WS_EX_LAYERED | WS_EX_TRANSPARENT without SetLayeredWindowAttributes,
             * and toggling back preserves CUSTOM_CHROME WM_NCHITTEST hit testing. */
            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, w, true));
            ex = GetWindowLongPtrW(ov_hwnd, GWL_EXSTYLE);
            LNV_CHECK((ex & (WS_EX_LAYERED | WS_EX_TRANSPARENT)) == (WS_EX_LAYERED | WS_EX_TRANSPARENT));
            lwa_flags = 0u;
            if (GetLayeredWindowAttributes(ov_hwnd, &lwa_key, &lwa_alpha, &lwa_flags)) {
                printf("  note: GetLayeredWindowAttributes returned TRUE with flags=0x%lx alpha=%u\n",
                       (unsigned long)lwa_flags, (unsigned)lwa_alpha);
                LNV_CHECK_EQ_U64((uint64_t)(lwa_flags & (LWA_ALPHA | LWA_COLORKEY)), 0u);
            }

            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, w, false));
            ex = GetWindowLongPtrW(ov_hwnd, GWL_EXSTYLE);
            LNV_CHECK((ex & WS_EX_TRANSPARENT) == 0);
            LNV_CHECK((ex & WS_EX_LAYERED) == 0);
            if (GetWindowRect(ov_hwnd, &wrc)) {
                ht = SendMessageW(ov_hwnd, WM_NCHITTEST, 0,
                                  MAKELPARAM(wrc.left + 40, wrc.top + 12));
                LNV_CHECK(ht == HTCAPTION);
            }

#if defined(LNV_TEST_PLATFORM_GPU)
            {
                LnvGpuDeviceDesc gdd = lnv_gpu_device_desc_default();
                LnvGpuDevice *gdev = NULL;
                LnvGpuCaps gcaps = lnv_gpu_caps_init();
                LnvNativeSurface surf;
                LnvGpuSwapchainDesc sd = lnv_gpu_swapchain_desc_default();
                LnvGpuSwapchain *sc = NULL;
                LnvGpuTexture back = {0};
                LnvGpuCommandBuffer *cmd = NULL;
                LnvGpuColorAttachment att;
                LnvGpuRenderPassDesc rp;
                gdd.backend = LNV_GPU_BACKEND_D3D11;
                if (lnv_gpu_device_create(f.ctx, &gdd, &gdev) == LNV_OK) {
                    LNV_CHECK_OK(lnv_gpu_device_caps(gdev, &gcaps));
                    if ((gcaps.features & LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN) != 0u) {
                        LNV_CHECK_OK(lnv_platform_window_native_surface(w, &surf));
                        sd.surface = surf;
                        sd.width = 220u;
                        sd.height = 140u;
                        sd.alpha_mode = LNV_GPU_ALPHA_PREMULTIPLIED;
                        sd.debug_name = "sdl3.dcomp.overlay";
                        LNV_REQUIRE(lnv_gpu_swapchain_create(gdev, &sd, &sc) == LNV_OK);
                        /* Live opacity update travels Platform -> HWND prop -> DComp visual. */
                        LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, w, 0.8f));
                        {
                            LnvWin32OverlayState_ *ov = lnv_win32_overlay_get_own_prop_(ov_hwnd);
                            LNV_REQUIRE(ov != NULL);
                            AcquireSRWLockExclusive(&ov->lock);
                            LNV_REQUIRE(ov->gpu_ctx != NULL);
                            LNV_CHECK_EQ_U64((uint64_t)lnv_dcomp_alpha_mode_for_test_((const LnvDCompState_ *)ov->gpu_ctx),
                                             1u); /* DXGI_ALPHA_MODE_PREMULTIPLIED */
                            LNV_CHECK(fabsf(lnv_dcomp_opacity_for_test_((const LnvDCompState_ *)ov->gpu_ctx) - 0.8f) <
                                      1e-5f);
                            LNV_CHECK(fabsf(ov->applied_opacity - 0.8f) < 1e-5f);
                            ReleaseSRWLockExclusive(&ov->lock);
                        }
                        LNV_CHECK(!GetLayeredWindowAttributes(ov_hwnd, &lwa_key, &lwa_alpha, &lwa_flags));
                        LNV_CHECK_OK(lnv_gpu_swapchain_wait(sc, 2000000000));
                        LNV_REQUIRE(lnv_gpu_begin_frame(gdev, NULL) == LNV_OK);
                        LNV_CHECK_OK(lnv_gpu_swapchain_acquire(sc, &back));
                        LNV_REQUIRE(lnv_gpu_acquire_command_buffer(gdev, &cmd) == LNV_OK);
                        memset(&att, 0, sizeof(att));
                        att.texture = back;
                        att.load = LNV_GPU_LOAD_CLEAR;
                        att.store = LNV_GPU_STORE_STORE;
                        att.clear[0] = 0.0f; att.clear[1] = 0.25f; att.clear[2] = 0.25f; att.clear[3] = 0.5f;
                        memset(&rp, 0, sizeof(rp));
                        rp.size = (uint32_t)sizeof(rp);
                        rp.color = &att;
                        rp.color_count = 1u;
                        lnv_gpu_cmd_begin_render_pass(cmd, &rp);
                        lnv_gpu_cmd_end_render_pass(cmd);
                        LNV_CHECK_OK(lnv_gpu_submit(gdev, cmd));
                        LNV_CHECK_OK(lnv_gpu_swapchain_present(sc));
                        LNV_CHECK_OK(lnv_gpu_end_frame(gdev));
                        lnv_gpu_swapchain_destroy(sc);
                        printf("  executed (T5-OPUS-A): overlay D3D11 DComp swapchain + opacity 0.8 + present\n");
                    } else if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
                        lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but D3D11 lacks LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN");
                    } else {
                        printf("  skip (T5-OPUS-A): D3D11 lacks LNV_GPU_FEAT_TRANSPARENT_SWAPCHAIN\n");
                    }
                    lnv_gpu_device_destroy(gdev);
                } else if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
                    lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but D3D11 device creation failed");
                }
            }
#endif
            lnv_platform_window_destroy(w);
            LNV_CHECK(!IsWindow(ov_hwnd));

#if defined(LNV_TEST_PLATFORM_GPU)
            /* KI-1106 / RFC-0030 §5: composited desktop pixel readback for D3D11 and D3D12 DComp overlays. */
            ov_dcomp_readback_backend_(f.ctx, f.p, LNV_GPU_BACKEND_D3D11, "d3d11");
            ov_dcomp_readback_backend_(f.ctx, f.p, LNV_GPU_BACKEND_D3D12, "d3d12");
#endif

            /* SMOKE TEST (CONTRIBUTING §4.1): Normal (non-TRANSPARENT) click-through SLWA(255) path.
             * On Win11 10.0.26300 the window remains visible even without SetLayeredWindowAttributes,
             * so reverting SLWA does not fail the pixel assertions below; the SLWA call is retained
             * per Win32 documentation. */
            {
                WNDCLASSW bgwc;
                HWND bg_hwnd = NULL;
                LnvPlatformWindow *norm_w = NULL;
                HWND norm_hwnd = NULL;
                RECT work = {0, 0, 800, 600};
                int bx, by;
                POINT pt;
                HWND hit;
                HDC screen_dc;
                COLORREF px;
                LnvEvent ev;
                memset(&bgwc, 0, sizeof(bgwc));
                bgwc.lpfnWndProc = ov_ct_blue_wndproc_;
                bgwc.hInstance = GetModuleHandleW(NULL);
                bgwc.lpszClassName = L"LunivectCtTestBlueBg";
                (void)RegisterClassW(&bgwc);
                (void)SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
                bx = work.left + ((work.right - work.left) - 200) / 2;
                by = work.top + ((work.bottom - work.top) - 140) / 2;
                bg_hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                          bgwc.lpszClassName, L"ct-bg", WS_POPUP,
                                          bx, by, 200, 140, NULL, NULL, bgwc.hInstance, NULL);
                LNV_REQUIRE(bg_hwnd != NULL);
                {
                    BOOL disable_trans = TRUE;
                    (void)DwmSetWindowAttribute(bg_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                                                &disable_trans, sizeof(disable_trans));
                }
                ShowWindow(bg_hwnd, SW_SHOWNOACTIVATE);
                (void)RedrawWindow(bg_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);

                wd = lnv_platform_window_desc_default();
                wd.width = 120;
                wd.height = 80;
                wd.flags = LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP |
                           LNV_PLATFORM_WINDOW_HIDDEN;
                wd.title = "Normal CT Red";
                LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &norm_w) == LNV_OK);
                norm_hwnd = (HWND)norm_w->surface.window;
                LNV_REQUIRE(norm_hwnd != NULL && IsWindow(norm_hwnd));
                {
                    BOOL disable_trans = TRUE;
                    (void)DwmSetWindowAttribute(norm_hwnd, DWMWA_TRANSITIONS_FORCEDISABLED,
                                                &disable_trans, sizeof(disable_trans));
                }
                g_ov_ct_orig_red_proc_ = (WNDPROC)SetWindowLongPtrW(norm_hwnd, GWLP_WNDPROC,
                                                                   (LONG_PTR)ov_ct_red_wndproc_);
                (void)SetWindowPos(norm_hwnd, HWND_TOPMOST, bx + 40, by + 30, 120, 80, SWP_NOACTIVATE);
                LNV_CHECK_OK(lnv_platform_window_show(norm_w));
                (void)RedrawWindow(norm_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
                while (lnv_platform_poll_event(f.p, &ev)) {}
                GdiFlush();
                (void)DwmFlush();
                (void)DwmFlush();

                pt.x = bx + 100;
                pt.y = by + 70;
                hit = WindowFromPoint(pt);
                if (!ov_hwnd_is_own_process_(hit)) {
                    ov_print_hwnd_("in front", hit);
                    if (env_on("LNV_TEST_REQUIRE_OVERLAY")) {
                        lnv_test_failf(__FILE__, __LINE__, "LNV_TEST_REQUIRE_OVERLAY=1 but click-through pixel readback was occluded");
                    } else {
                        printf("  skip (T5-OPUS-A): click-through pixel readback occluded by external window (%p)\n",
                               (void *)hit);
                    }
                } else {
                    LNV_CHECK(hit == norm_hwnd);
                    screen_dc = GetDC(NULL);
                    LNV_REQUIRE(screen_dc != NULL);
                    px = GetPixel(screen_dc, pt.x, pt.y);
                    LNV_CHECK(px != CLR_INVALID);
                    if (!(GetRValue(px) > 180 && GetGValue(px) < 80 && GetBValue(px) < 80)) {
                        printf("  diag: before click-through rgb=(%u,%u,%u)\n",
                               (unsigned)GetRValue(px), (unsigned)GetGValue(px), (unsigned)GetBValue(px));
                    }
                    LNV_CHECK(GetRValue(px) > 180 && GetGValue(px) < 80 && GetBValue(px) < 80);

                    LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, norm_w, true));
                    (void)RedrawWindow(norm_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
                    while (lnv_platform_poll_event(f.p, &ev)) {}
                    GdiFlush();
                    (void)DwmFlush();
                    (void)DwmFlush();

                    hit = WindowFromPoint(pt);
                    LNV_CHECK(hit == bg_hwnd);
                    if (ov_hwnd_is_own_process_(hit)) {
                        px = GetPixel(screen_dc, pt.x, pt.y);
                        LNV_CHECK(px != CLR_INVALID);
                        if (!(GetRValue(px) > 180 && GetGValue(px) < 80 && GetBValue(px) < 80)) {
                            printf("  diag: during click-through rgb=(%u,%u,%u)\n",
                                   (unsigned)GetRValue(px), (unsigned)GetGValue(px), (unsigned)GetBValue(px));
                        }
                        /* Normal click-through window must stay visible (red), NOT disappear to blue. */
                        LNV_CHECK(GetRValue(px) > 180 && GetGValue(px) < 80 && GetBValue(px) < 80);
                        printf("  smoke (T5-OPUS-A): click-through pixel readback executed (during rgb=%u,%u,%u)\n",
                               (unsigned)GetRValue(px), (unsigned)GetGValue(px), (unsigned)GetBValue(px));
                    }

                    LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, norm_w, false));
                    (void)RedrawWindow(norm_hwnd, NULL, NULL, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_FRAME);
                    while (lnv_platform_poll_event(f.p, &ev)) {}
                    GdiFlush();
                    (void)DwmFlush();
                    hit = WindowFromPoint(pt);
                    LNV_CHECK(hit == norm_hwnd);
                    if (ov_hwnd_is_own_process_(hit)) {
                        px = GetPixel(screen_dc, pt.x, pt.y);
                        LNV_CHECK(px != CLR_INVALID);
                        if (!(GetRValue(px) > 180 && GetGValue(px) < 80 && GetBValue(px) < 80)) {
                            printf("  diag: after click-through rgb=(%u,%u,%u)\n",
                                   (unsigned)GetRValue(px), (unsigned)GetGValue(px), (unsigned)GetBValue(px));
                        }
                        LNV_CHECK(GetRValue(px) > 180 && GetGValue(px) < 80 && GetBValue(px) < 80);
                    }
                    ReleaseDC(NULL, screen_dc);
                }
                if (g_ov_ct_orig_red_proc_ != NULL && IsWindow(norm_hwnd)) {
                    (void)SetWindowLongPtrW(norm_hwnd, GWLP_WNDPROC, (LONG_PTR)g_ov_ct_orig_red_proc_);
                    g_ov_ct_orig_red_proc_ = NULL;
                }
                lnv_platform_window_destroy(norm_w);
                DestroyWindow(bg_hwnd);
                (void)UnregisterClassW(bgwc.lpszClassName, bgwc.hInstance);
            }

            /* SMOKE TEST (CONTRIBUTING §4.1): Parent destroy with a TRANSPARENT|NO_ACTIVATE child
             * under failed detach (mask=2u). The prior destroy order showed no observable symptom
             * on Win11 10.0.26300, so reverting the ordering fix still passes this check; it guards
             * clean teardown and absence of crashes/leaks. */
            {
                LnvPlatformWindow *ov_parent = NULL;
                LnvPlatformWindow *ov_child = NULL;
                HWND child_hwnd = NULL;
                wd = lnv_platform_window_desc_default();
                wd.width = 200;
                wd.height = 140;
                wd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
                wd.title = "Overlay Parent";
                LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &ov_parent) == LNV_OK);
                wd = lnv_platform_window_desc_default();
                wd.width = 120;
                wd.height = 80;
                wd.parent = ov_parent;
                wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE |
                           LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_HIDDEN;
                wd.title = "Overlay Child";
                LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &ov_child) == LNV_OK);
                child_hwnd = (HWND)ov_child->surface.window;
                LNV_REQUIRE(child_hwnd != NULL && IsWindow(child_hwnd));

                lnv_sdl_set_detach_fail_for_test_(f.p, 2u);
                lnv_platform_window_destroy(ov_parent);
                lnv_sdl_set_detach_fail_for_test_(f.p, 0u);

                LNV_CHECK(ov_child->native_lost);
                LNV_CHECK(!IsWindow(child_hwnd));
                lnv_platform_window_destroy(ov_child);
            }

            lnv_platform_window_destroy(fg_win);
        }
    }
#elif defined(__APPLE__)
    /* What it looks like is in test_window_cocoa.m. */
    LNV_CHECK(cx.window_transparent && cx.window_click_through && cx.window_opacity);
    LNV_CHECK_EQ_U64(cx.window_materials, 0xEu);
    LNV_CHECK(cx.window_no_activate);
    wd.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE | LNV_PLATFORM_WINDOW_HIDDEN;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
    lnv_platform_window_destroy(w);
#elif defined(__linux__) && !defined(__ANDROID__)
    {
        LnvPlatformCaps caps;
        lnv_platform_caps(f.p, &caps);
        if (strcmp(caps.video_driver, "x11") == 0) {
            /* Detailed X11 compositor/XComposite/XShape/XTEST tests live in conformance.platform.x11_overlay. */
            LNV_CHECK(cx.window_no_activate);
            LNV_CHECK_EQ_U64(cx.window_materials, 0u);
            wd.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE | LNV_PLATFORM_WINDOW_HIDDEN;
            LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
            if (!cx.window_opacity) {
                LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, w, 0.5f), LNV_ERR_UNSUPPORTED);
            }
            lnv_platform_window_destroy(w);
            if (!cx.window_transparent) {
                wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_HIDDEN;
                LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &wd, &w), LNV_ERR_UNSUPPORTED);
            }
        } else if (strcmp(caps.video_driver, "wayland") == 0) {
            LNV_CHECK(!cx.window_no_activate);
            LNV_CHECK(!cx.window_always_on_top);
            LNV_CHECK(!cx.window_position);
            LNV_CHECK_EQ_U64(cx.window_materials, 0u);
            wd.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE | LNV_PLATFORM_WINDOW_HIDDEN;
            LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &wd, &w), LNV_ERR_UNSUPPORTED);
            wd.flags = LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP | LNV_PLATFORM_WINDOW_HIDDEN;
            LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &wd, &w), LNV_ERR_UNSUPPORTED);
        } else {
            LNV_CHECK(!cx.window_transparent);
            LNV_CHECK(!cx.window_click_through);
            LNV_CHECK(!cx.window_opacity);
            LNV_CHECK(!cx.window_no_activate);
        }
    }
#else
    LNV_CHECK(!cx.window_transparent);
    LNV_CHECK(!cx.window_click_through);
    LNV_CHECK(!cx.window_opacity);
    LNV_CHECK(!cx.window_no_activate);
    wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &wd, &w), LNV_ERR_UNSUPPORTED);
    wd.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &wd, &w), LNV_ERR_UNSUPPORTED);
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_click_through(f.p, w, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, w, 0.5f), LNV_ERR_UNSUPPORTED);
    lnv_platform_window_destroy(w);
#endif
    sfx_destroy(&f);
}

#if defined(_WIN32)
typedef LONG (NTAPI *LnvNtQueryTimerResolutionFn_)(PULONG min_res, PULONG max_res, PULONG cur_res);

static bool query_timer_res_100ns_(ULONG *out_min, ULONG *out_max, ULONG *out_cur)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    LnvNtQueryTimerResolutionFn_ fn = NULL;
    if (ntdll == NULL) return false;
    fn = (LnvNtQueryTimerResolutionFn_)(uintptr_t)GetProcAddress(ntdll, "NtQueryTimerResolution");
    if (fn == NULL) return false;
    return fn(out_min, out_max, out_cur) == 0;
}

static double measure_sleep1_avg_ms_(int rounds)
{
    int64_t t0, t1;
    int i;
    /* Warm up one Sleep(1) to avoid first-slice quantization bias. */
    Sleep(1);
    t0 = lnv_time_now_ns();
    for (i = 0; i < rounds; ++i) Sleep(1);
    t1 = lnv_time_now_ns();
    return ((double)(t1 - t0) / 1e6) / (double)rounds;
}

typedef struct WakeNoWinArg_ {
    LnvPlatform *p;
} WakeNoWinArg_;

static void wake_no_win_thread_(void *user)
{
    WakeNoWinArg_ *a = (WakeNoWinArg_ *)user;
    lnv_sleep_ns(10 * LNV_NS_PER_MS);
    lnv_platform_wake(a->p);
}
#endif

static void test_timer_resolution_and_wait(void)
{
    SdlFx f;
    bool skipped = false;
    static const int k_targets_ms[3] = {2, 5, 8};
    size_t ti;
    LnvEvent ev;
#if defined(_WIN32)
    ULONG min_r = 0u, max_r = 0u, cur_before = 0u, cur_after = 0u;
    bool have_ntq = query_timer_res_100ns_(&min_r, &max_r, &cur_before);
    double sleep_before = measure_sleep1_avg_ms_(10);
    double sleep_after = 0.0;
    const char *hint = NULL;
    (void)SDL_ResetHint(SDL_HINT_TIMER_RESOLUTION);
#endif

    if (!sfx_init(&f, &skipped)) return;
#if defined(_WIN32)
    hint = SDL_GetHint(SDL_HINT_TIMER_RESOLUTION);
    sleep_after = measure_sleep1_avg_ms_(10);
    if (have_ntq) (void)query_timer_res_100ns_(&min_r, &max_r, &cur_after);
    printf("  timer_res: hint=%s sleep1_before=%.2fms sleep1_after=%.2fms ntq_before=%lu ntq_after=%lu (100ns)\n",
           hint != NULL ? hint : "(null)", sleep_before, sleep_after,
           (unsigned long)cur_before, (unsigned long)cur_after);
    LNV_CHECK(hint != NULL && strcmp(hint, "0") == 0);
    if (have_ntq) {
        /* NtQueryTimerResolution returns 100 ns units (larger = coarser). Only assert OS tick did
         * not become finer than before (or remains >= 10 ms); Sleep(1) averages jitter and are printed only. */
        LNV_CHECK(cur_after >= cur_before || cur_after >= 100000u);
    } else if (sleep_before >= 8.0) {
        LNV_CHECK(sleep_after >= 8.0);
    }
#endif

    for (ti = 0u; ti < 3u; ++ti) {
        int target_ms = k_targets_ms[ti];
        int r, i, j, rounds = 10, retries = 0;
        double samples[10];
        double sum_ms = 0.0, min_ms = 1e9, max_ms = 0.0, avg_ms, med_ms;
        /* Drain any startup events first. */
        while (lnv_platform_poll_event(f.p, &ev)) {}
        for (r = 0; r < rounds; ++r) {
            int64_t t0 = lnv_time_now_ns();
            bool got = lnv_platform_wait_event(f.p, (int64_t)target_ms * LNV_NS_PER_MS, &ev);
            double dt_ms = (double)(lnv_time_now_ns() - t0) / 1e6;
            if (got && retries < 20) {
                retries++;
                --r;
                continue;
            }
            LNV_CHECK(!got);
            samples[r] = dt_ms;
            sum_ms += dt_ms;
            if (dt_ms < min_ms) min_ms = dt_ms;
            if (dt_ms > max_ms) max_ms = dt_ms;
        }
        for (i = 0; i < rounds; ++i) {
            for (j = i + 1; j < rounds; ++j) {
                if (samples[j] < samples[i]) {
                    double tmp = samples[i];
                    samples[i] = samples[j];
                    samples[j] = tmp;
                }
            }
        }
        med_ms = (samples[rounds / 2 - 1] + samples[rounds / 2]) * 0.5;
        avg_ms = sum_ms / (double)rounds;
        printf("  wait_%dms: min=%.2f med=%.2f avg=%.2f max=%.2f med_err=%+.2fms\n",
               target_ms, min_ms, med_ms, avg_ms, max_ms, med_ms - (double)target_ms);
        LNV_CHECK(med_ms >= (double)target_ms - 0.5);
#if defined(_WIN32)
        /* T5-PERF-07 specifically guarantees high-res timed waits on Windows. */
        LNV_CHECK(med_ms <= (double)target_ms + 4.0);
#else
        /* Non-Windows keeps unchanged SDL_WaitEventTimeout. macOS CI VMs measured a ~9 ms floor
         * (run 50992632865: wait_2ms min=6.89 med=9.10, wait_5ms min=6.06 med=9.13,
         * wait_8ms min=9.16 med=9.56; real Mac untested, KI-1115), so guard against hangs only. */
        LNV_CHECK(med_ms <= (double)target_ms + 25.0);
#endif
    }

#if defined(_WIN32)
    /* Cross-thread wake with no open window must return well before the 500 ms deadline. */
    {
        WakeNoWinArg_ wa;
        LnvThread *thr = NULL;
        int64_t t0;
        double dt_ms;
        wa.p = f.p;
        LNV_REQUIRE(lnv_thread_create(NULL, wake_no_win_thread_, &wa, "wake-nowin", &thr) == LNV_OK);
        t0 = lnv_time_now_ns();
        (void)lnv_platform_wait_event(f.p, 500 * LNV_NS_PER_MS, &ev);
        dt_ms = (double)(lnv_time_now_ns() - t0) / 1e6;
        lnv_thread_join(thr);
        printf("  wake_no_window: %.2fms\n", dt_ms);
        LNV_CHECK(dt_ms < 150.0);
    }
    sfx_destroy(&f);

    /* Explicit app-set SDL_HINT_TIMER_RESOLUTION must be respected (not overwritten to "0"). */
    (void)SDL_SetHint(SDL_HINT_TIMER_RESOLUTION, "2");
    if (sfx_init(&f, &skipped)) {
        hint = SDL_GetHint(SDL_HINT_TIMER_RESOLUTION);
        LNV_CHECK(hint != NULL && strcmp(hint, "2") == 0);
        sfx_destroy(&f);
    }
    (void)SDL_ResetHint(SDL_HINT_TIMER_RESOLUTION);
#else
    sfx_destroy(&f);
#endif
}

typedef struct DialogCbWakeArg_ {
    void *req;
} DialogCbWakeArg_;

static void dialog_cb_wake_thread_(void *user)
{
    static const char *const k_files[] = {"C:/example.txt", NULL};
    DialogCbWakeArg_ *a = (DialogCbWakeArg_ *)user;
    lnv_sleep_ns(10 * LNV_NS_PER_MS);
    lnv_sdl_dialog_fire_cb_for_test_(a->req, k_files, 0);
}

/* Regression (PR #411 item 1): dialog callbacks push SDL events from a worker thread without
 * calling lnv_platform_wake; timed waits using MsgWaitForMultipleObjectsEx must still wake promptly. */
static void test_dialog_callback_wakes_wait(void)
{
    SdlFx f;
    bool skipped = false;
    DialogCbWakeArg_ da;
    LnvThread *thr = NULL;
    LnvEvent ev;
    int64_t t0;
    double dt_ms = 0.0;
    bool got = false;
    if (!sfx_init(&f, &skipped)) return;
    while (lnv_platform_poll_event(f.p, &ev)) {}
    da.req = lnv_sdl_dialog_make_req_for_test_(f.p, 42u);
    LNV_REQUIRE(da.req != NULL);
    LNV_REQUIRE(lnv_thread_create(NULL, dialog_cb_wake_thread_, &da, "dlg-wake", &thr) == LNV_OK);
    t0 = lnv_time_now_ns();
    /* If nothing wakes it, it takes all of the ten seconds: a shared Mac has taken 152 ms, most of them to run the other thread. */
    got = lnv_platform_wait_event(f.p, 10 * LNV_NS_PER_SEC, &ev);
    dt_ms = (double)(lnv_time_now_ns() - t0) / 1e6;
    lnv_thread_join(thr);
    printf("  dialog_callback_wake: got=%d type=0x%x req_id=%llu dt=%.2fms\n",
           got ? 1 : 0, (unsigned)ev.type, (unsigned long long)ev.u.dialog.request_id, dt_ms);
    LNV_CHECK(got && ev.type == LNV_EVENT_FILE_DIALOG && ev.u.dialog.request_id == 42u);
    LNV_CHECK(dt_ms < 5000.0);
    sfx_destroy(&f);
}

#if defined(__linux__) && !defined(__ANDROID__)
static bool has_exe_in_path_(const char *name)
{
    const char *path_env = getenv("PATH");
    const char *p;
    char cand[1024];
    if (name == NULL || name[0] == '\0' || path_env == NULL) return false;
    p = path_env;
    for (;;) {
        const char *sep = strchr(p, ':');
        size_t dlen = (sep != NULL) ? (size_t)(sep - p) : strlen(p);
        size_t nlen = strlen(name);
        if (dlen > 0u && dlen + 1u + nlen + 1u <= sizeof(cand)) {
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            memcpy(cand + dlen + 1u, name, nlen + 1u);
            if (access(cand, X_OK) == 0) return true;
        }
        if (sep == NULL) break;
        p = sep + 1;
    }
    return false;
}

static bool run_argv_capture_(const char *const argv[], char *out_buf, size_t out_cap)
{
    int pfd[2];
    pid_t pid;
    size_t n = 0u;
    int status = 0;
    if (out_buf != NULL && out_cap > 0u) out_buf[0] = '\0';
    if (argv == NULL || argv[0] == NULL) return false;
    if (pipe(pfd) != 0) return false;
    pid = fork();
    if (pid < 0) {
        (void)close(pfd[0]);
        (void)close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        (void)close(pfd[0]);
        if (out_buf != NULL) {
            (void)dup2(pfd[1], STDOUT_FILENO);
            (void)dup2(pfd[1], STDERR_FILENO);
        } else {
            int dn = open("/dev/null", O_WRONLY);
            if (dn >= 0) {
                (void)dup2(dn, STDOUT_FILENO);
                (void)dup2(dn, STDERR_FILENO);
                (void)close(dn);
            }
        }
        if (pfd[1] != STDOUT_FILENO && pfd[1] != STDERR_FILENO) (void)close(pfd[1]);
        execvp(argv[0], (char *const *)(uintptr_t)argv);
        _exit(127);
    }
    (void)close(pfd[1]);
    while (out_buf != NULL && n + 1u < out_cap) {
        ssize_t got = read(pfd[0], out_buf + n, out_cap - 1u - n);
        if (got > 0) {
            n += (size_t)got;
        } else if (got < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    if (out_buf != NULL && out_cap > 0u) out_buf[n] = '\0';
    /* Drain remaining pipe bytes so child never blocks on stdout. */
    {
        char sink[256];
        while (read(pfd[0], sink, sizeof(sink)) > 0) {
        }
    }
    (void)close(pfd[0]);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void pump_until_media_cmd_(LnvPlatform *p, uint32_t want_cmd, LnvEvent *out_ev, bool *out_found)
{
    int i;
    *out_found = false;
    for (i = 0; i < 100; ++i) {
        LnvEvent ev;
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_MEDIA_CONTROL && ev.u.media_control.cmd == want_cmd) {
                *out_ev = ev;
                *out_found = true;
                return;
            }
        }
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
}
#endif

#if defined(_WIN32)
typedef void *LnvTestHStr_;
typedef struct LnvTestHStrHdr_ { union { PVOID r1; char r2[24]; } u; } LnvTestHStrHdr_;
typedef struct LnvTestTS_ { INT64 duration; } LnvTestTS_;

typedef struct LnvTestIInsp_ { const struct LnvTestIInspVtbl_ *lpVtbl; } LnvTestIInsp_;
struct LnvTestIInspVtbl_ {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(void *This, const GUID *riid, void **ppv);
    ULONG   (STDMETHODCALLTYPE *AddRef)(void *This);
    ULONG   (STDMETHODCALLTYPE *Release)(void *This);
    HRESULT (STDMETHODCALLTYPE *GetIids)(void *This, ULONG *c, IID **iids);
    HRESULT (STDMETHODCALLTYPE *GetRuntimeClassName)(void *This, LnvTestHStr_ *n);
    HRESULT (STDMETHODCALLTYPE *GetTrustLevel)(void *This, int *l);
};

typedef struct LnvTestAsyncInfo_ { const struct LnvTestAsyncInfoVtbl_ *lpVtbl; } LnvTestAsyncInfo_;
struct LnvTestAsyncInfoVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *get_Id)(void *This, UINT32 *id);
    HRESULT (STDMETHODCALLTYPE *get_Status)(void *This, int *status);
    HRESULT (STDMETHODCALLTYPE *get_ErrorCode)(void *This, HRESULT *code);
    HRESULT (STDMETHODCALLTYPE *Cancel)(void *This);
    HRESULT (STDMETHODCALLTYPE *Close)(void *This);
};

typedef struct LnvTestAsyncOp_ { const struct LnvTestAsyncOpVtbl_ *lpVtbl; } LnvTestAsyncOp_;
struct LnvTestAsyncOpVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *put_Completed)(void *This, void *h);
    HRESULT (STDMETHODCALLTYPE *get_Completed)(void *This, void **h);
    HRESULT (STDMETHODCALLTYPE *GetResults)(void *This, void **res);
};

typedef struct LnvTestSessMgrStatics_ { const struct LnvTestSessMgrStaticsVtbl_ *lpVtbl; } LnvTestSessMgrStatics_;
struct LnvTestSessMgrStaticsVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *RequestAsync)(void *This, LnvTestAsyncOp_ **op);
};

typedef struct LnvTestSessView_ { const struct LnvTestSessViewVtbl_ *lpVtbl; } LnvTestSessView_;
struct LnvTestSessViewVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *GetAt)(void *This, UINT32 idx, void **item);
    HRESULT (STDMETHODCALLTYPE *get_Size)(void *This, UINT32 *sz);
};

typedef struct LnvTestSessMgr_ { const struct LnvTestSessMgrVtbl_ *lpVtbl; } LnvTestSessMgr_;
struct LnvTestSessMgrVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *GetCurrentSession)(void *This, void **sess);
    HRESULT (STDMETHODCALLTYPE *GetSessions)(void *This, LnvTestSessView_ **view);
};

typedef struct LnvTestPbControls_ { const struct LnvTestPbControlsVtbl_ *lpVtbl; } LnvTestPbControls_;
struct LnvTestPbControlsVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *get_IsPlayEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsPauseEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsStopEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsRecordEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsFastForwardEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsRewindEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsNextEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsPreviousEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsChannelUpEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsChannelDownEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsPlayPauseToggleEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsShuffleEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsRepeatEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsPlaybackRateEnabled)(void *This, unsigned char *v);
    HRESULT (STDMETHODCALLTYPE *get_IsPlaybackPositionEnabled)(void *This, unsigned char *v);
};

typedef struct LnvTestPbInfo_ { const struct LnvTestPbInfoVtbl_ *lpVtbl; } LnvTestPbInfo_;
struct LnvTestPbInfoVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *get_Controls)(void *This, LnvTestPbControls_ **c);
    HRESULT (STDMETHODCALLTYPE *get_PlaybackStatus)(void *This, int *st);
};

typedef struct LnvTestSessTl_ { const struct LnvTestSessTlVtbl_ *lpVtbl; } LnvTestSessTl_;
struct LnvTestSessTlVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *get_StartTime)(void *This, LnvTestTS_ *v);
    HRESULT (STDMETHODCALLTYPE *get_EndTime)(void *This, LnvTestTS_ *v);
    HRESULT (STDMETHODCALLTYPE *get_MinSeekTime)(void *This, LnvTestTS_ *v);
    HRESULT (STDMETHODCALLTYPE *get_MaxSeekTime)(void *This, LnvTestTS_ *v);
    HRESULT (STDMETHODCALLTYPE *get_Position)(void *This, LnvTestTS_ *v);
};

typedef struct LnvTestSessMedia_ { const struct LnvTestSessMediaVtbl_ *lpVtbl; } LnvTestSessMedia_;
struct LnvTestSessMediaVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *get_Title)(void *This, LnvTestHStr_ *v);
    HRESULT (STDMETHODCALLTYPE *get_Subtitle)(void *This, LnvTestHStr_ *v);
    HRESULT (STDMETHODCALLTYPE *get_AlbumArtist)(void *This, LnvTestHStr_ *v);
    HRESULT (STDMETHODCALLTYPE *get_Artist)(void *This, LnvTestHStr_ *v);
    HRESULT (STDMETHODCALLTYPE *get_AlbumTitle)(void *This, LnvTestHStr_ *v);
    HRESULT (STDMETHODCALLTYPE *get_TrackNumber)(void *This, int *v);
    HRESULT (STDMETHODCALLTYPE *get_Genres)(void *This, void **v);
    HRESULT (STDMETHODCALLTYPE *get_AlbumTrackCount)(void *This, int *v);
    HRESULT (STDMETHODCALLTYPE *get_PlaybackType)(void *This, void **v);
    HRESULT (STDMETHODCALLTYPE *get_Thumbnail)(void *This, void **v);
};

typedef struct LnvTestSess_ { const struct LnvTestSessVtbl_ *lpVtbl; } LnvTestSess_;
struct LnvTestSessVtbl_ {
    struct LnvTestIInspVtbl_ base;
    HRESULT (STDMETHODCALLTYPE *get_SourceAppUserModelId)(void *This, LnvTestHStr_ *v);
    HRESULT (STDMETHODCALLTYPE *TryGetMediaPropertiesAsync)(void *This, LnvTestAsyncOp_ **op);
    HRESULT (STDMETHODCALLTYPE *GetTimelineProperties)(void *This, LnvTestSessTl_ **tl);
    HRESULT (STDMETHODCALLTYPE *GetPlaybackInfo)(void *This, LnvTestPbInfo_ **info);
    HRESULT (STDMETHODCALLTYPE *TryPlayAsync)(void *This, LnvTestAsyncOp_ **op);
    HRESULT (STDMETHODCALLTYPE *TryPauseAsync)(void *This, LnvTestAsyncOp_ **op);
    void *pad_s[12]; /* Stop (12) .. TryChangeShuffleActiveAsync (23) */
    HRESULT (STDMETHODCALLTYPE *TryChangePlaybackPositionAsync)(void *This, INT64 pos, LnvTestAsyncOp_ **op);
};

typedef HRESULT (WINAPI *LnvTestRoGetFactFn_)(LnvTestHStr_, const GUID *, void **);
typedef HRESULT (WINAPI *LnvTestCreateStrRefFn_)(PCWSTR, UINT32, LnvTestHStrHdr_ *, LnvTestHStr_ *);
typedef HRESULT (WINAPI *LnvTestDelStrFn_)(LnvTestHStr_);
typedef PCWSTR  (WINAPI *LnvTestGetRawFn_)(LnvTestHStr_, UINT32 *);

typedef struct LnvTestCbApi_ {
    LnvTestRoGetFactFn_ get_factory;
    LnvTestCreateStrRefFn_ str_ref;
    LnvTestDelStrFn_ str_del;
    LnvTestGetRawFn_ str_raw;
} LnvTestCbApi_;

static bool win_test_cb_load_(LnvTestCbApi_ *api)
{
    HMODULE m = LoadLibraryExW(L"combase.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    FARPROC fp;
    if (m == NULL) return false;
    fp = GetProcAddress(m, "RoGetActivationFactory"); if (fp == NULL) return false; memcpy(&api->get_factory, &fp, sizeof(fp));
    fp = GetProcAddress(m, "WindowsCreateStringReference"); if (fp == NULL) return false; memcpy(&api->str_ref, &fp, sizeof(fp));
    fp = GetProcAddress(m, "WindowsDeleteString"); if (fp == NULL) return false; memcpy(&api->str_del, &fp, sizeof(fp));
    fp = GetProcAddress(m, "WindowsGetStringRawBuffer"); if (fp == NULL) return false; memcpy(&api->str_raw, &fp, sizeof(fp));
    return true;
}

static bool win_test_wait_op_(LnvTestAsyncOp_ *op)
{
    static const GUID iid_ai = {0x00000036u, 0x0000u, 0x0000u, {0xC0u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x46u}};
    LnvTestAsyncInfo_ *ai = NULL;
    int i, st = 0;
    if (op == NULL) return false;
    if (FAILED(op->lpVtbl->base.QueryInterface(op, &iid_ai, (void **)&ai)) || ai == NULL) return false;
    for (i = 0; i < 400; ++i) {
        st = 0;
        if (FAILED(ai->lpVtbl->get_Status(ai, &st)) || st != 0) break;
        Sleep(5);
    }
    ai->lpVtbl->base.Release(ai);
    return st == 1;
}

static LnvTestSess_ *win_test_find_own_session_(const LnvTestCbApi_ *api, LnvTestSessMgr_ *mgr)
{
    LnvTestSessView_ *view = NULL;
    UINT32 cnt = 0u, i;
    LnvTestSess_ *found = NULL;
    if (FAILED(mgr->lpVtbl->GetSessions(mgr, &view)) || view == NULL) return NULL;
    if (SUCCEEDED(view->lpVtbl->get_Size(view, &cnt))) {
        for (i = 0u; i < cnt; ++i) {
            LnvTestSess_ *s = NULL;
            LnvTestHStr_ id = NULL;
            if (SUCCEEDED(view->lpVtbl->GetAt(view, i, (void **)&s)) && s != NULL) {
                if (SUCCEEDED(s->lpVtbl->get_SourceAppUserModelId(s, &id)) && id != NULL) {
                    UINT32 len = 0u;
                    PCWSTR raw = api->str_raw(id, &len);
                    if (raw != NULL && wcsstr(raw, L"lnv_platform_tests") != NULL) {
                        found = s;
                        s = NULL;
                    }
                    (void)api->str_del(id);
                }
                if (s != NULL) s->lpVtbl->base.Release(s);
                if (found != NULL) break;
            }
        }
    }
    view->lpVtbl->base.Release(view);
    return found;
}

static void win_test_pump_media_cmd_(LnvPlatform *p, uint32_t want_cmd, LnvEvent *out_ev, bool *out_found)
{
    int i;
    *out_found = false;
    for (i = 0; i < 150; ++i) {
        LnvEvent ev;
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_MEDIA_CONTROL && ev.u.media_control.cmd == want_cmd) {
                *out_ev = ev;
                *out_found = true;
                return;
            }
        }
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
}
#endif

#if defined(_WIN32)
typedef struct McWakeTestCtx_ {
    HANDLE entered_evt;
    HANDLE done_evt;
    DWORD sleep_ms;
    LnvMediaControls *mc;
} McWakeTestCtx_;

typedef struct McLiveDrainCtx_ {
    LnvPlatform *p;
    bool saw_media;
} McLiveDrainCtx_;

static void mc_wake_hook_fn_(void *user)
{
    McWakeTestCtx_ *c = (McWakeTestCtx_ *)user;
    SetEvent(c->entered_evt);
    if (c->sleep_ms > 0u) Sleep(c->sleep_ms);
}

static DWORD WINAPI mc_wake_push_thread_(LPVOID arg)
{
    McWakeTestCtx_ *c = (McWakeTestCtx_ *)arg;
    LnvMediaControlEventData d = lnv_media_control_event_data_default();
    d.cmd = LNV_MEDIA_CMD_PAUSE;
    lnv_win32_media_controls_push_for_test_(c->mc, &d);
    return 0u;
}

static DWORD WINAPI mc_wake_watchdog_thread_(LPVOID arg)
{
    HANDLE done = (HANDLE)arg;
    if (WaitForSingleObject(done, 2000u) == WAIT_TIMEOUT) {
        fprintf(stderr, "DEADLOCK: media controls wake timed out after 2000ms\n");
        fflush(stderr);
        ExitProcess(99u);
    }
    return 0u;
}

static void mc_wake_live_cb_(void *user, LnvPlatform *p, uint32_t window_id)
{
    McLiveDrainCtx_ *dc = (McLiveDrainCtx_ *)user;
    LnvEvent ev;
    LNV_UNUSED(window_id);
    while (lnv_platform_poll_event(p, &ev)) {
        if (ev.type == LNV_EVENT_MEDIA_CONTROL && ev.u.media_control.cmd == LNV_MEDIA_CMD_PAUSE) {
            dc->saw_media = true;
        }
    }
}

static void test_media_controls_wake_no_deadlock(void)
{
    /* (a) Callback paused right before wake while UI thread destroys mc and platform. */
    {
        SdlFx f;
        LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
        LnvPlatformWindow *w = NULL;
        LnvMediaControlsDesc md = lnv_media_controls_desc_default();
        LnvMediaControls *mc = NULL;
        McWakeTestCtx_ wc;
        HANDLE th, wd_th;
        bool skipped = false;
        if (!sfx_init(&f, &skipped)) return;
        wd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
        wd.width = 160;
        wd.height = 120;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
        md.app_id = "com.lunivect.waketest.destroy";
        LNV_REQUIRE(lnv_media_controls_create(f.p, w, &md, &mc) == LNV_OK);
        LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING, LNV_MEDIA_CAP_PAUSE));
        memset(&wc, 0, sizeof(wc));
        wc.entered_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
        wc.done_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
        wc.sleep_ms = 80u;
        wc.mc = mc;
        LNV_REQUIRE(wc.entered_evt != NULL && wc.done_evt != NULL);
        lnv_win32_media_controls_set_wake_hook_for_test_(mc_wake_hook_fn_, &wc);
        wd_th = CreateThread(NULL, 0u, mc_wake_watchdog_thread_, wc.done_evt, 0u, NULL);
        th = CreateThread(NULL, 0u, mc_wake_push_thread_, &wc, 0u, NULL);
        LNV_REQUIRE(wd_th != NULL && th != NULL);
        LNV_CHECK_EQ_U64(WaitForSingleObject(wc.entered_evt, 1000u), WAIT_OBJECT_0);
        lnv_media_controls_destroy(mc);
        lnv_platform_window_destroy(w);
        sfx_destroy(&f);
        LNV_CHECK_EQ_U64(WaitForSingleObject(th, 1500u), WAIT_OBJECT_0);
        SetEvent(wc.done_evt);
        WaitForSingleObject(wd_th, 1000u);
        lnv_win32_media_controls_set_wake_hook_for_test_(NULL, NULL);
        CloseHandle(th);
        CloseHandle(wd_th);
        CloseHandle(wc.entered_evt);
        CloseHandle(wc.done_evt);
    }

    /* (b) Callback paused right before wake while UI thread handles SDL live-resize callback and polls. */
    {
        SdlFx f;
        LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
        LnvPlatformWindow *w = NULL;
        LnvMediaControlsDesc md = lnv_media_controls_desc_default();
        LnvMediaControls *mc = NULL;
        McWakeTestCtx_ wc;
        McLiveDrainCtx_ dc;
        SDL_Event se;
        HANDLE th, wd_th;
        bool skipped = false;
        if (!sfx_init(&f, &skipped)) return;
        wd.flags = LNV_PLATFORM_WINDOW_HIDDEN | LNV_PLATFORM_WINDOW_RESIZABLE;
        wd.width = 160;
        wd.height = 120;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
        md.app_id = "com.lunivect.waketest.liveresize";
        LNV_REQUIRE(lnv_media_controls_create(f.p, w, &md, &mc) == LNV_OK);
        LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING, LNV_MEDIA_CAP_PAUSE));
        memset(&dc, 0, sizeof(dc));
        dc.p = f.p;
        LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f.p, mc_wake_live_cb_, &dc));
        memset(&wc, 0, sizeof(wc));
        wc.entered_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
        wc.done_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
        wc.sleep_ms = 80u;
        wc.mc = mc;
        LNV_REQUIRE(wc.entered_evt != NULL && wc.done_evt != NULL);
        lnv_win32_media_controls_set_wake_hook_for_test_(mc_wake_hook_fn_, &wc);
        wd_th = CreateThread(NULL, 0u, mc_wake_watchdog_thread_, wc.done_evt, 0u, NULL);
        th = CreateThread(NULL, 0u, mc_wake_push_thread_, &wc, 0u, NULL);
        LNV_REQUIRE(wd_th != NULL && th != NULL);
        LNV_CHECK_EQ_U64(WaitForSingleObject(wc.entered_evt, 1000u), WAIT_OBJECT_0);
        memset(&se, 0, sizeof(se));
        se.type = SDL_EVENT_WINDOW_EXPOSED;
        se.window.windowID = only_sdl_window();
        se.window.data1 = 1;
        LNV_CHECK(SDL_PushEvent(&se));
        LNV_CHECK_EQ_U64(WaitForSingleObject(th, 1500u), WAIT_OBJECT_0);
        SetEvent(wc.done_evt);
        WaitForSingleObject(wd_th, 1000u);
        lnv_win32_media_controls_set_wake_hook_for_test_(NULL, NULL);
        CloseHandle(th);
        CloseHandle(wd_th);
        CloseHandle(wc.entered_evt);
        CloseHandle(wc.done_evt);
        LNV_CHECK(dc.saw_media);
        LNV_CHECK_OK(lnv_platform_set_live_resize_callback(f.p, NULL, NULL));
        lnv_media_controls_destroy(mc);
        lnv_platform_window_destroy(w);
        sfx_destroy(&f);
    }
}
#endif

#if defined(_WIN32)
typedef struct ArtFailAlloc_ {
    LnvAllocator iface;
    const LnvAllocator *inner;
    bool fail_art;
} ArtFailAlloc_;

static void *art_fail_alloc_(void *user, size_t size, size_t alignment)
{
    ArtFailAlloc_ *a = (ArtFailAlloc_ *)user;
    if (a->fail_art && size >= 16384u) return NULL;
    return a->inner->alloc(a->inner->user, size, alignment);
}

static void *art_fail_realloc_(void *user, void *ptr, size_t old_size, size_t new_size, size_t alignment)
{
    ArtFailAlloc_ *a = (ArtFailAlloc_ *)user;
    if (a->fail_art && new_size >= 16384u) return NULL;
    return a->inner->realloc(a->inner->user, ptr, old_size, new_size, alignment);
}

static void art_fail_free_(void *user, void *ptr, size_t size, size_t alignment)
{
    ArtFailAlloc_ *a = (ArtFailAlloc_ *)user;
    a->inner->free(a->inner->user, ptr, size, alignment);
}

/* 52-platform-new #9: SetLayeredWindowAttributes fails on a window reparented to HWND_MESSAGE;
 * set_opacity must return LNV_ERR_IO and revert the WS_EX_LAYERED bit it added. */
static void test_set_opacity_rollback_sdl3(void)
{
    SdlFx f;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    HWND hwnd;
    LONG_PTR ex_before, ex_after;
    SFX_INIT(&f);
    wd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
    wd.width = 160;
    wd.height = 120;
    wd.title = "Opacity Rollback";
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
    hwnd = (HWND)w->surface.window;
    LNV_REQUIRE(hwnd != NULL && IsWindow(hwnd));
    ex_before = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LNV_CHECK((ex_before & WS_EX_LAYERED) == 0);
    /* Smoke test: on Win11 HWND_MESSAGE forces SetLayeredWindowAttributes failure (child-without-manifest
     * rollback path is covered defensively by restoring ex when (ex & WS_EX_LAYERED) == 0). */
    (void)SetParent(hwnd, HWND_MESSAGE);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, w, 0.5f), LNV_ERR_IO);
    ex_after = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    LNV_CHECK((ex_after & WS_EX_LAYERED) == 0);
    (void)SetParent(hwnd, NULL);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}
#endif

#if defined(__APPLE__)
/* What the system has of this program to show, as text (from an autorelease pool); NULL: nothing. */
static const char *mac_now_playing_(void)
{
    id center = ((id (*)(Class, SEL))objc_msgSend)(objc_getClass("MPNowPlayingInfoCenter"), sel_registerName("defaultCenter"));
    id info = ((id (*)(id, SEL))objc_msgSend)(center, sel_registerName("nowPlayingInfo"));
    id text = ((id (*)(id, SEL))objc_msgSend)(info, sel_registerName("description"));
    return ((const char *(*)(id, SEL))objc_msgSend)(text, sel_registerName("UTF8String"));
}
#endif

static void test_media_controls_sdl3(void)
{
    SdlFx f;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvMediaControlsDesc md = lnv_media_controls_desc_default();
    LnvMediaControls *mc = NULL;
    LnvMediaMetadata meta;
    LnvMediaTimeline tl;
    bool skipped = false;
    uint8_t px4[16] = {
        255u, 0u, 0u, 255u, 0u, 255u, 0u, 255u,
        0u, 0u, 255u, 255u, 255u, 255u, 0u, 255u
    };

    if (!sfx_init(&f, &skipped)) return;
    LNV_UNUSED(wd);
    LNV_UNUSED(w);
    LNV_UNUSED(meta);
    LNV_UNUSED(tl);
    LNV_UNUSED(px4);
    md.app_id = "com.lunivect.conformance";
    md.display_name = "Lunivect Media Test";

#if defined(_WIN32)
    /* Windows desktop SMTC requires a non-NULL window (RFC-0031 §2.2). */
    LNV_CHECK_EQ_INT(lnv_media_controls_create(f.p, NULL, &md, &mc), LNV_ERR_PRECONDITION);
    wd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
    wd.width = 160;
    wd.height = 120;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_media_controls_create(f.p, w, &md, &mc));
    LNV_REQUIRE(mc != NULL);
    /* Second registration on the same platform returns LNV_ERR_BUSY. */
    {
        LnvMediaControls *mc_dup = NULL;
        LNV_CHECK_EQ_INT(lnv_media_controls_create(f.p, w, &md, &mc_dup), LNV_ERR_BUSY);
        LNV_CHECK(mc_dup == NULL);
    }
    /* First publish ONLY PLAY|PAUSE -> the 4 SMTC2 controls must read back disabled. */
    LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING,
                                              LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE));
    meta = lnv_media_metadata_default();
    meta.title = "WinRT SMTC Track";
    meta.artist = "Lunivect";
    meta.album = "Conformance";
    meta.track_id = "win-trk-1";
    meta.duration_ns = 180000000000ll;
    meta.artwork_rgba = px4;
    meta.artwork_width = 2u;
    meta.artwork_height = 2u;
    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));

    /* Dynamic readback & inbound event check via GlobalSystemMediaTransportControlsSessionManager. */
    {
        const char *req_smtc_env = getenv("LNV_TEST_REQUIRE_SMTC");
        bool req_smtc = (req_smtc_env != NULL && strcmp(req_smtc_env, "1") == 0);
        static const GUID iid_mgr_stat = {0x2050c4eeu, 0x11a0u, 0x57deu, {0xaeu, 0xd7u, 0xc9u, 0x7cu, 0x70u, 0x33u, 0x82u, 0x45u}};
        static const WCHAR k_mgr[] = L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager";
        LnvTestCbApi_ cb;
        LnvTestSessMgrStatics_ *stat = NULL;
        LnvTestAsyncOp_ *op = NULL;
        LnvTestSessMgr_ *mgr = NULL;
        LnvTestHStrHdr_ hdr;
        LnvTestHStr_ hs = NULL;
        bool got_sess = false;
        if (win_test_cb_load_(&cb) &&
            SUCCEEDED(cb.str_ref(k_mgr, (UINT32)(sizeof(k_mgr) / sizeof(WCHAR) - 1u), &hdr, &hs)) &&
            SUCCEEDED(cb.get_factory(hs, &iid_mgr_stat, (void **)&stat)) && stat != NULL &&
            SUCCEEDED(stat->lpVtbl->RequestAsync(stat, &op)) && win_test_wait_op_(op) &&
            SUCCEEDED(op->lpVtbl->GetResults(op, (void **)&mgr)) && mgr != NULL) {
            LnvTestSess_ *sess = NULL;
            int tries;
            for (tries = 0; tries < 50 && sess == NULL; ++tries) {
                sess = win_test_find_own_session_(&cb, mgr);
                if (sess == NULL) Sleep(20);
            }
            if (sess != NULL) {
                got_sess = true;
                LnvTestPbInfo_ *pbi = NULL;
                LnvTestPbControls_ *ctrl = NULL;
                LnvTestSessTl_ *stl = NULL;
                LnvTestAsyncOp_ *mop = NULL;
                LnvTestSessMedia_ *mp = NULL;
                unsigned char b_pos = 1u, b_rate = 1u, b_shuf = 1u, b_rep = 1u;
                LnvEvent ev;
                bool found = false;

                /* 1. Metadata-only duration_ns propagates to SMTC EndTime. */
                if (SUCCEEDED(sess->lpVtbl->GetTimelineProperties(sess, &stl)) && stl != NULL) {
                    LnvTestTS_ end_ts = {0};
                    if (SUCCEEDED(stl->lpVtbl->get_EndTime(stl, &end_ts))) {
                        LNV_CHECK_EQ_U64((uint64_t)(end_ts.duration / 10000000ll), 180u);
                    }
                    stl->lpVtbl->base.Release(stl);
                    stl = NULL;
                }
                /* 2. Title, Artist, Album, Thumbnail readback (poll briefly: broker delivers properties async). */
                {
                    bool got_title = false, got_artist = false, got_album = false, got_thumb = false;
                    HRESULT thumb_hr = E_FAIL;
                    int mtries;
                    for (mtries = 0; mtries < 50; ++mtries) {
                        got_title = got_artist = got_album = got_thumb = false;
                        if (SUCCEEDED(sess->lpVtbl->TryGetMediaPropertiesAsync(sess, &mop)) && win_test_wait_op_(mop) &&
                            SUCCEEDED(mop->lpVtbl->GetResults(mop, (void **)&mp)) && mp != NULL) {
                            LnvTestHStr_ s_val = NULL;
                            void *thumb = NULL;
                            if (SUCCEEDED(mp->lpVtbl->get_Title(mp, &s_val)) && s_val != NULL) {
                                UINT32 ln = 0u;
                                got_title = (wcscmp(cb.str_raw(s_val, &ln), L"WinRT SMTC Track") == 0);
                                (void)cb.str_del(s_val);
                            }
                            if (SUCCEEDED(mp->lpVtbl->get_Artist(mp, &s_val)) && s_val != NULL) {
                                UINT32 ln = 0u;
                                got_artist = (wcscmp(cb.str_raw(s_val, &ln), L"Lunivect") == 0);
                                (void)cb.str_del(s_val);
                            }
                            if (SUCCEEDED(mp->lpVtbl->get_AlbumTitle(mp, &s_val)) && s_val != NULL) {
                                UINT32 ln = 0u;
                                got_album = (wcscmp(cb.str_raw(s_val, &ln), L"Conformance") == 0);
                                (void)cb.str_del(s_val);
                            }
                            thumb_hr = mp->lpVtbl->get_Thumbnail(mp, &thumb);
                            if (SUCCEEDED(thumb_hr) && thumb != NULL) {
                                got_thumb = true;
                                ((LnvTestIInsp_ *)thumb)->lpVtbl->Release(thumb);
                            }
                            mp->lpVtbl->base.Release(mp);
                        }
                        if (mop != NULL) { mop->lpVtbl->base.Release(mop); mop = NULL; }
                        if (got_title && got_artist && got_album && got_thumb) break;
                        Sleep(20);
                    }
                    LNV_CHECK(got_title);
                    LNV_CHECK(got_artist);
                    LNV_CHECK(got_album);
                    if (!got_thumb) {
                        fprintf(stderr, "conformance.platform.media_controls: Win32 get_Thumbnail hr=0x%08lx got_title=%d\n",
                                (unsigned long)thumb_hr, (int)got_title);
                    }
                    LNV_CHECK(got_thumb);
                }

                /* 3. Unset caps disable SMTC2 handlers (PR #398 item 4). */
                if (SUCCEEDED(sess->lpVtbl->GetPlaybackInfo(sess, &pbi)) && pbi != NULL) {
                    if (SUCCEEDED(pbi->lpVtbl->get_Controls(pbi, &ctrl)) && ctrl != NULL) {
                        (void)ctrl->lpVtbl->get_IsPlaybackPositionEnabled(ctrl, &b_pos);
                        (void)ctrl->lpVtbl->get_IsPlaybackRateEnabled(ctrl, &b_rate);
                        (void)ctrl->lpVtbl->get_IsShuffleEnabled(ctrl, &b_shuf);
                        (void)ctrl->lpVtbl->get_IsRepeatEnabled(ctrl, &b_rep);
                        LNV_CHECK(b_pos == 0u && b_rate == 0u && b_shuf == 0u && b_rep == 0u);
                        ctrl->lpVtbl->base.Release(ctrl);
                        ctrl = NULL;
                    }
                    pbi->lpVtbl->base.Release(pbi);
                    pbi = NULL;
                }

                /* 4. Enabling full caps turns all 4 handlers on and delivers Pause + SeekTo. */
                LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING,
                                                          LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE |
                                                          LNV_MEDIA_CAP_NEXT | LNV_MEDIA_CAP_PREVIOUS |
                                                          LNV_MEDIA_CAP_SEEK | LNV_MEDIA_CAP_SET_RATE |
                                                          LNV_MEDIA_CAP_SET_SHUFFLE | LNV_MEDIA_CAP_SET_REPEAT));
                LNV_CHECK_OK(lnv_media_controls_set_shuffle_repeat(mc, true, LNV_MEDIA_REPEAT_TRACK));
                tl = lnv_media_timeline_default();
                tl.position_ns = 30000000000ll;
                tl.duration_ns = 180000000000ll;
                tl.playback_rate = 1.0;
                tl.sampled_mono_ns = lnv_time_now_ns() - 10000000000ll; /* 10s ago -> extrapolated >= 39s */
                LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
                /* The broker passes changes on asynchronously: ask until they have arrived. */
                {
                    int64_t pos = 0;
                    int asked;
                    for (asked = 0; asked < 100; ++asked) {
                        Sleep(30);
                        if (SUCCEEDED(sess->lpVtbl->GetTimelineProperties(sess, &stl)) && stl != NULL) {
                            LnvTestTS_ p_ts = {0};
                            if (SUCCEEDED(stl->lpVtbl->get_Position(stl, &p_ts))) pos = p_ts.duration;
                            stl->lpVtbl->base.Release(stl);
                            stl = NULL;
                        }
                        b_pos = b_rate = b_shuf = b_rep = 0u;
                        if (SUCCEEDED(sess->lpVtbl->GetPlaybackInfo(sess, &pbi)) && pbi != NULL) {
                            if (SUCCEEDED(pbi->lpVtbl->get_Controls(pbi, &ctrl)) && ctrl != NULL) {
                                (void)ctrl->lpVtbl->get_IsPlaybackPositionEnabled(ctrl, &b_pos);
                                (void)ctrl->lpVtbl->get_IsPlaybackRateEnabled(ctrl, &b_rate);
                                (void)ctrl->lpVtbl->get_IsShuffleEnabled(ctrl, &b_shuf);
                                (void)ctrl->lpVtbl->get_IsRepeatEnabled(ctrl, &b_rep);
                                ctrl->lpVtbl->base.Release(ctrl);
                                ctrl = NULL;
                            }
                            pbi->lpVtbl->base.Release(pbi);
                            pbi = NULL;
                        }
                        if (pos >= 390000000ll && b_pos != 0u && b_rate != 0u && b_shuf != 0u && b_rep != 0u) break;
                    }
                    LNV_CHECK(pos >= 390000000ll);
                    LNV_CHECK(b_pos != 0u && b_rate != 0u && b_shuf != 0u && b_rep != 0u);
                }
                /* Inbound Pause & SetPosition. */
                if (SUCCEEDED(sess->lpVtbl->TryPauseAsync(sess, &mop)) && mop != NULL) {
                    (void)win_test_wait_op_(mop);
                    mop->lpVtbl->base.Release(mop);
                    mop = NULL;
                }
                win_test_pump_media_cmd_(f.p, LNV_MEDIA_CMD_PAUSE, &ev, &found);
                LNV_CHECK(found);
                if (SUCCEEDED(sess->lpVtbl->TryChangePlaybackPositionAsync(sess, 420000000ll, &mop)) && mop != NULL) {
                    (void)win_test_wait_op_(mop);
                    mop->lpVtbl->base.Release(mop);
                    mop = NULL;
                }
                win_test_pump_media_cmd_(f.p, LNV_MEDIA_CMD_SEEK_TO, &ev, &found);
                LNV_CHECK(found);
                if (found) LNV_CHECK_EQ_U64((uint64_t)ev.u.media_control.position_ns, 42000000000ull);

                /* Extreme position INT64_MAX must saturate to INT64_MAX instead of overflowing negative (#3). */
                if (SUCCEEDED(sess->lpVtbl->TryChangePlaybackPositionAsync(sess, INT64_MAX, &mop)) && mop != NULL) {
                    (void)win_test_wait_op_(mop);
                    mop->lpVtbl->base.Release(mop);
                    mop = NULL;
                }
                win_test_pump_media_cmd_(f.p, LNV_MEDIA_CMD_SEEK_TO, &ev, &found);
                LNV_CHECK(found);
                if (found) {
                    LNV_CHECK(ev.u.media_control.position_ns >= 0);
                    LNV_CHECK_EQ_U64((uint64_t)ev.u.media_control.position_ns, (uint64_t)INT64_MAX);
                }

                /* 5. Empty artist/album strings (WinRT represents "" as S_OK + NULL HSTRING) must return LNV_OK. */
                {
                    LnvMediaMetadata em = lnv_media_metadata_default();
                    bool got_empty_title = false;
                    int etries;
                    em.title = "Empty Tags Track";
                    em.artist = "";
                    em.album = "";
                    em.track_id = "empty-tags-1";
                    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &em));
                    for (etries = 0; etries < 50; ++etries) {
                        got_empty_title = false;
                        if (SUCCEEDED(sess->lpVtbl->TryGetMediaPropertiesAsync(sess, &mop)) && win_test_wait_op_(mop) &&
                            SUCCEEDED(mop->lpVtbl->GetResults(mop, (void **)&mp)) && mp != NULL) {
                            LnvTestHStr_ s_val = NULL;
                            if (SUCCEEDED(mp->lpVtbl->get_Title(mp, &s_val)) && s_val != NULL) {
                                UINT32 ln = 0u;
                                got_empty_title = (wcscmp(cb.str_raw(s_val, &ln), L"Empty Tags Track") == 0);
                                (void)cb.str_del(s_val);
                            }
                            mp->lpVtbl->base.Release(mp);
                        }
                        if (mop != NULL) { mop->lpVtbl->base.Release(mop); mop = NULL; }
                        if (got_empty_title) break;
                        Sleep(20);
                    }
                    LNV_CHECK(got_empty_title);
                }
                sess->lpVtbl->base.Release(sess);
            } else {
                printf("  [INFO] WinRT SMTC session list did not expose own test session (headless session?)\n");
            }
            mgr->lpVtbl->base.Release(mgr);
        }
        if (!req_smtc && !got_sess) {
            printf("  SKIP: no SMTC session\n");
        }
        LNV_REQUIRE(!req_smtc || got_sess);
        if (op != NULL) op->lpVtbl->base.Release(op);
        if (stat != NULL) stat->lpVtbl->base.Release(stat);
    }

    /* Destroying bound window detaches SMTC and returns PRECONDITION on updates (OQ-2). */
    lnv_platform_window_destroy(w);
    w = NULL;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PAUSED, 0u), LNV_ERR_PRECONDITION);
    lnv_media_controls_destroy(mc);
    mc = NULL;
#elif defined(__linux__) && !defined(__ANDROID__)
    {
        const char *bus_addr = getenv("DBUS_SESSION_BUS_ADDRESS");
        const char *req_env = getenv("LNV_TEST_REQUIRE_DBUS");
        bool req_dbus = (req_env != NULL && strcmp(req_env, "1") == 0);
        if (bus_addr == NULL || bus_addr[0] == '\0') {
            /* A session of systemd has its bus in XDG_RUNTIME_DIR, and then it is used without the variable too. */
            const char *runtime = getenv("XDG_RUNTIME_DIR");
            char socket_path[512];
            struct stat st;
            const int n = runtime != NULL ? snprintf(socket_path, sizeof(socket_path), "%s/bus", runtime) : -1;
            const bool bus_there = n > 0 && (size_t)n < sizeof(socket_path) && stat(socket_path, &st) == 0 && S_ISSOCK(st.st_mode);
            const LnvResult rc = lnv_media_controls_create(f.p, NULL, &md, &mc);
            LNV_CHECK(rc == LNV_ERR_UNSUPPORTED || (bus_there && rc == LNV_OK));
            lnv_media_controls_destroy(mc);
            mc = NULL;
            LNV_REQUIRE(!req_dbus);
            printf("[SKIP] conformance.platform.media_controls: DBUS_SESSION_BUS_ADDRESS unset (%s)\n", lnv_result_name(rc));
        } else {
            char bus_name[280];
            char dest_arg[300];
            char obj_arg[160];
            char out[8192];
            LnvResult rc;
            /* Test digit-leading segment sanitization (PR #398 item 3d). */
            md.app_id = "com.3dmusic.player";
            rc = lnv_media_controls_create(f.p, NULL, &md, &mc);
            if (rc == LNV_ERR_UNSUPPORTED) {
                LNV_REQUIRE(!req_dbus);
                printf("[SKIP] conformance.platform.media_controls: libdbus/session bus unavailable\n");
            } else {
                LnvMediaControls *mc_dup = NULL;
                uint64_t tid_mc, tid_sp;
                bool found = false;
                LnvEvent ev;
                int64_t t_tl0;
                int tries;
                memset(&ev, 0, sizeof(ev));
                LNV_REQUIRE(rc == LNV_OK);
                /* Second live instance on the same platform returns LNV_ERR_BUSY. */
                LNV_CHECK_EQ_INT(lnv_media_controls_create(f.p, NULL, &md, &mc_dup), LNV_ERR_BUSY);
                LNV_CHECK(mc_dup == NULL);
                LNV_REQUIRE(lnv_linux_media_controls_bus_name_for_test_(mc, bus_name, sizeof(bus_name)));
                /* Initially allow PLAY|PAUSE|SEEK|NEXT|SET_RATE|SET_SHUFFLE|SET_REPEAT. */
                LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING,
                                                          LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE |
                                                          LNV_MEDIA_CAP_SEEK | LNV_MEDIA_CAP_NEXT |
                                                          LNV_MEDIA_CAP_SET_RATE | LNV_MEDIA_CAP_SET_SHUFFLE |
                                                          LNV_MEDIA_CAP_SET_REPEAT));
                LNV_CHECK_OK(lnv_media_controls_set_shuffle_repeat(mc, true, LNV_MEDIA_REPEAT_TRACK));
                /* First metadata without track_id must NOT use TrackList/NoTrack:
                 * - updating only duration/artwork (same title/artist/album) keeps the SAME auto_N path;
                 * - changing title MUST advance to a new auto_N path;
                 * - SetPosition referencing the previous track's auto_N must be ignored (PR #398 follow-up #8). */
                meta = lnv_media_metadata_default();
                meta.title = "AutoPath Track";
                meta.duration_ns = 60000000000ll;
                LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
                if (has_exe_in_path_("dbus-send")) {
                    bool got_auto = false;
                    char auto_path1[128] = "";
                    char auto_path2[128] = "";
                    char auto_path3[128] = "";
                    const char *argv_auto[9];
                    (void)snprintf(dest_arg, sizeof(dest_arg), "--dest=%s", bus_name);
                    argv_auto[0] = "dbus-send";
                    argv_auto[1] = "--session";
                    argv_auto[2] = "--print-reply";
                    argv_auto[3] = dest_arg;
                    argv_auto[4] = "/org/mpris/MediaPlayer2";
                    argv_auto[5] = "org.freedesktop.DBus.Properties.Get";
                    argv_auto[6] = "string:org.mpris.MediaPlayer2.Player";
                    argv_auto[7] = "string:Metadata";
                    argv_auto[8] = NULL;
                    for (tries = 0; tries < 50; ++tries) {
                        if (run_argv_capture_(argv_auto, out, sizeof(out)) &&
                            strstr(out, "/org/lunivect/MediaPlayer2/Track/auto_") != NULL) {
                            const char *ap = strstr(out, "/org/lunivect/MediaPlayer2/Track/auto_");
                            size_t al = 0u;
                            while (ap[al] != '\0' && ap[al] != '"' && al + 1u < sizeof(auto_path1)) {
                                auto_path1[al] = ap[al];
                                ++al;
                            }
                            auto_path1[al] = '\0';
                            got_auto = true;
                            break;
                        }
                        lnv_sleep_ns(20 * LNV_NS_PER_MS);
                    }
                    LNV_CHECK(got_auto);
                    LNV_CHECK(strstr(out, "NoTrack") == NULL);

                    /* Same title/artist/album with late duration update keeps auto_path1. */
                    meta.duration_ns = 90000000000ll;
                    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
                    got_auto = false;
                    for (tries = 0; tries < 50; ++tries) {
                        if (run_argv_capture_(argv_auto, out, sizeof(out)) &&
                            strstr(out, "90000000") != NULL) {
                            const char *ap = strstr(out, "/org/lunivect/MediaPlayer2/Track/auto_");
                            if (ap != NULL) {
                                size_t al = 0u;
                                while (ap[al] != '\0' && ap[al] != '"' && al + 1u < sizeof(auto_path2)) {
                                    auto_path2[al] = ap[al];
                                    ++al;
                                }
                                auto_path2[al] = '\0';
                            }
                            got_auto = true;
                            break;
                        }
                        lnv_sleep_ns(20 * LNV_NS_PER_MS);
                    }
                    LNV_CHECK(got_auto);
                    LNV_CHECK(auto_path1[0] != '\0' && strcmp(auto_path1, auto_path2) == 0);

                    /* Changing title advances auto_N so stale SetPosition for track 1 is rejected. */
                    meta.title = "AutoPath Next Song";
                    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
                    got_auto = false;
                    for (tries = 0; tries < 50; ++tries) {
                        if (run_argv_capture_(argv_auto, out, sizeof(out)) &&
                            strstr(out, "AutoPath Next Song") != NULL) {
                            const char *ap = strstr(out, "/org/lunivect/MediaPlayer2/Track/auto_");
                            if (ap != NULL) {
                                size_t al = 0u;
                                while (ap[al] != '\0' && ap[al] != '"' && al + 1u < sizeof(auto_path3)) {
                                    auto_path3[al] = ap[al];
                                    ++al;
                                }
                                auto_path3[al] = '\0';
                            }
                            got_auto = true;
                            break;
                        }
                        lnv_sleep_ns(20 * LNV_NS_PER_MS);
                    }
                    LNV_CHECK(got_auto);
                    LNV_CHECK(auto_path3[0] != '\0' && strcmp(auto_path1, auto_path3) != 0);
                    {
                        char stale_obj[160];
                        const char *a_stale[] = {"dbus-send", "--session", "--print-reply", dest_arg,
                                                 "/org/mpris/MediaPlayer2",
                                                 "org.mpris.MediaPlayer2.Player.SetPosition",
                                                 stale_obj, "int64:15000000", NULL};
                        bool got_stale_seek = false;
                        int64_t t_wait0;
                        (void)snprintf(stale_obj, sizeof(stale_obj), "objpath:%s", auto_path1);
                        LNV_CHECK(run_argv_capture_(a_stale, NULL, 0u));
                        t_wait0 = lnv_time_now_ns();
                        while ((lnv_time_now_ns() - t_wait0) < 150 * LNV_NS_PER_MS) {
                            LnvEvent sev;
                            while (lnv_platform_poll_event(f.p, &sev)) {
                                if (sev.type == LNV_EVENT_MEDIA_CONTROL &&
                                    sev.u.media_control.cmd == LNV_MEDIA_CMD_SEEK_TO) {
                                    got_stale_seek = true;
                                }
                            }
                            lnv_sleep_ns(10 * LNV_NS_PER_MS);
                        }
                        LNV_CHECK(!got_stale_seek);
                    }
                }

                meta = lnv_media_metadata_default();
                meta.title = "MPRIS Test Track";
                meta.artist = "Lunivect";
                meta.album = "RFC-0031";
                meta.track_id = "lnx-trk-1";
                meta.duration_ns = 90000000000ll;
                meta.artwork_rgba = px4;
                meta.artwork_width = 2u;
                meta.artwork_height = 2u;
                LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
                tl = lnv_media_timeline_default();
                tl.position_ns = 12000000000ll;
                tl.duration_ns = 90000000000ll;
                tl.playback_rate = 1.0;
                t_tl0 = lnv_time_now_ns();
                tl.sampled_mono_ns = t_tl0;
                LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));

                /* Shared D-Bus worker thread check when system_prefs is also active. */
                tid_mc = lnv_linux_media_controls_dbus_tid_for_test_(f.p);
                for (tries = 0; tries < 50 && tid_mc == 0ull; ++tries) {
                    lnv_sleep_ns(10 * LNV_NS_PER_MS);
                    tid_mc = lnv_linux_media_controls_dbus_tid_for_test_(f.p);
                }
                LNV_CHECK(tid_mc != 0ull);
                if (lnv_linux_sdl_sys_prefs_state_for_test_(f.p) != NULL) {
                    tid_sp = lnv_linux_system_prefs_dbus_tid_for_test_(lnv_linux_sdl_sys_prefs_state_for_test_(f.p));
                    LNV_CHECK_EQ_U64(tid_sp, tid_mc);
                }

                if (has_exe_in_path_("dbus-send")) {
                    char art_path[256] = "";
                    char art_dir[256] = "";
                    char track_path[128] = "";
                    bool got_props = false;
                    const char *argv_getall[8];
                    (void)snprintf(dest_arg, sizeof(dest_arg), "--dest=%s", bus_name);
                    argv_getall[0] = "dbus-send";
                    argv_getall[1] = "--session";
                    argv_getall[2] = "--print-reply";
                    argv_getall[3] = dest_arg;
                    argv_getall[4] = "/org/mpris/MediaPlayer2";
                    argv_getall[5] = "org.freedesktop.DBus.Properties.GetAll";
                    argv_getall[6] = "string:org.mpris.MediaPlayer2.Player";
                    argv_getall[7] = NULL;
                    for (tries = 0; tries < 50; ++tries) {
                        if (run_argv_capture_(argv_getall, out, sizeof(out)) &&
                            strstr(out, "MPRIS Test Track") != NULL &&
                            strstr(out, "Playing") != NULL) {
                            got_props = true;
                            break;
                        }
                        lnv_sleep_ns(20 * LNV_NS_PER_MS);
                    }
                    LNV_CHECK(got_props);
                    LNV_CHECK(strstr(out, "boolean true") != NULL); /* Shuffle = true */
                    LNV_CHECK(strstr(out, "\"Track\"") != NULL);      /* LoopStatus = Track */
                    LNV_CHECK(strstr(out, "file:///tmp/lnv-mpris-") != NULL);
                    {
                        const char *tp = strstr(out, "/org/lunivect/MediaPlayer2/Track/");
                        if (tp != NULL) {
                            size_t len = 0u;
                            while (tp[len] != '\0' && tp[len] != '"' && len + 1u < sizeof(track_path)) {
                                track_path[len] = tp[len];
                                ++len;
                            }
                            track_path[len] = '\0';
                        }
                        LNV_CHECK(track_path[0] != '\0');
                    }
                    {
                        const char *u = strstr(out, "file:///tmp/lnv-mpris-");
                        if (u != NULL) {
                            const char *s = u + 7;
                            size_t len = 0u;
                            while (s[len] != '\0' && s[len] != '"' && len + 1u < sizeof(art_path)) {
                                art_path[len] = s[len];
                                ++len;
                            }
                            art_path[len] = '\0';
                            {
                                char *sl = strrchr(art_path, '/');
                                if (sl != NULL) {
                                    size_t dl = (size_t)(sl - art_path);
                                    memcpy(art_dir, art_path, dl);
                                    art_dir[dl] = '\0';
                                }
                            }
                            LNV_CHECK(access(art_path, F_OK) == 0);
                        }
                    }

                    /* Protocol checks: Peer.Ping replies; OpenUri/unknown path/Volume/CanPlay/Rate 1e300 fail cleanly. */
                    {
                        const char *a_ping[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Peer.Ping", NULL};
                        const char *a_badpath[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/wrong/path", "org.freedesktop.DBus.Peer.Ping", NULL};
                        const char *a_openuri[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.OpenUri", "string:https://example.com", NULL};
                        const char *a_vol[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Set", "string:org.mpris.MediaPlayer2.Player", "string:Volume", "variant:double:0.5", NULL};
                        const char *a_canplay[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Set", "string:org.mpris.MediaPlayer2.Player", "string:CanPlay", "variant:boolean:false", NULL};
                        const char *a_rate_big[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Set", "string:org.mpris.MediaPlayer2.Player", "string:Rate", "variant:double:1e300", NULL};
                        const char *a_setpos_badtrk[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.SetPosition", "objpath:/wrong/track", "int64:15000000", NULL};
                        const char *a_setpos_noargs[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.SetPosition", NULL};
                        const char *a_setpos_badtype[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.SetPosition", "string:/a", "int64:5", NULL};
                        const char *a_setpos_oob[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.SetPosition", obj_arg, "int64:999000000", NULL};
                        const char *a_setpos_ok[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.SetPosition", obj_arg, "int64:25000000", NULL};
                        const char *a_pause[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.Pause", NULL};
                        const char *a_play[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.Play", NULL};
                        const char *a_seek_bad[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.Seek", "string:bad", NULL};
                        const char *a_seek[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.Seek", "int64:5000000", NULL};
                        const char *a_shuf[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Set", "string:org.mpris.MediaPlayer2.Player", "string:Shuffle", "variant:boolean:false", NULL};
                        const char *a_loop[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Set", "string:org.mpris.MediaPlayer2.Player", "string:LoopStatus", "variant:string:Playlist", NULL};
                        const char *a_rate_dis[] = {"dbus-send", "--session", "--print-reply", "--reply-timeout=1000", dest_arg, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties.Set", "string:org.mpris.MediaPlayer2.Player", "string:Rate", "variant:double:1.0", NULL};
                        const char *a_next[] = {"dbus-send", "--session", "--print-reply", dest_arg, "/org/mpris/MediaPlayer2", "org.mpris.MediaPlayer2.Player.Next", NULL};
                        (void)snprintf(obj_arg, sizeof(obj_arg), "objpath:%s", track_path);
                        LNV_CHECK(run_argv_capture_(a_ping, NULL, 0u));
                        LNV_CHECK(!run_argv_capture_(a_badpath, out, sizeof(out)));
                        LNV_CHECK(!run_argv_capture_(a_openuri, out, sizeof(out)));
                        LNV_CHECK(!run_argv_capture_(a_vol, out, sizeof(out)));
                        LNV_CHECK(!run_argv_capture_(a_canplay, out, sizeof(out)));
                        LNV_CHECK(!run_argv_capture_(a_rate_big, out, sizeof(out)));
                        LNV_CHECK(!run_argv_capture_(a_seek_bad, out, sizeof(out)));
                        /* 52-platform-new #16: missing/wrong SetPosition argument types reply InvalidArgs. */
                        LNV_CHECK(!run_argv_capture_(a_setpos_noargs, out, sizeof(out)));
                        LNV_CHECK(strstr(out, "InvalidArgs") != NULL);
                        LNV_CHECK(!run_argv_capture_(a_setpos_badtype, out, sizeof(out)));
                        LNV_CHECK(strstr(out, "InvalidArgs") != NULL);

                        /* SetPosition: wrong track & out-of-range ignored; matching track in-range delivered. */
                        LNV_CHECK(run_argv_capture_(a_setpos_badtrk, NULL, 0u));
                        LNV_CHECK(run_argv_capture_(a_setpos_oob, NULL, 0u));
                        LNV_CHECK(run_argv_capture_(a_setpos_ok, NULL, 0u));
                        pump_until_media_cmd_(f.p, LNV_MEDIA_CMD_SEEK_TO, &ev, &found);
                        LNV_CHECK(found);
                        if (found) LNV_CHECK_EQ_U64((uint64_t)ev.u.media_control.position_ns, 25000000000ull);

                        /* Inbound D-Bus calls: Pause, Play, Seek, Set(Shuffle), Set(LoopStatus). */
                        LNV_CHECK(run_argv_capture_(a_pause, NULL, 0u));
                        pump_until_media_cmd_(f.p, LNV_MEDIA_CMD_PAUSE, &ev, &found);
                        LNV_CHECK(found);

                        LNV_CHECK(run_argv_capture_(a_play, NULL, 0u));
                        pump_until_media_cmd_(f.p, LNV_MEDIA_CMD_PLAY, &ev, &found);
                        LNV_CHECK(found);

                        LNV_CHECK(run_argv_capture_(a_seek, NULL, 0u));
                        pump_until_media_cmd_(f.p, LNV_MEDIA_CMD_SEEK_REL, &ev, &found);
                        LNV_CHECK(found);
                        if (found) LNV_CHECK_EQ_U64((uint64_t)ev.u.media_control.delta_ns, 5000000000ull);

                        LNV_CHECK(run_argv_capture_(a_shuf, NULL, 0u));
                        pump_until_media_cmd_(f.p, LNV_MEDIA_CMD_SET_SHUFFLE, &ev, &found);
                        LNV_CHECK(found);
                        if (found) LNV_CHECK(!ev.u.media_control.shuffle);

                        LNV_CHECK(run_argv_capture_(a_loop, NULL, 0u));
                        pump_until_media_cmd_(f.p, LNV_MEDIA_CMD_SET_REPEAT, &ev, &found);
                        LNV_CHECK(found);
                        if (found) LNV_CHECK_EQ_U64(ev.u.media_control.repeat, LNV_MEDIA_REPEAT_ALL);

                        /* Signal checks (PR #398 follow-up #6): regular advance emits 0 Seeked signals;
                         * duration change re-emits PropertiesChanged(Metadata) with new mpris:length;
                         * actual jump emits Seeked. */
                        if (has_exe_in_path_("dbus-monitor")) {
                            char mon_path[128];
                            int mon_fd;
                            pid_t mon_pid;
                            (void)snprintf(mon_path, sizeof(mon_path), "/tmp/lnv_mpris_mon_%ld.log", (long)getpid());
                            mon_fd = open(mon_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                            if (mon_fd >= 0) {
                                mon_pid = fork();
                                if (mon_pid == 0) {
                                    (void)dup2(mon_fd, STDOUT_FILENO);
                                    (void)dup2(mon_fd, STDERR_FILENO);
                                    close(mon_fd);
                                    execlp("dbus-monitor", "dbus-monitor", "--session",
                                           "interface='org.mpris.MediaPlayer2.Player',member='Seeked'",
                                           "interface='org.freedesktop.DBus.Properties',member='PropertiesChanged',path='/org/mpris/MediaPlayer2'",
                                           (char *)NULL);
                                    _exit(127);
                                }
                                close(mon_fd);
                                if (mon_pid > 0) {
                                    char mbuf[16384];
                                    int rfd, st_w = 0;
                                    ssize_t nr;
                                    int64_t t_base;
                                    lnv_sleep_ns(120 * LNV_NS_PER_MS);
                                    /* Wait past the 1 Hz throttle, then send a smooth extrapolated advance
                                     * so the backend actually processes a non-jump update (0 Seeked). */
                                    lnv_sleep_ns(1050 * LNV_NS_PER_MS);
                                    t_base = lnv_time_now_ns();
                                    tl = lnv_media_timeline_default();
                                    tl.position_ns = 12000000000ll + (t_base - t_tl0);
                                    tl.duration_ns = 90000000000ll;
                                    tl.playback_rate = 1.0;
                                    tl.sampled_mono_ns = t_base;
                                    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
                                    lnv_sleep_ns(150 * LNV_NS_PER_MS);
                                    /* Verify zero Seeked so far. */
                                    memset(mbuf, 0, sizeof(mbuf));
                                    rfd = open(mon_path, O_RDONLY | O_CLOEXEC);
                                    if (rfd >= 0) {
                                        nr = read(rfd, mbuf, sizeof(mbuf) - 1u);
                                        close(rfd);
                                        if (nr > 0) mbuf[nr] = '\0';
                                    }
                                    LNV_CHECK(strstr(mbuf, "member=Seeked") == NULL);

                                    /* Duration change 90s -> 120s must re-emit PropertiesChanged(Metadata). */
                                    t_base = lnv_time_now_ns();
                                    tl.duration_ns = 120000000000ll;
                                    tl.position_ns = 12000000000ll + (t_base - t_tl0);
                                    tl.sampled_mono_ns = t_base;
                                    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
                                    /* Explicit jump -> 50s must emit Seeked. */
                                    tl.position_ns = 50000000000ll;
                                    tl.sampled_mono_ns = lnv_time_now_ns();
                                    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
                                    lnv_sleep_ns(200 * LNV_NS_PER_MS);
                                    (void)kill(mon_pid, SIGTERM);
                                    (void)waitpid(mon_pid, &st_w, 0);
                                    memset(mbuf, 0, sizeof(mbuf));
                                    rfd = open(mon_path, O_RDONLY | O_CLOEXEC);
                                    if (rfd >= 0) {
                                        nr = read(rfd, mbuf, sizeof(mbuf) - 1u);
                                        close(rfd);
                                        if (nr > 0) mbuf[nr] = '\0';
                                    }
                                    LNV_CHECK(strstr(mbuf, "Metadata") != NULL);
                                    LNV_CHECK(strstr(mbuf, "120000000") != NULL);
                                    LNV_CHECK(strstr(mbuf, "member=Seeked") != NULL);
                                }
                                (void)unlink(mon_path);
                            }
                        }

                        /* Clearing SET_RATE / SET_SHUFFLE / SET_REPEAT / NEXT makes Rate/Shuffle/LoopStatus
                         * read-only (#15) and drops disabled inbound commands. */
                        LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PAUSED, LNV_MEDIA_CAP_PLAY));
                        lnv_sleep_ns(80 * LNV_NS_PER_MS);
                        LNV_CHECK(!run_argv_capture_(a_rate_dis, out, sizeof(out)));
                        LNV_CHECK(strstr(out, "PropertyReadOnly") != NULL);
                        LNV_CHECK(!run_argv_capture_(a_shuf, out, sizeof(out)));
                        LNV_CHECK(strstr(out, "PropertyReadOnly") != NULL);
                        LNV_CHECK(!run_argv_capture_(a_loop, out, sizeof(out)));
                        LNV_CHECK(strstr(out, "PropertyReadOnly") != NULL);
                        LNV_CHECK(run_argv_capture_(a_next, NULL, 0u));
                        lnv_sleep_ns(50 * LNV_NS_PER_MS);
                        while (lnv_platform_poll_event(f.p, &ev)) {
                            LNV_CHECK(!(ev.type == LNV_EVENT_MEDIA_CONTROL && ev.u.media_control.cmd == LNV_MEDIA_CMD_NEXT));
                        }
                    }

                    /* Clearing metadata + destroying mc cleans up temp artwork file and 0700 dir. */
                    lnv_media_controls_destroy(mc);
                    mc = NULL;
                    if (art_path[0] != '\0') {
                        bool gone = false;
                        for (tries = 0; tries < 50; ++tries) {
                            if (access(art_path, F_OK) != 0 &&
                                (art_dir[0] == '\0' || access(art_dir, F_OK) != 0)) {
                                gone = true;
                                break;
                            }
                            lnv_sleep_ns(10 * LNV_NS_PER_MS);
                        }
                        LNV_CHECK(gone);
                    }
                } else {
                    LNV_REQUIRE(!req_dbus);
                    lnv_media_controls_destroy(mc);
                    mc = NULL;
                }
            }
        }
    }
#elif defined(__APPLE__)
    /* The control centre of the system is one per process, and belongs to no window. */
    {
        LnvMediaControls *second = NULL;
        const char *shown;
        LNV_REQUIRE(lnv_media_controls_create(f.p, NULL, &md, &mc) == LNV_OK && mc != NULL);
        LNV_CHECK_EQ_INT(lnv_media_controls_create(f.p, NULL, &md, &second), LNV_ERR_BUSY);
        LNV_CHECK(second == NULL && mac_now_playing_() == NULL);
        meta = lnv_media_metadata_default();
        meta.title = "Control Centre Track";
        meta.artist = "Lunivect";
        meta.track_id = "mac-trk-1";
        meta.duration_ns = 180000000000ll;
        meta.artwork_rgba = px4;
        meta.artwork_width = 2u;
        meta.artwork_height = 2u;
        LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
        LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING, LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_SEEK));
        shown = mac_now_playing_();
        LNV_CHECK(shown != NULL && strstr(shown, "Control Centre Track") != NULL);
        LNV_CHECK_OK(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PAUSED, LNV_MEDIA_CAP_PLAY));
        LNV_CHECK(mac_now_playing_() != NULL);
        lnv_media_controls_destroy(mc);
        mc = NULL;
        LNV_CHECK(mac_now_playing_() == NULL);
        LNV_CHECK_OK(lnv_media_controls_create(f.p, NULL, &md, &mc));         /* and the place is free again */
    }
#else
    LNV_CHECK_EQ_INT(lnv_media_controls_create(f.p, NULL, &md, &mc), LNV_ERR_UNSUPPORTED);
#endif
    lnv_media_controls_destroy(mc);
    sfx_destroy(&f);
#if defined(_WIN32)
    /* Artwork encode OOM (#10): set_metadata must return LNV_ERR_OUT_OF_MEMORY while still updating title. */
    {
        ArtFailAlloc_ af;
        LnvContextDesc acd = lnv_context_desc_default();
        LnvContext *actx = NULL;
        LnvPlatformDesc apd = lnv_platform_desc_default();
        LnvPlatform *ap = NULL;
        LnvPlatformWindowDesc awd = lnv_platform_window_desc_default();
        LnvPlatformWindow *aw = NULL;
        LnvMediaControls *amc = NULL;
        LnvMediaMetadata am = lnv_media_metadata_default();
        uint8_t px64[64 * 64 * 4];

        memset(&af, 0, sizeof(af));
        af.inner = lnv_default_allocator();
        af.iface.size = (uint32_t)sizeof(af.iface);
        af.iface.user = &af;
        af.iface.alloc = art_fail_alloc_;
        af.iface.realloc = art_fail_realloc_;
        af.iface.free = art_fail_free_;
        af.fail_art = false;
        acd.allocator = &af.iface;
        LNV_REQUIRE(lnv_context_create(&acd, &actx) == LNV_OK);
        LNV_REQUIRE(lnv_platform_create(actx, &apd, &ap) == LNV_OK);
        awd.flags = LNV_PLATFORM_WINDOW_HIDDEN;
        awd.width = 128;
        awd.height = 128;
        LNV_REQUIRE(lnv_platform_window_create(ap, &awd, &aw) == LNV_OK);
        LNV_REQUIRE(lnv_media_controls_create(ap, aw, &md, &amc) == LNV_OK);
        memset(px64, 0x5Au, sizeof(px64));
        am.title = "Art OOM Title";
        am.artist = "Art OOM Artist";
        am.track_id = "art-oom-1";
        am.artwork_rgba = px64;
        am.artwork_width = 64u;
        am.artwork_height = 64u;
        af.fail_art = true;
        LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(amc, &am), LNV_ERR_OUT_OF_MEMORY);
        af.fail_art = false;
        lnv_media_controls_destroy(amc);
        lnv_platform_window_destroy(aw);
        lnv_platform_destroy(ap);
        lnv_context_destroy(actx);
    }
#endif
}

#if defined(__linux__) && !defined(__ANDROID__)
typedef struct X11OvHitState_ {
    uint32_t titlebar_hits;
    uint32_t client_hits;
} X11OvHitState_;

static LnvWindowHit x11_ov_hit_test_(void *user, uint32_t window_id, float x_dip, float y_dip)
{
    X11OvHitState_ *s = (X11OvHitState_ *)user;
    LNV_UNUSED(window_id);
    LNV_UNUSED(x_dip);
    if (y_dip < 32.0f) {
        s->titlebar_hits++;
        return LNV_WINDOW_HIT_CAPTION;
    }
    s->client_hits++;
    return LNV_WINDOW_HIT_CLIENT;
}

typedef struct X11OvDropCap_ {
    uint32_t over_calls;
    uint32_t drop_calls;
    uint64_t last_window_id;
    LnvResult last_drop_res;
    size_t last_data_size;
} X11OvDropCap_;

static void x11_ov_drop_cb_(void *user, const LnvDropInput *in, LnvDropReply *out)
{
    X11OvDropCap_ *c = (X11OvDropCap_ *)user;
    c->last_window_id = in->window_id;
    if (in->phase == LNV_DROP_PHASE_OVER) {
        c->over_calls++;
        out->action = LNV_DRAG_ACTION_COPY;
        out->type = 0u;
    } else if (in->phase == LNV_DROP_PHASE_DROP) {
        c->drop_calls++;
        c->last_drop_res = in->result;
        c->last_data_size = in->data_size;
        out->action = (in->result == LNV_OK) ? LNV_DRAG_ACTION_COPY : LNV_DRAG_ACTION_NONE;
        out->type = 0u;
    }
}

typedef struct X11OvXImage_ {
    int width, height;
    int xoffset;
    int format;
    char *data;
    int byte_order;
    int bitmap_unit;
    int bitmap_bit_order;
    int bitmap_pad;
    int depth;
    int bytes_per_line;
    int bits_per_pixel;
    unsigned long red_mask, green_mask, blue_mask;
    void *obdata;
    struct {
        void *(*create_image)(void);
        int (*destroy_image)(struct X11OvXImage_ *);
        unsigned long (*get_pixel)(struct X11OvXImage_ *, int, int);
        int (*put_pixel)(struct X11OvXImage_ *, int, int, unsigned long);
        struct X11OvXImage_ *(*sub_image)(struct X11OvXImage_ *, int, int, unsigned int, unsigned int);
        int (*add_pixel)(struct X11OvXImage_ *, long);
    } f;
} X11OvXImage_;

typedef struct X11OvWinAttr_ {
    int x, y, width, height, border_width, depth;
    void *visual;
    unsigned long root;
    int cls, bit_gravity, win_gravity, backing_store;
    unsigned long backing_planes, backing_pixel;
    int save_under;
    unsigned long colormap;
    int map_installed, map_state;
    long all_event_masks, your_event_mask, do_not_propagate_mask;
    int override_redirect;
    void *screen;
    unsigned char pad[64];
} X11OvWinAttr_;

typedef struct X11OvClientMsg_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long window;
    unsigned long message_type;
    int format;
    union {
        char b[20];
        short s[10];
        long l[5];
    } data;
    long pad[16];
} X11OvClientMsg_;

typedef struct X11OvSelReq_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long owner;
    unsigned long requestor;
    unsigned long selection;
    unsigned long target;
    unsigned long property;
    unsigned long time;
    long pad[16];
} X11OvSelReq_;

typedef struct X11OvSelNotify_ {
    int type;
    unsigned long serial;
    int send_event;
    void *display;
    unsigned long requestor;
    unsigned long selection;
    unsigned long target;
    unsigned long property;
    unsigned long time;
    long pad[16];
} X11OvSelNotify_;

typedef struct X11OvApi_ {
    void *(*open_display)(const char *);
    int (*close_display)(void *);
    int (*default_screen)(void *);
    unsigned long (*root_window)(void *, int);
    unsigned long (*create_simple_window)(void *, unsigned long, int, int, unsigned int, unsigned int,
                                          unsigned int, unsigned long, unsigned long);
    int (*destroy_window)(void *, unsigned long);
    unsigned long (*intern_atom)(void *, const char *, int);
    int (*set_selection_owner)(void *, unsigned long, unsigned long, unsigned long);
    unsigned long (*get_selection_owner)(void *, unsigned long);
    int (*get_window_attributes)(void *, unsigned long, X11OvWinAttr_ *);
    int (*get_window_property)(void *, unsigned long, unsigned long, long, long, int, unsigned long,
                               unsigned long *, int *, unsigned long *, unsigned long *, unsigned char **);
    int (*change_property)(void *, unsigned long, unsigned long, unsigned long, int, int,
                           const unsigned char *, int);
    int (*check_typed_event)(void *, int, void *);
    int (*xfree)(void *);
    int (*sync)(void *, int);
    int (*flush)(void *);
    int (*map_window)(void *, unsigned long);
    int (*raise_window)(void *, unsigned long);
    int (*resize_window)(void *, unsigned long, unsigned int, unsigned int);
    int (*change_window_attributes)(void *, unsigned long, unsigned long, void *);
    int (*get_input_focus)(void *, unsigned long *, int *);
    int (*set_input_focus)(void *, unsigned long, int, unsigned long);
    int (*send_event)(void *, unsigned long, int, long, void *);
    void *(*create_gc)(void *, unsigned long, unsigned long, void *);
    int (*free_gc)(void *, void *);
    int (*set_foreground)(void *, void *, unsigned long);
    int (*fill_rectangle)(void *, unsigned long, void *, int, int, unsigned int, unsigned int);
    X11OvXImage_ *(*get_image)(void *, unsigned long, int, int, unsigned int, unsigned int, unsigned long, int);
    int (*free_pixmap)(void *, unsigned long);
    int (*comp_query_ext)(void *, int *, int *);
    void (*comp_redirect)(void *, unsigned long, int);
    void (*comp_unredirect)(void *, unsigned long, int);
    unsigned long (*comp_name_pixmap)(void *, unsigned long);
    int (*tst_query_ext)(void *, int *, int *, int *, int *);
    int (*tst_fake_motion)(void *, int, int, int, unsigned long);
    int (*tst_fake_button)(void *, unsigned int, int, unsigned long);
} X11OvApi_;

static bool x11_ov_sym_(void *lib, const char *name, void *out)
{
    void *s = dlsym(lib, name);
    if (s == NULL) return false;
    memcpy(out, &s, sizeof(s));
    return true;
}

static bool x11_ov_load_(X11OvApi_ *a)
{
    void *lx = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    void *lc = dlopen("libXcomposite.so.1", RTLD_LAZY | RTLD_LOCAL);
    void *lt = dlopen("libXtst.so.6", RTLD_LAZY | RTLD_LOCAL);
    memset(a, 0, sizeof(*a));
    if (lx == NULL) return false;
    if (!x11_ov_sym_(lx, "XOpenDisplay", &a->open_display) ||
        !x11_ov_sym_(lx, "XCloseDisplay", &a->close_display) ||
        !x11_ov_sym_(lx, "XDefaultScreen", &a->default_screen) ||
        !x11_ov_sym_(lx, "XRootWindow", &a->root_window) ||
        !x11_ov_sym_(lx, "XCreateSimpleWindow", &a->create_simple_window) ||
        !x11_ov_sym_(lx, "XDestroyWindow", &a->destroy_window) ||
        !x11_ov_sym_(lx, "XInternAtom", &a->intern_atom) ||
        !x11_ov_sym_(lx, "XSetSelectionOwner", &a->set_selection_owner) ||
        !x11_ov_sym_(lx, "XGetSelectionOwner", &a->get_selection_owner) ||
        !x11_ov_sym_(lx, "XGetWindowAttributes", &a->get_window_attributes) ||
        !x11_ov_sym_(lx, "XGetWindowProperty", &a->get_window_property) ||
        !x11_ov_sym_(lx, "XChangeProperty", &a->change_property) ||
        !x11_ov_sym_(lx, "XCheckTypedEvent", &a->check_typed_event) ||
        !x11_ov_sym_(lx, "XFree", &a->xfree) ||
        !x11_ov_sym_(lx, "XSync", &a->sync) ||
        !x11_ov_sym_(lx, "XFlush", &a->flush) ||
        !x11_ov_sym_(lx, "XMapWindow", &a->map_window) ||
        !x11_ov_sym_(lx, "XRaiseWindow", &a->raise_window) ||
        !x11_ov_sym_(lx, "XResizeWindow", &a->resize_window) ||
        !x11_ov_sym_(lx, "XChangeWindowAttributes", &a->change_window_attributes) ||
        !x11_ov_sym_(lx, "XGetInputFocus", &a->get_input_focus) ||
        !x11_ov_sym_(lx, "XSetInputFocus", &a->set_input_focus) ||
        !x11_ov_sym_(lx, "XSendEvent", &a->send_event) ||
        !x11_ov_sym_(lx, "XCreateGC", &a->create_gc) ||
        !x11_ov_sym_(lx, "XFreeGC", &a->free_gc) ||
        !x11_ov_sym_(lx, "XSetForeground", &a->set_foreground) ||
        !x11_ov_sym_(lx, "XFillRectangle", &a->fill_rectangle) ||
        !x11_ov_sym_(lx, "XGetImage", &a->get_image) ||
        !x11_ov_sym_(lx, "XFreePixmap", &a->free_pixmap)) {
        return false;
    }
    if (lc != NULL) {
        (void)x11_ov_sym_(lc, "XCompositeQueryExtension", &a->comp_query_ext);
        (void)x11_ov_sym_(lc, "XCompositeRedirectWindow", &a->comp_redirect);
        (void)x11_ov_sym_(lc, "XCompositeUnredirectWindow", &a->comp_unredirect);
        (void)x11_ov_sym_(lc, "XCompositeNameWindowPixmap", &a->comp_name_pixmap);
    }
    if (lt != NULL) {
        (void)x11_ov_sym_(lt, "XTestQueryExtension", &a->tst_query_ext);
        (void)x11_ov_sym_(lt, "XTestFakeMotionEvent", &a->tst_fake_motion);
        (void)x11_ov_sym_(lt, "XTestFakeButtonEvent", &a->tst_fake_button);
    }
    return true;
}

static void x11_ov_pump_(LnvPlatform *p, int ms, uint64_t id_a, uint32_t *down_a, uint64_t id_b, uint32_t *down_b)
{
    int64_t end = lnv_time_now_ns() + (int64_t)ms * LNV_NS_PER_MS;
    LnvEvent ev;
    while (lnv_time_now_ns() < end) {
        if (!lnv_platform_wait_event(p, 15 * LNV_NS_PER_MS, &ev)) continue;
        if (ev.type == LNV_EVENT_POINTER_DOWN) {
            if (down_a != NULL && ev.window_id == id_a) (*down_a)++;
            if (down_b != NULL && ev.window_id == id_b) (*down_b)++;
        }
    }
}

static bool x11_ov_prop_has_atom_(const X11OvApi_ *xa, void *dpy, unsigned long win,
                                  unsigned long prop, unsigned long needle)
{
    unsigned long at = 0ul, nitems = 0ul, after = 0ul, i;
    int af = 0;
    unsigned char *raw = NULL;
    bool found = false;
    if (xa->get_window_property(dpy, win, prop, 0L, 64L, 0, 0ul,
                                &at, &af, &nitems, &after, &raw) != 0 || raw == NULL) {
        return false;
    }
    if (af == 32) {
        const unsigned long *atoms = (const unsigned long *)(const void *)raw;
        for (i = 0ul; i < nitems; ++i) {
            if (atoms[i] == needle) {
                found = true;
                break;
            }
        }
    }
    (void)xa->xfree(raw);
    return found;
}

static bool x11_ov_prop_bytes_eq_(const X11OvApi_ *xa, void *dpy, unsigned long w1, unsigned long w2,
                                  unsigned long prop)
{
    unsigned long at1 = 0ul, n1 = 0ul, after1 = 0ul;
    unsigned long at2 = 0ul, n2 = 0ul, after2 = 0ul;
    int af1 = 0, af2 = 0;
    unsigned char *raw1 = NULL, *raw2 = NULL;
    bool ok = false;
    if (xa->get_window_property(dpy, w1, prop, 0L, 256L, 0, 0ul, &at1, &af1, &n1, &after1, &raw1) == 0 &&
        xa->get_window_property(dpy, w2, prop, 0L, 256L, 0, 0ul, &at2, &af2, &n2, &after2, &raw2) == 0 &&
        raw1 != NULL && raw2 != NULL && af1 == 8 && af2 == 8 && n1 > 0ul && n1 == n2 && at1 == at2) {
        ok = (memcmp(raw1, raw2, (size_t)n1) == 0);
    }
    if (raw1 != NULL) (void)xa->xfree(raw1);
    if (raw2 != NULL) (void)xa->xfree(raw2);
    return ok;
}

static bool x11_ov_read_mwm_decor_(const X11OvApi_ *xa, void *dpy, unsigned long win,
                                   unsigned long a_mwm, unsigned long *out_flags, unsigned long *out_decor)
{
    unsigned long at = 0ul, nitems = 0ul, after = 0ul;
    int af = 0;
    unsigned char *raw = NULL;
    bool ok = false;
    if (xa->get_window_property(dpy, win, a_mwm, 0L, 16L, 0, 0ul,
                                &at, &af, &nitems, &after, &raw) == 0 && raw != NULL) {
        if (af == 32 && nitems >= 3ul) {
            const unsigned long *v = (const unsigned long *)(const void *)raw;
            *out_flags = v[0];
            *out_decor = v[2];
            ok = true;
        }
        (void)xa->xfree(raw);
    }
    return ok;
}

static bool x11_ov_read_normal_hints_(const X11OvApi_ *xa, void *dpy, unsigned long win,
                                      unsigned long a_nh, long out_hints[18], unsigned long *out_n)
{
    unsigned long at = 0ul, nitems = 0ul, after = 0ul;
    int af = 0;
    unsigned char *raw = NULL;
    bool ok = false;
    memset(out_hints, 0, 18u * sizeof(long));
    *out_n = 0ul;
    if (xa->get_window_property(dpy, win, a_nh, 0L, 32L, 0, 0ul,
                                &at, &af, &nitems, &after, &raw) == 0 && raw != NULL) {
        if (af == 32 && nitems >= 1ul) {
            unsigned long copy = nitems < 18ul ? nitems : 18ul;
            memcpy(out_hints, raw, (size_t)copy * sizeof(long));
            *out_n = nitems;
            ok = true;
        }
        (void)xa->xfree(raw);
    }
    return ok;
}

/* RFC-0030 §4.2 Linux · X11 overlay windows: no-compositor gating, in-process fake compositor
 * (_NET_WM_CM_S0 + XComposite ARGB pixel readback), _NET_WM_WINDOW_OPACITY, XShape click-through
 * + XTEST + CUSTOM_CHROME restore, and NO_ACTIVATE (WM_HINTS.input=False, _NET_WM_USER_TIME=0,
 * IME, XDND, and explicit raise). */
static void test_x11_overlay_sdl3(void)
{
    SdlFx f;
    LnvPlatformCaps caps;
    LnvPlatformCapsEx cx;
    X11OvApi_ xa;
    void *dpy2 = NULL;
    int screen = 0;
    unsigned long root = 0ul, cm_atom = 0ul, cm_win = 0ul;
    bool already_had_cm = false;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *bot = NULL, *ov = NULL;
    unsigned long bot_xid = 0ul, ov_xid = 0ul;
    bool ran_comp = false, ran_xtest = false;

    SFX_INIT(&f);
    lnv_platform_caps(f.p, &caps);
    if (strcmp(caps.video_driver, "x11") != 0) {
        sfx_destroy(&f);
        return;
    }
    LNV_REQUIRE(x11_ov_load_(&xa));
    dpy2 = xa.open_display(NULL);
    LNV_REQUIRE(dpy2 != NULL);
    screen = xa.default_screen(dpy2);
    root = xa.root_window(dpy2, screen);
    {
        char cm_name[32];
        (void)snprintf(cm_name, sizeof(cm_name), "_NET_WM_CM_S%d", screen);
        cm_atom = xa.intern_atom(dpy2, cm_name, 0);
    }
    LNV_REQUIRE(cm_atom != 0ul);
    already_had_cm = (xa.get_selection_owner(dpy2, cm_atom) != 0ul);

    /* 1. Without a compositing manager: transparent and opacity report unsupported and fail cleanly. */
    if (!already_had_cm) {
        LnvPlatformWindow *w_fail = NULL;
        LnvPlatformWindow *w_plain = NULL;
        cx = lnv_platform_caps_ex_default();
        LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
        LNV_CHECK(!cx.window_transparent);
        LNV_CHECK(!cx.window_opacity);
        LNV_CHECK(cx.window_click_through);
        LNV_CHECK(cx.window_no_activate);
        LNV_CHECK_EQ_U64(cx.window_materials, 0u);

        wd = lnv_platform_window_desc_default();
        wd.width = 160; wd.height = 100; wd.title = "NoCM";
        wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_HIDDEN;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &wd, &w_fail), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(w_fail == NULL);

        wd.flags = LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_HIDDEN;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &w_plain) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, w_plain, 0.5f), LNV_ERR_UNSUPPORTED);
        lnv_platform_window_destroy(w_plain);
    }

    /* 2. Claim _NET_WM_CM_S<screen> on second X11 connection to act as our own compositor. */
    if (!already_had_cm) {
        cm_win = xa.create_simple_window(dpy2, root, -10, -10, 1u, 1u, 0u, 0ul, 0ul);
        LNV_REQUIRE(cm_win != 0ul);
        (void)xa.set_selection_owner(dpy2, cm_atom, cm_win, 0ul);
        (void)xa.sync(dpy2, 0);
        LNV_REQUIRE(xa.get_selection_owner(dpy2, cm_atom) == cm_win);
    }

    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK(cx.window_transparent);
    LNV_CHECK(cx.window_opacity);
    LNV_CHECK(cx.window_click_through);
    LNV_CHECK(cx.window_no_activate);
    LNV_CHECK_EQ_U64(cx.window_materials, 0u);

    /* 2b. Verify WM properties on 32-bit ARGB windows match normal SDL windows with the same flags
     * (_MOTIF_WM_HINTS decorations, _NET_WM_STATE, WM_NORMAL_HINTS, WM_CLASS, _NET_WM_PID,
     * WM_CLIENT_MACHINE, WM_PROTOCOLS _NET_WM_PING, no _NET_WM_BYPASS_COMPOSITOR=1, and post-create
     * setters still transition cleanly). */
    {
        unsigned long a_mwm = xa.intern_atom(dpy2, "_MOTIF_WM_HINTS", 0);
        unsigned long a_state = xa.intern_atom(dpy2, "_NET_WM_STATE", 0);
        unsigned long a_above = xa.intern_atom(dpy2, "_NET_WM_STATE_ABOVE", 0);
        unsigned long a_skip_tb = xa.intern_atom(dpy2, "_NET_WM_STATE_SKIP_TASKBAR", 0);
        unsigned long a_skip_pg = xa.intern_atom(dpy2, "_NET_WM_STATE_SKIP_PAGER", 0);
        unsigned long a_nh = xa.intern_atom(dpy2, "WM_NORMAL_HINTS", 0);
        unsigned long a_cls = xa.intern_atom(dpy2, "WM_CLASS", 0);
        unsigned long a_pid = xa.intern_atom(dpy2, "_NET_WM_PID", 0);
        unsigned long a_mach = xa.intern_atom(dpy2, "WM_CLIENT_MACHINE", 0);
        unsigned long a_proto = xa.intern_atom(dpy2, "WM_PROTOCOLS", 0);
        unsigned long a_del = xa.intern_atom(dpy2, "WM_DELETE_WINDOW", 0);
        unsigned long a_ping = xa.intern_atom(dpy2, "_NET_WM_PING", 0);
        unsigned long a_bypass = xa.intern_atom(dpy2, "_NET_WM_BYPASS_COMPOSITOR", 0);
        LnvPlatformWindow *ref_a = NULL, *tr_a = NULL, *ref_b = NULL, *tr_b = NULL;
        unsigned long ref_ax, tr_ax, ref_bx, tr_bx;
        unsigned long rf_f = 0ul, rf_d = 0ul, tr_f = 0ul, tr_d = 0ul;
        long rh[18], th[18];
        unsigned long rn = 0ul, tn = 0ul;

        /* Case A: borderless + always-on-top + utility + fixed-size (210x130). */
        wd = lnv_platform_window_desc_default();
        wd.width = 210; wd.height = 130; wd.title = "RefA";
        wd.flags = LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP |
                   LNV_PLATFORM_WINDOW_UTILITY | LNV_PLATFORM_WINDOW_HIDDEN;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &ref_a) == LNV_OK);
        wd.title = "TrA";
        wd.flags |= LNV_PLATFORM_WINDOW_TRANSPARENT;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &tr_a) == LNV_OK);
        ref_ax = (unsigned long)ref_a->surface.window_id;
        tr_ax = (unsigned long)tr_a->surface.window_id;
        (void)xa.sync(dpy2, 0);

        LNV_CHECK(x11_ov_read_mwm_decor_(&xa, dpy2, ref_ax, a_mwm, &rf_f, &rf_d));
        LNV_CHECK(x11_ov_read_mwm_decor_(&xa, dpy2, tr_ax, a_mwm, &tr_f, &tr_d));
        LNV_CHECK((rf_f & 2ul) != 0ul && rf_d == 0ul);
        LNV_CHECK((tr_f & 2ul) != 0ul && tr_d == rf_d);

        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, ref_ax, a_state, a_above));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_state, a_above));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, ref_ax, a_state, a_skip_tb));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_state, a_skip_tb));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, ref_ax, a_state, a_skip_pg));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_state, a_skip_pg));

        LNV_CHECK(x11_ov_read_normal_hints_(&xa, dpy2, ref_ax, a_nh, rh, &rn));
        LNV_CHECK(x11_ov_read_normal_hints_(&xa, dpy2, tr_ax, a_nh, th, &tn));
        LNV_CHECK(rn >= 9ul && tn >= 9ul);
        LNV_CHECK((rh[0] & 0x30L) == 0x30L); /* PMinSize (1<<4) | PMaxSize (1<<5) */
        LNV_CHECK((th[0] & 0x30L) == 0x30L);
        LNV_CHECK_EQ_INT((int)th[5], (int)rh[5]); /* min_width */
        LNV_CHECK_EQ_INT((int)th[6], (int)rh[6]); /* min_height */
        LNV_CHECK_EQ_INT((int)th[7], (int)rh[7]); /* max_width */
        LNV_CHECK_EQ_INT((int)th[8], (int)rh[8]); /* max_height */

        LNV_CHECK(x11_ov_prop_bytes_eq_(&xa, dpy2, ref_ax, tr_ax, a_cls));
        LNV_CHECK(x11_ov_prop_bytes_eq_(&xa, dpy2, ref_ax, tr_ax, a_mach));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_proto, a_del));
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_proto, a_ping));
        {
            unsigned long at1 = 0ul, n1 = 0ul, aftr1 = 0ul, at2 = 0ul, n2 = 0ul, aftr2 = 0ul;
            int af1 = 0, af2 = 0;
            unsigned char *r1 = NULL, *r2 = NULL;
            LNV_CHECK(xa.get_window_property(dpy2, ref_ax, a_pid, 0L, 4L, 0, 0ul, &at1, &af1, &n1, &aftr1, &r1) == 0);
            LNV_CHECK(xa.get_window_property(dpy2, tr_ax, a_pid, 0L, 4L, 0, 0ul, &at2, &af2, &n2, &aftr2, &r2) == 0);
            LNV_CHECK(r1 != NULL && r2 != NULL && af1 == 32 && af2 == 32 && n1 == 1ul && n2 == 1ul);
            if (r1 != NULL && r2 != NULL && af1 == 32 && af2 == 32 && n1 == 1ul && n2 == 1ul) {
                LNV_CHECK(*(const long *)(const void *)r1 == *(const long *)(const void *)r2);
            }
            if (r1 != NULL) (void)xa.xfree(r1);
            if (r2 != NULL) (void)xa.xfree(r2);
            r1 = NULL; at1 = 0ul; n1 = 0ul; af1 = 0;
            if (xa.get_window_property(dpy2, tr_ax, a_bypass, 0L, 4L, 0, 0ul, &at1, &af1, &n1, &aftr1, &r1) == 0 &&
                r1 != NULL) {
                if (af1 == 32 && n1 >= 1ul) LNV_CHECK(*(const long *)(const void *)r1 != 1L);
                (void)xa.xfree(r1);
            }
        }
        /* Post-create set_always_on_top toggle works cleanly on transparent window. */
        LNV_CHECK_OK(lnv_platform_window_set_always_on_top(tr_a, false));
        (void)xa.sync(dpy2, 0);
        LNV_CHECK(!x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_state, a_above));
        LNV_CHECK_OK(lnv_platform_window_set_always_on_top(tr_a, true));
        (void)xa.sync(dpy2, 0);
        LNV_CHECK(x11_ov_prop_has_atom_(&xa, dpy2, tr_ax, a_state, a_above));

        /* Case B: bordered + resizable (240x150), plus post-create min/max size setters. */
        wd = lnv_platform_window_desc_default();
        wd.width = 240; wd.height = 150; wd.title = "RefB";
        wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_HIDDEN;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &ref_b) == LNV_OK);
        wd.title = "TrB";
        wd.flags |= LNV_PLATFORM_WINDOW_TRANSPARENT;
        LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &tr_b) == LNV_OK);
        ref_bx = (unsigned long)ref_b->surface.window_id;
        tr_bx = (unsigned long)tr_b->surface.window_id;
        (void)xa.sync(dpy2, 0);

        LNV_CHECK(x11_ov_read_mwm_decor_(&xa, dpy2, ref_bx, a_mwm, &rf_f, &rf_d));
        LNV_CHECK(x11_ov_read_mwm_decor_(&xa, dpy2, tr_bx, a_mwm, &tr_f, &tr_d));
        LNV_CHECK((rf_f & 2ul) != 0ul && rf_d == 1ul);
        LNV_CHECK((tr_f & 2ul) != 0ul && tr_d == rf_d);
        LNV_CHECK(!x11_ov_prop_has_atom_(&xa, dpy2, tr_bx, a_state, a_above));
        LNV_CHECK(x11_ov_read_normal_hints_(&xa, dpy2, tr_bx, a_nh, th, &tn));
        LNV_CHECK((th[0] & 0x30L) == 0L);

        LNV_CHECK_OK(lnv_platform_window_set_min_size(tr_b, 120, 80));
        LNV_CHECK_OK(lnv_platform_window_set_max_size(tr_b, 500, 400));
        (void)xa.sync(tr_b->surface.display, 0);
        (void)xa.sync(dpy2, 0);
        LNV_CHECK(x11_ov_read_normal_hints_(&xa, dpy2, tr_bx, a_nh, th, &tn));
        LNV_CHECK(tn >= 9ul && (th[0] & 0x30L) == 0x30L);
        LNV_CHECK_EQ_INT((int)th[5], 120);
        LNV_CHECK_EQ_INT((int)th[6], 80);
        LNV_CHECK_EQ_INT((int)th[7], 500);
        LNV_CHECK_EQ_INT((int)th[8], 400);

        lnv_platform_window_destroy(tr_b);
        lnv_platform_window_destroy(ref_b);
        lnv_platform_window_destroy(tr_a);
        lnv_platform_window_destroy(ref_a);
    }

    /* Create bottom window and a transparent + no-activate + custom-chrome overlay on top of it. */
    wd = lnv_platform_window_desc_default();
    wd.width = 200; wd.height = 120; wd.title = "Bottom";
    wd.flags = LNV_PLATFORM_WINDOW_BORDERLESS;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &bot) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_window_set_position(bot, 120, 120));
    bot_xid = (unsigned long)bot->surface.window_id;
    LNV_REQUIRE(bot_xid != 0ul);
    LNV_CHECK_OK(lnv_platform_window_raise(f.p, bot, NULL));
    x11_ov_pump_(f.p, 80, 0u, NULL, 0u, NULL);
    (void)xa.set_input_focus(dpy2, bot_xid, 2, 0ul);
    (void)xa.sync(dpy2, 0);

    wd = lnv_platform_window_desc_default();
    wd.width = 200; wd.height = 120; wd.title = "Overlay";
    wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_NO_ACTIVATE |
               LNV_PLATFORM_WINDOW_CUSTOM_CHROME | LNV_PLATFORM_WINDOW_HIDDEN;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &wd, &ov) == LNV_OK);
    ov_xid = (unsigned long)ov->surface.window_id;
    LNV_REQUIRE(ov_xid != 0ul);
    LNV_CHECK_OK(lnv_platform_window_set_position(ov, 120, 120));

    /* 3. Verify 32-bit ARGB depth, WM_HINTS.input=False, _NET_WM_USER_TIME=0, and no-focus-steal on show. */
    {
        X11OvWinAttr_ wa;
        unsigned long at = 0ul, nitems = 0ul, after = 0ul, focus_after = 0ul;
        int af = 0, rev = 0;
        unsigned char *raw = NULL;
        unsigned long a_wm_hints = xa.intern_atom(dpy2, "WM_HINTS", 0);
        unsigned long a_user_time = xa.intern_atom(dpy2, "_NET_WM_USER_TIME", 0);

        memset(&wa, 0, sizeof(wa));
        LNV_CHECK(xa.get_window_attributes(dpy2, ov_xid, &wa) != 0);
        LNV_CHECK_EQ_INT(wa.depth, 32);

        LNV_CHECK(xa.get_window_property(dpy2, ov_xid, a_wm_hints, 0L, 16L, 0, 0ul,
                                         &at, &af, &nitems, &after, &raw) == 0);
        LNV_REQUIRE(raw != NULL && af == 32 && nitems >= 2ul);
        {
            const long *hints = (const long *)(const void *)raw;
            LNV_CHECK((hints[0] & 1L) != 0L); /* InputHint flag set */
            LNV_CHECK(hints[1] == 0L);        /* input == False */
        }
        (void)xa.xfree(raw);
        raw = NULL;

        LNV_CHECK(xa.get_window_property(dpy2, ov_xid, a_user_time, 0L, 4L, 0, 0ul,
                                         &at, &af, &nitems, &after, &raw) == 0);
        LNV_REQUIRE(raw != NULL && af == 32 && nitems >= 1ul);
        LNV_CHECK(*(const long *)(const void *)raw == 0L);
        (void)xa.xfree(raw);

        LNV_CHECK_OK(lnv_platform_window_show(ov));
        x11_ov_pump_(f.p, 80, 0u, NULL, 0u, NULL);
        (void)xa.get_input_focus(dpy2, &focus_after, &rev);
        LNV_CHECK_EQ_U64(focus_after, bot_xid);
    }

    /* 4. XComposite redirect + ARGB pixel readback (alpha=0 transparent half vs premultiplied half). */
    if (xa.comp_query_ext != NULL && xa.comp_redirect != NULL &&
        xa.comp_unredirect != NULL && xa.comp_name_pixmap != NULL) {
        int cev = 0, cerr = 0;
        if (xa.comp_query_ext(dpy2, &cev, &cerr) != 0) {
            void *gc;
            unsigned long pm;
            X11OvXImage_ *img;
            xa.comp_redirect(dpy2, ov_xid, 1 /* CompositeRedirectManual */);
            (void)xa.sync(dpy2, 0);
            gc = xa.create_gc(dpy2, ov_xid, 0ul, NULL);
            LNV_REQUIRE(gc != NULL);
            (void)xa.set_foreground(dpy2, gc, 0x00000000ul);
            (void)xa.fill_rectangle(dpy2, ov_xid, gc, 0, 0, 100u, 120u);
            (void)xa.set_foreground(dpy2, gc, 0x80004080ul); /* premultiplied A=128 R=0 G=64 B=128 */
            (void)xa.fill_rectangle(dpy2, ov_xid, gc, 100, 0, 100u, 120u);
            (void)xa.free_gc(dpy2, gc);
            (void)xa.sync(dpy2, 0);

            pm = xa.comp_name_pixmap(dpy2, ov_xid);
            LNV_REQUIRE(pm != 0ul);
            img = xa.get_image(dpy2, pm, 0, 0, 200u, 120u, ~0UL, 2 /* ZPixmap */);
            LNV_REQUIRE(img != NULL && img->f.get_pixel != NULL);
            {
                unsigned long p0 = img->f.get_pixel(img, 50, 60) & 0xFFFFFFFFul;
                unsigned long p1 = img->f.get_pixel(img, 150, 60) & 0xFFFFFFFFul;
                LNV_CHECK_EQ_U64(p0, 0x00000000u);
                LNV_CHECK_EQ_U64(p1, 0x80004080u);
            }
            (void)img->f.destroy_image(img);
            (void)xa.free_pixmap(dpy2, pm);
            xa.comp_unredirect(dpy2, ov_xid, 1);
            (void)xa.sync(dpy2, 0);
            ran_comp = true;
        }
    }

    /* 5. _NET_WM_WINDOW_OPACITY set / delete / invalid argument checks. */
    {
        unsigned long a_op = xa.intern_atom(dpy2, "_NET_WM_WINDOW_OPACITY", 0);
        unsigned long at = 0ul, nitems = 0ul, after = 0ul;
        int af = 0;
        unsigned char *raw = NULL;
        float zero = 0.0f;
        float nan_v = zero / zero;
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, ov, -0.1f), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, ov, 1.5f), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, ov, nan_v), LNV_ERR_INVALID_ARGUMENT);

        LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, ov, 0.5f));
        (void)xa.sync(dpy2, 0);
        LNV_CHECK(xa.get_window_property(dpy2, ov_xid, a_op, 0L, 4L, 0, 0ul,
                                         &at, &af, &nitems, &after, &raw) == 0);
        LNV_REQUIRE(raw != NULL && af == 32 && nitems == 1ul);
        {
            unsigned long v = (unsigned long)(*(const unsigned long *)(const void *)raw) & 0xFFFFFFFFul;
            LNV_CHECK(v >= 0x7FFFFFF0ul && v <= 0x80000010ul);
        }
        (void)xa.xfree(raw);
        raw = NULL;

        LNV_CHECK_OK(lnv_platform_window_set_opacity(f.p, ov, 1.0f));
        (void)xa.sync(dpy2, 0);
        LNV_CHECK(xa.get_window_property(dpy2, ov_xid, a_op, 0L, 4L, 0, 0ul,
                                         &at, &af, &nitems, &after, &raw) == 0);
        LNV_CHECK_EQ_U64(at, 0u);
        if (raw != NULL) (void)xa.xfree(raw);
    }

    /* 6. XShape click-through + XTEST pass-through to bottom window + CUSTOM_CHROME restore. */
    if (xa.tst_query_ext != NULL && xa.tst_fake_motion != NULL && xa.tst_fake_button != NULL) {
        int evb = 0, errb = 0, maj = 0, min = 0;
        if (xa.tst_query_ext(dpy2, &evb, &errb, &maj, &min) != 0) {
            X11OvHitState_ hs;
            int32_t ox = 0, oy = 0;
            uint32_t ov_clicks = 0u, bot_clicks = 0u;
            unsigned long focus_now = 0ul;
            int rev = 0;

            memset(&hs, 0, sizeof(hs));
            LNV_CHECK_OK(lnv_platform_window_set_hit_test(ov, x11_ov_hit_test_, &hs));
            (void)xa.raise_window(dpy2, ov_xid);
            (void)xa.sync(dpy2, 0);
            x11_ov_pump_(f.p, 60, 0u, NULL, 0u, NULL);
            LNV_CHECK_OK(lnv_platform_window_get_position(ov, &ox, &oy));

            /* Phase A: click-through OFF -> click hits overlay (not bottom), focus stays on bottom. */
            (void)xa.tst_fake_motion(dpy2, screen, ox + 100, oy + 60, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 1, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 0, 0ul);
            (void)xa.sync(dpy2, 0);
            x11_ov_pump_(f.p, 120, ov->id, &ov_clicks, bot->id, &bot_clicks);
            LNV_CHECK(ov_clicks >= 1u && bot_clicks == 0u);
            (void)xa.get_input_focus(dpy2, &focus_now, &rev);
            LNV_CHECK_EQ_U64(focus_now, bot_xid);

            /* Phase B: click-through ON -> click passes through to bottom window. */
            ov_clicks = bot_clicks = 0u;
            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, ov, true));
            (void)xa.tst_fake_motion(dpy2, screen, ox + 105, oy + 65, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 1, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 0, 0ul);
            (void)xa.sync(dpy2, 0);
            x11_ov_pump_(f.p, 120, ov->id, &ov_clicks, bot->id, &bot_clicks);
            LNV_CHECK(ov_clicks == 0u && bot_clicks >= 1u);

            /* Phase C: click-through OFF -> overlay receives clicks again AND CUSTOM_CHROME hit-test works. */
            ov_clicks = bot_clicks = 0u;
            hs.titlebar_hits = hs.client_hits = 0u;
            LNV_CHECK_OK(lnv_platform_window_set_click_through(f.p, ov, false));
            (void)xa.tst_fake_motion(dpy2, screen, ox + 100, oy + 60, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 1, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 0, 0ul);
            (void)xa.tst_fake_motion(dpy2, screen, ox + 100, oy + 12, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 1, 0ul);
            (void)xa.tst_fake_button(dpy2, 1u, 0, 0ul);
            (void)xa.sync(dpy2, 0);
            x11_ov_pump_(f.p, 150, ov->id, &ov_clicks, bot->id, &bot_clicks);
            LNV_CHECK(ov_clicks >= 1u && bot_clicks == 0u);
            LNV_CHECK(hs.titlebar_hits >= 1u);
            ran_xtest = true;
        }
    }
    LNV_CHECK(ran_xtest);
    printf("  executed (X11 overlay): xcomposite=%d xtest=%d\n", ran_comp ? 1 : 0, ran_xtest ? 1 : 0);

    /* 7. IME on NO_ACTIVATE does not steal focus; XDND accepts drop on NO_ACTIVATE; explicit raise focuses. */
    {
        unsigned long focus_now = 0ul;
        int rev = 0;
        LnvRect caret = lnv_rect(10.0f, 10.0f, 1.0f, 16.0f);
        X11OvDropCap_ dcap;
        unsigned long src_win, a_aware, a_enter, a_pos, a_drop, a_copy, a_plain, a_sel;
        unsigned long at = 0ul, nitems = 0ul, after = 0ul;
        int af = 0;
        unsigned char *raw = NULL;
        X11OvClientMsg_ cm;
        int32_t ox = 0, oy = 0;
        int64_t end_ns;

        LNV_CHECK_OK(lnv_platform_window_set_text_input(ov, true, caret));
        x11_ov_pump_(f.p, 60, 0u, NULL, 0u, NULL);
        (void)xa.get_input_focus(dpy2, &focus_now, &rev);
        LNV_CHECK_EQ_U64(focus_now, bot_xid);
        LNV_CHECK_OK(lnv_platform_window_set_text_input(ov, false, caret));

        memset(&dcap, 0, sizeof(dcap));
        LNV_CHECK_OK(lnv_platform_set_drop_handler(f.p, x11_ov_drop_cb_, &dcap));
        x11_ov_pump_(f.p, 60, 0u, NULL, 0u, NULL);
        a_aware = xa.intern_atom(dpy2, "XdndAware", 0);
        LNV_CHECK(xa.get_window_property(dpy2, ov_xid, a_aware, 0L, 4L, 0, 0ul,
                                         &at, &af, &nitems, &after, &raw) == 0);
        LNV_CHECK(raw != NULL && nitems >= 1ul);
        if (raw != NULL) (void)xa.xfree(raw);

        src_win = xa.create_simple_window(dpy2, root, -20, -20, 1u, 1u, 0u, 0ul, 0ul);
        a_enter = xa.intern_atom(dpy2, "XdndEnter", 0);
        a_pos = xa.intern_atom(dpy2, "XdndPosition", 0);
        a_drop = xa.intern_atom(dpy2, "XdndDrop", 0);
        a_copy = xa.intern_atom(dpy2, "XdndActionCopy", 0);
        a_plain = xa.intern_atom(dpy2, "text/plain", 0);
        a_sel = xa.intern_atom(dpy2, "XdndSelection", 0);
        (void)xa.set_selection_owner(dpy2, a_sel, src_win, 0ul);
        (void)xa.sync(dpy2, 0);
        LNV_CHECK_OK(lnv_platform_window_get_position(ov, &ox, &oy));

        memset(&cm, 0, sizeof(cm));
        cm.type = 33;
        cm.window = ov_xid;
        cm.message_type = a_enter;
        cm.format = 32;
        cm.data.l[0] = (long)src_win;
        cm.data.l[1] = 5L << 24;
        cm.data.l[2] = (long)a_plain;
        (void)xa.send_event(dpy2, ov_xid, 0, 0L, &cm);

        memset(&cm, 0, sizeof(cm));
        cm.type = 33;
        cm.window = ov_xid;
        cm.message_type = a_pos;
        cm.format = 32;
        cm.data.l[0] = (long)src_win;
        cm.data.l[2] = (((long)(ox + 50)) << 16) | ((long)(oy + 50) & 0xFFFFL);
        cm.data.l[4] = (long)a_copy;
        (void)xa.send_event(dpy2, ov_xid, 0, 0L, &cm);

        memset(&cm, 0, sizeof(cm));
        cm.type = 33;
        cm.window = ov_xid;
        cm.message_type = a_drop;
        cm.format = 32;
        cm.data.l[0] = (long)src_win;
        (void)xa.send_event(dpy2, ov_xid, 0, 0L, &cm);
        (void)xa.sync(dpy2, 0);

        /* Pump target while answering SelectionRequest on peer connection dpy2. */
        end_ns = lnv_time_now_ns() + 1000 * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < end_ns && dcap.drop_calls == 0u) {
            X11OvSelReq_ req;
            LnvEvent ev;
            while (xa.check_typed_event(dpy2, 30 /* SelectionRequest */, &req) != 0) {
                X11OvSelNotify_ sn;
                static const unsigned char k_payload[] = "hello";
                unsigned long prop = req.property != 0ul ? req.property : req.target;
                (void)xa.change_property(dpy2, req.requestor, prop, req.target, 8,
                                         0 /* PropModeReplace */, k_payload, 5);
                memset(&sn, 0, sizeof(sn));
                sn.type = 31; /* SelectionNotify */
                sn.requestor = req.requestor;
                sn.selection = req.selection;
                sn.target = req.target;
                sn.property = prop;
                sn.time = req.time;
                (void)xa.send_event(dpy2, req.requestor, 0, 0L, &sn);
                (void)xa.flush(dpy2);
            }
            (void)lnv_platform_wait_event(f.p, 10 * LNV_NS_PER_MS, &ev);
        }
        LNV_CHECK(dcap.over_calls >= 1u && dcap.drop_calls >= 1u && dcap.last_window_id == ov->id);
        LNV_CHECK_EQ_INT(dcap.last_drop_res, LNV_OK);
        LNV_CHECK_EQ_U64(dcap.last_data_size, 5u);
        (void)xa.destroy_window(dpy2, src_win);
        LNV_CHECK_OK(lnv_platform_set_drop_handler(f.p, NULL, NULL));

        /* Explicit raise on NO_ACTIVATE focuses the window. */
        LNV_CHECK_OK(lnv_platform_window_raise(f.p, ov, NULL));
        x11_ov_pump_(f.p, 80, 0u, NULL, 0u, NULL);
        (void)xa.get_input_focus(dpy2, &focus_now, &rev);
        LNV_CHECK_EQ_U64(focus_now, ov_xid);
    }

    lnv_platform_window_destroy(ov);

    /* 8. Release fake compositor -> caps drop back to false and opacity returns UNSUPPORTED. */
    if (!already_had_cm && cm_win != 0ul) {
        (void)xa.set_selection_owner(dpy2, cm_atom, 0ul, 0ul);
        (void)xa.destroy_window(dpy2, cm_win);
        (void)xa.sync(dpy2, 0);
        cx = lnv_platform_caps_ex_default();
        LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
        LNV_CHECK(!cx.window_transparent);
        LNV_CHECK(!cx.window_opacity);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(f.p, bot, 0.5f), LNV_ERR_UNSUPPORTED);
    }

    lnv_platform_window_destroy(bot);
    (void)xa.close_display(dpy2);
    sfx_destroy(&f);
}

typedef struct X11BgSetWinAttr_ {
    unsigned long background_pixmap;
    unsigned long background_pixel;
    unsigned long border_pixmap;
    unsigned long border_pixel;
    int bit_gravity;
    int win_gravity;
    int backing_store;
    unsigned long backing_planes;
    unsigned long backing_pixel;
    int save_under;
    long event_mask;
    long do_not_propagate_mask;
    int override_redirect;
    unsigned long colormap;
    unsigned long cursor;
} X11BgSetWinAttr_;

static bool x11_bg_read_pixel_(const X11OvApi_ *xa, void *dpy, unsigned long drawable, int x, int y,
                               unsigned long *out_px)
{
    X11OvXImage_ *img = xa->get_image(dpy, drawable, x, y, 1u, 1u, ~0UL, 2 /* ZPixmap */);
    if (img == NULL || img->f.get_pixel == NULL) {
        if (img != NULL && img->f.destroy_image != NULL) (void)img->f.destroy_image(img);
        return false;
    }
    *out_px = img->f.get_pixel(img, 0, 0) & 0xFFFFFFFFul;
    (void)img->f.destroy_image(img);
    return true;
}

static void test_x11_window_background_(SdlFx *f, LnvColor8 teal)
{
    X11OvApi_ xa;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvPlatformWindowDesc d;
    LnvPlatformWindow *w = NULL;
    LnvNativeSurface surf;
    void *dpy2 = NULL;
    unsigned long xwin = 0ul, root = 0ul, bg_win = 0ul, cm_atom = 0ul, cm_win = 0ul, px = 0ul, unset_px = 0ul;
    int screen = 0;
    bool already_had_cm = false;
    X11BgSetWinAttr_ swa;
    void *gc;

    LNV_CHECK_OK(lnv_platform_caps_ex(f->p, &cx));
    LNV_CHECK(cx.window_background);

    /* 0. Visual mask pixel packing: 24-bit RGB/BGR, 16-bit RGB565, 32-bit opaque ARGB. */
    LNV_CHECK_EQ_U64(lnv_x11_bg_pixel_(24, 0xFF0000ul, 0x00FF00ul, 0x0000FFul, lnv_color8(200u, 30u, 40u, 255u)),
                     0x00C81E28u);
    LNV_CHECK_EQ_U64(lnv_x11_bg_pixel_(24, 0x0000FFul, 0x00FF00ul, 0xFF0000ul, lnv_color8(200u, 30u, 40u, 255u)),
                     0x00281EC8u);
    LNV_CHECK_EQ_U64(lnv_x11_bg_pixel_(16, 0xF800ul, 0x07E0ul, 0x001Ful, lnv_color8(255u, 0u, 255u, 255u)),
                     0xF81Fu);
    LNV_CHECK_EQ_U64(lnv_x11_bg_pixel_(32, 0xFF0000ul, 0x00FF00ul, 0x0000FFul, lnv_color8(200u, 30u, 40u, 128u)),
                     0xFFC81E28u);

    LNV_REQUIRE(x11_ov_load_(&xa));
    dpy2 = xa.open_display(NULL);
    LNV_REQUIRE(dpy2 != NULL);
    screen = xa.default_screen(dpy2);
    root = xa.root_window(dpy2, screen);

    /* Non-black backdrop behind our test windows so background_pixmap = None (leaves underlying
     * pixels) is distinguishable from background_pixel = 0 (paints black). */
    bg_win = xa.create_simple_window(dpy2, root, 0, 0, 400u, 400u, 0u, 0ul, 0x00E0D020ul);
    LNV_REQUIRE(bg_win != 0ul);
    memset(&swa, 0, sizeof(swa));
    swa.override_redirect = 1;
    (void)xa.change_window_attributes(dpy2, bg_win, (1UL << 9) /* CWOverrideRedirect */, &swa);
    (void)xa.map_window(dpy2, bg_win);
    (void)xa.sync(dpy2, 0);

    /* 0b. Reference unset window: enlarging over yellow backdrop leaves backdrop pixels (None). */
    d = lnv_platform_window_desc_default();
    d.width = 120;
    d.height = 80;
    d.flags = LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_platform_window_create(f->p, &d, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_window_set_position(w, 20, 20));
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
    xwin = (unsigned long)surf.window_id;
    x11_ov_pump_(f->p, 60, 0u, NULL, 0u, NULL);
    (void)xa.raise_window(dpy2, xwin);
    (void)xa.resize_window(dpy2, xwin, 260u, 80u);
    (void)xa.sync(dpy2, 0);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 230, 40, &unset_px));
    LNV_CHECK_EQ_U64(unset_px & 0xFFFFFFu, 0x00E0D020u);
    lnv_platform_window_destroy(w);
    w = NULL;
    (void)xa.sync(dpy2, 0);

    /* 1. Descriptor background takes effect before first frame on a normal window. */
    d = lnv_platform_window_desc_default();
    d.width = 120;
    d.height = 80;
    d.flags = LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_RESIZABLE;
    d.background = lnv_color8(200u, 30u, 40u, 255u);
    LNV_REQUIRE(lnv_platform_window_create(f->p, &d, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_window_set_position(w, 20, 20));
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
    xwin = (unsigned long)surf.window_id;
    LNV_REQUIRE(xwin != 0ul);
    x11_ov_pump_(f->p, 80, 0u, NULL, 0u, NULL);
    (void)xa.raise_window(dpy2, xwin);
    (void)xa.sync(dpy2, 0);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 60, 40, &px));
    LNV_CHECK_EQ_U64(px & 0xFFFFFFu, 0x00C81E28u);

    /* 2. Paint drawn content + set NorthWestGravity; set_background must NOT XClearWindow
     * (existing content stays), and enlarging on a second X connection fills the newly exposed
     * strip with the updated background colour. */
    gc = xa.create_gc(dpy2, xwin, 0ul, NULL);
    LNV_REQUIRE(gc != NULL);
    (void)xa.set_foreground(dpy2, gc, 0x0028B432ul); /* RGB(40, 180, 50) */
    (void)xa.fill_rectangle(dpy2, xwin, gc, 0, 0, 120u, 80u);
    (void)xa.free_gc(dpy2, gc);
    memset(&swa, 0, sizeof(swa));
    swa.bit_gravity = 1; /* NorthWestGravity */
    (void)xa.change_window_attributes(dpy2, xwin, (1UL << 4) /* CWBitGravity */, &swa);
    (void)xa.sync(dpy2, 0);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 60, 40, &px));
    LNV_CHECK_EQ_U64(px & 0xFFFFFFu, 0x0028B432u);

    LNV_CHECK_OK(lnv_platform_window_set_background(w, teal));
    if (surf.display != NULL) (void)xa.sync(surf.display, 0);
    (void)xa.sync(dpy2, 0);
    /* No XClearWindow: existing drawn pixel must remain unchanged. */
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 60, 40, &px));
    LNV_CHECK_EQ_U64(px & 0xFFFFFFu, 0x0028B432u);

    /* Enlarge on second connection -> newly exposed strip shows teal (10, 120, 130). */
    (void)xa.resize_window(dpy2, xwin, 200u, 80u);
    (void)xa.sync(dpy2, 0);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 60, 40, &px));
    LNV_CHECK_EQ_U64(px & 0xFFFFFFu, 0x0028B432u);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 160, 40, &px));
    LNV_CHECK_EQ_U64(px & 0xFFFFFFu, 0x000A7882u);

    /* 3. a == 0 restores the unset state (background_pixmap = None), matching an unset window
     * rather than painting black or keeping teal. */
    LNV_CHECK_OK(lnv_platform_window_set_background(w, lnv_color8(1u, 2u, 3u, 0u)));
    if (surf.display != NULL) (void)xa.sync(surf.display, 0);
    (void)xa.resize_window(dpy2, xwin, 260u, 80u);
    (void)xa.sync(dpy2, 0);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 230, 40, &px));
    LNV_CHECK_EQ_U64(px & 0xFFFFFFu, unset_px & 0xFFFFFFu);
    lnv_platform_window_destroy(w);

    /* 4. Legacy short descriptor ignores trailing background field. */

    d = lnv_platform_window_desc_default();
    d.width = 120;
    d.height = 80;
    d.flags = LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_RESIZABLE;
    d.background = lnv_color8(200u, 30u, 40u, 255u);
    d.size = (uint32_t)offsetof(LnvPlatformWindowDesc, background);
    LNV_REQUIRE(lnv_platform_window_create(f->p, &d, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_window_set_position(w, 20, 220));
    LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
    xwin = (unsigned long)surf.window_id;
    x11_ov_pump_(f->p, 60, 0u, NULL, 0u, NULL);
    (void)xa.raise_window(dpy2, xwin);
    (void)xa.resize_window(dpy2, xwin, 180u, 80u);
    (void)xa.sync(dpy2, 0);
    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, xwin, 150, 40, &px));
    LNV_CHECK((px & 0xFFFFFFu) != 0x00C81E28u);
    lnv_platform_window_destroy(w);

    /* 5. ARGB32 TRANSPARENT window: background has no effect (stays transparent 0x00000000,
     * matching Windows/macOS and RFC-0003 Rev 2). */
    {
        char cm_name[32];
        (void)snprintf(cm_name, sizeof(cm_name), "_NET_WM_CM_S%d", screen);
        cm_atom = xa.intern_atom(dpy2, cm_name, 0);
    }
    if (cm_atom != 0ul) {
        already_had_cm = (xa.get_selection_owner(dpy2, cm_atom) != 0ul);
        if (!already_had_cm) {
            cm_win = xa.create_simple_window(dpy2, root, -10, -10, 1u, 1u, 0u, 0ul, 0ul);
            if (cm_win != 0ul) {
                (void)xa.set_selection_owner(dpy2, cm_atom, cm_win, 0ul);
                (void)xa.sync(dpy2, 0);
            }
        }
        if (xa.get_selection_owner(dpy2, cm_atom) != 0ul &&
            xa.comp_query_ext != NULL && xa.comp_redirect != NULL &&
            xa.comp_unredirect != NULL && xa.comp_name_pixmap != NULL) {
            int cev = 0, cerr = 0;
            if (xa.comp_query_ext(dpy2, &cev, &cerr) != 0) {
                unsigned long pm;
                d = lnv_platform_window_desc_default();
                d.width = 120;
                d.height = 80;
                d.flags = LNV_PLATFORM_WINDOW_TRANSPARENT | LNV_PLATFORM_WINDOW_BORDERLESS | LNV_PLATFORM_WINDOW_RESIZABLE;
                d.background = lnv_color8(200u, 30u, 40u, 255u);
                if (lnv_platform_window_create(f->p, &d, &w) == LNV_OK) {
                    LNV_REQUIRE(lnv_platform_window_native_surface(w, &surf) == LNV_OK);
                    xwin = (unsigned long)surf.window_id;
                    xa.comp_redirect(dpy2, xwin, 1);
                    x11_ov_pump_(f->p, 60, 0u, NULL, 0u, NULL);
                    LNV_CHECK_OK(lnv_platform_window_set_background(w, teal));
                    if (surf.display != NULL) (void)xa.sync(surf.display, 0);
                    (void)xa.resize_window(dpy2, xwin, 180u, 80u);
                    (void)xa.sync(dpy2, 0);
                    pm = xa.comp_name_pixmap(dpy2, xwin);
                    LNV_REQUIRE(pm != 0ul);
                    LNV_REQUIRE(x11_bg_read_pixel_(&xa, dpy2, pm, 150, 40, &px));
                    LNV_CHECK_EQ_U64(px, 0x00000000u);
                    (void)xa.free_pixmap(dpy2, pm);
                    xa.comp_unredirect(dpy2, xwin, 1);
                    (void)xa.sync(dpy2, 0);
                    lnv_platform_window_destroy(w);
                }
            }
        }
        if (!already_had_cm && cm_win != 0ul) {
            (void)xa.set_selection_owner(dpy2, cm_atom, 0ul, 0ul);
            (void)xa.destroy_window(dpy2, cm_win);
            (void)xa.sync(dpy2, 0);
        }
    }

    (void)xa.destroy_window(dpy2, bg_win);
    (void)xa.sync(dpy2, 0);
    (void)xa.close_display(dpy2);
}
#endif

LNV_TEST_SUITE(platform_sdl3) = {
    {"conformance.platform.caps_and_displays", test_caps_and_displays},
    {"conformance.platform.window_lifecycle_1000", test_window_lifecycle_1000},
    {"conformance.platform.window_size_and_scale", test_window_size_and_scale},
    {"conformance.platform.set_size_with_a11y_hook", test_set_size_with_a11y_hook},
    {"conformance.platform.event_translation", test_event_translation},
#if !defined(SDL_PLATFORM_IOS) && !defined(SDL_PLATFORM_ANDROID)
    {"conformance.platform.pinch_on_a_touchpad", test_pinch_on_a_touchpad},
#endif
    {"conformance.platform.pointer_event_oom", test_pointer_event_oom},
    {"conformance.platform.report_size_oom", test_report_size_oom},
    {"conformance.platform.ime_composition", test_ime_composition},
    {"conformance.platform.ime_multichar_commit", test_ime_multichar_commit},
    {"conformance.platform.clipboard", test_clipboard_roundtrip},
    {"conformance.platform.clipboard_mime_sdl3", test_clipboard_mime_sdl3},
    {"conformance.platform.clipboard_image_sdl3", test_clipboard_image_sdl3},
    {"conformance.platform.clipboard_files_and_html_win32", test_clipboard_files_and_html_win32},
    {"conformance.platform.clipboard_offers_win32", test_clipboard_offers_win32},
    {"conformance.platform.clipboard_reads_win32", test_clipboard_reads_win32},
    {"conformance.platform.clipboard_drops_win32", test_incoming_drops_win32},
    {"conformance.platform.clipboard_drags_out_win32", test_drags_out_win32},
    {"conformance.platform.wait_and_wake", test_wait_and_wake},
    {"conformance.platform.file_dialog_args", test_file_dialog_args},
    {"conformance.platform.open_url_validation", test_open_url_validation},
    {"conformance.platform.window_state_ops", test_window_state_ops},
    {"conformance.platform.custom_chrome", test_custom_chrome},
    {"conformance.platform.live_resize", test_live_resize},
    {"conformance.platform.live_presize", test_live_presize},
    {"conformance.platform.window_background", test_window_background},
    {"conformance.platform.raw_input", test_raw_input_conformance},
    {"conformance.platform.multiwindow_metadata_and_mixed_dpi", test_multiwindow_metadata_and_mixed_dpi},
    {"conformance.platform.deep_parent_chain_detach_failure", test_deep_parent_chain_detach_failure},
    {"conformance.platform.cross_window_ime_sdl3", test_cross_window_ime_sdl3},
    {"conformance.platform.preferred_locales_and_event", test_preferred_locales_and_event_sdl3},
#if defined(_WIN32)
    {"conformance.platform.locale_changed_win32", test_locale_changed_win32},
#endif
    {"conformance.platform.system_prefs_smoke", test_system_prefs_smoke_sdl3},
    {"conformance.platform.tray_sdl3_lifecycle", test_tray_sdl3_lifecycle},
    {"conformance.platform.outgoing_dnd_native_contract", test_outgoing_dnd_native_contract},
    {"conformance.platform.app_menu_native_contract", test_app_menu_native_contract},
    {"conformance.platform.keep_awake_and_raise_sdl3", test_keep_awake_and_raise_sdl3},
    {"conformance.platform.screensaver_allowed_by_default", test_screensaver_allowed_by_default},
    {"conformance.platform.timer_resolution_and_wait", test_timer_resolution_and_wait},
    {"conformance.platform.dialog_callback_wakes_wait", test_dialog_callback_wakes_wait},
    {"conformance.platform.overlay_window_sdl3", test_overlay_window_sdl3},
#if defined(__linux__) && !defined(__ANDROID__)
    {"conformance.platform.x11_overlay", test_x11_overlay_sdl3},
#endif
    {"conformance.platform.app_id", test_app_id_sdl3},
    {"conformance.platform.media_controls", test_media_controls_sdl3},
#if defined(_WIN32)
    {"conformance.platform.media_controls_wake_no_deadlock", test_media_controls_wake_no_deadlock},
    {"conformance.platform.set_opacity_rollback", test_set_opacity_rollback_sdl3},
#endif
#if defined(LNV_TEST_PLATFORM_GPU)
    {"conformance.platform.gpu_swapchain", test_gpu_swapchain_on_window},
#endif
};
LNV_TEST_SUITE_COUNT(platform_sdl3);
