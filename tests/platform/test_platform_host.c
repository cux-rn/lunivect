/*
 * Tests: Platform common layer on the host backend (T1-PLAT-01, RFC-0002): the event queue and the
 * lifetime of event strings, window state following events, host services, waking, argument
 * checks. Runs everywhere, Android included (no display needed).
 * SPDX-License-Identifier: MIT
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE 1   /* O_CLOEXEC, kill and flock with -std=c17 */
#endif
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"
#include "lunivect/media_controls.h"
#include "lunivect/platform_android.h"
#include "clip_formats.h"
#include "clipboard_offer.h"
#include "mobile_text.h"
#include "platform_internal.h"
#include "../../src/core/transfer_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#  include <TargetConditionals.h>
#endif
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#elif !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
#  include <fcntl.h>
#  include <signal.h>
#  include <sys/file.h>
#  include <sys/socket.h>
#  include <sys/stat.h>
#  include <sys/un.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

typedef struct HostLog {
    int errors;
    char all[2048];
} HostLog;

static void host_log(void *user, const LnvLogRecord *rec)
{
    HostLog *l = (HostLog *)user;
    size_t used = strlen(l->all);
    if (rec->level >= LNV_LOG_ERROR) l->errors++;
    if (used + rec->message_len + 2u < sizeof(l->all)) {
        memcpy(l->all + used, rec->message, rec->message_len);
        l->all[used + rec->message_len] = '\n';
        l->all[used + rec->message_len + 1u] = '\0';
    }
}

/* What the host was asked to do. */
typedef struct HostState {
    char clipboard[128];
    uint32_t cursor_window;
    LnvSystemCursor cursor;
    bool text_input;
    LnvRect caret;
} HostState;

static LnvResult hs_set_clip(void *user, const char *utf8)
{
    HostState *h = (HostState *)user;
    (void)snprintf(h->clipboard, sizeof(h->clipboard), "%s", utf8);
    return LNV_OK;
}

static LnvResult hs_get_clip(void *user, LnvStrBuf *out)
{
    return lnv_strbuf_append_cstr(out, ((HostState *)user)->clipboard);
}

static LnvResult hs_cursor(void *user, uint32_t window_id, LnvSystemCursor cursor)
{
    HostState *h = (HostState *)user;
    h->cursor_window = window_id;
    h->cursor = cursor;
    return LNV_OK;
}

static LnvResult hs_text_input(void *user, uint32_t window_id, bool enabled, LnvRect caret)
{
    HostState *h = (HostState *)user;
    (void)window_id;
    h->text_input = enabled;
    h->caret = caret;
    return LNV_OK;
}

typedef struct HostFx {
    LnvContext *ctx;
    LnvLogSink sink;
    HostLog log;
    HostState host;
    LnvPlatformHostServices services;
    LnvPlatform *p;
} HostFx;

static bool hfx_init(HostFx *f, bool with_services)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    memset(f, 0, sizeof(*f));
    f->sink = lnv_log_sink_init();
    f->sink.write = host_log;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
    f->services = lnv_platform_host_services_init();
    f->services.user = &f->host;
    f->services.set_clipboard_text = hs_set_clip;
    f->services.get_clipboard_text = hs_get_clip;
    f->services.set_cursor = hs_cursor;
    f->services.set_text_input = hs_text_input;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = with_services ? &f->services : NULL;
    return lnv_platform_create(f->ctx, &pd, &f->p) == LNV_OK;
}

static void hfx_destroy(HostFx *f)
{
    lnv_platform_destroy(f->p);
    lnv_context_destroy(f->ctx);
}

static LnvPlatformWindow *host_window(HostFx *f, int32_t w, int32_t h, float scale)
{
    LnvPlatformWindowDesc d;
    LnvPlatformWindow *win = NULL;
    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.title = "host window";
    d.width = w;
    d.height = h;
    d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.host_surface.window = (void *)(uintptr_t)0x1234;   /* the host's handle; never dereferenced */
    d.host_scale = scale;
    (void)lnv_platform_window_create(f->p, &d, &win);
    return win;
}

static LnvEvent ev_of(LnvEventType type, uint32_t window_id)
{
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.window_id = window_id;
    return e;
}

static void test_host_basics(void)
{
    HostFx f;
    LnvPlatformCaps caps;
    LnvPlatformWindow *w;
    LnvPlatformWindowDesc d;
    LnvNativeSurface s;
    int32_t a = 0, b = 0;
    LNV_REQUIRE(hfx_init(&f, true));
    lnv_platform_caps(f.p, &caps);
    LNV_CHECK(caps.backend == LNV_PLATFORM_BACKEND_HOST && strcmp(caps.backend_name, "host") == 0);
    LNV_CHECK(caps.event_time == LNV_EVENT_TIME_HOST && caps.windows && caps.clipboard && caps.cursors && caps.text_input);
    LNV_CHECK(!caps.file_dialogs && !caps.fullscreen);

    memset(&d, 0, sizeof(d));
    d.size = (uint32_t)sizeof(d);
    d.width = 100;
    d.height = 50;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &w), LNV_ERR_INVALID_ARGUMENT);   /* no host surface */
    d.width = 0;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &w), LNV_ERR_INVALID_ARGUMENT);
    w = host_window(&f, 200, 100, 1.5f);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK(lnv_platform_window_id(w) != 0 && lnv_platform_window_from_id(f.p, lnv_platform_window_id(w)) == w);
    lnv_platform_window_size(w, &a, &b);
    LNV_CHECK(a == 200 && b == 100);
    lnv_platform_window_pixel_size(w, &a, &b);
    LNV_CHECK(a == 300 && b == 150);
    LNV_CHECK_NEAR(lnv_platform_window_content_scale(w), 1.5, 1e-6);
    LNV_CHECK_OK(lnv_platform_window_native_surface(w, &s));
    LNV_CHECK(s.kind == LNV_NATIVE_SURFACE_WIN32 && s.window == (void *)(uintptr_t)0x1234);
    LNV_CHECK_OK(lnv_platform_window_set_title(w, "renamed"));

    /* what the host owns is not Lunivect's to change */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_size(w, 10, 10), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_show(w), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_fullscreen(w, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(lnv_platform_display_count(f.p) == 0 && lnv_platform_system_theme(f.p) == LNV_THEME_UNKNOWN);
    {
        LnvFileDialogDesc fd;
        LnvDisplayInfo info;
        memset(&fd, 0, sizeof(fd));
        fd.size = (uint32_t)sizeof(fd);
        LNV_CHECK_EQ_INT(lnv_platform_show_file_dialog(f.p, &fd), LNV_ERR_UNSUPPORTED);
        fd.kind = 7;
        LNV_CHECK_EQ_INT(lnv_platform_show_file_dialog(f.p, &fd), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_display_info(f.p, 0, &info), LNV_ERR_UNSUPPORTED);
    }

    /* host services */
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(f.p, "copied \xE2\x9C\x93"));
    LNV_CHECK(strcmp(f.host.clipboard, "copied \xE2\x9C\x93") == 0);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_text(f.p, "bad \xFF"), LNV_ERR_INVALID_ARGUMENT);   /* not UTF-8 */
    {
        LnvStrBuf sb;
        lnv_strbuf_init(&sb, NULL);
        LNV_CHECK_OK(lnv_platform_clipboard_get_text(f.p, &sb));
        LNV_CHECK(strcmp(lnv_strbuf_cstr(&sb), "copied \xE2\x9C\x93") == 0);
        lnv_strbuf_destroy(&sb);
    }
    LNV_CHECK_OK(lnv_platform_window_set_cursor(w, LNV_CURSOR_TEXT));
    LNV_CHECK(f.host.cursor == LNV_CURSOR_TEXT && f.host.cursor_window == lnv_platform_window_id(w));
    LNV_CHECK_OK(lnv_platform_window_set_cursor(w, LNV_CURSOR_GRABBING)); /* the host is told of it as it is */
    LNV_CHECK_EQ_INT(f.host.cursor, LNV_CURSOR_GRABBING);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_cursor(w, LNV_CURSOR_COUNT), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(10, 20, 2, 16)));
    LNV_CHECK(f.host.text_input && f.host.caret.x == 10.0f && f.host.caret.h == 16.0f);

    {
        LnvNativeSurface ds;
        int errs_before = f.log.errors;
        memset(&ds, 0xAA, sizeof(ds));
        LNV_CHECK_EQ_INT(lnv_platform_native_display(NULL, &ds), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_native_display(f.p, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_native_display(f.p, &ds), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT((int)ds.kind, (int)LNV_NATIVE_SURFACE_NONE);
        LNV_CHECK(ds.display == NULL && ds.window == NULL && ds.window_id == 0u && ds.layer == NULL);
        LNV_CHECK(lnv_context_last_error(f.ctx)[0] != '\0');
        LNV_CHECK_EQ_INT(f.log.errors, errs_before + 1);
    }

    lnv_platform_window_destroy(w);
    hfx_destroy(&f);

    /* without services the requests are unsupported */
    LNV_REQUIRE(hfx_init(&f, false));
    w = host_window(&f, 10, 10, 0.0f);
    LNV_REQUIRE(w != NULL);
    LNV_CHECK_NEAR(lnv_platform_window_content_scale(w), 1.0, 1e-6);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_text(f.p, "x"), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_cursor(w, LNV_CURSOR_TEXT), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(w, true, lnv_rect(0, 0, 1, 1)), LNV_ERR_UNSUPPORTED);
    lnv_platform_window_destroy(w);
    hfx_destroy(&f);
}

static void test_host_events(void)
{
    HostFx f;
    LnvPlatformWindow *w, *other;
    LnvEvent e, got;
    char text[32];
    int32_t a = 0, b = 0;
    uint32_t id, i;
    LNV_REQUIRE(hfx_init(&f, true));
    w = host_window(&f, 100, 80, 1.0f);
    other = host_window(&f, 10, 10, 1.0f);
    LNV_REQUIRE(w != NULL && other != NULL);
    id = lnv_platform_window_id(w);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &got) && got.type == LNV_EVENT_NONE);
    /* Enable text input on w so RFC-0026 §2.3 session gate accepts TEXT_INPUT / TEXT_EDITING. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(10.0f, 10.0f, 2.0f, 18.0f)));

    e = ev_of(LNV_EVENT_KEY_DOWN, id);
    e.u.key.key = 'a';
    e.u.key.scancode = LNV_SCANCODE_A;
    e.u.key.mods = LNV_MOD_SHIFT;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    (void)snprintf(text, sizeof(text), "h\xC3\xA9llo");
    e = ev_of(LNV_EVENT_TEXT_INPUT, id);
    e.u.text.text = text;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    text[0] = 'X';   /* the queue holds a copy */
    e = ev_of(LNV_EVENT_TEXT_EDITING, id);
    e.u.editing.text = "\xE6\x8B\xBC";   /* a composition (UTF-8) */
    e.u.editing.cursor = 3;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    e = ev_of(LNV_EVENT_WINDOW_RESIZED, id);
    e.u.window.width = 320;
    e.u.window.height = 240;
    e.u.window.pixel_width = 640;
    e.u.window.pixel_height = 480;
    e.u.window.scale = 2.0f;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    e = ev_of(LNV_EVENT_DROP_FILE, id);
    e.u.drop.text = "/tmp/dropped file.txt";
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    e = ev_of(LNV_EVENT_POINTER_DOWN, lnv_platform_window_id(other));
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    e = ev_of(LNV_EVENT_USER + 5, 0);
    e.u.user.code = 77;
    e.timestamp_ns = 123;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    /* invalid pushes */
    e = ev_of(LNV_EVENT_NONE, 0);
    LNV_CHECK_EQ_INT(lnv_platform_push_event(f.p, &e), LNV_ERR_INVALID_ARGUMENT);
    e = ev_of(LNV_EVENT_KEY_DOWN, 999);
    LNV_CHECK_EQ_INT(lnv_platform_push_event(f.p, &e), LNV_ERR_INVALID_ARGUMENT);
    e = ev_of(LNV_EVENT_TEXT_INPUT, id);
    LNV_CHECK_EQ_INT(lnv_platform_push_event(f.p, &e), LNV_ERR_INVALID_ARGUMENT);   /* no text */
    e = ev_of(LNV_EVENT_FILE_DIALOG, 0);
    LNV_CHECK_EQ_INT(lnv_platform_push_event(f.p, &e), LNV_ERR_INVALID_ARGUMENT);

    lnv_platform_window_destroy(other);   /* its POINTER_DOWN is dropped */

    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(got.type == LNV_EVENT_KEY_DOWN && got.window_id == id && got.u.key.key == 'a' && got.u.key.mods == LNV_MOD_SHIFT);
    LNV_CHECK(got.timestamp_ns > 0);   /* a zero timestamp became "now" */
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(got.type == LNV_EVENT_TEXT_INPUT && strcmp(got.u.text.text, "h\xC3\xA9llo") == 0);
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(got.type == LNV_EVENT_TEXT_EDITING && strcmp(got.u.editing.text, "\xE6\x8B\xBC") == 0 && got.u.editing.cursor == 3);
    /* the size changes when the RESIZED event is delivered, not when it was queued */
    lnv_platform_window_size(w, &a, &b);
    LNV_CHECK(a == 100 && b == 80);
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(got.type == LNV_EVENT_WINDOW_RESIZED);
    lnv_platform_window_size(w, &a, &b);
    LNV_CHECK(a == 320 && b == 240);
    lnv_platform_window_pixel_size(w, &a, &b);
    LNV_CHECK(a == 640 && b == 480);
    LNV_CHECK_NEAR(lnv_platform_window_content_scale(w), 2.0, 1e-6);
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(got.type == LNV_EVENT_DROP_FILE && strcmp(got.u.drop.text, "/tmp/dropped file.txt") == 0);
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(got.type == LNV_EVENT_USER + 5 && got.u.user.code == 77 && got.timestamp_ns == 123);
    LNV_CHECK(strcmp(lnv_event_type_name(got.type), "USER") == 0);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &got));

    /* the host's scale change moves the pixel size with it */
    e = ev_of(LNV_EVENT_WINDOW_SCALE_CHANGED, id);
    e.u.window.scale = 1.25f;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
    lnv_platform_window_pixel_size(w, &a, &b);
    LNV_CHECK(a == 400 && b == 300);

    /* many events with strings: queue growth and string storage */
    for (i = 0; i < 2000; ++i) {
        (void)snprintf(text, sizeof(text), "text %u", (unsigned)i);
        e = ev_of(LNV_EVENT_TEXT_INPUT, id);
        e.u.text.text = text;
        LNV_REQUIRE(lnv_platform_push_event(f.p, &e) == LNV_OK);
    }
    for (i = 0; i < 2000; ++i) {
        LNV_REQUIRE(lnv_platform_poll_event(f.p, &got));
        (void)snprintf(text, sizeof(text), "text %u", (unsigned)i);
        if (strcmp(got.u.text.text, text) != 0) lnv_test_failf(__FILE__, __LINE__, "event %u: '%s'", (unsigned)i, got.u.text.text);
    }
    LNV_CHECK(!lnv_platform_poll_event(f.p, &got));
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_WINDOW_RESIZED), "WINDOW_RESIZED") == 0);
    LNV_CHECK(strcmp(lnv_event_type_name(0x7FFFu), "UNKNOWN") == 0);
    lnv_platform_window_destroy(w);
    hfx_destroy(&f);
}

typedef struct WakeArgs {
    LnvPlatform *p;
} WakeArgs;

static void wake_later(void *user)
{
    WakeArgs *a = (WakeArgs *)user;
    lnv_sleep_ns(30 * LNV_NS_PER_MS);
    lnv_platform_wake(a->p);
}

static void wrong_thread_calls(void *user)
{
    WakeArgs *a = (WakeArgs *)user;
    LnvEvent e;
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_USER;
    LNV_CHECK_EQ_INT(lnv_platform_push_event(a->p, &e), LNV_ERR_WRONG_THREAD);
    LNV_CHECK(!lnv_platform_poll_event(a->p, &e));
    LNV_CHECK_EQ_INT(lnv_platform_set_live_resize_callback(a->p, NULL, NULL), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_set_resize_ahead(a->p, false), LNV_ERR_WRONG_THREAD);
}

static void test_host_wait_and_threads(void)
{
    HostFx f;
    LnvEvent got;
    LnvThread *t = NULL;
    WakeArgs args;
    int64_t t0, dt;
    LNV_REQUIRE(hfx_init(&f, true));
    args.p = f.p;
    t0 = lnv_time_now_ns();
    LNV_CHECK(!lnv_platform_wait_event(f.p, 20 * LNV_NS_PER_MS, &got));   /* timeout */
    dt = lnv_time_now_ns() - t0;
    LNV_CHECK(dt >= 15 * LNV_NS_PER_MS && dt < 2000 * LNV_NS_PER_MS);
    /* a wake from another thread ends an infinite wait without an event */
    LNV_REQUIRE(lnv_thread_create(NULL, wake_later, &args, "waker", &t) == LNV_OK);
    LNV_CHECK(!lnv_platform_wait_event(f.p, -1, &got));
    LNV_CHECK(got.type == LNV_EVENT_NONE);
    lnv_thread_join(t);
    /* a wake before the wait makes the next wait return at once */
    lnv_platform_wake(f.p);
    t0 = lnv_time_now_ns();
    LNV_CHECK(!lnv_platform_wait_event(f.p, 5000 * LNV_NS_PER_MS, &got));
    LNV_CHECK(lnv_time_now_ns() - t0 < 1000 * LNV_NS_PER_MS);
    /* a queued event is returned without waiting */
    {
        LnvEvent e;
        memset(&e, 0, sizeof(e));
        e.type = LNV_EVENT_QUIT_REQUESTED;
        LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
        LNV_CHECK(lnv_platform_wait_event(f.p, -1, &got) && got.type == LNV_EVENT_QUIT_REQUESTED);
    }
    /* only the platform's thread may use it */
    LNV_REQUIRE(lnv_thread_create(NULL, wrong_thread_calls, &args, "intruder", &t) == LNV_OK);
    lnv_thread_join(t);
    hfx_destroy(&f);
}

static void test_host_leak_report(void)
{
    HostFx f;
    LNV_REQUIRE(hfx_init(&f, true));
    LNV_REQUIRE(host_window(&f, 10, 10, 1.0f) != NULL);
    f.log.all[0] = '\0';
    lnv_platform_destroy(f.p);   /* destroys the window and reports it */
    LNV_CHECK(strstr(f.log.all, "leak: window 1 'host window'") != NULL);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f.ctx), 0);
    lnv_context_destroy(f.ctx);
}

/* T5-QA-01 (Gemini [06] platform.c:174,353, backend_sdl3.c:505): now + timeout_ns overflowed (signed,
 * undefined) for timeouts near INT64_MAX. Such a timeout must wait like an infinite one. */
static void test_host_wait_huge_timeout(void)
{
    HostFx f;
    LnvEvent got;
    LnvThread *t = NULL;
    WakeArgs args;
    int64_t t0;
    LNV_REQUIRE(hfx_init(&f, true));
    args.p = f.p;
    LNV_REQUIRE(lnv_thread_create(NULL, wake_later, &args, "waker", &t) == LNV_OK);
    t0 = lnv_time_now_ns();
    LNV_CHECK(!lnv_platform_wait_event(f.p, INT64_MAX, &got));
    LNV_CHECK(lnv_time_now_ns() - t0 >= 20 * LNV_NS_PER_MS);   /* waited for the wake, did not return at once */
    lnv_thread_join(t);
    LNV_REQUIRE(lnv_thread_create(NULL, wake_later, &args, "waker", &t) == LNV_OK);
    LNV_CHECK(!lnv_platform_wait_event(f.p, INT64_MAX - 1, &got));
    lnv_thread_join(t);
    hfx_destroy(&f);
}

/* T5-QA-01 (Gemini [06] platform.c:131-137): a WINDOW_SCALE_CHANGED scale of +inf or a huge value
 * reached (int32_t)(width * scale), which is undefined. Such a scale must be ignored. */
static void test_host_scale_nonfinite(void)
{
    HostFx f;
    LnvPlatformWindow *w;
    LnvEvent e, got;
    float scale = 0.0f;
    int32_t pw = 0, ph = 0;
    uint32_t id;
    const float bad[] = { HUGE_VALF, 1e30f, 1e9f };
    size_t i;
    LNV_REQUIRE(hfx_init(&f, true));
    w = host_window(&f, 100, 80, 1.0f);
    LNV_REQUIRE(w != NULL);
    id = lnv_platform_window_id(w);
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        e = ev_of(LNV_EVENT_WINDOW_SCALE_CHANGED, id);
        e.u.window.scale = bad[i];
        (void)lnv_platform_push_event(f.p, &e);
        while (lnv_platform_poll_event(f.p, &got)) {
        }
    }
    scale = lnv_platform_window_content_scale(w);
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK(scale == 1.0f);
    LNV_CHECK(pw == 100 && ph == 80);
    /* A sane scale still applies. */
    e = ev_of(LNV_EVENT_WINDOW_SCALE_CHANGED, id);
    e.u.window.scale = 2.0f;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    while (lnv_platform_poll_event(f.p, &got)) {
    }
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK(pw == 200 && ph == 160);
    /* A huge size reported by the host saturates instead of overflowing. */
    e = ev_of(LNV_EVENT_WINDOW_RESIZED, id);
    e.u.window.width = INT32_MAX;
    e.u.window.height = 10;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    e = ev_of(LNV_EVENT_WINDOW_SCALE_CHANGED, id);
    e.u.window.scale = 4.0f;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &e));
    while (lnv_platform_poll_event(f.p, &got)) {
    }
    lnv_platform_window_pixel_size(w, &pw, &ph);
    LNV_CHECK(pw == INT32_MAX && ph == 40);
    hfx_destroy(&f);
}

/* T5-QA-01 (Gemini [06] platform.c:556-561): lnv_platform_window_set_title stored the title before
 * the thread check, so a call from another thread raced with the owner and changed the title
 * even though it returned LNV_ERR_WRONG_THREAD. */
typedef struct TitleArgs {
    LnvPlatformWindow *w;
    LnvResult r;
} TitleArgs;

static void set_title_elsewhere(void *user)
{
    TitleArgs *a = (TitleArgs *)user;
    a->r = lnv_platform_window_set_title(a->w, "intruder");
}

static void test_host_set_title_wrong_thread(void)
{
    HostFx f;
    LnvThread *t = NULL;
    TitleArgs args;
    LNV_REQUIRE(hfx_init(&f, true));
    args.w = host_window(&f, 10, 10, 1.0f);
    args.r = LNV_OK;
    LNV_REQUIRE(args.w != NULL);
    LNV_REQUIRE(lnv_thread_create(NULL, set_title_elsewhere, &args, "intruder", &t) == LNV_OK);
    lnv_thread_join(t);
    LNV_CHECK_EQ_INT(args.r, LNV_ERR_WRONG_THREAD);
    f.log.all[0] = '\0';
    lnv_platform_destroy(f.p);   /* the leak report shows the window's title */
    LNV_CHECK(strstr(f.log.all, "leak: window 1 'host window'") != NULL);
    lnv_context_destroy(f.ctx);
}

static void test_platform_create_args(void)
{
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs;
    LnvPlatform *p = NULL;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = 9;
    LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);
    pd.size = 4;
    LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);
    pd = lnv_platform_desc_default();
    hs = lnv_platform_host_services_init();
    pd.host = &hs;
    pd.backend = LNV_PLATFORM_BACKEND_SDL3;
#if defined(LNV_TEST_PLATFORM_SDL3)
    LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);   /* host services need the host backend */
#else
    LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_UNSUPPORTED);        /* no SDL3 in this build */
#endif
    LNV_CHECK(p == NULL);
    LNV_CHECK_EQ_INT(lnv_platform_set_live_resize_callback(NULL, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_context_destroy(ctx);
}

static void test_platform_app_id(void)
{
    static const char *const bad[] = {"", "com.example.my player", "com/example", "com.example.\xC3\xA4", "a\n"};
    char longest[LNV_SINGLE_INSTANCE_MAX_APP_ID_BYTES + 2u];
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    size_t i;
    LNV_CHECK(pd.app_id == NULL);
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    for (i = 0u; i < LNV_ARRAY_COUNT(bad); ++i) {
        pd.app_id = bad[i];
        LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(p == NULL);
    }
    memset(longest, 'a', sizeof(longest));
    longest[sizeof(longest) - 1u] = '\0';
    pd.app_id = longest;                                   /* one too many */
    LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);
    longest[sizeof(longest) - 2u] = '\0';
    LNV_CHECK_OK(lnv_platform_create(ctx, &pd, &p));
    lnv_platform_destroy(p);
    {   /* a program that was built before there was this field: nothing behind its struct is read */
        const size_t old = LNV_SIZE_THROUGH(LnvPlatformDesc, app_name);
        LnvPlatformDesc whole = lnv_platform_desc_default();
        void *const part = malloc(old);
        LNV_REQUIRE(part != NULL);
        whole.size = (uint32_t)old;
        whole.backend = LNV_PLATFORM_BACKEND_HOST;
        memcpy(part, &whole, old);
        LNV_CHECK_OK(lnv_platform_create(ctx, (const LnvPlatformDesc *)part, &p));
        lnv_platform_destroy(p);
        free(part);
    }
    pd.app_id = "bad id";                                  /* the size says that it is not there */
    pd.size = (uint32_t)LNV_SIZE_THROUGH(LnvPlatformDesc, app_name);
    LNV_CHECK_OK(lnv_platform_create(ctx, &pd, &p));
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

static LnvWindowHit dummy_hit_test(void *user, uint32_t window_id, float x_dip, float y_dip)
{
    LNV_UNUSED(user);
    LNV_UNUSED(window_id);
    LNV_UNUSED(x_dip);
    LNV_UNUSED(y_dip);
    return LNV_WINDOW_HIT_CLIENT;
}

static void test_host_open_url_and_hit_test(void)
{
    HostFx f;
    LnvPlatformWindow *w;
    LnvPlatformWindow *cw = NULL;
    LnvPlatformWindowDesc cwd;
    char max_ok[8193];
    char over_max[8194];
    LNV_REQUIRE(hfx_init(&f, true));
    w = host_window(&f, 100, 80, 1.0f);
    LNV_REQUIRE(w != NULL);

    /* Without CUSTOM_CHROME, set_hit_test returns PRECONDITION; with CUSTOM_CHROME on host, UNSUPPORTED. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_hit_test(NULL, dummy_hit_test, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_hit_test(w, dummy_hit_test, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_hit_test(w, NULL, NULL), LNV_ERR_PRECONDITION);

    memset(&cwd, 0, sizeof(cwd));
    cwd.size = (uint32_t)sizeof(cwd);
    cwd.title = "host custom chrome";
    cwd.width = 120;
    cwd.height = 90;
    cwd.flags = LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
    cwd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    cwd.host_surface.window = (void *)(uintptr_t)0x5678u;
    cwd.host_scale = 1.0f;
    LNV_REQUIRE(lnv_platform_window_create(f.p, &cwd, &cw) == LNV_OK && cw != NULL);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_hit_test(cw, dummy_hit_test, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_hit_test(cw, NULL, NULL), LNV_ERR_UNSUPPORTED);
    lnv_platform_window_destroy(cw);

    /* Window state ops (RFC-0011 §15.2): host backend returns UNSUPPORTED; is_maximized returns false. */
    LNV_CHECK_EQ_INT(lnv_platform_window_minimize(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_maximize(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_restore(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!lnv_platform_window_is_maximized(NULL));
    LNV_CHECK_EQ_INT(lnv_platform_window_minimize(w), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_maximize(w), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_restore(w), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(!lnv_platform_window_is_maximized(w));

    /* URL validation (RFC-0011 §15.3): bad args / schemes (incl. file:) / UTF-8 / control chars / > 8 KiB -> INVALID_ARGUMENT. */
    LNV_CHECK_EQ_INT(lnv_platform_open_url(NULL, "https://example.com"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, ""), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "javascript:alert(1)"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "JAVASCRIPT:alert(1)"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "data:text/html,hi"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "ftp://example.com/a"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "vbscript:msgbox(1)"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "http:no-slashes"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "http://"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "mailto:"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "file:"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "file:///tmp/test.txt"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "file://server/share/x"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "FILE:///C:/Windows/notepad.exe"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "relative/path.html"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://example.com/\r\nfoo"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://example.com/\tfoo"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://example.com/\x7F"), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "https://example.com/\xFF\xFE"), LNV_ERR_INVALID_ARGUMENT);

    memcpy(max_ok, "https://a/", 10);
    memset(max_ok + 10, 'x', 8192 - 10);
    max_ok[8192] = '\0';
    memcpy(over_max, max_ok, 8192);
    over_max[8192] = 'y';
    over_max[8193] = '\0';
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, over_max), LNV_ERR_INVALID_ARGUMENT);

    /* Valid URLs (http, https, mailto) pass validation and hit the host backend (UNSUPPORTED). */
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, max_ok), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "http://example.com"), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "HTTPS://example.com/\xE4\xB8\xAD\xE6\x96\x87"), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_open_url(f.p, "mailto:user@example.com"), LNV_ERR_UNSUPPORTED);

    lnv_platform_window_destroy(w);
    hfx_destroy(&f);
}

typedef struct RawWrongThreadArgs_ {
    LnvPlatform *p;
} RawWrongThreadArgs_;

static void raw_wrong_thread_fn_(void *arg)
{
    RawWrongThreadArgs_ *a = (RawWrongThreadArgs_ *)arg;
    LnvPlatformRawInputCaps caps;
    LnvRawInputDesc desc;
    LnvRawInputEvent ev;
    LnvRawInputStats st;
    uint32_t cnt = 0u;
    memset(&caps, 0, sizeof(caps));
    caps.size = (uint32_t)sizeof(caps);
    memset(&desc, 0, sizeof(desc));
    desc.size = (uint32_t)sizeof(desc);
    desc.devices = LNV_RAW_INPUT_KEYBOARD;
    memset(&ev, 0, sizeof(ev));
    memset(&st, 0, sizeof(st));
    st.size = (uint32_t)sizeof(st);

    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(a->p, &caps), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(a->p, &desc), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_drain(a->p, &ev, 1u, &cnt, NULL), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_stats(a->p, &st), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_inject(a->p, &ev, 1u), LNV_ERR_WRONG_THREAD);
}

static void test_host_raw_input(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformRawInputCaps caps;
    LnvRawInputDesc desc;
    LnvRawInputStats st;
    LnvRawInputEvent in_ev[100];
    LnvRawInputEvent out_ev[100];
    uint32_t cnt = 0u;
    uint64_t dropped = 0u;
    uint32_t i;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    /* 1. Caps & argument validation (including KI-073 / RFC-0022 OQ-1 prefix-copy rules) */
    memset(&caps, 0xCC, sizeof(caps));
    caps.size = 0u;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(NULL, &caps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, &caps), LNV_ERR_INVALID_ARGUMENT); /* size == 0 */
    LNV_CHECK_EQ_INT(caps.supported_devices, 0xCCCCCCCCu); /* 0 bytes written on error */
    caps.size = LNV_PLATFORM_RAW_INPUT_CAPS_SIZE_1_0 - 1u;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, &caps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(caps.supported_devices, 0xCCCCCCCCu); /* 0 bytes written on error */
    /* Oversized caller buffer: library writes only sizeof(LnvPlatformRawInputCaps) and leaves tail untouched */
    {
        struct {
            LnvPlatformRawInputCaps caps;
            uint8_t tail[32];
        } ext;
        size_t k;
        memset(&ext, 0xAA, sizeof(ext));
        ext.caps.size = (uint32_t)sizeof(ext);
        LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, &ext.caps), LNV_OK);
        LNV_CHECK_EQ_INT(ext.caps.size, (uint32_t)sizeof(LnvPlatformRawInputCaps));
        LNV_CHECK_EQ_INT(ext.caps.supported_devices, LNV_RAW_INPUT_KEYBOARD);
        for (k = 0u; k < sizeof(ext.tail); k++) {
            LNV_CHECK_EQ_INT(ext.tail[k], 0xAAu);
        }
    }
    /* Frozen 1.0 baseline size passes and writes back exact prefix size */
    memset(&caps, 0x55, sizeof(caps));
    caps.size = LNV_PLATFORM_RAW_INPUT_CAPS_SIZE_1_0;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, &caps), LNV_OK);
    LNV_CHECK_EQ_INT(caps.size, LNV_PLATFORM_RAW_INPUT_CAPS_SIZE_1_0);
    LNV_CHECK_EQ_INT(caps.supported_devices, LNV_RAW_INPUT_KEYBOARD);
    LNV_CHECK_EQ_INT(caps.time_source, LNV_RAW_INPUT_TIME_HOST_INJECTED);
    LNV_CHECK(caps.supports_background);
    LNV_CHECK_EQ_INT(caps.max_capacity, LNV_RAW_INPUT_MAX_CAPACITY);

    /* Precondition when disabled */
    memset(&st, 0, sizeof(st));
    st.size = (uint32_t)sizeof(st);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_stats(p, &st), LNV_OK);
    LNV_CHECK(!st.active && st.time_source == LNV_RAW_INPUT_TIME_NONE && st.capacity == 0u);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_drain(p, out_ev, 4u, &cnt, &dropped), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_inject(p, in_ev, 1u), LNV_ERR_PRECONDITION);
    lnv_platform_raw_input_disable(NULL);
    lnv_platform_raw_input_disable(p); /* idempotent no-op */

    /* Invalid enable descriptors */
    memset(&desc, 0, sizeof(desc));
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, &desc), LNV_ERR_INVALID_ARGUMENT);
    desc.size = (uint32_t)sizeof(desc);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, &desc), LNV_ERR_INVALID_ARGUMENT); /* devices == 0 */
    desc.devices = 0x2u;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, &desc), LNV_ERR_INVALID_ARGUMENT); /* unknown device bit */
    desc.devices = LNV_RAW_INPUT_KEYBOARD;
    desc.flags = 0x8u;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, &desc), LNV_ERR_INVALID_ARGUMENT); /* unknown flag */
    desc.flags = 0u;
    desc.capacity = LNV_RAW_INPUT_MAX_CAPACITY + 1u;
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, &desc), LNV_ERR_LIMIT_EXCEEDED);

    /* 2. Overflow (drop-newest): capacity 64, inject 100 events -> first 64 preserved, 36 dropped */
    desc.capacity = 32u; /* rounded up to MIN_CAPACITY (64) */
    LNV_REQUIRE(lnv_platform_raw_input_enable(p, &desc) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_enable(p, &desc), LNV_ERR_ALREADY_EXISTS);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_stats(p, &st), LNV_OK);
    LNV_CHECK(st.active && st.capacity == 64u && st.time_source == LNV_RAW_INPUT_TIME_HOST_INJECTED);

    for (i = 0u; i < 100u; i++) {
        memset(&in_ev[i], 0, sizeof(in_ev[i]));
        /* Deliberately include a backwards timestamp at i==5 to verify monotonic clamp. */
        in_ev[i].timestamp_ns = (i == 5u) ? 900 : (int64_t)(1000 + i * 10);
        in_ev[i].scancode = LNV_SCANCODE_A + (i % 26u);
        in_ev[i].device_id = 0x42u;
        in_ev[i].device_kind = LNV_RAW_INPUT_KEYBOARD;
        in_ev[i].flags = (i & 1u) == 0u ? LNV_RAW_INPUT_EVENT_PRESSED : 0u;
    }
    LNV_REQUIRE(lnv_platform_raw_input_inject(p, in_ev, 100u) == LNV_OK);

    LNV_REQUIRE(lnv_platform_raw_input_drain(p, out_ev, 100u, &cnt, &dropped) == LNV_OK);
    LNV_CHECK_EQ_INT(cnt, 64u);
    LNV_CHECK_EQ_U64(dropped, 36u);
    for (i = 0u; i < 64u; i++) {
        LNV_CHECK_EQ_INT(out_ev[i].sequence, i);
        LNV_CHECK_EQ_INT(out_ev[i].scancode, LNV_SCANCODE_A + (i % 26u));
        if (i > 0u) LNV_CHECK(out_ev[i].timestamp_ns >= out_ev[i - 1u].timestamp_ns);
    }
    /* Monotonic clamp verified at i==5: clamped to i==4's timestamp (1040). */
    LNV_CHECK_EQ_U64((uint64_t)out_ev[5].timestamp_ns, 1040u);

    /* Second drain resets dropped_since_last to 0 while cumulative stats keeps 36. */
    LNV_REQUIRE(lnv_platform_raw_input_drain(p, out_ev, 100u, &cnt, &dropped) == LNV_OK);
    LNV_CHECK_EQ_INT(cnt, 0u);
    LNV_CHECK_EQ_U64(dropped, 0u);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_stats(p, &st), LNV_OK);
    LNV_CHECK_EQ_U64(st.received_count, 100u);
    LNV_CHECK_EQ_U64(st.dropped_count, 36u);
    LNV_CHECK_EQ_INT(st.pending, 0u);

    /* 3. Auto-fill timestamp_ns == 0 and steady-state zero heap allocation over 10,000 drains */
    {
        LnvAllocStats s0, s1;
        LnvRawInputEvent one;
        lnv_tracking_allocator_stats(&tr, &s0);
        memset(&one, 0, sizeof(one));
        one.scancode = LNV_SCANCODE_SPACE;
        one.flags = LNV_RAW_INPUT_EVENT_PRESSED;
        for (i = 0u; i < 10000u; i++) {
            LNV_REQUIRE(lnv_platform_raw_input_inject(p, &one, 1u) == LNV_OK);
            LNV_REQUIRE(lnv_platform_raw_input_drain(p, out_ev, 4u, &cnt, &dropped) == LNV_OK);
            LNV_CHECK_EQ_INT(cnt, 1u);
            LNV_CHECK(out_ev[0].timestamp_ns > 0);
        }
        lnv_tracking_allocator_stats(&tr, &s1);
        LNV_CHECK_EQ_U64(s1.total_count, s0.total_count);
    }

    /* 4. Wrong-thread checks */
    {
        RawWrongThreadArgs_ wargs;
        LnvThread *th = NULL;
        wargs.p = p;
        LNV_REQUIRE(lnv_thread_create(NULL, raw_wrong_thread_fn_, &wargs, "raw_intruder", &th) == LNV_OK);
        lnv_thread_join(th);
    }

    /* 5. 100x enable/disable cycle stress (zero leak) */
    lnv_platform_raw_input_disable(p);
    {
        LnvAllocStats sb, sa;
        lnv_tracking_allocator_stats(&tr, &sb);
        desc.capacity = 100u; /* rounds to 128 */
        for (i = 0u; i < 100u; i++) {
            LNV_REQUIRE(lnv_platform_raw_input_enable(p, &desc) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_platform_raw_input_stats(p, &st), LNV_OK);
            LNV_CHECK_EQ_INT(st.capacity, 128u);
            lnv_platform_raw_input_disable(p);
        }
        lnv_tracking_allocator_stats(&tr, &sa);
        LNV_CHECK_EQ_U64(sa.live_bytes, sb.live_bytes);
    }

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

static void test_rfc0021_services_versioning(void)
{
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* 1. size == 0 rejected */
    {
        LnvPlatformHostServices hs = lnv_platform_host_services_init();
        hs.size = 0u;
        pd = lnv_platform_desc_default();
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        pd.host = &hs;
        LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(p == NULL);
    }

    /* 2. size == LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 - 1 in ASan heap-redzone buffer rejected with zero OOB reads */
    {
        void *small_hs = malloc(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 - 1u);
        uint32_t bad_sz = (uint32_t)(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 - 1u);
        LNV_REQUIRE(small_hs != NULL);
        memset(small_hs, 0xA5, LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 - 1u);
        memcpy(small_hs, &bad_sz, sizeof(bad_sz));
        pd = lnv_platform_desc_default();
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        pd.host = (const LnvPlatformHostServices *)small_hs;
        LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(p == NULL);
        free(small_hs);
    }

    /* 3. Exact LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 heap buffer bordering ASan redzone works cleanly */
    {
        LnvPlatformHostServices init = lnv_platform_host_services_init();
        void *h_buf = malloc(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0);
        LnvPlatformCapsEx capex = lnv_platform_caps_ex_default();
        LnvClipboardItem item;
        uint8_t *got = NULL;
        size_t got_sz = 0u;
        LnvStrBuf fmt_sb;
        uint32_t fmt_cnt = 99u;
        LNV_REQUIRE(h_buf != NULL);
        init.size = LNV_PLATFORM_HOST_SERVICES_SIZE_1_0;
        memcpy(h_buf, &init, LNV_PLATFORM_HOST_SERVICES_SIZE_1_0);
        pd = lnv_platform_desc_default();
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        pd.host = (const LnvPlatformHostServices *)h_buf;
        LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_OK);
        LNV_REQUIRE(p != NULL);
        /* Legacy 1.0 host services must leave 1.1+ MIME clipboard hooks NULL without OOB reads. */
        LNV_CHECK_OK(lnv_platform_caps_ex(p, &capex));
        LNV_CHECK(!capex.clipboard_mime);
        item.mime_type = "text/plain";
        item.data = (const uint8_t *)"hi";
        item.size = 2u;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &item, 1u), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(got == NULL && got_sz == 0u);
        LNV_CHECK(!lnv_platform_clipboard_has_format(p, "text/plain"));
        lnv_strbuf_init(&fmt_sb, NULL);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_list_formats(p, &fmt_sb, &fmt_cnt), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_U64(fmt_cnt, 99u);
        LNV_CHECK_EQ_U64(fmt_sb.len, 0u);
        lnv_strbuf_destroy(&fmt_sb);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_clear(p), LNV_ERR_UNSUPPORTED);
        lnv_platform_clipboard_free(p, NULL);
        lnv_platform_destroy(p);
        p = NULL;
        free(h_buf);
    }

    /* 4. Forward larger size & grown 1.1+ layout check */
    {
        typedef struct GrownHostServices_ { LnvPlatformHostServices base; uint64_t future_cb; } GrownHostServices_;
        GrownHostServices_ big_hs;
        LNV_STATIC_ASSERT(LNV_SIZE_THROUGH(GrownHostServices_, base.set_text_input) == LNV_PLATFORM_HOST_SERVICES_SIZE_1_0,
                          "frozen 1.0 host services size");
        LNV_STATIC_ASSERT(LNV_PLATFORM_HOST_SERVICES_SIZE_1_0 < sizeof(GrownHostServices_),
                          "grown host services larger than 1.0");
        big_hs.base = lnv_platform_host_services_init();
        big_hs.base.size = LNV_PLATFORM_HOST_SERVICES_SIZE_1_0;
        LNV_CHECK(!LNV_DESC_HAS(&big_hs.base, GrownHostServices_, future_cb));
        big_hs.base.size = (uint32_t)sizeof(big_hs);
        LNV_CHECK(LNV_DESC_HAS(&big_hs.base, GrownHostServices_, future_cb));
        big_hs.future_cb = 0xDEADBEEFCAFEBABEull;
        pd = lnv_platform_desc_default();
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        pd.host = &big_hs.base;
        LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_OK);
        LNV_REQUIRE(p != NULL);
        lnv_platform_destroy(p);
        p = NULL;
    }

    lnv_context_destroy(ctx);
}

typedef struct MetaWrongThreadArgs_ {
    LnvPlatform *p;
    LnvPlatformWindow *w;
} MetaWrongThreadArgs_;

static void meta_wrong_thread_fn_(void *arg)
{
    MetaWrongThreadArgs_ *a = (MetaWrongThreadArgs_ *)arg;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvDisplayInfoEx di = lnv_display_info_ex_default();
    int32_t ix = 123, iy = 456;
    float fx = 1.5f, fy = 2.5f;
    uint8_t px[4] = {255u, 0u, 0u, 255u};
    LnvPlatformIcon ic = {1u, 1u, px};
    LNV_CHECK_EQ_INT(lnv_platform_caps_ex(a->p, &cx), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_display_info_ex(a->p, 0u, &di), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_get_position(a->w, &ix, &iy), LNV_ERR_WRONG_THREAD);
    LNV_CHECK(ix == 123 && iy == 456);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_position(a->w, 10, 20), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(a->w, 100, 100), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_max_size(a->w, 800, 600), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(a->w, &ic, 1u), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_always_on_top(a->w, true), LNV_ERR_WRONG_THREAD);
    LNV_CHECK(!lnv_platform_window_is_always_on_top(a->w));
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(a->w, NULL), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(a->w, false), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(a->w, lnv_color8(1u, 2u, 3u, 255u)), LNV_ERR_WRONG_THREAD);
    LNV_CHECK_EQ_U64(lnv_platform_window_display_id(a->w), 0u);
    LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(a->w, 1.0f, 2.0f, &ix, &iy), LNV_ERR_WRONG_THREAD);
    LNV_CHECK(ix == 123 && iy == 456);
    LNV_CHECK_EQ_INT(lnv_platform_window_desktop_to_client(a->w, 10, 20, &fx, &fy), LNV_ERR_WRONG_THREAD);
    LNV_CHECK(fx == 1.5f && fy == 2.5f);
}

static void test_host_caps_ex_and_window_metadata(void)
{
    HostFx f, f2;
    LnvPlatformWindow *w = NULL, *w2 = NULL, *old_w = NULL, *other_w = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvDisplayInfoEx di;
    int32_t x = 777, y = 888;
    float lx = 3.25f, ly = 4.75f;
    uint8_t px[4] = {10u, 20u, 30u, 255u};
    LnvPlatformIcon ic = {1u, 1u, px};

    LNV_REQUIRE(hfx_init(&f, true));
    LNV_REQUIRE(hfx_init(&f2, true));
    w = host_window(&f, 320, 240, 1.5f);
    w2 = host_window(&f, 200, 150, 1.0f);
    other_w = host_window(&f2, 160, 120, 1.0f);
    LNV_REQUIRE(w != NULL && w2 != NULL && other_w != NULL);

    /* 1. lnv_platform_caps_ex: invalid args leave buffer untouched; partial & full sizes work. */
    LNV_CHECK_EQ_INT(lnv_platform_caps_ex(NULL, &cx), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_caps_ex(f.p, NULL), LNV_ERR_INVALID_ARGUMENT);
    cx = lnv_platform_caps_ex_default();
    cx.window_position = true;
    cx.size = 0u;
    LNV_CHECK_EQ_INT(lnv_platform_caps_ex(f.p, &cx), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(cx.size == 0u && cx.window_position);
    cx.size = 3u;
    LNV_CHECK_EQ_INT(lnv_platform_caps_ex(f.p, &cx), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(cx.window_position);
    cx.size = (uint32_t)sizeof(uint32_t);
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK_EQ_U64(cx.size, sizeof(uint32_t));
    LNV_CHECK(cx.window_position);
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK_EQ_U64(cx.size, sizeof(LnvPlatformCapsEx));
    LNV_CHECK(!cx.window_position && !cx.window_icon && !cx.window_always_on_top && !cx.window_parent_modal);
    LNV_CHECK(!cx.clipboard_mime && !cx.outgoing_dnd && !cx.tray && !cx.app_menu && !cx.system_prefs && !cx.system_locale);

    /* 2. Old-ABI LnvPlatformWindowDesc (size through host_scale only) still creates cleanly. */
    {
        LnvPlatformWindowDesc od;
        memset(&od, 0, sizeof(od));
        od.size = (uint32_t)LNV_SIZE_THROUGH(LnvPlatformWindowDesc, host_scale);
        od.title = "old-abi";
        od.width = 240;
        od.height = 180;
        od.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
        od.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        od.host_surface.window = (void *)(uintptr_t)0x9001u;
        od.host_scale = 1.25f;
        LNV_CHECK_OK(lnv_platform_window_create(f.p, &od, &old_w));
        LNV_REQUIRE(old_w != NULL);
        lnv_platform_window_destroy(old_w);
    }

    /* 3. New create validations: MODAL without parent, cross-platform parent, invalid min/max. */
    {
        LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
        LnvPlatformWindow *bad = NULL;
        d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        d.host_surface.window = (void *)(uintptr_t)0x9002u;
        d.flags = LNV_PLATFORM_WINDOW_MODAL;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK(bad == NULL);

        d.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
        d.parent = other_w;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_INVALID_ARGUMENT);
        d.parent = NULL;

        d.min_width = -1;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_INVALID_ARGUMENT);
        d.min_width = 500;
        d.max_width = 400;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_INVALID_ARGUMENT);
        d.min_width = 0;
        d.max_width = 0;
        d.flags = 0x800u; /* unknown flag bit */
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_INVALID_ARGUMENT);
    }

    /* 3b. Creation vs caps_ex consistency on host backend (KI-180): unsupported metadata requests
     * must return LNV_ERR_UNSUPPORTED rather than silently succeeding while caps_ex reports false. */
    {
        LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
        LnvPlatformWindow *bad = NULL;
        d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        d.host_surface.window = (void *)(uintptr_t)0x9003u;

        d.flags = LNV_PLATFORM_WINDOW_ALWAYS_ON_TOP;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(bad == NULL);

        d = lnv_platform_window_desc_default();
        d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        d.host_surface.window = (void *)(uintptr_t)0x9003u;
        d.parent = w;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(bad == NULL);

        d.flags = LNV_PLATFORM_WINDOW_MODAL;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(bad == NULL);

        d = lnv_platform_window_desc_default();
        d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        d.host_surface.window = (void *)(uintptr_t)0x9003u;
        d.min_width = 200;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(bad == NULL);

        d.min_width = 0;
        d.max_height = 500;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(f.p, &d, &bad), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(bad == NULL);
    }

    /* 4. Window metadata validation & host UNSUPPORTED / fallback guarantees. */
    LNV_CHECK_EQ_INT(lnv_platform_window_get_position(NULL, &x, &y), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_get_position(w, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_get_position(w, &x, &y), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(x == 777 && y == 888);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_position(NULL, 0, 0), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_position(w, -100, -50), LNV_ERR_UNSUPPORTED);

    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(NULL, 100, 100), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(w, -1, 100), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(w, 65537, 100), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(w, 100, 100), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_max_size(NULL, 800, 600), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_max_size(w, 100, -5), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_max_size(w, 800, 600), LNV_ERR_UNSUPPORTED);

    /* Icon limits and validation before backend dispatch. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(NULL, NULL, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, &ic, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, &ic, LNV_PLATFORM_MAX_ICON_IMAGES + 1u), LNV_ERR_LIMIT_EXCEEDED);
    {
        LnvPlatformIcon bad_dim = {LNV_PLATFORM_MAX_ICON_DIM + 1u, 16u, px};
        LnvPlatformIcon zero_dim = {0u, 16u, px};
        LnvPlatformIcon null_px = {16u, 16u, NULL};
        LnvPlatformIcon big5[5];
        uint32_t i;
        LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, &bad_dim, 1u), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, &zero_dim, 1u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, &null_px, 1u), LNV_ERR_INVALID_ARGUMENT);
        for (i = 0u; i < 5u; ++i) {
            big5[i].width = 1024u;
            big5[i].height = 1024u;
            big5[i].rgba8 = px;
        }
        /* 5 * 1024 * 1024 * 4 = 20 MiB > 16 MiB limit. */
        LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, big5, 5u), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, &ic, 1u), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_icon(w, NULL, 0u), LNV_ERR_UNSUPPORTED);
    }

    LNV_CHECK_EQ_INT(lnv_platform_window_set_always_on_top(NULL, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_always_on_top(w, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(!lnv_platform_window_is_always_on_top(NULL));
    LNV_CHECK(!lnv_platform_window_is_always_on_top(w));

    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(NULL, w2), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(w, w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(w, other_w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(w, w2), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(NULL, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(w, true), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(w, false), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(NULL, lnv_color8(1u, 2u, 3u, 255u)), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_background(w, lnv_color8(1u, 2u, 3u, 255u)), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(lnv_platform_window_display_id(NULL), 0u);
    LNV_CHECK_EQ_U64(lnv_platform_window_display_id(w), 0u);

    /* 5. Coordinate transforms and display_info_ex validation. */
    LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(NULL, 0.0f, 0.0f, &x, &y), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(w, 0.0f, 0.0f, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(w, NAN, 0.0f, &x, &y), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(w, 0.0f, INFINITY, &x, &y), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_client_to_desktop(w, 10.0f, 20.0f, &x, &y), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(x == 777 && y == 888);
    LNV_CHECK_EQ_INT(lnv_platform_window_desktop_to_client(NULL, 0, 0, &lx, &ly), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_desktop_to_client(w, 0, 0, NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_desktop_to_client(w, 10, 20, &lx, &ly), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(lx == 3.25f && ly == 4.75f);

    di = lnv_display_info_ex_default();
    di.id = 99u;
    LNV_CHECK_EQ_INT(lnv_platform_display_info_ex(NULL, 0u, &di), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_display_info_ex(f.p, 0u, NULL), LNV_ERR_INVALID_ARGUMENT);
    di.size = 2u;
    LNV_CHECK_EQ_INT(lnv_platform_display_info_ex(f.p, 0u, &di), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(di.id, 99u);
    di.size = (uint32_t)sizeof(di);
    LNV_CHECK_EQ_INT(lnv_platform_display_info_ex(f.p, 0u, &di), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(di.id, 99u);

    /* 6. Wrong-thread rejection across all new APIs. */
    {
        MetaWrongThreadArgs_ args;
        LnvThread *th = NULL;
        args.p = f.p;
        args.w = w;
        LNV_REQUIRE(lnv_thread_create(NULL, meta_wrong_thread_fn_, &args, "plat-meta-wt", &th) == LNV_OK);
        lnv_thread_join(th);
    }

    lnv_platform_window_destroy(other_w);
    lnv_platform_window_destroy(w2);
    lnv_platform_window_destroy(w);
    hfx_destroy(&f2);
    hfx_destroy(&f);
}

/* ==== KI-180: Parent-destroy detachment failure safety (RFC-0026 §2.1) ========================= */

typedef struct FakeNativeWin_ {
    uint32_t id;
    bool alive;
    uint32_t native_parent_id;
    bool native_modal;
    int destroy_count;
} FakeNativeWin_;

typedef struct DetachMockState_ {
    const LnvPlatformBackendIface *orig_be;
    FakeNativeWin_ wins[384];
    uint32_t win_count;
    bool fail_clear_modal;
    bool fail_clear_parent;
    int dead_op_calls;
    int double_destroy_calls;
} DetachMockState_;

static DetachMockState_ *g_detach_mock_ = NULL;

static FakeNativeWin_ *dm_find_(uint32_t id)
{
    uint32_t i;
    for (i = 0u; i < g_detach_mock_->win_count; ++i) {
        if (g_detach_mock_->wins[i].id == id) return &g_detach_mock_->wins[i];
    }
    return NULL;
}

static void dm_destroy_native_recursive_(uint32_t id)
{
    uint32_t i;
    FakeNativeWin_ *s = dm_find_(id);
    if (s == NULL) return;
    if (!s->alive) {
        g_detach_mock_->double_destroy_calls++;
        return;
    }
    for (i = 0u; i < g_detach_mock_->win_count; ++i) {
        if (g_detach_mock_->wins[i].alive && g_detach_mock_->wins[i].native_parent_id == id) {
            dm_destroy_native_recursive_(g_detach_mock_->wins[i].id);
        }
    }
    s->alive = false;
    s->native_parent_id = 0u;
    s->native_modal = false;
    s->destroy_count++;
}

static void dm_caps_ex_(const LnvPlatform *p, LnvPlatformCapsEx *out)
{
    LNV_UNUSED(p);
    out->window_parent_modal = true;
}

static LnvResult dm_window_create_(LnvPlatform *p, LnvPlatformWindow *w, const LnvPlatformWindowDesc *desc)
{
    FakeNativeWin_ *s;
    if (!lnv_native_surface_is_valid(&desc->host_surface)) {
        return lnv_platform_fail_(p, LNV_ERR_INVALID_ARGUMENT, "dm: need host_surface");
    }
    if (g_detach_mock_->win_count >= 384u) return LNV_ERR_OUT_OF_MEMORY;
    w->surface = desc->host_surface;
    w->scale = desc->host_scale > 0.0f ? desc->host_scale : 1.0f;
    w->pixel_width = (int32_t)((float)w->width * w->scale + 0.5f);
    w->pixel_height = (int32_t)((float)w->height * w->scale + 0.5f);
    s = &g_detach_mock_->wins[g_detach_mock_->win_count++];
    memset(s, 0, sizeof(*s));
    s->id = w->id;
    s->alive = true;
    s->native_parent_id = desc->parent != NULL ? desc->parent->id : 0u;
    s->native_modal = (desc->flags & LNV_PLATFORM_WINDOW_MODAL) != 0u;
    return LNV_OK;
}

static void dm_window_destroy_(LnvPlatform *p, LnvPlatformWindow *w)
{
    FakeNativeWin_ *s = dm_find_(w->id);
    LNV_UNUSED(p);
    if (s == NULL) return;
    if (w->native_lost) {
        /* Native window was already recursively destroyed when its parent failed to detach it. */
        return;
    }
    dm_destroy_native_recursive_(w->id);
}

static LnvResult dm_set_title_(LnvPlatform *p, LnvPlatformWindow *w, const char *title)
{
    FakeNativeWin_ *s = dm_find_(w->id);
    LNV_UNUSED(title);
    if (s == NULL || !s->alive) {
        g_detach_mock_->dead_op_calls++;
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: dead native window in set_title");
    }
    return LNV_OK;
}

static LnvResult dm_set_min_size_(LnvPlatform *p, LnvPlatformWindow *w, int32_t min_w, int32_t min_h)
{
    FakeNativeWin_ *s = dm_find_(w->id);
    LNV_UNUSED(min_w);
    LNV_UNUSED(min_h);
    if (s == NULL || !s->alive) {
        g_detach_mock_->dead_op_calls++;
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: dead native window in set_min_size");
    }
    return LNV_OK;
}

static LnvResult dm_set_parent_(LnvPlatform *p, LnvPlatformWindow *w, LnvPlatformWindow *parent)
{
    FakeNativeWin_ *s = dm_find_(w->id);
    if (s == NULL || !s->alive) {
        g_detach_mock_->dead_op_calls++;
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: dead native window in set_parent");
    }
    /* Mirror SDL3 SDL_video.c:3846: modal windows cannot change parent while modal. */
    if (s->native_modal) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: modal window cannot change parent");
    }
    if (g_detach_mock_->fail_clear_parent && parent == NULL) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: injected set_parent(NULL) failure");
    }
    s->native_parent_id = parent != NULL ? parent->id : 0u;
    return LNV_OK;
}

static LnvResult dm_set_modal_(LnvPlatform *p, LnvPlatformWindow *w, bool modal)
{
    FakeNativeWin_ *s = dm_find_(w->id);
    if (s == NULL || !s->alive) {
        g_detach_mock_->dead_op_calls++;
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: dead native window in set_modal");
    }
    if (g_detach_mock_->fail_clear_modal && !modal) {
        return lnv_platform_fail_(p, LNV_ERR_IO, "dm: injected set_modal(false) failure");
    }
    s->native_modal = modal;
    return LNV_OK;
}

static LnvPlatformWindow *dm_create_win_(LnvPlatform *p, const char *title, LnvPlatformWindow *parent,
                                         LnvPlatformWindowFlags flags)
{
    LnvPlatformWindowDesc d = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    d.title = title;
    d.width = 240;
    d.height = 160;
    d.flags = flags;
    d.parent = parent;
    d.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    d.host_surface.window = (void *)(uintptr_t)0xA100u;
    d.host_scale = 1.0f;
    if (lnv_platform_window_create(p, &d, &w) != LNV_OK) return NULL;
    return w;
}

static void test_host_parent_destroy_detach_failure_safety(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformBackendIface mock_be;
    DetachMockState_ st;
    LnvPlatformWindow *parent = NULL, *child = NULL, *grand = NULL, *sub = NULL;
    LnvNativeSurface surf;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.orig_be = p->be;
    mock_be = *p->be;
    mock_be.caps_ex = dm_caps_ex_;
    mock_be.window_create = dm_window_create_;
    mock_be.window_destroy = dm_window_destroy_;
    mock_be.window_set_title = dm_set_title_;
    mock_be.window_set_min_size = dm_set_min_size_;
    mock_be.window_set_parent = dm_set_parent_;
    mock_be.window_set_modal = dm_set_modal_;
    p->be = &mock_be;
    g_detach_mock_ = &st;

    /* Case A: Normal detach succeeds -> surviving child stays live and usable. */
    parent = dm_create_win_(p, "parent-ok", NULL, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(parent != NULL);
    child = dm_create_win_(p, "child-ok", parent, LNV_PLATFORM_WINDOW_MODAL);
    LNV_REQUIRE(child != NULL);
    lnv_platform_window_destroy(parent);
    LNV_CHECK(!child->native_lost);
    LNV_CHECK(child->parent == NULL && !child->modal);
    LNV_CHECK_OK(lnv_platform_window_set_title(child, "still-live"));
    LNV_CHECK_OK(lnv_platform_window_set_min_size(child, 100, 80));
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(child, true), LNV_ERR_PRECONDITION);
    lnv_platform_window_destroy(child);
    LNV_CHECK_EQ_INT(st.dead_op_calls, 0);
    LNV_CHECK_EQ_INT(st.double_destroy_calls, 0);

    /* Case B: window_set_modal(false) fails on parent destroy -> child enters native_lost safely. */
    parent = dm_create_win_(p, "parent-fail-modal", NULL, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(parent != NULL);
    child = dm_create_win_(p, "child-fail-modal", parent, LNV_PLATFORM_WINDOW_MODAL);
    LNV_REQUIRE(child != NULL);
    st.fail_clear_modal = true;
    lnv_platform_window_destroy(parent);
    st.fail_clear_modal = false;
    LNV_CHECK(child->native_lost);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(child, "after-lost"), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(child, 120, 90), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(child, NULL), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(child, false), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_native_surface(child, &surf), LNV_ERR_IO);
    {
        LnvPlatformWindowDesc sd = lnv_platform_window_desc_default();
        sd.parent = child;
        sd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        sd.host_surface.window = (void *)(uintptr_t)0xA101u;
        LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &sd, &sub), LNV_ERR_IO);
        LNV_CHECK(sub == NULL);
    }
    LNV_CHECK_EQ_INT(st.dead_op_calls, 0);
    lnv_platform_window_destroy(child);
    LNV_CHECK_EQ_INT(st.double_destroy_calls, 0);

    /* Case C: set_modal(false) succeeds, set_parent(NULL) fails on parent destroy -> child + stuck grandchild native_lost. */
    parent = dm_create_win_(p, "parent-fail-detach", NULL, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(parent != NULL);
    child = dm_create_win_(p, "child-fail-detach", parent, LNV_PLATFORM_WINDOW_MODAL);
    LNV_REQUIRE(child != NULL);
    grand = dm_create_win_(p, "grand-fail-detach", child, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(grand != NULL);
    st.fail_clear_parent = true;
    lnv_platform_window_destroy(parent);
    st.fail_clear_parent = false;
    LNV_CHECK(child->native_lost);
    LNV_CHECK(grand->native_lost);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(child, "dead-c"), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(grand, "dead-g"), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(st.dead_op_calls, 0);
    lnv_platform_window_destroy(grand);
    lnv_platform_window_destroy(child);
    LNV_CHECK_EQ_INT(st.double_destroy_calls, 0);

    /* Case D: lnv_platform_window_set_parent(child, NULL) failure rolls back modal state atomically. */
    parent = dm_create_win_(p, "parent-atomic", NULL, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(parent != NULL);
    child = dm_create_win_(p, "child-atomic", parent, LNV_PLATFORM_WINDOW_MODAL);
    LNV_REQUIRE(child != NULL);
    st.fail_clear_parent = true;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(child, NULL), LNV_ERR_IO);
    st.fail_clear_parent = false;
    LNV_CHECK(child->parent == parent);
    LNV_CHECK(child->modal);
    lnv_platform_window_destroy(child);
    lnv_platform_window_destroy(parent);
    LNV_CHECK_EQ_INT(st.dead_op_calls, 0);
    LNV_CHECK_EQ_INT(st.double_destroy_calls, 0);

    p->be = st.orig_be;
    g_detach_mock_ = NULL;
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* KI-180 (rev 2): deep parent chain (> 256 levels) with non-leaf re-parenting and continuous
 * detach failures must invalidate every descendant iteratively (no 64/256 truncation), clear
 * parent/modal/pending events, reject dead-handle queries/ops, and avoid double-destroy. */
static void test_host_deep_chain_and_reparent_detach_failure(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformBackendIface mock_be;
    DetachMockState_ st;
    LnvPlatformWindow *chain_a[150];
    LnvPlatformWindow *chain_b[150];
    LnvNativeSurface surf;
    LnvEvent ev, got;
    uint32_t i;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    memset(&st, 0, sizeof(st));
    st.orig_be = p->be;
    mock_be = *p->be;
    mock_be.caps_ex = dm_caps_ex_;
    mock_be.window_create = dm_window_create_;
    mock_be.window_destroy = dm_window_destroy_;
    mock_be.window_set_title = dm_set_title_;
    mock_be.window_set_min_size = dm_set_min_size_;
    mock_be.window_set_parent = dm_set_parent_;
    mock_be.window_set_modal = dm_set_modal_;
    p->be = &mock_be;
    g_detach_mock_ = &st;

    /* Build two 150-node chains, then re-parent non-leaf chain_b[0] under chain_a[149] (depth 300 > 256). */
    for (i = 0u; i < 150u; ++i) {
        chain_a[i] = dm_create_win_(p, "chain-a", i == 0u ? NULL : chain_a[i - 1u], LNV_PLATFORM_WINDOW_RESIZABLE);
        LNV_REQUIRE(chain_a[i] != NULL);
    }
    for (i = 0u; i < 150u; ++i) {
        chain_b[i] = dm_create_win_(p, "chain-b", i == 0u ? NULL : chain_b[i - 1u], LNV_PLATFORM_WINDOW_RESIZABLE);
        LNV_REQUIRE(chain_b[i] != NULL);
    }
    LNV_REQUIRE(lnv_platform_window_set_parent(chain_b[0], chain_a[149]) == LNV_OK);
    /* Ancestor cycle across the 300-level re-parented chain must still be rejected. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(chain_a[0], chain_b[149]), LNV_ERR_INVALID_ARGUMENT);

    /* Queue pending events on deep descendants (depths 70, 150, 260, 299). */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_WINDOW_EXPOSED;
    ev.window_id = lnv_platform_window_id(chain_a[70]);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev.window_id = lnv_platform_window_id(chain_b[0]);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev.window_id = lnv_platform_window_id(chain_b[110]);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev.window_id = lnv_platform_window_id(chain_b[149]);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));

    /* Destroy root while set_parent(NULL) continuously fails for every level. */
    st.fail_clear_parent = true;
    lnv_platform_window_destroy(chain_a[0]);
    st.fail_clear_parent = false;

    /* Every single descendant across all 299 remaining levels must be invalidated cleanly. */
    for (i = 1u; i < 150u; ++i) {
        LNV_CHECK(chain_a[i]->native_lost);
        LNV_CHECK(chain_a[i]->parent == NULL);
        LNV_CHECK(!chain_a[i]->modal);
    }
    for (i = 0u; i < 150u; ++i) {
        LNV_CHECK(chain_b[i]->native_lost);
        LNV_CHECK(chain_b[i]->parent == NULL);
        LNV_CHECK(!chain_b[i]->modal);
    }

    /* All queued events for invalidated deep descendants must have been dropped. */
    LNV_CHECK(!lnv_platform_poll_event(p, &got));

    /* Queries & ops on deep descendants past depth 64 and depth 256 must fail safely without touching backend. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(chain_a[70], "dead-70"), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_min_size(chain_b[0], 100, 80), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_parent(chain_b[110], NULL), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_modal(chain_b[149], false), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(lnv_platform_window_native_surface(chain_b[149], &surf), LNV_ERR_IO);
    LNV_CHECK(!lnv_platform_window_is_maximized(chain_b[149]));
    LNV_CHECK(!lnv_platform_window_is_always_on_top(chain_b[149]));
    LNV_CHECK_EQ_U64(lnv_platform_window_display_id(chain_b[149]), 0u);
    LNV_CHECK_EQ_INT(st.dead_op_calls, 0);

    /* Destroy all 299 descendants (mixed order) without double-destroy or leaks. */
    for (i = 150u; i > 0u; --i) lnv_platform_window_destroy(chain_b[i - 1u]);
    for (i = 1u; i < 150u; ++i) lnv_platform_window_destroy(chain_a[i]);
    LNV_CHECK_EQ_INT(st.double_destroy_calls, 0);

    p->be = st.orig_be;
    g_detach_mock_ = NULL;
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== T5-PLAT-01 Part 2: Cross-window IME coordination (RFC-0026 §2.3 & §10) ================== */

typedef struct ImeHostSpy_ {
    int calls;
    int start_calls;
    int stop_calls;
    uint32_t stop_calls_for_a;
    uint32_t stop_calls_for_b;
    uint32_t win_a_id;
    uint32_t win_b_id;
    uint32_t last_win_id;
    bool last_enabled;
    LnvRect last_caret;
} ImeHostSpy_;

static LnvResult ime_spy_set_text_input_(void *user, uint32_t window_id, bool enabled, LnvRect caret)
{
    ImeHostSpy_ *s = (ImeHostSpy_ *)user;
    s->calls++;
    s->last_win_id = window_id;
    s->last_enabled = enabled;
    s->last_caret = caret;
    if (enabled) {
        s->start_calls++;
    } else {
        s->stop_calls++;
        if (window_id == s->win_a_id) s->stop_calls_for_a++;
        if (window_id == s->win_b_id) s->stop_calls_for_b++;
    }
    return LNV_OK;
}

static void test_host_cross_window_ime_coordination(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *wa = NULL, *wb = NULL;
    LnvPlatformWindowDesc wd;
    ImeHostSpy_ spy;
    LnvEvent ev, got;
    uint32_t id_a, id_b;
    uint64_t ep_a1, ep_a2, ep_a4;
    int64_t t_a4_start;
    uint32_t stops_a_before;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    hs.user = &spy;
    hs.set_text_input = ime_spy_set_text_input_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "IME Window A";
    wd.width = 400;
    wd.height = 300;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0xA001;
    wd.host_scale = 1.0f;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &wa) == LNV_OK);
    wd.title = "IME Window B";
    wd.host_surface.window = (void *)(uintptr_t)0xB002;
    wd.host_scale = 1.5f;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &wb) == LNV_OK);
    id_a = lnv_platform_window_id(wa);
    id_b = lnv_platform_window_id(wb);
    spy.win_a_id = id_a;
    spy.win_b_id = id_b;

    /* 0. Inactive window drops TEXT_INPUT & TEXT_EDITING; invalid caret rejected atomically. */
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.u.text.text = "inactive_drop";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(!lnv_platform_poll_event(p, &got));
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wa, true, lnv_rect(NAN, 0.0f, 2.0f, 18.0f)),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wa, true, lnv_rect(0.0f, 0.0f, -1.0f, 18.0f)),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(!wa->text_input_active);
    LNV_CHECK_EQ_INT(spy.calls, 0);

    /* 1. Single active IME window & caret update preserves epoch/started_ns. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 20.0f, 2.0f, 18.0f)));
    LNV_CHECK(wa->text_input_active && p->active_text_input_window_id == id_a);
    ep_a1 = wa->text_input_epoch;
    LNV_CHECK(ep_a1 >= 1ull);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(30.0f, 40.0f, 2.0f, 18.0f)));
    LNV_CHECK_EQ_U64(wa->text_input_epoch, ep_a1);

    /* 2. Commit cutoff: TEXT_INPUT queued BEFORE FOCUS_LOST(A) is delivered; TEXT_INPUT/TEXT_EDITING
     *    queued AFTER FOCUS_LOST(A) are dropped and never bleed into B. */
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.u.text.text = "before_cutoff";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_WINDOW_FOCUS_LOST, id_a);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_EDITING, id_a);
    ev.u.editing.text = "stale_comp_after_loss";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.u.text.text = "stale_commit_after_loss";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));

    LNV_REQUIRE(lnv_platform_poll_event(p, &got));
    LNV_CHECK(got.type == LNV_EVENT_TEXT_INPUT && got.window_id == id_a &&
              strcmp(got.u.text.text, "before_cutoff") == 0);
    LNV_REQUIRE(lnv_platform_poll_event(p, &got));
    LNV_CHECK(got.type == LNV_EVENT_WINDOW_FOCUS_LOST && got.window_id == id_a);
    LNV_CHECK(!wa->text_input_active && p->active_text_input_window_id == 0u);
    ep_a2 = wa->text_input_epoch;
    LNV_CHECK(ep_a2 > ep_a1);
    LNV_CHECK(!lnv_platform_poll_event(p, &got));

    /* Late TEXT_INPUT for A after B activates must not deliver to A or bleed into B. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, true, lnv_rect(5.0f, 5.0f, 2.0f, 16.0f)));
    LNV_CHECK(wb->text_input_active && p->active_text_input_window_id == id_b);
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.u.text.text = "late_for_a_while_b_active";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_b);
    ev.u.text.text = "valid_for_b";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &got));
    LNV_CHECK(got.type == LNV_EVENT_TEXT_INPUT && got.window_id == id_b &&
              strcmp(got.u.text.text, "valid_for_b") == 0);
    LNV_CHECK(!lnv_platform_poll_event(p, &got));

    /* 3. Fast A -> B -> A transition:
     *    - Stale queued TEXT_EDITING & TEXT_INPUT from A's older session (Boundary A)
     *      and late host-pushed events predating A's new text_input_started_ns (Boundary B)
     *      must be silently dropped WITHOUT calling set_text_input(A, false)! */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(12.0f, 24.0f, 2.0f, 18.0f)));
    LNV_CHECK(!wb->text_input_active && wa->text_input_active && p->active_text_input_window_id == id_a);
    ev = ev_of(LNV_EVENT_TEXT_EDITING, id_a);
    ev.u.editing.text = "old_epoch_preedit";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.u.text.text = "old_epoch_commit";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));

    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, true, lnv_rect(1.0f, 1.0f, 2.0f, 16.0f)));
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(50.0f, 60.0f, 2.0f, 20.0f)));
    ep_a4 = wa->text_input_epoch;
    t_a4_start = wa->text_input_started_ns;
    LNV_CHECK(wa->text_input_active && p->active_text_input_window_id == id_a);
    stops_a_before = spy.stop_calls_for_a;

    /* Boundary B late events (timestamp predates A's fresh session start). */
    ev = ev_of(LNV_EVENT_TEXT_EDITING, id_a);
    ev.timestamp_ns = t_a4_start > 1000000 ? (t_a4_start - 1000000) : 1;
    ev.u.editing.text = "late_ts_preedit";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.timestamp_ns = t_a4_start > 500000 ? (t_a4_start - 500000) : 1;
    ev.u.text.text = "late_ts_commit";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));

    /* All stale events dropped silently; A MUST NOT be stopped! */
    LNV_CHECK(!lnv_platform_poll_event(p, &got));
    LNV_CHECK(wa->text_input_active && wa->text_input_epoch == ep_a4);
    LNV_CHECK_EQ_U64(spy.stop_calls_for_a, stops_a_before);

    /* Fresh composition + commit for A succeed normally. */
    ev = ev_of(LNV_EVENT_TEXT_EDITING, id_a);
    ev.u.editing.text = "nihao";
    ev.u.editing.cursor = 5;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_INPUT, id_a);
    ev.u.text.text = "\xE4\xBD\xA0\xE5\xA5\xBD";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &got));
    LNV_CHECK(got.type == LNV_EVENT_TEXT_EDITING && strcmp(got.u.editing.text, "nihao") == 0);
    LNV_REQUIRE(lnv_platform_poll_event(p, &got));
    LNV_CHECK(got.type == LNV_EVENT_TEXT_INPUT && strcmp(got.u.text.text, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);

    /* 4. SCALE_CHANGED & MOVED mid-composition refresh candidate area without breaking epoch. */
    {
        int calls_before = spy.start_calls;
        ev = ev_of(LNV_EVENT_WINDOW_SCALE_CHANGED, id_a);
        ev.u.window.scale = 2.0f;
        LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
        ev = ev_of(LNV_EVENT_WINDOW_MOVED, id_a);
        ev.u.window.x = 120;
        ev.u.window.y = 80;
        LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
        LNV_REQUIRE(lnv_platform_poll_event(p, &got) && got.type == LNV_EVENT_WINDOW_SCALE_CHANGED);
        LNV_REQUIRE(lnv_platform_poll_event(p, &got) && got.type == LNV_EVENT_WINDOW_MOVED);
        LNV_CHECK(spy.start_calls >= calls_before + 2);
        LNV_CHECK(wa->text_input_active && wa->text_input_epoch == ep_a4);
        LNV_CHECK_NEAR(spy.last_caret.x, 50.0, 1e-4);
        LNV_CHECK_NEAR(spy.last_caret.y, 60.0, 1e-4);
    }

    /* 5. Out-of-order FOCUS_GAINED(B) closes A's active IME immediately. */
    ev = ev_of(LNV_EVENT_WINDOW_FOCUS_GAINED, id_b);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &got) && got.type == LNV_EVENT_WINDOW_FOCUS_GAINED);
    LNV_CHECK(!wa->text_input_active && p->active_text_input_window_id == 0u);

    /* 6. Destroying active IME window mid-composition stops IME & drops queued events (zero UAF). */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 18.0f)));
    ev = ev_of(LNV_EVENT_TEXT_EDITING, id_a);
    ev.u.editing.text = "mid_destroy";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    stops_a_before = spy.stop_calls_for_a;
    lnv_platform_window_destroy(wa);
    LNV_CHECK_EQ_U64(spy.stop_calls_for_a, stops_a_before + 1u);
    LNV_CHECK_EQ_U64(p->active_text_input_window_id, 0u);
    LNV_CHECK(!lnv_platform_poll_event(p, &got));

    lnv_platform_window_destroy(wb);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

typedef enum HostImeReentAction_ {
    HOST_IME_ACT_NONE = 0,
    HOST_IME_ACT_REENT_CALLS,
    HOST_IME_ACT_DESTROY_TARGET,
    HOST_IME_ACT_DESTROY_SELF
} HostImeReentAction_;

typedef struct HostImeReentSpy_ {
    LnvPlatform *p;
    LnvPlatformWindow **slot_a;
    LnvPlatformWindow **slot_b;
    uint32_t id_a;
    uint32_t id_b;
    HostImeReentAction_ action;
    bool trigger_on_enable;
    bool trigger_on_disable;
    uint32_t trigger_wid;
    int calls;
    int reent_checks;
    LnvResult nested_set_res;
    bool nested_poll_ok;
    bool nested_wait_ok;
    bool nested_destroy_rejected;
    LnvResult fail_stop_res;
    uint32_t fail_stop_wid;
    LnvResult fail_start_res;
    uint32_t fail_start_wid;
    int start_calls_for_b;
} HostImeReentSpy_;

static LnvResult host_ime_reent_set_text_input_(void *user, uint32_t wid, bool enabled, LnvRect caret)
{
    HostImeReentSpy_ *s = (HostImeReentSpy_ *)user;
    LNV_UNUSED(caret);
    s->calls++;
    if (enabled && wid == s->id_b) s->start_calls_for_b++;

    if (!enabled && s->fail_stop_res != LNV_OK && (s->fail_stop_wid == 0u || s->fail_stop_wid == wid)) {
        return s->fail_stop_res;
    }
    if (enabled && s->fail_start_res != LNV_OK && (s->fail_start_wid == 0u || s->fail_start_wid == wid)) {
        return s->fail_start_res;
    }

    if (s->action != HOST_IME_ACT_NONE &&
        ((enabled && s->trigger_on_enable) || (!enabled && s->trigger_on_disable)) &&
        (s->trigger_wid == 0u || s->trigger_wid == wid)) {
        HostImeReentAction_ act = s->action;
        s->action = HOST_IME_ACT_NONE;
        if (act == HOST_IME_ACT_REENT_CALLS) {
            LnvEvent ev;
            const char *err = NULL;
            LnvPlatformWindow *cur = (wid == s->id_a && s->slot_a != NULL) ? *s->slot_a
                                     : ((wid == s->id_b && s->slot_b != NULL) ? *s->slot_b : NULL);
            s->reent_checks++;
            s->nested_set_res = cur != NULL
                                    ? lnv_platform_window_set_text_input(cur, !enabled, lnv_rect(0.0f, 0.0f, 1.0f, 1.0f))
                                    : LNV_ERR_INVALID_ARGUMENT;
            s->nested_poll_ok = lnv_platform_poll_event(s->p, &ev);
            s->nested_wait_ok = lnv_platform_wait_event(s->p, 0, &ev);
            lnv_context_clear_error(s->p->ctx);
            lnv_platform_destroy(s->p);
            err = lnv_context_last_error(s->p->ctx);
            s->nested_destroy_rejected = (err != NULL && strstr(err, "lnv_platform_destroy") != NULL);
        } else if (act == HOST_IME_ACT_DESTROY_SELF) {
            if (wid == s->id_a && s->slot_a != NULL && *s->slot_a != NULL) {
                lnv_platform_window_destroy(*s->slot_a);
                *s->slot_a = NULL;
            } else if (wid == s->id_b && s->slot_b != NULL && *s->slot_b != NULL) {
                lnv_platform_window_destroy(*s->slot_b);
                *s->slot_b = NULL;
            }
        } else if (act == HOST_IME_ACT_DESTROY_TARGET) {
            if (s->slot_b != NULL && *s->slot_b != NULL) {
                lnv_platform_window_destroy(*s->slot_b);
                *s->slot_b = NULL;
            }
        }
    }
    return LNV_OK;
}

static LnvPlatformWindow *make_host_ime_win_(LnvPlatform *p, uintptr_t handle)
{
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    wd.width = 320;
    wd.height = 240;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)handle;
    wd.host_scale = 1.0f;
    if (lnv_platform_window_create(p, &wd, &w) != LNV_OK) return NULL;
    return w;
}

/* Regression for PR #316 review item 1 (KI-182):
 * Host set_text_input callbacks must guard against nested set_text_input / poll / wait /
 * platform_destroy and defer window_destroy safely across enable, disable, and caret re-push. */
static void test_host_ime_callback_reentrancy_and_destroy_safety(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *wa = NULL, *wb = NULL;
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    HostImeReentSpy_ spy;
    LnvEvent ev, got;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    }
    hs.user = &spy;
    hs.set_text_input = host_ime_reent_set_text_input_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK && p != NULL);
    spy.p = p;
    spy.slot_a = &wa;
    spy.slot_b = &wb;

    wa = make_host_ime_win_(p, 0xC101u);
    wb = make_host_ime_win_(p, 0xC102u);
    spy.id_a = lnv_platform_window_id(wa);
    spy.id_b = lnv_platform_window_id(wb);

    /* 1. Nested re-entrancy guards during enable, caret re-push, and disable. */
    spy.action = HOST_IME_ACT_REENT_CALLS;
    spy.trigger_on_enable = true;
    spy.trigger_on_disable = false;
    spy.trigger_wid = spy.id_a;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    LNV_CHECK_EQ_INT(spy.reent_checks, 1);
    LNV_CHECK_EQ_INT(spy.nested_set_res, LNV_ERR_PRECONDITION);
    LNV_CHECK(!spy.nested_poll_ok);
    LNV_CHECK(!spy.nested_wait_ok);
    LNV_CHECK(spy.nested_destroy_rejected);
    LNV_CHECK(wa->text_input_active && p->active_text_input_window_id == spy.id_a);

    /* Caret re-push on SCALE_CHANGED. */
    spy.action = HOST_IME_ACT_REENT_CALLS;
    spy.trigger_on_enable = true;
    spy.trigger_on_disable = false;
    spy.trigger_wid = spy.id_a;
    ev = ev_of(LNV_EVENT_WINDOW_SCALE_CHANGED, spy.id_a);
    ev.u.window.scale = 1.5f;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &got) && got.type == LNV_EVENT_WINDOW_SCALE_CHANGED);
    LNV_CHECK_EQ_INT(spy.reent_checks, 2);
    LNV_CHECK_EQ_INT(spy.nested_set_res, LNV_ERR_PRECONDITION);
    LNV_CHECK(!spy.nested_poll_ok && !spy.nested_wait_ok && spy.nested_destroy_rejected);

    /* Explicit disable. */
    spy.action = HOST_IME_ACT_REENT_CALLS;
    spy.trigger_on_enable = false;
    spy.trigger_on_disable = true;
    spy.trigger_wid = spy.id_a;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)));
    LNV_CHECK_EQ_INT(spy.reent_checks, 3);
    LNV_CHECK_EQ_INT(spy.nested_set_res, LNV_ERR_PRECONDITION);
    LNV_CHECK(!spy.nested_poll_ok && !spy.nested_wait_ok && spy.nested_destroy_rejected);
    LNV_CHECK(!wa->text_input_active && p->active_text_input_window_id == 0u);

    /* 2. Destroying self during enable(B): deferred reap, returns PRECONDITION, active == 0. */
    spy.action = HOST_IME_ACT_DESTROY_SELF;
    spy.trigger_on_enable = true;
    spy.trigger_on_disable = false;
    spy.trigger_wid = spy.id_b;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wb, true, lnv_rect(5.0f, 5.0f, 2.0f, 16.0f)),
                     LNV_ERR_PRECONDITION);
    LNV_CHECK(wb == NULL);
    LNV_CHECK_EQ_U64(p->active_text_input_window_id, 0u);
    LNV_CHECK(lnv_platform_window_from_id(p, spy.id_b) == NULL);

    /* 3. Switch A -> B where A's disable callback destroys target B: B must never be started. */
    wb = make_host_ime_win_(p, 0xC103u);
    spy.id_b = lnv_platform_window_id(wb);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    spy.start_calls_for_b = 0;
    spy.action = HOST_IME_ACT_DESTROY_TARGET;
    spy.trigger_on_enable = false;
    spy.trigger_on_disable = true;
    spy.trigger_wid = spy.id_a;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wb, true, lnv_rect(20.0f, 20.0f, 2.0f, 16.0f)),
                     LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(spy.start_calls_for_b, 0);
    LNV_CHECK(wb == NULL && !wa->text_input_active && p->active_text_input_window_id == 0u);

    /* 4. Switch A -> B where A's disable callback destroys A itself: A reaped cleanly, B succeeds. */
    wb = make_host_ime_win_(p, 0xC104u);
    spy.id_b = lnv_platform_window_id(wb);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    spy.action = HOST_IME_ACT_DESTROY_SELF;
    spy.trigger_on_enable = false;
    spy.trigger_on_disable = true;
    spy.trigger_wid = spy.id_a;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, true, lnv_rect(20.0f, 20.0f, 2.0f, 16.0f)));
    LNV_CHECK(wa == NULL && wb->text_input_active && p->active_text_input_window_id == spy.id_b);

    /* 5. Destroying self during caret re-push (WINDOW_MOVED) and during explicit disable. */
    spy.action = HOST_IME_ACT_DESTROY_SELF;
    spy.trigger_on_enable = true;
    spy.trigger_on_disable = false;
    spy.trigger_wid = spy.id_b;
    ev = ev_of(LNV_EVENT_WINDOW_MOVED, spy.id_b);
    ev.u.window.x = 50;
    ev.u.window.y = 60;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &got) && got.type == LNV_EVENT_WINDOW_MOVED);
    LNV_CHECK(wb == NULL && p->active_text_input_window_id == 0u);

    wa = make_host_ime_win_(p, 0xC105u);
    spy.id_a = lnv_platform_window_id(wa);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    spy.action = HOST_IME_ACT_DESTROY_SELF;
    spy.trigger_on_enable = false;
    spy.trigger_on_disable = true;
    spy.trigger_wid = spy.id_a;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)));
    LNV_CHECK(wa == NULL && p->active_text_input_window_id == 0u);

    /* 6. Destroying self re-entrantly inside window_destroy's own IME stop callback (no double-free). */
    wa = make_host_ime_win_(p, 0xC106u);
    spy.id_a = lnv_platform_window_id(wa);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    spy.action = HOST_IME_ACT_DESTROY_SELF;
    spy.trigger_on_enable = false;
    spy.trigger_on_disable = true;
    spy.trigger_wid = spy.id_a;
    lnv_platform_window_destroy(wa);
    wa = NULL;
    LNV_CHECK_EQ_U64(p->active_text_input_window_id, 0u);

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* Regression for PR #316 review item 2 (KI-182):
 * Explicit IME switch must propagate A-stop failure (without starting B) and B-start failure,
 * keeping retryable state; automatic FOCUS_LOST/destroy must log error and still force teardown. */
static void test_host_ime_backend_failure_propagation_and_retry(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *wa = NULL, *wb = NULL;
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    HostImeReentSpy_ spy;
    LnvEvent ev, got;
    uint64_t ep_a;

    memset(&spy, 0, sizeof(spy));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    {
        LnvContextDesc cd = lnv_context_desc_default();
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    }
    hs.user = &spy;
    hs.set_text_input = host_ime_reent_set_text_input_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK && p != NULL);
    spy.p = p;
    wa = make_host_ime_win_(p, 0xC201u);
    wb = make_host_ime_win_(p, 0xC202u);
    spy.id_a = lnv_platform_window_id(wa);
    spy.id_b = lnv_platform_window_id(wb);

    /* 1. A-stop fails during explicit switch A -> B: propagate error, NEVER start B, A stays active. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    ep_a = wa->text_input_epoch;
    spy.start_calls_for_b = 0;
    spy.fail_stop_res = LNV_ERR_IO;
    spy.fail_stop_wid = spy.id_a;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wb, true, lnv_rect(20.0f, 20.0f, 2.0f, 16.0f)), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(spy.start_calls_for_b, 0);
    LNV_CHECK(wa->text_input_active && wa->text_input_epoch == ep_a);
    LNV_CHECK(!wb->text_input_active && p->active_text_input_window_id == spy.id_a);

    /* Retry explicit disable(A) failing keeps A active & retryable. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wa, false, lnv_rect(0.0f, 0.0f, 0.0f, 0.0f)), LNV_ERR_IO);
    LNV_CHECK(wa->text_input_active && p->active_text_input_window_id == spy.id_a);

    /* 2. A-stop succeeds, B-start fails: A is cleanly closed, B stays inactive, retry starts B. */
    spy.fail_stop_res = LNV_OK;
    spy.fail_start_res = LNV_ERR_IO;
    spy.fail_start_wid = spy.id_b;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(wb, true, lnv_rect(20.0f, 20.0f, 2.0f, 16.0f)), LNV_ERR_IO);
    LNV_CHECK(!wa->text_input_active && wa->text_input_epoch > ep_a);
    LNV_CHECK(!wb->text_input_active && p->active_text_input_window_id == 0u);

    spy.fail_start_res = LNV_OK;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wb, true, lnv_rect(20.0f, 20.0f, 2.0f, 16.0f)));
    LNV_CHECK(wb->text_input_active && p->active_text_input_window_id == spy.id_b);

    /* 3. Automatic FOCUS_LOST when backend stop fails: forces logical teardown & drops stale events. */
    spy.fail_stop_res = LNV_ERR_IO;
    spy.fail_stop_wid = spy.id_b;
    ev = ev_of(LNV_EVENT_WINDOW_FOCUS_LOST, spy.id_b);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev = ev_of(LNV_EVENT_TEXT_INPUT, spy.id_b);
    ev.u.text.text = "stale_after_fail";
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &got) && got.type == LNV_EVENT_WINDOW_FOCUS_LOST);
    LNV_CHECK(!wb->text_input_active && p->active_text_input_window_id == 0u);
    LNV_CHECK(!lnv_platform_poll_event(p, &got));

    /* 4. Window destroy when backend stop fails: still forces logical teardown cleanly. */
    spy.fail_stop_res = LNV_OK;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(wa, true, lnv_rect(10.0f, 10.0f, 2.0f, 16.0f)));
    spy.fail_stop_res = LNV_ERR_IO;
    spy.fail_stop_wid = spy.id_a;
    lnv_platform_window_destroy(wa);
    LNV_CHECK_EQ_U64(p->active_text_input_window_id, 0u);

    lnv_platform_window_destroy(wb);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* ---- RFC-0026 §3 General MIME Clipboard (host backend, syntax, limits, lifecycle) ------------ */

typedef struct MimeClipEntry_ {
    char mime[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
    uint8_t *data;
    size_t size;
} MimeClipEntry_;

typedef struct MimeHostMock_ {
    MimeClipEntry_ entries[LNV_CLIPBOARD_MAX_MIME_TYPES];
    uint32_t count;
    uint32_t set_calls;
    uint32_t get_calls;
    uint32_t clear_calls;
    LnvResult force_get_err;
    bool leak_temp_on_get;
    bool use_realloc_on_get;
    int buggy_get_mode; /* 0=normal, 1=size>max, 2=zero_nonnull, 3=size>alloc, 4=foreign_ptr, 5=null_nonzero */
    int list_mode;      /* 0=normal, 1=dups_and_invalid, 2=over_256, 3=over_32kib, 4=force_io_err */
} MimeHostMock_;

static void mime_mock_clear_entries_(MimeHostMock_ *m)
{
    uint32_t i;
    for (i = 0u; i < m->count; ++i) {
        free(m->entries[i].data);
        m->entries[i].data = NULL;
        m->entries[i].size = 0u;
    }
    m->count = 0u;
}

static LnvResult mime_mock_set_(void *user, const LnvClipboardItem *items, uint32_t count)
{
    MimeHostMock_ *m = (MimeHostMock_ *)user;
    uint32_t i;
    m->set_calls += 1u;
    mime_mock_clear_entries_(m);
    for (i = 0u; i < count && i < LNV_CLIPBOARD_MAX_MIME_TYPES; ++i) {
        size_t mlen = strlen(items[i].mime_type);
        if (mlen > LNV_CLIPBOARD_MAX_MIME_LEN) mlen = LNV_CLIPBOARD_MAX_MIME_LEN;
        memcpy(m->entries[i].mime, items[i].mime_type, mlen);
        m->entries[i].mime[mlen] = '\0';
        m->entries[i].size = items[i].size;
        if (items[i].size > 0u) {
            m->entries[i].data = (uint8_t *)malloc(items[i].size);
            if (m->entries[i].data == NULL) {
                mime_mock_clear_entries_(m);
                return LNV_ERR_OUT_OF_MEMORY;
            }
            memcpy(m->entries[i].data, items[i].data, items[i].size);
        } else {
            m->entries[i].data = NULL;
        }
        m->count += 1u;
    }
    return LNV_OK;
}

static LnvResult mime_mock_get_(void *user, const char *mime_type, const LnvAllocator *allocator,
                                size_t max_bytes, uint8_t **out_data, size_t *out_size)
{
    static uint8_t foreign_buf[8] = {1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    MimeHostMock_ *m = (MimeHostMock_ *)user;
    uint32_t i;
    m->get_calls += 1u;
    if (m->leak_temp_on_get) {
        (void)lnv_alloc(allocator, 64u, 8u);
    }
    if (m->force_get_err != LNV_OK) {
        return m->force_get_err;
    }
    if (m->buggy_get_mode == 1) {
        uint8_t *b = (uint8_t *)lnv_alloc(allocator, 16u, 1u);
        *out_data = b;
        *out_size = max_bytes + 1u;
        return LNV_OK;
    }
    if (m->buggy_get_mode == 2) {
        uint8_t *b = (uint8_t *)lnv_alloc(allocator, 8u, 1u);
        *out_data = b;
        *out_size = 0u;
        return LNV_OK;
    }
    if (m->buggy_get_mode == 3) {
        uint8_t *b = (uint8_t *)lnv_alloc(allocator, 8u, 1u);
        *out_data = b;
        *out_size = 16u;
        return LNV_OK;
    }
    if (m->buggy_get_mode == 4) {
        *out_data = foreign_buf;
        *out_size = sizeof(foreign_buf);
        return LNV_OK;
    }
    if (m->buggy_get_mode == 5) {
        *out_data = NULL;
        *out_size = 4u;
        return LNV_OK;
    }
    for (i = 0u; i < m->count; ++i) {
        if (strcmp(m->entries[i].mime, mime_type) == 0) {
            if (m->entries[i].size > max_bytes) return LNV_ERR_LIMIT_EXCEEDED;
            if (m->entries[i].size == 0u) {
                *out_data = NULL;
                *out_size = 0u;
                return LNV_OK;
            }
            if (m->use_realloc_on_get && m->entries[i].size >= 4u) {
                uint8_t *b = (uint8_t *)lnv_alloc(allocator, 2u, 1u);
                if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
                b = (uint8_t *)lnv_realloc(allocator, b, 2u, m->entries[i].size, 1u);
                if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
                memcpy(b, m->entries[i].data, m->entries[i].size);
                *out_data = b;
                *out_size = m->entries[i].size;
                return LNV_OK;
            } else {
                uint8_t *b = (uint8_t *)lnv_alloc(allocator, m->entries[i].size, 1u);
                if (b == NULL) return LNV_ERR_OUT_OF_MEMORY;
                memcpy(b, m->entries[i].data, m->entries[i].size);
                *out_data = b;
                *out_size = m->entries[i].size;
                return LNV_OK;
            }
        }
    }
    return LNV_ERR_NOT_FOUND;
}

static bool mime_mock_has_(void *user, const char *mime_type)
{
    MimeHostMock_ *m = (MimeHostMock_ *)user;
    uint32_t i;
    for (i = 0u; i < m->count; ++i) {
        if (strcmp(m->entries[i].mime, mime_type) == 0) return true;
    }
    return false;
}

static LnvResult mime_mock_list_(void *user, LnvStrBuf *out, uint32_t *out_count)
{
    MimeHostMock_ *m = (MimeHostMock_ *)user;
    uint32_t i;
    if (m->list_mode == 4) return LNV_ERR_IO;
    if (m->list_mode == 1) {
        static const char *const raw[] = {
            "TEXT/PLAIN; CHARSET=utf-8",
            "text/plain;charset=utf-8",
            "invalid-no-slash",
            "text/plain\r\n",
            "application/x-lunivect-nodes",
            "APPLICATION/X-LUNIVECT-NODES"
        };
        for (i = 0u; i < (uint32_t)(sizeof(raw) / sizeof(raw[0])); ++i) {
            LnvResult r = lnv_strbuf_append(out, lnv_str_make(raw[i], strlen(raw[i]) + 1u));
            if (r != LNV_OK) return r;
        }
        *out_count = (uint32_t)(sizeof(raw) / sizeof(raw[0]));
        return LNV_OK;
    }
    if (m->list_mode == 2) {
        for (i = 0u; i < 300u; ++i) {
            char buf[48];
            int n = snprintf(buf, sizeof(buf), "application/x-fmt-%u", (unsigned)i);
            LnvResult r = lnv_strbuf_append(out, lnv_str_make(buf, (size_t)n + 1u));
            if (r != LNV_OK) return r;
        }
        *out_count = 300u;
        return LNV_OK;
    }
    if (m->list_mode == 3) {
        /* 256 distinct 128-byte valid MIME types (256 * 129 = 33024 > 32768 = 32 KiB). */
        for (i = 0u; i < 256u; ++i) {
            char buf[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
            int pfx = snprintf(buf, sizeof(buf), "application/x-%03u-", (unsigned)i);
            memset(buf + pfx, 'a', (size_t)LNV_CLIPBOARD_MAX_MIME_LEN - (size_t)pfx);
            buf[LNV_CLIPBOARD_MAX_MIME_LEN] = '\0';
            {
                LnvResult r = lnv_strbuf_append(out, lnv_str_make(buf, (size_t)LNV_CLIPBOARD_MAX_MIME_LEN + 1u));
                if (r != LNV_OK) return r;
            }
        }
        *out_count = 256u;
        return LNV_OK;
    }
    for (i = 0u; i < m->count; ++i) {
        LnvResult r = lnv_strbuf_append(out, lnv_str_make(m->entries[i].mime, strlen(m->entries[i].mime) + 1u));
        if (r != LNV_OK) return r;
    }
    *out_count = m->count;
    return LNV_OK;
}

static LnvResult mime_mock_clear_(void *user)
{
    MimeHostMock_ *m = (MimeHostMock_ *)user;
    m->clear_calls += 1u;
    mime_mock_clear_entries_(m);
    return LNV_OK;
}

typedef struct FailAllAlloc_ {
    bool fail;
} FailAllAlloc_;

static void *fail_all_alloc_(void *u, size_t sz, size_t al)
{
    FailAllAlloc_ *f = (FailAllAlloc_ *)u;
    if (f->fail) return NULL;
    return lnv_alloc(lnv_default_allocator(), sz, al);
}

static void *fail_all_realloc_(void *u, void *p, size_t osz, size_t nsz, size_t al)
{
    FailAllAlloc_ *f = (FailAllAlloc_ *)u;
    if (f->fail) return NULL;
    return lnv_realloc(lnv_default_allocator(), p, osz, nsz, al);
}

static void fail_all_free_(void *u, void *p, size_t sz, size_t al)
{
    LNV_UNUSED(u);
    lnv_free(lnv_default_allocator(), p, sz, al);
}

typedef struct ClipWrongThreadArgs_ {
    LnvPlatform *p;
    LnvResult r_set, r_get, r_list, r_clear;
    bool r_has;
} ClipWrongThreadArgs_;

static void clip_wrong_thread_fn_(void *arg)
{
    ClipWrongThreadArgs_ *a = (ClipWrongThreadArgs_ *)arg;
    LnvClipboardItem item;
    uint8_t *data = (uint8_t *)(uintptr_t)0x1u;
    size_t sz = 99u;
    LnvStrBuf sb;
    uint32_t cnt = 7u;
    item.mime_type = "text/plain";
    item.data = (const uint8_t *)"x";
    item.size = 1u;
    a->r_set = lnv_platform_clipboard_set_data(a->p, &item, 1u);
    a->r_get = lnv_platform_clipboard_get_data(a->p, "text/plain", &data, &sz);
    LNV_CHECK(data == NULL && sz == 0u);
    a->r_has = lnv_platform_clipboard_has_format(a->p, "text/plain");
    lnv_strbuf_init(&sb, NULL);
    a->r_list = lnv_platform_clipboard_list_formats(a->p, &sb, &cnt);
    LNV_CHECK_EQ_U64(cnt, 7u);
    lnv_strbuf_destroy(&sb);
    a->r_clear = lnv_platform_clipboard_clear(a->p);
    lnv_platform_clipboard_free(a->p, NULL);
}

static void test_host_clipboard_mime_syntax_limits_and_lifecycle(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatformCapsEx capex = lnv_platform_caps_ex_default();
    MimeHostMock_ mock;
    uint8_t *got = NULL;
    size_t got_sz = 0u;

    memset(&mock, 0, sizeof(mock));
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* Partial host (only set_clipboard_data) -> caps_ex.clipboard_mime is false. */
    hs.user = &mock;
    hs.set_clipboard_data = mime_mock_set_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &capex));
    LNV_CHECK(!capex.clipboard_mime);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_UNSUPPORTED);
    lnv_platform_destroy(p);
    p = NULL;

    /* Full MIME host services */
    hs.get_clipboard_data = mime_mock_get_;
    hs.has_clipboard_format = mime_mock_has_;
    hs.list_clipboard_formats = mime_mock_list_;
    hs.clear_clipboard = mime_mock_clear_;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    capex = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &capex));
    LNV_CHECK(capex.clipboard_mime);

    /* 1. Multi-format roundtrip: binary with NULs, parameterized MIME, 0-byte payload. */
    {
        static const uint8_t bin_payload[5] = {0x00u, 0xFFu, 0x01u, 0x00u, 0x7Fu};
        static const char utf8_payload[] = "hello-mime";
        LnvClipboardItem items[3];
        items[0].mime_type = "application/x-lunivect-nodes";
        items[0].data = bin_payload;
        items[0].size = sizeof(bin_payload);
        items[1].mime_type = "text/plain; charset=UTF-8";
        items[1].data = (const uint8_t *)utf8_payload;
        items[1].size = sizeof(utf8_payload) - 1u;
        items[2].mime_type = "application/x-empty";
        items[2].data = NULL;
        items[2].size = 0u;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, items, 3u));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-lunivect-nodes"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "text/plain; charset=UTF-8"));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-empty"));
        LNV_CHECK(!lnv_platform_clipboard_has_format(p, "image/png"));

        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-lunivect-nodes", &got, &got_sz));
        LNV_REQUIRE(got != NULL && got_sz == sizeof(bin_payload));
        LNV_CHECK(memcmp(got, bin_payload, sizeof(bin_payload)) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;

        /* Realloc path through host wrapper allocator */
        mock.use_realloc_on_get = true;
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain; charset=UTF-8", &got, &got_sz));
        LNV_REQUIRE(got != NULL && got_sz == sizeof(utf8_payload) - 1u);
        LNV_CHECK(memcmp(got, utf8_payload, got_sz) == 0);
        lnv_platform_clipboard_free(p, got);
        got = NULL;
        mock.use_realloc_on_get = false;

        /* 0-byte payload returns NULL + 0 */
        got = (uint8_t *)(uintptr_t)0x1u;
        got_sz = 123u;
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-empty", &got, &got_sz));
        LNV_CHECK(got == NULL && got_sz == 0u);
    }

    /* 2. Strict MIME syntax validation & exact 128B boundary (host must never be called on bad MIME). */
    {
        static const char *const bad_mimes[] = {
            "", "text", "/plain", "text/", "a/b/c", "text/plain;",
            "text/plain;  charset=utf-8", "text/plain ;charset=utf-8",
            "text/plain;charset =utf-8", "text/plain;charset= utf-8",
            "text/plain;charset=utf-8 ", "text/plain;=utf-8", "text/plain;charset=",
            "text/plain\r\n", "text/plain\t", "text/plain;charset=\xC3\xA9"
        };
        char max128[LNV_CLIPBOARD_MAX_MIME_LEN + 1u];
        char over129[LNV_CLIPBOARD_MAX_MIME_LEN + 2u];
        uint32_t calls_before = mock.set_calls;
        size_t i;
        for (i = 0u; i < sizeof(bad_mimes) / sizeof(bad_mimes[0]); ++i) {
            LnvClipboardItem bad = {bad_mimes[i], NULL, 0u};
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &bad, 1u), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, bad_mimes[i], &got, &got_sz), LNV_ERR_INVALID_ARGUMENT);
            LNV_CHECK(!lnv_platform_clipboard_has_format(p, bad_mimes[i]));
        }
        memset(over129, 'a', sizeof(over129) - 1u);
        memcpy(over129, "text/", 5u);
        over129[LNV_CLIPBOARD_MAX_MIME_LEN + 1u] = '\0';
        {
            LnvClipboardItem bad = {over129, NULL, 0u};
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &bad, 1u), LNV_ERR_INVALID_ARGUMENT);
        }
        LNV_CHECK_EQ_U64(mock.set_calls, calls_before);

        memset(max128, 'a', LNV_CLIPBOARD_MAX_MIME_LEN);
        memcpy(max128, "text/", 5u);
        max128[LNV_CLIPBOARD_MAX_MIME_LEN] = '\0';
        {
            LnvClipboardItem ok128 = {max128, NULL, 0u};
            LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &ok128, 1u));
        }
    }

    /* 3. Canonical duplicate rejection vs value-case preservation, limits, and overflow. */
    {
        uint32_t calls_before = mock.set_calls;
        LnvClipboardItem dups[2] = {
            {"TEXT/PLAIN; CHARSET=utf-8", NULL, 0u},
            {"text/plain;charset=utf-8", NULL, 0u}
        };
        LnvClipboardItem val_case[2] = {
            {"text/plain;charset=utf-8", NULL, 0u},
            {"text/plain;charset=UTF-8", NULL, 0u}
        };
        LnvClipboardItem too_many[LNV_CLIPBOARD_MAX_MIME_TYPES + 1u];
        uint8_t dummy = 1u;
        LnvClipboardItem over_item = {"application/octet-stream", &dummy, (size_t)LNV_CLIPBOARD_MAX_BYTES + 1u};
        LnvClipboardItem over_sum[2] = {
            {"application/x-a", &dummy, (size_t)40u * 1024u * 1024u},
            {"application/x-b", &dummy, (size_t)25u * 1024u * 1024u}
        };
        LnvClipboardItem overflow_sum[2] = {
            {"application/x-a", &dummy, SIZE_MAX},
            {"application/x-b", &dummy, 1u}
        };
        LnvClipboardItem null_data = {"application/x-a", NULL, 4u};
        memset(too_many, 0, sizeof(too_many));

        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, dups, 2u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, NULL, 1u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, dups, 0u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &null_data, 1u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, too_many, LNV_CLIPBOARD_MAX_MIME_TYPES + 1u),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &over_item, 1u), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, over_sum, 2u), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, overflow_sum, 2u), LNV_ERR_OVERFLOW);
        LNV_CHECK_EQ_U64(mock.set_calls, calls_before);

        /* Different parameter value case is distinct per RFC-0026 §3.1. */
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, val_case, 2u));
    }

    /* 4. list_formats: canonical dedup, invalid skip, 256-format cap, 32 KiB cap, and OOM/error rollback. */
    {
        LnvStrBuf sb;
        uint32_t cnt = 0u;
        lnv_strbuf_init(&sb, &tr.iface);
        LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "KEEP:"));

        mock.list_mode = 1;
        LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &sb, &cnt));
        LNV_CHECK_EQ_U64(cnt, 2u);
        LNV_CHECK(memcmp(sb.data, "KEEP:", 5u) == 0);
        LNV_CHECK(strcmp(sb.data + 5u, "text/plain;charset=utf-8") == 0);
        LNV_CHECK(strcmp(sb.data + 5u + strlen("text/plain;charset=utf-8") + 1u, "application/x-lunivect-nodes") == 0);

        /* Error rollback preserves existing prefix */
        {
            size_t before_len = sb.len;
            uint32_t keep_cnt = 77u;
            mock.list_mode = 4;
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_list_formats(p, &sb, &keep_cnt), LNV_ERR_IO);
            LNV_CHECK_EQ_U64(sb.len, before_len);
            LNV_CHECK_EQ_U64(keep_cnt, 77u);
        }

        /* 256-format cap */
        lnv_strbuf_clear(&sb);
        mock.list_mode = 2;
        LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &sb, &cnt));
        LNV_CHECK_EQ_U64(cnt, LNV_CLIPBOARD_MAX_LIST_FORMATS);

        /* 32 KiB byte cap */
        lnv_strbuf_clear(&sb);
        mock.list_mode = 3;
        LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &sb, &cnt));
        LNV_CHECK(cnt > 0u && cnt < 256u);
        LNV_CHECK(sb.len <= (size_t)LNV_CLIPBOARD_MAX_LIST_BYTES);
        lnv_strbuf_destroy(&sb);

        /* OOM rollback on output LnvStrBuf */
        {
            FailAllAlloc_ fa = {false};
            LnvAllocator falloc = lnv_allocator_init();
            LnvStrBuf osb;
            size_t orig;
            falloc.alloc = fail_all_alloc_;
            falloc.realloc = fail_all_realloc_;
            falloc.free = fail_all_free_;
            falloc.user = &fa;
            lnv_strbuf_init(&osb, &falloc);
            LNV_CHECK_OK(lnv_strbuf_append_cstr(&osb, "PRE"));
            orig = osb.len;
            fa.fail = true;
            mock.list_mode = 2;
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_list_formats(p, &osb, &cnt), LNV_ERR_OUT_OF_MEMORY);
            LNV_CHECK_EQ_U64(osb.len, orig);
            LNV_CHECK(strcmp(lnv_strbuf_cstr(&osb), "PRE") == 0);
            fa.fail = false;
            lnv_strbuf_destroy(&osb);
        }
        mock.list_mode = 0;
    }

    /* 5. Verifiable host error propagation + buggy host leak/bounds hardening. */
    {
        mock.leak_temp_on_get = true;
        mock.force_get_err = LNV_ERR_IO;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_IO);
        LNV_CHECK(got == NULL && got_sz == 0u);
        mock.force_get_err = LNV_ERR_LIMIT_EXCEEDED;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_LIMIT_EXCEEDED);
        mock.force_get_err = LNV_ERR_OUT_OF_MEMORY;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_OUT_OF_MEMORY);
        mock.force_get_err = LNV_OK;

        mock.buggy_get_mode = 1; /* size > max_bytes */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK(got == NULL && got_sz == 0u);

        mock.buggy_get_mode = 2; /* 0-byte with non-NULL buffer -> normalized to NULL, 0 leaks */
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz));
        LNV_CHECK(got == NULL && got_sz == 0u);

        mock.buggy_get_mode = 3; /* size > allocated block */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_IO);
        LNV_CHECK(got == NULL && got_sz == 0u);

        mock.buggy_get_mode = 4; /* foreign pointer */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_IO);
        LNV_CHECK(got == NULL && got_sz == 0u);

        mock.buggy_get_mode = 5; /* NULL pointer with non-zero size */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_IO);
        LNV_CHECK(got == NULL && got_sz == 0u);

        mock.buggy_get_mode = 0;
        mock.leak_temp_on_get = false;
    }

    /* 6. Clear & wrong-thread checks. */
    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK(mock.clear_calls == 1u && mock.count == 0u);
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "text/plain", &got, &got_sz), LNV_ERR_NOT_FOUND);
    {
        ClipWrongThreadArgs_ wt;
        LnvThread *th = NULL;
        memset(&wt, 0, sizeof(wt));
        wt.p = p;
        LNV_REQUIRE(lnv_thread_create(NULL, clip_wrong_thread_fn_, &wt, "clip_wt", &th) == LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(wt.r_set, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(wt.r_get, LNV_ERR_WRONG_THREAD);
        LNV_CHECK(!wt.r_has);
        LNV_CHECK_EQ_INT(wt.r_list, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(wt.r_clear, LNV_ERR_WRONG_THREAD);
    }

    mime_mock_clear_entries_(&mock);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== KI-404: text/plain UTF-8/NUL validation & host callback re-entrancy protection ========== */

typedef struct ClipReentHost_ {
    LnvPlatform *p;
    LnvContext *ctx;
    int mode; /* 0 = normal, 1 = destroy platform, 2 = nested calls + destroy, 3 = alloc+destroy+fail */
    int nested_depth;
    bool saw_destroy_precond;
    bool nested_ok;
} ClipReentHost_;

static bool reent_try_destroy_(ClipReentHost_ *h)
{
    const char *err;
    lnv_context_clear_error(h->ctx);
    lnv_platform_destroy(h->p);
    err = lnv_context_last_error(h->ctx);
    return err != NULL && strstr(err, "lnv_platform_destroy") != NULL;
}

static LnvResult reent_set_text_(void *user, const char *utf8)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    LNV_UNUSED(utf8);
    if (h->mode == 1) h->saw_destroy_precond = reent_try_destroy_(h);
    return LNV_OK;
}

static LnvResult reent_get_text_(void *user, LnvStrBuf *out)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    if (h->mode == 1) h->saw_destroy_precond = reent_try_destroy_(h);
    return lnv_strbuf_append_cstr(out, "ok");
}

static LnvResult reent_set_cursor_(void *user, uint32_t win_id, LnvSystemCursor cursor)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    LNV_UNUSED(win_id);
    LNV_UNUSED(cursor);
    if (h->mode == 1) h->saw_destroy_precond = reent_try_destroy_(h);
    return LNV_OK;
}

static LnvResult reent_set_data_(void *user, const LnvClipboardItem *items, uint32_t count)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    LNV_UNUSED(items);
    LNV_UNUSED(count);
    if (h->mode == 1) {
        h->saw_destroy_precond = reent_try_destroy_(h);
    } else if (h->mode == 2 && h->nested_depth == 0) {
        h->nested_depth++;
        {
            bool has = lnv_platform_clipboard_has_format(h->p, "application/x-nested");
            LnvResult cr = lnv_platform_clipboard_clear(h->p);
            h->saw_destroy_precond = reent_try_destroy_(h);
            h->nested_ok = (has && cr == LNV_OK);
        }
        h->nested_depth--;
    }
    return LNV_OK;
}

static LnvResult reent_get_data_(void *user, const char *mime_type, const LnvAllocator *alloc,
                                 size_t max_bytes, uint8_t **out_data, size_t *out_size)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    uint8_t *buf;
    LNV_UNUSED(mime_type);
    LNV_UNUSED(max_bytes);
    if (h->mode == 1) {
        h->saw_destroy_precond = reent_try_destroy_(h);
    } else if (h->mode == 2 && h->nested_depth == 0) {
        uint8_t *inner = NULL;
        size_t inner_sz = 0u;
        h->nested_depth++;
        {
            LnvResult nr = lnv_platform_clipboard_get_data(h->p, "application/x-inner", &inner, &inner_sz);
            h->saw_destroy_precond = reent_try_destroy_(h);
            h->nested_ok = (nr == LNV_OK && inner != NULL && inner_sz == 3u && memcmp(inner, "abc", 3u) == 0);
            lnv_platform_clipboard_free(h->p, inner);
        }
        h->nested_depth--;
    } else if (h->mode == 3) {
        /* Allocate multiple temp buffers via wrapped allocator, attempt destroy, then fail. */
        void *tmp1 = lnv_alloc(alloc, 128u, 1u);
        void *tmp2 = lnv_alloc(alloc, 256u, 8u);
        LNV_UNUSED(tmp1);
        LNV_UNUSED(tmp2);
        h->saw_destroy_precond = reent_try_destroy_(h);
        return LNV_ERR_IO;
    }
    buf = (uint8_t *)lnv_alloc(alloc, 3u, 1u);
    if (buf == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memcpy(buf, "abc", 3u);
    *out_data = buf;
    *out_size = 3u;
    return LNV_OK;
}

static bool reent_has_fmt_(void *user, const char *mime_type)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    LNV_UNUSED(mime_type);
    if (h->mode == 1) h->saw_destroy_precond = reent_try_destroy_(h);
    return true;
}

static LnvResult reent_list_fmts_(void *user, LnvStrBuf *out, uint32_t *out_count)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    if (h->mode == 1) {
        h->saw_destroy_precond = reent_try_destroy_(h);
    } else if (h->mode == 2 && h->nested_depth == 0) {
        uint8_t *inner = NULL;
        size_t inner_sz = 0u;
        h->nested_depth++;
        {
            LnvResult nr = lnv_platform_clipboard_get_data(h->p, "application/x-inner", &inner, &inner_sz);
            h->saw_destroy_precond = reent_try_destroy_(h);
            h->nested_ok = (nr == LNV_OK && inner != NULL && inner_sz == 3u);
            lnv_platform_clipboard_free(h->p, inner);
        }
        h->nested_depth--;
    } else if (h->mode == 3) {
        (void)lnv_strbuf_append_cstr(out, "application/x-temp");
        h->saw_destroy_precond = reent_try_destroy_(h);
        return LNV_ERR_IO;
    }
    (void)lnv_strbuf_append(out, lnv_str_make("application/x-reent\0", 20u));
    if (out_count != NULL) *out_count = 1u;
    return LNV_OK;
}

static LnvResult reent_clear_(void *user)
{
    ClipReentHost_ *h = (ClipReentHost_ *)user;
    if (h->mode == 1) h->saw_destroy_precond = reent_try_destroy_(h);
    return LNV_OK;
}

static void test_host_clipboard_text_validation_and_reentrancy(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd;
    ClipReentHost_ rh;
    LnvStrBuf sb;
    uint8_t *got = NULL;
    size_t got_sz = 0u;
    uint32_t fcnt = 0u;

    memset(&rh, 0, sizeof(rh));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    hs.user = &rh;
    hs.set_clipboard_text = reent_set_text_;
    hs.get_clipboard_text = reent_get_text_;
    hs.set_cursor = reent_set_cursor_;
    hs.set_clipboard_data = reent_set_data_;
    hs.get_clipboard_data = reent_get_data_;
    hs.has_clipboard_format = reent_has_fmt_;
    hs.list_clipboard_formats = reent_list_fmts_;
    hs.clear_clipboard = reent_clear_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    rh.p = p;
    rh.ctx = ctx;

    memset(&wd, 0, sizeof(wd));
    wd.size = (uint32_t)sizeof(wd);
    wd.title = "Reent";
    wd.width = 200;
    wd.height = 150;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0xC001;
    wd.host_scale = 1.0f;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);

    /* 1. text/plain (with or without charset=utf-8) rejects embedded NUL or invalid UTF-8
     *    in platform.c BEFORE dispatching to any backend (RFC-0026 §3.1 / §3.3 erratum). */
    {
        static const uint8_t with_nul[5] = {'a', 'b', 0x00u, 'c', 'd'};
        static const uint8_t bad_utf8[2] = {0xFFu, 0xFEu};
        static const uint8_t overlong_utf8[2] = {0xC0u, 0xAFu};
        static const uint8_t raw_bin[4] = {0x00u, 0xFFu, 0xFEu, 0x00u};
        LnvClipboardItem it;

        rh.mode = 1; /* if backend were called, saw_destroy_precond would flip true */
        rh.saw_destroy_precond = false;

        it.mime_type = "text/plain";
        it.data = with_nul;
        it.size = sizeof(with_nul);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &it, 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK(!rh.saw_destroy_precond);

        it.mime_type = "text/plain;charset=utf-8";
        it.data = with_nul;
        it.size = sizeof(with_nul);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &it, 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK(!rh.saw_destroy_precond);

        it.mime_type = "TEXT/PLAIN; CHARSET=UTF-8";
        it.data = bad_utf8;
        it.size = sizeof(bad_utf8);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &it, 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK(!rh.saw_destroy_precond);

        it.mime_type = "text/plain; format=flowed";
        it.data = overlong_utf8;
        it.size = sizeof(overlong_utf8);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, &it, 1u), LNV_ERR_INVALID_DATA);
        LNV_CHECK(!rh.saw_destroy_precond);

        /* 0-byte text/plain is valid empty UTF-8; non-UTF-8 MIME types allow arbitrary NUL/bytes. */
        rh.mode = 0;
        it.mime_type = "text/plain;charset=utf-8";
        it.data = NULL;
        it.size = 0u;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));

        it.mime_type = "application/octet-stream";
        it.data = raw_bin;
        it.size = sizeof(raw_bin);
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));

        it.mime_type = "text/plain;charset=iso-8859-1";
        it.data = raw_bin;
        it.size = sizeof(raw_bin);
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
    }

    /* 2. Calling lnv_platform_destroy inside EVERY host clipboard / cursor callback is blocked
     *    with LNV_ERR_PRECONDITION and leaves the platform intact (no UAF under ASan/LSan). */
    lnv_strbuf_init(&sb, &tr.iface);
    rh.mode = 1;

    rh.saw_destroy_precond = false;
    LNV_CHECK_OK(lnv_platform_clipboard_set_text(p, "hello"));
    LNV_CHECK(rh.saw_destroy_precond);

    rh.saw_destroy_precond = false;
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_platform_clipboard_get_text(p, &sb));
    LNV_CHECK(rh.saw_destroy_precond && strcmp(lnv_strbuf_cstr(&sb), "ok") == 0);

    rh.saw_destroy_precond = false;
    LNV_CHECK_OK(lnv_platform_window_set_cursor(w, LNV_CURSOR_POINTER));
    LNV_CHECK(rh.saw_destroy_precond);

    {
        static const uint8_t ok_txt[] = "hi";
        LnvClipboardItem it = {"text/plain", ok_txt, 2u};
        rh.saw_destroy_precond = false;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
        LNV_CHECK(rh.saw_destroy_precond);
    }

    rh.saw_destroy_precond = false;
    LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-reent", &got, &got_sz));
    LNV_CHECK(rh.saw_destroy_precond && got != NULL && got_sz == 3u);
    lnv_platform_clipboard_free(p, got);
    got = NULL;

    rh.saw_destroy_precond = false;
    LNV_CHECK(lnv_platform_clipboard_has_format(p, "application/x-reent"));
    LNV_CHECK(rh.saw_destroy_precond);

    rh.saw_destroy_precond = false;
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &sb, &fcnt));
    LNV_CHECK(rh.saw_destroy_precond && fcnt == 1u);

    rh.saw_destroy_precond = false;
    LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
    LNV_CHECK(rh.saw_destroy_precond);

    /* 3. Nested clipboard calls inside callbacks + destroy attempt at depth >= 1. */
    rh.mode = 2;
    {
        static const uint8_t ok_txt[] = "nest";
        LnvClipboardItem it = {"text/plain", ok_txt, 4u};
        rh.saw_destroy_precond = false;
        rh.nested_ok = false;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
        LNV_CHECK(rh.saw_destroy_precond && rh.nested_ok);
    }

    rh.saw_destroy_precond = false;
    rh.nested_ok = false;
    LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "application/x-outer", &got, &got_sz));
    LNV_CHECK(rh.saw_destroy_precond && rh.nested_ok && got != NULL && got_sz == 3u);
    lnv_platform_clipboard_free(p, got);
    got = NULL;

    rh.saw_destroy_precond = false;
    rh.nested_ok = false;
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_platform_clipboard_list_formats(p, &sb, &fcnt));
    LNV_CHECK(rh.saw_destroy_precond && rh.nested_ok && fcnt == 1u);

    /* 4. Host callback allocates via wrapped allocator, attempts destroy, then returns error ->
     *    all temporary buffers cleaned up with zero leaks under tracking allocator + ASan/LSan. */
    rh.mode = 3;
    rh.saw_destroy_precond = false;
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_data(p, "application/x-fail", &got, &got_sz), LNV_ERR_IO);
    LNV_CHECK(rh.saw_destroy_precond && got == NULL && got_sz == 0u);

    rh.saw_destroy_precond = false;
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_strbuf_append_cstr(&sb, "KEEP"));
    LNV_CHECK_EQ_INT(lnv_platform_clipboard_list_formats(p, &sb, &fcnt), LNV_ERR_IO);
    LNV_CHECK(rh.saw_destroy_precond && strcmp(lnv_strbuf_cstr(&sb), "KEEP") == 0);

    lnv_strbuf_destroy(&sb);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* ==== T5-PLAT-01 Part 3b: Image Clipboard BMP codec (RFC-0026 §3.2-3.3) ======================= */

static void bmp_test_wr_u16_(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
}

static void bmp_test_wr_u32_(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8u) & 0xFFu);
    p[2] = (uint8_t)((v >> 16u) & 0xFFu);
    p[3] = (uint8_t)((v >> 24u) & 0xFFu);
}

static uint32_t bmp_test_rd_u32_(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8u) | ((uint32_t)p[2] << 16u) | ((uint32_t)p[3] << 24u);
}

static uint16_t bmp_test_rd_u16_(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8u));
}

static void bmp_test_set_raw_(LnvPlatform *p, const uint8_t *bytes, size_t sz)
{
    LnvClipboardItem it;
    it.mime_type = "image/bmp";
    it.data = bytes;
    it.size = sz;
    LNV_REQUIRE(lnv_platform_clipboard_set_data(p, &it, 1u) == LNV_OK);
}

static void bmp_test_init_hdr_(uint8_t *buf, size_t total_sz, uint32_t off_bits, uint32_t dib_sz,
                               int32_t w, int32_t h, uint16_t bpp, uint32_t comp, uint32_t img_sz)
{
    memset(buf, 0, total_sz);
    buf[0] = (uint8_t)'B';
    buf[1] = (uint8_t)'M';
    bmp_test_wr_u32_(buf + 2u, (uint32_t)total_sz);
    bmp_test_wr_u32_(buf + 10u, off_bits);
    bmp_test_wr_u32_(buf + 14u, dib_sz);
    bmp_test_wr_u32_(buf + 18u, (uint32_t)w);
    bmp_test_wr_u32_(buf + 22u, (uint32_t)h);
    bmp_test_wr_u16_(buf + 26u, 1u);
    bmp_test_wr_u16_(buf + 28u, bpp);
    bmp_test_wr_u32_(buf + 30u, comp);
    bmp_test_wr_u32_(buf + 34u, img_sz);
}

typedef struct ClipImgWrongThreadArgs_ {
    LnvPlatform *p;
    LnvResult r_set;
    LnvResult r_get;
    bool zeroed;
} ClipImgWrongThreadArgs_;

static void clip_img_wrong_thread_fn_(void *arg)
{
    ClipImgWrongThreadArgs_ *a = (ClipImgWrongThreadArgs_ *)arg;
    static const uint8_t px[4] = {1u, 2u, 3u, 255u};
    LnvClipboardImage img;
    img.width = 77u;
    img.height = 88u;
    img.rgba8 = (uint8_t *)(uintptr_t)0x1u;
    a->r_set = lnv_platform_clipboard_set_image_rgba8(a->p, 1u, 1u, px);
    a->r_get = lnv_platform_clipboard_get_image_rgba8(a->p, &img);
    a->zeroed = (img.width == 0u && img.height == 0u && img.rgba8 == NULL);
}

static void test_host_clipboard_image_bmp(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    MimeHostMock_ mock;
    LnvClipboardImage img;

    memset(&mock, 0, sizeof(mock));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    cd.flags |= LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 0. Unsupported host backend (no MIME clipboard hooks) returns LNV_ERR_UNSUPPORTED. */
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = NULL;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    {
        static const uint8_t px[4] = {10u, 20u, 30u, 255u};
        img.width = 9u;
        img.height = 9u;
        img.rgba8 = (uint8_t *)(uintptr_t)0x1u;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 1u, 1u, px), LNV_ERR_UNSUPPORTED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);
    }
    lnv_platform_destroy(p);
    p = NULL;

    /* Full MIME host services */
    hs.user = &mock;
    hs.set_clipboard_data = mime_mock_set_;
    hs.get_clipboard_data = mime_mock_get_;
    hs.has_clipboard_format = mime_mock_has_;
    hs.list_clipboard_formats = mime_mock_list_;
    hs.clear_clipboard = mime_mock_clear_;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    /* 1. Encode/decode roundtrip (3x2 straight-alpha RGBA8) + verify emitted BITMAPV5HEADER bytes. */
    {
        static const uint8_t src_rgba[3 * 2 * 4] = {
            /* top row (y = 0) */
            255u, 0u,   0u,   255u,   0u, 255u, 0u,   128u,   0u,   0u,   255u, 0u,
            /* bottom row (y = 1) */
            17u,  34u,  51u,  68u,    85u, 102u, 119u, 136u,  153u, 170u, 187u, 255u
        };
        uint8_t *raw_bmp = NULL;
        size_t raw_sz = 0u;

        LNV_CHECK_OK(lnv_platform_clipboard_set_image_rgba8(p, 3u, 2u, src_rgba));
        LNV_CHECK(lnv_platform_clipboard_has_format(p, "image/bmp"));

        /* Inspect emitted BMP header fields (RFC-0026 §3.2). */
        LNV_CHECK_OK(lnv_platform_clipboard_get_data(p, "image/bmp", &raw_bmp, &raw_sz));
        LNV_REQUIRE(raw_bmp != NULL && raw_sz == 14u + 124u + sizeof(src_rgba));
        LNV_CHECK(raw_bmp[0] == (uint8_t)'B' && raw_bmp[1] == (uint8_t)'M');
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 2u), raw_sz);
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 10u), 138u);
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 14u), 124u);
        LNV_CHECK_EQ_INT((int32_t)bmp_test_rd_u32_(raw_bmp + 18u), 3);
        LNV_CHECK_EQ_INT((int32_t)bmp_test_rd_u32_(raw_bmp + 22u), 2); /* positive = bottom-up */
        LNV_CHECK_EQ_U64(bmp_test_rd_u16_(raw_bmp + 26u), 1u);
        LNV_CHECK_EQ_U64(bmp_test_rd_u16_(raw_bmp + 28u), 32u);
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 30u), 3u); /* BI_BITFIELDS */
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 54u), 0x00FF0000u);
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 58u), 0x0000FF00u);
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 62u), 0x000000FFu);
        LNV_CHECK_EQ_U64(bmp_test_rd_u32_(raw_bmp + 66u), 0xFF000000u);
        lnv_platform_clipboard_free(p, raw_bmp);

        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
        LNV_CHECK(memcmp(img.rgba8, src_rgba, sizeof(src_rgba)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);
    }

    /* 2. Fully transparent all-zero-alpha image round-trips cleanly via V5 BI_BITFIELDS (alpha mask != 0). */
    {
        static const uint8_t zero_a[2 * 2 * 4] = {
            10u, 20u, 30u, 0u,  40u, 50u, 60u, 0u,
            70u, 80u, 90u, 0u,  100u, 110u, 120u, 0u
        };
        LNV_CHECK_OK(lnv_platform_clipboard_set_image_rgba8(p, 2u, 2u, zero_a));
        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 2u && img.height == 2u && img.rgba8 != NULL);
        LNV_CHECK(memcmp(img.rgba8, zero_a, sizeof(zero_a)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);
    }

    /* 3. 24bpp BI_RGB bottom-up (odd width 3x2 -> 12-byte padded stride) & top-down (biHeight = -2). */
    {
        uint8_t bmp[54 + 24];
        /* Bottom row (y=1): BGR (3,2,1), (6,5,4), (9,8,7) + 3 garbage pad bytes */
        static const uint8_t rows[24] = {
            3u, 2u, 1u,  6u, 5u, 4u,  9u, 8u, 7u,  0xAAu, 0xBBu, 0xCCu,
            13u, 12u, 11u,  16u, 15u, 14u,  19u, 18u, 17u,  0xDDu, 0xEEu, 0xFFu
        };
        static const uint8_t expect_bu[24] = {
            11u, 12u, 13u, 255u,  14u, 15u, 16u, 255u,  17u, 18u, 19u, 255u,
            1u,  2u,  3u,  255u,  4u,  5u,  6u,  255u,  7u,  8u,  9u,  255u
        };
        static const uint8_t expect_td[24] = {
            1u,  2u,  3u,  255u,  4u,  5u,  6u,  255u,  7u,  8u,  9u,  255u,
            11u, 12u, 13u, 255u,  14u, 15u, 16u, 255u,  17u, 18u, 19u, 255u
        };
        bmp_test_init_hdr_(bmp, sizeof(bmp), 54u, 40u, 3, 2, 24u, 0u, 24u);
        memcpy(bmp + 54u, rows, 24u);
        bmp_test_set_raw_(p, bmp, sizeof(bmp));
        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
        LNV_CHECK(memcmp(img.rgba8, expect_bu, sizeof(expect_bu)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);

        /* Top-down (biHeight = -2) */
        bmp_test_init_hdr_(bmp, sizeof(bmp), 54u, 40u, 3, -2, 24u, 0u, 24u);
        memcpy(bmp + 54u, rows, 24u);
        bmp_test_set_raw_(p, bmp, sizeof(bmp));
        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 3u && img.height == 2u && img.rgba8 != NULL);
        LNV_CHECK(memcmp(img.rgba8, expect_td, sizeof(expect_td)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);
    }

    /* 4. 32bpp BI_RGB: all-zero alpha promoted to 255; mixed alpha preserved straight. */
    {
        uint8_t bmp[54 + 16];
        static const uint8_t bgra_zero[16] = {
            30u, 20u, 10u, 0u,  60u, 50u, 40u, 0u,
            90u, 80u, 70u, 0u,  120u, 110u, 100u, 0u
        };
        static const uint8_t expect_promoted[16] = {
            70u, 80u, 90u, 255u,  100u, 110u, 120u, 255u,
            10u, 20u, 30u, 255u,  40u,  50u,  60u,  255u
        };
        static const uint8_t bgra_mixed[16] = {
            30u, 20u, 10u, 0u,    60u, 50u, 40u, 128u,
            90u, 80u, 70u, 255u,  120u, 110u, 100u, 64u
        };
        static const uint8_t expect_mixed[16] = {
            70u, 80u, 90u, 255u,  100u, 110u, 120u, 64u,
            10u, 20u, 30u, 0u,    40u,  50u,  60u,  128u
        };
        bmp_test_init_hdr_(bmp, sizeof(bmp), 54u, 40u, 2, 2, 32u, 0u, 16u);
        memcpy(bmp + 54u, bgra_zero, 16u);
        bmp_test_set_raw_(p, bmp, sizeof(bmp));
        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 2u && img.height == 2u && img.rgba8 != NULL);
        LNV_CHECK(memcmp(img.rgba8, expect_promoted, sizeof(expect_promoted)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);

        memcpy(bmp + 54u, bgra_mixed, 16u);
        bmp_test_set_raw_(p, bmp, sizeof(bmp));
        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 2u && img.height == 2u && img.rgba8 != NULL);
        LNV_CHECK(memcmp(img.rgba8, expect_mixed, sizeof(expect_mixed)) == 0);
        lnv_platform_clipboard_free(p, img.rgba8);
    }

    /* 5. 32bpp BI_BITFIELDS: 40B INFO + 12B masks (A=255), V4 10-10-10-2 top-down, V5 with alpha_mask==0. */
    {
        /* 5a. BITMAPINFOHEADER (40B) + 12B RGBA masks, top-down, no alpha mask -> A=255 */
        uint8_t bmp40[14 + 40 + 12 + 4];
        bmp_test_init_hdr_(bmp40, sizeof(bmp40), 66u, 40u, 1, -1, 32u, 3u, 4u);
        bmp_test_wr_u32_(bmp40 + 54u, 0x000000FFu); /* R in byte 0 */
        bmp_test_wr_u32_(bmp40 + 58u, 0x0000FF00u); /* G in byte 1 */
        bmp_test_wr_u32_(bmp40 + 62u, 0x00FF0000u); /* B in byte 2 */
        bmp40[66] = 11u; bmp40[67] = 22u; bmp40[68] = 33u; bmp40[69] = 44u;
        bmp_test_set_raw_(p, bmp40, sizeof(bmp40));
        LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
        LNV_REQUIRE(img.width == 1u && img.height == 1u && img.rgba8 != NULL);
        LNV_CHECK(img.rgba8[0] == 11u && img.rgba8[1] == 22u && img.rgba8[2] == 33u && img.rgba8[3] == 255u);
        lnv_platform_clipboard_free(p, img.rgba8);

        /* 5b. BITMAPV4HEADER (108B) 10-10-10-2 top-down */
        {
            uint8_t bmp108[14 + 108 + 4];
            uint32_t px10 = (3u << 30u) | (1023u << 20u) | (512u << 10u) | 0u; /* A=3(255), R=255, G=128, B=0 */
            bmp_test_init_hdr_(bmp108, sizeof(bmp108), 122u, 108u, 1, -1, 32u, 3u, 4u);
            bmp_test_wr_u32_(bmp108 + 54u, 0x3FF00000u); /* R 10b */
            bmp_test_wr_u32_(bmp108 + 58u, 0x000FFC00u); /* G 10b */
            bmp_test_wr_u32_(bmp108 + 62u, 0x000003FFu); /* B 10b */
            bmp_test_wr_u32_(bmp108 + 66u, 0xC0000000u); /* A 2b */
            bmp_test_wr_u32_(bmp108 + 122u, px10);
            bmp_test_set_raw_(p, bmp108, sizeof(bmp108));
            LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
            LNV_REQUIRE(img.width == 1u && img.height == 1u && img.rgba8 != NULL);
            LNV_CHECK(img.rgba8[0] == 255u && img.rgba8[1] == 128u && img.rgba8[2] == 0u && img.rgba8[3] == 255u);
            lnv_platform_clipboard_free(p, img.rgba8);
        }

        /* 5c. BITMAPV5HEADER (124B) BI_BITFIELDS with alpha_mask == 0 -> A forced to 255 */
        {
            uint8_t bmp124[14 + 124 + 4];
            bmp_test_init_hdr_(bmp124, sizeof(bmp124), 138u, 124u, 1, 1, 32u, 3u, 4u);
            bmp_test_wr_u32_(bmp124 + 54u, 0x00FF0000u);
            bmp_test_wr_u32_(bmp124 + 58u, 0x0000FF00u);
            bmp_test_wr_u32_(bmp124 + 62u, 0x000000FFu);
            bmp_test_wr_u32_(bmp124 + 66u, 0u); /* alpha_mask == 0 */
            bmp124[138] = 5u; bmp124[139] = 6u; bmp124[140] = 7u; bmp124[141] = 12u;
            bmp_test_set_raw_(p, bmp124, sizeof(bmp124));
            LNV_CHECK_OK(lnv_platform_clipboard_get_image_rgba8(p, &img));
            LNV_REQUIRE(img.width == 1u && img.height == 1u && img.rgba8 != NULL);
            LNV_CHECK(img.rgba8[0] == 7u && img.rgba8[1] == 6u && img.rgba8[2] == 5u && img.rgba8[3] == 255u);
            lnv_platform_clipboard_free(p, img.rgba8);
        }
    }

    /* 6. Missing format classification: empty -> NOT_FOUND, text-only -> NOT_FOUND, image/png -> UNSUPPORTED. */
    {
        static const uint8_t png_sig[8] = {0x89u, 'P', 'N', 'G', 0x0Du, 0x0Au, 0x1Au, 0x0Au};
        static const uint8_t txt_hi[2] = {'h', 'i'};
        LnvClipboardItem it;

        LNV_CHECK_OK(lnv_platform_clipboard_clear(p));
        img.width = 5u; img.height = 5u; img.rgba8 = (uint8_t *)(uintptr_t)0x1u;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_NOT_FOUND);
        LNV_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);

        it.mime_type = "text/plain";
        it.data = txt_hi;
        it.size = sizeof(txt_hi);
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_NOT_FOUND);

        it.mime_type = "image/png";
        it.data = png_sig;
        it.size = sizeof(png_sig);
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
        img.width = 5u; img.height = 5u; img.rgba8 = (uint8_t *)(uintptr_t)0x1u;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);
        LNV_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);

        it.mime_type = "image/tiff";
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, &it, 1u));
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        /* Minimal host without list_clipboard_formats falls back to has_format probe. */
        {
            LnvPlatformHostServices hs_min = hs;
            LnvPlatformDesc pd_min = pd;
            LnvPlatform *p_min = NULL;
            hs_min.list_clipboard_formats = NULL;
            pd_min.host = &hs_min;
            LNV_REQUIRE(lnv_platform_create(ctx, &pd_min, &p_min) == LNV_OK);
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p_min, &img), LNV_ERR_UNSUPPORTED);
            lnv_platform_destroy(p_min);
        }
    }

    /* 7. Validation, overflow, truncation, and malformed BMP rejection (all zero out_image). */
    {
        static const uint8_t px[4] = {1u, 2u, 3u, 4u};
        uint8_t bad[14 + 124 + 16];

        /* set_image_rgba8 argument & limit errors */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(NULL, 1u, 1u, px), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 1u, 1u, NULL), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 0u, 1u, px), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 1u, 0u, px), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 16385u, 1u, px), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 1u, 16385u, px), LNV_ERR_LIMIT_EXCEEDED);
        /* 4096 * 4096 * 4 + 138 > 64 MiB */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 4096u, 4096u, px), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_image_rgba8(p, 16384u, 16384u, px), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(NULL, &img), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, NULL), LNV_ERR_INVALID_ARGUMENT);

        /* Headerless raw DIB (no "BM") */
        memset(bad, 0, 56u);
        bmp_test_wr_u32_(bad, 40u);
        bmp_test_wr_u32_(bad + 4u, 2u);
        bmp_test_wr_u32_(bad + 8u, 2u);
        bmp_test_wr_u16_(bad + 12u, 1u);
        bmp_test_wr_u16_(bad + 14u, 32u);
        bmp_test_set_raw_(p, bad, 56u);
        img.width = 99u; img.height = 99u; img.rgba8 = (uint8_t *)(uintptr_t)0x1u;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);
        LNV_CHECK(img.width == 0u && img.height == 0u && img.rgba8 == NULL);

        /* Truncated header (< 54 bytes) */
        bmp_test_set_raw_(p, bad, 20u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        /* biHeight == INT32_MIN */
        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, INT32_MIN, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        /* biWidth == 0, biWidth < 0, biHeight == 0, biPlanes != 1 */
        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 0, 2, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, -2, 2, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 0, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 32u, 0u, 16u);
        bmp_test_wr_u16_(bad + 26u, 2u); /* planes = 2 */
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        /* Dimensions > 16384 */
        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 16385, 1, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_LIMIT_EXCEEDED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 1, -16385, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_LIMIT_EXCEEDED);

        /* Unsupported DIB header size (12), RLE8, RLE4, JPEG, PNG, 1/4/8/16bpp */
        bmp_test_init_hdr_(bad, 70u, 54u, 12u, 2, 2, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 8u, 1u /* BI_RLE8 */, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 4u, 2u /* BI_RLE4 */, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 24u, 4u /* BI_JPEG */, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 24u, 5u /* BI_PNG */, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 8u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 16u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_UNSUPPORTED);

        /* BI_BITFIELDS invalid masks: zero RGB, overlapping RGB, overlapping alpha, non-contiguous */
        bmp_test_init_hdr_(bad, 154u, 138u, 124u, 2, 2, 32u, 3u, 16u);
        bmp_test_wr_u32_(bad + 54u, 0u);
        bmp_test_wr_u32_(bad + 58u, 0x0000FF00u);
        bmp_test_wr_u32_(bad + 62u, 0x000000FFu);
        bmp_test_set_raw_(p, bad, 154u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_wr_u32_(bad + 54u, 0x00FF0000u);
        bmp_test_wr_u32_(bad + 58u, 0x00FF0000u); /* overlaps R */
        bmp_test_set_raw_(p, bad, 154u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_wr_u32_(bad + 58u, 0x0000FF00u);
        bmp_test_wr_u32_(bad + 66u, 0x80800000u); /* overlaps R */
        bmp_test_set_raw_(p, bad, 154u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_wr_u32_(bad + 54u, 0x0F0F0000u); /* non-contiguous */
        bmp_test_wr_u32_(bad + 66u, 0u);
        bmp_test_set_raw_(p, bad, 154u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        /* Bad bfOffBits (< header, > payload) & truncated pixel data */
        bmp_test_init_hdr_(bad, 70u, 40u, 40u, 2, 2, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_init_hdr_(bad, 70u, 100u, 40u, 2, 2, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 70u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        bmp_test_init_hdr_(bad, 70u, 54u, 40u, 2, 2, 32u, 0u, 16u);
        bmp_test_set_raw_(p, bad, 66u); /* truncated 4 bytes short */
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);

        /* 40B BI_BITFIELDS truncated mid-mask (60B < 66B) */
        bmp_test_init_hdr_(bad, 60u, 54u, 40u, 1, 1, 32u, 3u, 4u);
        bmp_test_set_raw_(p, bad, 60u);
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_get_image_rgba8(p, &img), LNV_ERR_INVALID_DATA);
    }

    /* 8. Wrong-thread rejection for set/get_image_rgba8 */
    {
        ClipImgWrongThreadArgs_ wt;
        LnvThread *th = NULL;
        memset(&wt, 0, sizeof(wt));
        wt.p = p;
        LNV_REQUIRE(lnv_thread_create(NULL, clip_img_wrong_thread_fn_, &wt, "clip_img_wt", &th) == LNV_OK);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(wt.r_set, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(wt.r_get, LNV_ERR_WRONG_THREAD);
        LNV_CHECK(wt.zeroed);
    }

    mime_mock_clear_entries_(&mock);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct PrDFixCtx_ {
    LnvPlatform *p;
    LnvPlatformWindow *win;
    bool push_in_enable;
    bool fail_enable;
    bool destroy_in_cursor;
    bool fail_cursor;
    bool saw_deferred_native_err;
    bool saw_deferred_max_false;
    bool saw_deferred_top_false;
    bool saw_deferred_disp_zero;
    bool saw_deferred_dlg_err;
    int ime_stops;
    uint32_t set_data_calls;
    const char *last_mime;
} PrDFixCtx_;

static LnvResult prd_set_text_input_(void *user, uint32_t wid, bool enabled, LnvRect caret)
{
    PrDFixCtx_ *c = (PrDFixCtx_ *)user;
    LNV_UNUSED(caret);
    if (enabled && c->fail_enable) return LNV_ERR_IO;
    if (enabled && c->push_in_enable) {
        LnvEvent ev;
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_TEXT_EDITING;
        ev.window_id = wid;
        ev.u.text.text = "preedit";
        (void)lnv_platform_push_event(c->p, &ev);
    }
    if (!enabled) c->ime_stops++;
    return LNV_OK;
}

static LnvResult prd_set_cursor_(void *user, uint32_t wid, LnvSystemCursor cursor)
{
    PrDFixCtx_ *c = (PrDFixCtx_ *)user;
    LNV_UNUSED(wid);
    LNV_UNUSED(cursor);
    if (c->fail_cursor) return LNV_ERR_IO;
    if (c->destroy_in_cursor && c->win != NULL) {
        LnvNativeSurface surf;
        LnvFileDialogDesc fd;
        memset(&fd, 0, sizeof(fd));
        fd.size = sizeof(fd);
        lnv_platform_window_destroy(c->win);
        c->saw_deferred_native_err = (lnv_platform_window_native_surface(c->win, &surf) != LNV_OK);
        c->saw_deferred_max_false = !lnv_platform_window_is_maximized(c->win);
        c->saw_deferred_top_false = !lnv_platform_window_is_always_on_top(c->win);
        c->saw_deferred_disp_zero = (lnv_platform_window_display_id(c->win) == 0u);
        fd.parent = c->win;
        c->saw_deferred_dlg_err = (lnv_platform_show_file_dialog(c->p, &fd) == LNV_ERR_PRECONDITION);
        c->win = NULL;
    }
    return LNV_OK;
}

static LnvResult prd_set_clip_data_(void *user, const LnvClipboardItem *items, uint32_t count)
{
    PrDFixCtx_ *c = (PrDFixCtx_ *)user;
    c->set_data_calls = count;
    if (count > 0u) c->last_mime = items[0].mime_type;
    return LNV_OK;
}

static void test_host_batch3_prD_fixes(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    PrDFixCtx_ fx;
    LnvContext *ctx = NULL;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd;
    LnvEvent got;

    memset(&fx, 0, sizeof(fx));
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    hs.user = &fx;
    hs.set_text_input = prd_set_text_input_;
    hs.set_cursor = prd_set_cursor_;
    hs.set_clipboard_data = prd_set_clip_data_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    fx.p = p;

    /* 35#1: invalid host_scale rejected. */
    wd = lnv_platform_window_desc_default();
    wd.width = 100; wd.height = 100;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x1234u;
    wd.host_scale = INFINITY;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &wd, &w), LNV_ERR_INVALID_ARGUMENT);
    wd.host_scale = 20.0f;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &wd, &w), LNV_ERR_INVALID_ARGUMENT);
    wd.host_scale = 2.0f;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    fx.win = w;

    /* 35#3: synchronous IME event pushed inside set_text_input(true) callback is kept; failure rolls back. */
    fx.fail_enable = true;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input(w, true, lnv_rect(0, 0, 10, 20)), LNV_ERR_IO);
    LNV_CHECK(!w->text_input_active);
    fx.fail_enable = false;
    fx.push_in_enable = true;
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(0, 0, 10, 20)));
    fx.push_in_enable = false;
    memset(&got, 0, sizeof(got));
    LNV_CHECK(lnv_platform_poll_event(p, &got));
    LNV_CHECK_EQ_INT(got.type, LNV_EVENT_TEXT_EDITING);

    /* 35#9: failed set_cursor must not overwrite w->cursor. */
    w->cursor = LNV_CURSOR_DEFAULT;
    fx.fail_cursor = true;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_cursor(w, LNV_CURSOR_TEXT), LNV_ERR_IO);
    LNV_CHECK_EQ_INT(w->cursor, LNV_CURSOR_DEFAULT);
    fx.fail_cursor = false;

    /* 35#6: plain-text alias merge when identical, reject when differing. */
    {
        LnvClipboardItem same[2];
        LnvClipboardItem diff[2];
        same[0].mime_type = "text/plain"; same[0].data = (const uint8_t *)"hello"; same[0].size = 5u;
        same[1].mime_type = "text/plain;charset=utf-8"; same[1].data = (const uint8_t *)"hello"; same[1].size = 5u;
        LNV_CHECK_OK(lnv_platform_clipboard_set_data(p, same, 2u));
        LNV_CHECK_EQ_U64(fx.set_data_calls, 1u);
        LNV_CHECK(fx.last_mime != NULL && strcmp(fx.last_mime, "text/plain;charset=utf-8") == 0);

        diff[0] = same[0];
        diff[1].mime_type = "text/plain;charset=utf-8"; diff[1].data = (const uint8_t *)"world"; diff[1].size = 5u;
        LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, diff, 2u), LNV_ERR_INVALID_ARGUMENT);
        {
            LnvClipboardItem dup3[3];
            dup3[0] = same[0];
            dup3[1] = same[1];
            dup3[2] = same[0];
            LNV_CHECK_EQ_INT(lnv_platform_clipboard_set_data(p, dup3, 3u), LNV_ERR_INVALID_ARGUMENT);
        }
    }

    /* 35#4: window destroy inside non-IME host callback defers IME stop and blocks 5 APIs while deferred. */
    fx.ime_stops = 0;
    fx.destroy_in_cursor = true;
    LNV_CHECK_OK(lnv_platform_window_set_cursor(w, LNV_CURSOR_POINTER));
    LNV_CHECK(fx.saw_deferred_native_err);
    LNV_CHECK(fx.saw_deferred_max_false);
    LNV_CHECK(fx.saw_deferred_top_false);
    LNV_CHECK(fx.saw_deferred_disp_zero);
    LNV_CHECK(fx.saw_deferred_dlg_err);
    LNV_CHECK_EQ_INT(fx.ime_stops, 1);

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* 39#24: lnv_platform_window_set_title must only commit window->title after backend returns LNV_OK. */
static LnvResult fail_set_title_io_(LnvPlatform *p, LnvPlatformWindow *w, const char *title)
{
    LNV_UNUSED(w);
    LNV_UNUSED(title);
    return lnv_platform_fail_(p, LNV_ERR_IO, "injected set_title failure");
}

static void test_host_set_title_failure_keeps_cached(void)
{
    HostFx f;
    LnvPlatformWindow *w;
    LnvPlatformBackendIface mock_be;
    const LnvPlatformBackendIface *orig_be;
    LNV_REQUIRE(hfx_init(&f, true));
    w = host_window(&f, 10, 10, 1.0f);
    LNV_REQUIRE(w != NULL);
    orig_be = f.p->be;
    mock_be = *orig_be;
    mock_be.window_set_title = fail_set_title_io_;
    f.p->be = &mock_be;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(w, "failed-title"), LNV_ERR_IO);
    mock_be.window_set_title = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_title(w, "unsupported-title"), LNV_ERR_UNSUPPORTED);
    f.p->be = orig_be;
    f.log.all[0] = '\0';
    lnv_platform_destroy(f.p);   /* leak report prints the cached window title */
    LNV_CHECK(strstr(f.log.all, "leak: window 1 'host window'") != NULL);
    lnv_context_destroy(f.ctx);
}

/* ---- T5-PLAT-01 Part 4a: Locale & BCP-47 text direction (RFC-0026 §6.1) --------------------- */

typedef struct MockLocaleState_ {
    LnvPlatform *p;
    const char *bytes;
    size_t len;
    uint32_t count;
    LnvResult rc;
    bool shrink;
    bool reenter_destroy;
    bool reenter_query;
    LnvResult reenter_rc;
} MockLocaleState_;

static LnvResult mock_get_preferred_locales_(void *user, LnvStrBuf *out, uint32_t *out_count)
{
    MockLocaleState_ *st = (MockLocaleState_ *)user;
    if (st->reenter_destroy && st->p != NULL) {
        lnv_platform_destroy(st->p);
    }
    if (st->reenter_query && st->p != NULL) {
        LnvStrBuf tmp;
        uint32_t c = 0u;
        lnv_strbuf_init(&tmp, NULL);
        st->reenter_rc = lnv_platform_preferred_locales(st->p, &tmp, &c);
        lnv_strbuf_destroy(&tmp);
    }
    if (st->shrink) {
        out->len = 0u;
        return LNV_OK;
    }
    if (st->len > 0u && st->bytes != NULL) {
        if (lnv_strbuf_append(out, lnv_str_make(st->bytes, st->len)) != LNV_OK) {
            return LNV_ERR_OUT_OF_MEMORY;
        }
    }
    if (out_count != NULL) *out_count = st->count;
    return st->rc;
}

static void test_host_locale_direction_and_preferred_locales(void)
{
    static const char *const k_rtl_scripts[37] = {
        "Adlm", "Arab", "Aran", "Armi", "Avst", "Chrs", "Cprt", "Elym", "Gara", "Hatr",
        "Hebr", "Hung", "Khar", "Lydi", "Mand", "Mani", "Mend", "Merc", "Mero", "Narb",
        "Nbat", "Nkoo", "Orkh", "Ougr", "Palm", "Phli", "Phlp", "Phnx", "Prti", "Rohg",
        "Samr", "Sarb", "Sogd", "Sogo", "Syrc", "Thaa", "Yezi",
    };
    static const char *const k_rtl_langs[16] = {
        "ar", "arc", "ckb", "dv", "fa", "he", "iw", "ji",
        "ks", "nqo", "ps", "sd", "syr", "ug", "ur", "yi",
    };
    size_t i;
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatform *p = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    MockLocaleState_ st;
    LnvStrBuf sb;
    uint32_t cnt = 99u;
    char non_nul[LNV_LOCALE_TAG_MAX_LEN];

    /* 1. All 37 RTL scripts override LTR primary regardless of case or '-' / '_' separator. */
    for (i = 0u; i < 37u; ++i) {
        char tag[32];
        char tag_low[32];
        char tag_up[32];
        size_t j;
        snprintf(tag, sizeof(tag), "en-%s-US", k_rtl_scripts[i]);
        for (j = 0u; tag[j] != '\0'; ++j) {
            unsigned char c = (unsigned char)tag[j];
            tag_low[j] = (char)((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c);
            tag_up[j] = (char)((c >= 'a' && c <= 'z') ? (c - 'a' + 'A') : c);
            if (tag_low[j] == '-') tag_low[j] = '_';
        }
        tag_low[j] = '\0';
        tag_up[j] = '\0';
        LNV_CHECK_EQ_U64(lnv_locale_text_direction(tag), LNV_LOCALE_DIRECTION_RTL);
        LNV_CHECK_EQ_U64(lnv_locale_text_direction(tag_low), LNV_LOCALE_DIRECTION_RTL);
        LNV_CHECK_EQ_U64(lnv_locale_text_direction(tag_up), LNV_LOCALE_DIRECTION_RTL);
    }

    /* 2. All 16 RTL languages default to RTL when no script subtag is given. */
    for (i = 0u; i < 16u; ++i) {
        char with_reg[32];
        LNV_CHECK_EQ_U64(lnv_locale_text_direction(k_rtl_langs[i]), LNV_LOCALE_DIRECTION_RTL);
        snprintf(with_reg, sizeof(with_reg), "%s_EG", k_rtl_langs[i]);
        LNV_CHECK_EQ_U64(lnv_locale_text_direction(with_reg), LNV_LOCALE_DIRECTION_RTL);
    }

    /* 3. Script strict precedence, extlang, region, variant, and singleton extensions. */
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-Latn"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar_Latn_EG"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("fa-Latn"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ug-Latn"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("sd-Deva"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("pa-Guru"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("pa-Arab"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("he-Cyrl"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ku"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ku-Arab"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-aeb-Latn"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-aeb-EG"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-419"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-1234"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-EG-1234"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-x-latn"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-u-nu-latn"), LNV_LOCALE_DIRECTION_RTL);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("en-u-ca-hebrew"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("en-US-x-arab"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("zh-Hans-CN"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("en-US"), LNV_LOCALE_DIRECTION_LTR);

    /* 4. Malformed and oversized tags return LTR without reading out of bounds. */
    LNV_CHECK_EQ_U64(lnv_locale_text_direction(NULL), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction(""), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("-ar"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar--Latn"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-Latn-Cyrl"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("en-US-Arab"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-x"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-x-"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("12-Arab"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-ab1"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar.UTF-8"), LNV_LOCALE_DIRECTION_LTR);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction("ar-$$$"), LNV_LOCALE_DIRECTION_LTR);
    memset(non_nul, 'a', sizeof(non_nul));
    non_nul[2] = '-';
    non_nul[3] = 'A';
    non_nul[4] = 'r';
    non_nul[5] = 'a';
    non_nul[6] = 'b';
    non_nul[7] = '-';
    LNV_CHECK_EQ_U64(lnv_locale_text_direction(non_nul), LNV_LOCALE_DIRECTION_LTR);

    /* 5. NULL and 1.0-sized host services report unsupported & LTR cleanly. */
    LNV_CHECK_EQ_U64(lnv_platform_default_text_direction(NULL), LNV_LOCALE_DIRECTION_LTR);
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    hs.size = LNV_PLATFORM_HOST_SERVICES_SIZE_1_0;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.system_locale);
    lnv_strbuf_init(&sb, &tr.iface);
    LNV_CHECK_OK(lnv_strbuf_append(&sb, lnv_str_make("seed\0", 5u)));
    LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_U64(sb.len, 5u);
    LNV_CHECK_EQ_U64(lnv_platform_default_text_direction(p), LNV_LOCALE_DIRECTION_LTR);
    lnv_strbuf_destroy(&sb);
    lnv_platform_destroy(p);

    /* 6. Host callback: happy path, error rollback, limit enforcement, re-entrancy guards. */
    memset(&st, 0, sizeof(st));
    hs = lnv_platform_host_services_init();
    hs.user = &st;
    hs.get_preferred_locales = mock_get_preferred_locales_;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    st.p = p;
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.system_locale);

    lnv_strbuf_init(&sb, &tr.iface);
    LNV_CHECK_OK(lnv_strbuf_append(&sb, lnv_str_make("pre\0", 4u)));
    st.bytes = "ar-EG\0en-US\0";
    st.len = 12u;
    st.count = 2u;
    st.rc = LNV_OK;
    LNV_CHECK_OK(lnv_platform_preferred_locales(p, &sb, &cnt));
    LNV_CHECK_EQ_U64(cnt, 2u);
    LNV_CHECK_EQ_U64(sb.len, 16u);
    LNV_CHECK(memcmp(sb.data, "pre\0ar-EG\0en-US\0", 16u) == 0);
    LNV_CHECK_EQ_U64(lnv_platform_default_text_direction(p), LNV_LOCALE_DIRECTION_RTL);

    /* Error rollback preserves pre-existing bytes. */
    st.bytes = "he-IL\0";
    st.len = 6u;
    st.rc = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_IO);
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_U64(sb.len, 16u);

    /* Missing NUL terminator, empty tag, and > 64 tags roll back. */
    st.rc = LNV_OK;
    st.bytes = "en-US";
    st.len = 5u;
    LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_U64(sb.len, 16u);
    st.bytes = "en\0\0";
    st.len = 4u;
    LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_INVALID_DATA);
    LNV_CHECK_EQ_U64(sb.len, 16u);
    st.shrink = true;
    LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_IO);
    LNV_CHECK_EQ_U64(sb.len, 16u);
    st.shrink = false;
    {
        char many[65 * 3];
        for (i = 0u; i < 65u; ++i) {
            many[i * 3u] = 'e';
            many[i * 3u + 1u] = 'n';
            many[i * 3u + 2u] = '\0';
        }
        st.bytes = many;
        st.len = sizeof(many);
        LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(sb.len, 16u);
    }
    /* > 4096 bytes rolls back. */
    {
        char big[LNV_LOCALE_MAX_BYTES + 1u];
        memset(big, 'e', sizeof(big));
        big[LNV_LOCALE_MAX_BYTES] = '\0';
        st.bytes = big;
        st.len = sizeof(big);
        LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_U64(sb.len, 16u);
    }
    /* Re-entrancy inside host callback is rejected safely. */
    st.bytes = "ar-Latn\0";
    st.len = 8u;
    st.reenter_destroy = true;
    st.reenter_query = true;
    st.reenter_rc = LNV_OK;
    LNV_CHECK_OK(lnv_platform_preferred_locales(p, &sb, &cnt));
    LNV_CHECK_EQ_INT(st.reenter_rc, LNV_ERR_PRECONDITION);
    st.reenter_destroy = false;
    st.reenter_query = false;
    LNV_CHECK_EQ_U64(lnv_platform_default_text_direction(p), LNV_LOCALE_DIRECTION_LTR);

    lnv_strbuf_destroy(&sb);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    {
        LnvAllocStats sf;
        lnv_tracking_allocator_stats(&tr, &sf);
        LNV_CHECK_EQ_U64(sf.live_bytes, 0u);
    }
    lnv_tracking_allocator_destroy(&tr);
}

/* KI-297: native BCP-47 converters for Linux POSIX env, Windows multi-SZ, and macOS/Android CSV. */
static void test_host_ki297_native_bcp47_converters(void)
{
    char out[LNV_LOCALE_TAG_MAX_LEN];
    size_t len = 0u;
    LnvStrBuf sb;
    uint32_t cnt = 0u;
    bool explicit_c = false;
    static const uint16_t k_win_multi[] = {
        'a','r','-','L','a','t','n','-','E','G',0,
        'k','u','-','A','r','a','b','-','I','Q',0,
        'e','n','-','U','S',0,
        0
    };
    static const uint16_t k_win_nonascii_and_trunc[] = {
        'x',0x00E9,'-','F','R',0,
        'z','h','-','H','a','n','s','-','C','N' /* no trailing NUL */
    };

    /* 1. POSIX single-tag ll_CC[.charset][@modifier] -> BCP-47. */
    LNV_CHECK(lnv_locale_posix_to_bcp47_("sr_RS.UTF-8@latin", out, &len));
    LNV_CHECK(strcmp(out, "sr-Latn-RS") == 0 && len == 10u);
    LNV_CHECK(lnv_locale_posix_to_bcp47_("sr_RS@cyrillic", out, &len));
    LNV_CHECK(strcmp(out, "sr-Cyrl-RS") == 0);
    LNV_CHECK(lnv_locale_posix_to_bcp47_("kok_IN.utf8@devanagari", out, &len));
    LNV_CHECK(strcmp(out, "kok-Deva-IN") == 0);
    LNV_CHECK(lnv_locale_posix_to_bcp47_("ar_EG.UTF-8@euro", out, &len));
    LNV_CHECK(strcmp(out, "ar-EG") == 0);
    LNV_CHECK(lnv_locale_posix_to_bcp47_("sr@latin", out, &len));
    LNV_CHECK(strcmp(out, "sr-Latn") == 0);
    LNV_CHECK(lnv_locale_posix_to_bcp47_("sr_Latn_RS@latin", out, &len));
    LNV_CHECK(strcmp(out, "sr-Latn-RS") == 0);
    LNV_CHECK(lnv_locale_posix_to_bcp47_("zh_CN.UTF-8", out, &len));
    LNV_CHECK(strcmp(out, "zh-CN") == 0);
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("C", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("POSIX", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("C.UTF-8", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("POSIX.UTF-8@euro", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_(NULL, out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("ar__EG", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_("ar_.UTF-8", out, &len));
    LNV_CHECK(!lnv_locale_posix_to_bcp47_(".UTF-8", out, &len));

    /* 2. POSIX env precedence: LANGUAGE -> LC_ALL -> LC_MESSAGES -> LANG, C/POSIX suppresses LANGUAGE. */
    lnv_strbuf_init(&sb, NULL);
    LNV_CHECK_OK(lnv_locale_from_posix_env_("sr_RS@latin:C:ar_EG.UTF-8:sr_RS@latin",
                                            NULL, NULL, "en_US.UTF-8", &sb, &cnt, &explicit_c));
    LNV_CHECK(!explicit_c);
    LNV_CHECK_EQ_U64(cnt, 3u);
    LNV_CHECK_EQ_U64(sb.len, 23u);
    LNV_CHECK(memcmp(sb.data, "sr-Latn-RS\0ar-EG\0en-US\0", 23u) == 0);

    /* LC_ALL=C suppresses LANGUAGE and LANG completely. */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_posix_env_("ar_EG:he_IL", "C", "fr_FR.UTF-8", "de_DE.UTF-8",
                                            &sb, &cnt, &explicit_c));
    LNV_CHECK(explicit_c);
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_U64(sb.len, 0u);

    /* LC_MESSAGES=POSIX suppresses LANGUAGE and LANG. */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_posix_env_("ar_EG", "", "POSIX.UTF-8", "de_DE.UTF-8",
                                            &sb, &cnt, &explicit_c));
    LNV_CHECK(explicit_c);
    LNV_CHECK_EQ_U64(cnt, 0u);

    /* Unset/empty LC_ALL, LC_MESSAGES, and LANG default to C and suppress LANGUAGE. */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_posix_env_("fr:de", NULL, "", NULL,
                                            &sb, &cnt, &explicit_c));
    LNV_CHECK(explicit_c);
    LNV_CHECK_EQ_U64(cnt, 0u);
    LNV_CHECK_EQ_U64(sb.len, 0u);

    /* LC_ALL overrides LC_MESSAGES and LANG. */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_posix_env_(NULL, "ku_Arab_IQ.UTF-8", "fr_FR.UTF-8", "en_US.UTF-8",
                                            &sb, &cnt, &explicit_c));
    LNV_CHECK(!explicit_c);
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(strcmp(sb.data, "ku-Arab-IQ") == 0);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction(sb.data), LNV_LOCALE_DIRECTION_RTL);

    /* LC_MESSAGES overrides LANG when LC_ALL is empty. */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_posix_env_(NULL, "", "ar_Latn_EG.UTF-8", "he_IL.UTF-8",
                                            &sb, &cnt, &explicit_c));
    LNV_CHECK(!explicit_c);
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(strcmp(sb.data, "ar-Latn-EG") == 0);
    LNV_CHECK_EQ_U64(lnv_locale_text_direction(sb.data), LNV_LOCALE_DIRECTION_LTR);

    /* All empty -> treated as C, 0 tags (suppresses SDL fallback). */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_posix_env_(NULL, NULL, NULL, NULL, &sb, &cnt, &explicit_c));
    LNV_CHECK(explicit_c);
    LNV_CHECK_EQ_U64(cnt, 0u);

    /* 3. Windows UTF-16 multi-SZ parser (preserves script subtags, skips non-ASCII, handles no final NUL). */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_win32_multisz_(k_win_multi, sizeof(k_win_multi) / sizeof(k_win_multi[0]),
                                                &sb, &cnt));
    LNV_CHECK_EQ_U64(cnt, 3u);
    LNV_CHECK(memcmp(sb.data, "ar-Latn-EG\0ku-Arab-IQ\0en-US\0", 28u) == 0);
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_win32_multisz_(k_win_nonascii_and_trunc,
                                                sizeof(k_win_nonascii_and_trunc) / sizeof(k_win_nonascii_and_trunc[0]),
                                                &sb, &cnt));
    LNV_CHECK_EQ_U64(cnt, 1u);
    LNV_CHECK(strcmp(sb.data, "zh-Hans-CN") == 0);

    /* 4. Verbatim BCP-47 CSV parser (macOS/iOS/Android LocaleList.toLanguageTags()). */
    lnv_strbuf_clear(&sb);
    LNV_CHECK_OK(lnv_locale_from_bcp47_csv_("zh-Hans-CN, ar-Latn-EG, zh-Hans-CN, en-US", &sb, &cnt, true));
    LNV_CHECK_EQ_U64(cnt, 3u);
    LNV_CHECK(memcmp(sb.data, "zh-Hans-CN\0ar-Latn-EG\0en-US\0", 28u) == 0);
    lnv_strbuf_destroy(&sb);
}

#if !defined(__ANDROID__)
static int32_t mock_agdk_get_density_dpi_(void *act) { LNV_UNUSED(act); return 160; }
static void mock_agdk_get_window_insets_(void *act, int32_t t, int32_t out_ltrb[4])
{
    LNV_UNUSED(act); LNV_UNUSED(t);
    out_ltrb[0] = out_ltrb[1] = out_ltrb[2] = out_ltrb[3] = 0;
}
static bool mock_agdk_is_ime_visible_(void *act) { LNV_UNUSED(act); return false; }
static void mock_agdk_show_soft_input_(void *act, uint32_t flags) { LNV_UNUSED(act); LNV_UNUSED(flags); }
static void mock_agdk_hide_soft_input_(void *act, uint32_t flags) { LNV_UNUSED(act); LNV_UNUSED(flags); }
static void mock_agdk_set_ime_info_(void *act, uint32_t t, uint32_t a, uint32_t o)
{
    LNV_UNUSED(act); LNV_UNUSED(t); LNV_UNUSED(a); LNV_UNUSED(o);
}
static void mock_agdk_set_text_state_(void *act, const char *s, int32_t n,
                                      int32_t ss, int32_t se, int32_t cs, int32_t ce)
{
    LNV_UNUSED(act); LNV_UNUSED(s); LNV_UNUSED(n);
    LNV_UNUSED(ss); LNV_UNUSED(se); LNV_UNUSED(cs); LNV_UNUSED(ce);
}

static void mock_agdk_main_(void *act, const void *ss, size_t ss_size)
{
    LNV_UNUSED(act); LNV_UNUSED(ss); LNV_UNUSED(ss_size);
}
#endif

static void test_host_android_stubs_and_backend(void)
{
#if !defined(__ANDROID__)
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvAndroidAgdkOps valid_ops;
    LnvAndroidAgdkOps bad_ops;
    struct {
        LnvAndroidAgdkOps ops;
        uint32_t trailing_field;
    } extended_ops;
    char buf[64];
    size_t len = 123u;
    int dummy_act = 0;

    memset(&valid_ops, 0, sizeof(valid_ops));
    valid_ops.size = (uint32_t)sizeof(valid_ops);
    valid_ops.get_density_dpi = mock_agdk_get_density_dpi_;
    valid_ops.get_window_insets = mock_agdk_get_window_insets_;
    valid_ops.is_soft_keyboard_visible = mock_agdk_is_ime_visible_;
    valid_ops.show_soft_input = mock_agdk_show_soft_input_;
    valid_ops.hide_soft_input = mock_agdk_hide_soft_input_;
    valid_ops.set_ime_editor_info = mock_agdk_set_ime_info_;
    valid_ops.set_text_input_state = mock_agdk_set_text_state_;

    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity(NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, NULL), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &valid_ops), LNV_ERR_UNSUPPORTED);

    /* Validate ops->size floor and every required callback in both entry_start and attach_activity_ex. */
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, NULL, mock_agdk_main_),
                     LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops;
    bad_ops.size = (uint32_t)(sizeof(LnvAndroidAgdkOps) - 1u);
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops),
                     LNV_ERR_INVALID_ARGUMENT);

    bad_ops = valid_ops; bad_ops.get_density_dpi = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops; bad_ops.get_window_insets = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops; bad_ops.is_soft_keyboard_visible = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops; bad_ops.show_soft_input = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops; bad_ops.hide_soft_input = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops; bad_ops.set_ime_editor_info = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);
    bad_ops = valid_ops; bad_ops.set_text_input_state = NULL;
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &bad_ops, mock_agdk_main_), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &bad_ops), LNV_ERR_INVALID_ARGUMENT);

    /* Forward-compatible larger ops->size is accepted by validation and reaches host UNSUPPORTED. */
    extended_ops.ops = valid_ops;
    extended_ops.trailing_field = 42u;
    extended_ops.ops.size = (uint32_t)sizeof(extended_ops);
    LNV_CHECK_EQ_INT(lnv_platform_android_entry_start(&dummy_act, NULL, 0u, &extended_ops.ops, mock_agdk_main_),
                     LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_android_attach_activity_ex(&dummy_act, &extended_ops.ops),
                     LNV_ERR_UNSUPPORTED);

    LNV_CHECK_EQ_INT(lnv_platform_android_app_data_dir(NULL, buf, sizeof(buf), &len), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(len, 0u);
    pd.backend = LNV_PLATFORM_BACKEND_ANDROID;
    LNV_CHECK_EQ_INT(lnv_platform_create(ctx, &pd, &p), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(p == NULL);
    lnv_context_destroy(ctx);
#endif
}

typedef struct MockSysPrefsState_ {
    LnvSystemPrefs value;
    LnvResult ret;
    bool try_reenter_query;
    bool try_reenter_destroy;
    LnvPlatform *plat;
    LnvResult reenter_query_rc;
    uint32_t calls;
} MockSysPrefsState_;

static LnvResult mock_host_get_system_prefs_(void *user, LnvSystemPrefs *out_prefs)
{
    MockSysPrefsState_ *st = (MockSysPrefsState_ *)user;
    st->calls++;
    if (st->try_reenter_query && st->plat != NULL) {
        LnvSystemPrefs tmp = lnv_system_prefs_default();
        st->reenter_query_rc = lnv_platform_system_prefs(st->plat, &tmp);
    }
    if (st->try_reenter_destroy && st->plat != NULL) {
        lnv_platform_destroy(st->plat);
    }
    if (st->ret != LNV_OK) return st->ret;
    *out_prefs = st->value;
    return LNV_OK;
}

static void test_host_system_prefs_and_helpers(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs;
    LnvPlatform *p = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvSystemPrefs a, b, got, last;
    LnvColor8 c = {0u, 0u, 0u, 0u};
    bool has_last = false;
    LnvEvent ev;
    MockSysPrefsState_ st;
    uint8_t buf[sizeof(LnvSystemPrefs) + 8u];
    LnvAllocStats ast;

    /* 1. Pure color conversion helpers. */
    lnv_system_prefs_color_from_abgr_(0x12345678u, &c);
    LNV_CHECK_EQ_U64(c.r, 0x78u);
    LNV_CHECK_EQ_U64(c.g, 0x56u);
    LNV_CHECK_EQ_U64(c.b, 0x34u);
    LNV_CHECK_EQ_U64(c.a, 0xFFu);

    lnv_system_prefs_color_from_argb_(0x80112233u, &c);
    LNV_CHECK_EQ_U64(c.r, 0x11u);
    LNV_CHECK_EQ_U64(c.g, 0x22u);
    LNV_CHECK_EQ_U64(c.b, 0x33u);
    LNV_CHECK_EQ_U64(c.a, 0xFFu);

    LNV_CHECK(lnv_system_prefs_color_from_srgb_f64_(0.0, 0.5, 1.0, &c));
    LNV_CHECK_EQ_U64(c.r, 0u);
    LNV_CHECK_EQ_U64(c.g, 128u);
    LNV_CHECK_EQ_U64(c.b, 255u);
    LNV_CHECK_EQ_U64(c.a, 255u);
    LNV_CHECK(!lnv_system_prefs_color_from_srgb_f64_(-0.01, 0.5, 0.5, &c));
    LNV_CHECK(!lnv_system_prefs_color_from_srgb_f64_(1.01, 0.5, 0.5, &c));
    LNV_CHECK(!lnv_system_prefs_color_from_srgb_f64_(NAN, 0.5, 0.5, &c));
    LNV_CHECK(!lnv_system_prefs_color_from_srgb_f64_(HUGE_VAL, 0.5, 0.5, &c));

    /* 2. Equality helper ignores unknown fields. */
    a = lnv_system_prefs_default();
    b = lnv_system_prefs_default();
    a.high_contrast = true;
    b.high_contrast = false;
    LNV_CHECK(lnv_system_prefs_equal_(&a, &b));
    a.known_mask = LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
    b.known_mask = LNV_SYS_PREF_HIGH_CONTRAST_KNOWN;
    LNV_CHECK(!lnv_system_prefs_equal_(&a, &b));
    a = lnv_system_prefs_default();
    b = lnv_system_prefs_default();
    LNV_CHECK(!a.reduced_transparency);
    a.reduced_transparency = true;
    LNV_CHECK(lnv_system_prefs_equal_(&a, &b));
    a.known_mask = b.known_mask = LNV_SYS_PREF_REDUCED_TRANSPARENCY_KNOWN;
    LNV_CHECK(!lnv_system_prefs_equal_(&a, &b));
    b.reduced_transparency = true;
    LNV_CHECK(lnv_system_prefs_equal_(&a, &b));
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_SYSTEM_PREFS_CHANGED), "SYSTEM_PREFS_CHANGED") == 0);

    /* 3. Host backend without hook: caps_ex.system_prefs == false, untouched on UNSUPPORTED. */
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.system_prefs);
    got = lnv_system_prefs_default();
    got.theme = LNV_THEME_DARK;
    got.high_contrast = true;
    LNV_CHECK_EQ_INT(lnv_platform_system_prefs(p, &got), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(got.theme, LNV_THEME_DARK);
    LNV_CHECK(got.high_contrast);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);

    /* 4. Host backend with hook: caps_ex, truncation, error untouched, dedup emit, re-entrancy. */
    memset(&st, 0, sizeof(st));
    st.value = lnv_system_prefs_default();
    st.value.theme = LNV_THEME_DARK;
    st.value.known_mask = LNV_SYS_PREF_HIGH_CONTRAST_KNOWN |
                          LNV_SYS_PREF_REDUCED_MOTION_KNOWN |
                          LNV_SYS_PREF_ACCENT_COLOR_KNOWN;
    st.value.high_contrast = true;
    st.value.reduced_motion = true;
    st.value.accent_color = lnv_color8(20u, 140u, 230u, 255u);
    st.ret = LNV_OK;

    hs = lnv_platform_host_services_init();
    hs.user = &st;
    hs.get_system_prefs = mock_host_get_system_prefs_;
    pd = lnv_platform_desc_default();
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    st.plat = p;

    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.system_prefs);

    /* Invalid size < sizeof(uint32_t) leaves buffer untouched. */
    memset(buf, 0xA5, sizeof(buf));
    {
        uint32_t bad_sz = 2u;
        memcpy(buf, &bad_sz, sizeof(bad_sz));
        LNV_CHECK_EQ_INT(lnv_platform_system_prefs(p, (LnvSystemPrefs *)buf), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_U64(buf[4], 0xA5u);
    }

    /* Partial size truncation writes only requested bytes and reports written size. */
    memset(buf, 0x5Au, sizeof(buf));
    {
        uint32_t small_sz = (uint32_t)sizeof(uint32_t);
        uint32_t out_sz = 0u;
        memcpy(buf, &small_sz, sizeof(small_sz));
        LNV_CHECK_OK(lnv_platform_system_prefs(p, (LnvSystemPrefs *)buf));
        memcpy(&out_sz, buf, sizeof(out_sz));
        LNV_CHECK_EQ_U64(out_sz, (uint32_t)sizeof(uint32_t));
        LNV_CHECK_EQ_U64(buf[4], 0x5Au);
    }

    /* Full read matches host value. */
    got = lnv_system_prefs_default();
    LNV_CHECK_OK(lnv_platform_system_prefs(p, &got));
    LNV_CHECK_EQ_U64(got.size, (uint32_t)sizeof(LnvSystemPrefs));
    LNV_CHECK_EQ_U64(got.theme, LNV_THEME_DARK);
    LNV_CHECK_EQ_U64(got.known_mask, st.value.known_mask);
    LNV_CHECK(got.high_contrast && got.reduced_motion);
    LNV_CHECK_EQ_U64(got.accent_color.r, 20u);
    LNV_CHECK_EQ_U64(got.accent_color.g, 140u);
    LNV_CHECK_EQ_U64(got.accent_color.b, 230u);
    LNV_CHECK_EQ_U64(got.accent_color.a, 255u);

    /* Backend error leaves caller struct untouched. */
    st.ret = LNV_ERR_IO;
    got.theme = LNV_THEME_LIGHT;
    LNV_CHECK_EQ_INT(lnv_platform_system_prefs(p, &got), LNV_ERR_IO);
    LNV_CHECK_EQ_U64(got.theme, LNV_THEME_LIGHT);
    st.ret = LNV_OK;

    /* Deduped change emitter: baseline does not emit; identical does not emit; change emits once. */
    last = lnv_system_prefs_default();
    lnv_system_prefs_emit_if_changed_(p, &last, &has_last, &st.value);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));
    lnv_system_prefs_emit_if_changed_(p, &last, &has_last, &st.value);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));
    st.value.reduced_motion = false;
    lnv_system_prefs_emit_if_changed_(p, &last, &has_last, &st.value);
    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_SYSTEM_PREFS_CHANGED);
    LNV_CHECK_EQ_U64(ev.window_id, 0u);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* Re-entrancy inside host callback: nested query and destroy are blocked. */
    st.try_reenter_query = true;
    st.try_reenter_destroy = true;
    st.reenter_query_rc = LNV_OK;
    got = lnv_system_prefs_default();
    LNV_CHECK_OK(lnv_platform_system_prefs(p, &got));
    LNV_CHECK_EQ_INT(st.reenter_query_rc, LNV_ERR_PRECONDITION);
    st.try_reenter_query = false;
    st.try_reenter_destroy = false;

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct MockTrayState_ {
    LnvResult next_rc;
    uint32_t create_calls;
    uint32_t destroy_calls;
    uint32_t set_icon_calls;
    uint32_t set_tooltip_calls;
    uint32_t set_menu_calls;
    uint32_t last_menu_count;
    char last_tooltip[260];
} MockTrayState_;

static MockTrayState_ g_mock_tray_;

static LnvResult mock_tray_create_(LnvPlatform *p, LnvPlatformTray *tray,
                                   const LnvPlatformIcon *icon, const char *tooltip)
{
    LNV_UNUSED(p);
    LNV_UNUSED(icon);
    g_mock_tray_.create_calls++;
    if (g_mock_tray_.next_rc != LNV_OK) return g_mock_tray_.next_rc;
    tray->backend = (void *)(uintptr_t)0x1234u;
    if (tooltip != NULL) {
        size_t n = strlen(tooltip);
        if (n >= sizeof(g_mock_tray_.last_tooltip)) n = sizeof(g_mock_tray_.last_tooltip) - 1u;
        memcpy(g_mock_tray_.last_tooltip, tooltip, n);
        g_mock_tray_.last_tooltip[n] = '\0';
    } else {
        g_mock_tray_.last_tooltip[0] = '\0';
    }
    return LNV_OK;
}

static void mock_tray_destroy_(LnvPlatform *p, LnvPlatformTray *tray)
{
    LNV_UNUSED(p);
    LNV_UNUSED(tray);
    g_mock_tray_.destroy_calls++;
}

static LnvResult mock_tray_set_icon_(LnvPlatform *p, LnvPlatformTray *tray, const LnvPlatformIcon *icon)
{
    LNV_UNUSED(p);
    LNV_UNUSED(tray);
    LNV_UNUSED(icon);
    g_mock_tray_.set_icon_calls++;
    return g_mock_tray_.next_rc;
}

static LnvResult mock_tray_set_tooltip_(LnvPlatform *p, LnvPlatformTray *tray, const char *tooltip)
{
    LNV_UNUSED(p);
    LNV_UNUSED(tray);
    g_mock_tray_.set_tooltip_calls++;
    if (g_mock_tray_.next_rc != LNV_OK) return g_mock_tray_.next_rc;
    if (tooltip != NULL) {
        size_t n = strlen(tooltip);
        if (n >= sizeof(g_mock_tray_.last_tooltip)) n = sizeof(g_mock_tray_.last_tooltip) - 1u;
        memcpy(g_mock_tray_.last_tooltip, tooltip, n);
        g_mock_tray_.last_tooltip[n] = '\0';
    } else {
        g_mock_tray_.last_tooltip[0] = '\0';
    }
    return LNV_OK;
}

static LnvResult mock_tray_set_menu_(LnvPlatform *p, LnvPlatformTray *tray,
                                     const LnvTrayMenuMirror_ *new_menu,
                                     const LnvTrayMenuMirror_ *old_menu)
{
    LNV_UNUSED(p);
    LNV_UNUSED(tray);
    LNV_UNUSED(old_menu);
    g_mock_tray_.set_menu_calls++;
    if (g_mock_tray_.next_rc != LNV_OK) return g_mock_tray_.next_rc;
    g_mock_tray_.last_menu_count = new_menu != NULL ? new_menu->node_count : 0u;
    return LNV_OK;
}

static void test_host_tray_validation_atomic_and_lifecycle(void)
{
    HostFx f;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvTrayDesc td = lnv_tray_desc_default();
    LnvPlatformTray *tray = NULL;
    LnvPlatformTray *tray2 = NULL;
    const LnvPlatformBackendIface *orig_be;
    LnvPlatformBackendIface mock_be;
    uint8_t px[4 * 2 * 2];
    LnvPlatformIcon icon;
    char big_tip[LNV_TRAY_MAX_TOOLTIP_BYTES + 8u];
    LnvTrayMenuItem deep[LNV_TRAY_MAX_DEPTH + 1u];
    LnvTrayMenuItem many[LNV_TRAY_MAX_ITEMS + 1u];
    LnvTrayMenuItem dup_child[1];
    LnvTrayMenuItem root[3];
    LnvEvent ev;
    uint32_t i, tid;
    char tip_buf[32];

    /* 1. Default host backend: caps_ex.tray == false, create returns UNSUPPORTED. */
    LNV_REQUIRE(hfx_init(&f, true));
    LNV_CHECK_OK(lnv_platform_caps_ex(f.p, &cx));
    LNV_CHECK(!cx.tray);
    LNV_CHECK_EQ_INT(lnv_platform_tray_create(f.p, &td, &tray), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(tray == NULL);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_TRAY_ACTIVATED), "TRAY_ACTIVATED") == 0);

    /* 2. Install mock backend hooks to test full validation, atomicity, and lifecycle. */
    memset(&g_mock_tray_, 0, sizeof(g_mock_tray_));
    orig_be = f.p->be;
    mock_be = *orig_be;
    mock_be.tray_create = mock_tray_create_;
    mock_be.tray_destroy = mock_tray_destroy_;
    mock_be.tray_set_icon = mock_tray_set_icon_;
    mock_be.tray_set_tooltip = mock_tray_set_tooltip_;
    mock_be.tray_set_menu = mock_tray_set_menu_;
    f.p->be = &mock_be;

    /* Invalid icon & tooltip validation before backend call. */
    memset(px, 0x7F, sizeof(px));
    icon.width = 0u;
    icon.height = 2u;
    icon.rgba8 = px;
    td.icon = &icon;
    LNV_CHECK_EQ_INT(lnv_platform_tray_create(f.p, &td, &tray), LNV_ERR_INVALID_ARGUMENT);
    icon.width = LNV_TRAY_MAX_ICON_DIM + 1u;
    LNV_CHECK_EQ_INT(lnv_platform_tray_create(f.p, &td, &tray), LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_U64(g_mock_tray_.create_calls, 0u);

    memset(big_tip, 'x', sizeof(big_tip));
    big_tip[sizeof(big_tip) - 1u] = '\0';
    td.icon = NULL;
    td.tooltip_utf8 = big_tip;
    LNV_CHECK_EQ_INT(lnv_platform_tray_create(f.p, &td, &tray), LNV_ERR_LIMIT_EXCEEDED);
    td.tooltip_utf8 = "bad\nline";
    LNV_CHECK_EQ_INT(lnv_platform_tray_create(f.p, &td, &tray), LNV_ERR_INVALID_ARGUMENT);

    /* Valid creation with deep copy of tooltip and icon. */
    strcpy(tip_buf, "Tray Tip");
    icon.width = 2u;
    icon.height = 2u;
    icon.rgba8 = px;
    td.icon = &icon;
    td.tooltip_utf8 = tip_buf;
    LNV_CHECK_OK(lnv_platform_tray_create(f.p, &td, &tray));
    LNV_REQUIRE(tray != NULL);
    tid = lnv_platform_tray_id(tray);
    LNV_CHECK(tid != 0u);
    strcpy(tip_buf, "MUTATED");
    px[0] = 0xFFu;
    LNV_CHECK(strcmp(tray->tooltip, "Tray Tip") == 0);
    LNV_CHECK_EQ_U64(tray->icon_rgba8[0], 0x7Fu);

    /* Atomic icon & tooltip failure preserves previous mirror values. */
    g_mock_tray_.next_rc = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_tooltip(tray, "New Tip"), LNV_ERR_IO);
    LNV_CHECK(strcmp(tray->tooltip, "Tray Tip") == 0);
    px[0] = 0x11u;
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_icon(tray, &icon), LNV_ERR_IO);
    LNV_CHECK_EQ_U64(tray->icon_rgba8[0], 0x7Fu);
    g_mock_tray_.next_rc = LNV_OK;
    LNV_CHECK_OK(lnv_platform_tray_set_tooltip(tray, NULL));
    LNV_CHECK(tray->tooltip == NULL);
    /* 41#19: oversized tooltip returns LNV_ERR_LIMIT_EXCEEDED. */
    {
        char long_tip[LNV_TRAY_MAX_TOOLTIP_BYTES + 2u];
        memset(long_tip, 'a', LNV_TRAY_MAX_TOOLTIP_BYTES + 1u);
        long_tip[LNV_TRAY_MAX_TOOLTIP_BYTES + 1u] = '\0';
        LNV_CHECK_EQ_INT(lnv_platform_tray_set_tooltip(tray, long_tip), LNV_ERR_LIMIT_EXCEEDED);
    }
    LNV_CHECK_OK(lnv_platform_tray_set_icon(tray, NULL));
    LNV_CHECK(tray->icon_rgba8 == NULL);

    /* Menu validation: duplicate ID across submenu, separator label, non-submenu children. */
    memset(dup_child, 0, sizeof(dup_child));
    dup_child[0].item_id = 10u;
    dup_child[0].kind = LNV_TRAY_ITEM_BUTTON;
    dup_child[0].label_utf8 = "Dup";
    dup_child[0].enabled = true;
    memset(root, 0, sizeof(root));
    root[0].item_id = 10u;
    root[0].kind = LNV_TRAY_ITEM_BUTTON;
    root[0].label_utf8 = "Open";
    root[0].enabled = true;
    root[1].kind = LNV_TRAY_ITEM_SEPARATOR;
    root[2].item_id = 20u;
    root[2].kind = LNV_TRAY_ITEM_SUBMENU;
    root[2].label_utf8 = "More";
    root[2].enabled = true;
    root[2].submenu_items = dup_child;
    root[2].submenu_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_menu(tray, root, 3u), LNV_ERR_INVALID_ARGUMENT);

    dup_child[0].item_id = 30u;
    root[1].label_utf8 = "illegal";
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_menu(tray, root, 3u), LNV_ERR_INVALID_ARGUMENT);
    root[1].label_utf8 = NULL;
    root[0].submenu_items = dup_child;
    root[0].submenu_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_menu(tray, root, 3u), LNV_ERR_INVALID_ARGUMENT);
    root[0].submenu_items = NULL;
    root[0].submenu_count = 0u;

    /* Valid nested menu commits cleanly (4 nodes total). */
    LNV_CHECK_OK(lnv_platform_tray_set_menu(tray, root, 3u));
    LNV_CHECK_EQ_U64(g_mock_tray_.last_menu_count, 4u);
    LNV_REQUIRE(tray->menu != NULL);

    /* Backend failure on set_menu keeps previous mirror intact. */
    g_mock_tray_.next_rc = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_menu(tray, NULL, 0u), LNV_ERR_IO);
    LNV_REQUIRE(tray->menu != NULL);
    LNV_CHECK_EQ_U64(tray->menu->node_count, 4u);
    g_mock_tray_.next_rc = LNV_OK;

    /* Depth limit: 8 levels allowed, 9 levels rejected. */
    memset(deep, 0, sizeof(deep));
    for (i = 0u; i <= LNV_TRAY_MAX_DEPTH; ++i) {
        deep[i].item_id = 100u + i;
        deep[i].label_utf8 = "L";
        deep[i].enabled = true;
        if (i + 1u < LNV_TRAY_MAX_DEPTH) {
            deep[i].kind = LNV_TRAY_ITEM_SUBMENU;
            deep[i].submenu_items = &deep[i + 1u];
            deep[i].submenu_count = 1u;
        } else {
            deep[i].kind = LNV_TRAY_ITEM_BUTTON;
        }
    }
    LNV_CHECK_OK(lnv_platform_tray_set_menu(tray, &deep[0], 1u));
    deep[LNV_TRAY_MAX_DEPTH - 1u].kind = LNV_TRAY_ITEM_SUBMENU;
    deep[LNV_TRAY_MAX_DEPTH - 1u].submenu_items = &deep[LNV_TRAY_MAX_DEPTH];
    deep[LNV_TRAY_MAX_DEPTH - 1u].submenu_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_menu(tray, &deep[0], 1u), LNV_ERR_LIMIT_EXCEEDED);

    /* Item count limit: 256 allowed, 257 rejected. */
    memset(many, 0, sizeof(many));
    for (i = 0u; i <= LNV_TRAY_MAX_ITEMS; ++i) {
        many[i].item_id = 1000u + i;
        many[i].kind = LNV_TRAY_ITEM_BUTTON;
        many[i].label_utf8 = "Item";
        many[i].enabled = true;
    }
    LNV_CHECK_OK(lnv_platform_tray_set_menu(tray, many, LNV_TRAY_MAX_ITEMS));
    LNV_CHECK_EQ_INT(lnv_platform_tray_set_menu(tray, many, LNV_TRAY_MAX_ITEMS + 1u), LNV_ERR_LIMIT_EXCEEDED);

    /* Destroying tray drops queued LNV_EVENT_TRAY_ACTIVATED events for that tray_id only. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TRAY_ACTIVATED;
    ev.u.tray.tray_id = tid;
    ev.u.tray.item_id = 10u;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
    ev.u.tray.tray_id = tid + 99u;
    ev.u.tray.item_id = 20u;
    LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
    lnv_platform_tray_destroy(tray);
    LNV_CHECK_EQ_U64(g_mock_tray_.destroy_calls, 1u);
    LNV_REQUIRE(lnv_platform_poll_event(f.p, &ev));
    LNV_CHECK_EQ_U64(ev.u.tray.tray_id, tid + 99u);
    LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));

    /* Surviving tray is destroyed and logged as leak in lnv_platform_destroy. */
    td = lnv_tray_desc_default();
    LNV_CHECK_OK(lnv_platform_tray_create(f.p, &td, &tray2));
    f.log.all[0] = '\0';
    lnv_platform_destroy(f.p);
    LNV_CHECK(strstr(f.log.all, "leak: tray ") != NULL);
    LNV_CHECK_EQ_U64(g_mock_tray_.destroy_calls, 2u);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f.ctx), 0u);
    lnv_context_destroy(f.ctx);
}

typedef struct MockDragState_ {
    uint32_t start_calls;
    uint32_t cancel_calls;
    uint64_t last_drag_id;
    uint32_t last_window_id;
    uint64_t canceled_drag_id;
    char captured_text[64];
    char captured_path[64];
} MockDragState_;

static MockDragState_ g_mock_drag_;

static LnvResult mock_host_start_drag_(void *user, uint32_t window_id, const LnvDragDesc *desc, uint64_t drag_id)
{
    LNV_UNUSED(user);
    g_mock_drag_.start_calls++;
    g_mock_drag_.last_window_id = window_id;
    g_mock_drag_.last_drag_id = drag_id;
    if (desc->text_utf8 != NULL) {
        size_t n = strlen(desc->text_utf8);
        if (n >= sizeof(g_mock_drag_.captured_text)) n = sizeof(g_mock_drag_.captured_text) - 1u;
        memcpy(g_mock_drag_.captured_text, desc->text_utf8, n);
        g_mock_drag_.captured_text[n] = '\0';
    }
    if (desc->file_count > 0u && desc->file_paths_utf8[0] != NULL) {
        size_t n = strlen(desc->file_paths_utf8[0]);
        if (n >= sizeof(g_mock_drag_.captured_path)) n = sizeof(g_mock_drag_.captured_path) - 1u;
        memcpy(g_mock_drag_.captured_path, desc->file_paths_utf8[0], n);
        g_mock_drag_.captured_path[n] = '\0';
    }
    return LNV_OK;
}

static LnvResult mock_host_cancel_drag_(void *user, uint64_t drag_id)
{
    LNV_UNUSED(user);
    g_mock_drag_.cancel_calls++;
    g_mock_drag_.canceled_drag_id = drag_id;
    return LNV_OK;
}

static LnvResult mock_drag_provide_(void *user, const char *type, LnvStrBuf *out)
{
    LNV_UNUSED(type);
    ++*(uint32_t *)user;
    return lnv_strbuf_append(out, lnv_str_from_cstr("x"));
}

static void mock_drag_release_(void *user) { *(uint32_t *)user += 100u; }

static void test_host_outgoing_dnd_validation_lifecycle_and_cancel(void)
{
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs;
    LnvPlatform *p = NULL;
    LnvPlatformWindowDesc wd;
    LnvPlatformWindow *w = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvDragDesc dd = lnv_drag_desc_default();
    uint64_t did = 0ull, did2 = 0ull;
    char text_buf[32];
    char path_buf[32];
    const char *paths[1];
    const char *rel_paths[1] = {"relative/file.txt"};
    const char *ctrl_paths[1] = {"/tmp/bad\nname"};
    const uint8_t bad_utf8[2] = {0xFFu, 0xFEu};
    const uint8_t raw_ok[3] = {1u, 0u, 2u};
    LnvClipboardItem dup_mimes[2];
    LnvClipboardItem bad_mimes[1];
    LnvEvent ev;
    LnvAllocStats ast;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;

    /* 1. Default host without hooks reports outgoing_dnd == false and UNSUPPORTED. */
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd = lnv_platform_window_desc_default();
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)1u;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.outgoing_dnd);
    dd.text_utf8 = "hello";
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(did, 0ull);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_DRAG_OUT_COMPLETE), "DRAG_OUT_COMPLETE") == 0);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);

    /* 2. Host with start_drag / cancel_drag hooks. */
    memset(&g_mock_drag_, 0, sizeof(g_mock_drag_));
    hs = lnv_platform_host_services_init();
    hs.start_drag = mock_host_start_drag_;
    hs.cancel_drag = mock_host_cancel_drag_;
    pd = lnv_platform_desc_default();
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.outgoing_dnd);

    /* Validation checks. */
    dd = lnv_drag_desc_default();
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_INVALID_ARGUMENT);
    dd.text_utf8 = "ok";
    dd.allowed_actions = 0u;
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_INVALID_ARGUMENT);
    dd.allowed_actions = LNV_DRAG_ACTION_COPY;
    dd.text_utf8 = NULL;
    dd.file_paths_utf8 = rel_paths;
    dd.file_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_INVALID_ARGUMENT);
    dd.file_paths_utf8 = ctrl_paths;
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_INVALID_ARGUMENT);
    dd.file_paths_utf8 = NULL;
    dd.file_count = 0u;
    dup_mimes[0].mime_type = "application/x-test";
    dup_mimes[0].data = raw_ok;
    dup_mimes[0].size = sizeof(raw_ok);
    dup_mimes[1].mime_type = "APPLICATION/X-TEST";
    dup_mimes[1].data = raw_ok;
    dup_mimes[1].size = sizeof(raw_ok);
    dd.mime_items = dup_mimes;
    dd.mime_count = 2u;
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_INVALID_ARGUMENT);
    bad_mimes[0].mime_type = "text/plain;charset=utf-8";
    bad_mimes[0].data = bad_utf8;
    bad_mimes[0].size = sizeof(bad_utf8);
    dd.mime_items = bad_mimes;
    dd.mime_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_INVALID_DATA);
    /* A host is not asked for content later, and cannot tell whose drag it is (RFC-0040 §6.2). */
    {
        static const char *const types[] = {"text/plain"};
        LnvDataOffer offer = lnv_data_offer_default();
        uint32_t calls = 0u;
        offer.types = types;
        offer.type_count = 1u;
        offer.provide = mock_drag_provide_;
        offer.release = mock_drag_release_;
        offer.user = &calls;
        dd = lnv_drag_desc_default();
        LNV_CHECK(dd.offer == NULL && dd.session == NULL);
        dd.offer = &offer;
        LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_NOT_IMPLEMENTED);
        dd.offer = NULL;
        dd.text_utf8 = "text";
        dd.session = &calls;
        LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_NOT_IMPLEMENTED);
        LNV_CHECK_EQ_U64(did, 0ull);
        LNV_CHECK_EQ_U64(calls, 0u);
    }
    LNV_CHECK_EQ_U64(g_mock_drag_.start_calls, 0u);

    /* Valid async drag with eager deep copy + busy check. */
    strcpy(text_buf, "Drag Text");
    strcpy(path_buf, "C:\\tmp\\a.txt");
    paths[0] = path_buf;
    dd = lnv_drag_desc_default();
    dd.text_utf8 = text_buf;
    dd.file_paths_utf8 = paths;
    dd.file_count = 1u;
    LNV_CHECK_OK(lnv_platform_start_drag(p, w, &dd, &did));
    LNV_CHECK(did != 0ull);
    strcpy(text_buf, "MUTATED");
    strcpy(path_buf, "Z:\\bad");
    LNV_CHECK(strcmp(g_mock_drag_.captured_text, "Drag Text") == 0);
    LNV_CHECK(strcmp(g_mock_drag_.captured_path, "C:\\tmp\\a.txt") == 0);
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did2), LNV_ERR_BUSY);

    /* DRAG_OUT_COMPLETE rejects non-zero window_id. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_DRAG_OUT_COMPLETE;
    ev.window_id = lnv_platform_window_id(w);
    ev.u.drag_out.drag_id = did;
    LNV_CHECK_EQ_INT(lnv_platform_push_event(p, &ev), LNV_ERR_INVALID_ARGUMENT);

    /* Source window destroy requests cancel AND does NOT drop DRAG_OUT_COMPLETE (window_id == 0). */
    lnv_platform_window_destroy(w);
    LNV_CHECK_EQ_U64(g_mock_drag_.cancel_calls, 1u);
    LNV_CHECK_EQ_U64(g_mock_drag_.canceled_drag_id, did);
    ev.window_id = 0u;
    ev.u.drag_out.action = LNV_DRAG_ACTION_COPY;
    ev.u.drag_out.result = LNV_OK;
    ev.u.drag_out.accepted = true;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    /* Duplicate completion for same drag_id is silently dropped. */
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_DRAG_OUT_COMPLETE);
    LNV_CHECK_EQ_U64(ev.window_id, 0u);
    LNV_CHECK_EQ_U64(ev.u.drag_out.drag_id, did);
    LNV_CHECK(ev.u.drag_out.accepted);
    /* 41#6: duplicate completion pushed AFTER active_drag_id was cleared must also be dropped. */
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* Destroy while async drag active frees payload without emitting completion. */
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    dd = lnv_drag_desc_default();
    dd.text_utf8 = "shutdown-drag";
    LNV_CHECK_OK(lnv_platform_start_drag(p, w, &dd, &did2));
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

/* [KI-380] No memory at any step of the copy that a drag takes of its data: the drag does not start, and nothing is lost. */
static void test_host_outgoing_dnd_without_memory(void)
{
    static const char *const paths[3] = {"/tmp/a.txt", "/tmp/b.txt", "/tmp/c.txt"};
    static const uint8_t raw[3] = {1u, 0u, 2u};
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvDragDesc dd = lnv_drag_desc_default();
    LnvClipboardItem mimes[2];
    LnvAllocStats before, after;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;
    uint64_t did = 0ull;
    int n;

    LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, lnv_default_allocator()));
    cd.allocator = &tr.iface;
    memset(&g_mock_drag_, 0, sizeof(g_mock_drag_));
    hs.start_drag = mock_host_start_drag_;
    hs.cancel_drag = mock_host_cancel_drag_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)1u;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);

    mimes[0].mime_type = "application/x-a";
    mimes[0].data = raw;
    mimes[0].size = sizeof(raw);
    mimes[1] = mimes[0];
    mimes[1].mime_type = "application/x-b";
    dd.text_utf8 = "text";
    dd.file_paths_utf8 = paths;
    dd.file_count = 3u;
    dd.mime_items = mimes;
    dd.mime_count = 2u;

    lnv_tracking_allocator_stats(&tr, &before);
    for (n = 0; n < 64 && r == LNV_ERR_OUT_OF_MEMORY; ++n) {
        lnv_tracking_allocator_fail_after(&tr, n);
        r = lnv_platform_start_drag(p, w, &dd, &did);
        lnv_tracking_allocator_fail_after(&tr, -1);
        if (r == LNV_OK) break;
        LNV_CHECK_EQ_INT(r, LNV_ERR_OUT_OF_MEMORY);
        LNV_CHECK_EQ_U64(did, 0ull);
        lnv_tracking_allocator_stats(&tr, &after);
        LNV_CHECK_EQ_U64(after.live_bytes, before.live_bytes);
        LNV_CHECK_EQ_U64(g_mock_drag_.start_calls, 0u);
    }
    LNV_CHECK_OK(r);
    LNV_CHECK(n >= 9);   /* the payload, the text, two arrays, three paths, the types, their data */
    LNV_CHECK(did != 0ull);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    LNV_CHECK_EQ_U64(lnv_tracking_allocator_report(&tr, NULL, NULL), 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct ShellRaceCtx_ {
    LnvDragShell_ *shell;
    LnvAtomicU32 stop;
    LnvAtomicU32 ok_reads;
    LnvAtomicU32 null_reads;
    LnvAtomicU32 bad_reads;
} ShellRaceCtx_;

static void shell_race_reader_(void *user)
{
    ShellRaceCtx_ *rc = (ShellRaceCtx_ *)user;
    static const uint8_t expect_raw[4] = {0xAAu, 0x00u, 0xBBu, 0xCCu};
    while (lnv_atomic_load_u32(&rc->stop, LNV_ORDER_ACQUIRE) == 0u) {
        uint8_t *bytes = NULL;
        size_t len = 0u;
        bool got = lnv_drag_shell_copy_format_malloc_(rc->shell, "application/x-race", &bytes, &len);
        if (got) {
            if (len == sizeof(expect_raw) && bytes != NULL && memcmp(bytes, expect_raw, sizeof(expect_raw)) == 0) {
                (void)lnv_atomic_fetch_add_u32(&rc->ok_reads, 1u, LNV_ORDER_RELAXED);
            } else {
                (void)lnv_atomic_fetch_add_u32(&rc->bad_reads, 1u, LNV_ORDER_RELAXED);
            }
            free(bytes);
        } else {
            (void)lnv_atomic_fetch_add_u32(&rc->null_reads, 1u, LNV_ORDER_RELAXED);
        }
        got = lnv_drag_shell_copy_format_malloc_(rc->shell, "text/uri-list", &bytes, &len);
        if (got) {
            const char *want = "file:///tmp/a%20b/%E4%B8%AD%E6%96%87.txt\r\n";
            if (len == strlen(want) && bytes != NULL && memcmp(bytes, want, len) == 0) {
                (void)lnv_atomic_fetch_add_u32(&rc->ok_reads, 1u, LNV_ORDER_RELAXED);
            } else {
                (void)lnv_atomic_fetch_add_u32(&rc->bad_reads, 1u, LNV_ORDER_RELAXED);
            }
            free(bytes);
        } else {
            (void)lnv_atomic_fetch_add_u32(&rc->null_reads, 1u, LNV_ORDER_RELAXED);
        }
    }
}

static void test_host_drag_uri_list_and_shell_concurrency(void)
{
    const char *posix_paths[2] = {"/tmp/a b/\xE4\xB8\xAD\xE6\x96\x87.txt", "/dir/x%y#z?w.bin"};
    const char *win_paths[2] = {"C:\\My Docs\\file name.txt", "\\\\srv\\share\\a b.txt"};
    const char *rel_path[1] = {"rel/path.txt"};
    const char *ctrl_path[1] = {"/tmp/bad\nline"};
    const char *bad_utf8[1] = {"/tmp/\xFF\xFE"};
    const char *want_posix =
        "file:///tmp/a%20b/%E4%B8%AD%E6%96%87.txt\r\n"
        "file:///dir/x%25y%23z%3Fw.bin\r\n";
    const char *want_win =
        "file:///C:/My%20Docs/file%20name.txt\r\n"
        "file://srv/share/a%20b.txt\r\n";
    char buf[256];
    size_t needed = 0u, written = 0u;
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvDragPayload_ *pl;
    LnvDragShell_ *shell;
    ShellRaceCtx_ race;
    LnvThread *threads[4];
    uint32_t i;
    uint32_t wake_out = 0u;
    uint64_t got_id = 0ull;
    LnvDragAction got_act = LNV_DRAG_ACTION_NONE;
    LnvResult got_res = LNV_ERR_IO;
    bool got_acc = false;
    uint8_t *out_b = NULL;
    size_t out_n = 0u;

    /* 1. RFC 2483 text/uri-list encoding & validation. */
    LNV_CHECK_OK(lnv_transfer_encode_uri_list_(posix_paths, 2u, sizeof(buf), NULL, 0u, &needed));
    LNV_CHECK_EQ_U64(needed, strlen(want_posix));
    LNV_CHECK_EQ_INT(lnv_transfer_encode_uri_list_(posix_paths, 2u, needed - 1u, NULL, 0u, &written),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_EQ_INT(lnv_transfer_encode_uri_list_(posix_paths, 2u, sizeof(buf), buf, needed, &written),
                     LNV_ERR_LIMIT_EXCEEDED);
    LNV_CHECK_OK(lnv_transfer_encode_uri_list_(posix_paths, 2u, sizeof(buf), buf, needed + 1u, &written));
    LNV_CHECK_EQ_U64(written, needed);
    LNV_CHECK(strcmp(buf, want_posix) == 0);

    LNV_CHECK_OK(lnv_transfer_encode_uri_list_(win_paths, 2u, sizeof(buf), buf, sizeof(buf), &written));
    LNV_CHECK(strcmp(buf, want_win) == 0);

    LNV_CHECK_EQ_INT(lnv_transfer_encode_uri_list_(rel_path, 1u, sizeof(buf), NULL, 0u, &written),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_transfer_encode_uri_list_(ctrl_path, 1u, sizeof(buf), NULL, 0u, &written),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_transfer_encode_uri_list_(bad_utf8, 1u, sizeof(buf), NULL, 0u, &written),
                     LNV_ERR_INVALID_ARGUMENT);

    /* 2. XDND action selection helper. */
    LNV_CHECK_EQ_U64(lnv_drag_xdnd_choose_action_(LNV_DRAG_ACTION_MOVE | LNV_DRAG_ACTION_LINK,
                                                  LNV_DRAG_ACTION_COPY), LNV_DRAG_ACTION_MOVE);
    LNV_CHECK_EQ_U64(lnv_drag_xdnd_choose_action_(LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_LINK,
                                                  LNV_DRAG_ACTION_LINK), LNV_DRAG_ACTION_LINK);
    LNV_CHECK_EQ_U64(lnv_drag_xdnd_choose_action_(LNV_DRAG_ACTION_LINK, LNV_DRAG_ACTION_MOVE),
                     LNV_DRAG_ACTION_LINK);
    LNV_CHECK_EQ_U64(lnv_drag_xdnd_choose_action_(0u, LNV_DRAG_ACTION_COPY), LNV_DRAG_ACTION_NONE);

    /* 3. Concurrent reader copy-under-lock racing with unbind + payload free. */
    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    pl = (LnvDragPayload_ *)lnv_alloc(&tr.iface, sizeof(LnvDragPayload_), LNV_ALIGNOF(LnvDragPayload_));
    LNV_REQUIRE(pl != NULL);
    memset(pl, 0, sizeof(*pl));
    pl->allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    pl->text_bytes = 6u;
    pl->text_utf8 = (char *)lnv_alloc(&tr.iface, 6u, 1u);
    LNV_REQUIRE(pl->text_utf8 != NULL);
    memcpy(pl->text_utf8, "hello", 6u);
    pl->file_count = 1u;
    pl->file_paths = (char **)lnv_alloc_array(&tr.iface, 1u, sizeof(char *), LNV_ALIGNOF(char *));
    pl->file_path_bytes = (size_t *)lnv_alloc_array(&tr.iface, 1u, sizeof(size_t), LNV_ALIGNOF(size_t));
    LNV_REQUIRE(pl->file_paths != NULL && pl->file_path_bytes != NULL);
    pl->file_path_bytes[0] = strlen(posix_paths[0]) + 1u;
    pl->file_paths[0] = (char *)lnv_alloc(&tr.iface, pl->file_path_bytes[0], 1u);
    LNV_REQUIRE(pl->file_paths[0] != NULL);
    memcpy(pl->file_paths[0], posix_paths[0], pl->file_path_bytes[0]);
    pl->mime_count = 1u;
    pl->mimes = (LnvDragMimeItem_ *)lnv_alloc_array(&tr.iface, 1u,
                                                    sizeof(LnvDragMimeItem_), LNV_ALIGNOF(LnvDragMimeItem_));
    LNV_REQUIRE(pl->mimes != NULL);
    memset(pl->mimes, 0, sizeof(LnvDragMimeItem_));
    strcpy(pl->mimes[0].canon_mime, "application/x-race");
    pl->mimes[0].size = 4u;
    pl->mimes[0].data = (uint8_t *)lnv_alloc(&tr.iface, 4u, 1u);
    LNV_REQUIRE(pl->mimes[0].data != NULL);
    pl->mimes[0].data[0] = 0xAAu;
    pl->mimes[0].data[1] = 0x00u;
    pl->mimes[0].data[2] = 0xBBu;
    pl->mimes[0].data[3] = 0xCCu;

    shell = lnv_drag_shell_create_(42ull, pl, 777u);
    LNV_REQUIRE(shell != NULL);
    memset(&race, 0, sizeof(race));
    race.shell = shell;
    lnv_atomic_store_u32(&race.stop, 0u, LNV_ORDER_RELAXED);
    for (i = 0u; i < 4u; ++i) {
        LNV_REQUIRE(lnv_thread_create(NULL, shell_race_reader_, &race, "drag_reader", &threads[i]) == LNV_OK);
    }
    lnv_sleep_ns(10 * LNV_NS_PER_MS);
    lnv_drag_shell_unbind_(shell);
    lnv_drag_payload_free_(&tr.iface, pl);
    lnv_sleep_ns(5 * LNV_NS_PER_MS);
    lnv_atomic_store_u32(&race.stop, 1u, LNV_ORDER_RELEASE);
    for (i = 0u; i < 4u; ++i) lnv_thread_join(threads[i]);

    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&race.bad_reads, LNV_ORDER_RELAXED), 0u);
    LNV_CHECK(lnv_atomic_load_u32(&race.ok_reads, LNV_ORDER_RELAXED) > 0u);
    LNV_CHECK(lnv_atomic_load_u32(&race.null_reads, LNV_ORDER_RELAXED) > 0u);
    LNV_CHECK(!lnv_drag_shell_copy_format_malloc_(shell, "UTF8_STRING", &out_b, &out_n));

    /* 4. Single-delivery pending completion slot (first writer wins). */
    LNV_CHECK(lnv_drag_shell_set_pending_complete_(shell, LNV_DRAG_ACTION_COPY, LNV_OK, true, &wake_out));
    LNV_CHECK_EQ_U64(wake_out, 0u); /* cleared by unbind */
    LNV_CHECK(!lnv_drag_shell_set_pending_complete_(shell, LNV_DRAG_ACTION_NONE, LNV_ERR_IO, false, &wake_out));
    LNV_CHECK(lnv_drag_shell_take_pending_complete_(shell, &got_id, &got_act, &got_res, &got_acc));
    LNV_CHECK_EQ_U64(got_id, 42ull);
    LNV_CHECK_EQ_U64(got_act, LNV_DRAG_ACTION_COPY);
    LNV_CHECK_EQ_INT(got_res, LNV_OK);
    LNV_CHECK(got_acc);
    LNV_CHECK(!lnv_drag_shell_take_pending_complete_(shell, &got_id, &got_act, &got_res, &got_acc));

    lnv_drag_shell_release_(shell);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

static LnvResult mock_host_fail_start_drag_(void *user, uint32_t window_id, const LnvDragDesc *desc, uint64_t drag_id)
{
    LNV_UNUSED(user); LNV_UNUSED(window_id); LNV_UNUSED(desc); LNV_UNUSED(drag_id);
    return LNV_ERR_PRECONDITION;
}

static LnvDragOutEventData settled(const LnvDragPayload_ *pl, LnvDragAction action, bool accepted)
{
    LnvDragOutEventData e;
    memset(&e, 0, sizeof(e));
    e.drag_id = 7u;
    e.action = action;
    e.accepted = accepted;
    e.remove_source = true;            /* whatever it was */
    lnv_platform_drag_settle_(pl, &e);
    LNV_CHECK_EQ_U64(e.drag_id, 7u);
    return e;
}

/* Who deletes the original after a drag on macOS: in doubt nobody. */
static void test_host_drag_who_deletes(void)
{
    static const char *const canon[] = {"text/plain", "text/uri-list"};
    LnvDragPayload_ pl;
    LnvDragMimeItem_ mimes[2];
    struct LnvClipOffer_ offer;
    LnvDragOutEventData e;
    memset(&pl, 0, sizeof(pl));
    memset(mimes, 0, sizeof(mimes));
    memset(&offer, 0, sizeof(offer));
    pl.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_MOVE;
    LNV_CHECK(settled(&pl, LNV_DRAG_ACTION_MOVE, true).remove_source);
    LNV_CHECK(!settled(&pl, LNV_DRAG_ACTION_COPY, true).remove_source);
    LNV_CHECK(!settled(&pl, LNV_DRAG_ACTION_MOVE, false).remove_source);
    LNV_CHECK(!settled(NULL, LNV_DRAG_ACTION_MOVE, true).remove_source);   /* nobody knows what it was: that may have been files */

    /* Files in any of the three places. */
    pl.file_count = 1u;
    LNV_CHECK(!settled(&pl, LNV_DRAG_ACTION_MOVE, true).remove_source);
    pl.file_count = 0u;
    pl.mimes = mimes;
    pl.mime_count = 2u;
    (void)snprintf(mimes[0].canon_mime, sizeof(mimes[0].canon_mime), "%s", "text/plain");
    (void)snprintf(mimes[1].canon_mime, sizeof(mimes[1].canon_mime), "%s", "text/html");
    LNV_CHECK(settled(&pl, LNV_DRAG_ACTION_MOVE, true).remove_source);
    (void)snprintf(mimes[1].canon_mime, sizeof(mimes[1].canon_mime), "%s", "text/uri-list");
    LNV_CHECK(!settled(&pl, LNV_DRAG_ACTION_MOVE, true).remove_source);
    pl.mime_count = 0u;
    pl.offer = &offer;
    offer.canon = canon;
    offer.offer.type_count = 1u;
    LNV_CHECK(settled(&pl, LNV_DRAG_ACTION_MOVE, true).remove_source);
    offer.offer.type_count = 2u;
    LNV_CHECK(!settled(&pl, LNV_DRAG_ACTION_MOVE, true).remove_source);
    pl.offer = NULL;

    /* Our own window has moved what others may only copy or link: it has told the source itself. */
    pl.allowed_actions = LNV_DRAG_ACTION_COPY | LNV_DRAG_ACTION_LINK;
    e = settled(&pl, LNV_DRAG_ACTION_MOVE, true);
    LNV_CHECK(e.accepted && e.action == LNV_DRAG_ACTION_COPY && !e.remove_source);
    pl.allowed_actions = LNV_DRAG_ACTION_LINK;
    e = settled(&pl, LNV_DRAG_ACTION_MOVE, true);
    LNV_CHECK(e.accepted && e.action == LNV_DRAG_ACTION_LINK && !e.remove_source);
}

static void test_host_drag_pointer_cancel_and_suppress_release(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs;
    LnvPlatform *p = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvDragDesc dd = lnv_drag_desc_default();
    LnvEvent ev;
    uint64_t did = 0ull;
    uint32_t wid;

    lnv_tracking_allocator_init(&tr, lnv_default_allocator());
    cd.allocator = &tr.iface;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 1. Failed start_drag must NOT emit POINTER_CANCEL or suppress POINTER_UP. */
    hs = lnv_platform_host_services_init();
    hs.start_drag = mock_host_fail_start_drag_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)1u;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    wid = lnv_platform_window_id(w);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.window_id = wid;
    ev.u.pointer.pointer_id = 7ull;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.x = 42.0f;
    ev.u.pointer.y = 24.0f;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(lnv_platform_poll_event(p, &ev) && ev.type == LNV_EVENT_POINTER_DOWN);

    dd.text_utf8 = "fail";
    LNV_CHECK_EQ_INT(lnv_platform_start_drag(p, w, &dd, &did), LNV_ERR_PRECONDITION);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.window_id = wid;
    ev.u.pointer.pointer_id = 7ull;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(lnv_platform_poll_event(p, &ev) && ev.type == LNV_EVENT_POINTER_UP);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);

    /* 2. Successful start_drag emits POINTER_CANCEL, drops ALL stale POINTER_UPs until next POINTER_DOWN. */
    memset(&g_mock_drag_, 0, sizeof(g_mock_drag_));
    hs = lnv_platform_host_services_init();
    hs.start_drag = mock_host_start_drag_;
    hs.cancel_drag = mock_host_cancel_drag_;
    pd = lnv_platform_desc_default();
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    wid = lnv_platform_window_id(w);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.window_id = wid;
    ev.u.pointer.pointer_id = 7ull;
    ev.u.pointer.pointer_type = LNV_POINTER_MOUSE;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    ev.u.pointer.x = 55.0f;
    ev.u.pointer.y = 33.0f;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(lnv_platform_poll_event(p, &ev) && ev.type == LNV_EVENT_POINTER_DOWN);

    dd.text_utf8 = "ok";
    LNV_CHECK_OK(lnv_platform_start_drag(p, w, &dd, &did));
    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_INT(ev.type, LNV_EVENT_POINTER_CANCEL);
    LNV_CHECK_EQ_U64(ev.window_id, wid);
    LNV_CHECK_EQ_U64(ev.u.pointer.pointer_id, 7ull);
    LNV_CHECK_EQ_U64(ev.u.pointer.button, LNV_BUTTON_LEFT);
    LNV_CHECK(ev.u.pointer.x == 55.0f);
    LNV_CHECK(ev.u.pointer.y == 33.0f);

    /* First and second stale LEFT releases (SDL + OS synthesis) are both dropped. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.window_id = wid;
    ev.u.pointer.pointer_id = 7ull;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* Next real LEFT press clears suppression so its release arrives normally. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.window_id = wid;
    ev.u.pointer.pointer_id = 7ull;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.buttons = LNV_BUTTON_MASK(LNV_BUTTON_LEFT);
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    ev.u.pointer.buttons = 0u;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(lnv_platform_poll_event(p, &ev) && ev.type == LNV_EVENT_POINTER_DOWN);
    LNV_CHECK(lnv_platform_poll_event(p, &ev) && ev.type == LNV_EVENT_POINTER_UP);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct MockAppMenuState_ {
    uint64_t set_calls;
    uint64_t last_epoch;
    uint32_t last_count;
    bool last_was_reset;
    LnvResult fail_next;
    uint64_t state_calls;
    uint32_t last_state_id;
    bool last_state_enabled;
    bool last_state_checked;
    LnvResult fail_state;
} MockAppMenuState_;

static MockAppMenuState_ g_mock_app_menu_;

static LnvResult mock_set_app_menu_(void *user, const LnvAppMenuItem *top_menus, uint32_t count, uint64_t menu_epoch)
{
    LNV_UNUSED(user);
    if (g_mock_app_menu_.fail_next != LNV_OK) {
        LnvResult r = g_mock_app_menu_.fail_next;
        g_mock_app_menu_.fail_next = LNV_OK;
        return r;
    }
    g_mock_app_menu_.set_calls++;
    g_mock_app_menu_.last_epoch = menu_epoch;
    g_mock_app_menu_.last_count = count;
    g_mock_app_menu_.last_was_reset = (top_menus == NULL && count == 0u);
    return LNV_OK;
}

static LnvResult mock_set_app_menu_state_(void *user, uint32_t item_id, bool enabled, bool checked)
{
    LNV_UNUSED(user);
    if (g_mock_app_menu_.fail_state != LNV_OK) {
        LnvResult r = g_mock_app_menu_.fail_state;
        g_mock_app_menu_.fail_state = LNV_OK;
        return r;
    }
    g_mock_app_menu_.state_calls++;
    g_mock_app_menu_.last_state_id = item_id;
    g_mock_app_menu_.last_state_enabled = enabled;
    g_mock_app_menu_.last_state_checked = checked;
    return LNV_OK;
}

static void test_host_app_menu_validation_epoch_and_state(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs = lnv_platform_host_services_init();
    LnvPlatform *p = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvAppMenuItem items[2];
    LnvAppMenuItem top[33];
    LnvAppMenuItem deep[LNV_APP_MENU_MAX_DEPTH + 1u];
    LnvAppMenuItem sep;
    LnvAppMenuItem bad_children[2];
    LnvEvent ev;
    uint64_t ep = 999u, ep2 = 0u;
    uint32_t i;

    memset(&g_mock_app_menu_, 0, sizeof(g_mock_app_menu_));
    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, NULL) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 1. Without host hook: unsupported, caps_ex.app_menu == false, epoch == 0. */
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.app_menu);
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(p), 0u);
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, NULL, 0u, &ep), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_app_menu_set_item_state(p, 1u, false, false), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_U64(ep, 999u);
    lnv_platform_destroy(p);
    p = NULL;

    /* 2. With host hook. */
    hs.set_app_menu = mock_set_app_menu_;
    hs.set_app_menu_item_state = mock_set_app_menu_state_;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.app_menu);
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(p), 0u);

    /* Validation rejections (none call host or advance epoch). */
    memset(items, 0, sizeof(items));
    items[0].item_id = 1u;
    items[0].kind = LNV_APP_MENU_ITEM_ACTION;
    items[0].label_utf8 = "Top Action";
    items[0].enabled = true;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, items, 1u, &ep), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, items, 0u, &ep), LNV_ERR_INVALID_ARGUMENT);

    memset(top, 0, sizeof(top));
    for (i = 0u; i < 33u; ++i) {
        top[i].kind = LNV_APP_MENU_ITEM_SUBMENU;
        top[i].label_utf8 = "M";
        top[i].enabled = true;
    }
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 33u, &ep), LNV_ERR_LIMIT_EXCEEDED);

    /* Depth > 8 rejected. */
    memset(deep, 0, sizeof(deep));
    for (i = 0u; i <= LNV_APP_MENU_MAX_DEPTH; ++i) {
        deep[i].kind = LNV_APP_MENU_ITEM_SUBMENU;
        deep[i].label_utf8 = "D";
        deep[i].enabled = true;
        if (i < LNV_APP_MENU_MAX_DEPTH) {
            deep[i].submenu_items = &deep[i + 1u];
            deep[i].submenu_count = 1u;
        }
    }
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, &deep[0], 1u, &ep), LNV_ERR_LIMIT_EXCEEDED);

    /* Unmodified shortcut rejected (IME safety). */
    memset(bad_children, 0, sizeof(bad_children));
    bad_children[0].item_id = 10u;
    bad_children[0].kind = LNV_APP_MENU_ITEM_ACTION;
    bad_children[0].label_utf8 = "Save";
    bad_children[0].shortcut.key = (LnvKey)'s';
    bad_children[0].enabled = true;
    top[0].submenu_items = bad_children;
    top[0].submenu_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 1u, &ep), LNV_ERR_INVALID_ARGUMENT);

    /* Duplicate normalized shortcut ('S' vs 's'). */
    bad_children[0].shortcut.key = (LnvKey)'S';
    bad_children[0].shortcut.mods = LNV_MOD_SUPER;
    bad_children[1].item_id = 11u;
    bad_children[1].kind = LNV_APP_MENU_ITEM_ACTION;
    bad_children[1].label_utf8 = "Save2";
    bad_children[1].shortcut.key = (LnvKey)'s';
    bad_children[1].shortcut.mods = LNV_MOD_SUPER;
    bad_children[1].enabled = true;
    top[0].submenu_count = 2u;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 1u, &ep), LNV_ERR_INVALID_ARGUMENT);

    /* Duplicate item_id. */
    bad_children[1].shortcut.key = (LnvKey)'k';
    bad_children[1].item_id = 10u;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 1u, &ep), LNV_ERR_INVALID_ARGUMENT);

    /* System submenu role must be SUBMENU and <= 1; TOGGLE_FULLSCREEN must be ACTION. */
    bad_children[1].item_id = 11u;
    bad_children[1].role = LNV_APP_MENU_ROLE_HELP_MENU;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 1u, &ep), LNV_ERR_INVALID_ARGUMENT);
    bad_children[1].role = LNV_APP_MENU_ROLE_NONE;
    top[0].role = LNV_APP_MENU_ROLE_SERVICES;
    top[1].role = LNV_APP_MENU_ROLE_SERVICES;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 2u, &ep), LNV_ERR_INVALID_ARGUMENT);
    top[1].role = LNV_APP_MENU_ROLE_TOGGLE_FULLSCREEN;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 2u, &ep), LNV_ERR_INVALID_ARGUMENT);
    top[0].role = LNV_APP_MENU_ROLE_NONE;
    top[1].role = LNV_APP_MENU_ROLE_NONE;

    /* Separator with label rejected. */
    memset(&sep, 0, sizeof(sep));
    sep.kind = LNV_APP_MENU_ITEM_SEPARATOR;
    sep.label_utf8 = "-";
    top[0].submenu_items = &sep;
    top[0].submenu_count = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 1u, &ep), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(g_mock_app_menu_.set_calls, 0u);
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(p), 0u);

    /* Valid menu + host failure leaves epoch untouched. */
    bad_children[0].item_id = 42u;
    bad_children[0].kind = LNV_APP_MENU_ITEM_CHECKBOX;
    bad_children[0].label_utf8 = "Wrap";
    bad_children[0].shortcut.key = LNV_KEY_FROM_SCANCODE(LNV_SCANCODE_F1);
    bad_children[0].shortcut.mods = 0u;
    bad_children[0].enabled = true;
    bad_children[1].item_id = 43u;
    bad_children[1].kind = LNV_APP_MENU_ITEM_ACTION;
    bad_children[1].role = LNV_APP_MENU_ROLE_QUIT;
    bad_children[1].label_utf8 = "Quit";
    bad_children[1].shortcut.key = (LnvKey)'q';
    bad_children[1].shortcut.mods = LNV_MOD_SUPER;
    bad_children[1].enabled = true;
    top[0].label_utf8 = "File";
    top[0].submenu_items = bad_children;
    top[0].submenu_count = 2u;
    g_mock_app_menu_.fail_next = LNV_ERR_IO;
    ep = 777u;
    LNV_CHECK_EQ_INT(lnv_platform_set_app_menu(p, top, 1u, &ep), LNV_ERR_IO);
    LNV_CHECK_EQ_U64(ep, 777u);
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(p), 0u);

    /* Commit epoch 1. */
    LNV_CHECK_OK(lnv_platform_set_app_menu(p, top, 1u, &ep));
    LNV_CHECK_EQ_U64(ep, 1u);
    LNV_CHECK_EQ_U64(g_mock_app_menu_.last_epoch, 1u);
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(p), 1u);

    /* Non-zero window_id rejected. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.window_id = 1u;
    ev.u.app_menu.menu_epoch = 1u;
    ev.u.app_menu.item_id = 42u;
    LNV_CHECK_EQ_INT(lnv_platform_push_event(p, &ev), LNV_ERR_INVALID_ARGUMENT);

    /* Replace menu -> epoch 2; stale epoch 1 event with reused item_id 42 is dropped. */
    LNV_CHECK_OK(lnv_platform_set_app_menu(p, top, 1u, &ep2));
    LNV_CHECK_EQ_U64(ep2, 2u);
    ev.window_id = 0u;
    ev.u.app_menu.menu_epoch = 1u;
    ev.u.app_menu.item_id = 42u;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* set_item_state does NOT increment epoch; disabling 42 drops queued event for 42 only. */
    ev.type = LNV_EVENT_APP_MENU_ACTIVATED;
    ev.window_id = 0u;
    ev.u.app_menu.menu_epoch = 2u;
    ev.u.app_menu.item_id = 42u;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    ev.u.app_menu.item_id = 43u;
    ev.u.app_menu.role = LNV_APP_MENU_ROLE_QUIT;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_CHECK_OK(lnv_platform_app_menu_set_item_state(p, 42u, false, true));
    LNV_CHECK_EQ_U64(lnv_platform_app_menu_epoch(p), 2u);
    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_U64(ev.u.app_menu.item_id, 43u);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* Reset to default increments epoch (2 -> 3). */
    LNV_CHECK_OK(lnv_platform_set_app_menu(p, NULL, 0u, &ep));
    LNV_CHECK_EQ_U64(ep, 3u);
    LNV_CHECK(g_mock_app_menu_.last_was_reset);

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct MockImeExState_ {
    uint32_t ex_calls;
    uint32_t legacy_calls;
    bool last_enabled;
    LnvTextInputKind last_kind;
    uint64_t last_revision;
    uint32_t last_mirror_len;
} MockImeExState_;

static LnvResult mock_host_set_text_input_legacy_(void *user, uint32_t window_id, bool enabled, LnvRect caret)
{
    MockImeExState_ *st = (MockImeExState_ *)user;
    LNV_UNUSED(window_id);
    LNV_UNUSED(caret);
    st->legacy_calls++;
    st->last_enabled = enabled;
    return LNV_OK;
}

static LnvResult mock_host_set_text_input_ex_(void *user, uint32_t window_id, const LnvTextInputConfig *cfg)
{
    MockImeExState_ *st = (MockImeExState_ *)user;
    LNV_UNUSED(window_id);
    st->ex_calls++;
    st->last_enabled = cfg->enabled;
    st->last_kind = cfg->kind;
    st->last_revision = cfg->revision;
    st->last_mirror_len = cfg->mirror_len;
    return LNV_OK;
}

/* What the Android backend does with the text of GameTextInput: decode it, if it is whole, and find the edit. */
static bool and_text_diff(const char *old_utf8, size_t old_len, const char *mutf8, size_t mutf8_len, bool truncated, char *now, size_t cap,
                          size_t *out_len, uint32_t *out_start, uint32_t *out_end, const char **out_text, size_t *out_text_len)
{
    if (truncated || !lnv_and_mutf8_to_utf8_checked_(mutf8, mutf8_len, now, cap, out_len)) return false;
    lnv_mobile_text_diff_(old_utf8, old_len, now, *out_len, out_start, out_end, out_text, out_text_len);
    return true;
}

static void test_host_android_ime_codec_and_diff(void)
{
    /* 1. MUTF-8 <-> UTF-8: ASCII, CJK, Japanese kana, emoji surrogate pair, embedded NUL 0xC0 0x80. */
    static const unsigned char k_mutf8_emoji[] = {
        'A', 0xE4, 0xBD, 0xA0, 0xE5, 0xA5, 0xBD,          /* "A你好" */
        0xED, 0xA0, 0xBD, 0xED, 0xB8, 0x80,                /* U+1F600 in CESU-8 */
        0xC0, 0x80,                                         /* MUTF-8 NUL -> U+FFFD */
        0xE3, 0x81, 0x8B, 0xE3, 0x81, 0xAA                 /* "かな" */
    };
    static const unsigned char k_expected_utf8[] = {
        'A', 0xE4, 0xBD, 0xA0, 0xE5, 0xA5, 0xBD,
        0xF0, 0x9F, 0x98, 0x80,
        0xEF, 0xBF, 0xBD,
        0xE3, 0x81, 0x8B, 0xE3, 0x81, 0xAA
    };
    char u8[64], mu8[64];
    size_t u8_len, mu8_len;
    uint32_t rep_s = 0u, rep_e = 0u;
    const char *ins = NULL;
    size_t ins_len = 0u;

    u8_len = lnv_and_mutf8_to_utf8_((const char *)k_mutf8_emoji, sizeof(k_mutf8_emoji), u8, sizeof(u8));
    LNV_CHECK_EQ_U64(u8_len, sizeof(k_expected_utf8));
    LNV_CHECK(memcmp(u8, k_expected_utf8, sizeof(k_expected_utf8)) == 0);
    LNV_CHECK_EQ_U64(u8[u8_len], 0u);

    /* Round-trip true UTF-8 emoji back to MUTF-8 CESU-8 surrogate pair. */
    {
        static const unsigned char k_src_emoji[] = { 'x', 0xF0, 0x9F, 0x98, 0x80, 'y' };
        static const unsigned char k_exp_cesu[] = { 'x', 0xED, 0xA0, 0xBD, 0xED, 0xB8, 0x80, 'y' };
        mu8_len = lnv_and_utf8_to_mutf8_((const char *)k_src_emoji, sizeof(k_src_emoji), mu8, sizeof(mu8));
        LNV_CHECK_EQ_U64(mu8_len, sizeof(k_exp_cesu));
        LNV_CHECK(memcmp(mu8, k_exp_cesu, sizeof(k_exp_cesu)) == 0);
        LNV_CHECK_EQ_U64(lnv_and_mutf8_to_utf8_(mu8, mu8_len, u8, sizeof(u8)), sizeof(k_src_emoji));
        LNV_CHECK(memcmp(u8, k_src_emoji, sizeof(k_src_emoji)) == 0);
    }

    /* Truncation stops cleanly on codepoint boundary. */
    {
        static const unsigned char k_two_cjk[] = { 0xE4, 0xBD, 0xA0, 0xE5, 0xA5, 0xBD }; /* "你好" */
        LNV_CHECK_EQ_U64(lnv_and_mutf8_to_utf8_((const char *)k_two_cjk, sizeof(k_two_cjk), u8, 5u), 3u);
        LNV_CHECK(memcmp(u8, k_two_cjk, 3u) == 0 && u8[3] == '\0');
    }

    /* 2. UTF-16 <-> UTF-8 offset conversion with CJK and emoji surrogate pair ("a😀你"). */
    {
        static const unsigned char k_mix[] = { 'a', 0xF0, 0x9F, 0x98, 0x80, 0xE4, 0xBD, 0xA0 };
        LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_((const char *)k_mix, sizeof(k_mix), 0), 0u);
        LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_((const char *)k_mix, sizeof(k_mix), 1), 1u);
        /* Index 2 lands inside surrogate pair -> never splits emoji. */
        LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_((const char *)k_mix, sizeof(k_mix), 2), 1u);
        LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_((const char *)k_mix, sizeof(k_mix), 3), 5u);
        LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_((const char *)k_mix, sizeof(k_mix), 4), 8u);
        LNV_CHECK_EQ_U64(lnv_mobile_utf16_to_utf8_((const char *)k_mix, sizeof(k_mix), 99), 8u);
        LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_((const char *)k_mix, sizeof(k_mix), 0u), 0);
        LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_((const char *)k_mix, sizeof(k_mix), 1u), 1);
        LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_((const char *)k_mix, sizeof(k_mix), 5u), 3);
        LNV_CHECK_EQ_INT(lnv_mobile_utf8_to_utf16_((const char *)k_mix, sizeof(k_mix), 8u), 4);
    }

    /* 3. Mirror diffing (codepoint-aligned minimal replacement). */
    lnv_mobile_text_diff_("hello", 5u, "hello", 5u, &rep_s, &rep_e, &ins, &ins_len);
    LNV_CHECK_EQ_U64(rep_s, 5u);
    LNV_CHECK_EQ_U64(rep_e, 5u);
    LNV_CHECK_EQ_U64(ins_len, 0u);

    lnv_mobile_text_diff_("nihao!", 6u, "\xE4\xBD\xA0\xE5\xA5\xBD!", 7u, &rep_s, &rep_e, &ins, &ins_len);
    LNV_CHECK_EQ_U64(rep_s, 0u);
    LNV_CHECK_EQ_U64(rep_e, 5u);
    LNV_CHECK_EQ_U64(ins_len, 6u);
    LNV_CHECK(memcmp(ins, "\xE4\xBD\xA0\xE5\xA5\xBD", 6u) == 0);

    lnv_mobile_text_diff_("a\xE3\x81\x8B" "z", 5u, "a\xE6\xBC\xA2" "z", 5u, &rep_s, &rep_e, &ins, &ins_len);
    LNV_CHECK_EQ_U64(rep_s, 1u);
    LNV_CHECK_EQ_U64(rep_e, 4u);
    LNV_CHECK_EQ_U64(ins_len, 3u);
    LNV_CHECK(memcmp(ins, "\xE6\xBC\xA2", 3u) == 0);

    /* API 33+ double-COMMIT guard: once OnBackInvokedCallback is registered, KEYCODE_BACK up must
     * NOT emit a second LNV_BACK_COMMIT (while API 26-32 / failed registration still emits one). */
    LNV_CHECK(!lnv_and_should_emit_key_back_commit_(false, false, false));
    LNV_CHECK(!lnv_and_should_emit_key_back_commit_(false, true, false));
    LNV_CHECK(!lnv_and_should_emit_key_back_commit_(true, false, true));
    LNV_CHECK(lnv_and_should_emit_key_back_commit_(true, false, false));
    LNV_CHECK(!lnv_and_should_emit_key_back_commit_(true, true, true));
    LNV_CHECK(!lnv_and_should_emit_key_back_commit_(true, true, false));
    {
        uint32_t commits = 0u;
        bool back_intercept = true;
        bool back_cb_registered = true;
        commits += 1u; /* simulated OnBackInvokedCallback -> nativeOnBack(PHASE_COMMIT) */
        if (lnv_and_should_emit_key_back_commit_(back_intercept, back_cb_registered, true)) commits++;
        if (lnv_and_should_emit_key_back_commit_(back_intercept, back_cb_registered, false)) commits++;
        LNV_CHECK_EQ_U64(commits, 1u);

        commits = 0u;
        back_cb_registered = false; /* API 26-32 or failed registration fallback */
        if (lnv_and_should_emit_key_back_commit_(back_intercept, back_cb_registered, true)) commits++;
        if (lnv_and_should_emit_key_back_commit_(back_intercept, back_cb_registered, false)) commits++;
        LNV_CHECK_EQ_U64(commits, 1u);
    }

    /* 4. Regression tests for 42#10: 4096-byte mirror must NEVER truncate and delete tail bytes. */
    {
        char old_4k[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u];
        char new_4k_1b[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 2u];
        char new_4k_2b[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 3u];
        char new_4k_3b[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 4u];
        char decoded[LNV_MOBILE_TEXT_MAX_ + 1u];
        char oversized[LNV_MOBILE_TEXT_MAX_ + 8u];
        size_t dec_len = 0u;
        uint32_t rs = 0u, re = 0u;
        const char *ip = NULL;
        size_t il = 0u;

        /* ASCII 4096B mirror + 1B/2B/3B insertion at midpoint 2048. */
        memset(old_4k, 'a', LNV_TEXT_INPUT_MAX_MIRROR_BYTES);
        old_4k[LNV_TEXT_INPUT_MAX_MIRROR_BYTES] = '\0';

        memcpy(new_4k_1b, old_4k, 2048u);
        new_4k_1b[2048u] = 'X';
        memcpy(new_4k_1b + 2049u, old_4k + 2048u, LNV_TEXT_INPUT_MAX_MIRROR_BYTES - 2048u);
        new_4k_1b[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u] = '\0';
        LNV_CHECK(and_text_diff(old_4k, LNV_TEXT_INPUT_MAX_MIRROR_BYTES,
                                                   new_4k_1b, LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u, false,
                                                   decoded, sizeof(decoded), &dec_len,
                                                   &rs, &re, &ip, &il));
        LNV_CHECK_EQ_U64((uint64_t)dec_len, (uint64_t)(LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u));
        LNV_CHECK_EQ_U64(rs, 2048u);
        LNV_CHECK_EQ_U64(re, 2048u);
        LNV_CHECK_EQ_U64((uint64_t)il, 1u);
        LNV_CHECK(ip[0] == 'X');

        memcpy(new_4k_2b, old_4k, 2048u);
        new_4k_2b[2048u] = (char)0xC3u;
        new_4k_2b[2049u] = (char)0xA9u;
        memcpy(new_4k_2b + 2050u, old_4k + 2048u, LNV_TEXT_INPUT_MAX_MIRROR_BYTES - 2048u);
        new_4k_2b[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 2u] = '\0';
        LNV_CHECK(and_text_diff(old_4k, LNV_TEXT_INPUT_MAX_MIRROR_BYTES,
                                                   new_4k_2b, LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 2u, false,
                                                   decoded, sizeof(decoded), &dec_len,
                                                   &rs, &re, &ip, &il));
        LNV_CHECK_EQ_U64((uint64_t)dec_len, (uint64_t)(LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 2u));
        LNV_CHECK_EQ_U64(rs, 2048u);
        LNV_CHECK_EQ_U64(re, 2048u);
        LNV_CHECK_EQ_U64((uint64_t)il, 2u);
        LNV_CHECK((unsigned char)ip[0] == 0xC3u && (unsigned char)ip[1] == 0xA9u);

        memcpy(new_4k_3b, old_4k, 2048u);
        new_4k_3b[2048u] = (char)0xE4u;
        new_4k_3b[2049u] = (char)0xB8u;
        new_4k_3b[2050u] = (char)0xADu;
        memcpy(new_4k_3b + 2051u, old_4k + 2048u, LNV_TEXT_INPUT_MAX_MIRROR_BYTES - 2048u);
        new_4k_3b[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 3u] = '\0';
        LNV_CHECK(and_text_diff(old_4k, LNV_TEXT_INPUT_MAX_MIRROR_BYTES,
                                                   new_4k_3b, LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 3u, false,
                                                   decoded, sizeof(decoded), &dec_len,
                                                   &rs, &re, &ip, &il));
        LNV_CHECK_EQ_U64((uint64_t)dec_len, (uint64_t)(LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 3u));
        LNV_CHECK_EQ_U64(rs, 2048u);
        LNV_CHECK_EQ_U64(re, 2048u);
        LNV_CHECK_EQ_U64((uint64_t)il, 3u);
        LNV_CHECK((unsigned char)ip[0] == 0xE4u && (unsigned char)ip[1] == 0xB8u &&
                  (unsigned char)ip[2] == 0xADu);

        /* Mirror ending with a 3-byte UTF-8 codepoint ('中') must preserve the trailing character. */
        old_4k[4093u] = (char)0xE4u;
        old_4k[4094u] = (char)0xB8u;
        old_4k[4095u] = (char)0xADu;
        memcpy(new_4k_1b, old_4k, 2048u);
        new_4k_1b[2048u] = 'Z';
        memcpy(new_4k_1b + 2049u, old_4k + 2048u, LNV_TEXT_INPUT_MAX_MIRROR_BYTES - 2048u);
        LNV_CHECK(and_text_diff(old_4k, LNV_TEXT_INPUT_MAX_MIRROR_BYTES,
                                                   new_4k_1b, LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u, false,
                                                   decoded, sizeof(decoded), &dec_len,
                                                   &rs, &re, &ip, &il));
        LNV_CHECK_EQ_U64(rs, 2048u);
        LNV_CHECK_EQ_U64(re, 2048u);
        LNV_CHECK_EQ_U64((uint64_t)il, 1u);
        LNV_CHECK(ip[0] == 'Z');
        LNV_CHECK((unsigned char)decoded[4094u] == 0xE4u &&
                  (unsigned char)decoded[4095u] == 0xB8u &&
                  (unsigned char)decoded[4096u] == 0xADu);

        /* Input exceeding receive buffer or flagged truncated by Java callback must be rejected. */
        memset(oversized, 'b', sizeof(oversized));
        LNV_CHECK(!and_text_diff(old_4k, LNV_TEXT_INPUT_MAX_MIRROR_BYTES,
                                                    oversized, sizeof(oversized), false,
                                                    decoded, sizeof(decoded), &dec_len,
                                                    &rs, &re, &ip, &il));
        LNV_CHECK(!and_text_diff(old_4k, LNV_TEXT_INPUT_MAX_MIRROR_BYTES,
                                                    new_4k_1b, LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u, true,
                                                    decoded, sizeof(decoded), &dec_len,
                                                    &rs, &re, &ip, &il));
    }

    /* 5. Regression tests for 42#17: ime_options must include IME_ACTION_* in IME_MASK_ACTION (0xFF). */
    {
        uint32_t itype = 0u, act = 0u, opts = 0u;
        lnv_and_compute_ime_editor_info_(LNV_TEXT_INPUT_SEARCH, LNV_TEXT_ACTION_DEFAULT, false,
                                         &itype, &act, &opts);
        LNV_CHECK_EQ_U64(act, 3u);
        LNV_CHECK_EQ_U64(opts & 0xFFu, 3u); /* IME_ACTION_SEARCH */

        lnv_and_compute_ime_editor_info_(LNV_TEXT_INPUT_DEFAULT, LNV_TEXT_ACTION_DONE, true,
                                         &itype, &act, &opts);
        LNV_CHECK_EQ_U64(opts & 0xFFu, 6u); /* IME_ACTION_DONE */

        lnv_and_compute_ime_editor_info_(LNV_TEXT_INPUT_DEFAULT, LNV_TEXT_ACTION_NEXT, false,
                                         &itype, &act, &opts);
        LNV_CHECK_EQ_U64(opts & 0xFFu, 5u); /* IME_ACTION_NEXT */

        lnv_and_compute_ime_editor_info_(LNV_TEXT_INPUT_DEFAULT, LNV_TEXT_ACTION_SEND, false,
                                         &itype, &act, &opts);
        LNV_CHECK_EQ_U64(opts & 0xFFu, 4u); /* IME_ACTION_SEND */

        lnv_and_compute_ime_editor_info_(LNV_TEXT_INPUT_DEFAULT, LNV_TEXT_ACTION_GO, false,
                                         &itype, &act, &opts);
        LNV_CHECK_EQ_U64(opts & 0xFFu, 2u); /* IME_ACTION_GO */

        lnv_and_compute_ime_editor_info_(LNV_TEXT_INPUT_MULTILINE, LNV_TEXT_ACTION_DEFAULT, true,
                                         &itype, &act, &opts);
        LNV_CHECK_EQ_U64(opts & 0xFFu, 0u); /* IME_ACTION_UNSPECIFIED */
    }
}

static void test_host_mobile_insets_text_input_ex_and_orientation(void)
{
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformHostServices hs;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvNativeSurface host_surf;
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w1 = NULL, *w2 = NULL;
    LnvPlatformCapsEx cx = lnv_platform_caps_ex_default();
    LnvWindowInsets in = lnv_window_insets_default();
    LnvTextInputConfig cfg = lnv_text_input_config_default();
    MockImeExState_ ime;
    LnvEvent ev;
    uint32_t small_size = (uint32_t)sizeof(uint32_t);
    char big[LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u];

    memset(&host_surf, 0, sizeof(host_surf));
    host_surf.kind = LNV_NATIVE_SURFACE_WIN32;
    host_surf.window = (void *)(uintptr_t)0x1234u;
    wd.host_surface = host_surf;

    LNV_STATIC_ASSERT(sizeof(LnvEvent) == 72u, "LnvEvent must remain 72 bytes");
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_INSETS_CHANGED), "INSETS_CHANGED") == 0);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_TEXT_REPLACE), "TEXT_REPLACE") == 0);

    memset(&ime, 0, sizeof(ime));
    memset(big, 'a', sizeof(big));
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);

    /* Fallback path: no set_text_input_ex -> forwards to legacy set_text_input. */
    hs = lnv_platform_host_services_init();
    hs.user = &ime;
    hs.set_text_input = mock_host_set_text_input_legacy_;
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(cx.multi_window);
    LNV_CHECK(!cx.window_insets);
    LNV_CHECK(!cx.haptics);
    LNV_CHECK(!cx.orientation);
    LNV_CHECK(!cx.back_intercept);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w1) == LNV_OK);

    in.safe_top = 99.0f;
    LNV_CHECK_OK(lnv_platform_window_get_insets(w1, &in));
    LNV_CHECK(in.safe_top == 0.0f && !in.ime_visible);
    LNV_CHECK_EQ_INT(lnv_platform_window_get_insets(w1, (LnvWindowInsets *)&small_size), LNV_OK);
    in.size = 2u;
    LNV_CHECK_EQ_INT(lnv_platform_window_get_insets(w1, &in), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_preferred_orientation(w1, (LnvScreenOrientation)99u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_preferred_orientation(w1, LNV_ORIENTATION_LANDSCAPE), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_trigger_haptic(w1, (LnvHapticKind)99u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_trigger_haptic(w1, LNV_HAPTIC_LIGHT), LNV_ERR_UNSUPPORTED);

    cfg.enabled = true;
    cfg.caret_dip = lnv_rect(10.0f, 20.0f, 2.0f, 18.0f);
    cfg.mirror_utf8 = big;
    cfg.mirror_len = LNV_TEXT_INPUT_MAX_MIRROR_BYTES + 1u;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input_ex(w1, &cfg), LNV_ERR_LIMIT_EXCEEDED);
    cfg.mirror_utf8 = NULL;
    cfg.mirror_len = 4u;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input_ex(w1, &cfg), LNV_ERR_INVALID_ARGUMENT);
    cfg.mirror_utf8 = "hi";
    cfg.mirror_len = 2u;
    cfg.selection_start = 2u;
    cfg.selection_end = 1u;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input_ex(w1, &cfg), LNV_ERR_INVALID_ARGUMENT);
    cfg.selection_start = 1u;
    cfg.selection_end = 2u;
    cfg.composing_start = 0;
    cfg.composing_end = -1;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_text_input_ex(w1, &cfg), LNV_ERR_INVALID_ARGUMENT);
    cfg.composing_end = -1;
    cfg.composing_start = -1;
    cfg.kind = LNV_TEXT_INPUT_MULTILINE;
    cfg.revision = 7ull;
    LNV_CHECK_OK(lnv_platform_window_set_text_input_ex(w1, &cfg));
    LNV_CHECK_EQ_U64(ime.legacy_calls, 1u);
    LNV_CHECK_EQ_U64(ime.ex_calls, 0u);
    lnv_platform_window_destroy(w1);
    lnv_platform_destroy(p);

    /* Direct set_text_input_ex hook + LNV_EVENT_TEXT_REPLACE epoch gating. */
    memset(&ime, 0, sizeof(ime));
    hs = lnv_platform_host_services_init();
    hs.user = &ime;
    hs.set_text_input_ex = mock_host_set_text_input_ex_;
    pd.host = &hs;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w1) == LNV_OK);
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w2) == LNV_OK);
    cfg = lnv_text_input_config_default();
    cfg.enabled = true;
    cfg.kind = LNV_TEXT_INPUT_DECIMAL;
    cfg.mirror_utf8 = "12.5";
    cfg.mirror_len = 4u;
    cfg.selection_start = 4u;
    cfg.selection_end = 4u;
    cfg.revision = 3ull;
    LNV_CHECK_OK(lnv_platform_window_set_text_input_ex(w1, &cfg));
    LNV_CHECK_EQ_U64(ime.ex_calls, 1u);
    LNV_CHECK_EQ_U64(ime.last_kind, LNV_TEXT_INPUT_DECIMAL);
    LNV_CHECK_EQ_U64(ime.last_revision, 3ull);
    LNV_CHECK_EQ_U64(ime.last_mirror_len, 4u);

    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.window_id = w1->id;
    ev.u.text_replace.text = "6";
    ev.u.text_replace.revision = 3ull;
    ev.u.text_replace.replace_start = 4u;
    ev.u.text_replace.replace_end = 4u;
    ev.u.text_replace.selection_start = 5u;
    ev.u.text_replace.selection_end = 5u;
    ev.u.text_replace.composing_start = -1;
    ev.u.text_replace.composing_end = -1;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    /* Switch focus to w2 -> stale TEXT_REPLACE queued for w1 must be dropped at Boundary A. */
    LNV_CHECK_OK(lnv_platform_window_set_text_input_ex(w2, &cfg));
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* Active window event delivers pooled UTF-8 text intact. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_TEXT_REPLACE;
    ev.window_id = w2->id;
    ev.u.text_replace.text = "\xE4\xBD\xA0\xE5\xA5\xBD";
    ev.u.text_replace.revision = 3ull;
    ev.u.text_replace.replace_start = 0u;
    ev.u.text_replace.replace_end = 0u;
    ev.u.text_replace.selection_start = 6u;
    ev.u.text_replace.selection_end = 6u;
    ev.u.text_replace.composing_start = -1;
    ev.u.text_replace.composing_end = -1;
    LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_TEXT_REPLACE);
    LNV_CHECK(strcmp(ev.u.text_replace.text, "\xE4\xBD\xA0\xE5\xA5\xBD") == 0);
    LNV_CHECK_EQ_U64(ev.u.text_replace.revision, 3ull);

    lnv_platform_window_destroy(w2);
    lnv_platform_window_destroy(w1);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
typedef struct SiRaceWorker_ {
    const char *app_id;
    uint32_t idx;
    LnvAtomicU32 *go;
    LnvAtomicU32 *ready;
    LnvAtomicU32 *done;
    uint32_t expect_secondaries;
    LnvResult res;
    bool is_primary;
    uint32_t got_mask;
    uint32_t got_cnt;
    bool dup_seen;
    bool attach_ok;
} SiRaceWorker_;

static void si_race_worker_fn_(void *arg)
{
    SiRaceWorker_ *w = (SiRaceWorker_ *)arg;
    LnvContext *wctx = NULL;
    LnvSingleInstance *handle = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    char file_arg[32];
    const char *av[2];

    if (lnv_context_create(NULL, &wctx) != LNV_OK) {
        w->res = LNV_ERR_OUT_OF_MEMORY;
        (void)lnv_atomic_fetch_add_u32(w->ready, 1u, LNV_ORDER_RELEASE);
        if (w->done != NULL) (void)lnv_atomic_fetch_add_u32(w->done, 1u, LNV_ORDER_RELEASE);
        return;
    }
    snprintf(file_arg, sizeof(file_arg), "worker-%u.txt", (unsigned)w->idx);
    av[0] = "lnv-race-prog";
    av[1] = file_arg;
    sd.app_id = w->app_id;
    sd.argc = 2;
    sd.argv = av;
    sd.working_dir = "/race";
    sd.forward_timeout_ms = 5000u;

    (void)lnv_atomic_fetch_add_u32(w->ready, 1u, LNV_ORDER_RELEASE);
    while (lnv_atomic_load_u32(w->go, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_sleep_ns(100 * 1000ll);
    }
    w->res = lnv_single_instance_acquire(wctx, &sd, &handle, &w->is_primary);
    if (w->is_primary && handle != NULL) {
        if (w->expect_secondaries > 0u && w->done != NULL) {
            int64_t deadline = lnv_time_now_ns() + 6000ll * LNV_NS_PER_MS;
            LnvPlatform *wp = NULL;
            LnvPlatformDesc wpd = lnv_platform_desc_default();
            LnvEvent ev;
            while (lnv_atomic_load_u32(w->done, LNV_ORDER_ACQUIRE) < w->expect_secondaries &&
                   lnv_time_now_ns() < deadline) {
                lnv_sleep_ns(1 * LNV_NS_PER_MS);
            }
            wpd.backend = LNV_PLATFORM_BACKEND_HOST;
            if (lnv_platform_create(wctx, &wpd, &wp) == LNV_OK) {
                w->attach_ok = (lnv_single_instance_attach_platform(handle, wp) == LNV_OK);
                while (lnv_platform_poll_event(wp, &ev)) {
                    if (ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 1u) {
                        unsigned wi = 99u;
                        if (sscanf(ev.u.open_files.paths[0], "worker-%u.txt", &wi) == 1 && wi < 8u) {
                            if ((w->got_mask & (1u << wi)) != 0u) w->dup_seen = true;
                            w->got_mask |= (1u << wi);
                            w->got_cnt++;
                        }
                    }
                }
                (void)lnv_single_instance_attach_platform(handle, NULL);
                lnv_single_instance_destroy(handle);
                lnv_platform_destroy(wp);
            } else {
                lnv_single_instance_destroy(handle);
            }
        } else {
            lnv_single_instance_destroy(handle);
        }
    } else if (w->done != NULL) {
        (void)lnv_atomic_fetch_add_u32(w->done, 1u, LNV_ORDER_RELEASE);
    }
    lnv_context_destroy(wctx);
}
#endif

static void test_host_single_instance_and_open_files(void)
{
    LnvTrackingAllocator tr;
    LnvAllocStats ast;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
#endif

    lnv_tracking_allocator_init(&tr, NULL);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 1. IPC codec roundtrip & strict rejection of malformed/oversized frames (RFC-0032 §4). */
    {
        static const char *const k_args[] = {"/tmp/a.mp4", "", "hello\xE4\xB8\x96\xE7\x95\x8C"};
        uint8_t *wire = NULL;
        size_t wire_len = 0u;
        LnvSiMsg_ msg;
        uint8_t *bad;
        size_t bad_sz;

        LNV_CHECK_OK(lnv_si_encode_msg_(&tr.iface, 4242u, 3, k_args, "/work/dir", "tok-123", &wire, &wire_len));
        LNV_REQUIRE(wire != NULL && wire_len > 28u);
        LNV_CHECK_OK(lnv_si_decode_msg_(&tr.iface, wire, wire_len, &msg));
        LNV_CHECK_EQ_U64(msg.sender_pid, 4242u);
        LNV_CHECK_EQ_U64(msg.argc, 3u);
        LNV_CHECK(msg.working_dir != NULL && strcmp(msg.working_dir, "/work/dir") == 0);
        LNV_CHECK(msg.activation_token != NULL && strcmp(msg.activation_token, "tok-123") == 0);
        LNV_CHECK(strcmp(msg.argv[0], k_args[0]) == 0);
        LNV_CHECK(strcmp(msg.argv[1], "") == 0);
        LNV_CHECK(strcmp(msg.argv[2], k_args[2]) == 0);
        lnv_si_msg_free_(&tr.iface, &msg);

        /* Bad magic, bad version, truncated, trailing byte, embedded NUL. */
        bad_sz = wire_len;
        bad = (uint8_t *)lnv_alloc(&tr.iface, bad_sz + 1u, 1u);
        LNV_REQUIRE(bad != NULL);
        memcpy(bad, wire, wire_len);
        bad[0] ^= 0xFFu;
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, bad, wire_len, &msg), LNV_ERR_INVALID_DATA);
        memcpy(bad, wire, wire_len);
        bad[4] = 3u; /* unsupported version (v1 and v2 are valid; KI-1101) */
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, bad, wire_len, &msg), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, wire, wire_len - 1u, &msg), LNV_ERR_INVALID_DATA);
        memcpy(bad, wire, wire_len);
        bad[wire_len] = 0u;
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, bad, wire_len + 1u, &msg), LNV_ERR_INVALID_DATA);
        memcpy(bad, wire, wire_len);
        bad[wire_len - 1u] = 0u; /* embedded NUL in last arg */
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, bad, wire_len, &msg), LNV_ERR_INVALID_DATA);
        lnv_free(&tr.iface, bad, bad_sz + 1u, 1u);
        lnv_free(&tr.iface, wire, wire_len, 1u);

        /* Over-limit argc (65) and token (257) rejected cleanly. */
        {
            char big_tok[LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 2u];
            memset(big_tok, 't', LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 1u);
            big_tok[LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 1u] = '\0';
            LNV_CHECK_EQ_INT(lnv_si_encode_msg_(&tr.iface, 1u, 0, NULL, NULL, big_tok, &wire, &wire_len),
                             LNV_ERR_LIMIT_EXCEEDED);
        }
        {
            const char *many[LNV_SINGLE_INSTANCE_MAX_ARGC + 1u];
            uint32_t k;
            for (k = 0u; k <= LNV_SINGLE_INSTANCE_MAX_ARGC; ++k) many[k] = "x";
            LNV_CHECK_EQ_INT(lnv_si_encode_msg_(&tr.iface, 1u, (int)LNV_SINGLE_INSTANCE_MAX_ARGC + 1,
                                                many, NULL, NULL, &wire, &wire_len),
                             LNV_ERR_LIMIT_EXCEEDED);
        }
        {
            uint8_t huge[28];
            uint32_t v;
            memset(huge, 0, sizeof(huge));
            v = 0x3149534Cu; memcpy(huge + 0u, &v, 4u);
            v = 1u; memcpy(huge + 4u, &v, 4u);
            v = 12u; memcpy(huge + 8u, &v, 4u);
            v = 65u; memcpy(huge + 16u, &v, 4u); /* argc = 65 */
            LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, huge, sizeof(huge), &msg), LNV_ERR_LIMIT_EXCEEDED);
            v = 0u; memcpy(huge + 16u, &v, 4u);
            v = 257u; memcpy(huge + 24u, &v, 4u); /* token_len = 257 */
            LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, huge, sizeof(huge), &msg), LNV_ERR_LIMIT_EXCEEDED);
        }
    }

    /* 2. macOS 104-byte sockaddr_un.sun_path guard refuses silent truncation. */
    {
        char out[128];
        char long_dir[96];
        memset(long_dir, 'a', sizeof(long_dir));
        long_dir[0] = '/';
        long_dir[sizeof(long_dir) - 1u] = '\0';
        LNV_CHECK_OK(lnv_si_build_socket_path_for_test_("/tmp/lnv-501", "org.lnv.test", 501u, 104u, out, sizeof(out)));
        LNV_CHECK(strlen(out) < 104u);
        LNV_CHECK_EQ_INT(lnv_si_build_socket_path_for_test_(long_dir, "org.lnv.test", 501u, 104u, out, sizeof(out)),
                         LNV_ERR_LIMIT_EXCEEDED);
        LNV_CHECK_EQ_INT(lnv_si_build_socket_path_for_test_("/tmp", "bad app id!", 501u, 104u, out, sizeof(out)),
                         LNV_ERR_INVALID_ARGUMENT);
    }

    /* 3. Two-phase acquire WITHOUT SDL/GPU/Platform, 16-message pre-attach cap, live delivery after attach. */
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
    {
        char app_id[64];
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvSingleInstance *primary = NULL;
        LnvSingleInstance *secondary = NULL;
        bool is_primary = false;
        uint32_t i, got_count = 0u;
        LnvEvent ev;

        snprintf(app_id, sizeof(app_id), "lnv.si.%llu.%lu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
                 (unsigned long)(uintptr_t)&sd);
        sd.app_id = app_id;
        sd.forward_timeout_ms = 1000u;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
        LNV_REQUIRE(is_primary && primary != NULL);

        /* Send 18 messages before attach_platform: argv[0] stripped, first 16 kept in FIFO order, 17-18 dropped. */
        for (i = 0u; i < 18u; ++i) {
            char argbuf[32];
            const char *av[2];
            snprintf(argbuf, sizeof(argbuf), "file-%u.txt", (unsigned)i);
            av[0] = "ignored-prog.exe";
            av[1] = argbuf;
            sd.argc = 2;
            sd.argv = av;
            sd.working_dir = "/pre-attach";
            secondary = NULL;
            is_primary = true;
            LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &secondary, &is_primary));
            LNV_CHECK(!is_primary && secondary == NULL);
        }

        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, p));
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_OPEN_FILES) {
                char exp[32];
                snprintf(exp, sizeof(exp), "file-%u.txt", (unsigned)got_count);
                LNV_CHECK(ev.window_id == 0u);
                LNV_CHECK(ev.u.open_files.from_second_instance);
                LNV_CHECK_EQ_U64(ev.u.open_files.count, 1u);
                LNV_CHECK(ev.u.open_files.working_dir != NULL &&
                          strcmp(ev.u.open_files.working_dir, "/pre-attach") == 0);
                LNV_CHECK(strcmp(ev.u.open_files.paths[0], exp) == 0);
                got_count++;
            }
        }
        LNV_CHECK_EQ_U64(got_count, LNV_SINGLE_INSTANCE_MAX_PENDING);

        /* Post-attach forwarding arrives via poll/wait with argv[0] stripped. */
        {
            const char *av2[2] = {"ignored-prog.exe", "live.mkv"};
            sd.argc = 2;
            sd.argv = av2;
            sd.working_dir = "/live";
            LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &secondary, &is_primary));
            LNV_CHECK(!is_primary && secondary == NULL);
            LNV_REQUIRE(lnv_platform_wait_event(p, 1000 * LNV_NS_PER_MS, &ev));
            LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_OPEN_FILES);
            LNV_CHECK(ev.u.open_files.from_second_instance);
            LNV_CHECK_EQ_U64(ev.u.open_files.count, 1u);
            LNV_CHECK(strcmp(ev.u.open_files.paths[0], "live.mkv") == 0);
            LNV_CHECK(ev.u.open_files.working_dir != NULL &&
                      strcmp(ev.u.open_files.working_dir, "/live") == 0);
        }

        /* 3b. argc = 1 (program name only) delivers a 0-path activation message. */
        {
            const char *av_only_prog[1] = {"ignored-prog.exe"};
            sd.argc = 1;
            sd.argv = av_only_prog;
            sd.working_dir = "/activate";
            LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &secondary, &is_primary));
            LNV_CHECK(!is_primary && secondary == NULL);
            LNV_REQUIRE(lnv_platform_wait_event(p, 1000 * LNV_NS_PER_MS, &ev));
            LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_OPEN_FILES);
            LNV_CHECK(ev.u.open_files.from_second_instance);
            LNV_CHECK_EQ_U64(ev.u.open_files.count, 0u);
            LNV_CHECK(ev.u.open_files.working_dir != NULL &&
                      strcmp(ev.u.open_files.working_dir, "/activate") == 0);
        }

        /* 3c. POSIX SIGPIPE regression: peer sends valid frame then immediately closes without reading ACK. */
#if !defined(_WIN32)
        {
            char ep[128];
            uint32_t k;
            LNV_REQUIRE(lnv_si_get_endpoint_for_test_(primary, ep, sizeof(ep)));
            for (k = 0u; k < 5u; ++k) {
                static const char *const k_sp_args[] = {"sigpipe-probe"};
                uint8_t *wire = NULL;
                size_t wire_len = 0u;
                struct sockaddr_un addr;
                int cfd;
                LNV_REQUIRE(lnv_si_encode_msg_(&tr.iface, 999u, 1, k_sp_args, "/sp", NULL, &wire, &wire_len) == LNV_OK);
                cfd = socket(AF_UNIX, SOCK_STREAM, 0);
                LNV_REQUIRE(cfd >= 0);
                memset(&addr, 0, sizeof(addr));
                addr.sun_family = AF_UNIX;
                memcpy(addr.sun_path, ep, strlen(ep) + 1u);
                LNV_REQUIRE(connect(cfd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0);
                LNV_CHECK(send(cfd, wire, wire_len, 0) == (ssize_t)wire_len);
                close(cfd);
                lnv_free(&tr.iface, wire, wire_len, 1u);
                lnv_sleep_ns(10 * LNV_NS_PER_MS);
            }
            /* Drain the 5 probe messages and confirm primary is still alive and accepts a new forward. */
            {
                const char *av_after[2] = {"ignored-prog", "survived-sigpipe.flac"};
                bool saw_after = false;
                sd.argc = 2;
                sd.argv = av_after;
                sd.working_dir = "/after-sp";
                LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &secondary, &is_primary));
                LNV_CHECK(!is_primary && secondary == NULL);
                for (k = 0u; k < 6u; ++k) {
                    if (lnv_platform_wait_event(p, 1000 * LNV_NS_PER_MS, &ev) &&
                        ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 1u &&
                        strcmp(ev.u.open_files.paths[0], "survived-sigpipe.flac") == 0) {
                        saw_after = true;
                        break;
                    }
                }
                LNV_CHECK(saw_after);
            }
        }
#endif

        /* 4. Host push_event, keep-awake, and window_raise validation. */
        {
            static const char *const k_paths[] = {"/doc/1.pdf", "/doc/2.pdf"};
            memset(&ev, 0, sizeof(ev));
            ev.type = LNV_EVENT_OPEN_FILES;
            ev.window_id = 1u;
            LNV_CHECK_EQ_INT(lnv_platform_push_event(p, &ev), LNV_ERR_INVALID_ARGUMENT);
            ev.window_id = 0u;
            ev.u.open_files.paths = k_paths;
            ev.u.open_files.count = 2u;
            ev.u.open_files.working_dir = "/doc";
            ev.u.open_files.activation_token = "act-99";
            LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
            LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
            LNV_CHECK_EQ_U64(ev.u.open_files.count, 2u);
            LNV_CHECK(strcmp(ev.u.open_files.paths[1], "/doc/2.pdf") == 0);
            LNV_CHECK(strcmp(ev.u.open_files.activation_token, "act-99") == 0);
            LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_OPEN_FILES), "OPEN_FILES") == 0);
        }
        LNV_CHECK_EQ_INT(lnv_platform_set_keep_awake(p, 99u), LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_platform_set_keep_awake(p, LNV_KEEP_AWAKE_DISPLAY), LNV_ERR_UNSUPPORTED);
        wd.width = 100; wd.height = 100;
        wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
        wd.host_surface.window = (void *)(uintptr_t)0x1234;
        LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
        LNV_CHECK_EQ_INT(lnv_platform_window_raise(p, w, "bad\ntok"), LNV_ERR_INVALID_ARGUMENT);
        {
            char big_tok[LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 2u];
            memset(big_tok, 'z', LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 1u);
            big_tok[LNV_SINGLE_INSTANCE_MAX_TOKEN_BYTES + 1u] = '\0';
            LNV_CHECK_EQ_INT(lnv_platform_window_raise(p, w, big_tok), LNV_ERR_LIMIT_EXCEEDED);
        }
        LNV_CHECK_EQ_INT(lnv_platform_window_raise(p, w, "ok-tok"), LNV_ERR_UNSUPPORTED);
        lnv_platform_window_destroy(w);

        LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, NULL));
        lnv_single_instance_destroy(primary);
        lnv_platform_destroy(p);
    }

    /* 5. Primary argc = 65 succeeds; secondary argc = 100 batches (64 + 35, argv[0] stripped);
     *    oversized single arg (> 4 KiB) is skipped with warning instead of failing launch. */
    {
        char app_id[64];
        char arg_bufs[100][24];
        const char *av100[100];
        char huge_arg[LNV_SINGLE_INSTANCE_MAX_ARG_BYTES + 16u];
        const char *av_huge[3];
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvSingleInstance *primary = NULL;
        LnvSingleInstance *secondary = NULL;
        bool is_primary = false;
        uint32_t k, total_got = 0u, batch_events = 0u;
        LnvEvent ev;

        av100[0] = "ignored-program";
        for (k = 1u; k < 100u; ++k) {
            snprintf(arg_bufs[k], sizeof(arg_bufs[k]), "b-%03u.flac", (unsigned)k);
            av100[k] = arg_bufs[k];
        }
        snprintf(app_id, sizeof(app_id), "lnv.si.batch.%llu.%lu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
                 (unsigned long)(uintptr_t)&sd);
        sd.app_id = app_id;
        sd.argc = 65;
        sd.argv = av100;
        sd.forward_timeout_ms = 2000u;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
        LNV_REQUIRE(is_primary && primary != NULL);

        sd.argc = 100;
        sd.argv = av100;
        sd.working_dir = "/batch";
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &secondary, &is_primary));
        LNV_CHECK(!is_primary && secondary == NULL);

        memset(huge_arg, 'H', sizeof(huge_arg) - 1u);
        huge_arg[sizeof(huge_arg) - 1u] = '\0';
        av_huge[0] = "ignored-program";
        av_huge[1] = huge_arg;
        av_huge[2] = "kept-after-huge.flac";
        sd.argc = 3;
        sd.argv = av_huge;
        sd.working_dir = "/huge";
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &secondary, &is_primary));
        LNV_CHECK(!is_primary && secondary == NULL);

        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, p));
        while (lnv_platform_poll_event(p, &ev)) {
            if (ev.type == LNV_EVENT_OPEN_FILES) {
                batch_events++;
                for (k = 0u; k < ev.u.open_files.count; ++k) {
                    LNV_CHECK(strcmp(ev.u.open_files.paths[k], "ignored-program") != 0);
                    if (total_got < 99u) {
                        char exp[24];
                        snprintf(exp, sizeof(exp), "b-%03u.flac", (unsigned)(total_got + 1u));
                        LNV_CHECK(strcmp(ev.u.open_files.paths[k], exp) == 0);
                    } else {
                        LNV_CHECK(strcmp(ev.u.open_files.paths[k], "kept-after-huge.flac") == 0);
                    }
                    total_got++;
                }
            }
        }
        LNV_CHECK_EQ_U64(batch_events, 2u); /* 1 merged 99-arg v2 event + 1 single-arg event */
        LNV_CHECK_EQ_U64(total_got, 100u);  /* 99 merged + 1 after huge arg */

        LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, NULL));
        lnv_single_instance_destroy(primary);
        lnv_platform_destroy(p);
    }

    /* 6. Windows hang regression (no FlushFileBuffers): client connects, sends valid frame, never reads ACK. */
#if defined(_WIN32)
    {
        char app_id[64];
        char ep_utf8[128];
        WCHAR ep_w[128];
        size_t i;
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvSingleInstance *primary = NULL;
        bool is_primary = false;
        HANDLE cp;
        uint8_t *wire = NULL;
        size_t wire_len = 0u;
        DWORD wr = 0u;
        int64_t t0, elapsed_ms;
        static const char *const k_hang_args[] = {"never-read-ack.txt"};

        snprintf(app_id, sizeof(app_id), "lnv.si.hang.%llu.%lu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
                 (unsigned long)(uintptr_t)&sd);
        sd.app_id = app_id;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
        LNV_REQUIRE(is_primary && primary != NULL);
        LNV_REQUIRE(lnv_si_get_endpoint_for_test_(primary, ep_utf8, sizeof(ep_utf8)));
        for (i = 0u; ep_utf8[i] != '\0' && i < 127u; ++i) ep_w[i] = (WCHAR)(unsigned char)ep_utf8[i];
        ep_w[i] = L'\0';

        cp = CreateFileW(ep_w, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        LNV_REQUIRE(cp != INVALID_HANDLE_VALUE);
        LNV_REQUIRE(lnv_si_encode_msg_(&tr.iface, 1234u, 1, k_hang_args, "/hang", NULL, &wire, &wire_len) == LNV_OK);
        LNV_CHECK(WriteFile(cp, wire, (DWORD)wire_len, &wr, NULL) && wr == (DWORD)wire_len);
        lnv_free(&tr.iface, wire, wire_len, 1u);
        /* Do NOT read ACK and keep handle open! */
        lnv_sleep_ns(100 * LNV_NS_PER_MS);
        t0 = lnv_time_now_ns();
        lnv_single_instance_destroy(primary);
        elapsed_ms = (lnv_time_now_ns() - t0) / 1000000ll;
        CloseHandle(cp);
        LNV_CHECK(elapsed_ms < 1500ll);
    }
#endif

    /* 7. Concurrent startup race (8 threads simultaneously acquire same app_id):
     *    exactly 1 primary, 7 secondaries forwarded, all 7 unique payloads received. */
    {
        char app_id[64];
        SiRaceWorker_ ws[8];
        LnvThread *threads[8];
        LnvAtomicU32 go, ready, done;
        uint32_t i, winners = 0u, winner_idx = 0u;

        lnv_atomic_store_u32(&go, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&ready, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&done, 0u, LNV_ORDER_RELAXED);
        snprintf(app_id, sizeof(app_id), "lnv.si.race.%llu.%lu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
                 (unsigned long)(uintptr_t)&ws);
        for (i = 0u; i < 8u; ++i) {
            memset(&ws[i], 0, sizeof(ws[i]));
            ws[i].app_id = app_id;
            ws[i].idx = i;
            ws[i].go = &go;
            ws[i].ready = &ready;
            ws[i].done = &done;
            ws[i].expect_secondaries = 7u;
            LNV_REQUIRE(lnv_thread_create(NULL, si_race_worker_fn_, &ws[i], "si-race", &threads[i]) == LNV_OK);
        }
        while (lnv_atomic_load_u32(&ready, LNV_ORDER_ACQUIRE) < 8u) {
            lnv_sleep_ns(100 * 1000ll);
        }
        lnv_atomic_store_u32(&go, 1u, LNV_ORDER_RELEASE);
        for (i = 0u; i < 8u; ++i) {
            lnv_thread_join(threads[i]);
        }
        for (i = 0u; i < 8u; ++i) {
            LNV_CHECK_OK(ws[i].res);
            if (ws[i].is_primary) {
                winners++;
                winner_idx = i;
            }
        }
        LNV_CHECK_EQ_U64(winners, 1u);
        if (winners == 1u) {
            LNV_CHECK(ws[winner_idx].attach_ok);
            LNV_CHECK(!ws[winner_idx].dup_seen);
            LNV_CHECK_EQ_U64(ws[winner_idx].got_cnt, 7u);
            LNV_CHECK_EQ_U64(ws[winner_idx].got_mask, 0xFFu & ~(1u << winner_idx));
        }
    }

    /* 8. Destroy-while-starting race: primary destroys concurrently with a new acquire. */
    {
        uint32_t round;
        for (round = 0u; round < 6u; ++round) {
            char app_id[64];
            LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
            LnvSingleInstance *primary = NULL;
            bool is_primary = false;
            SiRaceWorker_ rw;
            LnvThread *th = NULL;
            LnvAtomicU32 go, ready;

            lnv_atomic_store_u32(&go, 0u, LNV_ORDER_RELAXED);
            lnv_atomic_store_u32(&ready, 0u, LNV_ORDER_RELAXED);
            snprintf(app_id, sizeof(app_id), "lnv.si.drace.%u.%llu",
                     (unsigned)round, (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull));
            sd.app_id = app_id;
            LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
            LNV_REQUIRE(is_primary && primary != NULL);

            memset(&rw, 0, sizeof(rw));
            rw.app_id = app_id;
            rw.idx = round;
            rw.go = &go;
            rw.ready = &ready;
            LNV_REQUIRE(lnv_thread_create(NULL, si_race_worker_fn_, &rw, "si-drace", &th) == LNV_OK);
            while (lnv_atomic_load_u32(&ready, LNV_ORDER_ACQUIRE) == 0u) {
                lnv_sleep_ns(100 * 1000ll);
            }
            lnv_atomic_store_u32(&go, 1u, LNV_ORDER_RELEASE);
            if ((round & 1u) != 0u) lnv_sleep_ns(1 * LNV_NS_PER_MS);
            lnv_single_instance_destroy(primary);
            lnv_thread_join(th);
            LNV_CHECK_EQ_INT(rw.res, LNV_OK);
        }
    }

    /* 8b. KI-2200: primary holds the instance lock for 250 ms after the listener has stopped
     *     answering; a concurrent acquire with forward_timeout_ms=1000 must keep retrying and
     *     take over as primary instead of failing with LNV_ERR_TIMEOUT. */
    {
        char app_id[64];
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvSingleInstance *primary = NULL;
        bool is_primary = false;
        SiRaceWorker_ rw;
        LnvThread *th = NULL;
        LnvAtomicU32 go, ready;

        lnv_atomic_store_u32(&go, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&ready, 0u, LNV_ORDER_RELAXED);
        snprintf(app_id, sizeof(app_id), "lnv.si.ki2200.%llu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull));
        sd.app_id = app_id;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
        LNV_REQUIRE(is_primary && primary != NULL);

        memset(&rw, 0, sizeof(rw));
        rw.app_id = app_id;
        rw.idx = 0u;
        rw.go = &go;
        rw.ready = &ready;
        lnv_si_set_destroy_delay_for_test_(250u);
        LNV_REQUIRE(lnv_thread_create(NULL, si_race_worker_fn_, &rw, "si-ki2200", &th) == LNV_OK);
        while (lnv_atomic_load_u32(&ready, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_sleep_ns(100 * 1000ll);
        }
        lnv_atomic_store_u32(&go, 1u, LNV_ORDER_RELEASE);
        lnv_single_instance_destroy(primary);
        lnv_si_set_destroy_delay_for_test_(0u);
        lnv_thread_join(th);
        LNV_CHECK_EQ_INT(rw.res, LNV_OK);
    }
    /* 9. Two single-instance handles attached to the same LnvPlatform (#1):
     *    attaching B must detach A so detaching A never clobbers B, and destroying the platform
     *    first must not leave a dangling pointer in A. */
    {
        char id_a[64], id_b[64];
        LnvSingleInstanceDesc sda = lnv_single_instance_desc_default();
        LnvSingleInstanceDesc sdb = lnv_single_instance_desc_default();
        LnvSingleInstance *ha = NULL, *hb = NULL, *sec = NULL;
        LnvPlatform *pa = NULL;
        LnvPlatformDesc pd2 = lnv_platform_desc_default();
        bool pa_pri = false, pb_pri = false, sec_pri = true;
        uint32_t got_open = 0u, iter;
        const char *farg[] = {"app", "from-b.txt"};

        snprintf(id_a, sizeof(id_a), "lnv.si.swap.a.%llu", (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull));
        snprintf(id_b, sizeof(id_b), "lnv.si.swap.b.%llu", (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull));
        sda.app_id = id_a;
        sdb.app_id = id_b;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sda, &ha, &pa_pri) == LNV_OK && pa_pri);
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sdb, &hb, &pb_pri) == LNV_OK && pb_pri);
        pd2.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd2, &pa) == LNV_OK);
        LNV_CHECK_OK(lnv_single_instance_attach_platform(ha, pa));
        LNV_CHECK_OK(lnv_single_instance_attach_platform(hb, pa));
        LNV_CHECK_OK(lnv_single_instance_attach_platform(ha, NULL));

        sdb.argc = 2;
        sdb.argv = farg;
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sdb, &sec, &sec_pri));
        LNV_CHECK(!sec_pri && sec == NULL);

        for (iter = 0u; iter < 50u && got_open == 0u; ++iter) {
            LnvEvent ev;
            while (lnv_platform_poll_event(pa, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES) got_open++;
            }
            if (got_open == 0u) lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(got_open, 1u);

        LNV_CHECK_OK(lnv_single_instance_attach_platform(hb, NULL));
        lnv_platform_destroy(pa);
        lnv_single_instance_destroy(hb);
        lnv_single_instance_destroy(ha);

        /* Also test destroying platform BEFORE detaching A and B (must not UAF in ASan). */
        sda.argc = 0; sda.argv = NULL;
        sdb.argc = 0; sdb.argv = NULL;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sda, &ha, &pa_pri) == LNV_OK && pa_pri);
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sdb, &hb, &pb_pri) == LNV_OK && pb_pri);
        LNV_REQUIRE(lnv_platform_create(ctx, &pd2, &pa) == LNV_OK);
        LNV_CHECK_OK(lnv_single_instance_attach_platform(ha, pa));
        LNV_CHECK_OK(lnv_single_instance_attach_platform(hb, pa));
        lnv_platform_destroy(pa);
        lnv_single_instance_destroy(ha);
        lnv_single_instance_destroy(hb);
    }

#if !defined(_WIN32)
    /* 10. Frozen primary socket backlog full (#4): client socket must be non-blocking so the 6th
     *     acquire returns LNV_ERR_TIMEOUT within forward_timeout_ms instead of hanging forever. */
    {
        char app_id[64], dir[96], sock_path[128], lock_path[128];
#if !defined(__APPLE__)
        char runtime_dir[] = "/tmp/lnv-si-XXXXXX"; /* not the user's own */
#endif
        int lfd, sfd, fill[5], k;
        struct sockaddr_un addr;
        size_t sl;
        uid_t uid = geteuid();
        pid_t pid;
        int64_t deadline;
        int status = 0;
        bool exited = false;

        snprintf(app_id, sizeof(app_id), "lnv.si.hang.%llu", (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull));
#if !defined(__APPLE__)
        LNV_REQUIRE(mkdtemp(runtime_dir) != NULL);
        (void)snprintf(dir, sizeof(dir), "%s/lunivect", runtime_dir);
#else
        (void)snprintf(dir, sizeof(dir), "/tmp/lnv-%u", (unsigned)uid);
#endif
        (void)mkdir(dir, 0700);
        LNV_REQUIRE(lnv_si_build_socket_path_for_test_(dir, app_id, (uint32_t)uid,
                                                       sizeof(addr.sun_path), sock_path, sizeof(sock_path)) == LNV_OK);
        sl = strlen(sock_path);
        LNV_REQUIRE(sl >= 5u && sl + 1u <= sizeof(lock_path));
        memcpy(lock_path, sock_path, sl - 4u);
        memcpy(lock_path + (sl - 4u), "lock", 5u);

        lfd = open(lock_path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        LNV_REQUIRE(lfd >= 0);
        LNV_REQUIRE(flock(lfd, LOCK_EX | LOCK_NB) == 0);
        (void)unlink(sock_path);
        sfd = socket(AF_UNIX, SOCK_STREAM, 0);
        LNV_REQUIRE(sfd >= 0);
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, sock_path, sl + 1u);
        LNV_REQUIRE(bind(sfd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0);
        LNV_REQUIRE(listen(sfd, 4) == 0);
        for (k = 0; k < 5; ++k) {
            fill[k] = socket(AF_UNIX, SOCK_STREAM, 0);
            LNV_REQUIRE(fill[k] >= 0);
            (void)fcntl(fill[k], F_SETFL, O_NONBLOCK);
            (void)connect(fill[k], (const struct sockaddr *)&addr, (socklen_t)sizeof(addr));
        }

        pid = fork();
        LNV_REQUIRE(pid >= 0);
        if (pid == 0) {
            LnvContext *cctx = NULL;
            LnvContextDesc ccd = lnv_context_desc_default();
            LnvSingleInstanceDesc csd = lnv_single_instance_desc_default();
            LnvSingleInstance *ch = NULL;
            bool cp = false;
            LnvResult cr;
#if !defined(__APPLE__)
            if (setenv("XDG_RUNTIME_DIR", runtime_dir, 1) != 0) _exit(4);
#endif
            if (lnv_context_create(&ccd, &cctx) != LNV_OK) _exit(2);
            csd.app_id = app_id;
            csd.forward_timeout_ms = 100u;
            cr = lnv_single_instance_acquire(cctx, &csd, &ch, &cp);
            if (ch != NULL) lnv_single_instance_destroy(ch);
            lnv_context_destroy(cctx);
            _exit(cr == LNV_ERR_TIMEOUT ? 0 : 3);
        }
        deadline = lnv_time_now_ns() + 1500ll * LNV_NS_PER_MS;
        while (lnv_time_now_ns() < deadline) {
            pid_t done = waitpid(pid, &status, WNOHANG);
            if (done == pid) { exited = true; break; }
            lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        if (!exited) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, &status, 0);
        }
        for (k = 0; k < 5; ++k) close(fill[k]);
        close(sfd);
        (void)unlink(sock_path);
        close(lfd);
        (void)unlink(lock_path);
#if !defined(__APPLE__)
        (void)rmdir(dir);
        (void)rmdir(runtime_dir);
#endif
        LNV_CHECK(exited && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
#endif

    /* 11. KI-1099: 4 concurrent IPC service slots (RFC-0032 §4) & exit no-drop guarantee.
     *     3 slow peers stalling without sending a full frame must not block a 4th normal forward;
     *     4 slow peers are evicted after the 500 ms read timeout; destroy returns promptly while
     *     slow peers are open and never drops a concurrent secondary launch. */
    {
        char app_id[64], ep[128];
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvSingleInstance *primary = NULL, *sec = NULL;
        LnvPlatform *sp = NULL;
        LnvPlatformDesc spd = lnv_platform_desc_default();
        bool is_primary = false, sec_primary = true;
        const char *av4[2] = {"prog", "fast-slot4.txt"};
        const char *av5[2] = {"prog", "after-evict.txt"};
        LnvEvent ev;
        uint32_t k, i;
        bool saw4 = false, saw5 = false;
        int64_t t0;
#if defined(_WIN32)
        WCHAR ep_w[128];
        HANDLE slow[4];
        for (k = 0u; k < 4u; ++k) slow[k] = INVALID_HANDLE_VALUE;
#else
        struct sockaddr_un addr;
        int slow[4];
        for (k = 0u; k < 4u; ++k) slow[k] = -1;
#endif

        snprintf(app_id, sizeof(app_id), "lnv.si.slots.%llu.%lu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
                 (unsigned long)(uintptr_t)&sd);
        sd.app_id = app_id;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
        LNV_REQUIRE(is_primary && primary != NULL);
        spd.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &spd, &sp) == LNV_OK);
        LNV_REQUIRE(lnv_single_instance_attach_platform(primary, sp) == LNV_OK);
        LNV_REQUIRE(lnv_si_get_endpoint_for_test_(primary, ep, sizeof(ep)));

#if defined(_WIN32)
        for (i = 0u; ep[i] != '\0' && i < 127u; ++i) ep_w[i] = (WCHAR)(unsigned char)ep[i];
        ep_w[i] = L'\0';
        for (k = 0u; k < 3u; ++k) {
            slow[k] = CreateFileW(ep_w, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                                  SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
            LNV_CHECK(slow[k] != INVALID_HANDLE_VALUE);
        }
#else
        memset(&addr, 0, sizeof(addr));
        addr.sun_family = AF_UNIX;
        memcpy(addr.sun_path, ep, strlen(ep) + 1u);
        for (k = 0u; k < 3u; ++k) {
            slow[k] = socket(AF_UNIX, SOCK_STREAM, 0);
            LNV_REQUIRE(slow[k] >= 0);
            LNV_CHECK(connect(slow[k], (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0);
        }
#endif
        lnv_sleep_ns(30 * LNV_NS_PER_MS);

        /* 11a. 4th normal secondary must succeed within 250 ms while 3 slow peers hold slots 0..2. */
        sd.argc = 2;
        sd.argv = av4;
        sd.working_dir = "/slot4";
        sd.forward_timeout_ms = 250u;
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &sec, &sec_primary));
        LNV_CHECK(!sec_primary && sec == NULL);
        for (i = 0u; i < 40u && !saw4; ++i) {
            while (lnv_platform_poll_event(sp, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 1u &&
                    strcmp(ev.u.open_files.paths[0], "fast-slot4.txt") == 0) {
                    saw4 = true;
                }
            }
            if (!saw4) lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        LNV_CHECK(saw4);

        for (k = 0u; k < 3u; ++k) {
#if defined(_WIN32)
            if (slow[k] != INVALID_HANDLE_VALUE) { CloseHandle(slow[k]); slow[k] = INVALID_HANDLE_VALUE; }
#else
            if (slow[k] >= 0) { close(slow[k]); slow[k] = -1; }
#endif
        }
        lnv_sleep_ns(30 * LNV_NS_PER_MS);

        /* 11b. All 4 slots saturated by silent slow peers -> evicted after 500 ms read timeout. */
        for (k = 0u; k < 4u; ++k) {
#if defined(_WIN32)
            slow[k] = CreateFileW(ep_w, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                                  SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
            LNV_CHECK(slow[k] != INVALID_HANDLE_VALUE);
#else
            slow[k] = socket(AF_UNIX, SOCK_STREAM, 0);
            LNV_REQUIRE(slow[k] >= 0);
            LNV_CHECK(connect(slow[k], (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) == 0);
#endif
        }
        lnv_sleep_ns(30 * LNV_NS_PER_MS);
        sd.argv = av5;
        sd.working_dir = "/evict";
        sd.forward_timeout_ms = 2000u;
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &sec, &sec_primary));
        LNV_CHECK(!sec_primary && sec == NULL);
        for (i = 0u; i < 40u && !saw5; ++i) {
            while (lnv_platform_poll_event(sp, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 1u &&
                    strcmp(ev.u.open_files.paths[0], "after-evict.txt") == 0) {
                    saw5 = true;
                }
            }
            if (!saw5) lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        LNV_CHECK(saw5);
        for (k = 0u; k < 4u; ++k) {
#if defined(_WIN32)
            if (slow[k] != INVALID_HANDLE_VALUE) { CloseHandle(slow[k]); slow[k] = INVALID_HANDLE_VALUE; }
#else
            if (slow[k] >= 0) { close(slow[k]); slow[k] = -1; }
#endif
        }

        /* 11c. Exit no-drop guarantee: 2 slow clients active while primary destroys concurrently
         *      with a new acquire -> destroy finishes promptly and the new acquire succeeds cleanly. */
        {
            SiRaceWorker_ rw;
            LnvThread *th = NULL;
            LnvAtomicU32 go, ready;
            lnv_atomic_store_u32(&go, 0u, LNV_ORDER_RELAXED);
            lnv_atomic_store_u32(&ready, 0u, LNV_ORDER_RELAXED);
            for (k = 0u; k < 2u; ++k) {
#if defined(_WIN32)
                slow[k] = CreateFileW(ep_w, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                                      SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
#else
                slow[k] = socket(AF_UNIX, SOCK_STREAM, 0);
                if (slow[k] >= 0) (void)connect(slow[k], (const struct sockaddr *)&addr, (socklen_t)sizeof(addr));
#endif
            }
            lnv_sleep_ns(20 * LNV_NS_PER_MS);
            memset(&rw, 0, sizeof(rw));
            rw.app_id = app_id;
            rw.idx = 7u;
            rw.go = &go;
            rw.ready = &ready;
            LNV_REQUIRE(lnv_thread_create(NULL, si_race_worker_fn_, &rw, "si-exit", &th) == LNV_OK);
            while (lnv_atomic_load_u32(&ready, LNV_ORDER_ACQUIRE) == 0u) lnv_sleep_ns(100 * 1000ll);
            lnv_atomic_store_u32(&go, 1u, LNV_ORDER_RELEASE);
            t0 = lnv_time_now_ns();
            lnv_single_instance_destroy(primary);
            LNV_CHECK((lnv_time_now_ns() - t0) < 500ll * LNV_NS_PER_MS);
            lnv_thread_join(th);
            LNV_CHECK_EQ_INT(rw.res, LNV_OK);
            for (k = 0u; k < 2u; ++k) {
#if defined(_WIN32)
                if (slow[k] != INVALID_HANDLE_VALUE) { CloseHandle(slow[k]); slow[k] = INVALID_HANDLE_VALUE; }
#else
                if (slow[k] >= 0) { close(slow[k]); slow[k] = -1; }
#endif
            }
        }
        lnv_platform_destroy(sp);
    }
#else
    /* Always-primary platforms (Android / iOS): consecutive acquires succeed as primary (N-f). */
    {
        LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
        LnvSingleInstance *h1 = NULL, *h2 = NULL;
        bool p1 = false, p2 = false;
        sd.app_id = "lnv.si.always_primary";
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &h1, &p1));
        LNV_CHECK(p1 && h1 != NULL);
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &h2, &p2));
        LNV_CHECK(p2 && h2 != NULL && h2 != h1);
        lnv_single_instance_destroy(h2);
        lnv_single_instance_destroy(h1);
    }
#endif

    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct LiveDestroyCtx_ {
    LnvContext *ctx;
    int calls;
    char err_msg[256];
} LiveDestroyCtx_;

static void live_destroy_cb_(void *user, LnvPlatform *p, uint32_t window_id)
{
    LiveDestroyCtx_ *c = (LiveDestroyCtx_ *)user;
    const char *msg;
    LNV_UNUSED(window_id);
    c->calls++;
    lnv_platform_destroy(p);
    msg = lnv_context_last_error(c->ctx);
    (void)snprintf(c->err_msg, sizeof(c->err_msg), "%s", msg != NULL ? msg : "");
}

static void test_host_destroy_in_live_resize(void)
{
    LnvTrackingAllocator tr;
    LnvContext *ctx = NULL;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LiveDestroyCtx_ ldc;
    LnvAllocStats ast;

    LNV_CHECK_OK(lnv_tracking_allocator_init(&tr, NULL));
    cd.allocator = &tr.iface;
    LNV_CHECK_OK(lnv_context_create(&cd, &ctx));
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.title = "live-resize-guard";
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x1234; /* never dereferenced */
    LNV_CHECK_OK(lnv_platform_window_create(p, &wd, &w));

    memset(&ldc, 0, sizeof(ldc));
    ldc.ctx = ctx;
    LNV_CHECK_OK(lnv_platform_set_live_resize_callback(p, live_destroy_cb_, &ldc));
    lnv_platform_live_resize_(p, w);
    LNV_CHECK_EQ_INT(ldc.calls, 1);
    LNV_CHECK(strstr(ldc.err_msg, "live resize") != NULL);
    /* Platform must still be alive and cleanly destroyable afterwards. */
    (void)lnv_platform_set_live_resize_callback(p, NULL, NULL);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &ast);
    LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
    lnv_tracking_allocator_destroy(&tr);
}

typedef struct B4ThreadArgs_ {
    LnvPlatform *p;
    LnvPlatformWindow *w;
    uint32_t wid;
    LnvResult r_surface;
    LnvResult r_size;
    LnvResult r_cursor;
    LnvResult r_orient;
    LnvResult r_haptic;
    LnvPlatformWindow *from_id;
} B4ThreadArgs_;

static void b4_worker_fn_(void *user)
{
    B4ThreadArgs_ *a = (B4ThreadArgs_ *)user;
    LnvNativeSurface ns;
    memset(&ns, 0, sizeof(ns));
    a->r_surface = lnv_platform_window_native_surface(a->w, &ns);
    a->r_size = lnv_platform_window_set_size(a->w, 0, 0);
    a->r_cursor = lnv_platform_window_set_cursor(a->w, (LnvSystemCursor)LNV_CURSOR_COUNT);
    a->r_orient = lnv_platform_window_set_preferred_orientation(
        a->w, (LnvScreenOrientation)(LNV_ORIENTATION_SENSOR_LANDSCAPE + 1));
    a->r_haptic = lnv_platform_window_trigger_haptic(a->w, (LnvHapticKind)(LNV_HAPTIC_ERROR + 1));
    a->from_id = lnv_platform_window_from_id(a->p, a->wid);
}

static LnvResult b4_destroy_reinit_locales_(void *user, LnvStrBuf *out, uint32_t *out_count)
{
    LNV_UNUSED(user);
    LNV_UNUSED(out_count);
    lnv_strbuf_destroy(out);
    lnv_strbuf_init(out, NULL);
    return LNV_OK;
}

static void test_host_b4_platform_fixes(void)
{
    /* 41#4: queue compaction bounds memory under alternating push-1 / poll-1. */
    {
        LnvTrackingAllocator tr;
        LnvAllocStats ast;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvContext *ctx = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatform *p = NULL;
        LnvEvent ev;
        uint32_t i;
        lnv_tracking_allocator_init(&tr, NULL);
        cd.allocator = &tr.iface;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_KEY_DOWN;
        LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
        LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
        for (i = 0u; i < 5000u; ++i) {
            LnvEvent out;
            LNV_REQUIRE(lnv_platform_poll_event(p, &out));
            LNV_CHECK_OK(lnv_platform_push_event(p, &ev));
        }
        lnv_tracking_allocator_stats(&tr, &ast);
        LNV_CHECK(ast.peak_bytes < 64u * 1024u);
        LNV_CHECK(ast.live_bytes < 64u * 1024u);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &ast);
        LNV_CHECK_EQ_U64(ast.live_bytes, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }

    /* 41#12 & 41#15: thread checks on native_surface/set_size and get_insets returned size. */
    {
        HostFx f;
        LnvPlatformWindow *w;
        LnvThread *t = NULL;
        B4ThreadArgs_ args;
        unsigned char ibuf[sizeof(LnvWindowInsets) + 16u];
        LnvWindowInsets *ins = (LnvWindowInsets *)(void *)ibuf;
        LNV_REQUIRE(hfx_init(&f, true));
        w = host_window(&f, 100, 100, 1.0f);
        LNV_REQUIRE(w != NULL);
        memset(&args, 0, sizeof(args));
        args.p = f.p;
        args.w = w;
        args.wid = lnv_platform_window_id(w);
        LNV_REQUIRE(lnv_platform_window_from_id(f.p, args.wid) == w);
        LNV_REQUIRE(lnv_thread_create(NULL, b4_worker_fn_, &args, "b4-thr", &t) == LNV_OK);
        lnv_thread_join(t);
        LNV_CHECK_EQ_INT(args.r_surface, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(args.r_size, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(args.r_cursor, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(args.r_orient, LNV_ERR_WRONG_THREAD);
        LNV_CHECK_EQ_INT(args.r_haptic, LNV_ERR_WRONG_THREAD);
        LNV_CHECK(args.from_id == NULL);

        /* KI-1047: native_lost liveness check runs before argument range validation. */
        w->native_lost = true;
        LNV_CHECK_EQ_INT(lnv_platform_window_set_cursor(w, (LnvSystemCursor)LNV_CURSOR_COUNT), LNV_ERR_IO);
        LNV_CHECK_EQ_INT(lnv_platform_window_set_preferred_orientation(
                             w, (LnvScreenOrientation)(LNV_ORIENTATION_SENSOR_LANDSCAPE + 1)),
                         LNV_ERR_IO);
        LNV_CHECK_EQ_INT(lnv_platform_window_trigger_haptic(w, (LnvHapticKind)(LNV_HAPTIC_ERROR + 1)), LNV_ERR_IO);
        w->native_lost = false;

        memset(ibuf, 0, sizeof(ibuf));
        ins->size = (uint32_t)sizeof(ibuf);
        LNV_CHECK_OK(lnv_platform_window_get_insets(w, ins));
        LNV_CHECK_EQ_U64(ins->size, sizeof(LnvWindowInsets));

        lnv_platform_window_destroy(w);
        lnv_platform_destroy(f.p);
        lnv_context_destroy(f.ctx);
    }

    /* 41#17: BCP-47 extension casing, extlang script insertion order, case-insensitive dedup. */
    {
        LnvStrBuf sb;
        size_t app = 0u, plen = 0u;
        uint32_t cnt = 0u;
        char pbuf[LNV_LOCALE_TAG_MAX_LEN];
        lnv_strbuf_init(&sb, NULL);
        LNV_CHECK_OK(lnv_locale_append_unique_bcp47_(&sb, 0u, &app, &cnt, "en-US-u-ca-gregory", false));
        LNV_CHECK_EQ_U64(cnt, 1u);
        LNV_CHECK(strcmp(sb.data, "en-US-u-ca-gregory") == 0);
        lnv_strbuf_destroy(&sb);

        app = 0u; cnt = 0u;
        lnv_strbuf_init(&sb, NULL);
        LNV_CHECK_OK(lnv_locale_append_unique_bcp47_(&sb, 0u, &app, &cnt, "en-US", true));
        LNV_CHECK_OK(lnv_locale_append_unique_bcp47_(&sb, 0u, &app, &cnt, "en-us", true));
        LNV_CHECK_EQ_U64(cnt, 1u);
        lnv_strbuf_destroy(&sb);

        LNV_CHECK(lnv_locale_posix_to_bcp47_("ar_arb_SY@latin", pbuf, &plen));
        LNV_CHECK(strcmp(pbuf, "ar-arb-Latn-SY") == 0);
    }

    /* 41#20: host callback destroying/re-initing buffer cannot corrupt caller's LnvStrBuf. */
    {
        LnvContext *ctx = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatformHostServices hs;
        LnvPlatform *p = NULL;
        LnvStrBuf sb;
        uint32_t cnt = 0u;
        LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
        hs = lnv_platform_host_services_init();
        hs.get_preferred_locales = b4_destroy_reinit_locales_;
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        pd.host = &hs;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        lnv_strbuf_init(&sb, NULL);
        LNV_CHECK_OK(lnv_strbuf_append(&sb, lnv_str_make("seed\0", 5u)));
        LNV_CHECK_EQ_INT(lnv_platform_preferred_locales(p, &sb, &cnt), LNV_ERR_IO);
        LNV_CHECK(sb.len <= sb.capacity);
        LNV_CHECK(sb.len == 5u);
        lnv_strbuf_destroy(&sb);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
    }

    /* 41#6 (review #4): drag_finish_ records last_completed_drag_id so a duplicate host complete is dropped. */
    {
        HostFx f;
        LnvEvent ev;
        uint64_t did = 777ull;
        LNV_REQUIRE(hfx_init(&f, false));
        f.p->active_drag_id = did;
        f.p->active_drag_complete_emitted = false;
        lnv_platform_drag_finish_(f.p, did, LNV_DRAG_ACTION_COPY, LNV_OK, true);
        LNV_CHECK_EQ_U64(f.p->last_completed_drag_id, did);
        LNV_CHECK(lnv_platform_poll_event(f.p, &ev) && ev.type == LNV_EVENT_DRAG_OUT_COMPLETE);
        memset(&ev, 0, sizeof(ev));
        ev.type = LNV_EVENT_DRAG_OUT_COMPLETE;
        ev.u.drag_out.drag_id = did;
        LNV_CHECK_OK(lnv_platform_push_event(f.p, &ev));
        LNV_CHECK(!lnv_platform_poll_event(f.p, &ev));
        lnv_platform_destroy(f.p);
        lnv_context_destroy(f.ctx);
    }

    /* 41#16 (review #5): shared image/bmp header validation rejects corrupt payloads on all platforms. */
    {
        uint8_t bad_bmp[16] = {'X', 'X', 0};
        uint32_t bi = 0u;
        size_t pref = 0u, off = 0u;
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(bad_bmp, sizeof(bad_bmp), &bi, &pref, &off, NULL), LNV_ERR_INVALID_DATA);
        LNV_CHECK_EQ_INT(lnv_clip_bmp_inspect_(NULL, 0u, &bi, &pref, &off, NULL), LNV_ERR_INVALID_DATA);
    }
}

#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_PLATFORM_SDL3)
#  include "dbus_linux_internal.h"
#  include <fcntl.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <sys/stat.h>
#  include <sys/un.h>
#  include <unistd.h>
typedef struct FakePortalCase_ {
    int mode; /* 0=std reduced-motion, 1=gnome fallback reduce, 2=gnome fallback enabled, 3=hang, 4=sleep */
    bool emit_change_on_first;
    bool emitted;
    LnvAtomicU32 entered;
} FakePortalCase_;

static LnvLinuxPortalFakeKind_ fake_portal_on_read_(void *user, const char *ns, const char *key,
                                                    uint32_t *out_u32, double out_rgb[3],
                                                    bool *out_emit_change)
{
    FakePortalCase_ *fc = (FakePortalCase_ *)user;
    LNV_UNUSED(out_rgb);
    if (fc->emit_change_on_first && !fc->emitted) {
        fc->emitted = true;
        *out_emit_change = true;
    }
    if (fc->mode == 4) {
        lnv_atomic_store_u32(&fc->entered, 1u, LNV_ORDER_RELEASE);
        lnv_sleep_ns(40 * LNV_NS_PER_MS);
        lnv_atomic_store_u32(&fc->entered, 2u, LNV_ORDER_RELEASE);
        return LNV_PORTAL_FAKE_ERROR_;
    }
    if (fc->mode == 3) {
        return LNV_PORTAL_FAKE_HANG_;
    }
    if (strcmp(ns, "org.freedesktop.appearance") == 0 && strcmp(key, "reduced-motion") == 0) {
        if (fc->mode == 0) {
            *out_u32 = 1u;
            return LNV_PORTAL_FAKE_UINT32_;
        }
        return LNV_PORTAL_FAKE_ERROR_;
    }
    if (strcmp(ns, "org.gnome.desktop.interface") == 0 && strcmp(key, "enable-animations") == 0) {
        *out_u32 = (fc->mode == 1) ? 0u : 1u;
        return LNV_PORTAL_FAKE_BOOL_;
    }
    if (strcmp(ns, "org.freedesktop.appearance") == 0 && strcmp(key, "contrast") == 0) {
        *out_u32 = 1u;
        return LNV_PORTAL_FAKE_UINT32_;
    }
    return LNV_PORTAL_FAKE_ERROR_;
}

static void test_host_linux_fake_dbus_sysprefs(void)
{
    HostFx f;
    LNV_REQUIRE(hfx_init(&f, false));

    /* A. Standard org.freedesktop.appearance/reduced-motion = 1 wins; GNOME fallback is NOT queried;
     *    SettingChanged signal buffered during a read is preserved for drain. */
    {
        FakePortalCase_ fc;
        LnvLinuxPortalFakeState_ fs;
        LnvSystemPrefs sp;
        void *st;
        memset(&fc, 0, sizeof(fc));
        fc.mode = 0;
        fc.emit_change_on_first = true;
        memset(&fs, 0, sizeof(fs));
        fs.on_read = fake_portal_on_read_;
        fs.user = &fc;
        st = lnv_linux_system_prefs_create_fake_for_test_(f.p, &fs, 500, false);
        LNV_REQUIRE(st != NULL);
        LNV_CHECK(lnv_linux_system_prefs_refresh_for_test_(st));
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&fs.read_count, LNV_ORDER_ACQUIRE), 4u);
        sp = lnv_system_prefs_default();
        LNV_CHECK_OK(lnv_linux_system_prefs_query_(st, &sp));
        LNV_CHECK((sp.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u);
        LNV_CHECK(sp.reduced_motion);
        LNV_CHECK((sp.known_mask & LNV_SYS_PREF_HIGH_CONTRAST_KNOWN) != 0u);
        LNV_CHECK(sp.high_contrast);
        LNV_CHECK(lnv_linux_system_prefs_take_dirty_(st));
        LNV_CHECK(lnv_linux_system_prefs_drain_for_test_(st));
        lnv_linux_system_prefs_destroy_(f.p, st);
    }

    /* B. Missing standard reduced-motion falls back to org.gnome.desktop.interface/enable-animations. */
    {
        int m;
        for (m = 1; m <= 2; ++m) {
            FakePortalCase_ fc;
            LnvLinuxPortalFakeState_ fs;
            LnvSystemPrefs sp;
            void *st;
            memset(&fc, 0, sizeof(fc));
            fc.mode = m;
            memset(&fs, 0, sizeof(fs));
            fs.on_read = fake_portal_on_read_;
            fs.user = &fc;
            st = lnv_linux_system_prefs_create_fake_for_test_(f.p, &fs, 500, false);
            LNV_REQUIRE(st != NULL);
            LNV_CHECK(lnv_linux_system_prefs_refresh_for_test_(st));
            LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&fs.read_count, LNV_ORDER_ACQUIRE), 5u);
            sp = lnv_system_prefs_default();
            LNV_CHECK_OK(lnv_linux_system_prefs_query_(st, &sp));
            LNV_CHECK((sp.known_mask & LNV_SYS_PREF_REDUCED_MOTION_KNOWN) != 0u);
            LNV_CHECK(sp.reduced_motion == (m == 1));
            lnv_linux_system_prefs_destroy_(f.p, st);
        }
    }

    /* C. Portal hang times out on the FIRST read and aborts the round (does NOT do 4-5 serial timeouts). */
    {
        FakePortalCase_ fc;
        LnvLinuxPortalFakeState_ fs;
        void *st;
        int64_t t0, elapsed_ns;
        memset(&fc, 0, sizeof(fc));
        fc.mode = 3;
        memset(&fs, 0, sizeof(fs));
        fs.on_read = fake_portal_on_read_;
        fs.user = &fc;
        st = lnv_linux_system_prefs_create_fake_for_test_(f.p, &fs, 120, false);
        LNV_REQUIRE(st != NULL);
        t0 = lnv_time_now_ns();
        LNV_CHECK(!lnv_linux_system_prefs_refresh_for_test_(st));
        elapsed_ns = lnv_time_now_ns() - t0;
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&fs.read_count, LNV_ORDER_ACQUIRE), 1u);
        LNV_CHECK(elapsed_ns < 500000000ll);
        lnv_linux_system_prefs_destroy_(f.p, st);
    }

    /* D. Background thread blocked in a 2 s hanging portal read wakes and joins within 500 ms on destroy. */
    {
        FakePortalCase_ fc;
        LnvLinuxPortalFakeState_ fs;
        void *st;
        int64_t t0, destroy_ns;
        uint32_t waited = 0u;
        memset(&fc, 0, sizeof(fc));
        fc.mode = 3;
        memset(&fs, 0, sizeof(fs));
        fs.on_read = fake_portal_on_read_;
        fs.user = &fc;
        st = lnv_linux_system_prefs_create_fake_for_test_(f.p, &fs, 2000, true);
        LNV_REQUIRE(st != NULL);
        while (lnv_atomic_load_u32(&fs.read_count, LNV_ORDER_ACQUIRE) == 0u && waited < 200u) {
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
            waited++;
        }
        LNV_CHECK(lnv_atomic_load_u32(&fs.read_count, LNV_ORDER_ACQUIRE) >= 1u);
        t0 = lnv_time_now_ns();
        lnv_linux_system_prefs_destroy_(f.p, st);
        destroy_ns = lnv_time_now_ns() - t0;
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&fs.read_count, LNV_ORDER_ACQUIRE), 1u);
        LNV_CHECK(destroy_ns < 500000000ll);
    }

    /* E. Shared-bus teardown while worker callback is in flight must not UAF/race (PR #398 item 1). */
    {
        FakePortalCase_ fc;
        LnvLinuxPortalFakeState_ fs;
        LnvLinuxDBus_ *bus = NULL;
        void *fake_conn = NULL;
        void *st;
        uint32_t waited = 0u;
        memset(&fc, 0, sizeof(fc));
        fc.mode = 4;
        memset(&fs, 0, sizeof(fs));
        fs.on_read = fake_portal_on_read_;
        fs.user = &fc;
        st = lnv_linux_system_prefs_create_shared_fake_for_test_(f.p, &fs, 2000, &bus, &fake_conn);
        LNV_REQUIRE(st != NULL && bus != NULL && fake_conn != NULL);
        while (lnv_atomic_load_u32(&fc.entered, LNV_ORDER_ACQUIRE) == 0u && waited < 200u) {
            lnv_sleep_ns(1 * LNV_NS_PER_MS);
            waited++;
        }
        LNV_CHECK(lnv_atomic_load_u32(&fc.entered, LNV_ORDER_ACQUIRE) == 1u);
        lnv_linux_system_prefs_destroy_(f.p, st);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&fc.entered, LNV_ORDER_ACQUIRE), 2u);
        lnv_linux_dbus_destroy_(f.p, bus);
        lnv_linux_system_prefs_free_fake_conn_for_test_(f.p, fake_conn);
    }

    lnv_platform_destroy(f.p);
    lnv_context_destroy(f.ctx);
}

typedef struct DiscFakeConn_ {
    LnvAtomicU32 rw_calls;
    LnvAtomicU32 fail_rw;
    int fake_fd;
    LnvAtomicU64 bus_ptr;
    bool wake_on_rw;
} DiscFakeConn_;

static int disc_rw_(LnvDBusConnection_ *conn, int timeout_ms)
{
    DiscFakeConn_ *c = (DiscFakeConn_ *)conn;
    uint32_t n = lnv_atomic_fetch_add_u32(&c->rw_calls, 1u, LNV_ORDER_ACQ_REL) + 1u;
    LNV_UNUSED(timeout_ms);
    if (lnv_atomic_load_u32(&c->fail_rw, LNV_ORDER_ACQUIRE) != 0u) return 0;
    if (c->wake_on_rw && n == 1u) {
        LnvLinuxDBus_ *b = (LnvLinuxDBus_ *)(uintptr_t)lnv_atomic_load_u64(&c->bus_ptr, LNV_ORDER_ACQUIRE);
        if (b != NULL) lnv_linux_dbus_wake_(b);
    }
    return 1;
}

static LnvDBusMessage_ *disc_pop_(LnvDBusConnection_ *conn)
{
    LNV_UNUSED(conn);
    return NULL;
}

static int disc_get_fd_(LnvDBusConnection_ *conn, int *fd)
{
    DiscFakeConn_ *c = (DiscFakeConn_ *)conn;
    if (fd != NULL) *fd = c->fake_fd;
    return c->fake_fd >= 0 ? 1 : 0;
}

static void disc_task_noop_(LnvLinuxDBus_ *bus, void *ctx)
{
    LNV_UNUSED(bus);
    LNV_UNUSED(ctx);
}

static void disc_task_free_(const LnvAllocator *a, void *ctx)
{
    LnvAtomicU32 *freed = (LnvAtomicU32 *)ctx;
    LNV_UNUSED(a);
    lnv_atomic_fetch_add_u32(freed, 1u, LNV_ORDER_ACQ_REL);
}

typedef struct MprisOomFake_ {
    int open_calls;
    int fail_at_open;
    int open_depth;
    int bad_appends;
    int bad_closes;
    int abandons;
    int sends;
    int unrefs;
} MprisOomFake_;

static MprisOomFake_ g_mpris_oom_;
static int g_mpris_oom_dummy_msg_;

static LnvDBusMessage_ *moom_new_sig_(const char *p, const char *i, const char *n)
{
    LNV_UNUSED(p); LNV_UNUSED(i); LNV_UNUSED(n);
    return (LnvDBusMessage_ *)&g_mpris_oom_dummy_msg_;
}
static void moom_unref_(LnvDBusMessage_ *m) { LNV_UNUSED(m); g_mpris_oom_.unrefs++; }
static int moom_send_(LnvDBusConnection_ *c, LnvDBusMessage_ *m, uint32_t *s)
{
    LNV_UNUSED(c); LNV_UNUSED(m); LNV_UNUSED(s);
    g_mpris_oom_.sends++;
    return 1;
}
static void moom_init_append_(LnvDBusMessage_ *m, LnvDBusMessageIter_ *it)
{
    LNV_UNUSED(m);
    memset(it, 0, sizeof(*it));
    it->dummy4 = 1; /* root iter always open */
}
static int moom_open_(LnvDBusMessageIter_ *p, int type, const char *sig, LnvDBusMessageIter_ *sub)
{
    LNV_UNUSED(type); LNV_UNUSED(sig);
    if (p->dummy4 != 1) { g_mpris_oom_.bad_appends++; return 0; }
    g_mpris_oom_.open_calls++;
    if (g_mpris_oom_.fail_at_open > 0 && g_mpris_oom_.open_calls == g_mpris_oom_.fail_at_open) {
        sub->dummy4 = 0;
        return 0;
    }
    sub->dummy4 = 1;
    g_mpris_oom_.open_depth++;
    return 1;
}
static int moom_append_(LnvDBusMessageIter_ *it, int type, const void *val)
{
    LNV_UNUSED(type); LNV_UNUSED(val);
    if (it->dummy4 != 1) { g_mpris_oom_.bad_appends++; return 0; }
    return 1;
}
static int moom_close_(LnvDBusMessageIter_ *p, LnvDBusMessageIter_ *sub)
{
    LNV_UNUSED(p);
    if (sub->dummy4 != 1) { g_mpris_oom_.bad_closes++; return 0; }
    sub->dummy4 = 0;
    g_mpris_oom_.open_depth--;
    return 1;
}
static void moom_abandon_(LnvDBusMessageIter_ *p, LnvDBusMessageIter_ *sub)
{
    LNV_UNUSED(p);
    if (sub->dummy4 != 1) { g_mpris_oom_.bad_closes++; return; }
    sub->dummy4 = 0;
    g_mpris_oom_.open_depth--;
    g_mpris_oom_.abandons++;
}

/* A peer that floods the connection while a call waits for its answer: what is kept for later has an end. */
#define FLOOD_MESSAGES_ 5000
static int g_flood_msgs_[FLOOD_MESSAGES_ + 1];
static int g_flood_next_;
static int g_flood_unrefs_;
static LnvDBusMessage_ *flood_pop_(LnvDBusConnection_ *conn)
{
    LNV_UNUSED(conn);
    return g_flood_next_ <= FLOOD_MESSAGES_ ? (LnvDBusMessage_ *)&g_flood_msgs_[g_flood_next_++] : NULL;
}
static uint32_t flood_serial_(LnvDBusMessage_ *m) { return m == (LnvDBusMessage_ *)&g_flood_msgs_[FLOOD_MESSAGES_] ? 7u : 0u; }
static int flood_send_(LnvDBusConnection_ *conn, LnvDBusMessage_ *m, uint32_t *serial)
{
    LNV_UNUSED(conn);
    LNV_UNUSED(m);
    if (serial != NULL) *serial = 7u;
    return 1;
}
static void flood_unref_(LnvDBusMessage_ *m) { LNV_UNUSED(m); g_flood_unrefs_++; }

static void test_host_linux_dbus_flood_during_a_call(void)
{
    HostFx f;
    LnvDBusApi_ api;
    DiscFakeConn_ dc;
    LnvLinuxDBus_ *bus;
    LnvDBusMessage_ *m;
    bool aborted = true;
    int kept = 0;

    LNV_REQUIRE(hfx_init(&f, false));
    memset(&api, 0, sizeof(api));
    api.conn_read_write = disc_rw_;
    api.conn_pop_message = flood_pop_;
    api.conn_get_unix_fd = disc_get_fd_;
    api.conn_send = flood_send_;
    api.msg_get_reply_serial = flood_serial_;
    api.msg_unref = flood_unref_;
    memset(&dc, 0, sizeof(dc));
    dc.fake_fd = -1;
    g_flood_next_ = 0;
    g_flood_unrefs_ = 0;
    bus = lnv_linux_dbus_create_fake_for_test_(f.p, &api, (LnvDBusConnection_ *)&dc, 200, false);
    LNV_REQUIRE(bus != NULL);
    m = lnv_linux_dbus_call_(bus, (LnvDBusMessage_ *)&g_flood_msgs_[0], 2000, &aborted);
    LNV_CHECK(m == (LnvDBusMessage_ *)&g_flood_msgs_[FLOOD_MESSAGES_] && !aborted);
    while ((m = lnv_linux_dbus_pop_msg_for_test_(bus)) != NULL) {
        LNV_CHECK(m == (LnvDBusMessage_ *)&g_flood_msgs_[kept]);   /* the first ones, in order */
        kept++;
    }
    LNV_CHECK_EQ_INT(kept, 1024);
    LNV_CHECK_EQ_INT(g_flood_unrefs_, FLOOD_MESSAGES_ - 1024);
    lnv_linux_dbus_destroy_(f.p, bus);
    lnv_platform_destroy(f.p);
    lnv_context_destroy(f.ctx);
}

/* A handler that makes a call of its own, like the one of the system settings: a task that is posted and a message that comes while it
 * waits for the answer have to be done right after it, without anything else waking the thread (KI-2413). */
typedef struct SwallowFx_ {
    LnvAtomicU32 task_ran;
    LnvAtomicU32 late_seen;
    LnvAtomicU32 in_call;
    LnvAtomicU32 answered;
    int pops;            /* worker only: how often the running call has looked for messages */
    int msgs[4];         /* 0: what starts the handler, 1: the call, 2: its answer, 3: a message that comes before the answer */
} SwallowFx_;
static SwallowFx_ g_swallow_;
static LnvAtomicU32 g_swallow_first_;

static LnvDBusMessage_ *swallow_pop_(LnvDBusConnection_ *conn)
{
    LNV_UNUSED(conn);
    if (lnv_atomic_load_u32(&g_swallow_.in_call, LNV_ORDER_ACQUIRE) == 0u) {
        return lnv_atomic_exchange_u32(&g_swallow_first_, 0u, LNV_ORDER_ACQ_REL) != 0u ? (LnvDBusMessage_ *)&g_swallow_.msgs[0] : NULL;
    }
    switch (g_swallow_.pops++) {
    case 1: return (LnvDBusMessage_ *)&g_swallow_.msgs[3];
    case 2: return (LnvDBusMessage_ *)&g_swallow_.msgs[2];
    default: return NULL;    /* the first look finds nothing, so that the call goes to sleep and takes the wake-up */
    }
}
static uint32_t swallow_serial_(LnvDBusMessage_ *m) { return m == (LnvDBusMessage_ *)&g_swallow_.msgs[2] ? 7u : 0u; }
static void swallow_unref_(LnvDBusMessage_ *m) { LNV_UNUSED(m); }
static void swallow_task_(LnvLinuxDBus_ *bus, void *ctx)
{
    LNV_UNUSED(bus);
    LNV_UNUSED(ctx);
    lnv_atomic_store_u32(&g_swallow_.task_ran, 1u, LNV_ORDER_RELEASE);
}
static void swallow_on_message_(LnvLinuxDBus_ *bus, void *ctx, LnvDBusMessage_ *msg)
{
    bool aborted = true;
    LNV_UNUSED(ctx);
    if (msg == (LnvDBusMessage_ *)&g_swallow_.msgs[3]) lnv_atomic_store_u32(&g_swallow_.late_seen, 1u, LNV_ORDER_RELEASE);
    if (msg != (LnvDBusMessage_ *)&g_swallow_.msgs[0]) return;
    g_swallow_.pops = 0;
    lnv_atomic_store_u32(&g_swallow_.in_call, 1u, LNV_ORDER_RELEASE);
    if (lnv_linux_dbus_post_task_(bus, swallow_task_, NULL, NULL) == LNV_OK &&
        lnv_linux_dbus_call_(bus, (LnvDBusMessage_ *)&g_swallow_.msgs[1], 2000, &aborted) == (LnvDBusMessage_ *)&g_swallow_.msgs[2] &&
        !aborted) {
        lnv_atomic_store_u32(&g_swallow_.answered, 1u, LNV_ORDER_RELEASE);
    }
    lnv_atomic_store_u32(&g_swallow_.in_call, 0u, LNV_ORDER_RELEASE);
}

static void test_host_linux_dbus_wake_during_a_call(void)
{
    HostFx f;
    LnvDBusApi_ api;
    DiscFakeConn_ dc;
    LnvDBusClientHooks_ hooks;
    LnvLinuxDBus_ *bus;
    int quiet[2] = {-1, -1};    /* a descriptor on which nothing ever comes: only the wake-up ends a wait */
    int tries;

    LNV_REQUIRE(hfx_init(&f, false));
    LNV_REQUIRE(pipe(quiet) == 0);
    memset(&api, 0, sizeof(api));
    api.conn_read_write = disc_rw_;
    api.conn_pop_message = swallow_pop_;
    api.conn_get_unix_fd = disc_get_fd_;
    api.conn_send = flood_send_;
    api.msg_get_reply_serial = swallow_serial_;
    api.msg_unref = swallow_unref_;
    memset(&dc, 0, sizeof(dc));
    dc.fake_fd = quiet[0];
    memset(&g_swallow_, 0, sizeof(g_swallow_));
    lnv_atomic_store_u32(&g_swallow_first_, 0u, LNV_ORDER_RELEASE);
    bus = lnv_linux_dbus_create_fake_for_test_(f.p, &api, (LnvDBusConnection_ *)&dc, 200, true);
    LNV_REQUIRE(bus != NULL);
    memset(&hooks, 0, sizeof(hooks));
    hooks.on_message = swallow_on_message_;
    lnv_linux_dbus_set_client_(bus, 0u, &hooks);
    lnv_sleep_ns(50 * LNV_NS_PER_MS);    /* the thread is asleep again: the next wake-up is the only one */
    lnv_atomic_store_u32(&g_swallow_first_, 1u, LNV_ORDER_RELEASE);
    lnv_linux_dbus_wake_(bus);
    for (tries = 0; tries < 400 && (lnv_atomic_load_u32(&g_swallow_.task_ran, LNV_ORDER_ACQUIRE) == 0u ||
                                    lnv_atomic_load_u32(&g_swallow_.late_seen, LNV_ORDER_ACQUIRE) == 0u); ++tries) {
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_INT((int)lnv_atomic_load_u32(&g_swallow_.answered, LNV_ORDER_ACQUIRE), 1);
    LNV_CHECK_EQ_INT((int)lnv_atomic_load_u32(&g_swallow_.task_ran, LNV_ORDER_ACQUIRE), 1);
    LNV_CHECK_EQ_INT((int)lnv_atomic_load_u32(&g_swallow_.late_seen, LNV_ORDER_ACQUIRE), 1);
    lnv_linux_dbus_destroy_(f.p, bus);
    close(quiet[0]);
    close(quiet[1]);
    lnv_platform_destroy(f.p);
    lnv_context_destroy(f.ctx);
}

static void test_host_linux_dbus_disconnect_and_name(void)
{
    HostFx f;
    LnvDBusApi_ api;
    DiscFakeConn_ dc;
    LnvLinuxDBus_ *bus;
    LnvAtomicU32 freed;
    int tries;
    char bname[280];

    LNV_REQUIRE(hfx_init(&f, false));
    memset(&api, 0, sizeof(api));
    api.conn_read_write = disc_rw_;
    api.conn_pop_message = disc_pop_;
    api.conn_get_unix_fd = disc_get_fd_;

    /* A. conn_read_write == 0 marks bus FAILED and rejects/frees subsequent tasks immediately. */
    memset(&dc, 0, sizeof(dc));
    dc.fake_fd = -1;
    lnv_atomic_store_u32(&dc.fail_rw, 1u, LNV_ORDER_RELEASE);
    bus = lnv_linux_dbus_create_fake_for_test_(f.p, &api, (LnvDBusConnection_ *)&dc, 200, true);
    LNV_REQUIRE(bus != NULL);
    for (tries = 0; tries < 50 && lnv_linux_dbus_state_(bus) != LNV_DBUS_STATE_FAILED_; ++tries) {
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    LNV_CHECK_EQ_INT((int)lnv_linux_dbus_state_(bus), (int)LNV_DBUS_STATE_FAILED_);
    lnv_atomic_store_u32(&freed, 0u, LNV_ORDER_RELEASE);
    LNV_CHECK_EQ_INT(lnv_linux_dbus_post_task_(bus, disc_task_noop_, disc_task_free_, &freed), LNV_ERR_IO);
    LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&freed, LNV_ORDER_ACQUIRE), 1u);
    lnv_linux_dbus_destroy_(f.p, bus);

    /* B. POLLNVAL on dbus_fd alongside simultaneous wake pipe must exit immediately (no spin). */
    {
        memset(&dc, 0, sizeof(dc));
        dc.fake_fd = 99999; /* guaranteed unallocated fd -> POLLNVAL on poll() */
        dc.wake_on_rw = true;
        bus = lnv_linux_dbus_create_fake_for_test_(f.p, &api, (LnvDBusConnection_ *)&dc, 200, true);
        LNV_REQUIRE(bus != NULL);
        lnv_atomic_store_u64(&dc.bus_ptr, (uint64_t)(uintptr_t)bus, LNV_ORDER_RELEASE);
        lnv_linux_dbus_wake_(bus);
        for (tries = 0; tries < 50 && lnv_linux_dbus_state_(bus) != LNV_DBUS_STATE_FAILED_; ++tries) {
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_INT((int)lnv_linux_dbus_state_(bus), (int)LNV_DBUS_STATE_FAILED_);
        LNV_CHECK(lnv_atomic_load_u32(&dc.rw_calls, LNV_ORDER_ACQUIRE) < 20u);
        lnv_linux_dbus_destroy_(f.p, bus);
    }

    /* C. Every dot-separated segment of MPRIS bus name must not start with a digit (PR #398 item 3d). */
    memset(bname, 0, sizeof(bname));
    lnv_linux_media_controls_build_bus_name_for_test_("com.3dmusic.9player", bname, sizeof(bname));
    {
        const char *seg = bname;
        bool bad_seg = false;
        while (*seg != '\0') {
            if (*seg >= '0' && *seg <= '9') {
                bad_seg = true;
                break;
            }
            seg = strchr(seg, '.');
            if (seg == NULL) break;
            seg++;
        }
        LNV_CHECK(!bad_seg);
    }

    /* D. 52-platform-new #5: failing any open_container during PropertiesChanged must never append
     *    into or close an unopened container, must balance open_depth via abandon, and must not send. */
    {
        int fail_n;
        int total_opens = 0;
        LnvDBusApi_ oapi;
        DiscFakeConn_ odc;
        LnvLinuxDBus_ *obus;

        memset(&oapi, 0, sizeof(oapi));
        oapi.conn_read_write = disc_rw_;
        oapi.conn_pop_message = disc_pop_;
        oapi.conn_get_unix_fd = disc_get_fd_;
        oapi.msg_new_signal = moom_new_sig_;
        oapi.msg_unref = moom_unref_;
        oapi.conn_send = moom_send_;
        oapi.msg_iter_init_append = moom_init_append_;
        oapi.msg_iter_open_container = moom_open_;
        oapi.msg_iter_append_basic = moom_append_;
        oapi.msg_iter_close_container = moom_close_;
        oapi.msg_iter_abandon_container_if_open = moom_abandon_;

        memset(&odc, 0, sizeof(odc));
        odc.fake_fd = -1;
        obus = lnv_linux_dbus_create_fake_for_test_(f.p, &oapi, (LnvDBusConnection_ *)&odc, 200, true);
        LNV_REQUIRE(obus != NULL);
        memset(&g_mpris_oom_, 0, sizeof(g_mpris_oom_));
        lnv_linux_media_controls_emit_props_for_test_(obus);
        LNV_CHECK_EQ_INT(g_mpris_oom_.sends, 1);
        LNV_CHECK_EQ_INT(g_mpris_oom_.open_depth, 0);
        total_opens = g_mpris_oom_.open_calls;
        LNV_CHECK(total_opens > 5);
        for (fail_n = 1; fail_n <= total_opens; ++fail_n) {
            memset(&g_mpris_oom_, 0, sizeof(g_mpris_oom_));
            g_mpris_oom_.fail_at_open = fail_n;
            lnv_linux_media_controls_emit_props_for_test_(obus);
            LNV_CHECK_EQ_INT(g_mpris_oom_.bad_appends, 0);
            LNV_CHECK_EQ_INT(g_mpris_oom_.bad_closes, 0);
            LNV_CHECK_EQ_INT(g_mpris_oom_.open_depth, 0);
            LNV_CHECK_EQ_INT(g_mpris_oom_.sends, 0);
            LNV_CHECK_EQ_INT(g_mpris_oom_.unrefs, 1);
        }
        lnv_linux_dbus_destroy_(f.p, obus);
    }

    lnv_platform_destroy(f.p);
    lnv_context_destroy(f.ctx);
}

typedef struct DBusMockSrv_ {
    int listen_fd;
    int mode; /* 0 = accept & silent, 1 = SASL ok then stall on Hello, 2 = full SASL + Hello reply */
    LnvAtomicU32 stop;
    LnvAtomicU32 accepted;
    LnvAtomicU32 saw_begin;
    LnvAtomicU32 replied_hello;
} DBusMockSrv_;

static void dbus_mock_write_all_(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0u;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static bool dbus_mock_read_line_(int fd, DBusMockSrv_ *s, char *out, size_t cap)
{
    size_t len = 0u;
    while (lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd pfd;
        char ch = 0;
        ssize_t n;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1u, 20) <= 0) continue;
        n = read(fd, &ch, 1u);
        if (n <= 0) return false;
        if (ch == '\0' && len == 0u) continue; /* skip D-Bus credentials leading NUL byte */
        if (ch == '\n') {
            if (len > 0u && out[len - 1u] == '\r') len--;
            out[len] = '\0';
            return true;
        }
        if (len + 1u < cap) out[len++] = ch;
    }
    return false;
}

static bool dbus_mock_read_exact_(int fd, DBusMockSrv_ *s, uint8_t *out, size_t want)
{
    size_t got = 0u;
    while (got < want && lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd pfd;
        ssize_t n;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1u, 20) <= 0) continue;
        n = read(fd, out + got, want - got);
        if (n <= 0) return false;
        got += (size_t)n;
    }
    return got == want;
}

static void dbus_mock_srv_fn_(void *arg)
{
    DBusMockSrv_ *s = (DBusMockSrv_ *)arg;
    int cfd = -1;
    while (lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
        struct pollfd pfd;
        pfd.fd = s->listen_fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1u, 20) > 0 && (pfd.revents & POLLIN) != 0) {
            cfd = accept(s->listen_fd, NULL, NULL);
            if (cfd >= 0) {
                lnv_atomic_store_u32(&s->accepted, 1u, LNV_ORDER_RELEASE);
                break;
            }
        }
    }
    if (cfd < 0) return;

    if (s->mode == 0) {
        /* Accept-and-hang: never read or write until test stops us. */
        while (lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        close(cfd);
        return;
    }

    /* Mode 1 & Mode 2: complete SASL handshake. */
    for (;;) {
        char line[256];
        if (!dbus_mock_read_line_(cfd, s, line, sizeof(line))) {
            close(cfd);
            return;
        }
        if (strncmp(line, "AUTH", 4u) == 0) {
            static const char ok[] = "OK 0123456789abcdef0123456789abcdef\r\n";
            dbus_mock_write_all_(cfd, ok, sizeof(ok) - 1u);
        } else if (strncmp(line, "NEGOTIATE_UNIX_FD", 17u) == 0) {
            static const char agree[] = "AGREE_UNIX_FD\r\n";
            dbus_mock_write_all_(cfd, agree, sizeof(agree) - 1u);
        } else if (strncmp(line, "BEGIN", 5u) == 0) {
            lnv_atomic_store_u32(&s->saw_begin, 1u, LNV_ORDER_RELEASE);
            break;
        }
    }

    if (s->mode == 1) {
        /* Stall right after SASL BEGIN (never answer org.freedesktop.DBus.Hello). */
        while (lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
            lnv_sleep_ns(10 * LNV_NS_PER_MS);
        }
        close(cfd);
        return;
    }

    /* Mode 2: read incoming Hello header, send valid D-Bus v1 METHOD_RETURN ":1.42". */
    {
        uint8_t hdr[16];
        if (dbus_mock_read_exact_(cfd, s, hdr, sizeof(hdr))) {
            uint32_t body_len = 0u, req_serial = 1u, flen = 0u, pad_flen;
            size_t skip;
            uint8_t reply[42];
            memcpy(&body_len, hdr + 4, 4u);
            memcpy(&req_serial, hdr + 8, 4u);
            memcpy(&flen, hdr + 12, 4u);
            pad_flen = (flen + 7u) & ~7u;
            skip = (size_t)pad_flen + (size_t)body_len;
            while (skip > 0u) {
                uint8_t drain[256];
                size_t chunk = skip < sizeof(drain) ? skip : sizeof(drain);
                if (!dbus_mock_read_exact_(cfd, s, drain, chunk)) break;
                skip -= chunk;
            }
            memset(reply, 0, sizeof(reply));
            reply[0] = (uint8_t)'l';
            reply[1] = 2u; /* METHOD_RETURN */
            reply[2] = 1u; /* NO_REPLY_EXPECTED */
            reply[3] = 1u; /* protocol v1 */
            {
                uint32_t bl = 10u, ser = 1u, alen = 15u, slen = 5u;
                memcpy(reply + 4, &bl, 4u);
                memcpy(reply + 8, &ser, 4u);
                memcpy(reply + 12, &alen, 4u);
                reply[16] = 5u; reply[17] = 1u; reply[18] = (uint8_t)'u'; reply[19] = 0u;
                memcpy(reply + 20, &req_serial, 4u);
                reply[24] = 8u; reply[25] = 1u; reply[26] = (uint8_t)'g'; reply[27] = 0u;
                reply[28] = 1u; reply[29] = (uint8_t)'s'; reply[30] = 0u;
                reply[31] = 0u; /* pad header to 32 bytes */
                memcpy(reply + 32, &slen, 4u);
                memcpy(reply + 36, ":1.42", 6u);
            }
            dbus_mock_write_all_(cfd, reply, sizeof(reply));
            lnv_atomic_store_u32(&s->replied_hello, 1u, LNV_ORDER_RELEASE);
        }
    }
    if (s->mode == 3) {
        /* Mode 3: read next method call, send a 20 KiB string METHOD_RETURN, then close immediately
         * so the client observes POLLHUP while >16 KiB remains buffered in the socket. */
        uint8_t hdr[16];
        if (dbus_mock_read_exact_(cfd, s, hdr, sizeof(hdr))) {
            uint32_t body_len = 0u, req_serial = 2u, flen = 0u, pad_flen;
            size_t skip;
            enum { LARGE_STR_LEN = 20480u };
            size_t total = 32u + 4u + (size_t)LARGE_STR_LEN + 1u;
            uint8_t *buf;
            memcpy(&body_len, hdr + 4, 4u);
            memcpy(&req_serial, hdr + 8, 4u);
            memcpy(&flen, hdr + 12, 4u);
            pad_flen = (flen + 7u) & ~7u;
            skip = (size_t)pad_flen + (size_t)body_len;
            while (skip > 0u) {
                uint8_t drain[256];
                size_t chunk = skip < sizeof(drain) ? skip : sizeof(drain);
                if (!dbus_mock_read_exact_(cfd, s, drain, chunk)) break;
                skip -= chunk;
            }
            buf = (uint8_t *)malloc(total);
            if (buf != NULL) {
                uint32_t bl = 4u + (uint32_t)LARGE_STR_LEN + 1u;
                uint32_t ser = 2u, alen = 15u, slen = (uint32_t)LARGE_STR_LEN;
                memset(buf, 0, 32u);
                buf[0] = (uint8_t)'l';
                buf[1] = 2u; /* METHOD_RETURN */
                buf[2] = 1u; /* NO_REPLY_EXPECTED */
                buf[3] = 1u; /* protocol v1 */
                memcpy(buf + 4, &bl, 4u);
                memcpy(buf + 8, &ser, 4u);
                memcpy(buf + 12, &alen, 4u);
                buf[16] = 5u; buf[17] = 1u; buf[18] = (uint8_t)'u'; buf[19] = 0u;
                memcpy(buf + 20, &req_serial, 4u);
                buf[24] = 8u; buf[25] = 1u; buf[26] = (uint8_t)'g'; buf[27] = 0u;
                buf[28] = 1u; buf[29] = (uint8_t)'s'; buf[30] = 0u;
                buf[31] = 0u;
                memcpy(buf + 32, &slen, 4u);
                memset(buf + 36, 'A', (size_t)LARGE_STR_LEN);
                buf[36] = 'Z';
                buf[36 + LARGE_STR_LEN - 1u] = 'Z';
                buf[36 + LARGE_STR_LEN] = '\0';
                dbus_mock_write_all_(cfd, buf, total);
                free(buf);
            }
        }
        close(cfd);
        return;
    }
    while (lnv_atomic_load_u32(&s->stop, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_sleep_ns(10 * LNV_NS_PER_MS);
    }
    close(cfd);
}

typedef struct DBusCapCtx_ {
    LnvAtomicU32 *ran;
    LnvAtomicU32 *freed;
} DBusCapCtx_;

static void dbus_cap_life_fn_(LnvLinuxDBus_ *bus, void *ctx)
{
    DBusCapCtx_ *c = (DBusCapCtx_ *)ctx;
    LNV_UNUSED(bus);
    if (c != NULL && c->ran != NULL) (void)lnv_atomic_fetch_add_u32(c->ran, 1u, LNV_ORDER_RELAXED);
}

static void dbus_cap_snap_fn_(LnvLinuxDBus_ *bus, void *ctx)
{
    DBusCapCtx_ *c = (DBusCapCtx_ *)ctx;
    LNV_UNUSED(bus);
    if (c != NULL && c->ran != NULL) (void)lnv_atomic_fetch_add_u32(c->ran, 1u, LNV_ORDER_RELAXED);
}

static void dbus_cap_other_fn_(LnvLinuxDBus_ *bus, void *ctx)
{
    LNV_UNUSED(bus);
    LNV_UNUSED(ctx);
}

static void dbus_cap_free_fn_(const LnvAllocator *a, void *ctx)
{
    DBusCapCtx_ *c = (DBusCapCtx_ *)ctx;
    if (c != NULL) {
        if (c->freed != NULL) (void)lnv_atomic_fetch_add_u32(c->freed, 1u, LNV_ORDER_RELAXED);
        lnv_free(a, c, sizeof(*c), LNV_ALIGNOF(DBusCapCtx_));
    }
}

static void dbus_cap_warn_sink_(void *user, const LnvLogRecord *rec)
{
    LnvAtomicU32 *warns = (LnvAtomicU32 *)user;
    if (rec != NULL && rec->level == LNV_LOG_WARN && rec->message != NULL &&
        strstr(rec->message, "pending task queue") != NULL) {
        (void)lnv_atomic_fetch_add_u32(warns, 1u, LNV_ORDER_RELAXED);
    }
}

static int dbus_mock_make_listener_(const char *sock_path)
{
    struct sockaddr_un addr;
    int fd;
    size_t plen = strlen(sock_path);
    if (plen >= sizeof(addr.sun_path)) return -1;
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, sock_path, plen + 1u);
    (void)unlink(sock_path);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void test_host_linux_dbus_handshake_and_queue_cap(void)
{
    /* A. Task queue cap (256): oldest same-fn evicted, different lifecycle fn preserved,
     *    unrelated fn rejected with LNV_ERR_BUSY when full, single warning emitted. */
    {
        LnvTrackingAllocator tr;
        LnvAllocStats ast;
        LnvContextDesc cd = lnv_context_desc_default();
        LnvLogSink sink = lnv_log_sink_init();
        LnvContext *ctx = NULL;
        LnvPlatformDesc pd = lnv_platform_desc_default();
        LnvPlatform *p = NULL;
        LnvDBusApi_ api;
        DiscFakeConn_ dc;
        LnvLinuxDBus_ *bus;
        LnvAtomicU32 warns, life_freed, snap_freed, other_freed;
        uint32_t i;

        lnv_tracking_allocator_init(&tr, NULL);
        lnv_atomic_store_u32(&warns, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&life_freed, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&snap_freed, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&other_freed, 0u, LNV_ORDER_RELAXED);
        sink.write = dbus_cap_warn_sink_;
        sink.user = &warns;
        sink.min_level = LNV_LOG_WARN;
        cd.allocator = &tr.iface;
        cd.log = &sink;
        LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
        pd.backend = LNV_PLATFORM_BACKEND_HOST;
        LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
        memset(&api, 0, sizeof(api));
        api.conn_read_write = disc_rw_;
        api.conn_pop_message = disc_pop_;
        api.conn_get_unix_fd = disc_get_fd_;
        memset(&dc, 0, sizeof(dc));
        dc.fake_fd = -1;
        bus = lnv_linux_dbus_create_fake_for_test_(p, &api, (LnvDBusConnection_ *)&dc, 200, false);
        LNV_REQUIRE(bus != NULL);

        /* Enqueue 1 lifecycle task + 255 snapshot tasks (= 256 cap). */
        {
            DBusCapCtx_ *lc = (DBusCapCtx_ *)lnv_alloc(p->allocator, sizeof(*lc), LNV_ALIGNOF(DBusCapCtx_));
            LNV_REQUIRE(lc != NULL);
            lc->ran = NULL; lc->freed = &life_freed;
            LNV_CHECK_OK(lnv_linux_dbus_post_task_(bus, dbus_cap_life_fn_, dbus_cap_free_fn_, lc));
        }
        for (i = 0u; i < 255u; ++i) {
            DBusCapCtx_ *sc = (DBusCapCtx_ *)lnv_alloc(p->allocator, sizeof(*sc), LNV_ALIGNOF(DBusCapCtx_));
            LNV_REQUIRE(sc != NULL);
            sc->ran = NULL; sc->freed = &snap_freed;
            LNV_CHECK_OK(lnv_linux_dbus_post_task_(bus, dbus_cap_snap_fn_, dbus_cap_free_fn_, sc));
        }
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&warns, LNV_ORDER_RELAXED), 0u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&snap_freed, LNV_ORDER_RELAXED), 0u);

        /* 44 more snapshot tasks evict oldest snapshot tasks, preserve lifecycle task, warn ONCE. */
        for (i = 0u; i < 44u; ++i) {
            DBusCapCtx_ *sc = (DBusCapCtx_ *)lnv_alloc(p->allocator, sizeof(*sc), LNV_ALIGNOF(DBusCapCtx_));
            LNV_REQUIRE(sc != NULL);
            sc->ran = NULL; sc->freed = &snap_freed;
            LNV_CHECK_OK(lnv_linux_dbus_post_task_(bus, dbus_cap_snap_fn_, dbus_cap_free_fn_, sc));
        }
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&life_freed, LNV_ORDER_RELAXED), 0u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&snap_freed, LNV_ORDER_RELAXED), 44u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&warns, LNV_ORDER_RELAXED), 1u);

        /* Unrelated task kind when full -> rejected with LNV_ERR_BUSY, freed immediately, still 1 warning. */
        {
            DBusCapCtx_ *oc = (DBusCapCtx_ *)lnv_alloc(p->allocator, sizeof(*oc), LNV_ALIGNOF(DBusCapCtx_));
            LNV_REQUIRE(oc != NULL);
            oc->ran = NULL; oc->freed = &other_freed;
            LNV_CHECK_EQ_INT(lnv_linux_dbus_post_task_(bus, dbus_cap_other_fn_, dbus_cap_free_fn_, oc), LNV_ERR_BUSY);
            LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&other_freed, LNV_ORDER_RELAXED), 1u);
            LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&warns, LNV_ORDER_RELAXED), 1u);
        }

        lnv_linux_dbus_destroy_(p, bus);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&life_freed, LNV_ORDER_RELAXED), 1u);
        LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&snap_freed, LNV_ORDER_RELAXED), 299u);
        lnv_platform_destroy(p);
        lnv_context_destroy(ctx);
        lnv_tracking_allocator_stats(&tr, &ast);
        LNV_CHECK_EQ_U64(ast.live_count, 0u);
        lnv_tracking_allocator_destroy(&tr);
    }

    /* B. Real private Unix socket + libdbus: silent accept, half-handshake stall, and full Hello. */
    {
        static uint32_t seq = 0u;
        const char *old_bus = getenv("DBUS_SESSION_BUS_ADDRESS");
        const char *old_xdg = getenv("XDG_RUNTIME_DIR");
        char *saved_bus = old_bus != NULL ? strdup(old_bus) : NULL;
        char *saved_xdg = old_xdg != NULL ? strdup(old_xdg) : NULL;
        char dir[128], sock[160], addr[200];
        int mode;

        snprintf(dir, sizeof(dir), "/tmp/lnv-dbus-ki1109-%d-%u", (int)getpid(), ++seq);
        (void)mkdir(dir, 0700);
        snprintf(sock, sizeof(sock), "%s/bus", dir);
        snprintf(addr, sizeof(addr), "unix:path=%s", sock);

        for (mode = 0; mode <= 2; ++mode) {
            HostFx f;
            DBusMockSrv_ srv;
            LnvThread *sth = NULL;
            LnvLinuxDBus_ *bus;
            int64_t t0, elapsed_ms;
            int tries;

            memset(&srv, 0, sizeof(srv));
            srv.mode = mode;
            srv.listen_fd = dbus_mock_make_listener_(sock);
            LNV_REQUIRE(srv.listen_fd >= 0);
            LNV_REQUIRE(hfx_init(&f, false));
            LNV_REQUIRE(lnv_thread_create(NULL, dbus_mock_srv_fn_, &srv, "dbus-mock", &sth) == LNV_OK);

            if (mode == 1) {
                /* Exercise libdbus-compatible XDG_RUNTIME_DIR/bus fallback when DBUS_SESSION_BUS_ADDRESS is unset. */
                unsetenv("DBUS_SESSION_BUS_ADDRESS");
                setenv("XDG_RUNTIME_DIR", dir, 1);
            } else {
                setenv("DBUS_SESSION_BUS_ADDRESS", addr, 1);
            }

            bus = lnv_linux_dbus_create_(f.p, 0u);
            if (bus == NULL) {
                /* libdbus-1.so.3 unavailable in minimal container: skip real-socket check cleanly. */
                lnv_atomic_store_u32(&srv.stop, 1u, LNV_ORDER_RELEASE);
                lnv_thread_join(sth);
                close(srv.listen_fd);
                (void)unlink(sock);
                lnv_platform_destroy(f.p);
                lnv_context_destroy(f.ctx);
                break;
            }

            for (tries = 0; tries < 100 && lnv_atomic_load_u32(&srv.accepted, LNV_ORDER_ACQUIRE) == 0u; ++tries) {
                lnv_sleep_ns(5 * LNV_NS_PER_MS);
            }
            LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&srv.accepted, LNV_ORDER_ACQUIRE), 1u);

            if (mode == 0) {
                /* Silent accept: worker must stay in CONNECTING (non-blocking) and destroy in < 500 ms. */
                lnv_sleep_ns(30 * LNV_NS_PER_MS);
                LNV_CHECK_EQ_INT((int)lnv_linux_dbus_state_(bus), (int)LNV_DBUS_STATE_CONNECTING_);
            } else if (mode == 1) {
                /* Half-handshake: SASL completes (saw BEGIN), then Hello stalls; destroy in < 500 ms. */
                for (tries = 0; tries < 100 && lnv_atomic_load_u32(&srv.saw_begin, LNV_ORDER_ACQUIRE) == 0u; ++tries) {
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&srv.saw_begin, LNV_ORDER_ACQUIRE), 1u);
                lnv_sleep_ns(20 * LNV_NS_PER_MS);
                LNV_CHECK_EQ_INT((int)lnv_linux_dbus_state_(bus), (int)LNV_DBUS_STATE_CONNECTING_);
            } else {
                /* Normal bus: SASL + Hello succeeds -> READY, queued task executes! */
                LnvAtomicU32 ran, freed;
                DBusCapCtx_ *tc;
                lnv_atomic_store_u32(&ran, 0u, LNV_ORDER_RELAXED);
                lnv_atomic_store_u32(&freed, 0u, LNV_ORDER_RELAXED);
                for (tries = 0; tries < 200 && lnv_linux_dbus_state_(bus) != LNV_DBUS_STATE_READY_; ++tries) {
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&srv.replied_hello, LNV_ORDER_ACQUIRE), 1u);
                LNV_CHECK_EQ_INT((int)lnv_linux_dbus_state_(bus), (int)LNV_DBUS_STATE_READY_);
                tc = (DBusCapCtx_ *)lnv_alloc(f.p->allocator, sizeof(*tc), LNV_ALIGNOF(DBusCapCtx_));
                LNV_REQUIRE(tc != NULL);
                tc->ran = &ran; tc->freed = &freed;
                LNV_CHECK_OK(lnv_linux_dbus_post_task_(bus, dbus_cap_life_fn_, dbus_cap_free_fn_, tc));
                for (tries = 0; tries < 100 && lnv_atomic_load_u32(&ran, LNV_ORDER_ACQUIRE) == 0u; ++tries) {
                    lnv_sleep_ns(5 * LNV_NS_PER_MS);
                }
                LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&ran, LNV_ORDER_ACQUIRE), 1u);
                LNV_CHECK_EQ_U64(lnv_atomic_load_u32(&freed, LNV_ORDER_ACQUIRE), 1u);
            }

            t0 = lnv_time_now_ns();
            lnv_linux_dbus_destroy_(f.p, bus);
            elapsed_ms = (lnv_time_now_ns() - t0) / LNV_NS_PER_MS;
            LNV_CHECK(elapsed_ms < 500);

            lnv_atomic_store_u32(&srv.stop, 1u, LNV_ORDER_RELEASE);
            lnv_thread_join(sth);
            close(srv.listen_fd);
            (void)unlink(sock);
            lnv_platform_destroy(f.p);
            lnv_context_destroy(f.ctx);
        }

        (void)rmdir(dir);
        if (saved_bus != NULL) { setenv("DBUS_SESSION_BUS_ADDRESS", saved_bus, 1); free(saved_bus); }
        else unsetenv("DBUS_SESSION_BUS_ADDRESS");
        if (saved_xdg != NULL) { setenv("XDG_RUNTIME_DIR", saved_xdg, 1); free(saved_xdg); }
        else unsetenv("XDG_RUNTIME_DIR");
    }
}

/* Regression for dbus_client_linux.c peer_hup: a 20 KiB reply followed by immediate peer close
 * must be drained completely across multiple libdbus read passes instead of failing after 1 pass. */
/* The answers of the bus always come before the next pass of libdbus: each second pass then reads and leaves our next line unsent. */
static int (*g_slow_rw_real_)(LnvDBusConnection_ *conn, int timeout_ms);
static int slow_rw_(LnvDBusConnection_ *conn, int timeout_ms)
{
    const int ok = g_slow_rw_real_(conn, timeout_ms);
    lnv_sleep_ns(20 * LNV_NS_PER_MS);
    return ok;
}

static void test_host_linux_dbus_handshake_slow_passes(void)
{
    static uint32_t seq = 0u;
    const LnvDBusApi_ *real = lnv_dbus_client_api_();
    LnvDBusApi_ api;
    char dir[128], sock[160], addr[200];
    DBusMockSrv_ srv;
    LnvThread *sth = NULL;
    LnvDBusConnection_ *conn;
    bool broken = false;

    if (real == NULL) return; /* libdbus-1.so.3 unavailable */
    api = *real;
    g_slow_rw_real_ = real->conn_read_write;
    api.conn_read_write = slow_rw_;
    snprintf(dir, sizeof(dir), "/tmp/lnv-dbus-slow-%d-%u", (int)getpid(), ++seq);
    (void)mkdir(dir, 0700);
    snprintf(sock, sizeof(sock), "%s/bus", dir);
    snprintf(addr, sizeof(addr), "unix:path=%s", sock);

    memset(&srv, 0, sizeof(srv));
    srv.mode = 3;
    srv.listen_fd = dbus_mock_make_listener_(sock);
    LNV_REQUIRE(srv.listen_fd >= 0);
    LNV_REQUIRE(lnv_thread_create(NULL, dbus_mock_srv_fn_, &srv, "dbus-slow", &sth) == LNV_OK);

    conn = lnv_dbus_client_connect_(&api, addr, lnv_time_now_ns() + 3000 * LNV_NS_PER_MS, NULL, &broken);
    LNV_CHECK(conn != NULL && !broken);
    if (conn != NULL) {
        api.conn_close(conn);
        api.conn_unref(conn);
    }

    lnv_atomic_store_u32(&srv.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(sth);
    close(srv.listen_fd);
    (void)unlink(sock);
    (void)rmdir(dir);
}

static void test_host_linux_dbus_large_reply_hup(void)
{
    static uint32_t seq = 0u;
    const LnvDBusApi_ *api = lnv_dbus_client_api_();
    char dir[128], sock[160], addr[200];
    DBusMockSrv_ srv;
    LnvThread *sth = NULL;
    LnvDBusConnection_ *conn;
    LnvDBusMessage_ *req, *rep;
    bool broken = false, aborted = false;

    if (api == NULL) return; /* libdbus-1.so.3 unavailable */
    snprintf(dir, sizeof(dir), "/tmp/lnv-dbus-hup20k-%d-%u", (int)getpid(), ++seq);
    (void)mkdir(dir, 0700);
    snprintf(sock, sizeof(sock), "%s/bus", dir);
    snprintf(addr, sizeof(addr), "unix:path=%s", sock);

    memset(&srv, 0, sizeof(srv));
    srv.mode = 3;
    srv.listen_fd = dbus_mock_make_listener_(sock);
    LNV_REQUIRE(srv.listen_fd >= 0);
    LNV_REQUIRE(lnv_thread_create(NULL, dbus_mock_srv_fn_, &srv, "dbus-hup20k", &sth) == LNV_OK);

    conn = lnv_dbus_client_connect_(api, addr, lnv_time_now_ns() + 2000 * LNV_NS_PER_MS, NULL, &broken);
    LNV_REQUIRE(conn != NULL && !broken);

    req = api->msg_new_method_call("org.example.Test", "/org/example/Test", "org.example.Test", "GetLarge");
    LNV_REQUIRE(req != NULL);
    rep = lnv_dbus_client_call_(api, conn, req, lnv_time_now_ns() + 2000 * LNV_NS_PER_MS, NULL, &broken, &aborted);
    api->msg_unref(req);

    LNV_REQUIRE(rep != NULL);
    LNV_CHECK(!broken && !aborted);
    LNV_CHECK_EQ_INT(api->msg_get_type(rep), LNV_DBUS_MESSAGE_TYPE_METHOD_RETURN_);
    {
        LnvDBusMessageIter_ it;
        const char *str = NULL;
        LNV_REQUIRE(api->msg_iter_init(rep, &it));
        LNV_REQUIRE(api->msg_iter_get_arg_type(&it) == LNV_DBUS_TYPE_STRING_);
        api->msg_iter_get_basic(&it, &str);
        LNV_REQUIRE(str != NULL);
        LNV_CHECK_EQ_U64(strlen(str), 20480u);
        LNV_CHECK_EQ_INT(str[0], 'Z');
        LNV_CHECK_EQ_INT(str[10240], 'A');
        LNV_CHECK_EQ_INT(str[20479], 'Z');
    }
    api->msg_unref(rep);
    api->conn_close(conn);
    api->conn_unref(conn);

    lnv_atomic_store_u32(&srv.stop, 1u, LNV_ORDER_RELEASE);
    lnv_thread_join(sth);
    close(srv.listen_fd);
    (void)unlink(sock);
    (void)rmdir(dir);
}
#endif

typedef struct OvMockState_ {
    LnvResult next_rc;
    uint32_t ct_calls;
    bool last_ct;
    uint32_t op_calls;
    float last_op;
} OvMockState_;

static OvMockState_ g_ov_mock_;

static LnvResult ov_mock_set_ct_(LnvPlatform *p, LnvPlatformWindow *w, bool enabled)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    g_ov_mock_.ct_calls++;
    g_ov_mock_.last_ct = enabled;
    return g_ov_mock_.next_rc;
}

static LnvResult ov_mock_set_op_(LnvPlatform *p, LnvPlatformWindow *w, float opacity)
{
    LNV_UNUSED(p);
    LNV_UNUSED(w);
    g_ov_mock_.op_calls++;
    g_ov_mock_.last_op = opacity;
    return g_ov_mock_.next_rc;
}

static void test_host_overlay_window_and_caps_ex(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL, *p2 = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL, *w2 = NULL;
    LnvPlatformCapsEx cx;
    LnvPlatformBackendIface mock_be;
    const LnvPlatformBackendIface *orig_be;
    unsigned char raw_cx[sizeof(LnvPlatformCapsEx)];
    /* Prior sizeof(LnvPlatformCapsEx) before RFC-0030 appended 4 bools (offsetof=19 was old trailing padding). */
    size_t old_sz = 20u;
    volatile float zero_v = 0.0f;
    float nan_v = zero_v / zero_v;
    float pos_inf = 1.0f / zero_v;
    float neg_inf = -1.0f / zero_v;

    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);

    /* LnvPlatformCapsEx size guard: caller sized 20 leaves bytes 20..sizeof-1 untouched (byte 19 is window_transparent=false). */
    memset(raw_cx, 0xA5, sizeof(raw_cx));
    ((LnvPlatformCapsEx *)(void *)raw_cx)->size = (uint32_t)old_sz;
    LNV_CHECK_OK(lnv_platform_caps_ex(p, (LnvPlatformCapsEx *)(void *)raw_cx));
    LNV_CHECK_EQ_U64(((LnvPlatformCapsEx *)(void *)raw_cx)->size, old_sz);
    LNV_CHECK_EQ_U64(raw_cx[19], 0u);
    LNV_CHECK_EQ_U64(raw_cx[old_sz], 0xA5u);
    LNV_CHECK_EQ_U64(raw_cx[sizeof(LnvPlatformCapsEx) - 1u], 0xA5u);

    cx = lnv_platform_caps_ex_default();
    LNV_CHECK_OK(lnv_platform_caps_ex(p, &cx));
    LNV_CHECK(!cx.window_transparent);
    LNV_CHECK(!cx.window_click_through);
    LNV_CHECK(!cx.window_opacity);
    LNV_CHECK(!cx.window_no_activate);

    /* Host backend rejects TRANSPARENT and NO_ACTIVATE creation flags. */
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x3001u;
    wd.flags = LNV_PLATFORM_WINDOW_TRANSPARENT;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &wd, &w), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(w == NULL);
    wd.flags = LNV_PLATFORM_WINDOW_NO_ACTIVATE;
    LNV_CHECK_EQ_INT(lnv_platform_window_create(p, &wd, &w), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(w == NULL);

    /* Create regular host window for validation checks. */
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);
    LNV_CHECK(!w->click_through);
    LNV_CHECK(w->opacity == 1.0f);

    /* NULL / cross-platform checks. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_click_through(NULL, w, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_click_through(p, NULL, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(NULL, w, 0.5f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, NULL, 0.5f), LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p2) == LNV_OK);
    wd.host_surface.window = (void *)(uintptr_t)0x3002u;
    LNV_REQUIRE(lnv_platform_window_create(p2, &wd, &w2) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_click_through(p, w2, true), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w2, 0.5f), LNV_ERR_INVALID_ARGUMENT);

    /* Invalid opacity values rejected before hitting backend; state unchanged. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, nan_v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, pos_inf), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, neg_inf), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, -0.01f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 1.01f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(w->opacity == 1.0f);

    /* Valid values reach backend -> UNSUPPORTED on Host. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_click_through(p, w, true), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 0.0f), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 0.5f), LNV_ERR_UNSUPPORTED);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 1.0f), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(!w->click_through);
    LNV_CHECK(w->opacity == 1.0f);

    /* Mock backend: verify exact mutation on LNV_OK and zero mutation on backend error or invalid opacity. */
    memset(&g_ov_mock_, 0, sizeof(g_ov_mock_));
    g_ov_mock_.next_rc = LNV_OK;
    orig_be = p->be;
    mock_be = *orig_be;
    mock_be.window_set_click_through = ov_mock_set_ct_;
    mock_be.window_set_opacity = ov_mock_set_op_;
    p->be = &mock_be;

    LNV_CHECK_OK(lnv_platform_window_set_click_through(p, w, true));
    LNV_CHECK(w->click_through);
    LNV_CHECK_EQ_U64(g_ov_mock_.ct_calls, 1u);
    LNV_CHECK(g_ov_mock_.last_ct);
    LNV_CHECK_OK(lnv_platform_window_set_opacity(p, w, 0.35f));
    LNV_CHECK(w->opacity == 0.35f);
    LNV_CHECK_EQ_U64(g_ov_mock_.op_calls, 1u);

    /* Invalid opacity after setting 0.35f must NOT call backend or mutate state. */
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, nan_v), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 2.0f), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_U64(g_ov_mock_.op_calls, 1u);
    LNV_CHECK(w->opacity == 0.35f);

    g_ov_mock_.next_rc = LNV_ERR_IO;
    LNV_CHECK_EQ_INT(lnv_platform_window_set_click_through(p, w, false), LNV_ERR_IO);
    LNV_CHECK(w->click_through);
    LNV_CHECK_EQ_INT(lnv_platform_window_set_opacity(p, w, 0.8f), LNV_ERR_IO);
    LNV_CHECK(w->opacity == 0.35f);

    p->be = orig_be;
    lnv_platform_window_destroy(w2);
    lnv_platform_destroy(p2);
    lnv_platform_window_destroy(w);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

typedef struct McFakeCtx_ {
    uint32_t state_calls;
    uint32_t last_state;
    uint32_t last_caps;
    uint32_t mode_calls;
    bool last_shuffle;
    uint32_t last_repeat;
    uint32_t meta_calls;
    int64_t last_meta_dur_ns;
    size_t last_enc_len;
    uint32_t last_w, last_h;
    bool last_meta_cleared;
    uint32_t tl_calls;
    int64_t last_pos_ns;
    int64_t last_dur_ns;
    double last_rate;
    uint32_t win_lost_calls;
    uint32_t destroy_calls;
} McFakeCtx_;

static void mc_fake_on_destroy_(void *user, LnvMediaControls *mc)
{
    McFakeCtx_ *c = (McFakeCtx_ *)user;
    LNV_UNUSED(mc);
    c->destroy_calls++;
}

static void mc_fake_on_win_lost_(void *user, LnvMediaControls *mc)
{
    McFakeCtx_ *c = (McFakeCtx_ *)user;
    LNV_UNUSED(mc);
    c->win_lost_calls++;
}

static LnvResult mc_fake_on_state_(void *user, uint32_t st, uint32_t caps)
{
    McFakeCtx_ *c = (McFakeCtx_ *)user;
    c->state_calls++;
    c->last_state = st;
    c->last_caps = caps;
    return LNV_OK;
}

static LnvResult mc_fake_on_mode_(void *user, bool shuffle, uint32_t repeat)
{
    McFakeCtx_ *c = (McFakeCtx_ *)user;
    c->mode_calls++;
    c->last_shuffle = shuffle;
    c->last_repeat = repeat;
    return LNV_OK;
}

static LnvResult mc_fake_on_meta_(void *user, const char *title, const char *artist,
                                  const char *album, const char *track_id, int64_t dur_ns,
                                  size_t enc_len, uint32_t w, uint32_t h)
{
    McFakeCtx_ *c = (McFakeCtx_ *)user;
    c->meta_calls++;
    c->last_meta_dur_ns = dur_ns;
    c->last_enc_len = enc_len;
    c->last_w = w;
    c->last_h = h;
    c->last_meta_cleared = (title == NULL && artist == NULL && album == NULL &&
                            track_id == NULL && enc_len == 0u && w == 0u && h == 0u);
    return LNV_OK;
}

static LnvResult mc_fake_on_tl_(void *user, int64_t pos_ns, int64_t dur_ns,
                                double rate, int64_t mono_ns, uint32_t state)
{
    McFakeCtx_ *c = (McFakeCtx_ *)user;
    LNV_UNUSED(mono_ns);
    LNV_UNUSED(state);
    c->tl_calls++;
    c->last_pos_ns = pos_ns;
    c->last_dur_ns = dur_ns;
    c->last_rate = rate;
    return LNV_OK;
}

/* The position goes on by itself between what the application says. */
static void test_host_media_clock(void)
{
    LnvMcClock_ c;
    memset(&c, 0, sizeof(c));
    lnv_mc_clock_set_(&c, 1000, 1.0, 5000);
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 9000), 1000);         /* it does not play */
    lnv_mc_clock_play_(&c, true, 9000);
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 9000), 1000);         /* the time before does not count */
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 9500), 1500);
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 8000), 1000);         /* never back */
    lnv_mc_clock_play_(&c, true, 9500);                         /* said twice: nothing is counted twice */
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 9500), 1500);
    lnv_mc_clock_play_(&c, false, 10000);
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 90000), 2000);
    lnv_mc_clock_set_(&c, 2000, 2.0, 90000);
    lnv_mc_clock_play_(&c, true, 90000);
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 90100), 2200);        /* twice as fast */
    c.dur_ns = 2150;
    LNV_CHECK_EQ_INT(lnv_mc_clock_at_(&c, 90100), 2150);        /* not past the end */
    c.dur_ns = 0;
    lnv_mc_clock_set_(&c, INT64_MAX - 10, 16.0, 0);
    LNV_CHECK(lnv_mc_clock_at_(&c, INT64_MAX) >= INT64_MAX - 10);
}

static void test_host_media_controls(void)
{
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvPlatformWindowDesc wd = lnv_platform_window_desc_default();
    LnvPlatformWindow *w = NULL;
    LnvMediaControlsDesc md = lnv_media_controls_desc_default();
    LnvMediaControls *mc = NULL, *mc2 = NULL;
    McFakeCtx_ fc, fc2;
    LnvMcFakeOps_ ops, ops2;
    LnvMediaMetadata meta;
    LnvMediaTimeline tl;
    LnvEvent ev;
    char long_app[LNV_MEDIA_MAX_APP_ID_BYTES + 4u];
    char long_txt[LNV_MEDIA_MAX_TEXT_BYTES + 4u];
    char long_tid[LNV_MEDIA_MAX_TRACK_ID_BYTES + 4u];
    uint8_t px4[16];
    uint8_t enc4[4] = {0x89u, 0x50u, 0x4Eu, 0x47u};
    uint8_t *bmp = NULL;
    size_t bmp_sz = 0u;
    int64_t base_ns = 10000000000ll;
    double nan_v = strtod("NAN", NULL);
    double inf_v = strtod("INF", NULL);

    LNV_CHECK_EQ_U64(sizeof(LnvEvent), 72u);
    LNV_CHECK(strcmp(lnv_event_type_name(LNV_EVENT_MEDIA_CONTROL), "MEDIA_CONTROL") == 0);
    LNV_CHECK_EQ_U64(LNV_EVENT_MEDIA_CONTROL, 0x605u);

    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    wd.host_surface.kind = LNV_NATIVE_SURFACE_WIN32;
    wd.host_surface.window = (void *)(uintptr_t)0x1234u;
    wd.width = 640;
    wd.height = 480;
    LNV_REQUIRE(lnv_platform_window_create(p, &wd, &w) == LNV_OK);

    /* Public host backend must honestly report UNSUPPORTED. */
    md.app_id = "com.lunivect.test";
    md.display_name = "Lunivect Test";
    LNV_CHECK_EQ_INT(lnv_media_controls_create(p, w, &md, &mc), LNV_ERR_UNSUPPORTED);
    LNV_CHECK(mc == NULL);

    /* push_event enforces window_id == 0 for LNV_EVENT_MEDIA_CONTROL. */
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_MEDIA_CONTROL;
    ev.window_id = w->id;
    ev.u.media_control = lnv_media_control_event_data_default();
    LNV_CHECK_EQ_INT(lnv_platform_push_event(p, &ev), LNV_ERR_INVALID_ARGUMENT);

    /* Common-layer validation via internal test-only fake backend. */
    memset(&fc, 0, sizeof(fc));
    memset(&ops, 0, sizeof(ops));
    ops.user = &fc;
    ops.on_destroy = mc_fake_on_destroy_;
    ops.on_window_lost = mc_fake_on_win_lost_;
    ops.on_state = mc_fake_on_state_;
    ops.on_shuffle_repeat = mc_fake_on_mode_;
    ops.on_metadata = mc_fake_on_meta_;
    ops.on_timeline = mc_fake_on_tl_;

    memset(long_app, 'a', sizeof(long_app) - 1u);
    long_app[sizeof(long_app) - 1u] = '\0';
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, NULL, NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, "", NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, ".bad", NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, "bad.", NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, "a..b", NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, "bad name", NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, long_app, NULL, &ops, &mc), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, "com.ok.app", "bad\nname", &ops, &mc),
                     LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_create_fake_for_test_(p, w, "com.ok.app", "\xFF\xFE", &ops, &mc),
                     LNV_ERR_INVALID_ARGUMENT);

    LNV_REQUIRE(lnv_media_controls_create_fake_for_test_(p, w, "com.ok.app", "Demo Player", &ops, &mc) == LNV_OK);

    /* Forward-compat truncated desc->size check. */
    {
        union { uint32_t size; uint64_t aligned; } tiny = { 2u };
        LnvMediaControls *tmp = NULL;
        LNV_CHECK_EQ_INT(lnv_media_controls_create(p, w, (const LnvMediaControlsDesc *)&tiny, &tmp),
                         LNV_ERR_INVALID_ARGUMENT);
        tiny.size = (uint32_t)sizeof(uint32_t);
        LNV_CHECK_EQ_INT(lnv_media_controls_create(p, w, (const LnvMediaControlsDesc *)&tiny, &tmp),
                         LNV_ERR_INVALID_ARGUMENT);
    }

    /* State & caps + shuffle/repeat. */
    LNV_CHECK_EQ_INT(lnv_media_controls_set_state(mc, 99u, 0u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING, 1u << 30), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PLAYING,
                                              LNV_MEDIA_CAP_PLAY | LNV_MEDIA_CAP_PAUSE | LNV_MEDIA_CAP_SEEK),
                     LNV_OK);
    LNV_CHECK(lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_PLAY));
    LNV_CHECK(lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_TOGGLE));
    LNV_CHECK(lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_SEEK_TO));
    LNV_CHECK(!lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_NEXT));
    LNV_CHECK(!lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_SET_RATE));
    LNV_CHECK(!lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_SET_SHUFFLE));
    LNV_CHECK(!lnv_media_controls_accept_cmd_(mc, LNV_MEDIA_CMD_SET_REPEAT));
    LNV_CHECK_EQ_U64(fc.state_calls, 1u);
    LNV_CHECK_EQ_U64(fc.last_state, LNV_MEDIA_PLAYBACK_PLAYING);

    LNV_CHECK_EQ_INT(lnv_media_controls_set_shuffle_repeat(mc, true, 99u), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_media_controls_set_shuffle_repeat(mc, true, LNV_MEDIA_REPEAT_TRACK));
    LNV_CHECK(fc.last_shuffle);
    LNV_CHECK_EQ_U64(fc.last_repeat, LNV_MEDIA_REPEAT_TRACK);
    LNV_CHECK_OK(lnv_media_controls_set_shuffle_repeat(mc, false, LNV_MEDIA_REPEAT_ALL));
    LNV_CHECK(!fc.last_shuffle);
    LNV_CHECK_EQ_U64(fc.last_repeat, LNV_MEDIA_REPEAT_ALL);

    /* Metadata caps, UTF-8, XOR artwork, overflow, and BMP32 helper. */
    memset(long_txt, 'x', sizeof(long_txt) - 1u);
    long_txt[sizeof(long_txt) - 1u] = '\0';
    memset(long_tid, 't', sizeof(long_tid) - 1u);
    long_tid[sizeof(long_tid) - 1u] = '\0';
    memset(px4, 0, sizeof(px4));
    px4[0] = 255u; px4[1] = 10u; px4[2] = 20u; px4[3] = 255u; /* top-left red pixel */

    meta = lnv_media_metadata_default();
    meta.title = long_txt;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_LIMIT_EXCEEDED);
    meta = lnv_media_metadata_default();
    meta.artist = "\xC3\x28";
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_INVALID_ARGUMENT);
    meta = lnv_media_metadata_default();
    meta.track_id = long_tid;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_LIMIT_EXCEEDED);
    meta = lnv_media_metadata_default();
    meta.artwork_encoded = enc4;
    meta.artwork_encoded_len = (size_t)LNV_MEDIA_MAX_ARTWORK_ENCODED_BYTES + 1u;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_LIMIT_EXCEEDED);
    meta = lnv_media_metadata_default();
    meta.artwork_encoded = enc4;
    meta.artwork_encoded_len = sizeof(enc4);
    meta.artwork_rgba = px4;
    meta.artwork_width = 2u;
    meta.artwork_height = 2u;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_INVALID_ARGUMENT);
    meta = lnv_media_metadata_default();
    meta.artwork_rgba = px4;
    meta.artwork_width = 0xFFFFFFFFu;
    meta.artwork_height = 0xFFFFFFFFu;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_OVERFLOW);
    meta = lnv_media_metadata_default();
    meta.artwork_rgba = px4;
    meta.artwork_width = LNV_MEDIA_MAX_ARTWORK_DIM + 1u;
    meta.artwork_height = 1u;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, &meta), LNV_ERR_LIMIT_EXCEEDED);

    /* Forward-compatible truncated metadata struct (size = 4 B -> treated as empty clear). */
    {
        union { uint32_t size; uint64_t aligned; } small_sz = { 4u };
        LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, (const LnvMediaMetadata *)&small_sz));
        LNV_CHECK(fc.last_meta_cleared);
    }
    meta = lnv_media_metadata_default();
    meta.title = "Song";
    meta.artist = "Artist";
    meta.album = "Album";
    meta.track_id = "trk-1";
    meta.duration_ns = 120000000000ll;
    meta.artwork_rgba = px4;
    meta.artwork_width = 2u;
    meta.artwork_height = 2u;
    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
    LNV_CHECK(!fc.last_meta_cleared);
    LNV_CHECK_EQ_U64(fc.last_w, 2u);
    LNV_CHECK_EQ_U64(fc.last_h, 2u);
    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, NULL));
    LNV_CHECK(fc.last_meta_cleared);

    /* Verify in-memory BMP32 helper produces valid bottom-up BGRA V5 BMP. */
    LNV_CHECK_OK(lnv_media_controls_encode_bmp32_(p->allocator, px4, 2u, 2u, &bmp, &bmp_sz));
    LNV_REQUIRE(bmp != NULL);
    LNV_CHECK_EQ_U64(bmp_sz, 14u + 124u + 16u);
    LNV_CHECK(bmp[0] == 'B' && bmp[1] == 'M');
    /* Top-left source pixel (row 0, col 0) lands in bottom row (row 1 of bottom-up BMP = offset + 8). */
    LNV_CHECK_EQ_U64(bmp[14u + 124u + 8u + 0u], 20u);  /* B */
    LNV_CHECK_EQ_U64(bmp[14u + 124u + 8u + 1u], 10u);  /* G */
    LNV_CHECK_EQ_U64(bmp[14u + 124u + 8u + 2u], 255u); /* R */
    LNV_CHECK_EQ_U64(bmp[14u + 124u + 8u + 3u], 255u); /* A */
    lnv_free(p->allocator, bmp, bmp_sz, 1u);

    /* Timeline validation and 1 Hz / 250 ms drift throttling. */
    tl = lnv_media_timeline_default();
    tl.position_ns = -1;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_timeline(mc, &tl), LNV_ERR_INVALID_ARGUMENT);
    tl = lnv_media_timeline_default();
    tl.playback_rate = nan_v;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_timeline(mc, &tl), LNV_ERR_INVALID_ARGUMENT);
    tl.playback_rate = inf_v;
    LNV_CHECK_EQ_INT(lnv_media_controls_set_timeline(mc, &tl), LNV_ERR_INVALID_ARGUMENT);
    tl.playback_rate = 0.0; /* invalid while PLAYING */
    LNV_CHECK_EQ_INT(lnv_media_controls_set_timeline(mc, &tl), LNV_ERR_INVALID_ARGUMENT);

    tl = lnv_media_timeline_default();
    tl.position_ns = 1000000000ll;
    tl.duration_ns = 120000000000ll;
    tl.playback_rate = 1.0;
    tl.sampled_mono_ns = base_ns;
    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
    LNV_CHECK_EQ_U64(fc.tl_calls, 1u);

    /* Within 1 s and matching extrapolation -> throttled (no backend call). */
    tl.position_ns = 1500000000ll;
    tl.sampled_mono_ns = base_ns + 500000000ll;
    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
    LNV_CHECK_EQ_U64(fc.tl_calls, 1u);

    /* Extrapolated drift > 250 ms -> immediate flush. */
    tl.position_ns = 2000000000ll;
    tl.sampled_mono_ns = base_ns + 600000000ll;
    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
    LNV_CHECK_EQ_U64(fc.tl_calls, 2u);

    /* Steady progression >= 1 s -> flush. */
    tl.position_ns = 3000000000ll;
    tl.sampled_mono_ns = base_ns + 1600000000ll;
    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
    LNV_CHECK_EQ_U64(fc.tl_calls, 3u);

    /* Playback rate change -> immediate flush even within 1 s. */
    tl.position_ns = 3100000000ll;
    tl.sampled_mono_ns = base_ns + 1700000000ll;
    tl.playback_rate = 1.5;
    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
    LNV_CHECK_EQ_U64(fc.tl_calls, 4u);

    /* PR #398 item 4: refreshing metadata for the same track_id preserves timeline-only duration_ns;
     * switching track_id or clearing metadata resets it to 0. */
    meta = lnv_media_metadata_default();
    meta.title = "Track One";
    meta.track_id = "trk-one";
    meta.duration_ns = 0;
    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
    tl = lnv_media_timeline_default();
    tl.position_ns = 0;
    tl.duration_ns = 200000000000ll;
    tl.playback_rate = 1.0;
    tl.sampled_mono_ns = base_ns + 3000000000ll;
    LNV_CHECK_OK(lnv_media_controls_set_timeline(mc, &tl));
    LNV_CHECK_EQ_U64((uint64_t)fc.last_dur_ns, 200000000000ull);
    meta.title = "Track One (art)";
    meta.track_id = "trk-one";
    meta.duration_ns = 0;
    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
    LNV_CHECK_EQ_U64((uint64_t)fc.last_meta_dur_ns, 200000000000ull);
    meta.title = "Track Two";
    meta.track_id = "trk-two";
    meta.duration_ns = 0;
    LNV_CHECK_OK(lnv_media_controls_set_metadata(mc, &meta));
    LNV_CHECK_EQ_U64((uint64_t)fc.last_meta_dur_ns, 0ull);

    /* Inbound event fields & destroy(mc) dropping only mc's queued events. */
    memset(&fc2, 0, sizeof(fc2));
    memset(&ops2, 0, sizeof(ops2));
    ops2.user = &fc2;
    ops2.on_destroy = mc_fake_on_destroy_;
    LNV_REQUIRE(lnv_media_controls_create_fake_for_test_(p, NULL, "com.ok.app2", NULL, &ops2, &mc2) == LNV_OK);
    {
        LnvMediaControlEventData d1 = lnv_media_control_event_data_default();
        LnvMediaControlEventData d2 = lnv_media_control_event_data_default();
        d1.cmd = LNV_MEDIA_CMD_PAUSE;
        d1.reason = LNV_MEDIA_REASON_INTERRUPTION;
        d1.can_resume = true;
        LNV_CHECK_OK(lnv_media_controls_emit_event_for_test_(mc, &d1));
        d2.cmd = LNV_MEDIA_CMD_SET_REPEAT;
        d2.reason = LNV_MEDIA_REASON_USER;
        d2.repeat = LNV_MEDIA_REPEAT_ALL;
        d2.shuffle = true;
        d2.position_ns = 42000000000ll;
        d2.delta_ns = -5000000000ll;
        d2.playback_rate = 1.25;
        LNV_CHECK_OK(lnv_media_controls_emit_event_for_test_(mc2, &d2));
    }
    lnv_media_controls_destroy(mc);
    mc = NULL;
    LNV_CHECK_EQ_U64(fc.destroy_calls, 1u);

    LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
    LNV_CHECK_EQ_U64(ev.type, LNV_EVENT_MEDIA_CONTROL);
    LNV_CHECK(ev.u.media_control.controls == mc2);
    LNV_CHECK_EQ_U64(ev.u.media_control.cmd, LNV_MEDIA_CMD_SET_REPEAT);
    LNV_CHECK_EQ_U64(ev.u.media_control.repeat, LNV_MEDIA_REPEAT_ALL);
    LNV_CHECK(ev.u.media_control.shuffle);
    LNV_CHECK_EQ_U64((uint64_t)ev.u.media_control.position_ns, 42000000000ull);
    LNV_CHECK_EQ_U64((uint64_t)ev.u.media_control.delta_ns, (uint64_t)(-5000000000ll));
    LNV_CHECK(ev.u.media_control.playback_rate == 1.25);
    LNV_CHECK(!lnv_platform_poll_event(p, &ev));

    /* Emit reason=INTERRUPTION event for live mc2 and verify delivery. */
    {
        LnvMediaControlEventData d3 = lnv_media_control_event_data_default();
        d3.cmd = LNV_MEDIA_CMD_PAUSE;
        d3.reason = LNV_MEDIA_REASON_INTERRUPTION;
        d3.can_resume = true;
        LNV_CHECK_OK(lnv_media_controls_emit_event_for_test_(mc2, &d3));
        LNV_REQUIRE(lnv_platform_poll_event(p, &ev));
        LNV_CHECK_EQ_U64(ev.u.media_control.reason, LNV_MEDIA_REASON_INTERRUPTION);
        LNV_CHECK(ev.u.media_control.can_resume);
    }
    lnv_media_controls_destroy(mc2);
    mc2 = NULL;

    /* OQ-2: destroying the bound window detaches mc and subsequent updates return PRECONDITION. */
    memset(&fc, 0, sizeof(fc));
    LNV_REQUIRE(lnv_media_controls_create_fake_for_test_(p, w, "com.ok.app3", NULL, &ops, &mc) == LNV_OK);
    lnv_platform_window_destroy(w);
    w = NULL;
    LNV_CHECK_EQ_U64(fc.win_lost_calls, 1u);
    LNV_CHECK_EQ_INT(lnv_media_controls_set_state(mc, LNV_MEDIA_PLAYBACK_PAUSED, 0u), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_media_controls_set_shuffle_repeat(mc, false, LNV_MEDIA_REPEAT_OFF), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_media_controls_set_metadata(mc, NULL), LNV_ERR_PRECONDITION);
    LNV_CHECK_EQ_INT(lnv_media_controls_set_timeline(mc, &tl), LNV_ERR_PRECONDITION);
    lnv_media_controls_destroy(mc);
    lnv_media_controls_destroy(NULL);

    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
}

static LnvPointerEventData wheel_measure_(float x, float y, int64_t t_ns, float notch, float precise, int64_t *last)
{
    LnvWheelUnits_ u;
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_POINTER_WHEEL;
    ev.timestamp_ns = t_ns;
    ev.u.pointer.wheel_x = x;
    ev.u.pointer.wheel_y = y;
    u.notch_x = notch;
    u.notch_y = notch;
    u.precise = precise;
    lnv_platform_measure_wheel_(&ev, &u, last);
    return ev.u.pointer;
}

/* Which device it is, and how far it scrolls. */
static void test_host_wheel_units(void)
{
    const int64_t MS = LNV_NS_PER_MS;
    int64_t last = 0;
    LnvPointerEventData pe;

    pe = wheel_measure_(0.0f, -2.0f, 10 * MS, 48.0f, 0.0f, &last); /* a mouse, 3 lines */
    LNV_CHECK_EQ_INT(pe.wheel_flags, 0);
    LNV_CHECK_NEAR(pe.wheel_y * pe.wheel_unit_dip, -96.0f, 0.0f);
    pe = wheel_measure_(1.0f, 0.0f, 20 * MS, 160.0f, 10.0f, &last); /* 10 lines */
    LNV_CHECK_NEAR(pe.wheel_x * pe.wheel_unit_dip, 160.0f, 0.0f);

    pe = wheel_measure_(0.0f, 0.25f, 1000 * MS, 48.0f, 0.0f, &last); /* a touchpad on Windows */
    LNV_CHECK_EQ_INT(pe.wheel_flags, LNV_WHEEL_PRECISE);
    LNV_CHECK_NEAR(pe.wheel_y * pe.wheel_unit_dip, 12.0f, 1e-5f);
    pe = wheel_measure_(-1.3f, 0.0f, 1010 * MS, 48.0f, 10.0f, &last); /* on macOS: 13 points */
    LNV_CHECK_NEAR(pe.wheel_x * pe.wheel_unit_dip, -13.0f, 1e-5f);
    pe = wheel_measure_(0.0f, 2.0f, 1020 * MS, 48.0f, 10.0f, &last); /* 20 points: not a notch */
    LNV_CHECK_EQ_INT(pe.wheel_flags, LNV_WHEEL_PRECISE);
    LNV_CHECK_NEAR(pe.wheel_y * pe.wheel_unit_dip, 20.0f, 1e-5f);
    pe = wheel_measure_(0.0f, 2.0f, 1520 * MS, 48.0f, 10.0f, &last); /* later the mouse again */
    LNV_CHECK_EQ_INT(pe.wheel_flags, 0);
    LNV_CHECK_NEAR(pe.wheel_y * pe.wheel_unit_dip, 96.0f, 0.0f);

    pe = wheel_measure_(NAN, 1.0f, 3000 * MS, 48.0f, 0.0f, &last);
    LNV_CHECK(pe.wheel_x == 0.0f && pe.wheel_y == 0.0f);
}

static float pinch_measure_(LnvGesturePhase phase, float scale, bool since_begin, float *total)
{
    LnvEvent ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = LNV_EVENT_GESTURE_PINCH;
    ev.u.gesture.phase = phase;
    lnv_platform_measure_pinch_(&ev, scale, since_begin, total);
    return ev.u.gesture.scale;
}

/* Wayland and X11 count from the beginning, macOS from the last event; the event always says the latter. */
static void test_host_pinch_scale(void)
{
    float total = 0.0f;
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_BEGIN, 0.0f, true, &total), 1.0f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 1.5f, true, &total), 1.5f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 3.0f, true, &total), 2.0f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 0.0f, true, &total), 1.0f, 0.0f); /* that says nothing */
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, NAN, true, &total), 1.0f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 0.75f, true, &total), 0.25f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_END, 0.0f, true, &total), 1.0f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_BEGIN, 0.0f, true, &total), 1.0f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 1.5f, true, &total), 1.5f, 0.0f); /* from the start again */
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 1e-30f, true, &total), 1e-30f / 1.5f, 1e-36f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 1e30f, true, &total), 1.0f, 0.0f); /* too much for a float */

    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_BEGIN, 0.0f, false, &total), 1.0f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 1.5f, false, &total), 1.5f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, 1.5f, false, &total), 1.5f, 0.0f);
    LNV_CHECK_NEAR(pinch_measure_(LNV_GESTURE_UPDATE, -1.0f, false, &total), 1.0f, 0.0f);
}

/* KI-1111: lnv_si_enqueue_msg_ must not hold inst->mu across lnv_platform_wake, otherwise a
 * live-resize EventWatch callback calling lnv_si_drain_to_platform_ forms an AB-BA deadlock;
 * and lnv_si_clear_attached_platform_ must wait until any in-flight wake returns. */
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
typedef struct Ki1111State_ {
    LnvMutex mu;
    LnvCondVar cv;
    bool mode_sleep;
    bool entered_wake;
    bool main_drained;
    bool wake_saw_drain;
    bool wake_exited;
    const LnvPlatformBackendIface *orig_be;
} Ki1111State_;

static Ki1111State_ *g_ki1111_state_ = NULL;

static void ki1111_fake_wake_(LnvPlatform *p)
{
    Ki1111State_ *s = g_ki1111_state_;
    if (s != NULL) {
        if (s->mode_sleep) {
            lnv_mutex_lock(&s->mu);
            s->entered_wake = true;
            lnv_cond_broadcast(&s->cv);
            lnv_mutex_unlock(&s->mu);
            lnv_sleep_ns(80LL * LNV_NS_PER_MS);
            lnv_mutex_lock(&s->mu);
            s->wake_exited = true;
            lnv_cond_broadcast(&s->cv);
            lnv_mutex_unlock(&s->mu);
        } else {
            lnv_mutex_lock(&s->mu);
            s->entered_wake = true;
            lnv_cond_broadcast(&s->cv);
            if (!s->main_drained) {
                (void)lnv_cond_wait_timeout(&s->cv, &s->mu, 1500LL * LNV_NS_PER_MS);
            }
            s->wake_saw_drain = s->main_drained;
            lnv_mutex_unlock(&s->mu);
        }
    }
    if (s != NULL && s->orig_be != NULL && s->orig_be->wake != NULL) {
        s->orig_be->wake(p);
    }
}

typedef struct Ki1111Sender_ {
    char app_id[64];
    const char *arg;
    LnvResult res;
    bool is_primary;
} Ki1111Sender_;

static void ki1111_sender_entry_(void *user)
{
    Ki1111Sender_ *snd = (Ki1111Sender_ *)user;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *sctx = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    LnvSingleInstance *sec = NULL;
    const char *av[2];
    if (lnv_context_create(&cd, &sctx) != LNV_OK) {
        snd->res = LNV_ERR_OUT_OF_MEMORY;
        return;
    }
    av[0] = "ignored.exe";
    av[1] = snd->arg;
    sd.app_id = snd->app_id;
    sd.argc = 2;
    sd.argv = av;
    sd.forward_timeout_ms = 3000u;
    snd->res = lnv_single_instance_acquire(sctx, &sd, &sec, &snd->is_primary);
    if (sec != NULL) lnv_single_instance_destroy(sec);
    lnv_context_destroy(sctx);
}

#endif

static void test_host_ki1111_si_wake_outside_lock(void)
{
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
    HostFx f;
    Ki1111State_ s;
    LnvPlatformBackendIface fake_be;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    LnvSingleInstance *primary = NULL;
    bool is_primary = false;
    char app_id[64];
    Ki1111Sender_ snd;
    LnvThread *th = NULL;
    bool saw_exited = false;

    LNV_REQUIRE(hfx_init(&f, true));
    memset(&s, 0, sizeof(s));
    LNV_REQUIRE(lnv_mutex_init(&s.mu) == LNV_OK);
    LNV_REQUIRE(lnv_cond_init(&s.cv) == LNV_OK);
    s.orig_be = f.p->be;
    fake_be = *f.p->be;
    fake_be.wake = ki1111_fake_wake_;
    g_ki1111_state_ = &s;
    f.p->be = &fake_be;

    snprintf(app_id, sizeof(app_id), "lnv.ki1111.%llu.%lu",
             (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
             (unsigned long)(uintptr_t)&sd);
    sd.app_id = app_id;
    sd.forward_timeout_ms = 3000u;
    LNV_REQUIRE(lnv_single_instance_acquire(f.ctx, &sd, &primary, &is_primary) == LNV_OK);
    LNV_REQUIRE(is_primary && primary != NULL);
    LNV_REQUIRE(lnv_single_instance_attach_platform(primary, f.p) == LNV_OK);

    /* Part 1: drain must not block waiting for inst->mu while listener is inside wake. */
    memset(&snd, 0, sizeof(snd));
    memcpy(snd.app_id, app_id, sizeof(app_id));
    snd.arg = "first.txt";
    snd.is_primary = true;
    LNV_REQUIRE(lnv_thread_create(lnv_default_allocator(), ki1111_sender_entry_, &snd, "ki1111-s1", &th) == LNV_OK);

    lnv_mutex_lock(&s.mu);
    if (!s.entered_wake) {
        (void)lnv_cond_wait_timeout(&s.cv, &s.mu, 3000LL * LNV_NS_PER_MS);
    }
    LNV_CHECK(s.entered_wake);
    lnv_mutex_unlock(&s.mu);

    /* On old code, this blocks on inst->mu until ki1111_fake_wake_ times out after 1500 ms. */
    lnv_si_drain_to_platform_(primary, f.p);
    lnv_mutex_lock(&s.mu);
    s.main_drained = true;
    lnv_cond_broadcast(&s.cv);
    lnv_mutex_unlock(&s.mu);

    lnv_thread_join(th);
    th = NULL;
    LNV_CHECK_OK(snd.res);
    LNV_CHECK(!snd.is_primary);
    LNV_CHECK(s.wake_saw_drain);

    /* Part 2: clear_attached_platform_ must wait until an in-flight wake has returned. */
    lnv_mutex_lock(&s.mu);
    s.mode_sleep = true;
    s.entered_wake = false;
    s.wake_exited = false;
    lnv_mutex_unlock(&s.mu);

    memset(&snd, 0, sizeof(snd));
    memcpy(snd.app_id, app_id, sizeof(app_id));
    snd.arg = "second.txt";
    snd.is_primary = true;
    LNV_REQUIRE(lnv_thread_create(lnv_default_allocator(), ki1111_sender_entry_, &snd, "ki1111-s2", &th) == LNV_OK);

    lnv_mutex_lock(&s.mu);
    if (!s.entered_wake) {
        (void)lnv_cond_wait_timeout(&s.cv, &s.mu, 3000LL * LNV_NS_PER_MS);
    }
    LNV_CHECK(s.entered_wake);
    lnv_mutex_unlock(&s.mu);

    lnv_si_clear_attached_platform_(primary, f.p);
    lnv_mutex_lock(&s.mu);
    saw_exited = s.wake_exited;
    lnv_mutex_unlock(&s.mu);
    LNV_CHECK(saw_exited);

    lnv_thread_join(th);
    th = NULL;
    LNV_CHECK_OK(snd.res);

    lnv_single_instance_destroy(primary);
    f.p->be = s.orig_be;
    g_ki1111_state_ = NULL;
    lnv_cond_destroy(&s.cv);
    lnv_mutex_destroy(&s.mu);
    hfx_destroy(&f);
#endif
}

/* KI-2143: SDL's clock on Linux does not run at the speed of ours. Here it is 0.3 % fast, as in a virtual machine, for ten hours. */
static void test_host_event_time(void)
{
    const int64_t start = 5000 * LNV_NS_PER_MS, stamp_start = 77 * LNV_NS_PER_MS;
    int64_t last = 0, i, t;
    for (i = 0; i < 36000; ++i) {
        const int64_t past = i * 1000 * LNV_NS_PER_MS;                 /* events of 40, 20 and 20 ms ago */
        const int64_t now = start + past, stamped = stamp_start + past + past / 1000 * 3;
        const int64_t t40 = lnv_platform_event_time_(now, stamped, stamped - 40 * LNV_NS_PER_MS, &last);
        const int64_t t20 = lnv_platform_event_time_(now, stamped, stamped - 20 * LNV_NS_PER_MS, &last);
        if (t40 != now - 40 * LNV_NS_PER_MS || t20 != now - 20 * LNV_NS_PER_MS) break;
        if (lnv_platform_event_time_(now, stamped, stamped - 20 * LNV_NS_PER_MS, &last) != t20) break;
    }
    LNV_CHECK_EQ_INT(i, 36000);
    last = 0;
    t = lnv_platform_event_time_(1000, 500, 400, &last);
    LNV_CHECK_EQ_INT(t, 900);
    LNV_CHECK_EQ_INT(lnv_platform_event_time_(1000, 500, 300, &last), 900);      /* older than the one before it */
    LNV_CHECK_EQ_INT(lnv_platform_event_time_(1010, 510, 600, &last), 1010);     /* from the future */
    LNV_CHECK_EQ_INT(lnv_platform_event_time_(1020, 520, 0, &last), 1020);       /* not stamped */
    LNV_CHECK_EQ_INT(lnv_platform_event_time_(1015, 530, 529, &last), 1015);     /* and never later than now */
}

#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
typedef struct SiBatchSender_ {
    const char *app_id;
    char prefix;
    uint32_t count;
    LnvAtomicU32 *go;
    LnvAtomicU32 *ready;
    LnvResult res;
    bool is_primary;
} SiBatchSender_;

static void si_batch_sender_fn_(void *arg)
{
    SiBatchSender_ *s = (SiBatchSender_ *)arg;
    LnvContext *sctx = NULL;
    LnvSingleInstance *sec = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    char bufs[101][32];
    const char *av[101];
    uint32_t i;
    av[0] = "ignored-prog";
    for (i = 0u; i < s->count && i < 100u; ++i) {
        snprintf(bufs[i + 1u], sizeof(bufs[i + 1u]), "%c-%03u.dat", s->prefix, (unsigned)i);
        av[i + 1u] = bufs[i + 1u];
    }
    s->is_primary = true;
    if (lnv_context_create(NULL, &sctx) != LNV_OK) { s->res = LNV_ERR_IO; return; }
    sd.app_id = s->app_id;
    sd.argc = (int)(s->count + 1u);
    sd.argv = av;
    sd.working_dir = "/concurrent";
    sd.forward_timeout_ms = 3000u;
    (void)lnv_atomic_fetch_add_u32(s->ready, 1u, LNV_ORDER_RELEASE);
    while (lnv_atomic_load_u32(s->go, LNV_ORDER_ACQUIRE) == 0u) {
        lnv_sleep_ns(100 * 1000ll);
    }
    s->res = lnv_single_instance_acquire(sctx, &sd, &sec, &s->is_primary);
    if (sec != NULL) lnv_single_instance_destroy(sec);
    lnv_context_destroy(sctx);
}

typedef struct SiV1MockPeer_ {
    const LnvAllocator *alloc;
    uint32_t v2_rejected;
    uint32_t v1_accepted;
    uint32_t total_args;
    bool order_ok;
} SiV1MockPeer_;

static LnvResult si_v1_mock_send_(void *user, const uint8_t *wire, size_t wire_len, int64_t deadline_ns)
{
    SiV1MockPeer_ *m = (SiV1MockPeer_ *)user;
    uint32_t ver = 0u;
    LnvSiMsg_ msg;
    uint32_t i;
    LNV_UNUSED(deadline_ns);
    if (wire_len < 16u) return LNV_ERR_IO;
    ver = (uint32_t)wire[4] | ((uint32_t)wire[5] << 8u) | ((uint32_t)wire[6] << 16u) | ((uint32_t)wire[7] << 24u);
    if (ver != 1u) {
        /* Simulate an older v1 primary disconnecting without ACK on version != 1. */
        m->v2_rejected++;
        return LNV_ERR_NOT_FOUND;
    }
    if (lnv_si_decode_msg_(m->alloc, wire, wire_len, &msg) != LNV_OK) return LNV_ERR_IO;
    for (i = 0u; i < msg.argc; ++i) {
        char exp[24];
        snprintf(exp, sizeof(exp), "c-%03u.txt", (unsigned)(m->total_args + i));
        if (strcmp(msg.argv[i], exp) != 0) m->order_ok = false;
    }
    m->total_args += msg.argc;
    m->v1_accepted++;
    lnv_si_msg_free_(m->alloc, &msg);
    return LNV_OK;
}
#endif

/* KI-1101: batched v2 wire protocol merges multi-chunk forwards into one LNV_EVENT_OPEN_FILES,
 * keeps concurrent multi-chunk senders un-interleaved, and remains v1-compatible without drops. */
static void test_host_single_instance_batch_v2_and_compat(void)
{
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
    LnvTrackingAllocator tr;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    LnvSingleInstance *primary = NULL;
    LnvSingleInstance *sec = NULL;
    bool is_primary = false;
    char app_id[64];
    LnvAllocStats st;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    /* 0. v2 wire codec roundtrip and rejection of invalid version / batch metadata. */
    {
        static const char *const k_v2_args[] = {"one.txt", "two.txt"};
        uint8_t *wire = NULL;
        size_t wire_len = 0u;
        LnvSiMsg_ msg;
        LNV_CHECK_OK(lnv_si_encode_msg_v2_(&tr.iface, 777u, 0x1122334455667788ull, 1u, 3u,
                                           2, k_v2_args, "/v2", "tok-v2", &wire, &wire_len));
        LNV_REQUIRE(wire != NULL && wire_len > 44u);
        LNV_CHECK_OK(lnv_si_decode_msg_(&tr.iface, wire, wire_len, &msg));
        LNV_CHECK_EQ_U64(msg.sender_pid, 777u);
        LNV_CHECK_EQ_U64(msg.batch_id, 0x1122334455667788ull);
        LNV_CHECK_EQ_U64(msg.batch_index, 1u);
        LNV_CHECK_EQ_U64(msg.batch_count, 3u);
        LNV_CHECK_EQ_U64(msg.argc, 2u);
        LNV_CHECK(strcmp(msg.argv[1], "two.txt") == 0);
        lnv_si_msg_free_(&tr.iface, &msg);

        wire[4] = 3u; /* unsupported version 3 */
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, wire, wire_len, &msg), LNV_ERR_INVALID_DATA);
        wire[4] = 2u;
        memset(wire + 16u, 0, 8u); /* batch_id == 0 */
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, wire, wire_len, &msg), LNV_ERR_INVALID_DATA);
        wire[16] = 1u;
        wire[24] = 3u; /* batch_index == batch_count (out of range) */
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, wire, wire_len, &msg), LNV_ERR_INVALID_DATA);
        wire[24] = 0u;
        wire[28] = 65u; /* batch_count > 64 */
        LNV_CHECK_EQ_INT(lnv_si_decode_msg_(&tr.iface, wire, wire_len, &msg), LNV_ERR_INVALID_DATA);
        lnv_free(&tr.iface, wire, wire_len, 1u);

        LNV_CHECK_EQ_INT(lnv_si_encode_msg_v2_(&tr.iface, 1u, 0ull, 0u, 2u, 0, NULL, NULL, NULL, &wire, &wire_len),
                         LNV_ERR_INVALID_ARGUMENT);
        LNV_CHECK_EQ_INT(lnv_si_encode_msg_v2_(&tr.iface, 1u, 1ull, 2u, 2u, 0, NULL, NULL, NULL, &wire, &wire_len),
                         LNV_ERR_INVALID_ARGUMENT);
    }

    /* 0b. Mixed-version v2 secondary -> old v1 primary falls back to v1 without dropping any args. */
    {
        char bufs[100][24];
        const char *av[100];
        SiV1MockPeer_ peer;
        bool sent_any = false;
        uint32_t i;
        av[0] = "ignored-prog";
        for (i = 0u; i < 99u; ++i) {
            snprintf(bufs[i + 1u], sizeof(bufs[i + 1u]), "c-%03u.txt", (unsigned)i);
            av[i + 1u] = bufs[i + 1u];
        }
        memset(&peer, 0, sizeof(peer));
        peer.alloc = &tr.iface;
        peer.order_ok = true;
        LNV_CHECK_OK(lnv_si_forward_batched_for_test_(ctx, &tr.iface, 1234u, 100, av, "/compat", "tok-c",
                                                      lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS,
                                                      si_v1_mock_send_, &peer, &sent_any));
        LNV_CHECK_EQ_U64(peer.v2_rejected, 1u);
        LNV_CHECK_EQ_U64(peer.v1_accepted, 2u); /* 64 + 35 in v1 fallback */
        LNV_CHECK_EQ_U64(peer.total_args, 99u);
        LNV_CHECK(peer.order_ok);
    }

    snprintf(app_id, sizeof(app_id), "lnv.si.v2.%llu.%lu",
             (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
             (unsigned long)(uintptr_t)&sd);
    sd.app_id = app_id;
    sd.forward_timeout_ms = 3000u;
    LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
    LNV_REQUIRE(is_primary && primary != NULL);
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_single_instance_attach_platform(primary, p) == LNV_OK);

    /* 1. Single 150-arg forward (3 wire batches: 64 + 64 + 22) must arrive as ONE OPEN_FILES event. */
    {
        char bufs[151][24];
        const char *av[151];
        uint32_t i, ev_count = 0u, got_args = 0u;
        int64_t end;
        av[0] = "ignored-prog";
        for (i = 0u; i < 150u; ++i) {
            snprintf(bufs[i + 1u], sizeof(bufs[i + 1u]), "m-%03u.mkv", (unsigned)i);
            av[i + 1u] = bufs[i + 1u];
        }
        sd.argc = 151;
        sd.argv = av;
        sd.working_dir = "/merged-150";
        LNV_CHECK_OK(lnv_single_instance_acquire(ctx, &sd, &sec, &is_primary));
        LNV_CHECK(!is_primary && sec == NULL);

        end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (ev_count == 0u && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES) {
                    ev_count++;
                    got_args += ev.u.open_files.count;
                    LNV_CHECK(ev.u.open_files.working_dir != NULL &&
                              strcmp(ev.u.open_files.working_dir, "/merged-150") == 0);
                    for (i = 0u; i < ev.u.open_files.count; ++i) {
                        char exp[24];
                        snprintf(exp, sizeof(exp), "m-%03u.mkv", (unsigned)i);
                        LNV_CHECK(strcmp(ev.u.open_files.paths[i], exp) == 0);
                    }
                }
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        /* Wait briefly to confirm no stray extra split events arrive. */
        lnv_sleep_ns(50 * LNV_NS_PER_MS);
        {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES) { ev_count++; got_args += ev.u.open_files.count; }
            }
        }
        LNV_CHECK_EQ_U64(ev_count, 1u);
        LNV_CHECK_EQ_U64(got_args, 150u);
    }

    /* 2. Two concurrent 100-arg senders must produce 2 un-interleaved events of 100 paths each. */
    {
        SiBatchSender_ sa, sb;
        LnvThread *ta = NULL, *tb = NULL;
        LnvAtomicU32 go, ready;
        uint32_t got_a = 0u, got_b = 0u, ev_count = 0u;
        int64_t end;
        lnv_atomic_store_u32(&go, 0u, LNV_ORDER_RELAXED);
        lnv_atomic_store_u32(&ready, 0u, LNV_ORDER_RELAXED);
        memset(&sa, 0, sizeof(sa));
        memset(&sb, 0, sizeof(sb));
        sa.app_id = app_id; sa.prefix = 'A'; sa.count = 100u; sa.go = &go; sa.ready = &ready;
        sb.app_id = app_id; sb.prefix = 'B'; sb.count = 100u; sb.go = &go; sb.ready = &ready;
        LNV_REQUIRE(lnv_thread_create(NULL, si_batch_sender_fn_, &sa, "si-ba", &ta) == LNV_OK);
        LNV_REQUIRE(lnv_thread_create(NULL, si_batch_sender_fn_, &sb, "si-bb", &tb) == LNV_OK);
        while (lnv_atomic_load_u32(&ready, LNV_ORDER_ACQUIRE) < 2u) lnv_sleep_ns(100 * 1000ll);
        lnv_atomic_store_u32(&go, 1u, LNV_ORDER_RELEASE);
        lnv_thread_join(ta);
        lnv_thread_join(tb);
        LNV_CHECK_OK(sa.res);
        LNV_CHECK_OK(sb.res);
        LNV_CHECK(!sa.is_primary && !sb.is_primary);

        end = lnv_time_now_ns() + 2000LL * LNV_NS_PER_MS;
        while (ev_count < 2u && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES) {
                    uint32_t k;
                    char pfx = (ev.u.open_files.count > 0u) ? ev.u.open_files.paths[0][0] : '?';
                    ev_count++;
                    LNV_CHECK_EQ_U64(ev.u.open_files.count, 100u);
                    for (k = 0u; k < ev.u.open_files.count; ++k) {
                        char exp[32];
                        snprintf(exp, sizeof(exp), "%c-%03u.dat", pfx, (unsigned)k);
                        LNV_CHECK(strcmp(ev.u.open_files.paths[k], exp) == 0);
                    }
                    if (pfx == 'A') got_a++;
                    else if (pfx == 'B') got_b++;
                }
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK_EQ_U64(ev_count, 2u);
        LNV_CHECK_EQ_U64(got_a, 1u);
        LNV_CHECK_EQ_U64(got_b, 1u);
    }

    LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, NULL));
    lnv_single_instance_destroy(primary);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    lnv_tracking_allocator_destroy(&tr);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
#endif
}

#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
static void si_warn_sink_write_(void *user, const LnvLogRecord *rec)
{
    if (rec != NULL && rec->level == LNV_LOG_WARN) {
        (void)lnv_atomic_fetch_add_u32((LnvAtomicU32 *)user, 1u, LNV_ORDER_RELAXED);
    }
}

static bool si_send_raw_wire_(const char *ep, const uint8_t *wire, size_t wire_len)
{
#if defined(_WIN32)
    WCHAR ep_w[128];
    size_t i;
    HANDLE cp = INVALID_HANDLE_VALUE;
    DWORD wr = 0u, rd = 0u;
    uint8_t ack[4];
    for (i = 0u; ep[i] != '\0' && i < 127u; ++i) ep_w[i] = (WCHAR)(unsigned char)ep[i];
    ep_w[i] = L'\0';
    for (i = 0u; i < 40u; ++i) {
        cp = CreateFileW(ep_w, GENERIC_READ | GENERIC_WRITE, 0u, NULL, OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, NULL);
        if (cp != INVALID_HANDLE_VALUE) break;
        if (GetLastError() == ERROR_PIPE_BUSY) (void)WaitNamedPipeW(ep_w, 50u);
        else lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    if (cp == INVALID_HANDLE_VALUE) return false;
    if (!WriteFile(cp, wire, (DWORD)wire_len, &wr, NULL) || wr != (DWORD)wire_len) {
        CloseHandle(cp);
        return false;
    }
    if (!ReadFile(cp, ack, sizeof(ack), &rd, NULL) || rd != sizeof(ack)) {
        CloseHandle(cp);
        return false;
    }
    CloseHandle(cp);
    return ack[0] == 'O' && ack[1] == 'K';
#else
    struct sockaddr_un addr;
    int fd;
    size_t sent = 0u, got = 0u;
    uint8_t ack[4];
    if (strlen(ep) >= sizeof(addr.sun_path)) return false;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, ep, strlen(ep) + 1u);
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return false;
    if (connect(fd, (const struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
        close(fd);
        return false;
    }
    while (sent < wire_len) {
        ssize_t n = send(fd, wire + sent, wire_len - sent, 0);
        if (n <= 0) { close(fd); return false; }
        sent += (size_t)n;
    }
    while (got < sizeof(ack)) {
        ssize_t n = recv(fd, ack + got, sizeof(ack) - got, 0);
        if (n <= 0) { close(fd); return false; }
        got += (size_t)n;
    }
    close(fd);
    return ack[0] == 'O' && ack[1] == 'K';
#endif
}
#endif

/* KI-1101 review: incomplete v2 batches must never be ACK'd and silently dropped — timeouts wake
 * the listener on their own and deliver merged partial chunks with a warning, slot evictions
 * deliver the evicted partial batch with a warning, and slot/merge OOM delivers chunks directly. */
static void test_host_single_instance_partial_batch_delivery(void)
{
#if !defined(__ANDROID__) && !(defined(__APPLE__) && defined(TARGET_OS_IPHONE) && TARGET_OS_IPHONE && !TARGET_OS_OSX)
    LnvTrackingAllocator tr;
    LnvAtomicU32 warn_count;
    LnvLogSink sink;
    LnvContextDesc cd = lnv_context_desc_default();
    LnvContext *ctx = NULL;
    LnvPlatformDesc pd = lnv_platform_desc_default();
    LnvPlatform *p = NULL;
    LnvSingleInstanceDesc sd = lnv_single_instance_desc_default();
    LnvSingleInstance *primary = NULL;
    bool is_primary = false;
    char app_id[64], ep[128];
    LnvAllocStats st;

    lnv_atomic_store_u32(&warn_count, 0u, LNV_ORDER_RELAXED);
    memset(&sink, 0, sizeof(sink));
    sink.size = sizeof(sink);
    sink.write = si_warn_sink_write_;
    sink.user = &warn_count;
    sink.min_level = LNV_LOG_WARN;

    LNV_REQUIRE(lnv_tracking_allocator_init(&tr, lnv_default_allocator()) == LNV_OK);
    cd.allocator = &tr.iface;
    cd.log = &sink;
    LNV_REQUIRE(lnv_context_create(&cd, &ctx) == LNV_OK);

    snprintf(app_id, sizeof(app_id), "lnv.si.part.%llu.%lu",
             (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
             (unsigned long)(uintptr_t)&sd);
    sd.app_id = app_id;
    sd.forward_timeout_ms = 3000u;
    lnv_si_set_assembly_timeout_for_test_(120u);
    LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &primary, &is_primary) == LNV_OK);
    LNV_REQUIRE(is_primary && primary != NULL);
    LNV_REQUIRE(lnv_si_get_endpoint_for_test_(primary, ep, sizeof(ep)));
    pd.backend = LNV_PLATFORM_BACKEND_HOST;
    LNV_REQUIRE(lnv_platform_create(ctx, &pd, &p) == LNV_OK);
    LNV_REQUIRE(lnv_single_instance_attach_platform(primary, p) == LNV_OK);

    /* 1. Incomplete batch times out without any subsequent message: listener wakes itself,
     *    merges chunks 0 and 2, delivers one OPEN_FILES event, and logs a warning. */
    {
        static const char *const k_c0[] = {"to-0.txt"};
        static const char *const k_c2[] = {"to-2.txt"};
        uint8_t *w0 = NULL, *w2 = NULL;
        size_t l0 = 0u, l2 = 0u;
        uint32_t w_before = lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED);
        LnvEvent ev;
        bool got = false;
        LNV_REQUIRE(lnv_si_encode_msg_v2_(&tr.iface, 4001u, 0xA001ull, 0u, 3u, 1, k_c0, "/to", NULL, &w0, &l0) == LNV_OK);
        LNV_REQUIRE(lnv_si_encode_msg_v2_(&tr.iface, 4001u, 0xA001ull, 2u, 3u, 1, k_c2, "/to", NULL, &w2, &l2) == LNV_OK);
        LNV_CHECK(si_send_raw_wire_(ep, w0, l0));
        LNV_CHECK(si_send_raw_wire_(ep, w2, l2));
        lnv_free(&tr.iface, w0, l0, 1u);
        lnv_free(&tr.iface, w2, l2, 1u);

        /* Wait without sending anything else; listener must wake on its own after ~120ms. */
        if (lnv_platform_wait_event(p, 1200 * LNV_NS_PER_MS, &ev) && ev.type == LNV_EVENT_OPEN_FILES) {
            got = true;
            LNV_CHECK_EQ_U64(ev.u.open_files.count, 2u);
            if (ev.u.open_files.count == 2u) {
                LNV_CHECK(strcmp(ev.u.open_files.paths[0], "to-0.txt") == 0);
                LNV_CHECK(strcmp(ev.u.open_files.paths[1], "to-2.txt") == 0);
            }
        }
        LNV_CHECK(got);
        LNV_CHECK(lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED) > w_before);
    }

    /* 2. Evicting the oldest of 8 incomplete slots delivers its partial chunks merged + warns. */
    lnv_si_set_assembly_timeout_for_test_(5000u);
    {
        static const char *const k_e0[] = {"ev-a.txt"};
        static const char *const k_e1[] = {"ev-b.txt"};
        uint8_t *wire = NULL;
        size_t wlen = 0u;
        uint32_t k, w_before = lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED);
        bool got_evicted = false;
        int64_t end;

        LNV_REQUIRE(lnv_si_encode_msg_v2_(&tr.iface, 4002u, 0xB000ull, 0u, 3u, 1, k_e0, "/ev", NULL, &wire, &wlen) == LNV_OK);
        LNV_CHECK(si_send_raw_wire_(ep, wire, wlen));
        lnv_free(&tr.iface, wire, wlen, 1u);
        LNV_REQUIRE(lnv_si_encode_msg_v2_(&tr.iface, 4002u, 0xB000ull, 1u, 3u, 1, k_e1, "/ev", NULL, &wire, &wlen) == LNV_OK);
        LNV_CHECK(si_send_raw_wire_(ep, wire, wlen));
        lnv_free(&tr.iface, wire, wlen, 1u);
        lnv_sleep_ns(5 * LNV_NS_PER_MS);

        for (k = 1u; k <= 8u; ++k) {
            char name[32];
            const char *av[1];
            snprintf(name, sizeof(name), "fill-%u.txt", (unsigned)k);
            av[0] = name;
            LNV_REQUIRE(lnv_si_encode_msg_v2_(&tr.iface, 4002u, 0xB000ull + (uint64_t)k, 0u, 2u, 1, av, "/fill", NULL, &wire, &wlen) == LNV_OK);
            LNV_CHECK(si_send_raw_wire_(ep, wire, wlen));
            lnv_free(&tr.iface, wire, wlen, 1u);
            lnv_sleep_ns(2 * LNV_NS_PER_MS);
        }

        end = lnv_time_now_ns() + 1000LL * LNV_NS_PER_MS;
        while (!got_evicted && lnv_time_now_ns() < end) {
            LnvEvent ev;
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 2u &&
                    strcmp(ev.u.open_files.paths[0], "ev-a.txt") == 0 &&
                    strcmp(ev.u.open_files.paths[1], "ev-b.txt") == 0) {
                    got_evicted = true;
                }
            }
            if (!got_evicted) lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
        LNV_CHECK(got_evicted);
        LNV_CHECK(lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED) > w_before);
    }

    /* 3. Slot allocation OOM and merge allocation OOM both deliver chunks directly (zero drop). */
    lnv_si_set_assembly_timeout_for_test_(0u);
    LNV_CHECK_OK(lnv_single_instance_attach_platform(primary, NULL));
    lnv_single_instance_destroy(primary);
    primary = NULL;
    {
        /* Fresh primary with idle listener so main thread can drive lnv_si_ingest_for_test_ deterministically. */
        LnvSingleInstance *oom_pri = NULL;
        bool oom_is_pri = false;
        char oom_id[64];
        snprintf(oom_id, sizeof(oom_id), "lnv.si.oom.%llu.%lu",
                 (unsigned long long)(lnv_time_now_ns() & 0xFFFFFFFFull),
                 (unsigned long)(uintptr_t)&oom_id);
        sd.app_id = oom_id;
        LNV_REQUIRE(lnv_single_instance_acquire(ctx, &sd, &oom_pri, &oom_is_pri) == LNV_OK && oom_is_pri);

        /* 3a. Slot allocation OOM: chunk delivered directly. */
        {
            static const char *const k_s0[] = {"slot-oom.txt"};
            uint8_t *wire = NULL;
            size_t wlen = 0u;
            LnvSiMsg_ msg;
            uint32_t w_before = lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED);
            LnvEvent ev;
            bool got = false;
            LNV_REQUIRE(lnv_si_encode_msg_v2_(lnv_context_allocator(ctx), 5001u, 0xC001ull, 0u, 2u, 1, k_s0, "/soom", NULL, &wire, &wlen) == LNV_OK);
            LNV_REQUIRE(lnv_si_decode_msg_(lnv_context_allocator(ctx), wire, wlen, &msg) == LNV_OK);
            lnv_free(lnv_context_allocator(ctx), wire, wlen, 1u);

            lnv_tracking_allocator_fail_after(&tr, 0);
            lnv_si_ingest_for_test_(oom_pri, &msg);
            lnv_tracking_allocator_fail_after(&tr, -1);

            LNV_CHECK_OK(lnv_single_instance_attach_platform(oom_pri, p));
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 1u &&
                    strcmp(ev.u.open_files.paths[0], "slot-oom.txt") == 0) {
                    got = true;
                }
            }
            LNV_CHECK(got);
            LNV_CHECK(lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED) > w_before);
            LNV_CHECK_OK(lnv_single_instance_attach_platform(oom_pri, NULL));
        }

        /* 3b. Merge allocation OOM: both chunks delivered separately, none lost. */
        {
            static const char *const k_m0[] = {"merge-oom-0.txt"};
            static const char *const k_m1[] = {"merge-oom-1.txt"};
            uint8_t *w0 = NULL, *w1 = NULL;
            size_t l0 = 0u, l1 = 0u;
            LnvSiMsg_ m0, m1;
            uint32_t w_before = lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED);
            LnvEvent ev;
            bool got0 = false, got1 = false;
            LNV_REQUIRE(lnv_si_encode_msg_v2_(lnv_context_allocator(ctx), 5002u, 0xC002ull, 0u, 2u, 1, k_m0, "/moom", NULL, &w0, &l0) == LNV_OK);
            LNV_REQUIRE(lnv_si_encode_msg_v2_(lnv_context_allocator(ctx), 5002u, 0xC002ull, 1u, 2u, 1, k_m1, "/moom", NULL, &w1, &l1) == LNV_OK);
            LNV_REQUIRE(lnv_si_decode_msg_(lnv_context_allocator(ctx), w0, l0, &m0) == LNV_OK);
            LNV_REQUIRE(lnv_si_decode_msg_(lnv_context_allocator(ctx), w1, l1, &m1) == LNV_OK);
            lnv_free(lnv_context_allocator(ctx), w0, l0, 1u);
            lnv_free(lnv_context_allocator(ctx), w1, l1, 1u);

            lnv_si_ingest_for_test_(oom_pri, &m0);
            lnv_tracking_allocator_fail_after(&tr, 0);
            lnv_si_ingest_for_test_(oom_pri, &m1);
            lnv_tracking_allocator_fail_after(&tr, -1);

            LNV_CHECK_OK(lnv_single_instance_attach_platform(oom_pri, p));
            while (lnv_platform_poll_event(p, &ev)) {
                if (ev.type == LNV_EVENT_OPEN_FILES && ev.u.open_files.count == 1u) {
                    if (strcmp(ev.u.open_files.paths[0], "merge-oom-0.txt") == 0) got0 = true;
                    if (strcmp(ev.u.open_files.paths[0], "merge-oom-1.txt") == 0) got1 = true;
                }
            }
            LNV_CHECK(got0 && got1);
            LNV_CHECK(lnv_atomic_load_u32(&warn_count, LNV_ORDER_RELAXED) > w_before);
            LNV_CHECK_OK(lnv_single_instance_attach_platform(oom_pri, NULL));
        }

        lnv_single_instance_destroy(oom_pri);
    }

    lnv_si_set_assembly_timeout_for_test_(0u);
    lnv_platform_destroy(p);
    lnv_context_destroy(ctx);
    lnv_tracking_allocator_stats(&tr, &st);
    lnv_tracking_allocator_destroy(&tr);
    LNV_CHECK_EQ_U64(st.live_bytes, 0u);
#endif
}

LNV_TEST_SUITE(platform_host) = {
    {"platform.host.basics", test_host_basics},
    {"platform.host.events", test_host_events},
    {"platform.host.wait_and_threads", test_host_wait_and_threads},
    {"platform.host.leak_report", test_host_leak_report},
    {"platform.host.wait_huge_timeout", test_host_wait_huge_timeout},
    {"platform.host.scale_nonfinite", test_host_scale_nonfinite},
    {"platform.host.set_title_wrong_thread", test_host_set_title_wrong_thread},
    {"platform.host.set_title_failure_keeps_cached", test_host_set_title_failure_keeps_cached},
    {"platform.host.create_args", test_platform_create_args},
    {"platform.host.app_id", test_platform_app_id},
    {"platform.host.open_url_and_hit_test", test_host_open_url_and_hit_test},
    {"platform.host.raw_input", test_host_raw_input},
    {"platform.host.rfc0021_services_versioning", test_rfc0021_services_versioning},
    {"platform.host.caps_ex_and_window_metadata", test_host_caps_ex_and_window_metadata},
    {"platform.host.parent_destroy_detach_failure_safety", test_host_parent_destroy_detach_failure_safety},
    {"platform.host.deep_chain_and_reparent_detach_failure", test_host_deep_chain_and_reparent_detach_failure},
    {"platform.host.cross_window_ime_coordination", test_host_cross_window_ime_coordination},
    {"platform.host.ime_callback_reentrancy_and_destroy_safety", test_host_ime_callback_reentrancy_and_destroy_safety},
    {"platform.host.ime_backend_failure_propagation_and_retry", test_host_ime_backend_failure_propagation_and_retry},
    {"platform.host.clipboard_mime_syntax_limits_and_lifecycle", test_host_clipboard_mime_syntax_limits_and_lifecycle},
    {"platform.host.clipboard_text_validation_and_reentrancy", test_host_clipboard_text_validation_and_reentrancy},
    {"platform.host.clipboard_image_bmp", test_host_clipboard_image_bmp},
    {"platform.host.batch3_prD_fixes", test_host_batch3_prD_fixes},
    {"platform.host.locale_direction_and_preferred_locales", test_host_locale_direction_and_preferred_locales},
    {"platform.host.ki297_native_bcp47_converters", test_host_ki297_native_bcp47_converters},
    {"platform.host.android_stubs_and_backend", test_host_android_stubs_and_backend},
    {"platform.host.system_prefs_and_helpers", test_host_system_prefs_and_helpers},
    {"platform.host.tray_validation_atomic_and_lifecycle", test_host_tray_validation_atomic_and_lifecycle},
    {"platform.host.outgoing_dnd_validation_lifecycle_and_cancel",
     test_host_outgoing_dnd_validation_lifecycle_and_cancel},
    {"platform.host.outgoing_dnd_without_memory", test_host_outgoing_dnd_without_memory},
    {"platform.host.drag_who_deletes", test_host_drag_who_deletes},
    {"platform.host.drag_uri_list_and_shell_concurrency",
     test_host_drag_uri_list_and_shell_concurrency},
    {"platform.host.drag_pointer_cancel_and_suppress_release",
     test_host_drag_pointer_cancel_and_suppress_release},
    {"platform.host.app_menu_validation_epoch_and_state",
     test_host_app_menu_validation_epoch_and_state},
    {"platform.host.android_ime_codec_and_diff", test_host_android_ime_codec_and_diff},
    {"platform.host.mobile_insets_text_input_ex_and_orientation",
     test_host_mobile_insets_text_input_ex_and_orientation},
    {"platform.host.single_instance_and_open_files", test_host_single_instance_and_open_files},
    {"platform.host.single_instance_batch_v2_and_compat", test_host_single_instance_batch_v2_and_compat},
    {"platform.host.single_instance_partial_batch_delivery", test_host_single_instance_partial_batch_delivery},
    {"platform.host.destroy_in_live_resize", test_host_destroy_in_live_resize},
    {"platform.host.b4_platform_fixes", test_host_b4_platform_fixes},
    {"platform.host.overlay_window_and_caps_ex", test_host_overlay_window_and_caps_ex},
    {"platform.host.media_clock", test_host_media_clock},
    {"platform.host.media_controls", test_host_media_controls},
    {"platform.host.wheel_units", test_host_wheel_units},
    {"platform.host.pinch_scale", test_host_pinch_scale},
    {"platform.host.event_time", test_host_event_time},
    {"platform.host.ki1111_si_wake_outside_lock", test_host_ki1111_si_wake_outside_lock},
#if defined(__linux__) && !defined(__ANDROID__) && defined(LNV_TEST_PLATFORM_SDL3)
    {"platform.host.linux_fake_dbus_sysprefs", test_host_linux_fake_dbus_sysprefs},
    {"platform.host.linux_dbus_disconnect_and_name", test_host_linux_dbus_disconnect_and_name},
    {"platform.host.linux_dbus_flood_during_a_call", test_host_linux_dbus_flood_during_a_call},
    {"platform.host.linux_dbus_wake_during_a_call", test_host_linux_dbus_wake_during_a_call},
    {"platform.host.linux_dbus_handshake_slow_passes", test_host_linux_dbus_handshake_slow_passes},
    {"platform.host.linux_dbus_handshake_and_queue_cap", test_host_linux_dbus_handshake_and_queue_cap},
    {"platform.host.linux_dbus_large_reply_hup", test_host_linux_dbus_large_reply_hup},
#endif
};
LNV_TEST_SUITE_COUNT(platform_host);
