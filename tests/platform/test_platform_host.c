/*
 * Tests: Platform common layer on the host backend (T1-PLAT-01, RFC-0002): the event queue and the
 * lifetime of event strings, window state following events, host services, waking, argument
 * checks. Runs everywhere, Android included (no display needed).
 * SPDX-License-Identifier: MIT
 */
#include "lnv_test.h"
#include "lunivect/core.h"
#include "lunivect/platform.h"

#include <stdio.h>
#include <string.h>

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
    f->sink.write = host_log;
    f->sink.user = &f->log;
    f->sink.min_level = LNV_LOG_WARN;
    cd.log = &f->sink;
    cd.flags = LNV_CONTEXT_CHECK_THREAD;
    if (lnv_context_create(&cd, &f->ctx) != LNV_OK) return false;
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
    LNV_CHECK_EQ_INT(lnv_platform_window_set_cursor(w, LNV_CURSOR_COUNT), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_OK(lnv_platform_window_set_text_input(w, true, lnv_rect(10, 20, 2, 16)));
    LNV_CHECK(f.host.text_input && f.host.caret.x == 10.0f && f.host.caret.h == 16.0f);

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
    memset(&hs, 0, sizeof(hs));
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

    /* 1. Caps & argument validation */
    memset(&caps, 0, sizeof(caps));
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(NULL, &caps), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, &caps), LNV_ERR_INVALID_ARGUMENT); /* size == 0 */
    caps.size = (uint32_t)sizeof(caps);
    LNV_CHECK_EQ_INT(lnv_platform_raw_input_caps(p, &caps), LNV_OK);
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

LNV_TEST_SUITE(platform_host) = {
    {"platform.host.basics", test_host_basics},
    {"platform.host.events", test_host_events},
    {"platform.host.wait_and_threads", test_host_wait_and_threads},
    {"platform.host.leak_report", test_host_leak_report},
    {"platform.host.create_args", test_platform_create_args},
    {"platform.host.open_url_and_hit_test", test_host_open_url_and_hit_test},
    {"platform.host.raw_input", test_host_raw_input},
};
LNV_TEST_SUITE_COUNT(platform_host);
