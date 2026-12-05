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
    lnv_app_destroy(f->app);
    LNV_CHECK_EQ_U64(lnv_context_live_objects(f->ctx), 0);
    lnv_context_destroy(f->ctx);
}

#define FX_INIT(f)                                                                     \
    do {                                                                               \
        bool skipped_;                                                                 \
        if (!fx_init((f), &skipped_)) {                                                \
            if (!skipped_) lnv_test_failf(__FILE__, __LINE__, "no app (see above)");   \
            return;                                                                    \
        }                                                                              \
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
    for (i = 0; i < 200 && quiet < 5; ++i) {
        LNV_CHECK_OK(lnv_app_poll(f->app, NULL));
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
        quiet = ws->frames == last ? quiet + 1 : 0;
        last = ws->frames;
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
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &d, &app), LNV_ERR_INVALID_ARGUMENT);   /* no frame callback */
    LNV_CHECK(strstr(lnv_context_last_error(ctx), "callbacks.frame") != NULL);
    d.callbacks.frame = null_frame;
    d.size = 4;
    LNV_CHECK_EQ_INT(lnv_app_create(ctx, &d, &app), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK(app == NULL);
    LNV_CHECK_EQ_INT(lnv_app_run(NULL), LNV_ERR_INVALID_ARGUMENT);
    LNV_CHECK_EQ_INT(lnv_app_poll(NULL, NULL), LNV_ERR_INVALID_ARGUMENT);
    lnv_app_destroy(NULL);
    lnv_app_quit(NULL);
    lnv_app_wake(NULL);
    lnv_window_destroy(NULL);
    LNV_CHECK(lnv_window_platform(NULL) == NULL);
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
    FX_INIT(&f);
    wa = mk_window(&f, &a, LNV_FRAME_ON_DEMAND, 200, 150, 0);
    wb = mk_window(&f, &b, LNV_FRAME_CONTINUOUS, 160, 120, 0);
    LNV_REQUIRE(wa != NULL && wb != NULL);
    LNV_CHECK(lnv_window_from_id(f.app, lnv_window_id(wa)) == wa);
    LNV_CHECK(lnv_window_user(wb) == &b);
    settle(&f, &a);
    LNV_CHECK(a.frames >= 1);
    a0 = a.frames;
    b0 = b.frames;
    b_start = b0;
    lnv_app_counters(f.app, &c0);
    poll_n(&f, 5);
    LNV_CHECK_EQ_U64(a.frames, a0);        /* on demand: nothing asked, nothing drawn */
    LNV_CHECK_EQ_U64(b.frames, b0 + 5);    /* continuous: every iteration */
    lnv_window_request_frame(wa);
    poll_n(&f, 1);
    LNV_CHECK_EQ_U64(a.frames, a0 + 1);
    a.animate_left = 3;                    /* the callback asks for 3 more frames */
    lnv_window_request_frame(wa);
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
    lnv_window_destroy(wa);
    lnv_window_destroy(wb);
    fx_destroy(&f);
}

static void test_resize_follows(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    int32_t pw = 0, ph = 0;
    int i;
    memset(&s, 0, sizeof(s));
    FX_INIT(&f);
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    LNV_CHECK_OK(lnv_platform_window_set_size(lnv_window_platform(w), 320, 240));
    for (i = 0; i < 200; ++i) {   /* X11 and Wayland resize asynchronously */
        LNV_CHECK_OK(lnv_app_poll(f.app, NULL));
        lnv_platform_window_pixel_size(lnv_window_platform(w), &pw, &ph);
        if ((int32_t)s.width == pw && (int32_t)s.height == ph && s.width != 0 &&
            lnv_platform_window_content_scale(lnv_window_platform(w)) * 320.0f - (float)pw < 1.5f) {
            break;
        }
        lnv_sleep_ns(5 * LNV_NS_PER_MS);
    }
    printf("  frame %ux%u px for a 320x240 DIP window (%dx%d px)\n", (unsigned)s.width, (unsigned)s.height, (int)pw, (int)ph);
    LNV_CHECK(pw > 0 && (int32_t)s.width == pw && (int32_t)s.height == ph);
    lnv_window_destroy(w);
    fx_destroy(&f);
}

static void test_destroy_in_callbacks(void)
{
    AppFx f;
    WinState a, b;
    LnvWindow *wa, *wb;
    uint32_t ida;
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    FX_INIT(&f);
    wa = mk_window(&f, &a, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    wb = mk_window(&f, &b, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    LNV_REQUIRE(wa != NULL && wb != NULL);
    ida = lnv_window_id(wa);
    poll_n(&f, 2);
    a.destroy_in_frame = true;
    poll_n(&f, 1);
    LNV_CHECK(lnv_window_from_id(f.app, ida) == NULL);
    {
        uint32_t af = a.frames, bf = b.frames;
        poll_n(&f, 3);
        LNV_CHECK_EQ_U64(a.frames, af);       /* gone */
        LNV_CHECK_EQ_U64(b.frames, bf + 3);   /* the other keeps running */
    }
    lnv_window_destroy(wb);
    fx_destroy(&f);
}

static void test_close_and_quit(void)
{
    AppFx f;
    WinState s;
    LnvWindow *w;
    LnvEvent e;
    bool quit = false;
    memset(&s, 0, sizeof(s));
    FX_INIT(&f);
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    memset(&e, 0, sizeof(e));
    e.type = LNV_EVENT_WINDOW_CLOSE_REQUESTED;
    e.window_id = lnv_window_id(w);
    f.veto_close = true;   /* the callback keeps the window */
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &e));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    LNV_CHECK_EQ_U64(f.close_events, 1);
    f.veto_close = false;  /* default: hide it; no visible window left, so quit */
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &e));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(quit);
    LNV_CHECK_OK(lnv_app_run(f.app));     /* already quitting: returns at once and consumes it */
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(!quit);
    e.type = LNV_EVENT_QUIT_REQUESTED;
    e.window_id = 0;
    LNV_CHECK_OK(lnv_platform_push_event(lnv_app_platform(f.app), &e));
    LNV_CHECK_OK(lnv_app_poll(f.app, &quit));
    LNV_CHECK(quit && f.quit_events >= 1);
    lnv_window_destroy(w);
    fx_destroy(&f);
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
    FX_INIT(&f);
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    lnv_app_counters(f.app, &c0);
    q.app = f.app;
    t0 = lnv_time_now_ns();
    LNV_REQUIRE(lnv_thread_create(NULL, quit_later, &q, "quitter", &t) == LNV_OK);
    LNV_CHECK_OK(lnv_app_run(f.app));
    elapsed = lnv_time_now_ns() - t0;
    lnv_thread_join(t);
    lnv_app_counters(f.app, &c1);
    printf("  idle %.0f ms: %llu wake-ups, %llu frames\n", (double)elapsed / 1e6,
           (unsigned long long)(c1.wakeups - c0.wakeups), (unsigned long long)(c1.frames - c0.frames));
    LNV_CHECK(elapsed >= 400 * LNV_NS_PER_MS);            /* it slept until the quit */
    LNV_CHECK(c1.wakeups - c0.wakeups <= 3);             /* the quit, and stray system events */
    LNV_CHECK(c1.frames - c0.frames <= 1);
    lnv_window_destroy(w);
    fx_destroy(&f);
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
    FX_INIT(&f);
    lnv_gpu_device_caps(lnv_app_device(f.app), &caps);
    w = mk_window(&f, &s, LNV_FRAME_CONTINUOUS, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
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
    lnv_window_destroy(w);
    fx_destroy(&f);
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
    FX_INIT(&f);
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 200, 150, LNV_PLATFORM_WINDOW_RESIZABLE);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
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
    lnv_window_destroy(w);
    fx_destroy(&f);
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
    FX_INIT(&f);
    w = mk_window(&f, &s, LNV_FRAME_ON_DEMAND, 120, 90, 0);
    LNV_REQUIRE(w != NULL);
    settle(&f, &s);
    frames = s.frames;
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
    lnv_window_destroy(w);
    fx_destroy(&f);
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
};
LNV_TEST_SUITE_COUNT(app);
