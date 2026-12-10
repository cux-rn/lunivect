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
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#if defined(LNV_TEST_PLATFORM_GPU)
#  include "lunivect/gpu.h"
#endif

#include <SDL3/SDL.h>

#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct SdlFx {
    LnvContext *ctx;
    LnvPlatform *p;
} SdlFx;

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
    LNV_CHECK(e.u.pointer.wheel_y == -1.0f);   /* flipped direction normalized */
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_DROP_FILE, 1000, &e));
    LNV_CHECK(strcmp(e.u.drop.text, path) == 0 && e.u.drop.x > 0.0f && e.u.drop.x <= 12.0f);
    LNV_REQUIRE(wait_for(&f, LNV_EVENT_WINDOW_CLOSE_REQUESTED, 1000, &e));
    LNV_CHECK(e.window_id == id);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
}

static void test_clipboard_roundtrip(void)
{
    static const char text[] = "Lunivect \xE2\x9C\x93 \xE5\x89\xAA\xE8\xB4\xB4\xE6\x9D\xBF";
    SdlFx f;
    LnvPlatformWindow *w;
    LnvStrBuf sb, saved;
    if (env_on("LNV_TEST_PLATFORM_NO_CLIPBOARD")) {
        printf("  SKIP: LNV_TEST_PLATFORM_NO_CLIPBOARD=1 (no seat, so no clipboard)\n");
        return;
    }
    SFX_INIT(&f);
    w = mk_window(&f, 100, 100, 0);   /* some systems want a window for the clipboard */
    LNV_REQUIRE(w != NULL);
    drain(&f);
    lnv_strbuf_init(&saved, NULL);   /* a developer's clipboard is put back afterwards */
    (void)lnv_platform_clipboard_get_text(f.p, &saved);
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(f.p, text));
    lnv_strbuf_init(&sb, NULL);
    LNV_CHECK_OK(lnv_platform_clipboard_get_text(f.p, &sb));
    if (strcmp(lnv_strbuf_cstr(&sb), text) != 0) {
        lnv_test_failf(__FILE__, __LINE__, "clipboard returned '%s'", lnv_strbuf_cstr(&sb));
    }
    lnv_strbuf_destroy(&sb);
    if (saved.len != 0) (void)lnv_platform_clipboard_set_text(f.p, lnv_strbuf_cstr(&saved));
    lnv_strbuf_destroy(&saved);
    lnv_platform_window_destroy(w);
    sfx_destroy(&f);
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
    lnv_gpu_device_caps(dev, &caps);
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
                int nx = cur.x > 600 ? cur.x - 500 : cur.x + 200;
                int ny = cur.y > 500 ? cur.y - 400 : cur.y + 200;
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
    Sleep(4u); /* wait until main thread is inside its 40 ms stall */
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
        Sleep(2u);
    }
    return 0;
}
#endif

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
        Sleep(45u); /* Deliberate main-thread render stall (45 ms) */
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

LNV_TEST_SUITE(platform_sdl3) = {
    {"conformance.platform.caps_and_displays", test_caps_and_displays},
    {"conformance.platform.window_lifecycle_1000", test_window_lifecycle_1000},
    {"conformance.platform.window_size_and_scale", test_window_size_and_scale},
    {"conformance.platform.event_translation", test_event_translation},
    {"conformance.platform.ime_composition", test_ime_composition},
    {"conformance.platform.ime_multichar_commit", test_ime_multichar_commit},
    {"conformance.platform.clipboard", test_clipboard_roundtrip},
    {"conformance.platform.wait_and_wake", test_wait_and_wake},
    {"conformance.platform.file_dialog_args", test_file_dialog_args},
    {"conformance.platform.open_url_validation", test_open_url_validation},
    {"conformance.platform.window_state_ops", test_window_state_ops},
    {"conformance.platform.custom_chrome", test_custom_chrome},
    {"conformance.platform.live_resize", test_live_resize},
    {"conformance.platform.raw_input", test_raw_input_conformance},
#if defined(LNV_TEST_PLATFORM_GPU)
    {"conformance.platform.gpu_swapchain", test_gpu_swapchain_on_window},
#endif
};
LNV_TEST_SUITE_COUNT(platform_sdl3);
