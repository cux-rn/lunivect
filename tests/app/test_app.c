/*
 * SPDX-License-Identifier: MIT
 * App module tests (T1-APP-01, RFC-0003).
 *  app.args            argument checks before anything is created (every platform, no display);
 *  conformance.app.*   the main loop on real windows (needs a display, like conformance.platform):
 *                      frame modes, requests and animation, resizing, destroying windows from
 *                      callbacks, close and quit, sleeping without wake-ups, frame statistics and
 *                      CSV, live resize, device loss.
 * The GPU is the software rasterizer (WARP, lavapipe). LNV_TEST_PLATFORM_OPTIONAL=1 turns "no
 * display" into a printed SKIP.
 */
#include "lnv_test.h"
#include "lunivect/app.h"

#if defined(LNV_TEST_APP_SDL3)
#  include <SDL3/SDL.h>
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool env_on(const char *name)
{
    const char *v = getenv(name);
    return v != NULL && v[0] == '1';
}

/* ==== Per-test hang watchdog & step tracker (KI-056) ========================================== */

typedef struct AppWatchdog_ {
    LnvMutex mu;
    LnvCondVar cv;
    LnvThread *th;
    const char *test_name;
    const char *step_name;
    LnvApp *app;
    int64_t deadline_ns;
    int64_t limit_ms;
    bool stop;
    bool initialized;
} AppWatchdog_;

static AppWatchdog_ g_wd_;
static bool g_wd_atexit_registered_ = false;

static void wd_end_(void);

static int64_t wd_timeout_ms_(void)
{
    const char *v = getenv("LNV_TEST_APP_TIMEOUT_MS");
    if (v != NULL && v[0] != '\0') {
        long ms = strtol(v, NULL, 10);
        if (ms >= 1000 && ms <= 600000) return (int64_t)ms;
    }
    return 30000; /* 30 s per conformance.app test (instead of silent 300 s CTest hang) */
}

static void wd_thread_(void *user)
{
    AppWatchdog_ *wd = (AppWatchdog_ *)user;
    lnv_mutex_lock(&wd->mu);
    while (!wd->stop) {
        int64_t now = lnv_time_now_ns();
        int64_t rem = wd->deadline_ns - now;
        if (rem <= 0) {
            const char *tname = wd->test_name != NULL ? wd->test_name : "?";
            const char *sname = wd->step_name != NULL ? wd->step_name : "?";
            int64_t lim = wd->limit_ms;
            /* Call lnv_app_quit under mu so fx_destroy cannot free app concurrently. */
            if (wd->app != NULL) lnv_app_quit(wd->app);
            lnv_mutex_unlock(&wd->mu);
            fprintf(stderr, "\n[TIMEOUT] %s hung > %lld ms at step '%s'\n",
                    tname, (long long)lim, sname);
            fflush(stderr);
            fflush(stdout);
            lnv_sleep_ns(500 * LNV_NS_PER_MS);
            lnv_mutex_lock(&wd->mu);
            if (!wd->stop) {
                lnv_mutex_unlock(&wd->mu);
                _Exit(124);
            }
            break;
        }
        if (rem > 50 * LNV_NS_PER_MS) rem = 50 * LNV_NS_PER_MS;
        (void)lnv_cond_wait_timeout(&wd->cv, &wd->mu, rem);
    }
    lnv_mutex_unlock(&wd->mu);
}

static void wd_begin_(const char *test_name)
{
    if (g_wd_.initialized) wd_end_();
    if (!g_wd_atexit_registered_) {
        (void)atexit(wd_end_);
        g_wd_atexit_registered_ = true;
    }
    memset(&g_wd_, 0, sizeof(g_wd_));
    g_wd_.test_name = test_name;
    g_wd_.step_name = "init";
    g_wd_.limit_ms = wd_timeout_ms_();
    g_wd_.deadline_ns = lnv_time_now_ns() + g_wd_.limit_ms * LNV_NS_PER_MS;
    if (lnv_mutex_init(&g_wd_.mu) != LNV_OK) return;
    if (lnv_cond_init(&g_wd_.cv) != LNV_OK) {
        lnv_mutex_destroy(&g_wd_.mu);
        return;
    }
    g_wd_.initialized = true;
    if (lnv_thread_create(NULL, wd_thread_, &g_wd_, "app_wd", &g_wd_.th) != LNV_OK) {
        g_wd_.th = NULL;
    }
}

static void wd_step_(const char *step_name)
{
    if (!g_wd_.initialized) return;
    lnv_mutex_lock(&g_wd_.mu);
    g_wd_.step_name = step_name;
    lnv_mutex_unlock(&g_wd_.mu);
}

static void wd_set_app_(LnvApp *app)
{
    if (!g_wd_.initialized) return;
    lnv_mutex_lock(&g_wd_.mu);
    g_wd_.app = app;
    lnv_mutex_unlock(&g_wd_.mu);
}

static void wd_end_(void)
{
    if (!g_wd_.initialized) return;
    lnv_mutex_lock(&g_wd_.mu);
    g_wd_.stop = true;
    g_wd_.app = NULL;
    lnv_cond_signal(&g_wd_.cv);
    lnv_mutex_unlock(&g_wd_.mu);
    if (g_wd_.th != NULL) {
        lnv_thread_join(g_wd_.th);
        g_wd_.th = NULL;
    }
    lnv_cond_destroy(&g_wd_.cv);
    lnv_mutex_destroy(&g_wd_.mu);
    g_wd_.initialized = false;
}

typedef struct WinState {
    uint32_t frames;
    uint32_t live_frames;
    uint32_t width, height;
    uint32_t animate_left;       /* frames to ask for after this one */
    bool destroy_in_frame;       /* the frame callback destroys its own window */
    bool bad_timing;             /* present time or refresh interval not set */
} WinState;

typedef struct AppFx {
    LnvContext *ctx;
    LnvApp *app;
    uint32_t lost_events, restored_events, close_events, quit_events;
    bool veto_close;
} AppFx;

static bool fx_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    WinState *ws = (WinState *)fr->window_user;
    LnvGpuColorAttachment att;
    LnvGpuRenderPassDesc rp;
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    memset(&att, 0, sizeof(att));
    att.texture = fr->target;
    att.load = LNV_GPU_LOAD_CLEAR;
    att.store = LNV_GPU_STORE_STORE;
    att.clear[0] = 0.1f;
    att.clear[1] = 0.3f;
    att.clear[2] = 0.6f;
    att.clear[3] = 1.0f;
    rp.color = &att;
    rp.color_count = 1;
    lnv_gpu_cmd_begin_render_pass(fr->cmd, &rp);
    lnv_gpu_cmd_end_render_pass(fr->cmd);
    if (ws == NULL) return false;
    ws->frames++;
    if (fr->live_resize) ws->live_frames++;
    ws->width = fr->width;
    ws->height = fr->height;
    if (fr->present_time_ns <= 0 || fr->refresh_interval_ns <= 0 || fr->frame_number == 0) ws->bad_timing = true;
    if (ws->destroy_in_frame) {
        ws->destroy_in_frame = false;
        lnv_window_destroy(fr->window);   /* deferred to the end of the iteration */
    }
    if (ws->animate_left > 0) {
        ws->animate_left--;
        return true;
    }
    return false;
}

static bool fx_event(void *user, LnvApp *app, const LnvEvent *e)
{
    AppFx *f = (AppFx *)user;
    LNV_UNUSED(app);
    switch (e->type) {
    case LNV_EVENT_GPU_DEVICE_LOST: f->lost_events++; break;
    case LNV_EVENT_GPU_DEVICE_RESTORED: f->restored_events++; break;
    case LNV_EVENT_WINDOW_CLOSE_REQUESTED:
        f->close_events++;
        return f->veto_close;
    case LNV_EVENT_QUIT_REQUESTED:
        f->quit_events++;
        return f->veto_close;
    default: break;
    }
    return false;
}

static bool fx_init(AppFx *f, bool *skipped)
{
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvResult r;
    *skipped = false;
    memset(f, 0, sizeof(*f));
    if (lnv_context_create(NULL, &f->ctx) != LNV_OK) return false;
#if defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_DEBUG;   /* Metal has no software device (RFC-0006) */
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    d.app_name = "Lunivect app tests";
    d.gpu = &gd;
    d.callbacks.user = f;
    d.callbacks.event = fx_event;
    d.callbacks.frame = fx_frame;
    r = lnv_app_create(f->ctx, &d, &f->app);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        *skipped = true;
        return false;
    }
    if (r != LNV_OK) printf("  app: %s\n", lnv_context_last_error(f->ctx));
    return r == LNV_OK;
}

static void fx_destroy(AppFx *f)
{
    wd_set_app_(NULL);
    lnv_app_destroy(f->app);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0);
    lnv_context_destroy(f->ctx);
}

#define FX_INIT(f)                                                                     \
    do {                                                                               \
        bool skipped_;                                                                 \
        wd_step_("fx_init");                                                           \
        if (!fx_init((f), &skipped_)) {                                                \
            wd_end_();                                                                 \
            if (!skipped_) lnv_test_failf(__FILE__, __LINE__, "no app (see above)");   \
            return;                                                                    \
        }                                                                              \
        wd_set_app_((f)->app);                                                         \
    } while (0)

static LnvWindow *mk_window(AppFx *f, WinState *ws, LnvFrameMode mode, int32_t w, int32_t h, LnvPlatformWindowFlags flags)
{
    LnvWindowDesc d = lnv_window_desc_default();
    LnvWindow *win = NULL;
    d.title = "Lunivect app test";
    d.width = w;
    d.height = h;
    d.flags = flags;
    d.frame_mode = mode;
    d.user = ws;
    if (lnv_window_create(f->app, &d, &win) != LNV_OK) printf("  window: %s\n", lnv_context_last_error(f->ctx));
    return win;
}

static void poll_n(AppFx *f, int n)
{
    int i;
    for (i = 0; i < n; ++i) LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
}

/* Poll until an ON_DEMAND window stops getting frames (start-up events: shown, exposed, resized). */
static void settle(AppFx *f, const WinState *ws)
{
    int quiet = 0, i;
    uint32_t last = ws->frames;
    int64_t deadline = lnv_time_now_ns() + 5000 * LNV_NS_PER_MS;
    for (i = 0; i < 200 && quiet < 5; ++i) {
        LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
        quiet = ws->frames == last ? quiet + 1 : 0;
        last = ws->frames;
        if (lnv_time_now_ns() >= deadline) {
            fprintf(stderr, "  [warn] settle timed out after 5000 ms (i=%d frames=%u)\n", i, (unsigned)ws->frames);
            fflush(stderr);
            break;
        }
    }
}

/* ==== app.args: no display needed ================================================================= */

static bool null_frame(void *user, LnvApp *app, const LnvAppFrame *fr)
{
    LNV_UNUSED(user);
    LNV_UNUSED(app);
    LNV_UNUSED(fr);
    return false;
}

static void test_app_args(void)
{
    LnvContext *ctx = NULL;
    LnvAppDesc d = lnv_app_desc_default();
    LnvApp *app = (LnvApp *)(uintptr_t)1;
    LNV_REQUIRE(lnv_context_create(NULL, &ctx) == LNV_OK);
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &d, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, NULL, &app), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(app == NULL);
    d.callbacks.frame = null_frame;
    d.size = 4;
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &d, &app), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(app == NULL);
    LNV_CHECK_EQ_INT(lnv_app_run(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_poll(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_set_theme(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_app_destroy(NULL);
    lnv_app_quit(NULL);
    lnv_app_wake(NULL);
    lnv_window_destroy(NULL);
    LNV_CHECK(lnv_window_platform(NULL) == NULL);
    LNV_CHECK(lnv_window_ui(NULL) == NULL);
    LNV_CHECK(lnv_app_render2d(NULL) == NULL);
    LNV_CHECK(lnv_app_text_engine(NULL) == NULL);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(ctx), 0);
    lnv_context_destroy(ctx);
}

/* ==== conformance.app ============================================================================ */

static void test_modes_requests_animation(void)
{
    AppFx f;
    WinState a, b;
    LnvWindow *wa, *wb;
    LnvAppCounters c0, c1;
    uint32_t a0, b0, b_start;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    wd_begin_("conformance.app.modes_requests_animation");
    FX_INIT(&f);
    wd_step_("mk_window wa/wb");
    wa = mk_window(&f, &a, LNV_FRAME_ON_DEMAND, 200, 150, 0);
    wb = mk_window(&f, &b, LNV_FRAME_CONTINUOUS, 160, 120, 0);
    LNV_REQUIRE(wa != NULL && wb != NULL);
    LNV_CHECK(lnv_window_from_id(f.app, lnv_window_id(wa)) == wa);
    LNV_CHECK(lnv_window_user(wb) == &b);
    wd_step_("settle wa");
    settle(&f, &a);
    LNV_CHECK(a.frames >= 1);
    a0 = a.frames;
    b0 = b.frames;
    b_start = b0;
    lnv_app_counters(f.app, &c0);
    wd_step_("poll_n(5) continuous vs on-demand");
    poll_n(&f, 5);
    LNV_CHECK_EQ_U64(a.frames, a0);        /* on demand: nothing asked, nothing drawn */
    LNV_CHECK_EQ_U64(b.frames, b0 + 5);    /* continuous: every iteration */
    lnv_window_request_frame(wa);
    wd_step_("poll_n(1) request_frame");
    poll_n(&f, 1);
    LNV_CHECK_EQ_U64(a.frames, a0 + 1);
    a.animate_left = 3;                    /* the callback asks for 3 more frames */
    lnv_window_request_frame(wa);
    wd_step_("poll_n(8) animate_left=3");
    poll_n(&f, 8);
    LNV_CHECK_EQ_U64(a.frames, a0 + 5);
    lnv_window_set_frame_mode(wb, LNV_FRAME_ON_DEMAND);
    poll_n(&f, 1);                         /* the mode change itself draws once */
    b0 = b.frames;
    poll_n(&f, 3);
    LNV_CHECK_EQ_U64(b.frames, b0);
    lnv_app_counters(f.app, &c1);
    LNV_CHECK_EQ_U64(c1.frames - c0.frames, (a.frames - a0) + (b.frames - b_start));
    LNV_CHECK(!a.bad_timing && !b.bad_timing);
    wd_step_("destroy wa/wb & fx_destroy");
    lnv_window_destroy(wa);
    lnv_window_destroy(wb);
    fx_destroy(&f);
    wd_end_();
}

static void test_resize_follows(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    int32_t pw = 0, ph = 0;
    int64_t deadline;
    int i;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.resize_follows");
    FX_INIT(&f);
    wd_step_("mk_window");
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
    wd_step_("settle");
    settle(&f, &s);
    wd_step_("set_size(320,240) + wait");
    LNV_CHECK_OK(lnv_platform_window_set_size(lnv_window_platform(w), 320, 240));
    deadline = lnv_time_now_ns() + 5000 * LNV_NS_PER_MS;
    for (i = 0; i < 200; ++i) {   /* X11 and Wayland resize asynchronously */
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_platform_window_pixel_size(lnv_window_platform(w), &pw, &ph);
        if ((int32_t)s.width == pw && (int32_t)s.height == ph && s.width != 0 &&
            lnv_platform_window_content_scale(lnv_window_platform(w)) * 320.0f - (float)pw < 1.5f) {
            break;
        }
        if (lnv_time_now_ns() >= deadline) {
            fprintf(stderr, "  [warn] resize_follows timed out after 5000 ms (i=%d frame=%ux%u plat=%dx%d)\n",
                    i, (unsigned)s.width, (unsigned)s.height, (int)pw, (int)ph);
            fflush(stderr);
            break;
        }
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    printf("  frame %ux%u px for a 320x240 DIP window (%dx%d px)\n", (unsigned)s.width, (unsigned)s.height, (int)pw, (int)ph);
    LNV_CHECK(pw > 0 && (int32_t)s.width == pw && (int32_t)s.height == ph);
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

static void test_destroy_in_callbacks(void)
{
    AppFx f;
    WinState a, b;
    LnvWindow *wa, *wb;
    uint32_t ida;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    wd_begin_("conformance.app.destroy_in_callbacks");
    FX_INIT(&f);
    wd_step_("mk_window wa");
    wa = mk_window(&f, &a, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    wd_step_("mk_window wb");
    wb = mk_window(&f, &b, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    LNV_REQUIRE(wa != NULL && wb != NULL);
    ida = lnv_window_id(wa);
    wd_step_("poll_n(2)");
    poll_n(&f, 2);
    a.destroy_in_frame = true;
    wd_step_("poll_n(1) destroy wa in frame");
    poll_n(&f, 1);
    LNV_CHECK(lnv_window_from_id(f.app, ida) == NULL);
    {
        uint32_t af = a.frames, bf = b.frames;
        wd_step_("poll_n(3) wb continues");
        poll_n(&f, 3);
        LNV_CHECK_EQ_U64(a.frames, af);       /* gone */
        LNV_CHECK_EQ_U64(b.frames, bf + 3);   /* the other keeps running */
    }
    wd_step_("destroy wb & fx_destroy");
    lnv_window_destroy(wb);
    fx_destroy(&f);
    wd_end_();
}

static void test_close_and_quit(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    LnvEvent e;
    bool quit = false;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.close_and_quit");
    FX_INIT(&f);
    wd_step_("mk_window");
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    wd_step_("settle");
    settle(&f, &s);
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    e.window_id = lnv_window_id(w);
    f.veto_close = true;   /* the callback keeps the window */
    wd_step_("close veto + default quit");
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &e));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    LNV_CHECK_EQ_U64(f.close_events, 1);
    f.veto_close = false;  /* default: hide it; no visible window left, so quit */
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &e));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(quit);
    wd_step_("lnv_app_run already quitting");
    LNV_CHECK_OK(lnv_app_run(f.app));     /* already quitting: returns at once and consumes it */
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    e.type = LNV_EVENT_QUIT_REQUESTED;
    e.window_id = 0;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &e));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(quit && f.quit_events >= 1);
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

typedef struct Quitter {
    LnvApp *app;
} Quitter;

static void quit_later(void *user)
{
    Quitter *q = (Quitter *)user;
    lnv_sleep_ns(500 * LNV_NS_PER_MS);
    lnv_app_quit(q->app);   /* any thread */
}

/* B-IDLE (01-budget: <= 1 wake-up per second): an idle on-demand app sleeps until something happens. */
static void test_idle_sleeps(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    LnvThread *t = NULL;
    Quitter q;
    LnvAppCounters c0, c1;
    int64_t t0, elapsed;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.idle_sleeps");
    FX_INIT(&f);
    wd_step_("mk_window + settle");
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    lnv_app_counters(f.app, &c0);
    q.app = f.app;
    t0 = lnv_time_now_ns();
    wd_step_("lnv_app_run waiting for quit_later(500ms)");
    LNV_REQUIRE(lnv_thread_create(NULL, quit_later, &q, "quitter", &t) == LNV_OK);
    LNV_CHECK_OK(lnv_app_run(f.app));
    elapsed = lnv_time_now_ns() - t0;
    wd_step_("join quitter");
    lnv_thread_join(t);
    lnv_app_counters(f.app, &c1);
    printf("  idle %.0f ms: %llu wake-ups, %llu frames\n", (double)elapsed / 1e6,
           (unsigned long long)(c1.wakeups - c0.wakeups), (unsigned long long)(c1.frames - c0.frames));
    LNV_CHECK(elapsed >= 400 * LNV_NS_PER_MS);            /* it slept until the quit */
    LNV_CHECK(c1.wakeups - c0.wakeups <= 3);             /* the quit, and stray system events */
    LNV_CHECK(c1.frames - c0.frames <= 1);
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

static int count_lines(const char *path)
{
    FILE *fp = fopen(path, "rb");
    int n = 0, ch;
    if (fp == NULL) return -1;
    while ((ch = fgetc(fp)) != EOF) {
        if (ch == '\n') ++n;
    }
    fclose(fp);
    return n;
}

static void test_frame_stats(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    LnvGpuCaps caps;
    LnvFrameStats st[16];
    uint32_t n, i, measured = 0;
    const char *csv = "lnv_app_frame_stats_test.csv";
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.frame_stats");
    FX_INIT(&f);
    lnv_gpu_device_caps(lnv_app_device(f.app), &caps);
    wd_step_("mk_window");
    w = mk_window(&f, &s, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    wd_step_("poll_n(12)");
    poll_n(&f, 12);
    n = lnv_app_frame_stats(f.app, st, 8);
    LNV_CHECK_EQ_U64(n, 8);
    for (i = 0; i < n; ++i) {
        const LnvFrameStats *x = &st[i];
        LNV_CHECK(x->window_id == lnv_window_id(w));
        LNV_CHECK(x->t_wait_end_ns <= x->t_input_ns && x->t_input_ns <= x->t_record_begin_ns &&
                  x->t_record_begin_ns <= x->t_record_end_ns && x->t_record_end_ns <= x->t_submit_end_ns &&
                  x->t_submit_end_ns <= x->t_present_end_ns);
        LNV_CHECK(x->t_present_predicted_ns > x->t_wait_end_ns);
        if (x->gpu_time_ns >= 0) measured++;
        if (i > 0) LNV_CHECK_EQ_U64(x->frame_number, st[i - 1].frame_number + 1u);   /* oldest first */
    }
    if (caps.timestamp_queries) {
        /* Completed frames (all except at most frames_in_flight recent frames) carry gpu_time_ns >= 0. */
        printf("  frame_stats: %u/%u measured (oldest gpu_time_ns=%lld)\n", (unsigned)measured, (unsigned)n,
               (long long)st[0].gpu_time_ns);
        LNV_CHECK(measured >= n - LNV_GPU_MAX_FRAMES_IN_FLIGHT);
    } else {
        LNV_CHECK_EQ_U64(measured, 0);
    }
    LNV_CHECK_EQ_U64(st[n - 1].frame_number, s.frames);   /* ends with the newest */
    LNV_CHECK_OK(lnv_app_write_frame_stats_csv(f.app, csv));
    LNV_CHECK_EQ_INT(count_lines(csv), (int)s.frames + 1);   /* header + every frame (capacity 10000) */
    {
        FILE *fp = fopen(csv, "rb");
        char line[512];
        LNV_REQUIRE(fp != NULL);
        LNV_REQUIRE(fgets(line, (int)sizeof(line), fp) != NULL);
        LNV_CHECK(strstr(line, ",gpu_time_ns\n") != NULL);
        fclose(fp);
    }
    (void)remove(csv);
    LNV_CHECK_EQ_INT(lnv_app_write_frame_stats_csv(f.app, ""), LNV_ERR_INVALID_ARGUMENT);
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

#if defined(LNV_TEST_APP_SDL3)
/* SDL's modal-loop expose (data1 = 1, as Windows sends it ~100 times a second while a border is
 * dragged) makes App render the window at once, from inside SDL_PushEvent's event watch. */
static void test_live_resize(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    SDL_Event se;
    SDL_Window **list;
    int n = 0;
    LnvAppCounters c;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.live_resize");
    FX_INIT(&f);
    wd_step_("mk_window + settle");
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    wd_step_("set_size + SDL_PushEvent(EXPOSED)");
    LNV_CHECK_OK(lnv_platform_window_set_size(lnv_window_platform(w), 260, 180));
    list = SDL_GetWindows(&n);
    LNV_REQUIRE(list != NULL && n == 1);
    memset(&se, 0, sizeof(se));
    se.type = SDL_EVENT_WINDOW_EXPOSED;
    se.window.windowID = SDL_GetWindowID(list[0]);
    se.window.data1 = 1;
    SDL_free(list);
    LNV_CHECK(SDL_PushEvent(&se));
    LNV_CHECK_EQ_U64(s.live_frames, 1);
    lnv_app_counters(f.app, &c);
    LNV_CHECK_EQ_U64(c.live_resize_frames, 1);
#  if defined(_WIN32)
    {   /* Win32 resizes synchronously: the live frame already has the new size */
        int32_t pw = 0, ph = 0;
        lnv_platform_window_pixel_size(lnv_window_platform(w), &pw, &ph);
        LNV_CHECK((int32_t)s.width == pw && (int32_t)s.height == ph);
    }
#  endif
    {
        LnvFrameStats st;
        LNV_CHECK_EQ_U64(lnv_app_frame_stats(f.app, &st, 1), 1);
        LNV_CHECK((st.flags & LNV_FRAME_STATS_LIVE_RESIZE) != 0);
    }
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}
#endif

/* RFC-0001 through App: D3D11 and Vulkan recover by themselves; a backend that cannot makes
 * poll/run return LNV_ERR_DEVICE_LOST. */
static void test_device_loss(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    LnvAppCounters c;
    LnvGpuBackend backend;
    LnvResult r;
    uint32_t frames;
    memset(&s, 0, sizeof(s));
    wd_begin_("conformance.app.device_loss");
    FX_INIT(&f);
    wd_step_("mk_window + settle");
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    frames = s.frames;
    wd_step_("simulate_loss + lnv_app_poll");
    LNV_CHECK_OK(lnv_gpu_device_simulate_loss(lnv_app_device(f.app)));
    lnv_window_request_frame(w);
    r = lnv_app_poll(f.app, NULL);
    LNV_CHECK_EQ_U64(f.lost_events, 1);
    lnv_app_counters(f.app, &c);
    backend = lnv_gpu_device_backend(lnv_app_device(f.app));
    if (backend == LNV_GPU_BACKEND_D3D11 || backend == LNV_GPU_BACKEND_VULKAN || backend == LNV_GPU_BACKEND_METAL) {
        LNV_CHECK_OK(r);
        LNV_CHECK_EQ_U64(f.restored_events, 1);
        LNV_CHECK_EQ_U64(c.device_recoveries, 1);
        LNV_CHECK_EQ_U64(lnv_gpu_device_generation(lnv_app_device(f.app)), 1);
        LNV_CHECK(s.frames > frames);   /* the requested frame was drawn on the new device */
    } else {
        LNV_CHECK_EQ_INT(r, LNV_ERR_DEVICE_LOST);
        LNV_CHECK_EQ_U64(f.restored_events, 0);
        LNV_CHECK_EQ_INT(lnv_app_run(f.app), LNV_ERR_DEVICE_LOST);
        printf("  %s cannot recover yet: %s\n", lnv_gpu_backend_name(lnv_gpu_device_backend(lnv_app_device(f.app))),
               lnv_context_last_error(f.ctx));
    }
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

/* ==== T2-APP-02: App hosting UI (RFC-0011 §15.1–§15.2) ========================================== */

typedef struct UiTestSpy {
    uint32_t clicks;
    uint32_t keys;
    uint32_t timers;
    uint32_t posted;
    LnvApp *app_to_quit;
} UiTestSpy;

static void ui_spy_click(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((UiTestSpy *)user)->clicks++;
}

static void ui_spy_key(LnvUi *ui, LnvUiEvent *ev, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(ev);
    ((UiTestSpy *)user)->keys++;
}

static bool ui_spy_widget_event(const LnvWidgetSelf *self, LnvUiEvent *ev)
{
    if (ev->type == LNV_UI_EVENT_FOCUS_GAINED) {
        /* Arm a 60 ms timer to test deadline wake-up in lnv_app_run. */
        lnv_widget_request_timer(self, lnv_time_now_ns() + 60 * LNV_NS_PER_MS);
    } else if (ev->type == LNV_UI_EVENT_TIMER) {
        UiTestSpy *spy = (UiTestSpy *)lnv_node_user(self->ui, self->node);
        if (spy != NULL) {
            spy->timers++;
            if (spy->app_to_quit != NULL) lnv_app_quit(spy->app_to_quit);
        }
    }
    return false;
}

static void ui_spy_post_task(LnvUi *ui, void *user)
{
    UiTestSpy *spy = (UiTestSpy *)user;
    LNV_UNUSED(ui);
    spy->posted++;
    if (spy->app_to_quit != NULL) lnv_app_quit(spy->app_to_quit);
}

typedef struct UiPostWorker {
    LnvUi *ui;
    UiTestSpy *spy;
} UiPostWorker;

static void ui_post_later(void *user)
{
    UiPostWorker *w = (UiPostWorker *)user;
    lnv_sleep_ns(120 * LNV_NS_PER_MS);
    (void)lnv_ui_post(w->ui, ui_spy_post_task, w->spy);
}

static void ui_dummy_cmd(LnvUi *ui, LnvCommand cmd, void *user)
{
    LNV_UNUSED(ui);
    LNV_UNUSED(cmd);
    LNV_UNUSED(user);
}

static bool fx_init_pure_ui(AppFx *f, bool *skipped)
{
    LnvAppDesc d = lnv_app_desc_default();
    LnvGpuDeviceDesc gd = lnv_gpu_device_desc_default();
    LnvResult r;
    *skipped = false;
    memset(f, 0, sizeof(*f));
    if (lnv_context_create(NULL, &f->ctx) != LNV_OK) return false;
#if defined(__APPLE__)
    gd.flags = LNV_GPU_DEVICE_DEBUG;
#else
    gd.flags = LNV_GPU_DEVICE_SOFTWARE;
#endif
    d.app_name = "Lunivect app UI tests";
    d.gpu = &gd;
    d.callbacks.user = f;
    d.callbacks.event = fx_event;
    d.callbacks.frame = NULL; /* Pure UI app: frame callback is optional (RFC-0011 §15.1) */
    r = lnv_app_create(f->ctx, &d, &f->app);
    if (r == LNV_ERR_UNSUPPORTED && env_on("LNV_TEST_PLATFORM_OPTIONAL")) {
        printf("  SKIP: %s\n", lnv_context_last_error(f->ctx));
        lnv_context_destroy(f->ctx);
        *skipped = true;
        return false;
    }
    if (r != LNV_OK) printf("  app(ui): %s\n", lnv_context_last_error(f->ctx));
    return r == LNV_OK;
}

static void settle_app_frames(AppFx *f)
{
    int quiet = 0, i;
    LnvAppCounters c;
    uint64_t last = 0u;
    int64_t deadline = lnv_time_now_ns() + 5000 * LNV_NS_PER_MS;
    lnv_app_counters(f->app, &c);
    last = c.frames;
    for (i = 0; i < 120 && quiet < 5; ++i) {
        LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
        lnv_app_counters(f->app, &c);
        quiet = (c.frames == last) ? quiet + 1 : 0;
        last = c.frames;
        if (lnv_time_now_ns() >= deadline) {
            fprintf(stderr, "  [warn] settle_app_frames timed out after 5000 ms (i=%d frames=%llu)\n",
                    i, (unsigned long long)c.frames);
            fflush(stderr);
            break;
        }
    }
}

static void test_ui_input_layout_and_chrome(void)
{
    AppFx f;
    bool skipped = false;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL, *bad_w = NULL;
    LnvUi *ui;
    LnvTheme *dark = NULL;
    LnvWidgetClassId btn_cls = 0u;
    LnvNode root, bar = {0u}, title_lbl = {0u}, btn = {0u}, close_btn = {0u};
    LnvRect bb;
    UiTestSpy spy;
    LnvEvent ev;
    int i;

    wd_begin_("conformance.app.ui_input_layout_and_chrome");
    wd_step_("fx_init_pure_ui");
    if (!fx_init_pure_ui(&f, &skipped)) {
        wd_end_();
        if (!skipped) lnv_test_failf(__FILE__, __LINE__, "no pure-UI app (see above)");
        return;
    }
    wd_set_app_(f.app);
    wd_step_("window_create custom_chrome");
    /* Before first UI window: render2d and text_engine are NULL. */
    LNV_CHECK(lnv_app_render2d(f.app) == NULL);
    LNV_CHECK(lnv_app_text_engine(f.app) == NULL);

    /* Non-UI window on a pure-UI app (callbacks.frame == NULL) is rejected. */
    wd.ui = false;
    LNV_CHECK_EQ_INT(lnv_window_create(f.app, &wd, &bad_w), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(bad_w == NULL);

    /* Create a UI window with custom chrome enabled. */
    wd = lnv_window_desc_default();
    wd.title = "Lunivect UI test";
    wd.width = 360;
    wd.height = 240;
    wd.flags = LNV_PLATFORM_WINDOW_RESIZABLE | LNV_PLATFORM_WINDOW_CUSTOM_CHROME;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(ui != NULL);
    LNV_CHECK(lnv_app_render2d(f.app) != NULL);
    LNV_CHECK(lnv_app_text_engine(f.app) != NULL);

    /* The 3 global window commands MUST be pre-registered and discoverable via lnv_ui_find_command (RFC-0011 §15.2). */
    {
        LnvNode null_scope = {0u};
        LnvCommand c_min = {0u}, c_max = {0u}, c_close = {0u}, dup = {0u};
        LnvCommandDesc cd = lnv_command_desc_default();
        LNV_CHECK_OK(lnv_ui_find_command(ui, "window.minimize", null_scope, &c_min));
        LNV_CHECK_OK(lnv_ui_find_command(ui, "window.maximize", null_scope, &c_max));
        LNV_CHECK_OK(lnv_ui_find_command(ui, "window.close", null_scope, &c_close));
        LNV_CHECK(c_min.id != 0u && c_max.id != 0u && c_close.id != 0u);
        cd.execute = ui_dummy_cmd;
        cd.name = "window.minimize";
        LNV_CHECK_EQ_INT(lnv_ui_command_create(ui, &cd, &dup), LNV_ERR_ALREADY_EXISTS);
        cd.name = "window.maximize";
        LNV_CHECK_EQ_INT(lnv_ui_command_create(ui, &cd, &dup), LNV_ERR_ALREADY_EXISTS);
        cd.name = "window.close";
        LNV_CHECK_EQ_INT(lnv_ui_command_create(ui, &cd, &dup), LNV_ERR_ALREADY_EXISTS);
    }

    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_ui_register_widget_button(ui) == LNV_OK);
    btn_cls = LNV_WIDGET_BUTTON;

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_ROW, &bar) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &title_lbl) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, btn_cls, &close_btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, bar) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, bar, title_lbl) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, bar, btn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, bar, close_btn) == LNV_OK);

    LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_WIDTH, lnv_length(100.0f, LNV_UNIT_PERCENT)));
    LNV_CHECK_OK(lnv_node_set_length(ui, bar, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, bar, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CAPTION));
    LNV_CHECK_OK(lnv_node_set_length(ui, title_lbl, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, title_lbl, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_WIDTH, lnv_length_dp(100.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, close_btn, LNV_PROP_WIDTH, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, close_btn, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    LNV_CHECK_OK(lnv_node_set_enum(ui, close_btn, LNV_PROP_WINDOW_CHROME, LNV_WINDOW_HIT_CLOSE));
    /* Bind close_btn to App's pre-registered window.close command via lnv_ui_find_command! */
    {
        LnvNode null_scope = {0u};
        LnvCommand c_close = {0u};
        LnvValue cv;
        LNV_CHECK_OK(lnv_ui_find_command(ui, "window.close", null_scope, &c_close));
        memset(&cv, 0, sizeof(cv));
        cv.type = LNV_VALUE_COMMAND;
        cv.u.command = c_close;
        LNV_CHECK_OK(lnv_node_set(ui, close_btn, LNV_PROP_COMMAND, &cv));
    }

    memset(&spy, 0, sizeof(spy));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_CLICK, 0u, ui_spy_click, &spy, NULL));
    LNV_CHECK_OK(lnv_node_on(ui, btn, LNV_UI_EVENT_KEY_DOWN, 0u, ui_spy_key, &spy, NULL));

    wd_step_("settle_app_frames + hit_test/input");
    settle_app_frames(&f);
    bb = lnv_node_window_bounds(ui, btn);
    LNV_CHECK(bb.w >= 99.0f && bb.h >= 39.0f);

    /* Custom chrome hit-test through UI: title label -> CAPTION, focusable btn -> CLIENT, close -> CLOSE. */
    LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(20.0f, 20.0f)), LNV_WINDOW_HIT_CAPTION);
    LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(bb.x + 10.0f, bb.y + 10.0f)), LNV_WINDOW_HIT_CLIENT);
    LNV_CHECK_EQ_U64(lnv_ui_window_hit_test(ui, lnv_vec2(bb.x + bb.w + 10.0f, 20.0f)), LNV_WINDOW_HIT_CLOSE);

    /* Pointer click pushed through Platform -> forwarded by App -> UI fires CLICK! */
    memset(&ev, 0, sizeof(ev));
    ev.window_id = lnv_window_id(w);
    ev.timestamp_ns = lnv_time_now_ns();
    ev.type = LNV_EVENT_POINTER_DOWN;
    ev.u.pointer.pointer_id = 1u;
    ev.u.pointer.button = LNV_BUTTON_LEFT;
    ev.u.pointer.clicks = 1u;
    ev.u.pointer.x = bb.x + 10.0f;
    ev.u.pointer.y = bb.y + 10.0f;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    ev.type = LNV_EVENT_POINTER_UP;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    poll_n(&f, 2);
    LNV_CHECK_EQ_U64(spy.clicks, 1u);

    /* Clicking close_btn executes window.close -> WINDOW_CLOSE_REQUESTED (vetoed by callbacks.event)! */
    {
        LnvRect cb = lnv_node_window_bounds(ui, close_btn);
        f.veto_close = true;
        memset(&ev, 0, sizeof(ev));
        ev.window_id = lnv_window_id(w);
        ev.timestamp_ns = lnv_time_now_ns();
        ev.type = LNV_EVENT_POINTER_DOWN;
        ev.u.pointer.pointer_id = 1u;
        ev.u.pointer.button = LNV_BUTTON_LEFT;
        ev.u.pointer.clicks = 1u;
        ev.u.pointer.x = cb.x + 10.0f;
        ev.u.pointer.y = cb.y + 10.0f;
        LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
        ev.type = LNV_EVENT_POINTER_UP;
        LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
        poll_n(&f, 2);
        LNV_CHECK_EQ_U64(f.close_events, 1u);
        f.veto_close = false;
    }

    /* Keyboard event pushed through Platform -> forwarded by App -> focused UI node receives KEY_DOWN and Space clicks Button! */
    LNV_CHECK_OK(lnv_node_focus(ui, btn, LNV_FOCUS_PROGRAM));
    memset(&ev, 0, sizeof(ev));
    ev.window_id = lnv_window_id(w);
    ev.timestamp_ns = lnv_time_now_ns();
    ev.type = LNV_EVENT_KEY_DOWN;
    ev.u.key.key = (LnvKey)'a';
    ev.u.key.scancode = LNV_SCANCODE_A;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    ev.u.key.key = LNV_KEY_SPACE;
    ev.u.key.scancode = LNV_SCANCODE_SPACE;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &ev));
    poll_n(&f, 2);
    LNV_CHECK_EQ_U64(spy.keys, 1u);
    LNV_CHECK_EQ_U64(spy.clicks, 2u);

    /* Resize & DPI scale-changed event triggers UI re-layout cleanly. */
    wd_step_("set_size(480,300) + wait");
    LNV_CHECK_OK(lnv_platform_window_set_size(lnv_window_platform(w), 480, 300));
    {
        int64_t rdeadline = lnv_time_now_ns() + 5000 * LNV_NS_PER_MS;
        for (i = 0; i < 100; ++i) {
            LnvRect rb;
            LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
            rb = lnv_node_window_bounds(ui, bar);
            if (rb.w >= 475.0f) break;
            if (lnv_time_now_ns() >= rdeadline) {
                fprintf(stderr, "  [warn] ui resize timed out after 5000 ms (i=%d bar.w=%.1f)\n", i, (double)rb.w);
                fflush(stderr);
                break;
            }
            lnv_sleep_ns(5 * LNV_NS_PER_MS);
        }
    }
    LNV_CHECK(lnv_node_window_bounds(ui, bar).w >= 475.0f);

    /* App theme switching (explicit dark theme -> back to NULL system follow). */
    LNV_REQUIRE(lnv_theme_create_builtin(f.ctx, LNV_BUILTIN_THEME_DARK, NULL, &dark) == LNV_OK);
    LNV_CHECK_OK(lnv_app_set_theme(f.app, dark));
    poll_n(&f, 1);
    LNV_CHECK_OK(lnv_app_set_theme(f.app, NULL));
    poll_n(&f, 1);
    lnv_theme_release(dark);

    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

static void test_ui_idle_deadline_and_wake(void)
{
    AppFx f;
    bool skipped = false;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui;
    LnvWidgetClassId timer_cls = 0u;
    LnvNode root, tn = {0u};
    LnvAppCounters c0, c1;
    UiTestSpy spy;
    UiPostWorker worker;
    LnvThread *th = NULL;

    wd_begin_("conformance.app.ui_idle_deadline_and_wake");
    wd_step_("fx_init_pure_ui");
    if (!fx_init_pure_ui(&f, &skipped)) {
        wd_end_();
        if (!skipped) lnv_test_failf(__FILE__, __LINE__, "no pure-UI app (see above)");
        return;
    }
    wd_set_app_(f.app);
    wd_step_("window_create");
    wd.title = "Lunivect UI idle test";
    wd.width = 240;
    wd.height = 180;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(ui != NULL);

    {
        static const LnvWidgetCallbacks tcb = {
            (uint32_t)sizeof(LnvWidgetCallbacks), NULL, NULL, NULL, NULL, NULL, ui_spy_widget_event, NULL, NULL, NULL,
            NULL, NULL, NULL, NULL, NULL
        };
        LnvWidgetClassDesc cls;
        memset(&cls, 0, sizeof(cls));
        cls.size = (uint32_t)sizeof(cls);
        cls.name = "TimerWidget";
        cls.base = "Control";
        cls.content = LNV_CONTENT_NONE;
        cls.focusable = true;
        cls.callbacks = &tcb;
        LNV_REQUIRE(lnv_ui_register_widget(ui, &cls, &timer_cls) == LNV_OK);
    }

    root = lnv_ui_root(ui);
    LNV_REQUIRE(lnv_node_create(ui, timer_cls, &tn) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, root, tn) == LNV_OK);
    memset(&spy, 0, sizeof(spy));
    lnv_node_set_user(ui, tn, &spy);

    /* 1. Idle ON_DEMAND UI renders 0 frames across polls. */
    wd_step_("settle_app_frames + idle poll(5)");
    settle_app_frames(&f);
    lnv_app_counters(f.app, &c0);
    poll_n(&f, 5);
    lnv_app_counters(f.app, &c1);
    LNV_CHECK_EQ_U64(c1.frames, c0.frames);

    /* 2. Deadline wake-up: focusing `tn` requests a 60 ms timer; sleeping lnv_app_run wakes at deadline! */
    wd_step_("lnv_app_run waiting for 60ms UI timer");
    spy.app_to_quit = f.app;
    LNV_CHECK_OK(lnv_node_focus(ui, tn, LNV_FOCUS_PROGRAM));
    LNV_CHECK_OK(lnv_app_run(f.app));
    LNV_CHECK_EQ_U64(spy.timers, 1u);

    /* 3. Cross-thread lnv_ui_post -> host.request_frame -> atomic flag + lnv_app_wake wakes sleeping loop! */
    wd_step_("lnv_app_run waiting for cross-thread ui_post");
    settle_app_frames(&f);
    worker.ui = ui;
    worker.spy = &spy;
    LNV_REQUIRE(lnv_thread_create(NULL, ui_post_later, &worker, "ui_poster", &th) == LNV_OK);
    LNV_CHECK_OK(lnv_app_run(f.app));
    wd_step_("join ui_poster");
    lnv_thread_join(th);
    LNV_CHECK_EQ_U64(spy.posted, 1u);

    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

static void test_ui_frame_overlay(void)
{
    AppFx f;
    WinState ws;
    LnvWindowDesc wd = lnv_window_desc_default();
    LnvWindow *w = NULL;
    LnvUi *ui;
    LnvNode box = {0u};
    LnvValue v;
    memset(&ws, 0, sizeof(ws));
    wd_begin_("conformance.app.ui_frame_overlay");
    FX_INIT(&f); /* App WITH callbacks.frame != NULL */
    wd_step_("window_create + settle");

    wd.title = "Lunivect UI overlay test";
    wd.width = 240;
    wd.height = 180;
    wd.frame_mode = LNV_FRAME_ON_DEMAND;
    wd.user = &ws;
    wd.ui = true;
    LNV_REQUIRE(lnv_window_create(f.app, &wd, &w) == LNV_OK);
    ui = lnv_window_ui(w);
    LNV_REQUIRE(ui != NULL);
    LNV_REQUIRE(lnv_ui_register_builtin_widgets(ui, LNV_WIDGETS_LAYOUT) == LNV_OK);
    LNV_REQUIRE(lnv_node_create(ui, LNV_WIDGET_STACK, &box) == LNV_OK);
    LNV_REQUIRE(lnv_node_append(ui, lnv_ui_root(ui), box) == LNV_OK);
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_WIDTH, lnv_length_dp(80.0f)));
    LNV_CHECK_OK(lnv_node_set_length(ui, box, LNV_PROP_HEIGHT, lnv_length_dp(40.0f)));
    memset(&v, 0, sizeof(v));
    v.type = LNV_VALUE_BRUSH;
    v.u.brush = lnv_paint_solid(lnv_color8(220u, 80u, 60u, 255u));
    LNV_CHECK_OK(lnv_node_set(ui, box, LNV_PROP_BACKGROUND, &v));

    settle(&f, &ws);
    LNV_CHECK(ws.frames >= 1u);
    wd_step_("destroy w & fx_destroy");
    lnv_window_destroy(w);
    fx_destroy(&f);
    wd_end_();
}

LNV_TEST_SUITE(app) = {
    {"app.args", test_app_args},
    {"conformance.app.modes_requests_animation", test_modes_requests_animation},
    {"conformance.app.resize_follows", test_resize_follows},
    {"conformance.app.destroy_in_callbacks", test_destroy_in_callbacks},
    {"conformance.app.close_and_quit", test_close_and_quit},
    {"conformance.app.idle_sleeps", test_idle_sleeps},
    {"conformance.app.frame_stats", test_frame_stats},
#if defined(LNV_TEST_APP_SDL3)
    {"conformance.app.live_resize", test_live_resize},
#endif
    {"conformance.app.device_loss", test_device_loss},
    {"conformance.app.ui_input_layout_and_chrome", test_ui_input_layout_and_chrome},
    {"conformance.app.ui_idle_deadline_and_wake", test_ui_idle_deadline_and_wake},
    {"conformance.app.ui_frame_overlay", test_ui_frame_overlay},
};
LNV_TEST_SUITE_COUNT(app);
